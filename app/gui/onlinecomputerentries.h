#pragma once

#include "backend/nvcomputer.h"
#include <QVariantList>
#include <QVariantMap>

// Check under the host lock. PairStatus alone can come from an unpaired
// serverinfo query, so require the matching authenticated identity too.
inline bool canOpenStartupLibrary(const NvComputer& host)
{
    return !host.isDeleted() && host.state == NvComputer::CS_ONLINE &&
           host.pairState == NvComputer::PS_PAIRED && host.isSupportedServerVersion &&
           !host.serverId.isEmpty() && (!host.serverCert.isNull() || host.isCaTrustedIdentity());
}

template<typename ComputerPtr>
inline QVariantList calibrationHostEntries(const QVector<ComputerPtr>& computers)
{
    QVariantList entries;
    for (const auto& computer : computers) {
        QReadLocker lock(&computer->lock);
        if (computer->canCalibratePyroWave()) {
            entries.append(QVariantMap{{"name", computer->name}, {"uuid", computer->uuid}});
        }
    }
    return entries;
}
