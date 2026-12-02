# Shared host-capability vectors (moonlight-common-c tests/vectors/capability, see the
# workspace docs/capability-spec.md) through NvComputer / NvApp, via the same
# CapabilitySelfTest the app's MOONLIGHT_QML_SELFTEST=1 mode runs. No network.
QT = core gui network testlib
TEMPLATE = app
TARGET = tst_capability
CONFIG += console c++17 testcase
CONFIG -= app_bundle
INCLUDEPATH += ../../app ../../app/backend ../../moonlight-common-c/moonlight-common-c/src
include(../../moonlight-pyrowave/build/pyrowave-core.pri)
# IdentityManager (pulled in by NvHTTP) uses OpenSSL: the app's own dependency setup
win32 {
    contains(QT_ARCH, arm64): SSL_ARCH = arm64
    else: SSL_ARCH = x64
    INCLUDEPATH += ../../libs/windows/include/$$SSL_ARCH ../../libs/windows/include
    LIBS += -L$$PWD/../../libs/windows/lib/$$SSL_ARCH -llibssl -llibcrypto
} else:macx {
    INCLUDEPATH += ../../libs/mac/include
    LIBS += -L$$PWD/../../libs/mac/lib -lssl.3 -lcrypto.3
    QMAKE_RPATHDIR += $$PWD/../../libs/mac/lib
} else {
    CONFIG += link_pkgconfig
    PKGCONFIG += openssl
}
RESOURCES += ../../app/capabilityvectors.qrc
SOURCES += tst_capability.cpp \
    ../../app/backend/capabilityselftest.cpp \
    ../../app/backend/nvaddress.cpp \
    ../../app/backend/nvapp.cpp \
    ../../app/backend/nvcomputer.cpp \
    ../../app/backend/nvhttp.cpp \
    ../../app/backend/identitymanager.cpp \
    ../../app/backend/pyrowaveudpprobe.cpp \
    ../../app/settings/compatfetcher.cpp
HEADERS += \
    ../../app/backend/nvhttp.h \
    ../../app/backend/nvcomputer.h \
    ../../app/settings/compatfetcher.h
