#include "develop.h"
#include <QElapsedTimer>
#include <cstdio>
#include <cstdlib>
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
#include <omp.h>
#include <QMutex>
#include <QMutexLocker>
#include <QCryptographicHash>
#include <QUrl>
#include <QHash>
#include <QCoreApplication>
#include <QDateTime>

namespace {
struct Field { const char *key; double Adjust::*member; };
struct LocalField { const char *key; double LocalAdjust::*member; int group; bool limited; bool positive; };
// group: bit index used by sync, same as SyncGroup (1 light, 4 colour, 8 presence)
const std::array<LocalField, 18> kLocalFields{{
    {"ev", &LocalAdjust::exposure, 1, false, false}, {"con", &LocalAdjust::contrast, 1, false, false},
    {"hi", &LocalAdjust::highlights, 1, false, false}, {"sh", &LocalAdjust::shadows, 1, false, false},
    {"warm", &LocalAdjust::warmth, 4, false, false}, {"tint", &LocalAdjust::tint, 4, false, false},
    {"sat", &LocalAdjust::saturation, 4, false, false}, {"vib", &LocalAdjust::vibrance, 4, false, false},
    {"skinsat", &LocalAdjust::skinSat, 4, false, false}, {"skinlum", &LocalAdjust::skinLum, 4, false, false},
    {"clar", &LocalAdjust::clarity, 8, false, false}, {"tex", &LocalAdjust::texture, 8, false, false},
    {"sm", &LocalAdjust::smooth, 8, false, false},
    {"wh", &LocalAdjust::whites, 1, true, false}, {"bk", &LocalAdjust::blacks, 1, true, false},
    {"dh", &LocalAdjust::dehaze, 4, true, false},
    {"sharp", &LocalAdjust::sharpen, 8, false, true}, {"blur", &LocalAdjust::blur, 8, false, true}}};
struct LocalArray { const char *key; double (LocalAdjust::*member)[8]; };
const std::array<LocalArray, 3> kLocalArrays{{{"hh", &LocalAdjust::hslHue}, {"hs", &LocalAdjust::hslSat}, {"hl", &LocalAdjust::hslLum}}};
const std::array<Field, 9> kFields{{
    {"ang", &Adjust::angle}, {"cl", &Adjust::cropL}, {"ct", &Adjust::cropT}, {"cr", &Adjust::cropR}, {"cb", &Adjust::cropB},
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

QStringList LocalAdjust::write(bool) const {
    QStringList out;
    for (const LocalField &f : kLocalFields)
        if (std::abs(this->*f.member) > 1e-6) out << QString::fromLatin1(f.key) + '=' + QString::number(this->*f.member, 'g', 6);
    if (std::abs(bodySmooth - 100.0) > 1e-6) out << QStringLiteral("bsm=") + QString::number(bodySmooth, 'g', 6);
    for (const LocalArray &f : kLocalArrays) {
        const double *v = this->*f.member;
        bool any = false;
        for (int i = 0; i < 8; ++i) any |= std::abs(v[i]) > 1e-6;
        if (!any) continue;
        QStringList l;
        for (int i = 0; i < 8; ++i) l << QString::number(v[i], 'g', 4);
        out << QString::fromLatin1(f.key) + '=' + l.join(',');
    }
    return out;
}

bool LocalAdjust::read(const QString &key, const QString &value) {
    if (key == QLatin1String("bsm")) { bodySmooth = std::clamp(value.toDouble(), 0.0, 100.0); return true; }
    for (const LocalField &f : kLocalFields)
        if (key == QLatin1String(f.key)) {
            const double v = value.toDouble();
            this->*f.member = f.limited ? std::clamp(v, -100.0, 100.0) : f.positive ? std::clamp(v, 0.0, 100.0) : v;
            return true;
        }
    for (const LocalArray &f : kLocalArrays)
        if (key == QLatin1String(f.key)) {
            const QStringList l = value.split(',');
            double *v = this->*f.member;
            for (int i = 0; i < 8 && i < l.size(); ++i) v[i] = std::clamp(l[i].toDouble(), -100.0, 100.0);
            return true;
        }
    return false;
}

void LocalAdjust::scale(double k, double smoothMax) {
    for (const LocalField &f : kLocalFields) this->*f.member *= k;
    for (const LocalArray &f : kLocalArrays)
        for (int i = 0; i < 8; ++i) (this->*f.member)[i] *= k;
    saturation = std::max(-100.0, saturation);
    smooth = std::clamp(smooth, 0.0, smoothMax);
}

bool LocalAdjust::hasTone() const {
    return exposure != 0 || contrast != 0 || highlights != 0 || shadows != 0 || whites != 0 || blacks != 0
        || warmth != 0 || tint != 0 || saturation != 0 || vibrance != 0 || skinSat != 0 || skinLum != 0;
}

bool Adjust::isIdentity() const { return serialize().isEmpty(); }

QString Adjust::serialize() const {
    QStringList parts = local.write();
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
    for (int mi = 0; mi < masks.size(); ++mi) {
        const Mask &m = masks[mi];
        // Geometry only; the adjustments follow in ml=, written by the same LocalAdjust serializer as the global edit.
        QStringList ml;
        for (double v : {double(m.type), m.a, m.b, m.c, m.d, m.feather, m.invert ? 1.0 : 0.0, 0.0, 0.0, 0.0,
                         0.0, 0.0, m.density, m.autoMask ? 1.0 : 0.0, double(m.ai), m.src ? 1.0 : 0.0})
            ml << QString::number(v, 'g', 4);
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
    if (bw) parts << QStringLiteral("bw=1");
    {
        bool any = false;
        for (int i = 0; i < 8; ++i) any |= std::abs(bwMix[i]) > 1e-6;
        if (any) {
            QStringList l;
            for (int i = 0; i < 8; ++i) l << QString::number(bwMix[i], 'g', 4);
            parts << QStringLiteral("bwm=") + l.join(',');
        }
    }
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
        const QStringList l = masks[mi].local.write();
        if (!l.isEmpty()) parts << QStringLiteral("ml=%1|").arg(mi) + l.join('|');
    }
    if (!lut.isEmpty()) {
        parts << QStringLiteral("lut=") + QString::fromLatin1(QUrl::toPercentEncoding(lut));
        if (std::abs(lutAmount - 100.0) > 1e-6) parts << QStringLiteral("luta=") + QString::number(lutAmount, 'g', 6);
        if (!lutHash.isEmpty()) parts << QStringLiteral("luth=") + lutHash;
    }
    if (lensBlur > 1e-6) {
        parts << QStringLiteral("lblur=") + QString::number(lensBlur, 'g', 6);
        if (lensFocus >= 0) parts << QStringLiteral("lfoc=") + QString::number(lensFocus, 'g', 6);
        if (lensFocusX >= 0 && lensFocusY >= 0)
            parts << QStringLiteral("lfx=") + QString::number(lensFocusX, 'f', 4) << QStringLiteral("lfy=") + QString::number(lensFocusY, 'f', 4);
        if (std::abs(lensBokeh - 25.0) > 1e-6) parts << QStringLiteral("lbok=") + QString::number(lensBokeh, 'g', 6);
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
    a.local.bodySmooth = 100;   // files saved before 0.8.2 omit bsm= and meant 100
    for (const QString &kv : s.split(';', Qt::SkipEmptyParts)) {
        const QString k = kv.section('=', 0, 0).trimmed();
        const double v = kv.section('=', 1).toDouble();
        a.local.read(k, kv.section('=', 1));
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
                m.local.bodySmooth = 100;   // masks saved before 0.8.2 omit bsm= and meant 100
                m.src = f.size() >= 16 && f[15].toInt() == 1;
                // 0.8.0 and earlier stored these adjustments inside mask=; read them through LocalAdjust.
                if (f.size() == 19) {
                    m.local.read(QStringLiteral("sm"), QString::number(std::clamp(f[16].toDouble(), 0.0, 100.0), 'g', 17));
                    m.local.read(QStringLiteral("sharp"), f[17]);
                    m.local.read(QStringLiteral("blur"), f[18]);
                }   // older masks are in cropped-frame coordinates
                m.type = std::clamp(f[0].toInt(), 1, 4);
                m.a = f[1].toDouble(); m.b = f[2].toDouble(); m.c = f[3].toDouble(); m.d = f[4].toDouble();
                m.feather = std::clamp(f[5].toDouble(), 0.0, 100.0); m.invert = f[6].toInt() != 0;
                m.local.read("ev", f[7]); m.local.read("sh", f[8]); m.local.read("clar", f[9]);
                if (f.size() >= 15) {
                    m.local.read("warm", f[10]); m.local.read("sat", f[11]);
                    m.density = std::clamp(f[12].toDouble(), 0.0, 100.0); m.autoMask = f[13].toInt() != 0;
                    m.ai = std::clamp(f[14].toInt(), aiCode(AiMaskKind::None), aiCode(AiMaskKind::Remove));
                }
                if (m.type == 3 || m.type == 4)
                    for (const QString &ds : body.section('|', 1).split('/', Qt::SkipEmptyParts)) {
                        const QStringList d = ds.split(':');
                        if (d.size() == 6 && m.dabs.size() < 20000)
                            m.dabs.push_back({d[0].toDouble(), d[1].toDouble(), std::clamp(d[2].toDouble(), 0.0005, 1.0),
                                              std::clamp(d[3].toDouble(), 0.0, 100.0), std::clamp(d[4].toDouble(), 0.0, 100.0), d[5] == QLatin1String("1")});
                    }
                if (m.type == 4 && isAi(m.ai, AiMaskKind::None)) m.ai = aiCode(AiMaskKind::Subject);
                a.masks.push_back(m);
            }
        }
        auto readArr = [&](double *dst) {
            const QStringList f = kv.section('=', 1).split(',');
            for (int i = 0; i < 8 && i < f.size(); ++i) dst[i] = std::clamp(f[i].toDouble(), -100.0, 100.0);
        };
        if (k == QLatin1String("lut")) a.lut = QUrl::fromPercentEncoding(kv.section('=', 1).toLatin1());
        if (k == QLatin1String("luta")) a.lutAmount = std::clamp(v, 0.0, 100.0);
        if (k == QLatin1String("luth")) a.lutHash = kv.section('=', 1).trimmed();
        if (k == QLatin1String("lblur")) a.lensBlur = std::clamp(v, 0.0, 100.0);
        if (k == QLatin1String("lfoc")) a.lensFocus = std::clamp(v, -1.0, 100.0);
        if (k == QLatin1String("lfx")) a.lensFocusX = std::clamp(v, -1.0, 1.0);
        if (k == QLatin1String("lfy")) a.lensFocusY = std::clamp(v, -1.0, 1.0);
        if (k == QLatin1String("lbok")) a.lensBokeh = std::clamp(v, 0.0, 100.0);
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
        if (k == QLatin1String("ml")) {
            const QStringList f = kv.section('=', 1).split('|');
            bool ok = false;
            const int mi = f[0].toInt(&ok);
            if (ok && mi >= 0 && mi < a.masks.size())
                for (int i = 1; i < f.size(); ++i)
                    a.masks[mi].local.read(f[i].section('=', 0, 0).trimmed(), f[i].section('=', 1));
        }
        if (k == QLatin1String("mx")) {   // earlier 0.8.1 checkpoint format
            const QStringList f = kv.section('=', 1).split(',');
            const int mi = f[0].toInt();
            if (mi >= 0 && mi < a.masks.size()) {
                LocalAdjust &m = a.masks[mi].local;
                const char *keys[8] = {"con", "hi", "wh", "bk", "tint", "vib", "tex", "dh"};
                for (int i = 0; i < 8 && i + 1 < f.size(); ++i)
                    m.read(QLatin1String(keys[i]), QString::number(std::clamp(f[i + 1].toDouble(), -100.0, 100.0), 'g', 17));
                for (int j = 0; j < 3; ++j)
                    if (9 + 8 * j < f.size()) m.read(QLatin1String(kLocalArrays[size_t(j)].key), f.mid(9 + 8 * j, 8).join(','));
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
    a.local.warmth = std::round(std::clamp(w, -100.0, 100.0));
    a.local.tint = std::round(std::clamp(t, -100.0, 100.0));
}

void autoTone(Adjust &a, const QImage &img) {
    std::vector<double> lum;
    samplePixels(img, [&](double r, double g, double b) { lum.push_back(0.2126 * r + 0.7152 * g + 0.0722 * b); });
    if (lum.size() < 16) return;
    std::sort(lum.begin(), lum.end());
    auto pct = [&](double q) { return lum[size_t(q * double(lum.size() - 1))]; };
    const double med = std::max(0.01, pct(0.5)), lo = pct(0.02), hi = pct(0.99);
    a.local.exposure = std::round(std::clamp(std::log2(0.2 / toLinear(med)) * 0.8, -2.0, 2.0) * 100) / 100;
    a.local.highlights = hi > 0.96 ? -40 : hi < 0.8 ? 20 : 0;
    a.local.shadows = lo < 0.03 ? 25 : 0;
    a.local.contrast = pct(0.95) - pct(0.05) < 0.45 ? 15 : 0;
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

// Skin weight 0..1 for 16-bit RGB: warm peach/tan/rose hues (R >= G, R >= B, hue in [-18, +30] deg)
// plus BT.601 Cr > 131 so hard-sun skin with cool sky fill (B slightly > G) is detected while
// neutral/cool rock and dark fabric stay excluded.
inline double skinWeight(double r, double g, double b) {
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    const double d = mx - mn;
    if (!(r >= g && r >= b && d > 257)) return 0;
    const double chroma = mx > 0 ? d / mx : 0;
    const double hue = 60.0 * (g - b) / d;   // wrapped: -60..+60 when R is max
    const double dist = hue < -18.0 ? -18.0 - hue : (hue > 30.0 ? hue - 30.0 : 0.0);
    const double hw = std::exp(-((dist / 10.0) * (dist / 10.0)));
    const double cr = 128.0 + (0.5 * r - 0.418688 * g - 0.081312 * b) / 257.0;
    const double crw = std::clamp((cr - 131.0) / 5.0, 0.0, 1.0);
    return hw * std::min(1.0, chroma * 4.0) * crw;
}

// Output sharpening keeps the narrower warm-skin detector, so red lips and eyes are still sharpened,
// and adds the cooler, less saturated skin seen in hard sun.
inline double sharpenSkinWeight(double r, double g, double b) {
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    const double d = mx - mn;
    if (d <= 257 || mx <= 0) return 0;
    const double chroma = d / mx;
    double warm = 0;
    if (r >= g && g >= b) {
        const double hue = 60 * (g - b) / (r - b);
        warm = std::exp(-((hue - 25) / 13) * ((hue - 25) / 13)) * std::min(1.0, chroma * 4);
    }
    const double cool = std::clamp((0.50 - chroma) / 0.10, 0.0, 1.0);
    return std::max(warm, skinWeight(r, g, b) * cool);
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

namespace {
FaceFn g_faces = nullptr;

// ---- 0.8.2 three-band skin smoothing -------------------------------------
// Bands are split in CIE L* with edge-aware guided filters, and the radii
// follow the subject (face width, else person height), not the megapixels.
//   fine = L - G(rf)      pores, kept at 1.0
//   mid  = G(rf) - G(rc)  blotches and bumps, reduced by Smoothness
//   low  = G(rc)          tone
inline double srgbToLin(double c) { c /= 65535.0; return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
inline double linToSrgb(double v) { v = std::clamp(v, 0.0, 1.0); return 65535.0 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055); }
inline double labF(double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116; }
inline double labFInv(double f) { return f > 0.206893 ? f * f * f : (f - 16.0 / 116) / 7.787; }

// Separable box mean, radius r, edge-clamped.
void boxMean(const std::vector<float> &src, std::vector<float> &dst, int w, int h, int r) {
    std::vector<float> tmp(src.size());
    const double inv = 1.0; (void)inv;
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const float *s = src.data() + size_t(y) * w;
        float *t = tmp.data() + size_t(y) * w;
        double acc = 0;
        for (int x = -r; x <= r; ++x) acc += s[std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            t[x] = float(acc / (2 * r + 1));
            acc += s[std::clamp(x + r + 1, 0, w - 1)] - s[std::clamp(x - r, 0, w - 1)];
        }
    }
    dst.resize(src.size());
#pragma omp parallel for schedule(static)
    for (int x = 0; x < w; ++x) {
        double acc = 0;
        for (int y = -r; y <= r; ++y) acc += tmp[size_t(std::clamp(y, 0, h - 1)) * w + x];
        for (int y = 0; y < h; ++y) {
            dst[size_t(y) * w + x] = float(acc / (2 * r + 1));
            acc += tmp[size_t(std::clamp(y + r + 1, 0, h - 1)) * w + x] - tmp[size_t(std::clamp(y - r, 0, h - 1)) * w + x];
        }
    }
}

// Self-guided filter on L* (He et al.), eps in L*^2.
void guided(const std::vector<float> &I, std::vector<float> &q, int w, int h, int r, float eps) {
    const size_t n = I.size();
    std::vector<float> II(n), mI, mII;
    for (size_t i = 0; i < n; ++i) II[i] = I[i] * I[i];
    boxMean(I, mI, w, h, r);
    boxMean(II, mII, w, h, r);
    std::vector<float> a(n), b(n);
    for (size_t i = 0; i < n; ++i) {
        const float var = std::max(0.f, mII[i] - mI[i] * mI[i]);
        a[i] = var / (var + eps);
        b[i] = mI[i] - a[i] * mI[i];
    }
    std::vector<float> ma, mb;
    boxMean(a, ma, w, h, r);
    boxMean(b, mb, w, h, r);
    q.resize(n);
    for (size_t i = 0; i < n; ++i) q[i] = ma[i] * I[i] + mb[i];
}

struct Subject { double size; std::vector<FaceInfo> faces; };

Subject findSubject(const QImage &img) {
    Subject s{0, {}};
    if (g_faces) s.faces = g_faces(img);
    for (const FaceInfo &f : s.faces) s.size = std::max(s.size, f.w);
    if (s.size < 8 && g_ai) {   // no face: person-mask height
        const int sw = 256, sh = std::max(1, int(std::lround(256.0 * img.height() / std::max(1, img.width()))));
        std::vector<float> p = g_ai(aiCode(AiMaskKind::Person), img, sw, sh, .5, .5);
        if (p.size() == size_t(sw) * sh) {
            int top = -1, bot = -1;
            for (int y = 0; y < sh; ++y) {
                int cnt = 0;
                for (int x = 0; x < sw; ++x) cnt += p[size_t(y) * sw + x] > 0.5f;
                if (cnt >= 2) { if (top < 0) top = y; bot = y; }
            }
            if (top >= 0 && bot > top) s.size = double(bot - top + 1) / sh * img.height() * 0.13;   // a face is ~13% of a standing person
        }
    }
    if (s.size < 8) s.size = 0.10 * std::min(img.width(), img.height());
    return s;
}

// 1 = fully protected. Eyes (with brows above), lips, from YuNet landmarks.
std::vector<float> featureProtect(const std::vector<FaceInfo> &faces, int w, int h) {
    std::vector<float> prot(size_t(w) * h, 0.f);
    auto ellipse = [&](double cx, double cy, double rx, double ry, double ang) {
        const double ca = std::cos(ang), sa = std::sin(ang), R = std::max(rx, ry) * 1.6 + 2;
        for (int y = std::max(0, int(cy - R)); y <= std::min(h - 1, int(cy + R)); ++y)
            for (int x = std::max(0, int(cx - R)); x <= std::min(w - 1, int(cx + R)); ++x) {
                const double dx = x + .5 - cx, dy = y + .5 - cy;
                const double u = (dx * ca + dy * sa) / rx, v = (-dx * sa + dy * ca) / ry;
                const double d = std::hypot(u, v);           // 1 at the ellipse edge
                const double p = d <= 1.0 ? 1.0 : d >= 1.22 ? 0.0 : 1.0 - smoothStep((d - 1.0) / 0.22);
                float &o = prot[size_t(y) * w + x];
                o = float(std::max(double(o), p));
            }
    };
    for (const FaceInfo &f : faces) {
        const double ex0 = f.k[0], ey0 = f.k[1], ex1 = f.k[2], ey1 = f.k[3];
        const double eyeDist = std::max(4.0, std::hypot(ex1 - ex0, ey1 - ey0));
        const double ang = std::atan2(ey1 - ey0, ex1 - ex0);
        const double ux = std::cos(ang), uy = std::sin(ang);          // along the eye line
        double nx = -uy, ny = ux;                                      // perpendicular, pointing up (toward brows)
        if (ny > 0) { nx = -nx; ny = -ny; }
        for (int e = 0; e < 2; ++e) {
            const double cx = f.k[2 * e], cy = f.k[2 * e + 1];
            ellipse(cx, cy, 0.40 * eyeDist, 0.26 * eyeDist, ang);                                   // eye + lashes
            ellipse(cx + nx * 0.30 * eyeDist, cy + ny * 0.30 * eyeDist, 0.46 * eyeDist, 0.19 * eyeDist, ang);   // brow
        }
        const double mx0 = f.k[6], my0 = f.k[7], mx1 = f.k[8], my1 = f.k[9];
        const double mw = std::max(4.0, std::hypot(mx1 - mx0, my1 - my0));
        const double mang = std::atan2(my1 - my0, mx1 - mx0);
        ellipse((mx0 + mx1) / 2, (my0 + my1) / 2, 0.56 * mw, 0.30 * mw, mang);                     // lips
        (void)ux; (void)uy;
    }
    return prot;
}

double blockingRatio(const std::vector<float> &L, int w, int h) {
    double b = 0, i = 0; long nb = 0, ni = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 1; x < w; ++x) {
            const double d = std::abs(L[size_t(y) * w + x] - L[size_t(y) * w + x - 1]);
            if (x % 8 == 0) { b += d; ++nb; } else { i += d; ++ni; }
        }
    return (b / std::max(1L, nb)) / std::max(1e-9, i / std::max(1L, ni));
}

// Gaussian blur, standard deviation s (Young and van Vliet recursive filter, forward + backward).
void gaussBlur(const std::vector<float> &src, std::vector<float> &dst, int w, int h, double s) {
    if (s < 0.3) { dst = src; return; }
    const double q = s < 2.5 ? 3.97156 - 4.14554 * std::sqrt(1 - 0.26891 * s) : 0.98711 * s - 0.96330;
    const double b0 = 1.57825 + 2.44413 * q + 1.4281 * q * q + 0.422205 * q * q * q;
    const double b1 = 2.44413 * q + 2.85619 * q * q + 1.26661 * q * q * q;
    const double b2 = -(1.4281 * q * q + 1.26661 * q * q * q);
    const double b3 = 0.422205 * q * q * q;
    const double B = 1 - (b1 + b2 + b3) / b0;
    std::vector<float> cur = src;
    std::vector<double> lines(size_t(2 * omp_get_max_threads()) * w);
    auto pass = [&](std::vector<float> &v, int len, int n, auto idx) {
        std::vector<double> line(len), tmp(len);
        for (int j = 0; j < n; ++j) {
            for (int i = 0; i < len; ++i) line[i] = v[idx(j, i)];
            // forward, edge-clamped initial conditions
            double p1 = line[0], p2 = line[0], p3 = line[0];
            for (int i = 0; i < len; ++i) {
                const double o = B * line[i] + (b1 * p1 + b2 * p2 + b3 * p3) / b0;
                tmp[i] = o; p3 = p2; p2 = p1; p1 = o;
            }
            p1 = tmp[len - 1]; p2 = p1; p3 = p1;
            for (int i = len - 1; i >= 0; --i) {
                const double o = B * tmp[i] + (b1 * p1 + b2 * p2 + b3 * p3) / b0;
                line[i] = o; p3 = p2; p2 = p1; p1 = o;
            }
            for (int i = 0; i < len; ++i) v[idx(j, i)] = float(line[i]);
        }
    };
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const size_t tn = size_t(omp_get_thread_num());
        double *line = lines.data() + tn * w, *tmp = lines.data() + (tn + size_t(omp_get_max_threads())) * w;
        float *v = cur.data() + size_t(y) * w;
        for (int i = 0; i < w; ++i) line[i] = v[i];
        double p1 = line[0], p2 = p1, p3 = p1;
        for (int i = 0; i < w; ++i) { const double o = B * line[i] + (b1 * p1 + b2 * p2 + b3 * p3) / b0; tmp[i] = o; p3 = p2; p2 = p1; p1 = o; }
        p1 = tmp[w - 1]; p2 = p1; p3 = p1;
        for (int i = w - 1; i >= 0; --i) { const double o = B * tmp[i] + (b1 * p1 + b2 * p2 + b3 * p3) / b0; v[i] = float(o); p3 = p2; p2 = p1; p1 = o; }
    }
    // vertical pass (rows are independent across... columns are sequential), parallel over columns
#pragma omp parallel for schedule(static)
    for (int x = 0; x < w; ++x) {
        std::vector<double> tmp(h);
        double p1 = cur[x], p2 = p1, p3 = p1;
        for (int y = 0; y < h; ++y) {
            const double o = B * cur[size_t(y) * w + x] + (b1 * p1 + b2 * p2 + b3 * p3) / b0;
            tmp[y] = o; p3 = p2; p2 = p1; p1 = o;
        }
        p1 = tmp[h - 1]; p2 = p1; p3 = p1;
        for (int y = h - 1; y >= 0; --y) {
            const double o = B * tmp[y] + (b1 * p1 + b2 * p2 + b3 * p3) / b0;
            cur[size_t(y) * w + x] = float(o); p3 = p2; p2 = p1; p1 = o;
        }
    }
    dst.swap(cur);
}

// Face area: ellipse around each detected face, feathered; 1 = face, 0 = body.
std::vector<float> faceArea(const std::vector<FaceInfo> &faces, int w, int h) {
    std::vector<float> fa(size_t(w) * h, 0.f);
    for (const FaceInfo &f : faces) {
        const double cx = f.x + f.w / 2, cy = f.y + f.h * 0.52;
        const double rx = f.w * 0.62, ry = f.h * 0.62;
        for (int y = std::max(0, int(cy - ry * 1.3)); y <= std::min(h - 1, int(cy + ry * 1.3)); ++y)
            for (int x = std::max(0, int(cx - rx * 1.3)); x <= std::min(w - 1, int(cx + rx * 1.3)); ++x) {
                const double d = std::hypot((x + .5 - cx) / rx, (y + .5 - cy) / ry);
                const double p = d <= 1.0 ? 1.0 : d >= 1.25 ? 0.0 : 1.0 - smoothStep((d - 1.0) / 0.25);
                float &o = fa[size_t(y) * w + x];
                o = float(std::max(double(o), p));
            }
    }
    return fa;
}

// smooth / body: 0..1 strengths for face skin and body skin.
void skinSmooth3(QImage &img, double smooth, double body, const float *map, bool masked) {
    const int w = img.width(), h = img.height();
    if (w < 16 || h < 16) return;
    const size_t n = size_t(w) * h;
    const Subject subj = findSubject(img);
    const double S = subj.size;                       // face width in px (subject-size scale)
    // Four CIE L* bands:
    //   fine = L - G(sf)        pores and micro-texture (kept at 1.0, protected per-pixel)
    //   mid  = G(sf) - G(smid)  blotches, blemishes, small unevenness
    //   cel  = G(smid) - G(scB) cellulite / dimple undulations on body skin
    //   low  = G(scB)           broad tone and body contours (kept at 1.0)
    const double sfF = std::max(1.0, S * 0.00285);
    const double sfB = std::max(1.0, S * 0.00250);
    const double smid = std::max(sfF * 2.5, S * 0.015);
    const double scF = std::max(smid * 1.4, S * 0.0228);
    const double scB = std::max(smid * 3.0, S * 0.18);
    const double sb1 = std::max(1.0, S * 0.0028);
    const double sb2 = std::max(6.0, S * 0.020);

    // ---- 0.8.6 gate: all new logic drops out at default (body <= 0.30 -> hB == 0) so the
    // default is bit-identical to 0.8.5. ----
    const double tB = std::clamp(body / 0.30, 0.0, 1.0);
    const double hB = std::clamp((body - 0.30) / 0.70, 0.0, 1.0);
    const bool heavy = hB > 0.0;
    // sfB_h: collapse the body fine/mid split toward 1.0px at heavy. 0.8.5 used sfB ~1.5-2.0px,
    // leaving the 1.0-2.0px sub-band in `fine` so the 1-4px mid metric was only half covered.
    // At heavy, sfB_h -> 1.0 makes `mid` carry the whole 1-4px band while fine = Ls - G(1.0) stays.
    const double sfB_h = std::max(1.0, sfB * (1.0 - hB));
    const double kMidB = heavy ? std::min(0.98, 0.68 * tB + 0.48 * std::sqrt(hB)) : (0.68 * tB + 0.26 * std::sqrt(hB)); // heavy interior ~0.94-0.96
    const double kCelB = heavy ? (0.68 * tB + 0.10 * std::sqrt(hB)) : (0.68 * tB + 0.27 * std::sqrt(hB));                 // unchanged from 0.8.5
    const double fineFloorB = 0.85;                                        // no heavy relaxation
    const double kMidF = std::clamp(smooth / 0.85, 0.0, 0.90);
    const double kCelF = 0.12 * kMidF;
    const double fineFloorF = 0.92;

    std::vector<float> Ls(n), as(n), bs(n), sk(n), lin(3 * n);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const auto *row = reinterpret_cast<const QRgba64 *>(img.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const double r = srgbToLin(row[x].red()), g = srgbToLin(row[x].green()), b = srgbToLin(row[x].blue());
            lin[i] = float(r); lin[n + i] = float(g); lin[2 * n + i] = float(b);
            const double Y = heavy ? (0.2126729 * r + 0.7151522 * g + 0.0721750 * b)
                                   : (0.2126 * r + 0.7152 * g + 0.0722 * b);
            Ls[i] = float(116 * labF(Y) - 16);
            if (heavy) {
                const double X = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b;
                const double Z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
                const double fY = labF(Y);
                as[i] = float(500.0 * (labF(X / 0.95047) - fY));
                bs[i] = float(200.0 * (fY - labF(Z / 1.08883)));
            }
            sk[i] = float(skinWeight(row[x].red(), row[x].green(), row[x].blue()));
        }
    }
    std::vector<float> GfF, GfB, Gmid, GcF, GcB, skc;
    gaussBlur(Ls, GfF, w, h, sfF);
    gaussBlur(Ls, GfB, w, h, sfB_h);                 // 0.8.6: == sfB at default
    gaussBlur(Ls, Gmid, w, h, smid);
    gaussBlur(Ls, GcF, w, h, scF);
    const bool doBody = body > 1e-3;
    if (doBody) gaussBlur(Ls, GcB, w, h, scB); else GcB = GcF;
    boxMean(sk, skc, w, h, std::max(1, int(scF)));

    // Edge gate uses a wide blur so blotches/dimples are not mistaken for silhouette edges.
    std::vector<float> Ge;
    gaussBlur(Ls, Ge, w, h, std::max(2.0, scF));
    const std::vector<float> prot = featureProtect(subj.faces, w, h);
    const std::vector<float> fa = faceArea(subj.faces, w, h);

    std::vector<float> edge(n, 0.f);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const double gx = Ge[size_t(y) * w + std::min(w - 1, x + 2)] - Ge[size_t(y) * w + std::max(0, x - 2)];
            const double gy = Ge[size_t(std::min(h - 1, y + 2)) * w + x] - Ge[size_t(std::max(0, y - 2)) * w + x];
            const double g = std::hypot(gx, gy) / 4.0;
            edge[i] = float(std::clamp((g - 2.5) / 3.5, 0.0, 1.0));
        }

    // ---- 0.8.6 feathered ~2.2px exclusion mask: hair / freckles / step edges / creases /
    // nipples-areolae-tattoos, with NO hard zero step (avoids the mask-boundary texture ring). ----
    std::vector<float> eW(n, 0.f);
    std::vector<float> excl(n, 0.f), exclWide(n, 0.f);
    if (heavy) {
        std::vector<float> G35, G2, G8, G15, GA8, fB1, fB2, fDog(n), fdogSq(n), fvar;
        gaussBlur(Ls, G35, w, h, 3.5);
        gaussBlur(Ls, G2,  w, h, 2.0);
        gaussBlur(Ls, G8,  w, h, 8.0);
        gaussBlur(Ls, G15, w, h, 1.5);
        gaussBlur(as, GA8, w, h, 8.0);
        gaussBlur(Ls, fB1, w, h, sb1);
        gaussBlur(Ls, fB2, w, h, sb2);
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) { fDog[i] = fB2[i] - fB1[i]; fdogSq[i] = fDog[i] * fDog[i]; }
        boxMean(fdogSq, fvar, w, h, std::max(12, int(std::lround(S * 0.06))));
        std::vector<float> eRaw(n, 0.f);
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                double e = 0.0;
                // hair strands: thin dark / low-warmth ridge  G(Ls,3.5) - Ls > 3.0
                e = std::max(e, (double(G35[i]) - Ls[i] - 4.8) / 1.8);
                // silhouette / bikini / tan / strap step edges: grad(G(Ls,2.0)) > 2.2
                const double gx = G2[size_t(y) * w + std::min(w - 1, x + 2)] - G2[size_t(y) * w + std::max(0, x - 2)];
                const double gy = G2[size_t(std::min(h - 1, y + 2)) * w + x] - G2[size_t(std::max(0, y - 2)) * w + x];
                e = std::max(e, (std::hypot(gx, gy) / 4.0 - 3.4) / 1.5);
                eW[i] = float(std::clamp((std::hypot(gx, gy) / 4.0 - 1.2) / 1.0, 0.0, 1.0));
                // anatomical creases / navel: dark valley  G(Ls,8.0) - G(Ls,1.5) > 4.2
                e = std::max(e, (double(G8[i]) - G15[i] - 4.2) / 1.2);
                // freckles / moles above contrast threshold (survival >= 0.90)
                const double sd = std::sqrt(std::max(0.f, fvar[i]));
                const double thr = std::min(3.2, std::max(2.4, 1.45 * sd));
                const double fr = (double(fDog[i]) - thr) / 0.85;
                if (fB2[i] - Ls[i] >= 1.2f && fr > 0.0) e = std::max(e, fr);
                // nipples / areolae / tattoos: strong local a* + darkness shift
                const double aDev = as[i] - GA8[i];
                const double lDev = G8[i] - Ls[i];
                if (aDev > 4.0 && lDev > 3.0) e = std::max(e, std::min(1.0, (aDev - 4.0) / 3.0));
                // very low-warmth dark (hair fill)
                const double rs = linToSrgb(lin[i]) / 257.0;
                const double gs = linToSrgb(lin[n + i]) / 257.0;
                const double bs8 = linToSrgb(lin[2 * n + i]) / 257.0;
                const double warm = std::max(rs - bs8, rs - gs);
                const double lumS = 0.2126 * rs + 0.7152 * gs + 0.0722 * bs8;
                if (lumS < 85.0 && warm < 12.0) e = std::max(e, 1.0);
                eRaw[i] = float(std::clamp(e, 0.0, 1.0));
            }
        }
        // 2px separable max-dilation before 2.2px Gaussian feather: keeps thin hair/crease/freckle
        // centers near 1.0 (contrast >= 0.85, freckles >= 0.90) with a smooth ~2.2px feathered edge.
        std::vector<float> eTmp(n, 0.f), eDil(n, 0.f);
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            const float *src = eRaw.data() + size_t(y) * w;
            float *dst = eTmp.data() + size_t(y) * w;
            for (int x = 0; x < w; ++x) {
                float m = 0.f;
                for (int xx = std::max(0, x - 1); xx <= std::min(w - 1, x + 1); ++xx) m = std::max(m, src[xx]);
                dst[x] = m;
            }
        }
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                float m = 0.f;
                for (int yy = std::max(0, y - 1); yy <= std::min(h - 1, y + 1); ++yy) m = std::max(m, eTmp[size_t(yy) * w + x]);
                eDil[size_t(y) * w + x] = m;
            }
        }
        gaussBlur(eDil, excl, w, h, 2.2);              // feather ~2.2px, no hard-zero ring
        gaussBlur(eDil, exclWide, w, h, 6.0);          // wide feather for 16-32px cel: preserves creases with zero 2px ring
        // 0.8.7: narrow weak-step-edge protection. Gradients between 1.2 and 3.4 (soft shoulders
        // of collarbone, sternum, belly-fold and strap edges) are protected with only a 3 px
        // dilation and a 1.2 px feather, so protection stays on the edge and does not spread a
        // wide halo into interior skin. The 0.8.6 exclusion itself is unchanged.
        {
            const int rr = 3;
            std::vector<float> wT(n, 0.f), wD(n, 0.f), wB;
#pragma omp parallel for schedule(static)
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    float m = 0.f;
                    for (int xx = std::max(0, x - rr); xx <= std::min(w - 1, x + rr); ++xx) m = std::max(m, eW[size_t(y) * w + xx]);
                    wT[size_t(y) * w + x] = m;
                }
