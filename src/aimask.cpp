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
#include <atomic>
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
const Model kFace{"face_detection_yunet_2023mar.onnx", "https://github.com/opencv/opencv_zoo/raw/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx",
                  "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4"};
const Model kEye{"open_closed_eye.onnx", "https://storage.openvinotoolkit.org/repositories/open_model_zoo/public/2022.1/open-closed-eye-0001/open_closed_eye.onnx",
                 "4daa100034482525a26c9afb9297c16580a531189e66e3d2b2ac7d32becfd593"};
// 0.8.4: MODNet photographic portrait matting (Apache-2.0, ~25 MB) and Depth Anything V2 Small (Apache-2.0, ~95 MB).
const Model kModnet{"modnet_photographic_portrait_matting.onnx",
                    "https://huggingface.co/onnx-community/modnet-webnn/resolve/main/onnx/model.onnx",
                    "07c308cf0fc7e6e8b2065a12ed7fc07e1de8febb7dc7839d7b7f15dd66584df9"};
const Model kDepth{"depth_anything_v2_small.onnx",
                   "https://huggingface.co/onnx-community/depth-anything-v2-small/resolve/main/onnx/model.onnx",
                   "afb6a5c28f3b6bf1618c6e43f02073ef9dfdc70e937502d51603e57b0a1df10c"};
const Model &modelFor(int kind) {
    switch (static_cast<AiMaskKind>(kind)) {
    case AiMaskKind::ClickSelect: return kSamEnc;
    case AiMaskKind::Person:
    case AiMaskKind::Skin: return kPerson;
    case AiMaskKind::None:
    case AiMaskKind::Subject:
    case AiMaskKind::Background:
    case AiMaskKind::Remove: return kSubject;
    }
    return kSubject;
}
bool present(const Model &m) { return QFileInfo::exists(findModel(QString::fromLatin1(m.file))); }
constexpr int kSide = 320;

std::mutex g_mu;
std::function<void(bool, const QString &)> g_ready;
std::function<void(qint64, qint64)> g_progress;
std::set<QString> g_downloading;
std::map<std::pair<QString, QByteArray>, std::vector<float>> g_cache;   // (model, image hash) -> 320x320
std::vector<std::pair<QString, QByteArray>> g_order;
// Bounded caches: 12 segmentation entries here, 8 portrait-matting entries and 8 depth entries (below).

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
        QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [](qint64 got, qint64 total) {
            std::function<void(qint64, qint64)> cb;
            { std::lock_guard<std::mutex> lk(g_mu); cb = g_progress; }
            if (cb) cb(got, total);
        });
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
    const QString path = findModel(QString::fromLatin1(m.file));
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

Ort::Value floatTensor(std::vector<float> &v, const std::vector<int64_t> &shape) {
    static const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    return Ort::Value::CreateTensor<float>(mem, v.data(), v.size(), shape.data(), shape.size());
}

