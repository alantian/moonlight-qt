#include "debugmode.h"

#include <QLoggingCategory>
#include <QMutex>
#include <QSettings>

#include <cstring>

#include "SDL_compat.h"

#ifndef MOONLIGHT_GIT_COMMIT
#define MOONLIGHT_GIT_COMMIT "unknown"
#endif

namespace DebugMode {

std::atomic<bool> g_Enabled{false};
std::atomic<uint64_t> g_Counters[CounterMax];
std::atomic<int64_t> g_MainLoopTickMs{0};

namespace {

const char* k_SettingKey = "debuglogging";
const int k_HeartbeatIntervalMs = 5000;

QString s_ForcedBy;
QString s_LogFilePath;
void (*s_ApplyHook)(bool) = nullptr;

QMutex s_HeartbeatLock;
SDL_TimerID s_HeartbeatTimer = 0;
uint64_t s_LastCounters[CounterMax];
int64_t s_HeartbeatStartMs = 0;
QString s_LastStreamSummary;

// Categories that explain Qt-side window/render problems (Qt 6 RHI backend,
// GPU adapter, screens, scene graph setup). Per-event input categories are
// deliberately excluded to keep the log readable. QML warnings are on by
// default and reach the log through our message handler; binding-removal
// info is added because it explains silently broken bindings.
const char* k_QtDebugRules =
    "qt.qpa.screen=true\n"
    "qt.qpa.window=true\n"
    "qt.qpa.gl=true\n"
    "qt.rhi.*=true\n"
    "qt.scenegraph.general=true\n"
    "qt.scenegraph.info=true\n"
    "qt.scenegraph.renderloop=true\n"
    "qt.qml.binding.removal.info=true\n";

bool truthy(const QByteArray& value)
{
    const QByteArray v = value.trimmed().toLower();
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

Uint32 SDLCALL heartbeatCallback(Uint32 interval, void*)
{
    uint64_t now[CounterMax];
    uint64_t delta[CounterMax];
    for (int i = 0; i < CounterMax; i++) {
        now[i] = g_Counters[i].load(std::memory_order_relaxed);
        delta[i] = now[i] - s_LastCounters[i];
        s_LastCounters[i] = now[i];
    }

    const int64_t nowMs = monotonicMs();
    const int64_t tick = g_MainLoopTickMs.load(std::memory_order_relaxed);
    const int64_t loopAgeMs = tick ? nowMs - tick : -1;

    // Name the first stage where frames stop, so a black screen is easy to
    // triage from a single line.
    const char* verdict;
    if (loopAgeMs > 3000) {
        verdict = "main/render loop stalled";
    }
    else if (delta[FramesReceived] == 0) {
        verdict = "no video from host";
    }
    else if (delta[FramesDecoded] == 0 && delta[FramesNeedIdr] + delta[FramesNoDecoder] >= delta[FramesReceived]) {
        verdict = "frames rejected before decode (waiting for IDR or no decoder)";
    }
    else if (delta[FramesDecoded] == 0) {
        verdict = "decoder produces no frames";
    }
    else if (delta[FramesRendered] == 0) {
        verdict = "renderer presents no frames";
    }
    else {
        verdict = "ok";
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[debug] heartbeat t=%llds: received +%llu (total %llu), need-IDR +%llu, no-decoder +%llu, "
                "decoded +%llu (total %llu), rendered +%llu (total %llu), dropped network +%llu / pacer +%llu; "
                "event loop last ran %lld ms ago; status: %s",
                (long long)((nowMs - s_HeartbeatStartMs) / 1000),
                (unsigned long long)delta[FramesReceived], (unsigned long long)now[FramesReceived],
                (unsigned long long)delta[FramesNeedIdr],
                (unsigned long long)delta[FramesNoDecoder],
                (unsigned long long)delta[FramesDecoded], (unsigned long long)now[FramesDecoded],
                (unsigned long long)delta[FramesRendered], (unsigned long long)now[FramesRendered],
                (unsigned long long)delta[FramesDroppedNetwork],
                (unsigned long long)delta[FramesDroppedPacer],
                (long long)loopAgeMs,
                verdict);
    return interval;
}

}

bool initialize(int argc, char* argv[])
{
    if (truthy(qgetenv("MOONLIGHT_DEBUG"))) {
        s_ForcedBy = QStringLiteral("MOONLIGHT_DEBUG");
    }
    for (int i = 1; i < argc && s_ForcedBy.isEmpty(); i++) {
        if (strcmp(argv[i], "--debug") == 0 || strcmp(argv[i], "-debug") == 0) {
            s_ForcedBy = QStringLiteral("--debug");
        }
    }

    const bool enabled = !s_ForcedBy.isEmpty() || savedSetting();
    apply(enabled);
    return enabled;
}

QString forcedBy()
{
    return s_ForcedBy;
}

bool savedSetting()
{
    return QSettings().value(k_SettingKey, false).toBool();
}

void setSavedSetting(bool enabled)
{
    QSettings().setValue(k_SettingKey, enabled);
    apply(enabled || !s_ForcedBy.isEmpty());
}

void apply(bool enabled)
{
    const bool wasEnabled = g_Enabled.exchange(enabled);
    if (wasEnabled == enabled && !enabled) {
        // Off and staying off: leave every logging setting untouched.
        return;
    }

    if (enabled) {
        SDL_LogSetAllPriority(SDL_LOG_PRIORITY_VERBOSE);
        QLoggingCategory::setFilterRules(QString::fromLatin1(k_QtDebugRules));
    }
    else {
        SDL_LogResetPriorities();
        QLoggingCategory::setFilterRules(QString());
    }

    if (s_ApplyHook != nullptr) {
        s_ApplyHook(enabled);
    }

    if (enabled && !wasEnabled) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "[debug] Debug mode enabled (%s); %s",
                    s_ForcedBy.isEmpty() ? "Settings > Debug logging" : qPrintable(s_ForcedBy),
                    qPrintable(buildDescription()));
    }
    else if (!enabled && wasEnabled) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Debug mode disabled");
    }
}