#pragma omp parallel for schedule(static)
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    float m = 0.f;
                    for (int yy = std::max(0, y - rr); yy <= std::min(h - 1, y + rr); ++yy) m = std::max(m, wT[size_t(yy) * w + x]);
                    wD[size_t(y) * w + x] = m;
                }
            gaussBlur(wD, wB, w, h, 1.2);
#pragma omp parallel for schedule(static)
            for (size_t i = 0; i < n; ++i) { const double ff = subj.faces.empty() ? 0.0 : fa[i]; excl[i] = std::max(excl[i], float(wB[i] * (1.0 - ff))); }
        }

    }

    std::vector<float> wgtRaw(n, 0.f), wgt(n, 0.f), out(n), noMid(n);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const double mw = map ? double(map[i]) : 1.0;
            double wt = mw * std::clamp(double(skc[i]) * 1.25, 0.0, 1.0) * (1.0 - prot[i]) * (1.0 - edge[i]);
            if (skc[i] < 0.02f) wt = 0;
            // Fabric (stockings, lace) is dark and weakly warm; neutral/sequin bg is weakly warm at any luma.
            // Hard-sun skin with cool sky fill still has strong R-G even when R-B is moderate.
            {
                const double rs = linToSrgb(lin[i]) / 257.0;
                const double gs = linToSrgb(lin[n + i]) / 257.0;
                const double bsv = linToSrgb(lin[2 * n + i]) / 257.0;
                const double rb = rs - bsv;
                const double warm = std::max(rb, rs - gs);
                const double lumS = 0.2126 * rs + 0.7152 * gs + 0.0722 * bsv;
                if (lumS < 95.0) wt *= std::clamp((rb - 19.0) / 9.0, 0.0, 1.0);
                wt *= std::clamp((warm - 10.0) / 8.0, 0.0, 1.0);
            }
            // Speculars (sweat, oil, water droplets) above ~80% linear stay untouched.
            const double lum8 = std::max({lin[i], lin[n + i], lin[2 * n + i]});
            if (lum8 > 0.80) wt *= std::clamp((0.90 - lum8) / 0.10, 0.0, 1.0);
            wgtRaw[i] = float(wt);
        }
    // Smooth the mask slightly so weight transitions don't inject artificial mid-band edges,
    // while keeping hard zeros outside skin/fabric gates.
    gaussBlur(wgtRaw, wgt, w, h, 1.8);
