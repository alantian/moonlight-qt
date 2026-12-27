#include "qmlselftest.h"

#include "settings/streamingpreferences.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QList>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlError>
#include <QTimer>
#include <QUrl>

#include <cstdio>
#include <memory>

namespace {

void printLine(const QString& line)
{
    fprintf(stdout, "%s\n", qPrintable(line));
    fflush(stdout);
}

QString describe(const QList<QQmlError>& errors)
{
    QStringList lines;
    for (const QQmlError& error : errors) {
        lines.append(error.toString());
    }
    return lines.join(QStringLiteral(" | "));
}

// Warnings Qt emits for pages that still load and work:
// - Shortcut { sequence: StandardKey.X } on platforms where X maps to several
//   key bindings;
// - layout binding loops (cosmetic; Qt resolves them on the next polish);
// - Qt < 6.5 rejecting main.qml's attached ToolTip on the ApplicationWindow
//   (only the tooltip width hint is lost).
bool isBenign(const QQmlError& warning)
{
    const QString d = warning.description();
    return d.contains(QStringLiteral("Only binding to one of multiple key bindings")) ||
           d.contains(QStringLiteral("Binding loop detected for property")) ||
           // The window-level ToolTip warning: Qt 6.2 and Qt 6.11+ word it differently.
           d.contains(QStringLiteral("ToolTip must be attached to an Item")) ||
           d.contains(QStringLiteral("ToolTip attached property must be attached to an object deriving from Item"));
}

QList<QQmlError> relevantWarnings(const QList<QQmlError>& warnings, bool ignoreWindowId)
{
    QList<QQmlError> relevant;
    for (const QQmlError& warning : warnings) {
        if (isBenign(warning)) {
            continue;
        }
        // Standalone, SettingsView cannot see main.qml's "window" id; those
        // references are exercised when loading main.qml instead.
        if (ignoreWindowId && warning.description().contains(QStringLiteral("window is not defined"))) {
            continue;
        }
        relevant.append(warning);
    }
    return relevant;
}

void pump(int ms)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
}

// Waits for an asynchronously loading component (qrc loads synchronously,
// but stay correct if that ever changes).
void waitForComponent(QQmlComponent& component)
{
    QElapsedTimer timer;
    timer.start();
    while (component.isLoading() && timer.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
}

}

