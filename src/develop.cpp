#include "develop.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>
#include <QTransform>
#include <vector>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
struct Field { const char *key; double Adjust::*member; };
const std::array<Field, 17> kFields{{
    {"ev", &Adjust::exposure}, {"con", &Adjust::contrast}, {"hi", &Adjust::highlights},
    {"sh", &Adjust::shadows}, {"warm", &Adjust::warmth}, {"tint", &Adjust::tint},
    {"sat", &Adjust::saturation}, {"vib", &Adjust::vibrance}, {"skinsat", &Adjust::skinSat},
    {"skinlum", &Adjust::skinLum}, {"clar", &Adjust::clarity}, {"tex", &Adjust::texture},
    {"ang", &Adjust::angle}, {"cl", &Adjust::cropL}, {"ct", &Adjust::cropT}, {"cr", &Adjust::cropR}, {"cb", &Adjust::cropB}}};
const char *const kCurveKeys[5] = {"c0", "c25", "c50", "c75", "c100"};

double toLinear(double x) { return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4); }
double toGamma(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x <= 0.0031308 ? x * 12.92 : 1.055 * std::pow(x, 1 / 2.4) - 0.055;
}
}

bool Adjust::isIdentity() const { return serialize().isEmpty(); }

QString Adjust::serialize() const {
    QStringList parts;
    for (const Field &f : kFields)
        if (std::abs(this->*f.member) > 1e-6) parts << QString::fromLatin1(f.key) + '=' + QString::number(this->*f.member, 'g', 4);
    for (int i = 0; i < 5; ++i)
        if (std::abs(curve[i]) > 1e-6) parts << QString::fromLatin1(kCurveKeys[i]) + '=' + QString::number(curve[i], 'g', 4);
    return parts.join(';');
}

Adjust Adjust::parse(const QString &s) {
    Adjust a;
    for (const QString &kv : s.split(';', Qt::SkipEmptyParts)) {
        const QString k = kv.section('=', 0, 0).trimmed();
        const double v = kv.section('=', 1).toDouble();
        for (const Field &f : kFields)
            if (k == QLatin1String(f.key)) a.*f.member = v;
        for (int i = 0; i < 5; ++i)
            if (k == QLatin1String(kCurveKeys[i])) a.curve[i] = v;
    }
    return a;
}

// Monotone cubic (Fritsch-Carlson) through 5 evenly spaced points.
static double evalCurve(const double ys[5], double x) {
    double d[4], m[5];
    for (int i = 0; i < 4; ++i) d[i] = (ys[i + 1] - ys[i]) * 4;
    m[0] = d[0]; m[4] = d[3];
    for (int i = 1; i < 4; ++i) m[i] = d[i - 1] * d[i] <= 0 ? 0 : (d[i - 1] + d[i]) / 2;
    for (int i = 0; i < 4; ++i) {
        if (d[i] == 0) { m[i] = m[i + 1] = 0; continue; }
        const double al = m[i] / d[i], be = m[i + 1] / d[i], t = al * al + be * be;
        if (t > 9) { const double k = 3 / std::sqrt(t); m[i] = k * al * d[i]; m[i + 1] = k * be * d[i]; }
    }
    const int i = std::clamp(int(x * 4), 0, 3);
    const double h = 0.25, t = (x - i * h) / h, t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * ys[i] + (t3 - 2 * t2 + t) * h * m[i] + (-2 * t3 + 3 * t2) * ys[i + 1] + (t3 - t2) * h * m[i + 1];
}

