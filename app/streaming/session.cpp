#include "streaming/input/dualsensehaptics.h"
#include "streaming/input/gamepadpollthread.h"
#include "streaming/input/steamcontroller/steamcontrollerhost.h"
#include <QNetworkInterface>
#include <QSysInfo>
#include <QDir>
#include "session.h"
#include "videocallbacks.h"
#include "settings/streamingpreferences.h"
#include "streaming/streamutils.h"
#include "streaming/networkgrace.h"
#ifdef Q_OS_DARWIN
#include <CoreFoundation/CoreFoundation.h>
#include <QElapsedTimer>
#include "video/ffmpeg-renderers/macdisplaytiming.h"
#endif
#include "streaming/vrrratepolicy.h"
#include "pyrowavecalibrationpolicy.h"
#include "backend/richpresencemanager.h"
#include "backend/reconnectbudget.h"
#include "streaming/gpuperformancehold.h"
#include "backend/networkbuffers.h"
#include "pyrowavebitrate.h"
#include "video/pyrowave/pyrowavehostsize.h"
#include "path.h"
#include "diagnostics/debugmode.h"

#include <Limelight.h>
#include "SDL_compat.h"
#include "utils.h"

#ifdef HAVE_FFMPEG
#include "video/ffmpeg.h"
#include "video/ffmpeg-renderers/pacer/vrr/receivedeadline.h"
#ifdef Q_OS_WIN
#include "video/ffmpeg-renderers/pacer/vrrpacingworker.h"
#endif
#endif

#ifdef HAVE_SLVIDEO
#include "video/slvid.h"
#endif

#ifdef Q_OS_WIN32
// Scaling the icon down on Win32 looks dreadful, so render at lower res
#define ICON_SIZE 32
#else
#define ICON_SIZE 64
#endif

#define SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER 100
#define SDL_CODE_GAMECONTROLLER_RUMBLE 101
#define SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS 102
#define SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE 103
#define SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED 104
#define SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS 105
#define SDL_CODE_APPLY_STREAM_SETTINGS 108
#define SDL_CODE_CONNECTION_TERMINATED 112

#include <openssl/rand.h>

#include <chrono>
#include <QtEndian>
#include <QLockFile>
#include <QStandardPaths>
#include <memory>
#include <QCoreApplication>
#include <QRunnable>
#include <QThread>
#include <QThreadPool>
#include <QVector>
#include <QSvgRenderer>
#include <QPainter>
#include <QImage>
#include <QGuiApplication>
#include <QCursor>
#include <QScreen>

#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <utility>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QQuickOpenGLUtils>
#endif

#define CONN_TEST_SERVER "qt.conntest.moonlight-stream.org"

CONNECTION_LISTENER_CALLBACKS Session::k_ConnCallbacks = {
    Session::clStageStarting,
    nullptr,
    Session::clStageFailed,
    nullptr,
    Session::clConnectionTerminated,
    Session::clRumble,
    Session::clConnectionStatusUpdate,
    Session::clSetHdrMode,
    Session::clRumbleTriggers,
    Session::clSetMotionEventState,
    Session::clSetControllerLED,
    Session::clSetAdaptiveTriggers,
#if (defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS)) && SDL_VERSION_ATLEAST(2, 24, 0)
    DualSenseHaptics::receive,
#else
    nullptr,
#endif
};

Session* Session::s_ActiveSession;
QSemaphore Session::s_ActiveSessionSemaphore(1);

namespace {

// Held while a session is active so other instances (moonlight:// links) can
// tell that a stream is running. A lock left behind by a crashed instance is
// removed by the probe: removeStaleLockFile() only succeeds when no live process
// holds it (flock/fcntl on Unix, no FILE_SHARE_DELETE on Windows), which also
// covers a changed hostname or a recycled PID where QLockFile's own check doesn't.
std::unique_ptr<QLockFile> s_StreamActiveLock;

QString streamActiveLockPath()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (dir.isEmpty()) {
        return QString();
    }
    QDir().mkpath(dir);
    return QDir(dir).filePath(QStringLiteral("stream-active.lock"));
}

void acquireStreamActiveLock()
{
    const QString path = streamActiveLockPath();
    if (path.isEmpty()) {
        return;
    }
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);
    // Another instance may already be streaming (e.g. to another host):
    // then it holds the lock and we simply don't.
    if (lock->tryLock(0)) {
        s_StreamActiveLock = std::move(lock);
    }
}

void releaseStreamActiveLock()
{
    s_StreamActiveLock.reset();
}

}

bool Session::isStreamActiveInAnyInstance()
{
    if (s_ActiveSession != nullptr || s_StreamActiveLock != nullptr) {
        return true;
    }

    const QString path = streamActiveLockPath();
    if (path.isEmpty()) {
        return false;
    }
    QLockFile probe(path);
    probe.setStaleLockTime(0);
    if (probe.tryLock(0)) {
        probe.unlock();
        return false;
    }
    if (probe.error() != QLockFile::LockFailedError) {
        return false;
    }
    return !probe.removeStaleLockFile();
}

static void drainPendingSessionEvents()
{
    SDL_Event event;
    while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_USEREVENT, SDL_USEREVENT) > 0) {
        if (event.user.code == SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS) {
            SDL_free(event.user.data2);
        }
    }

    SDL_FlushEvent(SDL_QUIT);
    SDL_FlushEvent(SDL_RENDER_DEVICE_RESET);
}

void Session::clStageStarting(int stage)
{
    // We know this is called on the same thread as LiStartConnection()
    // which happens to be the main thread, so it's cool to interact
    // with the GUI in these callbacks.
    emit s_ActiveSession->stageStarting(QString::fromLocal8Bit(LiGetStageName(stage)));
}

void Session::clStageFailed(int stage, int errorCode)
{
    // PyroWave is normally offered together with a standard codec (see
    // initialize()). Only when no standard codec was left can a host whose
    // DESCRIBE lacks the PyroWave markers fail the handshake this way.
    if (stage == STAGE_RTSP_HANDSHAKE &&
            (s_ActiveSession->m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) &&
            !(s_ActiveSession->m_StreamConfig.supportedVideoFormats & ~VIDEO_FORMAT_MASK_PYROWAVE) &&
            !LiIsHostPyroWaveCapable()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "RTSP handshake failed while requesting PyroWave only, and the host did not "
                    "confirm PyroWave (DESCRIBE markers). Choose another video codec for this host.");
    }

    // Vibeshine answers RTSP 503 (Service Unavailable) when the host refuses to start
    // the stream, e.g. a startup request was canceled or expired while waiting for
    // lifecycle ownership. The RTSP server answered, so a client-side port test cannot
    // explain this refusal and would wrongly suggest a firewall problem. Stock
    // Sunshine/GFE don't send 503 here, so their path is unchanged.
    if (stage == STAGE_RTSP_HANDSHAKE && errorCode == 503) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "RTSP handshake refused with 503; the host could not start the stream");
        if (!s_ActiveSession->isReconnecting()) {
            emit s_ActiveSession->displayLaunchError(
                tr("The host could not start the stream (RTSP 503).") + "\n\n" +
                tr("Check the host's streaming logs for the cause."));
        }
        return;
    }

    // Suppress the failure popup (and the slow port test) while we're silently retrying a reconnect
    if (s_ActiveSession->isReconnecting()) {
        return;
    }

    // Perform the port test now, while we're on the async connection thread and not blocking the UI.
    unsigned int portFlags = LiGetPortFlagsFromStage(stage);
    s_ActiveSession->m_PortTestResults = LiTestClientConnectivity(CONN_TEST_SERVER, 443, portFlags);

    char failingPorts[128];
    LiStringifyPortFlags(portFlags, ", ", failingPorts, sizeof(failingPorts));

    // Vibeshine canary (7f767e0fe) rejects ANNOUNCE with RTSP 400 when the requested
    // bitrate plus FEC/packet overhead doesn't fit the host's pacing_max_bitrate_kbps.
    // common-c only reports the RTSP status code (not which request failed or the reason),
    // so this is a hint rather than a diagnosis. GFE never gets it.
    QString hint;
    if (stage == STAGE_RTSP_HANDSHAKE && errorCode == 400 &&
            !s_ActiveSession->m_Computer->isNvidiaServerSoftware) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "RTSP handshake rejected with 400; on Vibeshine hosts this may mean the "
                    "requested bitrate/FPS exceeds the host's video pacing limit");
        hint = tr("The host refused the stream settings. This may be because the requested "
                  "bitrate or frame rate (plus FEC overhead) exceeds the host's video pacing limit. "
                  "If so, lowering the bitrate or frame rate may help.");
    }

    emit s_ActiveSession->stageFailed(QString::fromLocal8Bit(LiGetStageName(stage)), errorCode, QString(failingPorts), hint);
}

void Session::clConnectionTerminated(int errorCode)
{
    // A reconnect attempt's connection ended before tryReconnect() accepted it:
    // that attempt failed. No dialog and no SDL_QUIT, which the reconnect loop
    // would take for the user cancelling.
    auto expected = ReconnectState::Attempt;
    if (m_ReconnectState.compare_exchange_strong(expected, ReconnectState::Terminated) ||
        expected == ReconnectState::Terminated) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Reconnect attempt terminated: %d", errorCode);
        return;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Connection terminated: %d",
                 errorCode);

    // Dispatch termination handling onto the main thread so it is serialized
    // with session teardown and never dereferences s_ActiveSession off-thread.
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_CONNECTION_TERMINATED;
    event.user.data1 = reinterpret_cast<void*>(static_cast<intptr_t>(errorCode));
    SDL_PushEvent(&event);
}

void Session::handleConnectionTerminated(int errorCode)
{
    m_TerminationErrorCode = errorCode;

    // Decide whether this looks like a transient network interruption that we
    // should try to silently reconnect from, rather than tearing down the
    // session and dropping the user back to the app grid.
    // Only reconnect on transport failures. Host-sent termination reasons
    // (graceful quit, DRM/encoder errors, early termination, and raw HRESULTs or
    // short reasons passed through by common-c) mean the host ended the stream
    // on purpose, so reconnecting would fight the host. Transport failures reach
    // us as -1 (ENet disconnect/timeout), a positive socket error, or
    // ML_ERROR_NO_VIDEO_FRAME / ML_ERROR_NO_VIDEO_TRAFFIC. This holds for stock
    // Sunshine, Vibeshine and GFE alike.
    bool recoverable;
    switch (errorCode) {
    case -1:
    case ML_ERROR_NO_VIDEO_TRAFFIC:
    case ML_ERROR_NO_VIDEO_FRAME:
        recoverable = true;
        break;
    case ML_ERROR_GRACEFUL_TERMINATION:
    case ML_ERROR_UNEXPECTED_EARLY_TERMINATION:
    case ML_ERROR_PROTECTED_CONTENT:
    case ML_ERROR_FRAME_CONVERSION:
        recoverable = false;
        break;
    default:
        // Socket errors (errno / WSA codes) are positive values <= ~11000.
        // Host HRESULTs (0x8xxxxxxx) are negative as int, so they stay
        // non-recoverable. (Only GFE sends short 16-bit termination reasons,
        // and 0x0100 "intended" is already normalized to graceful.)
        recoverable = errorCode > 0 && errorCode <= 12000;
        break;
    }

    if (!m_Preferences->autoReconnect) {
        recoverable = false;
    }

    // Only attempt reconnect if video actually started and the user didn't request
    // to quit. A window alone is not enough here: startup failures can create the
    // SDL window, then terminate before the first frame and otherwise loop forever
    // behind a black screen.
    if (recoverable &&
        m_HasReceivedVideo &&
        !m_ShouldExit &&
        !m_ConnectionInterrupted) {

        m_LastTerminationErrorCode = errorCode;
        m_ConnectionInterrupted = true;

        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Connection interrupted (error %d); attempting to reconnect",
                    errorCode);

        return;
    }

    if (errorCode == -1) {
        // The control stream dropped without a termination message. Vibeshine (and
        // Sunshine) send the termination and drop the ENet peer right after it when a
        // game exits on the host; if both arrive in one ENet service round, ENet discards
        // the termination and common-c reports -1. Hold the error until the session is
        // cleaned up and ask the host then whether its game is still running
        // (DeferredSessionCleanupTask): no game means the game ended on the host.
        m_UnexpectedTermination = true;
        m_PendingUnexpectedDisconnect = true;
    }
    else {
        // Display the termination dialog if this was not intended
        displayTerminationError(errorCode);
    }
}

bool Session::hostHasNoRunningGame()
{
    // Asked after the control stream dropped with -1 (no termination message).
    // Only an authenticated /serverinfo answer (PairStatus 1) counts: the unpaired
    // HTTP view never reports a running game. A host still tearing the game down may
    // report it for a moment longer, so a non-zero game is asked about once more a
    // second later. No answer means the connection really broke: return false
    // right away so a reconnect isn't delayed.
    for (int attempt = 0; attempt < 2; attempt++) {
        if (attempt > 0) {
            QThread::msleep(1000);
        }

        QString serverInfo;
        try {
            NvHTTP http(m_Computer.data());
            serverInfo = http.getServerInfo(NvHTTP::NVLL_NONE, true);
        } catch (...) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Connection dropped (-1) and the host did not answer /serverinfo");
            return false;
        }

        if (NvHTTP::getXmlString(serverInfo, "PairStatus") != "1") {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Connection dropped (-1); /serverinfo answer is not authenticated");
            return false;
        }

        int currentGame = NvHTTP::getCurrentGame(serverInfo);
        if (currentGame == 0) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Connection dropped (-1), but the host runs no game any more: the game ended on the host");
            return true;
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Connection dropped (-1); host current game: %d",
                    currentGame);
    }

    return false;
}

void Session::stopWithVideoError(const QString& message)
{
    if (m_VideoErrorReported.exchange(true)) {
        return;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Stopping the stream: %s", qPrintable(message));
    m_UnexpectedTermination = true;
    emit displayLaunchError(message);

    // Leave through the normal quit path. Not an interruption, so no reconnect.
    SDL_Event event;
    event.type = SDL_QUIT;
    event.quit.timestamp = SDL_GetTicks();
    SDL_PushEvent(&event);
}

int Session::negotiatedBitrateKbps() const
{
    // Same rule moonlight-common-c applies after the RTSP DESCRIBE exchange.
    const int format = LiGetNegotiatedVideoFormat();
    if (format != 0 && !(format & VIDEO_FORMAT_MASK_PYROWAVE) &&
            (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) &&
            m_StreamConfig.pyrowaveFallbackBitrate > 0) {
        return m_StreamConfig.pyrowaveFallbackBitrate;
    }
    return m_StreamConfig.bitrate;
}

void Session::notePyroWaveStreamSize(int width, int height, bool chroma444, bool hdr)
{
    const QSize requested(m_StreamConfig.width, m_StreamConfig.height);
    const QSize streamed(width, height);
    PyroWaveHostSize::remember(m_Computer->uuid, requested, streamed);
    if (streamed == requested) {
        return;
    }

    // The bitrate was chosen (or calibrated) for the requested size. Show what
    // it buys at the size the host really encodes.
    // The bitrate is the total wire budget; grade the image rate it leaves.
    const int fps = m_StreamConfig.fps;
    const int kbps = m_StreamConfig.bitrate;
    pyrowave::bandwidth::transport_t transport;
    {
        QReadLocker lock(&m_Computer->lock);
        transport = m_Computer->pyrowaveTransport;
    }
    transport.packetsize = m_StreamConfig.packetSize;
    const int imageKbps = PyroWaveCalibration::imageCapacity(kbps, fps, transport);
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "PyroWave: host streams %dx%d for the requested %dx%d (host resolution cap). "
                "%d kbps total (about %d kbps image) is about %.1f dB PSNR-HVS-M at %dx%d (%.1f dB at %dx%d); "
                "the default bitrate at the streamed size is %d kbps instead of %d kbps",
                width, height, requested.width(), requested.height(), kbps, imageKbps,
                pyroWaveQualityDb(width, height, fps, chroma444, hdr, imageKbps), width, height,
                pyroWaveQualityDb(requested.width(), requested.height(), fps, chroma444, hdr, imageKbps),
                requested.width(), requested.height(),
                StreamingPreferences::getDefaultPyroWaveBitrate(width, height, fps, chroma444, hdr, transport),
                StreamingPreferences::getDefaultPyroWaveBitrate(requested.width(), requested.height(), fps, chroma444, hdr, transport));
}

void Session::displayTerminationError(int errorCode)
{
    unsigned int portFlags = LiGetPortFlagsFromTerminationErrorCode(errorCode);

    switch (errorCode) {
    case ML_ERROR_GRACEFUL_TERMINATION:
        break;

    case ML_ERROR_NO_VIDEO_TRAFFIC:
        m_UnexpectedTermination = true;

        {
            char ports[128];
            SDL_assert(portFlags != 0);
            LiStringifyPortFlags(portFlags, ", ", ports, sizeof(ports));
            emit displayLaunchError(tr("No video received from host.") + "\n\n"+
                                    tr("Check your firewall and port forwarding rules for port(s): %1").arg(ports));
        }
        break;

    case ML_ERROR_NO_VIDEO_FRAME:
        m_UnexpectedTermination = true;
        emit displayLaunchError(tr("Your network connection isn't performing well. Reduce your video bitrate setting or try a faster connection."));
        break;

    case ML_ERROR_PROTECTED_CONTENT:
    case ML_ERROR_UNEXPECTED_EARLY_TERMINATION:
        m_UnexpectedTermination = true;
        emit displayLaunchError(tr("Something went wrong on your host PC when starting the stream.") + "\n\n" +
                                tr("Make sure you don't have any DRM-protected content open on your host PC. You can also try restarting your host PC."));
        break;

    case ML_ERROR_FRAME_CONVERSION:
        m_UnexpectedTermination = true;
        emit displayLaunchError(tr("The host PC reported a fatal video encoding error.") + "\n\n" +
                                tr("Try disabling HDR mode, changing the streaming resolution, or changing your host PC's display resolution."));
        break;

    default:
        m_UnexpectedTermination = true;

        // We'll assume large errors are hex values
        bool hexError = qAbs(errorCode) > 1000;
        QString message = tr("Connection terminated") + "\n\n" +
                          tr("Error code: %1").arg(errorCode, hexError ? 8 : 0, hexError ? 16 : 10, QChar('0'));
        if (NetworkGrace::mayHaveGivenUp(m_Preferences->networkDropGrace, errorCode)) {
            message = tr("The connection stayed silent for longer than the %1-second wait set in \"Wait through network dropouts\", or the host ended the session. If the host gave up first, raise its Ping Timeout and, on Vibeshine, its Control Peer Timeout as well.")
                          .arg(m_Preferences->networkDropGrace) + "\n\n" + message;
        }
        emit displayLaunchError(message);
        break;
    }
}


void Session::clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event rumbleEvent = {};
    rumbleEvent.type = SDL_USEREVENT;
    rumbleEvent.user.code = SDL_CODE_GAMECONTROLLER_RUMBLE;
    rumbleEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    rumbleEvent.user.data2 = (void*)(uintptr_t)((lowFreqMotor << 16) | highFreqMotor);
    SDL_PushEvent(&rumbleEvent);
}

void Session::clConnectionStatusUpdate(int connectionStatus)
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Connection status update: %d",
                connectionStatus);

    if (!s_ActiveSession->m_Preferences->connectionWarnings) {
        return;
    }

    switch (connectionStatus)
    {
    case CONN_STATUS_POOR:
        s_ActiveSession->m_OverlayManager.setStatusMessage(Overlay::StatusSource::Network,
                                                            s_ActiveSession->negotiatedBitrateKbps() > 5000 ?
                                                                "Slow connection to PC\nReduce your bitrate" : "Poor connection to PC");
        break;
    case CONN_STATUS_OKAY:
        s_ActiveSession->m_OverlayManager.setStatusMessage(Overlay::StatusSource::Network, "");
        break;
    }
}

void Session::clSetHdrMode(bool enabled)
{
    // If we're in the process of recreating our decoder when we get
    // this callback, we'll drop it. The main thread will make the
    // callback when it finishes creating the new decoder.
    if (SDL_TryLockMutex(s_ActiveSession->m_DecoderLock) == 0) {
        IVideoDecoder* decoder = s_ActiveSession->m_VideoDecoder;
        if (decoder != nullptr) {
            decoder->setHdrMode(enabled);
        }
        SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
    }
}

void Session::clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event rumbleEvent = {};
    rumbleEvent.type = SDL_USEREVENT;
    rumbleEvent.user.code = SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS;
    rumbleEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    rumbleEvent.user.data2 = (void*)(uintptr_t)((leftTrigger << 16) | rightTrigger);
    SDL_PushEvent(&rumbleEvent);
}

void Session::clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setMotionEventStateEvent = {};
    setMotionEventStateEvent.type = SDL_USEREVENT;
    setMotionEventStateEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE;
    setMotionEventStateEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    setMotionEventStateEvent.user.data2 = (void*)(uintptr_t)((motionType << 16) | reportRateHz);
    SDL_PushEvent(&setMotionEventStateEvent);
}

void Session::clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setControllerLEDEvent = {};
    setControllerLEDEvent.type = SDL_USEREVENT;
    setControllerLEDEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED;
    setControllerLEDEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    setControllerLEDEvent.user.data2 = (void*)(uintptr_t)(r << 16 | g << 8 | b);
    SDL_PushEvent(&setControllerLEDEvent);
}

void Session::clSetAdaptiveTriggers(uint16_t controllerNumber, uint8_t eventFlags, uint8_t typeLeft, uint8_t typeRight, uint8_t *left, uint8_t *right){
    if (controllerNumber >= MAX_GAMEPADS || !left || !right) return;
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setControllerLEDEvent = {};
    setControllerLEDEvent.type = SDL_USEREVENT;
    setControllerLEDEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS;
    setControllerLEDEvent.user.data1 = (void*)(uintptr_t)controllerNumber;

    // Based on the following SDL code:
    // https://github.com/libsdl-org/SDL/blob/120c76c84bbce4c1bfed4e9eb74e10678bd83120/test/testgamecontroller.c#L286-L307
    DualSenseOutputReport *state = (DualSenseOutputReport *) SDL_malloc(sizeof(DualSenseOutputReport));
    if (!state) return;
    *state = makeDualSenseTriggerReport(eventFlags, typeLeft, typeRight, left, right);

    setControllerLEDEvent.user.data2 = (void *) state;
    if (SDL_PushEvent(&setControllerLEDEvent) <= 0) SDL_free(state);
}

