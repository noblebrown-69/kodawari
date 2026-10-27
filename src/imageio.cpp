#include "imageio.h"
#include "photo.h"
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSemaphore>
#include <QTransform>
#include <libraw/libraw.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#ifdef KODAWARI_HAVE_WEBP
#include <webp/decode.h>
#endif

namespace imageio {

QString librawVersion() { return QString::fromLatin1(LibRaw::version()); }

static QImage applyFlip(QImage img, int flip) {
    int deg = 0;
    switch (flip) {
    case 3: deg = 180; break;
    case 5: deg = 270; break;
    case 6: deg = 90; break;
    default: return img;
    }
    return img.transformed(QTransform().rotate(deg));
}

static QImage fromProcessed(libraw_processed_image_t *t) {
    QImage img;
    if (!t) return img;
    if (t->type == LIBRAW_IMAGE_JPEG) {
        img.loadFromData(t->data, static_cast<int>(t->data_size), "JPEG");
    } else if (t->type == LIBRAW_IMAGE_BITMAP && t->bits == 8 && t->colors == 3) {
        img = QImage(t->data, t->width, t->height, t->width * 3, QImage::Format_RGB888).copy();
    } else if (t->type == LIBRAW_IMAGE_BITMAP && t->bits == 8 && t->colors == 1) {
        img = QImage(t->data, t->width, t->height, t->width, QImage::Format_Grayscale8).copy();
    } else if (t->type == LIBRAW_IMAGE_BITMAP && t->bits == 16 && t->colors == 3) {
        img = QImage(t->width, t->height, QImage::Format_RGBX64);
        const auto *src = reinterpret_cast<const quint16 *>(t->data);
        for (int y = 0; y < t->height; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(img.scanLine(y));
            const quint16 *s = src + qsizetype(y) * t->width * 3;
            for (int x = 0; x < t->width; ++x) row[x] = QRgba64::fromRgba64(s[3 * x], s[3 * x + 1], s[3 * x + 2], 65535);
        }
    }
    LibRaw::dcraw_clear_mem(t);
    return img;
}

// Process-wide budget for decoded pixels in flight (all pools together): a decode waits
// until its estimated size fits, so a burst of jobs can never take the machine's memory.
static constexpr int kBudgetMB = 1536;
static QSemaphore &budget() { static QSemaphore s(kBudgetMB); return s; }
static std::atomic<int> g_inFlightMB{0}, g_peakMB{0};
struct BudgetLease {
    int mb;
    explicit BudgetLease(qint64 bytes) : mb(int(std::clamp<qint64>(bytes >> 20, 1, kBudgetMB))) {
        budget().acquire(mb);
        const int now = g_inFlightMB += mb;
        int peak = g_peakMB.load();
        while (now > peak && !g_peakMB.compare_exchange_weak(peak, now)) {}
    }
    ~BudgetLease() { g_inFlightMB -= mb; budget().release(mb); }
    BudgetLease(const BudgetLease &) = delete;
    BudgetLease &operator=(const BudgetLease &) = delete;
};
int decodeBudgetPeakMB() { return g_peakMB.load(); }
int decodeBudgetMB() { return kBudgetMB; }

static QImage scaled(const QImage &img, int maxEdge) {
    if (img.isNull() || maxEdge <= 0 || qMax(img.width(), img.height()) <= maxEdge) return img;
    return img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QImage decodeFull(const QString &path, bool halfSize, bool bits16) {
    // LibRaw working buffers are ~3x the 16-bit image; 24 MP full is ~600 MB peak.
    const BudgetLease lease(halfSize ? (160LL << 20) : (640LL << 20));
    auto raw = std::make_unique<LibRaw>();   // LibRaw is large; keep it off the stack
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return {};
    auto &p = raw->imgdata.params;
    p.use_camera_wb = 1;
    p.output_bps = bits16 ? 16 : 8;
    p.output_color = 1;   // sRGB
    p.half_size = halfSize ? 1 : 0;
    if (raw->unpack() != LIBRAW_SUCCESS) return {};
    // Bayer: AHD (crisp edges for eye checks). X-Trans: the 1-pass Markesteijn,
    // ~4x faster than 3-pass and visually equivalent at 100% for focus checks.
    p.user_qual = halfSize ? 0 : (raw->imgdata.idata.filters == 9 ? 2 : 3);
    if (raw->dcraw_process() != LIBRAW_SUCCESS) return {};
    int err = 0;
    libraw_processed_image_t *t = raw->dcraw_make_mem_image(&err);   // LibRaw applies the flip
    raw.reset();   // free LibRaw's working buffers before converting (peak memory)
    return fromProcessed(t);
}

// WebP by content (Qt here has no WebP plugin; some downloads are WebP saved as .jpg).
static QImage decodeWebp(const QString &path) {
#ifdef KODAWARI_HAVE_WEBP
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray head = f.peek(12);
    if (head.size() < 12 || !head.startsWith("RIFF") || head.mid(8, 4) != "WEBP") return {};
    const QByteArray data = f.readAll();
    int w = 0, h = 0;
    uint8_t *px = WebPDecodeRGBA(reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()), &w, &h);
    if (!px) return {};
    QImage img = QImage(px, w, h, w * 4, QImage::Format_RGBA8888).convertToFormat(QImage::Format_RGB32);
    WebPFree(px);
    return img;
#else
    (void)path;
    return {};
#endif
}

Preview loadPreview(const QString &path, int maxEdge) {
    Preview out;
    if (!isRawSuffix(QFileInfo(path).suffix())) {
        QImageReader r(path);
        r.setAutoTransform(true);
        out.fullSize = r.size();
        QSize dec = out.fullSize.isValid() ? out.fullSize : QSize(6000, 4000);
        if (maxEdge > 0) dec = dec.scaled(qMin(dec.width(), maxEdge * 2), qMin(dec.height(), maxEdge * 2), Qt::KeepAspectRatio);
        const BudgetLease lease(qint64(dec.width()) * dec.height() * 8);   // decode + scale buffers
        if (maxEdge > 0 && out.fullSize.isValid() && qMax(out.fullSize.width(), out.fullSize.height()) > maxEdge)
            r.setScaledSize(out.fullSize.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio));
        out.image = r.read();
        if (r.transformation() & QImageIOHandler::TransformationRotate90) out.fullSize.transpose();
        if (out.image.isNull()) {
            out.image = decodeWebp(path);
            out.fullSize = out.image.size();
            out.image = scaled(out.image, maxEdge);
        }
        return out;
    }
    std::optional<BudgetLease> lease(std::in_place, 96LL << 20);   // embedded JPEG preview
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return out;
    const auto &s = raw->imgdata.sizes;
    const int flip = s.flip;
    out.fullSize = QSize(s.width, s.height);
    if (flip == 5 || flip == 6) out.fullSize.transpose();
    if (raw->unpack_thumb() == LIBRAW_SUCCESS) {
        int err = 0;
        out.image = applyFlip(fromProcessed(raw->dcraw_make_mem_thumb(&err)), flip);
    }
    raw.reset();
    const int want = maxEdge > 0 ? qMin(maxEdge, 640) : 1024;
    if (out.image.isNull() || qMax(out.image.width(), out.image.height()) < want / 2) {
        lease.reset();
        out.image = decodeFull(path, true);
    }
    out.image = scaled(out.image, maxEdge);
    return out;
}

QString cameraModel(const QString &path) {
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return {};
    return QString::fromLatin1(raw->imgdata.idata.make) + ' ' + QString::fromLatin1(raw->imgdata.idata.model);
}

} // namespace imageio
