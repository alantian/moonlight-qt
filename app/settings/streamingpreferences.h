#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QVariantList>
#include <QSize>
#include "vrrtimingoptions.h"
#include "pyrowavebandwidth.h"

class StreamingPreferences : public QObject
{
    Q_OBJECT

public:
    static StreamingPreferences* get(QQmlEngine *qmlEngine = nullptr);

    Q_INVOKABLE static int
    getDefaultBitrate(int width, int height, int fps, bool yuv444);

    // PyroWave needs roughly an order of magnitude more bandwidth than the
    // other codecs; see docs/pyrowave-protocol.md. The bitrate is the total
    // wire budget: the author's image recommendation plus critical FEC,
    // packet headers, audio and control, never below the 200 Mbps floor.
    Q_INVOKABLE static int
    getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr);
    // Same, for a host's advertised FEC budget and the route's packet size.
    static int
    getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr,
                              const pyrowave::bandwidth::transport_t& transport);

    Q_INVOKABLE void save();

    void reload();
    Q_INVOKABLE void applyVrrPreset(int mode);
    int vrrBufferPerMille() const { return m_VrrTimingOptions.bufferPerMille; }
    int vrrTargetHundredths() const { return m_VrrTimingOptions.targetHundredths; }
    int vrrHistorySeconds() const { return m_VrrTimingOptions.historySeconds; }
    void setVrrBufferPerMille(int value);
    void setVrrTargetHundredths(int value);
    void setVrrHistorySeconds(int value);
    int vrrToleranceUs() const { return m_VrrTimingOptions.toleranceUs; }
    void setVrrToleranceUs(int value);
    VrrTimingOptions vrrTimingOptions() const { return m_VrrTimingOptions; }

    enum AudioConfig
    {
        AC_STEREO,
        AC_51_SURROUND,
        AC_71_SURROUND
    };
    Q_ENUM(AudioConfig)

    enum SpatialAudioConfig
    {
        SAC_AUTO,
        SAC_DISABLED
    };
    Q_ENUM(SpatialAudioConfig)

    enum VideoCodecConfig
    {
        VCC_AUTO,
        VCC_FORCE_H264,
        VCC_FORCE_HEVC,
        VCC_FORCE_HEVC_HDR_DEPRECATED, // Kept for backwards compatibility
        VCC_FORCE_AV1,
        VCC_FORCE_PYROWAVE
    };
    Q_ENUM(VideoCodecConfig)

    enum VideoDecoderSelection
    {
        VDS_AUTO,
        VDS_FORCE_HARDWARE,
        VDS_FORCE_SOFTWARE
    };
    Q_ENUM(VideoDecoderSelection)

    // Persisted IDs also identify the VRR controller's timing profile. Keep
    // the numeric values stable when changing the user-facing names.
    enum VrrLatencyMode
    {
        VLM_SMOOTH = 0,
        VLM_BALANCED_TARGET = 1,
        VLM_LOW_LATENCY = 2,

        // Source compatibility for code using the former profile names.
        VLM_SMOOTHEST = VLM_SMOOTH,
        VLM_BALANCED = VLM_BALANCED_TARGET,
        VLM_LOWEST_LATENCY = VLM_LOW_LATENCY
    };
    Q_ENUM(VrrLatencyMode)

    // Mac only (for now)
    enum RendererSelection
    {
        RS_PROBE_ONLY = -1, // Only valid for probing decoder properties
        RS_AUTO,
        RS_VULKAN,
        RS_METAL,
        RS_AVSBDL
    };
    Q_ENUM(RendererSelection)

    enum WindowMode
    {
        WM_FULLSCREEN,
        WM_FULLSCREEN_DESKTOP,
        WM_WINDOWED
    };
    Q_ENUM(WindowMode)

    enum UIDisplayMode
    {
        UI_WINDOWED,
        UI_MAXIMIZED,
        UI_FULLSCREEN
    };
    Q_ENUM(UIDisplayMode)

    // New entries must go at the end of the enum
    // to avoid renumbering existing entries (which
    // would affect existing user preferences).
    enum Language
    {
        LANG_AUTO,
        LANG_EN,
        LANG_FR,
        LANG_ZH_CN,
        LANG_DE,
        LANG_NB_NO,
        LANG_RU,
        LANG_ES,
        LANG_JA,
        LANG_VI,
        LANG_TH,
        LANG_KO,
        LANG_HU,
        LANG_NL,
        LANG_SV,
        LANG_TR,
        LANG_UK,
        LANG_ZH_TW,
        LANG_PT,
        LANG_PT_BR,
        LANG_EL,
        LANG_IT,
        LANG_HI,
        LANG_PL,
        LANG_CS,
        LANG_HE,
        LANG_CKB,
        LANG_LT,
        LANG_ET,
        LANG_BG,
        LANG_EO,
        LANG_TA,
    };
    Q_ENUM(Language);

    enum CaptureSysKeysMode
    {
        CSK_OFF,
        CSK_FULLSCREEN,
        CSK_ALWAYS,
    };
    Q_ENUM(CaptureSysKeysMode);

    // Pointer region lock in absolute ("remote desktop") mouse mode. Stored as
    // an int, so the values must never be renumbered.
    enum PointerRegionLockMode
    {
        PRL_AUTO = 0,   // Stock rule: lock in true fullscreen, or fullscreen with one display
        PRL_OFF = 1,
        PRL_ALWAYS = 2,
    };
    Q_ENUM(PointerRegionLockMode);

    enum VirtualDisplayMode
    {
        VDM_AUTO,   // Don't send virtualDisplay; inherit host policy
        VDM_ALWAYS, // virtualDisplay=1
        VDM_NEVER,  // virtualDisplay=0
    };
    Q_ENUM(VirtualDisplayMode);
    // What the Steam Controller (2026)'s four grip buttons become on the host
    enum SteamControllerGrips
    {
        SCG_PADDLES,   // Xbox Elite paddles 1-4 (R4, L4, R5, L5)
        SCG_DS4,       // DualShock extras: L4 Share, R4 touchpad click, L5 L3, R5 R3
        SCG_OFF,
    };
    Q_ENUM(SteamControllerGrips);

    Q_PROPERTY(int width MEMBER width NOTIFY displayModeChanged)
    Q_PROPERTY(int height MEMBER height NOTIFY displayModeChanged)
    Q_PROPERTY(int fps MEMBER fps NOTIFY displayModeChanged)
    Q_PROPERTY(bool customFps MEMBER customFps NOTIFY displayModeChanged)
    // Resolve the stream resolution / frame rate at launch from the screen the
    // stream opens on instead of using width/height/fps (both default off).
    Q_PROPERTY(bool followDisplayResolution MEMBER followDisplayResolution NOTIFY displayModeChanged)
    Q_PROPERTY(bool followDisplayFps MEMBER followDisplayFps NOTIFY displayModeChanged)
    Q_PROPERTY(int bitrateKbps MEMBER bitrateKbps NOTIFY bitrateChanged)
    // Calibrated PyroWave frame pace (0 = let the host choose); see PyroWaveLink::searchPace.
    Q_PROPERTY(int pyroWavePaceMbps MEMBER pyroWavePaceMbps NOTIFY bitrateChanged)
    // Hold the last complete PyroWave frame (up to 100 ms) instead of showing damaged
    // ones; same key, label and default (off) on every client (pyrowaveholdlastframe.h).
    Q_PROPERTY(bool pyroWaveHoldLastFrame MEMBER pyroWaveHoldLastFrame NOTIFY pyroWaveHoldLastFrameChanged)
    // "PyroWave GPU boost": keep the GPU from powering down between PyroWave frames
    // (pyrowavekeepwarm.h); Android's checkbox_pyrowave_gpu_boost. Off by default.
    Q_PROPERTY(bool pyroWaveGpuBoost MEMBER pyroWaveGpuBoost NOTIFY pyroWaveGpuBoostChanged)
    Q_PROPERTY(bool unlockBitrate MEMBER unlockBitrate NOTIFY unlockBitrateChanged)
    Q_PROPERTY(bool autoAdjustBitrate MEMBER autoAdjustBitrate NOTIFY autoAdjustBitrateChanged)
    Q_PROPERTY(bool enableVsync MEMBER enableVsync NOTIFY enableVsyncChanged)
    Q_PROPERTY(bool enableVrr MEMBER enableVrr NOTIFY enableVrrChanged)
    Q_PROPERTY(bool ultraLowLatencyVrr MEMBER ultraLowLatencyVrr NOTIFY ultraLowLatencyVrrChanged)
    Q_PROPERTY(int vrrLatencyMode MEMBER vrrLatencyMode NOTIFY vrrLatencyModeChanged)
    Q_PROPERTY(int vrrBufferPerMille READ vrrBufferPerMille WRITE setVrrBufferPerMille NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrTargetHundredths READ vrrTargetHundredths WRITE setVrrTargetHundredths NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrHistorySeconds READ vrrHistorySeconds WRITE setVrrHistorySeconds NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrToleranceUs READ vrrToleranceUs WRITE setVrrToleranceUs NOTIFY vrrTimingChanged)
    Q_PROPERTY(bool smoothVrrFrameTiming MEMBER smoothVrrFrameTiming NOTIFY smoothVrrFrameTimingChanged)
    Q_PROPERTY(bool highPerformanceGpuPower MEMBER highPerformanceGpuPower NOTIFY highPerformanceGpuPowerChanged)
    Q_PROPERTY(bool traceVrrFrames MEMBER traceVrrFrames NOTIFY traceVrrFramesChanged)
    Q_PROPERTY(bool exportingDiagnostics MEMBER m_ExportingDiagnostics NOTIFY diagnosticsChanged)
    Q_PROPERTY(QString diagnosticsStatus MEMBER m_DiagnosticsStatus NOTIFY diagnosticsChanged)
    Q_PROPERTY(bool gameOptimizations MEMBER gameOptimizations NOTIFY gameOptimizationsChanged)
    Q_PROPERTY(bool spatialHeadTracking MEMBER spatialHeadTracking NOTIFY spatialHeadTrackingChanged)
    Q_PROPERTY(bool playAudioOnHost MEMBER playAudioOnHost NOTIFY playAudioOnHostChanged)
    Q_PROPERTY(bool multiController MEMBER multiController NOTIFY multiControllerChanged)
    Q_PROPERTY(bool enableMdns MEMBER enableMdns NOTIFY enableMdnsChanged)
    Q_PROPERTY(bool quitAppAfter MEMBER quitAppAfter NOTIFY quitAppAfterChanged)
    Q_PROPERTY(bool absoluteMouseMode MEMBER absoluteMouseMode NOTIFY absoluteMouseModeChanged)
    Q_PROPERTY(PointerRegionLockMode pointerRegionLockMode MEMBER pointerRegionLockMode NOTIFY pointerRegionLockModeChanged)
    Q_PROPERTY(bool absoluteTouchMode MEMBER absoluteTouchMode NOTIFY absoluteTouchModeChanged)
    Q_PROPERTY(bool framePacing MEMBER framePacing NOTIFY framePacingChanged)
    Q_PROPERTY(bool videoSuperResolution MEMBER videoSuperResolution NOTIFY videoSuperResolutionChanged)
    Q_PROPERTY(bool fractionalVsync MEMBER fractionalVsync NOTIFY fractionalVsyncChanged)
    Q_PROPERTY(bool connectionWarnings MEMBER connectionWarnings NOTIFY connectionWarningsChanged)
    Q_PROPERTY(bool hideVrrBufferWarnings MEMBER hideVrrBufferWarnings NOTIFY hideVrrBufferWarningsChanged)
    Q_PROPERTY(bool configurationWarnings MEMBER configurationWarnings NOTIFY configurationWarningsChanged)
    Q_PROPERTY(bool richPresence MEMBER richPresence NOTIFY richPresenceChanged)
    Q_PROPERTY(bool gamepadMouse MEMBER gamepadMouse NOTIFY gamepadMouseChanged)
    Q_PROPERTY(bool smoothGamepadMouse MEMBER smoothGamepadMouse NOTIFY smoothGamepadMouseChanged)
    Q_PROPERTY(bool detectNetworkBlocking MEMBER detectNetworkBlocking NOTIFY detectNetworkBlockingChanged)
    Q_PROPERTY(bool showPerformanceOverlay MEMBER showPerformanceOverlay NOTIFY showPerformanceOverlayChanged)
    Q_PROPERTY(bool showFrametimeGraph MEMBER showFrametimeGraph NOTIFY showFrametimeGraphChanged)
    Q_PROPERTY(bool openLastPc MEMBER openLastPc NOTIFY openLastPcChanged)
    Q_PROPERTY(AudioConfig audioConfig MEMBER audioConfig NOTIFY audioConfigChanged)
    Q_PROPERTY(SpatialAudioConfig spatialAudioConfig MEMBER spatialAudioConfig NOTIFY spatialAudioConfigChanged)
    Q_PROPERTY(VideoCodecConfig videoCodecConfig MEMBER videoCodecConfig NOTIFY videoCodecConfigChanged)
    Q_PROPERTY(bool enableHdr MEMBER enableHdr NOTIFY enableHdrChanged)
    Q_PROPERTY(bool enableYUV444 MEMBER enableYUV444 NOTIFY enableYUV444Changed)
    Q_PROPERTY(VideoDecoderSelection videoDecoderSelection MEMBER videoDecoderSelection NOTIFY videoDecoderSelectionChanged)
    Q_PROPERTY(RendererSelection rendererSelection MEMBER rendererSelection NOTIFY rendererSelectionChanged)
    Q_PROPERTY(WindowMode windowMode MEMBER windowMode NOTIFY windowModeChanged)
    Q_PROPERTY(WindowMode recommendedFullScreenMode MEMBER recommendedFullScreenMode CONSTANT)
    Q_PROPERTY(UIDisplayMode uiDisplayMode MEMBER uiDisplayMode NOTIFY uiDisplayModeChanged)
    Q_PROPERTY(bool swapMouseButtons MEMBER swapMouseButtons NOTIFY mouseButtonsChanged)
    Q_PROPERTY(bool stylusAsPen MEMBER stylusAsPen NOTIFY stylusAsPenChanged)
    Q_PROPERTY(bool muteOnFocusLoss MEMBER muteOnFocusLoss NOTIFY muteOnFocusLossChanged)
    Q_PROPERTY(bool adaptiveAudioBuffer MEMBER adaptiveAudioBuffer NOTIFY adaptiveAudioBufferChanged)
    Q_PROPERTY(bool audioCatchUp MEMBER audioCatchUp NOTIFY audioCatchUpChanged)
    Q_PROPERTY(int packetSize MEMBER packetSize NOTIFY packetSizeChanged)
    Q_PROPERTY(bool backgroundGamepad MEMBER backgroundGamepad NOTIFY backgroundGamepadChanged)
    Q_PROPERTY(bool dualSenseHaptics MEMBER dualSenseHaptics NOTIFY dualSenseHapticsChanged)
    Q_PROPERTY(bool gamepadPollThread MEMBER gamepadPollThread NOTIFY gamepadPollThreadChanged)
    Q_PROPERTY(QString rumbleFeel MEMBER rumbleFeel NOTIFY rumbleFeelChanged)
    Q_PROPERTY(int controllerRumbleIntensity MEMBER controllerRumbleIntensity NOTIFY controllerRumbleIntensityChanged)
    Q_PROPERTY(int stickOuterDeadzone MEMBER stickOuterDeadzone NOTIFY stickOuterDeadzoneChanged)
    Q_PROPERTY(int triggerDeadzone MEMBER triggerDeadzone NOTIFY triggerDeadzoneChanged)
    Q_PROPERTY(bool reverseScrollDirection MEMBER reverseScrollDirection NOTIFY reverseScrollDirectionChanged)
    Q_PROPERTY(bool swapFaceButtons MEMBER swapFaceButtons NOTIFY swapFaceButtonsChanged)
    Q_PROPERTY(bool keepAwake MEMBER keepAwake NOTIFY keepAwakeChanged)
    Q_PROPERTY(bool uiGamepadNavigation MEMBER uiGamepadNavigation NOTIFY uiGamepadNavigationChanged)
    Q_PROPERTY(bool autoReconnect MEMBER autoReconnect NOTIFY autoReconnectChanged)
    Q_PROPERTY(int networkDropGrace MEMBER networkDropGrace NOTIFY networkDropGraceChanged)
    Q_PROPERTY(CaptureSysKeysMode captureSysKeysMode MEMBER captureSysKeysMode NOTIFY captureSysKeysModeChanged)
    Q_PROPERTY(bool steamControllerDriver MEMBER steamControllerDriver NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamControllerMotion MEMBER steamControllerMotion NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamControllerSplitPads MEMBER steamControllerSplitPads NOTIFY steamControllerChanged)
    Q_PROPERTY(SteamControllerGrips steamControllerGrips MEMBER steamControllerGrips NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerRumbleHold MEMBER steamControllerRumbleHold NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamControllerStickStretch MEMBER steamControllerStickStretch NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticBoost MEMBER steamControllerHapticBoost NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticPulseScale MEMBER steamControllerHapticPulseScale NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticMasterGain MEMBER steamControllerHapticMasterGain NOTIFY steamControllerChanged)
    Q_PROPERTY(Language language MEMBER language NOTIFY languageChanged);
    Q_PROPERTY(bool requestHostVrr MEMBER requestHostVrr NOTIFY requestHostVrrChanged)
    Q_PROPERTY(QString clientName MEMBER clientName NOTIFY clientNameChanged)
    Q_PROPERTY(VirtualDisplayMode virtualDisplayMode MEMBER virtualDisplayMode NOTIFY virtualDisplayModeChanged)
    Q_PROPERTY(int virtualDisplayScale MEMBER virtualDisplayScale NOTIFY virtualDisplayScaleChanged)
    Q_PROPERTY(QString defaultClientName READ getDefaultClientName CONSTANT)

    Q_INVOKABLE bool retranslate();
    Q_INVOKABLE void openDiagnosticsFolder();
    Q_INVOKABLE void exportLatestDiagnostics();
    void setDiagnosticsStatus(const QString& message);

    // Return the available presets and any saved custom rate.
    Q_INVOKABLE QVariantList getFpsChoices(const QVariantList& refreshRates, int fpsLimit = 0) const;
    Q_INVOKABLE int fpsAfterVrrToggle(int refreshHz, bool enabled) const;
    // Rate Ultra Low Latency VRR recommends for a display (116 FPS at 120 Hz)
    Q_INVOKABLE int ultraLowLatencyRecommendedFps(int refreshHz) const;

    // Name sent to the host as clientName on launch/resume
    // (custom name if set, otherwise this device's hostname)
    QString getEffectiveClientName() const;
    static QString getDefaultClientName();

    // "Match the display" helpers (pure; see Session::initialize()).
    // A display's native size usable as the stream resolution: rounded down to
    // even dimensions, or an empty QSize when it is unknown, implausible or has
    // more pixels than the decoder's maximum (an empty maximum means no limit).
    static QSize followedDisplayResolution(const QSize& native, const QSize& decoderMax);
    // A display refresh rate usable as the stream frame rate (59.94 -> 60), or 0.
    static int followedDisplayFps(double refreshRate);
    // Bitrate for a launch whose mode differs from width/height/fps: the
    // automatic default (autoAdjustBitrate, or a default the command line
    // parser computed) follows the launched mode, a bitrate chosen by hand
    // (slider, calibration, --bitrate) is kept.
    int bitrateForLaunchMode(int launchWidth, int launchHeight, int launchFps) const;
    // Resolution / FPS is following the display for the next launch, i.e. the
    // setting is on and no --resolution / --fps command line option overrides it.
    bool followsDisplayResolutionForLaunch() const { return followDisplayResolution && !cliResolutionOverride; }
    bool followsDisplayFpsForLaunch() const { return followDisplayFps && !cliFpsOverride; }

    // Directly accessible members for preferences
    int width;
    int height;
    int fps;
    bool customFps;
    bool followDisplayResolution;
    bool followDisplayFps;
    // Set by the command line parser (never saved): an explicit resolution / FPS wins.
    bool cliResolutionOverride = false;
    bool cliFpsOverride = false;
    // Set by the command line parser (never saved): --bitrate is kept as given;
    // a default the parser computed for --resolution / --fps stays automatic.
    bool cliBitrateOverride = false;
    bool cliDefaultBitrate = false;
    int bitrateKbps;
    bool unlockBitrate;
    bool autoAdjustBitrate;
    bool enableVsync;
    bool enableVrr;
    bool ultraLowLatencyVrr;
    int vrrLatencyMode;
    // Re-present the last frame inside a host gap longer than the panel's
    // adaptive-refresh floor, so the panel never engages its own
    // low-framerate compensation.
    bool smoothVrrFrameTiming;
    // Holds a standing presentation reserve so Reduce judder can even out
    // late host frames; applies only while smoothVrrFrameTiming is set.
    bool highPerformanceGpuPower;
    bool traceVrrFrames;
    bool gameOptimizations;
    bool spatialHeadTracking;
    bool playAudioOnHost;
    bool multiController;
    bool enableMdns;
    bool quitAppAfter;
    bool absoluteMouseMode;
    PointerRegionLockMode pointerRegionLockMode;
    // Whether the pointer should be confined to the video region. Outside absolute
    // mouse mode, and in PRL_AUTO, this is the stock fullscreen rule.
    static bool shouldLockPointerRegion(bool absoluteMouseMode, PointerRegionLockMode lockMode,
                                        bool defaultFullscreenLock);
    bool absoluteTouchMode;
    bool framePacing;
    // Opt-in GPU upscaling: NVIDIA RTX VSR / Intel VPE on D3D11VA,
    // EWA Lanczos upscaling in the libplacebo Vulkan renderer.
    bool videoSuperResolution;
    bool fractionalVsync;
    bool connectionWarnings;
    bool hideVrrBufferWarnings;
    bool configurationWarnings;
    bool richPresence;
    bool gamepadMouse;
    bool smoothGamepadMouse;
    bool detectNetworkBlocking;
    bool showPerformanceOverlay;
    bool showFrametimeGraph;
    // Open the app list of the PC last used when the app starts
    bool openLastPc;
    bool swapMouseButtons;
    // Windows: a pen/stylus goes to the host as a pen (pressure, tilt, eraser, side buttons,
    // hover) when the host supports pen events; otherwise it stays mouse/touch input
    bool stylusAsPen;
    bool muteOnFocusLoss;
    // "Adaptive audio buffer" (opt-in; streaming/audio/adaptiveaudiobuffer.h)
    bool adaptiveAudioBuffer;
    bool audioCatchUp;
    bool backgroundGamepad;
    // Vibeshine DualSense waveform haptics (0x5601) and speaker PCM (0x5602).
    // Only controls whether this client offers the capabilities; hosts that
    // don't know them ignore the flags.
    bool dualSenseHaptics;
    // Read gamepads on their own thread during a stream (streaming/input/gamepadpollthread.h)
    bool gamepadPollThread;
    // Rumble feel (RumbleShaper::FEEL_ORIGINAL = stock, or FEEL_HAPTIC) and controller
    // rumble intensity (percent, 0-200; 100 = stock). Same names and values as Android.
    QString rumbleFeel;
    int controllerRumbleIntensity;
    // "Stick outer dead zone" (0-50 %) and "Trigger dead zone" (0-30 %), 0 = off
    int stickOuterDeadzone;
    int triggerDeadzone;
    bool reverseScrollDirection;
    bool swapFaceButtons;
    bool keepAwake;
    bool uiGamepadNavigation;
    bool autoReconnect;
    // Wait through network dropouts, in seconds (0 = Off, see streaming/networkgrace.h)
    int networkDropGrace;
    int packetSize;
    int pyroWavePaceMbps;
    bool pyroWaveHoldLastFrame;
    bool pyroWaveGpuBoost;
    AudioConfig audioConfig;
    SpatialAudioConfig spatialAudioConfig;
    VideoCodecConfig videoCodecConfig;
    bool enableHdr;
    bool enableYUV444;
    VideoDecoderSelection videoDecoderSelection;
    WindowMode windowMode;
    WindowMode recommendedFullScreenMode;
    UIDisplayMode uiDisplayMode;
    Language language;
    CaptureSysKeysMode captureSysKeysMode;
    RendererSelection rendererSelection;
    bool requestHostVrr;
    QString clientName;
    VirtualDisplayMode virtualDisplayMode;
    int virtualDisplayScale;
    // Steam Controller (2026) over USB cable / wireless puck (app/streaming/input/steamcontroller)
    bool steamControllerDriver;
    bool steamControllerMotion;
    bool steamControllerSplitPads;
    SteamControllerGrips steamControllerGrips;
    int steamControllerRumbleHold;   // ms a relayed Steam 0x80 rumble report is held without a refresh; 0 = unlimited
    bool steamControllerStickStretch;
    // Bluetooth LE links only (the Android BLE driver's haptic knobs); the USB/puck path ignores them
    int steamControllerHapticBoost;       // dB added to Steam's 0x82 tick/click gain byte (0, 6, 12, 20)
    int steamControllerHapticPulseScale;  // percent of the 0x81 pulse on-time (100, 150, 200, 300)
    int steamControllerHapticMasterGain;  // dB written as setting 76 in the link settings (0 = not written, 6, 12)

