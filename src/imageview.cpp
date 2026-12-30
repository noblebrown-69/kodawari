#include "imageview.h"
#include <QNativeGestureEvent>
#include <QWheelEvent>
#include "theme.h"
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

QString fitCaption(const QFontMetrics &fm, const QString &caption, int width) {
    const QString sep = QStringLiteral("   ·   ");
    QStringList parts = caption.split(sep);
    while (parts.size() > 1 && fm.horizontalAdvance(parts.join(sep)) > width) parts.removeLast();
    QString s = parts.join(sep);
    if (fm.horizontalAdvance(s) > width) s = fm.elidedText(s, Qt::ElideMiddle, qMax(width, 20));
    return s;
}

ImageView::ImageView(QWidget *parent) : QWidget(parent) {
    setFocusPolicy(Qt::NoFocus);
    setMinimumSize(200, 150);
    setCursor(Qt::CrossCursor);
}

void ImageView::setImage(const QImage &img, QSize fullSize) {
    m_img = img;
    m_full = fullSize.isValid() ? fullSize : img.size();
    // Zoom (and its centre) persists across photos, so eyes can be compared
    // frame to frame through a burst.
    if (m_zoomed && needsFull()) Q_EMIT fullResolutionWanted();
    update();
}

void ImageView::upgrade(const QImage &full) {
    if (full.isNull()) return;
    m_img = full;
    m_full = full.size();
    update();
}

QRectF ImageView::baseFit() const {
    if (m_img.isNull()) return {};
    const QSizeF s = QSizeF(m_img.size()).scaled(QSizeF(size()) * 0.98, Qt::KeepAspectRatio);
    return QRectF(QPointF((width() - s.width()) / 2, (height() - s.height()) / 2), s);
}

double ImageView::fitScale() const {
    const QRectF r = baseFit();
    return m_full.width() > 0 && !r.isEmpty() ? r.width() / m_full.width() : 1.0;
}

// Where the image sits in the widget at the current zoom. Every tool maps through this, so
// spots, dabs and masks land on the same original-image point at any zoom.
QRectF ImageView::fitRect() const {
    if (m_img.isNull()) return {};
    if (!m_zoomed) return baseFit();
    const QSizeF shown = QSizeF(m_full.isValid() ? m_full : m_img.size()) * m_zoom;
    return QRectF(QPointF(width() / 2.0 - m_center.x() * shown.width(), height() / 2.0 - m_center.y() * shown.height()), shown);
}

void ImageView::zoomAt(double factor, QPointF at) {
    if (m_img.isNull() || factor <= 0) return;
    const double fit = fitScale();
    const QPointF n = toNorm(at);
    const double next = std::clamp(zoom() * factor, fit, 8.0);
    if (next <= fit * 1.0001) {   // back to fit
        if (m_zoomed) { m_zoomed = false; setCursor(m_tool == Tool::None ? Qt::CrossCursor : cursor()); }
        update();
        return;
    }
    m_zoomed = true;
    m_zoom = next;
    const QSizeF shown = QSizeF(m_full.isValid() ? m_full : m_img.size()) * m_zoom;
    m_center = QPointF(n.x() - (at.x() - width() / 2.0) / shown.width(), n.y() - (at.y() - height() / 2.0) / shown.height());
    m_center = QPointF(qBound(0.0, m_center.x(), 1.0), qBound(0.0, m_center.y(), 1.0));
    if (needsFull()) Q_EMIT fullResolutionWanted();
    update();
}

void ImageView::wheelEvent(QWheelEvent *e) {
    const double steps = e->angleDelta().y() / 120.0;
    if (steps == 0) { e->ignore(); return; }
    zoomAt(std::pow(1.25, steps), e->position());
    e->accept();
}

bool ImageView::event(QEvent *e) {
    if (e->type() == QEvent::NativeGesture) {   // trackpad pinch
        auto *g = static_cast<QNativeGestureEvent *>(e);
        if (g->gestureType() == Qt::ZoomNativeGesture) { zoomAt(1.0 + g->value(), mapFromGlobal(g->globalPosition())); return true; }
    }
    return QWidget::event(e);
}

