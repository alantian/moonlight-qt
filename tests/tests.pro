# Headless unit tests (Qt Test for C++, Qt Quick Test for QML), built with the app's toolchain
# but not part of moonlight-qt.pro:
#   mkdir build-tests && cd build-tests && qmake6 ../tests/tests.pro && make -j8
#   QT_QPA_PLATFORM=offscreen make -k check
# Every subproject is a CONFIG+=testcase program, so `make check` runs them all and fails if one
# fails. tools/build-qt.sh in the workspace and the `unit-tests` CI job run exactly this.
# tests/haptics is standalone (needs SDL2 + opus) and not part of the suite.
TEMPLATE = subdirs
SUBDIRS = \
    adaptiveaudiobuffer \
    axisfold \
    capability \
    controllermodel \
    deadzone \
    deeplink \
    forwardedkeys \
    fractionalvsync \
    gamepadgrace \
    gamepadpollthread \
    listapps \
    menuclosemask \
    networkgrace \
    penmath \
    poweractions \
    pyrowavekeepwarm \
    qml \
    reconnect_budget \
    steamcontroller \
    streamingpreferences \
    vrrratepolicy \
    wakeaddresses
