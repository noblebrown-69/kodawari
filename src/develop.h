#pragma once
#include <QImage>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QPointF>
#include <vector>

// Serialized AI mask kinds; the numeric values are part of the saved develop format.
enum class AiMaskKind { None = 0, Subject = 1, Person = 2, Skin = 3, Background = 4, ClickSelect = 5, Remove = 6 };
constexpr int aiCode(AiMaskKind k) { return static_cast<int>(k); }
constexpr bool isAi(int value, AiMaskKind k) { return static_cast<AiMaskKind>(value) == k; }

// Basic, fast develop adjustments computed at 16 bits per channel (previews and export).
// A 64-bit input stays Format_RGBX64; an 8-bit input is converted back to Format_RGB32.
// Slider ranges follow Lightroom: exposure in EV (-5..5), the rest -100..100.
// The skin sliders act only on skin hues (orange, ~25 deg), the way Lightroom's
// HSL Orange is used for swim and boudoir work; vibrance spares skin too.
// Every adjustment slider, stored once: the global edit and each mask both hold one of these.
struct LocalAdjust {
    double exposure = 0, contrast = 0, highlights = 0, shadows = 0;
    double warmth = 0, tint = 0, saturation = 0, vibrance = 0;
    double skinSat = 0, skinLum = 0;
    double clarity = 0, texture = 0;                       // -100..100 local contrast
    double smooth = 0;                                     // face skin smoothing 0..100 (mid-frequency, skin hues only)
    double bodySmooth = 50;                               // body skin smoothing, % of the face amount; default 50 meets the gate-region fine floors
    double sharpen = 0, blur = 0;                          // 0..100: sharpening, blur
    double whites = 0, blacks = 0;                         // -100..100, the ends of the tone range
    double dehaze = 0;                                     // -100..100 (dark-channel-lite)
    double hslHue[8] = {}, hslSat[8] = {}, hslLum[8] = {}; // Red Orange Yellow Green Aqua Blue Purple Magenta, -100..100

    QStringList write(bool legacyMaskSlots = false) const; // key=value for non-default values
    bool read(const QString &key, const QString &value);   // true if key belongs to LocalAdjust
    void scale(double k, double smoothMax = 100);          // preset Amount
    bool hasTone() const;
};

struct Adjust {
    LocalAdjust local;
    double curve[5] = {0, 0, 0, 0, 0};                     // tone curve: output offsets (-50..50) at 0,25,50,75,100%
    double angle = 0;                                      // straighten, degrees (auto-crops)
    double cropL = 0, cropT = 0, cropR = 0, cropB = 0;     // crop, percent per side (0..45)
    double grain = 0, vignette = 0;                        // film grain 0..100; vignette -100..100 (+ darkens edges)
    double splitSh = 0, splitHi = 0;                       // split toning -100..100: + warm/orange, - cool/teal (shadows, highlights)
    struct CurvePt { double x, y; };                       // 0..1
    QVector<CurvePt> points;                               // point curve (2..8 points, ends included); empty = off
    // Local adjustment. Coordinates are 0..1 of the original image (src = true, 0.6+), or of the
    // developed (cropped) frame for masks saved before 0.6 (src = false; see migrateMasks).
    // Radial: centre (a,b), radii (c,d). Linear: full effect at (a,b), none at (c,d).
    // Brush: dabs in paint order (erase dabs remove weight); weight capped by density.
    struct Dab { double x, y, r, flow, feather; bool erase; };   // r: fraction of the short edge; flow, feather 0..100
    struct Mask {
        LocalAdjust local;
        int type = 1;                                      // 1 radial, 2 linear, 3 brush, 4 AI (kind in `ai`)
        double a = .5, b = .5, c = .25, d = .3;
        double feather = 50;                               // radial only, 0..100
        bool invert = false;                               // affect the outside / everything not painted
        double density = 100;                              // brush/AI: maximum weight 0..100
        bool autoMask = false;                             // brush: edge-aware (only colours like the dab centre)
        QVector<Dab> dabs;                                 // brush strokes; on AI masks, refine add/subtract strokes
        int ai = 0;                                        // 1 subject, 2 person, 3 skin, 4 background
        bool src = true;                                   // coordinates relative to the original image
    };
    QVector<Mask> masks;
    // Spot heal / clone, in 0..1 coordinates of the original (unstraightened, uncropped) image.
    // r: fraction of the short edge. Source (sx,sy) is stored, so results are repeatable.
    struct Spot { double x, y, r, sx, sy, feather = 50, opacity = 100; bool clone = false; };
    QVector<Spot> spots;
    // 0.8: orientation before straighten. Quarter turns clockwise (0..3), then mirror left-right / top-bottom.
    int rot90 = 0;
    bool flipH = false, flipV = false;
    // 0.8 effects. Defaults reproduce 0.7 exactly, so old develop strings and presets look the same.
    double vigMid = 50;        // vignette midpoint 0..100 (where the darkening starts)
    double vigRound = 0;       // vignette roundness -100..100 (+ round, - follows the frame toward a rectangle)
    double vigFeather = 50;    // vignette feather 0..100
    double vigHilite = 0;      // highlight priority 0..100 (keeps bright edges from going grey)
    double grainSize = 25;     // grain size 0..100 (25 = 0.7 size)
    double grainRough = 50;    // grain roughness 0..100 (mix of fine and coarse grain)
    double splitShHue = -1, splitHiHue = -1;   // split tone hues 0..360; -1 = 0.7 warm/cool by the sign of splitSh/splitHi
    double splitBal = 0;       // split tone balance -100..100 (+ favours the highlight tone)
    quint32 seed = 0;          // grain seed, set per photo by the renderer (not stored)

