#include "hostruntimecontrol.h"

#include "backend/nvcomputer.h"
#include "backend/nvhttp.h"
#include "video/overlaymanager.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QThread>
#include <QCoreApplication>

#include <chrono>
#include <condition_variable>
#include <mutex>

#include "SDL_compat.h"

using Clock = std::chrono::steady_clock;

#define HOST_RUNTIME_REQUEST_TIMEOUT_MS 5000
#define BITRATE_TOAST_DURATION std::chrono::seconds(3)
#define MIN_RUNTIME_BITRATE_KBPS 500
// Vibeshine master (and older) clamp GET /bitrate at 500 Mbps. Canary (019f6add4)
// lifts that clamp; we only step above it once the host has shown it applies more.
#define LEGACY_MAX_RUNTIME_BITRATE_KBPS 500000
// Above the legacy cap: the stock-codec maximum of the bitrate setting (a host's int bps
// conversion overflows above ~2147 Mbps), or the host's own lower max
#define EXTENDED_MAX_RUNTIME_BITRATE_KBPS 2000000

// Hardware metrics: low poll rate, never faster than the host's interval_ms
#define METRICS_MIN_POLL_INTERVAL std::chrono::milliseconds(2000)
#define METRICS_MAX_BACKOFF std::chrono::milliseconds(30000)
#define METRICS_OVERLAY_CHECK_INTERVAL std::chrono::milliseconds(1000)
// The host answers 409 until our video transport is RUNNING
#define METRICS_STARTUP_GRACE std::chrono::seconds(15)

struct HostRuntimeControl::State
{
    std::mutex lock;
    std::condition_variable cv;
    bool stopping = false;

    // Connection snapshot (the worker never touches the NvComputer)
    NvAddress address;
    uint16_t httpsPort = 0;
    QSslCertificate serverCert;
    bool useTrueUid = true;
    bool caTrusted = false;

    // Only valid while !stopping, and only used with 'lock' held
    Overlay::OverlayManager* overlay = nullptr;

    // Runtime bitrate
    enum class Support { Unknown, Supported, Unsupported };
    Support runtimeBitrate = Support::Unknown;
    int currentBitrateKbps = 0;
    int requestedBitrateKbps = 0;
    bool bitratePending = false;
    bool probePending = false;
    // Highest bitrate we let the user step to. Starts at the legacy 500 Mbps cap and is
    // only raised when the host advertises a higher maximum in /api/abr/capabilities
    // ("max_bitrate_kbps") or applies a request above 500 Mbps unclamped.
    int maxBitrateKbps = LEGACY_MAX_RUNTIME_BITRATE_KBPS;
    enum class Uncap { Unknown, Yes, No };
    Uncap uncap = Uncap::Unknown;

    // Hardware metrics
    bool metricsEnabled = false;
    Clock::time_point metricsStart;
    Clock::time_point metricsNextPoll;
    std::chrono::milliseconds metricsBackoff = METRICS_MIN_POLL_INTERVAL;
    QByteArray metricsText;

    // Static host info line (frame limiter configuration)
    QByteArray hostInfoText;

    // Status toast
    bool toastVisible = false;
    Clock::time_point toastExpiry;

    // Must be called with 'lock' held
    void showToast(const QString& text)
    {
        if (stopping || overlay == nullptr) {
            return;
        }
        overlay->setStatusMessage(Overlay::StatusSource::HostControl, text.toUtf8().toStdString());
        toastVisible = true;
        toastExpiry = Clock::now() + BITRATE_TOAST_DURATION;
    }

    // Must be called with 'lock' held. Lets the in-stream menu redraw.
    void notifyUpdated()
    {
        if (stopping) {
            return;
        }
        SDL_Event event = {};
        event.type = SDL_USEREVENT;
        event.user.code = SDL_CODE_HOST_RUNTIME_UPDATED;
        SDL_PushEvent(&event);
    }

    // Must be called with 'lock' held
    void expireToast()
    {
        if (toastVisible && Clock::now() >= toastExpiry) {
            toastVisible = false;
            if (!stopping && overlay != nullptr) {
                overlay->setStatusMessage(Overlay::StatusSource::HostControl, "");
            }
        }
    }
};

