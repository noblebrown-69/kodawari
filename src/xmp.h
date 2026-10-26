#pragma once
#include "photo.h"
#include <QStringList>

struct XmpMeta {
    int rating = 0;
    int label = NoLabel;
    Flag flag = Flag::None;
    QStringList keywords;   // dc:subject
    QString develop;        // kodawari:Develop (serialised Adjust)
    bool found = false;
};

// Where sidecars live.
//   Subfolder (default): <photo folder>/.kodawari/NAME.EXT.xmp, so photo folders stay clean.
//   Beside: NAME.xmp + NAME.EXT.xmp next to the photo (what Lightroom and darktable expect).
//   Mirror: <root>/<absolute photo dir>/..., nothing written near the photos.
//   Off: catalog only.
// Reads always try the active location, then the subfolder, then sidecars beside
// the photo (Lightroom/darktable files are imported, never modified unless mode is Beside).
inline constexpr const char *kSidecarDir = ".kodawari";
enum class SidecarMode { Subfolder, Beside, Mirror, Off };
struct SidecarPolicy {
    SidecarMode mode = SidecarMode::Subfolder;
    QString mirrorRoot;
};
void setSidecarPolicy(const SidecarPolicy &p);
SidecarPolicy sidecarPolicy();
QString sidecarModeName(SidecarMode m);
SidecarMode sidecarModeFromName(const QString &s);

// Sidecars Kodawari keeps in sync:
//   IMG_0001.xmp      (Lightroom / Camera Raw / Bridge)
//   IMG_0001.CR3.xmp  (darktable)
// Rejects are xmp:Rating="-1" (understood by both). Picks have no standard
// XMP field, so they live in kodawari:Pick; Lightroom keeps picks catalog-only.
QStringList sidecarPaths(const QString &photoPath);          // beside the photo
QString subfolderSidecarPath(const QString &photoPath);      // <dir>/.kodawari/NAME.EXT.xmp
// Copies the current metadata into NAME.xmp + NAME.EXT.xmp beside the photo
// (Lightroom compatibility on demand). Never touches the photo itself.
bool writeSidecarsBeside(const QString &photoPath, const XmpMeta &m);
QStringList sidecarWritePaths(const QString &photoPath);     // per policy
QStringList sidecarReadPaths(const QString &photoPath);      // policy first, then beside
XmpMeta readXmp(const QString &photoPath);
XmpMeta parseXmp(const QString &xml);
// Updates existing sidecars in place (preserving darktable history, develop
// settings, keywords) or creates minimal new ones.
bool writeXmp(const QString &photoPath, const XmpMeta &m);
QString applyXmp(QString xml, const XmpMeta &m);
QString labelName(int label);
