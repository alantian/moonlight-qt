#include "qmlselftest.h"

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
    engine.rootContext()->setContextProperty(QStringLiteral("deepLinkConfirmText"), QString());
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
