#include "pacer.h"
#include "../../videothreadpriority.h"
#include "path.h"
#include "vrrpacingworker.h"
#include "../ivrrframepresenter.h"
#include "streaming/streamutils.h"
#include "streaming/session.h"
#include "streaming/vrrratepolicy.h"

#include <utility>

#ifdef Q_OS_WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "dxvsyncsource.h"
#endif

#ifdef HAS_WAYLAND
#include "waylandvsyncsource.h"
#endif

#include <SDL_syswm.h>

#include <utility>

// Limit the number of queued frames to prevent excessive memory consumption
// if the V-Sync source or renderer is blocked for a while. It's important
// that the sum of all queued frames between both pacing and rendering queues
// must not exceed the number buffer pool size to avoid running the decoder
// out of available decoding surfaces.
#define MAX_QUEUED_FRAMES 3
static_assert(PACER_MAX_OUTSTANDING_FRAMES == MAX_QUEUED_FRAMES + 2,
              "PACER_MAX_OUTSTANDING_FRAMES and MAX_QUEUED_FRAMES must agree");

// We may be woken up slightly late so don't go all the way
// up to the next V-sync since we may accidentally step into
// the next V-sync period. It also takes some amount of time
// to do the render itself, so we can't render right before
// V-sync happens.
#define TIMER_SLACK_MS 3

Pacer::Pacer(IFFmpegRenderer* renderer) :
    m_RenderThread(nullptr),
    m_VsyncThread(nullptr),
    m_DeferredFreeFrame(nullptr),
    m_Stopping(false),
    m_VsyncPending(false),
    m_Shutdown(false),
    m_VsyncSource(nullptr),
    m_VsyncRenderer(renderer),
    m_MaxVideoFps(0),
    m_DisplayFps(0),
    m_Telemetry(LiGetCaptureClockEstimate)
{

}

Pacer::~Pacer()
{
    shutdown();
}

void Pacer::shutdown()
{
    if (m_Shutdown) {
        return;
    }
    m_Shutdown = true;
    if (auto capture = m_Telemetry.captureHistory().lock()) capture->close();

    if (m_VrrWorker != nullptr) {
        // Stop any further overlay callbacks
        Session::get()->getOverlayManager().setOverlayRenderer(nullptr);

        // The VRR worker owns the renderer context and releases it from its
        // own thread after cancelling any prepared frame.
        m_VrrWorker.reset();
        return;
    }

    {
        QMutexLocker locker(&m_FrameQueueLock);
        m_Stopping = true;
        m_PacingQueueNotEmpty.wakeAll();
        m_VsyncSignalled.wakeAll();
        m_RenderQueueNotEmpty.wakeAll();
    }

    // Stop the V-sync thread
    if (m_VsyncThread != nullptr) {
        SDL_WaitThread(m_VsyncThread, nullptr);
    }

    // Stop V-sync callbacks
    delete m_VsyncSource;
    m_VsyncSource = nullptr;

    // Stop the render thread
    if (m_RenderThread != nullptr) {
        SDL_WaitThread(m_RenderThread, nullptr);
    }
    else {
        // Stop any further overlay callbacks
        Session::get()->getOverlayManager().setOverlayRenderer(nullptr);

        // Notify the renderer that it is being destroyed soon
        // NB: This must happen on the same thread that calls renderFrame().
        m_VsyncRenderer->cleanupRenderContext();
    }

    // Delete any remaining unconsumed frames
    while (!m_RenderQueue.isEmpty()) {
        AVFrame* frame = m_RenderQueue.dequeue();
        av_frame_free(&frame);
    }
    while (!m_PacingQueue.isEmpty()) {
        AVFrame* frame = m_PacingQueue.dequeue();
        av_frame_free(&frame);
    }
    av_frame_free(&m_DeferredFreeFrame);
}

PacerTelemetrySnapshot Pacer::telemetrySnapshot() const
{
    return m_Telemetry.snapshot();
}

CaptureLatencyStats Pacer::captureLatencyStats() const
{
    return m_Telemetry.captureLatencyStats(LiGetMicroseconds());
}

