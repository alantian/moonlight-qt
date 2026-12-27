#include "appmodel.h"
#include "computermodel.h"
#include "onlinecomputerentries.h"

#include <utility>

AppModel::AppModel(QObject *parent)
    : QAbstractListModel(parent)
{
    connect(&m_BoxArtManager, &BoxArtManager::boxArtLoadComplete,
            this, &AppModel::handleBoxArtLoaded);
}

void AppModel::initialize(ComputerManager* computerManager, QString computerUuid, bool showHiddenGames)
{
    m_ComputerManager = computerManager;
    m_Computer.clear();
    m_CurrentGameId = 0;
    m_ShowHiddenGames = showHiddenGames;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &AppModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::hostActionCompleted,
            this, &AppModel::handleHostActionCompleted);

    const QVector<QSharedPointer<NvComputer>> computers = m_ComputerManager->getComputers();
    for (const QSharedPointer<NvComputer>& computer : computers) {
        if (computer->uuid == computerUuid) {
            m_Computer = computer;
            break;
        }
    }

    Q_ASSERT(!m_Computer.isNull());
    if (m_Computer.isNull()) {
        return;
    }

    QVector<NvApp> appList;
    {
        QReadLocker lock(&m_Computer->lock);
        if (canOpenStartupLibrary(*m_Computer)) {
            ComputerModel::setLastComputerUuid(m_Computer->uuid);
        }
        m_CurrentGameId = m_Computer->currentGameId;
        appList = m_Computer->appList;
    }

    updateAppList(appList);
}

int AppModel::getRunningAppId()
{
    return m_CurrentGameId;
}

QString AppModel::getRunningAppName()
{
    if (m_CurrentGameId != 0) {
        for (int i = 0; i < m_AllApps.count(); i++) {
            if (m_AllApps[i].id == m_CurrentGameId) {
                return displayName(m_AllApps[i]);
            }
        }
    }

    return nullptr;
}

Session* AppModel::createSessionForApp(int appId)
{
    for (const NvApp& candidate : std::as_const(m_AllApps)) {
        if (candidate.id == appId) {
            NvApp app = candidate;
            return new Session(m_Computer, app);
        }
    }

    return nullptr;
}

int AppModel::getDirectLaunchAppIndex()
{
    for (int i = 0; i < m_VisibleApps.count(); i++) {
        if (m_VisibleApps[i].directLaunch) {
            return i;
        }
    }

    return -1;
}

int AppModel::rowCount(const QModelIndex &parent) const
{
    // For list models only the root node (an invalid parent) should return the list's size. For all
    // other (valid) parents, rowCount() should return 0 so that it does not become a tree model.
    if (parent.isValid())
        return 0;

    return m_VisibleApps.count();
}

QVariant AppModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return QVariant();

    Q_ASSERT(index.row() >= 0 && index.row() < m_VisibleApps.count());
    NvApp app = m_VisibleApps.at(index.row());

    switch (role)
    {
    case NameRole:
        if (isExtraMonitorScreenTile(app)) {
            return tr("Add another monitor screen");
        }
        return displayName(app);
    case RunningRole:
        return m_CurrentGameId == app.id;
    case BoxArtRole:
        // FIXME: const-correctness
        return const_cast<BoxArtManager&>(m_BoxArtManager).loadBoxArt(m_Computer, app);
    case HiddenRole:
        return app.hidden;
    case AppIdRole:
        return app.id;
    case DirectLaunchRole:
        return app.directLaunch;
    case AppCollectorGameRole:
        return app.isAppCollectorGame;
    case HostControlRole:
        switch (app.hostControl()) {
        case NvApp::HostControl::None:              return QString();
        case NvApp::HostControl::Resume:            return QStringLiteral("resume");
        case NvApp::HostControl::DisconnectMonitor: return QStringLiteral("disconnectMonitor");
        case NvApp::HostControl::DisconnectInput:   return QStringLiteral("disconnectInput");
        case NvApp::HostControl::Terminate:         return QStringLiteral("terminate");
        case NvApp::HostControl::RemoteMonitor:
            return isExtraMonitorScreenTile(app) ? QStringLiteral("addMonitorScreen") :
                                                   QStringLiteral("remoteMonitor");
        case NvApp::HostControl::RemoteInput:       return QStringLiteral("remoteInput");
        case NvApp::HostControl::RunningGame:       return QStringLiteral("runningGame");
        }
        return QString();
    case HostActionRole:
        return app.isHostAction();
    case AppUuidRole:
        return app.uuid;
    default:
        return QVariant();
    }
}

QHash<int, QByteArray> AppModel::roleNames() const
{
    QHash<int, QByteArray> names;

    names[NameRole] = "name";
    names[RunningRole] = "running";
    names[BoxArtRole] = "boxart";
    names[HiddenRole] = "hidden";
    names[AppIdRole] = "appid";
    names[DirectLaunchRole] = "directLaunch";
    names[AppCollectorGameRole] = "appCollectorGame";
    names[HostControlRole] = "hostControl";
    names[HostActionRole] = "hostAction";
    names[AppUuidRole] = "appUuid";

    return names;
}

