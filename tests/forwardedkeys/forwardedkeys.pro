QT = core testlib
TEMPLATE = app
TARGET = tst_forwardedkeys
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_forwardedkeys.cpp
HEADERS += ../../app/streaming/input/forwardedkeys.h
