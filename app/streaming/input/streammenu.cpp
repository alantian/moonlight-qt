// Gamepad-reachable in-stream menu, drawn as text in the status overlay so
// every renderer (D3D11, Metal/VT, EGL, VAAPI, VDPAU, SDL, Steam Link) shows
// it without changes. Select+L1+R1+A opens it and closes it again.
//
// The bitrate items follow the Android (Back) and iOS (edge swipe / tvOS
// Play/Pause) stream menus: same items, order and gating, only shown when the
// host advertises "runtime_bitrate" in /api/abr/capabilities (Vibeshine).
// Deliberate divergences: Android/iOS only show their menu on such hosts
// because it replaces a stock button; Qt opens it with a new explicit chord,
// so it is available on stock Sunshine/GFE hosts too, with only the stock
// actions and no protocol traffic beyond what those actions already do.
// It also offers Qt's Quit App and Exit (Ctrl+Alt+Shift+E).

#include "input.h"

#include "streaming/hostruntimecontrol.h"
#include "streaming/session.h"

#include <Limelight.h>

// Same presets as the iOS menu, offered up to the host's bitrate ceiling
static const int k_BitratePresetsMbps[] = { 5, 10, 20, 30, 50, 80, 100, 150, 200, 300, 500, 800, 1000 };

// Long pages (the presets) are shown as a window around the selection
#define STREAM_MENU_MAX_VISIBLE_ENTRIES 6

static QString formatMbps(int kbps)
{
    return QString::number(kbps / 1000.0, 'f', kbps % 1000 ? 1 : 0);
}

QVector<SdlInputHandler::StreamMenuEntry> SdlInputHandler::streamMenuEntries()
{
    QVector<StreamMenuEntry> entries;
    HostRuntimeControl* control = Session::get()->getHostRuntimeControl();
    bool runtimeBitrate = control != nullptr &&
            control->runtimeBitrateSupport() == HostRuntimeControl::RuntimeBitrateSupport::Supported;

    if (m_StreamMenuPresetPage && runtimeBitrate) {
        int current = control->currentBitrateKbps();
        int maxKbps = qMax(control->maxBitrateKbps(), current);
        for (int mbps : k_BitratePresetsMbps) {
            int kbps = mbps * 1000;
            if (kbps > maxKbps) {
                break;
            }
            entries.append({ StreamMenuItem::BitratePreset, kbps,
                             kbps == current ?
                                 QObject::tr("%1 Mbps (current)").arg(mbps) :
                                 QObject::tr("%1 Mbps").arg(mbps) });
        }
        entries.append({ StreamMenuItem::Cancel, 0, QObject::tr("Cancel") });
        return entries;
    }

    if (runtimeBitrate) {
        entries.append({ StreamMenuItem::BitrateUp, 0, QObject::tr("Increase Bitrate") });
        entries.append({ StreamMenuItem::BitrateDown, 0, QObject::tr("Decrease Bitrate") });
        entries.append({ StreamMenuItem::SetBitrate, 0, QObject::tr("Set Bitrate...") });
    }
    entries.append({ StreamMenuItem::Disconnect, 0, QObject::tr("Disconnect") });
    // A remote-session join never quits the host app (it belongs to another client)
    entries.append({ StreamMenuItem::QuitAppAndExit, 0,
                     Session::get()->isHostControlSession() ?
                         QObject::tr("Disconnect and Exit Moonlight") :
                         QObject::tr("Quit App and Exit Moonlight") });
    entries.append({ StreamMenuItem::Cancel, 0, QObject::tr("Cancel") });
    return entries;
}

