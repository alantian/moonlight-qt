# Adaptive audio buffer policy (app/streaming/audio/adaptiveaudiobuffer.cpp): pure arithmetic, no SDL/renderer.
QT = core testlib
TEMPLATE = app
TARGET = tst_adaptiveaudiobuffer
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_adaptiveaudiobuffer.cpp ../../app/streaming/audio/adaptiveaudiobuffer.cpp
HEADERS += ../../app/streaming/audio/adaptiveaudiobuffer.h