Overlay::TimingGraphSnapshot Pacer::timingGraphSnapshot() const
{
    return m_Telemetry.timingGraphSnapshot(LiGetMicroseconds());
}

void Pacer::renderOnMainThread()
{
    if (m_VrrWorker != nullptr) {
        return;
    }

    // Ignore this call for renderers that work on a dedicated render thread
    if (m_RenderThread != nullptr) {
        return;
    }

    AVFrame* frame = nullptr;
    int64_t oldestFrameDts = 0;
    {
        QMutexLocker locker(&m_FrameQueueLock);
        if (!m_RenderQueue.isEmpty()) {
            frame = dequeueFrameForRendering(&oldestFrameDts);
        }
    }

    if (frame != nullptr) {
        renderFrame(frame, oldestFrameDts);
    }
}

int Pacer::vsyncThread(void *context)
{
    Pacer* me = reinterpret_cast<Pacer*>(context);

    // The fixed pacing path keeps stock Moonlight's thread priorities; only
    // the opt-in VRR worker uses VideoThreadPriority (MMCSS on Windows).
#if SDL_VERSION_ATLEAST(2, 0, 9)
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);
#else
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
#endif

    bool async = me->m_VsyncSource->isAsync();
    for (;;) {
        bool stopping;
        if (async) {
            // Wait for the VSync source to invoke signalVsync() or 100ms to elapse
            QMutexLocker locker(&me->m_FrameQueueLock);
            while (!me->m_Stopping && !me->m_VsyncPending) {
                if (!me->m_VsyncSignalled.wait(&me->m_FrameQueueLock, 100)) {
                    break;
                }
            }
            me->m_VsyncPending = false;
            stopping = me->m_Stopping;
        }
        else {
            // Let the VSync source wait in the context of our thread
            if (!me->m_VsyncSource->waitForVsync()) {
                // Fall back to a fixed delay if the VSync source fails
                //
                // NB: We don't actually expect signalVsync() to be called, since
                // this is a synchronous VSync source, but we wait on m_VsyncSignalled
                // anyway so that the destructor can immediately wake us on shutdown.
                QMutexLocker locker(&me->m_FrameQueueLock);
                if (!me->m_Stopping) {
                    me->m_VsyncSignalled.wait(&me->m_FrameQueueLock, 1000 / me->m_DisplayFps);
                }
                stopping = me->m_Stopping;
            }
            else {
                QMutexLocker locker(&me->m_FrameQueueLock);
                stopping = me->m_Stopping;
            }
        }

        if (stopping) {
            break;
        }

        me->handleVsync(1000 / me->m_DisplayFps);
    }

    return 0;
}

int Pacer::renderThread(void* context)
{
    Pacer* me = reinterpret_cast<Pacer*>(context);

    if (SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH) < 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Unable to set render thread to high priority: %s",
                    SDL_GetError());
    }

    for (;;) {
        {
            QMutexLocker locker(&me->m_FrameQueueLock);
            if (me->m_Stopping) {
                break;
            }
        }

        // Wait for the renderer to be ready for the next frame
        if (!me->m_VsyncRenderer->waitToRender()) {
            continue;
        }

        AVFrame* frame;
        int64_t oldestFrameDts = 0;
        {
            // Acquire the frame queue lock to protect the queue and
            // the not empty condition
            QMutexLocker locker(&me->m_FrameQueueLock);

            // Wait for a frame to be ready to render
            while (!me->m_Stopping && me->m_RenderQueue.isEmpty()) {
                me->m_RenderQueueNotEmpty.wait(&me->m_FrameQueueLock);
            }

            if (me->m_Stopping) {
                // Exit this thread
                break;
            }

            frame = me->dequeueFrameForRendering(&oldestFrameDts);
            if (me->m_Stopping) {
                // Exit this thread
                av_frame_free(&frame);
                break;
            }
            if (frame == nullptr) {
                continue;
            }
        }

        me->renderFrame(frame, oldestFrameDts);
    }

    // Stop any further overlay callbacks
    Session::get()->getOverlayManager().setOverlayRenderer(nullptr);

    // Notify the renderer that it is being destroyed soon
    // NB: This must happen on the same thread that calls renderFrame().
    me->m_VsyncRenderer->cleanupRenderContext();

    return 0;
}