bool Session::chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                            StreamingPreferences::RendererSelection renderer,
                            SDL_Window* window, int videoFormat, int width, int height,
                            int frameRate, bool enableVsync, bool enableFramePacing,
                            bool testOnly, IVideoDecoder*& chosenDecoder,
                            bool enableVrr, bool preferVrrRenderer, int vrrDisplayRefreshHz,
                            [[maybe_unused]] bool* effectiveVrr, bool smoothVrrFrameTiming,
                            bool gamescopeMailbox, int vrrLatencyMode, bool gamescopeRepaint,
                            VrrTimingOptions vrrTimingOptions, bool ultraLowLatencyVrr,
                            bool enableVideoSuperResolution,
                            bool fractionalVsync)
{
    DECODER_PARAMETERS params = {};

    // We should never have vsync enabled for test-mode.
    // It introduces unnecessary delay for renderers that may
    // block while waiting for a backbuffer swap.
    SDL_assert(!enableVsync || !testOnly);
    SDL_assert(!enableVrr || !testOnly);

    params.width = width;
    params.height = height;
    params.frameRate = frameRate;
    params.videoFormat = videoFormat;
    params.window = window;
    params.enableVsync = enableVsync;
    params.enableFramePacing = enableFramePacing;
    params.enableVrr = enableVrr;
    params.ultraLowLatencyVrr = ultraLowLatencyVrr;
    // Playback already sets enableVrr; the probe uses preferVrrRenderer alone so
    // it can match that renderer/color policy without starting VRR presentation.
    params.preferVrrRenderer = preferVrrRenderer || enableVrr;
    params.vrrLatencyMode = vrrLatencyMode;
    params.vrrTimingOptions = vrrTimingOptions;
    params.gamescopeMailbox = gamescopeMailbox;
    params.gamescopeRepaint = gamescopeRepaint;
    params.smoothVrrFrameTiming = smoothVrrFrameTiming;
    params.vrrDisplayRefreshHz = vrrDisplayRefreshHz;
    params.enableVideoSuperResolution = enableVideoSuperResolution && !testOnly;
    params.fractionalVsync = fractionalVsync && !testOnly;
    params.testOnly = testOnly;
    params.vds = vds;
    params.renderer = renderer;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "V-sync %s",
                enableVsync ? "enabled" : "disabled");
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "VRR %s",
                enableVrr ? "enabled" : "disabled");
    if (params.preferVrrRenderer && !enableVrr) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "VRR renderer policy active for probe; VRR presentation disabled");
    }

#ifdef HAVE_SLVIDEO
    // SLVideo owns its own presentation path and has no VRR backend. Try it
    // as the normal fixed-presentation fallback without passing a misleading
    // active-VRR request; if it cannot initialize, FFmpeg still receives the
    // original parameters and may provide a real VRR-capable renderer.
    DECODER_PARAMETERS slVideoParams = params;
    slVideoParams.enableVrr = false;
    slVideoParams.vrrDisplayRefreshHz = 0;
    chosenDecoder = new SLVideoDecoder(testOnly);
    if (chosenDecoder->initialize(&slVideoParams)) {
        if (enableVrr) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR pacing unavailable: unsupported renderer (SLVideo); using fixed presentation");
            if (effectiveVrr != nullptr) {
                // Keep the session snapshot aligned with the decoder that was
                // actually selected without changing the stored preference.
                *effectiveVrr = false;
            }
        }
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "SLVideo video decoder chosen");
        return true;
    }
    else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Unable to load SLVideo decoder");
        delete chosenDecoder;
        chosenDecoder = nullptr;
    }
#endif

#ifdef HAVE_FFMPEG
    chosenDecoder = new FFmpegVideoDecoder(testOnly);
    if (chosenDecoder->initialize(&params)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "FFmpeg-based video decoder chosen");
        return true;
    }
    else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Unable to load FFmpeg decoder");
        delete chosenDecoder;
        chosenDecoder = nullptr;
    }
#endif

#if !defined(HAVE_FFMPEG) && !defined(HAVE_SLVIDEO)
#error No video decoding libraries available!
#endif

    // If we reach this, we didn't initialize any decoders successfully
    return false;
}

int Session::drSetup(int videoFormat, int width, int height, int frameRate, void *, int)
{
    s_ActiveSession->m_ActiveVideoFormat = videoFormat;
    s_ActiveSession->m_ActiveVideoWidth = width;
    s_ActiveSession->m_ActiveVideoHeight = height;
    s_ActiveSession->m_ActiveVideoFrameRate = frameRate;

    // Defer decoder setup until we've started streaming so we
    // don't have to hide and show the SDL window (which seems to
    // cause pointer hiding to break on Windows).

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Video stream is %dx%dx%d (format 0x%x)",
                width, height, frameRate, videoFormat);

    // The RTSP handshake is done, so moonlight-common-c now knows whether the
    // host really offered PyroWave (SCM bit plus DESCRIBE markers).
    if (videoFormat & VIDEO_FORMAT_MASK_PYROWAVE) {
        // The PyroWave bitstream has no version field; the host advertises the
        // codec commit it encodes with, which must be in our bitstream family (v1).
        const char* hostBitstream = LiGetHostPyroWaveBitstreamId();
        if (hostBitstream == nullptr || hostBitstream[0] == 0) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "PyroWave host did not advertise its bitstream; this client decodes %s (e.g. %s)",
                        PYROWAVE_BITSTREAM_FAMILY, PYROWAVE_BITSTREAM_ID);
        }
        else if (!LiIsPyroWaveBitstreamCompatible(hostBitstream)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "PyroWave bitstream mismatch: host %s is not a known %s revision. Frames may not decode.",
                        hostBitstream, PYROWAVE_BITSTREAM_FAMILY);
        }
    }
    else if (s_ActiveSession->m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave was requested but %s; using format 0x%x instead",
                    LiIsHostPyroWaveCapable() ? "the host chose another codec for this launch" :
                                                "the host did not offer it during the RTSP handshake",
                    videoFormat);
    }

    return 0;
}

int Session::drSubmitDecodeUnit(PDECODE_UNIT du)
{
    s_ActiveSession->m_HasReceivedVideo = true;
    DebugMode::count(DebugMode::FramesReceived);

    // Use a lock since we'll be yanking this decoder out
    // from underneath the session when we initiate destruction.
    // We need to destroy the decoder on the main thread to satisfy
    // some API constraints (like DXVA2). If we can't acquire it,
    // that means the decoder is about to be destroyed, so we can
    // safely return DR_OK and wait for the IDR frame request by
    // the decoder reinitialization code.

    if (SDL_TryLockMutex(s_ActiveSession->m_DecoderLock) == 0) {
        IVideoDecoder* decoder = s_ActiveSession->m_VideoDecoder;
        if (decoder != nullptr) {
            int ret = decoder->submitDecodeUnit(du);
            SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
            if (ret == DR_NEED_IDR) {
                DebugMode::count(DebugMode::FramesNeedIdr);
            }
            return ret;
        }
        else {
            SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
            DebugMode::count(DebugMode::FramesNoDecoder);
            return DR_OK;
        }
    }
    else {
        // Decoder is going away. Ignore anything coming in until
        // the lock is released.
        DebugMode::count(DebugMode::FramesNoDecoder);
        return DR_OK;
    }
}

void Session::getDecoderInfo(SDL_Window* window,
                             bool& isHardwareAccelerated, bool& isFullScreenOnly,
                             bool& isHdrSupported, QSize& maxResolution)
{
    IVideoDecoder* decoder;

    // Since AV1 support on the host side is in its infancy, let's not consider
    // _only_ a working AV1 decoder to be acceptable and still show the warning
    // dialog indicating lack of hardware decoding support.

    // Try an HEVC Main10 decoder first to see if we have HDR support
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H265_MAIN10, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        isHdrSupported = decoder->isHdrSupported();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }

    // Try an AV1 Main10 decoder next to see if we have HDR support
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_AV1_MAIN10, 1920, 1080, 60,
                      false, false, true, decoder)) {
        // If we've got a working AV1 Main 10-bit decoder, we'll enable the HDR checkbox
        // but we will still continue probing to get other attributes for HEVC or H.264
        // decoders. See the AV1 comment at the top of the function for more info.
        isHdrSupported = decoder->isHdrSupported();
        delete decoder;
    }
    else {
        // If we found no hardware decoders with HDR, check for a renderer
        // that supports HDR rendering with software decoded frames.
        if (chooseDecoder(StreamingPreferences::VDS_FORCE_SOFTWARE,
                          StreamingPreferences::RS_PROBE_ONLY,
                          window, VIDEO_FORMAT_H265_MAIN10, 1920, 1080, 60,
                          false, false, true, decoder) ||
            chooseDecoder(StreamingPreferences::VDS_FORCE_SOFTWARE,
                          StreamingPreferences::RS_PROBE_ONLY,
                          window, VIDEO_FORMAT_AV1_MAIN10, 1920, 1080, 60,
                          false, false, true, decoder)) {
            isHdrSupported = decoder->isHdrSupported();
            delete decoder;
        }
        else {
            // We weren't compiled with an HDR-capable renderer or we don't
            // have the required GPU driver support for any HDR renderers.
            isHdrSupported = false;
        }
    }

    // Try a regular hardware accelerated HEVC decoder now
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H265, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }


#if 0 // See AV1 comment at the top of this function
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_AV1_MAIN8, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }
#endif

    // If we still didn't find a hardware decoder, try H.264 now.
    // This will fall back to software decoding, so it should always work.
    if (chooseDecoder(StreamingPreferences::VDS_AUTO,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H264, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Failed to find ANY working H.264 or HEVC decoder!");
}

Session::DecoderAvailability
Session::getDecoderAvailability(SDL_Window* window,
                                StreamingPreferences::VideoDecoderSelection vds,
                                int videoFormat, int width, int height, int frameRate)
{
    IVideoDecoder* decoder;

    if (!chooseDecoder(vds,
                       StreamingPreferences::RS_PROBE_ONLY,
                       window, videoFormat, width, height, frameRate,
                       false, false, true, decoder)) {
        return DecoderAvailability::None;
    }

    bool hw = decoder->isHardwareAccelerated();

    delete decoder;

    return hw ? DecoderAvailability::Hardware : DecoderAvailability::Software;
}

bool Session::populateDecoderProperties(SDL_Window* window, int frameRate, bool probeMacUltraLowLatency)
{
    IVideoDecoder* decoder;

    // Match playback's renderer selection and VRR preference so that the host
    // color-range request is valid for the renderer that will present.
    // Test-only probing must not start VRR presentation.
    if (!chooseDecoder(m_PresentationSettings.decoderSelection,
                       m_PresentationSettings.rendererSelection,
                       window,
                       m_SupportedVideoFormats.first(),
                       m_StreamConfig.width,
                       m_StreamConfig.height,
                       frameRate,
                       false, false, true, decoder,
                       false,
                       m_PresentationSettings.enableVrr)) {
        return false;
    }

    std::unique_ptr<IVideoDecoder> decoderOwner(decoder);
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    if (probeMacUltraLowLatency) {
        auto* ffmpeg = dynamic_cast<FFmpegVideoDecoder*>(decoder);
        if (ffmpeg == nullptr || !ffmpeg->probeUltraLowLatencyVrr()) {
            return false;
        }
        const auto timing = queryMacDisplayTiming(window);
        if (!timing.nativeFullscreen || !timing.matchesExternalVariableRefresh(m_MacUltraLowLatencyTarget)) {
            return false;
        }
    }
#else
    Q_UNUSED(probeMacUltraLowLatency);
#endif

    m_VideoCallbacks.capabilities = decoder->getDecoderCapabilities();
    if (m_VideoCallbacks.capabilities & CAPABILITY_PULL_RENDERER) {
        // It is an error to pass a push callback when in pull mode
        m_VideoCallbacks.submitDecodeUnit = nullptr;
    }
    else {
        m_VideoCallbacks.submitDecodeUnit = drSubmitDecodeUnit;
    }

    if (Utils::getEnvironmentVariableOverride("COLOR_SPACE_OVERRIDE", &m_StreamConfig.colorSpace)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using colorspace override: %d",
                    m_StreamConfig.colorSpace);
    }
    else {
        m_StreamConfig.colorSpace = decoder->getDecoderColorspace();
    }

    if (Utils::getEnvironmentVariableOverride("COLOR_RANGE_OVERRIDE", &m_StreamConfig.colorRange)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using color range override: %d",
                    m_StreamConfig.colorRange);
    }
    else {
        m_StreamConfig.colorRange = decoder->getDecoderColorRange();
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Negotiated host color range: %s (VRR renderer policy %s)",
                m_StreamConfig.colorRange == COLOR_RANGE_FULL ? "full" : "limited",
                m_PresentationSettings.enableVrr ? "active" : "inactive");

    if (decoder->isAlwaysFullScreen()) {
        m_IsFullScreen = true;
    }

    return true;
}

Session::Session(QSharedPointer<NvComputer> computer, NvApp& app, StreamingPreferences *preferences)
    : m_Preferences(preferences ? preferences : StreamingPreferences::get()),
      m_IsFullScreen(m_Preferences->windowMode != StreamingPreferences::WM_WINDOWED || !WMUtils::isRunningDesktopEnvironment()),
      m_Computer(computer),
      m_App(app),
      m_Window(nullptr),
      m_VideoDecoder(nullptr),
      m_DecoderLock(SDL_CreateMutex()),
      m_AudioMuted(false),
      m_QtWindow(nullptr),
      m_UnexpectedTermination(true), // Failure prior to streaming is unexpected
      m_TerminationErrorCode(0),
      m_InputHandler(nullptr),
      m_MouseEmulationRefCount(0),
      m_FlushingWindowEventsRef(0),
      m_VirtualDisplayRequest(-1),
      m_VirtualDisplayScaleFactor(0),
      m_ShouldExit(false),
      m_ConnectionInterrupted(false),
      m_Reconnecting(false),
      m_ReconnectRenderer(nullptr),
      m_ReconnectRendererFailed(false),
      m_HasReceivedVideo(false),
      m_LastTerminationErrorCode(0),
      m_StreamSettingsChangePending(false),
      m_StreamSettingsChangeCancelled(false),
      m_PendingStreamWidth(0),
      m_PendingStreamHeight(0),
      m_PendingStreamFps(0),
      m_AsyncConnectionSuccess(false),
      m_PortTestResults(0),
      m_OpusDecoder(nullptr),
      m_AudioRenderer(nullptr),
      m_AudioSampleCount(0),
      m_DropAudioEndTime(0),
      m_HostRuntimeControl(nullptr)
{
}

Session::~Session()
{
    // NB: This may not get destroyed for a long time! Don't put any non-trivial cleanup here.
    // Use Session::exec() or DeferredSessionCleanupTask instead.

    SDL_DestroyMutex(m_DecoderLock);
}

void Session::snapshotPresentationSettings(SDL_Window* window)
{
    const bool requestedVrr = m_Preferences->enableVrr;
    m_PresentationSettings.decoderSelection = m_Preferences->videoDecoderSelection;
    m_PresentationSettings.rendererSelection = m_Preferences->rendererSelection;
    m_PresentationSettings.effectiveWindowMode = m_Preferences->windowMode;

    int strictRefreshRate = 0;
    const bool hasStrictRefreshRate = StreamUtils::tryGetDisplayRefreshRate(window, strictRefreshRate);
    m_PresentationSettings.refreshRate = hasStrictRefreshRate ? strictRefreshRate : 0;
    m_PresentationSettings.ultraLowLatencyVrr = false;
    if (requestedVrr && m_Preferences->enableVsync && m_Preferences->ultraLowLatencyVrr &&
            hasStrictRefreshRate) {
        m_PresentationSettings.ultraLowLatencyVrr =
            StreamUtils::supportsUltraLowLatencyVrr(window, strictRefreshRate, m_Preferences->enableHdr);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: %s, streaming at %d FPS",
                    m_PresentationSettings.ultraLowLatencyVrr ? "native presenter qualified" : "native presenter unavailable",
                    m_StreamConfig.fps);

    }

    // Retain the legacy V-sync behavior when display information is incomplete,
    // but do not use its 60 Hz fallback to qualify VRR.
    const int vsyncRefreshRate = hasStrictRefreshRate ? strictRefreshRate : 60;
    if (!hasStrictRefreshRate) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Refresh rate unavailable; assuming 60 Hz for legacy pacing");
    }
    m_PresentationSettings.effectiveVsync = m_Preferences->enableVsync;
    if (m_PresentationSettings.effectiveVsync && vsyncRefreshRate + 5 < m_StreamConfig.fps) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Disabling V-sync because refresh rate limit exceeded");
        m_PresentationSettings.effectiveVsync = false;
    }

    m_PresentationSettings.enableFramePacing = m_PresentationSettings.effectiveVsync &&
                                               m_Preferences->framePacing;
    m_PresentationSettings.enableVrr = false;
    m_PresentationSettings.vrrLatencyMode = m_Preferences->vrrLatencyMode;
    m_PresentationSettings.vrrTimingOptions = m_Preferences->vrrTimingOptions();
    m_PresentationSettings.gamescopeRepaint = false; // Retired repaint experiment.
    m_PresentationSettings.gamescopeMailbox = false; // Retired Mailbox experiment.
    m_PresentationSettings.smoothVrrFrameTiming = m_Preferences->smoothVrrFrameTiming;
    m_PresentationSettings.videoSuperResolution = m_Preferences->videoSuperResolution;
    m_PresentationSettings.fractionalVsync = m_Preferences->fractionalVsync;

    if (requestedVrr) {
        bool hasAdaptiveDisplay = true;
#ifdef Q_OS_DARWIN
        hasAdaptiveDisplay = queryMacDisplayTiming(window).supportsVariableRefresh();
        if (!hasAdaptiveDisplay) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR disabled: the current Mac display has no variable-refresh range");
        }
#endif
        const bool hasAdaptiveHeadroom = hasStrictRefreshRate &&
            VrrRatePolicy::hasAdaptiveHeadroom(m_StreamConfig.fps,
                                               strictRefreshRate);
        if (!hasStrictRefreshRate) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR disabled: invalid display refresh");
        }
        if (!m_PresentationSettings.effectiveVsync) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR disabled: ineffective V-sync");
        }
        if (hasStrictRefreshRate && m_PresentationSettings.effectiveVsync &&
                !hasAdaptiveHeadroom) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR disabled: %d FPS exceeds the display maximum of %d Hz",
                        m_StreamConfig.fps, strictRefreshRate);
        }
        if (hasStrictRefreshRate && m_PresentationSettings.effectiveVsync &&
                hasAdaptiveHeadroom && hasAdaptiveDisplay) {
            m_PresentationSettings.enableVrr = true;
            m_PresentationSettings.effectiveWindowMode = StreamingPreferences::WM_FULLSCREEN_DESKTOP;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR requested at %d Hz; forcing borderless desktop fullscreen for this session",
                        strictRefreshRate);
        }
    }

    // A rejected VRR request still uses the seamless fixed-V-sync fallback.
    // Keep that fallback paced even when the separate frame-pacing preference
    // is off, matching renderer-level VRR rejection later in initialization.
    if (requestedVrr &&
            !m_PresentationSettings.enableVrr &&
            m_PresentationSettings.effectiveVsync) {
        m_PresentationSettings.enableFramePacing = true;
    }

    // This is session-local state.  The stored window preference remains
    // untouched, so disabling VRR for a later stream returns to that choice.
    m_IsFullScreen = m_PresentationSettings.effectiveWindowMode != StreamingPreferences::WM_WINDOWED ||
                     !WMUtils::isRunningDesktopEnvironment();

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Presentation snapshot: V-sync %s, VRR requested %s, VRR enabled %s, refresh %d Hz, window mode %d",
                m_PresentationSettings.effectiveVsync ? "enabled" : "disabled",
                requestedVrr ? "yes" : "no",
                m_PresentationSettings.enableVrr ? "yes" : "no",
                m_PresentationSettings.refreshRate,
                static_cast<int>(m_PresentationSettings.effectiveWindowMode));
}

void Session::resolveLaunchDisplayMode(const QSize& decoderMaxResolution)
{
    m_LaunchWidth = m_Preferences->width;
    m_LaunchHeight = m_Preferences->height;
    m_LaunchFps = m_Preferences->fps;

    const bool followResolution = m_Preferences->followsDisplayResolutionForLaunch();
    const bool followFps = m_Preferences->followsDisplayFpsForLaunch();
    if (!followResolution && !followFps) {
        return;
    }

    // The stream window opens on the screen showing Moonlight's UI
    QScreen* screen = m_QtWindow != nullptr ? m_QtWindow->screen() : nullptr;
    if (screen == nullptr) {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Match the display: no screen; using the saved %dx%d at %d FPS",
                    m_LaunchWidth, m_LaunchHeight, m_LaunchFps);
        return;
    }

    if (followResolution) {
        QSize native, safeArea;
        QSize followed;
        if (StreamUtils::getNativeModeForScreen(screen, native, safeArea)) {
            // A notched Mac: below the notch, as Moonlight places a
            // non-exclusive fullscreen stream by default; the whole panel
            // with exclusive fullscreen (see the notch handling below).
            const QSize display = (safeArea.isValid() && safeArea != native &&
                                   m_Preferences->windowMode != StreamingPreferences::WM_FULLSCREEN) ?
                                      safeArea : native;
            followed = StreamingPreferences::followedDisplayResolution(display, decoderMaxResolution);
            if (!followed.isValid()) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Match the display: %dx%d is unsupported (decoder maximum %dx%d); using the saved resolution",
                            display.width(), display.height(),
                            decoderMaxResolution.width(), decoderMaxResolution.height());
            }
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Match the display: no native mode for screen '%s'; using the saved resolution",
                        qPrintable(screen->name()));
        }
        if (followed.isValid()) {
            m_LaunchWidth = followed.width();
            m_LaunchHeight = followed.height();
        }
    }

    if (followFps) {
        const int followed = StreamingPreferences::followedDisplayFps(screen->refreshRate());
        if (followed > 0) {
            m_LaunchFps = followed;
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Match the display: refresh rate %.2f Hz is unusable; using the saved frame rate",
                        screen->refreshRate());
        }
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Match the display (screen '%s'): streaming %dx%d at %d FPS (saved setting %dx%d at %d FPS)",
                qPrintable(screen->name()), m_LaunchWidth, m_LaunchHeight, m_LaunchFps,
                m_Preferences->width, m_Preferences->height, m_Preferences->fps);
}

