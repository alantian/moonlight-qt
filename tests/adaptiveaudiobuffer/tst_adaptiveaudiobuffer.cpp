// AdaptiveAudioBufferPolicy ("Adaptive audio buffer"): the decisions on their own, plus a
// millisecond simulation of a playback queue (drained in real time while playing, like SDL's
// queued audio) fed with steady, bursty and stalled packet delivery.
#include "streaming/audio/adaptiveaudiobuffer.h"

#include <QtTest>

#include <algorithm>

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kFramesPerMs = kRate / 1000;

// A playback queue drained at kFramesPerMs per millisecond while playing.
struct Sim
{
    explicit Sim(bool enabled) : policy(enabled, kRate), playing(!policy.startPaused()) {}

    void advance(uint32_t ms)
    {
        for (uint32_t i = 0; i < ms; i++) {
            if (playing) {
                if (queued >= kFramesPerMs) {
                    queued -= kFramesPerMs;
                }
                else {
                    queued = 0;
                    if (everPlayed) {
                        underrunMs++;
                    }
                }
            }
            now++;
        }
    }

    AdaptiveAudioBufferPolicy::Decision packet(uint32_t ms)
    {
        uint32_t frames = ms * kFramesPerMs;
        AdaptiveAudioBufferPolicy::Decision d = policy.onPacket(frames, queued, now);
        if (d.pause) {
            playing = false;
            pauses++;
        }
        if (d.queue) {
            queued += frames;
        }
        else {
            drops++;
        }
        if (d.resume) {
            playing = true;
            everPlayed = true;
            resumes++;
        }
        maxQueued = std::max(maxQueued, queued);
        packets++;
        return d;
    }

    // Steady delivery: one packet of packetMs every packetMs, for durationMs
    void steady(uint32_t packetMs, uint32_t durationMs)
    {
        for (uint32_t t = 0; t < durationMs; t += packetMs) {
            packet(packetMs);
            advance(packetMs);
        }
    }

    // Wi-Fi style: nothing for gapMs, then the gapMs of audio produced meanwhile arrives at once
    void gapAndBurst(uint32_t packetMs, uint32_t gapMs)
    {
        advance(gapMs);
        for (uint32_t i = 0; i < gapMs / packetMs; i++) {
            packet(packetMs);
        }
    }

    AdaptiveAudioBufferPolicy policy;
    bool playing;
    bool everPlayed = false;
    uint32_t now = 1000;
    uint32_t queued = 0;
    uint32_t maxQueued = 0;
    uint32_t underrunMs = 0;
    uint32_t drops = 0;
    uint32_t pauses = 0;
    uint32_t resumes = 0;
    uint32_t packets = 0;
};

// Qt's stock SDL path (SdlAudioRenderer::submitAudio with the setting off), for comparison:
// common-c's receive thread puts each packet in its audio queue (bounded at 30 packets) and the
// decoder thread takes them one at a time; a packet is skipped when LiGetPendingAudioDuration()
// (= packets still waiting in that queue * packet duration) is above 30 ms, otherwise it is
// queued to SDL (after waiting while SDL holds more than 50 ms, which never happens here).
// Decoding takes far less than a millisecond, so a burst is worked through at once.
struct StockSim
{
    void advance(uint32_t ms)
    {
        for (uint32_t i = 0; i < ms; i++) {
            if (queued >= kFramesPerMs) {
                queued -= kFramesPerMs;
            }
            else {
                queued = 0;
                underrunMs++;
            }
        }
    }

    void deliver(uint32_t packetMs, uint32_t count)
    {
        uint32_t waiting = std::min(count, 30u);  // LBQ bound (overflow drops the rest)
        overflow += count - waiting;
        while (waiting > 0) {
            waiting--;  // the decoder took one; the rest is "pending"
            if (waiting * packetMs > 30) {
                drops++;
            }
            else {
                queued += packetMs * kFramesPerMs;
            }
        }
    }

    uint32_t queued = 0;
    uint32_t underrunMs = 0;
    uint32_t drops = 0;
    uint32_t overflow = 0;
};

} // namespace

