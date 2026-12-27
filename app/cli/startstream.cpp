#include "startstream.h"
#include "backend/computermanager.h"
#include "backend/computerseeker.h"
#include "streaming/session.h"
#include "backend/nvcomputer.h"

#include <QPointer>
#include <QTimer>
#include <QReadLocker>

#include <utility>

#define COMPUTER_SEEK_TIMEOUT 30000
#define APP_SEEK_TIMEOUT 10000

namespace CliStartStream
{

enum State {
    StateInit,
    StateSeekComputer,
    StateSeekApp,
    StateWaitQuitConfirm,
    StateQuittingApp,
    StateStartSession,
    StateFailure,
};

class Event
{
public:
    enum Type {
        AppQuitCompleted,
        AppQuitRequested,
        ComputerFound,
        ComputerUpdated,
        Executed,
        Timedout,
    };

    Event(Type type)
        : type(type), computerManager(nullptr) {}

    Type type;
    ComputerManager *computerManager;
    QSharedPointer<NvComputer> computer;
    QString errorMessage;
};

class LauncherPrivate
{
    Q_DECLARE_PUBLIC(Launcher)

public:
    LauncherPrivate(Launcher *q) : q_ptr(q) {}

    void stopAppPolling()
    {
        if (m_PollingStarted) {
            m_PollingStarted = false;
            if (m_ComputerManager) {
                m_ComputerManager->stopPollingAsync();
            }
        }
    }

    bool tryLaunchOrPrompt()
    {
        Q_Q(Launcher);
        NvApp app;
        int currentGameId = 0;
        QString runningAppName;

        {
            QReadLocker lock(&m_Computer->lock);
            int index = getAppIndex();
            if (index == -1) {
                return false;
            }

            app = m_Computer->appList[index];
            currentGameId = m_Computer->currentGameId;
            if (currentGameId != 0 && currentGameId != app.id) {
                runningAppName = getCurrentAppName();
            }
        }

        m_TimeoutTimer->stop();
        stopAppPolling();

        if (currentGameId == 0 || currentGameId == app.id) {
            m_State = StateStartSession;
            Session* session = new Session(m_Computer, app, m_Preferences);
            emit q->sessionCreated(app.name, session);
        } else {
            m_State = StateWaitQuitConfirm;
            m_App = app;
            emit q->appQuitRequired(runningAppName);
        }

        return true;
    }

