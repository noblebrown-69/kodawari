#include "exporter.h"
#include "imageio.h"
#include <QColorSpace>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <vector>
#include <QFileInfo>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QSaveFile>
#include <QRegularExpression>
#include <algorithm>
#include "aimask.h"

QVector<ExportProfile> builtinProfiles() {
    QVector<ExportProfile> v{{"Web", 2048, 85, {}}, {"Client", 0, 95, {}}, {"Instagram", 1350, 90, {}}, {"Proof", 1600, 80, QStringLiteral("PROOF")},
                             {"Print", 0, 100, {}}};
    v[0].sharpen = 30; v[2].sharpen = 40; v[3].sharpen = 20; v[4].sharpen = 25;
    v[4].format = QStringLiteral("tiff16"); v[4].colour = QStringLiteral("adobergb");
    auto add = [&](const char *name, int edge, int q, int sharp, int bw = 0, int bh = 0, const char *fmt = "jpeg") {
        ExportProfile e; e.name = QString::fromLatin1(name); e.longEdge = edge; e.quality = q; e.sharpen = sharp;
        e.boxW = bw; e.boxH = bh; e.format = QString::fromLatin1(fmt);
        v << e;
    };
    add("IG feed", 0, 90, 40, 1080, 1350);
    add("IG Stories", 0, 90, 40, 1080, 1920);
    add("X", 2048, 90, 35);
    add("Web 2500", 2500, 88, 35);
    add("Full JPEG", 0, 95, 20);
    add("TIFF 16-bit", 0, 100, 0, 0, 0, "tiff16");
    return v;
}

QString exportBaseName(const QString &tmpl, const Photo &p, const ExportProfile &profile, int seq) {
    QString s = tmpl.trimmed().isEmpty() ? QStringLiteral("{name}") : tmpl;
    const QString date = p.taken > 0 ? QDateTime::fromSecsSinceEpoch(p.taken, Qt::UTC).toString(QStringLiteral("yyyy-MM-dd"))
                                     : QStringLiteral("undated");
    s.replace(QLatin1String("{name}"), QFileInfo(p.path).completeBaseName());
    s.replace(QLatin1String("{date}"), date);
    s.replace(QLatin1String("{seq}"), QStringLiteral("%1").arg(seq, 4, 10, QChar('0')));
    s.replace(QLatin1String("{profile}"), profile.name.toLower());
    s.replace(QLatin1String("{preset}"), profile.name.toLower());
    s.replace(QLatin1String("{rating}"), QString::number(p.rating));
    for (QChar &c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c.unicode() < 32) c = '_';
    s = s.trimmed();
    while (s.startsWith('.')) s.remove(0, 1);
    return s.isEmpty() ? QFileInfo(p.path).completeBaseName() : s;
}

QVector<ExportProfile> exportProfiles() {
    QVector<ExportProfile> v = builtinProfiles();
    QSettings st;
    for (ExportProfile &p : v) {
        const QString k = QStringLiteral("export/profile/") + p.name + '/';
        p.longEdge = qBound(0, st.value(k + "longEdge", p.longEdge).toInt(), 20000);
        p.quality = qBound(1, st.value(k + "quality", p.quality).toInt(), 100);
        p.sharpen = qBound(0, st.value(k + "sharpen", p.sharpen).toInt(), 100);
        p.nameTemplate = st.value(k + "name", p.nameTemplate).toString();
        p.watermark = st.value(k + "watermark", p.watermark).toString();
        p.format = st.value(k + "format", p.format).toString() == QLatin1String("tiff16") ? QStringLiteral("tiff16") : QStringLiteral("jpeg");
        p.colour = st.value(k + "colour", p.colour).toString() == QLatin1String("adobergb") ? QStringLiteral("adobergb") : QStringLiteral("srgb");
        p.wmImage = st.value(k + "wmImage", p.wmImage).toString();
        p.wmPos = qBound(0, st.value(k + "wmPos", p.wmPos).toInt(), 8);
        p.wmSize = qBound(2, st.value(k + "wmSize", p.wmSize).toInt(), 80);
        p.wmOpacity = qBound(0, st.value(k + "wmOpacity", p.wmOpacity).toInt(), 100);
        p.stripGps = st.value(k + "stripGps", p.stripGps).toBool();
        p.skinSafe = st.value(k + "skinSafe", p.skinSafe).toBool();
    }
    return v;
}