// Returns 0 if unsupported, otherwise the advertised maximum in kbps (or -1 if none advertised)
static int probeRuntimeBitrate(NvHTTP& http)
{
    int status;
    QByteArray body = http.getJsonApi("api/abr/capabilities", HOST_RUNTIME_REQUEST_TIMEOUT_MS, status);
    if (status != 200) {
        // Stock Sunshine/GFE: 404 (or anything else) means unsupported
        return 0;
    }

    QJsonObject caps = QJsonDocument::fromJson(body).object();
    if (!caps.value("features").toArray().contains(QJsonValue("runtime_bitrate"))) {
        return 0;
    }

    // Not sent by Vibeshine master or canary (as of 55001b69a); honoured if a host adds it
    double maxKbps = caps.value("max_bitrate_kbps").toDouble(0);
    if (maxKbps > LEGACY_MAX_RUNTIME_BITRATE_KBPS) {
        return (int)qMin(maxKbps, (double)EXTENDED_MAX_RUNTIME_BITRATE_KBPS);
    }
    return -1;
}

static QString formatMbps(int kbps)
{
    return QString::number(kbps / 1000.0, 'f', kbps % 1000 ? 1 : 0);
}

static void handleBitrateRequest(HostRuntimeControl::State& state, std::unique_lock<std::mutex>& lock, NvHTTP& http)
{
    int requested = state.requestedBitrateKbps;
    state.bitratePending = false;
    auto support = state.runtimeBitrate;

    lock.unlock();

    QString error;
    int applied = 0;
    int advertisedMax = 0;
    try {
        if (support == HostRuntimeControl::State::Support::Unknown) {
            advertisedMax = probeRuntimeBitrate(http);
            support = advertisedMax != 0 ?
                          HostRuntimeControl::State::Support::Supported :
                          HostRuntimeControl::State::Support::Unsupported;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Host runtime bitrate support: %s (advertised max %d kbps)",
                        support == HostRuntimeControl::State::Support::Supported ? "yes" : "no",
                        qMax(advertisedMax, 0));
        }
        if (support == HostRuntimeControl::State::Support::Supported) {
            applied = http.setRuntimeBitrate(requested, HOST_RUNTIME_REQUEST_TIMEOUT_MS);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Runtime bitrate change: requested %d kbps, host applied %d kbps",
                        requested, applied);
        }
    } catch (const std::exception& e) {
        error = QString::fromUtf8(e.what());
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Runtime bitrate change to %d kbps failed: %s",
                    requested, e.what());
    }

    lock.lock();

    state.runtimeBitrate = support;
    if (advertisedMax > 0) {
        state.maxBitrateKbps = advertisedMax;
        state.uncap = HostRuntimeControl::State::Uncap::Yes;
    }
    if (applied > 0 && requested > LEGACY_MAX_RUNTIME_BITRATE_KBPS &&
            state.uncap == HostRuntimeControl::State::Uncap::Unknown) {
        // First request above 500 Mbps: a host that applies more than 500 Mbps has lifted
        // the legacy clamp (Vibeshine canary). Anything else (master clamps to 500 Mbps, or
        // the host's own max_bitrate is lower) keeps the legacy cap for this session.
        if (applied > LEGACY_MAX_RUNTIME_BITRATE_KBPS) {
            state.uncap = HostRuntimeControl::State::Uncap::Yes;
            state.maxBitrateKbps = EXTENDED_MAX_RUNTIME_BITRATE_KBPS;
        }
        else {
            state.uncap = HostRuntimeControl::State::Uncap::No;
        }
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Host runtime bitrate above %d kbps: %s",
                    LEGACY_MAX_RUNTIME_BITRATE_KBPS,
                    state.uncap == HostRuntimeControl::State::Uncap::Yes ? "allowed" : "clamped");
    }
    if (support == HostRuntimeControl::State::Support::Unsupported) {
        state.bitratePending = false;
        state.showToast(QObject::tr("This host does not support changing the bitrate while streaming"));
    }
    else if (applied > 0) {
        state.currentBitrateKbps = applied;
        // Only report if the user hasn't already asked for something else
        if (!state.bitratePending) {
            state.requestedBitrateKbps = applied;
            state.showToast(applied == requested ?
                                QObject::tr("Bitrate: %1 Mbps").arg(formatMbps(applied)) :
                                QObject::tr("Bitrate: %1 Mbps (host limit)").arg(formatMbps(applied)));
        }
    }
    else {
        // Revert our notion of the target to what the host is actually using
        if (!state.bitratePending) {
            state.requestedBitrateKbps = state.currentBitrateKbps;
        }
        state.showToast(QObject::tr("Bitrate change failed: %1").arg(error));
    }
    state.notifyUpdated();
}

