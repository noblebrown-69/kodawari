#include "aimask.h"
#include "develop.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#ifdef KODAWARI_HAVE_ORT
#include <onnxruntime_cxx_api.h>
#endif

namespace aimask {
namespace {
struct Model { const char *file, *url, *sha256; };
// Subject (and background) use the 4.6 MB saliency model; person (and skin) the 176 MB human model.
const Model kSubject{"u2netp.onnx", "https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2netp.onnx",
                     "309c8469258dda742793dce0ebea8e6dd393174f89934733ecc8b14c76f4ddd8"};
const Model kPerson{"u2net_human_seg.onnx", "https://github.com/danielgatis/rembg/releases/download/v0.0.0/u2net_human_seg.onnx",
                    "01eb6a29a5c4d8edb30b56adad9bb3a2a0535338e480724a213e0acfd2d1c73c"};
const Model &modelFor(int kind) { return kind == 2 || kind == 3 ? kPerson : kSubject; }
constexpr int kSide = 320;

std::mutex g_mu;
std::function<void(bool, const QString &)> g_ready;
std::set<QString> g_downloading;
std::map<std::pair<QString, QByteArray>, std::vector<float>> g_cache;   // (model, image hash) -> 320x320
std::vector<std::pair<QString, QByteArray>> g_order;

QByteArray imageKey(const QImage &ref) {
    const QImage t = ref.scaled(24, 24, Qt::IgnoreAspectRatio, Qt::FastTransformation).convertToFormat(QImage::Format_RGB888);
    QCryptographicHash h(QCryptographicHash::Sha1);
    for (int y = 0; y < t.height(); ++y) h.addData(QByteArrayView(reinterpret_cast<const char *>(t.constScanLine(y)), t.width() * 3));
    h.addData(QByteArray::number(ref.width()) + 'x' + QByteArray::number(ref.height()));
    return h.result();
}

void startDownload(const Model &m) {
    const QString name = QString::fromLatin1(m.file);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_downloading.count(name)) return;
        g_downloading.insert(name);
    }
    QMetaObject::invokeMethod(qApp, [m, name] {
        static QNetworkAccessManager *nam = new QNetworkAccessManager(qApp);
        QDir().mkpath(modelDir());
        auto *file = new QFile(modelDir() + '/' + name + QStringLiteral(".part"));
        if (!file->open(QIODevice::WriteOnly)) { delete file; return; }
        QNetworkRequest req{QUrl(QString::fromLatin1(m.url))};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        QNetworkReply *reply = nam->get(req);
        auto *hash = new QCryptographicHash(QCryptographicHash::Sha256);
        QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, file, hash] {
            const QByteArray chunk = reply->readAll();
            hash->addData(chunk);
            file->write(chunk);
        });
        QObject::connect(reply, &QNetworkReply::finished, reply, [reply, file, hash, m, name] {
            const QByteArray rest = reply->readAll();
            hash->addData(rest); file->write(rest); file->close();
            const bool ok = reply->error() == QNetworkReply::NoError && hash->result().toHex() == QByteArray(m.sha256);
            const QString final = modelDir() + '/' + name;
            if (ok) { QFile::remove(final); file->rename(final); } else file->remove();
            delete file; delete hash;
            reply->deleteLater();
            std::function<void(bool, const QString &)> cb;
            { std::lock_guard<std::mutex> lk(g_mu); g_downloading.erase(name); cb = g_ready; }
            if (cb) cb(ok, ok ? QStringLiteral("AI model ready (%1)").arg(name)
                              : QStringLiteral("AI model download failed (%1): %2").arg(name, reply->errorString()));
        });
    });
}

#ifdef KODAWARI_HAVE_ORT
Ort::Env &env() { static Ort::Env e(ORT_LOGGING_LEVEL_WARNING, "kodawari"); return e; }
std::map<QString, std::unique_ptr<Ort::Session>> g_sessions;

