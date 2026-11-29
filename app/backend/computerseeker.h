#pragma once

#include <QObject>
#include <QVector>

class ComputerManager;
class NvComputer;
class QTimer;

class ComputerSeeker : public QObject
{
    Q_OBJECT
public:
    explicit ComputerSeeker(ComputerManager *manager, QString computerName, QObject *parent = nullptr);

    void start(int timeout);

    // Returns the known (persisted) computer matching the given name, UUID or
    // address without any network activity, or nullptr.
    static NvComputer* findKnownComputer(ComputerManager *manager, const QString& computerName);

    // For moonlight:// links: the known computers that are paired (server
    // certificate pinned during pairing) and match the given value, without
    // any network activity. A UUID match wins over a name match, which wins
    // over an address match (case-insensitive). More than one result (distinct
    // UUIDs) means the value is ambiguous; unpaired computers never match.
    static QVector<NvComputer*> findPairedComputers(ComputerManager *manager, const QString& value);

signals:
    void computerFound(NvComputer *computer);
    void errorTimeout();

private slots:
    void onComputerUpdated(NvComputer *computer);
    void onTimeout();

private:
    static bool matchComputer(NvComputer *computer, const QString& computerName);
    bool matchComputer(NvComputer *computer) const;
    NvComputer* findMatchingComputer() const;
    bool isOnline(NvComputer *computer) const;

private:
    ComputerManager *m_ComputerManager;
    QString m_ComputerName;
    QTimer *m_TimeoutTimer;
};