    // 0.8.1 colour. Defaults leave 0.8.0 results unchanged.
    bool bw = false;                       // black and white, using the B&W mixer
    double bwMix[8] = {};                  // B&W mixer, -100..100 per colour
    double cgHue[3] = {}, cgSat[3] = {};   // colour grading wheels: shadows, midtones, highlights (hue 0..360, sat 0..100)
    double cgLum[3] = {};                  // grading luminance -100..100
    double cgBlend = 50, cgBalance = 0;    // grading blending 0..100, balance -100..100
    // 0.8.3 .cube LUT + Amount + source fingerprint.
    QString lut;                           // .cube filename in lutDir() or absolute path
    double lutAmount = 100;                // 0..100% blend of the LUT
    QString lutHash;                       // SHA-256 hex fingerprint of the source .cube file

    // 0.8.4 depth-aware background lens blur.
    double lensBlur = 0;                   // 0..100 (default 0; button sets 35; max ~f/1.4)
    double lensFocus = -1;                 // -1 = auto at subject median depth; 0..100 manual depth %
    double lensFocusX = -1, lensFocusY = -1; // 0..1 click-to-focus point (-1 = unused)
    double lensBokeh = 25;                 // 0..100 specular highlight boost for bokeh discs

    bool isIdentity() const;
    QString serialize() const;              // "ev=0.5;con=10" (only non-zero values)
    static Adjust parse(const QString &s);
    bool operator==(const Adjust &o) const { return serialize() == o.serialize(); }
};