void Pacer::enqueueFrameForRenderingAndUnlock(AVFrame *frame)
{
    dropFrameForEnqueue(m_RenderQueue);
    m_RenderQueue.enqueue(frame);

    m_FrameQueueLock.unlock();

    if (m_RenderThread != nullptr) {
        m_RenderQueueNotEmpty.wakeOne();
    }
    else {
        SDL_Event event;

        // For main thread rendering, we'll push an event to trigger a callback
        event.type = SDL_USEREVENT;
        event.user.code = SDL_CODE_FRAME_READY;
        SDL_PushEvent(&event);
    }
}

// Called in an arbitrary thread by the IVsyncSource on V-sync
// or an event synchronized with V-sync
void Pacer::handleVsync(int timeUntilNextVsyncMillis)
{
    // Make sure initialize() has been called
    SDL_assert(m_MaxVideoFps != 0);

    m_FrameQueueLock.lock();

    // Fractional V-Sync: on a display at a whole multiple of the stream rate,
    // a frame only goes out once the previous one has had all its refreshes.
    // Frames that arrive early wait in the pacing queue for their turn.
    if (m_FractionalHold.tickAndShouldWait()) {
        m_FrameQueueLock.unlock();
        return;
    }

    // If the queue length history entries are large, be strict
    // about dropping excess frames.
    int frameDropTarget = 1;

    // If we may get more frames per second than we can display, use
    // frame history to drop frames only if consistently above the
    // one queued frame mark.
    if (m_MaxVideoFps >= m_DisplayFps) {
        for (int queueHistoryEntry : std::as_const(m_PacingQueueHistory)) {
            if (queueHistoryEntry <= 1) {
                // Be lenient as long as the queue length
                // resolves before the end of frame history
                frameDropTarget = 3;
                break;
            }
        }

        // Keep a rolling 500 ms window of pacing queue history
        if (m_PacingQueueHistory.count() == m_DisplayFps / 2) {
            m_PacingQueueHistory.dequeue();
        }

        m_PacingQueueHistory.enqueue(m_PacingQueue.count());
    }

    // Catch up if we're several frames ahead
    while (m_PacingQueue.count() > frameDropTarget) {
        AVFrame* frame = m_PacingQueue.dequeue();
        m_LegacyCaptureStarts.remove(frame);

        // Drop the lock while we call av_frame_free()
        m_FrameQueueLock.unlock();
        m_Telemetry.recordLegacyDrop();
        av_frame_free(&frame);
        m_FrameQueueLock.lock();
    }

    if (m_PacingQueue.isEmpty()) {
        // Wait for a frame to arrive or our V-sync timeout to expire
        unsigned long waitTimeMs = timeUntilNextVsyncMillis > 0
            ? SDL_max(timeUntilNextVsyncMillis - TIMER_SLACK_MS, 1)
            : 0;
        if (!m_PacingQueueNotEmpty.wait(&m_FrameQueueLock, waitTimeMs)) {
            // Wait timed out - unlock and bail
            m_FrameQueueLock.unlock();
            return;
        }

        if (m_Stopping || m_PacingQueue.isEmpty()) {
            m_FrameQueueLock.unlock();
            return;
        }
    }

    // Place the first frame on the render queue
    m_FractionalHold.released();
    enqueueFrameForRenderingAndUnlock(m_PacingQueue.dequeue());
}

