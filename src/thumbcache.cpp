#include "thumbcache.h"
#include "imageio.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

ThumbCache::ThumbCache(const QString &dir, QObject *parent) : QObject(parent), m_dir(dir) {
    QDir().mkpath(m_dir);
    // Leave two cores for the GUI and the loupe; newest requests (what is on screen now) run first.
    m_pool.setMaxThreadCount(qMax(2, QThread::idealThreadCount() - 2));
}

ThumbCache::~ThumbCache() { m_pool.clear(); m_pool.waitForDone(); }

QString ThumbCache::cacheFile(const QString &path, qint64 mtime) const {
    const QByteArray key = (path + '|' + QString::number(mtime)).toUtf8();
    const QString h = QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex());
    return m_dir + '/' + h.left(2) + '/' + h + ".jpg";
}

QImage ThumbCache::loadOrMake(const QString &cacheFile, const QString &path) {
    QImage img(cacheFile);
    if (!img.isNull()) return img;
    img = imageio::loadPreview(path, kEdge).image;
    if (img.isNull()) return img;
    QDir().mkpath(QFileInfo(cacheFile).absolutePath());
    QSaveFile out(cacheFile);
    if (out.open(QIODevice::WriteOnly) && img.save(&out, "JPEG", 85)) out.commit();
    return img;
}

void ThumbCache::request(qint64 id, const QString &path, qint64 mtime) {
    if (m_pending.contains(id)) return;
    m_pending.insert(id);
    const QString file = cacheFile(path, mtime);
    m_pool.start([this, id, file, path] {
        QImage img = loadOrMake(file, path);
        QMetaObject::invokeMethod(this, [this, id, img] {
            m_pending.remove(id);
            Q_EMIT ready(id, img);
        }, Qt::QueuedConnection);
    }, ++m_seq);
}
