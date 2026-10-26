#include "exporter.h"
#include "imageio.h"
#include <QColorSpace>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QStandardPaths>

QVector<ExportProfile> builtinProfiles() {
    return {{"Web", 2048, 85, {}}, {"Client", 0, 95, {}}, {"Instagram", 1350, 90, {}}, {"Proof", 1600, 80, QStringLiteral("PROOF")}};
}

QString defaultExportDir() {
    return QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + QStringLiteral("/Kodawari Export");
}

QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error) {
    auto fail = [error](const QString &e) { if (error) *error = e; return QString(); };
    QImage img;
    if (isRawSuffix(QFileInfo(p.path).suffix())) {
        img = imageio::decodeFull(p.path);
    } else {
        QImageReader r(p.path);
        r.setAutoTransform(true);
        img = r.read();
    }
    if (img.isNull()) return fail(QStringLiteral("cannot decode"));
    img = applyAdjust(img, Adjust::parse(p.develop));
    if (profile.longEdge > 0 && qMax(img.width(), img.height()) > profile.longEdge)
        img = img.scaled(profile.longEdge, profile.longEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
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
    const QString base = outDir + '/' + QFileInfo(p.path).completeBaseName() + '_' + profile.name.toLower();
    QString out = base + ".jpg";
    for (int n = 2; QFileInfo::exists(out); ++n) out = base + '-' + QString::number(n) + ".jpg";
    if (!img.save(out, "JPEG", profile.quality)) return fail(QStringLiteral("cannot write JPEG"));
    return out;
}
