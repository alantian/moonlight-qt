#include "boxartmanager.h"
#include "../path.h"

#include <QImageReader>
#include <QImageWriter>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QReadWriteLock>
#include <QRunnable>
#include <QSaveFile>

static QReadWriteLock s_CacheLock;

BoxArtManager::BoxArtManager(QObject *parent) :
    QObject(parent),
    m_BoxArtDir(Path::getBoxArtCacheDir()),
    m_ThreadPool(this)
{
    // 4 is a good balance between fast loading for large
    // app grids and not crushing GFE with tons of requests
    // and causing UI jank from constantly stalling to decode
    // new images.
    m_ThreadPool.setMaxThreadCount(4);
    QDir boxArtDir(m_BoxArtDir);
    if (!boxArtDir.exists()) {
        boxArtDir.mkpath(".");
    }

    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, [this]() {
        m_Abort.store(true, std::memory_order_relaxed);
        m_ThreadPool.clear();
    });
}

BoxArtManager::~BoxArtManager()
{
    m_Abort.store(true, std::memory_order_relaxed);
    m_ThreadPool.clear();
    m_ThreadPool.waitForDone();
}

QString
BoxArtManager::getFilePathForBoxArt(QSharedPointer<NvComputer> computer, const NvApp& app) const
{
    // Hosts that report an ArtVersion (Vibeshine) get it folded into the cache
    // key so changed cover art is fetched again. Stock hosts keep "<id>.png".
    QString fileName = QString::number(app.id);
    if (!app.artVersion.isEmpty()) {
        fileName += "_" + QString::fromLatin1(QCryptographicHash::hash(app.artVersion.toUtf8(),
                                                                         QCryptographicHash::Sha1).toHex().left(16));
    }
    return QDir(QDir(m_BoxArtDir).filePath(computer->uuid)).filePath(fileName + ".png");
}

class NetworkBoxArtLoadTask : public QObject, public QRunnable
{
    Q_OBJECT

public:
    NetworkBoxArtLoadTask(BoxArtManager* boxArtManager, QSharedPointer<NvComputer> computer, NvApp& app)
        : m_Bam(boxArtManager),
          m_Computer(computer),
          m_App(app)
    {
        connect(this, &NetworkBoxArtLoadTask::boxArtFetchCompleted,
                boxArtManager, &BoxArtManager::handleBoxArtLoadComplete);
    }

signals:
    void boxArtFetchCompleted(QSharedPointer<NvComputer> computer, NvApp app, QUrl image);

private:
    void run()
    {
        QUrl image = m_Bam->loadBoxArtFromNetwork(m_Computer, m_App);
        if (image.isEmpty() && !m_Computer->isDeleted()) {
            // Give it another shot if it fails once
            image = m_Bam->loadBoxArtFromNetwork(m_Computer, m_App);
        }
        emit boxArtFetchCompleted(m_Computer, m_App, image);
    }

    BoxArtManager* m_Bam;
    QSharedPointer<NvComputer> m_Computer;
    NvApp m_App;
};

QUrl BoxArtManager::loadBoxArt(QSharedPointer<NvComputer> computer, NvApp& app)
{
    {
        QReadLocker lock(&s_CacheLock);
        if (computer->isDeleted()) {
            return QUrl("qrc:/res/no_app_image.png");
        }

        // Try to open the cached file if it exists and contains data
        QFile cacheFile(getFilePathForBoxArt(computer, app));
        if (cacheFile.exists() && cacheFile.size() > 0) {
            return QUrl::fromLocalFile(cacheFile.fileName());
        }
    }

    // If we get here, we need to fetch asynchronously.
    // Deduplicate concurrent network fetches for the same host and app.
    if (!m_Abort.load(std::memory_order_relaxed)) {
        QPair<QString, int> fetchKey(computer->uuid, app.id);
        if (!m_PendingFetches.contains(fetchKey)) {
            m_PendingFetches.insert(fetchKey);
            NetworkBoxArtLoadTask* netLoadTask = new NetworkBoxArtLoadTask(this, computer, app);
            m_ThreadPool.start(netLoadTask);
        }
    }

    // Return the placeholder then we can notify the caller
    // later when the real image is ready.
    return QUrl("qrc:/res/no_app_image.png");
}

void BoxArtManager::deleteBoxArt(QSharedPointer<NvComputer> computer)
{
    QWriteLocker lock(&s_CacheLock);
    QDir dir(Path::getBoxArtCacheDir());

    // Delete everything in this computer's box art directory
    if (dir.cd(computer->uuid)) {
        dir.removeRecursively();
    }
}

void BoxArtManager::handleBoxArtLoadComplete(QSharedPointer<NvComputer> computer, NvApp app, QUrl image)
{
    m_PendingFetches.remove(qMakePair(computer->uuid, app.id));

    if (!m_Abort.load(std::memory_order_relaxed) && !image.isEmpty() && !computer->isDeleted()) {
        emit boxArtLoadComplete(computer, app, image);
    }
}

QUrl BoxArtManager::loadBoxArtFromNetwork(QSharedPointer<NvComputer> computer, const NvApp& app)
{
    if (computer->isDeleted() || m_Abort.load(std::memory_order_relaxed)) {
        return QUrl();
    }

    NvHTTP http(computer.data());

    QImage image;
    try {
        image = http.getBoxArt(app.id);
    } catch (...) {}

    // Cache the box art on disk atomically if it loaded
    if (!image.isNull()) {
        QWriteLocker lock(&s_CacheLock);
        if (computer->isDeleted()) {
            return QUrl();
        }

        QDir boxArtDir(m_BoxArtDir);
        if (!boxArtDir.mkpath(computer->uuid) && !QDir(boxArtDir.filePath(computer->uuid)).exists()) {
            return QUrl();
        }

        QString cachePath = getFilePathForBoxArt(computer, app);
        QSaveFile saveFile(cachePath);
        if (saveFile.open(QIODevice::WriteOnly) && image.save(&saveFile, "PNG") && saveFile.commit()) {
            // Drop stale copies cached under an older ArtVersion (or none)
            QFileInfo cacheInfo(cachePath);
            QDir cacheDir = cacheInfo.dir();
            const QStringList stale = cacheDir.entryList({QString::number(app.id) + ".png",
                                                          QString::number(app.id) + "_*.png"},
                                                         QDir::Files);
            for (const QString& file : stale) {
                if (file != cacheInfo.fileName()) {
                    cacheDir.remove(file);
                }
            }
            return QUrl::fromLocalFile(cachePath);
        }
    }

    return QUrl();
}

#include "boxartmanager.moc"
