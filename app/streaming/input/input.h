#pragma once

#include "settings/streamingpreferences.h"
#include "backend/computermanager.h"

#include "SDL_compat.h"
#include "dualsensetriggers.h"
#include "rumbleshaper.h"
#include "gamepadgrace.h"
#include "deadzone.h"
#include "padmouse.h"

#include <QVector>

#include <memory>

#include "steamcontroller/steamcontrollersdl.h"

class SteamControllerHost;
class SteamControllerLink;


#include <QSet>
#include <QStringList>

struct GamepadState {
    SDL_GameController* controller;
    bool hapticsAttached;
    bool speakerPcmAttached;
    SDL_JoystickID jsId;
    short index;
    // Owned by the Steam Controller (2026) driver, not SDL: controller stays null and the SDL
    // loops skip it; the slot only reserves the player index and the gamepad mask bit.
    bool steamOwned;
    // Steam Controller slots: grip sense and stick touch bits, sent with the state but kept out
    // of `buttons` so the combos still match exact button sets.
    int steamHoldFlags;

#if !SDL_VERSION_ATLEAST(2, 0, 9)
    SDL_Haptic* haptic;
    int hapticMethod;
    int hapticEffectId;
#endif

    SDL_TimerID mouseEmulationTimer;
    PadMouse::Motion mouseMotion;
    uint32_t lastStartDownTime;
    uint32_t emulatedMouseButtons;

    bool clickpadButtonEmulationEnabled;
    bool emulatedClickpadButtonDown;

    // Detached during a reconnect, so never announced to the new host session (its deferred
    // removal gets no dropout grace: a neutral state under its mask bit would make the host
    // create a pad for it).
    bool unannounced;

#if SDL_VERSION_ATLEAST(2, 0, 14)
    uint16_t gyroReportPeriodMs;
    float lastGyroEventData[SDL_arraysize(SDL_ControllerSensorEvent::data)];
    uint32_t lastGyroEventTime;

    uint16_t accelReportPeriodMs;
    float lastAccelEventData[SDL_arraysize(SDL_ControllerSensorEvent::data)];
    uint32_t lastAccelEventTime;
#endif

    int buttons;
    // Held buttons that closed the in-stream menu (or were held then): kept out of the states
    // sent to the host until each one is released (menuclosemask.h)
    int menuCloseMask;
    short lsX, lsY;
    short rsX, rsY;
    unsigned char lt, rt;
};


// activeGamepadMask is a short, so we're bounded by the number of mask bits
#define MAX_GAMEPADS 16

// SDL_USEREVENT code (with Session's own, in session.cpp): a gamepad that went has stayed away
#define SDL_CODE_GAMECONTROLLER_GONE 111

#define MAX_TRACKED_FINGERS 10

// Pushed by the Haptic rumble feel timer when a transient boost ends (handled by Session)
#define SDL_CODE_GAMECONTROLLER_RUMBLE_BOOST_END 106

#define GAMEPAD_HAPTIC_METHOD_NONE 0
#define GAMEPAD_HAPTIC_METHOD_LEFTRIGHT 1
#define GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE 2

#define GAMEPAD_HAPTIC_SIMPLE_HIFREQ_MOTOR_WEIGHT 0.33
#define GAMEPAD_HAPTIC_SIMPLE_LOWFREQ_MOTOR_WEIGHT 0.8

#define SDL_CODE_MOUSE_EMULATION_TICK 200
#define SDL_CODE_TOUCH_TIMER 201

struct TouchTimer {
    SDL_TimerID id;
    uintptr_t token;
};

struct AbsTouchState {
    bool active;
    SDL_TouchID touchId;
    SDL_FingerID fingerId;
    float downX;
    float downY;

    bool hasLastUp;
    Uint32 lastUpTime;
    float lastUpX;
    float lastUpY;

    char pressedButton;
    TouchTimer longPressTimer;
};

