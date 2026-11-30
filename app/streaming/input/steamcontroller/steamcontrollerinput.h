// SPDX-License-Identifier: GPL-3.0-or-later
// Button bookkeeping for routing a Steam Controller (2026) link's state through SdlInputHandler's
// gamepad logic (quit / menu / stats / frametime combos, the in-stream menu, "Swap A/B and X/Y",
// mouse emulation) on the main thread: the link reports whole button masks, SdlInputHandler works
// on SDL button transitions. Pure functions, shared with tst_steamcontroller.
#pragma once

#include <Limelight.h>

#include <vector>

namespace SteamControllerInput {

// Set while the controller is merely held (grip sense, stick touch); not buttons. They reach the
// host with the state but take no part in the button combos, which match exact button sets.
const int HOLD_SENSE_FLAGS = LEFT_GRIP_TOUCH_FLAG | RIGHT_GRIP_TOUCH_FLAG | LEFT_STICK_TOUCH_FLAG | RIGHT_STICK_TOUCH_FLAG;

inline int holdSense(int flags) { return flags & HOLD_SENSE_FLAGS; }
inline int buttons(int flags) { return flags & ~HOLD_SENSE_FLAGS; }

// "Swap A/B and X/Y gamepad buttons" applied to a whole mask (SDL pads swap per button event).
inline int swapFaceFlags(int flags)
{
    int out = flags & ~(A_FLAG | B_FLAG | X_FLAG | Y_FLAG);
    if (flags & A_FLAG) out |= B_FLAG;
    if (flags & B_FLAG) out |= A_FLAG;
    if (flags & X_FLAG) out |= Y_FLAG;
    if (flags & Y_FLAG) out |= X_FLAG;
    return out;
}

// The reconnect overlay's "Press Esc or controller B to cancel": B or Back went down (raw
// buttons, as SDL pads are checked there before any swap).
inline bool reconnectCancelPressed(int previousButtons, int buttonFlags)
{
    return ((buttonFlags & ~previousButtons) & (B_FLAG | BACK_FLAG)) != 0;
}

struct Transition {
    int button;     // index into the button map (SDL_GameControllerButton)
    bool pressed;
};

// The buttons of `map` (SDL button -> Limelight flag, `count` entries) whose flag changed from
// `previous` to `next`: releases first, then presses, each in map order, so a combo completed in
// one report is seen with exactly its buttons down. Changed flags no map entry covers (pad and
// trigger clicks) are returned in `unmapped`; they are plain input.
inline std::vector<Transition> transitions(int previous, int next, const int* map, int count, int& unmapped)
{
    std::vector<Transition> out;
    int changed = buttons(previous ^ next);
    int mapped = 0;
    for (int b = 0; b < count; b++) mapped |= map[b];
    unmapped = changed & ~mapped;
    for (int pass = 0; pass < 2; pass++) {
        const bool pressed = pass == 1;
        for (int b = 0; b < count; b++) {
            if ((changed & map[b]) && ((next & map[b]) != 0) == pressed) {
                out.push_back({b, pressed});
            }
        }
    }
    return out;
}

}
