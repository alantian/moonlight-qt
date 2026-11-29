// SPDX-License-Identifier: GPL-3.0-or-later
#if defined(_WIN32)
// Include before SDL, whose Windows headers can lower the API target and
// hide CancelIoEx when this transport is compiled as its own translation unit.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "dualsensehid.h"
#include "../../../third-party/saxense/packet.h"
#include <algorithm>

#if defined(_WIN32)
extern "C" {
#include <hidsdi.h>
}
#include <vector>
#elif defined(__linux__)
#include <linux/hidraw.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#elif defined(__APPLE__)
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <cstdio>
#include <string>
#endif

namespace {
#if defined(_WIN32)
class WindowsHidOutput final : public DualSenseHidOutput {
public:
    HANDLE device = INVALID_HANDLE_VALUE;
    HANDLE completed = nullptr;
    std::vector<uint8_t> buffer;

    bool supportsReport(size_t size) const override { return size <= buffer.size(); }

    ~WindowsHidOutput() override {
        if (device != INVALID_HANDLE_VALUE) CloseHandle(device);
        if (completed) CloseHandle(completed);
    }

    bool write(const uint8_t* report, size_t size) override {
        if (size > buffer.size()) return false;
        // HIDCLASS requires the longest output-report length. The Bluetooth
        // report's own CRC remains at its protocol offset, before this padding.
        std::fill(buffer.begin(), buffer.end(), 0);
        memcpy(buffer.data(), report, size);
        OVERLAPPED operation {};
        operation.hEvent = completed;
        ResetEvent(completed);
        DWORD written = 0;
        if (!WriteFile(device, buffer.data(), DWORD(buffer.size()), &written, &operation)) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            if (WaitForSingleObject(completed, 40) != WAIT_OBJECT_0) {
                // Drain cancellation before destroying OVERLAPPED or reusing
                // the buffer. A stalled device must not accumulate old audio.
                CancelIoEx(device, &operation);
                GetOverlappedResult(device, &operation, &written, TRUE);
                return false;
            }
        }
        return GetOverlappedResult(device, &operation, &written, FALSE) &&
               written == buffer.size();
    }
};
#elif defined(__linux__)
class LinuxHidOutput final : public DualSenseHidOutput {
public:
    int device = -1;
    ~LinuxHidOutput() override { if (device >= 0) close(device); }
    bool write(const uint8_t* report, size_t size) override {
        const auto result = ::write(device, report, size);
        return result == static_cast<ssize_t>(size) ||
               (result < 0 && (errno == EAGAIN || errno == EINTR));
    }
    bool configure(const uint8_t* report, size_t size) override {
        ssize_t result;
        do { result = ::write(device, report, size); } while (result < 0 && errno == EINTR);
        return result == static_cast<ssize_t>(size);
    }
};
#elif defined(__APPLE__)
long long hidNumber(IOHIDDeviceRef device, CFStringRef key) {
    long long result = -1;
    CFTypeRef value = IOHIDDeviceGetProperty(device, key);
    if (!value || CFGetTypeID(value) != CFNumberGetTypeID() ||
        !CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberLongLongType, &result)) return -1;
    return result;
}

std::string hidString(IOHIDDeviceRef device, CFStringRef key) {
    CFTypeRef value = IOHIDDeviceGetProperty(device, key);
    char buffer[128];
    if (!value || CFGetTypeID(value) != CFStringGetTypeID() ||
        !CFStringGetCString(static_cast<CFStringRef>(value), buffer, sizeof(buffer), kCFStringEncodingUTF8))
        return {};
    return buffer;
}

// A second, non-exclusive IOHIDManager-style open of the pad SDL already
// drives; output reports go through the same IOHIDDeviceSetReport path as SDL's.
class MacHidOutput final : public DualSenseHidOutput {
public:
    IOHIDDeviceRef device = nullptr;
    bool opened = false;
    size_t maxReport = 0;

    ~MacHidOutput() override {
        if (device) {
            if (opened) IOHIDDeviceClose(device, kIOHIDOptionsTypeNone);
            CFRelease(device);
        }
    }

    bool supportsReport(size_t size) const override { return size <= maxReport; }

    bool write(const uint8_t* report, size_t size) override {
        // As hidapi: a numbered report is passed including its ID byte.
        return size && size <= maxReport &&
               IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, report[0], report, CFIndex(size)) == kIOReturnSuccess;
    }
};
#endif
}

