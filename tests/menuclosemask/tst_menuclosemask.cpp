#include <QtTest>

#include "streaming/input/menuclosemask.h"

// Button flags as in Limelight.h (values only matter for distinctness here)
static const int A = 0x1000;
static const int B = 0x2000;
static const int BACK = 0x0020;
static const int LB = 0x0100;
static const int RB = 0x0200;

class TestMenuCloseMask : public QObject
{
    Q_OBJECT

private slots:
    // A closes the menu; a stick move while A is still down sends no A, its release sends nothing new
    void closingButtonStaysOffUntilReleased()
    {
        int mask = MenuCloseMask::onMenuClosed(A);
        QCOMPARE(MenuCloseMask::visible(A, mask), 0);
        QCOMPARE(MenuCloseMask::visible(A, mask), 0);   // still held: still masked
        MenuCloseMask::onButtonEvent(mask, A);
        QCOMPARE(mask, 0);
        QCOMPARE(MenuCloseMask::visible(0, mask), 0);
        // Pressed again: reaches the host
        QCOMPARE(MenuCloseMask::visible(A, mask), A);
    }

    // The close combo: released one by one, no partial combo reaches the host; a new button does
    void comboReleasedPiecewise()
    {
        const int combo = BACK | LB | RB | A;
        int mask = MenuCloseMask::onMenuClosed(combo);
        QCOMPARE(MenuCloseMask::visible(combo, mask), 0);
        MenuCloseMask::onButtonEvent(mask, A);
        QCOMPARE(MenuCloseMask::visible(BACK | LB | RB, mask), 0);
        QCOMPARE(MenuCloseMask::visible(BACK | LB | RB | B, mask), B);
        MenuCloseMask::onButtonEvent(mask, LB);
        QCOMPARE(MenuCloseMask::visible(BACK | RB | B, mask), B);
        QCOMPARE(mask, BACK | RB);
    }

    // A release that never went through onButtonEvent() (Steam resync takes the state as is) still
    // unmasks the button: visible() prunes by the held set
    void releaseSeenOnlyAsStateUnmasks()
    {
        int mask = MenuCloseMask::onMenuClosed(A | B);
        QCOMPARE(MenuCloseMask::visible(B, mask), 0);   // A let go before the resync
        QCOMPARE(mask, B);
        QCOMPARE(MenuCloseMask::visible(A | B, mask), A);   // A pressed again: sent
    }

    // A press of a masked button means its release was missed: sent as a new press
    void pressAfterMissedRelease()
    {
        int mask = MenuCloseMask::onMenuClosed(A);
        MenuCloseMask::onButtonEvent(mask, A);
        QCOMPARE(MenuCloseMask::visible(A, mask), A);
    }

    // Nothing held at close: nothing masked
    void nothingHeld()
    {
        int mask = MenuCloseMask::onMenuClosed(0);
        QCOMPARE(MenuCloseMask::visible(A | LB, mask), A | LB);
    }
};

QTEST_GUILESS_MAIN(TestMenuCloseMask)
#include "tst_menuclosemask.moc"
