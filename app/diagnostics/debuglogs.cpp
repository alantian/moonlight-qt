#include "streaming/input/steamcontroller/steamcontrollerattributes.h"
#include "debuglogs.h"

#include "debugmode.h"
#include "backend/identitymanager.h"
#include "diagnosticzip.h"
#include "path.h"
#include "utils.h"

#include <QCoreApplication>
#include <QDateTime>
#include <cerrno>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTextStream>
#include <QThread>
#include <QUrl>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavutil/avutil.h>
}
#endif

#include "SDL_compat.h"

#include <memory>

namespace {
// Number of most recent process logs included in an export.
const int k_ExportLogCount = 5;
// Per-file cap (the loggers stop at 10 MB, 32 MB in debug mode).
const qint64 k_ExportMaxFileBytes = 32 * 1024 * 1024;

// Read a log for export. The log folder may be shared (/tmp on macOS), so on
// Unix only accept a regular file owned by us with a single link, opened
// without following symlinks and checked on the opened descriptor.
bool readLogForExport(const QString& path, QByteArray& contents)
{
    contents.clear();
#ifdef Q_OS_UNIX
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() || st.st_nlink != 1) {
        ::close(fd);
        return false;
    }
    const qint64 limit = qMin<qint64>(st.st_size, k_ExportMaxFileBytes);
    contents.resize(limit);
    qint64 total = 0;
    while (total < limit) {
        const ssize_t n = ::read(fd, contents.data() + total, size_t(limit - total));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        total += n;
    }
    ::close(fd);
    contents.truncate(total);
    if (st.st_size > limit) {
        contents.append("\n[export: truncated at 32 MB]\n");
    }
    return true;
#else
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    contents = file.read(k_ExportMaxFileBytes);
    if (file.size() > k_ExportMaxFileBytes) {
        contents.append("\n[export: truncated at 32 MB]\n");
    }
    return true;
#endif
}
}

DebugLogs::DebugLogs(QObject* parent)
    : QObject(parent)
{
}

bool DebugLogs::debugLogging() const
{
    return DebugMode::savedSetting();
}

void DebugLogs::setDebugLogging(bool enabled)
{
    if (enabled == DebugMode::savedSetting()) {
        return;
    }
    DebugMode::setSavedSetting(enabled);
    emit debugLoggingChanged();
}

bool DebugLogs::active() const
{
    return DebugMode::isEnabled();
}

QString DebugLogs::forcedBy() const
{
    return DebugMode::forcedBy();
}

QString DebugLogs::logFilePath() const
{
    return QDir::toNativeSeparators(DebugMode::logFilePath());
}

QString DebugLogs::logFolder() const
{
    return QDir::toNativeSeparators(Path::getLogDir());
}

void DebugLogs::setStatus(const QString& status)
{
    m_Status = status;
    emit statusChanged();
}

void DebugLogs::openLogFolder()
{
    const QString folder = Path::getLogDir();
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(folder))) {
        setStatus(tr("Unable to open the log folder: %1").arg(QDir::toNativeSeparators(folder)));
    }
}

