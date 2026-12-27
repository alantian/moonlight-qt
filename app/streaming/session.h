#pragma once

#include <QMap>
#include <QSemaphore>
#include <atomic>
#include <QQuickWindow>

#include <Limelight.h>
#include <opus_multistream.h>
#include "backend/nvcomputer.h"
#include "settings/streamingpreferences.h"
#include "input/input.h"
#include "video/decoder.h"
#include "audio/renderers/renderer.h"
#include "video/overlaymanager.h"
#include "hostruntimecontrol.h"
#include "video/clientpacingwarning.h"
#include "diagnostics/diagnosticcapture.h"
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
#include "video/ffmpeg-renderers/macdisplaytiming.h"
#endif

class SupportedVideoFormatList : public QList<int>
{
public:
    operator int() const
    {
        int value = 0;

        for (const int v : *this) {
            value |= v;
        }

        return value;
    }

    void
    removeByMask(int mask)
    {
        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                this->removeAt(i);
            }
            else {
                i++;
            }
        }
    }

    void
    deprioritizeByMask(int mask)
    {
        QList<int> deprioritizedList;

        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                deprioritizedList.append(this->takeAt(i));
            }
            else {
                i++;
            }
        }

        this->append(std::move(deprioritizedList));
    }

    int maskByServerCodecModes(int serverCodecModes)
    {
        int mask = 0;

        const QMap<int, int> mapping = {
            {SCM_H264, VIDEO_FORMAT_H264},
            {SCM_H264_HIGH8_444, VIDEO_FORMAT_H264_HIGH8_444},
            {SCM_HEVC, VIDEO_FORMAT_H265},
            {SCM_HEVC_MAIN10, VIDEO_FORMAT_H265_MAIN10},
            {SCM_HEVC_REXT8_444, VIDEO_FORMAT_H265_REXT8_444},
            {SCM_HEVC_REXT10_444, VIDEO_FORMAT_H265_REXT10_444},
            {SCM_AV1_MAIN8, VIDEO_FORMAT_AV1_MAIN8},
            {SCM_AV1_MAIN10, VIDEO_FORMAT_AV1_MAIN10},
            {SCM_AV1_HIGH8_444, VIDEO_FORMAT_AV1_HIGH8_444},
            {SCM_AV1_HIGH10_444, VIDEO_FORMAT_AV1_HIGH10_444},
            {SCM_PYROWAVE, VIDEO_FORMAT_PYROWAVE},
            {SCM_PYROWAVE_444, VIDEO_FORMAT_PYROWAVE_444},
            {SCM_PYROWAVE_HDR10, VIDEO_FORMAT_PYROWAVE_HDR10},
            {SCM_PYROWAVE_HDR10_444, VIDEO_FORMAT_PYROWAVE_HDR10_444},
        };

        for (QMap<int, int>::const_iterator it = mapping.cbegin(); it != mapping.cend(); ++it) {
            if (serverCodecModes & it.key()) {
                mask |= it.value();
                serverCodecModes &= ~it.key();
            }
        }

        // Make sure nobody forgets to update this for new SCM values
        SDL_assert(serverCodecModes == 0);

        int val = *this;
        return val & mask;
    }
};

class ReconnectBudget;

class Session : public QObject
{
    Q_OBJECT

    friend class SdlInputHandler;
    friend class DeferredSessionCleanupTask;
    friend class AsyncConnectionStartThread;

public:
    explicit Session(QSharedPointer<NvComputer> computer, NvApp& app, StreamingPreferences *preferences = nullptr);
    virtual ~Session();

    // decoderMaxResolution: SystemProperties.maximumResolution (empty = unknown),
    // the cap for a resolution taken from the display ("Match the display").
    Q_INVOKABLE bool initialize(QQuickWindow* qtWindow, QSize decoderMaxResolution = QSize());
    Q_INVOKABLE void start();
    Q_INVOKABLE void interrupt();
    Q_PROPERTY(QStringList launchWarnings MEMBER m_LaunchWarnings NOTIFY launchWarningsChanged);

    static
    void getDecoderInfo(SDL_Window* window,
                        bool& isHardwareAccelerated, bool& isFullScreenOnly,
                        bool& isHdrSupported, QSize& maxResolution);

    static Session* get()
    {
        return s_ActiveSession;
    }

    // True while a stream is running in this process or in another Moonlight
    // instance of the same user (each OS-launched moonlight:// link runs in a
    // new process, so the check has to see other instances too).
    static bool isStreamActiveInAnyInstance();

