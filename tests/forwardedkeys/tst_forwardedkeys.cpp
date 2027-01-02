#include "streaming/input/forwardedkeys.h"

#include <QtTest>

class TestForwardedKeys : public QObject
{
    Q_OBJECT

private slots:
    void captureChanges()
    {
        QSet<uint32_t> down;
        const uint32_t mute = 0x1080AD;
        QVERIFY(!ForwardedKeys::update(down, mute, true, true, false));
        QVERIFY(!ForwardedKeys::update(down, mute, false, true, true));
        QVERIFY(down.isEmpty());

        QVERIFY(ForwardedKeys::update(down, mute, true, true, true));
        QVERIFY(down.contains(mute));
        QVERIFY(!ForwardedKeys::update(down, mute, true, true, true));
        QVERIFY(ForwardedKeys::update(down, mute, false, true, false));
        QVERIFY(down.isEmpty());
        QVERIFY(!ForwardedKeys::update(down, mute, false, true, false));
    }

    void focusLoss()
    {
        QSet<uint32_t> down;
        const uint32_t play = 0x1080B3;
        QVERIFY(ForwardedKeys::update(down, play, true, true, true));
        down.clear(); // raiseAllKeys() already sent the release
        QVERIFY(!ForwardedKeys::update(down, play, false, true, true));
    }

    void ordinaryKeysKeepTheirExistingBehavior()
    {
        QSet<uint32_t> down;
        const uint32_t remapped = 0x1080AF;
        QVERIFY(ForwardedKeys::update(down, remapped, true, false, false));
        QVERIFY(ForwardedKeys::update(down, remapped, false, false, false));
        QVERIFY(ForwardedKeys::update(down, remapped, false, false, false));
        QVERIFY(down.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestForwardedKeys)
#include "tst_forwardedkeys.moc"