QString DebugLogs::systemInfo()
{
    QString info;
    QTextStream s(&info);
    s << "Moonlight system information\n";
    s << "Generated: " << QDateTime::currentDateTimeUtc().toString(Qt::ISODate) << "\n\n";
    s << "Build: " << DebugMode::buildDescription() << "\n";
    s << "Build ABI: " << QSysInfo::buildAbi() << "\n";
    s << "OS: " << QSysInfo::prettyProductName() << " (" << QSysInfo::productType() << " "
      << QSysInfo::productVersion() << ", kernel " << QSysInfo::kernelType() << " "
      << QSysInfo::kernelVersion() << ", " << QSysInfo::currentCpuArchitecture() << ")\n";

    SDL_version sdlCompiled, sdlRuntime;
    SDL_VERSION(&sdlCompiled);
    SDL_GetVersion(&sdlRuntime);
    s << "SDL: " << sdlRuntime.major << "." << sdlRuntime.minor << "." << sdlRuntime.patch
      << " (built against " << sdlCompiled.major << "." << sdlCompiled.minor << "." << sdlCompiled.patch << ")";
    if (const char* sdl3 = SDL_GetHint("SDL3_VERSION")) {
        s << ", SDL3 " << sdl3;
    }
    s << "\n";
#ifdef HAVE_FFMPEG
    s << "FFmpeg: " << av_version_info() << "\n";
#endif

    s << "Debug mode: " << (DebugMode::isEnabled() ? "on" : "off");
    if (!DebugMode::forcedBy().isEmpty()) {
        s << " (forced by " << DebugMode::forcedBy() << ")";
    }
    s << ", setting " << (DebugMode::savedSetting() ? "on" : "off") << "\n";
    s << "Log file: " << (DebugMode::logFilePath().isEmpty() ? QStringLiteral("(console only)") : DebugMode::logFilePath()) << "\n\n";

    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        s << "Qt platform: " << QGuiApplication::platformName() << "\n";
        const auto screens = QGuiApplication::screens();
        for (int i = 0; i < screens.size(); i++) {
            const QScreen* screen = screens[i];
            s << "Screen " << i << ": " << screen->name() << " " << screen->model()
              << " " << screen->geometry().width() << "x" << screen->geometry().height()
              << " @" << screen->refreshRate() << " Hz, DPR " << screen->devicePixelRatio()
              << ", depth " << screen->depth()
              << (screen == QGuiApplication::primaryScreen() ? " (primary)" : "") << "\n";
        }
        for (QWindow* window : app->topLevelWindows()) {
            auto* quickWindow = qobject_cast<QQuickWindow*>(window);
            if (quickWindow == nullptr) {
                continue;
            }
            s << "Qt Quick window: " << quickWindow->width() << "x" << quickWindow->height()
              << ", visible " << (quickWindow->isVisible() ? "yes" : "no");
            if (QSGRendererInterface* ri = quickWindow->rendererInterface()) {
                static const char* apis[] = { "Unknown", "Software", "OpenVG", "OpenGL", "Direct3D11",
                                              "Vulkan", "Metal", "Null", "Direct3D12" };
                const int api = int(ri->graphicsApi());
                s << ", graphics API " << (api >= 0 && api < int(sizeof(apis) / sizeof(apis[0])) ? apis[api] : "?");
            }
            s << "\n";
        }
    }

    const QString stream = DebugMode::lastStreamSummary();
    if (!stream.isEmpty()) {
        s << "\nLast stream (debug mode):\n" << stream << "\n";
    }

    s << "\nGPU/adapter names: with debug logging on, see the qt.rhi.* and qt.scenegraph.* lines in the logs, "
         "and the decoder/renderer lines logged when a stream starts.\n";
    s << "\nNotes: logs are redacted for export (host IP addresses replaced with <ip#N>, MAC addresses replaced with <mac#N>, controller serials, pairing data, session keys, client unique id and tokens removed).\n";
    return info;
}