private:
    VrrTimingOptions m_VrrTimingOptions = VrrTimingOptions::preset(1);

signals:
    void displayModeChanged();
    void bitrateChanged();
    void unlockBitrateChanged();
    void autoAdjustBitrateChanged();
    void enableVsyncChanged();
    void enableVrrChanged();
    void ultraLowLatencyVrrChanged();
    void vrrLatencyModeChanged();
    void vrrTimingChanged();
    void smoothVrrFrameTimingChanged();
    void highPerformanceGpuPowerChanged();
    void traceVrrFramesChanged();
    void diagnosticsChanged();
    void gameOptimizationsChanged();
    void spatialHeadTrackingChanged();
    void playAudioOnHostChanged();
    void multiControllerChanged();
    void unsupportedFpsChanged();
    void enableMdnsChanged();
    void quitAppAfterChanged();
    void absoluteMouseModeChanged();
    void pointerRegionLockModeChanged();
    void absoluteTouchModeChanged();
    void audioConfigChanged();
    void spatialAudioConfigChanged();
    void videoCodecConfigChanged();
    void enableHdrChanged();
    void enableYUV444Changed();
    void videoDecoderSelectionChanged();
    void uiDisplayModeChanged();
    void windowModeChanged();
    void framePacingChanged();
    void videoSuperResolutionChanged();
    void fractionalVsyncChanged();
    void connectionWarningsChanged();
    void hideVrrBufferWarningsChanged();
    void pyroWaveHoldLastFrameChanged();
    void pyroWaveGpuBoostChanged();
    void configurationWarningsChanged();
    void richPresenceChanged();
    void gamepadMouseChanged();
    void smoothGamepadMouseChanged();
    void detectNetworkBlockingChanged();
    void showPerformanceOverlayChanged();
    void showFrametimeGraphChanged();
    void openLastPcChanged();
    void mouseButtonsChanged();
    void stylusAsPenChanged();
    void muteOnFocusLossChanged();
    void adaptiveAudioBufferChanged();
    void audioCatchUpChanged();
    void packetSizeChanged();
    void backgroundGamepadChanged();
    void dualSenseHapticsChanged();
    void gamepadPollThreadChanged();
    void rumbleFeelChanged();
    void controllerRumbleIntensityChanged();
    void stickOuterDeadzoneChanged();
    void triggerDeadzoneChanged();
    void reverseScrollDirectionChanged();
    void swapFaceButtonsChanged();
    void captureSysKeysModeChanged();
    void steamControllerChanged();
    void keepAwakeChanged();
    void uiGamepadNavigationChanged();
    void autoReconnectChanged();
    void networkDropGraceChanged();
    void languageChanged();
    void rendererSelectionChanged();
    void requestHostVrrChanged();
    void clientNameChanged();
    void virtualDisplayModeChanged();
    void virtualDisplayScaleChanged();

private:
    explicit StreamingPreferences(QQmlEngine *qmlEngine);

    QString getSuffixFromLanguage(Language lang);

    QQmlEngine* m_QmlEngine;
    bool m_ExportingDiagnostics = false;
    QString m_DiagnosticsStatus;
};
