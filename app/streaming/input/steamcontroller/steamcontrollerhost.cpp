// SPDX-License-Identifier: GPL-3.0-or-later
#include "steamcontrollerhost.h"

#include "SDL_compat.h"
#include <Limelight.h>

#include <algorithm>
#include <mutex>
#include <vector>

namespace {

const int MAX_STEAM_SLOTS = 16;   // the gamepad mask is 16 bits wide

struct Entry {
    std::shared_ptr<SteamControllerLink> link;
    int generation = 0;
    uint8_t number = 0;
    // The arrival for this slot went to the current host connection. Cleared by suspend(): only
    // announce() opens a slot again, so nothing can precede the arrival on a new host session
    // (the host would allocate a generic pad on the first packet and reject the arrival).
    bool announced = false;
    // Reports not taken by the main thread yet (takeInput()), and its wake-up event.
    std::vector<SteamControllerHost::InputState> pending;
    bool posted = false;
    uint64_t postedAtMs = 0;
    // A gyro sample reached the host under this announcement: it is zeroed on focus loss.
    bool gyroSeen = false;
};

struct Registry {
    std::mutex mutex;
    bool alive = false;
    bool suspended = false;       // no host connection to send to (auto-reconnect in progress)
    bool unfocused = false;       // window unfocused with background gamepad input off
    bool menuOpen = false;        // the in-stream menu owns the gamepads
    bool suppressed = false;      // unfocused || menuOpen: input is held back
    uint16_t mask = 0;
    std::vector<Entry> entries;   // announced links

    // Under mutex: the controller number this link's generation is announced as, or -1.
    int numberFor(const SteamControllerLink& link, int generation) const {
        for (const Entry& e : entries) {
            if (e.announced && e.link.get() == &link && e.generation == generation) return e.number;
        }
        return -1;
    }
    // Under mutex: the announcement of this link's generation, or null.
    Entry* find(const SteamControllerLink& link, int generation) {
        for (Entry& e : entries) {
            if (e.announced && e.link.get() == &link && e.generation == generation) return &e;
        }
        return nullptr;
    }
    // Under mutex: this link's generation whether or not it is announced to the current
    // connection (its last state and the quit combo are tracked across a reconnect).
    Entry* findRegistered(const SteamControllerLink& link, int generation) {
        for (Entry& e : entries) {
            if (e.link.get() == &link && e.generation == generation) return &e;
        }
        return nullptr;
    }
    // Under mutex: the link announced as this controller number (the first in single-controller mode).
    Entry entryFor(uint16_t number) const {
        for (const Entry& e : entries) {
            if (e.announced && e.number == number) return e;
        }
        return {};
    }
};

Registry& registry() {
    static Registry instance;
    return instance;
}

}

SteamControllerHost::SteamControllerHost()
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.alive = true;
    r.suspended = false;
    r.unfocused = false;    // a new session starts from the focus notifications it receives
    r.menuOpen = false;
    r.suppressed = false;
}

SteamControllerHost::~SteamControllerHost()
{
    shutdown();
}

void SteamControllerHost::shutdown()
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.alive = false;
    r.entries.clear();
}

void SteamControllerHost::setActiveGamepadMask(uint16_t mask)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.mask = mask;
}

// Link callbacks take the registry lock while holding the device lock.
// Snapshot the links first, then update their output policy without nesting locks.
static void updateRumblePolicy()
{
    Registry& r = registry();
    std::vector<std::pair<std::shared_ptr<SteamControllerLink>, int>> devices;
    bool suppress;
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        suppress = r.suspended || r.suppressed;
        for (const auto& e : r.entries) devices.emplace_back(e.link, e.generation);
    }
    for (const auto& device : devices) {
        device.first->setRumbleSuppressed(suppress, SteamController::nowMs(), device.second);
    }
}

void SteamControllerHost::announce(uint8_t controllerNumber, const std::shared_ptr<SteamControllerLink>& link, int generation)
{
    if (controllerNumber >= MAX_STEAM_SLOTS || !link) return;
    const uint16_t capabilities = link->capabilities();
    const uint32_t supported = SteamControllerCore::supportedButtonFlags();
    Registry& r = registry();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        if (!r.alive) return;
        r.entries.erase(std::remove_if(r.entries.begin(), r.entries.end(), [&](const Entry& e) { return e.link == link; }), r.entries.end());
        Entry entry;
        entry.link = link;
        entry.generation = generation;
        entry.number = controllerNumber;
        entry.announced = !r.suspended;
        r.entries.push_back(entry);
        // No connection: the slot is registered and resume()'s caller announces it again.
        if (r.suspended) return;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Sending controller arrival: player %d type %u caps 0x%x buttons 0x%x (Steam Controller %s, mask 0x%x)",
                    controllerNumber, LI_CTYPE_STEAM, capabilities, supported, link->name().c_str(), r.mask);
        LiSendControllerArrivalEvent(controllerNumber, r.mask, LI_CTYPE_STEAM, supported, capabilities);
    }
    updateRumblePolicy();
    // Resend state and pad DOWNs; attributes and battery right after the arrival when known
    // (the link calls back into linkAttributes()/linkBattery(), which look the number up).
    link->requestInputReset();
    link->replayForArrival(generation);
}