void ImageView::toggleZoom(QPointF at) {
    if (m_img.isNull()) return;
    const QRectF r = baseFit();
    m_zoomed = !m_zoomed;
    m_zoom = 1.0;
    if (m_zoomed) {
        m_center = (at.x() >= 0 && r.contains(at))
            ? QPointF((at.x() - r.left()) / r.width(), (at.y() - r.top()) / r.height())
            : QPointF(.5, .5);
        if (needsFull()) Q_EMIT fullResolutionWanted();
    }
    if (m_tool == Tool::None) setCursor(m_zoomed ? Qt::OpenHandCursor : Qt::CrossCursor);
    update();
}

void ImageView::zoomToNormalized(QPointF c) {
    if (m_img.isNull()) return;
    m_zoomed = true;
    m_zoom = 1.0;
    m_center = QPointF(qBound(0.0, c.x(), 1.0), qBound(0.0, c.y(), 1.0));
    if (needsFull()) Q_EMIT fullResolutionWanted();
    setCursor(Qt::OpenHandCursor);
    update();
}

void ImageView::setTool(Tool t) {
    m_tool = t;
    if ((t == Tool::Crop || t == Tool::Mask) && m_zoomed) toggleZoom();   // brush and heal work zoomed
    setMouseTracking(t == Tool::Brush || t == Tool::Heal);
    if (t != Tool::Brush) m_overlay = QImage();
    setCursor(t == Tool::None ? Qt::CrossCursor : t == Tool::Brush || t == Tool::Heal ? Qt::BlankCursor : Qt::ArrowCursor);
    update();
}

QPointF ImageView::toNorm(QPointF w) const {
    const QRectF r = fitRect();
    return r.isEmpty() ? QPointF() : QPointF((w.x() - r.left()) / r.width(), (w.y() - r.top()) / r.height());
}

QPointF ImageView::toWidget(QPointF n) const {
    const QRectF r = fitRect();
    return {r.left() + n.x() * r.width(), r.top() + n.y() * r.height()};
}

QVector<QPointF> ImageView::strokePoints(QPointF a, QPointF b, double spacing) {
    QVector<QPointF> out;
    const double len = QLineF(a, b).length();
    if (spacing <= 0 || len < 1e-12) return out;
    const int n = std::max(1, int(std::ceil(len / spacing)));
    for (int i = 1; i <= n; ++i) out << a + (b - a) * (double(i) / n);
    return out;
}

void ImageView::leaveEvent(QEvent *) { m_hover = {-1, -1}; update(); }

QVector<QPointF> ImageView::handles() const {
    if (m_tool == Tool::Crop) {
        const QRectF c = m_crop;
        return {toWidget(c.topLeft()), toWidget({c.center().x(), c.top()}), toWidget(c.topRight()),
                toWidget({c.right(), c.center().y()}), toWidget(c.bottomRight()), toWidget({c.center().x(), c.bottom()}),
                toWidget(c.bottomLeft()), toWidget({c.left(), c.center().y()})};
    }
    if (m_tool == Tool::Mask) {
        const Adjust::Mask &m = m_mask;
        if (m.type == 2) return {toWidget({m.a, m.b}), toWidget({m.c, m.d})};
        return {toWidget({m.a, m.b}), toWidget({m.a + m.c, m.b}), toWidget({m.a, m.b + m.d})};
    }
    return {};
}

QRectF ImageView::dragCrop(QRectF r, int h, QPointF d, double aspect, QSizeF px) {
    const double minN = 0.05;
    if (h == 8) {
        r.translate(d);
        r.moveLeft(std::clamp(r.left(), 0.0, 1 - r.width()));
        r.moveTop(std::clamp(r.top(), 0.0, 1 - r.height()));
        return r;
    }
    double l = r.left(), t = r.top(), rt = r.right(), b = r.bottom();
    const bool left = h == 0 || h == 6 || h == 7, right = h == 2 || h == 3 || h == 4;
    const bool top = h == 0 || h == 1 || h == 2, bottom = h == 4 || h == 5 || h == 6;
    if (left) l = std::clamp(l + d.x(), 0.0, rt - minN);
    if (right) rt = std::clamp(rt + d.x(), l + minN, 1.0);
    if (top) t = std::clamp(t + d.y(), 0.0, b - minN);
    if (bottom) b = std::clamp(b + d.y(), t + minN, 1.0);
    if (aspect > 0 && !px.isEmpty()) {
        // Keep the ratio: width drives height (edges: the dragged side drives the other).
        const double pw = (rt - l) * px.width(), ph = (b - t) * px.height();
        const double want = r.width() * px.width() >= r.height() * px.height() ? aspect : 1 / aspect;
        const bool heightDrives = (top || bottom) && !(left || right);
        double nw = heightDrives ? ph * want : pw, nh = heightDrives ? ph : pw / want;
        // Shrink to fit inside the frame from the anchored side.
        const double maxW = (left ? rt : 1 - l) * px.width(), maxH = (top ? b : 1 - t) * px.height();
        if (nw > maxW) { nw = maxW; nh = nw / want; }
        if (nh > maxH) { nh = maxH; nw = nh * want; }
        const double wN = nw / px.width(), hN = nh / px.height();
        if (heightDrives) { const double cx = (l + rt) / 2; l = std::clamp(cx - wN / 2, 0.0, 1 - wN); rt = l + wN; }
        else if (left) l = rt - wN; else rt = l + wN;
        if (!heightDrives) {
            if (top) t = b - hN;
            else if (bottom || right || left) { if (h == 3 || h == 7) { const double cy = (t + b) / 2; t = std::clamp(cy - hN / 2, 0.0, 1 - hN); } b = t + hN; }
        } else if (top) t = b - hN; else b = t + hN;
    }
    return QRectF(QPointF(l, t), QPointF(rt, b));
}

