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
    double clarity = 0, texture = 0;                       // -100..100 local contrast
    double curve[5] = {0, 0, 0, 0, 0};                     // tone curve: output offsets (-50..50) at 0,25,50,75,100%
    double angle = 0;                                      // straighten, degrees (auto-crops)
    double cropL = 0, cropT = 0, cropR = 0, cropB = 0;     // crop, percent per side (0..45)

    bool isIdentity() const;
    QString serialize() const;              // "ev=0.5;con=10" (only non-zero values)
    static Adjust parse(const QString &s);
    bool operator==(const Adjust &o) const { return serialize() == o.serialize(); }
};

// Works at 16 bits per channel internally. A 64-bit input (16-bit RAW decode)
// stays 64-bit (Format_RGBX64); 8-bit input comes back as Format_RGB32.
QImage applyAdjust(const QImage &src, const Adjust &a);
// Straighten + crop only.
QImage applyGeometry(const QImage &src, const Adjust &a);
// Output sharpening (unsharp mask, radius ~1 px), amount 0..100.
QImage sharpenOutput(const QImage &src, double amount);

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
