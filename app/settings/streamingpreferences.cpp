#include "streamingpreferences.h"
#include "pyrowavecalibrationpolicy.h"
#include "utils.h"
#include "streaming/vrrratepolicy.h"
#include "streaming/networkgrace.h"
#include "streaming/input/rumbleshaper.h"
#include "streaming/input/deadzone.h"
#include "diagnostics/diagnosticcapture.h"

#include <QSettings>
#include <QTranslator>
#include <QCoreApplication>
#include <QLocale>
#include <QReadWriteLock>
#include <QVariantMap>
#include <QtMath>
#include <QSysInfo>
#include <QDesktopServices>
#include <QDir>
#include <QThread>
#include <QUrl>

#include <QtDebug>

#include <vector>

#define SER_STREAMSETTINGS "streamsettings"
#define SER_WIDTH "width"
#define SER_HEIGHT "height"
#define SER_FPS "fps"
#define SER_BITRATE "bitrate"
#define SER_UNLOCK_BITRATE "unlockbitrate"
#define SER_AUTOADJUSTBITRATE "autoadjustbitrate"
#define SER_FOLLOWDISPLAYRES "followdisplayres"
#define SER_FOLLOWDISPLAYFPS "followdisplayfps"
#define SER_FULLSCREEN "fullscreen"
#define SER_VSYNC "vsync"
#define SER_ENABLEVRR "enablevrr"
#define SER_VRRLATENCYFIX "vrrlatencyfix"
#define SER_VRRLATENCYMODE "vrrlatencymode"
#define SER_VRRTIMINGPRESETREVISION "vrrtimingpresetrevision"
#define SER_SMOOTHVRRFRAMETIMING "smoothvrrframetiming"
#define SER_HIGHPERFORMANCEGPUPOWER "highperformancegpupower"
#define SER_TRACEVRRFRAMES "tracevrrframes"
#define SER_GAMEOPTS "gameopts"
#define SER_HEADTRACKING "headtracking"
#define SER_HOSTAUDIO "hostaudio"
#define SER_MULTICONT "multicontroller"
#define SER_AUDIOCFG "audiocfg"
#define SER_SPATIALAUDIOCFG "spatialaudiocfg"
#define SER_VIDEOCFG "videocfg"
#define SER_HDR "hdr"
#define SER_YUV444 "yuv444"
#define SER_VIDEODEC "videodec"
#define SER_WINDOWMODE "windowmode"
#define SER_MDNS "mdns"
#define SER_QUITAPPAFTER "quitAppAfter"
#define SER_ABSMOUSEMODE "mouseacceleration"
#define SER_POINTERREGIONLOCK "pointerregionlock"
#define SER_ABSTOUCHMODE "abstouchmode"
#define SER_STARTWINDOWED "startwindowed"
#define SER_FRAMEPACING "framepacing"
#define SER_VIDEOSUPERRESOLUTION "videosuperresolution"
#define SER_FRACTIONALVSYNC "fractionalvsync"
#define SER_CONNWARNINGS "connwarnings"
#define SER_HIDEVRRBUFFERWARNINGS "hidevrrbufferwarnings"
#define SER_CONFWARNINGS "confwarnings"
#define SER_UIDISPLAYMODE "uidisplaymode"
#define SER_RICHPRESENCE "richpresence"
#define SER_GAMEPADMOUSE "gamepadmouse"
#define SER_SMOOTHGAMEPADMOUSE "smoothgamepadmouse"
#define SER_DUALSENSEHAPTICS "dualsensehaptics"
#define SER_DUALSENSEHAPTICSREVISION "dualsensehapticsrevision"
#define SER_GAMEPADPOLLTHREAD "gamepadpollthread"
#define SER_RUMBLEFEEL "rumblefeel"
#define SER_CONTROLLERRUMBLEINTENSITY "controllerrumbleintensity"
#define SER_STICKOUTERDEADZONE "stickouterdeadzone"
#define SER_TRIGGERDEADZONE "triggerdeadzone"
#define SER_DEFAULTVER "defaultver"
#define SER_PACKETSIZE "packetsize"
#define SER_PYROWAVEPACE "pyrowavepacembps"
// Shared with Android / iOS: PyroWaveHoldLastFrame::SettingKey
#define SER_PYROWAVEHOLDLASTFRAME "pyroWaveHoldLastFrame"
#define SER_PYROWAVEGPUBOOST "pyrowavegpuboost"
#define SER_DETECTNETBLOCKING "detectnetblocking"
#define SER_OPENLASTPC "openlastpc"
#define SER_SHOWPERFOVERLAY "showperfoverlay"
#define SER_SHOWFRAMETIMEGRAPH "showframetimegraph"
#define SER_SWAPMOUSEBUTTONS "swapmousebuttons"
#define SER_STYLUSASPEN "stylusaspen"
#define SER_MUTEONFOCUSLOSS "muteonfocusloss"
#define SER_ADAPTIVEAUDIOBUFFER "adaptiveaudiobuffer"
#define SER_AUDIOCATCHUP "audiocatchup"
#define SER_BACKGROUNDGAMEPAD "backgroundgamepad"
#define SER_REVERSESCROLL "reversescroll"
#define SER_SWAPFACEBUTTONS "swapfacebuttons"
#define SER_CAPTURESYSKEYS "capturesyskeys"
#define SER_STEAMCONTROLLERDRIVER "steamcontrollerdriver"
#define SER_STEAMCONTROLLERMOTION "steamcontrollermotion"
#define SER_STEAMCONTROLLERSPLITPADS "steamcontrollersplitpads"
#define SER_STEAMCONTROLLERGRIPS "steamcontrollergrips"
#define SER_STEAMCONTROLLERRUMBLEHOLD "steamcontrollerrumblehold"
#define SER_STEAMCONTROLLERSTICKSTRETCH "steamcontrollerstickstretch"
#define SER_STEAMCONTROLLERHAPTICBOOST "steamcontrollerhapticboost"
#define SER_STEAMCONTROLLERHAPTICPULSESCALE "steamcontrollerhapticpulsescale"
#define SER_STEAMCONTROLLERHAPTICMASTERGAIN "steamcontrollerhapticmastergain"
#define SER_KEEPAWAKE "keepawake"
#define SER_UIGAMEPADNAV "uigamepadnav"
#define SER_AUTORECONNECT "autoreconnect"
#define SER_NETWORKDROPGRACE "networkdropgrace"
#define SER_LANGUAGE "language"
#define SER_RENDERER "renderer"
#define SER_REQUESTHOSTVRR "requesthostvrr"
#define SER_CLIENTNAME "clientname"
#define SER_VIRTUALDISPLAY "virtualdisplay"
#define SER_VIRTUALDISPLAYSCALE "virtualdisplayscale"

