#include "sdl.h"

#include <Limelight.h>

SdlAudioRenderer::SdlAudioRenderer(bool adaptiveBuffer, bool audioCatchUp)
    : m_AdaptiveBufferRequested(adaptiveBuffer),
      m_AdaptiveBuffer(false, 0),
      m_CatchUpEnabled(adaptiveBuffer && audioCatchUp),
      m_BytesPerAudioFrame(0),
      m_AudioDevice(0),
      m_AudioBuffer(nullptr)
{
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s",
                     SDL_GetError());
        SDL_assert(SDL_WasInit(SDL_INIT_AUDIO));
    }
}

bool SdlAudioRenderer::prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig)
{
    SDL_AudioSpec want, have;

    SDL_zero(want);
    want.freq = opusConfig->sampleRate;
    want.format = AUDIO_F32SYS;
    want.channels = opusConfig->channelCount;

    // On PulseAudio systems, setting a value too small can cause underruns for other
    // applications sharing this output device. We impose a floor of 480 samples (10 ms)
    // to mitigate this issue. Otherwise, we will buffer up to 3 frames of audio which
    // is 15 ms at regular 5 ms frames and 30 ms at 10 ms frames for slow connections.
    // The buffering helps avoid audio underruns due to network jitter.
    want.samples = SDL_max(480, opusConfig->samplesPerFrame * 3);

    m_FrameDurationMs = opusConfig->samplesPerFrame / (opusConfig->sampleRate / 1000);
    m_FrameSize = opusConfig->samplesPerFrame *
                  opusConfig->channelCount *
                  getAudioBufferSampleSize();

    m_AudioDevice = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (m_AudioDevice == 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to open audio device: %s",
                     SDL_GetError());
        return false;
    }

    m_AudioBuffer = SDL_malloc(m_FrameSize);
    if (m_AudioBuffer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to allocate audio buffer");
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Desired audio buffer: %u samples (%u bytes)",
                want.samples,
                want.samples * want.channels * getAudioBufferSampleSize());

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Obtained audio buffer: %u samples (%u bytes)",
                have.samples,
                have.size);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "SDL audio driver: %s",
                SDL_GetCurrentAudioDriver());

    if (m_AdaptiveBufferRequested) {
        m_AdaptiveBuffer = AdaptiveAudioBufferPolicy(true, opusConfig->sampleRate);
        m_BytesPerAudioFrame = opusConfig->channelCount * getAudioBufferSampleSize();
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Adaptive audio buffer enabled: priming %u ms before playback",
                    m_AdaptiveBuffer.targetMs());
    }

    // Start playback (the adaptive buffer starts it once its first target is queued)
    if (!m_AdaptiveBuffer.startPaused()) {
        SDL_PauseAudioDevice(m_AudioDevice, 0);
    }

    return true;
}

SdlAudioRenderer::~SdlAudioRenderer()
{
    // packets() == 0: e.g. Session::testAudio()'s probe instance, nothing to summarize
    if (m_AdaptiveBuffer.enabled() && m_AdaptiveBuffer.packets() > 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Adaptive audio buffer: %u refills, final target %u ms, %u packets dropped over the %u ms cap",
                    m_AdaptiveBuffer.refills(),
                    m_AdaptiveBuffer.targetMs(),
                    m_AdaptiveBuffer.dropped(),
                    AdaptiveAudioBufferPolicy::kMaxQueuedMs);
    }

    if (m_AudioDevice != 0) {
        // Stop playback
        SDL_PauseAudioDevice(m_AudioDevice, 1);
        SDL_CloseAudioDevice(m_AudioDevice);
    }

    if (m_AudioBuffer != nullptr) {
        SDL_free(m_AudioBuffer);
    }

    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));
}

void* SdlAudioRenderer::getAudioBuffer(int*)
{
    return m_AudioBuffer;
}

bool SdlAudioRenderer::submitAudio(int bytesWritten)
{
    if (bytesWritten == 0) {
        // Nothing to do
        return true;
    }

    if (m_AdaptiveBuffer.enabled()) {
        return submitAudioAdaptive(bytesWritten);
    }

    // Don't queue if there's already more than 30 ms of audio data waiting
    // in Moonlight's audio queue.
    if (LiGetPendingAudioDuration() > 30) {
        return true;
    }

    // Provide backpressure on the queue to ensure too many frames don't build up
    // in SDL's audio queue, but don't wait forever to avoid a deadlock if the
    // audio device fails.
    for (int i = 0; i < 100; i++) {
        // Our device may enter a permanent error status upon removal, so we need
        // to recreate the audio device to pick up the new default audio device.
        if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
            return false;
        }

        // Only queue more samples where there is 50 ms or less in SDL's queue
        if (SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs <= 50) {
            break;
        }

        SDL_Delay(1);
    }

    if (SDL_QueueAudio(m_AudioDevice, m_AudioBuffer, bytesWritten) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
        return false;
    }

    return true;
}

void SdlAudioRenderer::audioSampleSkipped()
{
    // Muted (e.g. mute on focus loss): without this, the first packet after unmuting would
    // look like a long delivery gap and raise the buffer target to its maximum for the stream
    m_AdaptiveBuffer.forgetLastPacket();
    m_CatchUp = PcmCatchUp{};
}

// "Adaptive audio buffer": replaces the 30 ms pending rule and the 50 ms backpressure wait
// above with AdaptiveAudioBufferPolicy (prime, refill after a delivery gap, 220 ms cap).
bool SdlAudioRenderer::submitAudioAdaptive(int bytesWritten)
{
    // Our device may enter a permanent error status upon removal, so we need
    // to recreate the audio device to pick up the new default audio device.
    if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
        return false;
    }

    const Uint32 frames = bytesWritten / m_BytesPerAudioFrame;
    const Uint32 queued = SDL_GetQueuedAudioSize(m_AudioDevice) / m_BytesPerAudioFrame;
    const Uint32 nowMs = SDL_GetTicks();
    const auto decision = m_AdaptiveBuffer.onPacket(frames, queued, nowMs);

    if (decision.pause) {
        SDL_PauseAudioDevice(m_AudioDevice, 1);
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                     "Adaptive audio buffer refill: gap %u ms, target %u ms",
                     decision.gapMs,
                     m_AdaptiveBuffer.targetMs());
    }

    if (!decision.queue) {
        return true;
    }

    float* pcm = static_cast<float*>(m_AudioBuffer);
    if (m_CatchUpEnabled && !decision.resume) {
        const Uint32 channels = m_BytesPerAudioFrame / sizeof(float);
        const Uint32 skipped = m_CatchUp.trim(pcm, frames, channels, m_AdaptiveBuffer, queued, nowMs);
        pcm += skipped * channels;
        bytesWritten -= skipped * m_BytesPerAudioFrame;
        if (skipped) {
            SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION, "Audio catch-up: trimmed %u frames", skipped);
        }
    }
    if (SDL_QueueAudio(m_AudioDevice, pcm, bytesWritten) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
        return false;
    }

    if (decision.resume) {
        SDL_PauseAudioDevice(m_AudioDevice, 0);
        SDL_LogDebug(SDL_LOG_CATEGORY_APPLICATION,
                     "Adaptive audio buffer playing: %u ms queued (target %u ms)",
                     (SDL_GetQueuedAudioSize(m_AudioDevice) / m_BytesPerAudioFrame) * 1000 / m_AdaptiveBuffer.sampleRate(),
                     m_AdaptiveBuffer.targetMs());
    }

    return true;
}

IAudioRenderer::AudioFormat SdlAudioRenderer::getAudioBufferFormat()
{
    return AudioFormat::Float32NE;
}
