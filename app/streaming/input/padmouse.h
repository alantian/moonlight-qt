#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// StreamLight 9.3.0 (3eaefd55): radial dead zone, speed in stream heights
// per second and subpixel carry. Called on the event thread, never the timer.
namespace PadMouse {
constexpr uint32_t IntervalMs = 8;

struct Motion {
    uint32_t lastTick;
    float carryX, carryY;
};

inline int take(float& carry, float amount)
{
    carry += amount;
    const int pixels = static_cast<int>(carry);
    carry -= pixels;
    return pixels;
}

inline void step(Motion& motion, uint32_t now, int rawX, int rawY, int height, int& dx, int& dy)
{
    const auto elapsed = std::min<uint32_t>(now - motion.lastTick, 30);
    motion.lastTick = now;
    const float x = rawX / 32767.0f;
    const float y = rawY / 32767.0f;
    const float length = std::sqrt(x * x + y * y);
    if (length <= 0.15f) {
        motion.carryX = motion.carryY = 0.0f;
        dx = dy = 0;
        return;
    }

    const float tilt = std::min<float>(1.0f, (length - 0.15f) / 0.80f);
    const float speed = 0.12f * tilt + 0.88f * std::pow(tilt, 2.5f);
    const float scale = 1.5f * height * speed * (elapsed / 1000.0f) / length;
    dx = take(motion.carryX, x * scale);
    dy = take(motion.carryY, y * scale);
}
}