void AppModel::quitRunningApp()
{
    m_ComputerManager->quitRunningApp(m_Computer);
}

QString AppModel::displayName(const NvApp& app)
{
    switch (app.hostControl()) {
    case NvApp::HostControl::None:
        return app.name;
    case NvApp::HostControl::RunningGame:
        // Resume-only copy of the game another client started
        return tr("Join %1").arg(app.name.trimmed());
    case NvApp::HostControl::Resume:
        return tr("Resume session");
    case NvApp::HostControl::RemoteMonitor:
        return tr("Join as extra monitor");
    case NvApp::HostControl::RemoteInput:
        return tr("Join as input only");
    case NvApp::HostControl::DisconnectMonitor:
        return tr("Disconnect monitor");
    case NvApp::HostControl::DisconnectInput:
        return tr("Disconnect input");
    case NvApp::HostControl::Terminate:
        return tr("Terminate stream");
    }
    return app.name;
}

void AppModel::performHostAction(int appId, QString appUuid, bool autoConfirm)
{
    // Look the tile up again: the list may have been refreshed (and rows
    // shifted) while a confirmation dialog was open. Never send a stale
    // index's app, which could launch a regular game.
    for (const NvApp& app : std::as_const(m_VisibleApps)) {
        if (app.id == appId && app.uuid == appUuid && app.isHostAction()) {
            m_ComputerManager->performHostAction(m_Computer, app, autoConfirm);
            return;
        }
    }

    emit hostActionCompleted(tr("This action is no longer offered by the host."), false);
}

void AppModel::handleHostActionCompleted(QString uuid, QString message, bool success)
{
    if (uuid != m_Computer->uuid) {
        return;
    }

    emit hostActionCompleted(message, success);
}

bool AppModel::isAppCurrentlyVisible(const NvApp& app)
{
    for (const NvApp& visibleApp : std::as_const(m_VisibleApps)) {
        if (app.id == visibleApp.id) {
            return true;
        }
    }

    return false;
}

QVector<NvApp> AppModel::getVisibleApps(const QVector<NvApp>& appList)
{
    QVector<NvApp> visibleApps;

    for (const NvApp& app : appList) {
        // Don't immediately hide games that were previously visible. This
        // allows users to easily uncheck the "Hide App" checkbox if they
        // check it by mistake.
        if (m_ShowHiddenGames || !app.hidden || isAppCurrentlyVisible(app)) {
            visibleApps.append(app);
        }
    }

    return visibleApps;
}

bool AppModel::isMonitorOwnerList(const QVector<NvApp>& appList)
{
    // Vibeshine shows a Remote Monitor owner only Resume + Disconnect Monitor
    // (master), and since canary 51d06a012 also the Remote Monitor tile, which
    // then adds another screen for the same pairing. Master never lists both.
    bool disconnectMonitor = false, remoteMonitor = false;
    for (const NvApp& app : appList) {
        switch (app.hostControl()) {
        case NvApp::HostControl::DisconnectMonitor:
            disconnectMonitor = true;
            break;
        case NvApp::HostControl::RemoteMonitor:
            remoteMonitor = true;
            break;
        default:
            break;
        }
    }
    return disconnectMonitor && remoteMonitor;
}

bool AppModel::isExtraMonitorScreenTile(const NvApp& app) const
{
    return m_MonitorOwner && app.hostControl() == NvApp::HostControl::RemoteMonitor;
}

void AppModel::updateAppList(QVector<NvApp> newList)
{
    m_AllApps = newList;

    bool monitorOwner = isMonitorOwnerList(newList);
    bool monitorOwnerChanged = monitorOwner != m_MonitorOwner;
    m_MonitorOwner = monitorOwner;

    QVector<NvApp> newVisibleList = getVisibleApps(newList);

    // Process removals and updates first, keeping remaining entries in the
    // relative order of newVisibleList so the insertion pass reproduces its
    // exact ordering (including name ties).
    int lastNewIndex = -1;
    for (int i = 0; i < m_VisibleApps.count(); i++) {
        const NvApp& existingApp = m_VisibleApps.at(i);

        bool found = false;
        for (int j = lastNewIndex + 1; j < newVisibleList.count(); j++) {
            const NvApp& newApp = newVisibleList.at(j);
            if (existingApp.id == newApp.id) {
                // If the sort key changed, remove it here and let the insertion
                // pass re-insert it at its new sorted position.
                if (existingApp.name.toLower() != newApp.name.toLower()) {
                    break;
                }

                // If the data changed, update it in our list
                if (existingApp != newApp) {
                    m_VisibleApps.replace(i, newApp);
                    emit dataChanged(createIndex(i, 0), createIndex(i, 0));
                }

                lastNewIndex = j;
                found = true;
                break;
            }
        }

        if (!found) {
            beginRemoveRows(QModelIndex(), i, i);
            m_VisibleApps.removeAt(i);
            endRemoveRows();
            i--;
        }
    }

    // Process additions now
    for (const NvApp& newApp : std::as_const(newVisibleList)) {
        int insertionIndex = m_VisibleApps.size();
        bool found = false;

        for (int i = 0; i < m_VisibleApps.count(); i++) {
            const NvApp& existingApp = m_VisibleApps.at(i);

            if (existingApp.id == newApp.id) {
                found = true;
                break;
            }
            else if (NvApp::lessThan(newApp, existingApp)) {
                insertionIndex = i;
                break;
            }
        }

        if (!found) {
            beginInsertRows(QModelIndex(), insertionIndex, insertionIndex);
            m_VisibleApps.insert(insertionIndex, newApp);
            endInsertRows();
        }
    }

    Q_ASSERT(newVisibleList == m_VisibleApps);

    // The Remote Monitor tile's label/action depends on the whole list
    if (monitorOwnerChanged && !m_VisibleApps.isEmpty()) {
        emit dataChanged(createIndex(0, 0), createIndex(m_VisibleApps.count() - 1, 0));
    }
}