#if defined(__APPLE__)
uint32_t copyDualSenseHidService(SDL_GameController* controller)
{
#if SDL_VERSION_ATLEAST(2, 24, 0)
    const char* path = controller ? SDL_GameControllerPath(controller) : nullptr;
    unsigned long long id = 0;
    int consumed = 0;
    if (!path || std::sscanf(path, "DevSrvsID:%llu%n", &id, &consumed) != 1 || path[consumed] != '\0') return 0;
    CFMutableDictionaryRef matching = IORegistryEntryIDMatching(id);
    if (!matching) return 0;
    return IOServiceGetMatchingService(MACH_PORT_NULL, matching); // Consumes matching.
#else
    (void)controller;
    return 0;
#endif
}
#endif

std::unique_ptr<DualSenseHidOutput> openDualSenseBluetoothOutput(SDL_GameController* controller)
{
#if (defined(_WIN32) || defined(__linux__) || defined(__APPLE__)) && SDL_VERSION_ATLEAST(2, 24, 0)
    if (!controller || SDL_GameControllerGetVendor(controller) != 0x054c ||
        (SDL_GameControllerGetProduct(controller) != 0x0ce6 &&
         SDL_GameControllerGetProduct(controller) != 0x0df2)) return nullptr;
    const char* path = SDL_GameControllerPath(controller);
    if (!path) return nullptr;

#ifdef _WIN32
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0);
    if (!count) return nullptr;
    std::vector<wchar_t> widePath(count);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, widePath.data(), count)) return nullptr;
    auto output = std::make_unique<WindowsHidOutput>();
    output->device = CreateFileW(widePath.data(), GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (output->device == INVALID_HANDLE_VALUE) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot open DualSense waveform output (Windows error %lu)", GetLastError());
        return nullptr;
    }
    HIDD_ATTRIBUTES attributes {};
    attributes.Size = sizeof(attributes);
    if (!HidD_GetAttributes(output->device, &attributes) || attributes.VendorID != 0x054c ||
        attributes.ProductID != SDL_GameControllerGetProduct(controller)) return nullptr;
    PHIDP_PREPARSED_DATA descriptor = nullptr;
    if (!HidD_GetPreparsedData(output->device, &descriptor)) return nullptr;
    HIDP_CAPS caps {};
    const auto status = HidP_GetCaps(descriptor, &caps);
    HidD_FreePreparsedData(descriptor);
    // These Sony devices expose 78-byte input reports on Bluetooth and
    // 64-byte input reports on USB. Reject USB, unrelated HID collections and
    // descriptors that cannot carry the waveform report; never match by name.
    if (status != HIDP_STATUS_SUCCESS || caps.UsagePage != 1 || caps.Usage != 5 ||
        caps.InputReportByteLength != 78 || caps.OutputReportByteLength < SAXENSE_REPORT_BYTES ||
        caps.OutputReportByteLength > 4096) return nullptr;
    output->buffer.resize(caps.OutputReportByteLength);
    output->completed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!output->completed) return nullptr;
#elif defined(__APPLE__)
    const io_service_t service = copyDualSenseHidService(controller);
    if (!service) return nullptr;
    auto output = std::make_unique<MacHidOutput>();
    output->device = IOHIDDeviceCreate(kCFAllocatorDefault, service);
    IOObjectRelease(service);
    if (!output->device) return nullptr;
    // Only the exact Sony pad, and only over Bluetooth: USB uses CoreAudio.
    const auto transport = hidString(output->device, CFSTR(kIOHIDTransportKey));
    const auto maxOutput = hidNumber(output->device, CFSTR(kIOHIDMaxOutputReportSizeKey));
    if (transport != "Bluetooth" || hidNumber(output->device, CFSTR(kIOHIDVendorIDKey)) != 0x054c ||
        hidNumber(output->device, CFSTR(kIOHIDProductIDKey)) != SDL_GameControllerGetProduct(controller) ||
        maxOutput < SAXENSE_REPORT_BYTES || maxOutput > 4096) return nullptr;
    output->maxReport = size_t(maxOutput);
    const IOReturn result = IOHIDDeviceOpen(output->device, kIOHIDOptionsTypeNone);
    if (result != kIOReturnSuccess) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot open DualSense waveform output (IOKit error 0x%x)", result);
        return nullptr;
    }
    output->opened = true;
#else
    auto output = std::make_unique<LinuxHidOutput>();
    output->device = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (output->device < 0) return nullptr;
    hidraw_devinfo info {};
    if (ioctl(output->device, HIDIOCGRAWINFO, &info) < 0 || info.bustype != BUS_BLUETOOTH ||
        info.vendor != 0x054c || info.product != SDL_GameControllerGetProduct(controller)) return nullptr;
#endif
    return output;
#else
    (void)controller;
    return nullptr;
#endif
}