#define CURRENT_DEFAULT_VER 2
#define CURRENT_VRR_TIMING_PRESET_REVISION 5
// Revision 1: the default became off. save() writes every key, so a stored
// "true" from before may be the old default rather than a choice; reset it once.
#define CURRENT_DUALSENSE_HAPTICS_REVISION 1
// PyroWave loses detail below this, and the clients warn below it.
#define PYROWAVE_MIN_DEFAULT_BITRATE_KBPS 200000

static StreamingPreferences* s_GlobalPrefs;

Q_GLOBAL_STATIC(QReadWriteLock, s_GlobalPrefsLock)

StreamingPreferences::StreamingPreferences(QQmlEngine *qmlEngine)
    : m_QmlEngine(qmlEngine)
{
    reload();
}

StreamingPreferences* StreamingPreferences::get(QQmlEngine *qmlEngine)
{
    {
        QReadLocker readGuard(s_GlobalPrefsLock);

        // If we have a preference object and it's associated with a QML engine or
        // if the caller didn't specify a QML engine, return the existing object.
        if (s_GlobalPrefs && (s_GlobalPrefs->m_QmlEngine || !qmlEngine)) {
            // The lifetime logic here relies on the QML engine also being a singleton.
            Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            return s_GlobalPrefs;
        }
    }

    {
        QWriteLocker writeGuard(s_GlobalPrefsLock);

        // If we already have an preference object but the QML engine is now available,
        // associate the QML engine with the preferences.
        if (s_GlobalPrefs) {
            if (!s_GlobalPrefs->m_QmlEngine) {
                s_GlobalPrefs->m_QmlEngine = qmlEngine;
            }
            else {
                // We could reach this codepath if another thread raced with us
                // and created the object while we were outside the pref lock.
                Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            }
        }
        else {
            s_GlobalPrefs = new StreamingPreferences(qmlEngine);
        }

        return s_GlobalPrefs;
    }
}

