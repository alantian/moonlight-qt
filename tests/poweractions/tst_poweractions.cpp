// PowerActions: which /power-actions/v1 discovery answers grant a sleep token, and which
// ones Quit and Sleep may wait out (granted but still busy right after the quit).
#include "poweractions.h"
#include "../../app/diagnostics/httpredaction.h"

#include <QtTest>

static QString discovery(const QString& available, const QString& allowed = "1",
                         const QString& token = QString(64, QLatin1Char('a')))
{
    return QStringLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><root status_code=\"200\">"
                          "<PowerActionVersion>1</PowerActionVersion><SleepSupported>1</SleepSupported>"
                          "<SleepAllowed>%1</SleepAllowed><SleepAvailable>%2</SleepAvailable>"
                          "<SleepActiveSessionPolicy>idle-only</SleepActiveSessionPolicy>"
                          "<SleepToken>%3</SleepToken></root>").arg(allowed, available, token);
}

// QVERIFY_THROWS_EXCEPTION needs Qt 6.3; the suite also builds on older Qt
static bool tokenRefused(const QString& xml)
{
    try {
        PowerActions::confirmedToken(xml);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

class TestPowerActions : public QObject
{
    Q_OBJECT

private slots:
    void redactSleepTokens()
    {
        QString text = discovery("1", "1", "TEST_SECRET") +
                       "?token=TEST_SECRET&rikey=TEST_SECRET&appid=42 "
                       "<sleeptoken><![CDATA[TEST_SECRET]]></sleeptoken>"
                       "<SleepToken>TEST_SECRET";
        redactHttpSecrets(text);
        QVERIFY(!text.contains("TEST_SECRET"));
        QVERIFY(text.contains("<SleepToken>REDACTED</SleepToken>"));
        QVERIFY(text.contains("&appid=42"));
    }

    void availableHostYieldsToken()
    {
        QCOMPARE(PowerActions::confirmedToken(discovery("1")), QString(64, QLatin1Char('a')));
        QVERIFY(!PowerActions::grantedButBusy(discovery("1")));
    }

    void busyHostIsWaitableButHasNoToken()
    {
        // An app retained for Resume or a session still tearing down
        QVERIFY(PowerActions::grantedButBusy(discovery("0")));
        QVERIFY(tokenRefused(discovery("0")));
    }

    void refusalsAreNotWaitedFor()
    {
        // No grant: waiting cannot help
        QVERIFY(!PowerActions::grantedButBusy(discovery("0", "0")));
        // Error status, malformed and empty documents
        QVERIFY(!PowerActions::grantedButBusy(QString(discovery("0")).replace("status_code=\"200\"", "status_code=\"409\"")));
        QVERIFY(!PowerActions::grantedButBusy("<root"));
        QVERIFY(!PowerActions::grantedButBusy(QString()));
    }

    void badTokenIsRejected()
    {
        QVERIFY(tokenRefused(discovery("1", "1", "abc")));
    }

    void acceptance()
    {
        QVERIFY(PowerActions::accepted("<root status_code=\"202\"><SleepAccepted>1</SleepAccepted></root>"));
        QVERIFY(!PowerActions::accepted("<root status_code=\"200\"><SleepAccepted>1</SleepAccepted></root>"));
    }
};

QTEST_GUILESS_MAIN(TestPowerActions)
#include "tst_poweractions.moc"