void saveExportProfile(const ExportProfile &p) {
    QSettings st;
    const QString k = QStringLiteral("export/profile/") + p.name + '/';
    st.setValue(k + "longEdge", p.longEdge);
    st.setValue(k + "quality", p.quality);
    st.setValue(k + "sharpen", p.sharpen);
    st.setValue(k + "name", p.nameTemplate);
    st.setValue(k + "watermark", p.watermark);
    st.setValue(k + "format", p.format);
    st.setValue(k + "colour", p.colour);
    st.setValue(k + "wmImage", p.wmImage);
    st.setValue(k + "wmPos", p.wmPos);
    st.setValue(k + "wmSize", p.wmSize);
    st.setValue(k + "wmOpacity", p.wmOpacity);
    st.setValue(k + "stripGps", p.stripGps);
    st.setValue(k + "skinSafe", p.skinSafe);
}

void drawImageWatermark(QImage &img, const QImage &mark, int pos, int sizePct, int opacityPct) {
    if (mark.isNull() || img.isNull()) return;
    const int longEdge = qMax(img.width(), img.height());
    const int w = qMax(8, longEdge * qBound(2, sizePct, 80) / 100);
    const QImage m = mark.scaledToWidth(qMin(w, img.width()), Qt::SmoothTransformation);
    const int margin = longEdge / 40, col = qBound(0, pos, 8) % 3, row = qBound(0, pos, 8) / 3;
    const int x = col == 0 ? margin : col == 1 ? (img.width() - m.width()) / 2 : img.width() - m.width() - margin;
    const int y = row == 0 ? margin : row == 1 ? (img.height() - m.height()) / 2 : img.height() - m.height() - margin;
    QPainter painter(&img);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setOpacity(qBound(0, opacityPct, 100) / 100.0);
    painter.drawImage(QPoint(qMax(0, x), qMax(0, y)), m);
}