enum class RelTouchGestureState {
    Idle = 0,
    PendingTapOrDrag,
    Dragging,
    Completed,
};

struct RelTouchFinger {
    bool active;
    SDL_TouchID touchId;
    SDL_FingerID fingerId;
    float downX;
    float downY;
};

struct RelTouchState {
    RelTouchGestureState gestureState;
    RelTouchFinger fingers[MAX_TRACKED_FINGERS];
    int activeFingerCount;
    Uint32 lastFingerDownTime;
    char dragButton;
    char tapReleaseButton;
    TouchTimer dragTimer;
    TouchTimer tapReleaseTimer;
};

class SdlInputHandler
{
public:
    explicit SdlInputHandler(StreamingPreferences& prefs, int streamWidth, int streamHeight);

    ~SdlInputHandler();

    void setWindow(SDL_Window* window);

    // The stream resolution changed (in-stream resolution change)
    void setStreamSize(int width, int height)
    {
        m_StreamWidth = width;
        m_StreamHeight = height;
    }

    // Native pen input (Windows): handles a WM_POINTER* message for a pen.
    // Returns true if consumed (the message must then not reach DefWindowProc).
    bool handleNativePenMessage(void* hwnd, unsigned int msg, uintptr_t wParam);

    // Native pen input (Windows): forwards mouse buttons the tablet driver synthesizes for
    // pen side buttons (e.g. Wacom's default middle click), which SDL marks as touch-generated
    // and we'd otherwise drop. Returns true if consumed.
    bool handleNativePenMouseButton(unsigned int msg, uintptr_t wParam);

    // The window keeps the mouse while a tablet driver's click for a pen button is held (pen.cpp)
    void capturePenDriverButton(void* hwnd, unsigned int msg, uintptr_t wParam);

    void handleKeyEvent(SDL_KeyboardEvent* event);

    void handleMouseButtonEvent(SDL_MouseButtonEvent* event);

    void handleMouseMotionEvent(SDL_MouseMotionEvent* event);

    void handleMouseWheelEvent(SDL_MouseWheelEvent* event);

    void handleControllerAxisEvent(SDL_ControllerAxisEvent* event);

    void handleControllerButtonEvent(SDL_ControllerButtonEvent* event);

    void initializeControllers();

    void handleControllerDeviceEvent(SDL_ControllerDeviceEvent* event);

#if SDL_VERSION_ATLEAST(2, 0, 14)
    void handleControllerSensorEvent(SDL_ControllerSensorEvent* event);

    void handleControllerTouchpadEvent(SDL_ControllerTouchpadEvent* event);
#endif

#if SDL_VERSION_ATLEAST(2, 24, 0)
    void handleJoystickBatteryEvent(SDL_JoyBatteryEvent* event);
#endif

    void handleJoystickArrivalEvent(SDL_JoyDeviceEvent* event);

    // SDL_CODE_STEAM_CONTROLLER_LINK: a Steam Controller (2026) link came or went (main thread).
    void handleSteamControllerEvent(SDL_UserEvent* event);

    // SDL_CODE_STEAM_CONTROLLER_INPUT: Steam Controller (2026) state changed (main thread). Runs
    // it through the same button logic as SDL pads (combos, in-stream menu, face button swap,
    // mouse emulation) and sends it.
    void handleSteamControllerInput();

    // The same event while auto-reconnecting: true when a Steam Controller pressed B or Back
    // (cancels the reconnect, like an SDL pad). Nothing is sent.
    bool steamControllerCancelPressed();

    // Around LiStopConnection()/LiStartConnection() of an auto-reconnect or stream settings
    // change: the Steam Controller (2026) driver threads send nothing to the host in between,
    // and resume announces every Steam slot to the new host session again.
    void suspendSteamControllers();
    void resumeSteamControllers();

    // After a successful auto-reconnect or stream settings change: the new host session knows
    // no controllers, so every attached SDL gamepad is announced again (arrival first, then its
    // current state and battery), like a fresh plug-in. Call before any gamepad input is sent.
    void reannounceControllers();

