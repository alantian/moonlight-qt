// GamepadDeadzone: "Stick outer dead zone" and "Trigger dead zone" (same rules on every client).
#include "streaming/input/deadzone.h"

#include "streaming/input/padmouse.h"
#include <QtTest>

class TestDeadzone : public QObject
{
    Q_OBJECT

    static QPair<short, short> outer(short x, short y, int percent)
    {
        GamepadDeadzone::applyStickOuter(x, y, percent);
        return qMakePair(x, y);
    }

private slots:
    void smoothGamepadMouse()
    {
        PadMouse::Motion motion{};
        int x, y;
        int total = 0;
        for (uint32_t i = 1; i <= 125; ++i) {
            PadMouse::step(motion, i * 8, 6000, -6000, 1080, x, y);
            QCOMPARE(x, -y);
            total += x;
        }
        QVERIFY(total > 0 && total < 125);
        PadMouse::step(motion, 1008, 0, 0, 1080, x, y);
        QCOMPARE(x, 0);
        QCOMPARE(motion.carryX, 0.0f);
        PadMouse::step(motion, 2008, 32767, 0, 1000, x, y);
        QCOMPARE(x, 45); // Long stall capped at 30 ms.
        PadMouse::step(motion, 2016, -32768, 0, 2000, x, y);
        QCOMPARE(x, -24);
    }

    void stickOffIsUnchanged()
    {
        QCOMPARE(outer(12000, -5000, 0), qMakePair((short)12000, (short)-5000));
        QCOMPARE(outer(-32768, 32767, 0), qMakePair((short)-32768, (short)32767));
    }

    void stickSaturatesBeforeTheEdge()
    {
        // 20 %: 80 % of travel already sends full deflection
        QCOMPARE(outer(26214, 0, 20), qMakePair((short)32767, (short)0));
        QCOMPARE(outer(0, -29000, 20), qMakePair((short)0, (short)-32767));
        // Halfway to the saturation point is half deflection
        QCOMPARE(outer(13107, 0, 20).first, (short)16384);
    }

    void stickKeepsTheDirection()
    {
        // 3:4 diagonal at magnitude 0.8 -> magnitude 1.0, same direction
        const auto r = outer(15729, -20972, 20);
        QVERIFY(qAbs(r.first - 19660) <= 1);
        QVERIFY(qAbs(r.second + 26214) <= 1);
    }

    void stickCentreAndFullTravelPassThrough()
    {
        QCOMPARE(outer(0, 0, 30), qMakePair((short)0, (short)0));
        // At or beyond full travel (square gate corners): unchanged
        QCOMPARE(outer(32767, 32767, 30), qMakePair((short)32767, (short)32767));
        QCOMPARE(outer(-32768, 0, 30), qMakePair((short)-32768, (short)0));
    }

    void stickClampsThePercentage()
    {
        // 80 % is clamped to 50 %
        QCOMPARE(outer(16384, 0, 80), qMakePair((short)32767, (short)0));
        QCOMPARE(outer(10000, 0, -10), qMakePair((short)10000, (short)0));
        QCOMPARE(GamepadDeadzone::clampStickOuter(51), 50);
        QCOMPARE(GamepadDeadzone::clampTrigger(31), 30);
    }

    void triggerOffIsRaw()
    {
        for (int v = 0; v <= 255; v++) {
            QCOMPARE((int)GamepadDeadzone::applyTrigger((unsigned char)v, 0), v);
        }
    }

    void triggerDeadzoneAndRescale()
    {
        // 10 %: edge 25 of 255
        QCOMPARE((int)GamepadDeadzone::applyTrigger(0, 10), 0);
        QCOMPARE((int)GamepadDeadzone::applyTrigger(25, 10), 0);
        QCOMPARE((int)GamepadDeadzone::applyTrigger(26, 10), 1);
        QCOMPARE((int)GamepadDeadzone::applyTrigger(255, 10), 255);
        QCOMPARE((int)GamepadDeadzone::applyTrigger(140, 10), 127);
        // Monotonic
        int last = 0;
        for (int v = 0; v <= 255; v++) {
            const int out = GamepadDeadzone::applyTrigger((unsigned char)v, 30);
            QVERIFY(out >= last);
            last = out;
        }
        QCOMPARE(last, 255);
    }
};

QTEST_GUILESS_MAIN(TestDeadzone)
#include "tst_deadzone.moc"