bool writeTiff16(const QString &path, const QImage &src, const QByteArray &icc, const QByteArray &exifTiff) {
    const QImage img = src.convertToFormat(QImage::Format_RGBX64);
    const quint32 w = quint32(img.width()), h = quint32(img.height());
    if (w == 0 || h == 0) return false;
    const quint64 pixelBytes = quint64(w) * h * 6;
    if (pixelBytes > 0xF0000000ull) return false;
    QByteArray hdr;
    auto u16 = [&hdr](quint32 v) { hdr.append(char(v & 0xff)); hdr.append(char((v >> 8) & 0xff)); };
    auto u32 = [&hdr](quint32 v) { for (int i = 0; i < 4; ++i) hdr.append(char((v >> (8 * i)) & 0xff)); };
    const QByteArray software("Kodawari " KODAWARI_VERSION);
    struct Tag { quint16 id, type; quint32 count, value; };
    struct Credit { quint16 id; QByteArray text; quint32 value = 0; };
    QVector<Credit> credits;
    // Only artist (315) and copyright (33432) are copied; GPS and all other pointers are left out.
    if (exifTiff.size() >= 8 && (exifTiff.startsWith("II") || exifTiff.startsWith("MM"))) {
        const bool le = exifTiff[0] == 'I';
        auto get = [&](qint64 o, int n) -> quint32 {
            if (o < 0 || o + n > exifTiff.size()) return 0;
            quint32 v = 0;
            for (int i = 0; i < n; ++i) v |= quint32(uchar(exifTiff[o + (le ? i : n - 1 - i)])) << (8 * i);
            return v;
        };
        const qint64 ifd = get(4, 4);
        const int n = int(get(ifd, 2));
        for (int i = 0; i < n; ++i) {
            const qint64 e = ifd + 2 + qint64(i) * 12;
            if (e + 12 > exifTiff.size()) break;
            const quint32 id = get(e, 2), count = get(e + 4, 4);
            if ((id != 315 && id != 33432) || get(e + 2, 2) != 2 || count == 0 || count > 65536) continue;
            const qint64 off = count <= 4 ? e + 8 : qint64(get(e + 8, 4));
            if (off + count > exifTiff.size()) continue;
            QByteArray text = exifTiff.mid(off, count);
            const qsizetype nul = text.indexOf('\0');
            if (nul >= 0) text.truncate(nul);
            if (text.isEmpty()) continue;
            text.append('\0');
            bool seen = false;
            for (const Credit &c : credits) seen |= c.id == id;
            if (!seen) credits.push_back({quint16(id), text});
        }
        std::sort(credits.begin(), credits.end(), [](const Credit &x, const Credit &y) { return x.id < y.id; });
    }
    const quint32 nTags = 15 + (icc.isEmpty() ? 0 : 1) + quint32(credits.size());
    // Layout: header (8), IFD, then out-of-line values, then the pixels.
    quint32 at = 8 + 2 + nTags * 12 + 4;
    const quint32 bpsOff = at; at += 6;
    const quint32 xresOff = at; at += 8;
    const quint32 yresOff = at; at += 8;
    const quint32 swLen = quint32(software.size() + 1);
    const quint32 swOff = at; at += swLen + (swLen & 1);
    const quint32 iccOff = at; at += quint32(icc.size()) + quint32(icc.size() & 1);
    for (Credit &c : credits) {
        if (c.text.size() <= 4) {
            for (int i = 0; i < c.text.size(); ++i) c.value |= quint32(uchar(c.text[i])) << (8 * i);
        } else {
            c.value = at;
            at += quint32(c.text.size()) + quint32(c.text.size() & 1);
        }
    }
    const quint32 dataOff = at;
    QVector<Tag> tags = {
        {256, 4, 1, w}, {257, 4, 1, h}, {258, 3, 3, bpsOff}, {259, 3, 1, 1}, {262, 3, 1, 2},
        {273, 4, 1, dataOff}, {274, 3, 1, 1}, {277, 3, 1, 3}, {278, 4, 1, h}, {279, 4, 1, quint32(pixelBytes)},
        {282, 5, 1, xresOff}, {283, 5, 1, yresOff}, {284, 3, 1, 1}, {296, 3, 1, 2}, {305, 2, swLen, swOff}};
    for (const Credit &c : credits) tags.push_back({c.id, 2, quint32(c.text.size()), c.value});
    if (!icc.isEmpty()) tags.push_back({34675, 7, quint32(icc.size()), iccOff});
    std::sort(tags.begin(), tags.end(), [](const Tag &x, const Tag &y) { return x.id < y.id; });
    hdr.append("II", 2); u16(42); u32(8);
    u16(nTags);
    for (const Tag &t : tags) {
        u16(t.id); u16(t.type); u32(t.count);
        if (t.type == 3 && t.count == 1) { u16(t.value); u16(0); } else u32(t.value);
    }
    u32(0);
    u16(16); u16(16); u16(16);
    u32(300); u32(1); u32(300); u32(1);
    hdr.append(software); hdr.append('\0'); if (swLen & 1) hdr.append('\0');
    hdr.append(icc); if (icc.size() & 1) hdr.append('\0');
    for (const Credit &c : credits) if (c.text.size() > 4) { hdr.append(c.text); if (c.text.size() & 1) hdr.append('\0'); }
    if (quint32(hdr.size()) != dataOff) return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(hdr) != hdr.size()) return false;
    std::vector<quint16> row(size_t(w) * 3);
    for (quint32 y = 0; y < h; ++y) {
        const auto *px = reinterpret_cast<const QRgba64 *>(img.constScanLine(int(y)));
        for (quint32 x = 0; x < w; ++x) { row[x * 3] = px[x].red(); row[x * 3 + 1] = px[x].green(); row[x * 3 + 2] = px[x].blue(); }
        if (f.write(reinterpret_cast<const char *>(row.data()), qint64(row.size() * 2)) != qint64(row.size() * 2)) return false;
    }
    return f.flush();
}

