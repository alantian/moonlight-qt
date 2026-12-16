#pragma once

// "PyroWave GPU boost" (setting pyrowavegpuboost, off by default; Android's
// checkbox_pyrowave_gpu_boost): when to submit pyrowave_device_keep_warm() jobs.
//
// A GPU that has had nothing to do for a few ms powers down, and the next frame's
// decode then starts slowly. MoreOrLessSoftware measured a Radeon 760M APU at 4K
// (MoreOrLessSoftware/moonlight-qt 55647507, 488a4245): decode took 2.6 ms after
// gaps up to 8 ms, 3.5 ms after 8-10 ms and 4.2 ms after longer ones, so at 60 FPS
// nearly every decode was slow. A 4 MiB buffer fill on the decode queue whenever
// nothing was submitted for 5 ms brought decodes at 75-99 FPS from 3.0 back to
// 2.6 ms and at 60-74 FPS from 4.15 to 3.8 ms, for about 1 W. A 32 MiB job
// raised the clocks further, but its memory traffic slowed every decode more.
//
// Jobs start with the first decode and stop once no frame was decoded for
// k_StopAfter (a host that stopped sending frames, e.g. a static screen): the
// first decode after that is slow once, rather than the GPU running for nothing.
//
// PYROWAVE_KEEP_WARM_US overrides the idle time for testing (0 turns it off, any
// other value turns it on regardless of the setting), PYROWAVE_KEEP_WARM_BYTES
// the job size. Header-only and free of the codec so the unit tests can host it.

#include <chrono>
#include <cstddef>
#include <cstdlib>

namespace PyroWaveKeepWarm {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::microseconds k_DefaultIdle {5000};
constexpr size_t k_DefaultBytes = 4 * 1024 * 1024;
constexpr std::chrono::microseconds k_MinIdle {1000};
constexpr std::chrono::microseconds k_MaxIdle {100000};
constexpr size_t k_MinBytes = 4096;
constexpr size_t k_MaxBytes = 256 * 1024 * 1024;
constexpr std::chrono::milliseconds k_StopAfter {1000};

struct Settings {
    std::chrono::microseconds idle {0};
    size_t bytes = 0;
};

// Whether to keep the GPU warm, from the setting and the two environment
// overrides (nullptr when unset), and with what.
inline bool resolve(bool enabled, const char* envIdleUs, const char* envBytes, Settings& out)
{
    long long idleUs = enabled ? k_DefaultIdle.count() : 0;
    if (envIdleUs != nullptr && *envIdleUs != '\0') {
        idleUs = std::strtoll(envIdleUs, nullptr, 10);
    }
    if (idleUs <= 0) {
        return false;
    }

    long long bytes = (long long)k_DefaultBytes;
    if (envBytes != nullptr && *envBytes != '\0') {
        bytes = std::strtoll(envBytes, nullptr, 10);
    }

    if (idleUs < k_MinIdle.count()) idleUs = k_MinIdle.count();
    if (idleUs > k_MaxIdle.count()) idleUs = k_MaxIdle.count();
    if (bytes < (long long)k_MinBytes) bytes = (long long)k_MinBytes;
    if (bytes > (long long)k_MaxBytes) bytes = (long long)k_MaxBytes;
    out.idle = std::chrono::microseconds(idleUs);
    out.bytes = size_t(bytes);
    return true;
}

enum class Action {
    // Nothing to do until a decode: none yet, or none for k_StopAfter
    Sleep,
    // Wait until wakeAt (or a decode, which moves the time due)
    Wait,
    // Submit a job now
    Submit,
};

// lastDecode: the last decode submitted (ignored without one); lastSubmit: the
// last decode or keep-warm job.
inline Action next(Clock::time_point now, bool decoded, Clock::time_point lastDecode,
                   Clock::time_point lastSubmit, std::chrono::microseconds idle,
                   Clock::time_point& wakeAt)
{
    if (!decoded || now - lastDecode >= k_StopAfter) {
        return Action::Sleep;
    }
    const Clock::time_point due = lastSubmit + idle;
    if (now < due) {
        wakeAt = due;
        return Action::Wait;
    }
    return Action::Submit;
}

}
