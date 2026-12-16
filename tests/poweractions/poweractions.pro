# Vibeshine /power-actions/v1 XML rules (app/backend/poweractions.h): header-only, no network.
QT = core testlib
TEMPLATE = app
TARGET = tst_poweractions
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app/backend
SOURCES += tst_poweractions.cpp
HEADERS += ../../app/backend/poweractions.h
