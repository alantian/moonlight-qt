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
//
// Resolution... and Frame Rate... follow iOS (ios-reconnect): same presets
// and gating (runtime-bitrate hosts only; not in host-control sessions, whose
// reconnect would /launch again). Picking one reconnects (/resume)
// with the new values for this stream only (Session::requestStreamSettingsChange).

#include "input.h"
#include "streaming/input/menuclosemask.h"
#include "streaming/input/steamcontroller/steamcontrollerhost.h"

#include "streaming/hostruntimecontrol.h"
#include "streaming/session.h"

#include <Limelight.h>

// Same presets as the iOS menu, offered up to the host's bitrate ceiling
static const int k_BitratePresetsMbps[] = { 5, 10, 20, 30, 50, 80, 100, 150, 200, 300, 500, 800, 1000, 1500, 2000 };

// Same presets as the iOS menu (plus the display's native size)
static const int k_ResolutionPresets[][2] = { { 1280, 720 }, { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 } };
// Shown up to the display's refresh rate (at least 60), plus the current one
static const int k_FrameRatePresets[] = { 30, 60, 90, 120 };

static int packResolution(int width, int height)
{
    return (width << 16) | height;
}

// Long pages (the presets) are shown as a window around the selection
#define STREAM_MENU_MAX_VISIBLE_ENTRIES 6

static QString formatMbps(int kbps)
{
    return QString::number(kbps / 1000.0, 'f', kbps % 1000 ? 1 : 0);
}

QVector<SdlInputHandler::StreamMenuEntry> SdlInputHandler::streamMenuEntries()
{
    QVector<StreamMenuEntry> entries;
    Session* session = Session::get();
    HostRuntimeControl* control = session->getHostRuntimeControl();
    bool runtimeBitrate = control != nullptr &&
            control->runtimeBitrateSupport() == HostRuntimeControl::RuntimeBitrateSupport::Supported;

    // Resolution / frame rate changes reconnect, which a host-control session
    // (remote join) would do with /launch: not offered there
    bool streamSettings = runtimeBitrate && !session->isHostControlSession();

    // Every sub-page belongs to runtime-bitrate hosts; otherwise only the main page exists
    if (m_StreamMenuPage == StreamMenuPage::BitratePresets && runtimeBitrate) {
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

    if (m_StreamMenuPage == StreamMenuPage::Resolutions && streamSettings) {
        QVector<QSize> modes;
        for (const auto& preset : k_ResolutionPresets) {
            modes.append(QSize(preset[0], preset[1]));
        }
        // Native last, unless it is one of the presets
        QSize native = session->nativeDisplaySize();
        bool nativeEntry = native.isValid() && !native.isEmpty() && !modes.contains(native);
        if (nativeEntry) {
            modes.append(native);
        }
        for (int i = 0; i < modes.size(); i++) {
            const QSize& mode = modes[i];
            bool current = mode.width() == session->streamWidth() && mode.height() == session->streamHeight();
            QString size = QString("%1x%2").arg(mode.width()).arg(mode.height());
            QString label = nativeEntry && i == modes.size() - 1 ?
                        QObject::tr("Native: %1").arg(size) : size;
            if (current) {
                label = QObject::tr("%1 (current)").arg(label);
            }
            entries.append({ StreamMenuItem::ResolutionPreset, packResolution(mode.width(), mode.height()), label });
        }
        entries.append({ StreamMenuItem::Cancel, 0, QObject::tr("Cancel") });
        return entries;
    }

    if (m_StreamMenuPage == StreamMenuPage::FrameRates && streamSettings) {
        int current = session->streamFps();
        int maxFps = qMax(60, session->displayRefreshRate());
        for (int fps : k_FrameRatePresets) {
            if (fps > maxFps && fps != current) {
                continue;
            }
            entries.append({ StreamMenuItem::FrameRatePreset, fps,
                             fps == current ?
                                 QObject::tr("%1 FPS (current)").arg(fps) :
                                 QObject::tr("%1 FPS").arg(fps) });
        }
        entries.append({ StreamMenuItem::Cancel, 0, QObject::tr("Cancel") });
        return entries;
    }

    if (runtimeBitrate) {
        entries.append({ StreamMenuItem::BitrateUp, 0, QObject::tr("Increase Bitrate") });
        entries.append({ StreamMenuItem::BitrateDown, 0, QObject::tr("Decrease Bitrate") });
        entries.append({ StreamMenuItem::SetBitrate, 0, QObject::tr("Set Bitrate...") });
    }
    if (streamSettings) {
        entries.append({ StreamMenuItem::Resolution, 0, QObject::tr("Resolution...") });
        entries.append({ StreamMenuItem::FrameRate, 0, QObject::tr("Frame Rate...") });
    }
    entries.append({ StreamMenuItem::Disconnect, 0, QObject::tr("Disconnect") });
    // A remote-session join never quits the host app (it belongs to another client)
    entries.append({ StreamMenuItem::QuitAppAndExit, 0,
                     session->isHostControlSession() ?
                         QObject::tr("Disconnect and Exit Moonlight") :
                         QObject::tr("Quit App and Exit Moonlight") });
    entries.append({ StreamMenuItem::Cancel, 0, QObject::tr("Cancel") });
    return entries;
}

void SdlInputHandler::openStreamMenu()
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Opening the in-stream menu");

    m_StreamMenuOpen = true;
    m_StreamMenuPage = StreamMenuPage::Main;
    // Start on Cancel, so a repeated combo or a double-tap of A never disconnects.
    // On runtime-bitrate hosts the untouched default moves to Increase Bitrate
    // (see renderStreamMenu()), which is equally harmless.
    m_StreamMenuSelectedItem = StreamMenuItem::Cancel;
    m_StreamMenuSelectedValue = 0;
    m_StreamMenuSelectionTouched = false;

    // Nothing reaches the host while the menu is open: release everything held
    // on every pad (not resynced on close; the next pad event does that)
    releaseAllEmulatedMouseButtons();
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr) {
            LiSendMultiControllerEvent(m_GamepadState[i].index, m_GamepadMask,
                                       0, 0, 0, 0, 0, 0, 0);
        }
    }