    void sendText(QString& string);

    // A gamepad that went and didn't come back in time: the host is told now (gamepad.cpp)
    void finishGamepadRemoval(uintptr_t indexAndGeneration);

    void rumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor);

    void rumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    void rumbleBoostEnd(uint16_t controllerNumber, uint16_t generation);

    void setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    void setControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    void setAdaptiveTriggers(uint16_t controllerNumber, DualSenseOutputReport *report);



    void handleTouchFingerEvent(SDL_TouchFingerEvent* event);

    void handleMouseEmulationTick(int slot);

    void handleTouchTimerExpired(uintptr_t token);

    int getAttachedGamepadMask();

    // Gamepads opened through SDL (for the gamepad poll thread's idle interval)
    int getOpenGamepadCount() const;

    int getAttachedPlayStationGamepadMask();

    void raiseAllKeys();

    // Redraws the in-stream menu if it is open (host runtime state changed)
    void refreshStreamMenu();

    bool isStreamMenuOpen() const { return m_StreamMenuOpen; }
    void releaseAllEmulatedMouseButtons();

    void notifyMouseLeave();

    void notifyFocusLost();

    void notifyFocusGained();

    bool isCaptureActive();

    bool isSystemKeyCaptureActive();

    void setCaptureActive(bool active);

    bool isMouseInVideoRegion(int mouseX, int mouseY, int windowWidth = -1, int windowHeight = -1);

    void updateKeyboardGrabState();

    void updatePointerRegionLock();

    static
    QString getUnmappedGamepads();

    enum KeyCombo {
        KeyComboQuit,
        KeyComboUngrabInput,
        KeyComboToggleFullScreen,
        KeyComboToggleStatsOverlay,
        KeyComboToggleMouseMode,
        KeyComboToggleCursorHide,
        KeyComboToggleMinimize,
        KeyComboPasteText,
        KeyComboTogglePointerRegionLock,
        KeyComboQuitAndExit,
        KeyComboToggleKeyboardGrab,
        KeyComboBitrateUp,
        KeyComboBitrateDown,
        KeyComboToggleTimingGraph,
        KeyComboMax
    };

    // The Moonlight shortcut this key event triggers, or KeyComboMax
    KeyCombo matchSpecialKeyCombo(const SDL_KeyboardEvent& event) const;

private:
    GamepadState*
    findStateForGamepad(SDL_JoystickID id);

    uint8_t moonlightControllerType(SDL_GameController* controller);

    GamepadState* findOutputStateForPlayer(uint16_t controllerNumber);

    void dispatchRumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor);

    void dispatchRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    void shapedRumble(uint16_t controllerNumber, bool motors, bool triggers);

    void scheduleRumbleBoostEnd(uint16_t controllerNumber, int64_t nowMs);

    static
    Uint32
    rumbleBoostEndTimerCallback(Uint32 interval, void* param);

    void sendControllerArrival(GamepadState* state);

    void sendGamepadState(GamepadState* state);

    // All buttons, triggers and sticks of this slot released on the host (combo handling).
    void sendNeutralGamepadState(GamepadState* state);

    // A button press/release on a slot, after the slot lookup (SDL pads and Steam Controllers).
    void processControllerButton(GamepadState* state, SDL_ControllerButtonEvent* event);

    // Some gamepad (SDL or Steam Controller) could still drive the in-stream menu.
    bool anyGamepadAttached() const;

    void sendGamepadBatteryState(GamepadState* state, SDL_JoystickPowerLevel level);

    void updateSteamGamepadMask();

#if HAVE_STEAM_CONTROLLER_DRIVER
    void steamControllerConnected(const std::shared_ptr<SteamControllerLink>& link, int generation);

    void steamControllerDisconnected(int linkId, int generation);

    // The slot holding this link generation, or -1.
    int steamSlotFor(const SteamControllerLink* link, int generation) const;

    void applySteamControllerState(int slot, int buttonFlags, uint8_t lt, uint8_t rt,
                                   short lsX, short lsY, short rsX, short rsY, bool unfocused);
