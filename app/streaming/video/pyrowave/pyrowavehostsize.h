#pragma once

#include <QSettings>
#include <QSize>
#include <QString>

// Hosts may stream a smaller size than the client requested without saying so
// (Sunshine's max_stream_resolution caps the encode size after the launch
// request). The PyroWave decoder follows the size it finds in the bitstream;
// this remembers, per host, which size the last PyroWave stream actually used
// for the requested one, so bitrate recommendations and calibration grade the
// size the host really encodes. Nothing is negotiated: on hosts without a cap
// the streamed size equals the request and the record is cleared.
namespace PyroWaveHostSize {

inline QString settingsKey(const QString& hostUuid)
{
    return QStringLiteral("pyrowave/hostStreamSize/") + hostUuid;
}

inline void remember(const QString& hostUuid, const QSize& requested, const QSize& streamed)
{
    if (hostUuid.isEmpty() || !requested.isValid() || !streamed.isValid()) {
        return;
    }
    QSettings settings;
    const QString key = settingsKey(hostUuid);
    if (streamed == requested) {
        settings.remove(key);
        return;
    }
    settings.setValue(key + QStringLiteral("/requested"), requested);
    settings.setValue(key + QStringLiteral("/streamed"), streamed);
}

// The size the host is expected to stream for a request, as last observed.
// Falls back to the request when there is no matching observation.
inline QSize expected(const QString& hostUuid, const QSize& requested)
{
    if (hostUuid.isEmpty()) {
        return requested;
    }
    QSettings settings;
    const QString key = settingsKey(hostUuid);
    const QSize observedRequest = settings.value(key + QStringLiteral("/requested")).toSize();
    const QSize streamed = settings.value(key + QStringLiteral("/streamed")).toSize();
    if (observedRequest == requested && streamed.isValid() &&
            streamed.width() <= requested.width() && streamed.height() <= requested.height()) {
        return streamed;
    }
    return requested;
}

}
