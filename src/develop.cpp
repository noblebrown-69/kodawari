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
const std::array<Field, 22> kFields{{
    {"ev", &Adjust::exposure}, {"con", &Adjust::contrast}, {"hi", &Adjust::highlights},
    {"sh", &Adjust::shadows}, {"warm", &Adjust::warmth}, {"tint", &Adjust::tint},
    {"sat", &Adjust::saturation}, {"vib", &Adjust::vibrance}, {"skinsat", &Adjust::skinSat},
    {"skinlum", &Adjust::skinLum}, {"clar", &Adjust::clarity}, {"tex", &Adjust::texture},
    {"ang", &Adjust::angle}, {"cl", &Adjust::cropL}, {"ct", &Adjust::cropT}, {"cr", &Adjust::cropR}, {"cb", &Adjust::cropB}, {"sm", &Adjust::smooth},
    {"grain", &Adjust::grain}, {"vig", &Adjust::vignette}, {"ssh", &Adjust::splitSh}, {"shi", &Adjust::splitHi}}};
// 0.8 fields: written only when away from their default (which reproduces 0.7).
struct FieldD { const char *key; double Adjust::*member; double def; };
const std::array<FieldD, 9> kFieldsD{{
    {"vmid", &Adjust::vigMid, 50}, {"vrnd", &Adjust::vigRound, 0}, {"vfth", &Adjust::vigFeather, 50}, {"vhp", &Adjust::vigHilite, 0},
    {"gsz", &Adjust::grainSize, 25}, {"grf", &Adjust::grainRough, 50}, {"shh", &Adjust::splitShHue, -1}, {"hih", &Adjust::splitHiHue, -1},
    {"sbal", &Adjust::splitBal, 0}}};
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
        if (std::abs(this->*f.member) > 1e-6) parts << QString::fromLatin1(f.key) + '=' + QString::number(this->*f.member, 'g', 6);
    for (const FieldD &f : kFieldsD)
        if (f.member && std::abs(this->*f.member - f.def) > 1e-6) parts << QString::fromLatin1(f.key) + '=' + QString::number(this->*f.member, 'g', 6);
    if (rot90 % 4) parts << QStringLiteral("rot=%1").arg(((rot90 % 4) + 4) % 4);
    if (flipH) parts << QStringLiteral("fliph=1");
    if (flipV) parts << QStringLiteral("flipv=1");
    for (int i = 0; i < 5; ++i)
        if (std::abs(curve[i]) > 1e-6) parts << QString::fromLatin1(kCurveKeys[i]) + '=' + QString::number(curve[i], 'g', 4);
    if (points.size() >= 2) {
        QStringList pl;
        for (const CurvePt &c : points) pl << QString::number(c.x, 'f', 3) + ':' + QString::number(c.y, 'f', 3);
        parts << QStringLiteral("pts=") + pl.join(',');
    }
    for (const Mask &m : masks) {
        QStringList ml;
        for (double v : {double(m.type), m.a, m.b, m.c, m.d, m.feather, m.invert ? 1.0 : 0.0, m.exposure, m.shadows, m.clarity})
            ml << QString::number(v, 'g', 4);
        const bool fx = m.smooth != 0 || m.sharpen != 0 || m.blur != 0;
        const bool ext = m.type >= 3 || m.warmth != 0 || m.saturation != 0 || m.src || fx;
        if (ext)
            for (double v : {m.warmth, m.saturation, m.density, m.autoMask ? 1.0 : 0.0, double(m.ai)}) ml << QString::number(v, 'g', 4);
        if (m.src || (ext && fx)) ml << QString::number(m.src ? 1 : 0);
        if (ext && fx) for (double v : {m.smooth, m.sharpen, m.blur}) ml << QString::number(v, 'g', 4);
        QString item = QStringLiteral("mask=") + ml.join(',');
        if (m.type == 3 || (m.type == 4 && !m.dabs.isEmpty())) {
            QStringList dl;
            for (const Dab &d : m.dabs)
                dl << QString::number(d.x, 'f', 4) + ':' + QString::number(d.y, 'f', 4) + ':' + QString::number(d.r, 'f', 4) + ':'
                          + QString::number(d.flow, 'g', 3) + ':' + QString::number(d.feather, 'g', 3) + ':' + (d.erase ? '1' : '0');
            item += '|' + dl.join('/');
        }
        parts << item;
    }
    auto arr = [&](const char *key, const double *v) {
        bool any = false;
        for (int i = 0; i < 8; ++i) any |= std::abs(v[i]) > 1e-6;
        if (!any) return;
        QStringList l;
        for (int i = 0; i < 8; ++i) l << QString::number(v[i], 'g', 4);
        parts << QString::fromLatin1(key) + '=' + l.join(',');
    };
    if (std::abs(whites) > 1e-6) parts << QStringLiteral("wh=%1").arg(whites, 0, 'g', 6);
    if (std::abs(blacks) > 1e-6) parts << QStringLiteral("bk=%1").arg(blacks, 0, 'g', 6);
    if (std::abs(dehaze) > 1e-6) parts << QStringLiteral("dh=%1").arg(dehaze, 0, 'g', 6);
    arr("hh", hslHue); arr("hs", hslSat); arr("hl", hslLum);
    if (bw) parts << QStringLiteral("bw=1");
    arr("bwm", bwMix);
    {
        bool any = false;
        for (int i = 0; i < 3; ++i) any |= cgSat[i] != 0 || cgLum[i] != 0 || cgHue[i] != 0;
        any |= cgBlend != 50 || cgBalance != 0;
        if (any) {
            QStringList l;
            for (int i = 0; i < 3; ++i) l << QString::number(cgHue[i], 'g', 4) << QString::number(cgSat[i], 'g', 4) << QString::number(cgLum[i], 'g', 4);
            l << QString::number(cgBlend, 'g', 4) << QString::number(cgBalance, 'g', 4);
            parts << QStringLiteral("cg=") + l.join(',');
        }
    }
    for (int mi = 0; mi < masks.size(); ++mi) {
        const Mask &m = masks[mi];
        double ex[8 + 24];
        int n = 0;
        for (double v : {m.contrast, m.highlights, m.whites, m.blacks, m.tint, m.vibrance, m.texture, m.dehaze}) ex[n++] = v;
        for (int i = 0; i < 8; ++i) ex[n++] = m.hslHue[i];
        for (int i = 0; i < 8; ++i) ex[n++] = m.hslSat[i];
        for (int i = 0; i < 8; ++i) ex[n++] = m.hslLum[i];
        bool any = false;
        for (int i = 0; i < n; ++i) any |= std::abs(ex[i]) > 1e-6;
        if (!any) continue;
        QStringList l;
        l << QString::number(mi);
        for (int i = 0; i < n; ++i) l << QString::number(ex[i], 'g', 4);
        parts << QStringLiteral("mx=") + l.join(',');
    }
    for (const Spot &sp : spots) {
        QStringList sl;
        for (double v : {sp.x, sp.y, sp.r, sp.sx, sp.sy}) sl << QString::number(v, 'f', 4);
        for (double v : {sp.feather, sp.opacity, sp.clone ? 1.0 : 0.0}) sl << QString::number(v, 'g', 4);
        parts << QStringLiteral("spot=") + sl.join(',');
    }
    return parts.join(';');
}

