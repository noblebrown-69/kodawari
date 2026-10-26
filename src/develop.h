#pragma once
#include <QImage>
#include <QSizeF>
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
    double smooth = 0;                                     // skin smoothing 0..100 (mid-frequency, skin hues only)
    struct CurvePt { double x, y; };                       // 0..1
    QVector<CurvePt> points;                               // point curve (2..8 points, ends included); empty = off
    // Local adjustment. Coordinates are 0..1 of the developed (cropped) frame.
    // Radial: centre (a,b), radii (c,d). Linear: full effect at (a,b), none at (c,d).
    struct Mask {
        int type = 1;                                      // 1 radial, 2 linear
        double a = .5, b = .5, c = .25, d = .3;
        double feather = 50;                               // radial only, 0..100
        bool invert = false;                               // radial: affect the outside
        double exposure = 0, shadows = 0, clarity = 0;     // EV, -100..100, -100..100
    };
    QVector<Mask> masks;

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
// 0..1 weight of a local mask at normalised point (u,v).
double maskWeight(const Adjust::Mask &m, double u, double v);
// Monotone (Fritsch-Carlson) curve through sorted points, x and y in 0..1.
double evalPointCurve(const QVector<Adjust::CurvePt> &pts, double x);
// Fits the crop to an aspect ratio (long:short, e.g. 1.25 for 4:5; 0 = free) inside
// the current crop, keeping its centre and orientation. size = frame after straighten.
void constrainCrop(Adjust &a, double ratio, QSizeF size);
// Neutral-grey white balance (sets warmth/tint) and a starting tone (exposure,
// highlights, shadows, contrast) measured on a preview. Other fields untouched.
void autoWhiteBalance(Adjust &a, const QImage &img);
void autoTone(Adjust &a, const QImage &img);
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
// Starter looks for swim and intimate portrait work (built in, never written to disk).
QVector<Preset> builtinPresets();
// Sync: copies the chosen groups of `src` onto `dst`; other settings stay.
enum SyncGroup { SyncLight = 1, SyncCurve = 2, SyncColour = 4, SyncPresence = 8, SyncCrop = 16, SyncMasks = 32, SyncAll = 63 };
Adjust syncAdjust(Adjust dst, const Adjust &src, int groups);
QVector<Preset> loadPresets();
bool savePreset(const Preset &p);
