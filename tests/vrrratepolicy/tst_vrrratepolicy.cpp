// VrrRatePolicy: refresh-rate recommendations, the VRR toggle rule and the
// frame-rate choices Settings offers (StreamingPreferences::getFpsChoices).
#include "streaming/vrrratepolicy.h"

#include <QtTest>

#include <utility>
#include <vector>

using Choices = std::vector<std::pair<int, VrrFpsChoiceKind>>;
Q_DECLARE_METATYPE(Choices)
Q_DECLARE_METATYPE(std::vector<int>)

class TestVrrRatePolicy : public QObject
{
    Q_OBJECT

private slots:
    void vrrRateForRefresh_data()
    {
        QTest::addColumn<int>("refresh");
        QTest::addColumn<int>("expected");
        // floor(r - r^2/3600)
        QTest::newRow("unknown") << 0 << 0;
        QTest::newRow("negative") << -60 << 0;
        QTest::newRow("1 Hz") << 1 << 0;
        QTest::newRow("2 Hz") << 2 << 1;
        QTest::newRow("30 Hz") << 30 << 29;
        QTest::newRow("60 Hz") << 60 << 59;
        QTest::newRow("75 Hz") << 75 << 73;
        QTest::newRow("90 Hz") << 90 << 87;
        QTest::newRow("120 Hz") << 120 << 116;
        QTest::newRow("144 Hz") << 144 << 138;
        QTest::newRow("165 Hz") << 165 << 157;
        QTest::newRow("240 Hz") << 240 << 224;
        QTest::newRow("360 Hz") << 360 << 324;
        QTest::newRow("3600 Hz") << 3600 << 0;
    }
    void vrrRateForRefresh()
    {
        QFETCH(int, refresh);
        QFETCH(int, expected);
        QCOMPARE(VrrRatePolicy::vrrRateForRefresh(refresh), expected);
        QCOMPARE(VrrRatePolicy::protectedRateForRefresh(refresh), expected);
        // Ultra Low Latency VRR uses the same recommendation, native presenter or not
        QCOMPARE(VrrRatePolicy::ultraLowLatencyMaxFps(refresh, true), expected);
        QCOMPARE(VrrRatePolicy::ultraLowLatencyMaxFps(refresh, false), expected);
    }

    void lowLatencyRateForRefresh_data()
    {
        QTest::addColumn<int>("refresh");
        QTest::addColumn<int>("expected");
        QTest::newRow("unknown") << 0 << 0;
        QTest::newRow("1 Hz") << 1 << 0;
        QTest::newRow("60 Hz") << 60 << 50;
        QTest::newRow("120 Hz") << 120 << 100;
        QTest::newRow("144 Hz") << 144 << 120;
        QTest::newRow("165 Hz") << 165 << 135;
        QTest::newRow("240 Hz") << 240 << 200;
    }
    void lowLatencyRateForRefresh()
    {
        QFETCH(int, refresh);
        QFETCH(int, expected);
        QCOMPARE(VrrRatePolicy::lowLatencyRateForRefresh(refresh), expected);
    }

    void rateAfterVrrToggle_data()
    {
        QTest::addColumn<int>("selected");
        QTest::addColumn<int>("refresh");
        QTest::addColumn<bool>("enabled");
        QTest::addColumn<int>("expected");
        QTest::newRow("enable: native -> recommended") << 144 << 144 << true << 138;
        QTest::newRow("disable: recommended -> native") << 138 << 144 << false << 144;
        QTest::newRow("enable: other rate kept") << 60 << 144 << true << 60;
        QTest::newRow("disable: other rate kept") << 120 << 144 << false << 120;
        QTest::newRow("enable at 60 Hz") << 60 << 60 << true << 59;
        QTest::newRow("disable at 60 Hz") << 59 << 60 << false << 60;
        QTest::newRow("below 60 Hz: unchanged") << 50 << 50 << true << 50;
        QTest::newRow("unknown refresh: unchanged") << 60 << 0 << true << 60;
        QTest::newRow("enable: already recommended") << 138 << 144 << true << 138;
    }
    void rateAfterVrrToggle()
    {
        QFETCH(int, selected);
        QFETCH(int, refresh);
        QFETCH(bool, enabled);
        QFETCH(int, expected);
        QCOMPARE(VrrRatePolicy::rateAfterVrrToggle(selected, refresh, enabled), expected);
    }

