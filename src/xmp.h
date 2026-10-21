#pragma once
#include "photo.h"
#include <QStringList>

struct XmpMeta {
    int rating = 0;
    int label = NoLabel;
    Flag flag = Flag::None;
    bool found = false;
};

// Sidecars Kodawari keeps in sync:
//   IMG_0001.xmp      (Lightroom / Camera Raw / Bridge)
//   IMG_0001.CR3.xmp  (darktable)
// Rejects are xmp:Rating="-1" (understood by both). Picks have no standard
// XMP field, so they live in kodawari:Pick; Lightroom keeps picks catalog-only.
QStringList sidecarPaths(const QString &photoPath);
XmpMeta readXmp(const QString &photoPath);
XmpMeta parseXmp(const QString &xml);
// Updates existing sidecars in place (preserving darktable history, develop
// settings, keywords) or creates minimal new ones.
bool writeXmp(const QString &photoPath, const XmpMeta &m);
QString applyXmp(QString xml, const XmpMeta &m);
QString labelName(int label);