void SteamControllerHost::retire(const std::shared_ptr<SteamControllerLink>& link, uint8_t controllerNumber, uint16_t newMask)
{
    if (controllerNumber >= MAX_STEAM_SLOTS) return;
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.entries.erase(std::remove_if(r.entries.begin(), r.entries.end(), [&](const Entry& e) { return e.link == link; }), r.entries.end());
    r.mask = newMask;
    if (!r.alive || r.suspended) return;
    LiSendMultiControllerEvent(controllerNumber, newMask, 0, 0, 0, 0, 0, 0, 0);
}

void SteamControllerHost::unpackEvent(const void* data1, const void* data2, int& linkId, int& generation, int& kind)
{
    linkId = (int)(uintptr_t)data1;
    uintptr_t packed = (uintptr_t)data2;
    kind = (int)(packed >> 24);
    generation = (int)(packed & 0xFFFFFF);
}

void SteamControllerHost::pushEvent(const SteamControllerLink& link, int generation, EventKind kind)
{
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_STEAM_CONTROLLER_LINK;
    event.user.data1 = (void*)(uintptr_t)link.id();
    event.user.data2 = (void*)(uintptr_t)(((uintptr_t)kind << 24) | ((uintptr_t)generation & 0xFFFFFF));
    SDL_PushEvent(&event);
}

// ----- host callbacks -----

void SteamControllerHost::clSteamHaptic(uint16_t controllerNumber, uint8_t length, const uint8_t* report)
{
    if (controllerNumber >= MAX_STEAM_SLOTS || report == nullptr || length == 0) return;
    Entry entry;
    {
        Registry& r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        if (!r.alive) return;
        entry = r.entryFor(controllerNumber);
    }
    if (entry.link) entry.link->steamHaptic(report, length, SteamController::nowMs(), entry.generation);
}

void SteamControllerHost::clSteamSettings(uint16_t controllerNumber, uint8_t command, uint8_t count, const uint8_t* triples)
{
    // A Bluetooth LE link advertises LI_CCAP_STEAM_SETTINGS and relays the write to its firmware
    // (minus the reserved ids). USB and puck links do not take host settings writes, as in the
    // Android client; a host that sends them anyway is ignored.
    if (controllerNumber >= MAX_STEAM_SLOTS) return;
    Entry entry;
    {
        Registry& r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        if (!r.alive) return;
        entry = r.entryFor(controllerNumber);
    }
    if (entry.link && entry.link->hostSettings(command, count, triples, SteamController::nowMs(), entry.generation)) {
        return;
    }
    static bool logged;
    if (!logged) {
        logged = true;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Steam Controller: ignoring host settings 0x%02x (%u triples) for player %u; only a Bluetooth LE link takes them (USB/puck links keep their own link settings)",
                    command, count, controllerNumber);
    }
}

bool SteamControllerHost::rumble(uint16_t controllerNumber, uint16_t lowFreqMotor, uint16_t highFreqMotor)
{
    if (controllerNumber >= MAX_STEAM_SLOTS) return false;
    Entry entry;
    {
        Registry& r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        if (!r.alive) return false;
        entry = r.entryFor(controllerNumber);
    }
    return entry.link && entry.link->rumble(lowFreqMotor, highFreqMotor, SteamController::nowMs(), entry.generation);
}

bool SteamControllerHost::setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz)
{
    if (controllerNumber >= MAX_STEAM_SLOTS) return false;
    Entry entry;
    {
        Registry& r = registry();
        std::lock_guard<std::mutex> lock(r.mutex);
        if (!r.alive) return false;
        entry = r.entryFor(controllerNumber);
    }
    if (!entry.link || !entry.link->setMotionRate(motionType, reportRateHz, entry.generation)) return false;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Steam Controller %s: motion type %u at %u Hz (host request)",
                entry.link->name().c_str(), motionType, reportRateHz);
    return true;
}

// ----- focus policy (main thread) -----

