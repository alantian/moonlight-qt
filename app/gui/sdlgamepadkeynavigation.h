#pragma once

#include <QTimer>
#include <QEvent>
#include <QHash>
#include <QPair>
#include <QSet>

#include "SDL_compat.h"

#include "settings/streamingpreferences.h"

class SdlGamepadKeyNavigation : public QObject
{
    Q_OBJECT

public:
    SdlGamepadKeyNavigation(StreamingPreferences* prefs);

    ~SdlGamepadKeyNavigation();

    Q_INVOKABLE void enable();

    Q_INVOKABLE void disable();

    Q_INVOKABLE void notifyWindowFocus(bool hasFocus);

    Q_INVOKABLE void setUiNavMode(bool settingsMode);

    Q_INVOKABLE int getConnectedGamepads();

signals:
    void triggerPressed(int direction);
    // LB/RB are not mapped to keys; QML editors may use them for coarse steps.
    void shoulderPressed(int direction);

private:
    void sendKey(QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    void suppressHeldTriggers();

    void updateTimerState();

    void pumpGamepadEvents();

private slots:
    void onPollingTimerFired();

private:
    StreamingPreferences* m_Prefs;
    QTimer* m_PollingTimer;
    QList<SDL_GameController*> m_Gamepads;
    QHash<QPair<SDL_JoystickID, Uint8>, QPair<Qt::Key, Qt::KeyboardModifiers>> m_ActiveButtonKeys;
    bool m_Enabled;
    bool m_UiNavMode;
    bool m_FirstPoll;
    bool m_HasFocus;
    Uint32 m_LastAxisNavigationEventTime;
    // Popups can change navigation mode during a button press. Its release
    // must still match the key and modifiers sent for that same press.
    QSet<QPair<SDL_JoystickID, int>> m_HeldTriggers;
};
