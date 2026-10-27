#pragma once
#include <QImage>
#include <QString>

namespace imageio {
struct Preview {
    QImage image;
    QSize fullSize;   // sensor / file size, so the loupe knows if a 100% decode is needed
};
// Fast path: the JPEG embedded in a RAW (or the file itself for JPEG/PNG/TIFF),
// scaled so its long edge is <= maxEdge (0 = native size). Falls back to a
// half-size LibRaw decode when a RAW carries no usable preview.
Preview loadPreview(const QString &path, int maxEdge);
// Decoded-pixel memory budget shared by every decode (MB), and the most ever in flight.
int decodeBudgetMB();
int decodeBudgetPeakMB();
// Full-resolution LibRaw decode (camera white balance, sRGB, 8-bit).
// bits16: 16 bits per channel (Format_RGBX64) for export precision.
QImage decodeFull(const QString &path, bool halfSize = false, bool bits16 = false);
QString librawVersion();
// "Make Model" from the RAW header (empty for non-RAW or unreadable files).
QString cameraModel(const QString &path);
}