static void handleProbe(HostRuntimeControl::State& state, std::unique_lock<std::mutex>& lock, NvHTTP& http)
{
    state.probePending = false;
    if (state.runtimeBitrate != HostRuntimeControl::State::Support::Unknown) {
        return;
    }

    lock.unlock();

    int advertisedMax = 0;
    try {
        advertisedMax = probeRuntimeBitrate(http);
    } catch (const std::exception& e) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Host runtime bitrate probe failed: %s",
                    e.what());
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Host runtime bitrate support: %s (advertised max %d kbps)",
                advertisedMax != 0 ? "yes" : "no",
                qMax(advertisedMax, 0));

    lock.lock();

    // A bitrate request may have probed meanwhile
    if (state.runtimeBitrate == HostRuntimeControl::State::Support::Unknown) {
        state.runtimeBitrate = advertisedMax != 0 ?
                                   HostRuntimeControl::State::Support::Supported :
                                   HostRuntimeControl::State::Support::Unsupported;
        if (advertisedMax > 0) {
            state.maxBitrateKbps = advertisedMax;
            state.uncap = HostRuntimeControl::State::Uncap::Yes;
        }
    }
    state.notifyUpdated();
}

static QString formatHardwareMetrics(const QJsonObject& root)
{
    QStringList lines;

    QJsonObject cpu = root.value("cpu").toObject();
    if (cpu.contains("cpu_usage_percent")) {
        lines.append(QString("Host CPU usage: %1%").arg(cpu.value("cpu_usage_percent").toDouble(), 0, 'f', 0));
    }

    const QJsonArray gpus = root.value("gpus").toArray();
    for (const QJsonValue& gpuValue : gpus) {
        QJsonObject gpu = gpuValue.toObject();
        QJsonObject m = gpu.value("metrics").toObject();
        QStringList parts;

        if (m.contains("gpu_usage_percent")) {
            parts.append(QString("%1% load").arg(m.value("gpu_usage_percent").toDouble(), 0, 'f', 0));
        }
        if (m.contains("gpu_encoder_percent")) {
            parts.append(QString("%1% encoder").arg(m.value("gpu_encoder_percent").toDouble(), 0, 'f', 0));
        }
        if (m.contains("gpu_temperature_c")) {
            parts.append(QString("%1 C").arg(m.value("gpu_temperature_c").toDouble(), 0, 'f', 0));
        }
        if (m.contains("gpu_vram_used_mb")) {
            QString vram = QString("VRAM %1 MB").arg(m.value("gpu_vram_used_mb").toDouble(), 0, 'f', 0);
            if (m.contains("gpu_vram_usage_percent")) {
                vram += QString(" (%1%)").arg(m.value("gpu_vram_usage_percent").toDouble(), 0, 'f', 0);
            }
            parts.append(vram);
        }
        else if (m.contains("gpu_vram_usage_percent")) {
            parts.append(QString("VRAM %1%").arg(m.value("gpu_vram_usage_percent").toDouble(), 0, 'f', 0));
        }

        if (!parts.isEmpty()) {
            QString name = gpu.value("name").toString().left(40);
            lines.append(QString("Host GPU%1: %2")
                             .arg(name.isEmpty() ? QString() : " (" + name + ")",
                                  parts.join(", ")));
        }
    }

    return lines.join('\n');
}

static void handleMetricsPoll(HostRuntimeControl::State& state, std::unique_lock<std::mutex>& lock, NvHTTP& http)
{
    // Only poll while somebody is looking at the stats overlay
    if (state.overlay == nullptr || !state.overlay->isOverlayEnabled(Overlay::OverlayDebug)) {
        state.metricsNextPoll = Clock::now() + METRICS_OVERLAY_CHECK_INTERVAL;
        return;
    }

    lock.unlock();

    int status = 0;
    QByteArray body;
    try {
        body = http.getJsonApi("api/hardware-metrics", HOST_RUNTIME_REQUEST_TIMEOUT_MS, status);
    } catch (const std::exception& e) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Host hardware metrics request failed: %s",
                    e.what());
    }

    QString text;
    std::chrono::milliseconds interval = METRICS_MIN_POLL_INTERVAL;
    if (status == 200) {
        QJsonObject root = QJsonDocument::fromJson(body).object();
        if (root.value("version").toInt() == 1) {
            text = formatHardwareMetrics(root);
            interval = qMax(interval, std::chrono::milliseconds(root.value("interval_ms").toInt()));
        }
    }

    lock.lock();

    if (status == 200) {
        state.metricsText = text.toUtf8();
        state.metricsBackoff = METRICS_MIN_POLL_INTERVAL;
        state.metricsNextPoll = Clock::now() + interval;
    }
    else if (status == 403 ||
             (status == 409 && Clock::now() - state.metricsStart > METRICS_STARTUP_GRACE)) {
        // Disabled, not authorized, or no running video for us: stop for this session
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Host hardware metrics unavailable (HTTP %d); polling stopped",
                    status);
        state.metricsText.clear();
        state.metricsEnabled = false;
    }
    else {
        // 409 during stream startup, 503 busy, or a transport error: back off
        state.metricsText.clear();
        state.metricsNextPoll = Clock::now() + state.metricsBackoff;
        state.metricsBackoff = qMin(state.metricsBackoff * 2, METRICS_MAX_BACKOFF);
    }
}

