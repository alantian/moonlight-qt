#include "nvapp.h"

#define SER_APPNAME "name"
#define SER_APPID "id"
#define SER_APPHDR "hdr"
#define SER_APPCOLLECTOR "appcollector"
#define SER_HIDDEN "hidden"
#define SER_DIRECTLAUNCH "directlaunch"
#define SER_ARTVERSION "artversion"
#define SER_UUID "uuid"

NvApp::NvApp(QSettings& settings)
{
    name = settings.value(SER_APPNAME).toString();
    id = settings.value(SER_APPID).toInt();
    hdrSupported = settings.value(SER_APPHDR).toBool();
    isAppCollectorGame = settings.value(SER_APPCOLLECTOR, true).toBool();
    hidden = settings.value(SER_HIDDEN).toBool();
    directLaunch = settings.value(SER_DIRECTLAUNCH).toBool();
    artVersion = settings.value(SER_ARTVERSION).toString();
    uuid = settings.value(SER_UUID).toString();
}

void NvApp::serialize(QSettings& settings) const
{
    settings.setValue(SER_APPNAME, name);
    settings.setValue(SER_APPID, id);
    settings.setValue(SER_APPHDR, hdrSupported);
    settings.setValue(SER_APPCOLLECTOR, isAppCollectorGame);
    settings.setValue(SER_HIDDEN, hidden);
    settings.setValue(SER_DIRECTLAUNCH, directLaunch);
    settings.setValue(SER_ARTVERSION, artVersion);
    settings.setValue(SER_UUID, uuid);
}

NvApp::HostControl NvApp::hostControl() const
{
    // remote_session::synthetic_uuid(): fixed prefix + the control number 1..7
    static const QLatin1String prefix("9a1c5a25-58fe-40e0-b9aa-7d3f0000000");
    if (uuid.size() != prefix.size() + 1 || !uuid.startsWith(prefix, Qt::CaseInsensitive)) {
        return HostControl::None;
    }

    QChar last = uuid.at(prefix.size());
    if (last >= QLatin1Char('1') && last <= QLatin1Char('7')) {
        return static_cast<HostControl>(last.unicode() - '0');
    }

    return HostControl::None;
}

static int hostControlSortRank(NvApp::HostControl control)
{
    switch (control) {
    case NvApp::HostControl::None:              return 0;
    case NvApp::HostControl::RunningGame:       return 1;
    case NvApp::HostControl::Resume:            return 2;
    case NvApp::HostControl::RemoteMonitor:     return 3;
    case NvApp::HostControl::RemoteInput:       return 4;
    case NvApp::HostControl::DisconnectMonitor: return 5;
    case NvApp::HostControl::DisconnectInput:   return 6;
    case NvApp::HostControl::Terminate:         return 7;
    }
    return 0;
}

bool NvApp::lessThan(const NvApp& app1, const NvApp& app2)
{
    int rank1 = hostControlSortRank(app1.hostControl());
    int rank2 = hostControlSortRank(app2.hostControl());
    if (rank1 != rank2) {
        return rank1 < rank2;
    }

    if (rank1 == 0) {
        // Regular apps: unchanged stock ordering (users pad names to order them)
        return app1.name.toLower() < app2.name.toLower();
    }

    // The host pads control titles with leading spaces to rank them in
    // clients that sort by name; ignore that padding.
    return app1.name.trimmed().toLower() < app2.name.trimmed().toLower();
}
