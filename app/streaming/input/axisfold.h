#pragma once

// Decides how many queued gamepad axis events handleControllerAxisEvent() may fold into
// a single gamepad state update. Kept free of SDL types so the rule can be tested alone.
namespace AxisFold
{
    enum class Kind {
        // An SDL_CONTROLLERAXISMOTION event
        ControllerAxis,

        // A raw joystick input event (axis, ball, hat or button) that we don't handle
        RawJoystickInput,

        // Anything else
        Other,
    };

    struct QueuedEvent {
        Kind kind;

        // The joystick instance ID (ControllerAxis only)
        int which;
    };

    // The most queued events we look at when batching
    static constexpr int k_MaxPeek = 32;

    // Returns how many of the queued events (in queue order) can be folded into the axis
    // update of gamepad 'which': the axis events of that gamepad before anything else is
    // queued. Folding an axis event from behind another event (like a button press) would
    // send the newer stick or trigger values ahead of that event, so we stop at the first
    // event that isn't one of our axis events.
    //
    // Raw joystick input events are skipped because we don't send them to the host and SDL
    // can queue one next to each gamepad event (with sdl2-compat, each gamepad axis event is
    // immediately followed by the joystick axis event it came from), so stopping at them
    // would disable batching entirely.
    static inline int countFoldable(const QueuedEvent* queue, int count, int which)
    {
        int foldable = 0;

        for (int i = 0; i < count; i++) {
            if (queue[i].kind == Kind::RawJoystickInput) {
                continue;
            }
            else if (queue[i].kind != Kind::ControllerAxis || queue[i].which != which) {
                break;
            }

            foldable++;
        }

        return foldable;
    }
}
