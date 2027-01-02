QT = core testlib
TEMPLATE = app
TARGET = tst_listapps
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_listapps.cpp