Adjust Adjust::parse(const QString &s) {
    Adjust a;
    for (const QString &kv : s.split(';', Qt::SkipEmptyParts)) {
        const QString k = kv.section('=', 0, 0).trimmed();
        const double v = kv.section('=', 1).toDouble();
        for (const Field &f : kFields)
            if (k == QLatin1String(f.key)) a.*f.member = v;
        for (const FieldD &f : kFieldsD)
            if (f.member && k == QLatin1String(f.key)) a.*f.member = v;
        if (k == QLatin1String("rot")) a.rot90 = ((int(v) % 4) + 4) % 4;
        if (k == QLatin1String("fliph")) a.flipH = v != 0;
        if (k == QLatin1String("flipv")) a.flipV = v != 0;
        for (int i = 0; i < 5; ++i)
            if (k == QLatin1String(kCurveKeys[i])) a.curve[i] = v;
        if (k == QLatin1String("pts")) {
            for (const QString &pt : kv.section('=', 1).split(',', Qt::SkipEmptyParts))
                if (a.points.size() < 8) a.points.push_back({std::clamp(pt.section(':', 0, 0).toDouble(), 0.0, 1.0), std::clamp(pt.section(':', 1).toDouble(), 0.0, 1.0)});
            std::sort(a.points.begin(), a.points.end(), [](const CurvePt &l, const CurvePt &r) { return l.x < r.x; });
            if (a.points.size() < 2) a.points.clear();
        }
        if (k == QLatin1String("mask")) {
            const QString body = kv.section('=', 1);
            const QStringList f = body.section('|', 0, 0).split(',');
            if ((f.size() == 10 || f.size() == 15 || f.size() == 16 || f.size() == 19) && a.masks.size() < 16) {
                Mask m;
                m.src = f.size() >= 16 && f[15].toInt() == 1;
                if (f.size() == 19) {
                    m.smooth = std::clamp(f[16].toDouble(), 0.0, 100.0);
                    m.sharpen = std::clamp(f[17].toDouble(), 0.0, 100.0);
                    m.blur = std::clamp(f[18].toDouble(), 0.0, 100.0);
                }   // older masks are in cropped-frame coordinates
                m.type = std::clamp(f[0].toInt(), 1, 4);
                m.a = f[1].toDouble(); m.b = f[2].toDouble(); m.c = f[3].toDouble(); m.d = f[4].toDouble();
                m.feather = std::clamp(f[5].toDouble(), 0.0, 100.0); m.invert = f[6].toInt() != 0;
                m.exposure = f[7].toDouble(); m.shadows = f[8].toDouble(); m.clarity = f[9].toDouble();
                if (f.size() >= 15) {
                    m.warmth = f[10].toDouble(); m.saturation = f[11].toDouble();
                    m.density = std::clamp(f[12].toDouble(), 0.0, 100.0); m.autoMask = f[13].toInt() != 0;
                    m.ai = std::clamp(f[14].toInt(), 0, 5);
                }
                if (m.type == 3 || m.type == 4)
                    for (const QString &ds : body.section('|', 1).split('/', Qt::SkipEmptyParts)) {
                        const QStringList d = ds.split(':');
                        if (d.size() == 6 && m.dabs.size() < 20000)
                            m.dabs.push_back({d[0].toDouble(), d[1].toDouble(), std::clamp(d[2].toDouble(), 0.0005, 1.0),
                                              std::clamp(d[3].toDouble(), 0.0, 100.0), std::clamp(d[4].toDouble(), 0.0, 100.0), d[5] == QLatin1String("1")});
                    }
                if (m.type == 4 && m.ai == 0) m.ai = 1;
                a.masks.push_back(m);
            }
        }
        auto readArr = [&](double *dst) {
            const QStringList f = kv.section('=', 1).split(',');
            for (int i = 0; i < 8 && i < f.size(); ++i) dst[i] = std::clamp(f[i].toDouble(), -100.0, 100.0);
        };
        if (k == QLatin1String("wh")) a.whites = std::clamp(v, -100.0, 100.0);
        if (k == QLatin1String("bk")) a.blacks = std::clamp(v, -100.0, 100.0);
        if (k == QLatin1String("dh")) a.dehaze = std::clamp(v, -100.0, 100.0);
        if (k == QLatin1String("hh")) readArr(a.hslHue);
        if (k == QLatin1String("hs")) readArr(a.hslSat);
        if (k == QLatin1String("hl")) readArr(a.hslLum);
        if (k == QLatin1String("bw")) a.bw = v != 0;
        if (k == QLatin1String("bwm")) readArr(a.bwMix);
        if (k == QLatin1String("cg")) {
            const QStringList f = kv.section('=', 1).split(',');
            for (int i = 0; i < 3; ++i) {
                if (3 * i + 2 >= f.size()) break;
                a.cgHue[i] = std::clamp(f[3 * i].toDouble(), 0.0, 360.0);
                a.cgSat[i] = std::clamp(f[3 * i + 1].toDouble(), 0.0, 100.0);
                a.cgLum[i] = std::clamp(f[3 * i + 2].toDouble(), -100.0, 100.0);
            }
            if (f.size() > 9) a.cgBlend = std::clamp(f[9].toDouble(), 0.0, 100.0);
            if (f.size() > 10) a.cgBalance = std::clamp(f[10].toDouble(), -100.0, 100.0);
        }
        if (k == QLatin1String("mx")) {
            const QStringList f = kv.section('=', 1).split(',');
            const int mi = f.isEmpty() ? -1 : f[0].toInt();
            if (mi >= 0 && mi < a.masks.size()) {
                Mask &m = a.masks[mi];
                double *dst[8] = {&m.contrast, &m.highlights, &m.whites, &m.blacks, &m.tint, &m.vibrance, &m.texture, &m.dehaze};
                for (int i = 0; i < 8 && i + 1 < f.size(); ++i) *dst[i] = std::clamp(f[i + 1].toDouble(), -100.0, 100.0);
                for (int i = 0; i < 8; ++i) {
                    if (9 + i < f.size()) m.hslHue[i] = std::clamp(f[9 + i].toDouble(), -100.0, 100.0);
                    if (17 + i < f.size()) m.hslSat[i] = std::clamp(f[17 + i].toDouble(), -100.0, 100.0);
                    if (25 + i < f.size()) m.hslLum[i] = std::clamp(f[25 + i].toDouble(), -100.0, 100.0);
                }
            }
        }
        if (k == QLatin1String("spot")) {
            const QStringList f = kv.section('=', 1).split(',');
            if (f.size() == 8 && a.spots.size() < 500) {
                Spot sp{std::clamp(f[0].toDouble(), 0.0, 1.0), std::clamp(f[1].toDouble(), 0.0, 1.0), std::clamp(f[2].toDouble(), 0.001, 0.5),
                        std::clamp(f[3].toDouble(), 0.0, 1.0), std::clamp(f[4].toDouble(), 0.0, 1.0)};
                sp.feather = std::clamp(f[5].toDouble(), 0.0, 100.0); sp.opacity = std::clamp(f[6].toDouble(), 0.0, 100.0);
                sp.clone = f[7].toInt() != 0;
                a.spots.push_back(sp);
            }
        }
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

double evalPointCurve(const QVector<Adjust::CurvePt> &pts, double x) {
    const int n = int(pts.size());
    if (n < 2) return x;
    if (x <= pts[0].x) return pts[0].y;
    if (x >= pts[n - 1].x) return pts[n - 1].y;
    std::vector<double> d(static_cast<size_t>(n - 1)), m(static_cast<size_t>(n));
    for (int i = 0; i < n - 1; ++i) {
        const double dx = std::max(1e-6, pts[i + 1].x - pts[i].x);
        d[size_t(i)] = (pts[i + 1].y - pts[i].y) / dx;
    }
    m[0] = d[0]; m[size_t(n - 1)] = d[size_t(n - 2)];
    for (int i = 1; i < n - 1; ++i) m[size_t(i)] = d[size_t(i - 1)] * d[size_t(i)] <= 0 ? 0 : (d[size_t(i - 1)] + d[size_t(i)]) / 2;
    for (int i = 0; i < n - 1; ++i) {
        const size_t u = size_t(i);
        if (d[u] == 0) { m[u] = m[u + 1] = 0; continue; }
        const double al = m[u] / d[u], be = m[u + 1] / d[u], t = al * al + be * be;
        if (t > 9) { const double k = 3 / std::sqrt(t); m[u] = k * al * d[u]; m[u + 1] = k * be * d[u]; }
    }
    int i = 0;
    while (i < n - 2 && x > pts[i + 1].x) ++i;
    const double h = std::max(1e-6, pts[i + 1].x - pts[i].x), t = (x - pts[i].x) / h, t2 = t * t, t3 = t2 * t;
    const double y = (2 * t3 - 3 * t2 + 1) * pts[i].y + (t3 - 2 * t2 + t) * h * m[size_t(i)]
                   + (-2 * t3 + 3 * t2) * pts[i + 1].y + (t3 - t2) * h * m[size_t(i + 1)];
    return std::clamp(y, 0.0, 1.0);
}

double maskWeight(const Adjust::Mask &m, double u, double v) {
    auto smooth = [](double t) { t = std::clamp(t, 0.0, 1.0); return t * t * (3 - 2 * t); };
    if (m.type == 2) {
        const double dx = m.c - m.a, dy = m.d - m.b, len2 = dx * dx + dy * dy;
        if (len2 < 1e-9) return 0;
        return 1 - smooth(((u - m.a) * dx + (v - m.b) * dy) / len2);
    }
    const double rx = std::max(1e-4, m.c), ry = std::max(1e-4, m.d);
    const double dist = std::sqrt((u - m.a) * (u - m.a) / (rx * rx) + (v - m.b) * (v - m.b) / (ry * ry));
    const double inner = 1 - std::clamp(m.feather, 0.0, 100.0) / 100;
    const double w = dist >= 1 ? 0 : dist <= inner ? 1 : 1 - smooth((dist - inner) / std::max(1e-6, 1 - inner));
    return m.invert ? 1 - w : w;
}

void constrainCrop(Adjust &a, double ratio, QSizeF size) {
    if (ratio <= 0 || size.isEmpty()) return;
    const double W = size.width(), H = size.height();
    const double l = W * a.cropL / 100, t = H * a.cropT / 100, r = W * (1 - a.cropR / 100), b = H * (1 - a.cropB / 100);
    const double cw = r - l, ch = b - t, cx = (l + r) / 2, cy = (t + b) / 2;
    const double want = cw >= ch ? ratio : 1 / ratio;   // keep orientation
    double nw = cw, nh = cw / want;
    if (nh > ch) { nh = ch; nw = ch * want; }
    a.cropL = std::clamp((cx - nw / 2) / W * 100, 0.0, 45.0);
    a.cropR = std::clamp((W - cx - nw / 2) / W * 100, 0.0, 45.0);
    a.cropT = std::clamp((cy - nh / 2) / H * 100, 0.0, 45.0);
    a.cropB = std::clamp((H - cy - nh / 2) / H * 100, 0.0, 45.0);
}

namespace {
constexpr double kWarm = 0.004, kTint = 0.003;
// Samples up to ~40k pixels as 0..1 gamma RGB.
template <typename F> void samplePixels(const QImage &img, F f) {
    if (img.isNull()) return;
    const QImage s = img.convertToFormat(QImage::Format_RGBX64);
    const int step = std::max(1, int(std::sqrt(double(s.width()) * s.height() / 40000.0)));
    for (int y = 0; y < s.height(); y += step) {
        const auto *row = reinterpret_cast<const QRgba64 *>(s.constScanLine(y));
        for (int x = 0; x < s.width(); x += step) f(row[x].red() / 65535.0, row[x].green() / 65535.0, row[x].blue() / 65535.0);
    }
}
}

void autoWhiteBalance(Adjust &a, const QImage &img) {
    // Average of near-neutral mid-tones (skin-heavy frames would fool plain grey-world).
    double sr = 0, sg = 0, sb = 0, ar = 0, ag = 0, ab = 0;
    long n = 0, all = 0;
    samplePixels(img, [&](double r, double g, double b) {
        const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (r + g + b) / 3;
        if (l < 0.08 || mx > 0.97) return;
        r = toLinear(r); g = toLinear(g); b = toLinear(b);
        ar += r; ag += g; ab += b; ++all;
        if (mx > 0 && (mx - mn) / mx < 0.3) { sr += r; sg += g; sb += b; ++n; }
    });
    if (n < 200) { sr = ar; sg = ag; sb = ab; n = all; }
    if (n == 0 || sr <= 0 || sb <= 0 || sg <= 0) return;
    const double S = sg / sr + sg / sb;
    const double t = (S - 2) / (kTint * (1 + S));
    const double gg = 1 - kTint * t;
    const double w = gg * (sg / sr - sg / sb) / (2 * kWarm);
    a.warmth = std::round(std::clamp(w, -100.0, 100.0));
    a.tint = std::round(std::clamp(t, -100.0, 100.0));
}

void autoTone(Adjust &a, const QImage &img) {
    std::vector<double> lum;
    samplePixels(img, [&](double r, double g, double b) { lum.push_back(0.2126 * r + 0.7152 * g + 0.0722 * b); });
    if (lum.size() < 16) return;
    std::sort(lum.begin(), lum.end());
    auto pct = [&](double q) { return lum[size_t(q * double(lum.size() - 1))]; };
    const double med = std::max(0.01, pct(0.5)), lo = pct(0.02), hi = pct(0.99);
    a.exposure = std::round(std::clamp(std::log2(0.2 / toLinear(med)) * 0.8, -2.0, 2.0) * 100) / 100;
    a.highlights = hi > 0.96 ? -40 : hi < 0.8 ? 20 : 0;
    a.shadows = lo < 0.03 ? 25 : 0;
    a.contrast = pct(0.95) - pct(0.05) < 0.45 ? 15 : 0;
}

namespace {
// Orientation (0.8): quarter turns clockwise, then mirrors, before straighten.
QImage applyOrientation(QImage img, const Adjust &a) {
    const int rot = ((a.rot90 % 4) + 4) % 4;
    if (rot) img = img.transformed(QTransform().rotate(90.0 * rot), Qt::FastTransformation);
    if (a.flipH || a.flipV) img = img.mirrored(a.flipH, a.flipV);
    return img;
}
// Maps 0..1 original coordinates to 0..1 oriented coordinates, and back.
QPointF orientPoint(const Adjust &a, QPointF p, bool inverse) {
    const int rot = ((a.rot90 % 4) + 4) % 4;
    // Same order as applyOrientation: rotate, then mirror.
    auto f2 = [&](QPointF q) {
        for (int i = 0; i < rot; ++i) q = QPointF(1 - q.y(), q.x());
        if (a.flipH) q.setX(1 - q.x());
        if (a.flipV) q.setY(1 - q.y());
        return q;
    };
    auto b2 = [&](QPointF q) {
        if (a.flipH) q.setX(1 - q.x());
        if (a.flipV) q.setY(1 - q.y());
        for (int i = 0; i < rot; ++i) q = QPointF(q.y(), 1 - q.x());
        return q;
    };
    return inverse ? b2(p) : f2(p);
}
bool oriented(const Adjust &a) { return a.rot90 % 4 || a.flipH || a.flipV; }
}

QImage applyGeometry(const QImage &src, const Adjust &a) {
    QImage img = applyOrientation(src, a);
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

QSize developedSize(const Adjust &a, QSize srcSize) {
    if (srcSize.isEmpty()) return srcSize;
    return applyGeometry(QImage(srcSize, QImage::Format_Mono), a).size();
}

void swapCropOrientation(Adjust &a, QSizeF frame) {
    if (frame.isEmpty()) return;
    const double W = frame.width(), H = frame.height();
    const double l = W * a.cropL / 100, t = H * a.cropT / 100, r = W * (1 - a.cropR / 100), b = H * (1 - a.cropB / 100);
    const double cw = std::max(1.0, r - l), ch = std::max(1.0, b - t), cx = (l + r) / 2, cy = (t + b) / 2;
    // Same area, inverted aspect, fitted inside the frame.
    const double area = cw * ch, ratio = ch / cw;   // new width / new height = old height / old width
    double nw = std::sqrt(area * ratio), nh = std::sqrt(area / ratio);
    const double k = std::min({1.0, W / nw, H / nh});
    nw *= k; nh *= k;
    const double nl = std::clamp(cx - nw / 2, 0.0, W - nw), nt = std::clamp(cy - nh / 2, 0.0, H - nh);
    a.cropL = std::clamp(nl / W * 100, 0.0, 45.0);
    a.cropR = std::clamp((W - nl - nw) / W * 100, 0.0, 45.0);
    a.cropT = std::clamp(nt / H * 100, 0.0, 45.0);
    a.cropB = std::clamp((H - nt - nh) / H * 100, 0.0, 45.0);
}

namespace {
constexpr int kLutBits = 14, kLutSize = 1 << kLutBits;
inline double luma16(const QRgba64 &p) { return 0.2126 * p.red() + 0.7152 * p.green() + 0.0722 * p.blue(); }
inline quint16 to16(double v) { return quint16(std::clamp(v, 0.0, 65535.0) + 0.5); }

// Skin weight 0..1 for 16-bit RGB: orange hues (R > G > B), centred ~25 deg.
inline double skinWeight(double r, double g, double b) {
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    if (!(r >= g && g >= b && mx - mn > 257)) return 0;
    const double chroma = mx > 0 ? (mx - mn) / mx : 0;
    const double hue = 60 * (g - b) / (r - b);
    return std::exp(-((hue - 25) / 13) * ((hue - 25) / 13)) * std::min(1.0, chroma * 4);
}

QImage blurred(const QImage &img, int divisor) {
    const int w = img.width(), h = img.height();
    return img.scaled(qMax(1, w / divisor), qMax(1, h / divisor), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGBX64);
}

// Frequency-separation style skin smoothing: removes the mid band
// (blur(small) - blur(large)) on skin only; pores and fine texture stay.
// coarseFrac: blotch scale as a fraction of the short edge (bigger = stronger evening-out).
void skinSmooth(QImage &img, double k, const float *map = nullptr, double coarseFrac = 1.0 / 90) {
    const int w = img.width(), h = img.height(), shortEdge = qMin(w, h);
    const QImage fine = blurred(img, qMax(2, shortEdge / 1500)), coarse = blurred(img, qMax(3, int(shortEdge * coarseFrac)));
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        const auto *f = reinterpret_cast<const QRgba64 *>(fine.constScanLine(y));
        const auto *c = reinterpret_cast<const QRgba64 *>(coarse.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const double mw = map ? double(map[size_t(y) * size_t(w) + size_t(x)]) : 1.0;
            if (mw < 1e-4) continue;   // outside the mask: untouched
            const double sk = skinWeight(c[x].red(), c[x].green(), c[x].blue());
            if (sk < 0.02) continue;
            const double kk = k * sk * mw;
            row[x] = QRgba64::fromRgba64(to16(row[x].red() - kk * (f[x].red() - c[x].red())),
                                         to16(row[x].green() - kk * (f[x].green() - c[x].green())),
                                         to16(row[x].blue() - kk * (f[x].blue() - c[x].blue())), 65535);
        }
    }
}

// Adds k * (pixel - blurred) in luma, blurred = down/up-scaled copy; optional mask weight.
void localContrast(QImage &img, double k, int divisor, bool midtones, const float *map = nullptr) {
    const int w = img.width(), h = img.height();
    const QImage blur = blurred(img, divisor);
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        const auto *brow = reinterpret_cast<const QRgba64 *>(blur.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const double l = luma16(row[x]), d = l - luma16(brow[x]);
            const double wgt = midtones ? std::max(0.0, 4 * (l / 65535) * (1 - l / 65535)) : 1.0;
            const double add = k * d * wgt * (map ? double(map[size_t(y) * size_t(w) + size_t(x)]) : 1.0);
            row[x] = QRgba64::fromRgba64(to16(row[x].red() + add), to16(row[x].green() + add), to16(row[x].blue() + add), 65535);
        }
    }
}
}

namespace {
AiMaskFn g_ai = nullptr;
inline double smoothStep(double t) { t = std::clamp(t, 0.0, 1.0); return t * t * (3 - 2 * t); }
}

void setAiMaskProvider(AiMaskFn fn) { g_ai = fn; }

std::vector<float> maskMap(const Adjust::Mask &m, int w, int h, const QImage &ref) {
    std::vector<float> map(size_t(std::max(0, w)) * size_t(std::max(0, h)), 0.f);
    if (w <= 0 || h <= 0) return map;
    if (m.type == 1 || m.type == 2) {
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) map[size_t(y) * size_t(w) + size_t(x)] = float(maskWeight(m, (x + 0.5) / w, (y + 0.5) / h));
        return map;   // maskWeight already handles invert
    }
    if (m.type == 4) {
        if (g_ai) {
            std::vector<float> ai = g_ai(m.ai, ref, w, h, m.a, m.b);
            if (ai.size() == map.size()) map = std::move(ai);
        }
        // Feather the model's edge a little (two box passes, radius from the feather setting).
        const int rad = std::max(0, int(std::lround(std::min(w, h) * m.feather / 100 * 0.01)));
        if (rad > 0) {
            std::vector<float> tmp(map.size());
            for (int pass = 0; pass < 2; ++pass) {
                for (int y = 0; y < h; ++y) {
                    double acc = 0; int n = 0;
                    const float *src = map.data() + size_t(y) * size_t(w);
                    for (int x = -rad; x < w; ++x) {
                        if (x + rad < w) { acc += src[x + rad]; ++n; }
                        if (x - rad - 1 >= 0) { acc -= src[x - rad - 1]; --n; }
                        if (x >= 0) tmp[size_t(y) * size_t(w) + size_t(x)] = float(acc / std::max(1, n));
                    }
                }
                for (int x = 0; x < w; ++x) {
                    double acc = 0; int n = 0;
                    for (int y = -rad; y < h; ++y) {
                        if (y + rad < h) { acc += tmp[size_t(y + rad) * size_t(w) + size_t(x)]; ++n; }
                        if (y - rad - 1 >= 0) { acc -= tmp[size_t(y - rad - 1) * size_t(w) + size_t(x)]; --n; }
                        if (y >= 0) map[size_t(y) * size_t(w) + size_t(x)] = float(acc / std::max(1, n));
                    }
                }
            }
        }
    }
    if (m.type == 3 || (m.type == 4 && !m.dabs.isEmpty())) {   // brush strokes, or refine strokes on an AI mask
        QImage rr;
        if (m.autoMask && !ref.isNull()) rr = ref.scaled(w, h).convertToFormat(QImage::Format_RGBX64);
        const double shortEdge = std::min(w, h);
        for (const Adjust::Dab &d : m.dabs) {
            const double rp = std::max(0.5, d.r * shortEdge), cx = d.x * w, cy = d.y * h;
            const int x0 = std::max(0, int(cx - rp)), x1 = std::min(w - 1, int(cx + rp) + 1);
            const int y0 = std::max(0, int(cy - rp)), y1 = std::min(h - 1, int(cy + rp) + 1);
            if (x0 > x1 || y0 > y1) continue;
            const double inner = 1 - d.feather / 100, flow = d.flow / 100;
            QRgba64 c0{};
            if (!rr.isNull()) c0 = reinterpret_cast<const QRgba64 *>(rr.constScanLine(std::clamp(int(cy), 0, h - 1)))[std::clamp(int(cx), 0, w - 1)];
            for (int y = y0; y <= y1; ++y) {
                const QRgba64 *rrow = rr.isNull() ? nullptr : reinterpret_cast<const QRgba64 *>(rr.constScanLine(y));
                for (int x = x0; x <= x1; ++x) {
                    const double dist = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / rp;
                    if (dist >= 1) continue;
                    double a = flow * (dist <= inner ? 1 : 1 - smoothStep((dist - inner) / std::max(1e-6, 1 - inner)));
                    if (rrow) {   // edge-aware: only colours close to the dab centre
                        const double dr = (rrow[x].red() - c0.red()) / 65535.0, dg = (rrow[x].green() - c0.green()) / 65535.0,
                                     db = (rrow[x].blue() - c0.blue()) / 65535.0;
                        a *= std::exp(-(dr * dr + dg * dg + db * db) / (2 * 0.06 * 0.06));
                    }
                    float &v = map[size_t(y) * size_t(w) + size_t(x)];
                    v = d.erase ? float(v * (1 - a)) : float(v + a * (1 - v));
                }
            }
        }
    }
    const float cap = float(std::clamp(m.density, 0.0, 100.0) / 100);
    for (float &v : map) { v = std::min(v, cap); if (m.invert) v = cap - v; }
    return map;
}

