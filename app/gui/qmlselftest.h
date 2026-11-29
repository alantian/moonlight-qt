#pragma once

class QQmlApplicationEngine;

// MOONLIGHT_QML_SELFTEST=1: compile every qrc:/gui/*.qml page, instantiate
// SettingsView (standalone and inside main.qml), print PASS/FAIL per check
// to stdout and return a process exit code (0 = all passed). Works with
// QT_QPA_PLATFORM=offscreen and never contacts the network.
namespace QmlSelfTest {
int run(QQmlApplicationEngine& engine);
}