#endif

    void reconcileGamepadMask();

    void handleAbsoluteFingerEvent(SDL_TouchFingerEvent* event);

    void emulateAbsoluteFingerEvent(SDL_TouchFingerEvent* event);

    void disableTouchFeedback();

    void installNativePenHook();

    void removeNativePenHook();

    void handleRelativeFingerEvent(SDL_TouchFingerEvent* event);

    void releasePendingMouseCapture();

    bool startTouchTimer(TouchTimer& timer, Uint32 delayMs);

    void cancelTouchTimer(TouchTimer& timer);

    bool consumeTouchTimer(TouchTimer& timer, uintptr_t token);

    void resetTouchState();

    void handleLongPressTimerExpired();

    void handleDragTimerExpired();

    void handleTapReleaseTimerExpired();

    void triggerRelativeTapClick(char button);

    bool hasLostRelativeTouchFinger() const;

    void performSpecialKeyCombo(KeyCombo combo);

    // Gamepad in-stream menu (streammenu.cpp)
    enum class StreamMenuItem {
        BitrateUp,
        BitrateDown,
        SetBitrate,
        Resolution,
        FrameRate,
        Disconnect,
        QuitAppAndExit,
        Cancel,
        BitratePreset,
        ResolutionPreset,
        FrameRatePreset,
    };
    enum class StreamMenuPage {
        Main,
        BitratePresets,
        Resolutions,
        FrameRates,
    };
    struct StreamMenuEntry {
        StreamMenuItem item;
        // BitratePreset: kbps; ResolutionPreset: width << 16 | height; FrameRatePreset: FPS
        int value;
        QString label;
    };
    QVector<StreamMenuEntry> streamMenuEntries();
    void openStreamMenu();
    void closeStreamMenu();
    void renderStreamMenu();
    void activateStreamMenuEntry(const StreamMenuEntry& entry);
    // Consumes the button while the menu is open. Returns true if handled.
    bool handleStreamMenuButton(GamepadState* state, SDL_ControllerButtonEvent* event);

    bool m_StreamMenuOpen = false;
    StreamMenuPage m_StreamMenuPage = StreamMenuPage::Main;
    StreamMenuItem m_StreamMenuSelectedItem = StreamMenuItem::Disconnect;
    int m_StreamMenuSelectedValue = 0;
    // The user moved the selection since the menu opened
    bool m_StreamMenuSelectionTouched = false;

    static
    bool isTouchFingerLost(SDL_TouchID touchId, SDL_FingerID fingerId);

    static
    Uint32 mouseEmulationTimerCallback(Uint32 interval, void* param);

    static
    Uint32 gamepadGoneTimerCallback(Uint32 interval, void* param);

    // Ends a deferred removal now: the slot is free for good and (tellHost) the host is told
    void endGamepadGoneGrace(int index, bool tellHost);

    static
    Uint32 touchTimerCallback(Uint32 interval, void* param);

    SDL_Window* m_Window;
    bool m_MultiController;
    bool m_GamepadMouse;
    bool m_SmoothGamepadMouse;
    bool m_DualSenseHaptics;
    bool m_SwapMouseButtons;
    bool m_ReverseScrollDirection;
    bool m_SwapFaceButtons;
    int m_StickOuterDeadzone;
    int m_TriggerDeadzone;

    bool m_NeedsManualCaptureOnLeave;
    bool m_MouseWasInVideoRegion;
    bool m_PendingMouseButtonsAllUpOnVideoRegionLeave;
    bool m_PointerRegionLockActive;
    bool m_PointerRegionLockToggledByUser;
    StreamingPreferences::PointerRegionLockMode m_PointerRegionLockMode;

    int m_GamepadMask;
    // A gamepad that went: the host keeps it for GamepadGrace::k_GraceMs, in case it comes back
    // (gamepad.cpp). Per slot: the deferred removal, its timer, the pad's identity and the motion
    // event rates the host asked for (restored when the pad comes back).
    bool m_GamepadGonePending[MAX_GAMEPADS] = {};
    uint32_t m_GamepadGoneGeneration[MAX_GAMEPADS] = {};
    SDL_TimerID m_GamepadGoneTimer[MAX_GAMEPADS] = {};
    GamepadGrace::GoneDevice m_GamepadGoneDevice[MAX_GAMEPADS] = {};
    uint16_t m_GamepadGoneAccelPeriodMs[MAX_GAMEPADS] = {};
    uint16_t m_GamepadGoneGyroPeriodMs[MAX_GAMEPADS] = {};
    GamepadState m_GamepadState[MAX_GAMEPADS];

    // Null unless the user changed Rumble feel or Controller rumble intensity (stock rumble)
    std::unique_ptr<RumbleShaper> m_RumbleShaper;
    // Haptic feel boost-end replay, per host controller number
    SDL_TimerID m_RumbleBoostTimer[MAX_GAMEPADS];
    uint16_t m_RumbleBoostGeneration[MAX_GAMEPADS];
    bool m_RumbleBoostMotors[MAX_GAMEPADS];
    bool m_RumbleBoostTriggers[MAX_GAMEPADS];
    QSet<uint32_t> m_KeysDown;
    bool m_FakeMouseCaptureActive;
    bool m_KeyboardCaptureActive;
    QString m_OldIgnoreDevices;
    QString m_OldIgnoreDevicesExcept;