static QPointF frameToOriented(const Adjust &a, QSizeF src, QPointF p) {
    const double W = src.width(), H = src.height();
    if (W <= 0 || H <= 0) return p;
    double rw = W, rh = H;   // straightened (auto-cropped) frame size
    const double th = std::abs(a.angle) * M_PI / 180;
    double scale = 1;
    if (std::abs(a.angle) > 1e-3) { scale = 1 / (std::cos(th) + std::sin(th) * std::max(W / H, H / W)); rw = W * scale; rh = H * scale; }
    const double l = std::clamp(a.cropL, 0.0, 45.0) / 100, t = std::clamp(a.cropT, 0.0, 45.0) / 100;
    const double r = std::clamp(a.cropR, 0.0, 45.0) / 100, b = std::clamp(a.cropB, 0.0, 45.0) / 100;
    // Point in the straightened frame, relative to its centre, in source pixels.
    const double fx = (l + p.x() * (1 - l - r)) * rw - rw / 2, fy = (t + p.y() * (1 - t - b)) * rh - rh / 2;
    const double ang = -a.angle * M_PI / 180;   // undo the rotation
    const double sx = fx * std::cos(ang) - fy * std::sin(ang), sy = fx * std::sin(ang) + fy * std::cos(ang);
    return {(sx + W / 2) / W, (sy + H / 2) / H};
}

