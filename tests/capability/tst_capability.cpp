#include "backend/capabilityselftest.h"
#include "gui/onlinecomputerentries.h"

#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <Limelight.h>

// These offline capability vectors never start a stream, generate credentials
// or verify a peer certificate. Keep those common-c entry points inert.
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

extern "C" int LiComputeServerIdentityFromCert(const char*, const char*, uint16_t, PSERVER_IDENTITY* identity)
{
    *identity = nullptr;
    return LI_SID_FAILED;
}

extern "C" void LiFreeServerIdentity(PSERVER_IDENTITY)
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

    void startupLibraryRequiresAuthenticatedOnlinePairing()
    {
        NvComputer host;
        host.state = NvComputer::CS_UNKNOWN;
        host.pairState = NvComputer::PS_PAIRED;
        host.isSupportedServerVersion = true;
        host.serverId = QStringLiteral("ca-test");
        QVERIFY(!canOpenStartupLibrary(host));
        host.state = NvComputer::CS_ONLINE;
        QVERIFY(canOpenStartupLibrary(host));
        host.pairState = NvComputer::PS_NOT_PAIRED;
        QVERIFY(!canOpenStartupLibrary(host));
        host.pairState = NvComputer::PS_PAIRED;
        host.serverId = QStringLiteral("spki-test");
        QVERIFY(!canOpenStartupLibrary(host));
    }

    void sharedVectors()
    {
        QCOMPARE(CapabilitySelfTest::run(), 0);
    }
};

QTEST_GUILESS_MAIN(TestCapability)
#include "tst_capability.moc"