// Works at 16 bits per channel internally. A 64-bit input (16-bit RAW decode)
// stays 64-bit (Format_RGBX64); 8-bit input comes back as Format_RGB32.
QImage applyAdjust(const QImage &src, const Adjust &a);
// Same, with a per-photo grain seed (same photo, same grain every time; different photos differ).
QImage applyAdjust(const QImage &src, const Adjust &a, quint32 seed);
// Stable seed for a photo file (file name, size and date).
quint32 photoSeed(const QString &path);
// Straighten + crop only.
QImage applyGeometry(const QImage &src, const Adjust &a);
int hueBand(double hue);                                   // 0.8.1: HSL band (0..7) with the largest cosine weight at this hue
void whiteBalanceFromPixel(Adjust &a, double r, double g, double b);   // 0.8.1: WB eyedropper, r/g/b 0..1 gamma
// 0..1 weight of a radial/linear mask at normalised point (u,v).
double maskWeight(const Adjust::Mask &m, double u, double v);
// Full weight map (w*h floats, 0..1) for any mask type. `ref` (same size, any format) is the
// image the mask is drawn on, used by the brush auto-mask and AI masks.
std::vector<float> maskMap(const Adjust::Mask &m, int w, int h, const QImage &ref);
// AI mask provider (set by the segmentation module; returns a w*h 0..1 map or empty).
// (px, py) is the 0..1 click point for kind 5 (click to select).
using AiMaskFn = std::vector<float> (*)(int kind, const QImage &ref, int w, int h, double px, double py);
void setAiMaskProvider(AiMaskFn fn);
using RemoveFn = QImage (*)(const QImage &src, std::vector<float> mask, bool overrideSubject, QString *error);
void setRemoveProvider(RemoveFn fn);
// Faces for skin protection and subject-size scaling (0.8.2): pixel coords in ref.
// k[0..9] = YuNet landmarks x0,y0..x4,y4 (eyes, nose, mouth corners).
struct FaceInfo { double x, y, w, h; double k[10]; };
using FaceFn = std::vector<FaceInfo> (*)(const QImage &ref);
void setFaceProvider(FaceFn fn);
using AlphaFn = std::vector<float> (*)(const QImage &ref, int w, int h);
using DepthFn = std::vector<float> (*)(const QImage &ref, int w, int h);
void setAlphaProvider(AlphaFn fn);
void setDepthProvider(DepthFn fn);
AlphaFn alphaProvider();
DepthFn depthProvider();
// Skin-tone weight 0..1 for 16-bit RGB (orange hues).
double skinWeight16(double r, double g, double b);
// 0.8.3: .cube 1D/3D LUT support (tetrahedral 3D interpolation) and source SHA-256 fingerprint.
struct CubeLut {
    QString title;
    QString path;
    QString sha256;
    int size1d = 0;
    int size3d = 0;
    float domMin[3] = {0, 0, 0};
    float domMax[3] = {1, 1, 1};
    std::vector<float> data;
    bool valid() const {
        return (size3d >= 2 && data.size() == size_t(size3d) * size3d * size3d * 3)
            || (size1d >= 2 && data.size() == size_t(size1d) * 3);
    }
};
QString lutDir();
QStringList listCubeLuts();
CubeLut loadCubeLut(const QString &pathOrName, QString *error = nullptr);
QString importCubeLut(const QString &srcPath, QString *fingerprintOut = nullptr, QString *error = nullptr);
void applyCubeLut(QImage &img, const CubeLut &lut, double amount);
// Signed circular mean hue shift (degrees, -180..+180) on skin pixels from before -> after.
double skinHueShiftDeg(const QImage &before, const QImage &after, int *skinPixelsOut = nullptr);
// Spot heal/clone onto the original image (before straighten and crop).
void applySpots(QImage &img, const QVector<Adjust::Spot> &spots);
void setPreviewHeal(bool on);
bool previewHeal();
// Picks a heal source: the nearby patch whose surrounding ring best matches the spot's ring.
QPointF autoSpotSource(const QImage &img, QPointF centre, double r);
// Maps a 0..1 point of the developed (straightened + cropped) frame to 0..1 of the original image, and back.
QPointF frameToSource(const Adjust &a, QSizeF srcSize, QPointF p);
QPointF sourceToFrame(const Adjust &a, QSizeF srcSize, QPointF p);
// Converts pre-0.6 masks (cropped-frame coordinates) to original-image coordinates. Returns true if any changed.
bool migrateMasks(Adjust &a, QSizeF srcSize);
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
// Skin-safe output sharpening for screen: sharpens edges only (like Lightroom's Masking) and not skin.
// `skin` is a w*h 0..1 skin weight map of `src` (same size), or null to use the skin-hue weight.
QImage sharpenOutputMasked(const QImage &src, double amount, const std::vector<float> *skin);
// Size of the developed (oriented, straightened, cropped) frame for a source of `srcSize`.
QSize developedSize(const Adjust &a, QSize srcSize);
// Turns the crop to the other orientation (portrait <-> landscape), keeping its centre and area.
void swapCropOrientation(Adjust &a, QSizeF frame);
// Output size of an export: `full` is the developed size. Exact box (boxW x boxH, cover-cropped) or long edge.
QSize exportSize(QSize full, int longEdge, int boxW, int boxH);
// Local-contrast radii follow the frame size, so a downscaled export develops at its output size.
// Renders at the output size when that is smaller (spots and masks in original coordinates), else full size.
QImage renderDeveloped(const QImage &src, const Adjust &a, QSize outSize, quint32 seed);

struct Preset {
    QString name;
    Adjust adjust;
    QStringList unmapped;   // Camera Raw settings we could not translate
    // Which groups the preset stores (SyncGroup bits). Applying never touches crop, spots or masks unless stored.
    int groups = 15;   // SyncDefault: light, curve, colour, presence
};
// Reads a Lightroom / Camera Raw .xmp preset (crs: namespace).
Preset importAcrPreset(const QString &xmpPath);
Preset parseAcrPreset(const QString &xml, const QString &fallbackName);
QString presetDir();
// Starter looks for swim and intimate portrait work (built in, never written to disk).
QVector<Preset> builtinPresets();
Adjust scaleAdjust(const Adjust &look, double amount);   // preset strength: 0 = nothing, 1 = as designed, 1.5 = stronger
// Sync: copies the chosen groups of `src` onto `dst`; other settings stay.
enum SyncGroup { SyncLight = 1, SyncCurve = 2, SyncColour = 4, SyncPresence = 8, SyncCrop = 16, SyncMasks = 32, SyncSpots = 64, SyncAll = 127 };
// Groups copied by Copy/Paste, Sync and Auto Sync unless the user picks others: everything but crop, masks and spots.
constexpr int SyncDefault = SyncLight | SyncCurve | SyncColour | SyncPresence;
Adjust syncAdjust(Adjust dst, const Adjust &src, int groups);
QVector<Preset> loadPresets();
bool savePreset(const Preset &p);