bool Pacer::initialize(SDL_Window* window, int maxVideoFps,
                       bool enablePacing, bool enableVsync,
                       bool enableVrr, int vrrDisplayRefreshHz,
                       bool smoothVrrFrameTiming, const QString& calibrationKey,
                       int vrrLatencyMode, VrrTimingOptions vrrTimingOptions, bool ultraLowLatencyVrr,
                       bool fractionalVsync)
{
    m_MaxVideoFps = maxVideoFps;
    m_CaptureLatencyRequested = enableVrr;
    m_RendererAttributes = m_VsyncRenderer->getRendererAttributes();

    // VRR is deliberately a third pacing mode. It is selected once, before
    // any legacy V-sync source or render thread can be created, and every
    // rejection continues through the original fixed path below.
    if (enableVrr) {
        VrrSessionConfig config;
        config.latencyMode = vrrLatencyMode >= 0 && vrrLatencyMode <= 2 ? vrrLatencyMode : 1;
        config.timingOptions = vrrTimingOptions.resolved(config.latencyMode);
        config.streamRateHz = maxVideoFps;
        config.displayRefreshHz = vrrDisplayRefreshHz;
        config.smoothFrameTiming = smoothVrrFrameTiming;
        config = vrrProductionSessionConfig(config);
        VrrFallbackReason fallbackReason = VrrFallbackReason::NoFallback;
        if (!calibrationKey.isEmpty()) {
            const QString display = QString::fromUtf8(SDL_GetDisplayName(SDL_GetWindowDisplayIndex(window)));
            // The worker hashes this device context with its resolved policy and
            // presenter capabilities after the presenter has been selected.
            config.calibrationKey = (calibrationKey + QStringLiteral("|display=%1|stream=%2|refresh=%3")
                .arg(display).arg(maxVideoFps).arg(vrrDisplayRefreshHz)).toStdString();
            config.calibrationPath = Path::getCacheFileInfo("vrr13-calibration.json").absoluteFilePath().toStdString();
        }
        // The retired extra-queue flag remains only for historical replay;
        // the timing profile controls delay and stale-frame replacement.

        if (!enableVsync) {
            fallbackReason = VrrFallbackReason::IneffectiveVsync;
        }
        else if (config.displayRefreshHz <= 0) {
            fallbackReason = VrrFallbackReason::InvalidRefresh;
        }
        else if (!VrrRatePolicy::hasAdaptiveHeadroom(config.streamRateHz,
                                                     config.displayRefreshHz)) {
            fallbackReason = VrrFallbackReason::InsufficientHeadroom;
            IVrrFramePresenter* presenter =
                m_VsyncRenderer->getVrrFramePresenter();
            if (presenter != nullptr &&
                    presenter->checkSupport() == VrrFallbackReason::NoFallback &&
                    !presenter->restoreFixedPresentation(fallbackReason)) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "VRR pacing lacks adaptive-refresh headroom and the presenter cannot restore fixed presentation");
                return false;
            }
        }
        else {
            IVrrFramePresenter* presenter =
                m_VsyncRenderer->getVrrFramePresenter();
            if (presenter == nullptr) {
                fallbackReason = VrrFallbackReason::UnsupportedRenderer;
            }
            else {
                fallbackReason = presenter->checkSupport();
                if (fallbackReason == VrrFallbackReason::NoFallback &&
                        ultraLowLatencyVrr && !presenter->supportsUltraLowLatencyVrr()) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Ultra Low Latency VRR: playback presenter unavailable; retaining the negotiated stream rate");
#ifdef Q_OS_DARWIN
                    fallbackReason = VrrFallbackReason::AdaptivePresentationUnavailable;
                    if (!presenter->restoreFixedPresentation(fallbackReason)) {
                        return false;
                    }
#endif
                }
                if (fallbackReason == VrrFallbackReason::NoFallback) {
                    m_VrrWorker = std::make_unique<VrrPacingWorker>(
                        presenter, config, &m_Telemetry);
                    if (m_VrrWorker->start()) {
                        m_DisplayFps = config.displayRefreshHz;

                        // Allow the renderer to perform final preparations for rendering.
                        // The worker presents nothing until the decoder submits frames.
                        m_VsyncRenderer->prepareToRender();

                        // Tell overlay manager to use this frontend renderer
                        Session::get()->getOverlayManager().setOverlayRenderer(m_VsyncRenderer);

                        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                    "VRR pacing: target %d Hz with %d FPS stream (adaptive timestamp playout, frame timing %s, buffer %.2f frames, target %.2f%%, history %d s, tolerance %.2f ms)",
                                    m_DisplayFps, m_MaxVideoFps,
                                    config.smoothFrameTiming ? "smoothed" : "follows host timestamps",
                                    config.timingOptions.bufferPerMille / 1000.0,
                                    config.timingOptions.targetHundredths / 100.0,
                                    config.timingOptions.historySeconds,
                                    config.timingOptions.toleranceUs / 1000.0);
                        return true;
                    }

                    fallbackReason = VrrFallbackReason::InitializationFailed;
                    if (!presenter->restoreFixedPresentation(fallbackReason)) {
                        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                                     "VRR pacing worker failed to start and the presenter cannot restore fixed presentation");
                        m_VrrWorker.reset();
                        return false;
                    }

                    m_VrrWorker.reset();
                }
            }
        }

        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "VRR pacing unavailable: %s; falling back to fixed V-sync pacing",
                    vrrFallbackReasonName(fallbackReason));

        // VRR requires V-sync at the session boundary, so its rejection still
        // has a valid fixed-pacing fallback even if the user did not select
        // the older frame-pacing checkbox.
        enablePacing = enablePacing || enableVsync;
    }

    // The VRR success path uses its strict session refresh snapshot and
    // returned above. Keep the legacy fallback query out of that path so it
    // cannot invent a 60 Hz value or produce an unrelated warning.
    m_DisplayFps = StreamUtils::getDisplayRefreshRate(window);

    SDL_assert(!(m_RendererAttributes & RENDERER_ATTRIBUTE_SELF_PACING) || m_VsyncRenderer->isRenderThreadSupported());

    if (m_RendererAttributes & RENDERER_ATTRIBUTE_SELF_PACING) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Frame pacing: self-paced by renderer (target %d Hz with %d FPS stream)",
                    m_DisplayFps, m_MaxVideoFps);
    }
    else if (enablePacing) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Frame pacing: target %d Hz with %d FPS stream",
                    m_DisplayFps, m_MaxVideoFps);

        SDL_SysWMinfo info;
        SDL_VERSION(&info.version);
        if (!SDL_GetWindowWMInfo(window, &info)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "SDL_GetWindowWMInfo() failed: %s",
                         SDL_GetError());
            return false;
        }

        switch (info.subsystem) {
    #ifdef Q_OS_WIN32
        case SDL_SYSWM_WINDOWS:
            m_VsyncSource = new DxVsyncSource(this);
            break;
    #endif

    #if defined(SDL_VIDEO_DRIVER_WAYLAND) && defined(HAS_WAYLAND)
        case SDL_SYSWM_WAYLAND:
            m_VsyncSource = new WaylandVsyncSource(this);
            break;
    #endif

        default:
            // Platforms without a VsyncSource will just render frames
            // immediately like they used to.
            break;
        }

        if (m_VsyncSource != nullptr && !m_VsyncSource->initialize(window, m_DisplayFps)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Vsync source failed to initialize. Frame pacing will not be available!");
            delete m_VsyncSource;
            m_VsyncSource = nullptr;
        }

        // Fractional V-Sync only applies to this fixed-refresh path, and only
        // when a V-sync source drives handleVsync(); the VRR worker returned
        // above and never consults it.
        if (fractionalVsync) {
            const int refreshes = FractionalVsync::refreshesPerFrame(m_DisplayFps, m_MaxVideoFps,
                                                                     false, true);
            if (m_VsyncSource == nullptr) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Fractional V-Sync: inactive (no V-sync source on this platform)");
            }
            else if (refreshes > 1) {
                m_FractionalHold = FractionalVsync::Hold(refreshes);
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Fractional V-Sync: holding each frame for %d refreshes",
                            m_FractionalHold.refreshes());
            }
            else {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Fractional V-Sync: inactive (%d Hz is not 2-4x the %d FPS stream)",
                            m_DisplayFps, m_MaxVideoFps);
            }
        }
    }
    else {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Frame pacing disabled: target %d Hz with %d FPS stream",
                    m_DisplayFps, m_MaxVideoFps);
    }

    if (m_VsyncSource != nullptr) {
        m_VsyncThread = SDL_CreateThread(Pacer::vsyncThread, "PacerVsync", this);
    }

    // Allow the renderer to perform final preparations for rendering
    m_VsyncRenderer->prepareToRender();

    // Tell overlay manager to use this frontend renderer
    Session::get()->getOverlayManager().setOverlayRenderer(m_VsyncRenderer);

    if (m_VsyncRenderer->isRenderThreadSupported()) {
        m_RenderThread = SDL_CreateThread(Pacer::renderThread, "PacerRender", this);
    }

    return true;
}

