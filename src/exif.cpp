#include "exif.h"
#include "photo.h"
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <libraw/libraw.h>
#include <cmath>
#include <memory>

static QString formatExposure(double shutter, double aperture, int iso, double focal) {
    QStringList parts;
    if (shutter > 0) parts << (shutter >= 0.3 ? QString::number(shutter, 'g', 2) + " s"
                                             : "1/" + QString::number(std::lround(1.0 / shutter)) + " s");
    if (aperture > 0) parts << "f/" + QString::number(aperture, 'g', 2);
    if (iso > 0) parts << "ISO " + QString::number(iso);
    if (focal > 0) parts << QString::number(std::lround(focal)) + " mm";
    return parts.join(QStringLiteral("  "));
}

static qint64 parseExifTime(const QByteArray &s) {
    const QDateTime t = QDateTime::fromString(QString::fromLatin1(s.left(19)), QStringLiteral("yyyy:MM:dd HH:mm:ss"));
    if (!t.isValid()) return 0;
    return QDateTime(t.date(), t.time(), Qt::UTC).toSecsSinceEpoch();
}

namespace {
struct Tiff {
    const uchar *d;
    qsizetype n;
    bool le;
    quint32 u16(qsizetype o) const { return o + 2 > n ? 0 : le ? d[o] | d[o + 1] << 8 : d[o] << 8 | d[o + 1]; }
    quint32 u32(qsizetype o) const {
        if (o + 4 > n) return 0;
        return le ? quint32(d[o]) | quint32(d[o + 1]) << 8 | quint32(d[o + 2]) << 16 | quint32(d[o + 3]) << 24
                  : quint32(d[o]) << 24 | quint32(d[o + 1]) << 16 | quint32(d[o + 2]) << 8 | quint32(d[o + 3]);
    }
    double rational(qsizetype o) const { const quint32 den = u32(o + 4); return den ? double(u32(o)) / den : 0; }
};
}

static void readIfd(const Tiff &t, quint32 ifd, ExifInfo &e, double &sh, double &ap, int &iso, double &fl,
                    QByteArray &make, QByteArray &model, int depth) {
    if (depth > 2 || ifd + 2 > t.n) return;
    const quint32 count = t.u16(ifd);
    for (quint32 i = 0; i < count && i < 512; ++i) {
        const qsizetype en = ifd + 2 + qsizetype(i) * 12;
        const quint32 tag = t.u16(en), type = t.u16(en + 2), cnt = t.u32(en + 4);
        const quint32 val = t.u32(en + 8);
        auto ascii = [&] {
            const qsizetype off = cnt <= 4 ? en + 8 : qsizetype(val);
            if (off + cnt > t.n) return QByteArray();
            return QByteArray(reinterpret_cast<const char *>(t.d + off), int(cnt)).split('\0').value(0).trimmed();
        };
        switch (tag) {
        case 0x010F: make = ascii(); break;
        case 0x0110: model = ascii(); break;
        case 0x8769: readIfd(t, val, e, sh, ap, iso, fl, make, model, depth + 1); break;   // Exif IFD
        case 0x9003: e.taken = parseExifTime(ascii()); break;
        case 0x9291: e.subsec = ascii().left(2).toInt(); break;
        case 0x829A: sh = t.rational(val); break;
        case 0x829D: ap = t.rational(val); break;
        case 0x8827: iso = int(type == 3 ? t.u16(en + 8) : val); break;
        case 0x920A: fl = t.rational(val); break;
        case 0xA434: e.lens = QString::fromLatin1(ascii()).trimmed(); break;
        default: break;
        }
    }
}

static ExifInfo readJpegExif(const QString &path) {
    ExifInfo e;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return e;
    const QByteArray head = f.read(128 * 1024);
    const auto *d = reinterpret_cast<const uchar *>(head.constData());
    if (head.size() < 4 || d[0] != 0xFF || d[1] != 0xD8) return e;
    qsizetype o = 2;
    while (o + 4 < head.size() && d[o] == 0xFF) {
        const int marker = d[o + 1];
        const qsizetype len = d[o + 2] << 8 | d[o + 3];
        if (marker == 0xE1 && head.mid(o + 4, 6) == QByteArray("Exif\0\0", 6)) {
            const qsizetype base = o + 10;
            Tiff t{d + base, qMin(len - 8, head.size() - base), d[base] == 'I'};
            double sh = 0, ap = 0, fl = 0; int iso = 0;
            QByteArray make, model;
            readIfd(t, t.u32(4), e, sh, ap, iso, fl, make, model, 0);
            e.camera = QString::fromLatin1(model.startsWith(make) ? model : make + ' ' + model).trimmed();
            e.exposure = formatExposure(sh, ap, iso, fl);
            return e;
        }
        if (marker == 0xDA) break;
        o += 2 + len;
    }
    return e;
}

ExifInfo readExif(const QString &path) {
    if (!isRawSuffix(QFileInfo(path).suffix())) return readJpegExif(path);
    ExifInfo e;
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return e;
    const auto &id = raw->imgdata.idata;
    const auto &o = raw->imgdata.other;
    e.camera = QString::fromLatin1(id.normalized_make) + ' ' + QString::fromLatin1(id.normalized_model);
    // LibRaw's timestamp is mktime() of the camera clock; undo the local offset.
    const QDateTime local = QDateTime::fromSecsSinceEpoch(o.timestamp);
    e.taken = QDateTime(local.date(), local.time(), Qt::UTC).toSecsSinceEpoch();
    e.exposure = formatExposure(o.shutter, o.aperture, int(o.iso_speed), o.focal_len);
    e.lens = QString::fromLatin1(raw->imgdata.lens.Lens).trimmed();
    if (e.lens.isEmpty()) e.lens = QString::fromLatin1(raw->imgdata.lens.makernotes.Lens).trimmed();
    return e;
}