bool Session::initialize(QQuickWindow* qtWindow, QSize decoderMaxResolution)
{
    m_QtWindow = qtWindow;

    // Wait for any previous session to finish tearing down connection/SDL state
    // before probing video decoders or SDL audio.
    s_ActiveSessionSemaphore.acquire();
    s_ActiveSessionSemaphore.release();

#ifdef Q_OS_DARWIN
    // The notch handling below needs the launch resolution before SDL starts
    resolveLaunchDisplayMode(decoderMaxResolution);

    if (qEnvironmentVariableIntValue("I_WANT_BUGGY_FULLSCREEN") == 0) {
        // If we have a notch and the user specified one of the two native display modes
        // (notched or notchless), override the fullscreen mode to ensure it works as expected.
        // - SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=0 will place the video underneath the notch
        // - SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=1 will place the video below the notch
        bool shouldUseFullScreenSpaces = m_Preferences->windowMode != StreamingPreferences::WM_FULLSCREEN;
        SDL_DisplayMode desktopMode;
        SDL_Rect safeArea;
        for (int displayIndex = 0; StreamUtils::getNativeDesktopMode(displayIndex, &desktopMode, &safeArea); displayIndex++) {
            // Check if this display has a notch (safeArea != desktopMode)
            if (desktopMode.h != safeArea.h || desktopMode.w != safeArea.w) {
                // Check if we're trying to stream at the full native resolution (including notch)
                if (m_LaunchWidth == desktopMode.w && m_LaunchHeight == desktopMode.h) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Overriding default fullscreen mode for native fullscreen resolution");
                    shouldUseFullScreenSpaces = false;
                    break;
                }
                else if (m_LaunchWidth == safeArea.w && m_LaunchHeight == safeArea.h) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Overriding default fullscreen mode for native safe area resolution");
                    shouldUseFullScreenSpaces = true;
                    break;
                }
            }
        }

        // Using modesetting on modern versions of macOS is extremely unreliable
        // and leads to hangs, deadlocks, and other nasty stuff. The only time
        // people seem to use it is to get the full screen on notched Macs,
        // which setting SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=1 also accomplishes
        // with much less headache.
        //
        // https://github.com/moonlight-stream/moonlight-qt/issues/973
        // https://github.com/moonlight-stream/moonlight-qt/issues/999
        // https://github.com/moonlight-stream/moonlight-qt/issues/1211
        // https://github.com/moonlight-stream/moonlight-qt/issues/1218
        SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, shouldUseFullScreenSpaces ? "1" : "0");
    }

    // SDL caches this hint when its Cocoa video driver starts. Adaptive-Sync
    // presentation needs native fullscreen, including on an external display;
    // the saved window preference or notch override must not select the older
    // borderless path for a requested VRR session.
    if (m_Preferences->enableVrr && m_Preferences->enableVsync) {
        SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "1");
    }
#endif

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_VIDEO) failed: %s",
                     SDL_GetError());
        QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
        deleteLater();
        return false;
    }

    // Stop text input. SDL enables it by default
    // when we initialize the video subsystem, but this
    // causes an IME popup when certain keys are held down
    // on macOS.
    SDL_StopTextInput();

#ifndef Q_OS_DARWIN
    // Outside macOS the display's native mode comes from SDL
    resolveLaunchDisplayMode(decoderMaxResolution);
#endif

    LiInitializeStreamConfiguration(&m_StreamConfig);
    m_StreamConfig.width = m_LaunchWidth;
    m_StreamConfig.height = m_LaunchHeight;

    int x, y, width, height;
    getWindowDimensions(m_StreamConfig.width, m_StreamConfig.height, false, x, y, width, height);

    // Create a hidden window to use for decoder initialization tests
    SDL_Window* testWindow = StreamUtils::createTestWindow();
    if (!testWindow) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to create window for hardware decode test: %s",
                     SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
        deleteLater();
        return false;
    }

    // createTestWindow() normally starts on display zero.  Move it to the
    // display selected for the real streaming window before snapshotting the
    // refresh rate, otherwise a multi-monitor session could qualify VRR using
    // the wrong panel's refresh.
    SDL_SetWindowPosition(testWindow, x, y);

    qInfo() << "Server GPU:" << m_Computer->gpuModel;
    qInfo() << "Server GFE version:" << m_Computer->gfeVersion;

    LiInitializeVideoCallbacks(&m_VideoCallbacks);
    m_VideoCallbacks.setup = drSetup;

    m_StreamConfig.fps = m_LaunchFps;
    snapshotPresentationSettings(testWindow);
    // The automatic default bitrate follows a mode taken from the display
    m_StreamConfig.bitrate = m_Preferences->bitrateForLaunchMode(m_LaunchWidth, m_LaunchHeight, m_LaunchFps);

#ifndef STEAM_LINK
    // Opt-in to all encryption features if we detect that the platform
    // has AES cryptography acceleration instructions and more than 2 cores.
    if (StreamUtils::hasFastAes() && SDL_GetCPUCount() > 2) {
        m_StreamConfig.encryptionFlags = ENCFLG_ALL;
    }
    else {
        // Enable audio encryption as long as we're not on Steam Link.
        // That hardware can hardly handle Opus decoding at all.
        m_StreamConfig.encryptionFlags = ENCFLG_AUDIO;
    }
#endif

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Video bitrate: %d kbps",
                m_StreamConfig.bitrate);

    regenerateRemoteInputKey();

    switch (m_Preferences->audioConfig)
    {
    case StreamingPreferences::AC_STEREO:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
        break;
    case StreamingPreferences::AC_51_SURROUND:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_51_SURROUND;
        break;
    case StreamingPreferences::AC_71_SURROUND:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_71_SURROUND;
        break;
    }

    LiInitializeAudioCallbacks(&m_AudioCallbacks);
    m_AudioCallbacks.init = arInit;
    m_AudioCallbacks.cleanup = arCleanup;
    m_AudioCallbacks.decodeAndPlaySample = arDecodeAndPlaySample;
    m_AudioCallbacks.capabilities = getAudioRendererCapabilities(m_StreamConfig.audioConfiguration);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Audio channel count: %d",
                CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration));
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Audio channel mask: %X",
                CHANNEL_MASK_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration));

    // Start with all codecs and profiles in priority order
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_HIGH10_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_MAIN10);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_REXT10_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_MAIN10);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_HIGH8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_MAIN8);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_REXT8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H264_HIGH8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H264);

    switch (m_Preferences->videoCodecConfig)
    {
    case StreamingPreferences::VCC_AUTO:
    {
        // Codecs are checked in order of ascending decode complexity to ensure
        // the the deprioritized list prefers lighter codecs for software decoding

        // H.264 is already the lowest priority codec, so we don't need to do
        // any probing for deprioritization for it here.

        auto hevcDA = getDecoderAvailability(testWindow,
                                             m_Preferences->videoDecoderSelection,
                                             m_Preferences->enableYUV444 ?
                                                 (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_REXT10_444 : VIDEO_FORMAT_H265_REXT8_444) :
                                                 (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_MAIN10 : VIDEO_FORMAT_H265),
                                             m_StreamConfig.width,
                                             m_StreamConfig.height,
                                             m_StreamConfig.fps);
        if (hevcDA == DecoderAvailability::None && m_Preferences->enableHdr) {
            // Remove all 10-bit HEVC profiles
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265 & VIDEO_FORMAT_MASK_10BIT);

            // Check if we have 10-bit AV1 support
            auto av1DA = getDecoderAvailability(testWindow,
                                                m_Preferences->videoDecoderSelection,
                                                m_Preferences->enableYUV444 ? VIDEO_FORMAT_AV1_HIGH10_444 : VIDEO_FORMAT_AV1_MAIN10,
                                                m_StreamConfig.width,
                                                m_StreamConfig.height,
                                                m_StreamConfig.fps);
            if (av1DA == DecoderAvailability::None) {
                // Remove all 10-bit AV1 profiles
                m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_AV1 & VIDEO_FORMAT_MASK_10BIT);

                // There are no available 10-bit profiles, so reprobe for 8-bit HEVC
                // and we'll proceed as normal for an SDR streaming scenario.
                SDL_assert(!(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT));
                hevcDA = getDecoderAvailability(testWindow,
                                                m_Preferences->videoDecoderSelection,
                                                m_Preferences->enableYUV444 ? VIDEO_FORMAT_H265_REXT8_444 : VIDEO_FORMAT_H265,
                                                m_StreamConfig.width,
                                                m_StreamConfig.height,
                                                m_StreamConfig.fps);
            }
        }

        if (hevcDA != DecoderAvailability::Hardware) {
            // Deprioritize HEVC unless the user forced software decoding and enabled HDR.
            // We need HEVC in that case because we cannot support 10-bit content with H.264,
            // which would ordinarily be prioritized for software decoding performance.
            if (m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE || !m_Preferences->enableHdr) {
                m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_H265);
            }
        }

        // Deprioritize AV1 unless we can't hardware decode HEVC, and have HDR enabled
        // or we're on Windows or a non-x86 Linux/BSD.
        //
        // Normally, we'd assume hardware that can't decode HEVC definitely can't decode
        // AV1 either, and we wouldn't even bother probing for AV1 support. However, some
        // Windows business systems have HEVC support disabled in firmware from the factory,
        // yet they can still decode AV1 in hardware. To avoid falling back to H.264 on
        // these systems, we don't deprioritize AV1. This firmware-based HEVC licensing
        // behavior seems to be unique to Windows, and Linux on the same system is able
        // to decode HEVC in hardware normally using VAAPI.
        // https://www.reddit.com/r/GeForceNOW/comments/1omsckt/psa_be_wary_of_purchasing_dell_computers_with/
        //
        // Some embedded Linux platforms have incomplete V4L2 decoding support which can
        // lead to unusual cases where a system might support H.264 and AV1 but not HEVC,
        // even if the underlying hardware supports all three. RK3588 is an example of
        // such a SoC. To handle this situation, we will also probe for AV1 if we're on
        // a non-x86 non-macOS UNIX system.
        //
        // We want to keep AV1 at the top of the list for HDR with software decoding
        // because dav1d is higher performance than FFmpeg's HEVC software decoder.
        if (hevcDA == DecoderAvailability::Hardware
#if !defined(Q_OS_WIN32) && (!(defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)) || defined(Q_PROCESSOR_X86))
            || !m_Preferences->enableHdr
#endif
            ) {
            m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_AV1);
        }
        else if (!m_Preferences->enableHdr &&
                   getDecoderAvailability(testWindow,
                                          m_Preferences->videoDecoderSelection,
                                          m_Preferences->enableYUV444 ? VIDEO_FORMAT_AV1_HIGH8_444 : VIDEO_FORMAT_AV1_MAIN8,
                                          m_StreamConfig.width,
                                          m_StreamConfig.height,
                                          m_StreamConfig.fps) != DecoderAvailability::Hardware) {
            m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_AV1);
        }

#ifdef Q_OS_DARWIN
        {
            // Prior to GFE 3.11, GFE did not allow us to constrain
            // the number of reference frames, so we have to fixup the SPS
            // to allow decoding via VideoToolbox on macOS. Since we don't
            // have fixup code for HEVC, just avoid it if GFE is too old.
            QVector<int> gfeVersion = NvHTTP::parseQuad(m_Computer->gfeVersion);
            if (gfeVersion.value(0) < 3 ||
                (gfeVersion.value(0) == 3 && gfeVersion.value(1) < 11)) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Disabling HEVC on macOS due to old GFE version");
                m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265);
            }
        }
#endif
        break;
    }
    case StreamingPreferences::VCC_FORCE_H264:
        m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H264);
        break;
    case StreamingPreferences::VCC_FORCE_HEVC:
    case StreamingPreferences::VCC_FORCE_HEVC_HDR_DEPRECATED:
        m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H265);
        break;
    case StreamingPreferences::VCC_FORCE_AV1:
        // We'll try to fall back to HEVC first if AV1 fails. We'd rather not fall back
        // straight to H.264 if the user asked for AV1 and the host doesn't support it.
        m_SupportedVideoFormats.removeByMask(~(VIDEO_FORMAT_MASK_AV1 | VIDEO_FORMAT_MASK_H265));
        break;
    case StreamingPreferences::VCC_FORCE_PYROWAVE:
        // PyroWave is only ever used on request, since it needs a wired link with
        // hundreds of Mbps to spare. Retain a conventional HDR path when
        // available, plus H.264 for SDR. Apply the user's HDR and chroma below.
        m_SupportedVideoFormats.removeByMask(~(VIDEO_FORMAT_MASK_H264 |
            ((VIDEO_FORMAT_MASK_H265 | VIDEO_FORMAT_MASK_AV1) & VIDEO_FORMAT_MASK_10BIT)));
        m_SupportedVideoFormats.prepend(VIDEO_FORMAT_PYROWAVE);
        m_SupportedVideoFormats.prepend(VIDEO_FORMAT_PYROWAVE_444);
        m_SupportedVideoFormats.prepend(VIDEO_FORMAT_PYROWAVE_HDR10);
        m_SupportedVideoFormats.prepend(VIDEO_FORMAT_PYROWAVE_HDR10_444);
        break;
    }

    // NB: Since deprioritization puts codecs in reverse order (at the bottom of the list),
    // we want to deprioritize for the most critical attributes last to ensure they are the
    // lowest priority codecs during server negotiation. Here we do that with YUV 4:4:4 and
    // HDR to ensure we never pick a codec profile that doesn't meet the user's requirement
    // if we can avoid it.

    // Mask off YUV 4:4:4 codecs if the option is not enabled
    if (!m_Preferences->enableYUV444) {
        m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_YUV444);
    }
    else {
        // Deprioritize YUV 4:2:0 codecs if the user wants YUV 4:4:4
        //
        // NB: Since this happens first before deprioritizing HDR, we will
        // pick a YUV 4:4:4 profile instead of a 10-bit profile if they
        // aren't both available together for any codec.
        m_SupportedVideoFormats.deprioritizeByMask(~VIDEO_FORMAT_MASK_YUV444);
    }

    // Mask off 10-bit codecs if HDR is not enabled
    if (!m_Preferences->enableHdr) {
        m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
    }
    else {
        // Deprioritize 8-bit codecs if HDR is enabled
        m_SupportedVideoFormats.deprioritizeByMask(~VIDEO_FORMAT_MASK_10BIT);
    }

    if (m_PresentationSettings.enableVrr) {
        // The session snapshot has already established that this is an active
        // VRR request.  Do not overwrite the saved mode, but always create the
        // streaming window in the compatible borderless mode.
        m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
    }
    else {
        switch (m_PresentationSettings.effectiveWindowMode)
        {
        default:
            // Normally we'd default to fullscreen desktop when starting in windowed
            // mode, but in the case of a slow GPU, we want to use real fullscreen
            // to allow the display to assist with the video scaling work.
            if (WMUtils::isGpuSlow()) {
                m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
                break;
            }
            // Fall-through
        case StreamingPreferences::WM_FULLSCREEN_DESKTOP:
            // Only use full-screen desktop mode if we're running a desktop environment
            if (WMUtils::isRunningDesktopEnvironment()) {
                m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
                break;
            }
            // Fall-through
        case StreamingPreferences::WM_FULLSCREEN:
#ifdef Q_OS_DARWIN
            if (qEnvironmentVariableIntValue("I_WANT_BUGGY_FULLSCREEN") == 0) {
                // Don't use "real" fullscreen on macOS by default. See comments above.
                m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
            }
            else {
                m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
            }
#else
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
#endif
            break;
        }
    }

#if !SDL_VERSION_ATLEAST(2, 0, 11)
    // HACK: Using a full-screen window breaks mouse capture on the Pi's LXDE
    // GUI environment. Force the session to use windowed mode (which won't
    // really matter anyway because the MMAL renderer always draws full-screen).
    if (!m_PresentationSettings.enableVrr && qgetenv("DESKTOP_SESSION") == "LXDE-pi") {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Forcing windowed mode on LXDE-Pi");
        m_FullScreenFlag = 0;
    }
#endif

    // Snapshot an alternative codec before force-AV1 validation removes it.
    // Match HDR/chroma and require hardware decoding at this stream size.
    m_HevcPacingAlternative = (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_AV1) &&
        m_Computer->maxLumaPixelsHEVC != 0 &&
        getDecoderAvailability(testWindow, m_Preferences->videoDecoderSelection,
            m_Preferences->enableYUV444 ?
                (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_REXT10_444 : VIDEO_FORMAT_H265_REXT8_444) :
                (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_MAIN10 : VIDEO_FORMAT_H265),
            m_StreamConfig.width, m_StreamConfig.height, m_StreamConfig.fps) == DecoderAvailability::Hardware;

    // Check for validation errors/warnings and emit
    // signals for them, if appropriate
    bool ret = validateLaunch(testWindow);

    if (ret) {
        // Video format is now locked in
        m_StreamConfig.supportedVideoFormats = m_SupportedVideoFormats.front();

        // A host can advertise PyroWave in serverinfo yet leave it out of its
        // RTSP DESCRIBE response. Also offer the standard codec this launch
        // would use without PyroWave, so it falls back instead of failing.
        // The launch HDR mode follows the offered formats, so an 8-bit PyroWave
        // launch only takes an 8-bit fallback (HDR mode as for PyroWave alone).
        if (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) {
            const bool pyroWave10Bit = (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) != 0;
            for (const int format : m_SupportedVideoFormats) {
                if (!(format & VIDEO_FORMAT_MASK_PYROWAVE) &&
                        (pyroWave10Bit || !(format & VIDEO_FORMAT_MASK_10BIT))) {
                    m_StreamConfig.supportedVideoFormats |= format;
                    break;
                }
            }
        }

        // Populate decoder-dependent properties.
        // Must be done after validateLaunch() since m_StreamConfig is finalized.
        ret = populateDecoderProperties(testWindow, m_StreamConfig.fps);
        if (!ret) {
            emit displayLaunchError(tr("Unable to initialize video decoder. Please check your streaming settings and try again."));
        }
    }

    SDL_DestroyWindow(testWindow);

    if (!ret) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);
        deleteLater();
        return false;
    }

    return true;
}

// Builds a test decoder for the PyroWave format this launch would use (the
// front of the list). If that is 10-bit (HDR on) and fails, retry the 8-bit
// format with the same chroma, like Android: keep PyroWave, drop only its
// 10-bit formats and stream SDR. Returns false if no PyroWave format decodes.
bool Session::pyroWaveDecodable(SDL_Window* testWindow)
{
    const int format = m_SupportedVideoFormats.front();
    auto decodable = [&](int f) {
        return getDecoderAvailability(testWindow,
                                      StreamingPreferences::VDS_FORCE_HARDWARE,
                                      f,
                                      m_StreamConfig.width,
                                      m_StreamConfig.height,
                                      m_StreamConfig.fps) != DecoderAvailability::None;
    };

    if (decodable(format)) {
        return true;
    }
    if (!(format & VIDEO_FORMAT_MASK_PYROWAVE) || !(format & VIDEO_FORMAT_MASK_10BIT)) {
        return false;
    }

    const int format8Bit = (format & VIDEO_FORMAT_MASK_YUV444) ?
                VIDEO_FORMAT_PYROWAVE_444 : VIDEO_FORMAT_PYROWAVE;
    if (!m_SupportedVideoFormats.contains(format8Bit) || !decodable(format8Bit)) {
        return false;
    }

    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "PyroWave: 10-bit format 0x%x not decodable; using 8-bit format 0x%x (SDR)",
                format, format8Bit);
    emitLaunchWarning(tr("This PC's GPU driver can't decode 10-bit PyroWave, so PyroWave streams will be SDR."));
    // The stream is SDR: drop every 10-bit format (as Android's NvConnection),
    // so the 8-bit PyroWave formats are in front again and the lock-in adds
    // only an 8-bit stock fallback. The HDR checks below are skipped.
    m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
    m_PyroWaveSdrFallback = true;
    return true;
}

void Session::emitLaunchWarning(QString text)
{
    if (m_Preferences->configurationWarnings) {
        // Queue this launch warning to be displayed after validation
        m_LaunchWarnings.append(text);
        emit launchWarningsChanged();
    }
}

void Session::applyAutoPyroWaveBitrate(int packetSize, bool yuv444, bool hdr)
{
    // Only the automatic default follows the host and route. A bitrate the
    // user chose (slider, --bitrate) or calibration applied is used as is.
    if (!m_Preferences->autoAdjustBitrate) return;
    // Host FEC budget from the optional paired-host serverinfo fields
    // (Vibeshine); absent or out of range keeps the built-in defaults.
    pyrowave::bandwidth::transport_t transport;
    {
        QReadLocker lock(&m_Computer->lock);
        transport = m_Computer->pyrowaveTransport;
    }
    if (packetSize > 0) transport.packetsize = packetSize;
    // Size it for what the host really encodes if it caps the stream resolution.
    const QSize streamed = PyroWaveHostSize::expected(m_Computer->uuid,
                                                      QSize(m_StreamConfig.width, m_StreamConfig.height));
    const int bitrate = StreamingPreferences::getDefaultPyroWaveBitrate(
        streamed.width(), streamed.height(), m_StreamConfig.fps, yuv444, hdr, transport);
    if (bitrate != m_StreamConfig.bitrate) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave automatic bitrate: %d Kbps total for %dx%d%s %s, %d-byte packets, %d%% critical FEC (was %d Kbps)",
                    bitrate, streamed.width(), streamed.height(), yuv444 ? " 4:4:4" : "", hdr ? "HDR" : "SDR",
                    transport.packetsize, transport.critical_fec_percentage, m_StreamConfig.bitrate);
        m_StreamConfig.bitrate = bitrate;
    }
}

