#pragma once
#include "develop.h"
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
    // Zoom in full-resolution pixels per screen pixel (1 = 1:1); fitScale() is the fitted view's.
    double zoom() const { return m_zoomed ? m_zoom : fitScale(); }
    double fitScale() const;
    void zoomAt(double factor, QPointF widgetPt);   // keeps the image point under widgetPt still
    void zoomBy(double factor) { zoomAt(factor, QPointF(width() / 2.0, height() / 2.0)); }
    void setSpaceHeld(bool on) { m_spaceHeld = on; }   // Space+drag pans while a tool is active
    QPointF centre() const { return m_center; }
    // Widget <-> 0..1 image coordinates at the current zoom (self-tested for drift).
    QPointF mapToImage(QPointF widgetPt) const { return toNorm(widgetPt); }
    QPointF mapFromImage(QPointF norm) const { return toWidget(norm); }
    QPointF mapToView(QPointF norm) const { return toWidget(norm); }
    bool needsFull() const { return m_full.isValid() && m_img.width() < m_full.width(); }
    QSize imageSize() const { return m_img.size(); }
    QImage shownImage() const { return m_img; }

    // On-image editing. Crop: the shown image is the uncropped (straightened) frame
    // and `rect` is the crop in 0..1. Mask: handles for one local adjustment.
    enum class Tool { None, Crop, Mask, Brush, Heal };
    void setTool(Tool t);
    Tool tool() const { return m_tool; }
    void setCropRect(const QRectF &r) { m_crop = r; update(); }
    // Crop guide overlay: 0 thirds, 1 golden ratio, 2 diagonal, 3 grid. While rotating, the grid is shown.
    void setCropOverlay(int mode) { m_cropOverlay = ((mode % 4) + 4) % 4; update(); }
    int cropOverlay() const { return m_cropOverlay; }
    void setRotating(bool on) { m_rotating = on; update(); }
    void setAspect(double longToShort) { m_aspect = longToShort; }
    void setMask(const Adjust::Mask &m) { m_mask = m; update(); }
    // Brush: cursor radius as a fraction of the short edge; overlay = 0..255 alpha map of the mask.
    void setBrushRadius(double r) { m_brushR = r; update(); }
    void setOverlay(const QImage &alpha) { m_overlay = alpha; update(); }
    // Heal: spots in 0..1 frame coordinates (centre, source, radius fraction), one selected.
    struct SpotView { QPointF c, s; double r; };
    void setSpots(const QVector<SpotView> &spots, int selected) { m_spots = spots; m_spotSel = selected; update(); }
    // Points along a stroke from a to b at most `spacing` apart (excludes a, includes b). Self-tested.
    static QVector<QPointF> strokePoints(QPointF a, QPointF b, double spacing);
    // Pure helpers (self-tested): drag a crop handle (0-7 clockwise from top-left,
    // 8 = move) by a normalised delta, honouring an aspect ratio for an image of `px`.
    // Tilt (degrees, clockwise +) of a drawn line from the nearest horizontal/vertical, in image pixels.
    static double levelDeviation(QPointF a, QPointF b, QSizeF px);
    static QRectF dragCrop(QRectF r, int handle, QPointF delta, double aspect, QSizeF px);
Q_SIGNALS:
    void editBegan();
    void cropEdited(const QRectF &r);
    void maskEdited(const Adjust::Mask &m);
    void straightenLine(double deviationDeg);
    void brushDab(QPointF norm, bool erase);
    void spotPlaced(QPointF centre, QPointF source, bool manualSource);
    void spotSelected(int index);
    void spotSourceMoved(int index, QPointF source);
    void fullResolutionWanted();
    void painted();
protected:
    void paintEvent(QPaintEvent *) override;
    void paintContent();
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    bool event(QEvent *) override;
private:
    QRectF fitRect() const;
    QPointF toNorm(QPointF widgetPt) const;
    QPointF toWidget(QPointF norm) const;
    QVector<QPointF> handles() const;   // widget coords of the current tool's handles
    Tool m_tool = Tool::None;
    QRectF m_crop{0, 0, 1, 1}, m_pressCrop;
    int m_cropOverlay = 0;
    bool m_rotating = false;
    double m_aspect = 0;
    Adjust::Mask m_mask, m_pressMask;
    bool m_leveling = false;
    double m_brushR = 0.04;
    QImage m_overlay;
    QVector<SpotView> m_spots;
    int m_spotSel = -1, m_spotDrag = -1;
    bool m_painting = false, m_erasing = false, m_placing = false;
    QPointF m_lastDab, m_hover{-1, -1}, m_spotStart;
    QPointF m_levelA, m_levelB;
    int m_handle = -1;
    QImage m_img;
    QSize m_full;
    QString m_caption;
    bool m_zoomed = false, m_dragged = false, m_panning = false, m_spaceHeld = false;
    double m_zoom = 1.0;
    QRectF baseFit() const;
    QPointF m_center{.5, .5};   // normalised image coords at view centre
    QPoint m_press;
    QPointF m_pressCenter;
};