void Pacer::signalVsync()
{
    QMutexLocker locker(&m_FrameQueueLock);
    m_VsyncPending = true;
    m_VsyncSignalled.wakeOne();
}

void Pacer::notifyWindowChanged(PWINDOW_STATE_CHANGE_INFO info)
{
    if (m_VrrWorker != nullptr) {
        m_VrrWorker->notifyWindowChanged(info);
        return;
    }

    if (info && (info->stateChangeFlags & (WINDOW_STATE_CHANGE_DISPLAY |
            WINDOW_STATE_CHANGE_SIZE | WINDOW_STATE_CHANGE_SUSPENDED |
            WINDOW_STATE_CHANGE_RESTORED))) {
        QMutexLocker lock(&m_FrameQueueLock);
        m_LegacyCaptureStarts.clear();
        m_Telemetry.resetCaptureLatency();
        m_FractionalHold.reset();
    }

    // Legacy pacing has no additional window-state work. The VRR worker
    // overrides this path to discard stale work on suspension/minimize.
}

AVFrame* Pacer::dequeueFrameForRendering(int64_t* oldestFrameDts)
{
    // Caller must hold m_FrameQueueLock and ensure m_RenderQueue is non-empty.
    // Note: This function temporarily releases and re-acquires m_FrameQueueLock
    // while freeing dropped frames.
    SDL_assert(!m_RenderQueue.isEmpty());

    // Capture the oldest queued frame's enqueue timestamp before dropping
    // excess frames so renderers can still see true queue backlog.
    if (oldestFrameDts != nullptr) {
        *oldestFrameDts = m_RenderQueue.head()->pkt_dts;
    }

    int frameDropTarget;

    if (m_RendererAttributes & RENDERER_ATTRIBUTE_NO_BUFFERING) {
        // Renderers that don't buffer any frames and block inside renderFrame()
        // always have the next frame arrive in m_RenderQueue while presenting.
        // Drop any older excess frames immediately so we always render the latest
        // frame without starving.
        frameDropTarget = 1;
    }
    else {
        frameDropTarget = 1;
        for (int queueHistoryEntry : std::as_const(m_RenderQueueHistory)) {
            if (queueHistoryEntry <= 1) {
                // Be lenient as long as the queue length
                // resolves before the end of frame history
                frameDropTarget = 3;
                break;
            }
        }

        // Keep a rolling 500 ms window of render queue history
        if (m_RenderQueueHistory.count() >= SDL_max(m_MaxVideoFps / 2, 1)) {
            m_RenderQueueHistory.dequeue();
        }

        m_RenderQueueHistory.enqueue(m_RenderQueue.count());
    }

    // Catch up by dropping older frames before dequeuing the frame we'll render
    while (!m_Stopping && m_RenderQueue.count() > frameDropTarget) {
        AVFrame* frame = m_RenderQueue.dequeue();
        m_LegacyCaptureStarts.remove(frame);

        // Drop the lock while we call av_frame_free()
        m_FrameQueueLock.unlock();
        m_Telemetry.recordLegacyDrop();
        av_frame_free(&frame);
        m_FrameQueueLock.lock();
    }

    if (m_Stopping) {
        return nullptr;
    }

    SDL_assert(!m_RenderQueue.isEmpty());
    if (m_RenderQueue.isEmpty()) {
        return nullptr;
    }

    return m_RenderQueue.dequeue();
}

