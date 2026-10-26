#pragma once
#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

// Basic, fast develop adjustments applied to 8-bit sRGB (previews and export).
// Slider ranges follow Lightroom: exposure in EV (-5..5), the rest -100..100.
// The skin sliders act only on skin hues (orange, ~25 deg), the way Lightroom's
// HSL Orange is used for swim and boudoir work; vibrance spares skin too.
struct Adjust {
    double exposure = 0, contrast = 0, highlights = 0, shadows = 0;
    double warmth = 0, tint = 0, saturation = 0, vibrance = 0;
    double skinSat = 0, skinLum = 0;

    bool isIdentity() const;
    QString serialize() const;              // "ev=0.5;con=10" (only non-zero values)
    static Adjust parse(const QString &s);
    bool operator==(const Adjust &o) const { return serialize() == o.serialize(); }
};

QImage applyAdjust(const QImage &src, const Adjust &a);

struct Preset {
    QString name;
    Adjust adjust;
    QStringList unmapped;   // Camera Raw settings we could not translate
};
// Reads a Lightroom / Camera Raw .xmp preset (crs: namespace).
Preset importAcrPreset(const QString &xmpPath);
Preset parseAcrPreset(const QString &xml, const QString &fallbackName);
QString presetDir();
QVector<Preset> loadPresets();
bool savePreset(const Preset &p);
