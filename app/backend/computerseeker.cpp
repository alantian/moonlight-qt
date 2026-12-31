#include "computerseeker.h"
#include "computermanager.h"
#include <QHostAddress>
#include <QTimer>
#include <QReadLocker>
#include <QSet>
#include <QUrl>

ComputerSeeker::ComputerSeeker(ComputerManager *manager, QString computerName, QObject *parent)
    : QObject(parent), m_ComputerManager(manager), m_ComputerName(computerName),
      m_TimeoutTimer(new QTimer(this))
{
    // If we know this computer, send a WOL packet to wake it up in case it is asleep.
    QSharedPointer<NvComputer> matchingComputer = findMatchingComputer();
    if (matchingComputer) {
        matchingComputer->wake();
    }

    m_TimeoutTimer->setSingleShot(true);
    connect(m_TimeoutTimer, &QTimer::timeout,
            this, &ComputerSeeker::onTimeout);
    connect(m_ComputerManager, &ComputerManager::computerStateChanged,
            this, &ComputerSeeker::onComputerUpdated);
}

void ComputerSeeker::start(int timeout)
{
    m_TimeoutTimer->start(timeout);

    // If we don't know this computer by name, address, or UUID, try adding it
    // manually and see if we can find it by address, hostname, or mDNS.
    //
    // NB: We don't do this unconditionally because it will wipe out the user's
    // manual address if they pass another reachable hostname/address.
    if (!findMatchingComputer()) {
        m_ComputerManager->addNewHostManually(m_ComputerName);
    }

    m_ComputerManager->startPolling();
}

void ComputerSeeker::onComputerUpdated(QSharedPointer<NvComputer> computer)
{
    if (!m_TimeoutTimer->isActive()) {
        return;
    }
    if (matchComputer(computer) && isOnline(computer)) {
        m_ComputerManager->stopPollingAsync();
        m_TimeoutTimer->stop();
        emit computerFound(computer);
    }
}

bool ComputerSeeker::matchComputer(QSharedPointer<NvComputer> computer) const
{
    return matchComputer(computer, m_ComputerName);
}

bool ComputerSeeker::matchComputer(QSharedPointer<NvComputer> computer, const QString& computerName)
{
    QString value = computerName.toLower();

    {
        QReadLocker lock(&computer->lock);
        if (computer->name.toLower() == value ||
            computer->uuid.toLower() == value ||
            (!computer->serverId.isEmpty() && computer->serverId.toLower() == value)) {
            return true;
        }
    }

    NvAddress searchAddress;
    // Handle an unbracketed IPv6 address
    if (QHostAddress(computerName).protocol() == QAbstractSocket::IPv6Protocol) {
        searchAddress = NvAddress(computerName, 0);
    }
    else {
        // Handle a bracketed IPv6 address, hostname, IPv4 address, etc
        QUrl url("moonlight://" + computerName, QUrl::StrictMode);
        if (url.isValid() &&
            !url.host().isEmpty() &&
            url.port(-1) != 0 &&
            url.path().isEmpty() &&
            !url.hasQuery() &&
            !url.hasFragment() &&
            url.userInfo().isEmpty()) {
            searchAddress = NvAddress(url.host(), url.port(0));
        }
    }

    const auto uniqueAddresses = computer->uniqueAddresses();
    for (const NvAddress& addr : uniqueAddresses) {
        if (addr.address().toLower() == value || addr.toString().toLower() == value) {
            return true;
        }

        if (!searchAddress.isNull() &&
            addr.address().compare(searchAddress.address(), Qt::CaseInsensitive) == 0 &&
            (searchAddress.port() == 0 || searchAddress.port() == addr.port())) {
            return true;
        }
    }

    return false;
}

QSharedPointer<NvComputer> ComputerSeeker::findMatchingComputer() const
{
    return findKnownComputer(m_ComputerManager, m_ComputerName);
}

QSharedPointer<NvComputer> ComputerSeeker::findKnownComputer(ComputerManager *manager, const QString& computerName)
{
    const auto computers = manager->getComputers();
    for (QSharedPointer<NvComputer> computer : computers) {
        if (matchComputer(computer, computerName)) {
            return computer;
        }
    }

    return QSharedPointer<NvComputer>();
}

QVector<QSharedPointer<NvComputer>> ComputerSeeker::findPairedComputers(ComputerManager *manager, const QString& value)
{
    const QString needle = value.toLower();
    // Names are compared NFC-normalized ("Büro" with a precomposed or a combining
    // umlaut), like iOS's NSString comparison
    const QString nameNeedle = value.normalized(QString::NormalizationForm_C).toLower();
    const auto computers = manager->getComputers();

    for (int tier = 0; tier < 3; tier++) {
        QVector<QSharedPointer<NvComputer>> matches;
        QSet<QString> seenUuids;

        for (QSharedPointer<NvComputer> computer : computers) {
            QString uuid, name, serverId;
            bool paired;
            {
                QReadLocker lock(&computer->lock);
                paired = !computer->serverCert.isNull() && !computer->uuid.isEmpty();
                uuid = computer->uuid.toLower();
                serverId = computer->serverId.toLower();
                name = computer->name.normalized(QString::NormalizationForm_C).toLower();
            }

            if (!paired) {
                continue;
            }

            bool match = false;
            switch (tier) {
            case 0:
                match = uuid == needle || (!serverId.isEmpty() && serverId == needle);
                break;
            case 1:
                match = name == nameNeedle;
                break;
            default:
                // uniqueAddresses() takes the computer lock itself
                for (const NvAddress& addr : computer->uniqueAddresses()) {
                    if (addr.address().toLower() == needle || addr.toString().toLower() == needle) {
                        match = true;
                        break;
                    }
                }
                break;
            }

            if (match && !seenUuids.contains(uuid)) {
                seenUuids.insert(uuid);
                matches.append(computer);
            }
        }

        if (!matches.isEmpty()) {
            return matches;
        }
    }

    return {};
}

bool ComputerSeeker::isOnline(QSharedPointer<NvComputer> computer) const
{
    QReadLocker lock(&computer->lock);
    return computer->state == NvComputer::CS_ONLINE;
}

void ComputerSeeker::onTimeout()
{
    m_TimeoutTimer->stop();
    m_ComputerManager->stopPollingAsync();
    emit errorTimeout();
}
