#pragma once
#include <QString>
// Headless checks: catalog, XMP round trips (incl. preserving darktable
// history), thumbnails + disk cache, filters, LibRaw on any sample RAWs.
int runSelfTest(const QString &samplesDir);
// Writes synthetic JPEGs so the app can be tried before real photos exist.
int makeSamples(const QString &dir, int count);
// Read-only benchmark: decodes previews for every file under each folder and
// prints aggregate numbers only (no file names). Writes nothing anywhere.
int runBench(const QStringList &dirs);