static QPointF orientedToFrame(const Adjust &a, QSizeF src, QPointF p);
static QSizeF orientedSizeF(const Adjust &a, QSizeF s) { return (a.rot90 % 2) ? QSizeF(s.height(), s.width()) : s; }

QPointF frameToSource(const Adjust &a, QSizeF src, QPointF p) {
    const QPointF o = frameToOriented(a, orientedSizeF(a, src), p);
    return oriented(a) ? orientPoint(a, o, true) : o;
}

QPointF sourceToFrame(const Adjust &a, QSizeF src, QPointF p) {
    return orientedToFrame(a, orientedSizeF(a, src), oriented(a) ? orientPoint(a, p, false) : p);
}

bool migrateMasks(Adjust &a, QSizeF src0) {
    const QSizeF src = orientedSizeF(a, src0);
    const double W = src.width(), H = src.height();
    if (W <= 0 || H <= 0) return false;
    double rw = W, rh = H;
    const double th = std::abs(a.angle) * M_PI / 180;
    if (std::abs(a.angle) > 1e-3) { const double scale = 1 / (std::cos(th) + std::sin(th) * std::max(W / H, H / W)); rw = W * scale; rh = H * scale; }
    const double fw = rw * (1 - std::clamp(a.cropL, 0.0, 45.0) / 100 - std::clamp(a.cropR, 0.0, 45.0) / 100),
                 fh = rh * (1 - std::clamp(a.cropT, 0.0, 45.0) / 100 - std::clamp(a.cropB, 0.0, 45.0) / 100);
    bool changed = false;
    for (Adjust::Mask &m : a.masks) {
        if (m.src) continue;
        changed = true;
        m.src = true;
        if (m.type == 1 || m.type == 2) {
            const QPointF p = frameToSource(a, src0, {m.a, m.b});
            if (m.type == 2) { const QPointF q = frameToSource(a, src0, {m.c, m.d}); m.c = q.x(); m.d = q.y(); }
            else { m.c *= fw / W; m.d *= fh / H; }
            m.a = p.x(); m.b = p.y();
        } else if (m.type == 3) {
            const double k = std::min(fw, fh) / std::min(W, H);
            for (Adjust::Dab &d : m.dabs) { const QPointF p = frameToSource(a, src0, {d.x, d.y}); d.x = p.x(); d.y = p.y(); d.r *= k; }
        }
    }
    return changed;
}

static QPointF orientedToFrame(const Adjust &a, QSizeF src, QPointF p) {
    const double W = src.width(), H = src.height();
    if (W <= 0 || H <= 0) return p;
    double rw = W, rh = H;
    const double th = std::abs(a.angle) * M_PI / 180;
    if (std::abs(a.angle) > 1e-3) { const double scale = 1 / (std::cos(th) + std::sin(th) * std::max(W / H, H / W)); rw = W * scale; rh = H * scale; }
    const double l = std::clamp(a.cropL, 0.0, 45.0) / 100, t = std::clamp(a.cropT, 0.0, 45.0) / 100;
    const double r = std::clamp(a.cropR, 0.0, 45.0) / 100, b = std::clamp(a.cropB, 0.0, 45.0) / 100;
    const double sx = p.x() * W - W / 2, sy = p.y() * H - H / 2, ang = a.angle * M_PI / 180;
    const double fx = sx * std::cos(ang) - sy * std::sin(ang) + rw / 2, fy = sx * std::sin(ang) + sy * std::cos(ang) + rh / 2;
    return {(fx / rw - l) / std::max(1e-6, 1 - l - r), (fy / rh - t) / std::max(1e-6, 1 - t - b)};
}

namespace {
// Mean colour (16-bit) of a ring r..1.4r around (cx,cy), in pixels.
std::array<double, 3> ringMean(const QImage &img, double cx, double cy, double r, double *var = nullptr) {
    std::array<double, 3> s{0, 0, 0};
    double s2 = 0;
    int n = 0;
    const int steps = std::max(16, int(r * 2));
    for (int ring = 0; ring < 3; ++ring) {
        const double rr = r * (1.1 + 0.15 * ring);
        for (int i = 0; i < steps; ++i) {
            const int x = int(cx + rr * std::cos(2 * M_PI * i / steps)), y = int(cy + rr * std::sin(2 * M_PI * i / steps));
            if (x < 0 || y < 0 || x >= img.width() || y >= img.height()) continue;
            const QRgba64 p = reinterpret_cast<const QRgba64 *>(img.constScanLine(y))[x];
            s[0] += p.red(); s[1] += p.green(); s[2] += p.blue(); s2 += double(p.green()) * p.green(); ++n;
        }
    }
    if (n == 0) return {0, 0, 0};
    for (double &v : s) v /= n;
    if (var) *var = s2 / n - s[1] * s[1];
    return s;
}
// Variance of the green channel inside a disc (lower = cleaner source).
double discVar(const QImage &img, double cx, double cy, double r) {
    double s = 0, s2 = 0; int n = 0;
    const int step = std::max(1, int(r / 8));
    for (int y = int(cy - r); y <= int(cy + r); y += step)
        for (int x = int(cx - r); x <= int(cx + r); x += step) {
            if (x < 0 || y < 0 || x >= img.width() || y >= img.height() || std::hypot(x - cx, y - cy) > r) continue;
            const double g = reinterpret_cast<const QRgba64 *>(img.constScanLine(y))[x].green();
            s += g; s2 += g * g; ++n;
        }
    return n ? s2 / n - (s / n) * (s / n) : 1e18;
}
}

QPointF autoSpotSource(const QImage &src, QPointF c, double r) {
    const QImage img = src.convertToFormat(QImage::Format_RGBX64);
    const double W = img.width(), H = img.height(), rp = std::max(1.0, r * std::min(W, H)), cx = c.x() * W, cy = c.y() * H;
    const std::array<double, 3> target = ringMean(img, cx, cy, rp);
    double best = 1e300;
    QPointF bestP(std::clamp((cx + 2.5 * rp) / W, 0.0, 1.0), c.y());
    for (double dist : {2.2, 3.0, 4.0})
        for (int i = 0; i < 12; ++i) {
            const double sx = cx + dist * rp * std::cos(2 * M_PI * i / 12), sy = cy + dist * rp * std::sin(2 * M_PI * i / 12);
            if (sx - rp < 0 || sy - rp < 0 || sx + rp >= W || sy + rp >= H) continue;
            const std::array<double, 3> m = ringMean(img, sx, sy, rp);
            const double colour = (m[0] - target[0]) * (m[0] - target[0]) + (m[1] - target[1]) * (m[1] - target[1]) + (m[2] - target[2]) * (m[2] - target[2]);
            const double cost = colour + 2 * discVar(img, sx, sy, rp) + dist * 1e4;
            if (cost < best) { best = cost; bestP = QPointF(sx / W, sy / H); }
        }
    return bestP;
}

void applySpots(QImage &img, const QVector<Adjust::Spot> &spots) {
    if (spots.isEmpty() || img.isNull()) return;
    const bool deep = img.depth() == 64;
    QImage work = img.convertToFormat(QImage::Format_RGBX64);
    const double W = work.width(), H = work.height(), shortEdge = std::min(W, H);
    for (const Adjust::Spot &sp : spots) {
        const double rp = std::max(1.0, sp.r * shortEdge), cx = sp.x * W, cy = sp.y * H, sx = sp.sx * W, sy = sp.sy * H;
        const double inner = 1 - sp.feather / 100, op = sp.opacity / 100;
        // Heal: shift the source's colour so its surroundings match the destination's (seamless low-frequency match).
        std::array<double, 3> off{0, 0, 0};
        if (!sp.clone) {
            const auto d = ringMean(work, cx, cy, rp), s = ringMean(work, sx, sy, rp);
            for (int i = 0; i < 3; ++i) off[size_t(i)] = d[size_t(i)] - s[size_t(i)];
        }
        const int x0 = std::max(0, int(cx - rp)), x1 = std::min(int(W) - 1, int(cx + rp) + 1);
        const int y0 = std::max(0, int(cy - rp)), y1 = std::min(int(H) - 1, int(cy + rp) + 1);
        if (x0 > x1 || y0 > y1) continue;
        // Sources read the image as it was before this spot: copy only the source disc's box
        // (bounded by the spot size), never the whole frame.
        const int qx0 = std::clamp(int(x0 + sx - cx), 0, int(W) - 1), qx1 = std::clamp(int(x1 + sx - cx), 0, int(W) - 1);
        const int qy0 = std::clamp(int(y0 + sy - cy), 0, int(H) - 1), qy1 = std::clamp(int(y1 + sy - cy), 0, int(H) - 1);
        const QImage before = work.copy(qx0, qy0, qx1 - qx0 + 1, qy1 - qy0 + 1);
        for (int y = y0; y <= y1; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(work.scanLine(y));
            for (int x = x0; x <= x1; ++x) {
                const double dist = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / rp;
                if (dist >= 1) continue;
                const double a = op * (dist <= inner ? 1 : 1 - smoothStep((dist - inner) / std::max(1e-6, 1 - inner)));
                const int qx = std::clamp(int(x + sx - cx), qx0, qx1), qy = std::clamp(int(y + sy - cy), qy0, qy1);
                const QRgba64 s = reinterpret_cast<const QRgba64 *>(before.constScanLine(qy - qy0))[qx - qx0];
                const double v[3] = {s.red() + off[0], s.green() + off[1], s.blue() + off[2]};
                row[x] = QRgba64::fromRgba64(to16(row[x].red() * (1 - a) + v[0] * a), to16(row[x].green() * (1 - a) + v[1] * a),
                                             to16(row[x].blue() * (1 - a) + v[2] * a), 65535);
            }
        }
    }
    img = deep ? work : work.convertToFormat(QImage::Format_RGB32);
}


// ---- 0.8.1 colour: HSL mixer, B&W mixer, colour grading, dehaze ----
namespace {
const double kBandHue[8] = {0, 30, 60, 120, 180, 240, 280, 320};

void rgbToHsl(double r, double g, double b, double &h, double &sat, double &l) {
    r /= 65535; g /= 65535; b /= 65535;
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    l = (mx + mn) / 2;
    sat = d < 1e-9 ? 0 : d / (1 - std::abs(2 * l - 1));
    if (d < 1e-9) { h = 0; return; }
    if (mx == r) h = 60 * std::fmod((g - b) / d, 6.0);
    else if (mx == g) h = 60 * ((b - r) / d + 2);
    else h = 60 * ((r - g) / d + 4);
    if (h < 0) h += 360;
}
double hue2rgb(double p, double q, double t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 1.0 / 2) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
}
void hslToRgb(double h, double sat, double l, double &r, double &g, double &b) {
    h = std::fmod(h + 360, 360) / 360;
    if (sat <= 1e-9) { r = g = b = l * 65535; return; }
    const double q = l < 0.5 ? l * (1 + sat) : l + sat - l * sat, pp = 2 * l - q;
    r = hue2rgb(pp, q, h + 1.0 / 3) * 65535;
    g = hue2rgb(pp, q, h) * 65535;
    b = hue2rgb(pp, q, h - 1.0 / 3) * 65535;
}
void bandWeights(double h, double w[8]) {
    for (int i = 0; i < 8; ++i) w[i] = 0;
    for (int i = 0; i < 8; ++i) {
        const int j = (i + 1) % 8;
        const double span = std::fmod(kBandHue[j] - kBandHue[i] + 360, 360);
        const double d = std::fmod(h - kBandHue[i] + 360, 360);
        if (d <= span) {
            const double t = d / span;
            w[i] = 0.5 + 0.5 * std::cos(M_PI * t);
            w[j] = 1 - w[i];
            return;
        }
    }
    w[0] = 1;
}
}   // namespace (reopened below)