class TestAdaptiveAudioBuffer : public QObject
{
    Q_OBJECT

private slots:
    void catchUp()
    {
        AdaptiveAudioBufferPolicy buffer(true, kRate);
        PcmCatchUp policy;
        float pcm[240 * 2] = {};
        auto trim = [&](uint32_t ms, uint32_t queuedMs = 35) {
            return policy.trim(pcm, 240, 2, buffer, queuedMs * kFramesPerMs, ms);
        };
        QCOMPARE(trim(0), 0u); // Priming
        QVERIFY(buffer.onPacket(960, 0, 0).resume);
        QCOMPARE(trim(0u - 2000u), 0u);
        QCOMPARE(trim(0u - 1u), 0u);
        QCOMPARE(trim(0), 96u); // Wrap, silence
        QCOMPARE(trim(79), 0u);
        QCOMPARE(trim(80, 21), 0u); // Would eat into target
        QCOMPARE(trim(90, 0), 0u); // Underrun after a cut
        QCOMPARE(trim(100), 0u);
        QCOMPARE(trim(2100), 0u);
        QCOMPARE(trim(16100), 96u);
        QCOMPARE(buffer.targetMs(), 20u);
    }

    void catchUpCrossfade()
    {
        AdaptiveAudioBufferPolicy buffer(true, kRate);
        QVERIFY(buffer.onPacket(960, 0, 0).resume);
        PcmCatchUp policy;
        float pcm[192 * 2];
        for (int i = 0; i < 192; ++i) {
            pcm[2 * i] = i < 96 ? 1.f : -1.f;
            pcm[2 * i + 1] = -pcm[2 * i];
        }
        QCOMPARE(policy.trim(pcm, 192, 2, buffer, 1920, 0), 0u);
        QCOMPARE(policy.trim(pcm, 192, 2, buffer, 1920, 2000), 0u); // Poor match
        QCOMPARE(policy.trim(pcm, 191, 2, buffer, 1920, 2080), 0u); // Too short
        QCOMPARE(policy.trim(pcm, 192, 2, buffer, 1920, 2080), 96u);
        QVERIFY(pcm[192] > 0.98f && pcm[382] < -0.98f);
        for (int i = 96; i < 192; ++i) {
            QCOMPARE(pcm[i * 2], -pcm[i * 2 + 1]);
        }
    }

    void constants()
    {
        // Same as alantian/moonlight-ios PR #1
        QCOMPARE(AdaptiveAudioBufferPolicy::kInitialTargetMs, 20u);
        QCOMPARE(AdaptiveAudioBufferPolicy::kRefillGapMs, 30u);
        QCOMPARE(AdaptiveAudioBufferPolicy::kMaxTargetMs, 180u);
        QCOMPARE(AdaptiveAudioBufferPolicy::kMaxQueuedMs, 220u);
    }

    void primesBeforePlayback_data()
    {
        QTest::addColumn<uint32_t>("packetMs");
        QTest::addColumn<uint32_t>("resumeAfter");
        QTest::newRow("5 ms packets") << 5u << 4u;
        QTest::newRow("10 ms packets") << 10u << 2u;
    }
    void primesBeforePlayback()
    {
        QFETCH(uint32_t, packetMs);
        QFETCH(uint32_t, resumeAfter);
        AdaptiveAudioBufferPolicy p(true, kRate);
        QVERIFY(p.startPaused());
        QVERIFY(p.priming());
        uint32_t queued = 0;
        for (uint32_t i = 1; i <= resumeAfter; i++) {
            AdaptiveAudioBufferPolicy::Decision d = p.onPacket(packetMs * kFramesPerMs, queued, 1000 + i * packetMs);
            QVERIFY(d.queue);
            QVERIFY(!d.pause);
            QCOMPARE(d.resume, i == resumeAfter);
            queued += packetMs * kFramesPerMs;
        }
        QVERIFY(!p.priming());
        QCOMPARE(p.targetMs(), 20u);
    }