// Under the registry mutex: input starts or stops being held back.
static void applySuppression(Registry& r, bool suppress)
{
    if (r.suppressed == suppress) return;
    r.suppressed = suppress;
    if (!r.alive || r.suspended) return;
    for (Entry& e : r.entries) {
        if (!e.announced) continue;
        // Discard stale reports at either edge. The next report resynchronizes
        // the host on regain and emits fresh DOWNs for held contacts.
        e.pending.clear();
        e.posted = false;
        if (suppress) {
            // A button, stick or finger held across the focus change must not stay down on the
            // host: neutral state, and every touch of both pads cancelled.
            LiSendMultiControllerEvent((short)e.number, (short)r.mask, 0, 0, 0, 0, 0, 0, 0);
            LiSendControllerTouchEvent2((uint8_t)e.number, LI_TOUCH_EVENT_CANCEL_ALL, 0, 0, 0.0f, 0.0f, 0.0f);
            LiSendControllerTouchEvent2((uint8_t)e.number, LI_TOUCH_EVENT_CANCEL_ALL, 1, 0, 0.0f, 0.0f, 0.0f);
            if (e.gyroSeen) {
                // The host keeps the last gyro sample alive with fresh timestamps, so an always-on
                // gyro mapping would keep turning: an unfocused controller is not rotating as far
                // as the host is concerned (common-c's input stream sends zero gyro the same way).
                LiSendControllerMotionEvent((uint8_t)e.number, LI_MOTION_TYPE_GYRO, 0.0f, 0.0f, 0.0f);
            }
        }
        else {
            // The host cancelled every contact and the decoder's dedup moved on while nothing was
            // forwarded: the link's next report resends its state (to the main thread, which
            // replays it after a focus change), a fresh DOWN for every finger on the pads (held
            // across the change or begun while unfocused) and the current motion sample.
            // Lock-free, so it is safe to request under the registry mutex.
            e.link->requestInputReset();
        }
    }
}

void SteamControllerHost::notifyWindowFocus(bool focused, bool backgroundGamepad)
{
    Registry& r = registry();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        r.unfocused = !focused && !backgroundGamepad;
        applySuppression(r, r.unfocused || r.menuOpen);
    }
    updateRumblePolicy();
}

void SteamControllerHost::notifyStreamMenu(bool open)
{
    Registry& r = registry();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        r.menuOpen = open;
        applySuppression(r, r.unfocused || r.menuOpen);
    }
    updateRumblePolicy();
}

void SteamControllerHost::takeInput(std::vector<InputBatch>& batches, bool& unfocused)
{
    batches.clear();
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    unfocused = r.unfocused;
    if (!r.alive) return;
    for (Entry& e : r.entries) {
        e.posted = false;
        if (e.pending.empty()) continue;
        InputBatch batch;
        batch.link = e.link;
        batch.generation = e.generation;
        batch.states.swap(e.pending);
        batches.push_back(std::move(batch));
    }
}

bool SteamControllerHost::sendState(const SteamControllerLink& link, int generation, int buttonFlags, uint8_t lt, uint8_t rt,
                                    short lsX, short lsY, short rsX, short rsY)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    if (!r.alive || r.suspended || r.suppressed) return false;
    Entry* e = r.find(link, generation);
    if (e == nullptr) return false;
    LiSendMultiControllerEvent((short)e->number, (short)r.mask, buttonFlags, lt, rt, lsX, lsY, rsX, rsY);
    return true;
}

void SteamControllerHost::suspend()
{
    Registry& r = registry();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        r.suspended = true;
        // Every slot has to be announced to the next connection before it sends anything.
        for (Entry& e : r.entries) e.announced = false;
    }
    updateRumblePolicy();
}

void SteamControllerHost::resume()
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    r.suspended = false;
}

bool SteamControllerHost::inputSuppressed()
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    return r.suppressed;
}

// ----- listener (driver threads, link mutex held) -----

void SteamControllerHost::linkConnected(SteamControllerLink& link, int generation)
{
    pushEvent(link, generation, LinkConnected);
}

void SteamControllerHost::linkDisconnected(SteamControllerLink& link, int generation)
{
    pushEvent(link, generation, LinkDisconnected);
}