bool Session::validateLaunch(SDL_Window* testWindow)
{
    m_PyroWaveSdrFallback = false;

    if (!m_Computer->isSupportedServerVersion) {
        emit displayLaunchError(tr("The version of GeForce Experience on %1 is not supported by this build of Moonlight. You must update Moonlight to stream from %1.").arg(m_Computer->name));
        return false;
    }

    if (m_Preferences->enableVrr && m_Preferences->enableVsync &&
            m_Preferences->ultraLowLatencyVrr && !m_PresentationSettings.ultraLowLatencyVrr
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
            && false // macOS qualifies its real fullscreen window in start().
#endif
            ) {
#if defined(Q_OS_WIN)
        emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. Upgrade to Windows 11 or later if needed; a supported GPU and driver are also required. Low-latency presentation will not be used."));
#elif defined(Q_OS_LINUX)
        if (StreamUtils::isSteamOS()) {
            if (qgetenv("XDG_CURRENT_DESKTOP").toLower().split(':').contains("gamescope")) {
                emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. Upgrade to SteamOS 3.10 or later if needed; a supported GPU and driver are also required. Low-latency presentation will not be used."));
            }
            else {
                emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. Upgrade to SteamOS 3.10 or later if needed. Desktop Mode also requires Wayland, a compatible Vulkan driver, and compositor commit timing enabled in the desktop session. Low-latency presentation will not be used."));
            }
        }
        else if (qgetenv("XDG_CURRENT_DESKTOP").toLower().split(':').contains("kde")) {
            emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. KDE Plasma 6.8 or newer and a compatible Vulkan driver are recommended. Desktop commit timing must also be enabled. Low-latency presentation will not be used."));
        }
        else {
            emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. A Wayland compositor, GPU, and driver that support scheduled Vulkan presentation are required. Low-latency presentation will not be used."));
        }
#else
        emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. Low-latency presentation will not be used."));
#endif
    }

    if (m_Preferences->absoluteMouseMode && !m_App.isAppCollectorGame) {
        emitLaunchWarning(tr("Your selection to enable remote desktop mouse mode may cause problems in games."));
    }

    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_SOFTWARE) {
        emitLaunchWarning(tr("Your settings selection to force software decoding may cause poor streaming performance."));
    }

    if (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) {
        // SCM_PYROWAVE alone is SCM_MPEG2 on upstream Sunshine; require an
        // unambiguous PyroWave advertisement. moonlight-common-c additionally
        // requires the PyroWave DESCRIBE markers before negotiating it.
        if (!m_Computer->isPyroWaveAdvertised()) {
            emitLaunchWarning(tr("Your host PC doesn't support PyroWave. Using a standard video codec instead."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_PYROWAVE);
        }
        else if (!pyroWaveDecodable(testWindow)) {
            emitLaunchWarning(tr("This PC's GPU driver can't decode PyroWave. Using a standard video codec instead."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_PYROWAVE);
        }
        else {
            // Warn before launch using the configured packet size (LAN default if unset).
            applyAutoPyroWaveBitrate(m_Preferences->packetSize, m_Preferences->enableYUV444,
                                     m_Preferences->enableHdr && !m_PyroWaveSdrFallback);
            // Owner decision 2026-11-30, same threshold and wording on all clients
            if (m_StreamConfig.bitrate < 200000) {
                emitLaunchWarning(tr("PyroWave is set to %1 Mbps. It needs at least 200 Mbps; below that the picture loses detail.")
                                  .arg(m_StreamConfig.bitrate / 1000));
            }
            const int hostLinkMbps = int(m_Computer->pyrowaveHostLinkMbps);
            if (hostLinkMbps > 0 && m_StreamConfig.bitrate > hostLinkMbps * 1000) {
                emitLaunchWarning(tr("PyroWave is set to %1 Mbps, but the host's %2 Mbps wired link carries at most %3 Mbps including FEC and headers. Lower the bitrate or run calibration.")
                                  .arg(m_StreamConfig.bitrate / 1000).arg(hostLinkMbps).arg(hostLinkMbps));
            }
            const int clientLinkMbps = NetworkBuffers::routedWiredLinkMbps(
                QHostAddress(m_Computer->activeAddress.address()));
            if (clientLinkMbps > 0 && m_StreamConfig.bitrate > clientLinkMbps * 1000) {
                emitLaunchWarning(tr("PyroWave is set to %1 Mbps, but this PC's %2 Mbps wired link carries at most %3 Mbps including FEC and headers. Lower the bitrate or run calibration.")
                                  .arg(m_StreamConfig.bitrate / 1000).arg(clientLinkMbps).arg(clientLinkMbps));
            }
#ifdef Q_OS_WIN
            const QString bufferWarning = NetworkBuffers::launchWarning();
            if (!bufferWarning.isEmpty()) {
                emitLaunchWarning(bufferWarning);
            }
#endif
        }
    }

    if (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_AV1) {
        if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_MASK_AV1) == 0) {
            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_AV1) {
                emitLaunchWarning(tr("Your host software or GPU doesn't support encoding AV1."));
            }

            // Moonlight-common-c will handle this case already, but we want
            // to set this explicitly here so we can do our hardware acceleration
            // check below.
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_AV1);
        }
        else {
            if (!m_Preferences->enableHdr && // HDR is checked below
                 m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO && // Force hardware decoding checked below
                 m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO && // Auto VCC is already checked in initialize()
                 getDecoderAvailability(testWindow,
                                        m_Preferences->videoDecoderSelection,
                                        VIDEO_FORMAT_AV1_MAIN8,
                                        m_StreamConfig.width,
                                        m_StreamConfig.height,
                                        m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Using software decoding due to your selection to force AV1 without GPU support. This may cause poor streaming performance."));
            }

            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_AV1) {
                m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_AV1);
            }
        }
    }

    if (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_H265) {
        if (m_Computer->maxLumaPixelsHEVC == 0) {
            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_HEVC) {
                emitLaunchWarning(tr("Your host PC doesn't support encoding HEVC."));
            }

            // Moonlight-common-c will handle this case already, but we want
            // to set this explicitly here so we can do our hardware acceleration
            // check below.
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265);
        }
        else {
            if (!m_Preferences->enableHdr && // HDR is checked below
                 m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO && // Force hardware decoding checked below
                 m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO && // Auto VCC is already checked in initialize()
                 getDecoderAvailability(testWindow,
                                        m_Preferences->videoDecoderSelection,
                                        VIDEO_FORMAT_H265,
                                        m_StreamConfig.width,
                                        m_StreamConfig.height,
                                        m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Using software decoding due to your selection to force HEVC without GPU support. This may cause poor streaming performance."));
            }

            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_HEVC) {
                m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H265);
            }
        }
    }

    if (!(m_SupportedVideoFormats & ~VIDEO_FORMAT_MASK_H264) &&
            m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO &&
            getDecoderAvailability(testWindow,
                                   m_Preferences->videoDecoderSelection,
                                   VIDEO_FORMAT_H264,
                                   m_StreamConfig.width,
                                   m_StreamConfig.height,
                                   m_StreamConfig.fps) != DecoderAvailability::Hardware) {

        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_H264) {
            emitLaunchWarning(tr("Using software decoding due to your selection to force H.264 without GPU support. This may cause poor streaming performance."));
        }
        else {
            if (m_Computer->maxLumaPixelsHEVC == 0 &&
                    getDecoderAvailability(testWindow,
                                           m_Preferences->videoDecoderSelection,
                                           VIDEO_FORMAT_H265,
                                           m_StreamConfig.width,
                                           m_StreamConfig.height,
                                           m_StreamConfig.fps) == DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Your host PC and client PC don't support the same video codecs. This may cause poor streaming performance."));
            }
            else {
                emitLaunchWarning(tr("Your client GPU doesn't support H.264 decoding. This may cause poor streaming performance."));
            }
        }
    }

    // After the 8-bit PyroWave fallback the stream is SDR and already warned about.
    if (m_Preferences->enableHdr && !m_PyroWaveSdrFallback) {
        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_H264) {
            emitLaunchWarning(tr("HDR is not supported using the H.264 codec."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
        else if (!(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT)) {
            emitLaunchWarning(tr("This PC's GPU doesn't support 10-bit HEVC or AV1 decoding for HDR streaming."));
        }
        // Check that the server GPU supports HDR
        else if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & (SCM_MASK_10BIT | pyroWaveScmMask(SCM_PYROWAVE_HDR10 | SCM_PYROWAVE_HDR10_444))) == 0) {
            emitLaunchWarning(tr("Your host PC doesn't support HDR streaming."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
        else if (m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO) { // Auto was already checked during init
            bool displayedHdrSoftwareDecodeWarning = false;

            // Check that the available HDR-capable codecs on the client and server are compatible
            if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_AV1_MAIN10)) {
                auto da = getDecoderAvailability(testWindow,
                                                 m_Preferences->videoDecoderSelection,
                                                 VIDEO_FORMAT_AV1_MAIN10,
                                                 m_StreamConfig.width,
                                                 m_StreamConfig.height,
                                                 m_StreamConfig.fps);
                if (da == DecoderAvailability::None) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support AV1 Main10 decoding for HDR streaming."));
                    m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_AV1_MAIN10);
                }
                else if (da == DecoderAvailability::Software &&
                           m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE &&
                           !displayedHdrSoftwareDecodeWarning) {
                    emitLaunchWarning(tr("Using software decoding due to your selection to force HDR without GPU support. This may cause poor streaming performance."));
                    displayedHdrSoftwareDecodeWarning = true;
                }
            }
            if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_HEVC_MAIN10)) {
                auto da = getDecoderAvailability(testWindow,
                                                 m_Preferences->videoDecoderSelection,
                                                 VIDEO_FORMAT_H265_MAIN10,
                                                 m_StreamConfig.width,
                                                 m_StreamConfig.height,
                                                 m_StreamConfig.fps);
                if (da == DecoderAvailability::None) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support HEVC Main10 decoding for HDR streaming."));
                    m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_H265_MAIN10);
                }
                else if (da == DecoderAvailability::Software &&
                         m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE &&
                         !displayedHdrSoftwareDecodeWarning) {
                    emitLaunchWarning(tr("Using software decoding due to your selection to force HDR without GPU support. This may cause poor streaming performance."));
                    displayedHdrSoftwareDecodeWarning = true;
                }
            }
        }

        // Check for compatibility between server and client codecs
        if ((m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) && // Ignore this check if we already failed one above
            !(m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport) & VIDEO_FORMAT_MASK_10BIT)) {
            emitLaunchWarning(tr("Your host PC and client PC don't support the same HDR video codecs."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
    }

    if (m_Preferences->enableYUV444) {
        if (!(m_Computer->serverCodecModeSupport & (SCM_MASK_YUV444 | pyroWaveScmMask(SCM_PYROWAVE_444 | SCM_PYROWAVE_HDR10_444)))) {
            emitLaunchWarning(tr("Your host PC doesn't support YUV 4:4:4 streaming."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_YUV444);
        }
        else {
            m_SupportedVideoFormats.removeByMask(~m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport));

            if (!m_SupportedVideoFormats.isEmpty() &&
                !(m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444)) {
                emitLaunchWarning(tr("Your host PC doesn't support YUV 4:4:4 streaming for selected video codec."));
            }
            else if (m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE) {
                while (!m_SupportedVideoFormats.isEmpty() &&
                       (m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444) &&
                       getDecoderAvailability(testWindow,
                                              m_Preferences->videoDecoderSelection,
                                              m_SupportedVideoFormats.front(),
                                              m_StreamConfig.width,
                                              m_StreamConfig.height,
                                              m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_HARDWARE) {
                        m_SupportedVideoFormats.removeFirst();
                    }
                    else {
                        emitLaunchWarning(tr("Using software decoding due to your selection to force YUV 4:4:4 without GPU support. This may cause poor streaming performance."));
                        break;
                    }
                }
                if (!m_SupportedVideoFormats.isEmpty() &&
                    !(m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444)) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support YUV 4:4:4 decoding for selected video codec."));
                }
            }
        }
    }

    // Virtual display options are Vibeshine/Apollo extensions. Only send them
    // to hosts that advertise VirtualDisplayCapable so stock hosts see the
    // exact same launch request as before.
    m_VirtualDisplayRequest = -1;
    m_VirtualDisplayScaleFactor = 0;
    if (m_Computer->virtualDisplayCapable) {
        switch (m_Preferences->virtualDisplayMode) {
        case StreamingPreferences::VDM_ALWAYS:
            if (!m_Computer->virtualDisplayDriverReady) {
                // Forcing it would fail; inherit the host policy instead.
                emitLaunchWarning(tr("The virtual display driver on %1 is not ready. Streaming will use the host's default display.").arg(m_Computer->name));
            }
            else {
                m_VirtualDisplayRequest = 1;
                if ((m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) && !m_PyroWaveSdrFallback &&
                        !m_Computer->virtualDisplayHdrCapable) {
                    emitLaunchWarning(tr("The virtual display on %1 doesn't support HDR.").arg(m_Computer->name));
                }
            }
            break;
        case StreamingPreferences::VDM_NEVER:
            m_VirtualDisplayRequest = 0;
            break;
        case StreamingPreferences::VDM_AUTO:
        default:
            break;
        }

        if (m_Preferences->virtualDisplayScale > 0 && m_Preferences->virtualDisplayScale != 100) {
            m_VirtualDisplayScaleFactor = m_Preferences->virtualDisplayScale;
        }
    }
    else if (m_Preferences->virtualDisplayMode == StreamingPreferences::VDM_ALWAYS) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Host does not advertise VirtualDisplayCapable; not requesting a virtual display");
    }

    if (m_StreamConfig.width >= 3840) {
        // Only allow 4K on GFE 3.x+
        if (m_Computer->gfeVersion.isEmpty() || m_Computer->gfeVersion.startsWith("2.")) {
            emitLaunchWarning(tr("GeForce Experience 3.0 or higher is required for 4K streaming."));

            m_StreamConfig.width = 1920;
            m_StreamConfig.height = 1080;
        }
    }

    // Test if audio works at the specified audio configuration
    bool audioTestPassed = testAudio(m_StreamConfig.audioConfiguration);

    // Gracefully degrade to stereo if surround sound doesn't work
    if (!audioTestPassed && CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration) > 2) {
        audioTestPassed = testAudio(AUDIO_CONFIGURATION_STEREO);
        if (audioTestPassed) {
            m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
            emitLaunchWarning(tr("Your selected surround sound setting is not supported by the current audio device."));
        }
    }

    // If nothing worked, warn the user that audio will not work
    if (!audioTestPassed) {
        emitLaunchWarning(tr("Failed to open audio device. Audio will be unavailable during this session."));
    }

    // Check for unmapped gamepads
    if (!SdlInputHandler::getUnmappedGamepads().isEmpty()) {
        emitLaunchWarning(tr("An attached gamepad has no mapping and won't be usable. Visit the Moonlight help to resolve this."));
    }

    // If we removed all codecs with the checks above, use H.264 as the codec of last resort.
    if (m_SupportedVideoFormats.empty()) {
        m_SupportedVideoFormats.append(VIDEO_FORMAT_H264);
    }

    // NVENC will fail to initialize when any dimension exceeds 4096 using:
    // - H.264 on all versions of NVENC
    // - HEVC prior to Pascal
    //
    // However, if we aren't using Nvidia hosting software, don't assume anything about
    // encoding capabilities by using HEVC Main 10 support. It will likely be wrong.
    if ((m_StreamConfig.width > 4096 || m_StreamConfig.height > 4096) && m_Computer->isNvidiaServerSoftware) {
        // Pascal added support for 8K HEVC encoding support. Maxwell 2 could encode HEVC but only up to 4K.
        // We can't directly identify Pascal, but we can look for HEVC Main10 which was added in the same generation.
        if (m_Computer->maxLumaPixelsHEVC == 0 || !(m_Computer->serverCodecModeSupport & SCM_HEVC_MAIN10)) {
            emit displayLaunchError(tr("Your host PC's GPU doesn't support streaming video resolutions over 4K."));
            return false;
        }
        else if ((m_SupportedVideoFormats & ~VIDEO_FORMAT_MASK_H264) == 0) {
            emit displayLaunchError(tr("Video resolutions over 4K are not supported by the H.264 codec."));
            return false;
        }
    }

    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_HARDWARE &&
            !(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) && // HDR was already checked for hardware decode support above
            getDecoderAvailability(testWindow,
                                   m_Preferences->videoDecoderSelection,
                                   m_SupportedVideoFormats.front(),
                                   m_StreamConfig.width,
                                   m_StreamConfig.height,
                                   m_StreamConfig.fps) != DecoderAvailability::Hardware) {
        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_AUTO) {
            emit displayLaunchError(tr("Your selection to force hardware decoding cannot be satisfied due to missing hardware decoding support on this PC's GPU."));
        }
        else {
            emit displayLaunchError(tr("Your codec selection and force hardware decoding setting are not compatible. This PC's GPU lacks support for decoding your chosen codec."));
        }

        // Fail the launch, because we won't manage to get a decoder for the actual stream
        return false;
    }

    return true;
}


class DeferredSessionCleanupTask : public QRunnable
{
public:
    DeferredSessionCleanupTask(Session* session) :
        m_Session(session) {}

private:
    virtual ~DeferredSessionCleanupTask() override
    {
        // Allow another session to start now that we're cleaned up
        releaseStreamActiveLock();
        Session::s_ActiveSession = nullptr;
        Session::s_ActiveSessionSemaphore.release();

        // Schedule deletion on the session's owning thread now that cleanup is done
        m_Session->deleteLater();
    }

    void run() override
    {
        // Only quit the running app if our session terminated gracefully
        // Never quit the host app from a Vibeshine remote-session join: the
        // game belongs to another client (or keeps running for it).
        bool shouldQuit =
                !m_Session->m_UnexpectedTermination &&
                m_Session->m_Preferences->quitAppAfter &&
                !m_Session->m_App.isHostControl();

        // The -1 held back in clConnectionTerminated: show it only if the host
        // still runs a game or didn't answer. No game means it ended on the host.
        if (m_Session->m_PendingUnexpectedDisconnect) {
            m_Session->m_PendingUnexpectedDisconnect = false;
            if (!m_Session->hostHasNoRunningGame()) {
                m_Session->displayTerminationError(-1);
            }
        }

        // The video decoder must already be destroyed, since it could
        // try to interact with APIs that can only be called between
        // LiStartConnection() and LiStopConnection().
        SDL_assert(m_Session->m_VideoDecoder == nullptr);

        unsigned int portFlags = m_Session->m_TerminationErrorCode != 0 ?
                    LiGetPortFlagsFromTerminationErrorCode(m_Session->m_TerminationErrorCode) : 0;
        if (portFlags != 0) {
            // Finish cleanup of the connection state before running the port test
            // so audio playback and background stream threads do not continue while
            // connectivity checks wait for network timeouts.
            LiStopConnection();

            // Run the port test for unexpected terminations that have associated ports
            // before notifying the UI so sessionFinished() receives the result.
            m_Session->m_PortTestResults = LiTestClientConnectivity(CONN_TEST_SERVER, 443, portFlags);
        }

        // Notify the UI
        if (shouldQuit) {
            emit m_Session->quitStarting();
        }
        else {
            emit m_Session->sessionFinished(m_Session->m_PortTestResults);
        }

        // The video decoder must already be destroyed, since it could
        // try to interact with APIs that can only be called between
        // LiStartConnection() and LiStopConnection().
        SDL_assert(m_Session->m_VideoDecoder == nullptr);

        if (DebugMode::isEnabled()) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "[debug] Session cleanup: quit host app %s, exit Moonlight afterwards %s; stopping connection",
                        shouldQuit ? "yes" : "no", m_Session->m_ShouldExit ? "yes" : "no");
        }
        const uint32_t stopStartTicks = SDL_GetTicks();

        // Finish cleanup of the connection state if we didn't already do so above
        if (portFlags == 0) {
            LiStopConnection();
        }

        if (DebugMode::isEnabled()) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "[debug] Connection stopped in %u ms",
                        SDL_GetTicks() - stopStartTicks);
        }

        // Perform a best-effort app quit
        if (shouldQuit) {
            NvHTTP http(m_Session->m_Computer.data());

            // Logging is already done inside NvHTTP
            try {
                http.quitApp();
            } catch (const GfeHttpResponseException&) {
            } catch (const QtNetworkReplyException&) {
            }

            // Session is finished now
            emit m_Session->sessionFinished(m_Session->m_PortTestResults);
        }

        // Exit the entire program if requested
        if (m_Session->m_DiagnosticCapture) {
            Utils::flushLogs();
            m_Session->m_DiagnosticCapture.reset();
        }

        if (m_Session->m_ShouldExit) {
            if (DebugMode::isEnabled()) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[debug] Quit path: requesting application exit");
            }
            if (QCoreApplication* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, []() {
                    QCoreApplication::quit();
                }, Qt::QueuedConnection);
            }
        }
    }

    Session* m_Session;
};

