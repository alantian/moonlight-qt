#pragma once

#include "backend/boxartmanager.h"
#include "backend/computermanager.h"
#include "streaming/session.h"

#include <QAbstractListModel>

class AppModel : public QAbstractListModel
{
    Q_OBJECT

    enum Roles
    {
        NameRole = Qt::UserRole,
        RunningRole,
        BoxArtRole,
        HiddenRole,
        AppIdRole,
        DirectLaunchRole,
        AppCollectorGameRole,
        HostControlRole,
        HostActionRole,
        AppUuidRole,
    };

public:
    explicit AppModel(QObject *parent = nullptr);

    // Must be called before any QAbstractListModel functions
    Q_INVOKABLE void initialize(ComputerManager* computerManager, int computerIndex, bool showHiddenGames);

    Q_INVOKABLE Session* createSessionForApp(int appIndex);

    Q_INVOKABLE int getDirectLaunchAppIndex();

    Q_INVOKABLE int getRunningAppId();

    Q_INVOKABLE QString getRunningAppName();

    Q_INVOKABLE void quitRunningApp();

    // Vibeshine host action tiles (Disconnect Monitor/Input, Terminate)
    Q_INVOKABLE void performHostAction(int appId, QString appUuid, bool autoConfirm);

    // User-facing label for an app (friendly names for Vibeshine host controls)
    static QString displayName(const NvApp& app);

    // Vibeshine canary: start another Remote Monitor screen in a separate
    // Moonlight process (one stream per process), keeping this window free.
    Q_INVOKABLE bool launchExtraMonitorScreen(int appIndex);

    Q_INVOKABLE void setAppHidden(int appIndex, bool hidden);

    Q_INVOKABLE void setAppDirectLaunch(int appIndex, bool directLaunch);

    QVariant data(const QModelIndex &index, int role) const override;

    int rowCount(const QModelIndex &parent) const override;

    virtual QHash<int, QByteArray> roleNames() const override;

private slots:
    void handleComputerStateChanged(NvComputer* computer);

    void handleBoxArtLoaded(NvComputer* computer, NvApp app, QUrl image);

    void handleHostActionCompleted(QString uuid, QString message, bool success);

signals:
    void computerLost();

    void hostActionCompleted(QString message, bool success);

private:
    void updateAppList(QVector<NvApp> newList);

    QVector<NvApp> getVisibleApps(const QVector<NvApp>& appList);

    bool isAppCurrentlyVisible(const NvApp& app);

    static bool isMonitorOwnerList(const QVector<NvApp>& appList);

    bool isExtraMonitorScreenTile(const NvApp& app) const;

    NvComputer* m_Computer;
    BoxArtManager m_BoxArtManager;
    ComputerManager* m_ComputerManager;
    QVector<NvApp> m_VisibleApps, m_AllApps;
    int m_CurrentGameId;
    bool m_ShowHiddenGames;
    // The host projected the Remote Monitor owner's catalogue to us
    bool m_MonitorOwner = false;
};