QByteArray DebugLogs::redact(const QByteArray& input)
{
    QString text = QString::fromUtf8(input);

    // Pairing material, session keys and certificates in request URLs/XML.
    static const QRegularExpression params(
        QStringLiteral("\\b(salt|clientcert|clientchallenge|serverchallengeresp|clientpairingsecret|rikey|rikeyid|pin|uniqueid|token)=[^&\\s\"']+"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(params, QStringLiteral("\\1=REDACTED"));

    // The client unique id is also printed outside URLs (e.g. "Loaded unique ID
    // from settings: ..."), so remove every literal occurrence of the current one.
    const QString uniqueId = IdentityManager::get()->getUniqueId();
    if (uniqueId.length() >= 8) {
        text.replace(uniqueId, QStringLiteral("<uniqueid>"), Qt::CaseInsensitive);
    }
    static const QRegularExpression xmlSecrets(
        QStringLiteral("<(plaincert|challengeresponse|pairingsecret|encodedcipher|secret)>[^<]*</"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(xmlSecrets, QStringLiteral("<\\1>REDACTED</"));

    // Steam Controller (2026) unit and board serials (debug-level driver lines).
    // The whole value up to its delimiter, whatever characters it holds.
    static const QRegularExpression controllerSerials(
        QString::fromLatin1(SteamControllerAttributes::SERIAL_LOG_REDACTION_PATTERN),
        QRegularExpression::MultilineOption);
    text.replace(controllerSerials, QStringLiteral("\\1 REDACTED"));

    // MAC addresses (aa:bb:cc:dd:ee:ff or aa-bb-...), each distinct one as a
    // stable <mac#N> token like the host addresses. Done before IPv6, which
    // would take them as 6 groups. The all-zero MAC is kept like 0.0.0.0.
    static const QRegularExpression mac(
        QStringLiteral("(?<![0-9A-Fa-f:-])[0-9A-Fa-f]{2}([:-])(?:[0-9A-Fa-f]{2}\\1){4}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:-])"));
    static const QRegularExpression zeroMac(QStringLiteral("^[0:-]*$"));
    static const QRegularExpression wholeMac(QRegularExpression::anchoredPattern(mac.pattern()));
    {
        QHash<QString, int> macTokens;
        QString out;
        qsizetype last = 0;
        auto it = mac.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            const QString address = match.captured(0);
            out += text.mid(last, match.capturedStart(0) - last);
            if (zeroMac.match(address).hasMatch()) {
                out += address;
            }
            else {
                int& token = macTokens[address.toLower()];
                if (token == 0) token = macTokens.size();
                out += QStringLiteral("<mac#%1>").arg(token);
            }
            last = match.capturedEnd(0);
        }
        out += text.mid(last);
        text = out;
    }

    // Host addresses: replace each distinct address with a stable token so
    // different hosts stay distinguishable. Loopback/unspecified are kept.
    QHash<QString, int> tokens;
    auto replaceAll = [&](const QRegularExpression& re) {
        QString out;
        qsizetype last = 0;
        auto it = re.globalMatch(text);
        while (it.hasNext()) {
            const auto match = it.next();
            const QString address = match.captured(0);
            out += text.mid(last, match.capturedStart(0) - last);
            // Dotted version numbers (GFE/Sunshine "appversion") look like
            // IPv4 addresses; keep them when the line talks about versions.
            static const QRegularExpression versionPrefix(
                QStringLiteral("(version|gfe)[\"'=:\\s]{0,4}$"), QRegularExpression::CaseInsensitiveOption);
            const QString before = text.mid(qMax<qsizetype>(0, match.capturedStart(0) - 24),
                                            qMin<qsizetype>(24, match.capturedStart(0)));
            if (address == QLatin1String("127.0.0.1") || address == QLatin1String("0.0.0.0") ||
                    address == QLatin1String("::1") ||
                    // A MAC still present here is a kept all-zero one, not IPv6
                    wholeMac.match(address).hasMatch() ||
                    versionPrefix.match(before).hasMatch()) {
                out += address;
            }
            else {
                int& token = tokens[address.toLower()];
                if (token == 0) token = tokens.size();
                out += QStringLiteral("<ip#%1>").arg(token);
            }
            last = match.capturedEnd(0);
        }
        out += text.mid(last);
        text = out;
    };
    static const QRegularExpression ipv4(
        QStringLiteral("(?<![\\d.])(?:(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)(?![\\d.])"));
    // IPv6: either 5+ colon-separated hex groups, or a "::"-compressed form
    // containing a digit. Clock times (12:34:56) have too few groups.
    static const QRegularExpression ipv6(
        QStringLiteral("(?<![\\w:])(?:(?:[0-9a-fA-F]{1,4}:){4,7}[0-9a-fA-F]{1,4}"
                       "|(?=[0-9a-fA-F:]*\\d)(?:[0-9a-fA-F]{1,4}:){1,6}:(?:[0-9a-fA-F]{1,4}(?::[0-9a-fA-F]{1,4}){0,5})?)"
                       "(?:%\\w+)?(?![\\w:])"));
    replaceAll(ipv6);
    replaceAll(ipv4);

    return text.toUtf8();
}

void DebugLogs::exportLogs()
{
    if (m_Exporting) {
        return;
    }

    // Make sure everything logged so far is on disk.
    Utils::flushLogs();

    const QDir logDir(Path::getLogDir());
    QFileInfoList candidates = logDir.entryInfoList({QStringLiteral("Moonlight-*.log")},
                                                    QDir::Files | QDir::NoSymLinks | QDir::Readable,
                                                    QDir::Time);
    QStringList files;
    for (const QFileInfo& info : candidates) {
#ifdef Q_OS_UNIX
        // The log directory may be shared (/tmp); only take our own files.
        if (info.ownerId() != uint(getuid())) {
            continue;
        }
#endif
        files.append(info.absoluteFilePath());
        if (files.size() >= k_ExportLogCount) {
            break;
        }
    }

    QString destinationDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (destinationDir.isEmpty() || !QDir(destinationDir).exists()) {
        // Not the log folder: that is the shared /tmp on Linux and macOS.
        destinationDir = QDir::homePath();
    }
    const QString destination = QDir(destinationDir).filePath(
        QStringLiteral("Moonlight-logs-%1.zip").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"))));

    // Gather system information on the GUI thread (it reads windows/screens).
    const QByteArray info = systemInfo().toUtf8();

    m_Exporting = true;
    setStatus(tr("Exporting logs..."));

    struct Result { QString error; int logs = 0; };
    auto result = std::make_shared<Result>();
    QThread* thread = QThread::create([files, destination, info, result] {
        QVector<QPair<QString, QByteArray>> entries;
        entries.append({QStringLiteral("system-info.txt"), redact(info)});
        for (const QString& path : files) {
            QByteArray contents;
            if (!readLogForExport(path, contents)) {
                continue;
            }
            entries.append({QFileInfo(path).fileName(), redact(contents)});
            result->logs++;
        }
        writeZipFromMemory(destination, entries, result->error);
    });
    connect(thread, &QThread::finished, this, [this, destination, result] {
        m_Exporting = false;
        if (result->error.isEmpty()) {
            setStatus(tr("Exported %1 log file(s) and system information to %2")
                          .arg(result->logs).arg(QDir::toNativeSeparators(destination)));
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(destination).absolutePath()));
        }
        else {
            setStatus(result->error);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, thread, [thread] { thread->wait(); });
    thread->start();
}
