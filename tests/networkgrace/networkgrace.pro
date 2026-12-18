# Wait through network dropouts (app/streaming/networkgrace.h): stored value, native timeout, error hint.
QT = core testlib
TEMPLATE = app
TARGET = tst_networkgrace
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_networkgrace.cpp
HEADERS += ../../app/streaming/networkgrace.h