QString defaultExportDir() {
    return QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + QStringLiteral("/Kodawari Export");
}


QImage renderForExport(const QImage &src, const Adjust &a, const ExportProfile &profile, quint32 seed) {
    const QSize full = a.isIdentity() ? src.size() : developedSize(a, src.size());
    const QSize out = exportSize(full, profile.longEdge, profile.boxW, profile.boxH);
    return renderDeveloped(src, a, out, seed);
}

// The photo's own Select Skin mask, computed on the exported image (same content), or null for the skin-hue weight.
static const std::vector<float> *skinExportMask(const QImage &out, const Adjust &a) {
    static thread_local std::vector<float> map;
    bool has = false;
    for (const Adjust::Mask &m : a.masks)
        if (m.type == 4 && m.ai == 3) has = true;
    if (!has || !aimask::available() || !aimask::modelPresent(3)) return nullptr;
    map = aimask::segment(3, out, out.width(), out.height());
    if (map.size() != size_t(out.width()) * size_t(out.height())) return nullptr;
    return &map;
}

QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error, int seq) {
    auto fail = [error](const QString &e) { if (error) *error = e; return QString(); };
    QImage img;
    if (isRawSuffix(QFileInfo(p.path).suffix())) {
        img = imageio::decodeFull(p.path, false, true);
    } else {
        img = imageio::loadPreview(p.path, 0).image;   // full size; also WebP by content
    }
    if (img.isNull()) return fail(QStringLiteral("cannot decode"));
    // Same pipeline as the loupe: spots and masks in original-image coordinates, then
    // orientation, straighten and crop, then tone and effects. Developed at the output
    // size when smaller, so local-contrast radii scale with the frame as before.
    const Adjust adj = Adjust::parse(p.develop);
    img = renderForExport(img, adj, profile, photoSeed(p.path));
    if (profile.skinSafe && profile.sharpen > 0)
        img = sharpenOutputMasked(img, profile.sharpen, skinExportMask(img, adj));
    else
        img = sharpenOutput(img, profile.sharpen);
    const bool tiff = profile.format == QLatin1String("tiff16");
    img = img.convertToFormat(tiff ? QImage::Format_RGBX64 : QImage::Format_RGB32);
    if (!profile.watermark.isEmpty()) {
        QPainter painter(&img);
        painter.setRenderHint(QPainter::Antialiasing);
        QFont f;
        f.setPixelSize(qMax(14, img.height() / 28));
        f.setLetterSpacing(QFont::PercentageSpacing, 115);
        painter.setFont(f);
        const QRect r = img.rect().adjusted(0, 0, -img.height() / 40, -img.height() / 40);
        painter.setPen(QColor(0, 0, 0, 90));
        painter.drawText(r.translated(2, 2), Qt::AlignRight | Qt::AlignBottom, profile.watermark);
        painter.setPen(QColor(255, 255, 255, 150));
        painter.drawText(r, Qt::AlignRight | Qt::AlignBottom, profile.watermark);
    }
    if (!profile.wmImage.isEmpty()) {
        const QImage mark(profile.wmImage);
        if (mark.isNull()) return fail(QStringLiteral("cannot read watermark PNG"));
        drawImageWatermark(img, mark, profile.wmPos, profile.wmSize, profile.wmOpacity);
    }
    img.setColorSpace(QColorSpace::SRgb);
    if (profile.colour == QLatin1String("adobergb")) img.convertToColorSpace(QColorSpace(QColorSpace::AdobeRgb));
    if (!QDir().mkpath(outDir)) return fail(QStringLiteral("cannot create output folder"));
    const QString base = outDir + '/' + exportBaseName(profile.nameTemplate, p, profile, seq);
    const QString ext = tiff ? QStringLiteral(".tif") : QStringLiteral(".jpg");
    QString out = base + ext;
    for (int n = 2; QFileInfo::exists(out); ++n) out = base + '-' + QString::number(n) + ext;
    if (tiff) {
        if (!writeTiff16(out, img, img.colorSpace().iccProfile(), exportExif(p.path, profile.stripGps))) return fail(QStringLiteral("cannot write TIFF"));
    } else {
        if (!img.save(out, "JPEG", profile.quality)) return fail(QStringLiteral("cannot write JPEG"));
        insertJpegExif(out, exportExif(p.path, profile.stripGps));
    }
    return out;
}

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
QByteArray writeTiffBlock(bool le, QVector<Entry> ifd0, const QVector<Entry> &exif, const QVector<Entry> &gpsIn = {}) {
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
    QVector<Entry> gp = gpsIn;
    std::sort(gp.begin(), gp.end(), byTag);
    if (!gp.isEmpty()) {
        bool has = false;
        for (Entry &e : ifd0) if (e.tag == 0x8825) { has = true; e.type = 4; e.count = 1; e.data = QByteArray(4, '\0'); }
        if (!has) ifd0 << Entry{0x8825, 4, 1, QByteArray(4, '\0')};
        std::sort(ifd0.begin(), ifd0.end(), byTag);
    } else {
        for (qsizetype i = ifd0.size() - 1; i >= 0; --i) if (ifd0[i].tag == 0x8825) ifd0.removeAt(i);   // never leave a dangling pointer
    }
    QByteArray out;
    out.append(le ? "II" : "MM", 2); put16(out, 42, le); put32(out, 8, le);
    const quint32 ifd0Off = 8;
    const quint32 exifOff = ifd0Off + 2 + quint32(ifd0.size()) * 12 + 4;
    const quint32 gpsOff = exifOff + (ex.isEmpty() ? 0 : 2 + quint32(ex.size()) * 12 + 4);
    quint32 dataOff = gpsOff + (gp.isEmpty() ? 0 : 2 + quint32(gp.size()) * 12 + 4);
    QByteArray data;
    auto writeIfd = [&](const QVector<Entry> &v, bool isIfd0) {
        put16(out, quint16(v.size()), le);
        for (const Entry &e : v) {
            put16(out, e.tag, le); put16(out, e.type, le); put32(out, e.count, le);
            if (isIfd0 && e.tag == 0x8769) { put32(out, exifOff, le); continue; }
            if (isIfd0 && e.tag == 0x8825) { put32(out, gpsOff, le); continue; }
            if (e.data.size() <= 4) { QByteArray d = e.data; while (d.size() < 4) d.append('\0'); out.append(d); }
            else { put32(out, dataOff + quint32(data.size()), le); data.append(e.data); if (data.size() & 1) data.append('\0'); }
        }
        put32(out, 0, le);
    };
    writeIfd(ifd0, true);
    if (!ex.isEmpty()) writeIfd(ex, false);
    if (!gp.isEmpty()) writeIfd(gp, false);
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
    QVector<Entry> keep, gps;
    for (const Entry &e : ifd0) {
        if (e.tag == 0x8825 && !stripGps) gps = readIfd(r, entryLong(e, le), nullptr);   // keep GPS only when asked
        if (e.tag == 0x8769) { exif = readIfd(r, entryLong(e, le), nullptr); continue; }
        if (e.tag == 0x8825 && stripGps) continue;          // GPS IFD pointer
        if (e.tag == 0x0112) { Entry o = e; o.type = 3; o.count = 1; o.data.clear(); put16(o.data, 1, le); keep << o; continue; }
        if (e.tag == 0x02BC && stripGps) { Entry x = e; x.data = stripXmpGps(x.data); keep << x; continue; }
        keep << e;
    }
    QVector<Entry> exKeep;
    for (const Entry &e : exif) {
        if (e.tag == 0x927C) continue;                      // maker notes: vendor offsets break when rewritten, and may hold GPS
        exKeep << e;
    }
    return writeTiffBlock(le, keep, exKeep, gps);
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