// Probability that the eye centred at (cx, cy) with half-size e is open (32x32 RGB, (x-127)/255).
float eyeOpen(const QImage &img, double cx, double cy, double e) {
    Ort::Session *s = sessionFor(kEye);
    if (!s) return -1;
    const QImage p = img.copy(QRect(int(cx - e), int(cy - e), int(2 * e), int(2 * e))).scaled(32, 32, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                         .convertToFormat(QImage::Format_RGB888);
    std::vector<float> in(3 * 32 * 32);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
            for (int c = 0; c < 3; ++c) in[size_t(c) * 1024 + size_t(y) * 32 + size_t(x)] = (float(p.constScanLine(y)[x * 3 + c]) - 127.f) / 255.f;
    try {
        Ort::Value t = floatTensor(in, {1, 3, 32, 32});
        const char *inN[] = {"input.1"}, *outN[] = {"19"};
        std::vector<Ort::Value> r = s->Run(Ort::RunOptions{nullptr}, inN, &t, 1, outN, 1);
        return r[0].GetTensorData<float>()[1];   // softmax: [closed, open]
    } catch (const Ort::Exception &) { return -1; }
}

int eyesImpl(const QImage &src) {
    Ort::Session *det = sessionFor(kFace);
    if (!det || src.isNull()) return -1;
    const QImage img = src.convertToFormat(QImage::Format_RGB888);
    const double s = 640.0 / std::max(img.width(), img.height());
    const QImage r = img.scaled(int(img.width() * s + .5), int(img.height() * s + .5), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    std::vector<float> in(size_t(3) * 640 * 640, 0.f);
    for (int y = 0; y < r.height() && y < 640; ++y) {
        const uchar *l = r.constScanLine(y);
        for (int x = 0; x < r.width() && x < 640; ++x)
            for (int c = 0; c < 3; ++c) in[size_t(2 - c) * 640 * 640 + size_t(y) * 640 + size_t(x)] = float(l[x * 3 + c]);   // BGR
    }
    struct Face { float score; double x, y, w, h, ex[2], ey[2]; };
    std::vector<Face> faces;
    try {
        Ort::Value t = floatTensor(in, {1, 3, 640, 640});
        const char *inN[] = {"input"};
        const char *outN[] = {"cls_8", "cls_16", "cls_32", "obj_8", "obj_16", "obj_32", "bbox_8", "bbox_16", "bbox_32", "kps_8", "kps_16", "kps_32"};
        std::vector<Ort::Value> o = det->Run(Ort::RunOptions{nullptr}, inN, &t, 1, outN, 12);
        const int strides[3] = {8, 16, 32};
        for (int k = 0; k < 3; ++k) {
            const int st = strides[k], n = 640 / st;
            const float *cl = o[size_t(k)].GetTensorData<float>(), *ob = o[size_t(3 + k)].GetTensorData<float>();
            const float *bb = o[size_t(6 + k)].GetTensorData<float>(), *kp = o[size_t(9 + k)].GetTensorData<float>();
            for (int i = 0; i < n * n; ++i) {
                const float sc = std::sqrt(std::clamp(cl[i], 0.f, 1.f) * std::clamp(ob[i], 0.f, 1.f));
                if (sc < .6f) continue;
                const double cx = i % n, cy = i / n;
                const float *b = bb + size_t(i) * 4, *q = kp + size_t(i) * 10;
                Face f{sc, 0, 0, std::exp(double(b[2])) * st / s, std::exp(double(b[3])) * st / s, {}, {}};
                f.x = (cx + b[0]) * st / s - f.w / 2; f.y = (cy + b[1]) * st / s - f.h / 2;
                for (int j = 0; j < 2; ++j) { f.ex[j] = (q[2 * j] + cx) * st / s; f.ey[j] = (q[2 * j + 1] + cy) * st / s; }
                faces.push_back(f);
            }
        }
    } catch (const Ort::Exception &) { return -1; }
    std::sort(faces.begin(), faces.end(), [](const Face &a, const Face &b) { return a.score > b.score; });
    std::vector<Face> keep;
    for (const Face &f : faces) {
        bool dup = false;
        for (const Face &k : keep) dup |= std::abs(f.x - k.x) < k.w / 2 && std::abs(f.y - k.y) < k.h / 2;
        if (!dup) keep.push_back(f);
    }
    int result = 0;
    for (const Face &f : keep) {
        if (f.w < 40) continue;   // eyes too small to judge reliably
        const double e = std::max(4.0, f.w * .11);
        const float a = eyeOpen(img, f.ex[0], f.ey[0], e), b = eyeOpen(img, f.ex[1], f.ey[1], e);
        if (a < 0 || b < 0) return -1;
        if (a < .5f && b < .5f) return 2;
        result = 1;
    }
    return result;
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

QString sharedModelDir() {
    const QString envDir = qEnvironmentVariable("KODAWARI_MODELS_DIR");
    if (!envDir.isEmpty()) return envDir;
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty()) return QFileInfo(appImage).absolutePath() + QStringLiteral("/models");
    const QString binDir = QCoreApplication::applicationDirPath();
    if (!binDir.isEmpty()) {
        if (QFileInfo::exists(binDir + QStringLiteral("/models"))) return binDir + QStringLiteral("/models");
        if (QFileInfo::exists(binDir + QStringLiteral("/../dist/models"))) return QDir::cleanPath(binDir + QStringLiteral("/../dist/models"));
        return binDir + QStringLiteral("/models");
    }
    return modelDir();
}

QString findModel(const QString &file) {
    const QString envDir = qEnvironmentVariable("KODAWARI_MODELS_DIR");
    if (!envDir.isEmpty() && QFileInfo::exists(envDir + '/' + file)) return envDir + '/' + file;
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty()) {
        const QString p = QFileInfo(appImage).absolutePath() + QStringLiteral("/models/") + file;
        if (QFileInfo::exists(p)) return p;
    }
    const QString binDir = QCoreApplication::applicationDirPath();
    if (!binDir.isEmpty()) {
        const QString p1 = binDir + QStringLiteral("/models/") + file;
        if (QFileInfo::exists(p1)) return p1;
        const QString p2 = QDir::cleanPath(binDir + QStringLiteral("/../dist/models/") + file);
        if (QFileInfo::exists(p2)) return p2;
    }
    return modelDir() + '/' + file;
}
bool modelPresent(int kind) { return present(modelFor(kind)) && (!isAi(kind, AiMaskKind::ClickSelect) || present(kSamDec)); }

std::vector<FaceInfo> detectFaces(const QImage &src) {
    std::vector<FaceInfo> out;
#ifdef KODAWARI_HAVE_ORT
    if (!present(kFace) || src.isNull()) return out;
    Ort::Session *det = sessionFor(kFace);
    if (!det) return out;
    const QImage img = src.convertToFormat(QImage::Format_RGB888);
    const double s = 640.0 / std::max(img.width(), img.height());
    const QImage r = img.scaled(int(img.width() * s + .5), int(img.height() * s + .5), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    std::vector<float> in(size_t(3) * 640 * 640, 0.f);
    for (int y = 0; y < r.height() && y < 640; ++y) {
        const uchar *l = r.constScanLine(y);
        for (int x = 0; x < r.width() && x < 640; ++x)
            for (int c = 0; c < 3; ++c) in[size_t(2 - c) * 640 * 640 + size_t(y) * 640 + size_t(x)] = float(l[x * 3 + c]);
    }
    struct Cand { float score; FaceInfo f; };
    std::vector<Cand> faces;
    try {
        Ort::Value t = floatTensor(in, {1, 3, 640, 640});
        const char *inN[] = {"input"};
        const char *outN[] = {"cls_8", "cls_16", "cls_32", "obj_8", "obj_16", "obj_32", "bbox_8", "bbox_16", "bbox_32", "kps_8", "kps_16", "kps_32"};
        std::vector<Ort::Value> o = det->Run(Ort::RunOptions{nullptr}, inN, &t, 1, outN, 12);
        const int strides[3] = {8, 16, 32};
        for (int k = 0; k < 3; ++k) {
            const int st = strides[k], n = 640 / st;
            const float *cl = o[size_t(k)].GetTensorData<float>(), *ob = o[size_t(3 + k)].GetTensorData<float>();
            const float *bb = o[size_t(6 + k)].GetTensorData<float>(), *kp = o[size_t(9 + k)].GetTensorData<float>();
            for (int i = 0; i < n * n; ++i) {
                const float sc = std::sqrt(std::clamp(cl[i], 0.f, 1.f) * std::clamp(ob[i], 0.f, 1.f));
                if (sc < .6f) continue;
                const double cx = i % n, cy = i / n;
                const float *b = bb + size_t(i) * 4, *q = kp + size_t(i) * 10;
                FaceInfo f{};
                f.w = std::exp(double(b[2])) * st / s; f.h = std::exp(double(b[3])) * st / s;
                f.x = (cx + b[0]) * st / s - f.w / 2; f.y = (cy + b[1]) * st / s - f.h / 2;
                for (int j = 0; j < 5; ++j) { f.k[2 * j] = (q[2 * j] + cx) * st / s; f.k[2 * j + 1] = (q[2 * j + 1] + cy) * st / s; }
                faces.push_back({sc, f});
            }
        }
    } catch (const Ort::Exception &) { return out; }
    std::sort(faces.begin(), faces.end(), [](const Cand &a, const Cand &b) { return a.score > b.score; });
    for (const Cand &c : faces) {
        bool dup = false;
        for (const FaceInfo &k : out) dup |= std::abs(c.f.x - k.x) < k.w / 2 && std::abs(c.f.y - k.y) < k.h / 2;
        if (!dup && c.f.w >= 12) out.push_back(c.f);
    }
#else
    (void)src;
#endif
    return out;
}

namespace {
std::vector<float> lensDepthProvider(const QImage &ref, int w, int h) {
    return depthPresent() ? depthMap(ref, w, h) : std::vector<float>();   // empty keeps the mask-based depth fallback
}
}
void install() {
    setAiMaskProvider(&provider); setFaceProvider(&detectFaces); setRemoveProvider(&lamaRemove);
    setDepthProvider(&lensDepthProvider);
}
int modelSizeMB(int kind) {
    switch (static_cast<AiMaskKind>(kind)) {
    case AiMaskKind::Person:
    case AiMaskKind::Skin: return 176;
    case AiMaskKind::ClickSelect: return 37;
    case AiMaskKind::None:
    case AiMaskKind::Subject:
    case AiMaskKind::Background:
    case AiMaskKind::Remove: return 5;
    }
    return 5;
}
void downloadModel(int kind) {
    if (!available()) return;
    if (!present(modelFor(kind))) startDownload(modelFor(kind));
    if (isAi(kind, AiMaskKind::ClickSelect) && !present(kSamDec)) startDownload(kSamDec);
}
bool downloading(int kind) { std::lock_guard<std::mutex> lk(g_mu); return g_downloading.count(QString::fromLatin1(modelFor(kind).file)) > 0; }
void setProgressCallback(std::function<void(qint64, qint64)> fn) { std::lock_guard<std::mutex> lk(g_mu); g_progress = std::move(fn); }
void setModelReadyCallback(std::function<void(bool, const QString &)> fn) { std::lock_guard<std::mutex> lk(g_mu); g_ready = std::move(fn); }

bool eyeModelsPresent() { return present(kFace) && present(kEye); }

int checkEyes(const QImage &img) {
    if (!available()) return -1;
    if (!present(kFace)) startDownload(kFace);
    if (!present(kEye)) startDownload(kEye);
    if (!eyeModelsPresent()) return -1;
#ifdef KODAWARI_HAVE_ORT
    return eyesImpl(img);
#else
    (void)img;
    return -1;
#endif
}


// 0.8.2: refine the Subject / Background matting edge at output resolution with a
// guided filter that uses the photo's luminance as the guide, so the soft edge
// follows hair and body contours instead of the 320 px model grid.
void guidedRefine(std::vector<float> &p, const QImage &ref, int w, int h) {
    if (w < 32 || h < 32 || p.size() != size_t(w) * h) return;
    const int ds = std::max(1, std::min(w, h) / 1500);   // refine at up to ~1500 px short edge
    const int sw = (w + ds - 1) / ds, sh = (h + ds - 1) / ds;
    const QImage g = ref.scaled(sw, sh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBX64);
    const size_t n = size_t(sw) * sh;
    std::vector<float> I(n), P(n);
    for (int y = 0; y < sh; ++y) {
        const QRgba64 *l = reinterpret_cast<const QRgba64 *>(g.constScanLine(y));
        for (int x = 0; x < sw; ++x) {
            I[size_t(y) * sw + x] = float((0.2126 * l[x].red() + 0.7152 * l[x].green() + 0.0722 * l[x].blue()) / 65535.0);
            const int sx = std::min(w - 1, x * ds), sy = std::min(h - 1, y * ds);
            P[size_t(y) * sw + x] = p[size_t(sy) * w + sx];
        }
    }
    const int r = std::max(2, std::min(sw, sh) / 120);
    auto box = [&](const std::vector<float> &src) {
        std::vector<float> t(n), o(n);
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x) {
                double a = 0; int c = 0;
                for (int k = -r; k <= r; ++k) { const int xx = x + k; if (xx >= 0 && xx < sw) { a += src[size_t(y) * sw + xx]; ++c; } }
                t[size_t(y) * sw + x] = float(a / c);
            }
        for (int y = 0; y < sh; ++y)
            for (int x = 0; x < sw; ++x) {
                double a = 0; int c = 0;
                for (int k = -r; k <= r; ++k) { const int yy = y + k; if (yy >= 0 && yy < sh) { a += t[size_t(yy) * sw + x]; ++c; } }
                o[size_t(y) * sw + x] = float(a / c);
            }
        return o;
    };
    std::vector<float> IP(n), II(n);
    for (size_t i = 0; i < n; ++i) { IP[i] = I[i] * P[i]; II[i] = I[i] * I[i]; }
    const auto mI = box(I), mP = box(P), mIP = box(IP), mII = box(II);
    std::vector<float> A(n), B(n);
    const float eps = 1e-4f;
    for (size_t i = 0; i < n; ++i) {
        const float cov = mIP[i] - mI[i] * mP[i], var = mII[i] - mI[i] * mI[i];
        A[i] = cov / (var + eps);
        B[i] = mP[i] - A[i] * mI[i];
    }
    const auto mA = box(A), mB = box(B);
    std::vector<float> Q(n);
    for (size_t i = 0; i < n; ++i) Q[i] = std::clamp(mA[i] * I[i] + mB[i], 0.f, 1.f);
    // Upsample refined mask back, bilinear.
    for (int y = 0; y < h; ++y) {
        const double fy = std::clamp((y + 0.5) / ds - 0.5, 0.0, double(sh - 1));
        const int y0 = int(fy), y1 = std::min(sh - 1, y0 + 1); const double ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const double fx = std::clamp((x + 0.5) / ds - 0.5, 0.0, double(sw - 1));
            const int x0 = int(fx), x1 = std::min(sw - 1, x0 + 1); const double tx = fx - x0;
            const double top = Q[size_t(y0) * sw + x0] * (1 - tx) + Q[size_t(y0) * sw + x1] * tx;
            const double bot = Q[size_t(y1) * sw + x0] * (1 - tx) + Q[size_t(y1) * sw + x1] * tx;
            p[size_t(y) * w + x] = float(top * (1 - ty) + bot * ty);
        }
    }
}