// Under the registry lock. Controller and touch packets travel through the
// same queue so a delayed SDL wake cannot reorder reports across samples.
static void queueInput(Entry* e, const SteamControllerHost::InputState& state)
{
    auto& pending = e->pending;
    if (!pending.empty() && !state.touch && !pending.back().touch &&
        pending.back().buttonFlags == state.buttonFlags) {
        pending.back() = state;
    }
    else {
        if (pending.size() >= SteamControllerHost::MAX_QUEUED_STATES) {
            auto move = std::find_if(pending.begin(), pending.end(), [](const auto& item) {
                return item.touch && item.eventType == LI_TOUCH_EVENT_MOVE;
            });
            if (move != pending.end()) pending.erase(move);
            else if (state.touch && state.eventType == LI_TOUCH_EVENT_MOVE) return;
            else if (std::any_of(pending.begin(), pending.end(), [](const auto& item) { return item.touch; })) {
                // Even contact transitions have filled the queue. Cancel both
                // pads and force the next sample to reconstruct all state.
                pending.clear();
                SteamControllerHost::InputState cancel;
                cancel.touch = true;
                cancel.eventType = LI_TOUCH_EVENT_CANCEL_ALL;
                pending.push_back(cancel);
                cancel.pad = 1;
                pending.push_back(cancel);
                e->link->requestInputReset();
                if (state.touch) return;
            }
            else pending.pop_back();
        }
        pending.push_back(state);
    }
    const uint64_t now = SteamController::nowMs();
    if (!e->posted || now - e->postedAtMs >= SteamControllerHost::INPUT_EVENT_REPOST_MS) {
        e->posted = true;
        e->postedAtMs = now;
        SDL_Event event = {};
        event.type = SDL_USEREVENT;
        event.user.code = SDL_CODE_STEAM_CONTROLLER_INPUT;
        SDL_PushEvent(&event);   // thread safe; the SDL event queue lock is a leaf
    }
}

void SteamControllerHost::linkState(SteamControllerLink& link, int generation, int buttonFlags, uint8_t lt, uint8_t rt,
                                    short lsX, short lsY, short rsX, short rsY)
{
    // Queued for the main thread, which runs it through the gamepad combos, the in-stream menu,
    // the face button swap and mouse emulation like an SDL pad's events, and sends it. Queued
    // also while suspended or held back: the reconnect overlay's cancel and the focus bookkeeping
    // need the buttons, sendState() decides what reaches the host.
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    Entry* e = r.alive ? r.findRegistered(link, generation) : nullptr;
    if (e == nullptr) return;
    InputState state;
    state.buttonFlags = buttonFlags;
    state.lt = lt; state.rt = rt;
    state.lsX = lsX; state.lsY = lsY; state.rsX = rsX; state.rsY = rsY;
    queueInput(e, state);
}

void SteamControllerHost::linkTouch(SteamControllerLink& link, int generation, uint8_t touchpadIndex, uint8_t eventType,
                                    uint32_t pointerId, float x, float y, float pressure)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    Entry* e = r.alive ? r.find(link, generation) : nullptr;
    if (!e || r.suppressed || r.suspended) return;
    InputState state;
    state.touch = true;
    state.pad = touchpadIndex;
    state.eventType = eventType;
    state.pointer = pointerId;
    state.x = x;
    state.y = y;
    state.pressure = pressure;
    queueInput(e, state);
}

void SteamControllerHost::sendTouch(const SteamControllerLink& link, int generation, const InputState& state)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    int number = r.alive ? r.numberFor(link, generation) : -1;
    if (number < 0 || r.suppressed || r.suspended) return;
    LiSendControllerTouchEvent2((uint8_t)number, state.eventType, state.pad, state.pointer,
                                state.x, state.y, state.pressure);
}

void SteamControllerHost::linkMotion(SteamControllerLink& link, int generation, uint8_t motionType, float x, float y, float z)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    Entry* e = r.alive ? r.find(link, generation) : nullptr;
    if (e == nullptr) return;
    if (motionType == LI_MOTION_TYPE_GYRO) e->gyroSeen = true;
    if (r.suppressed || r.suspended) return;
    LiSendControllerMotionEvent((uint8_t)e->number, motionType, x, y, z);
}

void SteamControllerHost::linkBattery(SteamControllerLink& link, int generation, uint8_t state, uint8_t percent)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    int number = r.alive ? r.numberFor(link, generation) : -1;
    if (number < 0 || r.suspended) return;
    LiSendControllerBatteryEvent((uint8_t)number, state, percent);
}

void SteamControllerHost::linkAttributes(SteamControllerLink& link, int generation, const SteamControllerAttributes& attributes)
{
    Registry& r = registry();
    std::lock_guard<std::mutex> lock(r.mutex);
    int number = r.alive ? r.numberFor(link, generation) : -1;
    if (number < 0 || r.suspended) return;
    LI_STEAM_CONTROLLER_ATTRIBUTES li = attributes.toLi();
    int err = LiSendSteamControllerAttributesEvent((uint8_t)number, &li);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Steam Controller %s: firmware attributes sent for player %d (valid mask 0x%02x, rc %d)",
                link.name().c_str(), number, attributes.validMask, err);
}