QImage applyGeometry(const QImage &src, const Adjust &a) {
    QImage img = src;
    if (std::abs(a.angle) > 1e-3) {
        const double th = std::abs(a.angle) * M_PI / 180;
        const double w = img.width(), h = img.height();
        // Largest same-aspect rectangle inside the rotated frame.
        const double scale = 1 / (std::cos(th) + std::sin(th) * std::max(w / h, h / w));
        QImage rot = img.transformed(QTransform().rotate(a.angle), Qt::SmoothTransformation);
        const int cw = int(w * scale), ch = int(h * scale);
        img = rot.copy((rot.width() - cw) / 2, (rot.height() - ch) / 2, cw, ch);
    }
    if (a.cropL > 0 || a.cropT > 0 || a.cropR > 0 || a.cropB > 0) {
        const double l = std::clamp(a.cropL, 0.0, 45.0) / 100, t = std::clamp(a.cropT, 0.0, 45.0) / 100;
        const double r = std::clamp(a.cropR, 0.0, 45.0) / 100, b = std::clamp(a.cropB, 0.0, 45.0) / 100;
        const QRect rc(int(img.width() * l), int(img.height() * t),
                       qMax(1, int(img.width() * (1 - l - r))), qMax(1, int(img.height() * (1 - t - b))));
        img = img.copy(rc);
    }
    return img;
}

namespace {
constexpr int kLutBits = 14, kLutSize = 1 << kLutBits;
inline double luma16(const QRgba64 &p) { return 0.2126 * p.red() + 0.7152 * p.green() + 0.0722 * p.blue(); }
inline quint16 to16(double v) { return quint16(std::clamp(v, 0.0, 65535.0) + 0.5); }

// Adds k * (pixel - blurred) in luma, blurred = down/up-scaled copy.
void localContrast(QImage &img, double k, int divisor, bool midtones) {
    const int w = img.width(), h = img.height();
    const QImage blur = img.scaled(qMax(1, w / divisor), qMax(1, h / divisor), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                            .scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                            .convertToFormat(QImage::Format_RGBX64);
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        const auto *brow = reinterpret_cast<const QRgba64 *>(blur.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const double l = luma16(row[x]), d = l - luma16(brow[x]);
            const double wgt = midtones ? std::max(0.0, 4 * (l / 65535) * (1 - l / 65535)) : 1.0;
            const double add = k * d * wgt;
            row[x] = QRgba64::fromRgba64(to16(row[x].red() + add), to16(row[x].green() + add), to16(row[x].blue() + add), 65535);
        }
    }
}
}

QImage applyAdjust(const QImage &src, const Adjust &a) {
    if (a.isIdentity() || src.isNull()) return src;
    const bool deep = src.depth() == 64;
    QImage img = applyGeometry(src, a).convertToFormat(QImage::Format_RGBX64);
    img.detach();

    // Per-channel LUTs (14-bit index, 16-bit output): linear exposure + white
    // balance, then tone and the tone curve in gamma space.
    const double gain = std::pow(2.0, a.exposure);
    const double wb[3] = {1 + a.warmth * 0.0015 + a.tint * 0.0006, 1 - a.tint * 0.0012, 1 - a.warmth * 0.0015 + a.tint * 0.0006};
    const double c = a.contrast / 100, h = a.highlights / 100, s = a.shadows / 100;
    double ys[5];
    bool curve = false;
    for (int i = 0; i < 5; ++i) { ys[i] = std::clamp(i / 4.0 + a.curve[i] / 100, 0.0, 1.0); curve |= std::abs(a.curve[i]) > 1e-6; }
    std::vector<quint16> lut(3 * kLutSize);
    for (int ch = 0; ch < 3; ++ch)
        for (int i = 0; i < kLutSize; ++i) {
            double x = toGamma(toLinear(i / double(kLutSize - 1)) * gain * wb[ch]);
            x += s * 0.6 * x * (1 - x) * (1 - x);          // lift / crush shadows
            x += h * 0.6 * x * x * (1 - x);                // recover / boost highlights
            const double sm = x * x * (3 - 2 * x);
            x += c * 0.6 * (sm - x);                       // S-curve around mid-grey
            if (curve) x = evalCurve(ys, std::clamp(x, 0.0, 1.0));
            lut[size_t(ch * kLutSize + i)] = to16(x * 65535);
        }

    const double sat = a.saturation / 100, vib = a.vibrance / 100;
    const double skinSat = a.skinSat / 100, skinLum = a.skinLum / 100;
    const bool colour = sat != 0 || vib != 0 || skinSat != 0 || skinLum != 0;
    const int height = img.height(), width = img.width();
    // Raw pointer + stride: no implicit detach inside the parallel loop.
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
    const quint16 *const L = lut.data();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        for (int x = 0; x < width; ++x) {
            double r = L[row[x].red() >> (16 - kLutBits)], g = L[kLutSize + (row[x].green() >> (16 - kLutBits))],
                   b = L[2 * kLutSize + (row[x].blue() >> (16 - kLutBits))];
            if (colour) {
                const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
                const double chroma = mx > 0 ? (mx - mn) / mx : 0;
                // Skin weight: orange hues (R > G > B), centred ~25 deg.
                double skin = 0;
                if (r >= g && g >= b && mx - mn > 257) {
                    const double hue = 60 * (g - b) / (r - b);
                    skin = std::exp(-((hue - 25) / 13) * ((hue - 25) / 13)) * std::min(1.0, chroma * 4);
                }
                const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                const double k = 1 + sat + vib * (1 - chroma) * (1 - 0.7 * skin) + skinSat * skin;
                r = luma + (r - luma) * k;
                g = luma + (g - luma) * k;
                b = luma + (b - luma) * k;
                if (skinLum != 0) {
                    const double m = 1 + skinLum * 0.35 * skin;
                    r *= m; g *= m; b *= m;
                }
            }
            row[x] = QRgba64::fromRgba64(to16(r), to16(g), to16(b), 65535);
        }
    }
    const int shortEdge = qMin(width, height);
    if (std::abs(a.clarity) > 1e-6) localContrast(img, a.clarity / 100 * 0.8, qMax(2, shortEdge / 16), true);
    if (std::abs(a.texture) > 1e-6) localContrast(img, a.texture / 100 * 0.8, qMax(2, shortEdge / 300), false);
    return deep ? img : img.convertToFormat(QImage::Format_RGB32);
}