void StreamingPreferences::reload()
{
    QSettings settings;

    int defaultVer = settings.value(SER_DEFAULTVER, 0).toInt();

#ifdef Q_OS_DARWIN
    recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
#else
    // Wayland doesn't support modesetting, so use fullscreen desktop mode
    // unless we have a slow GPU (which can take advantage of wp_viewporter
    // to reduce GPU load with lower resolution video streams).
    if (WMUtils::isRunningWayland() && !WMUtils::isGpuSlow()) {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
    }
    else {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN;
    }
#endif

    width = settings.value(SER_WIDTH, 1920).toInt();
    height = settings.value(SER_HEIGHT, 1080).toInt();
    fps = settings.value(SER_FPS, 60).toInt();
    customFps = settings.value("customfps", false).toBool();
    followDisplayResolution = settings.value(SER_FOLLOWDISPLAYRES, false).toBool();
    followDisplayFps = settings.value(SER_FOLLOWDISPLAYFPS, false).toBool();
    enableYUV444 = settings.value(SER_YUV444, false).toBool();
    bitrateKbps = settings.value(SER_BITRATE, getDefaultBitrate(width, height, fps, enableYUV444)).toInt();
    unlockBitrate = settings.value(SER_UNLOCK_BITRATE, false).toBool();
    autoAdjustBitrate = settings.value(SER_AUTOADJUSTBITRATE, true).toBool();
    enableVsync = settings.value(SER_VSYNC, true).toBool();
    enableVrr = settings.value(SER_ENABLEVRR, false).toBool();
    ultraLowLatencyVrr = settings.value("ultralowlatencyvrr", false).toBool();
    // DXGI queue admission is automatic when the fallback chain supports it.
    settings.remove(QStringLiteral("experimentaldxgiwaitable"));
    // VRR adaptive presentation always requires tearing permission. Remove
    // the retired override so stale profiles cannot disable native VRR.
    settings.remove(QStringLiteral("allowvrrtearing"));
    settings.remove(QStringLiteral("vrrallowtearing"));
    vrrLatencyMode = VLM_BALANCED;
    bool haveSavedVrrLatencyMode = false;
    if (settings.contains(SER_VRRLATENCYMODE)) {
        bool validMode = false;
        const int savedMode = settings.value(SER_VRRLATENCYMODE).toInt(&validMode);
        if (validMode && savedMode >= VLM_SMOOTH && savedMode <= VLM_LOW_LATENCY) {
            vrrLatencyMode = savedMode;
            haveSavedVrrLatencyMode = true;
        }
    }
    else if (settings.contains(SER_VRRLATENCYFIX)) {
        // Preserve the old checkbox choice while new users start on Balanced Target.
        vrrLatencyMode = settings.value(SER_VRRLATENCYFIX).toBool() ? VLM_BALANCED_TARGET : VLM_SMOOTH;
    }
    const VrrTimingOptions savedVrrTimingOptions{
        settings.value("vrrbufferpermille", 0).toInt(),
        settings.value("vrrtargethundredths", 0).toInt(),
        settings.value("vrrhistoryseconds", 0).toInt(),
        settings.value("vrrtoleranceus", 0).toInt()
    };
    m_VrrTimingOptions = savedVrrTimingOptions.resolved(vrrLatencyMode);
    const int savedPresetRevision = settings.value(SER_VRRTIMINGPRESETREVISION, 0).toInt();
    if (savedPresetRevision < CURRENT_VRR_TIMING_PRESET_REVISION) {
        // Saved presets had no separate preset/custom marker. Migrate only
        // the complete old tuple for the explicitly saved mode; any edited
        // value makes it custom and must survive the new preset defaults.
        const VrrTimingOptions previousPreset = savedPresetRevision == 4 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{2000, 9995, 300, 500} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 3 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9995, 300, 500} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 2 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9995, 300, 250} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 1 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9500, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9900, 300, 250} :
                                          VrrTimingOptions{1000, 9750, 120, 500}) :
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9999, 300, 250} :
                                          VrrTimingOptions{1000, 9950, 120, 500});
        if (haveSavedVrrLatencyMode &&
            savedVrrTimingOptions.bufferPerMille == previousPreset.bufferPerMille &&
            savedVrrTimingOptions.targetHundredths == previousPreset.targetHundredths &&
            savedVrrTimingOptions.historySeconds == previousPreset.historySeconds &&
            savedVrrTimingOptions.toleranceUs == previousPreset.toleranceUs) {
            m_VrrTimingOptions = VrrTimingOptions::preset(vrrLatencyMode);
            settings.setValue("vrrbufferpermille", vrrBufferPerMille());
            settings.setValue("vrrtargethundredths", vrrTargetHundredths());
            settings.setValue("vrrtoleranceus", vrrToleranceUs());
        }
        settings.setValue(SER_VRRTIMINGPRESETREVISION, CURRENT_VRR_TIMING_PRESET_REVISION);
    }
    smoothVrrFrameTiming = settings.value(SER_SMOOTHVRRFRAMETIMING, true).toBool();
    settings.remove("absorbvrrmicrostutter");
    highPerformanceGpuPower = settings.value(SER_HIGHPERFORMANCEGPUPOWER, false).toBool();
    traceVrrFrames = settings.value(SER_TRACEVRRFRAMES, false).toBool();
    settings.remove("vrrdiagnosticmode"); // Retired, unpublished timing comparison selector.
    gameOptimizations = settings.value(SER_GAMEOPTS, true).toBool();
    spatialHeadTracking = settings.value(SER_HEADTRACKING, false).toBool();
    playAudioOnHost = settings.value(SER_HOSTAUDIO, false).toBool();
    multiController = settings.value(SER_MULTICONT, true).toBool();
    enableMdns = settings.value(SER_MDNS, true).toBool();
    quitAppAfter = settings.value(SER_QUITAPPAFTER, false).toBool();
    absoluteMouseMode = settings.value(SER_ABSMOUSEMODE, false).toBool();
    {
        const int storedPointerRegionLock =
            settings.value(SER_POINTERREGIONLOCK, static_cast<int>(PRL_AUTO)).toInt();
        if (storedPointerRegionLock >= PRL_AUTO && storedPointerRegionLock <= PRL_ALWAYS) {
            pointerRegionLockMode = static_cast<PointerRegionLockMode>(storedPointerRegionLock);
        }
        else {
            pointerRegionLockMode = PRL_AUTO;
        }
    }
    absoluteTouchMode = settings.value(SER_ABSTOUCHMODE, true).toBool();
    framePacing = settings.value(SER_FRAMEPACING, false).toBool();
    videoSuperResolution = settings.value(SER_VIDEOSUPERRESOLUTION, false).toBool();
    fractionalVsync = settings.value(SER_FRACTIONALVSYNC, false).toBool();
    connectionWarnings = settings.value(SER_CONNWARNINGS, true).toBool();
    hideVrrBufferWarnings = settings.value(SER_HIDEVRRBUFFERWARNINGS, false).toBool();
    configurationWarnings = settings.value(SER_CONFWARNINGS, true).toBool();
    richPresence = settings.value(SER_RICHPRESENCE, true).toBool();
    gamepadMouse = settings.value(SER_GAMEPADMOUSE, true).toBool();
    smoothGamepadMouse = settings.value(SER_SMOOTHGAMEPADMOUSE, false).toBool();
    detectNetworkBlocking = settings.value(SER_DETECTNETBLOCKING, true).toBool();
    showPerformanceOverlay = settings.value(SER_SHOWPERFOVERLAY, false).toBool();
    showFrametimeGraph = settings.value(SER_SHOWFRAMETIMEGRAPH, false).toBool();
    openLastPc = settings.value(SER_OPENLASTPC, false).toBool();
    packetSize = settings.value(SER_PACKETSIZE, 0).toInt();
    pyroWavePaceMbps = settings.value(SER_PYROWAVEPACE, 0).toInt();
    pyroWaveHoldLastFrame = settings.value(SER_PYROWAVEHOLDLASTFRAME, false).toBool();
    pyroWaveGpuBoost = settings.value(SER_PYROWAVEGPUBOOST, false).toBool();
    swapMouseButtons = settings.value(SER_SWAPMOUSEBUTTONS, false).toBool();
    stylusAsPen = settings.value(SER_STYLUSASPEN, false).toBool();
    muteOnFocusLoss = settings.value(SER_MUTEONFOCUSLOSS, false).toBool();
    adaptiveAudioBuffer = settings.value(SER_ADAPTIVEAUDIOBUFFER, false).toBool();
    audioCatchUp = settings.value(SER_AUDIOCATCHUP, false).toBool();
    backgroundGamepad = settings.value(SER_BACKGROUNDGAMEPAD, false).toBool();
    if (settings.value(SER_DUALSENSEHAPTICSREVISION, 0).toInt() < CURRENT_DUALSENSE_HAPTICS_REVISION) {
        // One-time reset to the new default (off); later choices stick.
        settings.remove(SER_DUALSENSEHAPTICS);
        settings.setValue(SER_DUALSENSEHAPTICSREVISION, CURRENT_DUALSENSE_HAPTICS_REVISION);
    }
    dualSenseHaptics = settings.value(SER_DUALSENSEHAPTICS, false).toBool();
    gamepadPollThread = settings.value(SER_GAMEPADPOLLTHREAD, false).toBool();
    rumbleFeel = settings.value(SER_RUMBLEFEEL, RumbleShaper::FEEL_ORIGINAL).toString();
    if (rumbleFeel != QLatin1String(RumbleShaper::FEEL_HAPTIC)) {
        rumbleFeel = RumbleShaper::FEEL_ORIGINAL;
    }
    controllerRumbleIntensity = RumbleShaper::clampIntensity(
                settings.value(SER_CONTROLLERRUMBLEINTENSITY, RumbleShaper::INTENSITY_DEFAULT).toInt());
    stickOuterDeadzone = GamepadDeadzone::clampStickOuter(settings.value(SER_STICKOUTERDEADZONE, 0).toInt());
    triggerDeadzone = GamepadDeadzone::clampTrigger(settings.value(SER_TRIGGERDEADZONE, 0).toInt());
    reverseScrollDirection = settings.value(SER_REVERSESCROLL, false).toBool();
    swapFaceButtons = settings.value(SER_SWAPFACEBUTTONS, false).toBool();
    keepAwake = settings.value(SER_KEEPAWAKE, true).toBool();
    uiGamepadNavigation = settings.value(SER_UIGAMEPADNAV, true).toBool();
    autoReconnect = settings.value(SER_AUTORECONNECT, true).toBool();
    networkDropGrace = NetworkGrace::normalizeSeconds(settings.value(SER_NETWORKDROPGRACE, 0).toInt());
    enableHdr = settings.value(SER_HDR, false).toBool();
    requestHostVrr = settings.value(SER_REQUESTHOSTVRR, false).toBool();
    clientName = settings.value(SER_CLIENTNAME, QString()).toString();
    virtualDisplayMode = static_cast<VirtualDisplayMode>(settings.value(SER_VIRTUALDISPLAY,
                                                         static_cast<int>(VirtualDisplayMode::VDM_AUTO)).toInt());
    virtualDisplayScale = settings.value(SER_VIRTUALDISPLAYSCALE, 100).toInt();
    // Host display scale: 50-300% in 25% steps. Anything else (hand-edited config) falls back to 100%.
    if (virtualDisplayScale < 50 || virtualDisplayScale > 300 || virtualDisplayScale % 25 != 0) {
        virtualDisplayScale = 100;
    }
    captureSysKeysMode = static_cast<CaptureSysKeysMode>(settings.value(SER_CAPTURESYSKEYS,
                                                         static_cast<int>(CaptureSysKeysMode::CSK_OFF)).toInt());
    steamControllerDriver = settings.value(SER_STEAMCONTROLLERDRIVER, false).toBool();
    steamControllerMotion = settings.value(SER_STEAMCONTROLLERMOTION, true).toBool();
    steamControllerSplitPads = settings.value(SER_STEAMCONTROLLERSPLITPADS, true).toBool();
    steamControllerGrips = static_cast<SteamControllerGrips>(settings.value(SER_STEAMCONTROLLERGRIPS,
                                                             static_cast<int>(SteamControllerGrips::SCG_PADDLES)).toInt());
    steamControllerRumbleHold = qMax(0, settings.value(SER_STEAMCONTROLLERRUMBLEHOLD, 500).toInt());
    steamControllerStickStretch = settings.value(SER_STEAMCONTROLLERSTICKSTRETCH, false).toBool();
    steamControllerHapticBoost = qBound(0, settings.value(SER_STEAMCONTROLLERHAPTICBOOST, 0).toInt(), 30);
    steamControllerHapticPulseScale = qBound(100, settings.value(SER_STEAMCONTROLLERHAPTICPULSESCALE, 100).toInt(), 400);
    steamControllerHapticMasterGain = qBound(0, settings.value(SER_STEAMCONTROLLERHAPTICMASTERGAIN, 0).toInt(), 24);
    audioConfig = static_cast<AudioConfig>(settings.value(SER_AUDIOCFG,
                                                  static_cast<int>(AudioConfig::AC_STEREO)).toInt());
    spatialAudioConfig = static_cast<SpatialAudioConfig>(settings.value(SER_SPATIALAUDIOCFG,
                                                  static_cast<int>(SpatialAudioConfig::SAC_DISABLED)).toInt());
    videoCodecConfig = static_cast<VideoCodecConfig>(settings.value(SER_VIDEOCFG,
                                                  static_cast<int>(VideoCodecConfig::VCC_AUTO)).toInt());
    // An automatic PyroWave bitrate always follows the current default, so one
    // stored by an older default (image rate only, or below the 200 Mbps floor)
    // moves to the total wire budget. A bitrate the user or calibration chose
    // has autoAdjustBitrate off and stays.
    if (autoAdjustBitrate && videoCodecConfig == VCC_FORCE_PYROWAVE) {
        bitrateKbps = getDefaultPyroWaveBitrate(width, height, fps, enableYUV444, enableHdr);
    }
    // Retired optional transports must not be restored by old settings.
    settings.remove("pyrowavecompression");
    settings.remove("pyrowavehybrid");
    videoDecoderSelection = static_cast<VideoDecoderSelection>(settings.value(SER_VIDEODEC,
                                                  static_cast<int>(VideoDecoderSelection::VDS_AUTO)).toInt());
    rendererSelection = static_cast<RendererSelection>(settings.value(SER_RENDERER,
                                                  static_cast<int>(RendererSelection::RS_AUTO)).toInt());
    windowMode = static_cast<WindowMode>(settings.value(SER_WINDOWMODE,
                                                        // Try to load from the old preference value too
                                                        static_cast<int>(settings.value(SER_FULLSCREEN, true).toBool() ?
                                                                             recommendedFullScreenMode : WindowMode::WM_WINDOWED)).toInt());
    uiDisplayMode = static_cast<UIDisplayMode>(settings.value(SER_UIDISPLAYMODE,
                                               static_cast<int>(settings.value(SER_STARTWINDOWED, true).toBool() ? UIDisplayMode::UI_WINDOWED
                                                                                                                 : UIDisplayMode::UI_MAXIMIZED)).toInt());
    language = static_cast<Language>(settings.value(SER_LANGUAGE,
                                                    static_cast<int>(Language::LANG_AUTO)).toInt());


    // Perform default settings updates as required based on last default version
    if (defaultVer < 1) {
#ifdef Q_OS_DARWIN
        // Update window mode setting on macOS from full-screen (old default) to borderless windowed (new default)
        if (windowMode == WindowMode::WM_FULLSCREEN) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
#endif
    }
    if (defaultVer < 2) {
        if (windowMode == WindowMode::WM_FULLSCREEN && WMUtils::isRunningWayland() && !WMUtils::isGpuSlow()) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
    }

    // Fixup VCC value to the new settings format with codec and HDR separate
    if (videoCodecConfig == VCC_FORCE_HEVC_HDR_DEPRECATED) {
        videoCodecConfig = VCC_AUTO;
        enableHdr = true;
    }

}

