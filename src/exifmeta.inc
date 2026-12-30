
// ---- Metadata for export: keep the camera EXIF and copyright, drop GPS by default ----
namespace {
struct Rd {
    const QByteArray &b; bool le;
    quint16 u16(qsizetype o) const { if (o < 0 || o + 2 > b.size()) return 0; const auto *d = (const uchar *)b.constData() + o; return le ? quint16(d[0] | d[1] << 8) : quint16(d[1] | d[0] << 8); }
    quint32 u32(qsizetype o) const { if (o < 0 || o + 4 > b.size()) return 0; const auto *d = (const uchar *)b.constData() + o; return le ? quint32(d[0] | d[1] << 8 | d[2] << 16 | quint32(d[3]) << 24) : quint32(d[3] | d[2] << 8 | d[1] << 16 | quint32(d[0]) << 24); }
};
void put16(QByteArray &b, quint16 v, bool le) { if (le) { b.append(char(v & 0xff)); b.append(char(v >> 8)); } else { b.append(char(v >> 8)); b.append(char(v & 0xff)); } }
void put32(QByteArray &b, quint32 v, bool le) { if (le) { for (int i = 0; i < 4; ++i) b.append(char((v >> (8 * i)) & 0xff)); } else { for (int i = 3; i >= 0; --i) b.append(char((v >> (8 * i)) & 0xff)); } }
int typeSize(int t) { switch (t) { case 1: case 2: case 6: case 7: return 1; case 3: case 8: return 2; case 4: case 9: case 11: return 4; case 5: case 10: case 12: return 8; } return 0; }

struct Entry { quint16 tag, type; quint32 count; QByteArray data; };
QVector<Entry> readIfd(const Rd &r, quint32 off, quint32 *next) {
    QVector<Entry> out;
    if (off == 0 || off + 2 > quint32(r.b.size())) return out;
    const int n = r.u16(off);
    for (int i = 0; i < n; ++i) {
        const qsizetype e = qsizetype(off) + 2 + i * 12;
        if (e + 12 > r.b.size()) break;
        Entry en{r.u16(e), r.u16(e + 2), r.u32(e + 4), {}};
        const quint64 bytes = quint64(typeSize(en.type)) * en.count;
        if (bytes == 0 || bytes > quint64(r.b.size())) continue;
        const qsizetype at = bytes <= 4 ? e + 8 : qsizetype(r.u32(e + 8));
        if (at < 0 || at + qsizetype(bytes) > r.b.size()) continue;
        en.data = r.b.mid(at, qsizetype(bytes));
        out << en;
    }
    if (next) *next = (off + 2 + quint32(n) * 12 + 4 <= quint32(r.b.size())) ? r.u32(off + 2 + quint32(n) * 12) : 0;
    return out;
}
quint32 entryLong(const Entry &e, bool le) {
    Rd r{e.data, le};
    return e.type == 3 ? r.u16(0) : r.u32(0);
}
// Serialises IFD0 (+Exif IFD) into a TIFF block.
QByteArray writeTiffBlock(bool le, QVector<Entry> ifd0, const QVector<Entry> &exif) {
    auto byTag = [](const Entry &a, const Entry &b) { return a.tag < b.tag; };
    std::sort(ifd0.begin(), ifd0.end(), byTag);
    QVector<Entry> ex = exif;
    std::sort(ex.begin(), ex.end(), byTag);
    if (!ex.isEmpty()) {
        bool has = false;
        for (Entry &e : ifd0) if (e.tag == 0x8769) { has = true; e.type = 4; e.count = 1; e.data = QByteArray(4, '\0'); }
        if (!has) ifd0 << Entry{0x8769, 4, 1, QByteArray(4, '\0')};
        std::sort(ifd0.begin(), ifd0.end(), byTag);
    }
    QByteArray out;
    out.append(le ? "II" : "MM", 2); put16(out, 42, le); put32(out, 8, le);
    const quint32 ifd0Off = 8;
    const quint32 exifOff = ifd0Off + 2 + quint32(ifd0.size()) * 12 + 4;
    quint32 dataOff = exifOff + (ex.isEmpty() ? 0 : 2 + quint32(ex.size()) * 12 + 4);
    QByteArray data;
    auto writeIfd = [&](const QVector<Entry> &v, bool isIfd0) {
        put16(out, quint16(v.size()), le);
        for (const Entry &e : v) {
            put16(out, e.tag, le); put16(out, e.type, le); put32(out, e.count, le);
            if (isIfd0 && e.tag == 0x8769) { put32(out, exifOff, le); continue; }
            if (e.data.size() <= 4) { QByteArray d = e.data; while (d.size() < 4) d.append('\0'); out.append(d); }
            else { put32(out, dataOff + quint32(data.size()), le); data.append(e.data); if (data.size() & 1) data.append('\0'); }
        }
        put32(out, 0, le);
    };
    writeIfd(ifd0, true);
    if (!ex.isEmpty()) writeIfd(ex, false);
    out.append(data);
    return out;
}
QByteArray stripXmpGps(QByteArray x) {
    // Remove exif:GPS* attributes and elements.
    static const QRegularExpression attr(QStringLiteral("\\s+exif:GPS[A-Za-z]*\\s*=\\s*\"[^\"]*\""));
    static const QRegularExpression elem(QStringLiteral("<exif:GPS[A-Za-z]*[^>]*>[^<]*</exif:GPS[A-Za-z]*>"));
    QString s = QString::fromUtf8(x);
    s.remove(attr); s.remove(elem);
    return s.toUtf8();
}
}

