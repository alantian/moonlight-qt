// StreamingPreferences: one-time migrations and clamps applied by reload(), and
// the save()/reload() round trip, against a throwaway QSettings (INI files in a
// temporary directory; the user's real settings are never touched).
#include "settings/streamingpreferences.h"
#include "diagnostics/diagnosticcapture.h"
#include "utils.h"

#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

// reload() only asks the window system for the recommended full-screen mode,
// and the diagnostics export is never triggered here.
bool WMUtils::isRunningWayland() { return false; }
bool WMUtils::isGpuSlow() { return false; }
QString DiagnosticCapture::rootDirectory() { return QString(); }
QString DiagnosticCapture::exportLatest(const QString&, QString& error)
{
    error = QStringLiteral("unavailable in tests");
    return QString();
}

class TestStreamingPreferences : public QObject
{
    Q_OBJECT

    QTemporaryDir m_Dir;
    StreamingPreferences* m_Prefs = nullptr;

    // Replaces the stored settings with `values`, then reloads the preferences.
    StreamingPreferences* load(const QVariantMap& values)
    {
        {
            QSettings settings;
            settings.clear();
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                settings.setValue(it.key(), it.value());
            }
        }
        m_Prefs->reload();
        return m_Prefs;
    }

    static QVariant stored(const QString& key)
    {
        return QSettings().value(key);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_Dir.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("MoonlightUnitTests"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_streamingpreferences"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_Dir.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, m_Dir.path() + QStringLiteral("/system"));
        QVERIFY(QSettings().fileName().startsWith(m_Dir.path()));
        m_Prefs = StreamingPreferences::get();
        QVERIFY(m_Prefs);
    }

    void startupAndMouseOptions()
    {
        auto* p = load({});
        QVERIFY(!p->openLastPc);
        QVERIFY(!p->smoothGamepadMouse);
        p->openLastPc = true;
        p->smoothGamepadMouse = true;
        p->save();
        p->reload();
        QVERIFY(p->openLastPc);
        QVERIFY(p->smoothGamepadMouse);
    }

    void defaults()
    {
        StreamingPreferences* p = load({});
        QCOMPARE(p->width, 1920);
        QCOMPARE(p->height, 1080);
        QCOMPARE(p->fps, 60);
        QCOMPARE(p->bitrateKbps, StreamingPreferences::getDefaultBitrate(1920, 1080, 60, false));
        QCOMPARE(p->bitrateKbps, 20000);
        QVERIFY(p->autoAdjustBitrate);
        QVERIFY(!p->unlockBitrate);
        QVERIFY(!p->dualSenseHaptics);
        QVERIFY(!p->stylusAsPen);  // opt-in native pen input (Windows)
        QVERIFY(!p->fractionalVsync);  // opt-in even cadence at 2-4x refresh
        QCOMPARE(p->virtualDisplayScale, 100);
        QCOMPARE(p->videoCodecConfig, StreamingPreferences::VCC_AUTO);
        QCOMPARE(p->networkDropGrace, 0);  // Wait through network dropouts: Off
    }

    // "Stick outer dead zone" / "Trigger dead zone": off (0) unless set, clamped to 0-50 / 0-30
    void deadzonesStored()
    {
        StreamingPreferences* p = load({});
        QCOMPARE(p->stickOuterDeadzone, 0);
        QCOMPARE(p->triggerDeadzone, 0);
        p = load({{"stickouterdeadzone", 20}, {"triggerdeadzone", 10}});
        QCOMPARE(p->stickOuterDeadzone, 20);
        QCOMPARE(p->triggerDeadzone, 10);
        p = load({{"stickouterdeadzone", 80}, {"triggerdeadzone", -5}});
        QCOMPARE(p->stickOuterDeadzone, 50);
        QCOMPARE(p->triggerDeadzone, 0);
        p = load({{"stickouterdeadzone", 15}, {"triggerdeadzone", 31}});
        QCOMPARE(p->triggerDeadzone, 30);
        p->save();
        QCOMPARE(stored(QStringLiteral("stickouterdeadzone")).toInt(), 15);
        QCOMPARE(stored(QStringLiteral("triggerdeadzone")).toInt(), 30);
    }

    // Revision 1 made "DualSense waveform haptics" default off. save() writes every key, so a
    // stored true from before may be the old default: it is reset once, later choices stick.
    void hapticsRevision_data()
    {
        QTest::addColumn<QVariantMap>("stored");
        QTest::addColumn<bool>("expected");
        QTest::newRow("no revision, stored on -> reset off")
            << QVariantMap{{"dualsensehaptics", true}} << false;
        QTest::newRow("revision 0, stored on -> reset off")
            << QVariantMap{{"dualsensehaptics", true}, {"dualsensehapticsrevision", 0}} << false;
        QTest::newRow("revision 1, stored on -> kept")
            << QVariantMap{{"dualsensehaptics", true}, {"dualsensehapticsrevision", 1}} << true;
        QTest::newRow("revision 1, stored off -> kept")
            << QVariantMap{{"dualsensehaptics", false}, {"dualsensehapticsrevision", 1}} << false;
        QTest::newRow("fresh install -> off") << QVariantMap{} << false;
    }
    void hapticsRevision()
    {
        QFETCH(QVariantMap, stored);
        QFETCH(bool, expected);
        StreamingPreferences* p = load(stored);
        QCOMPARE(p->dualSenseHaptics, expected);
        // The migration is recorded at once, so it runs only one time
        QCOMPARE(this->stored(QStringLiteral("dualsensehapticsrevision")).toInt(), 1);
    }
    void hapticsChoiceAfterResetSticks()
    {
        StreamingPreferences* p = load({{"dualsensehaptics", true}});
        QVERIFY(!p->dualSenseHaptics);
        p->dualSenseHaptics = true;    // the user turns it on again
        p->save();
        p->reload();
        QVERIFY(p->dualSenseHaptics);
        p->reload();
        QVERIFY(p->dualSenseHaptics);
    }

    // A PyroWave bitrate stored by the automatic default before that default had its
    // 200 Mbps floor is raised; a bitrate the user chose (automatic off) stays.
    void pyroWaveDefaultFloor_data()
    {
        QTest::addColumn<int>("codec");
        QTest::addColumn<bool>("autoAdjust");
        QTest::addColumn<int>("bitrate");
        QTest::addColumn<int>("expected");
        const int pw = StreamingPreferences::VCC_FORCE_PYROWAVE;
        // An automatic PyroWave bitrate follows the current default (1080p60
        // 4:2:0 SDR: 220 Mbps image -> 285 Mbps total wire budget).
        QTest::newRow("pyrowave, auto, below floor") << pw << true << 100000 << 285000;
        QTest::newRow("pyrowave, auto, tiny") << pw << true << 500 << 285000;
        QTest::newRow("pyrowave, auto, old image default") << pw << true << 220000 << 285000;
        QTest::newRow("pyrowave, auto, above default") << pw << true << 450000 << 285000;
        QTest::newRow("pyrowave, manual, above default") << pw << false << 450000 << 450000;
        QTest::newRow("pyrowave, manual, below floor") << pw << false << 100000 << 100000;
        QTest::newRow("h264, auto, low") << int(StreamingPreferences::VCC_FORCE_H264) << true << 20000 << 20000;
        QTest::newRow("auto codec, auto, low") << int(StreamingPreferences::VCC_AUTO) << true << 20000 << 20000;
    }
    void pyroWaveDefaultFloor()
    {
        QFETCH(int, codec);
        QFETCH(bool, autoAdjust);
        QFETCH(int, bitrate);
        QFETCH(int, expected);
        StreamingPreferences* p = load({{"videocfg", codec}, {"autoadjustbitrate", autoAdjust}, {"bitrate", bitrate}});
        QCOMPARE(p->bitrateKbps, expected);
        QCOMPARE(p->autoAdjustBitrate, autoAdjust);
        QCOMPARE(int(p->videoCodecConfig), codec);
    }
    // Total wire budget, matching the table in Vibeshine canary
    // docs/pyrowave-protocol.md "Rate control" (1392-byte packets, 20% critical FEC).
    void pyroWaveDefaultIsWireBudget_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<int>("fps");
        QTest::addColumn<bool>("yuv444");
        QTest::addColumn<bool>("hdr");
        QTest::addColumn<int>("expected");
        QTest::newRow("1080p60 4:2:0 SDR") << 1920 << 1080 << 60 << false << false << 285000;
        QTest::newRow("1440p60 4:2:0 SDR") << 2560 << 1440 << 60 << false << false << 360000;
        QTest::newRow("4K60 4:2:0 SDR") << 3840 << 2160 << 60 << false << false << 365000;
        QTest::newRow("4K116 4:4:4 HDR") << 3840 << 2160 << 116 << true << true << 880000;
        QTest::newRow("4K120 4:4:4 HDR") << 3840 << 2160 << 120 << true << true << 910000;
    }
    void pyroWaveDefaultIsWireBudget()
    {
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(int, fps);
        QFETCH(bool, yuv444);
        QFETCH(bool, hdr);
        QFETCH(int, expected);
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(width, height, fps, yuv444, hdr), expected);
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(width, height, fps, yuv444, hdr,
                                                                 pyrowave::bandwidth::transport_t {}), expected);
    }
    // The launch-time default follows the host's FEC budget and the route's packet size.
    void pyroWaveDefaultFollowsTransport()
    {
        pyrowave::bandwidth::transport_t remote;
        remote.packetsize = 1024;
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(1920, 1080, 60, false, false, remote), 290000);
        pyrowave::bandwidth::transport_t noFec;
        noFec.critical_fec_percentage = 0;
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(1920, 1080, 60, false, false, noFec), 255000);
        pyrowave::bandwidth::transport_t maxFec;
        maxFec.critical_fec_percentage = 255;
        QVERIFY(StreamingPreferences::getDefaultPyroWaveBitrate(1920, 1080, 60, false, false, maxFec) > 285000);
        // Never above the 3000 Mbps PyroWave maximum.
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(3840, 2160, 500, true, true, maxFec), 3000000);
    }
    void pyroWaveDefaultBitrateHasFloor()
    {
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(640, 360, 30, false, false), 200000);
        QVERIFY(StreamingPreferences::getDefaultPyroWaveBitrate(3840, 2160, 120, true, true) >= 200000);
        QCOMPARE(StreamingPreferences::getDefaultPyroWaveBitrate(3840, 2160, 120, true, true) % 5000, 0);
    }

    // Host display scale: 50-300 % in 25 % steps; anything else falls back to 100 %.
    void displayScaleClamp_data()
    {
        QTest::addColumn<QVariant>("stored");
        QTest::addColumn<int>("expected");
        QTest::newRow("unset") << QVariant() << 100;
        QTest::newRow("50") << QVariant(50) << 50;
        QTest::newRow("75") << QVariant(75) << 75;
        QTest::newRow("125") << QVariant(125) << 125;
        QTest::newRow("300") << QVariant(300) << 300;
        QTest::newRow("below range") << QVariant(25) << 100;
        QTest::newRow("just below") << QVariant(49) << 100;
        QTest::newRow("above range") << QVariant(325) << 100;
        QTest::newRow("off step") << QVariant(110) << 100;
        QTest::newRow("zero") << QVariant(0) << 100;
        QTest::newRow("negative") << QVariant(-100) << 100;
        QTest::newRow("garbage") << QVariant(QStringLiteral("big")) << 100;
    }
    void displayScaleClamp()
    {
        QFETCH(QVariant, stored);
        QFETCH(int, expected);
        QVariantMap values;
        if (stored.isValid()) {
            values.insert(QStringLiteral("virtualdisplayscale"), stored);
        }
        QCOMPARE(load(values)->virtualDisplayScale, expected);
    }

    // Wait through network dropouts: Off / 15 / 20 / 30 / 60 s; anything else is Off.
    void networkDropGraceStored_data()
    {
        QTest::addColumn<QVariant>("stored");
        QTest::addColumn<int>("expected");
        QTest::newRow("unset") << QVariant() << 0;
        QTest::newRow("15") << QVariant(15) << 15;
        QTest::newRow("20") << QVariant(20) << 20;
        QTest::newRow("30") << QVariant(30) << 30;
        QTest::newRow("60") << QVariant(60) << 60;
        QTest::newRow("not offered") << QVariant(45) << 0;
        QTest::newRow("negative") << QVariant(-30) << 0;
        QTest::newRow("garbage") << QVariant(QStringLiteral("long")) << 0;
    }
    void networkDropGraceStored()
    {
        QFETCH(QVariant, stored);
        QFETCH(int, expected);
        QVariantMap values;
        if (stored.isValid()) {
            values.insert(QStringLiteral("networkdropgrace"), stored);
        }
        QCOMPARE(load(values)->networkDropGrace, expected);
        m_Prefs->save();
        QCOMPARE(QSettings().value(QStringLiteral("networkdropgrace")).toInt(), expected);
    }

    // unlockbitrate is a superseded key kept for upstream merges: it never changes the
    // bitrate on load or save, set or not, on or off the slider's notches.
    void unlockBitrateNoOp_data()
    {
        QTest::addColumn<bool>("unlock");
        QTest::addColumn<int>("bitrate");
        QTest::newRow("unlocked, off-notch") << true << 22000;
        QTest::newRow("unlocked, above 500 Mbps") << true << 1500000;
        QTest::newRow("locked, above 150 Mbps") << false << 400000;
        QTest::newRow("locked, above 500 Mbps") << false << 2000000;
        QTest::newRow("locked, low") << false << 500;
    }
    void unlockBitrateNoOp()
    {
        QFETCH(bool, unlock);
        QFETCH(int, bitrate);
        StreamingPreferences* p = load({{"unlockbitrate", unlock}, {"bitrate", bitrate}, {"autoadjustbitrate", false}});
        QCOMPARE(p->unlockBitrate, unlock);
        QCOMPARE(p->bitrateKbps, bitrate);
        p->save();
        QCOMPARE(stored(QStringLiteral("bitrate")).toInt(), bitrate);
        QCOMPARE(stored(QStringLiteral("unlockbitrate")).toBool(), unlock);
        p->unlockBitrate = !unlock;
        p->save();
        p->reload();
        QCOMPARE(p->bitrateKbps, bitrate);
        QCOMPARE(p->unlockBitrate, !unlock);
    }

    // The deprecated "HEVC HDR" codec choice becomes Automatic + HDR.
    void hevcHdrDeprecated()
    {
        StreamingPreferences* p = load({{"videocfg", int(StreamingPreferences::VCC_FORCE_HEVC_HDR_DEPRECATED)}, {"hdr", false}});
        QCOMPARE(p->videoCodecConfig, StreamingPreferences::VCC_AUTO);
        QVERIFY(p->enableHdr);
    }

    // Retired PyroWave transport keys are dropped on load.
    void retiredPyroWaveKeysRemoved()
    {
        load({{"pyrowavecompression", true}, {"pyrowavehybrid", true}});
        QVERIFY(!QSettings().contains(QStringLiteral("pyrowavecompression")));
        QVERIFY(!QSettings().contains(QStringLiteral("pyrowavehybrid")));
    }

    // save() then reload() keeps what the user chose.
    void saveReloadRoundTrip()
    {
        StreamingPreferences* p = load({});
        p->width = 2560;
        p->height = 1440;
        p->fps = 120;
        p->bitrateKbps = 123000;
        p->autoAdjustBitrate = false;
        p->videoCodecConfig = StreamingPreferences::VCC_FORCE_PYROWAVE;
        p->virtualDisplayScale = 175;
        p->dualSenseHaptics = true;
        p->stylusAsPen = true;
        p->save();
        p->width = p->height = p->fps = p->bitrateKbps = p->virtualDisplayScale = 0;
        p->stylusAsPen = false;
        p->reload();
        QCOMPARE(p->width, 2560);
        QCOMPARE(p->height, 1440);
        QCOMPARE(p->fps, 120);
        QCOMPARE(p->bitrateKbps, 123000);    // manual PyroWave bitrate below the floor stays
        QVERIFY(!p->autoAdjustBitrate);
        QCOMPARE(p->videoCodecConfig, StreamingPreferences::VCC_FORCE_PYROWAVE);
        QCOMPARE(p->virtualDisplayScale, 175);
        QVERIFY(p->dualSenseHaptics);
        QVERIFY(p->stylusAsPen);
    }

    void pointerRegionLockModeStored_data()
    {
        QTest::addColumn<QVariant>("storedValue");
        QTest::addColumn<int>("expected");
        QTest::newRow("missing") << QVariant() << int(StreamingPreferences::PRL_AUTO);
        QTest::newRow("auto") << QVariant(0) << int(StreamingPreferences::PRL_AUTO);
        QTest::newRow("off") << QVariant(1) << int(StreamingPreferences::PRL_OFF);
        QTest::newRow("always") << QVariant(2) << int(StreamingPreferences::PRL_ALWAYS);
        QTest::newRow("out of range") << QVariant(3) << int(StreamingPreferences::PRL_AUTO);
        QTest::newRow("negative") << QVariant(-1) << int(StreamingPreferences::PRL_AUTO);
    }
    void pointerRegionLockModeStored()
    {
        QFETCH(QVariant, storedValue);
        QFETCH(int, expected);
        QVariantMap values;
        if (storedValue.isValid()) {
            values.insert(QStringLiteral("pointerregionlock"), storedValue);
        }
        StreamingPreferences* p = load(values);
        QCOMPARE(int(p->pointerRegionLockMode), expected);

        p->pointerRegionLockMode = StreamingPreferences::PRL_ALWAYS;
        p->save();
        QCOMPARE(stored(QStringLiteral("pointerregionlock")).toInt(), 2);
        p->reload();
        QCOMPARE(p->pointerRegionLockMode, StreamingPreferences::PRL_ALWAYS);
    }

    void shouldLockPointerRegion_data()
    {
        QTest::addColumn<bool>("absolute");
        QTest::addColumn<int>("mode");
        QTest::addColumn<bool>("fullscreenRule");
        QTest::addColumn<bool>("expected");
        const int A = StreamingPreferences::PRL_AUTO, O = StreamingPreferences::PRL_OFF,
                  W = StreamingPreferences::PRL_ALWAYS;
        QTest::newRow("abs auto rule on") << true << A << true << true;
        QTest::newRow("abs auto rule off") << true << A << false << false;
        QTest::newRow("abs off rule on") << true << O << true << false;
        QTest::newRow("abs always rule off") << true << W << false << true;
        QTest::newRow("rel off keeps rule") << false << O << true << true;
        QTest::newRow("rel always keeps rule") << false << W << false << false;
        QTest::newRow("abs unknown = auto") << true << 7 << true << true;
    }
    void shouldLockPointerRegion()
    {
        QFETCH(bool, absolute);
        QFETCH(int, mode);
        QFETCH(bool, fullscreenRule);
        QFETCH(bool, expected);
        QCOMPARE(StreamingPreferences::shouldLockPointerRegion(
                     absolute, static_cast<StreamingPreferences::PointerRegionLockMode>(mode),
                     fullscreenRule),
                 expected);
    }

    void defaultBitrate_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<int>("fps");
        QTest::addColumn<bool>("yuv444");
        QTest::addColumn<int>("expected");
        QTest::newRow("360p30") << 640 << 360 << 30 << false << 1000;
        QTest::newRow("720p60") << 1280 << 720 << 60 << false << 10000;
        QTest::newRow("1080p60") << 1920 << 1080 << 60 << false << 20000;
        QTest::newRow("1080p60 4:4:4") << 1920 << 1080 << 60 << true << 40000;
        QTest::newRow("1440p60") << 2560 << 1440 << 60 << false << 40000;
        QTest::newRow("4K60") << 3840 << 2160 << 60 << false << 80000;
        QTest::newRow("4K120") << 3840 << 2160 << 120 << false << 113000;
        QTest::newRow("above 4K") << 7680 << 4320 << 60 << false << 80000;
    }
    void defaultBitrate()
    {
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(int, fps);
        QFETCH(bool, yuv444);
        QFETCH(int, expected);
        QCOMPARE(StreamingPreferences::getDefaultBitrate(width, height, fps, yuv444), expected);
    }

    // "Match the display's resolution / refresh rate": opt-in, saved, and the
    // command line overrides are per-run only.
    void followDisplayStored()
    {
        StreamingPreferences* p = load({});
        QVERIFY(!p->followDisplayResolution);
        QVERIFY(!p->followDisplayFps);
        QVERIFY(!p->followsDisplayResolutionForLaunch());
        QVERIFY(!p->followsDisplayFpsForLaunch());

        p->followDisplayResolution = true;
        p->followDisplayFps = true;
        p->cliResolutionOverride = true;
        p->save();
        QCOMPARE(stored(QStringLiteral("followdisplayres")).toBool(), true);
        QCOMPARE(stored(QStringLiteral("followdisplayfps")).toBool(), true);
        QVERIFY(!QSettings().contains(QStringLiteral("cliResolutionOverride")));

        QVERIFY(!p->followsDisplayResolutionForLaunch());  // --resolution wins
        QVERIFY(p->followsDisplayFpsForLaunch());
        p->cliResolutionOverride = false;
        p->cliFpsOverride = true;
        QVERIFY(p->followsDisplayResolutionForLaunch());
        QVERIFY(!p->followsDisplayFpsForLaunch());        // --fps wins
        p->cliFpsOverride = false;

        p->followDisplayResolution = p->followDisplayFps = false;
        p->reload();
        QVERIFY(p->followDisplayResolution);
        QVERIFY(p->followDisplayFps);
        load({});
    }

    void followedDisplayResolution_data()
    {
        QTest::addColumn<QSize>("native");
        QTest::addColumn<QSize>("decoderMax");
        QTest::addColumn<QSize>("expected");
        QTest::newRow("1080p, no decoder limit") << QSize(1920, 1080) << QSize() << QSize(1920, 1080);
        QTest::newRow("1080p, zero decoder limit") << QSize(1920, 1080) << QSize(0, 0) << QSize(1920, 1080);
        QTest::newRow("odd size rounded to even") << QSize(1366, 767) << QSize() << QSize(1366, 766);
        QTest::newRow("notched MacBook safe area") << QSize(3024, 1890) << QSize(8192, 8192) << QSize(3024, 1890);
        QTest::newRow("portrait") << QSize(1080, 1920) << QSize(3840, 2160) << QSize(1080, 1920);
        QTest::newRow("5K over 4K decoder") << QSize(5120, 2880) << QSize(3840, 2160) << QSize();
        QTest::newRow("same pixels as decoder") << QSize(2160, 3840) << QSize(3840, 2160) << QSize(2160, 3840);
        QTest::newRow("unknown") << QSize() << QSize() << QSize();
        QTest::newRow("too small") << QSize(200, 1080) << QSize() << QSize();
        QTest::newRow("too large") << QSize(10240, 4320) << QSize() << QSize();
    }
    void followedDisplayResolution()
    {
        QFETCH(QSize, native);
        QFETCH(QSize, decoderMax);
        QFETCH(QSize, expected);
        QCOMPARE(StreamingPreferences::followedDisplayResolution(native, decoderMax), expected);
    }

    void followedDisplayFps_data()
    {
        QTest::addColumn<double>("refresh");
        QTest::addColumn<int>("expected");
        QTest::newRow("60") << 60.0 << 60;
        QTest::newRow("59.94") << 59.94 << 60;
        QTest::newRow("143.9") << 143.9 << 144;
        QTest::newRow("165") << 165.0 << 165;
        QTest::newRow("unknown") << 0.0 << 0;
        QTest::newRow("bogus low") << 1.0 << 0;
        QTest::newRow("bogus high") << 1000.0 << 0;
        QTest::newRow("nan") << qQNaN() << 0;
    }
    void followedDisplayFps()
    {
        QFETCH(double, refresh);
        QFETCH(int, expected);
        QCOMPARE(StreamingPreferences::followedDisplayFps(refresh), expected);
    }

    void bitrateForLaunchMode()
    {
        StreamingPreferences* p = load({});
        QVERIFY(p->autoAdjustBitrate);
        QCOMPARE(p->bitrateKbps, 20000);
        // Same mode as saved: the saved bitrate
        QCOMPARE(p->bitrateForLaunchMode(1920, 1080, 60), 20000);
        // Automatic default follows the display's mode
        QCOMPARE(p->bitrateForLaunchMode(2560, 1440, 60),
                 StreamingPreferences::getDefaultBitrate(2560, 1440, 60, false));
        QCOMPARE(p->bitrateForLaunchMode(1920, 1080, 144),
                 StreamingPreferences::getDefaultBitrate(1920, 1080, 144, false));
        p->enableYUV444 = true;
        QCOMPARE(p->bitrateForLaunchMode(2560, 1440, 60),
                 StreamingPreferences::getDefaultBitrate(2560, 1440, 60, true));
        p->videoCodecConfig = StreamingPreferences::VCC_FORCE_PYROWAVE;
        QCOMPARE(p->bitrateForLaunchMode(3840, 2160, 60),
                 StreamingPreferences::getDefaultPyroWaveBitrate(3840, 2160, 60, true, false));
        // --bitrate is kept even though the saved bitrate is automatic
        p->videoCodecConfig = StreamingPreferences::VCC_AUTO;
        p->cliBitrateOverride = true;
        p->bitrateKbps = 30000;
        QCOMPARE(p->bitrateForLaunchMode(3840, 2160, 120), 30000);
        p->cliBitrateOverride = false;
        // A bitrate chosen by hand (slider, calibration) is kept
        p->autoAdjustBitrate = false;
        p->bitrateKbps = 55000;
        QCOMPARE(p->bitrateForLaunchMode(3840, 2160, 120), 55000);
        // ...unless --resolution / --fps made the parser compute a default
        p->cliDefaultBitrate = true;
        QCOMPARE(p->bitrateForLaunchMode(3840, 2160, 120),
                 StreamingPreferences::getDefaultBitrate(3840, 2160, 120, true));
        p->cliDefaultBitrate = false;
        load({});
    }
};

QTEST_GUILESS_MAIN(TestStreamingPreferences)
#include "tst_streamingpreferences.moc"
