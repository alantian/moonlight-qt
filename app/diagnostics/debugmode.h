#pragma once

#include <QString>

#include <atomic>
#include <chrono>
#include <cstdint>

// Generic, opt-in debug logging ("debug mode").
//
// Enabled by any of: the "Debug logging" setting, MOONLIGHT_DEBUG=1, or the
// --debug command-line flag. When it is off, every hook below is a single
// relaxed atomic load and nothing else: no extra log lines, no timers, no
// logging-rule changes.
namespace DebugMode {

enum Counter {
    FramesReceived,       // decode units handed to the client by moonlight-common-c
    FramesNeedIdr,        // decode units rejected while waiting for an IDR frame
    FramesNoDecoder,      // decode units dropped because no decoder existed (yet)
    FramesDecoded,        // frames output by the decoder
    FramesRendered,       // frames presented by the pacer/renderer
    FramesDroppedNetwork, // frame-number gaps (lost on the network)
    FramesDroppedPacer,   // frames dropped by the pacer
    CounterMax
};

extern std::atomic<bool> g_Enabled;
extern std::atomic<uint64_t> g_Counters[CounterMax];
extern std::atomic<int64_t> g_MainLoopTickMs;

inline bool isEnabled()
{
    return g_Enabled.load(std::memory_order_relaxed);
}

inline void count(Counter counter, uint64_t n = 1)
{
    if (isEnabled()) {
        g_Counters[counter].fetch_add(n, std::memory_order_relaxed);
    }
}

// Decide whether debug mode is on (env, argv, saved setting). Call once,
// early in main() after the QSettings organization/application names are set.
// Returns the effective state and applies it.
bool initialize(int argc, char* argv[]);

// What forced debug mode on regardless of the setting ("MOONLIGHT_DEBUG",
// "--debug"), or empty.
QString forcedBy();

// The persisted "Debug logging" setting. Changing it applies immediately.
bool savedSetting();
void setSavedSetting(bool enabled);

// Apply the effective state: SDL log priorities, Qt logging rules and the
// optional log-file hook registered by main().
void apply(bool enabled);

// main() owns the logger. It registers a hook so debug mode can open an
// extra log file on platforms that otherwise log only to the console.
void setApplyHook(void (*hook)(bool enabled));

// The current process log file (empty when logging to the console only).
QString logFilePath();
void setLogFilePath(const QString& path);

// Streaming heartbeat: one line every 5 s with frame counters, so a black
// screen shows where frames stop. No-ops when debug mode is off.
void startStreamHeartbeat();
void stopStreamHeartbeat();

inline int64_t monotonicMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Called on every iteration of the streaming event loop; the heartbeat reports
// how long ago the loop last ran, which exposes a stalled main thread.
inline void noteMainLoopIteration()
{
    if (isEnabled()) {
        g_MainLoopTickMs.store(monotonicMs(), std::memory_order_relaxed);
    }
}

// Most recent "[debug] stream" summary, for the exported system info.
void setLastStreamSummary(const QString& summary);
QString lastStreamSummary();

// Short build identification: version and commit.
QString buildDescription();

}