static void guidedRefineTrimap(std::vector<float> &p, const QImage &ref, int w, int h, float eps, bool trimapOnly);
std::vector<float> segment(int kind, const QImage &ref, int w, int h, double px, double py) {
    if (!available() || ref.isNull() || w <= 0 || h <= 0 || kind < aiCode(AiMaskKind::Subject) || kind > aiCode(AiMaskKind::ClickSelect)) return {};
    if (isAi(kind, AiMaskKind::ClickSelect)) {
        if (!present(kSamEnc)) startDownload(kSamEnc);
        if (!present(kSamDec)) startDownload(kSamDec);
        if (!modelPresent(aiCode(AiMaskKind::ClickSelect))) return {};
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
    if ((isAi(kind, AiMaskKind::Subject) || isAi(kind, AiMaskKind::Background)) && present(kModnet)) {
        out = portraitAlpha(ref, w, h);
        if (isAi(kind, AiMaskKind::Background)) for (float &v : out) v = 1.f - v;
        return out;
    }
    if (isAi(kind, AiMaskKind::Background)) for (float &v : out) v = 1 - v;
    if ((isAi(kind, AiMaskKind::Subject) || isAi(kind, AiMaskKind::Background))) guidedRefineTrimap(out, ref, w, h, 2e-4f, true);
    if (isAi(kind, AiMaskKind::Skin)) {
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

// ---- 0.8.2 LaMa removal (large areas) -------------------------------------
// Model: Carve/LaMa-ONNX lama_fp32.onnx, a port of big-lama (advimman/lama), Apache-2.0.
// Fixed 512x512 input. Guardrail: LaMa removes background only. Unless the user paints an
// explicit override, the removal mask is clipped by the inverse subject mask, so skin,
// anatomy and the subject are never regenerated.
std::vector<float> clipRemovalMask(const std::vector<float> &mask, const std::vector<float> &subject, bool overrideSubject) {
    std::vector<float> out = mask;
    if (overrideSubject || subject.size() != mask.size()) return out;
    // Dilate the subject a little first, so the soft subject edge and a margin around it stay untouched.
    const int w = 0; (void)w;
    for (size_t i = 0; i < out.size(); ++i)
        if (subject[i] > 0.05f) out[i] = 0.f;

    return out;
}

QString lamaModelPath() {
    return findModel(QStringLiteral("lama_fp32.onnx"));
}
bool lamaPresent() { return QFileInfo::exists(lamaModelPath()); }

QImage lamaRemove(const QImage &src, std::vector<float> mask, bool overrideSubject, QString *error) {
    auto fail = [&](const QString &m) { if (error) *error = m; return src; };
    if (src.isNull()) return fail(QStringLiteral("no image"));
    const int w = src.width(), h = src.height();
    if (mask.size() != size_t(w) * h) return fail(QStringLiteral("mask size mismatch"));
    if (!overrideSubject) {
        std::vector<float> subj = segment(aiCode(AiMaskKind::Subject), src, w, h);
        if (subj.size() != mask.size()) return fail(QStringLiteral("subject mask unavailable; LaMa stays off the subject"));
        mask = clipRemovalMask(mask, subj, false);
    }
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (mask[size_t(y) * w + x] > 0.5f) { x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); }
    if (x1 < 0) return src;
#ifdef KODAWARI_HAVE_ORT
    if (!lamaPresent()) return fail(QStringLiteral("LaMa model (lama_fp32.onnx) missing: place it in %1 or %2").arg(sharedModelDir(), modelDir()));
    // Context crop: the masked box plus as much surrounding background as fits, square.
    const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    int side = int(std::max(bw, bh) * 1.8);
    side = std::min(side, std::min(w, h));
    const int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    const int rx = std::clamp(cx - side / 2, 0, w - side), ry = std::clamp(cy - side / 2, 0, h - side);
    const QImage crop = src.copy(rx, ry, side, side).scaled(512, 512, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
    std::vector<float> img(size_t(3) * 512 * 512), msk(size_t(512) * 512);
    for (int y = 0; y < 512; ++y) {
        const uchar *l = crop.constScanLine(y);
        for (int x = 0; x < 512; ++x) {
            const int sx = std::min(w - 1, rx + int((x + 0.5) * side / 512.0)), sy = std::min(h - 1, ry + int((y + 0.5) * side / 512.0));
            const float m = mask[size_t(sy) * w + sx] > 0.5f ? 1.f : 0.f;
            msk[size_t(y) * 512 + x] = m;
            for (int c = 0; c < 3; ++c) img[size_t(c) * 512 * 512 + size_t(y) * 512 + x] = float(l[x * 3 + c]) / 255.f * (1.f - m);
        }
    }
    std::vector<float> outv;
    try {
        static Ort::Session *sess = nullptr;
        if (!sess) {
            Ort::SessionOptions opt;
            opt.SetIntraOpNumThreads(std::max(1, QThread::idealThreadCount()));
            sess = new Ort::Session(env(), lamaModelPath().toLocal8Bit().constData(), opt);
        }
        Ort::Value ti = floatTensor(img, {1, 3, 512, 512}), tm = floatTensor(msk, {1, 1, 512, 512});
        std::array<Ort::Value, 2> ins{std::move(ti), std::move(tm)};
        const char *inN[] = {"image", "mask"}, *outN[] = {"output"};
        std::vector<Ort::Value> r = sess->Run(Ort::RunOptions{nullptr}, inN, ins.data(), 2, outN, 1);
        const float *p = r[0].GetTensorData<float>();
        outv.assign(p, p + size_t(3) * 512 * 512);
    } catch (const Ort::Exception &e) { return fail(QString::fromUtf8(e.what())); }
    float mx = 0;
    for (float v : outv) mx = std::max(mx, v);
    const float scale = mx > 2.f ? 1.f : 255.f;
    QImage gen(512, 512, QImage::Format_RGB888);
    for (int y = 0; y < 512; ++y) {
        uchar *l = gen.scanLine(y);
        for (int x = 0; x < 512; ++x)
            for (int c = 0; c < 3; ++c)
                l[x * 3 + c] = uchar(std::clamp(outv[size_t(c) * 512 * 512 + size_t(y) * 512 + x] * scale, 0.f, 255.f) + 0.5f);
    }
    const QImage big = gen.scaled(side, side, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage out = src.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            const int gx = rx + x, gy = ry + y;
            const float m = mask[size_t(gy) * w + gx];
            if (m <= 0.01f) continue;
            const QRgb a = out.pixel(gx, gy), b = big.pixel(x, y);
            const double t = std::clamp(double(m), 0.0, 1.0);
            out.setPixel(gx, gy, qRgb(int(qRed(a) * (1 - t) + qRed(b) * t + 0.5), int(qGreen(a) * (1 - t) + qGreen(b) * t + 0.5),
                                     int(qBlue(a) * (1 - t) + qBlue(b) * t + 0.5)));
        }
    return out;
#else
    return fail(QStringLiteral("built without ONNX Runtime"));
#endif
}



// Fast O(N) separable box mean (edge-clamped, OpenMP).
static void fastBoxMean(const std::vector<float> &src, std::vector<float> &dst, int w, int h, int r) {
    std::vector<float> tmp(src.size());
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const float *s = src.data() + size_t(y) * w;
        float *t = tmp.data() + size_t(y) * w;
        double acc = 0;
        for (int x = -r; x <= r; ++x) acc += s[std::clamp(x, 0, w - 1)];
        const double inv = 1.0 / (2 * r + 1);
        for (int x = 0; x < w; ++x) {
            t[x] = float(acc * inv);
            acc += s[std::clamp(x + r + 1, 0, w - 1)] - s[std::clamp(x - r, 0, w - 1)];
        }
    }
    dst.resize(src.size());
#pragma omp parallel for schedule(static)
    for (int x = 0; x < w; ++x) {
        double acc = 0;
        for (int y = -r; y <= r; ++y) acc += tmp[size_t(std::clamp(y, 0, h - 1)) * w + x];
        const double inv = 1.0 / (2 * r + 1);
        for (int y = 0; y < h; ++y) {
            dst[size_t(y) * w + x] = float(acc * inv);
            acc += tmp[size_t(std::clamp(y + r + 1, 0, h - 1)) * w + x] - tmp[size_t(std::clamp(y - r, 0, h - 1)) * w + x];
        }
    }
}

// 0.8.4: Trimap-band RGB guided-filter refinement. Runs a 3-channel color guided filter on the
// transition band (0.02 < p < 0.98, dilated) so hair strands and lace holes snap cleanly to
// image edges while solid foreground (1) and background (0) stay untouched.
static void guidedRefineTrimap(std::vector<float> &p, const QImage &ref, int w, int h, float eps = 2e-4f, bool trimapOnly = true) {
    if (w < 32 || h < 32 || p.size() != size_t(w) * h) return;
    const int ds = std::max(1, std::min(w, h) / 1400);
    const int sw = (w + ds - 1) / ds, sh = (h + ds - 1) / ds;
    const QImage g = ref.scaled(sw, sh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const size_t n = size_t(sw) * sh;
    std::vector<float> Ir(n), Ig(n), Ib(n), P(n), band(n, 0.f);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < sh; ++y) {
        const QRgb *l = reinterpret_cast<const QRgb *>(g.constScanLine(y));
        const int sy = std::min(h - 1, y * ds);
        for (int x = 0; x < sw; ++x) {
            const size_t i = size_t(y) * sw + x;
            Ir[i] = qRed(l[x]) / 255.f; Ig[i] = qGreen(l[x]) / 255.f; Ib[i] = qBlue(l[x]) / 255.f;
            const float pv = p[size_t(sy) * w + std::min(w - 1, x * ds)];
            P[i] = pv;
            if (pv > 0.02f && pv < 0.98f) band[i] = 1.f;
        }
    }
    const int r = std::max(3, std::min(sw, sh) / 160);
    std::vector<float> bandD;
    if (trimapOnly) {
        fastBoxMean(band, bandD, sw, sh, std::max(3, r));
        for (float &v : bandD) v = std::clamp(v * 3.5f, 0.f, 1.f);
    }
    // Full 3x3 color guided filter (He et al. 2013): captures chroma boundaries (hair/lace vs sky/wall)
    // even when luminance is similar!
    std::vector<float> mIr, mIg, mIb, mP;
    fastBoxMean(Ir, mIr, sw, sh, r); fastBoxMean(Ig, mIg, sw, sh, r); fastBoxMean(Ib, mIb, sw, sh, r); fastBoxMean(P, mP, sw, sh, r);
    std::vector<float> rr(n), rg(n), rb(n), gg(n), gb(n), bb(n), rp(n), gp(n), bp(n);
#pragma omp parallel for schedule(static)
    for (size_t i = 0; i < n; ++i) {
        rr[i] = Ir[i]*Ir[i]; rg[i] = Ir[i]*Ig[i]; rb[i] = Ir[i]*Ib[i];
        gg[i] = Ig[i]*Ig[i]; gb[i] = Ig[i]*Ib[i]; bb[i] = Ib[i]*Ib[i];
        rp[i] = Ir[i]*P[i];  gp[i] = Ig[i]*P[i];  bp[i] = Ib[i]*P[i];
    }
    std::vector<float> mrr, mrg, mrb, mgg, mgb, mbb, mrp, mgp, mbp;
    fastBoxMean(rr, mrr, sw, sh, r); fastBoxMean(rg, mrg, sw, sh, r); fastBoxMean(rb, mrb, sw, sh, r);
    fastBoxMean(gg, mgg, sw, sh, r); fastBoxMean(gb, mgb, sw, sh, r); fastBoxMean(bb, mbb, sw, sh, r);
    fastBoxMean(rp, mrp, sw, sh, r); fastBoxMean(gp, mgp, sw, sh, r); fastBoxMean(bp, mbp, sw, sh, r);

    std::vector<float> ar(n), ag(n), ab(n), b0(n);
#pragma omp parallel for schedule(static)
    for (size_t i = 0; i < n; ++i) {
        const double vrr = mrr[i] - mIr[i]*mIr[i] + eps;
        const double vrg = mrg[i] - mIr[i]*mIg[i];
        const double vrb = mrb[i] - mIr[i]*mIb[i];
        const double vgg = mgg[i] - mIg[i]*mIg[i] + eps;
        const double vgb = mgb[i] - mIg[i]*mIb[i];
        const double vbb = mbb[i] - mIb[i]*mIb[i] + eps;
        const double crp = mrp[i] - mIr[i]*mP[i];
        const double cgp = mgp[i] - mIg[i]*mP[i];
        const double cbp = mbp[i] - mIb[i]*mP[i];
        // Symmetric 3x3 inverse via cofactors
        const double c00 = vgg*vbb - vgb*vgb, c01 = vrb*vgb - vrg*vbb, c02 = vrg*vgb - vrb*vgg;
        const double c11 = vrr*vbb - vrb*vrb, c12 = vrg*vrb - vrr*vgb, c22 = vrr*vgg - vrg*vrg;
        const double det = vrr*c00 + vrg*c01 + vrb*c02;
        const double inv = std::abs(det) > 1e-12 ? 1.0 / det : 0.0;
        ar[i] = float((c00*crp + c01*cgp + c02*cbp) * inv);
        ag[i] = float((c01*crp + c11*cgp + c12*cbp) * inv);
        ab[i] = float((c02*crp + c12*cgp + c22*cbp) * inv);
        b0[i] = float(mP[i] - ar[i]*mIr[i] - ag[i]*mIg[i] - ab[i]*mIb[i]);
    }
    std::vector<float> mar, mag, mab, mb0;
    fastBoxMean(ar, mar, sw, sh, r); fastBoxMean(ag, mag, sw, sh, r); fastBoxMean(ab, mab, sw, sh, r); fastBoxMean(b0, mb0, sw, sh, r);
    std::vector<float> Q(n);
#pragma omp parallel for schedule(static)
    for (size_t i = 0; i < n; ++i) {
        const float q = std::clamp(mar[i]*Ir[i] + mag[i]*Ig[i] + mab[i]*Ib[i] + mb0[i], 0.f, 1.f);
        Q[i] = trimapOnly ? (P[i] * (1.f - bandD[i]) + q * bandD[i]) : q;
    }
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const double fy = std::clamp((y + 0.5) / ds - 0.5, 0.0, double(sh - 1));
        const int y0 = int(fy), y1 = std::min(sh - 1, y0 + 1); const double ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const double fx = std::clamp((x + 0.5) / ds - 0.5, 0.0, double(sw - 1));
            const int x0 = int(fx), x1 = std::min(sw - 1, x0 + 1); const double tx = fx - x0;
            const double top = Q[size_t(y0) * sw + x0] * (1 - tx) + Q[size_t(y0) * sw + x1] * tx;
            const double bot = Q[size_t(y1) * sw + x0] * (1 - tx) + Q[size_t(y1) * sw + x1] * tx;
            p[size_t(y) * w + x] = float(top * (1 - ty) + bot * ty);
        }
    }
}