void Pacer::renderFrame(AVFrame* frame, int64_t oldestFrameDts)
{
    const uint64_t decoderOutputUs =
        static_cast<uint64_t>(frame->pkt_dts);
    CapturePresentObserver observer;
    if (LiIsCaptureTimingEnabled()) {
        QMutexLocker lock(&m_FrameQueueLock);
        const auto captureStartHostUs = m_LegacyCaptureStarts.take(frame);
        auto history = m_Telemetry.captureHistory();
        const auto epoch = history.lock()->epoch();
        observer = [history, epoch, captureStartHostUs](const VrrPresentFeedback& feedback) {
            if (auto active = history.lock()) {
                Overlay::TimingGraphInput event;
                event.backend = feedback.nativeBackendValid ? uint32_t(feedback.nativeBackend) : 0;
                event.submitted = feedback.presented && !feedback.cancelled &&
                    feedback.submissionTimeValid;
                event.idValid = feedback.submissionIdValid;
                event.submissionId = feedback.submissionId;
                event.submissionUs = feedback.submissionTimeUs;
                event.displayValid = feedback.latchSampleValid && !feedback.captureDisplayIsNested &&
                    (feedback.latchTimeKind == Vrr13::PresentationTimeKind::DisplayEstimate ||
                     (feedback.latchTimeKind == Vrr13::PresentationTimeKind::DisplayEvent &&
                      feedback.latchTimeUs <= LiGetMicroseconds()));
                event.displayId = feedback.latchSubmissionId;
                event.displayUs = feedback.latchTimeUs;
                active->record(event, captureStartHostUs, feedback.presentationUncertaintyUs,
                               feedback.latchTimeKind, epoch, feedback.captureTimingDiscontinuity);
            }
        };
    }
    const uint64_t beforeRender = LiGetMicroseconds();
    // Render it
    m_VsyncRenderer->acquireRenderLock();
    m_VsyncRenderer->notifyRenderQueueBacklog(
        (oldestFrameDts > 0 && oldestFrameDts < frame->pkt_dts) ? (uint64_t)oldestFrameDts : 0);
    if (observer) m_VsyncRenderer->renderFrameWithCaptureTiming(frame, observer);
    else m_VsyncRenderer->renderFrame(frame);
    m_VsyncRenderer->notifyRenderQueueBacklog(0);
    m_VsyncRenderer->releaseRenderLock();
    const uint64_t afterRender = LiGetMicroseconds();

    m_Telemetry.recordLegacyFrame(
        afterRender >= decoderOutputUs ?
            afterRender - decoderOutputUs : 0,
        afterRender >= beforeRender ? afterRender - beforeRender : 0);

    // Wait until after next frame to free this one to ensure the GPU
    // doesn't stall or read garbage if the backing buffer gets returned
    // to the pool and the decoder tries to write a new frame into it
    std::swap(frame, m_DeferredFreeFrame);
    av_frame_free(&frame);
}