int QmlSelfTest::run(QQmlApplicationEngine& engine)
{
    int failures = 0;

    // Warnings raised while instantiating pages (missing properties, type
    // errors in bindings and handlers, StackView push failures) are failures:
    // they are how a broken page shows up at runtime.
    QList<QQmlError> warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&warnings](const QList<QQmlError>& list) {
        warnings.append(list);
    });

    // Context properties normally provided by main() for the various launch
    // modes. Pages that need a "launcher" only touch it from handlers that
    // never run here.
    engine.rootContext()->setContextProperty(QStringLiteral("initialView"), QStringLiteral("qrc:/gui/SettingsView.qml"));
    engine.rootContext()->setContextProperty(QStringLiteral("isGuiLaunch"), false);
    engine.rootContext()->setContextProperty(QStringLiteral("launcher"), QVariant());

    // 1. Compile every QML file shipped in the qrc:/gui/ resource.
    const QStringList pages = QDir(QStringLiteral(":/gui")).entryList({QStringLiteral("*.qml")}, QDir::Files, QDir::Name);
    if (pages.isEmpty()) {
        printLine(QStringLiteral("FAIL qrc:/gui/*.qml: no QML files found in resources"));
        return 1;
    }
    for (const QString& page : pages) {
        const QUrl url(QStringLiteral("qrc:/gui/") + page);
        QQmlComponent component(&engine, url, QQmlComponent::PreferSynchronous);
        waitForComponent(component);
        if (component.isError() || !component.isReady()) {
            printLine(QStringLiteral("FAIL compile %1: %2").arg(url.toString(), describe(component.errors())));
            failures++;
        }
        else {
            printLine(QStringLiteral("PASS compile %1").arg(url.toString()));
        }
    }

    // 2. Instantiate SettingsView on its own.
    {
        warnings.clear();
        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/gui/SettingsView.qml")), QQmlComponent::PreferSynchronous);
        waitForComponent(component);
        std::unique_ptr<QObject> object(component.isReady() ? component.create() : nullptr);
        pump(200);
        if (!object) {
            printLine(QStringLiteral("FAIL create qrc:/gui/SettingsView.qml: %1").arg(describe(component.errors())));
            failures++;
        }
        else {
            const QList<QQmlError> relevant = relevantWarnings(warnings, true);
            if (relevant.isEmpty()) {
                printLine(QStringLiteral("PASS create qrc:/gui/SettingsView.qml"));
            }
            else {
                printLine(QStringLiteral("FAIL create qrc:/gui/SettingsView.qml: %1").arg(describe(relevant)));
                failures++;
            }
        }
    }

    // 2b. A stored bitrate between the slider's notches (and the hidden, superseded
    //     unlockbitrate key set) survives opening and closing Settings unchanged.
    {
        warnings.clear();
        StreamingPreferences* prefs = StreamingPreferences::get(&engine);
        const QVariant oldPacketSize = prefs->property("packetSize");
        prefs->setProperty("packetSize", 1176);
        const QVariant oldBitrate = prefs->property("bitrateKbps");
        const QVariant oldUnlock = prefs->property("unlockBitrate");
        const QVariant oldAuto = prefs->property("autoAdjustBitrate");
        const QVariant oldCodec = prefs->property("videoCodecConfig");
        prefs->setProperty("videoCodecConfig", QVariant::fromValue(StreamingPreferences::VCC_AUTO)); // the stock table
        prefs->setProperty("autoAdjustBitrate", false);
        prefs->setProperty("unlockBitrate", true);
        prefs->setProperty("bitrateKbps", 22000);

        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/gui/SettingsView.qml")), QQmlComponent::PreferSynchronous);
        waitForComponent(component);
        std::unique_ptr<QObject> object(component.isReady() ? component.create() : nullptr);
        pump(200);
        QObject* slider = object ? object->findChild<QObject*>(QStringLiteral("bitrateSlider")) : nullptr;
        QObject* packets = object ? object->findChild<QObject*>(QStringLiteral("videoPacketSize")) : nullptr;
        if (packets && packets->property("displayText").toString().contains("1176") &&
                prefs->packetSize == 1176 && QMetaObject::invokeMethod(packets, "activated", Q_ARG(int, 2)) &&
                prefs->packetSize == 1200 && QMetaObject::invokeMethod(packets, "activated", Q_ARG(int, 0)) &&
                prefs->packetSize == 0) {
            printLine(QStringLiteral("PASS custom packet size preserved, preset and automatic selected"));
        }
        else {
            printLine(QStringLiteral("FAIL video packet size selection"));
            failures++;
        }
        prefs->setProperty("packetSize", oldPacketSize);
        const int shown = slider ? slider->property("shownKbps").toInt() : -1;
        const int index = slider ? qRound(slider->property("value").toDouble()) : -1;
        object.reset();
        pump(50);
        const int stored = prefs->property("bitrateKbps").toInt();
        // 22 Mbps is nearest to the 20 Mbps notch, index 16 of the stock table
        if (!slider || shown != 22000 || index != 16 || stored != 22000) {
            printLine(QStringLiteral("FAIL off-notch bitrate kept (expected 22000 kbps shown at notch 16 and stored; "
                                     "slider %1, shown %2, notch %3, stored %4)")
                          .arg(slider ? QStringLiteral("found") : QStringLiteral("missing"))
                          .arg(shown).arg(index).arg(stored));
            failures++;
        }
        else {
            printLine(QStringLiteral("PASS off-notch bitrate kept (22000 kbps, unlockbitrate set)"));
        }

        prefs->setProperty("bitrateKbps", oldBitrate);
        prefs->setProperty("unlockBitrate", oldUnlock);
        prefs->setProperty("autoAdjustBitrate", oldAuto);
        prefs->setProperty("videoCodecConfig", oldCodec);
    }

    // 2c. "Navigate the UI with a gamepad" (uiGamepadNavigation) shows the stored value and
    //     writes the preference when toggled.
    {
        warnings.clear();
        StreamingPreferences* prefs = StreamingPreferences::get(&engine);
        const QVariant oldNav = prefs->property("uiGamepadNavigation");
        prefs->setProperty("uiGamepadNavigation", false);

        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/gui/SettingsView.qml")), QQmlComponent::PreferSynchronous);
        waitForComponent(component);
        std::unique_ptr<QObject> object(component.isReady() ? component.create() : nullptr);
        pump(200);
        QObject* check = object ? object->findChild<QObject*>(QStringLiteral("uiGamepadNavigationCheck")) : nullptr;
        const bool shownOff = check && !check->property("checked").toBool();
        if (check) {
            check->setProperty("checked", true);
        }
        const bool storedOn = prefs->property("uiGamepadNavigation").toBool();
        if (check) {
            check->setProperty("checked", false);
        }
        const bool storedOff = !prefs->property("uiGamepadNavigation").toBool();
        object.reset();
        pump(50);
        if (!check || !shownOff || !storedOn || !storedOff) {
            printLine(QStringLiteral("FAIL gamepad UI navigation setting (checkbox %1, shown off %2, on stored %3, off stored %4)")
                          .arg(check ? QStringLiteral("found") : QStringLiteral("missing"))
                          .arg(shownOff).arg(storedOn).arg(storedOff));
            failures++;
        }
        else {
            printLine(QStringLiteral("PASS gamepad UI navigation setting (uigamepadnav shown and stored)"));
        }

        prefs->setProperty("uiGamepadNavigation", oldNav);
    }

    // 3. Load main.qml with SettingsView as the initial page, exactly as the
    //    app pushes it, without polling hosts or checking for updates.
    {
        warnings.clear();
        const int rootsBefore = engine.rootObjects().size();
        engine.load(QUrl(QStringLiteral("qrc:/gui/main.qml")));
        pump(1500);
        const QList<QQmlError> relevant = relevantWarnings(warnings, false);
        if (engine.rootObjects().size() <= rootsBefore) {
            printLine(QStringLiteral("FAIL load qrc:/gui/main.qml (initial view SettingsView): %1").arg(describe(warnings)));
            failures++;
        }
        else if (!relevant.isEmpty()) {
            printLine(QStringLiteral("FAIL load qrc:/gui/main.qml (initial view SettingsView): %1").arg(describe(relevant)));
            failures++;
        }
        else {
            printLine(QStringLiteral("PASS load qrc:/gui/main.qml (initial view SettingsView)"));
        }
    }

    printLine(QStringLiteral("QML self-test: %1 (%2 file(s), %3 failure(s))")
                  .arg(failures ? QStringLiteral("FAILED") : QStringLiteral("PASSED"))
                  .arg(pages.size())
                  .arg(failures));
    return failures ? 1 : 0;
}
