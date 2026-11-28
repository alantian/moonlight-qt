#include "hostruntimecontrol.h"

#include "backend/nvcomputer.h"
#include "backend/nvhttp.h"
#include "video/overlaymanager.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>

#include <chrono>
#include <condition_variable>
#include <mutex>

#include "SDL_compat.h"

using Clock = std::chrono::steady_clock;

#define HOST_RUNTIME_REQUEST_TIMEOUT_MS 5000
#define BITRATE_TOAST_DURATION std::chrono::seconds(3)
#define MIN_RUNTIME_BITRATE_KBPS 500
#define MAX_RUNTIME_BITRATE_KBPS 500000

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

    // Only valid while !stopping, and only used with 'lock' held
    Overlay::OverlayManager* overlay = nullptr;

    // Runtime bitrate
    enum class Support { Unknown, Supported, Unsupported };
    Support runtimeBitrate = Support::Unknown;
    int currentBitrateKbps = 0;
    int requestedBitrateKbps = 0;
    bool bitratePending = false;

    // Status toast
    bool toastVisible = false;
    Clock::time_point toastExpiry;

    // Must be called with 'lock' held
    void showToast(const QString& text)
    {
        if (stopping || overlay == nullptr) {
            return;
        }
        overlay->updateOverlayText(Overlay::OverlayStatusUpdate, text.toUtf8().constData());
        overlay->setOverlayState(Overlay::OverlayStatusUpdate, true);
        toastVisible = true;
        toastExpiry = Clock::now() + BITRATE_TOAST_DURATION;
    }

    // Must be called with 'lock' held
    void expireToast()
    {
        if (toastVisible && Clock::now() >= toastExpiry) {
            toastVisible = false;
            if (!stopping && overlay != nullptr) {
                overlay->setOverlayState(Overlay::OverlayStatusUpdate, false);
            }
        }
    }
};

static bool probeRuntimeBitrate(NvHTTP& http)
{
    int status;
    QByteArray body = http.getJsonApi("api/abr/capabilities", HOST_RUNTIME_REQUEST_TIMEOUT_MS, status);
    if (status != 200) {
        // Stock Sunshine/GFE: 404 (or anything else) means unsupported
        return false;
    }

    QJsonObject caps = QJsonDocument::fromJson(body).object();
    return caps.value("features").toArray().contains(QJsonValue("runtime_bitrate"));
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
    try {
        if (support == HostRuntimeControl::State::Support::Unknown) {
            support = probeRuntimeBitrate(http) ?
                          HostRuntimeControl::State::Support::Supported :
                          HostRuntimeControl::State::Support::Unsupported;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Host runtime bitrate support: %s",
                        support == HostRuntimeControl::State::Support::Supported ? "yes" : "no");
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
}

static void runWorker(std::shared_ptr<HostRuntimeControl::State> state)
{
    NvHTTP http(state->address, state->httpsPort, state->serverCert, state->useTrueUid);

    std::unique_lock<std::mutex> lock(state->lock);
    for (;;) {
        auto wakeCondition = [&state] { return state->stopping || state->bitratePending; };
        if (state->toastVisible) {
            state->cv.wait_until(lock, state->toastExpiry, wakeCondition);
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
        m_State->useTrueUid = !computer->isNvidiaServerSoftware;
    }
    m_State->overlay = &overlayManager;
    m_State->currentBitrateKbps = m_State->requestedBitrateKbps = initialBitrateKbps;

    // GFE has none of these endpoints, so don't even start a thread for it
    if (computer->isNvidiaServerSoftware || m_State->serverCert.isNull()) {
        m_Thread = nullptr;
        m_State->runtimeBitrate = State::Support::Unsupported;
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
    // that would stall the UI thread on an in-flight request.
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
    next = qBound(MIN_RUNTIME_BITRATE_KBPS, next, MAX_RUNTIME_BITRATE_KBPS);
    if (next == base) {
        return;
    }

    m_State->requestedBitrateKbps = next;
    m_State->bitratePending = true;
    m_State->showToast(QObject::tr("Bitrate: %1 Mbps…").arg(formatMbps(next)));
    m_State->cv.notify_all();
}
