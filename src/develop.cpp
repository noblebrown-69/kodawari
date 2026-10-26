#include "develop.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
struct Field { const char *key; double Adjust::*member; };
const std::array<Field, 10> kFields{{
    {"ev", &Adjust::exposure}, {"con", &Adjust::contrast}, {"hi", &Adjust::highlights},
    {"sh", &Adjust::shadows}, {"warm", &Adjust::warmth}, {"tint", &Adjust::tint},
    {"sat", &Adjust::saturation}, {"vib", &Adjust::vibrance}, {"skinsat", &Adjust::skinSat},
    {"skinlum", &Adjust::skinLum}}};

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
    return parts.join(';');
}

Adjust Adjust::parse(const QString &s) {
    Adjust a;
    for (const QString &kv : s.split(';', Qt::SkipEmptyParts)) {
        const QString k = kv.section('=', 0, 0).trimmed();
        const double v = kv.section('=', 1).toDouble();
        for (const Field &f : kFields)
            if (k == QLatin1String(f.key)) a.*f.member = v;
    }
    return a;
}

QImage applyAdjust(const QImage &src, const Adjust &a) {
    if (a.isIdentity() || src.isNull()) return src;
    QImage img = src.convertToFormat(QImage::Format_RGB32);

    // Per-channel LUTs: linear exposure + white balance, then tone in gamma space.
    const double gain = std::pow(2.0, a.exposure);
    const double wb[3] = {1 + a.warmth * 0.0015 + a.tint * 0.0006, 1 - a.tint * 0.0012, 1 - a.warmth * 0.0015 + a.tint * 0.0006};
    const double c = a.contrast / 100, h = a.highlights / 100, s = a.shadows / 100;
    std::array<std::array<uchar, 256>, 3> lut{};
    for (int ch = 0; ch < 3; ++ch)
        for (int i = 0; i < 256; ++i) {
            double x = toGamma(toLinear(i / 255.0) * gain * wb[ch]);
            x += s * 0.6 * x * (1 - x) * (1 - x);          // lift / crush shadows
            x += h * 0.6 * x * x * (1 - x);                // recover / boost highlights
            const double sm = x * x * (3 - 2 * x);
            x += c * 0.6 * (sm - x);                       // S-curve around mid-grey
            lut[ch][i] = uchar(std::lround(std::clamp(x, 0.0, 1.0) * 255));
        }

    const double sat = a.saturation / 100, vib = a.vibrance / 100;
    const double skinSat = a.skinSat / 100, skinLum = a.skinLum / 100;
    const bool colour = sat != 0 || vib != 0 || skinSat != 0 || skinLum != 0;
    const int height = img.height(), width = img.width();
    // convertToFormat() may return a shallow copy of src; detach once here so
    // scanLine() inside the parallel loop never detaches concurrently (data race).
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgb *>(base + y * stride);
        for (int x = 0; x < width; ++x) {
            double r = lut[0][qRed(row[x])], g = lut[1][qGreen(row[x])], b = lut[2][qBlue(row[x])];
            if (colour) {
                const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
                const double chroma = mx > 0 ? (mx - mn) / mx : 0;
                // Skin weight: orange hues (R > G > B), centred ~25 deg.
                double skin = 0;
                if (r >= g && g >= b && mx - mn > 1) {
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
            row[x] = qRgb(int(std::clamp(r, 0.0, 255.0)), int(std::clamp(g, 0.0, 255.0)), int(std::clamp(b, 0.0, 255.0)));
        }
    }
    return img;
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
