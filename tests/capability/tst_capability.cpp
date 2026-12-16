#include "backend/capabilityselftest.h"

#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <Limelight.h>

// Only NvHTTP::startApp() and IdentityManager's credential generation (both never
// called here: no request is made) need moonlight-common-c.
extern "C" const char* LiGetLaunchUrlQueryParameters(void)
{
    return "";
}

extern "C" PCLIENT_KEYPAIR LiGenerateClientKeyPair(const CLIENT_KEYPAIR_CONFIG*)
{
    return nullptr;
}

extern "C" void LiFreeClientKeyPair(PCLIENT_KEYPAIR)
{
}

class TestCapability : public QObject
{
    Q_OBJECT
    QTemporaryDir m_Dir;

private slots:
    // Hermetic: NvComputer/NvHTTP code paths may read QSettings (identity, compat
    // data); point them at a throwaway INI location, never the user's settings.
    void initTestCase()
    {
        QVERIFY(m_Dir.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("MoonlightUnitTests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_capability"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_Dir.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_Dir.path() + QStringLiteral("/system"));
        QVERIFY(QSettings().fileName().startsWith(m_Dir.path()));
    }

    void sharedVectors()
    {
        QCOMPARE(CapabilitySelfTest::run(), 0);
    }
};

QTEST_GUILESS_MAIN(TestCapability)
#include "tst_capability.moc"
