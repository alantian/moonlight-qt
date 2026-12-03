// PenMath (app/streaming/input/penmath.h): Windows pen data -> protocol pen event fields.
#include "streaming/input/penmath.h"

#include <QtTest>

#include <cmath>

namespace {

// The host-side conversion (Sunshine/Vibeshine, Windows pen injection) that
// PenMath::tiltAndAzimuth() inverts.
void hostTiltXY(uint16_t rotation, uint8_t tilt, double& tiltX, double& tiltY)
{
    const double pi = 3.14159265358979323846;
    double rot = rotation * pi / 180.0;
    double t = tilt * pi / 180.0;
    double r = std::sin(t);
    double z = std::cos(t);
    tiltX = std::atan2(std::sin(-rot) * r, z) * 180.0 / pi;
    tiltY = std::atan2(std::cos(-rot) * r, z) * 180.0 / pi;
}

}

class TestPenMath : public QObject
{
    Q_OBJECT

private slots:
    void pressure()
    {
        QCOMPARE(PenMath::pressure(0), 0.0f);
        QCOMPARE(PenMath::pressure(512), 0.5f);
        QCOMPARE(PenMath::pressure(1024), 1.0f);
        QCOMPARE(PenMath::pressure(4096), 1.0f); // out-of-spec drivers are clamped
    }

    void uprightPen()
    {
        uint8_t tilt;
        uint16_t rotation;
        PenMath::tiltAndAzimuth(0, 0, tilt, rotation);
        QCOMPARE(tilt, (uint8_t)0);
        QVERIFY(rotation < 360);
    }

    void axisTilts_data()
    {
        QTest::addColumn<int>("tiltX");
        QTest::addColumn<int>("tiltY");
        QTest::addColumn<int>("tilt");
        QTest::addColumn<int>("rotation");
        // Host: tiltY = tilt at azimuth 0, tiltX = -tilt at azimuth 90
        QTest::newRow("+y") << 0 << 30 << 30 << 0;
        QTest::newRow("-x") << -30 << 0 << 30 << 90;
        QTest::newRow("-y") << 0 << -30 << 30 << 180;
        QTest::newRow("+x") << 30 << 0 << 30 << 270;
        QTest::newRow("flat") << 90 << 0 << 90 << 270;
    }

    void axisTilts()
    {
        QFETCH(int, tiltX);
        QFETCH(int, tiltY);
        QFETCH(int, tilt);
        QFETCH(int, rotation);
        uint8_t t;
        uint16_t r;
        PenMath::tiltAndAzimuth(tiltX, tiltY, t, r);
        QCOMPARE((int)t, tilt);
        QCOMPARE((int)r, rotation);
    }

    // What the host reconstructs from our tilt/azimuth matches the Windows tilt we read. Up to
    // 60 degrees per axis (real pens: ~60 at most); near the horizon the whole-degree wire
    // values amplify the error (still in range, checked below).
    void roundTripThroughHost()
    {
        for (int tx = -60; tx <= 60; tx += 5) {
            for (int ty = -60; ty <= 60; ty += 5) {
                uint8_t tilt;
                uint16_t rotation;
                PenMath::tiltAndAzimuth(tx, ty, tilt, rotation);
                QVERIFY(tilt <= 90);
                QVERIFY(rotation < 360);
                double hx, hy;
                hostTiltXY(rotation, tilt, hx, hy);
                // Whole-degree rounding of tilt and azimuth on the wire
                if (std::fabs(hx - tx) > 1.0 || std::fabs(hy - ty) > 1.0) {
                    QFAIL(qPrintable(QStringLiteral("tilt (%1, %2) came back as (%3, %4)")
                                         .arg(tx).arg(ty).arg(hx).arg(hy)));
                }
            }
        }
    }

    void extremeTiltsStayInRange()
    {
        for (int tx = -90; tx <= 90; tx += 10) {
            for (int ty = -90; ty <= 90; ty += 10) {
                uint8_t tilt;
                uint16_t rotation;
                PenMath::tiltAndAzimuth(tx, ty, tilt, rotation);
                QVERIFY(tilt <= 90);
                QVERIFY(rotation < 360);
            }
        }
    }

    void eventType()
    {
        // The newest sample of WM_POINTERLEAVE always ends the hover
        QCOMPARE(PenMath::eventType(true, false, false, true, true), (uint8_t)LI_TOUCH_EVENT_HOVER_LEAVE);
        QCOMPARE(PenMath::eventType(false, true, false, true, true), (uint8_t)LI_TOUCH_EVENT_DOWN);
        QCOMPARE(PenMath::eventType(false, false, true, false, true), (uint8_t)LI_TOUCH_EVENT_UP);
        QCOMPARE(PenMath::eventType(false, false, false, true, true), (uint8_t)LI_TOUCH_EVENT_MOVE);
        QCOMPARE(PenMath::eventType(false, false, false, false, true), (uint8_t)LI_TOUCH_EVENT_HOVER);
        QCOMPARE(PenMath::eventType(false, false, false, false, false), (uint8_t)LI_TOUCH_EVENT_HOVER_LEAVE);
    }

    void penSignature()
    {
        QVERIFY(PenMath::isPenSignature(0xFF515700));
        QVERIFY(PenMath::isPenSignature(0xFF515701));      // low bits: the pointer's cursor id
        QVERIFY(!PenMath::isPenSignature(0xFF515780));     // bit 7: touch, not pen
        QVERIFY(!PenMath::isPenSignature(0));              // a real mouse
        QVERIFY(!PenMath::isPenSignature(0x12345600));
    }
};

QTEST_GUILESS_MAIN(TestPenMath)
#include "tst_penmath.moc"