static void runWorker(std::shared_ptr<HostRuntimeControl::State> state)
{
    NvHTTP http(state->address, state->httpsPort, state->serverCert, state->useTrueUid, nullptr, state->caTrusted);

    std::unique_lock<std::mutex> lock(state->lock);
    for (;;) {
        auto wakeCondition = [&state] { return state->stopping || state->bitratePending || state->probePending; };
        if (state->toastVisible || state->metricsEnabled) {
            Clock::time_point deadline = Clock::time_point::max();
            if (state->toastVisible) {
                deadline = qMin(deadline, state->toastExpiry);
            }
            if (state->metricsEnabled) {
                deadline = qMin(deadline, state->metricsNextPoll);
            }
            state->cv.wait_until(lock, deadline, wakeCondition);
        }
        else {
            state->cv.wait(lock, wakeCondition);
        }

        if (state->stopping) {
            break;
        }

        state->expireToast();

        if (state->bitratePending) {
            handleBitrateRequest(*state, lock, http);
        }
        else if (state->probePending) {
            handleProbe(*state, lock, http);
        }
        else if (state->metricsEnabled && Clock::now() >= state->metricsNextPoll) {
            handleMetricsPoll(*state, lock, http);
        }
    }
}

HostRuntimeControl::HostRuntimeControl(NvComputer* computer, Overlay::OverlayManager& overlayManager,
                                       int initialBitrateKbps)
    : m_State(std::make_shared<State>())
{
    {
        QReadLocker lock(&computer->lock);
        m_State->address = computer->activeAddress;
        m_State->httpsPort = computer->activeHttpsPort;
        m_State->serverCert = computer->serverCert;
        m_State->caTrusted = computer->isCaTrustedIdentity();
        m_State->useTrueUid = !computer->isNvidiaServerSoftware;
        m_State->metricsEnabled = computer->hardwareMetricsVersion == 1;
        QString limiter = computer->frameLimiterDescription();
        if (!limiter.isEmpty()) {
            m_State->hostInfoText = QString("Host frame limiter: %1").arg(limiter).toUtf8();
        }
    }
    m_State->metricsStart = m_State->metricsNextPoll = Clock::now();
    m_State->overlay = &overlayManager;
    m_State->currentBitrateKbps = m_State->requestedBitrateKbps = initialBitrateKbps;

    // GFE has none of these endpoints, so don't even start a thread for it
    if (!m_State->useTrueUid || (!m_State->caTrusted && m_State->serverCert.isNull())) {
        m_Thread = nullptr;
        m_State->runtimeBitrate = State::Support::Unsupported;
        m_State->metricsEnabled = false;
        return;
    }

    auto state = m_State;
    m_Thread = QThread::create([state] { runWorker(state); });
    m_Thread->setObjectName("HostRuntimeControl");
    QObject::connect(m_Thread, &QThread::finished, m_Thread, &QObject::deleteLater);
    m_Thread->start(QThread::LowPriority);
}

HostRuntimeControl::~HostRuntimeControl()
{
    std::lock_guard<std::mutex> lock(m_State->lock);
    m_State->stopping = true;
    m_State->overlay = nullptr;
    m_State->cv.notify_all();

    // The thread deletes itself when finished. We don't join it here because
    // that would stall the UI thread on an in-flight request. However, if the
    // app quits while a request is still running, give the worker a bounded
    // chance to finish so it doesn't run Qt networking code during static
    // teardown. NvHTTP aborts in-flight requests on aboutToQuit() too. Using
    // the thread as the context object auto-disconnects once it is deleted.
    if (m_Thread != nullptr) {
        QThread* thread = m_Thread;
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                         thread, [thread] {
            thread->wait(HOST_RUNTIME_REQUEST_TIMEOUT_MS + 1000);
        });
    }
}