    // Pull renderers receive decode units without drSubmitDecodeUnit(), so
    // they report the first one here. Auto-reconnect depends on it.
    static void markVideoReceived()
    {
        if (s_ActiveSession != nullptr) {
            s_ActiveSession->m_HasReceivedVideo = true;
        }
    }

    Overlay::OverlayManager& getOverlayManager()
    {
        return m_OverlayManager;
    }

    bool connectionWarningsEnabled() const { return m_Preferences->connectionWarnings; }
    bool clientPacingWarningsEnabled() const { return m_Preferences->connectionWarnings && !m_Preferences->hideVrrBufferWarnings; }
    bool pyroWaveHoldLastFrameEnabled() const { return m_Preferences->pyroWaveHoldLastFrame; }
    bool pyroWaveGpuBoostEnabled() const { return m_Preferences->pyroWaveGpuBoost; }
    ClientPacingWarning& clientPacingWarning() { return m_ClientPacingWarning; }
    bool hevcPacingAlternative() const { return m_HevcPacingAlternative; }

    int streamColorRange() const
    {
        return m_StreamConfig.colorRange;
    }

    QString vrrCalibrationContext() const;
    // Debug mode: one-line summary of the negotiated stream and display state
    void logDebugStreamSummary();

    void flushWindowEvents();

    // Vibeshine remote-session join (the host app belongs to another client)
    bool isHostControlSession() const
    {
        return m_App.isHostControl();
    }

    // Vibeshine in-stream host controls (null outside of the streaming loop)
    HostRuntimeControl* getHostRuntimeControl()
    {
        return m_HostRuntimeControl.load();
    }

    void setShouldExit(bool quitHostApp = false);

    // Ends the stream from the video decoder thread with a message for the
    // user (only the first call is shown).
    void stopWithVideoError(const QString& message);

    // The PyroWave decoder found the size the host really streams. Records it
    // for this host and logs what that means for the configured bitrate.
    void notePyroWaveStreamSize(int width, int height, bool chroma444, bool hdr);

    // Bitrate the stream runs at: the standard-codec fallback when PyroWave was
    // offered alongside a standard codec but the host negotiated the latter.
    int negotiatedBitrateKbps() const;

    // In-stream resolution / frame rate change (stream menu, Vibeshine hosts):
    // reconnects (/resume) with the new values. Only this stream changes, not the
    // saved settings. Main thread; applied from the event loop.
    void requestStreamSettingsChange(int width, int height, int fps);
    int streamWidth() const { return m_StreamConfig.width; }
    int streamHeight() const { return m_StreamConfig.height; }
    int streamFps() const { return m_StreamConfig.fps; }
    // Native size and refresh rate of the stream window's display (0 if unknown)
    QSize nativeDisplaySize();
    int displayRefreshRate();

signals:
    void stageStarting(QString stage);

    void stageFailed(QString stage, int errorCode, QString failingPorts, QString hint);

    void connectionStarted();

    void displayLaunchError(QString text);

    void quitStarting();

    void sessionFinished(int portTestResult);

    void launchWarningsChanged();

private:
    void exec();

    bool startConnectionAsync(const ReconnectBudget* budget);

    // Attempt to silently re-establish a streaming session after an
    // unexpected network interruption, or (settingsChange) to apply new stream
    // settings from the stream menu. Returns true if streaming resumed.
    bool tryReconnect(bool settingsChange = false);

    // True if the host answers /serverinfo (authenticated) with no running game:
    // a -1 disconnect was then the game exiting on the host, not a broken link.
    bool hostHasNoRunningGame();
    // Applies m_PendingStream* to the stream config (see requestStreamSettingsChange)
    void applyPendingStreamSettings();
    void renderReconnectOverlay(const QString& text);
    void destroyReconnectOverlay();

    // Fresh remote input AES key/IV (per session and per reconnect attempt)
    void regenerateRemoteInputKey();

    // Emit the appropriate error dialog for a connection termination code.
    void displayTerminationError(int errorCode);
    void handleConnectionTerminated(int errorCode);

    void dispatchDeferredCleanup();


    bool validateLaunch(SDL_Window* testWindow);
    void applyAutoPyroWaveBitrate(int packetSize, bool yuv444, bool hdr);

