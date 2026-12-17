// AxisFold::countFoldable(): how many queued axis events handleControllerAxisEvent() folds into
// one gamepad update without sending a later report ahead of an earlier button.
#include "streaming/input/axisfold.h"

#include <QtTest>

using AxisFold::Kind;
using AxisFold::QueuedEvent;

static const QueuedEvent a3 { Kind::ControllerAxis, 3 };
static const QueuedEvent a4 { Kind::ControllerAxis, 4 };
static const QueuedEvent joy { Kind::RawJoystickInput, -1 };
static const QueuedEvent other { Kind::Other, -1 };

class TestAxisFold : public QObject
{
    Q_OBJECT

private slots:
    void emptyQueue()
    {
        QCOMPARE(AxisFold::countFoldable(nullptr, 0, 3), 0);
    }

    void sameGamepadAxes()
    {
        const QueuedEvent q[] = { a3, a3, a3 };
        QCOMPARE(AxisFold::countFoldable(q, 3, 3), 3);
    }

    void stopsAtButton()
    {
        // A button between two reports: the later axis must not go out ahead of it
        // (upstream peeked by type and folded it)
        const QueuedEvent q[] = { a3, other, a3, a3 };
        QCOMPARE(AxisFold::countFoldable(q, 4, 3), 1);
        const QueuedEvent head[] = { other, a3 };
        QCOMPARE(AxisFold::countFoldable(head, 2, 3), 0);
    }

    void stopsAtOtherGamepad()
    {
        const QueuedEvent q[] = { a3, a4, a3 };
        QCOMPARE(AxisFold::countFoldable(q, 3, 3), 1);
        const QueuedEvent head[] = { a4, a3 };
        QCOMPARE(AxisFold::countFoldable(head, 2, 3), 0);
    }

    void skipsRawJoystickEvents()
    {
        // sdl2-compat order: each gamepad axis event, then the joystick event it came from
        const QueuedEvent q[] = { joy, a3, joy, a3, joy };
        QCOMPARE(AxisFold::countFoldable(q, 5, 3), 2);
        const QueuedEvent withButton[] = { joy, a3, joy, other, a3, joy };
        QCOMPARE(AxisFold::countFoldable(withButton, 6, 3), 1);
        const QueuedEvent onlyJoy[] = { joy, joy };
        QCOMPARE(AxisFold::countFoldable(onlyJoy, 2, 3), 0);
    }

    void respectsCount()
    {
        const QueuedEvent q[] = { a3, a3, a3 };
        QCOMPARE(AxisFold::countFoldable(q, 2, 3), 2);
    }
};

QTEST_GUILESS_MAIN(TestAxisFold)
#include "tst_axisfold.moc"