QImage sharpenOutput(const QImage &src, double amount) {
    if (amount <= 0 || src.isNull() || src.width() < 3 || src.height() < 3) return src;
    const bool deep = src.depth() == 64;
    const QImage in = src.convertToFormat(QImage::Format_RGBX64);
    QImage out(in.size(), QImage::Format_RGBX64);
    const double k = amount / 100 * 1.2;
    const int w = in.width(), h = in.height();
    uchar *const base = out.bits();
    const qsizetype stride = out.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const QRgba64 *rows[3];
        for (int j = 0; j < 3; ++j) rows[j] = reinterpret_cast<const QRgba64 *>(in.constScanLine(std::clamp(y + j - 1, 0, h - 1)));
        auto *o = reinterpret_cast<QRgba64 *>(base + y * stride);
        for (int x = 0; x < w; ++x) {
            double sum[3] = {0, 0, 0};
            for (int j = 0; j < 3; ++j)
                for (int i = -1; i <= 1; ++i) {
                    const QRgba64 &p = rows[j][std::clamp(x + i, 0, w - 1)];
                    sum[0] += p.red(); sum[1] += p.green(); sum[2] += p.blue();
                }
            const QRgba64 &p = rows[1][x];
            o[x] = QRgba64::fromRgba64(to16(p.red() + k * (p.red() - sum[0] / 9)), to16(p.green() + k * (p.green() - sum[1] / 9)),
                                       to16(p.blue() + k * (p.blue() - sum[2] / 9)), 65535);
        }
    }
    return deep ? out : out.convertToFormat(QImage::Format_RGB32);
}

// --- Lightroom / Camera Raw presets ------------------------------------------

static QHash<QString, QString> crsValues(const QString &xml) {
    QHash<QString, QString> v;
    QRegularExpression attr("crs:(\\w+)\\s*=\\s*\"([^\"]*)\"");
    for (auto it = attr.globalMatch(xml); it.hasNext();) { auto m = it.next(); v.insert(m.captured(1), m.captured(2)); }
    QRegularExpression elem("<crs:(\\w+)>([^<]*)</crs:\\1>");
    for (auto it = elem.globalMatch(xml); it.hasNext();) { auto m = it.next(); v.insert(m.captured(1), m.captured(2)); }
    return v;
}

