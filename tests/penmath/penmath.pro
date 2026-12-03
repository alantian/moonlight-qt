# Native Windows pen input conversions (app/streaming/input/penmath.h): pure arithmetic,
# checked on every platform although only the Windows build uses them.
QT = core testlib
TEMPLATE = app
TARGET = tst_penmath
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app ../../moonlight-common-c/moonlight-common-c/src
SOURCES += tst_penmath.cpp
HEADERS += ../../app/streaming/input/penmath.h