int hueBand(double hue) {
    double w[8];
    bandWeights(hue, w);
    int best = 0;
    for (int i = 1; i < 8; ++i) if (w[i] > w[best]) best = i;
    return best;
}

void whiteBalanceFromPixel(Adjust &a, double r, double g, double b) {
    r = toLinear(r); g = toLinear(g); b = toLinear(b);
    if (r <= 0 || g <= 0 || b <= 0) return;
    const double S = g / r + g / b;
    const double t = (S - 2) / (kTint * (1 + S));
    const double gg = 1 - kTint * t;
    const double w = gg * (g / r - g / b) / (2 * kWarm);
    a.warmth = std::round(std::clamp(w, -100.0, 100.0));
    a.tint = std::round(std::clamp(t, -100.0, 100.0));
}

namespace {
double smoothGrade(double t) { t = std::clamp(t, 0.0, 1.0); return t * t * (3 - 2 * t); }

struct ColourOps {
    bool hsl = false, bw = false, grade = false;
    const double *hh, *hs, *hl, *bwm;
    double cgHue[3], cgSat[3], cgLum[3], blend, balance;
    explicit ColourOps(const Adjust &a)
        : hh(a.hslHue), hs(a.hslSat), hl(a.hslLum), bwm(a.bwMix), blend(a.cgBlend), balance(a.cgBalance) {
        for (int i = 0; i < 8; ++i) hsl |= a.hslHue[i] != 0 || a.hslSat[i] != 0 || a.hslLum[i] != 0;
        bw = a.bw;
        for (int i = 0; i < 3; ++i) { cgHue[i] = a.cgHue[i]; cgSat[i] = a.cgSat[i]; cgLum[i] = a.cgLum[i]; grade |= a.cgSat[i] != 0 || a.cgLum[i] != 0; }
    }
    explicit ColourOps(const Adjust::Mask &m)
        : hh(m.hslHue), hs(m.hslSat), hl(m.hslLum), bwm(nullptr), blend(50), balance(0) {
        for (int i = 0; i < 8; ++i) hsl |= m.hslHue[i] != 0 || m.hslSat[i] != 0 || m.hslLum[i] != 0;
        for (int i = 0; i < 3; ++i) cgHue[i] = cgSat[i] = cgLum[i] = 0;
    }
    bool any() const { return hsl || bw || grade; }
    void apply(double &r, double &g, double &b) const {
        double h, s, l;
        rgbToHsl(r, g, b, h, s, l);
        double w[8];
        for (int i = 0; i < 8; ++i) w[i] = 0;
        if ((hsl || bw) && s > 1e-4) bandWeights(h, w);
        if (hsl && s > 1e-4) {
            double dh = 0, ds = 0, dl = 0;
            for (int i = 0; i < 8; ++i) { dh += w[i] * hh[i]; ds += w[i] * hs[i]; dl += w[i] * hl[i]; }
            h += dh * 0.3;
            s = std::clamp(s * (1 + ds / 100), 0.0, 1.0);
            l = dl >= 0 ? l + (1 - l) * dl / 100 * 0.5 : l * (1 + dl / 100 * 0.5);
            hslToRgb(h, s, std::clamp(l, 0.0, 1.0), r, g, b);
        }
        if (bw) {
            double mix = 0;
            if (s > 1e-4) for (int i = 0; i < 8; ++i) mix += w[i] * bwm[i];
            const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            r = g = b = std::clamp(y / 65535 * (1 + mix / 100 * 0.6 * s), 0.0, 1.0) * 65535;
        }
        if (grade) {
            const double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 65535;
            const double width = 0.15 + 0.35 * blend / 100;
            const double pivot = 0.5 - balance / 100 * 0.25;
            const double ws = 1 - smoothGrade((lum - (pivot - width)) / std::max(1e-6, width));
            const double wh = smoothGrade((lum - pivot) / std::max(1e-6, width));
            const double wm = std::max(0.0, 1 - ws - wh);
            const double sum = std::max(1e-9, ws + wm + wh);
            const double wgt[3] = {ws / sum, wm / sum, wh / sum};
            for (int i = 0; i < 3; ++i) {
                if (cgSat[i] > 0) {
                    double c[3]; hslToRgb(cgHue[i], 1, 0.5, c[0], c[1], c[2]);
                    const double cl = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
                    const double amt = cgSat[i] / 100 * 0.35 * wgt[i];
                    r += (c[0] - cl) * amt; g += (c[1] - cl) * amt; b += (c[2] - cl) * amt;
                }
                if (cgLum[i] != 0) {
                    const double m = 1 + cgLum[i] / 100 * 0.5 * wgt[i];
                    r *= m; g *= m; b *= m;
                }
            }
        }
    }
};

// Dark-channel-lite dehaze. Positive removes haze (darker, richer), negative adds haze.
void applyDehaze(QImage &img, double amount, const float *map) {
    const int w = img.width(), h = img.height();
    const int rad = std::max(2, std::min(w, h) / 200);
    std::vector<float> dark(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const auto *row = reinterpret_cast<const QRgba64 *>(img.constScanLine(y));
        for (int x = 0; x < w; ++x) dark[size_t(y) * size_t(w) + size_t(x)] = float(std::min({row[x].red(), row[x].green(), row[x].blue()})) / 65535.f;
    }
    std::vector<float> mn(dark.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float m = 1;
            for (int j = -rad; j <= rad; j += rad)
                for (int i = -rad; i <= rad; i += rad)
                    m = std::min(m, dark[size_t(std::clamp(y + j, 0, h - 1)) * size_t(w) + size_t(std::clamp(x + i, 0, w - 1))]);
            mn[size_t(y) * size_t(w) + size_t(x)] = m;
        }
    std::vector<float> sample;
    for (size_t i = 0; i < mn.size(); i += std::max<size_t>(1, mn.size() / 20000)) sample.push_back(mn[i]);
    std::nth_element(sample.begin(), sample.begin() + sample.size() * 99 / 100, sample.end());
    const double air = std::clamp(double(sample[sample.size() * 99 / 100]), 0.5, 1.0);
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const double wgt = map ? map[i] : 1.0;
            if (wgt < 1e-3) continue;
            const double amt = amount * wgt;
            double out[3];
            const double in[3] = {row[x].red() / 65535.0, row[x].green() / 65535.0, row[x].blue() / 65535.0};
            if (amt > 0) {
                const double t = std::max(0.25, 1 - 0.85 * amt * mn[i] / air);
                for (int c = 0; c < 3; ++c) out[c] = (in[c] - air) / t + air;
            } else {
                const double t = 1 + amt * 0.6;
                for (int c = 0; c < 3; ++c) out[c] = in[c] * t + air * (1 - t);
            }
            row[x] = QRgba64::fromRgba64(to16(out[0] * 65535), to16(out[1] * 65535), to16(out[2] * 65535), 65535);
        }
    }
}
}

QImage applyAdjust(const QImage &src, const Adjust &a) { return applyAdjust(src, a, 0); }

quint32 photoSeed(const QString &path) {
    const QFileInfo fi(path);
    const QByteArray key = fi.fileName().toUtf8() + '|' + QByteArray::number(fi.size());
    quint32 hsh = 2166136261u;
    for (char c : key) { hsh ^= quint8(c); hsh *= 16777619u; }
    return hsh ? hsh : 1u;
}