std::vector<float> run(const Model &m, const QImage &ref) {
    const QString path = modelDir() + '/' + QString::fromLatin1(m.file);
    Ort::Session *session = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_sessions.find(path);
        if (it == g_sessions.end()) {
            Ort::SessionOptions opt;
            opt.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
            opt.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            try {
                it = g_sessions.emplace(path, std::make_unique<Ort::Session>(env(), path.toLocal8Bit().constData(), opt)).first;
            } catch (const Ort::Exception &) { return {}; }
        }
        session = it->second.get();
    }
    // rembg-style input: RGB scaled to 320x320, divided by its max, ImageNet mean/std, NCHW.
    const QImage s = ref.scaled(kSide, kSide, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    int mx = 1;
    for (int y = 0; y < kSide; ++y) { const uchar *l = s.constScanLine(y); for (int i = 0; i < kSide * 3; ++i) mx = std::max(mx, int(l[i])); }
    static const float kMean[3] = {.485f, .456f, .406f}, kStd[3] = {.229f, .224f, .225f};
    std::vector<float> input(size_t(3) * kSide * kSide);
    for (int y = 0; y < kSide; ++y) {
        const uchar *l = s.constScanLine(y);
        for (int x = 0; x < kSide; ++x)
            for (int c = 0; c < 3; ++c)
                input[size_t(c) * kSide * kSide + size_t(y) * kSide + size_t(x)] = (float(l[x * 3 + c]) / float(mx) - kMean[c]) / kStd[c];
    }
    try {
        Ort::AllocatorWithDefaultOptions alloc;
        const Ort::AllocatedStringPtr in = session->GetInputNameAllocated(0, alloc), out = session->GetOutputNameAllocated(0, alloc);
        const std::array<int64_t, 4> shape{1, 3, kSide, kSide};
        const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value tensor = Ort::Value::CreateTensor<float>(mem, input.data(), input.size(), shape.data(), shape.size());
        const char *inNames[] = {in.get()}, *outNames[] = {out.get()};
        std::vector<Ort::Value> res = session->Run(Ort::RunOptions{nullptr}, inNames, &tensor, 1, outNames, 1);
        const float *p = res[0].GetTensorData<float>();
        std::vector<float> o(p, p + size_t(kSide) * kSide);
        const auto [lo, hi] = std::minmax_element(o.begin(), o.end());
        const float a = *lo, span = std::max(1e-6f, *hi - *lo);
        for (float &v : o) v = (v - a) / span;
        return o;
    } catch (const Ort::Exception &) { return {}; }
}
#endif

std::vector<float> resample(const std::vector<float> &src, int w, int h) {
    std::vector<float> out(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const double fy = std::clamp((y + .5) * kSide / h - .5, 0.0, double(kSide - 1));
        const int y0 = int(fy), y1 = std::min(kSide - 1, y0 + 1);
        const double ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const double fx = std::clamp((x + .5) * kSide / w - .5, 0.0, double(kSide - 1));
            const int x0 = int(fx), x1 = std::min(kSide - 1, x0 + 1);
            const double tx = fx - x0;
            auto at = [&](int xx, int yy) { return double(src[size_t(yy) * kSide + size_t(xx)]); };
            out[size_t(y) * size_t(w) + size_t(x)] = float((at(x0, y0) * (1 - tx) + at(x1, y0) * tx) * (1 - ty) + (at(x0, y1) * (1 - tx) + at(x1, y1) * tx) * ty);
        }
    }
    return out;
}

std::vector<float> provider(int kind, const QImage &ref, int w, int h) { return segment(kind, ref, w, h); }
}   // namespace

bool available() {
#ifdef KODAWARI_HAVE_ORT
    return true;
#else
    return false;
#endif
}

QString modelDir() { return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/kodawari/models"); }
bool modelPresent(int kind) { return QFileInfo::exists(modelDir() + '/' + QString::fromLatin1(modelFor(kind).file)); }
void install() { setAiMaskProvider(&provider); }
void setModelReadyCallback(std::function<void(bool, const QString &)> fn) { std::lock_guard<std::mutex> lk(g_mu); g_ready = std::move(fn); }

std::vector<float> segment(int kind, const QImage &ref, int w, int h) {
    if (!available() || ref.isNull() || w <= 0 || h <= 0 || kind < 1 || kind > 4) return {};
    const Model &m = modelFor(kind);
    if (!modelPresent(kind)) { startDownload(m); return {}; }
    const auto key = std::make_pair(QString::fromLatin1(m.file), imageKey(ref));
    std::vector<float> base;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (auto it = g_cache.find(key); it != g_cache.end()) base = it->second;
    }
#ifdef KODAWARI_HAVE_ORT
    if (base.empty()) {
        base = run(m, ref);
        if (base.empty()) return {};
        std::lock_guard<std::mutex> lk(g_mu);
        g_cache[key] = base;
        g_order.push_back(key);
        if (g_order.size() > 12) { g_cache.erase(g_order.front()); g_order.erase(g_order.begin()); }
    }
#endif
    if (base.empty()) return {};
    std::vector<float> out = resample(base, w, h);
    if (kind == 4) for (float &v : out) v = 1 - v;
    if (kind == 3) {
        const QImage rr = ref.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBX64);
        for (int y = 0; y < h; ++y) {
            const QRgba64 *l = reinterpret_cast<const QRgba64 *>(rr.constScanLine(y));
            for (int x = 0; x < w; ++x) {
                const double sk = std::min(1.0, skinWeight16(l[x].red(), l[x].green(), l[x].blue()) * 1.6);
                out[size_t(y) * size_t(w) + size_t(x)] *= float(sk);
            }
        }
    }
    return out;
}
}   // namespace aimask
