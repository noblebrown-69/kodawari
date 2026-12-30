#pragma once
#include "develop.h"
#include "photo.h"
#include <QVector>

struct ExportProfile {
    QString name;
    int longEdge = 0;       // 0 = full size
    int quality = 90;
    QString watermark;      // empty = none
    QString nameTemplate = QStringLiteral("{name}_{profile}");   // {name} {date} {seq} {profile} (or {preset}) {rating}
    int sharpen = 0;        // output sharpening 0..100
    QString format = QStringLiteral("jpeg");      // "jpeg" or "tiff16"
    QString colour = QStringLiteral("srgb");      // "srgb" or "adobergb" (ICC embedded)
    QString wmImage = {};   // PNG watermark path (empty = none); drawn after the text watermark
    int wmPos = 8;          // 0..8: rows top/middle/bottom x columns left/centre/right
    int wmSize = 20;        // width, % of the long edge (2..80)
    int wmOpacity = 60;     // 0..100
    int boxW = 0, boxH = 0; // exact output size (cover, centre-cropped), e.g. 1080x1350; 0 = use longEdge
    bool stripGps = true;   // remove GPS location (default); copyright and camera info are kept
    bool skinSafe = true;   // screen sharpening skips skin and flat areas
};
QVector<ExportProfile> builtinProfiles();
// Built-ins with the user's saved edits (QSettings export/profile/<name>/...).
QVector<ExportProfile> exportProfiles();
void saveExportProfile(const ExportProfile &p);
QString defaultExportDir();
// Renders one photo (full RAW decode or the original image), applies its
// develop settings, resizes, watermarks, and writes an sRGB JPEG (or a 16-bit
// TIFF in sRGB / Adobe RGB) with no camera metadata (no GPS). Never overwrites: adds -2, -3... Returns the output path.
// RAW files are decoded and developed at 16 bits per channel.
QString exportPhoto(const Photo &p, const ExportProfile &profile, const QString &outDir, QString *error = nullptr, int seq = 1);
// Draws a PNG watermark (keeps its alpha) at a 3x3 grid position.
void drawImageWatermark(QImage &img, const QImage &mark, int pos, int sizePct, int opacityPct);
// Baseline uncompressed 16-bit RGB TIFF with an embedded ICC profile (no Qt plugin needed).
// From exifTiff only Artist and Copyright are written.
bool writeTiff16(const QString &path, const QImage &img, const QByteArray &icc, const QByteArray &exifTiff = {});
// The source photo's EXIF as a TIFF block, with the orientation reset (pixels are already upright) and,
// when stripGps, without the GPS block and XMP GPS tags. Empty when the source has none.
QByteArray exportExif(const QString &srcPath, bool stripGps);
// Inserts an EXIF block into a JPEG file written by Qt.
bool insertJpegExif(const QString &path, const QByteArray &tiff);
// Renders the developed photo exactly as export writes it before sharpening (for tests).
QImage renderForExport(const QImage &src, const Adjust &a, const ExportProfile &profile, quint32 seed);
// File name (no extension) from the template; unsafe characters become '_'.
QString exportBaseName(const QString &tmpl, const Photo &p, const ExportProfile &profile, int seq);
