#pragma once
#include "develop.h"
#include "photo.h"
#include <QImage>
#include <QDialog>
#include <QWidget>

class QComboBox;
class QLabel;
class QSlider;

// Survey (N): a burst or a selection side by side, current tile outlined.
class SurveyView : public QWidget {
    Q_OBJECT
public:
    struct Tile { QImage image; Photo photo; };
    explicit SurveyView(QWidget *parent = nullptr);
    void setTiles(const QVector<Tile> &tiles, int current);
Q_SIGNALS:
    void tileClicked(int index);
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
private:
    QRect tileRect(int i) const;
    QVector<Tile> m_tiles;
    int m_current = 0;
};

// Point curve: click to add (max 8), drag to move, right/double-click removes.
class CurveEditor : public QWidget {
    Q_OBJECT
public:
    explicit CurveEditor(QWidget *parent = nullptr);
    void setPoints(const QVector<Adjust::CurvePt> &pts);   // empty = identity
    QVector<Adjust::CurvePt> points() const;                // empty when identity
    // Pure helpers (self-tested).
    static int addPoint(QVector<Adjust::CurvePt> &pts, Adjust::CurvePt p);   // index, -1 if full
    static void movePoint(QVector<Adjust::CurvePt> &pts, int i, Adjust::CurvePt p);
Q_SIGNALS:
    void editStarted();
    void changed();
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
private:
    QRectF area() const;
    QPointF toPx(Adjust::CurvePt p) const;
    Adjust::CurvePt fromPx(QPointF p) const;
    int hit(QPointF px) const;
    QVector<Adjust::CurvePt> m_pts{{0, 0}, {1, 1}};
    int m_drag = -1;
};

// Preset browser: built-in and saved presets with thumbnails; hovering one
// previews it on the current photo. Double-click or Apply applies it.
class PresetBrowser : public QDialog {
    Q_OBJECT
public:
    PresetBrowser(const QImage &base, const Adjust &current, QWidget *parent = nullptr);
    void hoverIndex(int i);
    void selectIndex(int i);              // scripts
Q_SIGNALS:
    void applied(const Preset &p);
private:
    QImage m_base;
    Adjust m_current;
    QVector<Preset> m_list;
    class QListWidget *m_listWidget;
    QLabel *m_preview, *m_name;
};

// Live RGB histogram of the developed photo, with clipping indicators.
class HistogramWidget : public QWidget {
    Q_OBJECT
public:
    explicit HistogramWidget(QWidget *parent = nullptr);
    void setImage(const QImage &img);
    double clipShadows() const { return m_clipLo; }
    double clipHighlights() const { return m_clipHi; }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    int m_bins[3][64] = {};
    double m_clipLo = 0, m_clipHi = 0;
};