int Session::getWindowDimensions(int desiredWidth, int desiredHeight, bool onlyPixelPerfect,
                                 int& x, int& y,
                                 int& width, int& height)
{
    int displayIndex = 0;

    if (m_Window != nullptr) {
        displayIndex = SDL_GetWindowDisplayIndex(m_Window);
        SDL_assert(displayIndex >= 0);
    }
    // Create our window on the same display that Qt's UI
    // was being displayed on.
    else {
        Q_ASSERT(m_QtWindow != nullptr);
        if (m_QtWindow != nullptr) {
            QScreen* screen = m_QtWindow->screen();
            if (screen != nullptr) {
                QRect displayRect = screen->geometry();

                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Qt UI screen is at (%d,%d)",
                            displayRect.x(), displayRect.y());
                for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
                    SDL_Rect displayBounds;

                    if (SDL_GetDisplayBounds(i, &displayBounds) == 0) {
                        if (displayBounds.x == displayRect.x() &&
                            displayBounds.y == displayRect.y()) {
                            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                        "SDL found matching display %d",
                                        i);
                            displayIndex = i;
                            break;
                        }
                    }
                    else {
                        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                    "SDL_GetDisplayBounds(%d) failed: %s",
                                    i, SDL_GetError());
                    }
                }
            }
            else {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Qt window is not associated with a QScreen!");
            }
        }
    }

    // Get the usable display bounds
    SDL_Rect usableBounds;
    if (SDL_GetDisplayUsableBounds(displayIndex, &usableBounds) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_GetDisplayUsableBounds() failed: %s",
                     SDL_GetError());
        SDL_zero(usableBounds);
    }

    QString videoDriver(SDL_GetCurrentVideoDriver());
    if (videoDriver != "cocoa" && videoDriver != "wayland") {
        // The window size is in physical pixels, so we must adjust for DPI scaling ourselves
        float ddpi;
        if (SDL_GetDisplayDPI(displayIndex, &ddpi, nullptr, nullptr) == 0) {
            // Don't allow scaling below 50% to avoid bogus DPI EDID data
            float scale = SDL_max(ddpi, 48.0f) / 96.0f;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "DPI scaling factor: %.02f", scale);

            desiredWidth = (int)SDL_roundf(desiredWidth * scale) & ~0x1;    // even width
            desiredHeight = (int)SDL_roundf(desiredHeight * scale) & ~0x1;  // even height
        }
    }

    // Use the usable display bounds if they are valid
    if (usableBounds.w != 0 &&
            WMUtils::hasDisplayUsableBounds() &&
            desiredWidth <= ((int)(usableBounds.w * 0.95f)) &&
            desiredHeight <= ((int)(usableBounds.h * 0.95f))) {
        // We fit pixel-perfect in the usable area, so don't scale at all
        width = desiredWidth;
        height = desiredHeight;
    }
    else if (!onlyPixelPerfect && (usableBounds.w != 0 || SDL_GetDisplayBounds(displayIndex, &usableBounds) == 0)) {
        // Otherwise, use 80% of usable bounds and preserve aspect ratio
        SDL_Rect src, dst;
        src.x = src.y = dst.x = dst.y = 0;
        src.w = desiredWidth;
        src.h = desiredHeight;

        dst.w = ((int)(usableBounds.w * 0.80f)) & ~0x1;  // even width
        dst.h = ((int)(usableBounds.h * 0.80f)) & ~0x1;  // even height

        StreamUtils::scaleSourceToDestinationSurface(&src, &dst);

        // Only scale the size down, never up
        if (desiredWidth >= dst.w || desiredHeight >= dst.h) {
            width = dst.w;
            height = dst.h;
        }
        else {
            width = desiredWidth;
            height = desiredHeight;
        }
    }
    else {
        // Oh well, hope for the best
        width = desiredWidth;
        height = desiredHeight;
    }

    x = y = SDL_WINDOWPOS_CENTERED_DISPLAY(displayIndex);
    return displayIndex;
}

SDL_Window* Session::createStreamWindow(int x, int y, int width, int height, Uint32 flags)
{
    // macOS features the app name in the menu bar and the document name in the title bar.
#ifdef Q_OS_DARWIN
    const auto name = m_Computer->name.toUtf8();
#else
    const auto name = (m_Computer->name + " - Moonlight").toUtf8();
#endif
    auto* window = SDL_CreateWindow(name.constData(), x, y, width, height,
                                    flags | StreamUtils::getPlatformWindowFlags());
    if (!window) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "SDL_CreateWindow() failed with platform flags: %s", SDL_GetError());
        window = SDL_CreateWindow(name.constData(), x, y, width, height, flags);
    }
    return window;
}

#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
void Session::qualifyMacUltraLowLatencyVrr()
{
    const int refresh = m_PresentationSettings.refreshRate;
    const int fps = m_StreamConfig.fps;
    if (!m_PresentationSettings.enableVrr || fps <= 0 ||
            (m_PresentationSettings.rendererSelection != StreamingPreferences::RS_AUTO &&
             m_PresentationSettings.rendererSelection != StreamingPreferences::RS_METAL)) {
        return;
    }

    int x, y, width, height;
    const int displayIndex = getWindowDimensions(m_StreamConfig.width, m_StreamConfig.height, false,
                                                 x, y, width, height);
    m_MacUltraLowLatencyTarget = queryMacDisplayTimingForDisplay(displayIndex);
    if (m_MacUltraLowLatencyTarget.maximumFramesPerSecond != refresh ||
            !m_MacUltraLowLatencyTarget.supportsExternalVariableRefreshRate(fps)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: selected display does not expose an external VRR range for %d FPS",
                    fps);
        return;
    }

    // Keep this exact window for playback. A hidden window cannot enter
    // native Spaces fullscreen or establish that Metal can acquire a drawable.
    m_Window = createStreamWindow(x, y, width, height, SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE);
    if (!m_Window) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: could not create the stream window: %s", SDL_GetError());
        return;
    }
    auto timing = queryMacDisplayTiming(m_Window);
    if (!timing.matchesExternalVariableRefresh(m_MacUltraLowLatencyTarget)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: stream window timing differs from the selected display");
    }
    else if (SDL_SetWindowFullscreen(m_Window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: could not enter native fullscreen: %s", SDL_GetError());
    }
    else {
        QElapsedTimer transition;
        transition.start();
        // SDL's Cocoa fullscreen transition can finish asynchronously.
        timing = queryMacDisplayTiming(m_Window);
        while ((!timing.nativeFullscreen || !timing.hasValidTiming()) && transition.elapsed() < 3000) {
            SDL_PumpEvents();
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
            timing = queryMacDisplayTiming(m_Window);
        }
        if (!timing.nativeFullscreen || !timing.matchesExternalVariableRefresh(m_MacUltraLowLatencyTarget)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Ultra Low Latency VRR: stream window did not reach native fullscreen on the selected display (fullscreen %d, display %u, expected %u)",
                        timing.nativeFullscreen, timing.displayId, m_MacUltraLowLatencyTarget.displayId);
        }
        else if (populateDecoderProperties(m_Window, fps, true)) {
            m_PresentationSettings.ultraLowLatencyVrr = true;
            return;
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Ultra Low Latency VRR: native Metal renderer probe failed");
        }
    }
    SDL_DestroyWindow(m_Window);
    m_Window = nullptr;
}

bool Session::invalidateMacUltraLowLatencyVrrIfDisplayChanged()
{
    if (!m_PresentationSettings.ultraLowLatencyVrr || !m_PresentationSettings.enableVrr) {
        return false;
    }
    const auto timing = queryMacDisplayTiming(m_Window);
    if (timing.nativeFullscreen && timing.matchesExternalVariableRefresh(m_MacUltraLowLatencyTarget)) {
        return false;
    }
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "Ultra Low Latency VRR: native fullscreen display changed; retaining the negotiated stream rate with fixed pacing");
    m_PresentationSettings.enableVrr = false;
    m_PresentationSettings.enableFramePacing = m_PresentationSettings.effectiveVsync;
    return true;
}
#endif

void Session::updateOptimalWindowDisplayMode()
{
    SDL_DisplayMode desktopMode, bestMode, mode;
    int displayIndex = SDL_GetWindowDisplayIndex(m_Window);

    // Try the current display mode first. On macOS, this will be the normal
    // scaled desktop resolution setting.
    if (SDL_GetDesktopDisplayMode(displayIndex, &desktopMode) == 0) {
        // If this doesn't fit the selected resolution, use the native
        // resolution of the panel (unscaled).
        if (desktopMode.w < m_ActiveVideoWidth || desktopMode.h < m_ActiveVideoHeight) {
            SDL_Rect safeArea;
            if (!StreamUtils::getNativeDesktopMode(displayIndex, &desktopMode, &safeArea)) {
                return;
            }
        }
    }
    else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "SDL_GetDesktopDisplayMode() failed: %s",
                    SDL_GetError());
        return;
    }

    // On devices with slow GPUs, we will try to match the display mode
    // to the video stream to offload the scaling work to the display.
    //
    // We also try to match the video resolution if we're using KMSDRM,
    // because scaling on the display is generally higher quality than
    // scaling performed by drmModeSetPlane().
    bool matchVideo;
    if (!Utils::getEnvironmentVariableOverride("MATCH_DISPLAY_MODE_TO_VIDEO", &matchVideo)) {
        matchVideo = WMUtils::isGpuSlow() || QString(SDL_GetCurrentVideoDriver()) == "KMSDRM";
    }

    bestMode = desktopMode;
    bestMode.refresh_rate = 0;
    if (!matchVideo) {
        // Start with the native desktop resolution and try to find
        // the highest refresh rate that our stream FPS evenly divides.
        int numDisplayModes = SDL_GetNumDisplayModes(displayIndex);
        for (int i = 0; i < numDisplayModes; i++) {
            if (SDL_GetDisplayMode(displayIndex, i, &mode) == 0) {
                if (mode.w == desktopMode.w && mode.h == desktopMode.h &&
                    mode.refresh_rate % m_StreamConfig.fps == 0) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Found display mode with desktop resolution: %dx%dx%d",
                                mode.w, mode.h, mode.refresh_rate);
                    if (mode.refresh_rate > bestMode.refresh_rate) {
                        bestMode = mode;
                    }
                }
            }
        }
    }

    // If we didn't find a mode that matched the current resolution and
    // had a high enough refresh rate, start looking for lower resolution
    // modes that can meet the required refresh rate and minimum video
    // resolution. We will also try to pick a display mode that matches
    // aspect ratio closest to the video stream.
    if (bestMode.refresh_rate == 0) {
        float bestModeAspectRatio = 0;
        float videoAspectRatio = (float)m_ActiveVideoWidth / (float)m_ActiveVideoHeight;
        int numDisplayModes = SDL_GetNumDisplayModes(displayIndex);
        for (int i = 0; i < numDisplayModes; i++) {
            if (SDL_GetDisplayMode(displayIndex, i, &mode) == 0) {
                float modeAspectRatio = (float)mode.w / (float)mode.h;
                if (mode.w >= m_ActiveVideoWidth && mode.h >= m_ActiveVideoHeight &&
                        mode.refresh_rate % m_StreamConfig.fps == 0) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Found display mode with video resolution: %dx%dx%d",
                                mode.w, mode.h, mode.refresh_rate);
                    if (mode.refresh_rate >= bestMode.refresh_rate &&
                            (bestModeAspectRatio == 0 || fabs(videoAspectRatio - modeAspectRatio) <= fabs(videoAspectRatio - bestModeAspectRatio))) {
                        bestMode = mode;
                        bestModeAspectRatio = modeAspectRatio;
                    }
                }
            }
        }
    }

    if (bestMode.refresh_rate == 0) {
        // We may find no match if the user has moved a 120 FPS
        // stream onto a 60 Hz monitor (since no refresh rate can
        // divide our FPS setting). We'll stick to the default in
        // this case.
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "No matching display mode found; using desktop mode");
        bestMode = desktopMode;
    }

    if ((SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN) {
        // Only print when the window is actually in full-screen exclusive mode,
        // otherwise we're not actually using the mode we've set here
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Chosen best display mode: %dx%dx%d",
                    bestMode.w, bestMode.h, bestMode.refresh_rate);
    }

    SDL_SetWindowDisplayMode(m_Window, &bestMode);
}

void Session::toggleFullscreen()
{
    bool fullScreen = !(SDL_GetWindowFlags(m_Window) & m_FullScreenFlag);

#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN)
    // Destroy the video decoder before toggling full-screen because D3D9 can try
    // to put the window back into full-screen before we've managed to destroy
    // the renderer. This leads to excessive flickering and can cause the window
    // decorations to get messed up as SDL and D3D9 fight over the window style.
    //
    // On Apple Silicon Macs, the AVSampleBufferDisplayLayer may cause WindowServer
    // to deadlock when transitioning out of fullscreen. Destroy the decoder before
    // exiting fullscreen as a workaround. See issue #973.
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);

    // Fake that the renderer died to ensure it's re-created even if the window
    // size doesn't change when entering or leaving full-screen mode.
    SDL_Event event;
    event.type = SDL_RENDER_DEVICE_RESET;
    SDL_PushEvent(&event);
#endif

    // Actually enter/leave fullscreen
    SDL_SetWindowFullscreen(m_Window, fullScreen ? m_FullScreenFlag : 0);

#ifdef Q_OS_DARWIN
    // SDL on macOS has a bug that causes the window size to be reset to crazy
    // large dimensions when exiting out of true fullscreen mode. We can work
    // around the issue by manually resetting the position and size here.
    if (!fullScreen && m_FullScreenFlag == SDL_WINDOW_FULLSCREEN) {
        int x, y, width, height;
        getWindowDimensions(m_StreamConfig.width, m_StreamConfig.height, false, x, y, width, height);
        SDL_SetWindowSize(m_Window, width, height);
        SDL_SetWindowPosition(m_Window, x, y);
    }
#endif

    // Input handler might need to start/stop keyboard grab after changing modes
    m_InputHandler->updateKeyboardGrabState();

    // Input handler might need stop/stop mouse grab after changing modes
    m_InputHandler->updatePointerRegionLock();
}

void Session::notifyMouseEmulationMode(bool enabled)
{
    m_MouseEmulationRefCount += enabled ? 1 : -1;
    SDL_assert(m_MouseEmulationRefCount >= 0);

    // We re-use the status update overlay for mouse mode notification
    if (m_MouseEmulationRefCount > 0) {
        m_OverlayManager.setStatusMessage(Overlay::StatusSource::Mouse,
                                         "Gamepad mouse mode active\nLong press Start to deactivate");
    }
    else {
        m_OverlayManager.setStatusMessage(Overlay::StatusSource::Mouse, "");
    }
}

class AsyncConnectionStartThread : public QThread
{
public:
    AsyncConnectionStartThread(Session* session, const ReconnectBudget* budget = nullptr) :
        QThread(nullptr),
        m_Session(session),
        m_Budget(budget)
    {
        setObjectName("Async Conn Start");
    }

    void run() override
    {
        m_Session->m_AsyncConnectionSuccess = m_Session->startConnectionAsync(m_Budget);
    }

    Session* m_Session;
    const ReconnectBudget* m_Budget;
};

void Session::regenerateRemoteInputKey()
{
    RAND_bytes(reinterpret_cast<unsigned char*>(m_StreamConfig.remoteInputAesKey),
               sizeof(m_StreamConfig.remoteInputAesKey));

    // Only the first 4 bytes are populated in the RI key IV
    memset(m_StreamConfig.remoteInputAesIv, 0, sizeof(m_StreamConfig.remoteInputAesIv));
    RAND_bytes(reinterpret_cast<unsigned char*>(m_StreamConfig.remoteInputAesIv), 4);
}

// Draws the reconnect status on the stream window while no decoder exists.
// Best effort: if the window can't take a temporary SDL renderer without
// changing its type, we only log (the reconnect itself still runs).
void Session::renderReconnectOverlay(const QString& text)
{
    if (m_Window == nullptr) {
        return;
    }

    if (m_ReconnectRenderer == nullptr && !m_ReconnectRendererFailed) {
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_VULKAN) {
            // An accelerated SDL renderer would recreate this window as an
            // OpenGL window and the Vulkan renderer couldn't come back after
            // the reconnect. Use a native (non-texture) framebuffer only.
            const char* oldHint = SDL_GetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION);
            QByteArray savedHint = oldHint ? QByteArray(oldHint) : QByteArray();
            SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0");
            m_ReconnectRenderer = SDL_CreateRenderer(m_Window, -1, SDL_RENDERER_SOFTWARE);
            SDL_SetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION, oldHint ? savedHint.constData() : nullptr);
        }
        else {
            // Windows (no flags) and macOS (Metal) keep their window type
            m_ReconnectRenderer = SDL_CreateRenderer(m_Window, -1, SDL_RENDERER_ACCELERATED);
            if (m_ReconnectRenderer == nullptr) {
                m_ReconnectRenderer = SDL_CreateRenderer(m_Window, -1, SDL_RENDERER_SOFTWARE);
            }
        }

        if (m_ReconnectRenderer == nullptr) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Unable to draw reconnect overlay: %s",
                        SDL_GetError());
            m_ReconnectRendererFailed = true;
            return;
        }
    }
    if (m_ReconnectRenderer == nullptr) {
        return;
    }

    int outputW, outputH;
    if (SDL_GetRendererOutputSize(m_ReconnectRenderer, &outputW, &outputH) != 0) {
        return;
    }

    SDL_SetRenderDrawColor(m_ReconnectRenderer, 0, 0, 0, 255);
    SDL_RenderClear(m_ReconnectRenderer);

    if (m_ReconnectFontData.isEmpty()) {
        m_ReconnectFontData = Path::readDataFile("ModeSeven.ttf");
    }
    if (TTF_WasInit() && !m_ReconnectFontData.isEmpty()) {
        int fontSize = qMax(14, outputH / 30);
        TTF_Font* font = TTF_OpenFontRW(SDL_RWFromConstMem(m_ReconnectFontData.constData(),
                                                           m_ReconnectFontData.size()),
                                        1, fontSize);
        if (font != nullptr) {
            SDL_Color color = {0xFF, 0xFF, 0xFF, 0xFF};
            SDL_Surface* surface = TTF_RenderUTF8_Blended_Wrapped(font, text.toUtf8().constData(),
                                                                  color, (Uint32)(outputW * 9 / 10));
            if (surface != nullptr) {
                SDL_Texture* texture = SDL_CreateTextureFromSurface(m_ReconnectRenderer, surface);
                if (texture != nullptr) {
                    SDL_Rect dst = { (outputW - surface->w) / 2, (outputH - surface->h) / 2,
                                     surface->w, surface->h };
                    SDL_RenderCopy(m_ReconnectRenderer, texture, nullptr, &dst);
                    SDL_DestroyTexture(texture);
                }
                SDL_FreeSurface(surface);
            }
            TTF_CloseFont(font);
        }
    }

    SDL_RenderPresent(m_ReconnectRenderer);
}

void Session::destroyReconnectOverlay()
{
    if (m_ReconnectRenderer != nullptr) {
        SDL_DestroyRenderer(m_ReconnectRenderer);
        m_ReconnectRenderer = nullptr;
#if SDL_VERSION_ATLEAST(2, 28, 0)
        // Release the software framebuffer before the real renderer comes back
        if (SDL_HasWindowSurface(m_Window)) {
            SDL_DestroyWindowSurface(m_Window);
        }
#endif
    }
    m_ReconnectRendererFailed = false;
}

void Session::requestStreamSettingsChange(int width, int height, int fps)
{
    if (width == m_StreamConfig.width && height == m_StreamConfig.height && fps == m_StreamConfig.fps) {
        return;
    }
    if (m_ShouldExit || m_ConnectionInterrupted || m_StreamSettingsChangePending || m_App.isHostControl()) {
        return;
    }

    m_PendingStreamWidth = width;
    m_PendingStreamHeight = height;
    m_PendingStreamFps = fps;
    m_StreamSettingsChangePending = true;

    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_APPLY_STREAM_SETTINGS;
    SDL_PushEvent(&event);
}

void Session::applyPendingStreamSettings()
{
    int fps = m_PendingStreamFps;

    // Same rules initialize() applies to the frame rate under VRR (Ultra Low
    // Latency only recommends a rate in Settings; it never caps a chosen one)
    if (m_PresentationSettings.enableVrr) {
        if (!VrrRatePolicy::hasAdaptiveHeadroom(fps, m_PresentationSettings.refreshRate)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "VRR disabled for this session: %d FPS exceeds the display maximum of %d Hz; falling back to fixed pacing",
                        fps, m_PresentationSettings.refreshRate);
            m_PresentationSettings.enableVrr = false;
        }
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Changing stream to %dx%d %d FPS (reconnecting)",
                m_PendingStreamWidth, m_PendingStreamHeight, fps);
    m_StreamConfig.width = m_PendingStreamWidth;
    m_StreamConfig.height = m_PendingStreamHeight;
    m_StreamConfig.fps = fps;
    // Absolute mouse and touch positions are scaled to the stream size
    m_InputHandler->setStreamSize(m_StreamConfig.width, m_StreamConfig.height);
}

QSize Session::nativeDisplaySize()
{
    if (m_Window == nullptr) {
        return QSize();
    }
    int displayIndex = SDL_GetWindowDisplayIndex(m_Window);
    SDL_DisplayMode mode;
    SDL_Rect safeArea;
    if (displayIndex < 0 || !StreamUtils::getNativeDesktopMode(displayIndex, &mode, &safeArea)) {
        return QSize();
    }
    return QSize(mode.w & ~1, mode.h & ~1);
}

int Session::displayRefreshRate()
{
    int refreshRate = 0;
    if (m_Window == nullptr || !StreamUtils::tryGetDisplayRefreshRate(m_Window, refreshRate)) {
        return 0;
    }
    return refreshRate;
}

// Controller feedback requests of a host session (motion event rates, LED, adaptive triggers)
static bool isControllerFeedbackEvent(const SDL_Event& ev)
{
    return ev.type == SDL_USEREVENT &&
           (ev.user.code == SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE ||
            ev.user.code == SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED ||
            ev.user.code == SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS);
}

// Drops a feedback event that will not be handled (the adaptive-trigger report is heap-owned)
static void discardControllerFeedbackEvent(SDL_Event& ev)
{
    if (ev.user.code == SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS) {
        SDL_free(ev.user.data2);
    }
}

