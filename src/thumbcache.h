#pragma once
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QThreadPool>

// Thumbnails come from a background pool and persist as small JPEGs under
// $XDG_CACHE_HOME/kodawari/thumbs, keyed by path + mtime, so a second visit
// to a folder is instant.
class ThumbCache : public QObject {
    Q_OBJECT
public:
    static constexpr int kEdge = 512;
    explicit ThumbCache(const QString &dir, QObject *parent = nullptr);
    ~ThumbCache() override;
    void request(qint64 id, const QString &path, qint64 mtime);
    QString cacheFile(const QString &path, qint64 mtime) const;
    void waitForDone() { m_pool.waitForDone(); }
    int pending() const { return int(m_pending.size()); }
    // Synchronous load used by the pool and the self-test.
    static QImage loadOrMake(const QString &cacheFile, const QString &path);
Q_SIGNALS:
    void ready(qint64 id, const QImage &image);
private:
    QString m_dir;
    QThreadPool m_pool;
    int m_seq = 0;   // pool priority: later requests first
    QSet<qint64> m_pending;
};
