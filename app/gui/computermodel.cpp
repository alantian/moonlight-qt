#include "computermodel.h"
#include "onlinecomputerentries.h"
#include "backend/wakeaddresses.h"

#include <QCoreApplication>
#include <QEvent>
#include <QTimer>
#include <QSettings>
#include <QRunnable>

#define SER_LASTPCUUID "lastpcuuid"
#include <QThreadPool>

ComputerModel::ComputerModel(QObject* object)
    : QAbstractListModel(object) {}

void ComputerModel::initialize(ComputerManager* computerManager)
{
    m_ComputerManager = computerManager;
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerModel::handleComputerStateChanged);
    connect(m_ComputerManager, &ComputerManager::pairingCompleted,
            this, &ComputerModel::handlePairingCompleted);
    connect(m_ComputerManager, &ComputerManager::hostSleepCompleted,
            this, [this](const QString& uuid, const QString& error) {
        QString name = uuid;
        for (QSharedPointer<NvComputer> computer : m_Computers) {
            QReadLocker lock(&computer->lock);
            if (computer->uuid == uuid) {
                name = computer->name;
                break;
            }
        }
        emit hostSleepCompleted(name, error);
    });

    beginResetModel();
    m_Computers = m_ComputerManager->getComputers();
    endResetModel();
    emit calibrationHostsChanged();
}

QVariantList ComputerModel::calibrationHosts() const
{
    return calibrationHostEntries(m_Computers);
}

QStringList ComputerModel::hostsMissingCalibrationProtocol() const
{
    QStringList names;
    for (const auto& computer : m_Computers) {
        QReadLocker lock(&computer->lock);
        if (computer->state == NvComputer::CS_ONLINE && computer->pairState == NvComputer::PS_PAIRED &&
            computer->isPyroWaveAdvertised() && !computer->pyrowaveCalibrationSupported) {
            names.append(computer->name);
        }
    }
    return names;
}

QVariant ComputerModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid()) {
        return QVariant();
    }

    Q_ASSERT(index.row() >= 0 && index.row() < m_Computers.count());

    QSharedPointer<NvComputer> computer = m_Computers[index.row()];
    QReadLocker lock(&computer->lock);

    switch (role) {
    case NameRole:
        return computer->name;
    case OnlineRole:
        return computer->state == NvComputer::CS_ONLINE;
    case PairedRole:
        return computer->pairState == NvComputer::PS_PAIRED;
    case BusyRole:
        return computer->currentGameId != 0;
    case WakeableRole:
        return !WakeAddresses::allMacs(computer->macAddress, computer->extraWakeMacs).isEmpty();
    case StatusUnknownRole:
        return computer->state == NvComputer::CS_UNKNOWN;
    case ServerSupportedRole:
        return computer->isSupportedServerVersion;
    case SleepSupportedRole:
        // Advertised only by Vibeshine to paired clients with sleep permission
        return computer->state == NvComputer::CS_ONLINE &&
               computer->pairState == NvComputer::PS_PAIRED &&
               !computer->serverCert.isNull() && computer->sleepActionSupportedAndAllowed;
    case DetailsRole: {
        QString state, pairState;

        switch (computer->state) {
        case NvComputer::CS_ONLINE:
            state = tr("Online");
            break;
        case NvComputer::CS_OFFLINE:
            state = tr("Offline");
            break;
        default:
            state = tr("Unknown");
            break;
        }

        switch (computer->pairState) {
        case NvComputer::PS_PAIRED:
            pairState = tr("Paired");
            break;
        case NvComputer::PS_NOT_PAIRED:
            pairState = tr("Unpaired");
            break;
        default:
            pairState = tr("Unknown");
            break;
        }

        return tr("Name: %1").arg(computer->name) + '\n' +
               tr("Status: %1").arg(state) + '\n' +
               tr("Active Address: %1").arg(computer->activeAddress.toString()) + '\n' +
               tr("UUID: %1").arg(computer->serverId.isEmpty() ? computer->uuid : computer->serverId) + '\n' +
               tr("Local Address: %1").arg(computer->localAddress.toString()) + '\n' +
               tr("Remote Address: %1").arg(computer->remoteAddress.toString()) + '\n' +
               tr("IPv6 Address: %1").arg(computer->ipv6Address.toString()) + '\n' +
               tr("Manual Address: %1").arg(computer->manualAddress.toString()) + '\n' +
               tr("MAC Address: %1").arg(computer->macAddress.isEmpty() ? tr("Unknown") : QString(computer->macAddress.toHex(':'))) + '\n' +
               (!computer->extraWakeMacs.isEmpty() ?
                    tr("Other Wake Addresses: %1").arg(WakeAddresses::format(computer->extraWakeMacs, QStringLiteral(", "))) + '\n' : QString()) +
               tr("Pair State: %1").arg(pairState) + '\n' +
               tr("Running Game ID: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->currentGameId) : tr("Unknown")) + '\n' +
               tr("HTTPS Port: %1").arg(computer->state == NvComputer::CS_ONLINE ? QString::number(computer->activeHttpsPort) : tr("Unknown")) +
               (computer->frameLimiterSupported ?
                    '\n' + tr("Host Frame Limiter: %1").arg(computer->frameLimiterDescription()) : QString()) +
               (!computer->hostPlatform.isEmpty() ?
                    '\n' + tr("Host OS: %1").arg(computer->hostPlatformDisplayName()) : QString());
    }
    case UuidRole:
        return computer->uuid;
    default:
        return QVariant();
    }
}