bool Session::tryReconnect(bool settingsChange)
{
    // The decoder can only be used between LiStartConnection() and
    // LiStopConnection(), so tear it down before stopping the dead connection.
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);

    // The Steam Controller (2026) driver sends input from its own reader threads: nothing may
    // enter moonlight-common-c while the connection is stopped and restarted. Resumed only after
    // a successful reconnect; otherwise the session ends and the input handler shuts it down.
    m_InputHandler->suspendSteamControllers();

    // Stop the dead connection
    LiStopConnection();

    // Feedback requests of the dead session still queued must not be applied after the
    // controllers are re-announced to the new one (only what the new session sends is replayed).
    {
        SDL_PumpEvents();
        QVector<SDL_Event> userEvents;
        SDL_Event ev;
        while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_USEREVENT, SDL_USEREVENT) > 0) {
            userEvents.append(ev);
        }
        for (SDL_Event& userEvent : userEvents) {
            if (isControllerFeedbackEvent(userEvent)) {
                discardControllerFeedbackEvent(userEvent);
            }
            else {
                SDL_PushEvent(&userEvent);
            }
        }
    }

    // A few attempts with backoff, bounded by an overall time budget. The
    // budget also ends the attempt's HTTP requests once the user cancels.
    const int maxAttempts = 5;
    ReconnectBudget budget(60 * 1000);
    int backoffMs = 1000;

    // Suppress connection error dialogs during silent retries
    m_ReconnectState = ReconnectState::Attempt;
    // Always /resume the running game (initial /launch can't be repeated)
    m_Reconnecting = true;

    bool reconnected = false;
    bool cancelled = false;

    // Device hotplug events must still reach the input handler afterwards
    QVector<SDL_Event> deferredEvents;

    // Sets cancelled if the user wants to cancel the reconnect (window close,
    // quit, Esc, the disconnect / quit shortcuts, or controller B/Back)
    auto pumpEvents = [&]() {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                cancelled = true;
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                    cancelled = true;
                }
                break;
            case SDL_KEYDOWN:
                if (ev.key.keysym.sym == SDLK_ESCAPE) {
                    cancelled = true;
                }
                else {
                    const auto combo = m_InputHandler->matchSpecialKeyCombo(ev.key);
                    if (combo == SdlInputHandler::KeyComboQuitAndExit) {
                        m_ShouldExit = true;
                        cancelled = true;
                    }
                    else if (combo == SdlInputHandler::KeyComboQuit) {
                        cancelled = true;
                    }
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                if (ev.cbutton.button == SDL_CONTROLLER_BUTTON_B ||
                        ev.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                    cancelled = true;
                }
                break;
            case SDL_CONTROLLERDEVICEADDED:
            case SDL_CONTROLLERDEVICEREMOVED:
            case SDL_JOYDEVICEADDED:
            case SDL_JOYDEVICEREMOVED:
                deferredEvents.append(ev);
                break;
            case SDL_USEREVENT:
                // A Steam Controller (2026) link came or went: the input handler must see it
                // afterwards, or its slot stays on a dead link generation.
                if (ev.user.code == SDL_CODE_STEAM_CONTROLLER_LINK) {
                    deferredEvents.append(ev);
                }
                // Steam Controller (2026) buttons: B or Back cancels, as for SDL pads. The state
                // itself is not sent (the slot is resynced after the reconnect).
                else if (ev.user.code == SDL_CODE_STEAM_CONTROLLER_INPUT) {
                    if (m_InputHandler->steamControllerCancelPressed()) {
                        cancelled = true;
                    }
                }
                // Controller feedback requests of the new host session (motion event rates,
                // LED, adaptive triggers; the last owns a heap report) are applied afterwards,
                // after the controllers have been announced to it again.
                else if (isControllerFeedbackEvent(ev)) {
                    deferredEvents.append(ev);
                }
                break;
            default:
                break;
            }
        }
    };

    const QString cancelHint = tr("Press Esc or controller B to cancel");

    for (int attempt = 1;
         attempt <= maxAttempts && !cancelled && !budget.stopped();
         attempt++) {
        renderReconnectOverlay((settingsChange ?
                                    tr("Applying new stream settings. Reconnecting (attempt %1 of %2)...") :
                                    tr("Connection lost. Reconnecting (attempt %1 of %2)..."))
                                   .arg(attempt).arg(maxAttempts) + "\n\n" + cancelHint);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Reconnect attempt %d of %d", attempt, maxAttempts);

        // Security: never reuse the remote input AES-GCM key/IV of the dead
        // session. The host restarts its nonce sequence for a new session, so
        // the same key would mean AES-GCM nonce reuse. Fresh values are sent
        // to the host via rikey/rikeyid in the /resume request.
        regenerateRemoteInputKey();

        // Run the connection start on a worker thread and pump events while we wait
        m_AsyncConnectionSuccess = false;
        m_HasReceivedVideo = false;
        m_ReconnectState = ReconnectState::Attempt;
        AsyncConnectionStartThread thread(this, &budget);
        thread.start();

        while (thread.isRunning()) {
            pumpEvents();
            if (cancelled) {
                budget.cancel();
            }
            if (budget.stopped()) {
                // Abort the in-progress connection attempt. Repeated because
                // LiStartConnection() clears the flag when it begins.
                LiInterruptConnection();
            }
            QCoreApplication::processEvents();
            SDL_Delay(10);
        }
        thread.wait();

        // Accept the connection only if it didn't end meanwhile (Terminated)
        auto expected = ReconnectState::Attempt;
        if (!budget.stopped() && m_AsyncConnectionSuccess &&
                m_ReconnectState.compare_exchange_strong(expected, ReconnectState::Inactive)) {
            reconnected = true;
            break;
        }

        // Failed (or cancelled after the attempt succeeded): clean up
        LiStopConnection();

        if (cancelled || attempt == maxAttempts) {
            break;
        }

        // Visible countdown until the next attempt
        Uint32 backoffUntil = SDL_GetTicks() + backoffMs;
        Uint32 lastShownSec = UINT32_MAX;
        while (!cancelled &&
               (Sint32)(backoffUntil - SDL_GetTicks()) > 0 &&
               !budget.stopped()) {
            Uint32 secLeft = (backoffUntil - SDL_GetTicks() + 999) / 1000;
            if (secLeft != lastShownSec) {
                lastShownSec = secLeft;
                renderReconnectOverlay((settingsChange ?
                                            tr("Applying new stream settings. Retrying in %1 s (attempt %2 of %3)...") :
                                            tr("Connection lost. Retrying in %1 s (attempt %2 of %3)..."))
                                           .arg(secLeft).arg(attempt + 1).arg(maxAttempts) +
                                       "\n\n" + cancelHint);
            }
            pumpEvents();
            QCoreApplication::processEvents();
            SDL_Delay(10);
        }

        // Exponential backoff, capped at 8 seconds
        backoffMs = (backoffMs * 2 > 8000) ? 8000 : backoffMs * 2;
    }

    m_ReconnectState = ReconnectState::Inactive;
    m_Reconnecting = false;
    destroyReconnectOverlay();

    for (SDL_Event& ev : deferredEvents) {
        if (!reconnected && isControllerFeedbackEvent(ev)) {
            // No session to apply them to: the stream ends
            discardControllerFeedbackEvent(ev);
            continue;
        }
        SDL_PushEvent(&ev);
    }

    if (reconnected) {
        // The new host session knows no controllers: announce the SDL gamepads again (arrival,
        // then state and battery) before any of their input reaches it, or the host would
        // allocate a generic pad on the first state packet and lose the controller type,
        // touchpad, motion, battery and haptics. SDL pads first, as at stream start, so the
        // host keeps the same player 1 in single-controller mode.
        m_InputHandler->reannounceControllers();

        // Steam Controller (2026) slots are announced to the new host session. The deferred
        // link events pushed above are handled after this, in the main loop.
        m_InputHandler->resumeSteamControllers();

        // moonlight-common-c has already called drSetup() with the new video
        // format. Recreate the decoder through the normal reset path.
        SDL_Event resetEvent = {};
        resetEvent.type = SDL_RENDER_DEVICE_RESET;
        SDL_PushEvent(&resetEvent);

        // Streaming is healthy again, so a subsequent SDL_QUIT is expected
        // to mean a real termination rather than another reconnect.
        m_UnexpectedTermination = false;
        m_TerminationErrorCode = 0;

        // The host restarted the stream at the launch bitrate, so any runtime
        // bitrate steps from before the drop no longer apply.
        if (HostRuntimeControl* control = m_HostRuntimeControl.load()) {
            control->streamRestarted(negotiatedBitrateKbps());
        }

        // The display mode follows a new stream resolution / frame rate
        // (only used in full-screen exclusive mode)
        if (settingsChange) {
            updateOptimalWindowDisplayMode();
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Reconnected");
        return true;
    }

    if (cancelled && settingsChange) {
        // Cancelling a stream settings change only leaves the stream (like
        // Android and iOS): Moonlight keeps running and the host app is not
        // quit (Quit app after streaming applies only to a normal end).
        m_StreamSettingsChangeCancelled = true;
        m_UnexpectedTermination = true;
    }
    else if (cancelled) {
        // The user cancelled: leave the stream without an error dialog. Moonlight
        // keeps running unless the quit-and-exit shortcut set m_ShouldExit, and
        // the host app is not quit (the host is likely unreachable).
        m_UnexpectedTermination = true;
    }
    else if (!settingsChange && !m_ShouldExit) {
        // Gave up: show the original termination error
        displayTerminationError(m_LastTerminationErrorCode);
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Reconnect ended: %s",
                cancelled ? "user cancelled" : "gave up");
    return false;
}

// Called in a non-main thread
bool Session::startConnectionAsync(const ReconnectBudget* budget)
{
    m_HostLaunchWarning.clear();
    // The UI should have ensured the old game was already quit
    // if we decide to stream a different game. Vibeshine host controls
    // (Remote Monitor/Input, Resume, the running-game copy) join beside
    // the running game instead.
    Q_ASSERT(m_Computer->currentGameId == 0 ||
             m_Computer->currentGameId == m_App.id ||
             m_App.isHostControl());

    bool enableGameOptimizations;
    if (m_Computer->isNvidiaServerSoftware) {
        // GFE will set all settings to 720p60 if it doesn't recognize
        // the chosen resolution. Avoid that by disabling SOPS when it
        // is not streaming a supported resolution.
        enableGameOptimizations = false;
        for (const NvDisplayMode &mode : std::as_const(m_Computer->displayModes)) {
            if (mode.width == m_StreamConfig.width &&
                    mode.height == m_StreamConfig.height) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Found host supported resolution: %dx%d",
                            mode.width, mode.height);
                enableGameOptimizations = m_Preferences->gameOptimizations;
                break;
            }
        }
    }
    else {
        // Always send SOPS to Sunshine because we may repurpose the
        // option to control whether the display mode is adjusted
        enableGameOptimizations = m_Preferences->gameOptimizations;
    }

    QString rtspSessionUrl;
    LaunchWarning::Warning launchWarning;

    try {
        NvHTTP http(m_Computer.data());
        // A reconnect attempt's requests end once the user cancels or the budget runs out
        http.setReconnectBudget(budget);
        // Vibeshine dispatches its host controls only from /launch; /resume
        // would just reattach to the running game. An auto-reconnect always
        // resumes: the game is still running even if we launched it.
        http.startApp(((m_Reconnecting || m_Computer->currentGameId != 0) && !m_App.isHostControl()) ? "resume" : "launch",
                      m_Computer->isNvidiaServerSoftware,
                      m_App.id, &m_StreamConfig,
                      enableGameOptimizations,
                      m_Preferences->playAudioOnHost,
                      m_InputHandler->getAttachedGamepadMask(),
                      m_InputHandler->getAttachedPlayStationGamepadMask(),
                      !m_Preferences->multiController,
                      // Nonary sends this whenever its VRR pacer is active; keep
                      // the separate setting for hosts with a VRR display path
                      // but a client presenting at a fixed rate.
                      m_Preferences->requestHostVrr || m_PresentationSettings.enableVrr,
                      m_Preferences->getEffectiveClientName(),
                      m_VirtualDisplayRequest,
                      m_VirtualDisplayScaleFactor,
                      rtspSessionUrl,
                      launchWarning);
    } catch (const GfeHttpResponseException& e) {
        if (e.getStatusCode() == 410 && m_App.isHostControl()) {
            // Vibeshine finished a host control without a stream; its message
            // is the result, not an error.
            if (!budget) {
                emit displayLaunchError(QString::fromUtf8(e.getStatusMessage()));
            }
            return false;
        }
        if ((e.getStatusCode() == 409 || e.getStatusCode() == 403) &&
                m_App.isHostControl() && *e.getStatusMessage() != '\0') {
            // Vibeshine Remote Monitor admission (e.g. "The running Remote Monitor
            // client does not support multiple screens."): the host's text is the
            // explanation, show it as-is.
            if (!budget) {
                emit displayLaunchError(QString::fromUtf8(e.getStatusMessage()));
            }
            return false;
        }
        if (!budget) {
            emit displayLaunchError(tr("Host returned error: %1").arg(e.toQString()));
        }
        return false;
    } catch (const QtNetworkReplyException& e) {
        if (!budget) {
            emit displayLaunchError(e.toQString());
        }
        return false;
    }

    if (budget && budget->stopped()) {
        return false;
    }

    QByteArray hostnameStr = m_Computer->activeAddress.address().toUtf8();
    QByteArray siAppVersion = m_Computer->appVersion.toUtf8();

    SERVER_INFORMATION hostInfo;
    LiInitializeServerInformation(&hostInfo);
    hostInfo.address = hostnameStr.data();
    hostInfo.serverInfoAppVersion = siAppVersion.data();
    hostInfo.serverCodecModeSupport = m_Computer->serverCodecModeSupport;

    // Older GFE versions didn't have this field
    QByteArray siGfeVersion;
    if (!m_Computer->gfeVersion.isEmpty()) {
        siGfeVersion = m_Computer->gfeVersion.toUtf8();
    }
    if (!siGfeVersion.isEmpty()) {
        hostInfo.serverInfoGfeVersion = siGfeVersion.data();
    }

    // Older GFE and Sunshine versions didn't have this field
    QByteArray rtspSessionUrlStr;
    if (!rtspSessionUrl.isEmpty()) {
        rtspSessionUrlStr = rtspSessionUrl.toUtf8();
        hostInfo.rtspSessionUrl = rtspSessionUrlStr.data();
    }

    if (m_Preferences->packetSize != 0) {
        // Override default packet size and remote streaming detection
        // NB: Using STREAM_CFG_AUTO will cap our packet size at 1024 for remote hosts.
        m_StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
        m_StreamConfig.packetSize = m_Preferences->packetSize;
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using custom packet size: %d bytes",
                    m_Preferences->packetSize);
    }
    else {
        // Use 1392 byte video packets by default
        m_StreamConfig.packetSize = 1392;

        // getActiveAddressReachability() does network I/O, so we only attempt to check
        // reachability if we've already contacted the PC successfully.
        switch (m_Computer->getActiveAddressReachability()) {
        case NvComputer::RI_LAN:
            // This address is on-link, so treat it as a local address
            // even if it's not in RFC 1918 space or it's an IPv6 address.
            m_StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
            break;
        case NvComputer::RI_VPN:
            // It looks like our route to this PC is over a VPN, so cap at 1024 bytes.
            // Treat it as remote even if the target address is in RFC 1918 address space.
            m_StreamConfig.streamingRemotely = STREAM_CFG_REMOTE;
            m_StreamConfig.packetSize = 1024;
            break;
        default:
            // If we don't have reachability info, let moonlight-common-c decide.
            m_StreamConfig.streamingRemotely = STREAM_CFG_AUTO;
            break;
        }
    }

    // If the user has chosen YUV444 without adjusting the bitrate but the host doesn't
    // support YUV444 streaming, use the default non-444 bitrate for the stream instead.
    // This should provide equivalent image quality for YUV420 as the stream would have
    // had if the host supported YUV444 (though obviously with 4:2:0 subsampling).
    // If the user has adjusted the bitrate from default, we'll assume they really wanted
    // that value and not second guess them.
    if (m_Preferences->enableYUV444 &&
        m_Preferences->autoAdjustBitrate &&
        !(m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_YUV444)) {
        int defaultYuv444Bitrate = StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                                           m_StreamConfig.height,
                                                                           m_StreamConfig.fps,
                                                                           true);
        const int maxSliderBitrate = m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_PYROWAVE ? 3000000 : 2000000;
        int clampedYuv444Bitrate = qBound(500, defaultYuv444Bitrate, maxSliderBitrate);

        if (m_StreamConfig.bitrate == defaultYuv444Bitrate ||
            m_StreamConfig.bitrate == clampedYuv444Bitrate) {
            int defaultYuv420Bitrate = StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                                               m_StreamConfig.height,
                                                                               m_StreamConfig.fps,
                                                                               false);
            m_StreamConfig.bitrate = qMin(m_StreamConfig.bitrate, qMax(500, defaultYuv420Bitrate));
        }
    }

    // The bitrate setting is sized for PyroWave whenever PyroWave is the selected
    // codec: its slider spans up to several Gbps and calibration writes link-sized
    // values. Once capability checks have ruled PyroWave out for this launch, a
    // conventional codec would be asked to fill that budget, so always fall back
    // to the stock default here (custom or calibrated PyroWave values included).
    if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_PYROWAVE &&
        !(m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE)) {
        const int stockBitrate =
            StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                    m_StreamConfig.height,
                                                    m_StreamConfig.fps,
                                                    (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_YUV444) != 0);
        if (m_StreamConfig.bitrate != stockBitrate) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "PyroWave is unavailable for this launch; using the standard default bitrate %d Kbps instead of %d Kbps",
                        stockBitrate, m_StreamConfig.bitrate);
            m_StreamConfig.bitrate = stockBitrate;
        }
    }

    // PyroWave offered together with a standard codec: moonlight-common-c switches
    // to this bitrate if the host negotiates the standard codec. Like the fallback
    // above, the bitrate setting is sized for PyroWave, so use the stock default.
    m_StreamConfig.pyrowaveFallbackBitrate = 0;
    if (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) {
        const int stockFormats = m_StreamConfig.supportedVideoFormats & ~VIDEO_FORMAT_MASK_PYROWAVE;
        if (stockFormats != 0) {
            m_StreamConfig.pyrowaveFallbackBitrate =
                StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                        m_StreamConfig.height,
                                                        m_StreamConfig.fps,
                                                        (stockFormats & VIDEO_FORMAT_MASK_YUV444) != 0);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "PyroWave requested with standard codec fallback 0x%x at %d Kbps",
                        stockFormats, m_StreamConfig.pyrowaveFallbackBitrate);
        }
    }

    // PyroWave partial frames: let the receive thread release a frame that
    // lost optional detail by its VRR slot instead of after a fixed silence.
    // Nothing is published unless the VRR pacer runs timestamp playout.
#ifdef HAVE_FFMPEG
    VrrReceiveDeadline::clear();
#ifdef Q_OS_WIN
    LiSetVideoFrameStartCallback(qgetenv("MOONLIGHT_VRR_COMPOSITION_GAP_REFRESH") == "1" ?
                                    VrrPacingWorker::notifyFrameStart : nullptr);
#endif
    LiSetVideoReassemblyDeadlineCallback([](uint32_t rtpTimestamp) {
        return VrrReceiveDeadline::deadlineUs(rtpTimestamp, LiGetMicroseconds());
    });
#else
    LiSetVideoReassemblyDeadlineCallback(nullptr);
#endif

    if (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE) {
        // Route selection above may have reduced the packet size since preflight.
        // Budget the richest PyroWave format still offered.
        applyAutoPyroWaveBitrate(m_StreamConfig.streamingRemotely == STREAM_CFG_AUTO ? 1024 : m_StreamConfig.packetSize,
                                 (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE & VIDEO_FORMAT_MASK_YUV444) != 0,
                                 (m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_PYROWAVE & VIDEO_FORMAT_MASK_10BIT) != 0);
        m_StreamConfig.pyrowaveLinkMbps = NetworkBuffers::routedWiredLinkMbps(
            QHostAddress(m_Computer->activeAddress.address()));
        // Calibration's loss-free frame pace. Hosts without support ignore it.
        m_StreamConfig.pyrowavePaceMbps = (std::max)(0, m_Preferences->pyroWavePaceMbps);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "PyroWave pacing hints: link %d Mbps, calibrated pace %d Mbps",
                    m_StreamConfig.pyrowaveLinkMbps, m_StreamConfig.pyrowavePaceMbps);
    }

    // common-c derives ML_FF_HAPTICS_PCM / ML_FF_CONTROLLER_SPEAKER_PCM from
    // whether these callbacks are set, so leaving them null when the user has
    // disabled DualSense haptics keeps the session identical to stock.
    CONNECTION_LISTENER_CALLBACKS connCallbacks = k_ConnCallbacks;
    ConnListenerControllerSpeakerPcm speakerPcmCallback = nullptr;
#if (defined(Q_OS_WIN) || defined(Q_OS_LINUX) || defined(Q_OS_MACOS)) && SDL_VERSION_ATLEAST(2, 24, 0)
    speakerPcmCallback = DualSenseHaptics::receiveSpeaker;
#endif
    if (!m_Preferences->dualSenseHaptics) {
        connCallbacks.controllerHaptics = nullptr;
        speakerPcmCallback = nullptr;
    }

    // A reconnect reuses callbacks that moonlight-common-c already filled in
    prepareVideoCallbacksForConnection(&m_VideoCallbacks);

    // The Steam Controller (2026) haptic and settings relays are registered here rather than in
    // k_ConnCallbacks, which keeps its V1 layout. They are delivered straight to the driver's
    // registry (not through the SDL event queue: haptics are latency sensitive and the driver
    // has its own writer thread). The extended common-c is required (steamcontrollerprotocol.h).
    // Opt-in: with the driver off no Steam callback is registered, so the host's Steam haptic and
    // settings packets are dropped by common-c exactly as on a stock client.
    ConnListenerSteamHaptic steamHapticCallback = nullptr;
    ConnListenerSteamSettings steamSettingsCallback = nullptr;
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_Preferences->steamControllerDriver) {
        steamHapticCallback = SteamControllerHost::clSteamHaptic;
        steamSettingsCallback = SteamControllerHost::clSteamSettings;
    }
