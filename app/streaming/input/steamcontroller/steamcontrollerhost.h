// SPDX-License-Identifier: GPL-3.0-or-later
// Bridge between the Steam Controller (2026) links and the host connection: the process-wide
// registry that maps Moonlight controller numbers to links (so the common-c callbacks, which
// arrive on the control receive thread, reach the driver without the SDL event queue), the
// LiSend* calls made from the reader threads (motion, battery, attributes), and the SDL
// user events that hand link arrival/removal and the ordered pad and button/stick/trigger state to the main
// thread. The main thread owns the 16 controller slots and the gamepad mask, and runs the state
// through the same gamepad logic as SDL pads (combos, in-stream menu, face button swap, mouse
// emulation) before sending it with sendState().
//
// Lock order: a link's mutex may be held when the registry mutex is taken (reader thread ->
// listener -> registry); the registry mutex is a leaf. Host callbacks copy the link out of the
// registry with its announced generation and call it after releasing the registry mutex.
// The link validates that generation under its own mutex before accepting feedback. The main
// thread never holds the registry mutex while calling into a link.
#pragma once

#include "steamcontrollerlink.h"

#include <memory>
#include <vector>

// SDL_USEREVENT code for link arrival/removal (the other SDL_CODE_* live in session.cpp).
#define SDL_CODE_STEAM_CONTROLLER_LINK 109
// SDL_USEREVENT code: a link's state changed; the main thread drains it with takeInput().
#define SDL_CODE_STEAM_CONTROLLER_INPUT 110

class SteamControllerHost : public SteamControllerLink::Listener {
public:
    enum EventKind { LinkConnected = 1, LinkDisconnected = 2 };

    // One state report of a link (Limelight button flags, triggers, sticks).
    struct InputState {
        bool touch = false;
        uint8_t pad = 0, eventType = 0;
        uint32_t pointer = 0;
        float x = 0, y = 0, pressure = 0;
        int buttonFlags = 0;
        uint8_t lt = 0, rt = 0;
        short lsX = 0, lsY = 0, rsX = 0, rsY = 0;
    };
    // The reports one link generation queued since the last takeInput(), oldest first. Reports
    // moving only sticks or triggers coalesce unless a touch intervenes.
    struct InputBatch {
        std::shared_ptr<SteamControllerLink> link;
        int generation = 0;
        std::vector<InputState> states;
    };
    static const size_t MAX_QUEUED_STATES = 64;
    // One SDL_CODE_STEAM_CONTROLLER_INPUT event is outstanding per slot; if it was not drained
    // within this time (a modal loop dropped it), the next report posts another.
    static const uint64_t INPUT_EVENT_REPOST_MS = 100;

    SteamControllerHost();
    ~SteamControllerHost() override;

    // ----- main thread (SdlInputHandler) -----
    // The host sees one mask for SDL and Steam controllers; keep the registry's copy current.
    static void setActiveGamepadMask(uint16_t mask);
    // The slot was allocated: send the arrival event (and the cached attributes/battery) and let
    // the link's reports through under this controller number.
    void announce(uint8_t controllerNumber, const std::shared_ptr<SteamControllerLink>& link, int generation);
    // The slot was freed: stop forwarding and send the final zeroed state under the new mask.
    void retire(const std::shared_ptr<SteamControllerLink>& link, uint8_t controllerNumber, uint16_t newMask);
    // Session end: nothing is sent to the host from now on (before the runner's threads stop).
    void shutdown();

    // The host connection is being stopped and restarted (auto-reconnect, stream settings
    // change): between suspend() and resume() nothing is sent to it. Every LiSend* of the bridge
    // runs under the registry mutex, so suspend() returns only once no driver thread is inside
    // moonlight-common-c. Links stay registered; after resume() the caller announces them again.
    static void suspend();
    static void resume();

    // Main thread: every report queued since the last call (SDL_CODE_STEAM_CONTROLLER_INPUT), and
    // whether input is held back for an unfocused window (then the caller only tracks it).
    static void takeInput(std::vector<InputBatch>& batches, bool& unfocused);
    // Main thread: the state SdlInputHandler computed for this slot. Sent only while the link
    // generation is announced to the current host connection and input is not held back
    // (unfocused window, in-stream menu). True if it was sent.
    static void sendTouch(const SteamControllerLink& link, int generation, const InputState& state);
    static bool sendState(const SteamControllerLink& link, int generation, int buttonFlags, uint8_t lt, uint8_t rt,
                          short lsX, short lsY, short rsX, short rsY);

    static void unpackEvent(const void* data1, const void* data2, int& linkId, int& generation, int& kind);

    // ----- host callbacks (any thread) -----
    static void clSteamHaptic(uint16_t controllerNumber, uint8_t length, const uint8_t* report);
    static void clSteamSettings(uint16_t controllerNumber, uint8_t command, uint8_t count, const uint8_t* triples);
    // True when a Steam slot owns this controller number and took the request.
    static bool rumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor);
    static bool setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    // ----- main thread (SdlInputHandler focus notifications) -----
    // The raw HID links follow the background gamepad preference like SDL's pads do
    // (SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS): with it off, input stops reaching the host
    // while the window has no focus. On loss every announced slot gets one neutral state and a
    // cancel of its pad touches; on regain every link resends its state, pad touches and motion
    // (SdlInputHandler replays the state). Transport, keep-alives and host feedback are untouched.
    static void notifyWindowFocus(bool focused, bool backgroundGamepad);
    // The in-stream menu is open: nothing of the Steam Controller reaches the host (neutral state
    // and pad touches cancelled on open); its buttons drive the menu through takeInput().
    static void notifyStreamMenu(bool open);
    static bool inputSuppressed();

    // ----- SteamControllerLink::Listener (driver threads) -----
    void linkConnected(SteamControllerLink& link, int generation) override;
    void linkDisconnected(SteamControllerLink& link, int generation) override;
    void linkState(SteamControllerLink& link, int generation, int buttonFlags, uint8_t lt, uint8_t rt,
                   short lsX, short lsY, short rsX, short rsY) override;
    void linkTouch(SteamControllerLink& link, int generation, uint8_t touchpadIndex, uint8_t eventType,
                   uint32_t pointerId, float x, float y, float pressure) override;
    void linkMotion(SteamControllerLink& link, int generation, uint8_t motionType, float x, float y, float z) override;
    void linkBattery(SteamControllerLink& link, int generation, uint8_t state, uint8_t percent) override;
    void linkAttributes(SteamControllerLink& link, int generation, const SteamControllerAttributes& attributes) override;

private:
    void pushEvent(const SteamControllerLink& link, int generation, EventKind kind);
};
