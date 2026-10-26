#include "exporter.h"
#include "imageio.h"
#include <QColorSpace>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <vector>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>

QVector<ExportProfile> builtinProfiles() {
    QVector<ExportProfile> v{{"Web", 2048, 85, {}}, {"Client", 0, 95, {}}, {"Instagram", 1350, 90, {}}, {"Proof", 1600, 80, QStringLiteral("PROOF")},
                             {"Print", 0, 100, {}}};
    v[0].sharpen = 30; v[2].sharpen = 40; v[3].sharpen = 20; v[4].sharpen = 25;
    v[4].format = QStringLiteral("tiff16"); v[4].colour = QStringLiteral("adobergb");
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

bool writeTiff16(const QString &path, const QImage &src, const QByteArray &icc) {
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
    const quint32 nTags = 15 + (icc.isEmpty() ? 0 : 1);
    // Layout: header (8), IFD, then out-of-line values, then the pixels.
    quint32 at = 8 + 2 + nTags * 12 + 4;
    const quint32 bpsOff = at; at += 6;
    const quint32 xresOff = at; at += 8;
    const quint32 yresOff = at; at += 8;
    const quint32 swLen = quint32(software.size() + 1);
    const quint32 swOff = at; at += swLen + (swLen & 1);
    const quint32 iccOff = at; at += quint32(icc.size()) + quint32(icc.size() & 1);
    const quint32 dataOff = at;
    QVector<Tag> tags = {
        {256, 4, 1, w}, {257, 4, 1, h}, {258, 3, 3, bpsOff}, {259, 3, 1, 1}, {262, 3, 1, 2},
        {273, 4, 1, dataOff}, {274, 3, 1, 1}, {277, 3, 1, 3}, {278, 4, 1, h}, {279, 4, 1, quint32(pixelBytes)},
        {282, 5, 1, xresOff}, {283, 5, 1, yresOff}, {284, 3, 1, 1}, {296, 3, 1, 2}, {305, 2, swLen, swOff}};
    if (!icc.isEmpty()) tags.push_back({34675, 7, quint32(icc.size()), iccOff});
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

QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error, int seq) {
    auto fail = [error](const QString &e) { if (error) *error = e; return QString(); };
    QImage img;
    if (isRawSuffix(QFileInfo(p.path).suffix())) {
        img = imageio::decodeFull(p.path, false, true);
    } else {
        QImageReader r(p.path);
        r.setAutoTransform(true);
        img = r.read();
    }
    if (img.isNull()) return fail(QStringLiteral("cannot decode"));
    // Straighten/crop at full resolution, resize, then develop the smaller
    // image: same look (local-contrast radii scale with the frame), less memory.
    Adjust adj = Adjust::parse(p.develop);
    img = applyGeometry(img, adj);
    adj.angle = adj.cropL = adj.cropT = adj.cropR = adj.cropB = 0;
    if (profile.longEdge > 0 && qMax(img.width(), img.height()) > profile.longEdge)
        img = img.scaled(profile.longEdge, profile.longEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    img = applyAdjust(img, adj);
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
        if (!writeTiff16(out, img, img.colorSpace().iccProfile())) return fail(QStringLiteral("cannot write TIFF"));
    } else if (!img.save(out, "JPEG", profile.quality)) {
        return fail(QStringLiteral("cannot write JPEG"));
    }
    return out;
}
