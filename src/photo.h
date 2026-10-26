// こだわり Kodawari — a lean culling app. Shared photo record.
#pragma once
#include <QString>
#include <QStringList>
#include <QMetaType>

enum class Flag : int { Reject = -1, None = 0, Pick = 1 };
// Lightroom number keys 6-9 map to Red, Yellow, Green, Blue; Purple has no key.
enum Label : int { NoLabel = 0, Red, Yellow, Green, Blue, Purple };

struct Photo {
    qint64 id = 0;
    QString path;
    qint64 mtime = 0;
    int rating = 0;   // 0..5
    int label = NoLabel;
    Flag flag = Flag::None;
    qint64 taken = 0;     // capture time (camera clock)
    int subsec = 0;
    QString camera;
    QString exposure;
    QStringList keywords;
    QString develop;      // serialised Adjust, empty = as shot
    QString lens;
    // Cheap image analysis from the thumbnail (see analysis.h); sharp < 0 = not yet.
    quint64 phash = 0;
    float sharp = -1, focusX = 0.5f, focusY = 0.5f;
    // Eye check (suggestion only): -1 not checked, 0 no usable face, 1 eyes open, 2 blink.
    int eyes = -1;
    // RAW+JPEG pairs are one frame: the RAW row carries its JPEG twin (not persisted).
    qint64 pairId = 0;
    QString pairPath;
};
Q_DECLARE_METATYPE(Photo)

bool isRawSuffix(const QString &suffix);
bool isSupportedSuffix(const QString &suffix);
