#include "imageio.h"
#include "photo.h"
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QTransform>
#include <libraw/libraw.h>
#include <memory>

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
    }
    LibRaw::dcraw_clear_mem(t);
    return img;
}

static QImage scaled(const QImage &img, int maxEdge) {
    if (img.isNull() || maxEdge <= 0 || qMax(img.width(), img.height()) <= maxEdge) return img;
    return img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QImage decodeFull(const QString &path, bool halfSize) {
    auto raw = std::make_unique<LibRaw>();   // LibRaw is large; keep it off the stack
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return {};
    auto &p = raw->imgdata.params;
    p.use_camera_wb = 1;
    p.output_bps = 8;
    p.output_color = 1;   // sRGB
    p.half_size = halfSize ? 1 : 0;
    if (raw->unpack() != LIBRAW_SUCCESS) return {};
    // Bayer: AHD (crisp edges for eye checks). X-Trans: the 1-pass Markesteijn,
    // ~4x faster than 3-pass and visually equivalent at 100% for focus checks.
    p.user_qual = halfSize ? 0 : (raw->imgdata.idata.filters == 9 ? 2 : 3);
    if (raw->dcraw_process() != LIBRAW_SUCCESS) return {};
    int err = 0;
    return fromProcessed(raw->dcraw_make_mem_image(&err));   // LibRaw applies the flip
}

Preview loadPreview(const QString &path, int maxEdge) {
    Preview out;
    if (!isRawSuffix(QFileInfo(path).suffix())) {
        QImageReader r(path);
        r.setAutoTransform(true);
        out.fullSize = r.size();
        if (maxEdge > 0 && out.fullSize.isValid() && qMax(out.fullSize.width(), out.fullSize.height()) > maxEdge)
            r.setScaledSize(out.fullSize.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio));
        out.image = r.read();
        if (r.transformation() & QImageIOHandler::TransformationRotate90) out.fullSize.transpose();
        return out;
    }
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
    if (out.image.isNull() || qMax(out.image.width(), out.image.height()) < want / 2)
        out.image = decodeFull(path, true);
    out.image = scaled(out.image, maxEdge);
    return out;
}

QString cameraModel(const QString &path) {
    auto raw = std::make_unique<LibRaw>();
    if (raw->open_file(QFile::encodeName(path).constData()) != LIBRAW_SUCCESS) return {};
    return QString::fromLatin1(raw->imgdata.idata.make) + ' ' + QString::fromLatin1(raw->imgdata.idata.model);
}

} // namespace imageio
