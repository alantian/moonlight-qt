#include "streaming/session.h"
#include <ControllerHaptics.h>
#include <ControllerSpeakerPcm.h>
#include "streaming/input/axisfold.h"
#include "streaming/input/menuclosemask.h"

#include <Limelight.h>
#include "SDL_compat.h"
#include "settings/mappingmanager.h"
#include "utils.h"
#include "streaming/input/controllermodel.h"
#include "streaming/input/dualsensehaptics.h"
#include "streaming/input/steamcontroller/steamcontrollerhost.h"
#include "streaming/input/steamcontroller/steamcontrollerinput.h"

#include <QtMath>

#include <algorithm>
#include <stdlib.h>
#include <string.h>

// How long the Start button must be pressed to toggle mouse emulation
#define MOUSE_EMULATION_LONG_PRESS_TIME 750

// How long between polling the gamepad to send virtual mouse input
#define MOUSE_EMULATION_POLLING_INTERVAL 50

// Determines how fast the mouse will move each interval
#define MOUSE_EMULATION_MOTION_MULTIPLIER 4

// Determines the maximum motion amount before allowing movement
#define MOUSE_EMULATION_DEADZONE 2

// Haptic capabilities (in addition to those from SDL_HapticQuery())
#define ML_HAPTIC_GC_RUMBLE         (1U << 16)
#define ML_HAPTIC_SIMPLE_RUMBLE     (1U << 17)
#define ML_HAPTIC_GC_TRIGGER_RUMBLE (1U << 18)

const int SdlInputHandler::k_ButtonMap[] = {
    A_FLAG, B_FLAG, X_FLAG, Y_FLAG,
    BACK_FLAG, SPECIAL_FLAG, PLAY_FLAG,
    LS_CLK_FLAG, RS_CLK_FLAG,
    LB_FLAG, RB_FLAG,
    UP_FLAG, DOWN_FLAG, LEFT_FLAG, RIGHT_FLAG,
    MISC_FLAG,
    PADDLE1_FLAG, PADDLE2_FLAG, PADDLE3_FLAG, PADDLE4_FLAG,
    TOUCHPAD_FLAG,
};

GamepadState*
SdlInputHandler::findStateForGamepad(SDL_JoystickID id)
{
    int i;

    for (i = 0; i < MAX_GAMEPADS; i++) {
        if (!m_GamepadState[i].steamOwned && m_GamepadState[i].controller != nullptr && m_GamepadState[i].jsId == id) {
            SDL_assert(!m_MultiController || m_GamepadState[i].index == i);
            return &m_GamepadState[i];
        }
    }

    // We can get a spurious removal event if the device is removed
    // before or during SDL_GameControllerOpen(). This is fine to ignore.
    return nullptr;
}

static int emulatedMouseButtonForControllerButton(Uint8 button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_A:
        return BUTTON_LEFT;
    case SDL_CONTROLLER_BUTTON_B:
        return BUTTON_RIGHT;
    case SDL_CONTROLLER_BUTTON_X:
        return BUTTON_MIDDLE;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        return BUTTON_X1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
        return BUTTON_X2;
    default:
        return 0;
    }
}

static void releaseEmulatedMouseButtons(GamepadState* state)
{
    for (int button = BUTTON_LEFT; button <= BUTTON_X2; button++) {
        if (state->emulatedMouseButtons & (1U << button)) {
            LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, button);
        }
    }
    state->emulatedMouseButtons = 0;
}

void SdlInputHandler::releaseAllEmulatedMouseButtons()
{
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].mouseEmulationTimer != 0) {
            releaseEmulatedMouseButtons(&m_GamepadState[i]);
        }
    }
    resetTouchState();
}

static int getGamepadButtons(GamepadState* state)
{
    // Buttons held since the in-stream menu closed stay off the host until released
    const int held = MenuCloseMask::visible(state->buttons, state->menuCloseMask);

    // Handle Select+PS as the clickpad button on PS4/5 controllers without a clickpad mapping
    int buttons = held | state->steamHoldFlags;
    if (state->clickpadButtonEmulationEnabled) {
        if (held == (BACK_FLAG | SPECIAL_FLAG)) {
            buttons = TOUCHPAD_FLAG;
            state->emulatedClickpadButtonDown = true;
        }
        else if (state->emulatedClickpadButtonDown) {
            buttons &= ~TOUCHPAD_FLAG;
            state->emulatedClickpadButtonDown = false;
        }
    }

    return buttons;
}

static void mergeStick(short& x, short& y, short otherX, short otherY)
{
    // Compare squared deflection in 64-bit math to avoid overflow on -32768
    // and avoid letting minor drift on one axis override larger deflection on the other.
    if ((int64_t)x * x + (int64_t)y * y < (int64_t)otherX * otherX + (int64_t)otherY * otherY) {
        x = otherX;
        y = otherY;
    }
}

void SdlInputHandler::sendGamepadState(GamepadState* state)
{
    SDL_assert(m_GamepadMask == 0x1 || m_MultiController);

    int buttons = 0;
    unsigned char lt = 0;
    unsigned char rt = 0;
    short lsX = 0;
    short lsY = 0;
    short rsX = 0;
    short rsY = 0;

    if (m_MultiController) {
        if (state->mouseEmulationTimer == 0) {
            buttons = getGamepadButtons(state);
            lt = state->lt;
            rt = state->rt;
            lsX = state->lsX;
            lsY = state->lsY;
            rsX = state->rsX;
            rsY = state->rsY;
        }
    }
    else {
        // When in single controller mode, merge all active gamepad state together
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            GamepadState* other = &m_GamepadState[i];
            if ((!other->steamOwned && other->controller == nullptr) || other->mouseEmulationTimer != 0) {
                continue;
            }

            if (other->index == state->index) {
                buttons |= getGamepadButtons(other);
                lt = qMax(lt, other->lt);
                rt = qMax(rt, other->rt);
                mergeStick(lsX, lsY, other->lsX, other->lsY);
                mergeStick(rsX, rsY, other->rsX, other->rsY);
            }
        }
    }

    // "Stick outer dead zone" / "Trigger dead zone" (both off by default), on the merged state
    GamepadDeadzone::applyStickOuter(lsX, lsY, m_StickOuterDeadzone);
    GamepadDeadzone::applyStickOuter(rsX, rsY, m_StickOuterDeadzone);
    lt = GamepadDeadzone::applyTrigger(lt, m_TriggerDeadzone);
    rt = GamepadDeadzone::applyTrigger(rt, m_TriggerDeadzone);

#if HAVE_STEAM_CONTROLLER_DRIVER
    if (state->steamOwned) {
        // Through the bridge: only while the slot is announced to the current host connection
        // and Steam input is not held back (also in single-controller mode, merged as above).
        const int slot = (int)(state - m_GamepadState);
        if (m_SteamLinks[slot]) {
            SteamControllerHost::sendState(*m_SteamLinks[slot], m_SteamLinkGeneration[slot],
                                           buttons, lt, rt, lsX, lsY, rsX, rsY);
        }
        return;
    }
#endif

    LiSendMultiControllerEvent(state->index,
                               m_GamepadMask,
                               buttons,
                               lt,
                               rt,
                               lsX,
                               lsY,
                               rsX,
                               rsY);
}

void SdlInputHandler::sendNeutralGamepadState(GamepadState* state)
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (state->steamOwned) {
        const int slot = (int)(state - m_GamepadState);
        if (m_SteamLinks[slot]) {
            SteamControllerHost::sendState(*m_SteamLinks[slot], m_SteamLinkGeneration[slot], 0, 0, 0, 0, 0, 0, 0);
        }
        return;
    }
#endif
    LiSendMultiControllerEvent(state->index, m_GamepadMask,
                               0, 0, 0, 0, 0, 0, 0);
}

bool SdlInputHandler::anyGamepadAttached() const
{
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr || m_GamepadState[i].steamOwned) {
            return true;
        }
    }
    return false;
}

void SdlInputHandler::sendGamepadBatteryState(GamepadState* state, SDL_JoystickPowerLevel level)
{
    uint8_t batteryPercentage;
    uint8_t batteryState;

    // SDL's battery reporting capabilities are quite limited. Notably, we cannot
    // tell the battery level while charging (or even if a battery is present).
    // We also cannot tell the percentage of charge exactly in any case.
    switch (level)
    {
    case SDL_JOYSTICK_POWER_UNKNOWN:
        batteryState = LI_BATTERY_STATE_UNKNOWN;
        batteryPercentage = LI_BATTERY_PERCENTAGE_UNKNOWN;
        break;
    case SDL_JOYSTICK_POWER_WIRED:
        batteryState = LI_BATTERY_STATE_CHARGING;
        batteryPercentage = LI_BATTERY_PERCENTAGE_UNKNOWN;
        break;
    case SDL_JOYSTICK_POWER_EMPTY:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 5;
        break;
    case SDL_JOYSTICK_POWER_LOW:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 20;
        break;
    case SDL_JOYSTICK_POWER_MEDIUM:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 50;
        break;
    case SDL_JOYSTICK_POWER_FULL:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 90;
        break;
    default:
        return;
    }

    LiSendControllerBatteryEvent(state->index, batteryState, batteryPercentage);
}

Uint32 SdlInputHandler::mouseEmulationTimerCallback(Uint32 interval, void *param)
{
    // Push an event to the main thread to avoid racing with GamepadState updates or teardown
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_MOUSE_EMULATION_TICK;
    event.user.data1 = param;
    SDL_PushEvent(&event);

    return interval;
}

