#pragma once

#include "identitymanager.h"
#include "nvapp.h"
#include "nvaddress.h"
#include "launchwarning.h"
#include "pyrowavelinkpolicy.h"
#include "pyrowavebandwidth.h"
#include <atomic>
#include <functional>

#include <Limelight.h>

#include <QUrl>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QImage>
#include <QVector>

#include <exception>

class NvComputer;
class ReconnectBudget;

class NvDisplayMode
{
public:
    bool operator==(const NvDisplayMode& other) const
    {
        return width == other.width &&
                height == other.height &&
                refreshRate == other.refreshRate;
    }

    int width;
    int height;
    int refreshRate;
};
Q_DECLARE_TYPEINFO(NvDisplayMode, Q_PRIMITIVE_TYPE);

class GfeHttpResponseException : public std::exception
{
public:
    GfeHttpResponseException(int statusCode, QString message) :
        m_StatusCode(statusCode),
        m_StatusMessage(message.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_StatusMessage.constData();
    }

    const char* getStatusMessage() const
    {
        return m_StatusMessage.constData();
    }

    int getStatusCode() const
    {
        return m_StatusCode;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_StatusMessage) + " (Error " + QString::number(m_StatusCode) + ")";
    }

private:
    int m_StatusCode;
    QByteArray m_StatusMessage;
};

class QtNetworkReplyException : public std::exception
{
public:
    QtNetworkReplyException(QNetworkReply::NetworkError error, QString errorText) :
        m_Error(error),
        m_ErrorText(errorText.toUtf8())
    {

    }

    const char* what() const throw()
    {
        return m_ErrorText.constData();
    }

    const char* getErrorText() const
    {
        return m_ErrorText.constData();
    }

    QNetworkReply::NetworkError getError() const
    {
        return m_Error;
    }

    QString toQString() const
    {
        return QString::fromUtf8(m_ErrorText) + " (Error " + QString::number(m_Error) + ")";
    }

private:
    QNetworkReply::NetworkError m_Error;
    QByteArray m_ErrorText;
};

class NvHTTP : public QObject
{
    Q_OBJECT

public:
    enum NvLogLevel {
        NVLL_NONE,
        NVLL_ERROR,
        NVLL_VERBOSE
    };

    explicit NvHTTP(NvAddress address, uint16_t httpsPort, QSslCertificate serverCert, bool useTrueUid, QNetworkAccessManager* nam = nullptr, bool preferHttps = false);

    explicit NvHTTP(NvComputer* computer, QNetworkAccessManager* nam = nullptr);

    static
    int
    getCurrentGame(QString serverInfo);

    QString
    getServerInfo(NvLogLevel logLevel, bool fastFail = false);

    // Downloads a fixed-size probe from the paired host over pinned HTTPS.
    // Returns measured Mbps, or throws on an unsupported/failed request.
    int probePyroWaveDownloadMbps();

    // With burstFps set (PyroWaveUdpProbeBurstVersion 1), the host sends the
    // same packets as video frames at that cadence, paced at paceKbps in the
    // stream's 1 ms groups. Only loss is meaningful for those probes.
    PyroWaveLink::Result probePyroWaveUdp(int kbps, int packetSize, const std::atomic<bool>& cancelled,
                                        bool useHandshake = true, int burstFps = 0, int paceKbps = 0);

    static
    void
    verifyResponseStatus(QString xml);

    static
    QString
    getXmlString(QString xml,
                 QString tagName);

    static bool readPyroWaveTransport(const QString& serverInfo, pyrowave::bandwidth::transport_t& transport);

    static
    QByteArray
    getXmlStringFromHex(QString xml,
                        QString tagName);

