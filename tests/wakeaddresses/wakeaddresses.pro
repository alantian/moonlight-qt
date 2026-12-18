# "Other wake addresses" parsing and magic packets (app/backend/wakeaddresses.h): header-only.
QT = core testlib
TEMPLATE = app
TARGET = tst_wakeaddresses
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app/backend
SOURCES += tst_wakeaddresses.cpp
HEADERS += ../../app/backend/wakeaddresses.h