void SdlInputHandler::handleMouseEmulationTick(int slot)
{
    if (slot < 0 || slot >= MAX_GAMEPADS) {
        return;
    }

    GamepadState* gamepad = &m_GamepadState[slot];
    if ((!gamepad->steamOwned && gamepad->controller == nullptr) || gamepad->mouseEmulationTimer == 0) {
        return;
    }

    if (m_StreamMenuOpen ||
        (!m_BackgroundGamepad && !(SDL_GetWindowFlags(m_Window) & SDL_WINDOW_INPUT_FOCUS))) {
        gamepad->mouseMotion = {SDL_GetTicks(), 0, 0};
        return;
    }

    int rawX;
    int rawY;

    // Determine which analog stick is currently receiving the strongest input
    if (abs(gamepad->lsX) + abs(gamepad->lsY) > abs(gamepad->rsX) + abs(gamepad->rsY)) {
        rawX = gamepad->lsX;
        rawY = -gamepad->lsY;
    }
    else {
        rawX = gamepad->rsX;
        rawY = -gamepad->rsY;
    }

    if (m_SmoothGamepadMouse) {
        int deltaX, deltaY;
        PadMouse::step(gamepad->mouseMotion, SDL_GetTicks(), rawX, rawY, m_StreamHeight, deltaX, deltaY);
        if (deltaX || deltaY) LiSendMouseMoveEvent((short)deltaX, (short)deltaY);
        return;
    }

    // Produce a base vector for mouse movement with increased speed as we deviate further from center
    float deltaX = qPow(rawX / 32766.0f * MOUSE_EMULATION_MOTION_MULTIPLIER, 3);
    float deltaY = qPow(rawY / 32766.0f * MOUSE_EMULATION_MOTION_MULTIPLIER, 3);

    // Enforce deadzones
    deltaX = deltaX > MOUSE_EMULATION_DEADZONE ? deltaX - MOUSE_EMULATION_DEADZONE :
             deltaX < -MOUSE_EMULATION_DEADZONE ? deltaX + MOUSE_EMULATION_DEADZONE : 0;
    deltaY = deltaY > MOUSE_EMULATION_DEADZONE ? deltaY - MOUSE_EMULATION_DEADZONE :
             deltaY < -MOUSE_EMULATION_DEADZONE ? deltaY + MOUSE_EMULATION_DEADZONE : 0;

    if (deltaX != 0 || deltaY != 0) {
        LiSendMouseMoveEvent((short)deltaX, (short)deltaY);
    }
}

static void updateAnalogStickAxis(short& value, short newValue, bool& dirty)
{
#ifdef STEAM_LINK
    // Use a deadzone on Steam Link to reduce CPU usage from idle joysticks
    newValue = abs(newValue) < 1500 ? 0 : newValue;
#endif
    dirty |= (newValue != value);
    value = newValue;
}

static void updateTriggerAxis(unsigned char& value, unsigned char newValue, bool& dirty)
{
#ifdef STEAM_LINK
    // Use a deadzone on Steam Link to reduce CPU usage from idle joysticks
    newValue = newValue < 10 ? 0 : newValue;
#endif
    dirty |= (newValue != value);
    value = newValue;
}

void SdlInputHandler::handleControllerAxisEvent(SDL_ControllerAxisEvent* event)
{
    SDL_JoystickID gameControllerId = event->which;
    GamepadState* state = findStateForGamepad(gameControllerId);
    if (state == NULL) {
        return;
    }

    // Batch pending axis motion events for this gamepad to save CPU time. We can only
    // batch the ones queued before any other event (except raw joystick events), otherwise
    // we'd send newer axis values before an earlier button press.
    int foldable;
    {
        SDL_Event queuedEvents[AxisFold::k_MaxPeek];
        AxisFold::QueuedEvent queue[AxisFold::k_MaxPeek];
        int count = SDL_PeepEvents(queuedEvents, AxisFold::k_MaxPeek, SDL_PEEKEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT);

        for (int i = 0; i < count; i++) {
            switch (queuedEvents[i].type) {
            case SDL_CONTROLLERAXISMOTION:
                queue[i] = { AxisFold::Kind::ControllerAxis, (int)queuedEvents[i].caxis.which };
                break;
            case SDL_JOYAXISMOTION:
            case SDL_JOYBALLMOTION:
            case SDL_JOYHATMOTION:
            case SDL_JOYBUTTONDOWN:
            case SDL_JOYBUTTONUP:
                queue[i] = { AxisFold::Kind::RawJoystickInput, -1 };
                break;
            default:
                queue[i] = { AxisFold::Kind::Other, -1 };
                break;
            }
        }

        foldable = AxisFold::countFoldable(queue, qMax(count, 0), gameControllerId);
    }

    SDL_Event nextEvent;
    bool dirty = false;
    for (;;) {
        switch (event->axis)
        {
            case SDL_CONTROLLER_AXIS_LEFTX:
                updateAnalogStickAxis(state->lsX, event->value, dirty);
                break;
            case SDL_CONTROLLER_AXIS_LEFTY:
                // Signed values have one more negative value than
                // positive value, so inverting the sign on -32768
                // could actually cause the value to overflow and
                // wrap around to be negative again. Avoid that by
                // capping the value at 32767.
                updateAnalogStickAxis(state->lsY, -qMax(event->value, (short)-32767), dirty);
                break;
            case SDL_CONTROLLER_AXIS_RIGHTX:
                updateAnalogStickAxis(state->rsX, event->value, dirty);
                break;
            case SDL_CONTROLLER_AXIS_RIGHTY:
                updateAnalogStickAxis(state->rsY, -qMax(event->value, (short)-32767), dirty);
                break;
            case SDL_CONTROLLER_AXIS_TRIGGERLEFT:
                updateTriggerAxis(state->lt, (unsigned char)(event->value * 255UL / 32767), dirty);
                break;
            case SDL_CONTROLLER_AXIS_TRIGGERRIGHT:
                updateTriggerAxis(state->rt, (unsigned char)(event->value * 255UL / 32767), dirty);
                break;
            default:
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Unhandled controller axis: %d",
                            event->axis);
                break;
        }

        // Remove the next event to batch. Since no other controller axis event is queued
        // ahead of the ones we counted, the first one in the queue is the next of them.
        if (foldable-- <= 0 ||
                SDL_PeepEvents(&nextEvent, 1, SDL_GETEVENT, SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERAXISMOTION) <= 0) {
            break;
        }

        event = &nextEvent.caxis;
    }

    // Only send the gamepad state to the host if it's not in mouse emulation mode
    // (nor while the in-stream menu owns the gamepad)
    if (state->mouseEmulationTimer == 0 && dirty && !m_StreamMenuOpen) {
        sendGamepadState(state);
    }
}

void SdlInputHandler::handleControllerButtonEvent(SDL_ControllerButtonEvent* event)
{
    if (event->button >= SDL_arraysize(k_ButtonMap)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "No mapping for gamepad button: %u",
                    event->button);
        return;
    }

    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    processControllerButton(state, event);
}

void SdlInputHandler::processControllerButton(GamepadState* state, SDL_ControllerButtonEvent* event)
{
    if (m_SwapFaceButtons) {
        switch (event->button) {
        case SDL_CONTROLLER_BUTTON_A:
            event->button = SDL_CONTROLLER_BUTTON_B;
            break;
        case SDL_CONTROLLER_BUTTON_B:
            event->button = SDL_CONTROLLER_BUTTON_A;
            break;
        case SDL_CONTROLLER_BUTTON_X:
            event->button = SDL_CONTROLLER_BUTTON_Y;
            break;
        case SDL_CONTROLLER_BUTTON_Y:
            event->button = SDL_CONTROLLER_BUTTON_X;
            break;
        }
    }

    // Any later press or release of a button held when the in-stream menu closed unmasks it
    // (closeStreamMenu() sets the mask after this, for the press that closes the menu)
    MenuCloseMask::onButtonEvent(state->menuCloseMask, k_ButtonMap[event->button]);

    // While the in-stream menu is open it owns the gamepad buttons
    if (handleStreamMenuButton(state, event)) {
        return;
    }

    if (event->state == SDL_PRESSED) {
        state->buttons |= k_ButtonMap[event->button];

        if (event->button == SDL_CONTROLLER_BUTTON_START) {
            state->lastStartDownTime = SDL_GetTicks();
        }
        else if (state->mouseEmulationTimer != 0) {
            int emulatedButton = emulatedMouseButtonForControllerButton(event->button);
            if (emulatedButton != 0) {
                state->emulatedMouseButtons |= (1U << emulatedButton);
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, emulatedButton);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_UP) {
                LiSendScrollEvent(1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
                LiSendScrollEvent(-1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
                LiSendHScrollEvent(1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
                LiSendHScrollEvent(-1);
            }
        }
    }
    else {
        state->buttons &= ~k_ButtonMap[event->button];

        if (event->button == SDL_CONTROLLER_BUTTON_START) {
            if (SDL_GetTicks() - state->lastStartDownTime > MOUSE_EMULATION_LONG_PRESS_TIME) {
                if (state->mouseEmulationTimer != 0) {
                    releaseEmulatedMouseButtons(state);
                    SDL_RemoveTimer(state->mouseEmulationTimer);
                    state->mouseEmulationTimer = 0;

                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Mouse emulation deactivated");
                    Session::get()->notifyMouseEmulationMode(false);
                }
                else if (m_GamepadMouse) {
                    void* slotParam = (void*)(uintptr_t)(state - m_GamepadState);
                    state->mouseMotion = {SDL_GetTicks(), 0, 0};
                    const Uint32 interval = m_SmoothGamepadMouse ? PadMouse::IntervalMs : MOUSE_EMULATION_POLLING_INTERVAL;
                    state->mouseEmulationTimer = SDL_AddTimer(interval, SdlInputHandler::mouseEmulationTimerCallback, slotParam);

                    // Send a neutral state for this gamepad before suppressing updates
                    sendGamepadState(state);

                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Mouse emulation active");
                    Session::get()->notifyMouseEmulationMode(true);
                }
            }
        }
        else if (state->mouseEmulationTimer != 0) {
            int emulatedButton = emulatedMouseButtonForControllerButton(event->button);
            if (emulatedButton != 0 && (state->emulatedMouseButtons & (1U << emulatedButton))) {
                state->emulatedMouseButtons &= ~(1U << emulatedButton);
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, emulatedButton);
            }
        }
    }

    // Handle Start+Select+L1+R1 as a gamepad quit combo
    if (state->buttons == (PLAY_FLAG | BACK_FLAG | LB_FLAG | RB_FLAG) && qgetenv("NO_GAMEPAD_QUIT") != "1") {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected quit gamepad button combo");

        // Push a quit event to the main loop
        SDL_Event event;
        event.type = SDL_QUIT;
        event.quit.timestamp = SDL_GetTicks();
        SDL_PushEvent(&event);

        // Clear buttons down on this gamepad
        sendNeutralGamepadState(state);
        return;
    }

    // Handle Select+L1+R1+X as a gamepad overlay combo
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | X_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected stats toggle gamepad combo");

        // Toggle the stats overlay
        Session::get()->getOverlayManager().setOverlayState(Overlay::OverlayDebug,
                                                            !Session::get()->getOverlayManager().isStatsEnabled());

        // Clear buttons down on this gamepad
        sendNeutralGamepadState(state);
        return;
    }

    // Handle Select+L1+R1+A (Cross) as the in-stream menu combo
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | A_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected stream menu gamepad combo");

        // Clears the buttons down on every gamepad
        openStreamMenu();
        return;
    }

    // Handle Select+L1+R1+Y (Triangle) as the frametime graph combo
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | Y_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected frametime graph toggle gamepad combo");

        Session::get()->getOverlayManager().setTimingGraphState(
            !Session::get()->getOverlayManager().isTimingGraphEnabled());

        // Clear buttons down on this gamepad
        sendNeutralGamepadState(state);
        return;
    }

    // Only send the gamepad state to the host if it's not in mouse emulation mode
    if (state->mouseEmulationTimer == 0) {
        sendGamepadState(state);
    }
}

