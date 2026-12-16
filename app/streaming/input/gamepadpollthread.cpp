#include "gamepadpollthread.h"

#include "SDL_compat.h"

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <pthread.h>
#endif

namespace {

#ifdef _WIN32
// A high-resolution waitable timer per thread: Sleep() and std::this_thread::sleep_for() round
// a quarter millisecond up to the system timer tick (1 ms at best).
struct WaitableTimer {
    WaitableTimer()
        : handle(CreateWaitableTimerExW(nullptr, nullptr,
                                        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE))
    {
    }

    ~WaitableTimer()
    {
        if (handle != nullptr) {
            CloseHandle(handle);
        }
    }

    HANDLE handle;
};

thread_local bool t_ComInitialized = false;
#endif

void sdlLock()
{
    SDL_LockJoysticks();
}

void sdlUnlock()
{
    SDL_UnlockJoysticks();
}

void sdlUpdate()
{
    SDL_JoystickUpdate();
}

void preciseSleepUs(int us)
{
#ifdef _WIN32
    thread_local WaitableTimer timer;
    if (timer.handle != nullptr) {
        LARGE_INTEGER dueTime;
        dueTime.QuadPart = -(LONGLONG)us * 10;
        if (SetWaitableTimerEx(timer.handle, &dueTime, 0, nullptr, nullptr, nullptr, 0) &&
                WaitForSingleObject(timer.handle, INFINITE) == WAIT_OBJECT_0) {
            return;
        }
    }
#endif
    std::this_thread::sleep_for(std::chrono::microseconds(us));
}

void threadBegin()
{
#if defined(__APPLE__)
    pthread_setname_np("Gamepad poll");
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), "GamepadPoll");
#endif
#ifdef _WIN32
    // SDL's Windows.Gaming.Input and RAWINPUT drivers call COM from SDL_JoystickUpdate()
    t_ComInitialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
#endif
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                "Reading gamepads on their own thread, every %d us (%d ms without a gamepad)",
                GamepadPollThread::k_IntervalUs, GamepadPollThread::k_IdleIntervalUs / 1000);
}

void threadEnd()
{
#ifdef _WIN32
    if (t_ComInitialized) {
        CoUninitialize();
        t_ComInitialized = false;
    }
#endif
#if SDL_VERSION_ATLEAST(2, 0, 16)
    // std::thread does not run SDL_CreateThread's TLS cleanup wrapper
    SDL_TLSCleanup();
#endif
}

} // namespace

bool GamepadPoll::supported()
{
    // Same test as SdlInputHandler's auto-capture check: sdl2-compat reports patch 50 and up
    // (or sets SDL3_VERSION)
    SDL_version ver;
    SDL_GetVersion(&ver);
    return (ver.major == 2 && ver.minor >= 30 && ver.patch >= 50) || SDL_GetHint("SDL3_VERSION") != nullptr;
}

const GamepadPollThread::Hooks& GamepadPoll::sdlHooks()
{
    static const GamepadPollThread::Hooks hooks = {
        sdlLock, sdlUnlock, sdlUpdate, preciseSleepUs, threadBegin, threadEnd,
    };
    return hooks;
}
