#include "capabilityselftest.h"

#include "nvapp.h"
#include "nvcomputer.h"
#include "nvhttp.h"

#include <QFile>
#include <QHash>
#include <QStringList>

#include <cstdio>

namespace {

const QString kRoot = QStringLiteral(":/capability-vectors/");

int s_Checks;
int s_Failures;

void printLine(const QString& line)
{
    fprintf(stdout, "%s\n", qPrintable(line));
    fflush(stdout);
}

bool readFile(const QString& name, QString& out)
{
    QFile file(kRoot + name);
    if (!file.open(QIODevice::ReadOnly)) {
        printLine(QStringLiteral("FAIL capability %1: missing from capabilityvectors.qrc").arg(name));
        s_Failures++;
        return false;
    }
    out = QString::fromUtf8(file.readAll());
    return true;
}

// key=value lines; key@qt=value overrides key for this client (see the vectors' README).
QHash<QString, QString> parseExpect(const QString& text)
{
    QHash<QString, QString> values, overrides;
    for (const QString& rawLine : text.split(QLatin1Char('\n'))) {
        const QString line = rawLine.trimmed();
        const int eq = line.indexOf(QLatin1Char('='));
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || eq < 0) {
            continue;
        }
        QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        const int at = key.indexOf(QLatin1Char('@'));
        if (at < 0) {
            values.insert(key, value);
        }
        else if (key.mid(at + 1) == QLatin1String("qt")) {
            overrides.insert(key.left(at), value);
        }
    }
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
        values.insert(it.key(), it.value());
    }
    return values;
}

void check(const QString& vector, const QHash<QString, QString>& expect,
           const QString& key, const QString& actual)
{
    s_Checks++;
    if (!expect.contains(key)) {
        printLine(QStringLiteral("FAIL capability %1: no expectation for %2").arg(vector, key));
        s_Failures++;
    }
    else if (expect.value(key) != actual) {
        printLine(QStringLiteral("FAIL capability %1: %2 expected '%3', got '%4'")
                      .arg(vector, key, expect.value(key), actual));
        s_Failures++;
    }
    else {
        printLine(QStringLiteral("PASS capability %1: %2=%3").arg(vector, key, actual));
    }
}

QString flag(bool value)
{
    return value ? QStringLiteral("1") : QStringLiteral("0");
}

void checkServerInfo(const QString& vector)
{
    QString xml, expectText;
    if (!readFile(vector + QStringLiteral(".xml"), xml) ||
            !readFile(vector + QStringLiteral(".expect"), expectText)) {
        return;
    }
    const auto expect = parseExpect(expectText);

    // Documentation address; the constructor only reads the XML.
    NvHTTP http(NvAddress(QStringLiteral("192.0.2.1"), DEFAULT_HTTP_PORT), 0, QSslCertificate(), true);
    NvComputer computer(http, xml);

    check(vector, expect, QStringLiteral("paired"), flag(computer.pairState == NvComputer::PS_PAIRED));
    check(vector, expect, QStringLiteral("gfe"), flag(computer.isNvidiaServerSoftware));
    check(vector, expect, QStringLiteral("scm"), QString::number(computer.serverCodecModeSupport));
    check(vector, expect, QStringLiteral("pyrowave.advertised"), flag(computer.isPyroWaveAdvertised()));
    // Host capability only: canCalibratePyroWave() also needs a paired, idle, online host.
    check(vector, expect, QStringLiteral("pyrowave.calibration"),
          flag(computer.isPyroWaveAdvertised() && computer.pyrowaveCalibrationSupported));
    check(vector, expect, QStringLiteral("virtual_display.capable"), flag(computer.virtualDisplayCapable));
    check(vector, expect, QStringLiteral("virtual_display.driver_ready"), flag(computer.virtualDisplayDriverReady));
    check(vector, expect, QStringLiteral("virtual_display.hdr"), flag(computer.virtualDisplayHdrCapable));
    check(vector, expect, QStringLiteral("sleep"), flag(computer.sleepActionSupportedAndAllowed));
    check(vector, expect, QStringLiteral("hardware_metrics"), flag(computer.hardwareMetricsVersion == 1));
    check(vector, expect, QStringLiteral("frame_limiter"), computer.frameLimiterDescription());
    check(vector, expect, QStringLiteral("host_platform"), computer.hostPlatform);
}

void checkHostControls(const QString& vector)
{
    QString expectText;
    if (!readFile(vector + QStringLiteral(".expect"), expectText)) {
        return;
    }
    const auto expect = parseExpect(expectText);
    if (expect.isEmpty()) {
        printLine(QStringLiteral("FAIL capability %1: no entries").arg(vector));
        s_Failures++;
    }
    for (auto it = expect.cbegin(); it != expect.cend(); ++it) {
        NvApp app;
        app.uuid = it.key();
        check(vector, expect, it.key(), QString::number(static_cast<int>(app.hostControl())));
    }
}

}

int CapabilitySelfTest::run()
{
    s_Checks = s_Failures = 0;

    QString manifest;
    int entries = 0;
    if (readFile(QStringLiteral("MANIFEST"), manifest)) {
        for (const QString& rawLine : manifest.split(QLatin1Char('\n'))) {
            const QString entry = rawLine.trimmed();
            if (entry.isEmpty() || entry.startsWith(QLatin1Char('#'))) {
                continue;
            }
            entries++;
            if (entry.startsWith(QLatin1String("serverinfo/"))) {
                checkServerInfo(entry);
            }
            else if (entry == QLatin1String("apps/host-controls")) {
                checkHostControls(entry);
            }
            // describe/ vectors are checked by moonlight-common-c's ctest
        }
    }
    if (entries == 0) {
        printLine(QStringLiteral("FAIL capability: empty MANIFEST"));
        s_Failures++;
    }

    printLine(QStringLiteral("Capability self-test: %1 (%2 vector(s), %3 check(s), %4 failure(s))")
                  .arg(s_Failures ? QStringLiteral("FAILED") : QStringLiteral("PASSED"))
                  .arg(entries)
                  .arg(s_Checks)
                  .arg(s_Failures));
    return s_Failures ? 1 : 0;
}
