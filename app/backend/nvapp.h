#pragma once

#include <QSettings>
#include <QStringList>

class NvApp
{
public:
    NvApp() {}
    explicit NvApp(QSettings& settings);

    bool operator==(const NvApp& other) const
    {
        return id == other.id &&
                name == other.name &&
                hdrSupported == other.hdrSupported &&
                isAppCollectorGame == other.isAppCollectorGame &&
                hidden == other.hidden &&
                directLaunch == other.directLaunch &&
                artVersion == other.artVersion &&
                uuid == other.uuid &&
                pyroshineSources == other.pyroshineSources;
    }

    bool operator!=(const NvApp& other) const
    {
        return !operator==(other);
    }

    bool isInitialized()
    {
        // We use isNull() instead of isEmpty() here because we want
        // to detect cases where the name is unassigned, not empty.
        return id != 0 && !name.isNull();
    }

    void
    serialize(QSettings& settings) const;

    // Vibeshine remote-session host controls (Remote Monitor / Remote Input,
    // src/remote_session.cpp). The host synthesises these per caller as app
    // entries whose UUID is 9a1c5a25-58fe-40e0-b9aa-7d3f0000000N, N = the
    // control below. Recognised by that UUID only: stock Sunshine/GFE never
    // send it, so their app lists are unaffected.
    enum class HostControl
    {
        None = 0,
        Resume = 1,
        DisconnectMonitor = 2,
        DisconnectInput = 3,
        Terminate = 4,
        RemoteMonitor = 5,
        RemoteInput = 6,
        RunningGame = 7,
    };

    HostControl hostControl() const;

    bool isHostControl() const
    {
        return hostControl() != HostControl::None;
    }

    // Controls the host performs and answers with HTTP 410 + a message
    // instead of starting a stream.
    bool isHostAction() const
    {
        HostControl c = hostControl();
        return c == HostControl::DisconnectMonitor ||
               c == HostControl::DisconnectInput ||
               c == HostControl::Terminate;
    }

    // App grid / app list order: regular apps by name, then host controls
    // grouped at the end in a fixed order.
    static bool lessThan(const NvApp& app1, const NvApp& app2);

    int id = 0;
    QString name;
    bool hdrSupported = false;
    bool isAppCollectorGame = true; // Sunshine omits IsAppCollectorGame in the applist XML
    bool hidden = false;
    bool directLaunch = false;

    // Vibeshine extension: changes whenever the host's cover art changes.
    // Empty on stock Sunshine/GFE.
    QString artVersion;

    // App UUID (Sunshine-family hosts). Empty on GFE and older hosts.
    QString uuid;

    // Launcher identities ("steam:892970") a Pyroshine host reports for this
    // app in <PyroshineSource>. Host metadata only: never persisted, refreshed
    // with every app list.
    QStringList pyroshineSources;
};

Q_DECLARE_METATYPE(NvApp)
