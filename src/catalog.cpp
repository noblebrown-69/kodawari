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

Catalog::~Catalog() { if (m_db) { endBatch(); sqlite3_close(m_db); } }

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
    if (v < 2 && !exec("BEGIN;"
                "ALTER TABLE photos ADD COLUMN taken INTEGER NOT NULL DEFAULT 0;"
                "ALTER TABLE photos ADD COLUMN subsec INTEGER NOT NULL DEFAULT 0;"
                "ALTER TABLE photos ADD COLUMN camera TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN exposure TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN keywords TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN develop TEXT NOT NULL DEFAULT '';"
                "ALTER TABLE photos ADD COLUMN exif_done INTEGER NOT NULL DEFAULT 0;"
                "PRAGMA user_version = 2;"
                "COMMIT;")) return false;
    // v3 (0.3): image analysis, lens, collections, settings. exif_done is reset so lens gets read.
    if (v < 3 && !exec("BEGIN;"
                "ALTER TABLE photos ADD COLUMN phash INTEGER NOT NULL DEFAULT 0;"
                "ALTER TABLE photos ADD COLUMN sharp REAL NOT NULL DEFAULT -1;"
                "ALTER TABLE photos ADD COLUMN focusx REAL NOT NULL DEFAULT 0.5;"
                "ALTER TABLE photos ADD COLUMN focusy REAL NOT NULL DEFAULT 0.5;"
                "ALTER TABLE photos ADD COLUMN lens TEXT NOT NULL DEFAULT '';"
                "UPDATE photos SET exif_done = 0;"
                "CREATE TABLE IF NOT EXISTS collections(id INTEGER PRIMARY KEY, name TEXT NOT NULL, smart TEXT NOT NULL DEFAULT '');"
                "CREATE TABLE IF NOT EXISTS collection_items(cid INTEGER NOT NULL, pid INTEGER NOT NULL, PRIMARY KEY(cid, pid));"
                "CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
                "PRAGMA user_version = 3;"
                "COMMIT;")) return false;
    // v4 (0.6): eye check (blink suggestion).
    if (v < 4 && !exec("BEGIN;"
                "ALTER TABLE photos ADD COLUMN eyes INTEGER NOT NULL DEFAULT -1;"
                "PRAGMA user_version = 4;"
                "COMMIT;")) return false;
    return true;
}

QVector<Photo> Catalog::importFolder(const QString &dirPath) {
    const QString root = QDir(dirPath).canonicalPath();
    if (root.isEmpty()) return {};
    return commitScan(root, scanFolder(root, knownPaths(root)));
}

QSet<QString> Catalog::knownPaths(const QString &root) const {
    QSet<QString> known;
    for (const Photo &p : query("WHERE substr(path, 1, length(?1) + 1) = ?1 || '/' AND exif_done = 1", root))
        known.insert(p.path);
    return known;
}

// No database access here: safe on a worker thread. Stops early when *cancel != gen.
QVector<Catalog::ScanRec> Catalog::scanFolder(const QString &root, const QSet<QString> &known,
                                              const std::atomic<int> *cancel, int gen) {
    QVector<ScanRec> out;
    QDirIterator it(root, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        if (cancel && cancel->load() != gen) return {};
        const QFileInfo fi(it.next());
        if (!isSupportedSuffix(fi.suffix()) || fi.fileName().startsWith('.')) continue;
        if (known.contains(fi.absoluteFilePath())) continue;
        ScanRec r;
        r.path = fi.absoluteFilePath();
        r.folder = fi.absolutePath();
        r.mtime = fi.lastModified().toSecsSinceEpoch();
        const XmpMeta x = readXmp(r.path);
        r.rating = x.rating; r.label = x.label; r.flag = static_cast<int>(x.flag);
        r.keywords = x.keywords.join(','); r.develop = x.develop;
        const ExifInfo e = readExif(r.path);
        r.taken = e.taken; r.subsec = e.subsec; r.camera = e.camera; r.exposure = e.exposure; r.lens = e.lens;
        out << r;
    }
    return out;
}

