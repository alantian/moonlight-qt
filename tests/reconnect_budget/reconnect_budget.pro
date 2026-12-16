# Reconnect budget (app/backend/reconnectbudget.h): a cancelled or expired budget ends a stalled
# HTTP request promptly; an untouched budget lets a request complete. Local QTcpServer, no host.
QT = core network
TEMPLATE = app
TARGET = tst_reconnect_budget
CONFIG += console c++17 testcase
CONFIG -= app_bundle
SOURCES += main.cpp
HEADERS += ../../app/backend/reconnectbudget.h
