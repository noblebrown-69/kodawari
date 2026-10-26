#pragma once
#include "develop.h"
#include "photo.h"
#include <QVector>

struct ExportProfile {
    QString name;
    int longEdge = 0;       // 0 = full size
    int quality = 90;
    QString watermark;      // empty = none
};
QVector<ExportProfile> builtinProfiles();
QString defaultExportDir();
// Renders one photo (full RAW decode or the original image), applies its
// develop settings, resizes, watermarks, and writes an sRGB JPEG with no
// metadata (no GPS). Never overwrites: adds -2, -3... Returns the output path.
QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error = nullptr);