#pragma omp parallel for schedule(static)
    for (size_t i = 0; i < n; ++i) {
        // Keep hard zero outside skin/fabric gates so smoothing never bleeds onto dark fabric;
        // interior skin exclusions (hair/freckles/creases/straps) feather smoothly via excl (~2.2px).
        if (wgtRaw[i] < 0.01f) wgt[i] = 0.f;
        const double wt = wgt[i];
        const double f = subj.faces.empty() ? 0.0 : fa[i];
        const double e = 1.0 - double(excl[i]);        // 0.8.6 exclusion (== 1.0 at default)
        const double km = (f * kMidF + (1.0 - f) * kMidB) * e;
        const double kc = (f * kCelF + (1.0 - f) * kCelB) * (1.0 - 0.85 * double(exclWide[i]));
        const double fine = f * (Ls[i] - GfF[i]) + (1.0 - f) * (Ls[i] - GfB[i]);
        const double mid  = f * (GfF[i] - GcF[i]) + (1.0 - f) * (GfB[i] - Gmid[i]);
        const double cel  = f * 0.0 + (1.0 - f) * (Gmid[i] - GcB[i]);
        const double low  = f * GcF[i] + (1.0 - f) * GcB[i];
        const double target = low + cel * (1.0 - kc) + mid * (1.0 - km) + fine;
        out[i] = float(Ls[i] + (target - Ls[i]) * wt);
        noMid[i] = float(Ls[i] - cel * kc * wt);
    }

    // Per-pixel fine-floor protection: measure local 1px pore RMS ratio and relax mid attenuation
    // only where fine texture would dip below the floor, keeping cellulite reduction intact.
    {
        std::vector<float> G1_0, G1_1;
        gaussBlur(Ls, G1_0, w, h, 1.0);
        gaussBlur(out, G1_1, w, h, 1.0);
        std::vector<float> sq0(n), sq1(n), m0, m1;
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            const float d0 = Ls[i] - G1_0[i], d1 = out[i] - G1_1[i];
            sq0[i] = d0 * d0;
            sq1[i] = d1 * d1;
        }
        boxMean(sq0, m0, w, h, 12);
        boxMean(sq1, m1, w, h, 12);
        std::vector<float> alpha(n, 0.f), alphaS;
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            if (wgt[i] < 0.01f) continue;
            const double f = subj.faces.empty() ? 0.0 : fa[i];
            const double fl = f * fineFloorF + (1.0 - f) * fineFloorB;
            const double r0 = std::sqrt(std::max(0.f, m0[i]));
            const double r1 = std::sqrt(std::max(0.f, m1[i]));
            const double ratio = r1 / std::max(r0, 0.25);
            if (ratio < fl) alpha[i] = float(std::clamp((fl - ratio) / std::max(1.0 - ratio, 1e-4), 0.0, 1.0));
        }
        gaussBlur(alpha, alphaS, w, h, 3.0);
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            if (alphaS[i] <= 1e-4f) continue;
            if (heavy) {
                const double f = subj.faces.empty() ? 0.0 : fa[i];
                const double fineDelta = double(Ls[i] - G1_0[i]) - double(out[i] - G1_1[i]);
                out[i] = float(out[i] + alphaS[i] * (f * (noMid[i] - out[i]) + (1.0 - f) * 1.15 * fineDelta));
            } else {
                out[i] = float(out[i] + alphaS[i] * (noMid[i] - out[i]));
            }
        }
    }

    // Post-smoothing freckle / beauty-mark blend-back: detect compact dark spots on original Ls
    // and blend their local contrast back after smoothing, without gating the mid filter elsewhere.
    {
        std::vector<float> b1, b2, dog(n), sq(n), var;
        gaussBlur(Ls, b1, w, h, sb1);
        gaussBlur(Ls, b2, w, h, sb2);
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            dog[i] = b2[i] - b1[i];
            sq[i] = dog[i] * dog[i];
        }
        boxMean(sq, var, w, h, std::max(12, int(std::lround(S * 0.06))));
        std::vector<float> blob(n, 0.f), blobB;
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            if (wgt[i] < 0.01f || Ls[i] >= b2[i] - 1.2f) continue;
            const double sd = std::sqrt(std::max(0.f, var[i]));
            const double thr = std::min(3.2, std::max(2.4, 1.45 * sd));
            blob[i] = float(std::clamp((double(dog[i]) - thr) / 0.85, 0.0, 1.0));
        }
        gaussBlur(blob, blobB, w, h, std::max(1.5, sb1 * 1.6));
        std::vector<float> outB2;
        gaussBlur(out, outB2, w, h, sb2);
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            const double f = subj.faces.empty() ? 0.0 : fa[i];
            const double bFace = std::clamp(std::max(double(blob[i]), double(blobB[i]) * 2.4), 0.0, 1.0);
            const double b = (heavy ? (f * bFace + (1.0 - f) * double(blob[i])) : bFace) * wgt[i];
            if (b > 1e-4) out[i] = float(out[i] + b * ((Ls[i] - b2[i]) - (out[i] - outB2[i])));
        }
    }

    // JPEG blocking gate: if smoothing raised the 8x8 boundary ratio, ease small block seams
    // inside the smoothed area.
    const double bIn = blockingRatio(Ls, w, h), bOut = blockingRatio(out, w, h);
    if (bOut > bIn + 0.002) {
        const std::vector<float> before = out;
        std::vector<float> fix = out;
        for (int y = 0; y < h; ++y)
            for (int x = 8; x < w; x += 8) {
                const size_t i = size_t(y) * w + x;
                const double d = out[i] - out[i - 1];
                if (std::abs(d) > 2.5) continue;
                const double m = std::min(wgt[i], wgt[i - 1]);
                fix[i - 1] = float(fix[i - 1] + 0.5 * d * m);
                fix[i] = float(fix[i] - 0.5 * d * m);
            }
        for (int y = 8; y < h; y += 8)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x, j = i - size_t(w);
                const double d = out[i] - out[j];
                if (std::abs(d) > 2.5) continue;
                const double m = std::min(wgt[i], wgt[j]);
                fix[j] = float(fix[j] + 0.5 * d * m);
                fix[i] = float(fix[i] - 0.5 * d * m);
            }
        std::vector<float> corr(n), corrB;
        for (size_t i = 0; i < n; ++i) corr[i] = fix[i] - before[i];
        gaussBlur(corr, corrB, w, h, 2.0);
        for (size_t i = 0; i < n; ++i) out[i] = before[i] + corrB[i];
    }

    // ---- 0.8.6 CIE a*/b* mid-band chroma (redness) smoothing, heavy only. Same band split and
    // exclusion as L*, so interior-skin mid redness ratio drops well below 0.75 while creases,
    // nipples, freckles and edges keep their color (protected by 1 - excl). ----
    std::vector<float> outA(as), outB(bs);
    if (heavy) {
        std::vector<float> GAf, GAm, GBf, GBm;
        gaussBlur(as, GAf, w, h, sfB_h);
        gaussBlur(as, GAm, w, h, smid);
        gaussBlur(bs, GBf, w, h, sfB_h);
        gaussBlur(bs, GBm, w, h, smid);
#pragma omp parallel for schedule(static)
        for (size_t i = 0; i < n; ++i) {
            const double f = subj.faces.empty() ? 0.0 : fa[i];
            const double kmC = (1.0 - f) * kMidB * (1.0 - double(excl[i])) * wgt[i];
            outA[i] = float(as[i] - (GAf[i] - GAm[i]) * kmC);
            outB[i] = float(bs[i] - (GBf[i] - GBm[i]) * kmC);
        }
    }

    // Write-back: default keeps the exact 0.8.5 luminance-ratio scaling (bit-identical); heavy
    // reconstructs RGB from the smoothed L*a*b* so chroma attenuation actually lands in the image.
    uchar *dstBits = img.bits();
    const qsizetype dstStride = img.bytesPerLine();
    if (!heavy) {
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(dstBits + y * dstStride);
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                if (std::abs(out[i] - Ls[i]) < 1e-4f) continue;
                const double Y0 = labFInv((Ls[i] + 16) / 116.0), Y1 = labFInv((out[i] + 16) / 116.0);
                const double ratio = Y1 / std::max(Y0, 1e-6);
                row[x] = QRgba64::fromRgba64(to16(linToSrgb(lin[i] * ratio)), to16(linToSrgb(lin[n + i] * ratio)),
                                             to16(linToSrgb(lin[2 * n + i] * ratio)), 65535);
            }
        }
    } else {
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(dstBits + y * dstStride);
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                if (std::abs(out[i] - Ls[i]) < 1e-4f &&
                    std::abs(outA[i] - as[i]) < 1e-4f && std::abs(outB[i] - bs[i]) < 1e-4f) continue;
                const double fY = (out[i] + 16.0) / 116.0;
                const double fX = fY + outA[i] / 500.0;
                const double fZ = fY - outB[i] / 200.0;
                const double X = 0.95047 * labFInv(fX);
                const double Y = labFInv(fY);
                const double Z = 1.08883 * labFInv(fZ);
                const double rr = 3.2404542 * X - 1.5371385 * Y - 0.4985314 * Z;
                const double gg = -0.9692660 * X + 1.8760108 * Y + 0.0415560 * Z;
                const double bb = 0.0556434 * X - 0.2040259 * Y + 1.0572252 * Z;
                row[x] = QRgba64::fromRgba64(to16(linToSrgb(std::clamp(rr, 0.0, 1.0))),
                                             to16(linToSrgb(std::clamp(gg, 0.0, 1.0))),
                                             to16(linToSrgb(std::clamp(bb, 0.0, 1.0))), 65535);
            }
        }
    }
    (void)masked;
}

}  // namespace
void setFaceProvider(FaceFn fn) { g_faces = fn; }
namespace {
AlphaFn g_alpha = nullptr;
DepthFn g_depth = nullptr;

// Fast 1D max dilation for binary/float mask (separable, OpenMP).
void dilateMax(const std::vector<float> &src, std::vector<float> &dst, int w, int h, int r) {
    std::vector<float> tmp(src.size());
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const float *s = src.data() + size_t(y) * w;
        float *t = tmp.data() + size_t(y) * w;
        for (int x = 0; x < w; ++x) {
            float m = 0.f;
            const int x0 = std::max(0, x - r), x1 = std::min(w - 1, x + r);
            for (int xx = x0; xx <= x1; ++xx) m = std::max(m, s[xx]);
            t[x] = m;
        }
    }
    dst.resize(src.size());
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - r), y1 = std::min(h - 1, y + r);
        for (int x = 0; x < w; ++x) {
            float m = 0.f;
            for (int yy = y0; yy <= y1; ++yy) m = std::max(m, tmp[size_t(yy) * w + x]);
            dst[size_t(y) * w + x] = m;
        }
    }
}