QByteArray exportExif(const QString &srcPath, bool stripGps) {
    QFile f(srcPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray all = f.read(4 * 1024 * 1024);
    QByteArray tiff;
    if (all.size() > 4 && uchar(all[0]) == 0xFF && uchar(all[1]) == 0xD8) {
        qsizetype o = 2;
        while (o + 4 <= all.size() && uchar(all[o]) == 0xFF) {
            const int marker = uchar(all[o + 1]);
            const qsizetype len = uchar(all[o + 2]) << 8 | uchar(all[o + 3]);
            if (marker == 0xE1 && all.mid(o + 4, 6) == QByteArray("Exif\0\0", 6)) { tiff = all.mid(o + 10, len - 8); break; }
            if (marker == 0xDA) break;
            o += 2 + len;
        }
    }
    if (tiff.size() < 8) return {};
    const bool le = tiff[0] == 'I';
    Rd r{tiff, le};
    quint32 next = 0;
    QVector<Entry> ifd0 = readIfd(r, r.u32(4), &next);
    if (ifd0.isEmpty()) return {};
    QVector<Entry> exif;
    QVector<Entry> keep;
    for (const Entry &e : ifd0) {
        if (e.tag == 0x8769) { exif = readIfd(r, entryLong(e, le), nullptr); continue; }
        if (e.tag == 0x8825 && stripGps) continue;          // GPS IFD pointer
        if (e.tag == 0x0112) { Entry o = e; o.type = 3; o.count = 1; o.data = QByteArray(4, '\0'); put16(o.data, 1, le); o.data.resize(2); keep << o; continue; }
        if (e.tag == 0x02BC && stripGps) { Entry x = e; x.data = stripXmpGps(x.data); keep << x; continue; }
        keep << e;
    }
    QVector<Entry> exKeep;
    for (const Entry &e : exif) {
        if (e.tag == 0x927C) continue;                      // maker notes: vendor offsets break when rewritten, and may hold GPS
        exKeep << e;
    }
    return writeTiffBlock(le, keep, exKeep);
}

bool insertJpegExif(const QString &path, const QByteArray &tiff) {
    if (tiff.isEmpty() || tiff.size() + 8 > 65533) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QByteArray jpg = f.readAll();
    f.close();
    if (jpg.size() < 4 || uchar(jpg[0]) != 0xFF || uchar(jpg[1]) != 0xD8) return false;
    QByteArray seg;
    seg.append('\xFF'); seg.append('\xE1');
    const int len = tiff.size() + 8;
    seg.append(char(len >> 8)); seg.append(char(len & 0xff));
    seg.append(QByteArray("Exif\0\0", 6));
    seg.append(tiff);
    // After SOI, and after a JFIF APP0 if present.
    qsizetype at = 2;
    if (jpg.size() > 6 && uchar(jpg[2]) == 0xFF && uchar(jpg[3]) == 0xE0) at = 4 + (uchar(jpg[4]) << 8 | uchar(jpg[5]));
    jpg.insert(at, seg);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(jpg) != jpg.size()) return false;
    return out.commit();
}