#if SDL_VERSION_ATLEAST(2, 0, 14)

void SdlInputHandler::handleControllerSensorEvent(SDL_ControllerSensorEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    switch (event->sensor) {
    case SDL_SENSOR_ACCEL:
        if (state->accelReportPeriodMs &&
                SDL_TICKS_PASSED(event->timestamp, state->lastAccelEventTime + state->accelReportPeriodMs) &&
                memcmp(event->data, state->lastAccelEventData, sizeof(event->data)) != 0) {
            memcpy(state->lastAccelEventData, event->data, sizeof(event->data));
            state->lastAccelEventTime = event->timestamp;

            LiSendControllerMotionEvent((uint8_t)state->index, LI_MOTION_TYPE_ACCEL, event->data[0], event->data[1], event->data[2]);
        }
        break;
    case SDL_SENSOR_GYRO:
        if (state->gyroReportPeriodMs &&
                SDL_TICKS_PASSED(event->timestamp, state->lastGyroEventTime + state->gyroReportPeriodMs) &&
                memcmp(event->data, state->lastGyroEventData, sizeof(event->data)) != 0) {
            memcpy(state->lastGyroEventData, event->data, sizeof(event->data));
            state->lastGyroEventTime = event->timestamp;

            // Convert rad/s to deg/s
            LiSendControllerMotionEvent((uint8_t)state->index, LI_MOTION_TYPE_GYRO,
                                        event->data[0] * 57.2957795f,
                                        event->data[1] * 57.2957795f,
                                        event->data[2] * 57.2957795f);
        }
        break;
    }
}

void SdlInputHandler::handleControllerTouchpadEvent(SDL_ControllerTouchpadEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    uint8_t eventType;
    switch (event->type) {
    case SDL_CONTROLLERTOUCHPADDOWN:
        eventType = LI_TOUCH_EVENT_DOWN;
        break;
    case SDL_CONTROLLERTOUCHPADUP:
        eventType = LI_TOUCH_EVENT_UP;
        break;
    case SDL_CONTROLLERTOUCHPADMOTION:
        eventType = LI_TOUCH_EVENT_MOVE;
        break;
    default:
        return;
    }

    LiSendControllerTouchEvent2((uint8_t)state->index, eventType,
                                (uint8_t)event->touchpad, event->finger,
                                event->x, event->y, event->pressure);
}

#endif

#if SDL_VERSION_ATLEAST(2, 24, 0)

void SdlInputHandler::handleJoystickBatteryEvent(SDL_JoyBatteryEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    sendGamepadBatteryState(state, event->level);
}

#endif

uint8_t SdlInputHandler::moonlightControllerType(SDL_GameController* controller)
{
    switch (SDL_GameControllerGetType(controller)) {
    case SDL_CONTROLLER_TYPE_XBOX360:
    case SDL_CONTROLLER_TYPE_XBOXONE:
        return LI_CTYPE_XBOX;
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
    case SDL_CONTROLLER_TYPE_PS5:
        return LI_CTYPE_PS;
#ifdef SDL_CONTROLLER_TYPE_STEAMDECK
    case SDL_CONTROLLER_TYPE_STEAMDECK:
        return LI_CTYPE_STEAM;
#endif
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
#if SDL_VERSION_ATLEAST(2, 24, 0)
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
#endif
        return LI_CTYPE_NINTENDO;
    default:
        // These Steam Controller VID/PID combos come from SDL's controller_list.h
        // TODO: Use SDL_GAMEPAD_TYPE_STEAM on SDL 3.6+
        if (SDL_GameControllerGetVendor(controller) == 0x28de) {
            switch (SDL_GameControllerGetProduct(controller)) {
            case 0x1101:
            case 0x1102:
            case 0x1105:
            case 0x1106:
            case 0x1142:
            case 0x1201:
            case 0x1202:
            case 0x1205:
            case 0x1302:
            case 0x1303:
            case 0x1304:
            case 0x1305:
                return LI_CTYPE_STEAM;
            default:
                break;
            }
        }
        return LI_CTYPE_UNKNOWN;
    }
}

#if SDL_VERSION_ATLEAST(2, 0, 14)
static ControllerModel::PadKind controllerModelKind(SDL_GameController* controller)
{
    switch (SDL_GameControllerGetType(controller)) {
    case SDL_CONTROLLER_TYPE_XBOX360:
        return ControllerModel::PadKind::Xbox360;
    case SDL_CONTROLLER_TYPE_XBOXONE:
        return ControllerModel::PadKind::XboxOne;
    case SDL_CONTROLLER_TYPE_PS4:
        return ControllerModel::PadKind::PS4;
    case SDL_CONTROLLER_TYPE_PS5:
        return ControllerModel::PadKind::PS5;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
        return ControllerModel::PadKind::SwitchPro;
    default:
        return ControllerModel::PadKind::Other;
    }
}
#endif

void SdlInputHandler::sendControllerArrival(GamepadState* state)
{
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (state == nullptr || state->controller == nullptr) {
        return;
    }

    uint32_t supportedButtonFlags = 0;
    for (int i = 0; i < (int)SDL_arraysize(k_ButtonMap); i++) {
        if (SDL_GameControllerHasButton(state->controller, (SDL_GameControllerButton)i)) {
            supportedButtonFlags |= k_ButtonMap[i];
        }
    }

    uint32_t hapticCaps = 0;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    hapticCaps |= SDL_GameControllerHasRumble(state->controller) ? ML_HAPTIC_GC_RUMBLE : 0;
    hapticCaps |= SDL_GameControllerHasRumbleTriggers(state->controller) ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#endif

    uint32_t capabilities = 0;
    if (SDL_GameControllerGetBindForAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT).bindType == SDL_CONTROLLER_BINDTYPE_AXIS ||
        SDL_GameControllerGetBindForAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT).bindType == SDL_CONTROLLER_BINDTYPE_AXIS) {
        capabilities |= LI_CCAP_ANALOG_TRIGGERS;
    }
    if (hapticCaps & ML_HAPTIC_GC_RUMBLE) {
        capabilities |= LI_CCAP_RUMBLE;
    }
    if (hapticCaps & ML_HAPTIC_GC_TRIGGER_RUMBLE) {
        capabilities |= LI_CCAP_TRIGGER_RUMBLE;
    }
    if (SDL_GameControllerGetNumTouchpads(state->controller) > 0) {
        capabilities |= LI_CCAP_TOUCHPAD;
        if (SDL_GameControllerGetNumTouchpads(state->controller) > 1) {
            capabilities |= LI_CCAP_DUAL_TOUCHPAD;
        }
    }
    if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_ACCEL)) {
        capabilities |= LI_CCAP_ACCEL;
    }
    if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_GYRO)) {
        capabilities |= LI_CCAP_GYRO;
    }
    if (SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(state->controller)) != SDL_JOYSTICK_POWER_UNKNOWN || SDL_VERSION_ATLEAST(2, 24, 0)) {
        capabilities |= LI_CCAP_BATTERY_STATE;
    }
    if (SDL_GameControllerHasLED(state->controller)) {
        capabilities |= LI_CCAP_RGB_LED;
    }

    uint8_t type = moonlightControllerType(state->controller);

    if (state->hapticsAttached) capabilities |= LI_CCAP_HAPTICS_PCM;
    const uint64_t speakerOwner = DualSenseHaptics::speakerOwner(state->index);
    if (state->speakerPcmAttached && speakerOwner && type == LI_CTYPE_PS)
      capabilities |= LI_CCAP_PS_SPEAKER_PCM;

    // The model (high nibble) reaches only hosts that advertise LI_FF_CONTROLLER_MODEL;
    // moonlight-common-c sends everyone else the plain family.
    const uint8_t arrivalType = ControllerModel::arrivalType(type, controllerModelKind(state->controller),
                                                             SDL_GameControllerGetVendor(state->controller),
                                                             SDL_GameControllerGetProduct(state->controller),
                                                             SDL_GameControllerHasButton(state->controller, SDL_CONTROLLER_BUTTON_MISC1));

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Sending controller arrival: player %d type %u model %u caps 0x%x buttons 0x%x",
                state->index, type, LI_CTYPE_MODEL(arrivalType), capabilities, supportedButtonFlags);
    LiSendControllerSpeakerArrivalEvent(state->index, m_GamepadMask, arrivalType, supportedButtonFlags, capabilities, speakerOwner);
#else
    Q_UNUSED(state);
#endif
}

void SdlInputHandler::reconcileGamepadMask()
{
    if (!m_MultiController) {
        return;
    }

    // Wait until all queued controller arrival events have been processed before
    // pruning any pre-populated bits from m_GamepadMask.
    SDL_Event pendingAdd;
    if (SDL_PeepEvents(&pendingAdd, 1, SDL_PEEKEVENT, SDL_CONTROLLERDEVICEADDED, SDL_CONTROLLERDEVICEADDED) != 0) {
        return;
    }

    int actualMask = 0;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr || m_GamepadState[i].steamOwned || m_GamepadGonePending[i]) {
            actualMask |= (1 << m_GamepadState[i].index);
        }
    }

    int staleMask = m_GamepadMask & ~actualMask;
    if (staleMask != 0) {
        m_GamepadMask = actualMask;
        updateSteamGamepadMask();
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            if (staleMask & (1 << i)) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Clearing stale gamepad %d from mask",
                            i);
                LiSendMultiControllerEvent(i, m_GamepadMask,
                                           0, 0, 0, 0, 0, 0, 0);
            }
        }
    }
}

