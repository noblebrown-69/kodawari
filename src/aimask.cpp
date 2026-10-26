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
// Click to select: MobileSAM image encoder (Apache-2.0) + the SAM ViT-H prompt decoder it was distilled for, quantised (Apache-2.0).
const Model kSamEnc{"mobile_sam.encoder.onnx", "https://github.com/danielgatis/rembg/releases/download/v0.0.0/mobile_sam.encoder.onnx",
                    "413d0cde1c77c02405cd82a8e12c15f22fbf8e844c0fb3ef927cf04df9f586e5"};
const Model kSamDec{"sam_vit_h_4b8939.decoder.quant.onnx", "https://github.com/danielgatis/rembg/releases/download/v0.0.0/sam_vit_h_4b8939.decoder.quant.onnx",
                    "c4781fd309ec4a9ca8613aa632e8886e3c6a80a9d1d1f2d9cccd85402423c6b9"};
const Model &modelFor(int kind) { return kind == 5 ? kSamEnc : kind == 2 || kind == 3 ? kPerson : kSubject; }
bool present(const Model &m) { return QFileInfo::exists(modelDir() + '/' + QString::fromLatin1(m.file)); }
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

Ort::Session *sessionFor(const Model &m) {
    const QString path = modelDir() + '/' + QString::fromLatin1(m.file);
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_sessions.find(path);
    if (it == g_sessions.end()) {
        Ort::SessionOptions opt;
        opt.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount() / 2));
        opt.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        try {
            it = g_sessions.emplace(path, std::make_unique<Ort::Session>(env(), path.toLocal8Bit().constData(), opt)).first;
        } catch (const Ort::Exception &) { return nullptr; }
    }
    return it->second.get();
}

std::vector<float> run(const Model &m, const QImage &ref) {
    Ort::Session *session = sessionFor(m);
    if (!session) return {};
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

// MobileSAM: the image embedding (1x256x64x64) is computed once per image (~0.2 s) and cached;
// each click then only runs the small prompt decoder (~15 ms).
std::map<QByteArray, std::shared_ptr<std::vector<float>>> g_emb;
std::vector<QByteArray> g_embOrder;

std::shared_ptr<std::vector<float>> embedding(const QImage &ref, const QByteArray &key) {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (auto it = g_emb.find(key); it != g_emb.end()) return it->second;
    }
    Ort::Session *enc = sessionFor(kSamEnc);
    if (!enc) return {};
    const QImage s = ref.scaled(1024, 1024, Qt::KeepAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    std::vector<float> input(size_t(s.width()) * size_t(s.height()) * 3);
    for (int y = 0; y < s.height(); ++y) {
        const uchar *l = s.constScanLine(y);
        for (int i = 0; i < s.width() * 3; ++i) input[size_t(y) * size_t(s.width()) * 3 + size_t(i)] = float(l[i]);   // HWC 0..255
    }
    try {
        Ort::AllocatorWithDefaultOptions alloc;
        const Ort::AllocatedStringPtr in = enc->GetInputNameAllocated(0, alloc), out = enc->GetOutputNameAllocated(0, alloc);
        const std::array<int64_t, 3> shape{s.height(), s.width(), 3};
        const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value tensor = Ort::Value::CreateTensor<float>(mem, input.data(), input.size(), shape.data(), shape.size());
        const char *inNames[] = {in.get()}, *outNames[] = {out.get()};
        std::vector<Ort::Value> res = enc->Run(Ort::RunOptions{nullptr}, inNames, &tensor, 1, outNames, 1);
        const float *p = res[0].GetTensorData<float>();
        auto e = std::make_shared<std::vector<float>>(p, p + size_t(256) * 64 * 64);
        std::lock_guard<std::mutex> lk(g_mu);
        g_emb[key] = e;
        g_embOrder.push_back(key);
        if (g_embOrder.size() > 6) { g_emb.erase(g_embOrder.front()); g_embOrder.erase(g_embOrder.begin()); }
        return e;
    } catch (const Ort::Exception &) { return {}; }
}

std::vector<float> clickSelect(const QImage &ref, int w, int h, double px, double py) {
    const auto emb = embedding(ref, imageKey(ref));
    Ort::Session *dec = emb ? sessionFor(kSamDec) : nullptr;
    if (!dec) return {};
    const float k = 1024.f / float(std::max(w, h));   // the decoder takes points in the 1024-long-side frame
    std::vector<float> coords{float(px * w) * k, float(py * h) * k, 0.f, 0.f}, labels{1.f, -1.f};
    std::vector<float> maskIn(size_t(256) * 256, 0.f), hasMask{0.f}, size{float(h), float(w)};
    try {
        const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<int64_t, 4> sEmb{1, 256, 64, 64}, sMask{1, 1, 256, 256};
        const std::array<int64_t, 3> sPts{1, 2, 2};
        const std::array<int64_t, 2> sLab{1, 2};
        const std::array<int64_t, 1> sOne{1}, sTwo{2};
        std::vector<Ort::Value> in;
        in.push_back(Ort::Value::CreateTensor<float>(mem, emb->data(), emb->size(), sEmb.data(), 4));
        in.push_back(Ort::Value::CreateTensor<float>(mem, coords.data(), coords.size(), sPts.data(), 3));
        in.push_back(Ort::Value::CreateTensor<float>(mem, labels.data(), labels.size(), sLab.data(), 2));
        in.push_back(Ort::Value::CreateTensor<float>(mem, maskIn.data(), maskIn.size(), sMask.data(), 4));
        in.push_back(Ort::Value::CreateTensor<float>(mem, hasMask.data(), 1, sOne.data(), 1));
        in.push_back(Ort::Value::CreateTensor<float>(mem, size.data(), 2, sTwo.data(), 1));
        const char *inNames[] = {"image_embeddings", "point_coords", "point_labels", "mask_input", "has_mask_input", "orig_im_size"};
        const char *outNames[] = {"masks"};
        std::vector<Ort::Value> res = dec->Run(Ort::RunOptions{nullptr}, inNames, in.data(), in.size(), outNames, 1);
        const float *p = res[0].GetTensorData<float>();
        std::vector<float> o(size_t(w) * size_t(h));
        for (size_t i = 0; i < o.size(); ++i) o[i] = 1.f / (1.f + std::exp(-p[i]));   // logits -> soft edge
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

std::vector<float> provider(int kind, const QImage &ref, int w, int h, double px, double py) { return segment(kind, ref, w, h, px, py); }
}   // namespace

bool available() {
#ifdef KODAWARI_HAVE_ORT
    return true;
#else
    return false;
#endif
}

QString modelDir() { return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/kodawari/models"); }
bool modelPresent(int kind) { return present(modelFor(kind)) && (kind != 5 || present(kSamDec)); }
void install() { setAiMaskProvider(&provider); }
void setModelReadyCallback(std::function<void(bool, const QString &)> fn) { std::lock_guard<std::mutex> lk(g_mu); g_ready = std::move(fn); }

std::vector<float> segment(int kind, const QImage &ref, int w, int h, double px, double py) {
    if (!available() || ref.isNull() || w <= 0 || h <= 0 || kind < 1 || kind > 5) return {};
    if (kind == 5) {
        if (!present(kSamEnc)) startDownload(kSamEnc);
        if (!present(kSamDec)) startDownload(kSamDec);
        if (!modelPresent(5)) return {};
#ifdef KODAWARI_HAVE_ORT
        return clickSelect(ref, w, h, std::clamp(px, 0.0, 1.0), std::clamp(py, 0.0, 1.0));
#else
        return {};
#endif
    }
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