void SdlInputHandler::openStreamMenu()
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Opening the in-stream menu");

    m_StreamMenuOpen = true;
    m_StreamMenuPresetPage = false;
    // Start on Cancel, so a repeated combo or a double-tap of A never disconnects
    m_StreamMenuSelectedItem = StreamMenuItem::Cancel;
    m_StreamMenuSelectedKbps = 0;
    m_StreamMenuSelectionTouched = false;

    // Nothing reaches the host while the menu is open: release everything held
    // on every pad (not resynced on close; the next pad event does that)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr) {
            LiSendMultiControllerEvent(m_GamepadState[i].index, m_GamepadMask,
                                       0, 0, 0, 0, 0, 0, 0);
        }
    }

    // Learn whether the host supports runtime bitrate (one background request,
    // only the first time). The menu redraws with the bitrate items once known.
    if (HostRuntimeControl* control = Session::get()->getHostRuntimeControl()) {
        control->probeRuntimeBitrate();
    }

    renderStreamMenu();
}

void SdlInputHandler::closeStreamMenu()
{
    if (!m_StreamMenuOpen) {
        return;
    }
    m_StreamMenuOpen = false;
    m_StreamMenuPresetPage = false;
    Session::get()->getOverlayManager().setStatusMessage(Overlay::StatusSource::StreamMenu, "");
}

void SdlInputHandler::refreshStreamMenu()
{
    if (m_StreamMenuOpen) {
        renderStreamMenu();
    }
}

void SdlInputHandler::renderStreamMenu()
{
    QVector<StreamMenuEntry> entries = streamMenuEntries();
    if (entries.isEmpty()) {
        closeStreamMenu();
        return;
    }

    // An untouched default moves to Increase Bitrate once the host supports it
    if (!m_StreamMenuSelectionTouched && !m_StreamMenuPresetPage &&
            entries.first().item == StreamMenuItem::BitrateUp) {
        m_StreamMenuSelectedItem = StreamMenuItem::BitrateUp;
    }

    // Keep the selection on the same entry when items appear or disappear
    int selected = -1;
    for (int i = 0; i < entries.size(); i++) {
        if (entries[i].item == m_StreamMenuSelectedItem &&
                (entries[i].item != StreamMenuItem::BitratePreset || entries[i].kbps == m_StreamMenuSelectedKbps)) {
            selected = i;
            break;
        }
    }
    if (selected < 0) {
        selected = 0;
        m_StreamMenuSelectedItem = entries[0].item;
        m_StreamMenuSelectedKbps = entries[0].kbps;
    }

    HostRuntimeControl* control = Session::get()->getHostRuntimeControl();
    bool runtimeBitrate = control != nullptr &&
            control->runtimeBitrateSupport() == HostRuntimeControl::RuntimeBitrateSupport::Supported;
    if (!runtimeBitrate) {
        // streamMenuEntries() already fell back to the main page
        m_StreamMenuPresetPage = false;
    }

    QString text;
    if (m_StreamMenuPresetPage) {
        text = QObject::tr("Set Bitrate") + "\n" +
               QObject::tr("Current: %1 Mbps").arg(formatMbps(control->currentBitrateKbps()));
    }
    else {
        text = QObject::tr("Stream Menu");
        if (runtimeBitrate) {
            text += "\n" + QObject::tr("Bitrate: %1 Mbps").arg(formatMbps(control->currentBitrateKbps()));
        }
    }
    text += "\n";

    int first = 0;
    int last = entries.size();
    if (entries.size() > STREAM_MENU_MAX_VISIBLE_ENTRIES) {
        first = qBound(0, selected - STREAM_MENU_MAX_VISIBLE_ENTRIES / 2,
                       (int)entries.size() - STREAM_MENU_MAX_VISIBLE_ENTRIES);
        last = first + STREAM_MENU_MAX_VISIBLE_ENTRIES;
    }
    if (first > 0) {
        text += "\n   ...";
    }
    for (int i = first; i < last; i++) {
        text += (i == selected ? "\n > " : "\n   ") + entries[i].label;
    }
    if (last < entries.size()) {
        text += "\n   ...";
    }

    text += "\n\n" + (m_StreamMenuPresetPage ?
                          QObject::tr("D-pad: move   A: select   B: back") :
                          QObject::tr("D-pad: move   A: select   B: close"));

    Session::get()->getOverlayManager().setStatusMessage(Overlay::StatusSource::StreamMenu,
                                                        text.toUtf8().toStdString());
}