void SdlInputHandler::initializeControllers()
{
    // The host uses the first arrival for a player until disconnect. In merged
    // mode announce an attached DualSense before the Deck's built-in controls.
    // Preserve enumeration order and numbering in multi-controller mode.
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_CONTROLLERDEVICEADDED);
    const int count = SDL_NumJoysticks();
    for (int pass = 0; pass < (m_MultiController ? 1 : 2); ++pass) {
        for (int device = 0; device < count; ++device) {
            if (!SDL_IsGameController(device)) continue;
#if SDL_VERSION_ATLEAST(2, 0, 12)
            const bool preferred = SDL_GameControllerTypeForIndex(device) == SDL_CONTROLLER_TYPE_PS5;
#else
            const bool preferred = false;
#endif
            if (!m_MultiController && preferred != (pass == 0)) continue;
            SDL_ControllerDeviceEvent event {};
            event.type = SDL_CONTROLLERDEVICEADDED;
            event.which = device;
            handleControllerDeviceEvent(&event);
        }
    }
    reconcileGamepadMask();
}

void SdlInputHandler::handleControllerDeviceEvent(SDL_ControllerDeviceEvent* event)
{
    GamepadState* state;

#if HAVE_STEAM_CONTROLLER_DRIVER
    // Hot-plug hint for the Steam Controller (2026) driver (its own devices are hidden from SDL,
    // so this mostly catches a hub or a puck arriving with other pads; the 2 s timer does the rest).
    if (m_SteamController != nullptr) {
        m_SteamController->requestRescan();
    }
#endif

    if (event->type == SDL_CONTROLLERDEVICEADDED) {
        int i;
        const char* name;
        SDL_GameController* controller;
        const char* mapping;
        char guidStr[33];
        uint32_t hapticCaps;

        controller = SDL_GameControllerOpen(event->which);
        if (controller == NULL) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to open gamepad: %s",
                         SDL_GetError());
            return;
        }

        // SDL_CONTROLLERDEVICEADDED can be reported multiple times for the same
        // gamepad in rare cases, because SDL doesn't fixup the device index in
        // the SDL_CONTROLLERDEVICEADDED event if an unopened gamepad disappears
        // before we've processed the add event.
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            if (m_GamepadState[i].controller == controller) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Received duplicate add event for controller index: %d",
                            event->which);
                SDL_GameControllerClose(controller);
                return;
            }
        }

        SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(controller)),
                                  guidStr, sizeof(guidStr));
        if (m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive))
        {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Skipping ignored device with GUID: %s",
                        guidStr);
            SDL_GameControllerClose(controller);
            return;
        }

#if SDL_VERSION_ATLEAST(2, 0, 14)
        const char* serial = SDL_GameControllerGetSerial(controller);
#else
        const char* serial = nullptr;
#endif

        // We used to use SDL_GameControllerGetPlayerIndex() here but that
        // can lead to strange issues due to bugs in Windows where an Xbox
        // controller will join as player 2, even though no player 1 controller
        // is connected at all. This pretty much screws any attempt to use
        // the gamepad in single player games, so just assign them in order from 0.
        // A pad back within its dropout grace gets its own slot again; another pad
        // avoids the slots still waiting for theirs (GamepadGrace::chooseSlot()).
        bool slotFree[MAX_GAMEPADS], slotReturning[MAX_GAMEPADS];
        for (i = 0; i < MAX_GAMEPADS; i++) {
            SDL_assert(m_GamepadState[i].controller != controller);
            slotFree[i] = m_GamepadState[i].controller == NULL && !m_GamepadState[i].steamOwned;
            slotReturning[i] = m_GamepadGonePending[i] &&
                    GamepadGrace::sameDevice(m_GamepadGoneDevice[i], guidStr, serial);
        }
        i = GamepadGrace::chooseSlot(slotFree, m_GamepadGonePending, slotReturning, MAX_GAMEPADS);

        if (i < 0) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "No open gamepad slots found!");
            SDL_GameControllerClose(controller);
            return;
        }

        // Taking the slot of another pad that went: that one is unplugged on the host first
        if (m_GamepadGonePending[i] && !slotReturning[i]) {
            endGamepadGoneGrace(i, true);
        }

        state = &m_GamepadState[i];
        if (m_MultiController) {
            state->index = i;

#if SDL_VERSION_ATLEAST(2, 0, 12)
            // This will change indicators on the controller to show the assigned
            // player index. For Xbox 360 controllers, that means updating the LED
            // ring to light up the corresponding quadrant for this player.
            SDL_GameControllerSetPlayerIndex(controller, state->index);
#endif
        }
        else {
            // Always player 1 in single controller mode
            state->index = 0;
        }

        state->controller = controller;
        state->jsId = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(state->controller));

        // Back within the grace period after it went (see SDL_CONTROLLERDEVICEREMOVED below):
        // the host was never told, and isn't told of an arrival either
        bool returning = m_MultiController && m_GamepadGonePending[state->index];
        if (returning) {
            m_GamepadGonePending[state->index] = false;
            m_GamepadGoneGeneration[state->index]++;
            if (m_GamepadGoneTimer[state->index] != 0) {
                SDL_RemoveTimer(m_GamepadGoneTimer[state->index]);
                m_GamepadGoneTimer[state->index] = 0;
            }
            GamepadGrace::setGoneDevice(m_GamepadGoneDevice[state->index], nullptr, nullptr);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Gamepad %d is back: the host kept it meanwhile",
                        state->index);
        }

        hapticCaps = 0;
#if SDL_VERSION_ATLEAST(2, 0, 18)
        hapticCaps |= SDL_GameControllerHasRumble(controller) ? ML_HAPTIC_GC_RUMBLE : 0;
        hapticCaps |= SDL_GameControllerHasRumbleTriggers(controller) ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#elif SDL_VERSION_ATLEAST(2, 0, 9)
        // Perform a tiny rumbles to see if haptics are supported.
        // NB: We cannot use zeros for rumble intensity or SDL will not actually call the JS driver
        // and we'll get a (potentially false) success value returned.
        hapticCaps |= SDL_GameControllerRumble(controller, 1, 1, 1) == 0 ? ML_HAPTIC_GC_RUMBLE : 0;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        hapticCaps |= SDL_GameControllerRumbleTriggers(controller, 1, 1, 1) == 0 ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#endif
#else
        state->haptic = SDL_HapticOpenFromJoystick(SDL_GameControllerGetJoystick(state->controller));
        state->hapticEffectId = -1;
        state->hapticMethod = GAMEPAD_HAPTIC_METHOD_NONE;
        if (state->haptic != nullptr) {
            // Query for supported haptic effects
            hapticCaps = SDL_HapticQuery(state->haptic);
            hapticCaps |= SDL_HapticRumbleSupported(state->haptic) ?
                            ML_HAPTIC_SIMPLE_RUMBLE : 0;

            if ((SDL_HapticQuery(state->haptic) & SDL_HAPTIC_LEFTRIGHT) == 0) {
                if (SDL_HapticRumbleSupported(state->haptic)) {
                    if (SDL_HapticRumbleInit(state->haptic) == 0) {
                        state->hapticMethod = GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE;
                    }
                }
                if (state->hapticMethod == GAMEPAD_HAPTIC_METHOD_NONE) {
                    SDL_HapticClose(state->haptic);
                    state->haptic = nullptr;
                }
            } else {
                state->hapticMethod = GAMEPAD_HAPTIC_METHOD_LEFTRIGHT;
            }
        }
        else {
            hapticCaps = 0;
        }
#endif

        mapping = SDL_GameControllerMapping(state->controller);
        name = SDL_GameControllerName(state->controller);

        uint16_t vendorId = SDL_GameControllerGetVendor(state->controller);
        uint16_t productId = SDL_GameControllerGetProduct(state->controller);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Gamepad %d (player %d) is: %s (VID/PID: 0x%.4x/0x%.4x) (SDL type %d) (haptic capabilities: 0x%x) (mapping: %s -> %s)",
                    i,
                    state->index,
                    name != nullptr ? name : "<null>",
                    vendorId,
                    productId,
                    (int)SDL_GameControllerGetType(state->controller),
                    hapticCaps,
                    guidStr,
                    mapping != nullptr ? mapping : "<null>");
        if (mapping != nullptr) {
            SDL_free((void*)mapping);
        }

        // Only probe the pad's HID/audio endpoints when the user wants native
        // DualSense haptics; otherwise no PCM capabilities are advertised.
        // The USB audio endpoint (and the Bluetooth speaker session) is only
        // opened once the host actually sends PCM for this controller.
        state->hapticsAttached = m_DualSenseHaptics &&
            DualSenseHaptics::attach(state->index, state->controller);
        state->speakerPcmAttached = state->hapticsAttached &&
            DualSenseHaptics::speakerReady(state->index);

        // Add this gamepad to the gamepad mask
        if (m_MultiController) {
            // NB: Don't assert that it's unset here because we will already
            // have the mask set for initially attached gamepads to avoid confusing
            // apps running on the host.
            m_GamepadMask |= (1 << state->index);
        }
        else {
            SDL_assert(m_GamepadMask == 0x1);
        }
        updateSteamGamepadMask();

        SDL_JoystickPowerLevel powerLevel = SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(state->controller));

