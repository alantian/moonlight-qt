# Gamepad poll thread (app/streaming/input/gamepadpollthread.h): locking and pacing with fake
# hooks, no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_gamepadpollthread
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_gamepadpollthread.cpp
HEADERS += ../../app/streaming/input/gamepadpollthread.h
unix:!macx: LIBS += -lpthread
