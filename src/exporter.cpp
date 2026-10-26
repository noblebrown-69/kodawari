#include "exporter.h"
#include "imageio.h"
#include <QColorSpace>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>

QVector<ExportProfile> builtinProfiles() {
    QVector<ExportProfile> v{{"Web", 2048, 85, {}}, {"Client", 0, 95, {}}, {"Instagram", 1350, 90, {}}, {"Proof", 1600, 80, QStringLiteral("PROOF")}};
    v[0].sharpen = 30; v[2].sharpen = 40; v[3].sharpen = 20;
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
    img = img.convertToFormat(QImage::Format_RGB32);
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
    img.setColorSpace(QColorSpace::SRgb);
    if (!QDir().mkpath(outDir)) return fail(QStringLiteral("cannot create output folder"));
    const QString base = outDir + '/' + exportBaseName(profile.nameTemplate, p, profile, seq);
    QString out = base + ".jpg";
    for (int n = 2; QFileInfo::exists(out); ++n) out = base + '-' + QString::number(n) + ".jpg";
    if (!img.save(out, "JPEG", profile.quality)) return fail(QStringLiteral("cannot write JPEG"));
    return out;
}