// Basic develop sliders + presets, shown beside the loupe.
class DevelopPanel : public QWidget {
    QList<QWidget *> m_advanced;
    Q_OBJECT
public:
    explicit DevelopPanel(QWidget *parent = nullptr);
    void setAdvanced(bool on);            // shows crop %, point curve and other rarely used controls
    void setAdjust(const Adjust &a);      // no signal
    Adjust adjust() const;
    void reloadPresets();
    void reloadLuts();
    void setSkinHueShift(double deg);
    int currentMask() const { return m_maskIndex; }
    void selectMask(int i);
    double aspect() const;                // long:short, 0 = free
    bool cropTool() const;
    void setCropTool(bool on);
    // Brush (applies to the selected brush mask) and spot heal settings.
    struct BrushSettings { double size, feather, flow; bool erase; };
    BrushSettings brush() const;
    bool overlayShown() const;
    void toggleOverlay();
    bool healTool() const;
    void setHealTool(bool on);
    Adjust::Spot spotTemplate() const;    // size, feather, opacity, clone from the panel
    void addAiMask(int kind);             // 1 subject, 2 person, 3 skin, 4 background
    // One-click person flow: finds or adds the AI mask (person, skin or background = inverted person)
    // and sets one effect on it. Returns the mask index (-1 if 16 masks already).
    int personEffect(int ai, bool invert, double LocalAdjust::*field, double value);
    void setDownloadProgress(qint64 got, qint64 total);   // model download bar
Q_SIGNALS:
    void healToolToggled(bool on);
    void overlayToggled(bool on);
    void deleteSpotRequested();
    void clearSpotsRequested();
    void cropToolToggled(bool on);
    void aspectChanged(double ratio);
    void autoWhiteBalanceRequested();
    void autoToneRequested();
    void maskSelected(int index);         // -1 = none
    void editStarted();                   // slider pressed: one undo step per drag
    void adjustChanged(const Adjust &a);
    void presetChosen(const Preset &p);
    void presetAmountChanged(int pct);
    void importPresetRequested();
    void importCubeLutRequested();
    void browsePresetsRequested();
    void syncRequested();
    void cropAction(int action);          // 0 rotate left, 1 rotate right, 2 flip horizontal, 3 flip vertical, 4 swap orientation
    void straightenDragged(bool active);  // straighten slider held: show the grid
    void savePresetRequested();
    void pickToolRequested(int mode);     // 0 off, 2 targeted-adjust drag
public:
    void addGradient(int type);           // 1 radial, 2 linear (M / Shift+M)
    void setPickTool(int mode);
    void targetedAdjust(int band, double delta);   // targeted-adjust drag: moves luminance of the band
private:
    struct Row { QSlider *slider; QLabel *value; double scale; };
    void refreshMasks();
    void emitChange();
    QVector<Row> m_rows;
    Adjust m_extra;                       // points + masks (not slider-backed)
    CurveEditor *m_curve;
    QComboBox *m_maskBox, *m_aspectBox;
    class QPushButton *m_cropBtn;
    class QCheckBox *m_invert, *m_erase, *m_autoMask, *m_overlay;
    class QPushButton *m_healBtn;
    QComboBox *m_healMode;
    QSlider *m_brushSize, *m_brushFeather, *m_brushFlow, *m_healSize, *m_healFeather, *m_healOpacity;
    QVector<Row> m_maskRows;
    class QProgressBar *m_dlBar = nullptr;
    bool ensurePersonModel();
    int m_maskIndex = -1;
    QComboBox *m_presets;
    QSlider *m_presetAmount = nullptr;
    QLabel *m_presetAmountLabel = nullptr;
    QComboBox *m_luts = nullptr;
    QSlider *m_lutAmount = nullptr;
    QLabel *m_lutAmountLabel = nullptr;
    QLabel *m_lutInfo = nullptr;
    QLabel *m_skinHueWarn = nullptr;
public:
    void setPresetAmount(int pct);
    HistogramWidget *histogram() const { return m_hist; }
    void setCropReadout(const QString &text, bool warn);   // output pixel size under the crop tools
    void setAspectIndex(int i);
    int aspectIndex() const;
    double customRatio() const { return m_customRatio; }
    void setCustomRatio(double r) { m_customRatio = r; }
    void cycleAspectOrientation();   // swaps the chosen aspect between portrait and landscape
    bool aspectPortrait() const { return m_portrait; }
private:
    void refreshColour();
    QComboBox *m_hslBand = nullptr, *m_cgRange = nullptr, *m_maskBand = nullptr;
    QSlider *m_hsl[3] = {}, *m_cg[5] = {}, *m_maskHsl[3] = {};
    class QCheckBox *m_bw = nullptr;
    QPushButton *m_tat = nullptr;
    QPushButton *m_wbPick = nullptr;
    QSlider *m_lensBlur = nullptr, *m_lensBokeh = nullptr;
    QLabel *m_lensBlurVal = nullptr, *m_lensBokehVal = nullptr, *m_lensFocusInfo = nullptr;
    QPushButton *m_lensFocusPick = nullptr, *m_lensFocusAuto = nullptr;
    QVector<Preset> m_presetList;
    bool m_quiet = false;
    HistogramWidget *m_hist = nullptr;
    QLabel *m_cropInfo = nullptr;
    double m_customRatio = 1.5;
    bool m_portrait = false;
    QVector<double> m_aspectRatios;
};
