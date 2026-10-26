#pragma once
#include "photo.h"
#include <QVector>

struct sqlite3;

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
    QVector<Photo> all() const;
    bool update(const Photo &p);
    bool setEyes(qint64 id, int eyes);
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
    bool migrate();
    QVector<Photo> query(const QString &where, const QString &arg) const;
    sqlite3 *m_db = nullptr;
    QString m_error;
};
