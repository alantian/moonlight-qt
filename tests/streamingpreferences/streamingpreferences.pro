# StreamingPreferences::reload()/save() migrations against a temporary QSettings.
QT = core gui qml testlib
TEMPLATE = app
TARGET = tst_streamingpreferences
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
include(../../moonlight-pyrowave/build/pyrowave-core.pri)
SOURCES += tst_streamingpreferences.cpp \
    ../../app/settings/streamingpreferences.cpp \
    ../../app/streaming/vrrratepolicy.cpp \
    ../../app/streaming/input/rumbleshaper.cpp
HEADERS += ../../app/settings/streamingpreferences.h