bool StreamingPreferences::retranslate()
{
    static QTranslator* translator = nullptr;

#if QT_VERSION < QT_VERSION_CHECK(5, 10, 0)
    if (m_QmlEngine != nullptr) {
        // Dynamic retranslation is not supported until Qt 5.10
        return false;
    }
#endif

    QTranslator* newTranslator = new QTranslator();
    QString languageSuffix = getSuffixFromLanguage(language);

    // Remove the old translator, even if we can't load a new one.
    // Otherwise we'll be stuck with the old translated values instead
    // of defaulting to English.
    if (translator != nullptr) {
        QCoreApplication::removeTranslator(translator);
        delete translator;
        translator = nullptr;
    }

    if (newTranslator->load(QString(":/languages/qml_") + languageSuffix)) {
        qInfo() << "Successfully loaded translation for" << languageSuffix;

        translator = newTranslator;
        QCoreApplication::installTranslator(translator);
    }
    else {
        qInfo() << "No translation available for" << languageSuffix;
        delete newTranslator;
    }

    if (m_QmlEngine != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        // This is a dynamic retranslation from the settings page.
        // We have to kick the QML engine into reloading our text.
        m_QmlEngine->retranslate();
#else
        // Unreachable below Qt 5.10 due to the check above
        Q_ASSERT(false);
#endif
    }
    else {
        // This is a translation from a non-QML context, which means
        // it is probably app startup. There's nothing to refresh.
    }

    return true;
}

