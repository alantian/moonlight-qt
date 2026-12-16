#pragma once

// Optional gamepad reading on a thread of its own ("Read controllers on their own thread",
// Settings > Gamepad Settings, off by default). After anyosag/LuzLunar's ForkInputThread.
//
// SDL reads controllers when the main thread pumps events. With a gamepad open, SDL wakes the
// stream's event wait every 1 ms to do that, so a report waits about half a millisecond on
// average before it's even read. This thread calls SDL_JoystickUpdate() every 250 us instead
// (every 20 ms while no gamepad is open). The events it produces go on SDL's queue, and SDL3
// wakes the main thread's wait at once (SDL_SendWakeupEvent()). They are handled on the main
// thread as before: handlers, key combos, mouse emulation and the dropout grace don't change
// thread. It only runs on sdl2-compat (SDL3), which every current Moonlight build ships: real
// SDL2 waits with an uninterruptible 1 ms delay while a gamepad is open, so it would gain
// nothing there (GamepadPoll::supported()).
//
// Locking. sdl2-compat keeps the SDL2 device index list and the instance id list in globals that
// it rebuilds when a device comes or goes, from its event filter on whichever thread pushed the
// event, and reads when it converts an event for the app or maps an index or instance id. Nothing
// in sdl2-compat locks them. Its SDL_LockJoysticks() is a recursive mutex of its own that nothing
// inside sdl2-compat takes (not SDL3's joystick lock). So, while this thread runs:
//  - this thread holds SDL_LockJoysticks() around each SDL_JoystickUpdate();
//  - the main thread holds it whenever it isn't waiting for events (mainHandling() ...
//    mainWaiting()): it waits with SDL_WaitEventTimeout(NULL, ...), which converts nothing, then
//    takes the lock, and only then takes the event out (the conversion reads the lists) and
//    handles it. Rendering a frame on the main thread releases it (no joystick calls there).
//  - the main thread's own joystick update inside the wait rebuilds the lists from SDL3's
//    joystick update, under SDL3's joystick lock, as this thread's does: never both at once.
// Lock order is SDL_LockJoysticks() before SDL3's joystick lock on both threads, and nothing else
// takes SDL_LockJoysticks(): the app installs no SDL event filter or watch, and other threads that
// call SDL (rumble, DualSense haptics, Steam Controller) only take SDL3's locks.
//
// Pure logic with injectable hooks so tests/gamepadpollthread can run it without SDL.

#include <atomic>
#include <chrono>
#include <thread>

class GamepadPollThread
{
public:
    struct Hooks {
        void (*lock)();          // SDL_LockJoysticks
        void (*unlock)();        // SDL_UnlockJoysticks
        void (*update)();        // SDL_JoystickUpdate
        void (*sleepUs)(int us); // a short, precise sleep
        void (*threadBegin)();   // on the new thread, before the first update (may be null)
        void (*threadEnd)();     // on the new thread, after the last update (may be null)
    };

    static constexpr int k_IntervalUs = 250;
    static constexpr int k_IdleIntervalUs = 20000;

    // How long the thread sleeps after an update
    static int intervalUs(int openGamepads)
    {
        return openGamepads > 0 ? k_IntervalUs : k_IdleIntervalUs;
    }

    // Starts the thread. Main thread; the main thread does not hold the lock afterwards.
    explicit GamepadPollThread(const Hooks& hooks, int openGamepads = 0)
        : m_Hooks(hooks),
          m_OpenGamepads(openGamepads)
    {
        m_Thread = std::thread([this] { run(); });
    }

    ~GamepadPollThread()
    {
        stop();
    }

    GamepadPollThread(const GamepadPollThread&) = delete;
    GamepadPollThread& operator=(const GamepadPollThread&) = delete;

    // Main thread: about to wait for events. Releases the lock if held.
    void mainWaiting()
    {
        if (m_MainHolds) {
            m_MainHolds = false;
            m_Hooks.unlock();
        }
    }

    // Main thread: about to take an event out of SDL's queue and handle it. Takes the lock if
    // not held already.
    void mainHandling()
    {
        if (!m_MainHolds) {
            m_Hooks.lock();
            m_MainHolds = true;
        }
    }

    // Main thread: the number of open gamepads, for the idle interval
    void setOpenGamepads(int count)
    {
        m_OpenGamepads.store(count, std::memory_order_relaxed);
    }

    // Main thread: releases the main thread's hold and joins the thread. Idempotent. Must run
    // before SDL's joystick subsystem and the input handler go.
    void stop()
    {
        mainWaiting();
        m_Stop.store(true, std::memory_order_relaxed);
        if (m_Thread.joinable()) {
            m_Thread.join();
        }
    }

    // Updates done so far (tests, logging)
    unsigned long long updates() const
    {
        return m_Updates.load(std::memory_order_relaxed);
    }

private:
    void run()
    {
        if (m_Hooks.threadBegin != nullptr) {
            m_Hooks.threadBegin();
        }
        while (!m_Stop.load(std::memory_order_relaxed)) {
            m_Hooks.lock();
            m_Hooks.update();
            m_Hooks.unlock();
            m_Updates.fetch_add(1, std::memory_order_relaxed);

            // A long idle sleep in slices, so stop() doesn't wait for all of it
            int remainingUs = intervalUs(m_OpenGamepads.load(std::memory_order_relaxed));
            while (remainingUs > 0 && !m_Stop.load(std::memory_order_relaxed)) {
                int sliceUs = remainingUs < 2000 ? remainingUs : 2000;
                m_Hooks.sleepUs(sliceUs);
                remainingUs -= sliceUs;
            }
        }
        if (m_Hooks.threadEnd != nullptr) {
            m_Hooks.threadEnd();
        }
    }

    const Hooks m_Hooks;
    bool m_MainHolds = false; // main thread only
    std::atomic<int> m_OpenGamepads { 0 };
    std::atomic<bool> m_Stop { false };
    std::atomic<unsigned long long> m_Updates { 0 };
    std::thread m_Thread;
};

namespace GamepadPoll {
// The SDL hooks (gamepadpollthread.cpp)
const GamepadPollThread::Hooks& sdlHooks();

// Whether the linked SDL is sdl2-compat (SDL3), the only one the thread runs on
bool supported();
}
