#pragma once

// Controller model for the arrival event (SunshineStream/Sunshine#6251): a host that advertises
// LI_FF_CONTROLLER_MODEL emulates the matching model in automatic mode. moonlight-common-c strips
// the model again for every other host, so this is safe to send unconditionally. Pure helper,
// unit-tested in tests/controllermodel (the SDL type lookup lives in gamepad.cpp).

#include <cstdint>

#include <Limelight.h>

namespace ControllerModel {

// The SDL_GameControllerType values that matter here, without depending on SDL
enum class PadKind {
    Other,
    Xbox360,
    XboxOne,     // SDL reports Xbox One and Xbox Series pads alike
    PS4,
    PS5,
    SwitchPro,
};

// Xbox Series pads SDL may still report as plain Xbox One. Microsoft's own IDs (USB and Bluetooth LE);
// third-party Series pads are recognised by their mapped Share button instead.
inline bool isXboxSeriesId(uint16_t vendorId, uint16_t productId)
{
    return vendorId == 0x045e && (productId == 0x0b12 || productId == 0x0b13);
}

// LI_CMODEL_* for a pad of the given family. hasShareButton: SDL maps the Share button of an
// Xbox Series pad as MISC1; an Xbox pad without it is reported as Xbox One, which is also what
// the host can then emulate faithfully (no Share button to forward).
inline uint8_t modelFor(uint8_t family, PadKind kind, uint16_t vendorId, uint16_t productId, bool hasShareButton)
{
    switch (kind) {
    case PadKind::Xbox360:
        return family == LI_CTYPE_XBOX ? LI_CMODEL_XBOX_360 : LI_CMODEL_UNSPECIFIED;
    case PadKind::XboxOne:
        if (family != LI_CTYPE_XBOX) return LI_CMODEL_UNSPECIFIED;
        return (hasShareButton || isXboxSeriesId(vendorId, productId)) ? LI_CMODEL_XBOX_SERIES : LI_CMODEL_XBOX_ONE;
    case PadKind::PS4:
        return family == LI_CTYPE_PS ? LI_CMODEL_DUALSHOCK4 : LI_CMODEL_UNSPECIFIED;
    case PadKind::PS5:
        return family == LI_CTYPE_PS ? LI_CMODEL_DUALSENSE : LI_CMODEL_UNSPECIFIED;
    case PadKind::SwitchPro:
        return family == LI_CTYPE_NINTENDO ? LI_CMODEL_SWITCH_PRO : LI_CMODEL_UNSPECIFIED;
    case PadKind::Other:
    default:
        return LI_CMODEL_UNSPECIFIED;
    }
}

// The arrival type byte: family in the low nibble, model in the high nibble
inline uint8_t arrivalType(uint8_t family, PadKind kind, uint16_t vendorId, uint16_t productId, bool hasShareButton)
{
    return LI_CTYPE_WITH_MODEL(family, modelFor(family, kind, vendorId, productId, hasShareButton));
}

} // namespace ControllerModel
