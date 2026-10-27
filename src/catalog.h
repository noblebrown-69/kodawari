#pragma once
#include "photo.h"
#include <QVector>
#include <QSet>
#include <atomic>

struct sqlite3;

struct Catalog_ScanRec {
    QString path, folder, camera, exposure, keywords, develop, lens;
    qint64 mtime = 0, taken = 0;
    int rating = 0, label = 0, flag = 0, subsec = 0;
};

// SQLite catalog. Files are referenced in place, never moved or copied.
class Catalog {
public:
    Catalog() = default;
    ~Catalog();
    Catalog(const Catalog &) = delete;
    Catalog &operator=(const Catalog &) = delete;

    bool open(const QString &file);
    // Adds every supported file under dir (recursively); pulls existing XMP
    // metadata for new files. Returns the photos in that folder.
    QVector<Photo> importFolder(const QString &dir);
    // The same in two halves so the slow part (walking the tree, reading EXIF and XMP) can run
    // off the GUI thread: knownPaths() and commitScan() use the database, scanFolder() does not.
    using ScanRec = Catalog_ScanRec;
    QSet<QString> knownPaths(const QString &root) const;
    static QVector<ScanRec> scanFolder(const QString &root, const QSet<QString> &known,
                                       const std::atomic<int> *cancel = nullptr, int gen = 0);
    QVector<Photo> commitScan(const QString &root, const QVector<ScanRec> &recs);
    QVector<Photo> all() const;
    bool update(const Photo &p);
    bool setEyes(qint64 id, int eyes);
    // Groups many small writes (analysis results) into one transaction: one fsync, not hundreds.
    void beginBatch() { if (!m_batch) m_batch = exec("BEGIN"); }
    void endBatch() { if (m_batch) { exec("COMMIT"); m_batch = false; } }
    bool setAnalysis(qint64 id, quint64 phash, float sharp, float fx, float fy);
    // Collections: static (photo ids) or smart (a saved filter string).
    struct Collection { qint64 id = 0; QString name; QString smart; };
    QVector<Collection> collections() const;
    qint64 addCollection(const QString &name, const QString &smart = {});
    bool removeCollection(qint64 id);
    bool addToCollection(qint64 cid, const QVector<qint64> &photoIds);
    QVector<Photo> collectionPhotos(qint64 cid) const;
    // Small per-library settings.
    QString setting(const QString &key, const QString &def = {}) const;
    void setSetting(const QString &key, const QString &value);
    QString error() const { return m_error; }

private:
    bool exec(const char *sql);
    bool m_batch = false;
    bool migrate();
    QVector<Photo> query(const QString &where, const QString &arg) const;
    sqlite3 *m_db = nullptr;
    QString m_error;
};
