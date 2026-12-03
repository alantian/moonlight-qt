# Gamepad dropout grace (app/streaming/input/gamepadgrace.h): slot choice and timer payload, no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_gamepadgrace
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_gamepadgrace.cpp
HEADERS += ../../app/streaming/input/gamepadgrace.h
