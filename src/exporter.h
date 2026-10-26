#pragma once
#include "develop.h"
#include "photo.h"
#include <QVector>

struct ExportProfile {
    QString name;
    int longEdge = 0;       // 0 = full size
    int quality = 90;
    QString watermark;      // empty = none
    QString nameTemplate = QStringLiteral("{name}_{profile}");   // {name} {date} {seq} {profile} {rating}
    int sharpen = 0;        // output sharpening 0..100
};
QVector<ExportProfile> builtinProfiles();
// Built-ins with the user's saved edits (QSettings export/profile/<name>/...).
QVector<ExportProfile> exportProfiles();
void saveExportProfile(const ExportProfile &p);
QString defaultExportDir();
// Renders one photo (full RAW decode or the original image), applies its
// develop settings, resizes, watermarks, and writes an sRGB JPEG with no
// metadata (no GPS). Never overwrites: adds -2, -3... Returns the output path.
// RAW files are decoded and developed at 16 bits per channel.
QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error = nullptr, int seq = 1);
// File name (no extension) from the template; unsafe characters become '_'.
QString exportBaseName(const QString &tmpl, const Photo &p, const ExportProfile &profile, int seq);
