# Stick outer / trigger dead zone rules (app/streaming/input/deadzone.h), no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_deadzone
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_deadzone.cpp
HEADERS += ../../app/streaming/input/deadzone.h
