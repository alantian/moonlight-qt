// GamepadGrace: which slot an arriving pad gets while another pad's removal is deferred, the
// identity match of a returning pad, and the timer payload.
#include "streaming/input/gamepadgrace.h"

#include <QtTest>

class TestGamepadGrace : public QObject
{
    Q_OBJECT

private slots:
    void packRoundTrip()
    {
        for (int index : {0, 1, 7, 15}) {
            for (uint32_t gen : {0u, 1u, 0xFFFFFEu, 0xFFFFFFu, 0x1000000u, 0x1000005u}) {
                int i = -1;
                uint32_t g = 0;
                GamepadGrace::unpack(GamepadGrace::pack(index, gen), i, g);
                QCOMPARE(i, index);
                QCOMPARE(g, gen & GamepadGrace::k_GenerationMask);
            }
        }
    }

    void chooseSlotStock()
    {
        // No pending slot: the lowest free one, as before
        bool free[4] = {false, true, false, true};
        bool pending[4] = {};
        QCOMPARE(GamepadGrace::chooseSlot(free, pending, nullptr, 4), 1);
        bool none[4] = {};
        QCOMPARE(GamepadGrace::chooseSlot(none, pending, nullptr, 4), -1);
    }

    void chooseSlotReturning()
    {
        // Pad 0 went (pending), pad 2 went (pending), slot 3 free: pad 2 comes back to slot 2
        bool free[4] = {true, false, true, true};
        bool pending[4] = {true, false, true, false};
        bool returning[4] = {false, false, true, false};
        QCOMPARE(GamepadGrace::chooseSlot(free, pending, returning, 4), 2);
    }

    void chooseSlotOtherPadAvoidsPending()
    {
        // Another pad arrives while pad 0's removal is deferred: it doesn't take pad 0's place
        bool free[4] = {true, false, true, true};
        bool pending[4] = {true, false, false, false};
        bool returning[4] = {};
        QCOMPARE(GamepadGrace::chooseSlot(free, pending, returning, 4), 2);
    }

    void chooseSlotOnlyPendingLeft()
    {
        // Every free slot waits for its pad: the lowest is taken (its removal finished first)
        bool free[3] = {false, true, true};
        bool pending[3] = {false, true, true};
        bool returning[3] = {};
        QCOMPARE(GamepadGrace::chooseSlot(free, pending, returning, 3), 1);
    }

    void chooseSlotReturningIgnoredUnlessPending()
    {
        bool free[2] = {true, true};
        bool pending[2] = {false, false};
        bool returning[2] = {false, true};
        QCOMPARE(GamepadGrace::chooseSlot(free, pending, returning, 2), 0);
    }

    void sameDevice()
    {
        GamepadGrace::GoneDevice d;
        GamepadGrace::setGoneDevice(d, "030000004c050000e60c000000000000", "aa:bb");
        QVERIFY(GamepadGrace::sameDevice(d, "030000004c050000e60c000000000000", "aa:bb"));
        QVERIFY(GamepadGrace::sameDevice(d, "030000004c050000e60c000000000000", ""));
        QVERIFY(GamepadGrace::sameDevice(d, "030000004c050000e60c000000000000", nullptr));
        QVERIFY(!GamepadGrace::sameDevice(d, "030000004c050000e60c000000000000", "cc:dd"));
        QVERIFY(!GamepadGrace::sameDevice(d, "030000005e0400000b0b000000000000", "aa:bb"));
        QVERIFY(!GamepadGrace::sameDevice(d, nullptr, "aa:bb"));

        GamepadGrace::GoneDevice noSerial;
        GamepadGrace::setGoneDevice(noSerial, "030000004c050000e60c000000000000", nullptr);
        QVERIFY(GamepadGrace::sameDevice(noSerial, "030000004c050000e60c000000000000", "aa:bb"));

        // A serial longer than the buffer is cut, not overrun
        GamepadGrace::GoneDevice longSerial;
        const QByteArray tooLong(200, 'x');
        GamepadGrace::setGoneDevice(longSerial, "g", tooLong.constData());
        QCOMPARE(qstrlen(longSerial.serial), (uint)sizeof(longSerial.serial) - 1);

        GamepadGrace::GoneDevice empty;
        GamepadGrace::setGoneDevice(empty, nullptr, nullptr);
        QVERIFY(!GamepadGrace::sameDevice(empty, "", nullptr));
    }
};

QTEST_GUILESS_MAIN(TestGamepadGrace)
#include "tst_gamepadgrace.moc"
