#include "adaptiveaudiobuffer.h"

#include <algorithm>
#include <cmath>

AdaptiveAudioBufferPolicy::AdaptiveAudioBufferPolicy(bool enabled, uint32_t sampleRate)
    : m_Enabled(enabled),
      m_SampleRate(sampleRate)
{
    reset();
}

void AdaptiveAudioBufferPolicy::reset()
{
    m_Priming = m_Enabled;
    m_HaveLastPacket = false;
    m_LastPacketMs = 0;
    m_TargetMs = kInitialTargetMs;
    m_Refills = 0;
    m_Dropped = 0;
    m_Packets = 0;
}

uint32_t AdaptiveAudioBufferPolicy::msToFrames(uint32_t ms) const
{
    return (uint32_t)((uint64_t)m_SampleRate * ms / 1000);
}

AdaptiveAudioBufferPolicy::Decision
AdaptiveAudioBufferPolicy::onPacket(uint32_t packetFrames, uint32_t queuedFrames, uint32_t nowMs)
{
    Decision d;

    if (!m_Enabled) {
        return d;
    }

    m_Packets++;

    // Unsigned subtraction: correct across a wrap of the millisecond clock
    d.gapMs = m_HaveLastPacket ? nowMs - m_LastPacketMs : 0;
    m_LastPacketMs = nowMs;
    m_HaveLastPacket = true;

    if (!m_Priming && queuedFrames == 0 && d.gapMs >= kRefillGapMs) {
        // The queue ran dry during a delivery gap: refill before playing again, keeping
        // kGapMarginMs beyond the observed gap for variation between bursts.
        m_TargetMs = std::max(m_TargetMs, std::min(d.gapMs, kGapCapMs) + kGapMarginMs);
        m_Priming = true;
        m_Refills++;
        d.pause = true;
    }

    if ((uint64_t)queuedFrames + packetFrames > msToFrames(kMaxQueuedMs)) {
        d.queue = false;
        m_Dropped++;
        return d;
    }

    if (m_Priming && (uint64_t)queuedFrames + packetFrames >= msToFrames(m_TargetMs)) {
        m_Priming = false;
        d.resume = true;
    }

    return d;
}

uint32_t PcmCatchUp::trim(float* pcm, uint32_t frames, uint32_t channels,
                          const AdaptiveAudioBufferPolicy& buffer, uint32_t queued, uint32_t nowMs)
{
    if (!buffer.enabled() || !channels || m_WindowMs > 130000) return 0;

    const uint32_t rate = buffer.sampleRate();
    const uint32_t fade = rate * 2 / 1000;
    const uint32_t target = rate * buffer.targetMs() / 1000;
    const uint32_t excess = queued > target ? queued - target : 0;
    if (!fade || buffer.priming() || !queued || excess < (m_Budget ? fade : rate / 100)) {
        // After an underrun, require a longer stable interval before trying again.
        if (!queued && m_CutSinceDry) {
            m_WindowMs *= 8;
            m_CutSinceDry = false;
        }
        m_Tracking = false;
        m_Budget = 0;
        return 0;
    }
    if (!m_Tracking) {
        m_Tracking = true;
        m_HighSinceMs = nowMs;
        m_Lowest = excess;
    }
    m_Lowest = (std::min)(m_Lowest, excess);
    if (!m_Budget) {
        if (nowMs - m_HighSinceMs < m_WindowMs) return 0;
        m_Budget = m_Lowest;
        m_LastCutMs = nowMs - 80;
    }
    if (nowMs - m_LastCutMs < 80 || frames < 2 * fade) return 0;
    const uint32_t longest = (std::min)({rate * 5 / 1000, frames - fade, m_Budget, excess});
    if (longest < fade) return 0;

    // Match the Android and iPad silence threshold in normalized Float32 units.
    constexpr double unit = 1.0 / (32768.0 * 32768.0);
    const uint32_t span = fade * channels;
    double start = 0;
    for (uint32_t i = 0; i < span; ++i) start += double(pcm[i]) * pcm[i];
    double similarity = -2;
    uint32_t best = fade;
    for (uint32_t lag = fade; lag <= longest; lag += 2) {
        double both = 0, later = 0;
        for (uint32_t i = 0; i < span; ++i) {
            const double b = pcm[lag * channels + i];
            both += pcm[i] * b;
            later += b * b;
        }
        const double score = (std::max)(start, later) < 10000.0 * unit * span ? 1 :
            both / std::sqrt((std::max)(unit, start) * (std::max)(unit, later));
        if (score > similarity) {
            best = lag;
            similarity = score;
        }
    }
    if (similarity < 0.7 && nowMs - m_LastCutMs < 160) return 0;

    float* out = pcm + best * channels;
    for (uint32_t frame = 0; frame < fade; ++frame) {
        const double mix = (frame + 0.5) / fade;
        for (uint32_t ch = 0; ch < channels; ++ch) {
            const uint32_t i = frame * channels + ch;
            out[i] = float(pcm[i] * (1 - mix) + out[i] * mix);
        }
    }
    m_Budget -= best;
    if (m_Budget < fade) {
        m_Budget = 0;
        m_Tracking = false;
    }
    m_LastCutMs = nowMs;
    m_CutSinceDry = true;
    return best;
}
