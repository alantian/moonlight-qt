# Stream menu close mask (app/streaming/input/menuclosemask.h): buttons held when the in-stream
# menu closes stay off the host until released, no SDL.
QT = core testlib
TEMPLATE = app
TARGET = tst_menuclosemask
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app
SOURCES += tst_menuclosemask.cpp
HEADERS += ../../app/streaming/input/menuclosemask.h