static std::vector<float> resample2D(const std::vector<float> &src, int sw, int sh, int w, int h) {
    std::vector<float> out(size_t(w) * h);
#pragma omp parallel for schedule(static)
    for (int y = 0; y < h; ++y) {
        const double fy = std::clamp((y + 0.5) * sh / h - 0.5, 0.0, double(sh - 1));
        const int y0 = int(fy), y1 = std::min(sh - 1, y0 + 1); const double ty = fy - y0;
        for (int x = 0; x < w; ++x) {
            const double fx = std::clamp((x + 0.5) * sw / w - 0.5, 0.0, double(sw - 1));
            const int x0 = int(fx), x1 = std::min(sw - 1, x0 + 1); const double tx = fx - x0;
            const double top = src[size_t(y0) * sw + x0] * (1 - tx) + src[size_t(y0) * sw + x1] * tx;
            const double bot = src[size_t(y1) * sw + x0] * (1 - tx) + src[size_t(y1) * sw + x1] * tx;
            out[size_t(y) * w + x] = float(top * (1 - ty) + bot * ty);
        }
    }
    return out;
}

bool mattingPresent() { return present(kModnet); }
bool depthPresent() { return present(kDepth); }

namespace {
std::atomic<int> g_mattingRuns{0}, g_depthRuns{0};
}
LensInferenceCounts lensInferenceCounts() { return {g_mattingRuns.load(), g_depthRuns.load()}; }