#endif
    // Wait through network dropouts: a longer control peer timeout (0 keeps common-c's 10 s).
    // Set before every start, reconnects included, so a changed setting never lingers.
    {
        int graceMs = NetworkGrace::nativeMilliseconds(m_Preferences->networkDropGrace);
        if (graceMs > 0) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Wait through network dropouts: %d s",
                        m_Preferences->networkDropGrace);
        }
        LiSetNetworkGracePeriodMs(graceMs);
    }

    if (budget && budget->stopped()) {
        return false;
    }
    int err = LiStartConnectionWithSteamController(&hostInfo, &m_StreamConfig,
                                                   &connCallbacks,
                                                   &m_VideoCallbacks,
                                                   &m_AudioCallbacks,
                                                   NULL, 0, NULL, 0,
                                                   speakerPcmCallback,
                                                   steamHapticCallback,
                                                   steamSettingsCallback);
    if (err != 0) {
        // We already displayed an error dialog in the stage failure
        // listener.
        return false;
    }

    m_HostLaunchWarning = LaunchWarning::text(launchWarning);
    if (m_App.hostControl() == NvApp::HostControl::RemoteInput) {
        // Vibeshine Remote Input streams a black picture; make that expected.
        QString note = tr("Input only: your keyboard, mouse and controllers drive the host. No video is streamed.");
        m_HostLaunchWarning = m_HostLaunchWarning.isEmpty() ? note : note + "\n" + m_HostLaunchWarning;
    }
    emit connectionStarted();
    return true;
}

void Session::flushWindowEvents()
{
    // Pump events to ensure all pending OS events are posted
    SDL_PumpEvents();

    // Insert a barrier to discard any additional window events.
    // We don't use SDL_FlushEvent() here because it could cause
    // important events to be lost.
    m_FlushingWindowEventsRef++;

    // This event will cause us to set m_FlushingWindowEvents back to false.
    SDL_Event flushEvent = {};
    flushEvent.type = SDL_USEREVENT;
    flushEvent.user.code = SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER;
    SDL_PushEvent(&flushEvent);
}

void Session::setShouldExit(bool quitHostApp)
{
    // If the caller has explicitly asked us to quit the host app,
    // override whatever the preferences say and do it. If the
    // caller doesn't override to force quit, let the preferences
    // dictate what we do.
    if (quitHostApp) {
        m_Preferences->quitAppAfter = true;
    }

    m_ShouldExit = true;
}

void Session::start()
{
    // Wait for any old session to finish cleanup
    s_ActiveSessionSemaphore.acquire();

    // Discard any stale session events left over from a previous session
    drainPendingSessionEvents();

    // We're now active
    s_ActiveSession = this;
    acquireStreamActiveLock();

#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
    if (m_Preferences->enableVrr && m_Preferences->enableVsync && m_Preferences->ultraLowLatencyVrr) {
        qualifyMacUltraLowLatencyVrr();
        const bool qualified = m_PresentationSettings.ultraLowLatencyVrr;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Ultra Low Latency VRR: %s, streaming at %d FPS",
                    qualified ? "native Metal presenter qualified" : "native Metal presenter unavailable",
                    m_StreamConfig.fps);
        if (!qualified) {
            emitLaunchWarning(tr("Ultra Low Latency VRR is not supported on this display or system. An external variable-refresh display and compatible native fullscreen Metal renderer are required. Low-latency presentation will not be used."));
        }
    }
#endif

    if (m_Preferences->traceVrrFrames) {
        Utils::flushLogs();
        const QJsonObject metadata{
            {"requested_width", m_StreamConfig.width},
            {"requested_height", m_StreamConfig.height},
            {"requested_fps", m_StreamConfig.fps},
            {"bitrate_kbps", m_StreamConfig.bitrate},
            {"vrr_requested", m_Preferences->enableVrr},
            {"vrr_qualified", m_PresentationSettings.enableVrr},
            {"display_refresh_hz", m_PresentationSettings.refreshRate},
            {"latency_mode", m_PresentationSettings.vrrLatencyMode},
            {"vrr_buffer_per_mille", m_PresentationSettings.vrrTimingOptions.bufferPerMille},
            {"vrr_target_hundredths", m_PresentationSettings.vrrTimingOptions.targetHundredths},
            {"vrr_history_seconds", m_PresentationSettings.vrrTimingOptions.historySeconds},
            {"vrr_tolerance_us", m_PresentationSettings.vrrTimingOptions.toleranceUs},
            {"reduce_judder", m_PresentationSettings.smoothVrrFrameTiming}
        };
        QString error;
        m_DiagnosticCapture = DiagnosticCapture::begin(DiagnosticCapture::rootDirectory(), metadata, error);
        if (m_DiagnosticCapture) {
            m_Preferences->setDiagnosticsStatus(tr("Recording folder: %1. Disconnect before exporting.")
                .arg(QDir::toNativeSeparators(m_DiagnosticCapture->directory())));
            qInfo() << "VRR diagnostic capture:" << m_DiagnosticCapture->directory();
        }
        else {
            m_Preferences->setDiagnosticsStatus(error);
            qWarning() << "Settings diagnostics not enabled:" << error;
        }
    }

    // Initialize the gamepad code with our preferences
    // NB: m_InputHandler must be initialize before starting the connection.
    m_InputHandler = new SdlInputHandler(*m_Preferences, m_StreamConfig.width, m_StreamConfig.height);

    // Kick off the async connection thread then return to the caller to pump the event loop
    auto thread = new AsyncConnectionStartThread(this);
    QObject::connect(thread, &QThread::finished, this, &Session::exec);
    QObject::connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    thread->start();
}

void Session::interrupt()
{
    // Stop any connection in progress
    LiInterruptConnection();

    // Inject a quit event to our SDL event loop
    SDL_Event event;
    event.type = SDL_QUIT;
    event.quit.timestamp = SDL_GetTicks();
    SDL_PushEvent(&event);
}

void Session::dispatchDeferredCleanup()
{
    // Interrupt the connection immediately so moonlight-common-c does not
    // spawn new termination callbacks before LiStopConnection() runs.
    LiInterruptConnection();

    // Destroy the input handler now. This must be destroyed
    // before allowing the UI to continue execution or it could
    // interfere with SdlGamepadKeyNavigation.
    delete m_InputHandler;
    m_InputHandler = nullptr;

    // Destroy the decoder, since this must be done on the main thread.
    // NB: This must happen before LiStopConnection() for pull-based
    // decoders.
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);

    // The decoder reads host metrics until it has been destroyed.
    delete m_HostRuntimeControl.exchange(nullptr);

    // This must be called after the decoder is deleted, because
    // the renderer may want to interact with the window.
    if (m_Window != nullptr) {
        SDL_DestroyWindow(m_Window);
        m_Window = nullptr;
    }

    // Discard any stale session events before returning to the Qt GUI.
    drainPendingSessionEvents();

    SDL_QuitSubSystem(SDL_INIT_VIDEO);

    // Transfer ownership away from QML GC so deferred cleanup cannot UAF this
    // Session after StreamSegue is popped and destroyed by StackView.
    QQmlEngine::setObjectOwnership(this, QQmlEngine::CppOwnership);

    // Cleanup can take a while, so dispatch it to a worker thread.
    // When it is complete, it will release our s_ActiveSessionSemaphore
    // reference.
    QThreadPool::globalInstance()->start(new DeferredSessionCleanupTask(this));
}

void Session::exec()
{
    // If the connection failed, clean up and abort the connection.
    if (!m_AsyncConnectionSuccess) {
        dispatchDeferredCleanup();
        return;
    }

    // Pump the Qt event loop one last time before we create our SDL window
    // This is sometimes necessary for the QML code to process any signals
    // we've emitted from the async connection thread.
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    QCoreApplication::sendPostedEvents();

#ifdef STEAM_LINK
    // We need a little delay before creating the window or we will trigger some kind
    // of graphics driver bug on Steam Link that causes a jagged overlay to appear in
    // the top right corner randomly.
    SDL_Delay(500);
#endif

    // Request at least 8 bits per color for GL
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);

    // Disable depth and stencil buffers
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

    // We always want a resizable window with High DPI enabled
    Uint32 defaultWindowFlags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;

    // If we're starting in windowed mode and the Moonlight GUI is maximized or
    // minimized, match that with the streaming window.
    if (!m_IsFullScreen && m_QtWindow != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        // Qt 5.10+ can propagate multiple states together
        if (m_QtWindow->windowStates() & Qt::WindowMaximized) {
            defaultWindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
        if (m_QtWindow->windowStates() & Qt::WindowMinimized) {
            defaultWindowFlags |= SDL_WINDOW_MINIMIZED;
        }
#else
        // Qt 5.9 only supports a single state at a time
        if (m_QtWindow->windowState() == Qt::WindowMaximized) {
            defaultWindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
        else if (m_QtWindow->windowState() == Qt::WindowMinimized) {
            defaultWindowFlags |= SDL_WINDOW_MINIMIZED;
        }
#endif
    }

    const bool reuseFullscreenWindow = m_Window != nullptr;
    if (!m_Window) {
        int x, y, width, height;
        getWindowDimensions(m_StreamConfig.width, m_StreamConfig.height, false, x, y, width, height);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Initial window dimensions: %dx%d", width, height);
        m_Window = createStreamWindow(x, y, width, height, defaultWindowFlags);
        if (!m_Window) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "SDL_CreateWindow() failed: %s",
                         SDL_GetError());

            dispatchDeferredCleanup();
            return;
        }
    }

    m_InputHandler->setWindow(m_Window);

    QSvgRenderer svgIconRenderer(QString(":/res/moonlight.svg"));
    QImage svgImage(ICON_SIZE, ICON_SIZE, QImage::Format_RGBA8888);
    svgImage.fill(0);

    QPainter svgPainter(&svgImage);
    svgIconRenderer.render(&svgPainter);
    SDL_Surface* iconSurface = SDL_CreateRGBSurfaceWithFormatFrom((void*)svgImage.constBits(),
                                                                  svgImage.width(),
                                                                  svgImage.height(),
                                                                  32,
                                                                  4 * svgImage.width(),
                                                                  SDL_PIXELFORMAT_RGBA32);
#ifndef Q_OS_DARWIN
    // Other platforms seem to preserve our Qt icon when creating a new window.
    if (iconSurface != nullptr) {
        // This must be called before entering full-screen mode on Windows
        // or our icon will not persist when toggling to windowed mode
        SDL_SetWindowIcon(m_Window, iconSurface);
    }
#endif

    if (!reuseFullscreenWindow) {
        // Configure the display mode before entering fullscreen.
        updateOptimalWindowDisplayMode();
        if (m_IsFullScreen) {
            SDL_SetWindowFullscreen(m_Window, m_FullScreenFlag);
        }
    }

    bool needsFirstEnterCapture = false;
    bool needsPostDecoderCreationCapture = false;

    // Avoid capturing the mouse initially for windowed relative mode.
    // We still capture in windowed absolute mode because it doesn't
    // constrain the motion of the cursor. This allows the user to
    // easily reposition or resize the window.
    if (m_IsFullScreen || m_Preferences->absoluteMouseMode) {
        // HACK: For Wayland, we wait until we get the first SDL_WINDOWEVENT_ENTER
        // event where it seems to work consistently on GNOME. For other platforms,
        // especially where SDL may call SDL_RecreateWindow(), we must only capture
        // after the decoder is created.
        if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0) {
            // Native Wayland: Capture on SDL_WINDOWEVENT_ENTER
            needsFirstEnterCapture = true;
        }
        else {
            // X11/XWayland: Capture after decoder creation
            needsPostDecoderCreationCapture = true;
        }
    }

    // Disable the screen saver if requested
    if (m_Preferences->keepAwake) {
        SDL_DisableScreenSaver();
    }

    // Hide Qt's fake mouse cursor on EGLFS systems
    if (QGuiApplication::platformName() == "eglfs") {
        QGuiApplication::setOverrideCursor(QCursor(Qt::BlankCursor));
    }

    // Set timer resolution to 1 ms on Windows for greater
    // sleep precision and more accurate callback timing.
    SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "1");

    int currentDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);

    // Now that we're about to stream, any SDL_QUIT event is expected
    // unless it comes from the connection termination callback where
    // (m_UnexpectedTermination is set back to true).
    m_UnexpectedTermination = false;

    // Start rich presence to indicate we're in game
    RichPresenceManager presence(*m_Preferences, m_App.name);

    // Hold the display GPU at high-performance clocks if requested
    GpuPerformanceHold gpuPerformance(m_Preferences->highPerformanceGpuPower);

    // Toggle the stats overlay if requested by the user
    m_OverlayManager.setOverlayState(Overlay::OverlayDebug, m_Preferences->showPerformanceOverlay);
    m_OverlayManager.setTimingGraphState(m_Preferences->showFrametimeGraph);

    // Switch to async logging mode when we enter the SDL loop
    StreamUtils::enterAsyncLoggingMode();

    m_InputHandler->initializeControllers();

    // Hijack this thread to be the SDL main thread. We have to do this
    // because we want to suspend all Qt processing until the stream is over.
    SDL_Event event;
    auto notifyDecoderWindowState = [this](uint32_t stateChangeFlags) {
        if (m_VideoDecoder == nullptr) {
            return;
        }

        WINDOW_STATE_CHANGE_INFO windowChangeInfo = {};
        windowChangeInfo.window = m_Window;
        windowChangeInfo.stateChangeFlags = stateChangeFlags;

        // State-only notifications are advisory.  Legacy renderers may return
        // false for these new flags, but they must never force a renderer reset.
        m_VideoDecoder->notifyWindowChanged(&windowChangeInfo);
    };

    // The async thread only supplies this after RTSP connection success. Start
    // its lifetime when the streaming window is ready, without a Qt dialog.
    bool hostWarningVisible = !m_HostLaunchWarning.isEmpty();
    const auto hostWarningExpiresAt = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    if (hostWarningVisible) {
        m_OverlayManager.setStatusMessage(Overlay::StatusSource::HostLaunch,
                                         m_HostLaunchWarning.toUtf8().toStdString());
        m_HostLaunchWarning.clear();
    }

    // Optional Vibeshine in-stream controls (runtime bitrate, host metrics).
    // All network I/O happens on its own thread.
    m_HostRuntimeControl = new HostRuntimeControl(m_Computer.data(), m_OverlayManager, negotiatedBitrateKbps());

    // Debug mode only: periodic frame-flow heartbeat (no-op otherwise)
    DebugMode::startStreamHeartbeat();

    // Optional: gamepads read on a thread of their own (gamepadpollthread.h). While it runs, this
    // thread holds SDL_LockJoysticks() whenever it isn't waiting for events.
    std::unique_ptr<GamepadPollThread> gamepadPoll;
#if SDL_VERSION_ATLEAST(2, 0, 18) && !defined(STEAM_LINK)
    if (m_Preferences->gamepadPollThread) {
        if (GamepadPoll::supported()) {
            gamepadPoll.reset(new GamepadPollThread(GamepadPoll::sdlHooks(), m_InputHandler->getOpenGamepadCount()));
        }
        else {
            SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                        "Reading gamepads on their own thread needs sdl2-compat (SDL3); reading them on the main thread");
        }
    }