    void handleEvent(Event event)
    {
        Q_Q(Launcher);

        switch (event.type) {
        // Occurs when CliStartStreamSegue becomes visible and the UI calls launcher's execute()
        case Event::Executed:
            if (m_State == StateInit) {
                m_ComputerManager = event.computerManager;

                if (m_IsDeepLink) {
                    // A stream may have started while the confirmation was open
                    if (Session::isStreamActiveInAnyInstance()) {
                        m_State = StateFailure;
                        emit q->failed(streamActiveMessage());
                        break;
                    }

                    // Only reachable after prepareDeepLink() resolved a paired host.
                    // Seek it by UUID so ComputerSeeker never adds (and contacts) an
                    // arbitrary host from the link.
                    if (m_DeepLinkUuid.isEmpty()) {
                        m_State = StateFailure;
                        emit q->failed(invalidLinkMessage());
                        break;
                    }
                    m_ComputerName = m_DeepLinkUuid;
                }

                m_State = StateSeekComputer;

                m_ComputerSeeker = new ComputerSeeker(m_ComputerManager, m_ComputerName, q);
                q->connect(m_ComputerSeeker, &ComputerSeeker::computerFound,
                           q, &Launcher::onComputerFound);
                q->connect(m_ComputerSeeker, &ComputerSeeker::errorTimeout,
                           q, &Launcher::onTimeout);
                m_ComputerSeeker->start(COMPUTER_SEEK_TIMEOUT);

                q->connect(m_ComputerManager, &ComputerManager::computerStateChanged,
                           q, &Launcher::onComputerUpdated);
                q->connect(m_ComputerManager, &ComputerManager::quitAppCompleted,
                           q, &Launcher::onQuitAppCompleted);

                emit q->searchingComputer();
            }
            break;
        // Occurs when searched computer is found
        case Event::ComputerFound:
            if (m_State == StateSeekComputer) {
                if (event.computer->pairState == NvComputer::PS_PAIRED) {
                    m_State = StateSeekApp;
                    m_Computer = event.computer;
                    emit q->searchingApp();
                    if (!tryLaunchOrPrompt()) {
                        m_ComputerManager->startPolling();
                        m_PollingStarted = true;
                        m_TimeoutTimer->start(APP_SEEK_TIMEOUT);
                    }
                } else {
                    m_State = StateFailure;
                    QString msg = QObject::tr("Computer %1 has not been paired. "
                                              "Please open Moonlight to pair before streaming.")
                            .arg(event.computer->name);
                    emit q->failed(msg);
                }
            }
            break;
        // Occurs when a computer is updated
        case Event::ComputerUpdated:
            if (m_State == StateSeekApp && event.computer == m_Computer) {
                tryLaunchOrPrompt();
            }
            break;
        // Occurs when there was another app running on computer and user accepted quit
        // confirmation dialog
        case Event::AppQuitRequested:
            if (m_State == StateWaitQuitConfirm) {
                m_State = StateQuittingApp;
                m_ComputerManager->quitRunningApp(m_Computer);
            }
            break;
        // Occurs when the previous app quit has been completed
        case Event::AppQuitCompleted:
            if (m_State == StateQuittingApp) {
                if (event.errorMessage.isEmpty()) {
                    m_State = StateStartSession;
                    Session* session = new Session(m_Computer, m_App, m_Preferences);
                    emit q->sessionCreated(m_App.name, session);
                } else {
                    m_State = StateFailure;
                    emit q->failed(QObject::tr("Quitting app failed, reason: %1").arg(event.errorMessage));
                }
            }
            break;
        // Occurs when computer or app search timed out
        case Event::Timedout:
            if (m_State == StateSeekComputer) {
                m_State = StateFailure;
                emit q->failed(QObject::tr("Failed to connect to %1").arg(
                                   m_IsDeepLink ? m_DeepLinkHostName : m_ComputerName));
            }
            if (m_State == StateSeekApp) {
                stopAppPolling();
                m_State = StateFailure;
                emit q->failed(QObject::tr("Failed to find application %1").arg(m_AppName));
            }
            break;
        }
    }

    int getAppIndex() const
    {
        return findApp(m_Computer->appList, m_AppName, m_IsDeepLink);
    }

    // Case-insensitive name match. Vibeshine host controls (Terminate,
    // Disconnect, Remote Input, ...) are never targets of a link.
    static int findApp(const QVector<NvApp>& appList, const QString& name, bool skipHostControls)
    {
        const QString value = name.toLower();
        for (int i = 0; i < appList.length(); i++) {
            if (skipHostControls && appList[i].isHostControl()) {
                continue;
            }
            if (appList[i].name.toLower() == value) {
                return i;
            }
        }
        return -1;
    }

    static QString invalidLinkMessage()
    {
        return QObject::tr("Invalid moonlight:// link. Only moonlight://stream?host=…&app=… links are supported.") + "\n\n" +
               QObject::tr("The host must be the name, UUID or address of a paired PC. A name may be up to 64 characters long and may contain spaces and non-English letters, but no control or formatting characters and none of / \\ ? # @. Percent-encode it in the link, e.g. host=Gaming%20PC.");
    }

    static QString streamActiveMessage()
    {
        return QObject::tr("A stream is already running. End it before opening a moonlight:// link.");
    }

    QString prepareDeepLink(ComputerManager *manager)
    {
        Q_Q(Launcher);

        if (m_State != StateInit) {
            return QString();
        }

        if (!m_DeepLinkValid) {
            m_State = StateFailure;
            emit q->failed(invalidLinkMessage());
            return QString();
        }

        if (Session::isStreamActiveInAnyInstance()) {
            m_State = StateFailure;
            emit q->failed(streamActiveMessage());
            return QString();
        }

        // Resolve the host locally, without any network activity. Deeplink
        // dialogs show plain text, so names from the link or host can't inject markup.
        const QVector<QSharedPointer<NvComputer>> candidates = ComputerSeeker::findPairedComputers(manager, m_ComputerName);
        if (candidates.isEmpty()) {
            m_State = StateFailure;
            emit q->failed(QObject::tr("Computer \"%1\" has not been paired. "
                                       "Please open Moonlight to pair before streaming.")
                           .arg(m_ComputerName));
            return QString();
        }
        if (candidates.size() > 1) {
            m_State = StateFailure;
            emit q->failed(QObject::tr("More than one paired computer matches \"%1\". "
                                       "Use the computer's UUID in the link instead.")
                           .arg(m_ComputerName));
            return QString();
        }

        QSharedPointer<NvComputer> computer = candidates.first();
        QString appName;
        {
            QReadLocker lock(&computer->lock);
            m_DeepLinkUuid = computer->uuid;
            m_DeepLinkHostName = computer->name;
            // A real app from the host's saved app list
            int index = findApp(computer->appList, m_AppName, true);
            if (index >= 0) {
                appName = computer->appList[index].name;
            }
        }
        if (appName.isEmpty()) {
            m_DeepLinkUuid.clear();
            m_State = StateFailure;
            emit q->failed(QObject::tr("Failed to find application %1").arg(m_AppName));
            return QString();
        }
        m_AppName = appName;

        return QObject::tr("A link wants to start streaming \"%1\" from host \"%2\". Start streaming?")
                .arg(appName, m_DeepLinkHostName);
    }

