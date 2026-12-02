#include "backend/capabilityselftest.h"

#include <QtTest>

#include <Limelight.h>

// Only NvHTTP::startApp() (never called here) needs moonlight-common-c.
extern "C" const char* LiGetLaunchUrlQueryParameters(void)
{
    return "";
}

class TestCapability : public QObject
{
    Q_OBJECT
private slots:
    void sharedVectors()
    {
        QCOMPARE(CapabilitySelfTest::run(), 0);
    }
};

QTEST_GUILESS_MAIN(TestCapability)
#include "tst_capability.moc"
