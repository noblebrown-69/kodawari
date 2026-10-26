#pragma once
#include <QImage>
#include <QFontMetrics>
#include <QWidget>

// Fit-to-window view; a click (or Z) jumps to 100% centred on the clicked
// point, so eyes can be checked for focus. Drag pans while zoomed.
// Caption text that fits `width` pixels: drops trailing " · " fields first,
// then elides the file name in the middle.
QString fitCaption(const QFontMetrics &fm, const QString &caption, int width);

class ImageView : public QWidget {
    Q_OBJECT
public:
    explicit ImageView(QWidget *parent = nullptr);
    void setImage(const QImage &img, QSize fullSize);
    void upgrade(const QImage &full);   // swap in the full-resolution decode
    void setCaption(const QString &c) { m_caption = c; update(); }
    void toggleZoom(QPointF at = {-1, -1});
    void zoomToNormalized(QPointF centre);   // 100% centred on an image point (0..1)
    bool zoomed() const { return m_zoomed; }
    bool needsFull() const { return m_full.isValid() && m_img.width() < m_full.width(); }
Q_SIGNALS:
    void fullResolutionWanted();
    void painted();
protected:
    void paintEvent(QPaintEvent *) override;
    void paintContent();
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
private:
    QRectF fitRect() const;
    QImage m_img;
    QSize m_full;
    QString m_caption;
    bool m_zoomed = false, m_dragged = false;
    QPointF m_center{.5, .5};   // normalised image coords at view centre
    QPoint m_press;
    QPointF m_pressCenter;
};