    // Upstream's SCM_MASK_10BIT/SCM_MASK_YUV444 exclude PyroWave because its
    // bits are ambiguous with upstream codecs. Include them only while PyroWave
    // is still a candidate for a host that unambiguously advertises it.
    int pyroWaveScmMask(int scmBits) const
    {
        return (m_Computer->isPyroWaveAdvertised() &&
                (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE)) ? scmBits : 0;
    }

    void emitLaunchWarning(QString text);

    bool pyroWaveDecodable(SDL_Window* testWindow);

    bool populateDecoderProperties(SDL_Window* window, int frameRate, bool probeMacUltraLowLatency = false);

    void snapshotPresentationSettings(SDL_Window* window);

#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    void qualifyMacUltraLowLatencyVrr();
    bool invalidateMacUltraLowLatencyVrrIfDisplayChanged();
#endif

    IAudioRenderer* createAudioRenderer(const POPUS_MULTISTREAM_CONFIGURATION opusConfig);

    bool initializeAudioRenderer();

    bool testAudio(int audioConfiguration);

    int getAudioRendererCapabilities(int audioConfiguration);

    int getWindowDimensions(int desiredWidth, int desiredHeight, bool onlyPixelPerfect,
                            int& x, int& y,
                            int& width, int& height);
    SDL_Window* createStreamWindow(int x, int y, int width, int height, Uint32 flags);

    void toggleFullscreen();

    void notifyMouseEmulationMode(bool enabled);

    void updateOptimalWindowDisplayMode();

    enum class DecoderAvailability {
        None,
        Software,
        Hardware
    };

    static
    DecoderAvailability getDecoderAvailability(SDL_Window* window,
                                               StreamingPreferences::VideoDecoderSelection vds,
                                               int videoFormat, int width, int height, int frameRate);

