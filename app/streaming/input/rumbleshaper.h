#pragma once

#include <QString>

#include <cstdint>

// Optional shaping of host rumble before it reaches a controller: a "rumble feel"
// envelope followed by a controller rumble intensity gain. The default (feel
// FEEL_ORIGINAL, intensity INTENSITY_DEFAULT) is the identity, and SdlInputHandler
// does not use a shaper at all in that case, so stock rumble is untouched.
//
// Values are the host's unsigned 16-bit strengths (low, high, left trigger, right trigger).
//
// Haptic feel (after DELOS-STREAM/DELOS-android@0f768dc3, same as the Android client's
// RumbleShaper): a square-root curve lifts quiet detail, and a rise of more than 40/255
// of full scale on a channel plays as a 40 ms 1.3x boost that then drops back at once.
// Channel history is per controller and per channel; a zero resets it.
//
// Used only from the SDL main thread.
class RumbleShaper
{
public:
    // Stored setting values, shared with the Android client (and DELOS); never rename them
    static constexpr const char* FEEL_ORIGINAL = "ORIGINAL";
    static constexpr const char* FEEL_HAPTIC = "haptic";

    static constexpr int INTENSITY_DEFAULT = 100;
    static constexpr int INTENSITY_MIN = 0;
    static constexpr int INTENSITY_MAX = 200;
    static constexpr int INTENSITY_STEP = 5;

    enum Channel {
        CHANNEL_LOW = 0,
        CHANNEL_HIGH,
        CHANNEL_LEFT_TRIGGER,
        CHANNEL_RIGHT_TRIGGER,
        CHANNELS
    };

    // Controller numbers are 0-15 on the wire
    static constexpr int CONTROLLERS = 16;

    RumbleShaper(const QString& feel, int intensityPercent);

    // True when the settings leave rumble exactly as the host sent it
    static bool isIdentity(const QString& feel, int intensityPercent);

    static int clampIntensity(int percent);

    // Records the host's latest raw strength for a channel
    void setRaw(int controllerNumber, Channel channel, uint16_t value);

    // Applies the feel to the channel's latest raw value at nowMs and advances its
    // history. Returns the felt strength before the intensity gain.
    uint16_t feel(int controllerNumber, Channel channel, int64_t nowMs);

    // The controller rumble intensity gain on a 16-bit strength
    uint16_t scale(uint16_t felt) const;

    // Milliseconds until the controller's next running boost ends, or -1 when none is running
    int64_t nextBoostEndMs(int controllerNumber, int64_t nowMs) const;

    // Whether a boost is running on the channel at nowMs
    bool isBoosting(int controllerNumber, Channel channel, int64_t nowMs) const;

private:
    static bool validController(int controllerNumber);

    bool m_Haptic;
    int m_Intensity;

    // Last raw host values and feel history, per controller and channel
    uint16_t m_Raw[CONTROLLERS][CHANNELS];
    double m_PreviousInput[CONTROLLERS][CHANNELS];
    int64_t m_KickUntilMs[CONTROLLERS][CHANNELS];
};