QImage applyAdjust(const QImage &src, const Adjust &in, quint32 seed) {
    Adjust a = in;
    a.seed = seed;
    if (a.isIdentity() || src.isNull()) return src;
    const bool deep = src.depth() == 64;
    QImage img;
    QImage pre = src;   // original (healed) image: masks with src = true are drawn on it
    if (!a.spots.isEmpty()) applySpots(pre, a.spots);
    img = applyGeometry(pre, a).convertToFormat(QImage::Format_RGBX64);
    img.detach();
    const bool legacy = std::any_of(a.masks.begin(), a.masks.end(), [](const Adjust::Mask &m) { return !m.src; });
    const QImage maskRef = legacy ? img.copy() : QImage();   // what pre-0.6 masks were drawn on

    // Per-channel LUTs (14-bit index, 16-bit output): linear exposure + white
    // balance, then tone and the tone curve in gamma space.
    const double gain = std::pow(2.0, a.exposure);
    // Warmth +/-100 = +/-40% red/blue gain, tint +/-100 = +/-30% green (wide enough for indoor tungsten casts).
    const double wb[3] = {1 + a.warmth * kWarm + a.tint * kTint / 2, 1 - a.tint * kTint, 1 - a.warmth * kWarm + a.tint * kTint / 2};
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
            if (a.whites != 0) x += a.whites / 100 * 0.45 * x * x * x;
            if (a.blacks != 0) x += a.blacks / 100 * 0.45 * (1 - x) * (1 - x) * (1 - x);
            if (curve) x = evalCurve(ys, std::clamp(x, 0.0, 1.0));
            if (a.points.size() >= 2) x = evalPointCurve(a.points, std::clamp(x, 0.0, 1.0));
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
                const double skin = skinWeight(r, g, b);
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
    {
        const ColourOps ops(a);
        if (ops.any()) {
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                for (int x = 0; x < width; ++x) {
                    double r = row[x].red(), g = row[x].green(), b = row[x].blue();
                    ops.apply(r, g, b);
                    row[x] = QRgba64::fromRgba64(to16(r), to16(g), to16(b), 65535);
                }
            }
        }
        if (std::abs(a.dehaze) > 1e-6) applyDehaze(img, a.dehaze / 100, nullptr);
    }
    const int shortEdge = qMin(width, height);
    if (a.smooth > 1e-6) skinSmooth(img, std::clamp(a.smooth, 0.0, 100.0) / 100 * 0.85);
    if (std::abs(a.clarity) > 1e-6) localContrast(img, a.clarity / 100 * 0.8, qMax(2, shortEdge / 16), true);
    if (std::abs(a.texture) > 1e-6) localContrast(img, a.texture / 100 * 0.8, qMax(2, shortEdge / 300), false);
    for (const Adjust::Mask &m : a.masks) {
        std::vector<float> map;
        if (!m.src) map = maskMap(m, width, height, maskRef);
        else {
            // Draw in original-image space (at about the frame's resolution), then straighten and crop like the photo.
            const double k = std::min(1.0, 1.5 * std::max(width, height) / double(std::max(pre.width(), pre.height())));
            const int mw = std::max(1, int(std::lround(pre.width() * k))), mh = std::max(1, int(std::lround(pre.height() * k)));
            const QImage ref = (m.autoMask || m.type == 4) ? pre.scaled(mw, mh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : QImage();
            const std::vector<float> sm = maskMap(m, mw, mh, ref);
            QImage gm(mw, mh, QImage::Format_Grayscale16);
            for (int y = 0; y < mh; ++y) {
                auto *l = reinterpret_cast<quint16 *>(gm.scanLine(y));
                for (int x = 0; x < mw; ++x) l[x] = quint16(std::clamp(sm[size_t(y) * size_t(mw) + size_t(x)], 0.f, 1.f) * 65535.f + .5f);
            }
            gm = applyGeometry(gm, a).scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale16);
            map.resize(size_t(width) * size_t(height));
            for (int y = 0; y < height; ++y) {
                const auto *l = reinterpret_cast<const quint16 *>(gm.constScanLine(y));
                for (int x = 0; x < width; ++x) map[size_t(y) * size_t(width) + size_t(x)] = float(l[x]) / 65535.f;
            }
        }
        const float *const M = map.data();
        if (std::abs(m.warmth) > 1e-6 || std::abs(m.saturation) > 1e-6) {
            const double mw = m.warmth * kWarm, ms = m.saturation / 100;
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                for (int x = 0; x < width; ++x) {
                    const double wgt = M[size_t(y) * size_t(width) + size_t(x)];
                    if (wgt < 1e-3) continue;
                    double r = row[x].red() * (1 + mw * wgt), g = row[x].green(), b = row[x].blue() * (1 - mw * wgt);
                    const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b, k = 1 + ms * wgt;
                    r = l + (r - l) * k; g = l + (g - l) * k; b = l + (b - l) * k;
                    row[x] = QRgba64::fromRgba64(to16(r), to16(g), to16(b), 65535);
                }
            }
        }
        if (std::abs(m.exposure) > 1e-6 || std::abs(m.shadows) > 1e-6) {
            const double ev = m.exposure, sh = m.shadows / 100;
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                for (int x = 0; x < width; ++x) {
                    const double wgt = M[size_t(y) * size_t(width) + size_t(x)];
                    if (wgt < 1e-3) continue;
                    const double mg = std::pow(2.0, ev * wgt / 2.2);   // EV in gamma space
                    quint16 out[3];
                    const quint16 in[3] = {row[x].red(), row[x].green(), row[x].blue()};
                    for (int ci = 0; ci < 3; ++ci) {
                        double v = in[ci] / 65535.0 * mg;
                        v = std::clamp(v, 0.0, 1.0);
                        v += sh * wgt * 0.6 * v * (1 - v) * (1 - v);
                        out[ci] = to16(v * 65535);
                    }
                    row[x] = QRgba64::fromRgba64(out[0], out[1], out[2], 65535);
                }
            }
        }
        // 0.8.1: the other develop sliders, weighted by the mask.
        if (m.contrast != 0 || m.highlights != 0 || m.whites != 0 || m.blacks != 0 || m.tint != 0 || m.vibrance != 0) {
            const double con = m.contrast / 100, hi = m.highlights / 100, wh = m.whites / 100, bk = m.blacks / 100;
            const double tn = m.tint * kTint, vib = m.vibrance / 100;
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                for (int x = 0; x < width; ++x) {
                    const double wgt = M[size_t(y) * size_t(width) + size_t(x)];
                    if (wgt < 1e-3) continue;
                    double c[3] = {double(row[x].red()), double(row[x].green()), double(row[x].blue())};
                    if (tn != 0) { c[0] *= 1 + tn / 2 * wgt; c[1] *= 1 - tn * wgt; c[2] *= 1 + tn / 2 * wgt; }
                    for (int ci = 0; ci < 3; ++ci) {
                        double v = std::clamp(c[ci] / 65535.0, 0.0, 1.0);
                        v += hi * wgt * 0.6 * v * v * (1 - v);
                        const double sm = v * v * (3 - 2 * v);
                        v += con * wgt * 0.6 * (sm - v);
                        v += wh * wgt * 0.45 * v * v * v;
                        v += bk * wgt * 0.45 * (1 - v) * (1 - v) * (1 - v);
                        c[ci] = std::clamp(v, 0.0, 1.0) * 65535;
                    }
                    if (vib != 0) {
                        const double mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
                        const double chroma = mx > 0 ? (mx - mn) / mx : 0;
                        const double l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
                        const double k = 1 + vib * wgt * (1 - chroma);
                        for (int ci = 0; ci < 3; ++ci) c[ci] = l + (c[ci] - l) * k;
                    }
                    row[x] = QRgba64::fromRgba64(to16(c[0]), to16(c[1]), to16(c[2]), 65535);
                }
            }
        }
        {
            const ColourOps ops(m);
            if (ops.any()) {
#pragma omp parallel for schedule(static)
                for (int y = 0; y < height; ++y) {
                    auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                    for (int x = 0; x < width; ++x) {
                        const double wgt = M[size_t(y) * size_t(width) + size_t(x)];
                        if (wgt < 1e-3) continue;
                        double r = row[x].red(), g = row[x].green(), b = row[x].blue();
                        const double r0 = r, g0 = g, b0 = b;
                        ops.apply(r, g, b);
                        row[x] = QRgba64::fromRgba64(to16(r0 + (r - r0) * wgt), to16(g0 + (g - g0) * wgt), to16(b0 + (b - b0) * wgt), 65535);
                    }
                }
            }
        }
        if (std::abs(m.dehaze) > 1e-6) applyDehaze(img, m.dehaze / 100, M);
        if (std::abs(m.texture) > 1e-6) localContrast(img, m.texture / 100 * 0.8, qMax(2, shortEdge / 300), false, M);
        if (std::abs(m.clarity) > 1e-6) localContrast(img, m.clarity / 100 * 0.8, qMax(2, shortEdge / 16), true, M);
        if (m.smooth > 1e-6) skinSmooth(img, std::clamp(m.smooth, 0.0, 100.0) / 100, M, 1.0 / 25);
        if (m.sharpen > 1e-6) localContrast(img, m.sharpen / 100 * 1.5, qMax(2, shortEdge / 300), false, M);
        if (m.blur > 1e-6) {   // background blur: blend toward a blurred copy, radius grows with the amount
            const QImage soft = blurred(img, qMax(2, int(2 + m.blur / 100 * shortEdge / 40)));
            const double mix = std::min(1.0, m.blur / 25);
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                const auto *b = reinterpret_cast<const QRgba64 *>(soft.constScanLine(y));
                for (int x = 0; x < width; ++x) {
                    const double t = mix * M[size_t(y) * size_t(width) + size_t(x)];
                    if (t < 1e-4) continue;
                    row[x] = QRgba64::fromRgba64(to16(row[x].red() + t * (b[x].red() - row[x].red())),
                                                 to16(row[x].green() + t * (b[x].green() - row[x].green())),
                                                 to16(row[x].blue() + t * (b[x].blue() - row[x].blue())), 65535);
                }
            }
        }
    }
    // Finishing: split toning, vignette, grain (after masks, like a print).
    if (a.splitSh != 0 || a.splitHi != 0 || a.vignette != 0 || a.grain > 0) {
        const int W = img.width(), H = img.height();
        const double gs = a.grain / 100.0 * 0.07 * 65535.0, vg = a.vignette / 100.0 * 0.75;
        const double ss = std::abs(a.splitSh) / 100.0 * 0.12, sh = std::abs(a.splitHi) / 100.0 * 0.12;
        // Split tone colours: 0.7 used warm orange (+) or cool teal (-) by sign; 0.8 can pick any hue.
        auto toneColour = [](double hue, double signedAmount, double rgb[3]) {
            if (hue < 0) {
                const double sgn = signedAmount < 0 ? -1 : 1;
                rgb[0] = sgn; rgb[1] = 0.25 * sgn; rgb[2] = -sgn;
                return;
            }
            const double hr = hue * M_PI / 180;
            // Unit hue direction around grey, scaled like the 0.7 orange vector (length ~1.44).
            double cr = std::cos(hr), cg = std::cos(hr - 2 * M_PI / 3), cb = std::cos(hr + 2 * M_PI / 3);
            const double m = (cr + cg + cb) / 3;
            cr -= m; cg -= m; cb -= m;
            const double len = std::max(1e-6, std::sqrt(cr * cr + cg * cg + cb * cb));
            const double k = 1.4361 / len;
            rgb[0] = cr * k; rgb[1] = cg * k; rgb[2] = cb * k;
        };
        double cs[3], chh[3];
        toneColour(a.splitShHue, a.splitSh, cs);
        toneColour(a.splitHiHue, a.splitHi, chh);
        const double bal = std::clamp(a.splitBal, -100.0, 100.0) / 100.0;   // + favours highlights
        const double gexp = 1.0 + bal;                                     // shadow weight exponent
        const double hexp = 1.0 - bal;
        const bool legacySplit = a.splitShHue < 0 && a.splitHiHue < 0 && std::abs(bal) < 1e-9;
        // Grain: size relative to the 0.7 cell (short edge / 1200), roughness mixes fine and coarse octaves.
        const double cell0 = std::max(1.0, std::min(W, H) / 1200.0);
        const double cellF = std::max(0.5, cell0 * std::clamp(a.grainSize, 0.0, 100.0) / 25.0);
        const int cell = std::max(1, int(cellF));
        const bool legacyGrain = std::abs(a.grainSize - 25) < 1e-9 && std::abs(a.grainRough - 50) < 1e-9;   // default grain keeps the 0.7 pattern
        const double rough = std::clamp(a.grainRough, 0.0, 100.0) / 100.0;
        const quint32 gseed = a.seed;
        // Vignette shape.
        const bool legacyVig = std::abs(a.vigMid - 50) < 1e-9 && std::abs(a.vigRound) < 1e-9 && std::abs(a.vigFeather - 50) < 1e-9 && std::abs(a.vigHilite) < 1e-9;
        const double mid = std::clamp(a.vigMid, 0.0, 100.0) / 100.0, feather = std::clamp(a.vigFeather, 0.0, 100.0) / 100.0;
        const double roundness = std::clamp(a.vigRound, -100.0, 100.0) / 100.0, hp = std::clamp(a.vigHilite, 0.0, 100.0) / 100.0;
        const double aspect = double(W) / double(H);
        uchar *fbase = img.bits();
        const qsizetype fstride = img.bytesPerLine();
        auto hash = [](uint32_t x, uint32_t y, uint32_t sd) {
            uint32_t hsh = x * 73856093u ^ y * 19349663u ^ sd * 83492791u;
            hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
            return (double(hsh & 0xffff) / 65535.0 - 0.5) * 2;
        };
        // Value noise at a given cell size, bilinear between cell centres.
        auto vnoise = [&](double vx, double vy, double c, uint32_t sd) {
            const double gx = vx / c - 0.5, gy = vy / c - 0.5;
            const double fx = std::floor(gx), fy = std::floor(gy);
            const double tx = gx - fx, ty = gy - fy;
            const int ix = int(fx), iy = int(fy);
            const double n00 = hash(uint32_t(ix), uint32_t(iy), sd), n10 = hash(uint32_t(ix + 1), uint32_t(iy), sd);
            const double n01 = hash(uint32_t(ix), uint32_t(iy + 1), sd), n11 = hash(uint32_t(ix + 1), uint32_t(iy + 1), sd);
            return (n00 * (1 - tx) + n10 * tx) * (1 - ty) + (n01 * (1 - tx) + n11 * tx) * ty;
        };
#pragma omp parallel for schedule(static)
        for (int y = 0; y < H; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(fbase + y * fstride);
            const double dy = (y + 0.5) / H - 0.5;
            for (int x = 0; x < W; ++x) {
                double r = row[x].red(), g = row[x].green(), b = row[x].blue();
                const double lum = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 65535.0;
                if (legacySplit) {
                    const double ws = a.splitSh / 100.0 * 0.12 * (1 - lum) * (1 - lum), wh = a.splitHi / 100.0 * 0.12 * lum * lum;
                    const double t = (ws + wh) * 65535.0;
                    r += t; g += 0.25 * t; b -= t;
                } else {
                    const double ws = ss * std::pow(1 - lum, 2 * gexp), wh = sh * std::pow(lum, 2 * hexp);
                    r += (ws * cs[0] + wh * chh[0]) * 65535.0;
                    g += (ws * cs[1] + wh * chh[1]) * 65535.0;
                    b += (ws * cs[2] + wh * chh[2]) * 65535.0;
                }
                if (vg != 0) {
                    const double dx = (x + 0.5) / W - 0.5;
                    double d2;
                    if (legacyVig) d2 = std::min(1.0, (dx * dx + dy * dy) * 2.0);
                    else {
                        // Frame-shaped distance (0 centre, 1 corner) blended toward a circle by roundness > 0,
                        // or toward a rectangle by roundness < 0.
                        const double ex = dx * 2, ey = dy * 2;   // -1..1
                        const double ell = std::sqrt((ex * ex + ey * ey) / 2);
                        double shape = ell;
                        if (roundness > 0) {
                            const double px = dx * W, py = dy * H, half = 0.5 * std::hypot(double(W), double(H));
                            shape = ell + (std::hypot(px, py) / half - ell) * roundness;
                        } else if (roundness < 0) {
                            const double rect = std::max(std::abs(ex), std::abs(ey));
                            shape = ell + (rect - ell) * (-roundness);
                        }
                        (void)aspect;
                        shape = std::min(1.0, shape);
                        // Midpoint moves where the falloff starts; feather sets its width.
                        const double start = mid * 0.9;
                        const double fw = 0.15 + feather * 1.2;
                        const double t = std::clamp((shape - start) / fw, 0.0, 1.0);
                        d2 = t * t * (3 - 2 * t);
                        d2 = std::sqrt(d2);   // so d2*d2 below equals the smooth step
                    }
                    double f = vg > 0 ? 1 - vg * d2 * d2 : 1 - vg * d2 * d2 * 0.6;
                    if (!legacyVig && vg > 0 && hp > 0) f = 1 - (1 - f) * (1 - hp * lum * lum * lum);
                    r *= f; g *= f; b *= f;
                }
                if (gs > 0) {
                    double n;
                    if (legacyGrain) {
                        n = hash(uint32_t(x / cell), uint32_t(y / cell), 0);
                    } else {
                        const double fine = vnoise(x + 0.5, y + 0.5, std::max(0.7, cellF * 0.6), gseed ^ 0x9e3779b9u);
                        const double coarse = vnoise(x + 0.5, y + 0.5, cellF * 2.2, gseed ^ 0x85ebca6bu);
                        n = fine * (1 - rough) + coarse * rough;
                        n *= 1.6;   // interpolated noise has lower variance; bring it back toward 0.7 strength
                    }
                    n *= gs * (1 - 0.6 * std::abs(lum - 0.5) * 2);
                    r += n; g += n; b += n;   // luminance only
                }
                row[x] = QRgba64::fromRgba64(quint16(std::clamp(r, 0.0, 65535.0)), quint16(std::clamp(g, 0.0, 65535.0)),
                                             quint16(std::clamp(b, 0.0, 65535.0)), 65535);
            }
        }
    }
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
        const QString g = ts.readLine().trimmed();
        if (g.startsWith("groups=")) p.groups = g.mid(7).toInt() & SyncAll;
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
    f.write((p.name + '\n' + p.adjust.serialize() + '\n' + QStringLiteral("groups=%1").arg(p.groups) + '\n').toUtf8());
    return f.commit();
}

