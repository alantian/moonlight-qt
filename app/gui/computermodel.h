#pragma once

#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QAbstractListModel>
#include <QVector>

class ComputerModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QVariantList calibrationHosts READ calibrationHosts NOTIFY calibrationHostsChanged)

    Q_PROPERTY(QStringList hostsMissingCalibrationProtocol READ hostsMissingCalibrationProtocol NOTIFY calibrationHostsChanged)

    enum Roles
    {
        NameRole = Qt::UserRole,
        OnlineRole,
        PairedRole,
        BusyRole,
        WakeableRole,
        StatusUnknownRole,
        ServerSupportedRole,
        DetailsRole,
        SleepSupportedRole,
        UuidRole
    };

public:
    explicit ComputerModel(QObject* object = nullptr);

    // Must be called before any QAbstractListModel functions
    Q_INVOKABLE void initialize(ComputerManager* computerManager);

    QVariant data(const QModelIndex &index, int role) const override;

    int rowCount(const QModelIndex &parent) const override;

    virtual QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void deleteComputer(QString uuid);

    Q_INVOKABLE void beginStartupSelection();
    Q_INVOKABLE void cancelStartupSelection();
    static void setLastComputerUuid(const QString& uuid);

    Q_INVOKABLE QString generatePinString();

    Q_INVOKABLE void pairComputer(int computerIndex, QString pin);

    Q_INVOKABLE void testConnectionForComputer(int computerIndex);

    Q_INVOKABLE void wakeComputer(int computerIndex);

    // Vibeshine power action v1 (only offered when serverinfo advertises it)
    Q_INVOKABLE bool requestHostSleep(int computerIndex, bool quitFirst = false);

    Q_INVOKABLE void renameComputer(QString uuid, QString name);

    // "Other wake addresses": the user's extra MACs for the PC (by UUID), one per line
    Q_INVOKABLE QString extraWakeAddresses(QString uuid) const;

    // Parses and stores the typed MACs; false (nothing stored) if the text is not valid
    Q_INVOKABLE bool setExtraWakeAddresses(QString uuid, QString text);

    Q_INVOKABLE QString uuidAt(int computerIndex) const;

    QVariantList calibrationHosts() const;
    QStringList hostsMissingCalibrationProtocol() const;

    Q_INVOKABLE Session* createSessionForCurrentGame(int computerIndex);

signals:
    void startupLibraryReady(QString uuid, QString name);
    void calibrationHostsChanged();
    void pairingCompleted(QVariant error);
    void connectionTestCompleted(int result, QString blockedPorts);
    void hostSleepCompleted(QString computerName, QString error);

private slots:
    void handleComputerStateChanged(QSharedPointer<NvComputer> computer);

    void handlePairingCompleted(QSharedPointer<NvComputer> computer, QString error);

private:
    QSharedPointer<NvComputer> computerWithUuid(const QString& uuid) const;

    QVector<QSharedPointer<NvComputer>> m_Computers;
    ComputerManager* m_ComputerManager;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void checkStartupSelection();
    bool m_StartupChecked = false;
    QString m_StartupUuid;
    QString m_PairingComputerUuid;
};