QVector<Photo> Catalog::commitScan(const QString &root, const QVector<ScanRec> &recs) {
    if (!recs.isEmpty()) {
        endBatch();
        sqlite3_stmt *ins = nullptr;
        sqlite3_prepare_v2(m_db,
            "INSERT INTO photos(path,folder,mtime,rating,label,flag,taken,subsec,camera,exposure,keywords,develop,lens,exif_done)"
            " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,1)"
            " ON CONFLICT(path) DO UPDATE SET taken=?7, subsec=?8, camera=?9, exposure=?10, lens=?13, exif_done=1",
            -1, &ins, nullptr);
        exec("BEGIN");
        for (const ScanRec &r : recs) {
            const QByteArray path = r.path.toUtf8(), folder = r.folder.toUtf8(), cam = r.camera.toUtf8(),
                             expo = r.exposure.toUtf8(), kw = r.keywords.toUtf8(), dev = r.develop.toUtf8(),
                             lens = r.lens.toUtf8();
            sqlite3_bind_text(ins, 1, path.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 2, folder.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(ins, 3, r.mtime);
            sqlite3_bind_int(ins, 4, r.rating);
            sqlite3_bind_int(ins, 5, r.label);
            sqlite3_bind_int(ins, 6, r.flag);
            sqlite3_bind_int64(ins, 7, r.taken);
            sqlite3_bind_int(ins, 8, r.subsec);
            sqlite3_bind_text(ins, 9, cam.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 10, expo.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 11, kw.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 12, dev.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ins, 13, lens.constData(), -1, SQLITE_TRANSIENT);
            sqlite3_step(ins);
            sqlite3_reset(ins);
        }
        exec("COMMIT");
        sqlite3_finalize(ins);
    }
    return query("WHERE substr(path, 1, length(?1) + 1) = ?1 || '/' ORDER BY path", root);
}

QVector<Photo> Catalog::all() const { return query("ORDER BY path", {}); }

QVector<Photo> Catalog::query(const QString &where, const QString &arg) const {
    QVector<Photo> out;
    sqlite3_stmt *st = nullptr;
    const QByteArray sql = ("SELECT id,path,mtime,rating,label,flag,taken,subsec,camera,exposure,keywords,develop,lens,phash,sharp,focusx,focusy,eyes FROM photos " + where).toUtf8();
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
        p.lens = text(12);
        p.phash = quint64(sqlite3_column_int64(st, 13));
        p.sharp = float(sqlite3_column_double(st, 14));
        p.focusX = float(sqlite3_column_double(st, 15));
        p.focusY = float(sqlite3_column_double(st, 16));
        p.eyes = sqlite3_column_int(st, 17);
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

bool Catalog::setEyes(qint64 id, int eyes) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE photos SET eyes=? WHERE id=?", -1, &st, nullptr);
    sqlite3_bind_int(st, 1, eyes);
    sqlite3_bind_int64(st, 2, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

bool Catalog::setAnalysis(qint64 id, quint64 phash, float sharp, float fx, float fy) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "UPDATE photos SET phash=?,sharp=?,focusx=?,focusy=? WHERE id=?", -1, &st, nullptr);
    sqlite3_bind_int64(st, 1, qint64(phash));
    sqlite3_bind_double(st, 2, double(sharp));
    sqlite3_bind_double(st, 3, double(fx));
    sqlite3_bind_double(st, 4, double(fy));
    sqlite3_bind_int64(st, 5, id);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

QVector<Catalog::Collection> Catalog::collections() const {
    QVector<Collection> out;
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT id,name,smart FROM collections ORDER BY name", -1, &st, nullptr);
    while (sqlite3_step(st) == SQLITE_ROW)
        out.push_back({sqlite3_column_int64(st, 0), QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(st, 1))),
                       QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(st, 2)))});
    sqlite3_finalize(st);
    return out;
}

qint64 Catalog::addCollection(const QString &name, const QString &smart) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT INTO collections(name,smart) VALUES(?,?)", -1, &st, nullptr);
    const QByteArray n = name.toUtf8(), q = smart.toUtf8();
    sqlite3_bind_text(st, 1, n.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, q.constData(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok ? sqlite3_last_insert_rowid(m_db) : 0;
}

bool Catalog::removeCollection(qint64 id) {
    sqlite3_stmt *st = nullptr;
    bool ok = true;
    for (const char *sql : {"DELETE FROM collection_items WHERE cid=?", "DELETE FROM collections WHERE id=?"}) {
        sqlite3_prepare_v2(m_db, sql, -1, &st, nullptr);
        sqlite3_bind_int64(st, 1, id);
        ok = sqlite3_step(st) == SQLITE_DONE && ok;
        sqlite3_finalize(st);
    }
    return ok;
}

bool Catalog::addToCollection(qint64 cid, const QVector<qint64> &ids) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT OR IGNORE INTO collection_items(cid,pid) VALUES(?,?)", -1, &st, nullptr);
    bool ok = exec("BEGIN");
    for (qint64 id : ids) {
        sqlite3_bind_int64(st, 1, cid);
        sqlite3_bind_int64(st, 2, id);
        ok = sqlite3_step(st) == SQLITE_DONE && ok;
        sqlite3_reset(st);
    }
    sqlite3_finalize(st);
    return exec("COMMIT") && ok;
}

QVector<Photo> Catalog::collectionPhotos(qint64 cid) const {
    return query("WHERE id IN (SELECT pid FROM collection_items WHERE cid = CAST(?1 AS INTEGER)) ORDER BY path", QString::number(cid));
}

QString Catalog::setting(const QString &key, const QString &def) const {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "SELECT value FROM settings WHERE key=?", -1, &st, nullptr);
    const QByteArray k = key.toUtf8();
    sqlite3_bind_text(st, 1, k.constData(), -1, SQLITE_TRANSIENT);
    QString v = def;
    if (sqlite3_step(st) == SQLITE_ROW) v = QString::fromUtf8(reinterpret_cast<const char *>(sqlite3_column_text(st, 0)));
    sqlite3_finalize(st);
    return v;
}

void Catalog::setSetting(const QString &key, const QString &value) {
    sqlite3_stmt *st = nullptr;
    sqlite3_prepare_v2(m_db, "INSERT INTO settings(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value", -1, &st, nullptr);
    const QByteArray k = key.toUtf8(), v = value.toUtf8();
    sqlite3_bind_text(st, 1, k.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, v.constData(), -1, SQLITE_TRANSIENT);
    sqlite3_step(st);
    sqlite3_finalize(st);
}