    void hasAdaptiveHeadroom_data()
    {
        QTest::addColumn<int>("stream");
        QTest::addColumn<int>("display");
        QTest::addColumn<bool>("expected");
        QTest::newRow("below") << 138 << 144 << true;
        QTest::newRow("equal") << 144 << 144 << true;
        QTest::newRow("above") << 145 << 144 << false;
        QTest::newRow("no stream rate") << 0 << 144 << false;
        QTest::newRow("no display rate") << 60 << 0 << false;
        QTest::newRow("negative") << -1 << 60 << false;
    }
    void hasAdaptiveHeadroom()
    {
        QFETCH(int, stream);
        QFETCH(int, display);
        QFETCH(bool, expected);
        QCOMPARE(VrrRatePolicy::hasAdaptiveHeadroom(stream, display), expected);
    }

    void buildChoices_data()
    {
        using K = VrrFpsChoiceKind;
        QTest::addColumn<std::vector<int>>("rates");
        QTest::addColumn<int>("saved");
        QTest::addColumn<bool>("windowsVrr");
        QTest::addColumn<int>("fpsLimit");
        QTest::addColumn<Choices>("expected");

        QTest::newRow("60 Hz display") << std::vector<int>{60} << 60 << false << 0
            << Choices{{30, K::Fixed}, {59, K::Fixed}, {60, K::Fixed}};
        QTest::newRow("144 Hz display") << std::vector<int>{144} << 60 << false << 0
            << Choices{{30, K::Fixed}, {60, K::Fixed}, {138, K::Fixed}, {144, K::Fixed}};
        QTest::newRow("two displays") << std::vector<int>{60, 144} << 0 << false << 0
            << Choices{{30, K::Fixed}, {59, K::Fixed}, {60, K::Fixed}, {138, K::Fixed}, {144, K::Fixed}};
        QTest::newRow("unknown refresh ignored") << std::vector<int>{0, 1} << 0 << false << 0
            << Choices{{30, K::Fixed}, {60, K::Fixed}};
        QTest::newRow("saved custom rate kept") << std::vector<int>{144} << 100 << false << 0
            << Choices{{30, K::Fixed}, {60, K::Fixed}, {100, K::Custom}, {138, K::Fixed}, {144, K::Fixed}};
        QTest::newRow("saved rate above refresh kept") << std::vector<int>{60} << 240 << false << 0
            << Choices{{30, K::Fixed}, {59, K::Fixed}, {60, K::Fixed}, {240, K::Custom}};
        QTest::newRow("saved preset is not custom") << std::vector<int>{144} << 138 << false << 0
            << Choices{{30, K::Fixed}, {60, K::Fixed}, {138, K::Fixed}, {144, K::Fixed}};
        QTest::newRow("windows VRR adds low-latency rates") << std::vector<int>{144} << 0 << true << 0
            << Choices{{30, K::Fixed}, {60, K::Fixed}, {120, K::LowLatencyVrr}, {138, K::Fixed}, {144, K::Fixed}};
        QTest::newRow("low-latency rate never relabels a fixed one") << std::vector<int>{60, 72} << 0 << true << 0
            << Choices{{30, K::Fixed}, {50, K::LowLatencyVrr}, {59, K::Fixed}, {60, K::Fixed}, {70, K::Fixed}, {72, K::Fixed}};
        QTest::newRow("fps limit drops native rates") << std::vector<int>{144} << 0 << false << 138
            << Choices{{30, K::Fixed}, {60, K::Fixed}, {138, K::Fixed}};
        QTest::newRow("fps limit drops native 60 too") << std::vector<int>{60} << 0 << true << 59
            << Choices{{30, K::Fixed}, {59, K::Fixed}};
    }
    void buildChoices()
    {
        QFETCH(std::vector<int>, rates);
        QFETCH(int, saved);
        QFETCH(bool, windowsVrr);
        QFETCH(int, fpsLimit);
        QFETCH(Choices, expected);
        Choices actual;
        for (const VrrFpsChoice& c : VrrRatePolicy::buildChoices(rates, saved, windowsVrr, fpsLimit)) {
            actual.emplace_back(c.fps, c.kind);
        }
        if (actual != expected) {
            QString a, e;
            for (const auto& c : actual) a += QStringLiteral("%1/%2 ").arg(c.first).arg(int(c.second));
            for (const auto& c : expected) e += QStringLiteral("%1/%2 ").arg(c.first).arg(int(c.second));
            QFAIL(qPrintable(QStringLiteral("got [%1] expected [%2]").arg(a.trimmed(), e.trimmed())));
        }
    }
};

QTEST_APPLESS_MAIN(TestVrrRatePolicy)
#include "tst_vrrratepolicy.moc"
