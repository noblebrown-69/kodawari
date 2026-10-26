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
};
Q_DECLARE_METATYPE(Photo)

bool isRawSuffix(const QString &suffix);
bool isSupportedSuffix(const QString &suffix);
