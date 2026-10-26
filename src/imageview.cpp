#include "imageview.h"
#include "theme.h"
#include <QMouseEvent>
#include <QPainter>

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

QRectF ImageView::fitRect() const {
    if (m_img.isNull()) return {};
    const QSizeF s = QSizeF(m_img.size()).scaled(QSizeF(size()) * 0.98, Qt::KeepAspectRatio);
    return QRectF(QPointF((width() - s.width()) / 2, (height() - s.height()) / 2), s);
}

void ImageView::toggleZoom(QPointF at) {
    if (m_img.isNull()) return;
    m_zoomed = !m_zoomed;
    if (m_zoomed) {
        const QRectF r = fitRect();
        m_center = (at.x() >= 0 && r.contains(at))
            ? QPointF((at.x() - r.left()) / r.width(), (at.y() - r.top()) / r.height())
            : QPointF(.5, .5);
        if (needsFull()) Q_EMIT fullResolutionWanted();
    }
    setCursor(m_zoomed ? Qt::OpenHandCursor : Qt::CrossCursor);
    update();
}

void ImageView::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), theme::kBg);
    if (m_img.isNull()) {
        p.setPen(theme::kDim);
        p.drawText(rect(), Qt::AlignCenter, QStringLiteral("No photo"));
        return;
    }
    p.setRenderHint(QPainter::SmoothPixmapTransform, !m_zoomed);
    if (!m_zoomed) {
        p.drawImage(fitRect(), m_img);
    } else {
        // 100% of the *sensor*: scale the image we have up to the full size.
        const qreal k = m_full.width() > 0 ? qreal(m_full.width()) / m_img.width() : 1.0;
        const QSizeF shown = QSizeF(m_img.size()) * k;
        const QPointF topLeft(width() / 2.0 - m_center.x() * shown.width(),
                              height() / 2.0 - m_center.y() * shown.height());
        p.drawImage(QRectF(topLeft, shown), m_img);
        if (needsFull()) {
            p.setPen(theme::kAmber);
            p.drawText(rect().adjusted(10, 10, -10, -10), Qt::AlignRight | Qt::AlignTop,
                       QStringLiteral("decoding full resolution…"));
        }
    }
    if (!m_caption.isEmpty()) {
        p.setPen(theme::kText);
        p.drawText(rect().adjusted(12, 8, -12, -8), Qt::AlignLeft | Qt::AlignTop, m_caption);
    }
}

void ImageView::mousePressEvent(QMouseEvent *e) {
    m_press = e->pos();
    m_pressCenter = m_center;
    m_dragged = false;
}

void ImageView::mouseMoveEvent(QMouseEvent *e) {
    if (!m_zoomed || !(e->buttons() & Qt::LeftButton)) return;
    const QPoint d = e->pos() - m_press;
    if (d.manhattanLength() > 3) m_dragged = true;
    const qreal k = m_full.width() > 0 ? qreal(m_full.width()) / m_img.width() : 1.0;
    m_center = m_pressCenter - QPointF(d.x() / (m_img.width() * k), d.y() / (m_img.height() * k));
    m_center.setX(qBound(0.0, m_center.x(), 1.0));
    m_center.setY(qBound(0.0, m_center.y(), 1.0));
    setCursor(Qt::ClosedHandCursor);
    update();
}

void ImageView::mouseReleaseEvent(QMouseEvent *e) {
    if (!m_dragged && e->button() == Qt::LeftButton) toggleZoom(e->position());
    else if (m_zoomed) setCursor(Qt::OpenHandCursor);
}
