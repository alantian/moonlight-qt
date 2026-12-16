# Gamepad axis batching (app/streaming/input/axisfold.h): which queued axis events may be folded, no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_axisfold
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_axisfold.cpp
HEADERS += ../../app/streaming/input/axisfold.h