    bool isNotStreaming() const
    {
        return m_Computer->currentGameId == 0;
    }

    bool isStreamingApp(NvApp app) const
    {
        return m_Computer->currentGameId == app.id;
    }

    QString getCurrentAppName() const
    {
        for (const NvApp& app : std::as_const(m_Computer->appList)) {
            if (m_Computer->currentGameId == app.id) {
                return app.name;
            }
        }
        return "<UNKNOWN>";
    }

    Launcher *q_ptr;
    QString m_ComputerName;
    QString m_AppName;
    StreamingPreferences *m_Preferences;
    QPointer<ComputerManager> m_ComputerManager;
    ComputerSeeker *m_ComputerSeeker;
    QSharedPointer<NvComputer> m_Computer;
    NvApp m_App;
    State m_State;
    QTimer *m_TimeoutTimer;
    bool m_IsDeepLink = false;
    bool m_DeepLinkValid = false;
    QString m_DeepLinkUuid;
    QString m_DeepLinkHostName;
    bool m_PollingStarted = false;
};

Launcher::Launcher(QString computer, QString app,
                   StreamingPreferences* preferences, QObject *parent)
    : QObject(parent),
      m_DPtr(new LauncherPrivate(this))
{
    Q_D(Launcher);
    d->m_ComputerName = computer;
    d->m_AppName = app;
    d->m_Preferences = preferences;
    d->m_State = StateInit;
    d->m_TimeoutTimer = new QTimer(this);
    d->m_TimeoutTimer->setSingleShot(true);
    connect(d->m_TimeoutTimer, &QTimer::timeout,
            this, &Launcher::onTimeout);
}

Launcher::~Launcher()
{
    Q_D(Launcher);
    d->stopAppPolling();
}

void Launcher::execute(ComputerManager *manager)
{
    Q_D(Launcher);
    Event event(Event::Executed);
    event.computerManager = manager;
    d->handleEvent(event);
}

void Launcher::setDeepLink(bool valid)
{
    Q_D(Launcher);
    d->m_IsDeepLink = true;
    d->m_DeepLinkValid = valid;
}

bool Launcher::isDeepLink() const
{
    Q_D(const Launcher);
    return d->m_IsDeepLink;
}

QString Launcher::prepareDeepLink(ComputerManager *manager)
{
    Q_D(Launcher);
    return d->prepareDeepLink(manager);
}

void Launcher::quitRunningApp()
{
    Q_D(Launcher);
    Event event(Event::AppQuitRequested);
    d->handleEvent(event);
}

bool Launcher::isExecuted() const
{
    Q_D(const Launcher);
    return d->m_State != StateInit;
}

void Launcher::onComputerFound(QSharedPointer<NvComputer> computer)
{
    Q_D(Launcher);
    Event event(Event::ComputerFound);
    event.computer = computer;
    d->handleEvent(event);
}

void Launcher::onComputerUpdated(QSharedPointer<NvComputer> computer)
{
    Q_D(Launcher);
    Event event(Event::ComputerUpdated);
    event.computer = computer;
    d->handleEvent(event);
}

void Launcher::onTimeout()
{
    Q_D(Launcher);
    Event event(Event::Timedout);
    d->handleEvent(event);
}

void Launcher::onQuitAppCompleted(QVariant error)
{
    Q_D(Launcher);
    Event event(Event::AppQuitCompleted);
    event.errorMessage = error.toString();
    d->handleEvent(event);
}

}
