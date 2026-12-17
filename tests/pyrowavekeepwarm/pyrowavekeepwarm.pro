# PyroWave GPU boost scheduling (app/streaming/video/pyrowave/pyrowavekeepwarm.h): settings and
# environment overrides, when a keep-warm job is due. No codec, no GPU.
QT = core testlib
TEMPLATE = app
TARGET = tst_pyrowavekeepwarm
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_pyrowavekeepwarm.cpp
HEADERS += ../../app/streaming/video/pyrowave/pyrowavekeepwarm.h
