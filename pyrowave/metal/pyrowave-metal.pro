# Upstream's native Metal PyroWave decoder, built as a static library from the
# shared moonlight-pyrowave submodule (codec/src/metal, upstream a32b05e: decodes
# the same frozen v1 bitstream as the 186f0393 Vulkan library; see
# moonlight-pyrowave/codec/VENDOR.txt). macOS decodes PyroWave on Apple-family
# GPUs with it instead of Vulkan through MoltenVK. Sources, symbol renaming and
# ARC flags are in moonlight-pyrowave/build/pyrowave-metal.pri.

QT -= core gui

TARGET = pyrowave-metal
TEMPLATE = lib

CONFIG += staticlib c++17

# Third-party code: keep its warnings out of our build logs
CONFIG += warn_off

include(../../globaldefs.pri)

include(../../moonlight-pyrowave/build/pyrowave-metal.pri)
