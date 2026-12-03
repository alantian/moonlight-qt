# Qt Quick Test: pure QML/JS logic used by the app's pages (app/gui/*.js), every tst_*.qml here.
# Runs offscreen (QT_QPA_PLATFORM=offscreen).
TEMPLATE = app
TARGET = tst_qml
CONFIG += console c++17 qmltestcase
CONFIG -= app_bundle
SOURCES += tst_qml.cpp
OTHER_FILES += $$files(tst_*.qml) ../../app/gui/BitrateNotches.js ../../app/gui/LaunchWarnings.js