int ComputerModel::rowCount(const QModelIndex& parent) const
{
    // We should not return a count for valid index values,
    // only the parent (which will not have a "valid" index).
    if (parent.isValid()) {
        return 0;
    }

    return m_Computers.count();
}

QString ComputerModel::uuidAt(int computerIndex) const
{
    if (computerIndex < 0 || computerIndex >= m_Computers.count()) return {};
    QReadLocker lock(&m_Computers[computerIndex]->lock);
    return m_Computers[computerIndex]->uuid;
}

QHash<int, QByteArray> ComputerModel::roleNames() const
{
    QHash<int, QByteArray> names;

    names[NameRole] = "name";
    names[OnlineRole] = "online";
    names[PairedRole] = "paired";
    names[BusyRole] = "busy";
    names[WakeableRole] = "wakeable";
    names[StatusUnknownRole] = "statusUnknown";
    names[ServerSupportedRole] = "serverSupported";
    names[DetailsRole] = "details";
    names[SleepSupportedRole] = "sleepSupported";
    names[UuidRole] = "uuid";

    return names;
}

Session* ComputerModel::createSessionForCurrentGame(int computerIndex)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    QSharedPointer<NvComputer> computer = m_Computers[computerIndex];

    // We must currently be streaming a game to use this function
    Q_ASSERT(computer->currentGameId != 0);

    for (NvApp& app : computer->appList) {
        if (app.id == computer->currentGameId) {
            return new Session(computer, app);
        }
    }

    // We have a current running app but it's not in our app list
    Q_ASSERT(false);
    return nullptr;
}

void ComputerModel::deleteComputer(QString uuid)
{
    for (int i = 0; i < m_Computers.count(); i++) {
        if (m_Computers[i]->uuid == uuid) {
            beginRemoveRows(QModelIndex(), i, i);

            if (uuid == m_PairingComputerUuid) {
                m_PairingComputerUuid.clear();
            }

            m_ComputerManager->deleteHost(m_Computers[i]);

            // Remove the item from our model
            m_Computers.removeAt(i);

            endRemoveRows();
            emit calibrationHostsChanged();
            break;
        }
    }
}

class DeferredWakeHostTask : public QRunnable
{
public:
    DeferredWakeHostTask(QSharedPointer<NvComputer> computer)
        : m_Computer(computer) {}

    void run()
    {
        m_Computer->wake();
    }

private:
    QSharedPointer<NvComputer> m_Computer;
};

void ComputerModel::wakeComputer(int computerIndex)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    DeferredWakeHostTask* wakeTask = new DeferredWakeHostTask(m_Computers[computerIndex]);
    QThreadPool::globalInstance()->start(wakeTask);
}

bool ComputerModel::requestHostSleep(int computerIndex, bool quitFirst)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    return m_ComputerManager->requestHostSleep(m_Computers[computerIndex], quitFirst);
}

void ComputerModel::renameComputer(QString uuid, QString name)
{
    for (int i = 0; i < m_Computers.count(); i++) {
        if (m_Computers[i]->uuid == uuid) {
            m_ComputerManager->renameHost(m_Computers[i], name);
            break;
        }
    }
}

QSharedPointer<NvComputer> ComputerModel::computerWithUuid(const QString& uuid) const
{
    if (uuid.isEmpty()) return nullptr;
    for (QSharedPointer<NvComputer> computer : m_Computers) {
        QReadLocker lock(&computer->lock);
        if (computer->uuid == uuid) {
            return computer;
        }
    }
    return nullptr;
}

QString ComputerModel::extraWakeAddresses(QString uuid) const
{
    QSharedPointer<NvComputer> computer = computerWithUuid(uuid);
    if (computer == nullptr) return {};
    QReadLocker lock(&computer->lock);
    return WakeAddresses::format(computer->extraWakeMacs, QStringLiteral("\n"));
}

