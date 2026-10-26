#include "catalog.h"
#include "exif.h"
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
                "CREATE INDEX IF NOT EXISTS photos_folder ON photos(folder);")
        && migrate();
}

// Schema v2 (0.2): capture facts, keywords, develop settings.
bool Catalog::migrate() {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "PRAGMA user_version", -1, &st, nullptr);
    sqlite3_step(st);
    const int v = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    if (v >= 2) return true;
    return exec("BEGIN;"
                "ALTER TABLE photos ADD COLUMN taken INTEGER NOT NULL DEFAULT 0;"
                "ALTER TABLE photos ADD COLUMN subsec INTEGER NOT NULL DEFAULT 0;"
                "ALTER TABLE photos ADD COLUMN camera TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN exposure TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN keywords TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN develop TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN exif_done INTEGER NOT NULL DEFAULT 0;"
                "PRAGMA user_version = 2;"
                "COMMIT;");
}

QVector<Photo> Catalog::importFolder(const QString &dirPath) {
    const QString root = QDir(dirPath).canonicalPath();
    if (root.isEmpty()) return {};
    QSet<QString> known;
    for (const Photo &p : query("WHERE substr(path, 1, length(?1) + 1) = ?1 || '/' AND exif_done = 1", root))
        known.insert(p.path);
    sqlite3_stmt *ins = nullptr;
    sqlite3_prepare_v2(m_db,
        "INSERT INTO photos(path,folder,mtime,rating,label,flag,taken,subsec,camera,exposure,keywords,develop,exif_done)"
        " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,1)"
        " ON CONFLICT(path) DO UPDATE SET taken=?7, subsec=?8, camera=?9, exposure=?10, exif_done=1",
        -1, &ins, nullptr);
    exec("BEGIN");
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo fi(it.next());
        if (!isSupportedSuffix(fi.suffix()) || fi.fileName().startsWith('.')) continue;
        if (known.contains(fi.absoluteFilePath())) continue;
        const QByteArray path = fi.absoluteFilePath().toUtf8();
        const QByteArray folder = fi.absolutePath().toUtf8();
        const XmpMeta x = readXmp(fi.absoluteFilePath());
        sqlite3_bind_text(ins, 1, path.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, folder.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 3, fi.lastModified().toSecsSinceEpoch());
        sqlite3_bind_int(ins, 4, x.rating);
        sqlite3_bind_int(ins, 5, x.label);
        sqlite3_bind_int(ins, 6, static_cast<int>(x.flag));
        const ExifInfo e = readExif(fi.absoluteFilePath());
        const QByteArray cam = e.camera.toUtf8(), expo = e.exposure.toUtf8();
        const QByteArray kw = x.keywords.join(',').toUtf8(), dev = x.develop.toUtf8();
        sqlite3_bind_int64(ins, 7, e.taken);
        sqlite3_bind_int(ins, 8, e.subsec);
        sqlite3_bind_text(ins, 9, cam.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 10, expo.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 11, kw.constData(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 12, dev.constData(), -1, SQLITE_TRANSIENT);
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
    const QByteArray sql = ("SELECT id,path,mtime,rating,label,flag,taken,subsec,camera,exposure,keywords,develop FROM photos " + where).toUtf8();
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
        p.taken = sqlite3_column_int64(st, 6);
        p.subsec = sqlite3_column_int(st, 7);
        auto text = [st](int c) { return QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(st, c))); };
        p.camera = text(8);
        p.exposure = text(9);
        p.keywords = text(10).split(',', Qt::SkipEmptyParts);
        p.develop = text(11);
        out.push_back(p);
    }
    sqlite3_finalize(st);
    return out;
}

bool Catalog::update(const Photo &p) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE photos SET rating=?,label=?,flag=?,keywords=?,develop=? WHERE id=?", -1, &st, nullptr);
    sqlite3_bind_int(st, 1, p.rating);
    sqlite3_bind_int(st, 2, p.label);
    sqlite3_bind_int(st, 3, static_cast<int>(p.flag));
    const QByteArray kw = p.keywords.join(',').toUtf8(), dev = p.develop.toUtf8();
    sqlite3_bind_text(st, 4, kw.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, dev.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 6, p.id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}