void ImageView::paintEvent(QPaintEvent *) {
    paintContent();
    Q_EMIT painted();   // flip-latency measurement
}

void ImageView::paintContent() {
    QPainter p(this);
    p.fillRect(rect(), theme::kBg);
    if (m_img.isNull()) {
        p.setPen(theme::kDim);
        p.drawText(rect(), Qt::AlignCenter, QStringLiteral("No photo"));
        return;
    }
    const QRectF vr = fitRect();
    p.setRenderHint(QPainter::SmoothPixmapTransform, vr.width() < m_img.width());
    p.drawImage(vr, m_img);
    if (m_zoomed) {
        if (needsFull()) {
            p.setPen(theme::kAmber);
            p.drawText(rect().adjusted(10, 10, -10, -10), Qt::AlignRight | Qt::AlignTop,
                       QStringLiteral("decoding full resolution…"));
        }
        // Navigator: the whole frame with the visible area outlined, plus the zoom level.
        const QSizeF ms = QSizeF(m_img.size()).scaled(QSizeF(160, 120), Qt::KeepAspectRatio);
        const QRectF mr(QPointF(width() - ms.width() - 12, height() - ms.height() - 12), ms);
        p.setOpacity(0.85);
        p.drawImage(mr, m_img);
        p.setOpacity(1);
        const QRectF vis(toNorm(QPointF(0, 0)), toNorm(QPointF(width(), height())));
        const QRectF box(mr.left() + vis.left() * mr.width(), mr.top() + vis.top() * mr.height(),
                         vis.width() * mr.width(), vis.height() * mr.height());
        p.setPen(QPen(Qt::white, 1.5));
        p.setBrush(Qt::NoBrush);
        p.drawRect(box.intersected(mr));
        p.setPen(QPen(theme::kDim, 1));
        p.drawRect(mr);
        p.setPen(Qt::white);
        p.drawText(QRectF(mr.left(), mr.top() - 18, mr.width(), 16), Qt::AlignRight,
                   QStringLiteral("%1%").arg(qRound(m_zoom * 100)));
    }
    if (m_tool == Tool::Crop && !m_zoomed) {
        const QRectF fr = fitRect(), cr(toWidget(m_crop.topLeft()), toWidget(m_crop.bottomRight()));
        QPainterPath outside; outside.addRect(fr); QPainterPath in; in.addRect(cr);
        p.fillPath(outside.subtracted(in), QColor(0, 0, 0, 150));
        p.setPen(QPen(QColor(255, 255, 255, 110), 1));
        const int mode = m_rotating ? 3 : m_cropOverlay;
        auto vline = [&](double f) { p.drawLine(QPointF(cr.left() + cr.width() * f, cr.top()), QPointF(cr.left() + cr.width() * f, cr.bottom())); };
        auto hline = [&](double f) { p.drawLine(QPointF(cr.left(), cr.top() + cr.height() * f), QPointF(cr.right(), cr.top() + cr.height() * f)); };
        if (mode == 0) { for (int i = 1; i < 3; ++i) { vline(i / 3.0); hline(i / 3.0); } }
        else if (mode == 1) { for (double f : {0.382, 0.618}) { vline(f); hline(f); } }
        else if (mode == 2) {
            // Diagonals from each corner at 45 degrees (in pixels), the Lightroom diagonal guide.
            const double side = std::min(cr.width(), cr.height());
            p.drawLine(cr.topLeft(), cr.topLeft() + QPointF(side, side));
            p.drawLine(cr.topRight(), cr.topRight() + QPointF(-side, side));
            p.drawLine(cr.bottomLeft(), cr.bottomLeft() + QPointF(side, -side));
            p.drawLine(cr.bottomRight(), cr.bottomRight() + QPointF(-side, -side));
        } else {
            for (int i = 1; i < 8; ++i) { vline(i / 8.0); hline(i / 8.0); }
        }
        p.setPen(QPen(theme::kCyan, 2));
        p.drawRect(cr);
        if (m_leveling) {
            p.setPen(QPen(theme::kAmber, 2, Qt::DashLine));
            p.drawLine(toWidget(m_levelA), toWidget(m_levelB));
        }
    }
    if (m_tool == Tool::Mask && !m_zoomed) {
        p.setRenderHint(QPainter::Antialiasing);
        const Adjust::Mask &m = m_mask;
        const QRectF fr = fitRect();
        p.setPen(QPen(theme::kMagenta, 2));
        if (m.type == 2) {
            const QPointF a = toWidget({m.a, m.b}), b = toWidget({m.c, m.d});
            const QPointF dir = b - a, perp(-dir.y(), dir.x());
            const double len = std::hypot(perp.x(), perp.y());
            const QPointF u = len > 0 ? perp / len * (fr.width() + fr.height()) : QPointF();
            p.drawLine(a - u, a + u);
            p.setPen(QPen(theme::kMagenta, 1, Qt::DashLine));
            p.drawLine(b - u, b + u);
            p.drawLine(a, b);
        } else {
            const QPointF c = toWidget({m.a, m.b});
            const double rx = m.c * fr.width(), ry = m.d * fr.height();
            p.drawEllipse(c, rx, ry);
            const double inner = 1 - m.feather / 100;
            p.setPen(QPen(theme::kMagenta, 1, Qt::DashLine));
            p.drawEllipse(c, rx * inner, ry * inner);
        }
    }
    if (m_tool == Tool::Brush) {
        const QRectF fr = fitRect();
        if (!m_overlay.isNull()) {
            QImage tint(m_overlay.size(), QImage::Format_ARGB32_Premultiplied);
            tint.fill(QColor(255, 30, 30));   // red quick-mask tint
            QPainter tp(&tint);
            tp.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            tp.drawImage(0, 0, m_overlay);
            tp.end();
            p.setOpacity(0.45);
            p.drawImage(fr, tint);
            p.setOpacity(1);
        }
        if (m_hover.x() >= 0) {
            p.setRenderHint(QPainter::Antialiasing);
            const double rp = m_brushR * std::min(fr.width(), fr.height());
            p.setPen(QPen(Qt::black, 3)); p.setBrush(Qt::NoBrush); p.drawEllipse(m_hover, rp, rp);
            p.setPen(QPen(m_erasing ? theme::kAmber : Qt::white, 1.5)); p.drawEllipse(m_hover, rp, rp);
        }
    }
    if (m_tool == Tool::Heal) {
        const QRectF fr = fitRect();
        const double se = std::min(fr.width(), fr.height());
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(Qt::NoBrush);
        for (int i = 0; i < m_spots.size(); ++i) {
            const SpotView &sv = m_spots[i];
            const QPointF c = toWidget(sv.c), sc = toWidget(sv.s);
            const double rp = sv.r * se;
            const bool sel = i == m_spotSel;
            p.setPen(QPen(sel ? theme::kCyan : QColor(255, 255, 255, 170), sel ? 2 : 1));
            p.drawEllipse(c, rp, rp);
            if (sel) {
                p.setPen(QPen(theme::kCyan, 1, Qt::DashLine));
                p.drawEllipse(sc, rp, rp);
                p.drawLine(c, sc);
            }
        }
        if (m_placing && m_hover.x() >= 0) {
            p.setPen(QPen(theme::kAmber, 1, Qt::DashLine));
            p.drawLine(m_spotStart, m_hover);
        }
        if (m_hover.x() >= 0) {
            const double rp = m_brushR * se;
            p.setPen(QPen(Qt::black, 3)); p.drawEllipse(m_placing ? m_spotStart : m_hover, rp, rp);
            p.setPen(QPen(Qt::white, 1.5)); p.drawEllipse(m_placing ? m_spotStart : m_hover, rp, rp);
            if (m_placing) { p.setPen(QPen(theme::kAmber, 1.5)); p.drawEllipse(m_hover, rp, rp); }
        }
    }
    if ((m_tool == Tool::Crop || m_tool == Tool::Mask) && !m_zoomed) {
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Qt::black, 1));
        p.setBrush(Qt::white);
        for (const QPointF &h : handles()) p.drawEllipse(h, 5, 5);
        p.setBrush(Qt::NoBrush);
    }
    if (!m_caption.isEmpty()) {
        // A dark pill keeps the caption readable over bright skies and skin.
        const QFontMetrics fm(font());
        const QString text = fitCaption(fm, m_caption, width() - 40);
        const QRect box(8, 6, fm.horizontalAdvance(text) + 16, fm.height() + 8);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(10, 10, 18, 190));
        p.drawRoundedRect(box, 6, 6);
        p.setPen(theme::kText);
        p.drawText(box.adjusted(8, 0, -8, 0), Qt::AlignLeft | Qt::AlignVCenter, text);
    }
}