// Push-pull multiscale fill in linear RGB: fills every pixel where valid[i] < 1 with smooth
// surrounding background colour so zero subject colour bleeds into the blur halo.
void pushPullFill(std::vector<float> &rgb, const std::vector<float> &valid, int w, int h) {
    struct Level { int w, h; std::vector<float> c, wt; };
    std::vector<Level> pyr;
    pyr.push_back({w, h, rgb, valid});
    // Zero out invalid pixels at level 0 so they contribute zero weight.
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        const float wt = valid[i];
        pyr[0].c[3 * i + 0] *= wt;
        pyr[0].c[3 * i + 1] *= wt;
        pyr[0].c[3 * i + 2] *= wt;
    }
    while (pyr.back().w > 1 || pyr.back().h > 1) {
        const Level &prev = pyr.back();
        const int nw = std::max(1, (prev.w + 1) / 2), nh = std::max(1, (prev.h + 1) / 2);
        Level cur{nw, nh, std::vector<float>(size_t(nw) * nh * 3, 0.f), std::vector<float>(size_t(nw) * nh, 0.f)};
#pragma omp parallel for schedule(static)
        for (int y = 0; y < nh; ++y) {
            for (int x = 0; x < nw; ++x) {
                float sr = 0, sg = 0, sb = 0, sw = 0;
                for (int dy = 0; dy < 2; ++dy) {
                    const int py = std::min(prev.h - 1, y * 2 + dy);
                    for (int dx = 0; dx < 2; ++dx) {
                        const int px = std::min(prev.w - 1, x * 2 + dx);
                        const size_t pi = size_t(py) * prev.w + px;
                        const float wt = prev.wt[pi];
                        if (wt > 1e-6f) {
                            sr += prev.c[3 * pi + 0];
                            sg += prev.c[3 * pi + 1];
                            sb += prev.c[3 * pi + 2];
                            sw += wt;
                        }
                    }
                }
                const size_t ci = size_t(y) * nw + x;
                if (sw > 1e-6f) {
                    cur.c[3 * ci + 0] = sr / sw;
                    cur.c[3 * ci + 1] = sg / sw;
                    cur.c[3 * ci + 2] = sb / sw;
                    cur.wt[ci] = std::min(1.f, sw * 0.5f);
                    cur.c[3 * ci + 0] *= cur.wt[ci];
                    cur.c[3 * ci + 1] *= cur.wt[ci];
                    cur.c[3 * ci + 2] *= cur.wt[ci];
                }
            }
        }
        pyr.push_back(std::move(cur));
    }
    // Normalize top level
    if (pyr.back().wt[0] > 1e-6f) {
        const float inv = 1.f / pyr.back().wt[0];
        pyr.back().c[0] *= inv; pyr.back().c[1] *= inv; pyr.back().c[2] *= inv;
        pyr.back().wt[0] = 1.f;
    }
    // Pull phase: upsample coarser filled levels into holes of finer levels.
    for (int li = int(pyr.size()) - 2; li >= 0; --li) {
        const Level &co = pyr[li + 1];
        Level &fi = pyr[li];
#pragma omp parallel for schedule(static)
        for (int y = 0; y < fi.h; ++y) {
            const float fy = std::clamp((y + 0.5f) * co.h / fi.h - 0.5f, 0.f, float(co.h - 1));
            const int y0 = int(fy), y1 = std::min(co.h - 1, y0 + 1); const float ty = fy - y0;
            for (int x = 0; x < fi.w; ++x) {
                const size_t i = size_t(y) * fi.w + x;
                const float wt = fi.wt[i];
                if (wt >= 0.999f) {
                    const float inv = 1.f / wt;
                    fi.c[3 * i + 0] *= inv; fi.c[3 * i + 1] *= inv; fi.c[3 * i + 2] *= inv;
                    continue;
                }
                const float fx = std::clamp((x + 0.5f) * co.w / fi.w - 0.5f, 0.f, float(co.w - 1));
                const int x0 = int(fx), x1 = std::min(co.w - 1, x0 + 1); const float tx = fx - x0;
                const size_t i00 = size_t(y0) * co.w + x0, i10 = size_t(y0) * co.w + x1;
                const size_t i01 = size_t(y1) * co.w + x0, i11 = size_t(y1) * co.w + x1;
                for (int c = 0; c < 3; ++c) {
                    const float top = co.c[3 * i00 + c] * (1.f - tx) + co.c[3 * i10 + c] * tx;
                    const float bot = co.c[3 * i01 + c] * (1.f - tx) + co.c[3 * i11 + c] * tx;
                    const float up = top * (1.f - ty) + bot * ty;
                    fi.c[3 * i + c] = fi.c[3 * i + c] + (1.f - wt) * up;
                }
                fi.wt[i] = 1.f;
            }
        }
    }
    rgb = std::move(pyr[0].c);
}