#if SDL_VERSION_ATLEAST(2, 0, 14)
        const uint8_t type = moonlightControllerType(state->controller);

        // If this is a PlayStation controller that doesn't have a touchpad button mapped,
        // we'll allow the Select+PS button combo to act as the touchpad.
        state->clickpadButtonEmulationEnabled =
            SDL_GameControllerGetBindForButton(state->controller, SDL_CONTROLLER_BUTTON_TOUCHPAD).bindType == SDL_CONTROLLER_BINDTYPE_NONE &&
            type == LI_CTYPE_PS;

        if (returning) {
            // The host still has this gamepad from before the dropout: it carries on. It won't
            // ask for motion events again, so the rates it asked for before apply again.
            const int index = state->index;
            if (m_GamepadGoneAccelPeriodMs[index] != 0 && SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_ACCEL)) {
                state->accelReportPeriodMs = m_GamepadGoneAccelPeriodMs[index];
                SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_ACCEL, SDL_TRUE);
            }
            if (m_GamepadGoneGyroPeriodMs[index] != 0 && SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_GYRO)) {
                state->gyroReportPeriodMs = m_GamepadGoneGyroPeriodMs[index];
                SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_GYRO, SDL_TRUE);
            }
            m_GamepadGoneAccelPeriodMs[index] = m_GamepadGoneGyroPeriodMs[index] = 0;
            sendGamepadState(state);
        }
        else {
            sendControllerArrival(state);
        }
#else

        // Send an empty event to tell the PC we've arrived
        sendGamepadState(state);
#endif

        // Send a power level if it's known at this time
        if (powerLevel != SDL_JOYSTICK_POWER_UNKNOWN) {
            sendGamepadBatteryState(state, powerLevel);
        }
    }
    else if (event->type == SDL_CONTROLLERDEVICEREMOVED) {
        state = findStateForGamepad(event->which);
        if (state != NULL) {
            if (state->mouseEmulationTimer != 0) {
                releaseEmulatedMouseButtons(state);
                Session::get()->notifyMouseEmulationMode(false);
                SDL_RemoveTimer(state->mouseEmulationTimer);
            }

            if (state->hapticsAttached) DualSenseHaptics::detach(state->index);

            // Who went, for a return within the grace period below (before the close)
            char goneGuid[33];
            SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(state->controller)),
                                      goneGuid, sizeof(goneGuid));
#if SDL_VERSION_ATLEAST(2, 0, 14)
            const char* goneSerial = SDL_GameControllerGetSerial(state->controller);
#else
            const char* goneSerial = nullptr;
#endif
            if (m_MultiController && state->index >= 0 && state->index < MAX_GAMEPADS) {
                GamepadGrace::setGoneDevice(m_GamepadGoneDevice[state->index], goneGuid, goneSerial);
                m_GamepadGoneAccelPeriodMs[state->index] = state->accelReportPeriodMs;
                m_GamepadGoneGyroPeriodMs[state->index] = state->gyroReportPeriodMs;
            }

            SDL_GameControllerClose(state->controller);

#if !SDL_VERSION_ATLEAST(2, 0, 9)
            if (state->haptic != nullptr) {
                SDL_HapticClose(state->haptic);
            }
#endif

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Gamepad %d is gone",
                        state->index);

            // The host isn't told at once (MC-mode; otherwise it never is): a wireless gamepad
            // drops out for a moment now and then, and one switching off is reported as gone,
            // back and gone again within seconds. Each of those unplugged and plugged the host's
            // gamepad, and a game lost its controller for a dropout it needn't have noticed. The
            // host's gamepad stays, with nothing pressed, for a few seconds: back by then, it
            // just carries on (finishGamepadRemoval() otherwise).
            if (m_MultiController) {
                SDL_assert(m_GamepadMask & (1 << state->index));
                int index = state->index;
                if (state->unannounced && index >= 0 && index < MAX_GAMEPADS) {
                    // The host session never had this pad: told at once, as before
                    m_GamepadGonePending[index] = true;
                    endGamepadGoneGrace(index, false);
                }
                else if (index >= 0 && index < MAX_GAMEPADS) {
                    if (m_GamepadGoneTimer[index] != 0) {
                        SDL_RemoveTimer(m_GamepadGoneTimer[index]);
                    }
                    m_GamepadGonePending[index] = true;
                    uint32_t generation = ++m_GamepadGoneGeneration[index] & GamepadGrace::k_GenerationMask;
                    m_GamepadGoneTimer[index] = SDL_AddTimer(GamepadGrace::k_GraceMs, gamepadGoneTimerCallback,
                                                             (void*)GamepadGrace::pack(index, generation));
                    if (m_GamepadGoneTimer[index] == 0) {
                        // No timer, no grace: the host is told now, as before
                        endGamepadGoneGrace(index, false);
                    }
                }
            }
            else {
                SDL_assert(m_GamepadMask == 0x1);
            }
            updateSteamGamepadMask();

            // Nothing pressed (and, outside MC-mode, the final event as before)
            LiSendMultiControllerEvent(state->index, m_GamepadMask,
                                       0, 0, 0, 0, 0, 0, 0);

            // Clear all remaining state from this slot
            SDL_memset(state, 0, sizeof(*state));

            // Nothing could navigate the in-stream menu anymore
            if (!anyGamepadAttached()) {
                closeStreamMenu();
            }
        }
    }
}

// Runs on SDL's timer thread: hands over to the main thread (Session's event loop)
Uint32 SdlInputHandler::gamepadGoneTimerCallback(Uint32, void* param)
{
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_GAMECONTROLLER_GONE;
    event.user.data1 = param;
    SDL_PushEvent(&event);
    return 0;
}

// A gamepad that went and didn't come back within the grace period: now the host is told
void SdlInputHandler::finishGamepadRemoval(uintptr_t indexAndGeneration)
{
    int index;
    uint32_t generation;
    GamepadGrace::unpack(indexAndGeneration, index, generation);
    if (index < 0 || index >= MAX_GAMEPADS || !m_GamepadGonePending[index] ||
            (m_GamepadGoneGeneration[index] & GamepadGrace::k_GenerationMask) != generation) {
        return;  // it came back (or went again: that one has its own timer)
    }
    m_GamepadGoneTimer[index] = 0;  // this was its only shot

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Gamepad %d stayed away: the host is told",
                index);
    endGamepadGoneGrace(index, true);
}

void SdlInputHandler::endGamepadGoneGrace(int index, bool tellHost)
{
    if (index < 0 || index >= MAX_GAMEPADS || !m_GamepadGonePending[index]) {
        return;
    }
    m_GamepadGonePending[index] = false;
    m_GamepadGoneGeneration[index]++;
    if (m_GamepadGoneTimer[index] != 0) {
        SDL_RemoveTimer(m_GamepadGoneTimer[index]);
        m_GamepadGoneTimer[index] = 0;
    }
    GamepadGrace::setGoneDevice(m_GamepadGoneDevice[index], nullptr, nullptr);
    m_GamepadGoneAccelPeriodMs[index] = m_GamepadGoneGyroPeriodMs[index] = 0;

    m_GamepadMask &= ~(1 << index);
    updateSteamGamepadMask();

    if (tellHost) {
        // The final event under the new mask: the host unplugs its gamepad
        LiSendMultiControllerEvent(index, m_GamepadMask, 0, 0, 0, 0, 0, 0, 0);
    }
}

void SdlInputHandler::handleJoystickArrivalEvent(SDL_JoyDeviceEvent* event)
{
    SDL_assert(event->type == SDL_JOYDEVICEADDED);

    if (!SDL_IsGameController(event->which)) {
        char guidStr[33];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(event->which),
                                  guidStr, sizeof(guidStr));
        const char* name = SDL_JoystickNameForIndex(event->which);
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Joystick discovered with no mapping: %s %s",
                    name ? name : "<UNKNOWN>",
                    guidStr);
        SDL_Joystick* joy = SDL_JoystickOpen(event->which);
        if (joy != nullptr) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Number of axes: %d | Number of buttons: %d | Number of hats: %d",
                        SDL_JoystickNumAxes(joy), SDL_JoystickNumButtons(joy),
                        SDL_JoystickNumHats(joy));
            SDL_JoystickClose(joy);
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Unable to open joystick for query: %s",
                        SDL_GetError());
        }
    }
}

GamepadState* SdlInputHandler::findOutputStateForPlayer(uint16_t controllerNumber)
{
    // The host addresses output (rumble, LEDs, motion, adaptive triggers) by
    // player index, not SDL slot. In multi-controller mode they are the same.
    // In single-controller mode every pad is player 0; send the
    // output to exactly one of them (otherwise e.g. two gyros would be enabled
    // and interleaved). Prefer the pad with native DualSense haptics, then a
    // DualSense (merged Steam Deck + DualSense), then the lowest slot.
    GamepadState* first = nullptr;
    GamepadState* ps5 = nullptr;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadState* state = &m_GamepadState[i];
        if (state->controller == nullptr || state->index != (short)controllerNumber) {
            continue;
        }
        if (state->hapticsAttached) {
            return state;
        }
        if (first == nullptr) {
            first = state;
        }
#if SDL_VERSION_ATLEAST(2, 0, 12)
        if (ps5 == nullptr && SDL_GameControllerGetType(state->controller) == SDL_CONTROLLER_TYPE_PS5) {
            ps5 = state;
        }
#endif
    }
    return ps5 != nullptr ? ps5 : first;
}

void SdlInputHandler::rumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

    if (!m_RumbleShaper) {
        // Stock rumble: the host's values go straight to the controller
        dispatchRumble(controllerNumber, lowFreqMotor, highFreqMotor);
        return;
    }

    m_RumbleShaper->setRaw(controllerNumber, RumbleShaper::CHANNEL_LOW, lowFreqMotor);
    m_RumbleShaper->setRaw(controllerNumber, RumbleShaper::CHANNEL_HIGH, highFreqMotor);
    shapedRumble(controllerNumber, true, false);
}

void SdlInputHandler::shapedRumble(uint16_t controllerNumber, bool motors, bool triggers)
{
    int64_t now = SDL_GetTicks();
    if (motors) {
        uint16_t feltLow = m_RumbleShaper->feel(controllerNumber, RumbleShaper::CHANNEL_LOW, now);
        uint16_t feltHigh = m_RumbleShaper->feel(controllerNumber, RumbleShaper::CHANNEL_HIGH, now);
        dispatchRumble(controllerNumber, m_RumbleShaper->scale(feltLow), m_RumbleShaper->scale(feltHigh));
    }
    if (triggers) {
        uint16_t feltLeft = m_RumbleShaper->feel(controllerNumber, RumbleShaper::CHANNEL_LEFT_TRIGGER, now);
        uint16_t feltRight = m_RumbleShaper->feel(controllerNumber, RumbleShaper::CHANNEL_RIGHT_TRIGGER, now);
        dispatchRumbleTriggers(controllerNumber, m_RumbleShaper->scale(feltLeft), m_RumbleShaper->scale(feltRight));
    }
    scheduleRumbleBoostEnd(controllerNumber, now);
}