void AppModel::setAppHidden(int appIndex, bool hidden)
{
    Q_ASSERT(appIndex >= 0 && appIndex < m_VisibleApps.count());
    int appId = m_VisibleApps.at(appIndex).id;

    {
        QWriteLocker lock(&m_Computer->lock);

        for (NvApp& app : m_Computer->appList) {
            if (app.id == appId) {
                app.hidden = hidden;
                break;
            }
        }
    }

    m_ComputerManager->clientSideAttributeUpdated(m_Computer);
}

void AppModel::setAppDirectLaunch(int appIndex, bool directLaunch)
{
    Q_ASSERT(appIndex >= 0 && appIndex < m_VisibleApps.count());
    int appId = m_VisibleApps.at(appIndex).id;

    {
        QWriteLocker lock(&m_Computer->lock);

        for (NvApp& app : m_Computer->appList) {
            if (directLaunch) {
                // We must clear direct launch from all other apps
                // to set it on the new app.
                app.directLaunch = app.id == appId;
            }
            else if (app.id == appId) {
                // If we're clearing direct launch, we're done once we
                // find our matching app ID.
                app.directLaunch = false;
                break;
            }
        }
    }

    m_ComputerManager->clientSideAttributeUpdated(m_Computer);
}

void AppModel::handleComputerStateChanged(QSharedPointer<NvComputer> computer)
{
    // Ignore updates for computers that aren't ours
    if (computer != m_Computer) {
        return;
    }

    NvComputer::ComputerState state;
    NvComputer::PairState pairState;
    QVector<NvApp> appList;
    int currentGameId;
    {
        QReadLocker lock(&m_Computer->lock);
        state = m_Computer->state;
        pairState = m_Computer->pairState;
        appList = m_Computer->appList;
        currentGameId = m_Computer->currentGameId;
    }

    // If the computer has gone offline or we've been unpaired,
    // signal the UI so we can go back to the PC view.
    if (state == NvComputer::CS_OFFLINE ||
            pairState == NvComputer::PS_NOT_PAIRED) {
        emit computerLost();
        return;
    }

    // First, process additions/removals from the app list. This
    // is required because the new game may now be running, so
    // we can't check that first.
    if (appList != m_AllApps) {
        updateAppList(appList);
    }

    // Finally, process changes to the active app
    if (currentGameId != m_CurrentGameId) {
        int oldGameId = m_CurrentGameId;
        m_CurrentGameId = currentGameId;

        // First, invalidate the running state of newly running game
        for (int i = 0; i < m_VisibleApps.count(); i++) {
            if (m_VisibleApps[i].id == m_CurrentGameId) {
                emit dataChanged(createIndex(i, 0),
                                 createIndex(i, 0),
                                 QVector<int>() << RunningRole);
                break;
            }
        }

        // Next, invalidate the running state of the old game (if it exists)
        if (oldGameId != 0) {
            for (int i = 0; i < m_VisibleApps.count(); i++) {
                if (m_VisibleApps[i].id == oldGameId) {
                    emit dataChanged(createIndex(i, 0),
                                     createIndex(i, 0),
                                     QVector<int>() << RunningRole);
                    break;
                }
            }
        }
    }
}

void AppModel::handleBoxArtLoaded(QSharedPointer<NvComputer> computer, NvApp app, QUrl /* image */)
{
    Q_ASSERT(computer == m_Computer);

    int index = -1;
    for (int i = 0; i < m_VisibleApps.count(); i++) {
        if (m_VisibleApps.at(i).id == app.id) {
            index = i;
            break;
        }
    }

    // Make sure we're not delivering a callback to an app that's already been removed
    if (index >= 0) {
        // Let our view know the box art data has changed for this app
        emit dataChanged(createIndex(index, 0),
                         createIndex(index, 0),
                         QVector<int>() << BoxArtRole);
    }
    else {
        qWarning() << "App not found for box art callback:" << app.name;
    }
}
