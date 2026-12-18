// NetworkGrace: which stored values are accepted, the value handed to moonlight-common-c, and when
// the termination error mentions that the wait ran out.
#include "streaming/networkgrace.h"

#include <QtTest>

class TestNetworkGrace : public QObject
{
    Q_OBJECT

private slots:
    void normalize()
    {
        for (int choice : {0, 15, 20, 30, 60}) {
            QCOMPARE(NetworkGrace::normalizeSeconds(choice), choice);
        }
        // Anything else is Off
        for (int other : {-1, 1, 10, 14, 25, 45, 61, 120, 3600}) {
            QCOMPARE(NetworkGrace::normalizeSeconds(other), 0);
        }
    }

    void nativeMilliseconds()
    {
        // Off keeps common-c's default (0 = unchanged)
        QCOMPARE(NetworkGrace::nativeMilliseconds(0), 0);
        QCOMPARE(NetworkGrace::nativeMilliseconds(10), 0);
        QCOMPARE(NetworkGrace::nativeMilliseconds(15), 15000);
        QCOMPARE(NetworkGrace::nativeMilliseconds(20), 20000);
        QCOMPARE(NetworkGrace::nativeMilliseconds(30), 30000);
        QCOMPARE(NetworkGrace::nativeMilliseconds(60), 60000);
    }

    void mayHaveGivenUp()
    {
        // Only a transport failure (-1) with the setting on
        QVERIFY(NetworkGrace::mayHaveGivenUp(30, -1));
        QVERIFY(NetworkGrace::mayHaveGivenUp(15, -1));
        QVERIFY(!NetworkGrace::mayHaveGivenUp(0, -1));
        QVERIFY(!NetworkGrace::mayHaveGivenUp(30, 0));
        QVERIFY(!NetworkGrace::mayHaveGivenUp(30, -100));
        QVERIFY(!NetworkGrace::mayHaveGivenUp(30, -102));
        QVERIFY(!NetworkGrace::mayHaveGivenUp(30, 10054));
    }
};

QTEST_GUILESS_MAIN(TestNetworkGrace)
#include "tst_networkgrace.moc"