    static
    bool chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                       StreamingPreferences::RendererSelection renderer,
                       SDL_Window* window, int videoFormat, int width, int height,
                       int frameRate, bool enableVsync, bool enableFramePacing,
                       bool testOnly, IVideoDecoder*& chosenDecoder,
                       bool enableVrr = false, bool preferVrrRenderer = false,
                       int vrrDisplayRefreshHz = 0,
                       bool* effectiveVrr = nullptr, bool smoothVrrFrameTiming = true,
                       bool gamescopeMailbox = false, int vrrLatencyMode = 0,
                       bool gamescopeRepaint = false,
                       VrrTimingOptions vrrTimingOptions = {}, bool ultraLowLatencyVrr = false,
                       bool enableVideoSuperResolution = false,
                       bool fractionalVsync = false);

    static
    void clStageStarting(int stage);

    static
    void clStageFailed(int stage, int errorCode);

    static
    void clConnectionTerminated(int errorCode);

    static
    void clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor);

    static
    void clConnectionStatusUpdate(int connectionStatus);

    static
    void clSetHdrMode(bool enabled);

    static
    void clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    static
    void clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    static
    void clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    static
    void clSetAdaptiveTriggers(uint16_t controllerNumber, uint8_t eventFlags, uint8_t typeLeft, uint8_t typeRight, uint8_t *left, uint8_t *right);

    static
    int arInit(int audioConfiguration,
               const POPUS_MULTISTREAM_CONFIGURATION opusConfig,
               void* arContext, int arFlags);

    static
    void arCleanup();

    static
    void arDecodeAndPlaySample(char* sampleData, int sampleLength);

    static
    int drSetup(int videoFormat, int width, int height, int frameRate, void*, int);

    static
    void drCleanup();

    static
    int drSubmitDecodeUnit(PDECODE_UNIT du);

    struct PresentationSettings {
        bool effectiveVsync = false;
        bool enableFramePacing = false;
        bool enableVrr = false;
        bool ultraLowLatencyVrr = false;
        int vrrLatencyMode = 0;
        VrrTimingOptions vrrTimingOptions;
        bool gamescopeMailbox = false;
        bool gamescopeRepaint = false;
        bool smoothVrrFrameTiming = true;
        bool videoSuperResolution = false;
        bool fractionalVsync = false;
        int refreshRate = 0;
        StreamingPreferences::WindowMode effectiveWindowMode = StreamingPreferences::WM_WINDOWED;
        StreamingPreferences::VideoDecoderSelection decoderSelection = StreamingPreferences::VDS_AUTO;
        StreamingPreferences::RendererSelection rendererSelection = StreamingPreferences::RS_AUTO;
    };

    StreamingPreferences* m_Preferences;
    ClientPacingWarning m_ClientPacingWarning;
    PresentationSettings m_PresentationSettings;
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    MacDisplayTiming m_MacUltraLowLatencyTarget;
#endif
    std::unique_ptr<DiagnosticCapture> m_DiagnosticCapture;
    bool m_IsFullScreen;
    bool m_HevcPacingAlternative = false;
    bool m_PyroWaveSdrFallback = false; // HDR on, but only 8-bit PyroWave decodes: SDR stream
    SupportedVideoFormatList m_SupportedVideoFormats; // Sorted in order of descending priority
    STREAM_CONFIGURATION m_StreamConfig;
    DECODER_RENDERER_CALLBACKS m_VideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_AudioCallbacks;
    QSharedPointer<NvComputer> m_Computer;
    NvApp m_App;
    SDL_Window* m_Window;
    IVideoDecoder* m_VideoDecoder;
    SDL_mutex* m_DecoderLock;
    std::atomic_bool m_AudioMuted;
    Uint32 m_FullScreenFlag;
    QQuickWindow* m_QtWindow;

    // Stream mode chosen at launch: the saved width/height/fps, or the
    // display's with "Match the display" (resolveLaunchDisplayMode()).
    void resolveLaunchDisplayMode(const QSize& decoderMaxResolution);
    int m_LaunchWidth = 0;
    int m_LaunchHeight = 0;
    int m_LaunchFps = 0;
    bool m_UnexpectedTermination;
    int m_TerminationErrorCode;
    SdlInputHandler* m_InputHandler;
    int m_MouseEmulationRefCount;
    int m_FlushingWindowEventsRef;
    QStringList m_LaunchWarnings;
    int m_VirtualDisplayRequest;
    int m_VirtualDisplayScaleFactor;
    QString m_HostLaunchWarning;
    std::atomic_bool m_ShouldExit;

    // Graceful reconnect state
    bool m_PendingUnexpectedDisconnect = false; // -1 held until cleanup asks the host for its current game
    std::atomic_bool m_ConnectionInterrupted; // set by clConnectionTerminated for recoverable errors
    // Error dialogs are suppressed while not Inactive. Terminated: the attempt's
    // connection ended before tryReconnect() accepted it.
    enum class ReconnectState
    {
        Inactive,
        Attempt,
        Terminated
    };
    // Callback threads must never dereference a Session during teardown.
    inline static std::atomic<ReconnectState> m_ReconnectState{ ReconnectState::Inactive };
    bool isReconnecting() const { return m_ReconnectState.load() != ReconnectState::Inactive; }
    bool m_Reconnecting;                 // forces /resume while tryReconnect() runs
    SDL_Renderer* m_ReconnectRenderer;   // temporary renderer for the reconnect overlay
    bool m_ReconnectRendererFailed;
    QByteArray m_ReconnectFontData;
    // True after the first decode unit of the current connection. Set on the
    // decoder thread (push or pull renderer), read on the connection thread.
    std::atomic<bool> m_HasReceivedVideo;
    std::atomic<bool> m_VideoErrorReported {false};
    int m_LastTerminationErrorCode;      // stored to show final error if reconnect gives up
    // In-stream resolution / frame rate change waiting for the event loop
    bool m_StreamSettingsChangePending;
    bool m_StreamSettingsChangeCancelled; // the user cancelled its reconnect
    int m_PendingStreamWidth;
    int m_PendingStreamHeight;
    int m_PendingStreamFps;

    bool m_AsyncConnectionSuccess;
    int m_PortTestResults;

    int m_ActiveVideoFormat;
    int m_ActiveVideoWidth;
    int m_ActiveVideoHeight;
    int m_ActiveVideoFrameRate;

    OpusMSDecoder* m_OpusDecoder;
    IAudioRenderer* m_AudioRenderer;
    OPUS_MULTISTREAM_CONFIGURATION m_ActiveAudioConfig;
    OPUS_MULTISTREAM_CONFIGURATION m_OriginalAudioConfig;
    int m_AudioSampleCount;
    Uint32 m_DropAudioEndTime;

    Overlay::OverlayManager m_OverlayManager;
    std::atomic<HostRuntimeControl*> m_HostRuntimeControl;

    static CONNECTION_LISTENER_CALLBACKS k_ConnCallbacks;
    static Session* s_ActiveSession;
    static QSemaphore s_ActiveSessionSemaphore;
};