QString StreamingPreferences::getSuffixFromLanguage(StreamingPreferences::Language lang)
{
    switch (lang)
    {
    case LANG_DE:
        return "de";
    case LANG_EN:
        return "en";
    case LANG_FR:
        return "fr";
    case LANG_ZH_CN:
        return "zh_CN";
    case LANG_NB_NO:
        return "nb_NO";
    case LANG_RU:
        return "ru";
    case LANG_ES:
        return "es";
    case LANG_JA:
        return "ja";
    case LANG_VI:
        return "vi";
    case LANG_TH:
        return "th";
    case LANG_KO:
        return "ko";
    case LANG_HU:
        return "hu";
    case LANG_NL:
        return "nl";
    case LANG_SV:
        return "sv";
    case LANG_TR:
        return "tr";
    case LANG_UK:
        return "uk";
    case LANG_ZH_TW:
        return "zh_TW";
    case LANG_PT:
        return "pt";
    case LANG_PT_BR:
        return "pt_BR";
    case LANG_EL:
        return "el";
    case LANG_IT:
        return "it";
    case LANG_HI:
        return "hi";
    case LANG_PL:
        return "pl";
    case LANG_CS:
        return "cs";
    case LANG_HE:
        return "he";
    case LANG_CKB:
        return "ckb";
    case LANG_LT:
        return "lt";
    case LANG_ET:
        return "et";
    case LANG_BG:
        return "bg";
    case LANG_EO:
        return "eo";
    case LANG_TA:
        return "ta";
    case LANG_AUTO:
    default:
        return QLocale::system().name();
    }
}

