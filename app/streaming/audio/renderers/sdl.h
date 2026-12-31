#pragma once

#include "renderer.h"
#include "../adaptiveaudiobuffer.h"
#include "SDL_compat.h"

class SdlAudioRenderer : public IAudioRenderer
{
public:
    // adaptiveBuffer: the opt-in "Adaptive audio buffer" (AdaptiveAudioBufferPolicy)
    explicit SdlAudioRenderer(bool adaptiveBuffer = false, bool audioCatchUp = false);

    virtual ~SdlAudioRenderer();

    virtual bool prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig);

    virtual void* getAudioBuffer(int* size);

    virtual bool submitAudio(int bytesWritten);

    virtual void audioSampleSkipped();

    virtual AudioFormat getAudioBufferFormat();

private:
    bool submitAudioAdaptive(int bytesWritten);

    bool m_AdaptiveBufferRequested;
    AdaptiveAudioBufferPolicy m_AdaptiveBuffer;
    bool m_CatchUpEnabled;
    PcmCatchUp m_CatchUp;
    Uint32 m_BytesPerAudioFrame;
    SDL_AudioDeviceID m_AudioDevice;
    void* m_AudioBuffer;
    Uint32 m_FrameSize;
    Uint32 m_FrameDurationMs;
};