// 0.8.4: Depth-aware lens blur with push-pull background fill, Vogel-disk gather in linear RGB,
// specular bokeh boost, and edge-decontaminated soft-alpha compositing.
// Preview and export call this exact same function.
void applyLensBlur(QImage &img, const QImage &ref, const Adjust &a) {
    if (a.lensBlur <= 1e-3 || img.isNull() || img.width() < 16 || img.height() < 16) return;
    const int w = img.width(), h = img.height();
    const size_t N = size_t(w) * h;

    // 1. Soft portrait alpha & depth map (normalized 0..1, 1 = near, 0 = far).
    std::vector<float> alpha;
    if (g_alpha) alpha = g_alpha(ref, w, h);
    if (alpha.size() != N && g_ai) alpha = g_ai(aiCode(AiMaskKind::Subject), ref, w, h, 0.5, 0.5);
    if (alpha.size() != N) return;   // no subject segmentation available

    std::vector<float> depth;
    if (g_depth) depth = g_depth(ref, w, h);
    if (depth.size() != N) {
        depth.resize(N);
        for (size_t i = 0; i < N; ++i) depth[i] = alpha[i] > 0.5f ? 0.8f : 0.2f;
    }

    // 2. Focus anchor: manual slider, click point, or median depth inside subject mask.
    float focusDepth = 0.7f;
    if (a.lensFocus >= 0) {
        focusDepth = float(std::clamp(a.lensFocus / 100.0, 0.0, 1.0));
    } else if (a.lensFocusX >= 0 && a.lensFocusY >= 0) {
        const int cx = std::clamp(int(a.lensFocusX * w), 0, w - 1);
        const int cy = std::clamp(int(a.lensFocusY * h), 0, h - 1);
        const int rr = std::max(2, std::min(w, h) / 100);
        std::vector<float> patch;
        for (int y = std::max(0, cy - rr); y <= std::min(h - 1, cy + rr); ++y)
            for (int x = std::max(0, cx - rr); x <= std::min(w - 1, cx + rr); ++x)
                patch.push_back(depth[size_t(y) * w + x]);
        if (!patch.empty()) {
            std::nth_element(patch.begin(), patch.begin() + patch.size() / 2, patch.end());
            focusDepth = patch[patch.size() / 2];
        }
    } else {
        std::vector<float> subjD;
        subjD.reserve(N / 16);
        const int step = std::max(1, int(std::sqrt(double(N) / 50000.0)));
        for (int y = 0; y < h; y += step)
            for (int x = 0; x < w; x += step)
                if (alpha[size_t(y) * w + x] > 0.7f) subjD.push_back(depth[size_t(y) * w + x]);
        if (subjD.size() < 20) {
            subjD.clear();
            for (int y = 0; y < h; y += step)
                for (int x = 0; x < w; x += step)
                    if (alpha[size_t(y) * w + x] > 0.3f) subjD.push_back(depth[size_t(y) * w + x]);
        }
        if (!subjD.empty()) {
            std::nth_element(subjD.begin(), subjD.begin() + subjD.size() / 2, subjD.end());
            focusDepth = subjD[subjD.size() / 2];
        }
    }

    // 3. Work at up to ~1100 px short edge for the background fill + disk gather (low-frequency bokeh),
    // then composite against the full-resolution sharp subject and full-resolution soft alpha.
    const int ds = std::max(1, std::min(w, h) / 1100);
    const int bw = std::max(8, (w + ds - 1) / ds), bh = std::max(8, (h + ds - 1) / ds);
    const size_t bN = size_t(bw) * bh;
    std::vector<float> bgLin(bN * 3, 0.f), bAlpha(bN, 0.f), bDepth(bN, 0.f);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < bh; ++y) {
        const int y0 = y * ds, y1 = std::min(h, y0 + ds);
        for (int x = 0; x < bw; ++x) {
            const int x0 = x * ds, x1 = std::min(w, x0 + ds);
            double sr = 0, sg = 0, sb = 0, sa = 0, sd = 0; int cnt = 0;
            for (int yy = y0; yy < y1; ++yy) {
                const auto *row = reinterpret_cast<const QRgba64 *>(img.constScanLine(yy));
                for (int xx = x0; xx < x1; ++xx) {
                    const size_t i = size_t(yy) * w + xx;
                    sr += srgbToLin(row[xx].red());
                    sg += srgbToLin(row[xx].green());
                    sb += srgbToLin(row[xx].blue());
                    sa += alpha[i];
                    sd += depth[i];
                    ++cnt;
                }
            }
            const size_t bi = size_t(y) * bw + x;
            const double inv = 1.0 / std::max(1, cnt);
            bgLin[3 * bi + 0] = float(sr * inv);
            bgLin[3 * bi + 1] = float(sg * inv);
            bgLin[3 * bi + 2] = float(sb * inv);
            bAlpha[bi] = float(sa * inv);
            bDepth[bi] = float(sd * inv);
        }
    }

    // Dilate subject mask before push-pull fill so subject colour never enters the background layer.
    std::vector<float> hole0(bN), hole;
    for (size_t i = 0; i < bN; ++i) hole0[i] = bAlpha[i] > 0.02f ? 1.f : 0.f;
    const int rDil = std::max(4, std::min(bw, bh) / 110);
    dilateMax(hole0, hole, bw, bh, rDil);
    std::vector<float> bgValid(bN);
    for (size_t i = 0; i < bN; ++i) bgValid[i] = 1.f - hole[i];

    // Push-pull fill background colour behind the dilated subject mask.
    std::vector<float> bgFill = bgLin;
    pushPullFill(bgFill, bgValid, bw, bh);

    // Also push-pull fill background depth under the subject so CoC behind the subject's edge matches
    // the surrounding background depth (not the subject's own depth!).
    std::vector<float> bgDepthRGB(bN * 3);
    for (size_t i = 0; i < bN; ++i) bgDepthRGB[3 * i + 0] = bgDepthRGB[3 * i + 1] = bgDepthRGB[3 * i + 2] = bDepth[i];
    pushPullFill(bgDepthRGB, bgValid, bw, bh);
    std::vector<float> bgDepth(bN);
    for (size_t i = 0; i < bN; ++i) bgDepth[i] = bgDepthRGB[3 * i];

    // 4. Per-pixel CoC + 49-tap Vogel-spiral disk gather kernel in linear RGB with specular bokeh boost.
    const float maxR = float((a.lensBlur / 100.0) * (std::min(bw, bh) * 0.026));
    const float bokehGain = float((a.lensBokeh / 100.0) * 3.0);
    constexpr int kTaps = 49;
    float tapX[kTaps], tapY[kTaps];
    constexpr double kGolden = 2.39996322972865332;
    for (int t = 0; t < kTaps; ++t) {
        const double r = std::sqrt((t + 0.5) / double(kTaps));
        const double th = t * kGolden;
        tapX[t] = float(r * std::cos(th));
        tapY[t] = float(r * std::sin(th));
    }

    std::vector<float> bgBlur(bN * 3);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < bh; ++y) {
        for (int x = 0; x < bw; ++x) {
            const size_t bi = size_t(y) * bw + x;
            // Use filled background depth for background/edge pixels so hair edges get full background CoC.
            const float d = bAlpha[bi] > 0.05f ? bgDepth[bi] : bDepth[bi];
            const float dd = focusDepth - d;   // > 0: behind focus; < 0: in front of focus
            const float absd = std::max(0.f, std::abs(dd) - 0.04f);
            const float eff = dd >= 0.f ? absd : absd * 0.35f;   // gentle foreground blur by default
            const float coc = std::clamp(eff * maxR * 1.6f, 0.f, maxR);
            if (coc < 0.45f) {
                bgBlur[3 * bi + 0] = bgFill[3 * bi + 0];
                bgBlur[3 * bi + 1] = bgFill[3 * bi + 1];
                bgBlur[3 * bi + 2] = bgFill[3 * bi + 2];
                continue;
            }
            double sr = 0, sg = 0, sb = 0, sw = 0;
            for (int t = 0; t < kTaps; ++t) {
                const int sx = std::clamp(int(std::lround(x + tapX[t] * coc)), 0, bw - 1);
                const int sy = std::clamp(int(std::lround(y + tapY[t] * coc)), 0, bh - 1);
                const size_t si = size_t(sy) * bw + sx;
                const float r = bgFill[3 * si + 0], g = bgFill[3 * si + 1], b = bgFill[3 * si + 2];
                const float mx = std::max({r, g, b});
                float wt = 1.f;
                if (bokehGain > 1e-4f && mx > 0.88f) {
                    const float ht = std::clamp((mx - 0.88f) / 0.12f, 0.f, 1.f);
                    wt += bokehGain * ht * ht * (3.f - 2.f * ht);
                }
                sr += r * wt; sg += g * wt; sb += b * wt; sw += wt;
            }
            const double inv = 1.0 / std::max(1e-6, sw);
            bgBlur[3 * bi + 0] = float(sr * inv);
            bgBlur[3 * bi + 1] = float(sg * inv);
            bgBlur[3 * bi + 2] = float(sb * inv);
        }
    }

    // 5. Full-resolution composite in linear RGB with foreground color decontamination in the soft fringe.
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        const float fy = std::clamp((y + 0.5f) / ds - 0.5f, 0.f, float(bh - 1));
        const int y0 = int(fy), y1 = std::min(bh - 1, y0 + 1); const float ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const float al = std::clamp(alpha[i], 0.f, 1.f);
            if (al >= 0.998f) continue;   // solid subject stays pixel-exact sharp
            const float fx = std::clamp((x + 0.5f) / ds - 0.5f, 0.f, float(bw - 1));
            const int x0 = int(fx), x1 = std::min(bw - 1, x0 + 1); const float tx = fx - x0;
            const size_t i00 = size_t(y0) * bw + x0, i10 = size_t(y0) * bw + x1;
            const size_t i01 = size_t(y1) * bw + x0, i11 = size_t(y1) * bw + x1;
            auto sample = [&](const std::vector<float> &buf, int c) {
                const float top = buf[3 * i00 + c] * (1.f - tx) + buf[3 * i10 + c] * tx;
                const float bot = buf[3 * i01 + c] * (1.f - tx) + buf[3 * i11 + c] * tx;
                return double(top * (1.f - ty) + bot * ty);
            };
            const double br = sample(bgBlur, 0), bg = sample(bgBlur, 1), bb = sample(bgBlur, 2);
            if (al <= 0.002f) {
                row[x] = QRgba64::fromRgba64(to16(linToSrgb(br)), to16(linToSrgb(bg)), to16(linToSrgb(bb)), 65535);
                continue;
            }
            // Semi-transparent hair/lace edge: gently decontaminate original background colour from fg.
            const double or_ = srgbToLin(row[x].red()), og_ = srgbToLin(row[x].green()), ob_ = srgbToLin(row[x].blue());
            const double fr0 = sample(bgFill, 0), fg0 = sample(bgFill, 1), fb0 = sample(bgFill, 2);
            const double invA = 1.0 / std::max(0.18, double(al));
            const double dec = 0.60 * (1.0 - double(al));
            const double fgr = or_ * (1.0 - dec) + std::clamp((or_ - (1.0 - al) * fr0) * invA, 0.0, 1.0) * dec;
            const double fgg = og_ * (1.0 - dec) + std::clamp((og_ - (1.0 - al) * fg0) * invA, 0.0, 1.0) * dec;
            const double fgb = ob_ * (1.0 - dec) + std::clamp((ob_ - (1.0 - al) * fb0) * invA, 0.0, 1.0) * dec;
            const double cr = fgr * al + br * (1.0 - al);
            const double cg = fgg * al + bg * (1.0 - al);
            const double cb = fgb * al + bb * (1.0 - al);
            row[x] = QRgba64::fromRgba64(to16(linToSrgb(cr)), to16(linToSrgb(cg)), to16(linToSrgb(cb)), 65535);
        }
    }
}
}
void setAlphaProvider(AlphaFn fn) { g_alpha = fn; }
void setDepthProvider(DepthFn fn) { g_depth = fn; }
AlphaFn alphaProvider() { return g_alpha; }
DepthFn depthProvider() { return g_depth; }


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


// 0.8.2 Poisson heal: solve Laplace(u) = Laplace(source) inside the spot with
// u = destination on the boundary (Dirichlet), by red-black SOR. Then match the
// source grain to the destination ring so healed skin keeps its texture.
void poissonHeal(QImage &work, const QImage &before, int qx0, int qy0, int qx1, int qy1,
                 int x0, int y0, int x1, int y1, double cx, double cy, double rp, double sx, double sy,
                 double inner, double op, bool full) {
    const int W = work.width(), H = work.height();
    auto srcPix = [&](int x, int y) {
        const int qx = std::clamp(int(std::lround(x + sx - cx)), qx0, qx1), qy = std::clamp(int(std::lround(y + sy - cy)), qy0, qy1);
        return reinterpret_cast<const QRgba64 *>(before.constScanLine(qy - qy0))[qx - qx0];
    };
    auto dstPix = [&](int x, int y) {
        return reinterpret_cast<const QRgba64 *>(work.constScanLine(std::clamp(y, 0, H - 1)))[std::clamp(x, 0, W - 1)];
    };
    auto ch = [](const QRgba64 &p, int c) { return double(c == 0 ? p.red() : c == 1 ? p.green() : p.blue()); };
    // The membrane (result - source) is harmonic, hence smooth: solve it on a coarse grid
    // (spot radius about 16 cells) and upsample. Cost stays small however large the spot.
    const int st = full ? 1 : std::max(1, int(rp / 16));
    const int gx0 = x0 - st, gy0 = y0 - st;
    const int gw = (x1 - gx0) / st + 3, gh = (y1 - gy0) / st + 3;
    const size_t gn = size_t(gw) * gh;
    std::vector<double> m[3];
    std::vector<unsigned char> inside(gn, 0);
    for (int c = 0; c < 3; ++c) m[c].assign(gn, 0.0);
    auto gpos = [&](int i, int g0) { return g0 + i * st; };
    for (int j = 0; j < gh; ++j)
        for (int i = 0; i < gw; ++i) {
            const size_t k = size_t(j) * gw + i;
            const int x = gpos(i, gx0), y = gpos(j, gy0);
            const bool in = std::hypot(x + 0.5 - cx, y + 0.5 - cy) < rp && x > 0 && y > 0 && x < W - 1 && y < H - 1
                            && i > 0 && j > 0 && i < gw - 1 && j < gh - 1;
            inside[k] = in ? 1 : 0;
            if (!in) {
                const QRgba64 d = dstPix(x, y), s = srcPix(x, y);
                for (int c = 0; c < 3; ++c) m[c][k] = ch(d, c) - ch(s, c);
            }
        }
    const double omega = 1.7;
    const int iters = full ? std::clamp(int(rp * rp * 0.6), 300, 4000) : 150;
    for (int it = 0; it < iters; ++it)
        for (int rb = 0; rb < 2; ++rb)
            for (int j = 1; j < gh - 1; ++j)
                for (int i = 1 + ((j + rb) & 1); i < gw - 1; i += 2) {
                    const size_t k = size_t(j) * gw + i;
                    if (!inside[k]) continue;
                    for (int c = 0; c < 3; ++c) {
                        const double v = (m[c][k - 1] + m[c][k + 1] + m[c][k - gw] + m[c][k + gw]) * 0.25;
                        m[c][k] += omega * (v - m[c][k]);
                    }
                }
    auto membrane = [&](int x, int y, int c) {
        const double fx = std::clamp(double(x - gx0) / st, 0.0, double(gw - 1)), fy = std::clamp(double(y - gy0) / st, 0.0, double(gh - 1));
        const int i0 = int(fx), j0 = int(fy), i1 = std::min(gw - 1, i0 + 1), j1 = std::min(gh - 1, j0 + 1);
        const double tx = fx - i0, ty = fy - j0;
        const double top = m[c][size_t(j0) * gw + i0] * (1 - tx) + m[c][size_t(j0) * gw + i1] * tx;
        const double bot = m[c][size_t(j1) * gw + i0] * (1 - tx) + m[c][size_t(j1) * gw + i1] * tx;
        return top * (1 - ty) + bot * ty;
    };
    auto fineStd = [&](bool source) {
        double s1 = 0, s2 = 0; int cnt = 0;
        auto L = [&](int xx, int yy) {
            const QRgba64 p = source ? srcPix(xx, yy) : dstPix(xx, yy);
            return 0.2126 * p.red() + 0.7152 * p.green() + 0.0722 * p.blue();
        };
        for (int y = std::max(1, y0 - int(rp)); y <= std::min(H - 2, y1 + int(rp)); ++y)
            for (int x = std::max(1, x0 - int(rp)); x <= std::min(W - 2, x1 + int(rp)); ++x) {
                const double dd = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / rp;
                const bool pick = source ? dd < 0.8 : (dd > 1.1 && dd < 1.6);
                if (!pick) continue;
                const double e = L(x, y) - (L(x - 1, y) + L(x + 1, y) + L(x, y - 1) + L(x, y + 1)) * 0.25;
                s1 += e; s2 += e * e; ++cnt;
            }
        if (cnt < 4) return 0.0;
        return std::sqrt(std::max(0.0, s2 / cnt - (s1 / cnt) * (s1 / cnt)));
    };
    const double gs = fineStd(true), gd = fineStd(false);
    const double grain = gs > 1e-6 ? std::clamp(gd / gs, 0.5, 2.0) : 1.0;
    for (int y = y0; y <= y1; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(work.scanLine(y));
        for (int x = x0; x <= x1; ++x) {
            const double dist = std::hypot(x + 0.5 - cx, y + 0.5 - cy) / rp;
            if (dist >= 1 || x <= 0 || y <= 0 || x >= W - 1 || y >= H - 1) continue;
            const double a = op * (dist <= inner ? 1 : 1 - smoothStep((dist - inner) / std::max(1e-6, 1 - inner)));
            const QRgba64 s = srcPix(x, y);
            const QRgba64 sl = srcPix(x - 1, y), sr = srcPix(x + 1, y), st_ = srcPix(x, y - 1), sb = srcPix(x, y + 1);
            double v[3];
            for (int c = 0; c < 3; ++c) {
                const double nb = (ch(sl, c) + ch(sr, c) + ch(st_, c) + ch(sb, c)) / 4.0;
                v[c] = ch(s, c) + membrane(x, y, c) + (grain - 1.0) * (ch(s, c) - nb);
            }
            const QRgba64 d = row[x];
            row[x] = QRgba64::fromRgba64(to16(d.red() * (1 - a) + v[0] * a), to16(d.green() * (1 - a) + v[1] * a),
                                         to16(d.blue() * (1 - a) + v[2] * a), 65535);
        }
    }
}


