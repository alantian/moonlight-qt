#pragma once

// Pure conversions for the native Windows pen input (pen.cpp), kept free of Windows and SDL
// headers so the unit suite (tests/penmath) can check them on any platform.

#include <Limelight.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace PenMath {

// Windows pen pressure is 0..1024; the protocol wants 0..1 where 0.0 means "unknown".
inline float pressure(uint32_t windowsPressure)
{
    return (std::min)(windowsPressure / 1024.0f, 1.0f);
}

// Windows gives X/Y tilt (degrees, -90..90); the protocol wants the tilt from vertical
// (0..90 degrees) plus the azimuth (0..359 degrees). This is the exact inverse of the
// host-side conversion in Sunshine/Vibeshine:
//   tiltX = atan2(sin(-azimuth) * sin(tilt), cos(tilt))
//   tiltY = atan2(cos(-azimuth) * sin(tilt), cos(tilt))
inline void tiltAndAzimuth(int tiltX, int tiltY, uint8_t& tilt, uint16_t& rotation)
{
    const double pi = 3.14159265358979323846;
    double a = std::tan(tiltX * pi / 180.0);
    double b = std::tan(tiltY * pi / 180.0);
    double tiltDeg = std::atan(std::sqrt(a * a + b * b)) * 180.0 / pi;
    double azimuth = std::atan2(-a, b) * 180.0 / pi;
    if (azimuth < 0) {
        azimuth += 360.0;
    }
    tilt = (uint8_t)(std::min)(90L, std::lround(tiltDeg));
    rotation = (uint16_t)(std::lround(azimuth) % 360);
}

// The protocol event for one pen sample. lastSampleOfLeave: the newest sample of a
// WM_POINTERLEAVE message. The flags are the sample's POINTER_FLAG_DOWN/UP/INCONTACT/INRANGE.
inline uint8_t eventType(bool lastSampleOfLeave, bool down, bool up, bool inContact, bool inRange)
{
    if (lastSampleOfLeave) {
        return LI_TOUCH_EVENT_HOVER_LEAVE;
    }
    else if (down) {
        return LI_TOUCH_EVENT_DOWN;
    }
    else if (up) {
        return LI_TOUCH_EVENT_UP;
    }
    else if (inContact) {
        return LI_TOUCH_EVENT_MOVE;
    }
    else if (inRange) {
        return LI_TOUCH_EVENT_HOVER;
    }
    else {
        return LI_TOUCH_EVENT_HOVER_LEAVE;
    }
}

// Mouse input Windows synthesizes for a pen carries MI_WP_SIGNATURE (0xFF515700) in the
// message's extra info; bit 7 set means touch rather than pen.
inline bool isPenSignature(uintptr_t extraInfo)
{
    return (extraInfo & 0xFFFFFF00) == 0xFF515700 && !(extraInfo & 0x80);
}

}