// The Haptic feel's transient boost ends without a host event, so replay the held values then.
void SdlInputHandler::scheduleRumbleBoostEnd(uint16_t controllerNumber, int64_t nowMs)
{
    if (m_RumbleBoostTimer[controllerNumber] != 0) {
        SDL_RemoveTimer(m_RumbleBoostTimer[controllerNumber]);
        m_RumbleBoostTimer[controllerNumber] = 0;
    }

    // Invalidates a boost-end event that is already queued
    uint16_t generation = ++m_RumbleBoostGeneration[controllerNumber];

    int64_t delay = m_RumbleShaper->nextBoostEndMs(controllerNumber, nowMs);
    if (delay < 0) {
        return;
    }

    m_RumbleBoostMotors[controllerNumber] =
            m_RumbleShaper->isBoosting(controllerNumber, RumbleShaper::CHANNEL_LOW, nowMs) ||
            m_RumbleShaper->isBoosting(controllerNumber, RumbleShaper::CHANNEL_HIGH, nowMs);
    m_RumbleBoostTriggers[controllerNumber] =
            m_RumbleShaper->isBoosting(controllerNumber, RumbleShaper::CHANNEL_LEFT_TRIGGER, nowMs) ||
            m_RumbleShaper->isBoosting(controllerNumber, RumbleShaper::CHANNEL_RIGHT_TRIGGER, nowMs);

    // The timer runs on SDL's timer thread, so it only queues an event for the main thread
    m_RumbleBoostTimer[controllerNumber] =
            SDL_AddTimer((Uint32)delay, rumbleBoostEndTimerCallback,
                         (void*)(uintptr_t)(((uint32_t)generation << 16) | controllerNumber));
}

Uint32 SdlInputHandler::rumbleBoostEndTimerCallback(Uint32, void* param)
{
    uint32_t packed = (uint32_t)(uintptr_t)param;

    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_GAMECONTROLLER_RUMBLE_BOOST_END;
    event.user.data1 = (void*)(uintptr_t)(packed & 0xFFFF);
    event.user.data2 = (void*)(uintptr_t)(packed >> 16);
    SDL_PushEvent(&event);

    // One-shot
    return 0;
}

void SdlInputHandler::rumbleBoostEnd(uint16_t controllerNumber, uint16_t generation)
{
    if (!m_RumbleShaper || controllerNumber >= MAX_GAMEPADS ||
            generation != m_RumbleBoostGeneration[controllerNumber]) {
        return;
    }

    m_RumbleBoostTimer[controllerNumber] = 0;
    shapedRumble(controllerNumber, m_RumbleBoostMotors[controllerNumber], m_RumbleBoostTriggers[controllerNumber]);
}

void SdlInputHandler::dispatchRumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor)
{
    // Native waveform playback takes precedence over legacy rumble.
    if (DualSenseHaptics::playing(controllerNumber)) {
        return;
    }

    bool steamTook = false;
#if HAVE_STEAM_CONTROLLER_DRIVER
    // A Steam Controller (2026) slot takes plain rumble as a synthesized 0x80 report on its own
    // writer, instead of SDL (which never opened it). That does not end the request: an SDL pad
    // can share its player number (single-controller mode), and it rumbles below as well.
    steamTook = SteamControllerHost::rumble(controllerNumber, lowFreqMotor, highFreqMotor);
#endif

#if SDL_VERSION_ATLEAST(2, 0, 9)
    (void)steamTook;
    GamepadState* state = findOutputStateForPlayer(controllerNumber);
    if (state != nullptr) {
        SDL_GameControllerRumble(state->controller, lowFreqMotor, highFreqMotor, 30000);
    }
#else
    // The legacy haptics path has no player fan-out; a Steam slot that took the request is done.
    if (steamTook) {
        return;
    }
    // Check if the controller supports haptics (and if the controller exists at all)
    SDL_Haptic* haptic = m_GamepadState[controllerNumber].haptic;
    if (haptic == nullptr) {
        return;
    }

    // Stop the last effect we played
    if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_LEFTRIGHT) {
        if (m_GamepadState[controllerNumber].hapticEffectId >= 0) {
            SDL_HapticDestroyEffect(haptic, m_GamepadState[controllerNumber].hapticEffectId);
            m_GamepadState[controllerNumber].hapticEffectId = -1;
        }
    } else if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE) {
        SDL_HapticRumbleStop(haptic);
    }

    // If this callback is telling us to stop both motors, don't bother queuing a new effect
    if (lowFreqMotor == 0 && highFreqMotor == 0) {
        return;
    }

    if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_LEFTRIGHT) {
        SDL_HapticEffect effect;
        SDL_memset(&effect, 0, sizeof(effect));
        effect.type = SDL_HAPTIC_LEFTRIGHT;

        // The effect should last until we are instructed to stop or change it
        effect.leftright.length = SDL_HAPTIC_INFINITY;

        // SDL haptics range from 0-32767 but XInput uses 0-65535, so divide by 2 to correct for SDL's scaling
        effect.leftright.large_magnitude = lowFreqMotor / 2;
        effect.leftright.small_magnitude = highFreqMotor / 2;

        // Play the new effect
        m_GamepadState[controllerNumber].hapticEffectId = SDL_HapticNewEffect(haptic, &effect);
        if (m_GamepadState[controllerNumber].hapticEffectId >= 0) {
            SDL_HapticRunEffect(haptic, m_GamepadState[controllerNumber].hapticEffectId, 1);
        }
    } else if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE) {
        SDL_HapticRumblePlay(haptic,
                             std::min(1.0, (GAMEPAD_HAPTIC_SIMPLE_HIFREQ_MOTOR_WEIGHT*highFreqMotor +
                                            GAMEPAD_HAPTIC_SIMPLE_LOWFREQ_MOTOR_WEIGHT*lowFreqMotor) / 65535.0),
                             SDL_HAPTIC_INFINITY);
    }
#endif
}

void SdlInputHandler::rumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

    if (!m_RumbleShaper) {
        dispatchRumbleTriggers(controllerNumber, leftTrigger, rightTrigger);
        return;
    }

    m_RumbleShaper->setRaw(controllerNumber, RumbleShaper::CHANNEL_LEFT_TRIGGER, leftTrigger);
    m_RumbleShaper->setRaw(controllerNumber, RumbleShaper::CHANNEL_RIGHT_TRIGGER, rightTrigger);
    shapedRumble(controllerNumber, false, true);
}

void SdlInputHandler::dispatchRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger)
{
#if SDL_VERSION_ATLEAST(2, 0, 14)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr && m_GamepadState[i].index == controllerNumber) {
            SDL_GameControllerRumbleTriggers(m_GamepadState[i].controller, leftTrigger, rightTrigger, 30000);
        }
    }
#endif
}

void SdlInputHandler::setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

    uint16_t reportRateHzLimit;
    if (Utils::getEnvironmentVariableOverride("SENSOR_REPORT_RATE_LIMIT_HZ", &reportRateHzLimit) &&
        reportRateHz > reportRateHzLimit) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Sensor report rate limited to %u Hz by environment variable",
                    reportRateHzLimit);
        reportRateHz = reportRateHzLimit;
    }

#if HAVE_STEAM_CONTROLLER_DRIVER
    // A Steam Controller (2026) slot decimates its 250 Hz IMU to this rate itself.
    SteamControllerHost::setMotionEventState(controllerNumber, motionType, reportRateHz);
#endif

#if SDL_VERSION_ATLEAST(2, 0, 14)
    GamepadState* state = findOutputStateForPlayer(controllerNumber);
    if (state != nullptr) {
        uint32_t reportPeriodMs = reportRateHz ? SDL_max(1000U / reportRateHz, 1U) : 0;

        switch (motionType) {
        case LI_MOTION_TYPE_ACCEL:
            state->accelReportPeriodMs = reportPeriodMs;
            SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_ACCEL, reportRateHz ? SDL_TRUE : SDL_FALSE);
            break;

        case LI_MOTION_TYPE_GYRO:
            state->gyroReportPeriodMs = reportPeriodMs;
            SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_GYRO, reportRateHz ? SDL_TRUE : SDL_FALSE);
            break;
        }
    }
    else if (m_MultiController && m_GamepadGonePending[controllerNumber]) {
        // The pad is within its dropout grace: the rate applies when it comes back
        uint16_t reportPeriodMs = reportRateHz ? (uint16_t)SDL_max(1000U / reportRateHz, 1U) : 0;
        if (motionType == LI_MOTION_TYPE_ACCEL) {
            m_GamepadGoneAccelPeriodMs[controllerNumber] = reportPeriodMs;
        }
        else if (motionType == LI_MOTION_TYPE_GYRO) {
            m_GamepadGoneGyroPeriodMs[controllerNumber] = reportPeriodMs;
        }
    }
#endif
}

void SdlInputHandler::setControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

#if SDL_VERSION_ATLEAST(2, 0, 14)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr && m_GamepadState[i].index == controllerNumber) {
            SDL_GameControllerSetLED(m_GamepadState[i].controller, r, g, b);
        }
    }
#endif
}

void SdlInputHandler::setAdaptiveTriggers(uint16_t controllerNumber, DualSenseOutputReport *report)
{
#if SDL_VERSION_ATLEAST(2, 0, 16)
    if (controllerNumber < MAX_GAMEPADS && report != nullptr) {
        GamepadState* state = findOutputStateForPlayer(controllerNumber);
        if (state != nullptr && SDL_GameControllerGetType(state->controller) == SDL_CONTROLLER_TYPE_PS5) {
            SDL_GameControllerSendEffect(state->controller, report, sizeof(*report));
        }
    }
#endif
    SDL_free(report);
}

