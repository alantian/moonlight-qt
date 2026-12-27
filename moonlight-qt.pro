TEMPLATE = subdirs
SUBDIRS = \
    moonlight-common-c \
    qmdnsengine \
    app \
    mini-sps-patcher

# Build the dependencies in parallel before the final app
app.depends = qmdnsengine moonlight-common-c mini-sps-patcher
win32:!winrt {
    SUBDIRS += AntiHooking
    app.depends += AntiHooking
}

# PyroWave codec library (see moonlight-pyrowave/codec/VENDOR.txt). Must match the condition
# in app/app.pro. Linux uses libplacebo. macOS decodes with upstream's native
# Metal port (moonlight-pyrowave codec/src/metal) and keeps the Vulkan library for MoltenVK on GPUs
# the Metal port does not support.
win32:!winrt:contains(QT_ARCH, x86_64):!disable-pyrowave {
    SUBDIRS += pyrowave
    app.depends += pyrowave
}
linux:contains(QT_ARCH, x86_64):!disable-pyrowave:!disable-libplacebo:packagesExist(libplacebo) {
    SUBDIRS += pyrowave
    app.depends += pyrowave
}
macx:!disable-prebuilts:!disable-pyrowave {
    SUBDIRS += pyrowave pyrowave_metal
    pyrowave_metal.file = pyrowave/metal/pyrowave-metal.pro
    app.depends += pyrowave pyrowave_metal
}

# Support debug and release builds from command line for CI
CONFIG += debug_and_release

# Run our compile tests
load(configure)
qtCompileTest(SL)
qtCompileTest(EGL)