Preset parseAcrPreset(const QString &xml, const QString &fallbackName) {
    Preset p;
    const QHash<QString, QString> v = crsValues(xml);
    QRegularExpression name("<crs:Name>\\s*<rdf:Alt>\\s*<rdf:li[^>]*>([^<]*)</rdf:li>");
    const auto nm = name.match(xml);
    p.name = nm.hasMatch() ? nm.captured(1).trimmed() : fallbackName;
    auto num = [&](const char *k) { return v.value(QString::fromLatin1(k)).toDouble(); };
    Adjust &a = p.adjust;
    a.exposure = num("Exposure2012");
    a.contrast = num("Contrast2012");
    a.highlights = num("Highlights2012");
    a.shadows = num("Shadows2012");
    a.saturation = num("Saturation");
    a.vibrance = num("Vibrance");
    a.skinSat = num("SaturationAdjustmentOrange");
    a.skinLum = num("LuminanceAdjustmentOrange");
    if (v.contains("IncrementalTemperature")) a.warmth = num("IncrementalTemperature");
    else if (v.contains("Temperature")) a.warmth = std::clamp((num("Temperature") - 5500) / 30, -100.0, 100.0);
    if (v.contains("IncrementalTint")) a.tint = num("IncrementalTint");
    else if (v.contains("Tint")) a.tint = std::clamp(num("Tint") * 0.66, -100.0, 100.0);

    static const QStringList mapped = {"Exposure2012", "Contrast2012", "Highlights2012", "Shadows2012", "Saturation",
        "Vibrance", "SaturationAdjustmentOrange", "LuminanceAdjustmentOrange", "IncrementalTemperature",
        "Temperature", "IncrementalTint", "Tint"};
    static const QStringList meta = {"Version", "ProcessVersion", "PresetType", "Cluster", "UUID", "SupportsAmount",
        "SupportsColor", "SupportsMonochrome", "SupportsHighDynamicRange", "SupportsNormalDynamicRange",
        "SupportsSceneReferred", "SupportsOutputReferred", "CameraModelRestriction", "Copyright", "ContactInfo",
        "HasSettings", "AlreadyApplied", "WhiteBalance", "Name", "ShortName", "SortName", "Group", "Description",
        "ToneCurveName2012", "CameraProfile", "LookName", "RequiresRGBTables", "Amount"};
    for (auto it = v.cbegin(); it != v.cend(); ++it) {
        if (mapped.contains(it.key()) || meta.contains(it.key())) continue;
        bool isNum = false;
        const double d = it.value().toDouble(&isNum);
        if (isNum && d == 0) continue;   // neutral settings need no translation
        if (it.value().isEmpty() || it.value() == "False") continue;
        p.unmapped << it.key();
    }
    p.unmapped.sort();
    return p;
}

Preset importAcrPreset(const QString &xmpPath) {
    QFile f(xmpPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return parseAcrPreset(QString::fromUtf8(f.readAll()), QFileInfo(xmpPath).completeBaseName());
}

QString presetDir() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/presets");
}

QVector<Preset> loadPresets() {
    QVector<Preset> out;
    QDir d(presetDir());
    for (const QFileInfo &fi : d.entryInfoList({"*.preset"}, QDir::Files, QDir::Name)) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        QTextStream ts(&f);
        Preset p;
        p.name = ts.readLine().trimmed();
        p.adjust = Adjust::parse(ts.readLine());
        if (!p.name.isEmpty()) out << p;
    }
    return out;
}

bool savePreset(const Preset &p) {
    QDir().mkpath(presetDir());
    QString file = p.name;
    file.replace(QRegularExpression("[^\\w\\- ]"), "_");
    QSaveFile f(presetDir() + '/' + file + ".preset");
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write((p.name + '\n' + p.adjust.serialize() + '\n').toUtf8());
    return f.commit();
}
