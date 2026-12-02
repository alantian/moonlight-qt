# moonlight:// link parser (app/cli/deeplinkparser.cpp). Needs only QtCore:
#   qmake6 tests/deeplink/deeplink.pro && make && ./tst_deeplinkparser
QT = core
TEMPLATE = app
TARGET = tst_deeplinkparser
CONFIG += console c++17 testcase
CONFIG -= app_bundle
# The stub SDL_compat.h in support/ must win over app/SDL_compat.h
INCLUDEPATH += support ../../app
SOURCES += tst_deeplinkparser.cpp ../../app/cli/deeplinkparser.cpp
HEADERS += ../../app/cli/deeplinkparser.h