bool ComputerModel::setExtraWakeAddresses(QString uuid, QString text)
{
    QVector<QByteArray> macs;
    if (!WakeAddresses::parse(text, &macs)) {
        return false;
    }

    // By UUID, not by row: the list is sorted by name and can change (a PC found on the
    // network, a host renamed) while the dialog is open
    QSharedPointer<NvComputer> computer = computerWithUuid(uuid);
    if (computer != nullptr) {
        m_ComputerManager->setExtraWakeMacs(computer, macs);
    }
    return true;
}

// Observe the ordinary discovery pass only. User input takes precedence over
// this one startup selection, including actions on the toolbar or a dialog.
void ComputerModel::beginStartupSelection()
{
    if (m_StartupChecked) return;
    m_StartupChecked = true;
    m_StartupUuid = QSettings().value(SER_LASTPCUUID).toString();
    if (m_StartupUuid.isEmpty()) return;

    QCoreApplication::instance()->installEventFilter(this);
    QTimer::singleShot(6000, this, &ComputerModel::cancelStartupSelection);
    QTimer::singleShot(0, this, &ComputerModel::checkStartupSelection);
}

bool ComputerModel::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::TouchBegin:
    case QEvent::KeyPress:
    case QEvent::Wheel:
    case QEvent::FileOpen:
    case QEvent::ApplicationDeactivate:
        cancelStartupSelection();
        break;
    default:
        break;
    }
    return QAbstractListModel::eventFilter(watched, event);
}

void ComputerModel::cancelStartupSelection()
{
    if (m_StartupUuid.isEmpty()) return;
    m_StartupUuid.clear();
    QCoreApplication::instance()->removeEventFilter(this);
}

void ComputerModel::checkStartupSelection()
{
    if (m_StartupUuid.isEmpty()) return;
    const auto computer = computerWithUuid(m_StartupUuid);
    QString name;
    const QString uuid = m_StartupUuid;
    if (computer) {
        QReadLocker lock(&computer->lock);
        if (computer->state == NvComputer::CS_UNKNOWN) return;
        if (canOpenStartupLibrary(*computer)) {
            name = computer->name;
        }
    }
    cancelStartupSelection();
    if (!name.isEmpty()) emit startupLibraryReady(uuid, name);
}

void ComputerModel::setLastComputerUuid(const QString& uuid)
{
    QSettings settings;
    if (settings.value(SER_LASTPCUUID).toString() != uuid) {
        settings.setValue(SER_LASTPCUUID, uuid);
    }
}

QString ComputerModel::generatePinString()
{
    return m_ComputerManager->generatePinString();
}

class DeferredTestConnectionTask : public QObject, public QRunnable
{
    Q_OBJECT
public:
    void run()
    {
        unsigned int portTestResult = LiTestClientConnectivity("qt.conntest.moonlight-stream.org", 443, ML_PORT_FLAG_ALL);
        if (portTestResult == ML_TEST_RESULT_INCONCLUSIVE) {
            emit connectionTestCompleted(-1, QString());
        }
        else {
            char blockedPorts[512];
            LiStringifyPortFlags(portTestResult, "\n", blockedPorts, sizeof(blockedPorts));
            emit connectionTestCompleted(portTestResult, QString(blockedPorts));
        }
    }

signals:
    void connectionTestCompleted(int result, QString blockedPorts);
};

void ComputerModel::testConnectionForComputer(int)
{
    DeferredTestConnectionTask* testConnectionTask = new DeferredTestConnectionTask();
    QObject::connect(testConnectionTask, &DeferredTestConnectionTask::connectionTestCompleted,
                     this, &ComputerModel::connectionTestCompleted);
    QThreadPool::globalInstance()->start(testConnectionTask);
}

void ComputerModel::pairComputer(int computerIndex, QString pin)
{
    Q_ASSERT(computerIndex >= 0 && computerIndex < m_Computers.count());

    m_PairingComputerUuid = m_Computers[computerIndex]->uuid;
    m_ComputerManager->pairHost(m_Computers[computerIndex], pin);
}

void ComputerModel::handlePairingCompleted(QSharedPointer<NvComputer> computer, QString error)
{
    if (computer->uuid != m_PairingComputerUuid) {
        return;
    }

    m_PairingComputerUuid.clear();
    emit pairingCompleted(error.isEmpty() ? QVariant() : error);
}

void ComputerModel::handleComputerStateChanged(QSharedPointer<NvComputer> computer)
{
    QVector<QSharedPointer<NvComputer>> newComputerList = m_ComputerManager->getComputers();

    // Reset the model if the structural layout of the list has changed
    if (m_Computers != newComputerList) {
        beginResetModel();
        m_Computers = newComputerList;
        endResetModel();
    }
    else {
        // Let the view know that this specific computer changed
        int index = m_Computers.indexOf(computer);
        if (index >= 0) {
            emit dataChanged(createIndex(index, 0), createIndex(index, 0));
        }
    }
    emit calibrationHostsChanged();
    checkStartupSelection();
}

#include "computermodel.moc"