QVector<Preset> builtinPresets() {
    auto mk = [](const char *name, const char *s) { return Preset{QString::fromUtf8(name), Adjust::parse(QString::fromLatin1(s)), {}}; };
    // Each look is meant to be obvious at 100%: tone curve, contrast, colour and finishing. The self-test
    // checks every one moves a test image by a clear mean amount, so they cannot silently go weak.
    QVector<Preset> v{
        mk("Bright & airy", "ev=0.5;con=-20;hi=-55;sh=45;warm=4;vib=15;sat=-12;skinlum=10;c0=12;c25=6;c100=-4;shi=10;vig=-15"),
        mk("Warm skin", "warm=22;tint=5;vib=15;skinsat=-8;skinlum=8;sm=20;ssh=20;shi=28;c0=6;vig=10"),
        mk("Moody low-key", "ev=-0.45;con=35;hi=-40;sh=-25;warm=4;sat=-30;clar=18;c0=10;c25=-6;c100=-8;ssh=-25;shi=10;vig=45;grain=12;mask=1,0.5,0.5,0.42,0.45,70,1,-0.6,0,0,0,0,100,0,0,1"),
        mk("Clean beach", "ev=0.25;con=15;hi=-60;sh=25;warm=-4;vib=35;skinsat=-10;tex=12;c25=-3;c75=4"),
        mk("Soft glow", "ev=0.15;con=-28;hi=-30;sh=25;clar=-40;skinlum=8;sm=30;c0=10;shi=15;vig=15"),
        mk("Golden hour", "warm=24;tint=4;vib=22;hi=-30;sh=15;c0=8;skinsat=-5;ssh=20;shi=35;vig=20"),
        mk("Film matte", "con=-15;sat=-28;warm=4;c0=18;c25=6;c75=-3;c100=-12;ssh=-10;shi=12;grain=30;vig=12"),
        mk("Pool blue", "warm=-14;vib=40;skinsat=-15;skinlum=6;hi=-35;con=14;ssh=-25;c25=-3;c75=3"),
        mk("Classic B&W", "sat=-100;con=35;clar=20;c0=-4;c25=-4;c75=4;grain=15;vig=20"),
        mk("Skin retouch", "sm=60;tex=-15;skinsat=-8;skinlum=6"),
        mk("Sun-kissed swim", "ev=0.3;con=12;hi=-55;sh=30;warm=12;tint=2;vib=25;skinsat=-6;skinlum=8;sm=15;c0=6;shi=25;vig=10"),
        mk("Bright beach high-key", "ev=0.65;con=-12;hi=-75;sh=50;warm=2;vib=28;sat=-6;skinsat=-10;skinlum=10;c0=10;c100=-5"),
        mk("Window-light glow", "ev=0.15;con=-22;hi=-45;sh=25;warm=8;clar=-28;skinlum=8;sm=25;c0=10;shi=15;mask=1,0.5,0.45,0.5,0.55,80,1,-0.5,0,0,0,0,100,0,0,1"),
        mk("Low-key portrait", "ev=-0.5;con=30;hi=-30;sh=-22;warm=8;sat=-25;skinsat=-4;skinlum=5;sm=20;clar=10;c0=12;c100=-8;ssh=-12;shi=18;vig=35;mask=1,0.5,0.45,0.38,0.42,75,1,-0.9,0,0,0,0,100,0,0,1"),
        // 0.7: distinct popular looks
        mk("Golden-hour glow", "ev=0.15;warm=30;tint=6;vib=20;con=-8;hi=-40;sh=20;clar=-15;c0=12;ssh=25;shi=45;vig=25;sm=10"),
        mk("Clean bright commercial", "ev=0.45;con=18;hi=-50;sh=35;warm=-2;vib=18;sat=4;tex=15;clar=10;c25=-3;c75=5;skinlum=6"),
        mk("Dark & dramatic", "ev=-0.6;con=45;hi=-50;sh=-35;sat=-35;clar=30;c0=4;c25=-10;c75=4;c100=-6;ssh=-15;vig=60;grain=10"),
        mk("Soft matte film", "ev=0.1;con=-25;sat=-20;warm=6;c0=24;c25=8;c75=-4;c100=-16;ssh=-15;shi=20;grain=40;vig=15;clar=-10"),
        mk("Cinematic teal & orange", "con=25;sat=-10;vib=25;warm=4;hi=-25;sh=10;c0=6;c100=-6;ssh=-55;shi=45;vig=30;skinsat=5"),
        mk("High-contrast B&W", "sat=-100;con=60;clar=35;hi=-20;sh=-20;c0=-6;c25=-8;c75=8;c100=4;grain=25;vig=30"),
        // 0.8.1: Russell's looks
        mk("Phoenix Sun", "hi=-60;sh=30;wh=-10;warm=8;hs=0,-5,0,0,0,0,0,0;hl=0,8,0,0,0,0,0,0;dh=5"),
        mk("Pool Blue", "hs=0,0,0,0,15,15,0,0;hh=0,0,0,0,-8,-6,0,0;hl=0,10,0,0,0,0,0,0;con=8"),
        mk("Golden Hour", "warm=20;tint=5;vib=10;cg=40,25,0,0,0,0,45,30,0,50,0;c100=-6"),
        mk("SI Clean", "ev=0.3;con=10;vib=10;c25=-4;c75=5"),
        mk("Desert Matte", "c0=8;sat=-10;cg=45,12,0,40,10,0,0,0,0,50,0;grain=15"),
        mk("Window Soft", "con=-10;hi=-30;sh=20;warm=6;hl=0,5,0,0,0,0,0,0;vig=-10"),
        mk("Low Key", "ev=-0.5;bk=-20;sh=-10;con=15;vig=-25;warm=6"),
        mk("Hotel Night", "warm=12;tint=2;cg=220,22,0,0,0,0,42,20,0,50,0;grain=20"),
        mk("Classic B&W mixer", "bw=1;bwm=10,15,0,0,0,-5,0,0;con=20;grain=25;gsz=25"),
        mk("Film Portra", "c0=18;warm=10;sat=-8;cg=120,8,0,0,0,0,0,0,0,50,0;grain=20"),
        mk("Matte Lace", "c0=12;sat=-15;hs=0,15,0,0,0,0,0,0;con=-8"),
    };
    // Built-in looks that include a mask keep it; the others never touch masks.
    for (Preset &p : v) if (!p.adjust.masks.isEmpty()) p.groups |= SyncMasks;
    return v;
}