void StreamingPreferences::save()
{
    QSettings settings;

    settings.setValue(SER_WIDTH, width);
    settings.setValue(SER_HEIGHT, height);
    settings.setValue(SER_FPS, fps);
    settings.setValue("customfps", customFps);
    settings.setValue(SER_FOLLOWDISPLAYRES, followDisplayResolution);
    settings.setValue(SER_FOLLOWDISPLAYFPS, followDisplayFps);
    settings.setValue(SER_BITRATE, bitrateKbps);
    settings.setValue(SER_UNLOCK_BITRATE, unlockBitrate);
    settings.setValue(SER_AUTOADJUSTBITRATE, autoAdjustBitrate);
    settings.setValue(SER_VSYNC, enableVsync);
    settings.setValue(SER_ENABLEVRR, enableVrr);
    settings.setValue("ultralowlatencyvrr", ultraLowLatencyVrr);
    settings.setValue(SER_VRRLATENCYMODE, vrrLatencyMode);
    settings.setValue(SER_VRRTIMINGPRESETREVISION, CURRENT_VRR_TIMING_PRESET_REVISION);
    settings.setValue("vrrbufferpermille", vrrBufferPerMille());
    settings.setValue("vrrtargethundredths", vrrTargetHundredths());
    settings.setValue("vrrhistoryseconds", vrrHistorySeconds());
    settings.setValue("vrrtoleranceus", vrrToleranceUs());
    settings.remove("vrrlatencyoscillation");
    settings.remove("gamescopemailbox"); // Retired Mailbox A/B experiment.
    settings.remove("gamescoperepaint");
    settings.remove("gamescopeforcecomposition");
    settings.setValue(SER_SMOOTHVRRFRAMETIMING, smoothVrrFrameTiming);
    settings.setValue(SER_HIGHPERFORMANCEGPUPOWER, highPerformanceGpuPower);
    settings.setValue(SER_TRACEVRRFRAMES, traceVrrFrames);
    settings.remove("v2queue"); // The interval queue is now the production policy.
    settings.setValue(SER_GAMEOPTS, gameOptimizations);
    settings.setValue(SER_HEADTRACKING, spatialHeadTracking);
    settings.setValue(SER_HOSTAUDIO, playAudioOnHost);
    settings.setValue(SER_MULTICONT, multiController);
    settings.setValue(SER_MDNS, enableMdns);
    settings.setValue(SER_QUITAPPAFTER, quitAppAfter);
    settings.setValue(SER_ABSMOUSEMODE, absoluteMouseMode);
    settings.setValue(SER_POINTERREGIONLOCK, static_cast<int>(pointerRegionLockMode));
    settings.setValue(SER_ABSTOUCHMODE, absoluteTouchMode);
    settings.setValue(SER_FRAMEPACING, framePacing);
    settings.setValue(SER_VIDEOSUPERRESOLUTION, videoSuperResolution);
    settings.setValue(SER_FRACTIONALVSYNC, fractionalVsync);
    settings.setValue(SER_CONNWARNINGS, connectionWarnings);
    settings.setValue(SER_HIDEVRRBUFFERWARNINGS, hideVrrBufferWarnings);
    settings.setValue(SER_CONFWARNINGS, configurationWarnings);
    settings.setValue(SER_RICHPRESENCE, richPresence);
    settings.setValue(SER_GAMEPADMOUSE, gamepadMouse);
    settings.setValue(SER_SMOOTHGAMEPADMOUSE, smoothGamepadMouse);
    settings.setValue(SER_PACKETSIZE, packetSize);
    settings.setValue(SER_PYROWAVEPACE, pyroWavePaceMbps);
    settings.setValue(SER_PYROWAVEHOLDLASTFRAME, pyroWaveHoldLastFrame);
    settings.setValue(SER_PYROWAVEGPUBOOST, pyroWaveGpuBoost);
    settings.setValue(SER_DETECTNETBLOCKING, detectNetworkBlocking);
    settings.setValue(SER_SHOWPERFOVERLAY, showPerformanceOverlay);
    settings.setValue(SER_SHOWFRAMETIMEGRAPH, showFrametimeGraph);
    settings.setValue(SER_OPENLASTPC, openLastPc);
    settings.setValue(SER_AUDIOCFG, static_cast<int>(audioConfig));
    settings.setValue(SER_SPATIALAUDIOCFG, static_cast<int>(spatialAudioConfig));
    settings.setValue(SER_HDR, enableHdr);
    settings.setValue(SER_REQUESTHOSTVRR, requestHostVrr);
    settings.setValue(SER_CLIENTNAME, clientName.trimmed());
    settings.setValue(SER_VIRTUALDISPLAY, static_cast<int>(virtualDisplayMode));
    settings.setValue(SER_VIRTUALDISPLAYSCALE, virtualDisplayScale);
    settings.setValue(SER_YUV444, enableYUV444);
    settings.setValue(SER_VIDEOCFG, static_cast<int>(videoCodecConfig));
    settings.remove("pyrowavecompression");
    settings.remove("pyrowavehybrid");
    settings.setValue(SER_VIDEODEC, static_cast<int>(videoDecoderSelection));
    settings.setValue(SER_RENDERER, static_cast<int>(rendererSelection));
    settings.setValue(SER_WINDOWMODE, static_cast<int>(windowMode));
    settings.setValue(SER_UIDISPLAYMODE, static_cast<int>(uiDisplayMode));
    settings.setValue(SER_LANGUAGE, static_cast<int>(language));
    settings.setValue(SER_DEFAULTVER, CURRENT_DEFAULT_VER);
    settings.setValue(SER_SWAPMOUSEBUTTONS, swapMouseButtons);
    settings.setValue(SER_STYLUSASPEN, stylusAsPen);
    settings.setValue(SER_MUTEONFOCUSLOSS, muteOnFocusLoss);
    settings.setValue(SER_ADAPTIVEAUDIOBUFFER, adaptiveAudioBuffer);
    settings.setValue(SER_AUDIOCATCHUP, audioCatchUp);
    settings.setValue(SER_BACKGROUNDGAMEPAD, backgroundGamepad);
    settings.setValue(SER_DUALSENSEHAPTICS, dualSenseHaptics);
    settings.setValue(SER_DUALSENSEHAPTICSREVISION, CURRENT_DUALSENSE_HAPTICS_REVISION);
    settings.setValue(SER_GAMEPADPOLLTHREAD, gamepadPollThread);
    settings.setValue(SER_RUMBLEFEEL, rumbleFeel);
    settings.setValue(SER_CONTROLLERRUMBLEINTENSITY, controllerRumbleIntensity);
    settings.setValue(SER_STICKOUTERDEADZONE, stickOuterDeadzone);
    settings.setValue(SER_TRIGGERDEADZONE, triggerDeadzone);
    settings.setValue(SER_REVERSESCROLL, reverseScrollDirection);
    settings.setValue(SER_SWAPFACEBUTTONS, swapFaceButtons);
    settings.setValue(SER_CAPTURESYSKEYS, captureSysKeysMode);
    settings.setValue(SER_KEEPAWAKE, keepAwake);
    settings.setValue(SER_UIGAMEPADNAV, uiGamepadNavigation);
    settings.setValue(SER_AUTORECONNECT, autoReconnect);
    settings.setValue(SER_NETWORKDROPGRACE, networkDropGrace);
    settings.setValue(SER_STEAMCONTROLLERDRIVER, steamControllerDriver);
    settings.setValue(SER_STEAMCONTROLLERMOTION, steamControllerMotion);
    settings.setValue(SER_STEAMCONTROLLERSPLITPADS, steamControllerSplitPads);
    settings.setValue(SER_STEAMCONTROLLERGRIPS, static_cast<int>(steamControllerGrips));
    settings.setValue(SER_STEAMCONTROLLERRUMBLEHOLD, steamControllerRumbleHold);
    settings.setValue(SER_STEAMCONTROLLERSTICKSTRETCH, steamControllerStickStretch);
    settings.setValue(SER_STEAMCONTROLLERHAPTICBOOST, steamControllerHapticBoost);
    settings.setValue(SER_STEAMCONTROLLERHAPTICPULSESCALE, steamControllerHapticPulseScale);
    settings.setValue(SER_STEAMCONTROLLERHAPTICMASTERGAIN, steamControllerHapticMasterGain);
}