QString SdlInputHandler::getUnmappedGamepads()
{
    QString ret;

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) failed: %s",
                     SDL_GetError());
    }

    MappingManager mappingManager;
    mappingManager.applyMappings();

    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (!SDL_IsGameController(i)) {
            char guidStr[33];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                      guidStr, sizeof(guidStr));
            const char* name = SDL_JoystickNameForIndex(i);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Unmapped joystick: %s %s",
                        name ? name : "<UNKNOWN>",
                        guidStr);
            SDL_Joystick* joy = SDL_JoystickOpen(i);
            if (joy != nullptr) {
                int numButtons = SDL_JoystickNumButtons(joy);
                int numHats = SDL_JoystickNumHats(joy);
                int numAxes = SDL_JoystickNumAxes(joy);

                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Number of axes: %d | Number of buttons: %d | Number of hats: %d",
                            numAxes, numButtons, numHats);

                if ((numAxes >= 4 && numAxes <= 8) && numButtons >= 8 && numHats <= 1) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Joystick likely to be an unmapped game controller");
                    if (!ret.isEmpty()) {
                        ret += ", ";
                    }

                    ret += name;
                }

                SDL_JoystickClose(joy);
            }
            else {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Unable to open joystick for query: %s",
                            SDL_GetError());
            }
        }
    }

    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);

    // Flush stale events so they aren't processed by the main session event loop
    SDL_FlushEvents(SDL_JOYDEVICEADDED, SDL_JOYDEVICEREMOVED);
    SDL_FlushEvents(SDL_CONTROLLERDEVICEADDED, SDL_CONTROLLERDEVICEREMAPPED);

    return ret;
}

int SdlInputHandler::getAttachedGamepadMask()
{
    int count;
    int mask;

    if (!m_MultiController) {
        // Player 1 is always present in non-MC mode
        return 0x1;
    }

    count = mask = 0;
    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (SDL_IsGameController(i)) {
            char guidStr[33];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                      guidStr, sizeof(guidStr));

            if (!m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive) && count < MAX_GAMEPADS)
            {
                mask |= (1 << count++);
            }
        }
    }

    return mask;
}

int SdlInputHandler::getOpenGamepadCount() const
{
    int count = 0;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr) {
            count++;
        }
    }
    return count;
}

int SdlInputHandler::getAttachedPlayStationGamepadMask()
{
    int count = 0;
    int mask = 0;
    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (!SDL_IsGameController(i)) {
            continue;
        }

        char guidStr[33];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                  guidStr, sizeof(guidStr));
        if (m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive)) {
            continue;
        }

        bool isPlayStationController;
#if SDL_VERSION_ATLEAST(2, 0, 12)
        const auto type = SDL_GameControllerTypeForIndex(i);
        isPlayStationController = type == SDL_CONTROLLER_TYPE_PS3 ||
                                  type == SDL_CONTROLLER_TYPE_PS4;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        isPlayStationController = isPlayStationController ||
                                  type == SDL_CONTROLLER_TYPE_PS5;
#endif
#else
        isPlayStationController = SDL_JoystickGetDeviceVendor(i) == 0x054c;
#endif
        if (isPlayStationController && (!m_MultiController || count < MAX_GAMEPADS)) {
            mask |= 1 << (m_MultiController ? count : 0);
        }
        count++;
    }

    return mask;
}

void SdlInputHandler::updateSteamGamepadMask()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    SteamControllerHost::setActiveGamepadMask((uint16_t)m_GamepadMask);
#endif
}

void SdlInputHandler::suspendSteamControllers()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_SteamHost != nullptr) {
        SteamControllerHost::suspend();
    }
#endif
}

void SdlInputHandler::resumeSteamControllers()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_SteamHost == nullptr) {
        return;
    }
    SteamControllerHost::resume();

    // Focus changes during the reconnect never reached notifyFocusLost()/notifyFocusGained()
    // (the reconnect loop pumps the events itself): take the window's current state, or input
    // would stay held back (or flow from an unfocused window) until the next focus change.
    // No slot is announced yet, so this sends nothing.
    if (m_Window != nullptr) {
        SteamControllerHost::notifyWindowFocus((SDL_GetWindowFlags(m_Window) & SDL_WINDOW_INPUT_FOCUS) != 0,
                                               m_BackgroundGamepad);
    }

    // The new host session knows no controllers: arrival (LI_CTYPE_STEAM and capabilities),
    // input reset, attributes and battery again for every Steam slot. Until its announce() a
    // slot sends nothing, so the arrival is the first packet the host sees for it. A link that
    // went away (or reconnected as a newer generation) meanwhile gets no arrival: its deferred
    // removal event, which follows, retires the slot.
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        const std::shared_ptr<SteamControllerLink>& link = m_SteamLinks[i];
        // Button reports were only checked for B/Back while reconnecting: the slot's next state
        // is taken as is and sent (a combo held through the reconnect does not fire again).
        m_SteamResync[i] = true;
        if (link && link->connected() && link->generation() == m_SteamLinkGeneration[i]) {
            m_SteamHost->announce((uint8_t)m_GamepadState[i].index, link, m_SteamLinkGeneration[i]);
        }
    }
#endif
}

void SdlInputHandler::reannounceControllers()
{
    // Button events were dropped while reconnecting, so the held buttons are unknown: every SDL
    // slot starts released, with sticks and triggers from their current position. All slots
    // first: in single-controller mode sendGamepadState() merges every slot of the player, so a
    // slot not reset yet (or one whose removal is still deferred) would add a phantom press.
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadState* state = &m_GamepadState[i];
        if (state->steamOwned) {
            // Merged into player 0 in single-controller mode too: nothing of the old session may
            // show up there (e.g. the A that picked a resolution in the stream menu). The resync
            // in resumeSteamControllers() refills it from the controller's next report.
            state->buttons = 0;
            state->menuCloseMask = 0;
            state->steamHoldFlags = 0;
            state->lastStartDownTime = 0;
            state->lsX = state->lsY = state->rsX = state->rsY = 0;
            state->lt = state->rt = 0;
#if HAVE_STEAM_CONTROLLER_DRIVER
            m_SteamRawButtons[i] = 0;
#endif
            continue;
        }
        if (state->controller == nullptr) {
            continue;
        }
        state->buttons = 0;
        state->menuCloseMask = 0;
        state->emulatedClickpadButtonDown = false;
        state->lastStartDownTime = 0;
        state->lsX = state->lsY = state->rsX = state->rsY = 0;
        state->lt = state->rt = 0;
        if (!SDL_GameControllerGetAttached(state->controller)) {
            // Gets no arrival below; its deferred SDL_CONTROLLERDEVICEREMOVED follows
            state->unannounced = true;
            continue;
        }
        bool dirty = false;
        updateAnalogStickAxis(state->lsX, SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_LEFTX), dirty);
        updateAnalogStickAxis(state->lsY, -qMax(SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_LEFTY), (short)-32767), dirty);
        updateAnalogStickAxis(state->rsX, SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_RIGHTX), dirty);
        updateAnalogStickAxis(state->rsY, -qMax(SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_RIGHTY), (short)-32767), dirty);
        updateTriggerAxis(state->lt, (unsigned char)(SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) * 255UL / 32767), dirty);
        updateTriggerAxis(state->rt, (unsigned char)(SDL_GameControllerGetAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) * 255UL / 32767), dirty);
        (void)dirty;
    }

    // A pad that went before the reconnect and is still within its dropout grace was never
    // announced to the new host session: its slot is just free now (nothing to unplug there).
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        endGamepadGoneGrace(i, false);
    }

    // A pad that was unplugged during the reconnect still holds its slot until its deferred
    // SDL_CONTROLLERDEVICEREMOVED is handled; it gets no arrival. A pad plugged in meanwhile
    // has no slot yet; its deferred SDL_CONTROLLERDEVICEADDED announces it.
    // In single-controller mode the host keeps the first arrival for player 1, so a DualSense
    // goes first, as in initializeControllers().
    for (int pass = 0; pass < (m_MultiController ? 1 : 2); ++pass) {
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            GamepadState* state = &m_GamepadState[i];
            if (state->steamOwned || state->controller == nullptr ||
                    !SDL_GameControllerGetAttached(state->controller)) {
                continue;
            }
#if SDL_VERSION_ATLEAST(2, 0, 12)
            const bool preferred = SDL_GameControllerGetType(state->controller) == SDL_CONTROLLER_TYPE_PS5;
#else
            const bool preferred = false;
#endif
            if (!m_MultiController && preferred != (pass == 0)) {
                continue;
            }

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Re-announcing gamepad %d (player %d) to the new host session",
                        i, state->index);

            // Feedback of the dead session must not outlive it (SDL rumble runs for 30 s);
            // the new session sends its own.
            rumble((uint16_t)state->index, 0, 0);
            rumbleTriggers((uint16_t)state->index, 0, 0);

#if SDL_VERSION_ATLEAST(2, 0, 14)
            // Motion is off until the new host session asks for it again (its motion event
            // requests follow the arrival), as for a newly attached pad.
            state->accelReportPeriodMs = 0;
            state->gyroReportPeriodMs = 0;
            if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_ACCEL)) {
                SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_ACCEL, SDL_FALSE);
            }
            if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_GYRO)) {
                SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_GYRO, SDL_FALSE);
            }

            sendControllerArrival(state);
#endif

            // Without an arrival packet (SDL < 2.0.14) this state packet is the arrival.
            if (state->mouseEmulationTimer == 0 && !m_StreamMenuOpen) {
                sendGamepadState(state);
            }

            SDL_JoystickPowerLevel powerLevel = SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(state->controller));
            if (powerLevel != SDL_JOYSTICK_POWER_UNKNOWN) {
                sendGamepadBatteryState(state, powerLevel);
            }
        }
    }
}

void SdlInputHandler::handleSteamControllerEvent(SDL_UserEvent* event)
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    int linkId, generation, kind;
    SteamControllerHost::unpackEvent(event->data1, event->data2, linkId, generation, kind);
    if (m_SteamController == nullptr || !m_SteamController->available()) {
        // No manager (SDL_hid_init() failed): no link can have sent this
        return;
    }
    if (kind == SteamControllerHost::LinkConnected) {
        std::shared_ptr<SteamControllerLink> link = m_SteamController->manager().find(linkId);
        if (link) {
            steamControllerConnected(link, generation);
        }
    }
    else if (kind == SteamControllerHost::LinkDisconnected) {
        steamControllerDisconnected(linkId, generation);
    }
