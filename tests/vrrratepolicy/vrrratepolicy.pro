# VRR rate policy (app/streaming/vrrratepolicy.cpp): pure arithmetic, no SDL/renderer.
QT = core testlib
TEMPLATE = app
TARGET = tst_vrrratepolicy
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_vrrratepolicy.cpp ../../app/streaming/vrrratepolicy.cpp
HEADERS += ../../app/streaming/vrrratepolicy.h
