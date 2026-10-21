#include "catalog.h"
#include "xmp.h"
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QSet>
#include <sqlite3.h>

static const QSet<QString> kRaw = {
    "cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "raf", "orf", "rw2", "pef",
    "dng", "srw", "x3f", "3fr", "iiq", "rwl", "erf", "mos", "kdc", "dcr", "mrw", "raw"};
static const QSet<QString> kImage = {"jpg", "jpeg", "png", "tif", "tiff", "webp"};

bool isRawSuffix(const QString &s) { return kRaw.contains(s.toLower()); }
bool isSupportedSuffix(const QString &s) { return isRawSuffix(s) || kImage.contains(s.toLower()); }

Catalog::~Catalog() { if (m_db) sqlite3_close(m_db); }

bool Catalog::exec(const char *sql) {
    char *err = nullptr;
    if (sqlite3_exec(m_db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
        m_error = QString::fromUtf8(err ? err : "sqlite error");
        sqlite3_free(err);
        return false;
    }
    return true;
}

bool Catalog::open(const QString &file) {
    QDir().mkpath(QFileInfo(file).absolutePath());
    if (sqlite3_open(file.toUtf8().constData(), &m_db) != SQLITE_OK) {
        m_error = QString::fromUtf8(sqlite3_errmsg(m_db));
        return false;
    }
    return exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
                "CREATE TABLE IF NOT EXISTS photos("
                " id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, folder TEXT NOT NULL,"
                " mtime INTEGER NOT NULL DEFAULT 0, rating INTEGER NOT NULL DEFAULT 0,"
                " label INTEGER NOT NULL DEFAULT 0, flag INTEGER NOT NULL DEFAULT 0);"
                "CREATE INDEX IF NOT EXISTS photos_folder ON photos(folder);");
}

QVector<Photo> Catalog::importFolder(const QString &dirPath) {
    const QString root = QDir(dirPath).canonicalPath();
    if (root.isEmpty()) return {};
    sqlite3_stmt *ins = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT OR IGNORE INTO photos(path,folder,mtime,rating,label,flag) VALUES(?,?,?,?,?,?)",
        -1, &ins, nullptr);
    exec("BEGIN");
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        if (!isSupportedSuffix(fi.suffix()) || fi.fileName().startsWith('.')) continue;
        const QByteArray path = fi.absoluteFilePath().toUtf8();
        const QByteArray folder = fi.absolutePath().toUtf8();
        const XmpMeta x = readXmp(fi.absoluteFilePath());
        sqlite3_bind_text(ins, 1, path.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, folder.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 3, fi.lastModified().toSecsSinceEpoch());
        sqlite3_bind_int(ins, 4, x.rating);
        sqlite3_bind_int(ins, 5, x.label);
        sqlite3_bind_int(ins, 6, static_cast<int>(x.flag));
        sqlite3_step(ins);
        sqlite3_reset(ins);
    }
    exec("COMMIT");
    sqlite3_finalize(ins);
    return query("WHERE substr(path, 1, length(?1) + 1) = ?1 || '/' ORDER BY path", root);
}

QVector<Photo> Catalog::all() const { return query("ORDER BY path", {}); }

QVector<Photo> Catalog::query(const QString &where, const QString &arg) const {
    QVector<Photo> out;
    sqlite3_stmt *st = nullptr;
    const QByteArray sql = ("SELECT id,path,mtime,rating,label,flag FROM photos " + where).toUtf8();
    if (sqlite3_prepare_v2(m_db, sql.constData(), -1, &st, nullptr) != SQLITE_OK) return out;
    const QByteArray a = arg.toUtf8();
    if (!arg.isEmpty()) sqlite3_bind_text(st, 1, a.constData(), -1, SQLITE_TRANSIENT);
    while (sqlite3_step(st) == SQLITE_ROW) {
        Photo p;
        p.id = sqlite3_column_int64(st, 0);
        p.path = QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(st, 1)));
        p.mtime = sqlite3_column_int64(st, 2);
        p.rating = sqlite3_column_int(st, 3);
        p.label = sqlite3_column_int(st, 4);
        p.flag = static_cast<Flag>(sqlite3_column_int(st, 5));
        out.push_back(p);
    }
    sqlite3_finalize(st);
    return out;
}

bool Catalog::update(const Photo &p) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE photos SET rating=?,label=?,flag=? WHERE id=?", -1, &st, nullptr);
    sqlite3_bind_int(st, 1, p.rating);
    sqlite3_bind_int(st, 2, p.label);
    sqlite3_bind_int(st, 3, static_cast<int>(p.flag));
    sqlite3_bind_int64(st, 4, p.id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}