#else
    Q_UNUSED(event);
#endif
}

void SdlInputHandler::handleSteamControllerInput()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    std::vector<SteamControllerHost::InputBatch> batches;
    bool unfocused = false;
    SteamControllerHost::takeInput(batches, unfocused);
    for (const SteamControllerHost::InputBatch& batch : batches) {
        for (const SteamControllerHost::InputState& st : batch.states) {
            // Looked up per report: a combo or menu action may have changed the slots.
            int slot = steamSlotFor(batch.link.get(), batch.generation);
            if (slot < 0) {
                break;
            }
            if (st.touch) {
                SteamControllerHost::sendTouch(*batch.link, batch.generation, st);
                continue;
            }
            applySteamControllerState(slot, st.buttonFlags, st.lt, st.rt, st.lsX, st.lsY, st.rsX, st.rsY, unfocused);
        }
    }
#endif
}

bool SdlInputHandler::steamControllerCancelPressed()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    std::vector<SteamControllerHost::InputBatch> batches;
    bool unfocused = false;
    SteamControllerHost::takeInput(batches, unfocused);
    Q_UNUSED(unfocused);
    bool cancel = false;
    for (const SteamControllerHost::InputBatch& batch : batches) {
        int slot = steamSlotFor(batch.link.get(), batch.generation);
        if (slot < 0) {
            continue;
        }
        for (const SteamControllerHost::InputState& st : batch.states) {
            if (st.touch) continue;
            const int raw = SteamControllerInput::buttons(st.buttonFlags);
            // Focus is ignored: the reconnect loop handles no focus events, so the registry's
            // focus state may be stale; any B/Back press cancels.
            if (SteamControllerInput::reconnectCancelPressed(m_SteamRawButtons[slot], raw)) {
                cancel = true;
            }
            m_SteamRawButtons[slot] = raw;
        }
    }
    return cancel;
#else
    return false;
#endif
}

#if HAVE_STEAM_CONTROLLER_DRIVER

int SdlInputHandler::steamSlotFor(const SteamControllerLink* link, int generation) const
{
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_SteamLinks[i].get() == link && link != nullptr && m_SteamLinkGeneration[i] == generation) {
            return i;
        }
    }
    return -1;
}

// Main thread: one state report of the Steam Controller in this slot, as SDL button transitions
// through processControllerButton() (quit / stats / menu / frametime combos, the in-stream menu,
// "Swap A/B and X/Y", mouse emulation), or as an axis update like handleControllerAxisEvent().
void SdlInputHandler::applySteamControllerState(int slot, int buttonFlags, uint8_t lt, uint8_t rt,
                                                short lsX, short lsY, short rsX, short rsY, bool unfocused)
{
    GamepadState* state = &m_GamepadState[slot];
    const int raw = SteamControllerInput::buttons(buttonFlags);
    const int hold = SteamControllerInput::holdSense(buttonFlags);
    const int swapped = m_SwapFaceButtons ? SteamControllerInput::swapFaceFlags(raw) : raw;

    if (unfocused) {
        // Held back (no focus, background gamepad input off): like an SDL pad, which gets no
        // events then, no combo, menu or mouse emulation acts. Only the buttons are tracked;
        // sticks read centred so mouse emulation does not move the pointer. Focus regain
        // replays the state as is.
        m_SteamRawButtons[slot] = raw;
        state->buttons = swapped;
        // A menu-close button let go while held back is unmasked (no release transition follows)
        state->menuCloseMask &= swapped;
        state->steamHoldFlags = hold;
        state->lt = state->rt = 0;
        state->lsX = state->lsY = state->rsX = state->rsY = 0;
        m_SteamResync[slot] = true;
        return;
    }

    const bool analogChanged = state->lt != lt || state->rt != rt ||
                               state->lsX != lsX || state->lsY != lsY ||
                               state->rsX != rsX || state->rsY != rsY ||
                               state->steamHoldFlags != hold;
    state->lt = lt;
    state->rt = rt;
    state->lsX = lsX;
    state->lsY = lsY;
    state->rsX = rsX;
    state->rsY = rsY;
    state->steamHoldFlags = hold;

    if (m_SteamResync[slot]) {
        // The host's view of the slot was reset (reconnect, focus regain): take the state as is,
        // without transitions, and send it once.
        m_SteamResync[slot] = false;
        m_SteamRawButtons[slot] = raw;
        state->buttons = swapped;
        if (raw & PLAY_FLAG) {
            // A Start release must not count the time before the resync as a long press
            state->lastStartDownTime = SDL_GetTicks();
        }
        if (state->mouseEmulationTimer == 0 && !m_StreamMenuOpen) {
            sendGamepadState(state);
        }
        return;
    }

    int unmapped = 0;
    std::vector<SteamControllerInput::Transition> transitions =
            SteamControllerInput::transitions(m_SteamRawButtons[slot], raw, k_ButtonMap, (int)SDL_arraysize(k_ButtonMap), unmapped);
    m_SteamRawButtons[slot] = raw;
    // Pad and trigger clicks have no SDL button: plain input, part of the state as they are
    state->buttons = (state->buttons & ~unmapped) | (raw & unmapped);

    for (const SteamControllerInput::Transition& t : transitions) {
        SDL_ControllerButtonEvent event = {};
        event.type = t.pressed ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        event.timestamp = SDL_GetTicks();
        event.which = -1;
        event.button = (Uint8)t.button;
        event.state = t.pressed ? SDL_PRESSED : SDL_RELEASED;
        processControllerButton(state, &event);
        if (!state->steamOwned) {
            return;   // the slot went away meanwhile
        }
    }

    // Only the sticks, triggers or plain flags moved: sent like an SDL axis event (not in mouse
    // emulation mode, nor while the in-stream menu owns the gamepad). An unchanged report (the
    // resend after the menu closes) sends nothing, as for SDL pads.
    if (transitions.empty() && (analogChanged || unmapped != 0) &&
            state->mouseEmulationTimer == 0 && !m_StreamMenuOpen) {
        sendGamepadState(state);
    }
}


// Main thread: a Steam Controller (2026) link reported a controller. It shares the 16 slots and
// the gamepad mask with the SDL controllers: next free slot in multi-controller mode, player 0 in
// single-controller mode (its state is merged with the other pads' in sendGamepadState()).
void SdlInputHandler::steamControllerConnected(const std::shared_ptr<SteamControllerLink>& link, int generation)
{
    if (!link->connected() || link->generation() != generation) {
        // Already gone again (or reconnected as a newer generation, whose own event follows)
        return;
    }

    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_SteamLinks[i] == link) {
            if (m_SteamLinkGeneration[i] == generation) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Controller %s: duplicate arrival for generation %d ignored",
                            link->name().c_str(), generation);
                return;
            }
            // The removal of the older generation never got here: free its slot first, or
            // this controller would stay dead (and its slot and mask bit taken) for the session.
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Controller %s: generation %d arrived while generation %d still holds a slot; retiring it",
                        link->name().c_str(), generation, m_SteamLinkGeneration[i]);
            steamControllerDisconnected(link->id(), m_SteamLinkGeneration[i]);
            break;
        }
    }

    // Like an SDL pad: not into a slot still waiting for its pad's return (dropout grace)
    bool slotFree[MAX_GAMEPADS];
    for (int j = 0; j < MAX_GAMEPADS; j++) {
        slotFree[j] = m_GamepadState[j].controller == NULL && !m_GamepadState[j].steamOwned;
    }
    int i = GamepadGrace::chooseSlot(slotFree, m_GamepadGonePending, nullptr, MAX_GAMEPADS);
    if (i < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "No open gamepad slots found for Steam Controller %s!", link->name().c_str());
        return;
    }
    if (m_GamepadGonePending[i]) {
        endGamepadGoneGrace(i, true);
    }

    GamepadState* state = &m_GamepadState[i];
    SDL_memset(state, 0, sizeof(*state));
    state->steamOwned = true;
    state->index = m_MultiController ? i : 0;
    m_SteamLinks[i] = link;
    m_SteamLinkGeneration[i] = generation;
    m_SteamRawButtons[i] = 0;
    m_SteamResync[i] = false;

    if (m_MultiController) {
        m_GamepadMask |= (1 << state->index);
    }
    else {
        SDL_assert(m_GamepadMask == 0x1);
    }
    updateSteamGamepadMask();

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Gamepad %d (player %d) is: Steam Controller (2026) via %s, %s (VID/PID: 0x%.4x/0x%.4x) (caps 0x%x)",
                i, state->index, link->transportName(), link->name().c_str(),
                SteamController::VENDOR_VALVE, link->productId(), link->capabilities());

    // Arrival with the mask including the new bit, then the cached attributes and battery.
    m_SteamHost->announce((uint8_t)state->index, link, generation);
}

void SdlInputHandler::steamControllerDisconnected(int linkId, int generation)
{
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (!m_SteamLinks[i] || m_SteamLinks[i]->id() != linkId || m_SteamLinkGeneration[i] != generation) {
            continue;
        }

        GamepadState* state = &m_GamepadState[i];
        std::shared_ptr<SteamControllerLink> link = m_SteamLinks[i];

        if (m_MultiController) {
            SDL_assert(m_GamepadMask & (1 << state->index));
            m_GamepadMask &= ~(1 << state->index);
        }
        else {
            SDL_assert(m_GamepadMask == 0x1);
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Gamepad %d is gone (Steam Controller %s)",
                    state->index, link->name().c_str());

        if (state->mouseEmulationTimer != 0) {
            releaseEmulatedMouseButtons(state);
            Session::get()->notifyMouseEmulationMode(false);
            SDL_RemoveTimer(state->mouseEmulationTimer);
        }

        // Final zeroed event under the new mask, and no more forwarding for this link generation
        m_SteamHost->retire(link, (uint8_t)state->index, (uint16_t)m_GamepadMask);

        m_SteamLinks[i].reset();
        m_SteamLinkGeneration[i] = 0;
        m_SteamRawButtons[i] = 0;
        m_SteamResync[i] = false;
        SDL_memset(state, 0, sizeof(*state));

        // Nothing could navigate the in-stream menu anymore
        if (!anyGamepadAttached()) {
            closeStreamMenu();
        }
        return;
    }
}

#endif