#if HAVE_STEAM_CONTROLLER_DRIVER
    // The Steam Controller (2026) driver: neutral state and pad touches cancelled now, touch and
    // motion held back until the menu closes. Its buttons drive the menu like an SDL pad's
    // (SdlInputHandler::handleSteamControllerInput()).
    if (m_SteamHost != nullptr) {
        SteamControllerHost::notifyStreamMenu(true);
    }
#endif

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
    m_StreamMenuPage = StreamMenuPage::Main;
    // The buttons held now (the A, B or combo that closed the menu) were the menu's: none reaches
    // the host with a later state of the pad (a stick move, another button, the Steam resync
    // below) until it is released and pressed again.
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        m_GamepadState[i].menuCloseMask = MenuCloseMask::onMenuClosed(m_GamepadState[i].buttons);
    }
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_SteamHost != nullptr) {
        SteamControllerHost::notifyStreamMenu(false);
        // The host got a neutral state when the menu opened: each Steam slot's next state (the
        // links resend it now) is taken as is and sent, so a stick or trigger held through the
        // menu is back on the host (buttons held now stay masked until released, as above).
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            if (m_GamepadState[i].steamOwned) {
                m_SteamResync[i] = true;
            }
        }
    }
#endif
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
    if (!m_StreamMenuSelectionTouched && m_StreamMenuPage == StreamMenuPage::Main &&
            entries.first().item == StreamMenuItem::BitrateUp) {
        m_StreamMenuSelectedItem = StreamMenuItem::BitrateUp;
    }

    // Keep the selection on the same entry when items appear or disappear
    int selected = -1;
    for (int i = 0; i < entries.size(); i++) {
        if (entries[i].item == m_StreamMenuSelectedItem && entries[i].value == m_StreamMenuSelectedValue) {
            selected = i;
            break;
        }
    }
    if (selected < 0) {
        selected = 0;
        m_StreamMenuSelectedItem = entries[0].item;
        m_StreamMenuSelectedValue = entries[0].value;
    }

    HostRuntimeControl* control = Session::get()->getHostRuntimeControl();
    bool runtimeBitrate = control != nullptr &&
            control->runtimeBitrateSupport() == HostRuntimeControl::RuntimeBitrateSupport::Supported;
    if (!runtimeBitrate ||
            (Session::get()->isHostControlSession() && m_StreamMenuPage != StreamMenuPage::BitratePresets)) {
        // streamMenuEntries() already fell back to the main page
        m_StreamMenuPage = StreamMenuPage::Main;
    }

    Session* session = Session::get();
    QString text;
    if (m_StreamMenuPage == StreamMenuPage::BitratePresets) {
        text = QObject::tr("Set Bitrate") + "\n" +
               QObject::tr("Current: %1 Mbps").arg(formatMbps(control->currentBitrateKbps()));
    }
    else if (m_StreamMenuPage == StreamMenuPage::Resolutions) {
        text = QObject::tr("Resolution") + "\n" +
               QObject::tr("Current: %1x%2. The stream reconnects with the new resolution.")
                   .arg(session->streamWidth()).arg(session->streamHeight());
    }
    else if (m_StreamMenuPage == StreamMenuPage::FrameRates) {
        text = QObject::tr("Frame Rate") + "\n" +
               QObject::tr("Current: %1 FPS. The stream reconnects with the new frame rate.")
                   .arg(session->streamFps());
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

    text += "\n\n" + (m_StreamMenuPage != StreamMenuPage::Main ?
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
        m_StreamMenuPage = StreamMenuPage::BitratePresets;
        // Preselect the nearest preset at or below the current bitrate
        int current = control != nullptr ? control->currentBitrateKbps() : 0;
        m_StreamMenuSelectedItem = StreamMenuItem::BitratePreset;
        m_StreamMenuSelectedValue = k_BitratePresetsMbps[0] * 1000;
        for (int mbps : k_BitratePresetsMbps) {
            if (mbps * 1000 <= current) {
                m_StreamMenuSelectedValue = mbps * 1000;
            }
        }
        renderStreamMenu();
        break;
    }

    case StreamMenuItem::BitratePreset:
        closeStreamMenu();
        if (control != nullptr) {
            control->requestBitrateKbps(entry.value);
        }
        break;

    case StreamMenuItem::Resolution:
        // Preselect the current resolution (falls back to the first entry)
        m_StreamMenuPage = StreamMenuPage::Resolutions;
        m_StreamMenuSelectedItem = StreamMenuItem::ResolutionPreset;
        m_StreamMenuSelectedValue = packResolution(Session::get()->streamWidth(), Session::get()->streamHeight());
        renderStreamMenu();
        break;

    case StreamMenuItem::FrameRate:
        m_StreamMenuPage = StreamMenuPage::FrameRates;
        m_StreamMenuSelectedItem = StreamMenuItem::FrameRatePreset;
        m_StreamMenuSelectedValue = Session::get()->streamFps();
        renderStreamMenu();
        break;

    case StreamMenuItem::ResolutionPreset:
        closeStreamMenu();
        Session::get()->requestStreamSettingsChange(entry.value >> 16, entry.value & 0xFFFF,
                                                    Session::get()->streamFps());
        break;

    case StreamMenuItem::FrameRatePreset:
        closeStreamMenu();
        Session::get()->requestStreamSettingsChange(Session::get()->streamWidth(), Session::get()->streamHeight(),
                                                    entry.value);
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
        if (entries[i].item == m_StreamMenuSelectedItem && entries[i].value == m_StreamMenuSelectedValue) {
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
        m_StreamMenuSelectedValue = entries[selected].value;
        m_StreamMenuSelectionTouched = true;
        renderStreamMenu();
        break;

    case SDL_CONTROLLER_BUTTON_A:
        activateStreamMenuEntry(entries[selected]);
        break;

    case SDL_CONTROLLER_BUTTON_B:
        if (m_StreamMenuPage != StreamMenuPage::Main) {
            // Back to the item that opened the page
            m_StreamMenuSelectedItem = m_StreamMenuPage == StreamMenuPage::Resolutions ? StreamMenuItem::Resolution :
                                       m_StreamMenuPage == StreamMenuPage::FrameRates ? StreamMenuItem::FrameRate :
                                                                                        StreamMenuItem::SetBitrate;
            m_StreamMenuSelectedValue = 0;
            m_StreamMenuPage = StreamMenuPage::Main;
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
