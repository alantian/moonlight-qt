#include <QtTest>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "streaming/input/gamepadpollthread.h"

// Fake hooks: a recursive mutex stands in for SDL_LockJoysticks(), the update checks it runs with
// the lock held by its own thread and never at the same time as the "main thread" holds it.
namespace {

std::recursive_mutex g_Mutex;
std::atomic<int> g_HolderCount { 0 };       // lock depth, all threads
std::atomic<std::thread::id> g_Holder;      // last thread to take it
std::atomic<int> g_UpdatesWithoutLock { 0 };
std::atomic<int> g_UpdatesOnMainThread { 0 };
std::atomic<int> g_Updates { 0 };
std::atomic<int> g_Begins { 0 };
std::atomic<int> g_Ends { 0 };
std::atomic<long long> g_SleptUs { 0 };
std::atomic<int> g_LastSleepUs { 0 };
std::thread::id g_MainThread;

void fakeLock()
{
    g_Mutex.lock();
    g_Holder = std::this_thread::get_id();
    g_HolderCount++;
}

void fakeUnlock()
{
    g_HolderCount--;
    g_Mutex.unlock();
}

void fakeUpdate()
{
    if (g_HolderCount.load() <= 0 || g_Holder.load() != std::this_thread::get_id()) {
        g_UpdatesWithoutLock++;
    }
    if (std::this_thread::get_id() == g_MainThread) {
        g_UpdatesOnMainThread++;
    }
    g_Updates++;
}

void fakeSleep(int us)
{
    g_SleptUs += us;
    g_LastSleepUs = us;
    // Real time passes much faster than the requested interval, so the test runs quickly
    std::this_thread::sleep_for(std::chrono::microseconds(50));
}

void fakeBegin() { g_Begins++; }
void fakeEnd() { g_Ends++; }

const GamepadPollThread::Hooks k_Hooks = { fakeLock, fakeUnlock, fakeUpdate, fakeSleep, fakeBegin, fakeEnd };

bool waitFor(const std::function<bool()>& condition, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

void reset()
{
    g_HolderCount = 0;
    g_UpdatesWithoutLock = 0;
    g_UpdatesOnMainThread = 0;
    g_Updates = 0;
    g_Begins = 0;
    g_Ends = 0;
    g_SleptUs = 0;
    g_LastSleepUs = 0;
    g_MainThread = std::this_thread::get_id();
}

} // namespace

class TestGamepadPollThread : public QObject
{
    Q_OBJECT

private slots:
    void init()
    {
        reset();
    }

    void interval()
    {
        QCOMPARE(GamepadPollThread::intervalUs(0), 20000);
        QCOMPARE(GamepadPollThread::intervalUs(1), 250);
        QCOMPARE(GamepadPollThread::intervalUs(4), 250);
    }

    void updatesUnderLockOnItsOwnThread()
    {
        {
            GamepadPollThread poll(k_Hooks);
            poll.setOpenGamepads(1);
            QVERIFY(waitFor([] { return g_Updates.load() >= 50; }));
        }
        QCOMPARE(g_UpdatesWithoutLock.load(), 0);
        QCOMPARE(g_UpdatesOnMainThread.load(), 0);
        QCOMPARE(g_Begins.load(), 1);
        QCOMPARE(g_Ends.load(), 1);
        QCOMPARE(g_HolderCount.load(), 0);
    }

    void mainHandlingExcludesUpdates()
    {
        GamepadPollThread poll(k_Hooks);
        poll.setOpenGamepads(1);
        QVERIFY(waitFor([] { return g_Updates.load() >= 5; }));

        poll.mainHandling();
        poll.mainHandling(); // held already: no second lock
        QCOMPARE(g_HolderCount.load(), 1);
        // At most the update in flight when the lock was taken can still finish
        int before = g_Updates.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        QVERIFY(g_Updates.load() <= before + 1);

        poll.mainWaiting();
        poll.mainWaiting(); // released already: no second unlock
        int released = g_Updates.load();
        QVERIFY(waitFor([released] { return g_Updates.load() >= released + 5; }));
        poll.stop();
        QCOMPARE(g_UpdatesWithoutLock.load(), 0);
        QCOMPARE(g_HolderCount.load(), 0);
    }

    void stopWhileMainHolds()
    {
        GamepadPollThread poll(k_Hooks);
        poll.setOpenGamepads(1);
        QVERIFY(waitFor([] { return g_Updates.load() >= 1; }));
        poll.mainHandling();
        // Joining with the lock held would deadlock; stop() releases it first
        poll.stop();
        QCOMPARE(g_Ends.load(), 1);
        QCOMPARE(g_HolderCount.load(), 0);
        poll.stop(); // idempotent
        QCOMPARE(g_Ends.load(), 1);
    }

    void idleIntervalWithoutGamepads()
    {
        GamepadPollThread poll(k_Hooks);
        poll.setOpenGamepads(0);
        QVERIFY(waitFor([] { return g_Updates.load() >= 3; }));
        poll.stop();
        // 20 ms per update, slept in slices of at most 2 ms
        int updates = g_Updates.load();
        QVERIFY(g_SleptUs.load() >= (long long)(updates - 1) * GamepadPollThread::k_IdleIntervalUs);
        QVERIFY(g_SleptUs.load() <= (long long)updates * GamepadPollThread::k_IdleIntervalUs);
        QVERIFY(g_LastSleepUs.load() <= 2000);
    }

    void activeIntervalWithGamepads()
    {
        GamepadPollThread poll(k_Hooks, 2);
        QVERIFY(waitFor([] { return g_Updates.load() >= 20; }));
        poll.stop();
        QCOMPARE(g_LastSleepUs.load(), GamepadPollThread::k_IntervalUs);
        int updates = g_Updates.load();
        QVERIFY(g_SleptUs.load() <= (long long)updates * GamepadPollThread::k_IntervalUs);
    }

    void stopDuringIdleSleepIsPrompt()
    {
        GamepadPollThread poll(k_Hooks);
        poll.setOpenGamepads(0);
        QVERIFY(waitFor([] { return g_Updates.load() >= 1; }));
        QElapsedTimer timer;
        timer.start();
        poll.stop();
        // A whole idle interval is 10 sleeps here; stop() waits for at most one slice
        QVERIFY(timer.elapsed() < 1000);
    }
};

QTEST_GUILESS_MAIN(TestGamepadPollThread)
#include "tst_gamepadpollthread.moc"
