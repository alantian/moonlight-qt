# Controller model in the arrival type byte (app/streaming/input/controllermodel.h), no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_controllermodel
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app ../../moonlight-common-c/moonlight-common-c/src
SOURCES += tst_controllermodel.cpp
HEADERS += ../../app/streaming/input/controllermodel.h
