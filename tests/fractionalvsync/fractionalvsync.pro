# Fractional V-Sync (app/streaming/video/ffmpeg-renderers/pacer/fractionalvsync.h): rate
# multiple and the fixed pacer's per-tick hold, header-only, no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_fractionalvsync
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_fractionalvsync.cpp
HEADERS += ../../app/streaming/video/ffmpeg-renderers/pacer/fractionalvsync.h