    void steadyDeliveryNeverRefills_data()
    {
        QTest::addColumn<uint32_t>("packetMs");
        QTest::newRow("5 ms packets") << 5u;
        QTest::newRow("10 ms packets") << 10u;
    }
    void steadyDeliveryNeverRefills()
    {
        QFETCH(uint32_t, packetMs);
        Sim s(true);
        s.steady(packetMs, 10000);
        QCOMPARE(s.resumes, 1u);  // the initial priming only
        QCOMPARE(s.pauses, 0u);
        QCOMPARE(s.policy.refills(), 0u);
        QCOMPARE(s.drops, 0u);
        QCOMPARE(s.underrunMs, 0u);
        QCOMPARE(s.policy.targetMs(), 20u);
        QVERIFY(s.maxQueued <= 20 * kFramesPerMs + packetMs * kFramesPerMs);
    }

    void jitterBelowThresholdNeverRefills()
    {
        // Gaps up to 29 ms with an empty queue are ordinary jitter
        AdaptiveAudioBufferPolicy p(true, kRate);
        uint32_t now = 1000;
        for (int i = 0; i < 4; i++) {
            p.onPacket(240, i * 240, now += 5);
        }
        QVERIFY(!p.priming());
        AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, 0, now += 29);
        QCOMPARE(d.gapMs, 29u);
        QVERIFY(!d.pause);
        QVERIFY(d.queue);
        QCOMPARE(p.refills(), 0u);
        d = p.onPacket(240, 0, now += 30);
        QVERIFY(d.pause);
        QCOMPARE(p.targetMs(), 90u);  // 30 + 60
    }

    void noRefillWhileAudioIsQueued()
    {
        AdaptiveAudioBufferPolicy p(true, kRate);
        uint32_t now = 1000;
        for (int i = 0; i < 4; i++) {
            p.onPacket(240, i * 240, now += 5);
        }
        AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, 1, now += 500);
        QVERIFY(!d.pause);
        QCOMPARE(p.refills(), 0u);
        QCOMPARE(p.targetMs(), 20u);
    }

    void noRefillWhilePriming()
    {
        // Still priming: a gap with an empty queue changes nothing
        AdaptiveAudioBufferPolicy p(true, kRate);
        p.onPacket(240, 0, 1000);
        AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, 0, 1500);
        QVERIFY(!d.pause);
        QCOMPARE(p.refills(), 0u);
        QCOMPARE(p.targetMs(), 20u);
    }

    void repeatedGapsAndBursts_data()
    {
        QTest::addColumn<uint32_t>("packetMs");
        QTest::addColumn<uint32_t>("gapMs");
        QTest::addColumn<uint32_t>("target");
        // target = gap since the last packet + 60 ms; coming from steady delivery that gap is
        // gapMs plus one packet interval (later bursts are gapMs apart)
        QTest::newRow("5 ms packets, 100 ms gaps") << 5u << 100u << 165u;
        QTest::newRow("10 ms packets, 100 ms gaps") << 10u << 100u << 170u;
        QTest::newRow("5 ms packets, 60 ms gaps") << 5u << 60u << 125u;
    }
    void repeatedGapsAndBursts()
    {
        QFETCH(uint32_t, packetMs);
        QFETCH(uint32_t, gapMs);
        QFETCH(uint32_t, target);
        Sim s(true);
        s.steady(packetMs, 1000);
        QCOMPARE(s.underrunMs, 0u);

        // The first gap drains the queue: one refill to gap + 60 ms
        s.gapAndBurst(packetMs, gapMs);
        QCOMPARE(s.policy.refills(), 1u);
        QCOMPARE(s.policy.targetMs(), target);
        QVERIFY(s.underrunMs > 0);
        QVERIFY(s.underrunMs <= gapMs + packetMs);

        // Once refilled, the same gaps never drain the queue again
        while (!s.playing) {
            s.gapAndBurst(packetMs, gapMs);
        }
        uint32_t underrunAfterRefill = s.underrunMs;
        for (int i = 0; i < 50; i++) {
            s.gapAndBurst(packetMs, gapMs);
        }
        QCOMPARE(s.underrunMs, underrunAfterRefill);
        QCOMPARE(s.policy.refills(), 1u);
        QCOMPARE(s.drops, 0u);  // nothing of the bursts is discarded
        QVERIFY(s.maxQueued <= AdaptiveAudioBufferPolicy::kMaxQueuedMs * kFramesPerMs);
    }

    // Evidence that Qt has the failure mode: under the same 100 ms gap + burst pattern the stock
    // rules discard 13 of every 20 packets and the queue runs dry for ~65 ms per gap, every gap;
    // with the policy nothing is discarded and, after one refill, nothing underruns.
    void stockRulesDropBursts()
    {
        StockSim stock;
        for (int i = 0; i < 200; i++) {  // 1 s steady
            stock.deliver(5, 1);
            stock.advance(5);
        }
        QCOMPARE(stock.drops, 0u);
        QCOMPARE(stock.underrunMs, 0u);
        for (int cycle = 0; cycle < 50; cycle++) {
            stock.advance(100);
            stock.deliver(5, 20);
        }
        QCOMPARE(stock.drops, 50u * 13u);  // only the last 7 packets of each burst survive
        QCOMPARE(stock.overflow, 0u);
        QVERIFY(stock.underrunMs >= 49u * 65u);

        Sim adaptive(true);
        adaptive.steady(5, 1000);
        for (int cycle = 0; cycle < 50; cycle++) {
            adaptive.gapAndBurst(5, 100);
        }
        QCOMPARE(adaptive.drops, 0u);
        QCOMPARE(adaptive.policy.refills(), 1u);
        QVERIFY(adaptive.underrunMs <= 105u);  // the first gap only
    }

    void longStall()
    {
        Sim s(true);
        s.steady(5, 500);
        s.advance(2000);  // no packets at all for 2 s
        s.packet(5);
        QCOMPARE(s.policy.refills(), 1u);
        QCOMPARE(s.policy.targetMs(), 180u);  // min(gap, 120) + 60
        QVERIFY(!s.playing);
        uint32_t packetsBefore = s.packets;
        while (!s.playing) {
            s.packet(5);
            s.advance(5);
        }
        QCOMPARE(s.packets - packetsBefore, 35u);  // 36 packets = 180 ms incl. the first one
        uint32_t underrun = s.underrunMs;
        s.steady(5, 5000);
        QCOMPARE(s.underrunMs, underrun);
        QCOMPARE(s.policy.refills(), 1u);
    }

    void targetOnlyGrowsUpToCap()
    {
        AdaptiveAudioBufferPolicy p(true, kRate);
        uint32_t now = 1000;
        auto refillAfterGap = [&](uint32_t gap) {
            // finish priming (playback paused, so the queue only grows), then let it run dry for `gap`
            uint32_t queued = 0;
            while (p.priming()) {
                QVERIFY(queued <= AdaptiveAudioBufferPolicy::kMaxTargetMs * kFramesPerMs);
                p.onPacket(240, queued, now += 5);
                queued += 240;
            }
            p.onPacket(240, 240, now += 5);
            AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, 0, now += gap);
            QVERIFY(d.pause);
            QCOMPARE(d.gapMs, gap);
        };
        refillAfterGap(100);
        QCOMPARE(p.targetMs(), 160u);
        refillAfterGap(40);
        QCOMPARE(p.targetMs(), 160u);  // a smaller gap keeps the larger target
        refillAfterGap(110);
        QCOMPARE(p.targetMs(), 170u);
        refillAfterGap(150);
        QCOMPARE(p.targetMs(), 180u);  // gap capped at 120
        refillAfterGap(5000);
        QCOMPARE(p.targetMs(), 180u);
        QCOMPARE(p.refills(), 5u);
    }

    void queueCappedAt220ms()
    {
        AdaptiveAudioBufferPolicy p(true, kRate);
        const uint32_t cap = 220 * kFramesPerMs;
        // exactly at the cap is fine, one frame over is dropped
        AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, cap - 240, 1000);
        QVERIFY(d.queue);
        QVERIFY(d.resume);
        d = p.onPacket(240, cap - 239, 1005);
        QVERIFY(!d.queue);
        QCOMPARE(p.dropped(), 1u);

        // A huge burst while playing: the queue never exceeds 220 ms, the excess is dropped
        Sim s(true);
        s.steady(5, 1000);
        const uint32_t queuedBefore = s.queued;
        for (int i = 0; i < 80; i++) {
            s.packet(5);
        }
        QVERIFY(s.maxQueued <= cap);
        QVERIFY(s.maxQueued > cap - 5 * kFramesPerMs);
        QVERIFY(s.drops > 0);
        QCOMPARE((s.queued - queuedBefore) / (5 * kFramesPerMs) + s.drops, 80u);
    }

    void resetPerStream()
    {
        Sim s(true);
        s.steady(5, 500);
        s.advance(1000);
        s.packet(5);
        QCOMPARE(s.policy.targetMs(), 180u);
        s.policy.reset();
        QCOMPARE(s.policy.targetMs(), 20u);
        QCOMPARE(s.policy.refills(), 0u);
        QCOMPARE(s.policy.dropped(), 0u);
        QVERIFY(s.policy.priming());
        AdaptiveAudioBufferPolicy::Decision d = s.policy.onPacket(240, 0, s.now + 5000);
        QCOMPARE(d.gapMs, 0u);  // first packet of the stream
        QVERIFY(!d.pause);

        // A new renderer (new stream) starts from scratch as well
        AdaptiveAudioBufferPolicy fresh(true, kRate);
        QCOMPARE(fresh.targetMs(), 20u);
        QVERIFY(fresh.priming());
    }

    void skippedPacketsAreNotAGap()
    {
        // Muted for 2 s (packets not submitted), then unmuted: no refill, target unchanged
        Sim s(true);
        s.steady(5, 500);
        QCOMPARE(s.policy.packets(), 100u);
        s.policy.forgetLastPacket();
        s.advance(2000);
        QCOMPARE(s.queued, 0u);
        AdaptiveAudioBufferPolicy::Decision d = s.packet(5);
        QCOMPARE(d.gapMs, 0u);
        QVERIFY(!d.pause);
        QCOMPARE(s.policy.refills(), 0u);
        QCOMPARE(s.policy.targetMs(), 20u);

        // A real gap afterwards is still detected
        s.steady(5, 100);
        s.advance(100);
        QVERIFY(s.packet(5).pause);
        QCOMPARE(s.policy.targetMs(), 165u);  // gap 105 ms + 60
    }

    void clockWrap()
    {
        AdaptiveAudioBufferPolicy p(true, kRate);
        uint32_t now = 0xFFFFFF00u;
        for (int i = 0; i < 4; i++) {
            p.onPacket(240, i * 240, now += 5);
        }
        QVERIFY(!p.priming());
        AdaptiveAudioBufferPolicy::Decision d = p.onPacket(240, 0, now + 80);  // wraps past 0
        QCOMPARE(d.gapMs, 80u);
        QVERIFY(d.pause);
        QCOMPARE(p.targetMs(), 140u);
    }

    void offNeverChangesDecisions()
    {
        AdaptiveAudioBufferPolicy p(false, kRate);
        QVERIFY(!p.enabled());
        QVERIFY(!p.startPaused());
        QVERIFY(!p.priming());
        uint32_t now = 1000;
        const uint32_t queuedCases[] = { 0u, 1u, 240u, 220u * kFramesPerMs, 0xFFFFFFFFu };
        const uint32_t gaps[] = { 0u, 5u, 30u, 100u, 5000u };
        for (uint32_t queued : queuedCases) {
            for (uint32_t gap : gaps) {
                AdaptiveAudioBufferPolicy::Decision d = p.onPacket(480, queued, now += gap);
                QVERIFY(d.queue);
                QVERIFY(!d.pause);
                QVERIFY(!d.resume);
                QCOMPARE(d.gapMs, 0u);
            }
        }
        QCOMPARE(p.targetMs(), 20u);
        QCOMPARE(p.refills(), 0u);
        QCOMPARE(p.dropped(), 0u);

        // Same bursty schedule as above: everything queued, playback never paused
        Sim s(false);
        QVERIFY(s.playing);
        s.steady(5, 1000);
        for (int i = 0; i < 20; i++) {
            s.gapAndBurst(5, 100);
        }
        QCOMPARE(s.pauses, 0u);
        QCOMPARE(s.resumes, 0u);
        QCOMPARE(s.drops, 0u);
    }
};

QTEST_GUILESS_MAIN(TestAdaptiveAudioBuffer)
#include "tst_adaptiveaudiobuffer.moc"
