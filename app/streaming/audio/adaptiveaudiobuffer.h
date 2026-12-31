#pragma once

#include <cstdint>

// Opt-in audio jitter buffer for bursty packet delivery ("Adaptive audio buffer").
//
// Over Wi-Fi, 5 ms audio packets sometimes arrive in bursts after gaps of about 100 ms.
// With the stock rules the playback queue drains during the gap (crackle) and, when the
// burst arrives, "skip the packet while more than 30 ms are pending" discards most of it.
// This policy instead:
//  - primes kInitialTargetMs of audio before starting playback;
//  - when the queue is empty and the next packet arrives >= kRefillGapMs after the previous
//    one, pauses playback and refills to min(gap, kGapCapMs) + kGapMarginMs before resuming
//    (the target only grows, up to kMaxTargetMs, and starts over for each stream);
//  - drops a packet that would push the queue above kMaxQueuedMs, bounding the delay.
// The caller then bypasses the stock 30 ms pending rule and the SDL queue backpressure wait.
//
// Same algorithm and constants as alantian/moonlight-ios PR #1 (Aixile), where it is used
// on iPad. Pure arithmetic (no SDL / Qt), so it is unit-tested in tests/adaptiveaudiobuffer.
class AdaptiveAudioBufferPolicy
{
public:
    static constexpr uint32_t kInitialTargetMs = 20;
    static constexpr uint32_t kRefillGapMs = 30;
    static constexpr uint32_t kGapCapMs = 120;
    static constexpr uint32_t kGapMarginMs = 60;
    static constexpr uint32_t kMaxTargetMs = kGapCapMs + kGapMarginMs; // 180
    static constexpr uint32_t kMaxQueuedMs = 220;

    struct Decision {
        bool queue = true;      // false: drop this packet (queue would exceed kMaxQueuedMs)
        bool pause = false;     // pause playback before queueing: a refill starts with this packet
        bool resume = false;    // resume playback after queueing: the target is reached
        uint32_t gapMs = 0;     // time since the previous packet (0 for the first one)
    };

    // sampleRate: audio frames (samples per channel) per second. Disabled = the stock path is
    // used; onPacket() then always answers "queue" and never pauses.
    AdaptiveAudioBufferPolicy(bool enabled, uint32_t sampleRate);

    bool enabled() const { return m_Enabled; }

    // Playback must be started paused (priming) when the policy is enabled.
    bool startPaused() const { return m_Enabled; }

    // packetFrames: decoded frames of this packet. queuedFrames: frames already waiting in
    // the playback queue (not yet handed to the device). nowMs: a millisecond clock (wraps).
    Decision onPacket(uint32_t packetFrames, uint32_t queuedFrames, uint32_t nowMs);

    // Start of a new stream: back to priming kInitialTargetMs.
    void reset();

    // The caller skipped packets on purpose (e.g. muted while the window is in the
    // background): the next packet's distance to the last one is not a delivery gap.
    void forgetLastPacket() { m_HaveLastPacket = false; }

    uint32_t targetMs() const { return m_TargetMs; }
    uint32_t sampleRate() const { return m_SampleRate; }
    bool priming() const { return m_Priming; }
    uint32_t refills() const { return m_Refills; }
    uint32_t dropped() const { return m_Dropped; }
    uint32_t packets() const { return m_Packets; }

private:
    uint32_t msToFrames(uint32_t ms) const;

    bool m_Enabled;
    uint32_t m_SampleRate;
    bool m_Priming;
    bool m_HaveLastPacket;
    uint32_t m_LastPacketMs;
    uint32_t m_TargetMs;
    uint32_t m_Refills;
    uint32_t m_Dropped;
    uint32_t m_Packets;
};

// Audio-thread state for optional catch-up. A packet is interleaved Float32 PCM.
// Crossfade at a shared lag across channels and return how many frames to skip.
class PcmCatchUp
{
public:
    uint32_t trim(float* pcm, uint32_t frames, uint32_t channels,
                  const AdaptiveAudioBufferPolicy& buffer, uint32_t queued, uint32_t nowMs);

private:
    uint32_t m_WindowMs = 2000;
    uint32_t m_HighSinceMs = 0;
    uint32_t m_LastCutMs = 0;
    uint32_t m_Lowest = 0;
    uint32_t m_Budget = 0;
    bool m_Tracking = false;
    bool m_CutSinceDry = false;
};
