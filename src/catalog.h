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
    QString error() const { return m_error; }

private:
    bool exec(const char *sql);
    bool migrate();
    QVector<Photo> query(const QString &where, const QString &arg) const;
    sqlite3 *m_db = nullptr;
    QString m_error;
};