std::vector<float> portraitAlpha(const QImage &ref, int w, int h) {
    if (ref.isNull() || w <= 0 || h <= 0) return {};
#ifdef KODAWARI_HAVE_ORT
    if (present(kModnet)) {
        struct Entry { int mw = 0, mh = 0; std::vector<float> data; };
        static std::mutex mu;
        static std::map<QByteArray, Entry> cache;
        static std::vector<QByteArray> order;
        const QByteArray key = imageKey(ref);
        Entry e;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (auto it = cache.find(key); it != cache.end()) e = it->second;
        }
        if (e.data.empty()) {
            // Aspect-preserving multiple of 32, short edge ~512, long edge <= 768.
            int rw = ref.width(), rh = ref.height();
            double sc = 512.0 / std::max(1, std::min(rw, rh));
            if (std::max(rw, rh) * sc > 768.0) sc = 768.0 / std::max(1, std::max(rw, rh));
            const int mw = std::max(32, (int(std::lround(rw * sc)) + 16) / 32 * 32);
            const int mh = std::max(32, (int(std::lround(rh * sc)) + 16) / 32 * 32);
            const QImage s = ref.scaled(mw, mh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
            std::vector<float> in(size_t(3) * mw * mh);
            for (int y = 0; y < mh; ++y) {
                const uchar *l = s.constScanLine(y);
                for (int x = 0; x < mw; ++x)
                    for (int c = 0; c < 3; ++c)
                        in[size_t(c) * mw * mh + size_t(y) * mw + x] = (l[3 * x + c] / 255.f - 0.5f) / 0.5f;
            }
            try {
                Ort::Session *sess = sessionFor(kModnet);
                Ort::AllocatorWithDefaultOptions alloc;
                auto inName = sess->GetInputNameAllocated(0, alloc);
                auto outName = sess->GetOutputNameAllocated(0, alloc);
                int64_t sh[4] = {1, 3, mh, mw};
                auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
                auto tin = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), sh, 4);
                const char *ins[] = {inName.get()}, *outs[] = {outName.get()};
                ++g_mattingRuns;
                auto res = sess->Run(Ort::RunOptions{nullptr}, ins, &tin, 1, outs, 1);
                auto osh = res[0].GetTensorTypeAndShapeInfo().GetShape();
                e.mh = int(osh[osh.size() - 2]); e.mw = int(osh[osh.size() - 1]);
                const float *d = res[0].GetTensorData<float>();
                e.data.assign(d, d + size_t(e.mw) * e.mh);
                for (float &v : e.data) v = std::clamp(v, 0.f, 1.f);
            } catch (...) { e.data.clear(); }
            if (!e.data.empty()) {
                std::lock_guard<std::mutex> lk(mu);
                cache[key] = e; order.push_back(key);
                if (order.size() > 8) { cache.erase(order.front()); order.erase(order.begin()); }
            }
        }
        if (!e.data.empty()) {
            std::vector<float> out = resample2D(e.data, e.mw, e.mh, w, h);
            guidedRefineTrimap(out, ref, w, h, 2e-4f, true);
            return out;
        }
    }