void Pacer::dropFrameForEnqueue(QQueue<AVFrame*>& queue)
{
    SDL_assert(queue.size() <= MAX_QUEUED_FRAMES);
    if (queue.size() == MAX_QUEUED_FRAMES) {
        AVFrame* frame = queue.dequeue();
        m_LegacyCaptureStarts.remove(frame);

        // Drop the lock while we call av_frame_free()
        m_FrameQueueLock.unlock();
        m_Telemetry.recordLegacyDrop();
        av_frame_free(&frame);
        m_FrameQueueLock.lock();
    }
}

void Pacer::submitFrame(AVFrame* frame, uint64_t captureStartHostUs)
{
    // Make sure initialize() has been called
    SDL_assert(m_MaxVideoFps != 0);

    // Queue the frame and possibly wake up the render thread
    m_FrameQueueLock.lock();
    if (captureStartHostUs) {
        m_LegacyCaptureStarts.insert(frame, captureStartHostUs);
    }
    if (m_VsyncSource != nullptr) {
        dropFrameForEnqueue(m_PacingQueue);
        m_PacingQueue.enqueue(frame);
        m_FrameQueueLock.unlock();
        m_PacingQueueNotEmpty.wakeOne();
    }
    else {
        enqueueFrameForRenderingAndUnlock(frame);
    }
}

void Pacer::submitFrame(PacedFrame&& frame)
{
    if (m_VrrWorker != nullptr) {
        m_VrrWorker->submit(std::move(frame));
        return;
    }

    const auto captureStartHostUs = frame.captureStartHostUs();
    submitFrame(frame.release(), captureStartHostUs);
}

bool Pacer::isVrrActive() const
{
    return m_VrrWorker != nullptr;
}
