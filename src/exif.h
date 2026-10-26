#pragma once
#include <QString>

// The few capture facts culling needs. RAWs go through LibRaw; JPEGs through a
// tiny APP1/TIFF reader (no dependency).
struct ExifInfo {
    qint64 taken = 0;      // capture time, seconds since epoch as if UTC (camera clock)
    int subsec = 0;        // hundredths, for burst ordering
    QString camera;        // "Canon EOS R5"
    QString exposure;      // "1/250 s  f/2.8  ISO 100  85 mm"
    QString lens;          // "RF24-70mm F2.8 L IS USM"
};
ExifInfo readExif(const QString &path);