void HostRuntimeControl::requestBitrateStep(int direction)
{
    std::lock_guard<std::mutex> lock(m_State->lock);

    if (m_Thread == nullptr || m_State->runtimeBitrate == State::Support::Unsupported) {
        m_State->showToast(QObject::tr("This host does not support changing the bitrate while streaming"));
        return;
    }

    // Step by ~10%, at least 1 Mbps, rounded to whole Mbps above 5 Mbps
    int base = m_State->requestedBitrateKbps;
    int step = qMax(1000, base / 10);
    int next = base + (direction > 0 ? step : -step);
    if (next > 5000) {
        next = ((next + 500) / 1000) * 1000;
    }
    int ceiling = m_State->maxBitrateKbps;
    if (direction > 0 && m_State->uncap == State::Uncap::Unknown &&
            base >= LEGACY_MAX_RUNTIME_BITRATE_KBPS) {
        // Already at the legacy cap and we don't know yet whether the host lifts it:
        // send one step above 500 Mbps and learn from the applied value.
        ceiling = EXTENDED_MAX_RUNTIME_BITRATE_KBPS;
    }
    if (direction > 0) {
        next = qMin(next, qMax(ceiling, base));
    }
    next = qMax(MIN_RUNTIME_BITRATE_KBPS, next);
    if (next == base) {
        return;
    }

    m_State->requestedBitrateKbps = next;
    m_State->bitratePending = true;
    m_State->showToast(QObject::tr("Bitrate: %1 Mbps...").arg(formatMbps(next)));
    m_State->cv.notify_all();
}

void HostRuntimeControl::requestBitrateKbps(int kbps)
{
    std::lock_guard<std::mutex> lock(m_State->lock);

    if (m_Thread == nullptr || m_State->runtimeBitrate == State::Support::Unsupported) {
        m_State->showToast(QObject::tr("This host does not support changing the bitrate while streaming"));
        return;
    }

    int next = qBound(MIN_RUNTIME_BITRATE_KBPS, kbps,
                      qMax(m_State->maxBitrateKbps, m_State->currentBitrateKbps));
    if (next == m_State->requestedBitrateKbps && !m_State->bitratePending &&
            next == m_State->currentBitrateKbps) {
        return;
    }

    m_State->requestedBitrateKbps = next;
    m_State->bitratePending = true;
    m_State->showToast(QObject::tr("Bitrate: %1 Mbps...").arg(formatMbps(next)));
    m_State->cv.notify_all();
}

HostRuntimeControl::RuntimeBitrateSupport HostRuntimeControl::runtimeBitrateSupport()
{
    std::lock_guard<std::mutex> lock(m_State->lock);
    switch (m_State->runtimeBitrate) {
    case State::Support::Supported:
        return RuntimeBitrateSupport::Supported;
    case State::Support::Unsupported:
        return RuntimeBitrateSupport::Unsupported;
    default:
        return RuntimeBitrateSupport::Unknown;
    }
}

void HostRuntimeControl::probeRuntimeBitrate()
{
    std::lock_guard<std::mutex> lock(m_State->lock);
    if (m_Thread == nullptr || m_State->runtimeBitrate != State::Support::Unknown ||
            m_State->probePending || m_State->bitratePending) {
        return;
    }
    m_State->probePending = true;
    m_State->cv.notify_all();
}

int HostRuntimeControl::currentBitrateKbps()
{
    std::lock_guard<std::mutex> lock(m_State->lock);
    return m_State->currentBitrateKbps;
}

int HostRuntimeControl::maxBitrateKbps()
{
    std::lock_guard<std::mutex> lock(m_State->lock);
    return m_State->maxBitrateKbps;
}

void HostRuntimeControl::streamRestarted(int bitrateKbps)
{
    std::lock_guard<std::mutex> lock(m_State->lock);

    m_State->currentBitrateKbps = m_State->requestedBitrateKbps = bitrateKbps;
    m_State->bitratePending = false;
    m_State->metricsStart = m_State->metricsNextPoll = Clock::now();
    m_State->metricsBackoff = METRICS_MIN_POLL_INTERVAL;
    m_State->notifyUpdated();
    m_State->cv.notify_all();
}

void HostRuntimeControl::appendHostStats(char* output, int length)
{
    if (length <= 1) {
        return;
    }

    std::lock_guard<std::mutex> lock(m_State->lock);
    QByteArray text = m_State->metricsText;
    if (!m_State->hostInfoText.isEmpty()) {
        if (!text.isEmpty()) {
            text += '\n';
        }
        text += m_State->hostInfoText;
    }
    if (text.isEmpty()) {
        return;
    }

    // The stats overlay buffer is fixed-size and may already be mostly full.
    // Truncate on a UTF-8 boundary (host GPU names may be non-ASCII) so we
    // never hand a split multi-byte sequence to the TTF renderer.
    text += '\n';
    SDL_utf8strlcpy(output, text.constData(), (size_t)length);
}