namespace {
thread_local bool t_previewHeal = false;
struct HealCache {
    qint64 key = 0;
    QSize size;
    bool preview = false;
    QVector<Adjust::Spot> spots;
    QImage healed;
};
QMutex g_healMutex;
HealCache g_healCache[2];
bool sameSpot(const Adjust::Spot &a, const Adjust::Spot &b) {
    return a.x == b.x && a.y == b.y && a.r == b.r && a.sx == b.sx && a.sy == b.sy && a.feather == b.feather
           && a.opacity == b.opacity && a.clone == b.clone;
}
}

void setPreviewHeal(bool on) { t_previewHeal = on; }
bool previewHeal() { return t_previewHeal; }

// 0.8.2 Remove (background): brush masks with ai == 6 are LaMa removal ops, stored non-destructively.
namespace {
RemoveFn g_remove = nullptr;
struct RemoveCache { qint64 key = 0; QString ops; QImage out; };
QMutex g_removeMutex;
RemoveCache g_removeCache;
}
void setRemoveProvider(RemoveFn fn) { g_remove = fn; }
static bool isRemoval(const Adjust::Mask &m) { return m.type == 3 && isAi(m.ai, AiMaskKind::Remove); }

static void applyRemovals(QImage &img, const Adjust &a) {
    if (!g_remove || img.isNull()) return;
    QString ops;
    for (const Adjust::Mask &m : a.masks)
        if (isRemoval(m) && !m.dabs.isEmpty()) {
            ops += m.autoMask ? QStringLiteral("O") : QStringLiteral("n");
            for (const Adjust::Dab &d : m.dabs)
                ops += QStringLiteral("%1:%2:%3:%4:%5:%6/").arg(d.x).arg(d.y).arg(d.r).arg(d.flow).arg(d.feather).arg(d.erase ? 1 : 0);
            ops += QLatin1Char(';');
        }
    if (ops.isEmpty()) return;
    {
        QMutexLocker lock(&g_removeMutex);
        if (g_removeCache.key == img.cacheKey() && g_removeCache.ops == ops && g_removeCache.out.size() == img.size()) { img = g_removeCache.out; return; }
    }
    const QImage srcCopy = img;
    QImage work = img;
    for (const Adjust::Mask &m : a.masks) {
        if (!isRemoval(m) || m.dabs.isEmpty()) continue;
        Adjust::Mask b = m;
        b.autoMask = false;
        b.invert = false;
        b.ai = aiCode(AiMaskKind::None);
        std::vector<float> map = maskMap(b, work.width(), work.height(), QImage());
        QString err;
        QImage out = g_remove(work, map, m.autoMask, &err);
        if (!out.isNull() && out.size() == work.size()) work = out;
    }
    {
        QMutexLocker lock(&g_removeMutex);
        g_removeCache = RemoveCache{srcCopy.cacheKey(), ops, work};
    }
    img = work;
}