#endif

    for (;;) {
        DebugMode::noteMainLoopIteration();
        if (hostWarningVisible && std::chrono::steady_clock::now() >= hostWarningExpiresAt) {
            m_OverlayManager.setStatusMessage(Overlay::StatusSource::HostLaunch, "");
            hostWarningVisible = false;
        }
#if SDL_VERSION_ATLEAST(2, 0, 18) && !defined(STEAM_LINK)
        if (gamepadPoll) {
            gamepadPoll->setOpenGamepads(m_InputHandler->getOpenGamepadCount());

            // Wait without taking the event out: sdl2-compat converts it on the way out,
            // reading the joystick lists the gamepad thread may be rebuilding
            gamepadPoll->mainWaiting();
            if (!SDL_WaitEventTimeout(nullptr, 1000)) {
                presence.runCallbacks();
                continue;
            }
            gamepadPoll->mainHandling();
            if (!SDL_PollEvent(&event)) {
                // Only SDL's poll sentinel was ahead of it; the next wait returns at once
                continue;
            }
        }
        // SDL 2.0.18 has a proper wait event implementation that uses platform
        // support to block on events rather than polling on Windows, macOS, X11,
        // and Wayland. It will fall back to 1 ms polling if a joystick is
        // connected, so we don't use it for STEAM_LINK to ensure we only poll
        // every 10 ms.
        //
        // NB: This behavior was introduced in SDL 2.0.16, but had a few critical
        // issues that could cause indefinite timeouts, delayed joystick detection,
        // and other problems.
        else if (!SDL_WaitEventTimeout(&event, 1000)) {
            presence.runCallbacks();
            continue;
        }
#else
        // We explicitly use SDL_PollEvent() and SDL_Delay() because
        // SDL_WaitEvent() has an internal SDL_Delay(10) inside which
        // blocks this thread too long for high polling rate mice and high
        // refresh rate displays.
        if (!SDL_PollEvent(&event)) {
#ifndef STEAM_LINK
            SDL_Delay(1);
#else
            // Waking every 1 ms to process input is too much for the low performance
            // ARM core in the Steam Link, so we will wait 10 ms instead.
            SDL_Delay(10);
#endif
            presence.runCallbacks();
            continue;
        }
#endif
        switch (event.type) {
        case SDL_QUIT:
HandleStreamEnd:
            // If the connection was interrupted by a transient network problem
            // (rather than a user-initiated quit), try to silently reconnect
            // before tearing the session down.
            if (m_ConnectionInterrupted && !m_ShouldExit) {
                m_ConnectionInterrupted = false;

                // A -1 can also be a game that exited on the host (see
                // clConnectionTerminated). Then there is nothing to resume:
                // end the stream like a normal game exit, without an error.
                if (m_LastTerminationErrorCode == -1 && hostHasNoRunningGame()) {
                    // No game left to quit on the host
                    m_UnexpectedTermination = true;
                }
                else {
                    if (tryReconnect()) {
                        // Streaming resumed; keep running the event loop
                        continue;
                    }

                    // Reconnect gave up (tryReconnect() showed the original
                    // termination error) or was cancelled: fall through to cleanup.
                }
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Quit event received");
            if (DebugMode::isEnabled()) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "[debug] Quit path: leaving stream (exit app afterwards: %s, unexpected termination: %s, quit host app: %s)",
                            m_ShouldExit ? "yes" : "no",
                            m_UnexpectedTermination ? "yes" : "no",
                            m_Preferences->quitAppAfter ? "yes" : "no");
            }
            goto DispatchDeferredCleanup;

        case SDL_APP_WILLENTERBACKGROUND:
            notifyDecoderWindowState(WINDOW_STATE_CHANGE_SUSPENDED);
            break;

        case SDL_APP_DIDENTERFOREGROUND:
            LiResetCaptureClock();
            notifyDecoderWindowState(WINDOW_STATE_CHANGE_RESTORED);
            break;

        case SDL_USEREVENT:
            switch (event.user.code) {
            case SDL_CODE_FRAME_READY:
                if (m_VideoDecoder != nullptr) {
                    if (gamepadPoll) {
                        // No joystick calls in rendering; don't hold the gamepad thread up
                        // while a present waits for vsync
                        gamepadPoll->mainWaiting();
                    }
                    m_VideoDecoder->renderFrameOnMainThread();
                }
                break;
            case SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER:
                m_FlushingWindowEventsRef--;
                break;
            case SDL_CODE_CONNECTION_TERMINATED:
                handleConnectionTerminated(static_cast<int>(reinterpret_cast<intptr_t>(event.user.data1)));
                goto HandleStreamEnd;
            case SDL_CODE_GAMECONTROLLER_RUMBLE:
                m_InputHandler->rumble((uint16_t)(uintptr_t)event.user.data1,
                                       (uint16_t)((uintptr_t)event.user.data2 >> 16),
                                       (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS:
                m_InputHandler->rumbleTriggers((uint16_t)(uintptr_t)event.user.data1,
                                               (uint16_t)((uintptr_t)event.user.data2 >> 16),
                                               (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_RUMBLE_BOOST_END:
                m_InputHandler->rumbleBoostEnd((uint16_t)(uintptr_t)event.user.data1,
                                               (uint16_t)(uintptr_t)event.user.data2);
                break;
            case SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE:
                m_InputHandler->setMotionEventState((uint16_t)(uintptr_t)event.user.data1,
                                                    (uint8_t)((uintptr_t)event.user.data2 >> 16),
                                                    (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED:
                m_InputHandler->setControllerLED((uint16_t)(uintptr_t)event.user.data1,
                                                 (uint8_t)((uintptr_t)event.user.data2 >> 16),
                                                 (uint8_t)((uintptr_t)event.user.data2 >> 8),
                                                 (uint8_t)((uintptr_t)event.user.data2));
                break;
            case SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS:
                m_InputHandler->setAdaptiveTriggers((uint16_t)(uintptr_t)event.user.data1,
                                                    (DualSenseOutputReport *)event.user.data2);
                break;
            case SDL_CODE_HOST_RUNTIME_UPDATED:
                m_InputHandler->refreshStreamMenu();
                break;
            case SDL_CODE_APPLY_STREAM_SETTINGS:
                if (!m_StreamSettingsChangePending) {
                    break;
                }
                m_StreamSettingsChangePending = false;
                if (m_ShouldExit) {
                    break;
                }
                applyPendingStreamSettings();
                if (m_ConnectionInterrupted) {
                    // The connection dropped meanwhile: the pending SDL_QUIT
                    // reconnects, now with the new settings
                    break;
                }
                m_StreamSettingsChangeCancelled = false;
                if (tryReconnect(true)) {
                    break;
                }
                // Gave up: leave the stream like a failed reconnect.
                // Cancelled: just leave it, without an error dialog.
                if (!m_ShouldExit && !m_StreamSettingsChangeCancelled) {
                    m_UnexpectedTermination = true;
                    emit displayLaunchError(tr("Moonlight couldn't reconnect to your host PC with the new stream settings (%1x%2, %3 FPS).")
                                                .arg(m_StreamConfig.width).arg(m_StreamConfig.height).arg(m_StreamConfig.fps));
                }
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Leaving the stream after a failed stream settings change");
                goto DispatchDeferredCleanup;
            case SDL_CODE_STEAM_CONTROLLER_LINK:
                m_InputHandler->handleSteamControllerEvent(&event.user);
                break;
            case SDL_CODE_STEAM_CONTROLLER_INPUT:
                m_InputHandler->handleSteamControllerInput();
                break;
            case SDL_CODE_GAMECONTROLLER_GONE:
                m_InputHandler->finishGamepadRemoval((uintptr_t)event.user.data1);
                break;
            case SDL_CODE_MOUSE_EMULATION_TICK:
                m_InputHandler->handleMouseEmulationTick((int)(uintptr_t)event.user.data1);
                break;
            default:
                SDL_assert(false);
            }
            break;

        case SDL_WINDOWEVENT:
            switch (event.window.event) {
            case SDL_WINDOWEVENT_MINIMIZED:
            case SDL_WINDOWEVENT_HIDDEN:
                notifyDecoderWindowState(WINDOW_STATE_CHANGE_MINIMIZED);
                break;
            case SDL_WINDOWEVENT_RESTORED:
                LiResetCaptureClock();
                [[fallthrough]];
            case SDL_WINDOWEVENT_SHOWN:
                notifyDecoderWindowState(WINDOW_STATE_CHANGE_RESTORED);
                break;
            }

            // Early handling of some events
            switch (event.window.event) {
            case SDL_WINDOWEVENT_FOCUS_LOST:
                if (m_Preferences->muteOnFocusLoss) {
                    m_AudioMuted = true;
                }
                m_InputHandler->notifyFocusLost();
                break;
            case SDL_WINDOWEVENT_FOCUS_GAINED:
                if (m_Preferences->muteOnFocusLoss) {
                    m_AudioMuted = false;
                }
                m_InputHandler->notifyFocusGained();
                break;
            case SDL_WINDOWEVENT_LEAVE:
                m_InputHandler->notifyMouseLeave();
                break;
            }

            presence.runCallbacks();

            // Capture the mouse on SDL_WINDOWEVENT_ENTER if needed
            if (needsFirstEnterCapture && event.window.event == SDL_WINDOWEVENT_ENTER) {
                m_InputHandler->setCaptureActive(true);
                needsFirstEnterCapture = false;
            }

            // We want to recreate the decoder for resizes (full-screen toggles) and the initial shown event.
            // We use SDL_WINDOWEVENT_SIZE_CHANGED rather than SDL_WINDOWEVENT_RESIZED because the latter doesn't
            // seem to fire when switching from windowed to full-screen on X11.
            if (event.window.event != SDL_WINDOWEVENT_SIZE_CHANGED &&
                (event.window.event != SDL_WINDOWEVENT_SHOWN || m_VideoDecoder != nullptr)) {
                // Check that the window display hasn't changed. If it has, we want
                // to recreate the decoder to allow it to adapt to the new display.
                // This will allow Pacer to pull the new display refresh rate.
#if SDL_VERSION_ATLEAST(2, 0, 18)
                // On SDL 2.0.18+, there's an event for this specific situation
                if (event.window.event != SDL_WINDOWEVENT_DISPLAY_CHANGED) {
                    break;
                }
#else
                // Prior to SDL 2.0.18, we must check the display index for each window event
                if (SDL_GetWindowDisplayIndex(m_Window) == currentDisplayIndex) {
                    break;
                }
#endif
            }
#ifdef Q_OS_WIN32
            // We can get a resize event after being minimized. Recreating the renderer at that time can cause
            // us to start drawing on the screen even while our window is minimized. Minimizing on Windows also
            // moves the window to -32000, -32000 which can cause a false window display index change. Avoid
            // that whole mess by never recreating the decoder if we're minimized.
            if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
                break;
            }
#endif

            if (m_FlushingWindowEventsRef > 0) {
                // Ignore window events for renderer reset if flushing
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Dropping window event during flush: %d (%d %d)",
                            event.window.event,
                            event.window.data1,
                            event.window.data2);
                break;
            }

            // Allow the renderer to handle the state change without being recreated
            if (m_VideoDecoder) {
                bool forceRecreation = false;

                WINDOW_STATE_CHANGE_INFO windowChangeInfo = {};
                windowChangeInfo.window = m_Window;

                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    windowChangeInfo.stateChangeFlags |= WINDOW_STATE_CHANGE_SIZE;

                    windowChangeInfo.width = event.window.data1;
                    windowChangeInfo.height = event.window.data2;
                }

                int newDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);

                // A DISPLAY_CHANGED notification can describe a refresh-mode
                // switch on the same monitor, not just a move to another
                // display. Some backends report that mode transition as a
                // size change instead, so cover both before letting an
                // adapter retain the old immutable timing period.
                bool refreshMayHaveChanged = newDisplayIndex != currentDisplayIndex ||
                    event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED;
#if SDL_VERSION_ATLEAST(2, 0, 18)
                refreshMayHaveChanged = refreshMayHaveChanged ||
                    event.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED;
#endif
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
                forceRecreation = refreshMayHaveChanged && invalidateMacUltraLowLatencyVrrIfDisplayChanged();
#endif
                if (m_PresentationSettings.enableVrr && refreshMayHaveChanged) {
                    int currentRefreshRate = 0;
                    bool adaptiveDisplayAvailable = true;
#ifdef Q_OS_DARWIN
                    adaptiveDisplayAvailable = queryMacDisplayTiming(m_Window).supportsVariableRefresh();
#endif
                    if (!StreamUtils::tryGetDisplayRefreshRate(m_Window,
                                                               currentRefreshRate) ||
                            currentRefreshRate != m_PresentationSettings.refreshRate ||
                            !adaptiveDisplayAvailable) {
                        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                    "VRR disabled for this session after display timing changed or became unavailable; falling back to fixed pacing");
                        m_PresentationSettings.enableVrr = false;
                        forceRecreation = true;
                    }
                }

                if (newDisplayIndex != currentDisplayIndex) {
                    windowChangeInfo.stateChangeFlags |= WINDOW_STATE_CHANGE_DISPLAY;

                    windowChangeInfo.displayIndex = newDisplayIndex;

                    // A VRR session's refresh is intentionally immutable. If
                    // the window crosses to a display with a different (or
                    // unreadable) refresh, recreate the decoder on the safe
                    // legacy path instead of pacing against a stale period.
                    SDL_DisplayMode oldMode, newMode;
                    if (SDL_GetCurrentDisplayMode(currentDisplayIndex, &oldMode) < 0 ||
                            SDL_GetCurrentDisplayMode(newDisplayIndex, &newMode) < 0 ||
                            oldMode.refresh_rate != newMode.refresh_rate) {
                        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                    "Forcing renderer recreation due to refresh rate change between displays");
                        if (m_PresentationSettings.enableVrr) {
                            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                        "VRR disabled for this session after display refresh changed; falling back to fixed pacing");
                            m_PresentationSettings.enableVrr = false;
                        }
                        forceRecreation = true;
                    }
                }

                if (!forceRecreation && m_VideoDecoder->notifyWindowChanged(&windowChangeInfo)) {
                    // Update the window display mode based on our current monitor
                    // NB: Avoid a useless modeset by only doing this if it changed.
                    if (newDisplayIndex != currentDisplayIndex) {
                        currentDisplayIndex = newDisplayIndex;
                        updateOptimalWindowDisplayMode();
                    }

                    break;
                }
            }

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Recreating renderer for window event: %d (%d %d)",
                        event.window.event,
                        event.window.data1,
                        event.window.data2);

            // Fall through
        case SDL_RENDER_DEVICE_RESET:

            if (event.type != SDL_WINDOWEVENT) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Recreating renderer by internal request: %d",
                            event.type);
            }

            SDL_LockMutex(m_DecoderLock);

            // Destroy the old decoder
            delete m_VideoDecoder;

            // Insert a barrier to discard any additional window events
            // that could cause the renderer to be and recreated again.
            // We don't use SDL_FlushEvent() here because it could cause
            // important events to be lost.
            flushWindowEvents();

            // Update the window display mode based on our current monitor
            // NB: Avoid a useless modeset by only doing this if it changed.
            if (currentDisplayIndex != SDL_GetWindowDisplayIndex(m_Window)) {
                currentDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);
                updateOptimalWindowDisplayMode();
            }

            // Now that the old decoder is dead, flush any events it may
            // have queued to reset itself (if this reset was the result
            // of device loss or an internal error).
            SDL_PumpEvents();
            SDL_FlushEvent(SDL_RENDER_DEVICE_RESET);

            // Fixed presentation keeps stock Moonlight's rule: judge V-sync
            // against the streaming window's current display on every decoder
            // (re)creation. The initialize() snapshot came from the test window
            // and goes stale when the window moves to a display with another
            // refresh rate. Only an active VRR session keeps its snapshot.
            if (!m_PresentationSettings.enableVrr) {
                int displayHz = StreamUtils::getDisplayRefreshRate(m_Window);
                bool enableVsync = m_Preferences->enableVsync;
                if (enableVsync && displayHz + 5 < m_StreamConfig.fps) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Disabling V-sync because refresh rate limit exceeded");
                    enableVsync = false;
                }
                m_PresentationSettings.effectiveVsync = enableVsync;
                // A rejected VRR request keeps its paced fixed-V-sync fallback.
                m_PresentationSettings.enableFramePacing = enableVsync &&
                    (m_Preferences->framePacing || m_Preferences->enableVrr);
            }

            // Choose a new decoder (hopefully the same one, but possibly not
            // if a GPU was removed).  Reset paths intentionally reuse the
            // presentation snapshot from Session::initialize() rather than
            // observing a mutable settings object midway through a stream.
#if defined(Q_OS_DARWIN) && defined(HAVE_FFMPEG)
            invalidateMacUltraLowLatencyVrrIfDisplayChanged();
#endif
            if (!chooseDecoder(m_PresentationSettings.decoderSelection,
                               m_PresentationSettings.rendererSelection,
                               m_Window, m_ActiveVideoFormat, m_ActiveVideoWidth,
                               m_ActiveVideoHeight, m_ActiveVideoFrameRate,
                               m_PresentationSettings.effectiveVsync,
                               m_PresentationSettings.enableFramePacing,
                               false,
                               s_ActiveSession->m_VideoDecoder,
                               m_PresentationSettings.enableVrr,
                               m_PresentationSettings.enableVrr,
                               m_PresentationSettings.refreshRate,
                               &m_PresentationSettings.enableVrr,
                               m_PresentationSettings.smoothVrrFrameTiming,
                               m_PresentationSettings.gamescopeMailbox,
                               m_PresentationSettings.vrrLatencyMode,
                               m_PresentationSettings.gamescopeRepaint,
                               m_PresentationSettings.vrrTimingOptions,
                               m_PresentationSettings.enableVrr && m_PresentationSettings.ultraLowLatencyVrr,
                               m_PresentationSettings.videoSuperResolution,
                               m_PresentationSettings.fractionalVsync)) {
                SDL_UnlockMutex(m_DecoderLock);
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "Failed to recreate decoder after reset");
                emit displayLaunchError(tr("Unable to initialize video decoder. Please check your streaming settings and try again."));
                goto DispatchDeferredCleanup;
            }

            // As of SDL 2.0.12, SDL_RecreateWindow() doesn't carry over mouse capture
            // or mouse hiding state to the new window. By capturing after the decoder
            // is set up, this ensures the window re-creation is already done.
            if (needsPostDecoderCreationCapture) {
                m_InputHandler->setCaptureActive(true);
                needsPostDecoderCreationCapture = false;
            }

            if (DebugMode::isEnabled()) {
                logDebugStreamSummary();
            }

            // Request an IDR frame to complete the reset
            LiRequestIdrFrame();

            // Set HDR mode. We may miss the callback if we're in the middle
            // of recreating our decoder at the time the HDR transition happens.
            m_VideoDecoder->setHdrMode(LiGetCurrentHostDisplayHdrMode());

            // After a window resize, we need to reset the pointer lock region
            m_InputHandler->updatePointerRegionLock();

            SDL_UnlockMutex(m_DecoderLock);
            break;

        case SDL_KEYUP:
        case SDL_KEYDOWN:
            presence.runCallbacks();
            m_InputHandler->handleKeyEvent(&event.key);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            presence.runCallbacks();
            m_InputHandler->handleMouseButtonEvent(&event.button);
            break;
        case SDL_MOUSEMOTION:
            m_InputHandler->handleMouseMotionEvent(&event.motion);
            break;
        case SDL_MOUSEWHEEL:
            m_InputHandler->handleMouseWheelEvent(&event.wheel);
            break;
        case SDL_CONTROLLERAXISMOTION:
            m_InputHandler->handleControllerAxisEvent(&event.caxis);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            presence.runCallbacks();
            m_InputHandler->handleControllerButtonEvent(&event.cbutton);
            break;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        case SDL_CONTROLLERSENSORUPDATE:
            m_InputHandler->handleControllerSensorEvent(&event.csensor);
            break;
        case SDL_CONTROLLERTOUCHPADDOWN:
        case SDL_CONTROLLERTOUCHPADUP:
        case SDL_CONTROLLERTOUCHPADMOTION:
            m_InputHandler->handleControllerTouchpadEvent(&event.ctouchpad);
            break;
#endif
#if SDL_VERSION_ATLEAST(2, 24, 0)
        case SDL_JOYBATTERYUPDATED:
            m_InputHandler->handleJoystickBatteryEvent(&event.jbattery);
            break;
#endif
        case SDL_CONTROLLERDEVICEADDED:
        case SDL_CONTROLLERDEVICEREMOVED:
            m_InputHandler->handleControllerDeviceEvent(&event.cdevice);
            break;
        case SDL_JOYDEVICEADDED:
            m_InputHandler->handleJoystickArrivalEvent(&event.jdevice);
            break;
        case SDL_FINGERDOWN:
        case SDL_FINGERMOTION:
        case SDL_FINGERUP:
            m_InputHandler->handleTouchFingerEvent(&event.tfinger);
            break;
        case SDL_DISPLAYEVENT:
            switch (event.display.event) {
            case SDL_DISPLAYEVENT_CONNECTED:
            case SDL_DISPLAYEVENT_DISCONNECTED:
                m_InputHandler->updatePointerRegionLock();
                break;
            }
            break;
        }
    }

DispatchDeferredCleanup:
    // Before the input handler and SDL's joysticks go; releases this thread's hold first
    gamepadPoll.reset();
    DebugMode::stopStreamHeartbeat();
    m_OverlayManager.setStatusMessage(Overlay::StatusSource::HostLaunch, "");
    m_HostLaunchWarning.clear();
    // Switch back to synchronous logging mode
    StreamUtils::exitAsyncLoggingMode();

    // Uncapture the mouse and hide the window immediately,
    // so we can return to the Qt GUI ASAP.
    m_InputHandler->setCaptureActive(false);
    SDL_EnableScreenSaver();
    SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "0");
    if (QGuiApplication::platformName() == "eglfs") {
        QGuiApplication::restoreOverrideCursor();
    }

    // Raise any keys and emulated mouse buttons that are still down
    m_InputHandler->raiseAllKeys();
    m_InputHandler->releaseAllEmulatedMouseButtons();

    // Propagate state changes from the SDL window back to the Qt window
    //
    // NB: We're making a conscious decision not to propagate the maximized
    // or normal state of the window here. The thinking is that users may
    // routinely maximize the streaming window simply to view the stream
    // in a larger window, but they don't necessarily want the UI in such
    // a large window.
    if (!m_IsFullScreen && m_QtWindow != nullptr && m_Window != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
            m_QtWindow->setWindowStates(m_QtWindow->windowStates() | Qt::WindowMinimized);
        }
        else if (m_QtWindow->windowStates() & Qt::WindowMinimized) {
            m_QtWindow->setWindowStates(m_QtWindow->windowStates() & ~Qt::WindowMinimized);
        }
#else
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
            m_QtWindow->setWindowState(Qt::WindowMinimized);
        }
        else if (m_QtWindow->windowState() & Qt::WindowMinimized) {
            m_QtWindow->setWindowState(Qt::WindowNoState);
        }
#endif
    }

    if (iconSurface != nullptr) {
        SDL_FreeSurface(iconSurface);
    }

    dispatchDeferredCleanup();
}

static QString debugVideoFormatName(int format)
{
    QString name;
    if (format & VIDEO_FORMAT_MASK_H264) name = "H.264";
    else if (format & VIDEO_FORMAT_MASK_H265) name = "HEVC";
    else if (format & VIDEO_FORMAT_MASK_AV1) name = "AV1";
    else if (format & VIDEO_FORMAT_MASK_PYROWAVE) name = "PyroWave";
    else if (format & VIDEO_FORMAT_MASK_MPEG2) name = "MPEG-2";
    else name = "unknown";
    name += (format & VIDEO_FORMAT_MASK_10BIT) ? " 10-bit" : " 8-bit";
    name += (format & VIDEO_FORMAT_MASK_YUV444) ? " 4:4:4" : " 4:2:0";
    return name;
}

void Session::logDebugStreamSummary()
{
    QStringList parts;
    parts << QString("requested %1x%2@%3 %4 kbps (codec setting %5, decoder setting %6, renderer setting %7, window mode %8)")
                 .arg(m_LaunchWidth).arg(m_LaunchHeight).arg(m_LaunchFps)
                 .arg(m_Preferences->bitrateForLaunchMode(m_LaunchWidth, m_LaunchHeight, m_LaunchFps)).arg(int(m_Preferences->videoCodecConfig))
                 .arg(int(m_Preferences->videoDecoderSelection)).arg(int(m_Preferences->rendererSelection))
                 .arg(int(m_Preferences->windowMode));
    parts << QString("sent to host %1x%2@%3 %4 kbps")
                 .arg(m_StreamConfig.width).arg(m_StreamConfig.height).arg(m_StreamConfig.fps).arg(negotiatedBitrateKbps());
    parts << QString("host stream %1x%2@%3 format 0x%4 (%5)")
                 .arg(m_ActiveVideoWidth).arg(m_ActiveVideoHeight).arg(m_ActiveVideoFrameRate)
                 .arg(m_ActiveVideoFormat, 0, 16).arg(debugVideoFormatName(m_ActiveVideoFormat));
    parts << QString("decoder %1, color space %2, range %3")
                 .arg(m_VideoDecoder && m_VideoDecoder->isHardwareAccelerated() ? "hardware" : "software")
                 .arg(m_StreamConfig.colorSpace)
                 .arg(m_StreamConfig.colorRange == COLOR_RANGE_FULL ? "full" : "limited");
    parts << QString("HDR requested %1, host HDR mode %2")
                 .arg(m_Preferences->enableHdr ? "yes" : "no")
                 .arg(LiGetCurrentHostDisplayHdrMode() ? "on" : "off");
    parts << QString("VRR requested %1, active %2, V-sync %3, frame pacing %4, refresh %5 Hz")
                 .arg(m_Preferences->enableVrr ? "yes" : "no")
                 .arg(m_PresentationSettings.enableVrr ? "yes" : "no")
                 .arg(m_PresentationSettings.effectiveVsync ? "on" : "off")
                 .arg(m_PresentationSettings.enableFramePacing ? "on" : "off")
                 .arg(m_PresentationSettings.refreshRate);

    if (m_Window != nullptr) {
        int w = 0, h = 0, pw = 0, ph = 0;
        SDL_GetWindowSize(m_Window, &w, &h);
#if SDL_VERSION_ATLEAST(2, 26, 0)
        SDL_GetWindowSizeInPixels(m_Window, &pw, &ph);
#endif
        const int displayIndex = SDL_GetWindowDisplayIndex(m_Window);
        QString window = QString("window %1x%2 (pixels %3x%4) %5 on display %6")
                             .arg(w).arg(h).arg(pw).arg(ph)
                             .arg((SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN) ? "fullscreen" : "windowed")
                             .arg(displayIndex);
        SDL_DisplayMode mode;
        if (displayIndex >= 0 && SDL_GetCurrentDisplayMode(displayIndex, &mode) == 0) {
            const char* displayName = SDL_GetDisplayName(displayIndex);
            window += QString(" \"%1\" mode %2x%3@%4")
                          .arg(displayName ? displayName : "?").arg(mode.w).arg(mode.h).arg(mode.refresh_rate);
        }
        if (displayIndex >= 0 && SDL_GetDesktopDisplayMode(displayIndex, &mode) == 0) {
            window += QString(" (desktop %1x%2@%3)").arg(mode.w).arg(mode.h).arg(mode.refresh_rate);
        }
        float ddpi = 0;
        if (displayIndex >= 0 && SDL_GetDisplayDPI(displayIndex, &ddpi, nullptr, nullptr) == 0) {
            window += QString(" %1 dpi").arg(ddpi, 0, 'f', 0);
        }
        parts << window;
    }
    parts << QString("SDL video driver %1, Qt platform %2")
                 .arg(SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "none")
                 .arg(QGuiApplication::platformName());

    const QString summary = parts.join("; ");
    DebugMode::setLastStreamSummary(summary);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "[debug] stream: %s", qPrintable(summary));
}

QString Session::vrrCalibrationContext() const
{
    QStringList networks;
    for (const auto& iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags() & QNetworkInterface::IsUp) ||
            !(iface.flags() & QNetworkInterface::IsRunning) ||
            (iface.flags() & QNetworkInterface::IsLoopBack)) continue;
        QStringList addresses;
        for (const auto& entry : iface.addressEntries()) addresses << entry.ip().toString();
        addresses.sort();
        networks << iface.hardwareAddress() + ":" + addresses.join(",");
    }
    networks.sort();
    return QString("vrr13-history-1|%1|%2|%3|%4|%5")
        .arg(m_Computer->uuid).arg(m_App.id).arg(m_StreamConfig.bitrate)
        .arg(QSysInfo::kernelVersion()).arg(networks.join(";"));
}