void setApplyHook(void (*hook)(bool))
{
    s_ApplyHook = hook;
}

QString logFilePath()
{
    return s_LogFilePath;
}

void setLogFilePath(const QString& path)
{
    s_LogFilePath = path;
}

void startStreamHeartbeat()
{
    if (!isEnabled()) {
        return;
    }

    QMutexLocker lock(&s_HeartbeatLock);
    if (s_HeartbeatTimer != 0) {
        return;
    }
    for (int i = 0; i < CounterMax; i++) {
        s_LastCounters[i] = g_Counters[i].load(std::memory_order_relaxed);
    }
    s_HeartbeatStartMs = monotonicMs();
    g_MainLoopTickMs.store(s_HeartbeatStartMs, std::memory_order_relaxed);
    s_HeartbeatTimer = SDL_AddTimer(k_HeartbeatIntervalMs, heartbeatCallback, nullptr);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[debug] Streaming heartbeat started (every %d ms)", k_HeartbeatIntervalMs);
}

void stopStreamHeartbeat()
{
    QMutexLocker lock(&s_HeartbeatLock);
    if (s_HeartbeatTimer == 0) {
        return;
    }
    SDL_RemoveTimer(s_HeartbeatTimer);
    s_HeartbeatTimer = 0;
    g_MainLoopTickMs.store(0, std::memory_order_relaxed);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "[debug] Streaming heartbeat stopped: received %llu, decoded %llu, rendered %llu, "
                "dropped network %llu / pacer %llu (process totals)",
                (unsigned long long)g_Counters[FramesReceived].load(),
                (unsigned long long)g_Counters[FramesDecoded].load(),
                (unsigned long long)g_Counters[FramesRendered].load(),
                (unsigned long long)g_Counters[FramesDroppedNetwork].load(),
                (unsigned long long)g_Counters[FramesDroppedPacer].load());
}

void setLastStreamSummary(const QString& summary)
{
    QMutexLocker lock(&s_HeartbeatLock);
    s_LastStreamSummary = summary;
}

QString lastStreamSummary()
{
    QMutexLocker lock(&s_HeartbeatLock);
    return s_LastStreamSummary;
}

QString buildDescription()
{
    return QStringLiteral("Moonlight %1 (commit %2, Qt %3 runtime / %4 build)")
        .arg(QStringLiteral(VERSION_STR), QStringLiteral(MOONLIGHT_GIT_COMMIT),
             QString::fromLatin1(qVersion()), QStringLiteral(QT_VERSION_STR));
}

}
