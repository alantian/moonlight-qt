#include "cli/listappsoutput.h"

#include <QtTest>

class TestListApps : public QObject
{
    Q_OBJECT

private slots:
    void cleanOutput()
    {
        QVERIFY(CliListApps::progressStream(true) == stderr);
        QVERIFY(CliListApps::progressStream(false) == stdout);

        const QString host = QStringLiteral("PC \"1\"\n\\");
        NvApp app;
        app.name = QStringLiteral("C:\\Games\\\"Racer\"\r\n\t\u65e5");
        app.id = 42;
        app.hdrSupported = true;
        const auto line = CliListApps::appListJsonLine(host, "host-id", {app});
        QCOMPARE(line.count('\n'), 1);
        QVERIFY(line.endsWith('\n'));
        QVERIFY(!line.contains('\r'));
        const auto result = QJsonDocument::fromJson(line).object();
        QCOMPARE(result["schema"].toInt(), 1);
        QCOMPARE(result["host"].toObject()["name"].toString(), host);
        QCOMPARE(result["host"].toObject()["uuid"].toString(), QStringLiteral("host-id"));
        const auto apps = result["apps"].toArray();
        QCOMPARE(apps.size(), 1);
        const auto item = apps.first().toObject();
        QCOMPARE(item["id"].toInt(), 42);
        QCOMPARE(item["name"].toString(), app.name);
        QVERIFY(item["hdrSupported"].toBool());
        QVERIFY(!item.contains("hidden"));
        QVERIFY(!item.contains("directLaunch"));
        QVERIFY(!item.contains("uuid"));
        QVERIFY(!item.contains("sources"));
    }

    void optionalMetadata()
    {
        NvApp app;
        app.id = 7;
        app.name = QStringLiteral("Game");
        app.uuid = QStringLiteral("app-id");
        app.pyroshineSources << "steam:0007" << "example:123";
        const auto line = CliListApps::appListJsonLine("PC", "host-id", {app});
        const auto item = QJsonDocument::fromJson(line).object()["apps"].toArray().first().toObject();
        QCOMPARE(item["uuid"].toString(), app.uuid);
        QCOMPARE(item["sources"].toArray(), QJsonArray::fromStringList(app.pyroshineSources));

        const auto empty = CliListApps::appListJsonLine("PC", "host-id", {});
        const auto result = QJsonDocument::fromJson(empty).object();
        QVERIFY(result["apps"].isArray());
        QVERIFY(result["apps"].toArray().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestListApps)
#include "tst_listapps.moc"
