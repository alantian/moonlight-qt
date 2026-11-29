# Upstream's native Metal PyroWave decoder (pyrowave/pyrowave/metal, upstream
# a32b05e: decodes the same frozen v1 bitstream as the 186f0393 Vulkan library;
# see ../VENDOR.txt). macOS decodes
# PyroWave on Apple-family GPUs with it instead of Vulkan through MoltenVK.
# Only the decoder is built; the shaders are MSL embedded in a committed
# header and compiled at runtime, so no shader tools are needed.

QT -= core gui

TARGET = pyrowave-metal
TEMPLATE = lib

CONFIG += staticlib c++17

# Third-party code: keep its warnings out of our build logs
CONFIG += warn_off

include(../../globaldefs.pri)

PYROWAVE_METAL_DIR = $$PWD/../pyrowave/metal
INCLUDEPATH += $$PYROWAVE_METAL_DIR

# Rename every symbol so this links next to the Vulkan library
# (see pyrowave_metal_symbols.h).
PYROWAVE_METAL_PREFIX = -include $$shell_quote($$PWD/pyrowave_metal_symbols.h)
QMAKE_CXXFLAGS += $$PYROWAVE_METAL_PREFIX -fvisibility=hidden -fvisibility-inlines-hidden
QMAKE_OBJECTIVE_CFLAGS += $$PYROWAVE_METAL_PREFIX -fvisibility=hidden -fvisibility-inlines-hidden

# The port uses ARC; keep it local to this library (Moonlight's Objective-C++
# uses manual reference counting).
QMAKE_OBJECTIVE_CFLAGS += -fobjc-arc

SOURCES += $$PYROWAVE_METAL_DIR/pyrowave_bitstream.cpp

OBJECTIVE_SOURCES += \
    $$PYROWAVE_METAL_DIR/pyrowave_common.mm \
    $$PYROWAVE_METAL_DIR/pyrowave_decoder.mm

HEADERS += \
    pyrowave_metal_symbols.h \
    $$PYROWAVE_METAL_DIR/pyrowave_metal.h \
    $$PYROWAVE_METAL_DIR/pyrowave_common.hpp \
    $$PYROWAVE_METAL_DIR/pyrowave_bitstream.hpp \
    $$PYROWAVE_METAL_DIR/shaders/pyrowave_msl.h
