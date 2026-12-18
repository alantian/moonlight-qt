// Fractional V-Sync: which refresh multiples hold frames (same vectors as Nightjar's
// FramePacingPolicyTest and our Android FramePacingPolicyTest), and the fixed pacer's hold.
#include "streaming/video/ffmpeg-renderers/pacer/fractionalvsync.h"

#include <QtTest>
#include <cmath>
#include <vector>

using namespace FractionalVsync;

class TestFractionalVsync : public QObject
{
    Q_OBJECT

private slots:
    void wholeMultiplesOnly()
    {
        QCOMPARE(refreshesPerFrame(120, 60, false, true), 2);
        QCOMPARE(refreshesPerFrame(120, 40, false, true), 3);
        QCOMPARE(refreshesPerFrame(240, 60, false, true), 4);
        QCOMPARE(refreshesPerFrame(180, 60, false, true), 3);
        QCOMPARE(refreshesPerFrame(119.88, 59.94, false, true), 2);
        QCOMPARE(refreshesPerFrame(120, 120, false, true), 1);
        QCOMPARE(refreshesPerFrame(121.5, 60, false, true), 1);
        QCOMPARE(refreshesPerFrame(144, 60, false, true), 1);
        QCOMPARE(refreshesPerFrame(240, 50, false, true), 1);
        QCOMPARE(refreshesPerFrame(300, 60, false, true), 1); // 5x: beyond the hold limit
        QCOMPARE(refreshesPerFrame(60, 120, false, true), 1);
    }

    void offVrrAndUnknownRatesHoldNothing()
    {
        QCOMPARE(refreshesPerFrame(120, 60, true, true), 1);
        QCOMPARE(refreshesPerFrame(120, 60, false, false), 1);
        QCOMPARE(refreshesPerFrame(0, 60, false, true), 1);
        QCOMPARE(refreshesPerFrame(120, 0, false, true), 1);
        QCOMPARE(refreshesPerFrame(std::nan(""), 60, false, true), 1);
    }

    void noHoldNeverWaits()
    {
        Hold hold(1);
        QVERIFY(!hold.active());
        for (int i = 0; i < 5; i++) {
            QVERIFY(!hold.tickAndShouldWait());
            hold.released();
        }
    }

    void firstFrameGoesOutAtOnce()
    {
        Hold hold(2);
        QVERIFY(hold.active());
        QVERIFY(!hold.tickAndShouldWait());
    }

    // Simulates the fixed pacer: frames of a 60 fps stream arriving with jitter on a 120 Hz
    // tick grid. Ticks at integers; frame k arrives at 2k + phase + jitter. On a tick the hold
    // allows, Pacer::handleVsync() waits for a frame until shortly before the next V-sync
    // (modelled as 0.6 of a refresh) and releases it then. Each frame must stay for exactly 2
    // refreshes, whereas without the hold the same arrivals give an uneven cadence.
    void earlyFramesWaitForTheirTurn()
    {
        const std::vector<double> jitter = {0.0, -0.6, 0.3, -0.7, 0.2, -0.5, 0.4, -0.65, 0.1, -0.3};
        auto run = [&](int refreshes) {
            Hold hold(refreshes);
            std::vector<int> releaseTicks;
            size_t next = 0;
            for (int tick = 0; tick < 2 * int(jitter.size()) + 6 && next < jitter.size(); tick++) {
                if (hold.tickAndShouldWait()) {
                    continue;
                }
                const double arrival = 2.0 * next + 0.8 + jitter[next];
                if (arrival <= tick + 0.6) {
                    releaseTicks.push_back(tick);
                    hold.released();
                    next++;
                }
            }
            return releaseTicks;
        };

        const auto held = run(2);
        QCOMPARE(held.size(), jitter.size());
        for (size_t i = 1; i < held.size(); i++) {
            QCOMPARE(held[i] - held[i - 1], 2);
        }

        const auto stock = run(1);
        QCOMPARE(stock.size(), jitter.size());
        bool uneven = false;
        for (size_t i = 1; i < stock.size(); i++) {
            uneven = uneven || stock[i] - stock[i - 1] != 2;
        }
        QVERIFY(uneven);
    }

    // A frame that misses its turn goes out on the first tick it makes; the next turn counts
    // from that tick rather than from the missed one.
    void aLateFrameCountsTheNextTurnFromItself()
    {
        Hold hold(2);
        QVERIFY(!hold.tickAndShouldWait()); // tick 0
        hold.released();
        QVERIFY(hold.tickAndShouldWait());  // tick 1: held
        QVERIFY(!hold.tickAndShouldWait()); // tick 2: turn, but no frame yet
        QVERIFY(!hold.tickAndShouldWait()); // tick 3: late frame released
        hold.released();
        QVERIFY(hold.tickAndShouldWait());  // tick 4: held
        QVERIFY(!hold.tickAndShouldWait()); // tick 5: next turn
    }

    void resetLetsTheNextFrameGoAtOnce()
    {
        Hold hold(3);
        QVERIFY(!hold.tickAndShouldWait());
        hold.released();
        hold.reset();
        QVERIFY(!hold.tickAndShouldWait());
    }
};

QTEST_GUILESS_MAIN(TestFractionalVsync)
#include "tst_fractionalvsync.moc"
