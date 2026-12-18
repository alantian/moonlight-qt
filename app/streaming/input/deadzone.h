#pragma once

#include <cmath>

// "Stick outer dead zone" and "Trigger dead zone" (after RamazanKara/nightjar 70fae2398 and
// 1e6fb4d27). Same rules on every client (docs/glossary.md in the workspace):
//  - Stick outer dead zone (0-50 %, 0 = off): a stick deflected to (1 - outer) of full travel
//    already sends full deflection, the travel below is stretched to match, the direction is kept.
//    Input at or beyond full travel (square gates) is passed unchanged.
//  - Trigger dead zone (0-30 %, 0 = off): travel up to the dead zone reads as released, the
//    rest is stretched so a fully pulled trigger still sends full.
// Kept free of SDL so the rules can be unit tested alone.
namespace GamepadDeadzone
{
    static constexpr int k_MaxStickOuter = 50;
    static constexpr int k_MaxTrigger = 30;

    static inline int clampStickOuter(int percent)
    {
        return percent < 0 ? 0 : (percent > k_MaxStickOuter ? k_MaxStickOuter : percent);
    }

    static inline int clampTrigger(int percent)
    {
        return percent < 0 ? 0 : (percent > k_MaxTrigger ? k_MaxTrigger : percent);
    }

    // x, y: a stick in -32767..32767 (either Y sign convention, the rule is circular)
    static inline void applyStickOuter(short& x, short& y, int outerPercent)
    {
        outerPercent = clampStickOuter(outerPercent);
        if (outerPercent == 0) {
            return;
        }

        const double fx = x / 32767.0, fy = y / 32767.0;
        const double magnitude = std::sqrt(fx * fx + fy * fy);
        if (magnitude <= 0.0 || magnitude >= 1.0) {
            return;
        }

        double target = magnitude / (1.0 - outerPercent / 100.0);
        if (target > 1.0) {
            target = 1.0;
        }
        const double factor = target / magnitude;
        auto scale = [factor](double v) -> short {
            double r = std::round(v * factor * 32767.0);
            if (r > 32767.0) r = 32767.0;
            if (r < -32767.0) r = -32767.0;
            return (short)r;
        };
        x = scale(fx);
        y = scale(fy);
    }

    // value: a trigger in 0..255
    static inline unsigned char applyTrigger(unsigned char value, int percent)
    {
        percent = clampTrigger(percent);
        if (percent == 0) {
            return value;
        }

        const int edge = percent * 255 / 100;
        if (value <= edge) {
            return 0;
        }
        return (unsigned char)(((int)value - edge) * 255 / (255 - edge));
    }
}
