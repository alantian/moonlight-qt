// PyroWaveKeepWarm: whether the GPU boost runs and with what, and when its thread submits a job.
#include "streaming/video/pyrowave/pyrowavekeepwarm.h"

#include <QtTest>

using namespace PyroWaveKeepWarm;
using std::chrono::microseconds;
using std::chrono::milliseconds;

class TestPyroWaveKeepWarm : public QObject
{
    Q_OBJECT

private slots:
    void offByDefault()
    {
        Settings s;
        QVERIFY(!resolve(false, nullptr, nullptr, s));
        QVERIFY(!resolve(false, "", "", s));
        // A size alone does not turn it on
        QVERIFY(!resolve(false, nullptr, "8388608", s));
    }

    void settingUsesMeasuredDefaults()
    {
        Settings s;
        QVERIFY(resolve(true, nullptr, nullptr, s));
        QCOMPARE(s.idle, microseconds(5000));
        QCOMPARE(s.bytes, size_t(4 * 1024 * 1024));
    }

    void environmentOverrides()
    {
        Settings s;
        // Any idle time turns it on regardless of the setting; 0 turns it off
        QVERIFY(resolve(false, "8000", nullptr, s));
        QCOMPARE(s.idle, microseconds(8000));
        QCOMPARE(s.bytes, k_DefaultBytes);
        QVERIFY(!resolve(true, "0", nullptr, s));
        QVERIFY(!resolve(true, "-5", nullptr, s));
        QVERIFY(resolve(true, nullptr, "1048576", s));
        QCOMPARE(s.idle, k_DefaultIdle);
        QCOMPARE(s.bytes, size_t(1048576));
    }

    void environmentIsClamped()
    {
        Settings s;
        QVERIFY(resolve(true, "10", "1", s));
        QCOMPARE(s.idle, k_MinIdle);
        QCOMPARE(s.bytes, k_MinBytes);
        QVERIFY(resolve(true, "99999999", "99999999999", s));
        QCOMPARE(s.idle, k_MaxIdle);
        QCOMPARE(s.bytes, k_MaxBytes);
        // Not a number: the size falls back to the minimum, the idle time turns it off
        QVERIFY(resolve(true, nullptr, "lots", s));
        QCOMPARE(s.bytes, k_MinBytes);
        QVERIFY(!resolve(true, "soon", nullptr, s));
    }

    void sleepsUntilTheFirstDecode()
    {
        const Clock::time_point t0 = Clock::now();
        Clock::time_point wake;
        QCOMPARE(next(t0 + milliseconds(50), false, t0, t0, k_DefaultIdle, wake), Action::Sleep);
    }

    void waitsUntilIdleForTheIdleTime()
    {
        const Clock::time_point t0 = Clock::now();
        Clock::time_point wake;
        QCOMPARE(next(t0 + microseconds(1000), true, t0, t0, k_DefaultIdle, wake), Action::Wait);
        QCOMPARE(wake, t0 + k_DefaultIdle);
        QCOMPARE(next(t0 + k_DefaultIdle, true, t0, t0, k_DefaultIdle, wake), Action::Submit);
    }

    void jobsRepeatEveryIdleTimeAfterTheLastSubmission()
    {
        // A job at t0 + 5 ms: the next is due 5 ms after it, not after the decode
        const Clock::time_point t0 = Clock::now();
        const Clock::time_point job = t0 + microseconds(5100);
        Clock::time_point wake;
        QCOMPARE(next(job + microseconds(100), true, t0, job, k_DefaultIdle, wake), Action::Wait);
        QCOMPARE(wake, job + k_DefaultIdle);
        QCOMPARE(next(job + k_DefaultIdle, true, t0, job, k_DefaultIdle, wake), Action::Submit);
    }

    void stopsWhenFramesStop()
    {
        const Clock::time_point t0 = Clock::now();
        const Clock::time_point job = t0 + k_StopAfter - microseconds(1000);
        Clock::time_point wake;
        QCOMPARE(next(t0 + k_StopAfter - microseconds(1), true, t0, job, k_DefaultIdle, wake), Action::Wait);
        QCOMPARE(next(t0 + k_StopAfter, true, t0, job, k_DefaultIdle, wake), Action::Sleep);
        // The next decode starts it again
        const Clock::time_point decode = t0 + milliseconds(3000);
        QCOMPARE(next(decode + microseconds(10), true, decode, decode, k_DefaultIdle, wake), Action::Wait);
    }
};

QTEST_GUILESS_MAIN(TestPyroWaveKeepWarm)
#include "tst_pyrowavekeepwarm.moc"
