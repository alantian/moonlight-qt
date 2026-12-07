#include "adaptiveaudiobuffer.h"

#include <algorithm>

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