void applySpots(QImage &img, const QVector<Adjust::Spot> &spots) {
    if (spots.isEmpty() || img.isNull()) return;
    const bool deep = img.depth() == 64;
    const bool preview = t_previewHeal;
    QImage work;
    int start = 0;
    {
        QMutexLocker lock(&g_healMutex);
        const HealCache &c = g_healCache[preview ? 1 : 0];
        if (c.key == img.cacheKey() && c.size == img.size() && c.preview == preview && !c.healed.isNull()
            && c.spots.size() < spots.size()) {
            bool prefix = true;
            for (int i = 0; i < c.spots.size() && prefix; ++i) prefix = sameSpot(c.spots[i], spots[i]);
            if (prefix) { work = c.healed.copy(); start = c.spots.size(); }
        }
    }
    if (work.isNull()) work = img.convertToFormat(QImage::Format_RGBX64);
    const double W = work.width(), H = work.height(), shortEdge = std::min(W, H);
    for (int si = start; si < spots.size(); ++si) {
        const Adjust::Spot &sp = spots[si];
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
        if (!sp.clone) {
            poissonHeal(work, before, qx0, qy0, qx1, qy1, x0, y0, x1, y1, cx, cy, rp, sx, sy, inner, op, !preview);
            continue;
        }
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
    {
        QMutexLocker lock(&g_healMutex);
        HealCache &c = g_healCache[preview ? 1 : 0];
        c.key = img.cacheKey(); c.size = img.size(); c.preview = preview; c.spots = spots; c.healed = work;   // shared (copy-on-write); later edits detach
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
    a.local.warmth = std::round(std::clamp(w, -100.0, 100.0));
    a.local.tint = std::round(std::clamp(t, -100.0, 100.0));
}

namespace {
double smoothGrade(double t) { t = std::clamp(t, 0.0, 1.0); return t * t * (3 - 2 * t); }

struct ColourOps {
    bool hsl = false, bw = false, grade = false;
    const double *hh, *hs, *hl, *bwm;
    double cgHue[3], cgSat[3], cgLum[3], blend, balance;
    ColourOps(const LocalAdjust &a, const Adjust *global)
        : hh(a.hslHue), hs(a.hslSat), hl(a.hslLum), bwm(global ? global->bwMix : nullptr),
          blend(global ? global->cgBlend : 50), balance(global ? global->cgBalance : 0) {
        for (int i = 0; i < 8; ++i) hsl |= a.hslHue[i] != 0 || a.hslSat[i] != 0 || a.hslLum[i] != 0;
        bw = global && global->bw;   // B&W and colour grading are global until 0.8.3
        for (int i = 0; i < 3; ++i) {
            cgHue[i] = global ? global->cgHue[i] : 0;
            cgSat[i] = global ? global->cgSat[i] : 0;
            cgLum[i] = global ? global->cgLum[i] : 0;
            grade |= cgSat[i] != 0 || cgLum[i] != 0;
        }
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

// The single adjustment path: global edit (M == nullptr) and every mask use it.
namespace {
void applyLocal(QImage &img, const LocalAdjust &a, const float *M, const Adjust *global) {
    const int height = img.height(), width = img.width();
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
    if (!M || a.hasTone()) {
    // Per-channel LUTs (14-bit index, 16-bit output): linear exposure + white
    // balance, then tone and the tone curve in gamma space.
    const double gain = std::pow(2.0, a.exposure);
    // Warmth +/-100 = +/-40% red/blue gain, tint +/-100 = +/-30% green (wide enough for indoor tungsten casts).
    const double wb[3] = {1 + a.warmth * kWarm + a.tint * kTint / 2, 1 - a.tint * kTint, 1 - a.warmth * kWarm + a.tint * kTint / 2};
    const double c = a.contrast / 100, h = a.highlights / 100, s = a.shadows / 100;
    double ys[5];
    bool curve = false;
    for (int i = 0; i < 5; ++i) { ys[i] = std::clamp(i / 4.0 + (global ? global->curve[i] : 0.0) / 100, 0.0, 1.0); curve |= global && std::abs(global->curve[i]) > 1e-6; }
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
            if (global && global->points.size() >= 2) x = evalPointCurve(global->points, std::clamp(x, 0.0, 1.0));
            lut[size_t(ch * kLutSize + i)] = to16(x * 65535);
        }

    const double sat = a.saturation / 100, vib = a.vibrance / 100;
    const double skinSat = a.skinSat / 100, skinLum = a.skinLum / 100;
    const bool colour = sat != 0 || vib != 0 || skinSat != 0 || skinLum != 0;
    // Raw pointer + stride: no implicit detach inside the parallel loop.
    const quint16 *const L = lut.data();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
        for (int x = 0; x < width; ++x) {
            if (M && M[size_t(y) * size_t(width) + size_t(x)] < 1e-3) continue;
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
            if (M) {
                const double wgt = M[size_t(y) * size_t(width) + size_t(x)];
                const QRgba64 o = row[x];
                r = o.red() + (std::clamp(r, 0.0, 65535.0) - o.red()) * wgt;
                g = o.green() + (std::clamp(g, 0.0, 65535.0) - o.green()) * wgt;
                b = o.blue() + (std::clamp(b, 0.0, 65535.0) - o.blue()) * wgt;
            }
            row[x] = QRgba64::fromRgba64(to16(r), to16(g), to16(b), 65535);
        }
    }
    }
    {
        const ColourOps ops(a, global);
        if (ops.any()) {
#pragma omp parallel for schedule(static)
            for (int y = 0; y < height; ++y) {
                auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
                for (int x = 0; x < width; ++x) {
                    const double wgt = M ? double(M[size_t(y) * size_t(width) + size_t(x)]) : 1.0;
                    if (M && wgt < 1e-3) continue;
                    double r = row[x].red(), g = row[x].green(), b = row[x].blue();
                    ops.apply(r, g, b);
                    if (M) {
                        const QRgba64 o = row[x];
                        r = o.red() + (r - o.red()) * wgt;
                        g = o.green() + (g - o.green()) * wgt;
                        b = o.blue() + (b - o.blue()) * wgt;
                    }
                    row[x] = QRgba64::fromRgba64(to16(r), to16(g), to16(b), 65535);
                }
            }
        }
        if (std::abs(a.dehaze) > 1e-6) applyDehaze(img, a.dehaze / 100, M);
    }
    const int shortEdge = qMin(width, height);
    if (a.smooth > 1e-6) {   // masks smooth a little more strongly and over a wider blotch scale (as in 0.8.0)
        const double sm = std::clamp(a.smooth, 0.0, 100.0) / 100;
        skinSmooth3(img, sm, std::clamp(a.bodySmooth, 0.0, 100.0) / 100 * sm, M, M != nullptr);
    }
    if (std::abs(a.clarity) > 1e-6) localContrast(img, a.clarity / 100 * 0.8, qMax(2, shortEdge / 16), true, M);
    if (std::abs(a.texture) > 1e-6) localContrast(img, a.texture / 100 * 0.8, qMax(2, shortEdge / 300), false, M);
    if (a.sharpen > 1e-6) localContrast(img, a.sharpen / 100 * 1.5, qMax(2, shortEdge / 300), false, M);
    if (a.blur > 1e-6) {   // background blur: blend toward a blurred copy, radius grows with the amount
        const QImage soft = blurred(img, qMax(2, int(2 + a.blur / 100 * shortEdge / 40)));
        const double mix = std::min(1.0, a.blur / 25);
#pragma omp parallel for schedule(static)
        for (int y = 0; y < height; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
            const auto *b = reinterpret_cast<const QRgba64 *>(soft.constScanLine(y));
            for (int x = 0; x < width; ++x) {
                const double t = mix * (M ? M[size_t(y) * size_t(width) + size_t(x)] : 1.f);
                if (t < 1e-4) continue;
                row[x] = QRgba64::fromRgba64(to16(row[x].red() + t * (b[x].red() - row[x].red())),
                                             to16(row[x].green() + t * (b[x].green() - row[x].green())),
                                             to16(row[x].blue() + t * (b[x].blue() - row[x].blue())), 65535);
            }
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
    applyRemovals(pre, a);
    if (!a.spots.isEmpty()) applySpots(pre, a.spots);
    img = applyGeometry(pre, a).convertToFormat(QImage::Format_RGBX64);
    img.detach();
    const bool legacy = std::any_of(a.masks.begin(), a.masks.end(), [](const Adjust::Mask &m) { return !m.src; });
    const QImage maskRef = legacy ? img.copy() : QImage();   // what pre-0.6 masks were drawn on

    const int height = img.height(), width = img.width();
    // Implicit copy; tone/colour detach img, leaving this healed, geometry-applied reference
    // (and therefore the model cache key) independent of tone, look, vignette and grain.
    const QImage lensRef = a.lensBlur > 1e-3 ? img : QImage();
    applyLocal(img, a.local, nullptr, &a);
    for (const Adjust::Mask &m : a.masks) {
        if (isRemoval(m)) continue;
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
        applyLocal(img, m.local, map.data(), nullptr);
    }
    // Lens blur precedes finishing so the vignette covers the blurred result and grain stays uniform.
    if (a.lensBlur > 1e-3) applyLensBlur(img, lensRef, a);
    CubeLut finishLut;
    if (!a.lut.isEmpty() && a.lutAmount > 1e-3) {
        finishLut = loadCubeLut(a.lut);
        if (!finishLut.valid() || (!a.lutHash.isEmpty() && finishLut.sha256 != a.lutHash)) finishLut = CubeLut();
    }
    // Finishing: split toning, vignette, optional LUT, then grain (the last pixel operation).
    enum class Finish { All, BeforeGrain, GrainOnly };
    const auto finish = [&](Finish mode) {
        const bool beforeGrain = mode != Finish::GrainOnly;
        const bool addGrain = mode != Finish::BeforeGrain;
        if ((beforeGrain && (a.splitSh != 0 || a.splitHi != 0 || a.vignette != 0)) || (addGrain && a.grain > 0)) {
            const int W = img.width(), H = img.height();
            const double gs = !addGrain ? 0.0 : a.grain / 100.0 * 0.07 * 65535.0, vg = !beforeGrain ? 0.0 : a.vignette / 100.0 * 0.75;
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
                    if (beforeGrain) {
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
    };
    if (finishLut.valid()) {
        finish(Finish::BeforeGrain);
        applyCubeLut(img, finishLut, a.lutAmount / 100.0);
        finish(Finish::GrainOnly);
    } else {
        finish(Finish::All);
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
    a.local.exposure = num("Exposure2012");
    a.local.contrast = num("Contrast2012");
    a.local.highlights = num("Highlights2012");
    a.local.shadows = num("Shadows2012");
    a.local.saturation = num("Saturation");
    a.local.vibrance = num("Vibrance");
    a.local.skinSat = num("SaturationAdjustmentOrange");
    a.local.skinLum = num("LuminanceAdjustmentOrange");
    if (v.contains("IncrementalTemperature")) a.local.warmth = num("IncrementalTemperature");
    else if (v.contains("Temperature")) a.local.warmth = std::clamp((num("Temperature") - 5500) / 30, -100.0, 100.0);
    if (v.contains("IncrementalTint")) a.local.tint = num("IncrementalTint");
    else if (v.contains("Tint")) a.local.tint = std::clamp(num("Tint") * 0.66, -100.0, 100.0);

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
        mk("Moody low-key", "ev=-0.45;con=35;hi=-40;sh=-25;warm=4;sat=-30;clar=18;c0=10;c25=-6;c100=-8;ssh=-25;shi=10;vig=45;grain=12;mask=1,0.5,0.5,0.42,0.45,70,1,-0.6,0,0,0,0,100,0,0,1;hh=42,42,0,0,0,0,0,0"),
        mk("Clean beach", "ev=0.25;con=15;hi=-60;sh=25;warm=-4;vib=35;skinsat=-10;tex=12;c25=-3;c75=4"),
        mk("Soft glow", "ev=0.15;con=-28;hi=-30;sh=25;clar=-40;skinlum=8;sm=30;c0=10;shi=15;vig=15"),
        mk("Golden hour", "warm=24;tint=4;vib=22;hi=-30;sh=15;c0=8;skinsat=-5;ssh=20;shi=35;vig=20"),
        mk("Film matte", "con=-15;sat=-28;warm=4;c0=18;c25=6;c75=-3;c100=-12;ssh=-10;shi=12;grain=30;vig=12;hh=8,8,0,0,0,0,0,0"),
        mk("Pool blue", "warm=-14;vib=40;skinsat=-15;skinlum=6;hi=-35;con=14;ssh=-25;c25=-3;c75=3;hh=8,8,0,0,0,0,0,0"),
        mk("Classic B&W", "sat=-100;con=35;clar=20;c0=-4;c25=-4;c75=4;grain=15;vig=20"),
        mk("Skin retouch", "sm=60;tex=-15;skinsat=-8;skinlum=6"),
        mk("Sun-kissed swim", "ev=0.3;con=12;hi=-55;sh=30;warm=12;tint=2;vib=25;skinsat=-6;skinlum=8;sm=15;c0=6;shi=25;vig=10"),
        mk("Bright beach high-key", "ev=0.65;con=-12;hi=-75;sh=50;warm=2;vib=28;sat=-6;skinsat=-10;skinlum=10;c0=10;c100=-5"),
        mk("Window-light glow", "ev=0.15;con=-22;hi=-45;sh=25;warm=8;clar=-28;skinlum=8;sm=25;c0=10;shi=15;mask=1,0.5,0.45,0.5,0.55,80,1,-0.5,0,0,0,0,100,0,0,1"),
        mk("Low-key portrait", "ev=-0.5;con=30;hi=-30;sh=-22;warm=8;sat=-25;skinsat=-4;skinlum=5;sm=20;clar=10;c0=12;c100=-8;ssh=-12;shi=18;vig=35;mask=1,0.5,0.45,0.38,0.42,75,1,-0.9,0,0,0,0,100,0,0,1;hh=30,30,0,0,0,0,0,0"),
        // 0.7: distinct popular looks
        mk("Golden-hour glow", "ev=0.15;warm=30;tint=6;vib=20;con=-8;hi=-40;sh=20;clar=-15;c0=12;ssh=25;shi=45;vig=25;sm=10;hh=8,8,0,0,0,0,0,0"),
        mk("Clean bright commercial", "ev=0.45;con=18;hi=-50;sh=35;warm=-2;vib=18;sat=4;tex=15;clar=10;c25=-3;c75=5;skinlum=6"),
        mk("Dark & dramatic", "ev=-0.6;con=45;hi=-50;sh=-35;sat=-35;clar=30;c0=4;c25=-10;c75=4;c100=-6;ssh=-15;vig=60;grain=10;hh=44,44,0,0,0,0,0,0"),
        mk("Soft matte film", "ev=0.1;con=-25;sat=-20;warm=6;c0=24;c25=8;c75=-4;c100=-16;ssh=-15;shi=20;grain=40;vig=15;clar=-10;hh=10,10,0,0,0,0,0,0"),
        mk("Cinematic teal & orange", "con=25;sat=-10;vib=25;warm=4;hi=-25;sh=10;c0=6;c100=-6;ssh=-55;shi=45;vig=30;skinsat=5;hh=8,8,0,0,0,0,0,0"),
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
        mk("Film Portra", "c0=18;warm=10;sat=-8;cg=120,8,0,0,0,0,0,0,0,50,0;grain=20;hh=18,18,0,0,0,0,0,0"),
        mk("Matte Lace", "c0=12;sat=-15;hs=18,18,0,0,0,0,0,0;con=-8;hh=12,12,0,0,0,0,0,0"),
    };
    // Built-in looks that include a mask keep it; the others never touch masks.
    for (Preset &p : v) if (!p.adjust.masks.isEmpty()) p.groups |= SyncMasks;
    return v;
}

Adjust scaleAdjust(const Adjust &look, double k) {
    Adjust o = look;
    o.local.scale(k);
    for (const Field &f : kFields) o.*(f.member) = look.*(f.member) * k;
    for (int i = 0; i < 5; ++i) o.curve[i] = look.curve[i] * k;
    o.grain = std::clamp(o.grain, 0.0, 100.0);
    for (int i = 0; i < 8; ++i) o.bwMix[i] *= k;
    for (int i = 0; i < 3; ++i) { o.cgSat[i] = std::clamp(o.cgSat[i] * k, 0.0, 100.0); o.cgLum[i] *= k; }
    for (Adjust::Mask &m : o.masks) m.local.scale(k);
    return o;
}

Adjust syncAdjust(Adjust dst, const Adjust &src, int g) {
    for (const LocalField &f : kLocalFields)
        if (g & f.group) dst.local.*(f.member) = src.local.*(f.member);
    if (g & SyncColour)
        for (const LocalArray &f : kLocalArrays)
            for (int i = 0; i < 8; ++i) (dst.local.*(f.member))[i] = (src.local.*(f.member))[i];
    if (g & SyncCurve) { for (int i = 0; i < 5; ++i) dst.curve[i] = src.curve[i]; dst.points = src.points; }
    if (g & SyncColour) {
        dst.splitSh = src.splitSh; dst.splitHi = src.splitHi;
        dst.splitShHue = src.splitShHue; dst.splitHiHue = src.splitHiHue; dst.splitBal = src.splitBal;
        dst.bw = src.bw;
        for (int i = 0; i < 8; ++i) dst.bwMix[i] = src.bwMix[i];
        for (int i = 0; i < 3; ++i) { dst.cgHue[i] = src.cgHue[i]; dst.cgSat[i] = src.cgSat[i]; dst.cgLum[i] = src.cgLum[i]; }
        dst.cgBlend = src.cgBlend; dst.cgBalance = src.cgBalance;
        dst.lut = src.lut; dst.lutAmount = src.lutAmount; dst.lutHash = src.lutHash;
    }
    if (g & SyncPresence) {
        dst.grain = src.grain; dst.vignette = src.vignette;
        dst.vigMid = src.vigMid; dst.vigRound = src.vigRound; dst.vigFeather = src.vigFeather; dst.vigHilite = src.vigHilite;
        dst.grainSize = src.grainSize; dst.grainRough = src.grainRough;
        dst.lensBlur = src.lensBlur; dst.lensFocus = src.lensFocus; dst.lensFocusX = src.lensFocusX; dst.lensFocusY = src.lensFocusY; dst.lensBokeh = src.lensBokeh;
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
    const size_t W = size_t(w);
    // Edge mask from the local gradient of luminance (3x3 Sobel), normalised to the frame's own strong edges.
    std::vector<float> lum(W * size_t(h));
    float *const L = lum.data();
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const auto *row = reinterpret_cast<const QRgba64 *>(in.constScanLine(y));
        for (int x = 0; x < w; ++x) L[size_t(y) * W + size_t(x)] = float(luma16(row[x]));
    }
    auto sobel = [w, h, W](const float *a, float *g) {
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            const float *t = a + size_t(std::max(y - 1, 0)) * W, *m = a + size_t(y) * W, *b = a + size_t(std::min(y + 1, h - 1)) * W;
            float *o = g + size_t(y) * W;
            for (int x = 0; x < w; ++x) {
                const int l = x > 0 ? x - 1 : 0, r = x + 1 < w ? x + 1 : w - 1;
                const float gx = (t[r] + 2 * m[r] + b[r]) - (t[l] + 2 * m[l] + b[l]);
                const float gy = (b[l] + 2 * b[x] + b[r]) - (t[l] + 2 * t[x] + t[r]);
                o[x] = std::sqrt(gx * gx + gy * gy);
            }
        }
    };
    std::vector<float> grad(lum.size());
    sobel(L, grad.data());
    std::vector<float> sample;
    for (size_t i = 0; i < grad.size(); i += std::max<size_t>(1, grad.size() / 20000)) sample.push_back(grad[i]);
    std::nth_element(sample.begin(), sample.begin() + sample.size() * 9 / 10, sample.end());
    const float strong = std::max(1.f, sample[sample.size() * 9 / 10]);

    // Coarse edges and skin weights change slowly, so compute them on a reduced image and upsample.
    // Blurred luminance keeps skin texture (pores, fine hair) from being taken for an edge.
    const int rad = std::max(1, std::min(w, h) / 700);
    const int f = std::min(w, h) >= 1400 ? 2 : 1;
    const int sw2 = (w + f - 1) / f, sh2 = (h + f - 1) / f;
    std::vector<float> small(size_t(sw2) * size_t(sh2)), smallSkin(size_t(sw2) * size_t(sh2));
#pragma omp parallel for schedule(static)
    for (int y = 0; y < sh2; ++y)
        for (int x = 0; x < sw2; ++x) {
            double acc = 0, cr = 0, cg = 0, cb = 0, cs = 0;
            int n = 0;
            for (int yy = y * f; yy < std::min(h, y * f + f); ++yy) {
                const auto *row = reinterpret_cast<const QRgba64 *>(in.constScanLine(yy));
                for (int xx = x * f; xx < std::min(w, x * f + f); ++xx) {
                    const size_t q = size_t(yy) * W + size_t(xx);
                    acc += L[q];
                    if (haveSkin) cs += (*skin)[q];
                    else { cr += row[xx].red(); cg += row[xx].green(); cb += row[xx].blue(); }
                    ++n;
                }
            }
            const size_t q = size_t(y) * size_t(sw2) + size_t(x);
            small[q] = float(acc / n);
            smallSkin[q] = float(std::clamp(haveSkin ? cs / n : sharpenSkinWeight(cr / n, cg / n, cb / n), 0.0, 1.0));
        }

    const int r2 = std::max(1, rad / f);
    std::vector<float> tmp(small.size()), blurL(small.size());
#pragma omp parallel for schedule(static)
    for (int y = 0; y < sh2; ++y) {
        const float *a = small.data() + size_t(y) * size_t(sw2);
        float *o = tmp.data() + size_t(y) * size_t(sw2);
        auto at = [&](int x) { return double(a[std::clamp(x, 0, sw2 - 1)]); };
        double acc = 0;
        for (int q = -r2; q <= r2; ++q) acc += at(q);
        for (int x = 0; x < sw2; ++x) {
            o[x] = float(acc / (2 * r2 + 1));
            acc += at(x + r2 + 1) - at(x - r2);
        }
    }
#pragma omp parallel for schedule(static)
    for (int y = 0; y < sh2; ++y) {
        float *o = blurL.data() + size_t(y) * size_t(sw2);
        for (int x = 0; x < sw2; ++x) o[x] = 0;
        for (int q = -r2; q <= r2; ++q) {
            const float *a = tmp.data() + size_t(std::clamp(y + q, 0, sh2 - 1)) * size_t(sw2);
            for (int x = 0; x < sw2; ++x) o[x] += a[x];
        }
        for (int x = 0; x < sw2; ++x) o[x] /= float(2 * r2 + 1);
    }
    std::vector<float> coarse(small.size());
#pragma omp parallel for schedule(static)
    for (int y = 0; y < sh2; ++y) {
        const float *t = blurL.data() + size_t(std::max(y - 1, 0)) * size_t(sw2);
        const float *m = blurL.data() + size_t(y) * size_t(sw2);
        const float *b = blurL.data() + size_t(std::min(y + 1, sh2 - 1)) * size_t(sw2);
        for (int x = 0; x < sw2; ++x) {
            const int l = std::max(x - 1, 0), r = std::min(x + 1, sw2 - 1);
            const float gx = (t[r] + 2 * m[r] + b[r]) - (t[l] + 2 * m[l] + b[l]);
            const float gy = (b[l] + 2 * b[x] + b[r]) - (t[l] + 2 * t[x] + t[r]);
            coarse[size_t(y) * size_t(sw2) + size_t(x)] = std::sqrt(gx * gx + gy * gy) / float(f);
        }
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
            double sw, coarseValue;
            if (f == 1) { sw = smallSkin[i]; coarseValue = coarse[i]; }
            else {
                const float fx = std::clamp((float(x) + 0.5f) / f - 0.5f, 0.f, float(sw2 - 1));
                const float fy = std::clamp((float(y) + 0.5f) / f - 0.5f, 0.f, float(sh2 - 1));
                const int x0 = int(fx), y0 = int(fy), x1 = std::min(x0 + 1, sw2 - 1), y1 = std::min(y0 + 1, sh2 - 1);
                const float tx = fx - float(x0), ty = fy - float(y0);
                auto up = [&](const std::vector<float> &v) {
                    const float *p0 = v.data() + size_t(y0) * size_t(sw2), *p1 = v.data() + size_t(y1) * size_t(sw2);
                    const float top = p0[x0] + (p0[x1] - p0[x0]) * tx, bot = p1[x0] + (p1[x1] - p1[x0]) * tx;
                    return double(top + (bot - top) * ty);
                };
                sw = up(smallSkin); coarseValue = up(coarse);
            }
            const double ce = std::clamp(coarseValue / (0.30 * strong), 0.0, 1.0);
            const double coarseEdge = ce * ce * (3 - 2 * ce);   // real contours only, not texture
            // Skin: sharpen only coarse edges, and fade out fully as the skin weight rises.
            const double t = std::clamp((sw - 0.25) / 0.35, 0.0, 1.0);
            const double skinness = t * t * (3 - 2 * t);          // 1 once the pixel is clearly skin
            const double skinEdge = coarseEdge * (1 - skinness);  // contours keep some sharpening, texture none
            const double wgt = edge * (1 - skinness) + skinEdge * skinness;
            // Flat dark backgrounds: no sharpening, so JPEG 8x8 blocking is not amplified.
            const double lum = luma16(p) / 65535.0;
            const double dark = 1 - smoothStep((lum - 0.06) / 0.14);          // 1 below 6% luma, 0 above 20%
            const double flat = 1 - coarseEdge;
            const double darkGate = 1 - dark * flat * (1 - skinness);
            double sum[3] = {0, 0, 0};
            for (int j = 0; j < 3; ++j)
                for (int ii = -1; ii <= 1; ++ii) {
                    const QRgba64 &q = rows[j][std::clamp(x + ii, 0, w - 1)];
                    sum[0] += q.red(); sum[1] += q.green(); sum[2] += q.blue();
                }
            const double kk = k * wgt * darkGate;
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


// --- 0.8.3: .cube 1D/3D LUT engine + SHA-256 source fingerprint + skin-hue shift ---

QString lutDir() {
    const QString env = qEnvironmentVariable("KODAWARI_LUTS_DIR");
    QString d;
    if (!env.isEmpty()) d = env;
    else {
        const QString appImage = qEnvironmentVariable("APPIMAGE");
        const QString bin = QCoreApplication::applicationDirPath();
        if (!appImage.isEmpty()) {
            const QString parent = QFileInfo(appImage).absolutePath();
            if (QFileInfo(parent).isWritable()) d = parent + QStringLiteral("/luts");
        } else if (QFileInfo::exists(bin + "/luts")) d = bin + "/luts";
        else if (QFileInfo(bin + "/../dist").isDir() && QFileInfo(bin + "/../dist").isWritable())
            d = QDir::cleanPath(bin + "/../dist/luts");
    }
    if (d.isEmpty() || !QDir().mkpath(d)) {
        d = presetDir() + QStringLiteral("/luts");
        QDir().mkpath(d);
    }
    return d;
}

QStringList listCubeLuts() {
    QStringList out = QDir(lutDir()).entryList({QStringLiteral("*.cube"), QStringLiteral("*.CUBE")}, QDir::Files, QDir::Name);
    out += QDir(presetDir() + "/luts").entryList({QStringLiteral("*.cube"), QStringLiteral("*.CUBE")}, QDir::Files, QDir::Name);
    out.removeDuplicates();
    return out;
}

static QString resolveLutPath(const QString &pathOrName) {
    if (pathOrName.isEmpty()) return {};
    const QString file = QFileInfo(pathOrName).fileName();
    if (!QFileInfo(pathOrName).isAbsolute()) {
        const QString portable = lutDir() + '/' + file;
        if (QFileInfo::exists(portable)) return portable;
    }
    if (QFileInfo::exists(pathOrName)) return pathOrName;
    for (const QString &dir : {lutDir(), presetDir() + QStringLiteral("/luts")}) {
        const QString p = dir + '/' + file;
        if (QFileInfo::exists(p)) return p;
    }
    return {};
}

CubeLut loadCubeLut(const QString &pathOrName, QString *error) {
    const QString path = resolveLutPath(pathOrName);
    if (path.isEmpty()) {
        if (error) *error = QStringLiteral("LUT file not found: %1").arg(pathOrName);
        return {};
    }
    const QFileInfo fi(path);
    struct CacheEntry { qint64 mtime = 0, size = 0; CubeLut lut; };
    static QMutex mu;
    static QHash<QString, CacheEntry> cache;
    const qint64 mt = fi.lastModified().toMSecsSinceEpoch(), sz = fi.size();
    {
        QMutexLocker lk(&mu);
        auto it = cache.constFind(path);
        if (it != cache.cend() && it->mtime == mt && it->size == sz) return it->lut;
    }

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("Cannot open LUT: %1").arg(path);
        return {};
    }
    const QByteArray raw = f.readAll();
    CubeLut lut;
    lut.path = path;
    lut.sha256 = QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
    lut.title = fi.completeBaseName();

    QTextStream ts(raw);
    while (!ts.atEnd()) {
        QString line = ts.readLine();
        const int hashPos = line.indexOf('#');
        if (hashPos >= 0) line.truncate(hashPos);
        line = line.trimmed();
        if (line.isEmpty()) continue;
        if (line.startsWith(QLatin1String("TITLE"), Qt::CaseInsensitive)) {
            QString t = line.mid(5).trimmed();
            if (t.size() >= 2 && t.startsWith('"') && t.endsWith('"')) t = t.mid(1, t.size() - 2);
            if (!t.isEmpty()) lut.title = t;
            continue;
        }
        const QStringList tok = line.simplified().split(' ', Qt::SkipEmptyParts);
        if (tok.isEmpty()) continue;
        if (tok[0].compare(QLatin1String("LUT_3D_SIZE"), Qt::CaseInsensitive) == 0 && tok.size() >= 2) {
            lut.size3d = tok[1].toInt();
            if (lut.size3d >= 2 && lut.size3d <= 129) lut.data.reserve(size_t(lut.size3d) * lut.size3d * lut.size3d * 3);
            continue;
        }
        if (tok[0].compare(QLatin1String("LUT_1D_SIZE"), Qt::CaseInsensitive) == 0 && tok.size() >= 2) {
            lut.size1d = tok[1].toInt();
            if (lut.size1d >= 2 && lut.size1d <= 65536) lut.data.reserve(size_t(lut.size1d) * 3);
            continue;
        }
        if (tok[0].compare(QLatin1String("DOMAIN_MIN"), Qt::CaseInsensitive) == 0 && tok.size() >= 4) {
            for (int c = 0; c < 3; ++c) lut.domMin[c] = tok[c + 1].toFloat();
            continue;
        }
        if (tok[0].compare(QLatin1String("DOMAIN_MAX"), Qt::CaseInsensitive) == 0 && tok.size() >= 4) {
            for (int c = 0; c < 3; ++c) lut.domMax[c] = tok[c + 1].toFloat();
            continue;
        }
        if (tok.size() >= 3) {
            bool ok0 = false, ok1 = false, ok2 = false;
            const float r = tok[0].toFloat(&ok0), g = tok[1].toFloat(&ok1), b = tok[2].toFloat(&ok2);
            if (ok0 && ok1 && ok2) { lut.data.push_back(r); lut.data.push_back(g); lut.data.push_back(b); }
        }
    }
    if (!lut.valid()) {
        if (error) *error = QStringLiteral("Invalid .cube LUT (%1): expected %2 values, got %3")
            .arg(fi.fileName())
            .arg(lut.size3d >= 2 ? qulonglong(lut.size3d) * lut.size3d * lut.size3d * 3 : qulonglong(lut.size1d) * 3)
            .arg(qulonglong(lut.data.size()));
        return {};
    }
    {
        QMutexLocker lk(&mu);
        if (cache.size() > 32) cache.clear();
        cache.insert(path, {mt, sz, lut});
    }
    return lut;
}

QString importCubeLut(const QString &srcPath, QString *fingerprintOut, QString *error) {
    const CubeLut lut = loadCubeLut(srcPath, error);
    if (!lut.valid()) return {};
    if (fingerprintOut) *fingerprintOut = lut.sha256;
    QString base = QFileInfo(srcPath).completeBaseName();
    base.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]+")), QStringLiteral("_"));
    if (base.isEmpty()) base = QStringLiteral("look");
    const QString destName = base + QStringLiteral("-") + lut.sha256.left(8) + QStringLiteral(".cube");
    const QString destPath = lutDir() + '/' + destName;
    if (!QFileInfo::exists(destPath)) {
        QFile in(srcPath);
        if (!in.open(QIODevice::ReadOnly)) {
            if (error) *error = QStringLiteral("Cannot read %1").arg(srcPath);
            return {};
        }
        QSaveFile out(destPath);
        if (!out.open(QIODevice::WriteOnly) || out.write(in.readAll()) < 0 || !out.commit()) {
            if (error) *error = QStringLiteral("Cannot save LUT to %1").arg(destPath);
            return {};
        }
    }
    return destName;
}

void applyCubeLut(QImage &img, const CubeLut &lut, double amount) {
    if (!lut.valid() || amount <= 1e-4 || img.isNull()) return;
    const double amt = std::clamp(amount, 0.0, 1.0);
    const bool deep = img.depth() == 64;
    if (!deep) img = img.convertToFormat(QImage::Format_RGBX64);
    const int w = img.width(), h = img.height();
    uchar *const base = img.bits();
    const qsizetype stride = img.bytesPerLine();
    const float *const d = lut.data.data();
    const float invSpan[3] = {
        1.f / std::max(1e-6f, lut.domMax[0] - lut.domMin[0]),
        1.f / std::max(1e-6f, lut.domMax[1] - lut.domMin[1]),
        1.f / std::max(1e-6f, lut.domMax[2] - lut.domMin[2])
    };
    if (lut.size3d >= 2) {
        const int N = lut.size3d;
        const size_t N2 = size_t(N) * N;
        auto at = [d, N, N2](int r, int g, int b) -> const float * {
            return d + (size_t(r) + size_t(g) * N + size_t(b) * N2) * 3;
        };
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
            for (int x = 0; x < w; ++x) {
                const float r0 = row[x].red() / 65535.f, g0 = row[x].green() / 65535.f, b0 = row[x].blue() / 65535.f;
                const float cr = std::clamp((r0 - lut.domMin[0]) * invSpan[0], 0.f, 1.f) * (N - 1);
                const float cg = std::clamp((g0 - lut.domMin[1]) * invSpan[1], 0.f, 1.f) * (N - 1);
                const float cb = std::clamp((b0 - lut.domMin[2]) * invSpan[2], 0.f, 1.f) * (N - 1);
                const int ir = std::min(N - 2, int(cr)), ig = std::min(N - 2, int(cg)), ib = std::min(N - 2, int(cb));
                const float fr = cr - ir, fg = cg - ig, fb = cb - ib;
                const float *c000 = at(ir, ig, ib), *c111 = at(ir + 1, ig + 1, ib + 1);
                const float *ca, *cb2;
                float w0, wa, wb, w1;
                if (fr >= fg) {
                    if (fg >= fb) { ca = at(ir + 1, ig, ib); cb2 = at(ir + 1, ig + 1, ib); w0 = 1 - fr; wa = fr - fg; wb = fg - fb; w1 = fb; }
                    else if (fr >= fb) { ca = at(ir + 1, ig, ib); cb2 = at(ir + 1, ig, ib + 1); w0 = 1 - fr; wa = fr - fb; wb = fb - fg; w1 = fg; }
                    else { ca = at(ir, ig, ib + 1); cb2 = at(ir + 1, ig, ib + 1); w0 = 1 - fb; wa = fb - fr; wb = fr - fg; w1 = fg; }
                } else {
                    if (fb >= fg) { ca = at(ir, ig, ib + 1); cb2 = at(ir, ig + 1, ib + 1); w0 = 1 - fb; wa = fb - fg; wb = fg - fr; w1 = fr; }
                    else if (fb >= fr) { ca = at(ir, ig + 1, ib); cb2 = at(ir, ig + 1, ib + 1); w0 = 1 - fg; wa = fg - fb; wb = fb - fr; w1 = fr; }
                    else { ca = at(ir, ig + 1, ib); cb2 = at(ir + 1, ig + 1, ib); w0 = 1 - fg; wa = fg - fr; wb = fr - fb; w1 = fb; }
                }
                const float lr = w0 * c000[0] + wa * ca[0] + wb * cb2[0] + w1 * c111[0];
                const float lg = w0 * c000[1] + wa * ca[1] + wb * cb2[1] + w1 * c111[1];
                const float lb = w0 * c000[2] + wa * ca[2] + wb * cb2[2] + w1 * c111[2];
                const double or_ = (r0 + (lr - r0) * amt) * 65535.0;
                const double og_ = (g0 + (lg - g0) * amt) * 65535.0;
                const double ob_ = (b0 + (lb - b0) * amt) * 65535.0;
                row[x] = QRgba64::fromRgba64(to16(or_), to16(og_), to16(ob_), 65535);
            }
        }
    } else {
        const int N = lut.size1d;
#pragma omp parallel for schedule(static)
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(base + y * stride);
            for (int x = 0; x < w; ++x) {
                const float in[3] = {row[x].red() / 65535.f, row[x].green() / 65535.f, row[x].blue() / 65535.f};
                double out[3];
                for (int c = 0; c < 3; ++c) {
                    const float p = std::clamp((in[c] - lut.domMin[c]) * invSpan[c], 0.f, 1.f) * (N - 1);
                    const int i = std::min(N - 2, int(p));
                    const float f = p - i;
                    const float lv = d[size_t(i) * 3 + c] * (1.f - f) + d[size_t(i + 1) * 3 + c] * f;
                    out[c] = (in[c] + (lv - in[c]) * amt) * 65535.0;
                }
                row[x] = QRgba64::fromRgba64(to16(out[0]), to16(out[1]), to16(out[2]), 65535);
            }
        }
    }
    if (!deep) img = img.convertToFormat(QImage::Format_RGB32);
}

static double rgbHueDeg(double r, double g, double b) {
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    if (d < 1e-6) return 0.0;
    double h = 0.0;
    if (mx == r) h = 60.0 * std::fmod((g - b) / d, 6.0);
    else if (mx == g) h = 60.0 * ((b - r) / d + 2.0);
    else h = 60.0 * ((r - g) / d + 4.0);
    if (h < 0) h += 360.0;
    return h;
}

double skinHueShiftDeg(const QImage &before, const QImage &after, int *skinPixelsOut) {
    if (before.isNull() || after.isNull()) { if (skinPixelsOut) *skinPixelsOut = 0; return 0.0; }
    const QImage a = before.convertToFormat(QImage::Format_RGB32);
    const QImage b = after.size() == a.size()
        ? after.convertToFormat(QImage::Format_RGB32)
        : after.scaled(a.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const int w = a.width(), h = a.height();
    const int step = std::max(1, int(std::sqrt(double(w) * h / 40000.0)));
    double s0 = 0, c0 = 0, s1 = 0, c1 = 0;
    int count = 0;
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    for (int y = 0; y < h; y += step) {
        const QRgb *ra = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const QRgb *rb = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x = 0; x < w; x += step) {
            const double r0 = qRed(ra[x]) * 257.0, g0 = qGreen(ra[x]) * 257.0, b0 = qBlue(ra[x]) * 257.0;
            const double sw = skinWeight16(r0, g0, b0);
            if (sw < 0.25) continue;
            const double h0 = rgbHueDeg(r0, g0, b0) * kRad;
            const double h1 = rgbHueDeg(qRed(rb[x]) * 257.0, qGreen(rb[x]) * 257.0, qBlue(rb[x]) * 257.0) * kRad;
            s0 += sw * std::sin(h0); c0 += sw * std::cos(h0);
            s1 += sw * std::sin(h1); c1 += sw * std::cos(h1);
            ++count;
        }
    }
    if (skinPixelsOut) *skinPixelsOut = count;
    if (count < 50) return 0.0;
    double diff = (std::atan2(s1, c1) - std::atan2(s0, c0)) / kRad;
    while (diff > 180.0) diff -= 360.0;
    while (diff < -180.0) diff += 360.0;
    return diff;
}