Adjust scaleAdjust(const Adjust &look, double k) {
    Adjust o = look;
    for (const Field &f : kFields) o.*(f.member) = look.*(f.member) * k;
    for (int i = 0; i < 5; ++i) o.curve[i] = look.curve[i] * k;
    o.saturation = std::max(-100.0, o.saturation);
    o.smooth = std::clamp(o.smooth, 0.0, 100.0); o.grain = std::clamp(o.grain, 0.0, 100.0);
    o.whites *= k; o.blacks *= k; o.dehaze *= k;
    for (int i = 0; i < 8; ++i) { o.hslHue[i] *= k; o.hslSat[i] *= k; o.hslLum[i] *= k; o.bwMix[i] *= k; }
    for (int i = 0; i < 3; ++i) { o.cgSat[i] = std::clamp(o.cgSat[i] * k, 0.0, 100.0); o.cgLum[i] *= k; }
    for (Adjust::Mask &m : o.masks) { m.exposure *= k; m.shadows *= k; m.clarity *= k; m.warmth *= k; m.saturation *= k; m.smooth *= k; m.sharpen *= k; m.blur *= k;
        m.contrast *= k; m.highlights *= k; m.whites *= k; m.blacks *= k; m.tint *= k; m.vibrance *= k; m.texture *= k; m.dehaze *= k;
        for (int i = 0; i < 8; ++i) { m.hslHue[i] *= k; m.hslSat[i] *= k; m.hslLum[i] *= k; }
    }
    return o;
}

Adjust syncAdjust(Adjust dst, const Adjust &src, int g) {
    if (g & SyncLight) { dst.exposure = src.exposure; dst.contrast = src.contrast; dst.highlights = src.highlights; dst.shadows = src.shadows; dst.whites = src.whites; dst.blacks = src.blacks; }
    if (g & SyncCurve) { for (int i = 0; i < 5; ++i) dst.curve[i] = src.curve[i]; dst.points = src.points; }
    if (g & SyncColour) {
        dst.warmth = src.warmth; dst.tint = src.tint; dst.saturation = src.saturation; dst.vibrance = src.vibrance;
        dst.skinSat = src.skinSat; dst.skinLum = src.skinLum; dst.splitSh = src.splitSh; dst.splitHi = src.splitHi;
        dst.splitShHue = src.splitShHue; dst.splitHiHue = src.splitHiHue; dst.splitBal = src.splitBal;
        dst.dehaze = src.dehaze; dst.bw = src.bw;
        for (int i = 0; i < 8; ++i) { dst.hslHue[i] = src.hslHue[i]; dst.hslSat[i] = src.hslSat[i]; dst.hslLum[i] = src.hslLum[i]; dst.bwMix[i] = src.bwMix[i]; }
        for (int i = 0; i < 3; ++i) { dst.cgHue[i] = src.cgHue[i]; dst.cgSat[i] = src.cgSat[i]; dst.cgLum[i] = src.cgLum[i]; }
        dst.cgBlend = src.cgBlend; dst.cgBalance = src.cgBalance;
    }
    if (g & SyncPresence) {
        dst.clarity = src.clarity; dst.texture = src.texture; dst.smooth = src.smooth; dst.grain = src.grain; dst.vignette = src.vignette;
        dst.vigMid = src.vigMid; dst.vigRound = src.vigRound; dst.vigFeather = src.vigFeather; dst.vigHilite = src.vigHilite;
        dst.grainSize = src.grainSize; dst.grainRough = src.grainRough;
    }
    if (g & SyncCrop) {
        dst.angle = src.angle; dst.cropL = src.cropL; dst.cropT = src.cropT; dst.cropR = src.cropR; dst.cropB = src.cropB;
        dst.rot90 = src.rot90; dst.flipH = src.flipH; dst.flipV = src.flipV;
    }
    if (g & SyncMasks) dst.masks = src.masks;
    if (g & SyncSpots) dst.spots = src.spots;   // spots are per photo: off unless picked
    return dst;
}

double skinWeight16(double r, double g, double b) { return skinWeight(r, g, b); }

QImage sharpenOutputMasked(const QImage &src, double amount, const std::vector<float> *skin) {
    if (amount <= 0 || src.isNull() || src.width() < 3 || src.height() < 3) return src;
    const bool deep = src.depth() == 64;
    const QImage in = src.convertToFormat(QImage::Format_RGBX64);
    QImage out(in.size(), QImage::Format_RGBX64);
    const double k = amount / 100 * 1.2;
    const int w = in.width(), h = in.height();
    const bool haveSkin = skin && skin->size() == size_t(w) * size_t(h);
    // Edge mask from the local gradient of luminance (3x3 Sobel), normalised to the frame's own strong edges.
    std::vector<float> lum(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const auto *row = reinterpret_cast<const QRgba64 *>(in.constScanLine(y));
        for (int x = 0; x < w; ++x) lum[size_t(y) * size_t(w) + size_t(x)] = float(luma16(row[x]));
    }
    std::vector<float> grad(lum.size());
    std::vector<float> sample;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            auto L = [&](int xx, int yy) { return lum[size_t(std::clamp(yy, 0, h - 1)) * size_t(w) + size_t(std::clamp(xx, 0, w - 1))]; };
            const float gx = (L(x + 1, y - 1) + 2 * L(x + 1, y) + L(x + 1, y + 1)) - (L(x - 1, y - 1) + 2 * L(x - 1, y) + L(x - 1, y + 1));
            const float gy = (L(x - 1, y + 1) + 2 * L(x, y + 1) + L(x + 1, y + 1)) - (L(x - 1, y - 1) + 2 * L(x, y - 1) + L(x + 1, y - 1));
            grad[size_t(y) * size_t(w) + size_t(x)] = std::hypot(gx, gy);
        }
    for (size_t i = 0; i < grad.size(); i += std::max<size_t>(1, grad.size() / 20000)) sample.push_back(grad[i]);
    std::nth_element(sample.begin(), sample.begin() + sample.size() * 9 / 10, sample.end());
    const float strong = std::max(1.f, sample[sample.size() * 9 / 10]);
    // Coarse edges: blur the luminance first, so skin texture (pores, fine hair) is not taken for an edge.
    const int rad = std::max(1, std::min(w, h) / 700);
    std::vector<float> blurL(lum.size()), tmpL(lum.size());
    {
        const float norm = 1.f / float(2 * rad + 1);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float acc = 0;
                for (int k = -rad; k <= rad; ++k) acc += lum[size_t(y) * size_t(w) + size_t(std::clamp(x + k, 0, w - 1))];
                tmpL[size_t(y) * size_t(w) + size_t(x)] = acc * norm;
            }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float acc = 0;
                for (int k = -rad; k <= rad; ++k) acc += tmpL[size_t(std::clamp(y + k, 0, h - 1)) * size_t(w) + size_t(x)];
                blurL[size_t(y) * size_t(w) + size_t(x)] = acc * norm;
            }
    }
    std::vector<float> coarse(lum.size());
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            auto L = [&](int xx, int yy) { return blurL[size_t(std::clamp(yy, 0, h - 1)) * size_t(w) + size_t(std::clamp(xx, 0, w - 1))]; };
            const float gx = (L(x + 1, y - 1) + 2 * L(x + 1, y) + L(x + 1, y + 1)) - (L(x - 1, y - 1) + 2 * L(x - 1, y) + L(x - 1, y + 1));
            const float gy = (L(x - 1, y + 1) + 2 * L(x, y + 1) + L(x + 1, y + 1)) - (L(x - 1, y - 1) + 2 * L(x, y - 1) + L(x + 1, y - 1));
            coarse[size_t(y) * size_t(w) + size_t(x)] = std::hypot(gx, gy);
        }
    uchar *const base = out.bits();
    const qsizetype stride = out.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const QRgba64 *rows[3];
        for (int j = 0; j < 3; ++j) rows[j] = reinterpret_cast<const QRgba64 *>(in.constScanLine(std::clamp(y + j - 1, 0, h - 1)));
        auto *o = reinterpret_cast<QRgba64 *>(base + y * stride);
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const double e = std::clamp(double(grad[i]) / (0.35 * strong), 0.0, 1.0);
            double edge = e * e * (3 - 2 * e);   // 0 on flat skin, 1 on edges
            edge = 0.15 + 0.85 * edge;           // a whisper of sharpening stays on flat areas that are not skin
            const QRgba64 &p = rows[1][x];
            const double sw = std::clamp(haveSkin ? double((*skin)[i]) : skinWeight(p.red(), p.green(), p.blue()), 0.0, 1.0);
            const double ce = std::clamp(double(coarse[i]) / (0.30 * strong), 0.0, 1.0);
            const double coarseEdge = ce * ce * (3 - 2 * ce);   // real contours only, not texture
            // Skin: sharpen only coarse edges, and fade out fully as the skin weight rises.
            const double t = std::clamp((sw - 0.25) / 0.35, 0.0, 1.0);
            const double skinness = t * t * (3 - 2 * t);          // 1 once the pixel is clearly skin
            const double skinEdge = coarseEdge * (1 - skinness);  // contours keep some sharpening, texture none
            const double wgt = edge * (1 - skinness) + skinEdge * skinness;
            double sum[3] = {0, 0, 0};
            for (int j = 0; j < 3; ++j)
                for (int ii = -1; ii <= 1; ++ii) {
                    const QRgba64 &q = rows[j][std::clamp(x + ii, 0, w - 1)];
                    sum[0] += q.red(); sum[1] += q.green(); sum[2] += q.blue();
                }
            const double kk = k * wgt;
            o[x] = QRgba64::fromRgba64(to16(p.red() + kk * (p.red() - sum[0] / 9)), to16(p.green() + kk * (p.green() - sum[1] / 9)),
                                       to16(p.blue() + kk * (p.blue() - sum[2] / 9)), 65535);
        }
    }
    return deep ? out : out.convertToFormat(QImage::Format_RGB32);
}

QSize exportSize(QSize full, int longEdge, int boxW, int boxH) {
    if (full.isEmpty()) return full;
    if (boxW > 0 && boxH > 0) return QSize(boxW, boxH);
    if (longEdge > 0 && qMax(full.width(), full.height()) > longEdge) {
        QSize s = full.scaled(longEdge, longEdge, Qt::KeepAspectRatio);
        return QSize(qMax(1, s.width()), qMax(1, s.height()));
    }
    return full;
}

QImage renderDeveloped(const QImage &src, const Adjust &a, QSize outSize, quint32 seed) {
    if (src.isNull()) return src;
    const QSize full = developedSize(a, src.size());
    QImage in = src;
    if (!outSize.isEmpty() && qMax(outSize.width(), outSize.height()) < qMax(full.width(), full.height())) {
        // Scale the original so the developed frame lands on the output size: spots and masks are
        // normalised to the original, so they follow, and local contrast is computed at the output size.
        const double k = double(qMax(outSize.width(), outSize.height())) / double(qMax(full.width(), full.height()));
        in = src.scaled(qMax(1, int(std::lround(src.width() * k))), qMax(1, int(std::lround(src.height() * k))), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    QImage out = applyAdjust(in, a, seed);
    if (!outSize.isEmpty() && out.size() != outSize) {
        if (outSize.width() <= out.width() && outSize.height() <= out.height() &&
            std::abs(double(out.width()) / out.height() - double(outSize.width()) / outSize.height()) > 0.005) {
            // Exact box with another aspect: cover and centre-crop.
            QImage c = out.scaled(outSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            out = c.copy((c.width() - outSize.width()) / 2, (c.height() - outSize.height()) / 2, outSize.width(), outSize.height());
        } else {
            out = out.scaled(outSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
    }
    return out;
}