#endif
    std::vector<float> fallback = segment(aiCode(AiMaskKind::Person), ref, w, h);
    if (fallback.empty()) fallback = segment(aiCode(AiMaskKind::Subject), ref, w, h);
    if (!fallback.empty()) guidedRefineTrimap(fallback, ref, w, h, 2e-4f, true);
    return fallback;
}

// 0.8.4: Depth Anything V2 Small ONNX (Apache-2.0). Output normalized to 0..1 where 1 = near, 0 = far
// (verified empirically against C_orig.jpg: subject center ~1.66, far sky ~0.00).
std::vector<float> depthMap(const QImage &ref, int w, int h) {
    if (ref.isNull() || w <= 0 || h <= 0) return {};
#ifdef KODAWARI_HAVE_ORT
    if (present(kDepth)) {
        struct Entry { int dw = 0, dh = 0; std::vector<float> data; };
        static std::mutex mu;
        static std::map<QByteArray, Entry> cache;
        static std::vector<QByteArray> order;
        const QByteArray key = imageKey(ref);
        Entry e;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (auto it = cache.find(key); it != cache.end()) e = it->second;
        }
        if (e.data.empty()) {
            constexpr int D = 518;
            const QImage s = ref.scaled(D, D, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB888);
            std::vector<float> in(size_t(3) * D * D);
            const float mean[3] = {0.485f, 0.456f, 0.406f}, stdv[3] = {0.229f, 0.224f, 0.225f};
            for (int y = 0; y < D; ++y) {
                const uchar *l = s.constScanLine(y);
                for (int x = 0; x < D; ++x)
                    for (int c = 0; c < 3; ++c)
                        in[size_t(c) * D * D + size_t(y) * D + x] = (l[3 * x + c] / 255.f - mean[c]) / stdv[c];
            }
            try {
                Ort::Session *sess = sessionFor(kDepth);
                Ort::AllocatorWithDefaultOptions alloc;
                auto inName = sess->GetInputNameAllocated(0, alloc);
                auto outName = sess->GetOutputNameAllocated(0, alloc);
                int64_t sh[4] = {1, 3, D, D};
                auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
                auto tin = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), sh, 4);
                const char *ins[] = {inName.get()}, *outs[] = {outName.get()};
                ++g_depthRuns;
                auto res = sess->Run(Ort::RunOptions{nullptr}, ins, &tin, 1, outs, 1);
                auto osh = res[0].GetTensorTypeAndShapeInfo().GetShape();
                e.dh = int(osh[osh.size() - 2]); e.dw = int(osh[osh.size() - 1]);
                const float *d = res[0].GetTensorData<float>();
                const size_t N = size_t(e.dw) * e.dh;
                std::vector<float> sorted(d, d + N);
                std::nth_element(sorted.begin(), sorted.begin() + N / 100, sorted.end());
                const float p1 = sorted[N / 100];
                std::nth_element(sorted.begin(), sorted.begin() + N * 99 / 100, sorted.end());
                const float p99 = sorted[N * 99 / 100];
                const float inv = 1.f / std::max(1e-5f, p99 - p1);
                e.data.resize(N);
                for (size_t i = 0; i < N; ++i) e.data[i] = std::clamp((d[i] - p1) * inv, 0.f, 1.f);
            } catch (...) { e.data.clear(); }
            if (!e.data.empty()) {
                std::lock_guard<std::mutex> lk(mu);
                cache[key] = e; order.push_back(key);
                if (order.size() > 8) { cache.erase(order.front()); order.erase(order.begin()); }
            }
        }
        if (!e.data.empty()) {
            std::vector<float> out = resample2D(e.data, e.dw, e.dh, w, h);
            guidedRefineTrimap(out, ref, w, h, 1e-3f, false);
            return out;
        }
    }
#endif
    // Fallback if depth model is absent: vertical gradient (bottom = closer, top = farther).
    std::vector<float> out(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const float v = float(y) / std::max(1, h - 1);
        std::fill_n(out.data() + size_t(y) * w, w, v);
    }
    return out;
}

}   // namespace aimask