double ImageView::levelDeviation(QPointF a, QPointF b, QSizeF px) {
    const double dx = (b.x() - a.x()) * px.width(), dy = (b.y() - a.y()) * px.height();
    if (std::hypot(dx, dy) < 1e-9) return 0;
    double deg = std::atan2(dy, dx) * 180 / M_PI;   // -180..180
    while (deg > 45) deg -= 90;
    while (deg <= -45) deg += 90;
    return deg;
}

void ImageView::mousePressEvent(QMouseEvent *e) {
    if (m_zoomed && (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && m_spaceHeld))) {
        m_panning = true;
        m_press = e->pos();
        m_pressCenter = m_center;
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (m_tool == Tool::Crop && !m_zoomed && e->button() == Qt::LeftButton && (e->modifiers() & Qt::ControlModifier)) {
        m_leveling = true;
        m_levelA = m_levelB = toNorm(e->position());
        return;
    }
    if (m_tool == Tool::Brush && (e->button() == Qt::LeftButton || e->button() == Qt::RightButton)) {
        m_painting = true;
        m_erasing = e->button() == Qt::RightButton || (e->modifiers() & Qt::AltModifier);
        Q_EMIT editBegan();
        m_lastDab = toNorm(e->position());
        Q_EMIT brushDab(m_lastDab, m_erasing);
        return;
    }
    if (m_tool == Tool::Heal && e->button() == Qt::LeftButton) {
        const QRectF fr = fitRect();
        const double se = std::min(fr.width(), fr.height());
        // Selected spot's source circle drags; any spot circle selects.
        if (m_spotSel >= 0 && m_spotSel < m_spots.size()
            && QLineF(toWidget(m_spots[m_spotSel].s), e->position()).length() < m_spots[m_spotSel].r * se) {
            m_spotDrag = m_spotSel;
            Q_EMIT editBegan();
            return;
        }
        for (int i = int(m_spots.size()) - 1; i >= 0; --i)
            if (QLineF(toWidget(m_spots[i].c), e->position()).length() < m_spots[i].r * se) {
                m_spotSel = i;
                Q_EMIT spotSelected(i);
                update();
                return;
            }
        m_placing = true;
        m_spotStart = e->position();
        return;
    }
    if ((m_tool == Tool::Crop || m_tool == Tool::Mask) && !m_zoomed && e->button() == Qt::LeftButton) {
        const QVector<QPointF> hs = handles();
        m_handle = -1;
        for (int i = 0; i < hs.size(); ++i)
            if (QLineF(hs[i], e->position()).length() < 10) { m_handle = i; break; }
        if (m_handle < 0 && m_tool == Tool::Crop
            && QRectF(toWidget(m_crop.topLeft()), toWidget(m_crop.bottomRight())).contains(e->position())) m_handle = 8;
        if (m_handle < 0 && m_tool == Tool::Mask) m_handle = 0;   // drag anywhere moves the mask
        m_press = e->pos();
        m_pressCrop = m_crop;
        m_pressMask = m_mask;
        Q_EMIT editBegan();
        return;
    }
    m_press = e->pos();
    m_pressCenter = m_center;
    m_dragged = false;
}

