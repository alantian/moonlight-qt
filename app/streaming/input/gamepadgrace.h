#pragma once

// Dropout grace for gamepads (multi-controller mode): a pad that goes stays on the host, with
// nothing pressed, for a few seconds; back by then, the host never saw it go. Pure helpers,
// unit-tested in tests/gamepadgrace (the SDL side lives in gamepad.cpp).

#include <cstdint>
#include <cstddef>
#include <cstring>

namespace GamepadGrace {

// How long the host keeps a gamepad that went
constexpr uint32_t k_GraceMs = 5000;

// The timer's SDL user event carries the slot and the removal's generation in one pointer
// (a later return or removal of the slot makes an older timer stale).
constexpr uint32_t k_GenerationMask = 0xFFFFFF;

inline uintptr_t pack(int index, uint32_t generation)
{
    return (uintptr_t)(((uint32_t)index << 24) | (generation & k_GenerationMask));
}

inline void unpack(uintptr_t packed, int& index, uint32_t& generation)
{
    index = (int)(((uint32_t)packed >> 24) & 0xFF);
    generation = (uint32_t)packed & k_GenerationMask;
}

// The identity of the pad that went: the same device coming back gets its old slot (and the host
// its old pad). An empty serial (unknown on that platform/transport) matches any serial.
struct GoneDevice {
    char guid[33];
    char serial[64];
};

// Copies at most size - 1 characters, always terminated
inline void copyTruncated(char* dst, size_t size, const char* src)
{
    size_t n = 0;
    if (src != nullptr) {
        while (n + 1 < size && src[n] != '\0') {
            dst[n] = src[n];
            n++;
        }
    }
    dst[n] = '\0';
}

inline void setGoneDevice(GoneDevice& device, const char* guid, const char* serial)
{
    std::memset(&device, 0, sizeof(device));
    copyTruncated(device.guid, sizeof(device.guid), guid);
    copyTruncated(device.serial, sizeof(device.serial), serial);
}

inline bool sameDevice(const GoneDevice& device, const char* guid, const char* serial)
{
    if (guid == nullptr || device.guid[0] == '\0' || std::strcmp(device.guid, guid) != 0) {
        return false;
    }
    if (serial == nullptr || serial[0] == '\0' || device.serial[0] == '\0') {
        return true;
    }
    return std::strcmp(device.serial, serial) == 0;
}

// Slot for an arriving pad. free[i]: no pad in the slot; pending[i]: its pad went and the host
// still has it; returning[i]: that pending pad is the arriving one. In order: the returning pad's
// own slot, the lowest free slot nobody waits for, the lowest pending slot (its removal is then
// finished at once). -1 if none is free. Without pending slots this is the stock "lowest free".
inline int chooseSlot(const bool* free, const bool* pending, const bool* returning, int count)
{
    for (int i = 0; i < count; i++) {
        if (free[i] && pending[i] && returning != nullptr && returning[i]) {
            return i;
        }
    }
    for (int i = 0; i < count; i++) {
        if (free[i] && !pending[i]) {
            return i;
        }
    }
    for (int i = 0; i < count; i++) {
        if (free[i]) {
            return i;
        }
    }
    return -1;
}

} // namespace GamepadGrace