void StreamingPreferences::setDiagnosticsStatus(const QString& message)
{
    m_DiagnosticsStatus = message;
    emit diagnosticsChanged();
}

void StreamingPreferences::openDiagnosticsFolder()
{
    const auto root = DiagnosticCapture::rootDirectory();
    if (root.isEmpty() || !QDir().mkpath(root) || !QDesktopServices::openUrl(QUrl::fromLocalFile(root)))
        setDiagnosticsStatus(tr("Unable to open the diagnostics folder: %1").arg(root));
    else
        setDiagnosticsStatus(tr("Diagnostics folder: %1").arg(QDir::toNativeSeparators(root)));
}

void StreamingPreferences::exportLatestDiagnostics()
{
    if (m_ExportingDiagnostics) return;
    m_ExportingDiagnostics = true;
    setDiagnosticsStatus(tr("Exporting the latest diagnostic recording..."));
    const auto root = DiagnosticCapture::rootDirectory();
    // Trace ZIPs can be large. Keep export I/O out of both the GUI and pacing.
    struct ExportResult { QString destination, error; };
    const auto result = std::make_shared<ExportResult>();
    auto thread = QThread::create([root, result] {
        result->destination = DiagnosticCapture::exportLatest(root, result->error);
    });
    connect(thread, &QThread::finished, this, [this, root, result] {
        m_ExportingDiagnostics = false;
        setDiagnosticsStatus(result->destination.isEmpty() ? result->error :
            tr("Exported: %1").arg(QDir::toNativeSeparators(result->destination)));
        if (!result->destination.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(root));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    // Finish the atomic export on normal application exit. The worker never
    // dereferences preferences; Qt discards the UI callback if they are gone.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, thread, [thread] { thread->wait(); });
    thread->start();
}

QVariantList StreamingPreferences::getFpsChoices(const QVariantList& refreshRates, int fpsLimit) const
{
    std::vector<int> rates;
    rates.reserve(refreshRates.size());
    for (const QVariant& value : refreshRates) {
        bool ok = false;
        const int refreshHz = value.toInt(&ok);
        if (ok && refreshHz > 0) {
            rates.push_back(refreshHz);
        }
    }

#ifdef Q_OS_WIN
    const bool windowsVrrEnabled = enableVsync && enableVrr;
#else
    const bool windowsVrrEnabled = false;
#endif
    const std::vector<VrrFpsChoice> choices =
        VrrRatePolicy::buildChoices(rates, fps, windowsVrrEnabled, fpsLimit);
    QVariantList result;
    for (const VrrFpsChoice& choice : choices) {
        QVariantMap item;
        item.insert("video_fps", QString::number(choice.fps));
        item.insert("is_custom", choice.kind == VrrFpsChoiceKind::Custom);

        switch (choice.kind) {
        case VrrFpsChoiceKind::Fixed:
            item.insert("kind", "fixed");
            break;
        case VrrFpsChoiceKind::LowLatencyVrr:
            item.insert("kind", "low-latency-vrr");
            break;
        case VrrFpsChoiceKind::Custom:
            item.insert("kind", "custom");
            break;
        }

        result.append(item);
    }

    return result;
}

int StreamingPreferences::fpsAfterVrrToggle(int refreshHz, bool enabled) const
{
    return VrrRatePolicy::rateAfterVrrToggle(fps, refreshHz, enabled);
}

int StreamingPreferences::ultraLowLatencyRecommendedFps(int refreshHz) const
{
    // Below 60 Hz there is no recommendation (as rateAfterVrrToggle)
    return refreshHz >= 60 ? VrrRatePolicy::vrrRateForRefresh(refreshHz) : 0;
}

bool StreamingPreferences::shouldLockPointerRegion(bool absoluteMouseMode,
                                                   PointerRegionLockMode lockMode,
                                                   bool defaultFullscreenLock)
{
    if (!absoluteMouseMode) {
        return defaultFullscreenLock;
    }

    switch (lockMode) {
    case PRL_OFF:
        return false;
    case PRL_ALWAYS:
        return true;
    case PRL_AUTO:
    default:
        return defaultFullscreenLock;
    }
}

QSize StreamingPreferences::followedDisplayResolution(const QSize& native, const QSize& decoderMax)
{
    // Same plausibility bounds as a custom resolution in Settings
    if (native.width() < 256 || native.height() < 256 ||
            native.width() > 8192 || native.height() > 8192) {
        return QSize();
    }

    // Decoders and encoders want even dimensions
    const QSize even(native.width() & ~1, native.height() & ~1);

    // Settings hides resolutions above the decoder's maximum; don't pick one here either
    if (decoderMax.width() > 0 && decoderMax.height() > 0 &&
            qint64(even.width()) * even.height() > qint64(decoderMax.width()) * decoderMax.height()) {
        return QSize();
    }

    return even;
}

int StreamingPreferences::followedDisplayFps(double refreshRate)
{
    // Same range the command line accepts without a warning
    if (!(refreshRate >= 10.0 && refreshRate <= 480.0)) {
        return 0;
    }
    return qRound(refreshRate);
}

int StreamingPreferences::bitrateForLaunchMode(int launchWidth, int launchHeight, int launchFps) const
{
    const bool automatic = !cliBitrateOverride && (autoAdjustBitrate || cliDefaultBitrate);
    if (!automatic ||
            (launchWidth == width && launchHeight == height && launchFps == fps)) {
        return bitrateKbps;
    }
    if (videoCodecConfig == VCC_FORCE_PYROWAVE) {
        return getDefaultPyroWaveBitrate(launchWidth, launchHeight, launchFps, enableYUV444, enableHdr);
    }
    return getDefaultBitrate(launchWidth, launchHeight, launchFps, enableYUV444);
}

int StreamingPreferences::getDefaultBitrate(int width, int height, int fps, bool yuv444)
{
    // Don't scale bitrate linearly beyond 60 FPS. It's definitely not a linear
    // bitrate increase for frame rate once we get to values that high.
    float frameRateFactor = (fps <= 60 ? fps : (qSqrt(fps / 60.f) * 60.f)) / 30.f;

    // TODO: Collect some empirical data to see if these defaults make sense.
    // We're just using the values that the Shield used, as we have for years.
    static const struct resTable {
        int pixels;
        int factor;
    } resTable[] {
        { 640 * 360, 1 },
        { 854 * 480, 2 },
        { 1280 * 720, 5 },
        { 1920 * 1080, 10 },
        { 2560 * 1440, 20 },
        { 3840 * 2160, 40 },
        { -1, -1 },
    };

    // Calculate the resolution factor by linear interpolation of the resolution table
    float resolutionFactor;
    int pixels = width * height;
    for (int i = 0;; i++) {
        if (pixels == resTable[i].pixels) {
            // We can bail immediately for exact matches
            resolutionFactor = resTable[i].factor;
            break;
        }
        else if (pixels < resTable[i].pixels) {
            if (i == 0) {
                // Never go below the lowest resolution entry
                resolutionFactor = resTable[i].factor;
            }
            else {
                // Interpolate between the entry greater than the chosen resolution (i) and the entry less than the chosen resolution (i-1)
                resolutionFactor = ((float)(pixels - resTable[i-1].pixels) / (resTable[i].pixels - resTable[i-1].pixels)) * (resTable[i].factor - resTable[i-1].factor) + resTable[i-1].factor;
            }
            break;
        }
        else if (resTable[i].pixels == -1) {
            // Never go above the highest resolution entry
            resolutionFactor = resTable[i-1].factor;
            break;
        }
    }

    if (yuv444) {
        // This is rough estimation based on the fact that 4:4:4 doubles the amount of raw YUV data compared to 4:2:0
        resolutionFactor *= 2;
    }

    return qRound(resolutionFactor * frameRateFactor) * 1000;
}

QString StreamingPreferences::getDefaultClientName()
{
    QString name = QSysInfo::machineHostName().trimmed();
    if (name.isEmpty() || name == QStringLiteral("localhost")) {
        name = QSysInfo::prettyProductName().trimmed();
    }
    return name.left(64);
}

QString StreamingPreferences::getEffectiveClientName() const
{
    QString name = clientName.trimmed();
    return name.isEmpty() ? getDefaultClientName() : name.left(64);
}

int StreamingPreferences::getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr)
{
    // Built-in transport defaults: 1392-byte LAN packets, 20% critical FEC,
    // at least 2 parity shards (Vibeshine's defaults).
    return getDefaultPyroWaveBitrate(width, height, fps, yuv444, hdr, pyrowave::bandwidth::transport_t {});
}

int StreamingPreferences::getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr,
                                                    const pyrowave::bandwidth::transport_t& transport)
{
    // The author's image recommendation converted to the total wire budget,
    // but never default below the bitrate the low-bitrate warning asks for.
    return qMax(PyroWaveCalibration::defaultWireKbps(width, height, fps, yuv444, hdr, transport),
                PYROWAVE_MIN_DEFAULT_BITRATE_KBPS);
}

void StreamingPreferences::applyVrrPreset(int mode)
{
    if (mode < VLM_SMOOTH || mode > VLM_LOW_LATENCY) return;
    vrrLatencyMode = mode;
    m_VrrTimingOptions = VrrTimingOptions::preset(mode);
    emit vrrLatencyModeChanged();
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrBufferPerMille(int value)
{
    value = qBound(250, value, 4000);
    if (value == vrrBufferPerMille()) return;
    m_VrrTimingOptions.bufferPerMille = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrTargetHundredths(int value)
{
    value = qBound(9000, value, 9999);
    if (value == vrrTargetHundredths()) return;
    m_VrrTimingOptions.targetHundredths = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrHistorySeconds(int value)
{
    value = qBound(10, value, 300);
    if (value == vrrHistorySeconds()) return;
    m_VrrTimingOptions.historySeconds = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrToleranceUs(int value)
{
    value = VrrTimingOptions::resolvedTolerance(value);
    if (value == vrrToleranceUs()) return;
    m_VrrTimingOptions.toleranceUs = value;
    emit vrrTimingChanged();
}
