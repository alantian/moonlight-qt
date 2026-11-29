#include "rumbleshaper.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

#define HAPTIC_CURVE 0.5
#define HAPTIC_KICK_RISE (40.0 / 255.0)
#define HAPTIC_KICK_MS 40
#define HAPTIC_KICK_GAIN 1.3

RumbleShaper::RumbleShaper(const QString& feel, int intensityPercent)
    : m_Haptic(feel == QLatin1String(FEEL_HAPTIC)),
      m_Intensity(clampIntensity(intensityPercent))
{
    memset(m_Raw, 0, sizeof(m_Raw));
    memset(m_KickUntilMs, 0, sizeof(m_KickUntilMs));
    for (int i = 0; i < CONTROLLERS; i++) {
        for (int j = 0; j < CHANNELS; j++) {
            m_PreviousInput[i][j] = 0;
        }
    }
}

bool RumbleShaper::isIdentity(const QString& feel, int intensityPercent)
{
    return feel != QLatin1String(FEEL_HAPTIC) && clampIntensity(intensityPercent) == INTENSITY_DEFAULT;
}

int RumbleShaper::clampIntensity(int percent)
{
    return std::max(INTENSITY_MIN, std::min(INTENSITY_MAX, percent));
}

bool RumbleShaper::validController(int controllerNumber)
{
    return controllerNumber >= 0 && controllerNumber < CONTROLLERS;
}

void RumbleShaper::setRaw(int controllerNumber, Channel channel, uint16_t value)
{
    if (validController(controllerNumber)) {
        m_Raw[controllerNumber][channel] = value;
    }
}

uint16_t RumbleShaper::feel(int controllerNumber, Channel channel, int64_t nowMs)
{
    if (!validController(controllerNumber)) {
        return 0;
    }

    uint16_t value = m_Raw[controllerNumber][channel];
    if (!m_Haptic) {
        return value;
    }
    if (value == 0) {
        m_PreviousInput[controllerNumber][channel] = 0;
        m_KickUntilMs[controllerNumber][channel] = 0;
        return 0;
    }

    double input = value / 65535.0;
    if (input - m_PreviousInput[controllerNumber][channel] > HAPTIC_KICK_RISE) {
        m_KickUntilMs[controllerNumber][channel] = nowMs + HAPTIC_KICK_MS;
    }
    m_PreviousInput[controllerNumber][channel] = input;

    double shaped = std::pow(input, HAPTIC_CURVE);
    if (nowMs < m_KickUntilMs[controllerNumber][channel]) {
        shaped *= HAPTIC_KICK_GAIN;
    }

    // A non-zero host value never shapes to zero
    long rounded = std::lround(shaped * 0xFFFF);
    return (uint16_t)std::max(1L, std::min(0xFFFFL, rounded));
}

uint16_t RumbleShaper::scale(uint16_t felt) const
{
    if (m_Intensity == INTENSITY_DEFAULT) {
        return felt;
    }
    return (uint16_t)std::min(0xFFFF, (int)felt * m_Intensity / 100);
}

int64_t RumbleShaper::nextBoostEndMs(int controllerNumber, int64_t nowMs) const
{
    if (!validController(controllerNumber)) {
        return -1;
    }

    int64_t next = INT64_MAX;
    for (int i = 0; i < CHANNELS; i++) {
        int64_t kick = m_KickUntilMs[controllerNumber][i];
        if (kick > nowMs) {
            next = std::min(next, kick);
        }
    }
    return next == INT64_MAX ? -1 : next - nowMs;
}

bool RumbleShaper::isBoosting(int controllerNumber, Channel channel, int64_t nowMs) const
{
    return validController(controllerNumber) && m_KickUntilMs[controllerNumber][channel] > nowMs;
}
