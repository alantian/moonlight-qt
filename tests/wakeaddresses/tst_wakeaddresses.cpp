// WakeAddresses: the MACs typed under "Other Wake Addresses" and the packets sent to them.
// Same vectors as Android's WakeAddressesTest and iOS's WakeAddressesTests.
#include "wakeaddresses.h"

#include <QtTest>

static QByteArray mac(const char* hex)
{
    return QByteArray::fromHex(hex);
}

class TestWakeAddresses : public QObject
{
    Q_OBJECT

private slots:
    void readsEveryUsualFormOnce()
    {
        QVector<QByteArray> macs;
        QVERIFY(WakeAddresses::parse(" 00:11:22:33:44:55\n0A-1B-2C-3D-4E-5F, AABBCCDDEEFF;00-11-22-33-44-55 ", &macs));
        QCOMPARE(macs, (QVector<QByteArray>{mac("001122334455"), mac("0a1b2c3d4e5f"), mac("aabbccddeeff")}));
        QCOMPARE(WakeAddresses::format(macs, ", "), QStringLiteral("00:11:22:33:44:55, 0a:1b:2c:3d:4e:5f, aa:bb:cc:dd:ee:ff"));
    }

    void emptyTextClearsTheList()
    {
        QVector<QByteArray> macs{mac("001122334455")};
        QVERIFY(WakeAddresses::parse("  \n ", &macs));
        QVERIFY(macs.isEmpty());
        QVERIFY(WakeAddresses::parse("", &macs));
        QVERIFY(macs.isEmpty());
    }

    void refusesWhatIsNotAMac_data()
    {
        QTest::addColumn<QString>("text");
        QTest::newRow("short") << "00:11:22:33:44";
        QTest::newRow("mixed separators") << "00:11-22:33:44:55";
        QTest::newRow("all zero") << "00:00:00:00:00:00";
        QTest::newRow("all zero bare") << "000000000000";
        QTest::newRow("words") << "the PC";
        QTest::newRow("not hex") << "00:11:22:33:44:5g";
        QTest::newRow("one bad of two") << "00:11:22:33:44:55 01:02";
        QTest::newRow("dots") << "0011.2233.4455";
    }

    void refusesWhatIsNotAMac()
    {
        QFETCH(QString, text);
        QVector<QByteArray> macs{mac("001122334455")};
        QVERIFY(!WakeAddresses::parse(text, &macs));
        // Left untouched on failure
        QCOMPARE(macs, (QVector<QByteArray>{mac("001122334455")}));
    }

    void atMostEight()
    {
        QStringList eight, nine;
        for (int i = 0; i < WakeAddresses::kMaxMacs + 1; i++) {
            const QString entry = QStringLiteral("02:00:00:00:00:0%1").arg(i);
            if (i < WakeAddresses::kMaxMacs) eight.append(entry);
            nine.append(entry);
        }
        QVector<QByteArray> macs;
        QVERIFY(WakeAddresses::parse(eight.join('\n'), &macs));
        QCOMPARE(macs.size(), WakeAddresses::kMaxMacs);
        QVERIFY(!WakeAddresses::parse(nine.join('\n'), &macs));
        // A repeat does not count towards the limit
        QVERIFY(WakeAddresses::parse(eight.join('\n') + "\n" + eight.first(), &macs));
    }

    void settingsRoundTripSkipsBadEntries()
    {
        const QVector<QByteArray> macs{mac("0a0027000005"), mac("027c16b4134f")};
        const QStringList stored = WakeAddresses::toStringList(macs);
        QCOMPARE(stored, (QStringList{"0a:00:27:00:00:05", "02:7c:16:b4:13:4f"}));
        QCOMPARE(WakeAddresses::fromStringList(stored), macs);
        QCOMPARE(WakeAddresses::fromStringList({"junk", "0A-00-27-00-00-05", "0a:00:27:00:00:05", "a b"}),
                 (QVector<QByteArray>{mac("0a0027000005")}));
        QVERIFY(WakeAddresses::fromStringList({}).isEmpty());
    }

    void wakesTheHostMacFirstThenTheUsersOnce()
    {
        const QByteArray host = mac("02e04c680001");
        QCOMPARE(WakeAddresses::allMacs(host, {}), (QVector<QByteArray>{host}));
        QCOMPARE(WakeAddresses::allMacs(QByteArray(), {mac("0a0027000005")}),
                 (QVector<QByteArray>{mac("0a0027000005")}));
        QCOMPARE(WakeAddresses::allMacs(host, {mac("0a0027000005"), host}),
                 (QVector<QByteArray>{host, mac("0a0027000005")}));
        QVERIFY(WakeAddresses::allMacs(QByteArray(), {}).isEmpty());
    }

    void magicPacket()
    {
        const QByteArray packet = WakeAddresses::magicPacket(mac("001122334455"));
        QCOMPARE(packet.size(), 102);
        QCOMPARE(packet.left(6), QByteArray(6, '\xff'));
        for (int i = 0; i < 16; i++) {
            QCOMPARE(packet.mid(6 + i * 6, 6), mac("001122334455"));
        }
    }
};

QTEST_GUILESS_MAIN(TestWakeAddresses)
#include "tst_wakeaddresses.moc"
