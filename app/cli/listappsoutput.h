#pragma once

#include "backend/nvapp.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVector>
#include <stdio.h>

namespace CliListApps
{

inline FILE* progressStream(bool json)
{
    return json ? stderr : stdout;
}

// The fresh host response has no local hidden or direct-launch preferences.
// Keep optional metadata absent when the host doesn't supply it.
inline QByteArray appListJsonLine(const QString& hostName, const QString& hostUuid,
                                  const QVector<NvApp>& apps)
{
    QJsonArray jsonApps;
    for (const NvApp& app : apps) {
        QJsonObject jsonApp;
        jsonApp["name"] = app.name;
        jsonApp["id"] = app.id;
        jsonApp["hdrSupported"] = app.hdrSupported;
        if (!app.uuid.isEmpty()) {
            jsonApp["uuid"] = app.uuid;
        }
        if (!app.pyroshineSources.isEmpty()) {
            jsonApp["sources"] = QJsonArray::fromStringList(app.pyroshineSources);
        }
        jsonApps.append(jsonApp);
    }

    QJsonObject host;
    host["name"] = hostName;
    host["uuid"] = hostUuid;

    QJsonObject root;
    root["schema"] = 1;
    root["host"] = host;
    root["apps"] = jsonApps;
    return QJsonDocument(root).toJson(QJsonDocument::Compact) + '\n';
}

}