void ImageView::mouseMoveEvent(QMouseEvent *e) {
    if (m_panning) {
        const QPoint d = e->pos() - m_press;
        const QSizeF shown = fitRect().size();
        m_center = m_pressCenter - QPointF(d.x() / shown.width(), d.y() / shown.height());
        m_center = QPointF(qBound(0.0, m_center.x(), 1.0), qBound(0.0, m_center.y(), 1.0));
        update();
        return;
    }
    if (m_leveling) { m_levelB = toNorm(e->position()); update(); return; }
    if (m_tool == Tool::Brush || m_tool == Tool::Heal) {
        m_hover = e->position();
        if (m_painting) {
            const QRectF fr = fitRect();
            const QPointF n = toNorm(e->position());
            // Dabs every quarter radius (in normalised units of the short edge).
            const double se = std::min(fr.width(), fr.height());
            const QPointF a(m_lastDab.x() * fr.width() / se, m_lastDab.y() * fr.height() / se), b(n.x() * fr.width() / se, n.y() * fr.height() / se);
            const QVector<QPointF> pts = strokePoints(a, b, std::max(1e-4, m_brushR * 0.25));
            if (!pts.isEmpty()) {
                for (const QPointF &q : pts) Q_EMIT brushDab(QPointF(q.x() * se / fr.width(), q.y() * se / fr.height()), m_erasing);
                m_lastDab = n;
            }
        }
        if (m_spotDrag >= 0) Q_EMIT spotSourceMoved(m_spotDrag, toNorm(e->position()));
        update();
        return;
    }
    if (m_tool != Tool::None && !m_zoomed) {
        if (!(e->buttons() & Qt::LeftButton) || m_handle < 0) return;
        const QRectF fr = fitRect();
        const QPointF d((e->pos().x() - m_press.x()) / fr.width(), (e->pos().y() - m_press.y()) / fr.height());
        if (m_tool == Tool::Crop) {
            m_crop = dragCrop(m_pressCrop, m_handle, d, m_aspect, QSizeF(m_img.size()));
            Q_EMIT cropEdited(m_crop);
        } else {
            Adjust::Mask m = m_pressMask;
            const QPointF n = toNorm(e->position());
            if (m_handle == 0) {   // move whole mask
                m.a += d.x(); m.b += d.y();
                if (m.type == 2) { m.c += d.x(); m.d += d.y(); }
            } else if (m.type == 2) { m.c = n.x(); m.d = n.y(); }
            else if (m_handle == 1) m.c = std::max(0.01, std::abs(n.x() - m.a));
            else m.d = std::max(0.01, std::abs(n.y() - m.b));
            m_mask = m;
            Q_EMIT maskEdited(m);
        }
        update();
        return;
    }
    if (!m_zoomed || !(e->buttons() & Qt::LeftButton)) return;
    const QPoint d = e->pos() - m_press;
    if (d.manhattanLength() > 3) m_dragged = true;
    const QSizeF shown = fitRect().size();
    m_center = m_pressCenter - QPointF(d.x() / shown.width(), d.y() / shown.height());
    m_center.setX(qBound(0.0, m_center.x(), 1.0));
    m_center.setY(qBound(0.0, m_center.y(), 1.0));
    setCursor(Qt::ClosedHandCursor);
    update();
}

void ImageView::mouseReleaseEvent(QMouseEvent *e) {
    if (m_panning) {
        m_panning = false;
        setCursor(m_tool == Tool::Brush || m_tool == Tool::Heal ? Qt::BlankCursor : Qt::OpenHandCursor);
        return;
    }
    if (m_leveling) {
        m_leveling = false;
        const QSizeF px(m_img.size());
        if (QLineF(m_levelA, m_levelB).length() > 0.02) Q_EMIT straightenLine(levelDeviation(m_levelA, m_levelB, px));
        update();
        return;
    }
    if (m_painting) { m_painting = false; m_erasing = false; update(); return; }
    if (m_spotDrag >= 0) { m_spotDrag = -1; return; }
    if (m_placing) {
        m_placing = false;
        const bool manual = QLineF(m_spotStart, e->position()).length() > 6;
        Q_EMIT spotPlaced(toNorm(m_spotStart), toNorm(e->position()), manual);
        update();
        return;
    }
    if (m_tool != Tool::None) { m_handle = -1; return; }
    if (!m_dragged && e->button() == Qt::LeftButton) toggleZoom(e->position());
    else if (m_zoomed) setCursor(Qt::OpenHandCursor);
}
