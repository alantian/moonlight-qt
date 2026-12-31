#pragma once

#include <QCoreApplication>

#include "nvhttp.h"
#include "nvaddress.h"

#include <QAtomicInt>
#include <QMetaType>
#include <QReadWriteLock>
#include <QSettings>
#include <QSharedPointer>
#include <QVector>

class CopySafeReadWriteLock : public QReadWriteLock
{
public:
    CopySafeReadWriteLock() = default;

    // Don't actually copy the QReadWriteLock
    CopySafeReadWriteLock(const CopySafeReadWriteLock&) : QReadWriteLock() {}
    CopySafeReadWriteLock& operator=(const CopySafeReadWriteLock &) { return *this; }
};

class NvComputer
{
    Q_DECLARE_TR_FUNCTIONS(NvComputer)

    friend class PcMonitorThread;
    friend class ComputerManager;

private:
    void sortAppList();

    bool updateAppList(QVector<NvApp> newAppList);

    void markDeleted()
    {
        m_Deleted.storeRelease(1);
    }

public:
    bool
    isDeleted() const
    {
        return m_Deleted.loadAcquire() != 0;
    }

    static bool
    isCaTrustedServerId(const QString& id)
    {
        return id.startsWith(QLatin1String(LI_SID_PREFIX_CA));
    }

    // Caller must hold lock (or be the sole owner)
    bool
    isCaTrustedIdentity() const
    {
        return isCaTrustedServerId(serverId);
    }

    NvComputer() = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer(const NvComputer&) = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer& operator=(const NvComputer &) = default;

    explicit NvComputer(NvHTTP& http, QString serverInfo);

    explicit NvComputer(QSettings& settings);

    void
    setRemoteAddress(QHostAddress);

    bool
    update(const NvComputer& that);

    bool
    wake() const;

    enum ReachabilityType
    {
        RI_UNKNOWN,
        RI_LAN,
        RI_VPN,
    };

    static ReachabilityType
    getAddressReachability(const NvAddress& address);

    ReachabilityType
    getActiveAddressReachability() const;

    QVector<NvAddress>
    uniqueAddresses() const;

    void
    serialize(QSettings& settings, bool serializeApps) const;

    // Caller is responsible for synchronizing read access to both hosts
    bool
    isEqualSerialized(const NvComputer& that) const;

    enum PairState
    {
        PS_UNKNOWN,
        PS_PAIRED,
        PS_NOT_PAIRED
    };

    enum ComputerState
    {
        CS_UNKNOWN,
        CS_ONLINE,
        CS_OFFLINE
    };

    // Ephemeral traits
    ComputerState state = CS_UNKNOWN;
    PairState pairState = PS_UNKNOWN;
    NvAddress activeAddress;
    uint16_t activeHttpsPort = 0;
    int currentGameId = 0;
    QString gfeVersion;
    QString appVersion;
    QVector<NvDisplayMode> displayModes;
    int maxLumaPixelsHEVC = 0;
    int serverCodecModeSupport = 0;
    // Optional paired-host /serverinfo extension; zero means unknown.
    pyrowave::bandwidth::transport_t pyrowaveTransport;
    uint32_t pyrowaveHostLinkMbps = 0;
    bool pyrowaveCalibrationSupported = false;
    // Caller holds the computer lock while inspecting discovery state.
    bool canCalibratePyroWave() const {
        return state == CS_ONLINE && pairState == PS_PAIRED && currentGameId == 0 &&
               isPyroWaveAdvertised() && pyrowaveCalibrationSupported;
    }
    // Compression is opt-in and requires an exact protocol version match.
    uint32_t pyrowaveCompressionVersion = 0;
    // The host's /serverinfo carried a PyroWave* key (paired HTTPS only).
    bool pyrowaveServerInfo = false;

    // PyroWave pre-launch hint. SCM_PYROWAVE alone is SCM_MPEG2 on upstream
    // Sunshine, so it only counts with a PyroWave serverinfo key or with the
    // SCM bits upstream has not assigned (SCM_MASK_PYROWAVE_UNAMBIGUOUS).
    // LiIsHostPyroWaveCapable() gives the definitive answer after RTSP DESCRIBE.
    bool isPyroWaveAdvertised() const
    {
        return (serverCodecModeSupport & SCM_PYROWAVE) &&
               (pyrowaveServerInfo || (serverCodecModeSupport & SCM_MASK_PYROWAVE_UNAMBIGUOUS));
    }

    // For UI only: the live answer once the host has been polled, otherwise the
    // answer saved from the last time it was online.
    bool isPyroWaveKnownAdvertised() const
    {
        return state == CS_ONLINE ? isPyroWaveAdvertised() : pyrowaveAdvertisedCached;
    }
    bool pyrowaveAdvertisedCached = false;
    QString gpuModel;
    bool isSupportedServerVersion = false;
    // Vibeshine/Apollo virtual display extensions (absent on stock Sunshine/GFE)
    bool virtualDisplayCapable;
    bool virtualDisplayDriverReady;
    bool virtualDisplayHdrCapable;
    // Optional /serverinfo extension; absent fields never imply integration.
    bool sleepActionSupportedAndAllowed = false;
    // Vibeshine HardwareMetricsVersion (only non-zero over paired HTTPS when enabled)
    int hardwareMetricsVersion = 0;
    // Vibeshine frame limiter integration (informational only)
    bool frameLimiterSupported = false;
    bool frameLimiterEnabled = false;
    bool virtualDisplayFrameLimiterEnabled = false;
    uint32_t frameLimiterFpsLimitMilliHz = 0;

    // Human-readable frame limiter state, or empty if the host doesn't report one
    QString frameLimiterDescription() const;

    // Vibeshine HostPlatform: "windows", "linux", "macos" or "freebsd"; empty means unknown
    // (stock Sunshine, GFE, Vibeshine master and unrecognised values). Informational only.
    QString hostPlatform;

    // Canonical lowercase HostPlatform value, or empty if absent or unrecognised
    static QString parseHostPlatform(const QString& value);

    // Display name of hostPlatform ("Windows", "Linux", "macOS", "FreeBSD"), or empty if unknown
    QString hostPlatformDisplayName() const;
    QString legacyUniqueId;

    // Persisted traits
    NvAddress localAddress;
    NvAddress remoteAddress;
    NvAddress ipv6Address;
    NvAddress manualAddress;
    QByteArray macAddress;
    // "Other wake addresses": MACs the user added (the PC's other adapters), woken along
    // with macAddress. Client-side only; never taken from or overwritten by serverinfo.
    QVector<QByteArray> extraWakeMacs;
    QString name;
    bool hasCustomName = false;
    QString uuid;
    QString serverId;
    QSslCertificate serverCert;
    QVector<NvApp> appList;
    bool isNvidiaServerSoftware = false;
    // Remember to update isEqualSerialized() when adding fields here!

    // Synchronization
    mutable CopySafeReadWriteLock lock;

private:
    QAtomicInt m_Deleted;
    uint16_t externalPort = 0;
};

Q_DECLARE_METATYPE(QSharedPointer<NvComputer>)