#if HAVE_STEAM_CONTROLLER_DRIVER
    bool m_SteamHintChanged;
    QString m_OldHidapiSteamHint;
    SteamControllerHost* m_SteamHost;
    SteamControllerRunner* m_SteamController;
    std::shared_ptr<SteamControllerLink> m_SteamLinks[MAX_GAMEPADS];
    int m_SteamLinkGeneration[MAX_GAMEPADS];
    // The link's last raw buttons (before the face button swap), diffed into button transitions
    int m_SteamRawButtons[MAX_GAMEPADS];
    // The next state is taken as is (no transitions) and sent: after a reconnect or focus regain,
    // when the host's view of the slot was reset
    bool m_SteamResync[MAX_GAMEPADS];
#endif
    bool m_OverrodeIgnoreDevices;
    bool m_OverrodeIgnoreDevicesExcept;
    QStringList m_IgnoreDeviceGuids;
    StreamingPreferences::CaptureSysKeysMode m_CaptureSystemKeysMode;
    bool m_BackgroundGamepad;
    int m_MouseCursorCapturedVisibilityState;

    struct {
        KeyCombo keyCombo;
        SDL_Keycode keyCode;
        SDL_Scancode scanCode;
        bool enabled;
    } m_SpecialKeyCombos[KeyComboMax];

    int m_StreamWidth;
    int m_StreamHeight;
    bool m_AbsoluteMouseMode;
    bool m_AbsoluteTouchMode;
    bool m_DisabledTouchFeedback;
    bool m_StylusAsPen; // StreamingPreferences::stylusAsPen (native Windows pen input, pen.cpp)
    void* m_NativePenHwnd;
    bool m_NativePenLogged;
    float m_LastPenX;
    float m_LastPenY;
    uint8_t m_PenClicksForwarded = 0; // the pen driver's clicks whose press went to the host (their release follows)
    bool m_PenButtonCapture = false; // the window keeps the mouse for a pen button's click (driver-made)
    bool m_PenInRange = false;       // the pen hovers or touches (WM_POINTER)
    uint64_t m_LastPenMessageMs = 0; // GetTickCount64() of the last pen WM_POINTER message

    AbsTouchState m_AbsTouch;
    RelTouchState m_RelTouch;

    static const int k_ButtonMap[];
};