    QString
    openConnectionToString(QUrl baseUrl,
                           QString command,
                           QString arguments,
                           int timeoutMs,
                           NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    QByteArray
    openConnectionToByteArray(QUrl url,
                              const QByteArray* postBody,
                              QString contentType,
                              int timeoutMs,
                              NvLogLevel logLevel = NvLogLevel::NVLL_VERBOSE);

    void setServerCert(QSslCertificate serverCert);
    void setReconnectBudget(const ReconnectBudget* budget) { m_ReconnectBudget = budget; }
    void setPreferHttps(bool preferHttps);
    void setAddress(NvAddress address);
    void setHttpsPort(uint16_t port);
    void setTrueUid(bool useTrueUid);

    NvAddress address();

    QSslCertificate serverCert();

    uint16_t httpPort();

    uint16_t httpsPort();

    bool useTrueUid();

    static
    QVector<int>
    parseQuad(QString quad);

    // Call only after explicit user confirmation. Exactly one GET and one POST; no retries.
    // availabilityWaitMs > 0: re-read discovery (never the sleep POST) while the host
    // reports the grant but is still busy, e.g. tearing down an app we just quit.
    void requestHostSleep(int availabilityWaitMs = 0);

    void
    quitApp();

    // Vibeshine runtime bitrate (GET /bitrate?bitrate=<kbps>). Returns the bitrate
    // the host applied (it clamps to its configured maximum). Throws on failure.
    int
    setRuntimeBitrate(int bitrateKbps, int timeoutMs);

    // GET a paired-HTTPS JSON API (e.g. Vibeshine's /api/abr/capabilities or
    // /api/hardware-metrics). HTTP error statuses are returned in httpStatus
    // together with the body instead of throwing; transport errors still throw.
    QByteArray
    getJsonApi(QString command, int timeoutMs, int& httpStatus);

    void
    startApp(QString verb,
             bool isGfe,
             int appId,
             PSTREAM_CONFIGURATION streamConfig,
             bool sops,
             bool localAudio,
             int gamepadMask,
             int playStationGamepadMask,
             bool persistGameControllersOnDisconnect,
             bool clientVrrRequested,
             QString clientName,
             int virtualDisplay,
             int scaleFactor,
             QString& rtspSessionUrl,
             LaunchWarning::Warning& launchWarning);

    // Vibeshine remote-session action tiles (Disconnect Monitor/Input, Terminate):
    // the host performs the action inside /launch and answers status 410 with a
    // human-readable message instead of starting a stream. Returns that message
    // (needsConfirmation = the host asks to launch the tile again to confirm).
    // Throws GfeHttpResponseException for any other non-success status.
    QString
    performHostAction(const NvApp& app, bool& needsConfirmation);

    QVector<NvApp>
    getAppList();

    QImage
    getBoxArt(int appId);

    static
    QVector<NvDisplayMode>
    getDisplayModeList(QString serverInfo);

    QUrl m_BaseUrlHttp;
    QUrl m_BaseUrlHttps;
private:
    void
    handleSslErrors(QNetworkReply* reply, const QList<QSslError>& errors);

    QNetworkReply*
    openConnection(QUrl baseUrl,
                   QString command,
                   QString arguments,
                   int timeoutMs,
                   NvLogLevel logLevel,
                   bool powerAction = false,
                   QNetworkAccessManager::Operation operation = QNetworkAccessManager::GetOperation,
                   QSslCertificate pairedServerCert = QSslCertificate(),
                   int* httpStatus = nullptr,
                   const std::function<QString(QNetworkReply*)>& receiveHeaders = {});

    QNetworkReply*
    openConnection(QUrl url,
                   const QByteArray* postBody,
                   QString contentType,
                   int timeoutMs,
                   NvLogLevel logLevel,
                   bool powerAction = false,
                   QNetworkAccessManager::Operation operation = QNetworkAccessManager::GetOperation,
                   QSslCertificate pairedServerCert = QSslCertificate(),
                   int* httpStatus = nullptr,
                   const std::function<QString(QNetworkReply*)>& receiveHeaders = {});

    NvAddress m_Address;
    const ReconnectBudget* m_ReconnectBudget = nullptr;
    QNetworkAccessManager* m_Nam;
    QSslCertificate m_ServerCert;
    bool m_PreferHttps;
    bool m_UseTrueUid;
};
