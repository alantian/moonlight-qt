#pragma once

#include "nvcomputer.h"

#include <QObject>
#include <QVector>

class ComputerManager;
class QTimer;

class ComputerSeeker : public QObject
{
    Q_OBJECT
public:
    explicit ComputerSeeker(ComputerManager *manager, QString computerName, QObject *parent = nullptr);

    void start(int timeout);

    // Returns the known (persisted) computer matching the given name, UUID or
    // address without any network activity, or nullptr.
    static QSharedPointer<NvComputer> findKnownComputer(ComputerManager *manager, const QString& computerName);

    // For moonlight:// links: the known computers that are paired (server
    // certificate pinned during pairing) and match the given value, without
    // any network activity. A UUID match wins over a name match, which wins
    // over an address match (case-insensitive). More than one result (distinct
    // UUIDs) means the value is ambiguous; unpaired computers never match.
    static QVector<QSharedPointer<NvComputer>> findPairedComputers(ComputerManager *manager, const QString& value);

signals:
    void computerFound(QSharedPointer<NvComputer> computer);
    void errorTimeout();

private slots:
    void onComputerUpdated(QSharedPointer<NvComputer> computer);
    void onTimeout();

private:
    static bool matchComputer(QSharedPointer<NvComputer> computer, const QString& computerName);
    bool matchComputer(QSharedPointer<NvComputer> computer) const;
    QSharedPointer<NvComputer> findMatchingComputer() const;
    bool isOnline(QSharedPointer<NvComputer> computer) const;

private:
    ComputerManager *m_ComputerManager;
    QString m_ComputerName;
    NvAddress m_SearchAddress;
    QTimer *m_TimeoutTimer;
};