void SdlInputHandler::activateStreamMenuEntry(const StreamMenuEntry& entry)
{
    HostRuntimeControl* control = Session::get()->getHostRuntimeControl();

    switch (entry.item) {
    case StreamMenuItem::BitrateUp:
    case StreamMenuItem::BitrateDown:
        // Stays open so the bitrate can be stepped repeatedly
        if (control != nullptr) {
            control->requestBitrateStep(entry.item == StreamMenuItem::BitrateUp ? 1 : -1);
        }
        break;

    case StreamMenuItem::SetBitrate:
    {
        m_StreamMenuPresetPage = true;
        // Preselect the nearest preset at or below the current bitrate
        int current = control != nullptr ? control->currentBitrateKbps() : 0;
        m_StreamMenuSelectedItem = StreamMenuItem::BitratePreset;
        m_StreamMenuSelectedKbps = k_BitratePresetsMbps[0] * 1000;
        for (int mbps : k_BitratePresetsMbps) {
            if (mbps * 1000 <= current) {
                m_StreamMenuSelectedKbps = mbps * 1000;
            }
        }
        renderStreamMenu();
        break;
    }

    case StreamMenuItem::BitratePreset:
        closeStreamMenu();
        if (control != nullptr) {
            control->requestBitrateKbps(entry.kbps);
        }
        break;

    case StreamMenuItem::Disconnect:
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "User disconnected from the stream menu");
        closeStreamMenu();
        performSpecialKeyCombo(KeyComboQuit);
        break;

    case StreamMenuItem::QuitAppAndExit:
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "User quit the app from the stream menu");
        closeStreamMenu();
        performSpecialKeyCombo(KeyComboQuitAndExit);
        break;

    case StreamMenuItem::Cancel:
        closeStreamMenu();
        break;
    }
}

bool SdlInputHandler::handleStreamMenuButton(GamepadState* state, SDL_ControllerButtonEvent* event)
{
    if (!m_StreamMenuOpen) {
        return false;
    }

    // Keep our view of the pad current, but nothing reaches the host while the
    // menu is open (the host was sent a neutral state when it opened).
    if (event->state == SDL_PRESSED) {
        state->buttons |= k_ButtonMap[event->button];
    }
    else {
        state->buttons &= ~k_ButtonMap[event->button];
        return true;
    }

    // The menu combo closes it again
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | A_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Closing the in-stream menu (combo)");
        closeStreamMenu();
        return true;
    }

    // The stock quit combo keeps working while the menu is open
    if (state->buttons == (PLAY_FLAG | BACK_FLAG | LB_FLAG | RB_FLAG) && qgetenv("NO_GAMEPAD_QUIT") != "1") {
        closeStreamMenu();
        performSpecialKeyCombo(KeyComboQuit);
        return true;
    }

    QVector<StreamMenuEntry> entries = streamMenuEntries();
    int selected = 0;
    for (int i = 0; i < entries.size(); i++) {
        if (entries[i].item == m_StreamMenuSelectedItem &&
                (entries[i].item != StreamMenuItem::BitratePreset || entries[i].kbps == m_StreamMenuSelectedKbps)) {
            selected = i;
            break;
        }
    }

    switch (event->button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
    {
        int count = (int)entries.size();
        selected = (selected + (event->button == SDL_CONTROLLER_BUTTON_DPAD_UP ? -1 : 1) + count) % count;
    }
        m_StreamMenuSelectedItem = entries[selected].item;
        m_StreamMenuSelectedKbps = entries[selected].kbps;
        m_StreamMenuSelectionTouched = true;
        renderStreamMenu();
        break;

    case SDL_CONTROLLER_BUTTON_A:
        activateStreamMenuEntry(entries[selected]);
        break;

    case SDL_CONTROLLER_BUTTON_B:
        if (m_StreamMenuPresetPage) {
            m_StreamMenuPresetPage = false;
            m_StreamMenuSelectedItem = StreamMenuItem::SetBitrate;
            renderStreamMenu();
        }
        else {
            closeStreamMenu();
        }
        break;

    default:
        break;
    }

    return true;
}
