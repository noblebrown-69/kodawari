#include "panels.h"
#include <QHash>
#include <QMessageBox>
#include <QProgressBar>
#include <QFrame>
#include <QScrollArea>
#include <QScrollBar>
#include "photomodel.h"
#include "theme.h"
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QTimer>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QDialogButtonBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QMenu>
#include <QSlider>
#include "aimask.h"
#include <QVBoxLayout>
#include <cmath>

SurveyView::SurveyView(QWidget *parent) : QWidget(parent) { setFocusPolicy(Qt::NoFocus); }

void SurveyView::setTiles(const QVector<Tile> &tiles, int current) {
    m_tiles = tiles;
    m_current = current;
    update();
}

QRect SurveyView::tileRect(int i) const {
    const int n = int(m_tiles.size());
    if (n == 0) return {};
    // Pick the column count that makes tiles largest for 3:2 frames.
    int bestCols = 1;
    double best = 0;
    for (int cols = 1; cols <= n; ++cols) {
        const int rows = (n + cols - 1) / cols;
        const double w = double(width()) / cols, h = double(height()) / rows;
        const double s = std::min(w / 1.5, h);
        if (s > best) { best = s; bestCols = cols; }
    }
    const int rows = (n + bestCols - 1) / bestCols;
    const int w = width() / bestCols, h = height() / rows;
    return QRect((i % bestCols) * w, (i / bestCols) * h, w, h).adjusted(6, 6, -6, -6);
}

void SurveyView::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), theme::kBg);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < m_tiles.size(); ++i) {
        const QRect r = tileRect(i);
        const Tile &t = m_tiles[i];
        p.fillRect(r, theme::kPanel);
        const QRect inner = r.adjusted(4, 4, -4, -24);
        if (!t.image.isNull()) {
            const QSize s = t.image.size().scaled(inner.size(), Qt::KeepAspectRatio);
            p.setOpacity(t.photo.flag == Flag::Reject ? 0.3 : 1.0);
            p.drawImage(QRect(inner.center() - QPoint(s.width() / 2, s.height() / 2), s), t.image);
            p.setOpacity(1);
        }
        if (i == m_current) { p.setPen(QPen(theme::kCyan, 3)); p.drawRect(r); }
        QString info = QFileInfo(t.photo.path).fileName();
        if (t.photo.flag == Flag::Pick) info += QStringLiteral("  PICK");
        if (t.photo.flag == Flag::Reject) info += QStringLiteral("  REJECT");
        if (t.photo.rating) info += "  " + QString(t.photo.rating, QChar(0x2605));
        p.setPen(t.photo.flag == Flag::Pick ? theme::kCyan : t.photo.flag == Flag::Reject ? theme::kMagenta : theme::kText);
        p.drawText(r.adjusted(8, 0, -8, -4), Qt::AlignLeft | Qt::AlignBottom, info);
        if (t.photo.label) {
            p.fillRect(QRect(r.right() - 18, r.bottom() - 18, 12, 12), labelColor(t.photo.label));
        }
    }
}

void SurveyView::mousePressEvent(QMouseEvent *e) {
    for (int i = 0; i < m_tiles.size(); ++i)
        if (tileRect(i).contains(e->pos())) { Q_EMIT tileClicked(i); return; }
}

// --- Curve editor -------------------------------------------------------------

CurveEditor::CurveEditor(QWidget *parent) : QWidget(parent) {
    setFixedHeight(190);
    setFocusPolicy(Qt::NoFocus);
    setToolTip(QStringLiteral("Click to add a point (up to 8), drag to move, double-click or right-click to remove"));
}

void CurveEditor::setPoints(const QVector<Adjust::CurvePt> &pts) {
    m_pts = pts.size() >= 2 ? pts : QVector<Adjust::CurvePt>{{0, 0}, {1, 1}};
    update();
}

QVector<Adjust::CurvePt> CurveEditor::points() const {
    if (m_pts.size() == 2 && m_pts[0].x == 0 && m_pts[0].y == 0 && m_pts[1].x == 1 && m_pts[1].y == 1) return {};
    return m_pts;
}

int CurveEditor::addPoint(QVector<Adjust::CurvePt> &pts, Adjust::CurvePt p) {
    if (pts.size() >= 8) return -1;
    p.x = std::clamp(p.x, 0.0, 1.0); p.y = std::clamp(p.y, 0.0, 1.0);
    int i = 0;
    while (i < pts.size() && pts[i].x < p.x) ++i;
    if ((i > 0 && p.x - pts[i - 1].x < 0.02) || (i < pts.size() && pts[i].x - p.x < 0.02)) return -1;
    pts.insert(i, p);
    return i;
}

void CurveEditor::movePoint(QVector<Adjust::CurvePt> &pts, int i, Adjust::CurvePt p) {
    if (i < 0 || i >= pts.size()) return;
    const int n = int(pts.size());
    double lo = i == 0 ? 0 : pts[i - 1].x + 0.02, hi = i == n - 1 ? 1 : pts[i + 1].x - 0.02;
    if (i == 0) hi = std::min(hi, 0.0 + (n > 1 ? pts[1].x - 0.02 : 1.0));
    if (i == n - 1) lo = std::max(lo, n > 1 ? pts[n - 2].x + 0.02 : 0.0);
    pts[i].x = std::clamp(p.x, std::min(lo, hi), std::max(lo, hi));
    pts[i].y = std::clamp(p.y, 0.0, 1.0);
}

QRectF CurveEditor::area() const { return QRectF(6, 6, width() - 12, height() - 12); }
QPointF CurveEditor::toPx(Adjust::CurvePt p) const { const QRectF a = area(); return {a.left() + p.x * a.width(), a.bottom() - p.y * a.height()}; }
Adjust::CurvePt CurveEditor::fromPx(QPointF p) const { const QRectF a = area(); return {(p.x() - a.left()) / a.width(), (a.bottom() - p.y()) / a.height()}; }
int CurveEditor::hit(QPointF px) const {
    for (int i = 0; i < m_pts.size(); ++i) if (QLineF(toPx(m_pts[i]), px).length() < 9) return i;
    return -1;
}

void CurveEditor::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF a = area();
    p.fillRect(a, theme::kPanel);
    p.setPen(QPen(QColor(255, 255, 255, 30), 1));
    for (int i = 1; i < 4; ++i) {
        p.drawLine(QPointF(a.left() + a.width() * i / 4, a.top()), QPointF(a.left() + a.width() * i / 4, a.bottom()));
        p.drawLine(QPointF(a.left(), a.top() + a.height() * i / 4), QPointF(a.right(), a.top() + a.height() * i / 4));
    }
    p.drawLine(a.bottomLeft(), a.topRight());
    QPainterPath path;
    for (int i = 0; i <= 128; ++i) {
        const double x = i / 128.0;
        const QPointF pt = toPx({x, evalPointCurve(m_pts, x)});
        if (i == 0) path.moveTo(pt); else path.lineTo(pt);
    }
    p.setPen(QPen(theme::kCyan, 2));
    p.drawPath(path);
    p.setPen(QPen(Qt::black, 1));
    p.setBrush(Qt::white);
    for (const auto &pt : m_pts) p.drawEllipse(toPx(pt), 4.5, 4.5);
}

void CurveEditor::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::RightButton) { mouseDoubleClickEvent(e); return; }
    m_drag = hit(e->position());
    Q_EMIT editStarted();
    if (m_drag < 0) m_drag = addPoint(m_pts, fromPx(e->position()));
    if (m_drag >= 0) { update(); Q_EMIT changed(); }
}

void CurveEditor::mouseMoveEvent(QMouseEvent *e) {
    if (m_drag < 0 || !(e->buttons() & Qt::LeftButton)) return;
    movePoint(m_pts, m_drag, fromPx(e->position()));
    update();
    Q_EMIT changed();
}

void CurveEditor::mouseReleaseEvent(QMouseEvent *) { m_drag = -1; }

void CurveEditor::mouseDoubleClickEvent(QMouseEvent *e) {
    const int i = hit(e->position());
    if (i <= 0 || i >= m_pts.size() - 1) return;   // the end points stay
    Q_EMIT editStarted();
    m_pts.remove(i);
    m_drag = -1;
    update();
    Q_EMIT changed();
}

// --- Preset browser -----------------------------------------------------------

namespace {
// Presets keep the photo's own crop/straighten.
Adjust withPreset(const Adjust &current, const Preset &preset) {
    return syncAdjust(current, preset.adjust, preset.groups & ~SyncCrop);
}
}

PresetBrowser::PresetBrowser(const QImage &base, const Adjust &current, QWidget *parent)
    : QDialog(parent), m_current(current) {
    setWindowTitle(QStringLiteral("Presets"));
    m_base = base.isNull() ? base : base.scaled(720, 720, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    auto *h = new QHBoxLayout(this);
    m_listWidget = new QListWidget;
    m_listWidget->setMouseTracking(true);
    m_listWidget->setIconSize(QSize(72, 72));
    m_listWidget->setFixedWidth(260);
    h->addWidget(m_listWidget);
    auto *right = new QVBoxLayout;
    m_name = new QLabel;
    m_name->setStyleSheet(QStringLiteral("color:#ff2bd6; font-weight:600;"));
    m_preview = new QLabel;
    m_preview->setFixedSize(720, 540);
    m_preview->setAlignment(Qt::AlignCenter);
    right->addWidget(m_name);
    right->addWidget(m_preview, 1);
    auto *bb = new QDialogButtonBox;
    QPushButton *apply = bb->addButton(QStringLiteral("Apply"), QDialogButtonBox::AcceptRole);
    bb->addButton(QDialogButtonBox::Close);
    right->addWidget(bb);
    h->addLayout(right);

    const QImage thumbSrc = m_base.isNull() ? m_base : m_base.scaled(72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    auto addSection = [this](const QString &t) {
        auto *it = new QListWidgetItem(t);
        it->setFlags(Qt::NoItemFlags);
        it->setForeground(QColor(0x8a, 0x8c, 0xff));
        m_listWidget->addItem(it);
        m_list.push_back({});   // keeps list rows and presets aligned
    };
    auto addPreset = [this, &thumbSrc](const Preset &p) {
        auto *it = new QListWidgetItem(p.name);
        if (!thumbSrc.isNull()) it->setIcon(QPixmap::fromImage(applyAdjust(thumbSrc, withPreset(m_current, p))));
        m_listWidget->addItem(it);
        m_list.push_back(p);
    };
    addSection(QStringLiteral("BUILT IN"));
    for (const Preset &p : builtinPresets()) addPreset(p);
    const QVector<Preset> mine = loadPresets();
    if (!mine.isEmpty()) addSection(QStringLiteral("YOURS"));
    for (const Preset &p : mine) addPreset(p);

    connect(m_listWidget, &QListWidget::itemEntered, this, [this](QListWidgetItem *it) { hoverIndex(m_listWidget->row(it)); });
    connect(m_listWidget, &QListWidget::currentRowChanged, this, &PresetBrowser::hoverIndex);
    auto applyCurrent = [this] {
        const int r = m_listWidget->currentRow();
        if (r >= 0 && r < m_list.size() && !m_list[r].name.isEmpty()) Q_EMIT applied(m_list[r]);
    };
    connect(m_listWidget, &QListWidget::itemDoubleClicked, this, applyCurrent);
    connect(apply, &QPushButton::clicked, this, applyCurrent);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    hoverIndex(-1);
}

void PresetBrowser::selectIndex(int i) { m_listWidget->setCurrentRow(i); hoverIndex(i); }

void PresetBrowser::hoverIndex(int i) {
    const bool valid = i >= 0 && i < m_list.size() && !m_list[i].name.isEmpty();
    m_name->setText(valid ? m_list[i].name : QStringLiteral("Current settings (hover a preset to preview)"));
    if (m_base.isNull()) { m_preview->setText(QStringLiteral("No preview")); return; }
    const QImage img = applyAdjust(m_base, valid ? withPreset(m_current, m_list[i]) : m_current);
    m_preview->setPixmap(QPixmap::fromImage(img).scaled(m_preview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

// --- Develop panel ------------------------------------------------------------

namespace {
struct SliderDef { const char *section; const char *label; double &(*ref)(Adjust &); double scale; int lo, hi; };
#define KREF(expr) [](Adjust &a) -> double & { return a.expr; }
const SliderDef kSliders[] = {
    {"LIGHT", "Exposure", KREF(local.exposure), 100, -500, 500}, {nullptr, "Contrast", KREF(local.contrast), 1, -100, 100},
    {nullptr, "Highlights", KREF(local.highlights), 1, -100, 100}, {nullptr, "Shadows", KREF(local.shadows), 1, -100, 100},
    {nullptr, "Whites level", KREF(local.whites), 1, -100, 100}, {nullptr, "Blacks level", KREF(local.blacks), 1, -100, 100},
    {"TONE CURVE", "Blacks", KREF(curve[0]), 1, -50, 50}, {nullptr, "Darks", KREF(curve[1]), 1, -50, 50},
    {nullptr, "Mids", KREF(curve[2]), 1, -50, 50}, {nullptr, "Lights", KREF(curve[3]), 1, -50, 50},
    {nullptr, "Whites", KREF(curve[4]), 1, -50, 50},
    {"COLOUR", "Warmth", KREF(local.warmth), 1, -100, 100}, {nullptr, "Tint", KREF(local.tint), 1, -100, 100},
    {nullptr, "Vibrance", KREF(local.vibrance), 1, -100, 100}, {nullptr, "Saturation", KREF(local.saturation), 1, -100, 100},
    {nullptr, "Skin saturation", KREF(local.skinSat), 1, -100, 100}, {nullptr, "Skin brightness", KREF(local.skinLum), 1, -100, 100},
    {"PRESENCE", "Clarity", KREF(local.clarity), 1, -100, 100}, {nullptr, "Texture", KREF(local.texture), 1, -100, 100},
    {nullptr, "Dehaze", KREF(local.dehaze), 1, -100, 100},
    {nullptr, "Skin smoothing", KREF(local.smooth), 1, 0, 100},
    {nullptr, "Body smoothing", KREF(local.bodySmooth), 1, 0, 100},
    {"EFFECTS · VIGNETTE", "Vignette", KREF(vignette), 1, -100, 100},
    {nullptr, "Midpoint", KREF(vigMid), 1, 0, 100}, {nullptr, "Roundness", KREF(vigRound), 1, -100, 100},
    {nullptr, "Feather", KREF(vigFeather), 1, 0, 100}, {nullptr, "Highlight priority", KREF(vigHilite), 1, 0, 100},
    {"EFFECTS · GRAIN", "Grain", KREF(grain), 1, 0, 100}, {nullptr, "Grain size", KREF(grainSize), 1, 0, 100},
    {nullptr, "Roughness", KREF(grainRough), 1, 0, 100},
    {"EFFECTS · SPLIT TONE", "Shadow tone", KREF(splitSh), 1, -100, 100}, {nullptr, "Shadow hue", KREF(splitShHue), 1, -1, 360},
    {nullptr, "Highlight tone", KREF(splitHi), 1, -100, 100}, {nullptr, "Highlight hue", KREF(splitHiHue), 1, -1, 360},
    {nullptr, "Balance", KREF(splitBal), 1, -100, 100},
    {"CROP", "Straighten °", KREF(angle), 100, -4500, 4500}, {nullptr, "Crop left %", KREF(cropL), 1, 0, 45},
    {nullptr, "Crop top %", KREF(cropT), 1, 0, 45}, {nullptr, "Crop right %", KREF(cropR), 1, 0, 45},
    {nullptr, "Crop bottom %", KREF(cropB), 1, 0, 45}};
#undef KREF

// One plain sentence per control, shown as its tooltip.
QString plainTip(const QString &label) {
    static const QHash<QString, QString> tips = {
        {"Exposure", "Overall brightness, in camera stops."},
        {"Contrast", "Difference between the dark and bright parts."},
        {"Highlights", "Bring back (or brighten) the brightest areas, like sky and skin shine."},
        {"Shadows", "Lift (or deepen) the darkest areas without touching the rest."},
        {"Blacks", "How deep the darkest tones go."}, {"Darks", "Darker mid-tones."},
        {"Mids", "Middle tones."}, {"Lights", "Brighter mid-tones."}, {"Whites", "How bright the brightest tones go."},
        {"Warmth", "Cooler (blue) to warmer (yellow) colour."}, {"Tint", "Green to magenta colour."},
        {"Vibrance", "Boosts dull colours more than strong ones; gentle on skin."},
        {"Saturation", "Strength of every colour equally."},
        {"Skin saturation", "Colour strength of skin tones only."}, {"Skin brightness", "Brightness of skin tones only."},
        {"Clarity", "Local contrast in mid-tones: punchier (+) or softer (-)."},
        {"Texture", "Fine detail such as skin pores and fabric: crisper (+) or smoother (-)."},
        {"Skin smoothing", "Evens out skin while keeping pores; applies to skin tones only."},
        {"Straighten °", "Rotate to level the horizon."},
        {"Whites level", "The very brightest tones: lift or pull back the white point."},
        {"Blacks level", "The very darkest tones: deepen or lift the black point."},
        {"Dehaze", "Cuts haze and glare (+) or adds a soft haze (-)."},
        {"Vignette", "Darkens (+) or lightens (-) the edges of the cropped photo."},
        {"Midpoint", "How far from the centre the vignette starts."},
        {"Roundness", "Round (+) or more rectangular (-) vignette shape."},
        {"Feather", "How softly the vignette fades in."},
        {"Highlight priority", "Keeps bright areas near the edges from turning grey."},
        {"Grain", "Film-like grain, added to brightness only."},
        {"Grain size", "Size of the grain particles."},
        {"Roughness", "Smooth, even grain (-) or coarse, clumpy grain (+)."},
        {"Shadow tone", "Strength of the colour tint in the shadows."},
        {"Shadow hue", "Colour tinted into the shadows. -1 keeps the classic warm/cool tint."},
        {"Highlight tone", "Strength of the colour tint in the highlights."},
        {"Highlight hue", "Colour tinted into the highlights. -1 keeps the classic warm/cool tint."},
        {"Balance", "Shifts the split tone toward the shadows (-) or highlights (+)."},
    };
    return tips.value(label);
}
}

DevelopPanel::DevelopPanel(QWidget *parent) : QWidget(parent) {
    setFixedWidth(370);
    setFocusPolicy(Qt::NoFocus);
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(12, 10, 12, 10);
    auto *title = new QLabel(QStringLiteral("DEVELOP"));
    title->setStyleSheet(QStringLiteral("color:#ff2bd6; font-weight:600; letter-spacing:2px;"));
    v->addWidget(title);
    m_hist = new HistogramWidget;
    v->addWidget(m_hist);

    m_presets = new QComboBox;
    m_presets->setFocusPolicy(Qt::NoFocus);
    v->addWidget(m_presets);
    connect(m_presets, &QComboBox::activated, this, [this](int i) {
        if (i > 0 && i <= m_presetList.size()) Q_EMIT presetChosen(m_presetList[i - 1]);
        m_presets->setCurrentIndex(0);
    });
    {
        auto *row = new QHBoxLayout;
        m_presetAmountLabel = new QLabel(QStringLiteral("Preset amount 100%"));
        m_presetAmount = new QSlider(Qt::Horizontal);
        m_presetAmount->setRange(0, 150);
        m_presetAmount->setValue(100);
        m_presetAmount->setFocusPolicy(Qt::NoFocus);
        m_presetAmount->setEnabled(false);
        const QString tip = QStringLiteral("How strong the last preset is: 0% = off, 100% = as designed, 150% = stronger. Hold \\ to compare with the original.");
        m_presetAmount->setToolTip(tip); m_presetAmountLabel->setToolTip(tip);
        row->addWidget(m_presetAmountLabel); row->addWidget(m_presetAmount, 1);
        v->addLayout(row);
        connect(m_presetAmount, &QSlider::valueChanged, this, [this](int pct) {
            m_presetAmountLabel->setText(QStringLiteral("Preset amount %1%").arg(pct));
        });
        connect(m_presetAmount, &QSlider::sliderReleased, this, [this] { Q_EMIT presetAmountChanged(m_presetAmount->value()); });
        connect(m_presetAmount, &QSlider::actionTriggered, this, [this](int act) {
            if (act != QAbstractSlider::SliderMove) QTimer::singleShot(0, this, [this] { Q_EMIT presetAmountChanged(m_presetAmount->value()); });
        });
    }
    {
        auto *lrow = new QHBoxLayout;
        m_luts = new QComboBox;
        m_luts->setFocusPolicy(Qt::NoFocus);
        m_luts->setToolTip(QStringLiteral("Apply an imported .cube 1D/3D LUT. Stored non-destructively with its SHA-256 source fingerprint."));
        QPushButton *impLut = new QPushButton(QStringLiteral("Import .cube…"));
        impLut->setFocusPolicy(Qt::NoFocus);
        impLut->setToolTip(QStringLiteral("Import a .cube LUT file into Kodawari's LUT library"));
        lrow->addWidget(m_luts, 1);
        lrow->addWidget(impLut);
        v->addLayout(lrow);
        connect(impLut, &QPushButton::clicked, this, &DevelopPanel::importCubeLutRequested);
        connect(m_luts, &QComboBox::activated, this, [this](int i) {
            if (m_quiet) return;
            Q_EMIT editStarted();
            if (i <= 0) {
                m_extra.lut.clear();
                m_extra.lutHash.clear();
                m_extra.lutAmount = 100;
            } else {
                const QString name = m_luts->itemData(i).toString();
                m_extra.lut = name;
                const CubeLut cl = loadCubeLut(name);
                m_extra.lutHash = cl.sha256;
                m_extra.lutAmount = m_lutAmount ? m_lutAmount->value() : 100;
            }
            refreshColour();
            emitChange();
        });

        auto *arow = new QHBoxLayout;
        m_lutAmountLabel = new QLabel(QStringLiteral("LUT amount 100%"));
        m_lutAmount = new QSlider(Qt::Horizontal);
        m_lutAmount->setRange(0, 100);
        m_lutAmount->setValue(100);
        m_lutAmount->setFocusPolicy(Qt::NoFocus);
        m_lutAmount->setEnabled(false);
        m_lutAmount->setToolTip(QStringLiteral("Strength of the active .cube LUT (0% = off, 100% = full LUT)"));
        arow->addWidget(m_lutAmountLabel);
        arow->addWidget(m_lutAmount, 1);
        v->addLayout(arow);
        connect(m_lutAmount, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(m_lutAmount, &QSlider::valueChanged, this, [this](int pct) {
            m_lutAmountLabel->setText(QStringLiteral("LUT amount %1%").arg(pct));
            if (m_quiet) return;
            if (!m_lutAmount->isSliderDown()) Q_EMIT editStarted();
            m_extra.lutAmount = pct;
            emitChange();
        });

        m_lutInfo = new QLabel;
        m_lutInfo->setStyleSheet(QStringLiteral("color:#8b8fa8; font-size:8pt;"));
        m_lutInfo->setWordWrap(true);
        m_lutInfo->setVisible(false);
        v->addWidget(m_lutInfo);

        m_skinHueWarn = new QLabel;
        m_skinHueWarn->setStyleSheet(QStringLiteral("color:#ffb020; font-weight:600; font-size:8.5pt;"));
        m_skinHueWarn->setWordWrap(true);
        m_skinHueWarn->setVisible(false);
        v->addWidget(m_skinHueWarn);
    }


    auto *tools = new QGridLayout;
    auto mkBtn = [](const QString &t, const QString &tip) { auto *b = new QPushButton(t); b->setFocusPolicy(Qt::NoFocus); b->setToolTip(tip); return b; };
    m_cropBtn = mkBtn(QStringLiteral("Crop"), QStringLiteral("On-image crop with handles (R; Enter or R again to finish)"));
    m_cropBtn->setCheckable(true);
    m_aspectBox = new QComboBox;
    m_aspectBox->setFocusPolicy(Qt::NoFocus);
    m_aspectBox->addItems({QStringLiteral("Free"), QStringLiteral("Original"), QStringLiteral("1:1"), QStringLiteral("4:5"), QStringLiteral("2:3"),
                           QStringLiteral("9:16"), QStringLiteral("3:2"), QStringLiteral("16:9"), QStringLiteral("Custom…")});
    m_aspectBox->setToolTip(QStringLiteral("Crop aspect ratio. X swaps portrait and landscape while cropping."));
    m_aspectRatios = {0, -1, 1, 1.25, 1.5, 16.0 / 9, 1.5, 16.0 / 9, 0};
    QPushButton *awb = mkBtn(QStringLiteral("Auto WB"), QStringLiteral("Neutral white balance from near-grey tones")),
                *atone = mkBtn(QStringLiteral("Auto tone"), QStringLiteral("Starting exposure, highlights, shadows and contrast"));
    tools->addWidget(m_cropBtn, 0, 0);
    tools->addWidget(m_aspectBox, 0, 1);
    m_wbPick = mkBtn(QStringLiteral("WB picker"), QStringLiteral("White-balance eyedropper: click a neutral spot (grey card or white) on the photo"));
    m_wbPick->setCheckable(true);
    connect(m_wbPick, &QPushButton::toggled, this, [this](bool on) { Q_EMIT pickToolRequested(on ? 1 : 0); });
    tools->addWidget(awb, 1, 0);
    tools->addWidget(atone, 1, 1);
    v->addLayout(tools);
    connect(m_cropBtn, &QPushButton::toggled, this, &DevelopPanel::cropToolToggled);
    connect(m_aspectBox, &QComboBox::currentIndexChanged, this, [this] { Q_EMIT aspectChanged(aspect()); });
    {
        auto *cr = new QGridLayout;
        cr->setSpacing(4);
        auto mk2 = [](const QString &t, const QString &tip) { auto *b = new QPushButton(t); b->setFocusPolicy(Qt::NoFocus); b->setToolTip(tip); return b; };
        QPushButton *rl = mk2(QStringLiteral("Rotate left"), QStringLiteral("Rotate 90° counter-clockwise")),
                    *rr = mk2(QStringLiteral("Rotate right"), QStringLiteral("Rotate 90° clockwise")),
                    *fh = mk2(QStringLiteral("Flip H"), QStringLiteral("Mirror left to right")),
                    *fv = mk2(QStringLiteral("Flip V"), QStringLiteral("Mirror top to bottom")),
                    *sw = mk2(QStringLiteral("Swap X"), QStringLiteral("Swap portrait and landscape (X while cropping)"));
        {
            int k = 0;
            for (QPushButton *b : {rl, rr, sw, fh, fv}) {
                b->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
                cr->addWidget(b, k / 3, k % 3);
                ++k;
            }
            for (int c = 0; c < 3; ++c) cr->setColumnStretch(c, 1);
            m_wbPick->setObjectName(QStringLiteral("wbPicker"));
            cr->addWidget(m_wbPick, 1, 2);   // the free cell beside Flip H and Flip V
        }
        v->addLayout(cr);
        connect(rl, &QPushButton::clicked, this, [this] { Q_EMIT cropAction(0); });
        connect(rr, &QPushButton::clicked, this, [this] { Q_EMIT cropAction(1); });
        connect(fh, &QPushButton::clicked, this, [this] { Q_EMIT cropAction(2); });
        connect(fv, &QPushButton::clicked, this, [this] { Q_EMIT cropAction(3); });
        connect(sw, &QPushButton::clicked, this, [this] { Q_EMIT cropAction(4); });
        m_cropInfo = new QLabel(QStringLiteral("Output: —"));
        m_cropInfo->setWordWrap(true);
        m_cropInfo->setToolTip(QStringLiteral("Size of the exported photo in pixels after crop, straighten and rotate"));
        v->addWidget(m_cropInfo);
    }
    connect(awb, &QPushButton::clicked, this, &DevelopPanel::autoWhiteBalanceRequested);
    connect(atone, &QPushButton::clicked, this, &DevelopPanel::autoToneRequested);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setObjectName(QStringLiteral("developScroll"));
    auto *sections = new QComboBox;
    sections->setObjectName(QStringLiteral("developSections"));
    sections->setFocusPolicy(Qt::NoFocus);
    sections->addItem(QStringLiteral("Go to section… (scroll for more)"));
    sections->setToolTip(QStringLiteral("Jump to a section of the develop controls, such as Effects or Crop. You can also scroll the controls."));
    v->addWidget(sections);
    auto *inner = new QWidget;
    auto *grid = new QGridLayout(inner);
    grid->setContentsMargins(0, 0, 8, 0);
    grid->setVerticalSpacing(3);
    int r = 0;
    {   // PERSON: one-click subject mask and the effects people reach for first
        auto *sec = new QLabel(QStringLiteral("PERSON (mask the model, then pick an effect)"));
        sec->setStyleSheet(QStringLiteral("color:#8a8cff; font-size:8pt; letter-spacing:1px; margin-top:2px;"));
        grid->addWidget(sec, r++, 0, 1, 2);
        QPushButton *person = mkBtn(QStringLiteral("Select Person"),
            aimask::available() ? QStringLiteral("Find the person in the photo and make a soft-edged mask (local model, %1 MB once)").arg(aimask::modelSizeMB(2))
                                : QStringLiteral("Needs ONNX Runtime, which this build does not include"));
        person->setStyleSheet(QStringLiteral("QPushButton{background:#ff2bd6;color:black;font-weight:600;padding:6px;}"));
        person->setEnabled(aimask::available());
        grid->addWidget(person, r++, 0, 1, 2);
        auto *srow = new QHBoxLayout;
        QPushButton *skin = mkBtn(QStringLiteral("Select Skin"), QStringLiteral("Mask only the skin of the person (not hair, eyes, lips or clothing)")),
                    *bg = mkBtn(QStringLiteral("Select Background"), QStringLiteral("Mask everything except the person"));
        skin->setEnabled(aimask::available()); bg->setEnabled(aimask::available());
        srow->addWidget(skin); srow->addWidget(bg);
        grid->addLayout(srow, r++, 0, 1, 2);
        m_dlBar = new QProgressBar;
        m_dlBar->setFormat(QStringLiteral("Downloading person model… %p%"));
        m_dlBar->hide();
        grid->addWidget(m_dlBar, r++, 0, 1, 2);
        auto *erow = new QHBoxLayout;
        auto *erow2 = new QHBoxLayout;
        QPushButton *eSmooth = mkBtn(QStringLiteral("Smooth skin"), QStringLiteral("Even out skin inside the mask; pores and texture stay")),
                    *eBright = mkBtn(QStringLiteral("Brighten"), QStringLiteral("Lift the person a little")),
                    *eWarm = mkBtn(QStringLiteral("Warm"), QStringLiteral("Warmer skin tones on the person only")),
                    *eSharp = mkBtn(QStringLiteral("Sharpen"), QStringLiteral("Crisper detail on the person only")),
                    *eBlur = mkBtn(QStringLiteral("Blur background"), QStringLiteral("Soften everything behind the person"));
        for (QPushButton *b : {eSmooth, eBright, eWarm}) { b->setEnabled(aimask::available()); erow->addWidget(b); }
        for (QPushButton *b : {eSharp, eBlur}) { b->setEnabled(aimask::available()); erow2->addWidget(b); }
        grid->addLayout(erow, r++, 0, 1, 2);
        grid->addLayout(erow2, r++, 0, 1, 2);
        auto *rrow = new QHBoxLayout;
        QPushButton *rAdd = mkBtn(QStringLiteral("Refine +"), QStringLiteral("Paint on the photo to add to the selected mask")),
                    *rSub = mkBtn(QStringLiteral("Refine −"), QStringLiteral("Paint on the photo to remove from the selected mask")),
                    *rShow = mkBtn(QStringLiteral("Show mask"), QStringLiteral("Red tint over the masked area (O)"));
        rShow->setCheckable(true);
        rrow->addWidget(rAdd); rrow->addWidget(rSub); rrow->addWidget(rShow);
        grid->addLayout(rrow, r++, 0, 1, 2);
        connect(person, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(2, false, nullptr, 0); });
        connect(skin, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(3, false, nullptr, 0); });
        connect(bg, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(2, true, nullptr, 0); });
        connect(eSmooth, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(3, false, &LocalAdjust::smooth, 60); });
        connect(eBright, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(2, false, &LocalAdjust::exposure, 0.35); });
        connect(eWarm, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(2, false, &LocalAdjust::warmth, 20); });
        connect(eSharp, &QPushButton::clicked, this, [this] { if (ensurePersonModel()) personEffect(2, false, &LocalAdjust::sharpen, 40); });
        connect(eBlur, &QPushButton::clicked, this, [this] {
            Q_EMIT editStarted();
            m_extra.lensBlur = 35;
            m_extra.lensFocus = -1; m_extra.lensFocusX = -1; m_extra.lensFocusY = -1;
            refreshColour();
            emitChange();
        });
        connect(rAdd, &QPushButton::clicked, this, [this, rShow] { m_erase->setChecked(false); if (!m_overlay->isChecked()) { rShow->setChecked(true); toggleOverlay(); } });
        connect(rSub, &QPushButton::clicked, this, [this, rShow] { m_erase->setChecked(true); if (!m_overlay->isChecked()) { rShow->setChecked(true); toggleOverlay(); } });
        connect(rShow, &QPushButton::clicked, this, [this, rShow](bool on) { if (on != m_overlay->isChecked()) toggleOverlay(); rShow->setChecked(m_overlay->isChecked()); });
    }
    for (const SliderDef &d : kSliders) {
        if (d.section) {
            auto *sec = new QLabel(QString::fromUtf8(d.section));
            sec->setStyleSheet(QStringLiteral("color:#8a8cff; font-size:8pt; letter-spacing:1px; margin-top:6px;"));
            sec->setProperty("developSection", true);
            grid->addWidget(sec, r++, 0, 1, 2);
        }
        auto *name = new QLabel(QString::fromUtf8(d.label));
        name->setToolTip(plainTip(name->text()));
        auto *val = new QLabel(QStringLiteral("0"));
        val->setAlignment(Qt::AlignRight);
        val->setMinimumWidth(44);
        auto *s = new QSlider(Qt::Horizontal);
        s->setFocusPolicy(Qt::NoFocus);
        s->setRange(d.lo, d.hi);
        grid->addWidget(name, r, 0);
        grid->addWidget(val, r, 1);
        grid->addWidget(s, r + 1, 0, 1, 2);
        s->setToolTip(name->toolTip());
        if (QByteArray(d.label).startsWith("Crop ")) m_advanced << name << val << s;
        r += 2;
        const int idx = int(m_rows.size());
        m_rows.push_back({s, val, d.scale});
        connect(s, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        if (QByteArray(d.label) == "Straighten °") {
            connect(s, &QSlider::sliderPressed, this, [this] { Q_EMIT straightenDragged(true); });
            connect(s, &QSlider::sliderReleased, this, [this] { Q_EMIT straightenDragged(false); });
        }
        connect(s, &QSlider::valueChanged, this, [this, idx](int value) {
            const Row &row = m_rows[idx];
            row.value->setText(row.scale > 1 ? QString::number(value / row.scale, 'f', row.scale >= 100 ? 2 : 1) : QString::number(value));
            if (m_quiet) return;
            if (!row.slider->isSliderDown()) Q_EMIT editStarted();
            Q_EMIT adjustChanged(adjust());
        });
    }
    auto section = [&](const char *t) {
        auto *sec = new QLabel(QString::fromUtf8(t));
        sec->setStyleSheet(QStringLiteral("color:#8a8cff; font-size:8pt; letter-spacing:1px; margin-top:6px;"));
        sec->setProperty("developSection", true);
        grid->addWidget(sec, r++, 0, 1, 2);
    };
    section("POINT CURVE");
    if (QWidget *w = grid->itemAt(grid->count() - 1)->widget()) m_advanced << w;
    m_curve = new CurveEditor;
    grid->addWidget(m_curve, r++, 0, 1, 2);
    m_advanced << m_curve;
    connect(m_curve, &CurveEditor::editStarted, this, [this] { Q_EMIT editStarted(); });
    connect(m_curve, &CurveEditor::changed, this, [this] { m_extra.points = m_curve->points(); emitChange(); });

    auto mkSliderRow = [&](const QString &label, int lo, int hi) {
        auto *name = new QLabel(label);
        auto *val = new QLabel(QStringLiteral("0"));
        val->setAlignment(Qt::AlignRight);
        auto *sl = new QSlider(Qt::Horizontal);
        sl->setFocusPolicy(Qt::NoFocus);
        sl->setRange(lo, hi);
        grid->addWidget(name, r, 0);
        grid->addWidget(val, r, 1);
        grid->addWidget(sl, r + 1, 0, 1, 2);
        r += 2;
        connect(sl, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(sl, &QSlider::valueChanged, this, [val](int v) { val->setText(QString::number(v)); });
        return sl;
    };
    auto markSection = [&] {
        if (QWidget *w = grid->itemAt(grid->count() - 1)->widget()) w->setProperty("developSection", true);
    };
    {   // 0.8.4 LENS BLUR (depth-aware background blur)
        section("LENS BLUR (depth-aware bokeh)");
        markSection();
        auto *bName = new QLabel(QStringLiteral("Blur amount"));
        m_lensBlurVal = new QLabel(QStringLiteral("0"));
        m_lensBlurVal->setAlignment(Qt::AlignRight);
        m_lensBlur = new QSlider(Qt::Horizontal);
        m_lensBlur->setFocusPolicy(Qt::NoFocus);
        m_lensBlur->setRange(0, 100);
        m_lensBlur->setToolTip(QStringLiteral("Depth-aware background lens blur (0 = off, 35 = default, 100 = ~f/1.4). Focus stays anchored at the subject."));
        grid->addWidget(bName, r, 0); grid->addWidget(m_lensBlurVal, r, 1);
        grid->addWidget(m_lensBlur, r + 1, 0, 1, 2);
        r += 2;
        connect(m_lensBlur, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(m_lensBlur, &QSlider::valueChanged, this, [this](int val) {
            m_lensBlurVal->setText(QString::number(val));
            if (m_quiet) return;
            if (!m_lensBlur->isSliderDown()) Q_EMIT editStarted();
            m_extra.lensBlur = val;
            emitChange();
        });

        auto *frow = new QHBoxLayout;
        m_lensFocusAuto = mkBtn(QStringLiteral("Focus: Subject"), QStringLiteral("Anchor focus at the median depth of the subject"));
        m_lensFocusPick = mkBtn(QStringLiteral("Click to focus"), QStringLiteral("Click anywhere on the photo to set the focus plane"));
        m_lensFocusPick->setCheckable(true);
        frow->addWidget(m_lensFocusAuto); frow->addWidget(m_lensFocusPick);
        grid->addLayout(frow, r++, 0, 1, 2);
        m_lensFocusInfo = new QLabel(QStringLiteral("Focus: Auto (subject)"));
        m_lensFocusInfo->setStyleSheet(QStringLiteral("color:#8b8fa8; font-size:8pt;"));
        grid->addWidget(m_lensFocusInfo, r++, 0, 1, 2);
        connect(m_lensFocusAuto, &QPushButton::clicked, this, [this] {
            Q_EMIT editStarted();
            m_extra.lensFocus = -1; m_extra.lensFocusX = -1; m_extra.lensFocusY = -1;
            refreshColour();
            emitChange();
        });
        connect(m_lensFocusPick, &QPushButton::toggled, this, [this](bool on) { Q_EMIT pickToolRequested(on ? 3 : 0); });

        auto *kName = new QLabel(QStringLiteral("Bokeh highlights"));
        m_lensBokehVal = new QLabel(QStringLiteral("25"));
        m_lensBokehVal->setAlignment(Qt::AlignRight);
        m_lensBokeh = new QSlider(Qt::Horizontal);
        m_lensBokeh->setFocusPolicy(Qt::NoFocus);
        m_lensBokeh->setRange(0, 100);
        m_lensBokeh->setValue(25);
        m_lensBokeh->setToolTip(QStringLiteral("Specular highlight boost for circular bokeh discs"));
        grid->addWidget(kName, r, 0); grid->addWidget(m_lensBokehVal, r, 1);
        grid->addWidget(m_lensBokeh, r + 1, 0, 1, 2);
        r += 2;
        connect(m_lensBokeh, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(m_lensBokeh, &QSlider::valueChanged, this, [this](int val) {
            m_lensBokehVal->setText(QString::number(val));
            if (m_quiet) return;
            if (!m_lensBokeh->isSliderDown()) Q_EMIT editStarted();
            m_extra.lensBokeh = val;
            emitChange();
        });
    }
    {   // COLOUR MIXER: 8 bands x hue/saturation/luminance, plus the B&W mixer
        section("COLOUR MIXER (HSL)");
        markSection();
        auto *top = new QHBoxLayout;
        m_hslBand = new QComboBox;
        m_hslBand->setFocusPolicy(Qt::NoFocus);
        for (const char *b : {"Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta"}) m_hslBand->addItem(QString::fromUtf8(b));
        m_hslBand->setCurrentIndex(1);
        m_bw = new QCheckBox(QStringLiteral("Black && white"));
        m_bw->setFocusPolicy(Qt::NoFocus);
        m_bw->setToolTip(QStringLiteral("Convert to black and white; the mixer then sets how bright each colour becomes"));
        m_tat = new QPushButton(QStringLiteral("Targeted"));
        m_tat->setCheckable(true); m_tat->setObjectName(QStringLiteral("targetedAdjust"));
        m_tat->setFocusPolicy(Qt::NoFocus);
        m_tat->setToolTip(QStringLiteral("Targeted adjustment: drag up or down on the photo to change the colour under the pointer"));
        top->addWidget(m_hslBand, 1); top->addWidget(m_bw); top->addWidget(m_tat);
        grid->addLayout(top, r++, 0, 1, 2);
        m_hsl[0] = mkSliderRow(QStringLiteral("Hue"), -100, 100);
        m_hsl[1] = mkSliderRow(QStringLiteral("Saturation"), -100, 100);
        m_hsl[2] = mkSliderRow(QStringLiteral("Luminance"), -100, 100);
        connect(m_hslBand, &QComboBox::currentIndexChanged, this, [this] { refreshColour(); });
        for (int k = 0; k < 3; ++k)
            connect(m_hsl[k], &QSlider::valueChanged, this, [this, k](int v) {
                if (m_quiet) return;
                if (!m_hsl[k]->isSliderDown()) Q_EMIT editStarted();
                const int b = m_hslBand->currentIndex();
                if (m_bw->isChecked()) { if (k == 2) m_extra.bwMix[b] = v; }
                else (k == 0 ? m_extra.local.hslHue : k == 1 ? m_extra.local.hslSat : m_extra.local.hslLum)[b] = v;
                emitChange();
            });
        connect(m_bw, &QCheckBox::toggled, this, [this](bool on) {
            if (m_quiet) return;
            Q_EMIT editStarted();
            m_extra.bw = on;
            refreshColour();
            emitChange();
        });
        connect(m_tat, &QPushButton::toggled, this, [this](bool on) { Q_EMIT pickToolRequested(on ? 2 : 0); });
    }
    {   // COLOUR GRADING: shadows, midtones, highlights
        section("COLOUR GRADING");
        markSection();
        m_cgRange = new QComboBox;
        m_cgRange->setFocusPolicy(Qt::NoFocus);
        for (const char *b : {"Shadows", "Midtones", "Highlights"}) m_cgRange->addItem(QString::fromUtf8(b));
        grid->addWidget(m_cgRange, r++, 0, 1, 2);
        m_cg[0] = mkSliderRow(QStringLiteral("Grading hue"), 0, 360);
        m_cg[1] = mkSliderRow(QStringLiteral("Grading saturation"), 0, 100);
        m_cg[2] = mkSliderRow(QStringLiteral("Grading luminance"), -100, 100);
        m_cg[3] = mkSliderRow(QStringLiteral("Blending"), 0, 100);
        m_cg[4] = mkSliderRow(QStringLiteral("Grading balance"), -100, 100);
        m_cg[3]->setValue(50);
        connect(m_cgRange, &QComboBox::currentIndexChanged, this, [this] { refreshColour(); });
        for (int k = 0; k < 5; ++k)
            connect(m_cg[k], &QSlider::valueChanged, this, [this, k](int v) {
                if (m_quiet) return;
                if (!m_cg[k]->isSliderDown()) Q_EMIT editStarted();
                const int g = m_cgRange->currentIndex();
                if (k == 0) m_extra.cgHue[g] = v; else if (k == 1) m_extra.cgSat[g] = v; else if (k == 2) m_extra.cgLum[g] = v;
                else if (k == 3) m_extra.cgBlend = v; else m_extra.cgBalance = v;
                emitChange();
            });
    }
    {   // MASK COLOUR MIXER for the selected mask
        section("MASK COLOUR MIXER");
        m_maskBand = new QComboBox;
        m_maskBand->setFocusPolicy(Qt::NoFocus);
        for (const char *b : {"Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta"}) m_maskBand->addItem(QString::fromUtf8(b));
        m_maskBand->setCurrentIndex(1);
        grid->addWidget(m_maskBand, r++, 0, 1, 2);
        for (int k = 0; k < 3; ++k) m_maskHsl[k] = mkSliderRow(QString::fromUtf8(k == 0 ? "Mask hue" : k == 1 ? "Mask saturation" : "Mask luminance"), -100, 100);
        connect(m_maskBand, &QComboBox::currentIndexChanged, this, [this] { refreshMasks(); });
        for (int k = 0; k < 3; ++k)
            connect(m_maskHsl[k], &QSlider::valueChanged, this, [this, k](int v) {
                if (m_quiet || m_maskIndex < 0 || m_maskIndex >= m_extra.masks.size()) return;
                if (!m_maskHsl[k]->isSliderDown()) Q_EMIT editStarted();
                Adjust::Mask &m = m_extra.masks[m_maskIndex];
                (k == 0 ? m.local.hslHue : k == 1 ? m.local.hslSat : m.local.hslLum)[m_maskBand->currentIndex()] = v;
                emitChange();
            });
    }
    section("LOCAL (drag the handles on the photo)");
    m_maskBox = new QComboBox;
    m_maskBox->setFocusPolicy(Qt::NoFocus);
    grid->addWidget(m_maskBox, r++, 0, 1, 2);
    auto *mrow = new QHBoxLayout;
    QPushButton *addR = mkBtn(QStringLiteral("+ Radial"), QStringLiteral("Add a radial gradient")),
                *addL = mkBtn(QStringLiteral("+ Linear"), QStringLiteral("Add a linear gradient")),
                *addB = mkBtn(QStringLiteral("+ Brush"), QStringLiteral("Add a brush mask, then paint on the photo (Alt or right-drag erases)")),
                *del = mkBtn(QStringLiteral("Delete"), QStringLiteral("Delete the selected mask"));
    QPushButton *addAi = mkBtn(QStringLiteral("+ AI"), aimask::available()
        ? QStringLiteral("Select subject, person, skin or background (local model, fetched on first use)")
        : QStringLiteral("AI masks need ONNX Runtime (not in this build)"));
    {
        auto *menu = new QMenu(addAi);
        const char *const names[] = {"Select subject", "Select person", "Select skin", "Select background", "Click to select (click the photo)"};
        for (int k = 1; k <= 5; ++k)
            menu->addAction(QString::fromLatin1(names[k - 1]), this, [this, k] { addAiMask(k); });
        addAi->setMenu(menu);
        addAi->setEnabled(aimask::available());
    }
    mrow->addWidget(addR); mrow->addWidget(addL); mrow->addWidget(addB); mrow->addWidget(addAi); mrow->addWidget(del);
    grid->addLayout(mrow, r++, 0, 1, 2);
    connect(m_maskBox, &QComboBox::activated, this, [this](int i) { selectMask(i - 1); });
    auto addMask = [this](int type) {
        if (m_extra.masks.size() >= 16) return;
        Q_EMIT editStarted();
        Adjust::Mask m;
        m.type = type;
        if (type == 2) { m.a = .5; m.b = 0; m.c = .5; m.d = .45; }
        m.local.exposure = type == 2 ? -0.5 : 0.3;
        if (type == 3) m.autoMask = m_autoMask->isChecked();
        m_extra.masks << m;
        selectMask(int(m_extra.masks.size()) - 1);
        emitChange();
    };
    connect(addR, &QPushButton::clicked, this, [addMask] { addMask(1); });
    connect(addL, &QPushButton::clicked, this, [addMask] { addMask(2); });
    connect(addB, &QPushButton::clicked, this, [addMask] { addMask(3); });
    connect(del, &QPushButton::clicked, this, [this] {
        if (m_maskIndex < 0 || m_maskIndex >= m_extra.masks.size()) return;
        Q_EMIT editStarted();
        m_extra.masks.remove(m_maskIndex);
        selectMask(-1);
        emitChange();
    });
    struct MaskDef { const char *label; double LocalAdjust::*member; double scale; int lo, hi; double Adjust::Mask::*extra = nullptr; };
    static const MaskDef kMaskDefs[] = {{"Mask exposure", &LocalAdjust::exposure, 100, -300, 300},
        {"Mask shadows", &LocalAdjust::shadows, 1, -100, 100}, {"Mask clarity", &LocalAdjust::clarity, 1, -100, 100},
        {"Mask warmth", &LocalAdjust::warmth, 1, -100, 100}, {"Mask saturation", &LocalAdjust::saturation, 1, -100, 100},
        {"Mask skin smoothing", &LocalAdjust::smooth, 1, 0, 100}, {"Mask body smoothing", &LocalAdjust::bodySmooth, 1, 0, 100}, {"Mask sharpen", &LocalAdjust::sharpen, 1, 0, 100},
        {"Mask blur", &LocalAdjust::blur, 1, 0, 100},
        {"Density (brush/AI)", nullptr, 1, 0, 100, &Adjust::Mask::density}, {"Feather (edge softness)", nullptr, 1, 0, 100, &Adjust::Mask::feather},
        {"Mask contrast", &LocalAdjust::contrast, 1, -100, 100}, {"Mask highlights", &LocalAdjust::highlights, 1, -100, 100},
        {"Mask whites", &LocalAdjust::whites, 1, -100, 100}, {"Mask blacks", &LocalAdjust::blacks, 1, -100, 100},
        {"Mask tint", &LocalAdjust::tint, 1, -100, 100}, {"Mask vibrance", &LocalAdjust::vibrance, 1, -100, 100},
        {"Mask texture", &LocalAdjust::texture, 1, -100, 100}, {"Mask dehaze", &LocalAdjust::dehaze, 1, -100, 100},
        {"Mask skin saturation", &LocalAdjust::skinSat, 1, -100, 100}, {"Mask skin brightness", &LocalAdjust::skinLum, 1, -100, 100}};
    for (const MaskDef &d : kMaskDefs) {
        auto *name = new QLabel(QString::fromUtf8(d.label));
        auto *val = new QLabel(QStringLiteral("0"));
        val->setAlignment(Qt::AlignRight);
        auto *sl = new QSlider(Qt::Horizontal);
        sl->setFocusPolicy(Qt::NoFocus);
        sl->setRange(d.lo, d.hi);
        grid->addWidget(name, r, 0);
        grid->addWidget(val, r + 1 - 1, 1);
        grid->addWidget(sl, r + 1, 0, 1, 2);
        r += 2;
        m_maskRows.push_back({sl, val, d.scale});
        double LocalAdjust::*mem = d.member;
        double Adjust::Mask::*extra = d.extra;
        const double sc = d.scale;
        connect(sl, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(sl, &QSlider::valueChanged, this, [this, sl, val, mem, extra, sc](int value) {
            val->setText(sc > 1 ? QString::number(value / sc, 'f', 2) : QString::number(value));
            if (m_quiet || m_maskIndex < 0 || m_maskIndex >= m_extra.masks.size()) return;
            if (!sl->isSliderDown()) Q_EMIT editStarted();
            (mem ? m_extra.masks[m_maskIndex].local.*mem : m_extra.masks[m_maskIndex].*extra) = value / sc;
            emitChange();
        });
    }
    m_invert = new QCheckBox(QStringLiteral("Invert (affect everything outside the mask)"));
    m_invert->setFocusPolicy(Qt::NoFocus);
    grid->addWidget(m_invert, r++, 0, 1, 2);
    connect(m_invert, &QCheckBox::toggled, this, [this](bool on) {
        if (m_quiet || m_maskIndex < 0 || m_maskIndex >= m_extra.masks.size()) return;
        Q_EMIT editStarted();
        m_extra.masks[m_maskIndex].invert = on;
        emitChange();
    });
    auto mkSlider = [&](const QString &label, int lo, int hi, int val, const QString &suffix) {
        auto *name = new QLabel(label);
        auto *v2 = new QLabel;
        v2->setAlignment(Qt::AlignRight);
        auto *sl = new QSlider(Qt::Horizontal);
        sl->setFocusPolicy(Qt::NoFocus);
        sl->setRange(lo, hi);
        connect(sl, &QSlider::valueChanged, v2, [v2, suffix](int x) { v2->setText(suffix == QLatin1String("%/10") ? QString::number(x / 10.0, 'f', 1) + '%' : QString::number(x) + suffix); });
        sl->setValue(val);
        v2->setText(suffix == QLatin1String("%/10") ? QString::number(val / 10.0, 'f', 1) + '%' : QString::number(val) + suffix);
        grid->addWidget(name, r, 0);
        grid->addWidget(v2, r, 1);
        grid->addWidget(sl, r + 1, 0, 1, 2);
        r += 2;
        return sl;
    };
    section("BRUSH (paint on the photo; Alt or right-drag erases)");
    m_brushSize = mkSlider(QStringLiteral("Brush size"), 5, 250, 40, QStringLiteral("%/10"));
    m_brushFeather = mkSlider(QStringLiteral("Brush feather"), 0, 100, 60, QString());
    m_brushFlow = mkSlider(QStringLiteral("Flow"), 1, 100, 60, QString());
    m_erase = new QCheckBox(QStringLiteral("Erase"));
    m_autoMask = new QCheckBox(QStringLiteral("Auto mask (edge-aware)"));
    m_overlay = new QCheckBox(QStringLiteral("Show mask overlay (O)"));
    m_overlay->setChecked(true);
    for (QCheckBox *cb : {m_erase, m_autoMask, m_overlay}) { cb->setFocusPolicy(Qt::NoFocus); grid->addWidget(cb, r++, 0, 1, 2); }
    connect(m_overlay, &QCheckBox::toggled, this, &DevelopPanel::overlayToggled);
    connect(m_autoMask, &QCheckBox::toggled, this, [this](bool on) {
        if (m_quiet || m_maskIndex < 0 || m_maskIndex >= m_extra.masks.size() || m_extra.masks[m_maskIndex].type != 3) return;
        Q_EMIT editStarted();
        m_extra.masks[m_maskIndex].autoMask = on;
        emitChange();
    });

    section("SPOT HEAL (click a blemish; drag to pick the source)");
    m_healBtn = mkBtn(QStringLiteral("Spot heal  H"), QStringLiteral("Click to heal with an automatic source, or drag from the spot to a source"));
    m_healBtn->setCheckable(true);
    m_healMode = new QComboBox;
    m_healMode->setFocusPolicy(Qt::NoFocus);
    m_healMode->addItems({QStringLiteral("Heal"), QStringLiteral("Clone")});
    auto *hrow = new QHBoxLayout;
    hrow->addWidget(m_healBtn); hrow->addWidget(m_healMode);
    grid->addLayout(hrow, r++, 0, 1, 2);
    connect(m_healBtn, &QPushButton::toggled, this, &DevelopPanel::healToolToggled);
    m_healSize = mkSlider(QStringLiteral("Spot size"), 3, 150, 20, QStringLiteral("%/10"));
    m_healFeather = mkSlider(QStringLiteral("Spot feather"), 0, 100, 50, QString());
    m_healOpacity = mkSlider(QStringLiteral("Spot opacity"), 1, 100, 100, QString());
    auto *srow = new QHBoxLayout;
    QPushButton *delSpot = mkBtn(QStringLiteral("Delete spot"), QStringLiteral("Delete the selected spot (Delete)")),
                *clrSpots = mkBtn(QStringLiteral("Clear spots"), QStringLiteral("Remove every spot on this photo"));
    srow->addWidget(delSpot); srow->addWidget(clrSpots);
    grid->addLayout(srow, r++, 0, 1, 2);
    connect(delSpot, &QPushButton::clicked, this, &DevelopPanel::deleteSpotRequested);
    connect(clrSpots, &QPushButton::clicked, this, &DevelopPanel::clearSpotsRequested);
    {
    auto *rrow = new QHBoxLayout;
    QPushButton *rmBtn = mkBtn(QStringLiteral("Remove (background)"), QStringLiteral("Paint over a background object to remove it with LaMa. Skin and the subject stay protected."));
    QCheckBox *rmOver = new QCheckBox(QStringLiteral("Override: allow subject"));
    rmOver->setToolTip(QStringLiteral("Explicit override: lets this removal stroke change skin or the subject. Off by default."));
    rrow->addWidget(rmBtn); rrow->addWidget(rmOver);
    grid->addLayout(rrow, r++, 0, 1, 2);
    QLabel *rmNote = new QLabel;
    rmNote->setWordWrap(true);
    grid->addWidget(rmNote, r++, 0, 1, 2);
    connect(rmBtn, &QPushButton::clicked, this, [this] {
        if (m_extra.masks.size() >= 16) return;
        Q_EMIT editStarted();
        Adjust::Mask m; m.type = 3; m.ai = 6; m.src = true;
        m_extra.masks << m;
        refreshMasks();
        selectMask(int(m_extra.masks.size()) - 1);
        emitChange();
    });
    connect(rmOver, &QCheckBox::toggled, this, [this](bool on) {
        const int i = m_maskIndex;
        if (m_quiet || i < 0 || i >= m_extra.masks.size() || !(m_extra.masks[i].type == 3 && m_extra.masks[i].ai == 6)) return;
        Q_EMIT editStarted();
        m_extra.masks[i].autoMask = on;
        emitChange();
    });
    connect(this, &DevelopPanel::maskSelected, this, [this, rmOver, rmNote](int) {
        const int i = m_maskIndex;
        const bool sel = i >= 0 && i < m_extra.masks.size() && m_extra.masks[i].type == 3 && m_extra.masks[i].ai == 6;
        const bool was = m_quiet; m_quiet = true;
        rmOver->setEnabled(sel);
        rmOver->setChecked(sel && m_extra.masks[i].autoMask);
        m_quiet = was;
        bool any = false;
        for (const Adjust::Mask &m : m_extra.masks) any |= m.type == 3 && m.ai == 6 && m.autoMask;
        rmNote->setText(any ? QStringLiteral("Override ON: a removal stroke may change the subject.") : QString());
    });
    }
    // Keep the controls inside the sidebar, so the numeric values beside the sliders stay visible.
    for (QLabel *l : inner->findChildren<QLabel *>())
        if (l->text().startsWith(QStringLiteral("PERSON (")) || l->text().startsWith(QStringLiteral("LOCAL ("))) l->setWordWrap(true);
    for (QPushButton *b : inner->findChildren<QPushButton *>()) {
        b->setMinimumWidth(std::min(b->minimumSizeHint().width(), 64));
        QSizePolicy sp = b->sizePolicy(); sp.setHorizontalPolicy(QSizePolicy::Preferred);
        b->setSizePolicy(sp);
    }
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 0);
    refreshMasks();
    scroll->setWidget(inner);
    v->addWidget(scroll, 1);
    for (int i = 0; i < grid->count(); ++i) {
        auto *sec = qobject_cast<QLabel *>(grid->itemAt(i)->widget());
        if (sec && sec->property("developSection").toBool()) {
            sec->setObjectName(QStringLiteral("developSection%1").arg(sections->count()));
            sections->addItem(sec->text(), sec->objectName());
        }
    }
    connect(sections, &QComboBox::activated, this, [scroll, inner, sections](int i) {
        if (i == 0) { scroll->verticalScrollBar()->setValue(0); return; }
        if (QWidget *w = inner->findChild<QWidget *>(sections->itemData(i).toString())) {
            inner->layout()->activate();
            scroll->verticalScrollBar()->setValue(w->mapTo(inner, QPoint(0, 0)).y());
        }
    });

    auto *buttons = new QGridLayout;
    auto button = [this](const QString &t) { auto *b = new QPushButton(t); b->setFocusPolicy(Qt::NoFocus); return b; };
    QPushButton *reset = button(QStringLiteral("Reset")), *imp = button(QStringLiteral("Import LR preset…")),
                *save = button(QStringLiteral("Save preset…"));
    buttons->addWidget(reset, 0, 0);
    buttons->addWidget(save, 0, 1);
    QPushButton *browse = button(QStringLiteral("Presets…")), *sync = button(QStringLiteral("Sync…"));
    browse->setToolTip(QStringLiteral("Browse presets with live previews"));
    sync->setToolTip(QStringLiteral("Copy chosen settings from this photo to the selection (Ctrl+Shift+S)"));
    buttons->addWidget(browse, 1, 0);
    buttons->addWidget(sync, 1, 1);
    buttons->addWidget(imp, 2, 0, 1, 2);
    connect(browse, &QPushButton::clicked, this, &DevelopPanel::browsePresetsRequested);
    connect(sync, &QPushButton::clicked, this, &DevelopPanel::syncRequested);
    v->addLayout(buttons);
    m_advanced << imp;
    auto *hint = new QLabel(QStringLiteral("\\ before/after   Ctrl+Shift+C/V copy/paste\nCtrl+Z undo   Ctrl+Shift+E export"));
    hint->setStyleSheet(QStringLiteral("color:#6e708c; font-size:8pt;"));
    v->addWidget(hint);
    connect(reset, &QPushButton::clicked, this, [this] { Q_EMIT editStarted(); setAdjust({}); Q_EMIT adjustChanged({}); });
    connect(imp, &QPushButton::clicked, this, &DevelopPanel::importPresetRequested);
    connect(save, &QPushButton::clicked, this, &DevelopPanel::savePresetRequested);
    reloadPresets();
    reloadLuts();
}

double DevelopPanel::aspect() const {
    const int i = std::clamp(m_aspectBox->currentIndex(), 0, int(m_aspectRatios.size()) - 1);
    if (i == 1) return -1;                      // Original: the caller uses the photo's own ratio
    if (i == 8) return m_customRatio;
    return m_aspectRatios[i];
}
int DevelopPanel::aspectIndex() const { return m_aspectBox->currentIndex(); }
void DevelopPanel::setAspectIndex(int i) { const QSignalBlocker b(m_aspectBox); m_aspectBox->setCurrentIndex(i); }
void DevelopPanel::cycleAspectOrientation() { m_portrait = !m_portrait; }

void DevelopPanel::setCropReadout(const QString &text, bool warn) {
    if (!m_cropInfo) return;
    m_cropInfo->setText(text);
    m_cropInfo->setStyleSheet(warn ? QStringLiteral("color:#ffb020; font-weight:600;") : QString());
}

HistogramWidget::HistogramWidget(QWidget *parent) : QWidget(parent) {
    setFixedHeight(96);
    setToolTip(QStringLiteral("Live histogram of the developed photo. Blue triangle: shadows clipped. Red triangle: highlights clipped. Press J to paint clipped areas on the photo."));
}
void HistogramWidget::setImage(const QImage &img) {
    std::memset(m_bins, 0, sizeof m_bins);
    m_clipLo = m_clipHi = 0;
    if (!img.isNull()) {
        const QImage s = img.convertToFormat(QImage::Format_RGB32);
        const int step = std::max(1, int(std::sqrt(double(s.width()) * s.height() / 120000.0)));
        long n = 0, lo = 0, hi = 0;
        for (int y = 0; y < s.height(); y += step) {
            const QRgb *row = reinterpret_cast<const QRgb *>(s.constScanLine(y));
            for (int x = 0; x < s.width(); x += step) {
                const int c[3] = {qRed(row[x]), qGreen(row[x]), qBlue(row[x])};
                for (int k = 0; k < 3; ++k) ++m_bins[k][c[k] >> 2];
                if (c[0] <= 2 && c[1] <= 2 && c[2] <= 2) ++lo;
                if (c[0] >= 253 || c[1] >= 253 || c[2] >= 253) ++hi;
                ++n;
            }
        }
        if (n) { m_clipLo = 100.0 * lo / n; m_clipHi = 100.0 * hi / n; }
    }
    update();
}
void HistogramWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor(18, 18, 26));
    const QRect a = rect().adjusted(4, 4, -4, -16);
    int mx = 1;
    for (int k = 0; k < 3; ++k) for (int i = 1; i < 63; ++i) mx = std::max(mx, m_bins[k][i]);
    p.setCompositionMode(QPainter::CompositionMode_Plus);
    const QColor cols[3] = {QColor(200, 40, 40), QColor(40, 170, 60), QColor(50, 70, 210)};
    for (int k = 0; k < 3; ++k) {
        QPainterPath path;
        path.moveTo(a.left(), a.bottom());
        for (int i = 0; i < 64; ++i) {
            const double h = std::sqrt(double(m_bins[k][i]) / mx) * a.height();
            path.lineTo(a.left() + a.width() * i / 63.0, a.bottom() - std::min(h, double(a.height())));
        }
        path.lineTo(a.right(), a.bottom());
        p.fillPath(path, cols[k]);
    }
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    p.setPen(QColor(60, 60, 80));
    p.drawRect(a);
    // Clipping triangles.
    auto tri = [&](int x, bool left, const QColor &c, bool on) {
        QPolygon poly; poly << QPoint(x, rect().bottom() - 13) << QPoint(x + (left ? 10 : -10), rect().bottom() - 13) << QPoint(x + (left ? 5 : -5), rect().bottom() - 4);
        p.setPen(Qt::NoPen); p.setBrush(on ? c : QColor(60, 60, 70)); p.drawPolygon(poly);
    };
    tri(5, true, QColor(70, 110, 255), m_clipLo > 0.05);
    tri(width() - 6, false, QColor(255, 60, 60), m_clipHi > 0.05);
    p.setPen(QColor(170, 170, 190));
    QFont f = p.font(); f.setPointSizeF(7.5); p.setFont(f);
    p.drawText(rect().adjusted(20, 0, -20, -2), Qt::AlignBottom | Qt::AlignHCenter,
               QStringLiteral("Shadows clipped %1%   Highlights clipped %2%").arg(m_clipLo, 0, 'f', 1).arg(m_clipHi, 0, 'f', 1));
}
bool DevelopPanel::cropTool() const { return m_cropBtn->isChecked(); }
void DevelopPanel::setCropTool(bool on) { m_cropBtn->setChecked(on); }


namespace {
void copyColour(Adjust &d, const Adjust &s) {
    for (int i = 0; i < 8; ++i) { d.local.hslHue[i] = s.local.hslHue[i]; d.local.hslSat[i] = s.local.hslSat[i]; d.local.hslLum[i] = s.local.hslLum[i]; d.bwMix[i] = s.bwMix[i]; }
    d.bw = s.bw;
    for (int i = 0; i < 3; ++i) { d.cgHue[i] = s.cgHue[i]; d.cgSat[i] = s.cgSat[i]; d.cgLum[i] = s.cgLum[i]; }
    d.cgBlend = s.cgBlend; d.cgBalance = s.cgBalance;
    d.lut = s.lut; d.lutAmount = s.lutAmount; d.lutHash = s.lutHash;
    d.lensBlur = s.lensBlur; d.lensFocus = s.lensFocus; d.lensFocusX = s.lensFocusX; d.lensFocusY = s.lensFocusY; d.lensBokeh = s.lensBokeh;
}
}

void DevelopPanel::refreshColour() {
    if (!m_hslBand) return;
    const bool was = m_quiet;
    m_quiet = true;
    const int b = m_hslBand->currentIndex();
    m_bw->setChecked(m_extra.bw);
    if (m_extra.bw) {
        m_hsl[0]->setEnabled(false); m_hsl[1]->setEnabled(false);
        m_hsl[0]->setValue(0); m_hsl[1]->setValue(0);
        m_hsl[2]->setValue(int(std::lround(m_extra.bwMix[b])));
    } else {
        m_hsl[0]->setEnabled(true); m_hsl[1]->setEnabled(true);
        m_hsl[0]->setValue(int(std::lround(m_extra.local.hslHue[b])));
        m_hsl[1]->setValue(int(std::lround(m_extra.local.hslSat[b])));
        m_hsl[2]->setValue(int(std::lround(m_extra.local.hslLum[b])));
    }
    const int g = m_cgRange->currentIndex();
    m_cg[0]->setValue(int(std::lround(m_extra.cgHue[g])));
    m_cg[1]->setValue(int(std::lround(m_extra.cgSat[g])));
    m_cg[2]->setValue(int(std::lround(m_extra.cgLum[g])));
    m_cg[3]->setValue(int(std::lround(m_extra.cgBlend)));
    m_cg[4]->setValue(int(std::lround(m_extra.cgBalance)));
    if (m_luts) {
        int idx = 0;
        if (!m_extra.lut.isEmpty()) {
            idx = m_luts->findData(m_extra.lut);
            if (idx < 0) idx = m_luts->findData(QFileInfo(m_extra.lut).fileName());
            if (idx < 0) {
                m_luts->addItem(QFileInfo(m_extra.lut).fileName() + QStringLiteral(" (missing)"), m_extra.lut);
                idx = m_luts->count() - 1;
            }
        }
        m_luts->setCurrentIndex(idx);
        const bool hasLut = !m_extra.lut.isEmpty();
        m_lutAmount->setEnabled(hasLut);
        m_lutAmount->setValue(int(std::lround(m_extra.lutAmount)));
        m_lutAmountLabel->setText(QStringLiteral("LUT amount %1%").arg(int(std::lround(m_extra.lutAmount))));
        if (hasLut) {
            const CubeLut cl = loadCubeLut(m_extra.lut);
            if (!cl.valid()) {
                m_lutInfo->setText(QStringLiteral("LUT missing: %1").arg(QFileInfo(m_extra.lut).fileName()));
                m_lutInfo->setStyleSheet(QStringLiteral("color:#ffb020; font-size:8pt;"));
            } else if (!m_extra.lutHash.isEmpty() && cl.sha256 != m_extra.lutHash) {
                m_lutInfo->setText(QStringLiteral("LUT fingerprint changed (expected %1, got %2)")
                    .arg(m_extra.lutHash.left(12), cl.sha256.left(12)));
                m_lutInfo->setStyleSheet(QStringLiteral("color:#ffb020; font-size:8pt;"));
            } else {
                const QString fp = (cl.sha256.isEmpty() ? m_extra.lutHash : cl.sha256).left(12);
                m_lutInfo->setText(QStringLiteral("LUT %1 · sha256 %2").arg(cl.size3d >= 2 ? QString::number(cl.size3d) + QStringLiteral("³") : QStringLiteral("%1 1D").arg(cl.size1d), fp));
                m_lutInfo->setStyleSheet(QStringLiteral("color:#8b8fa8; font-size:8pt;"));
            }
            m_lutInfo->setVisible(true);
        } else {
            m_lutInfo->setVisible(false);
        }
    }
    if (m_lensBlur) {
        m_lensBlur->setValue(int(std::lround(m_extra.lensBlur)));
        m_lensBlurVal->setText(QString::number(int(std::lround(m_extra.lensBlur))));
        m_lensBokeh->setValue(int(std::lround(m_extra.lensBokeh)));
        m_lensBokehVal->setText(QString::number(int(std::lround(m_extra.lensBokeh))));
        if (m_extra.lensFocus >= 0)
            m_lensFocusInfo->setText(QStringLiteral("Focus: Depth %1%").arg(int(std::lround(m_extra.lensFocus))));
        else if (m_extra.lensFocusX >= 0 && m_extra.lensFocusY >= 0)
            m_lensFocusInfo->setText(QStringLiteral("Focus: Point (%1%, %2%)").arg(int(m_extra.lensFocusX * 100)).arg(int(m_extra.lensFocusY * 100)));
        else
            m_lensFocusInfo->setText(QStringLiteral("Focus: Auto (subject)"));
    }
    m_quiet = was;
}

void DevelopPanel::addGradient(int type) {
    if (m_extra.masks.size() >= 16) return;
    Q_EMIT editStarted();
    Adjust::Mask m;
    m.type = type;
    if (type == 2) { m.a = .5; m.b = 0; m.c = .5; m.d = .45; }
    m.local.exposure = type == 2 ? -0.5 : 0.3;
    m_extra.masks << m;
    selectMask(int(m_extra.masks.size()) - 1);
    emitChange();
}

void DevelopPanel::setPickTool(int mode) {
    if (m_tat) { const QSignalBlocker b(m_tat); m_tat->setChecked(mode == 2); }
    if (m_wbPick) { const QSignalBlocker b(m_wbPick); m_wbPick->setChecked(mode == 1); }
    if (m_lensFocusPick) { const QSignalBlocker b(m_lensFocusPick); m_lensFocusPick->setChecked(mode == 3); }
}

void DevelopPanel::targetedAdjust(int band, double delta) {
    if (band < 0 || band > 7) return;
    if (m_extra.bw) m_extra.bwMix[band] = std::clamp(m_extra.bwMix[band] + delta, -100.0, 100.0);
    else m_extra.local.hslLum[band] = std::clamp(m_extra.local.hslLum[band] + delta, -100.0, 100.0);
    { const QSignalBlocker b(m_hslBand); m_hslBand->setCurrentIndex(band); }
    refreshColour();
    emitChange();
}

void DevelopPanel::emitChange() { if (!m_quiet) Q_EMIT adjustChanged(adjust()); }

void DevelopPanel::selectMask(int i) {
    m_maskIndex = (i >= 0 && i < m_extra.masks.size()) ? i : -1;
    refreshMasks();
    Q_EMIT maskSelected(m_maskIndex);
}

void DevelopPanel::refreshMasks() {
    const bool was = m_quiet;
    m_quiet = true;
    m_maskBox->clear();
    m_maskBox->addItem(m_extra.masks.isEmpty() ? QStringLiteral("No masks") : QStringLiteral("— no mask selected —"));
    for (int i = 0; i < m_extra.masks.size(); ++i)
    {
        static const char *const kAi[] = {"AI", "Subject", "Person", "Skin", "Background", "Click select"};
        const Adjust::Mask &mi = m_extra.masks[i];
        const QString kind = mi.type == 2 ? QStringLiteral("Linear") : (mi.type == 3 && mi.ai == 6) ? QStringLiteral("Remove (background)") : mi.type == 3 ? QStringLiteral("Brush")
                           : mi.type == 4 ? QString::fromLatin1(kAi[std::clamp(mi.ai, 0, 5)]) : QStringLiteral("Radial");
        m_maskBox->addItem(QStringLiteral("%1 %2").arg(kind).arg(i + 1));
    }
    if (m_maskIndex >= m_extra.masks.size()) m_maskIndex = -1;
    m_maskBox->setCurrentIndex(m_maskIndex + 1);
    const bool on = m_maskIndex >= 0;
    const Adjust::Mask m = on ? m_extra.masks[m_maskIndex] : Adjust::Mask{};
    const double vals[] = {m.local.exposure, m.local.shadows, m.local.clarity, m.local.warmth, m.local.saturation, m.density, m.feather,
                           m.local.contrast, m.local.highlights, m.local.whites, m.local.blacks, m.local.tint, m.local.vibrance, m.local.texture, m.local.dehaze, m.local.skinSat, m.local.skinLum};
    for (int k = 0; k < m_maskRows.size(); ++k) {
        m_maskRows[k].slider->setEnabled(on);
        m_maskRows[k].slider->setValue(int(std::lround(vals[k] * m_maskRows[k].scale)));
    }
    m_invert->setEnabled(on && m.type != 2);
    m_invert->setChecked(m.invert);
    if (m_maskRows.size() >= 7) {
        m_maskRows[5].slider->setEnabled(on && m.type >= 3);
        m_maskRows[6].slider->setEnabled(on && m.type == 1);
    }
    if (on && m.type == 3) m_autoMask->setChecked(m.autoMask);
    if (m_maskBand) {
        const int b = m_maskBand->currentIndex();
        const double mv[] = {m.local.hslHue[b], m.local.hslSat[b], m.local.hslLum[b]};
        for (int k = 0; k < 3; ++k) { m_maskHsl[k]->setEnabled(on); m_maskHsl[k]->setValue(int(std::lround(mv[k]))); }
    }
    m_quiet = was;
}

void DevelopPanel::reloadPresets() {
    m_presetList = builtinPresets() + loadPresets();
    m_presets->clear();
    m_presets->addItem(QStringLiteral("Apply preset…"));
    for (const Preset &p : m_presetList) m_presets->addItem(p.name);
}

void DevelopPanel::setAdjust(const Adjust &a) {
    m_quiet = true;
    Adjust copy = a;
    for (int i = 0; i < m_rows.size(); ++i)
        m_rows[i].slider->setValue(int(std::lround(kSliders[i].ref(copy) * m_rows[i].scale)));
    m_extra.points = a.points;
    m_extra.masks = a.masks;
    m_extra.spots = a.spots;
    m_extra.rot90 = a.rot90; m_extra.flipH = a.flipH; m_extra.flipV = a.flipV;
    m_curve->setPoints(a.points);
    copyColour(m_extra, a);
    refreshColour();
    refreshMasks();
    m_quiet = false;
}

Adjust DevelopPanel::adjust() const {
    Adjust a;
    for (int i = 0; i < m_rows.size(); ++i) kSliders[i].ref(a) = m_rows[i].slider->value() / m_rows[i].scale;
    a.points = m_extra.points;
    a.masks = m_extra.masks;
    a.spots = m_extra.spots;
    a.rot90 = m_extra.rot90; a.flipH = m_extra.flipH; a.flipV = m_extra.flipV;
    copyColour(a, m_extra);
    return a;
}

DevelopPanel::BrushSettings DevelopPanel::brush() const {
    return {m_brushSize->value() / 1000.0, double(m_brushFeather->value()), double(m_brushFlow->value()), m_erase->isChecked()};
}
bool DevelopPanel::overlayShown() const { return m_overlay->isChecked(); }
void DevelopPanel::toggleOverlay() { m_overlay->setChecked(!m_overlay->isChecked()); }
bool DevelopPanel::healTool() const { return m_healBtn->isChecked(); }
void DevelopPanel::setHealTool(bool on) { m_healBtn->setChecked(on); }
Adjust::Spot DevelopPanel::spotTemplate() const {
    Adjust::Spot sp{0, 0, m_healSize->value() / 1000.0, 0, 0};
    sp.feather = m_healFeather->value(); sp.opacity = m_healOpacity->value(); sp.clone = m_healMode->currentIndex() == 1;
    return sp;
}
void DevelopPanel::addAiMask(int kind) {
    if (m_extra.masks.size() >= 16) return;
    Q_EMIT editStarted();
    Adjust::Mask m;
    m.type = 4; m.ai = std::clamp(kind, 1, 5); m.local.exposure = kind == 4 ? -0.3 : 0.2;
    if (kind == 5) { m.a = .5; m.b = .5; }   // click point; click the photo to move it
    m_extra.masks << m;
    selectMask(int(m_extra.masks.size()) - 1);
    emitChange();
}

bool DevelopPanel::ensurePersonModel() {
    if (!aimask::available()) return false;
    if (aimask::modelPresent(2) || aimask::downloading(2)) return true;
    if (QMessageBox::question(this, QStringLiteral("Download person model"),
            QStringLiteral("Select Person uses a local model that runs on this computer. Download it now (%1 MB, once)?")
                .arg(aimask::modelSizeMB(2))) != QMessageBox::Yes) return false;
    aimask::downloadModel(2);
    m_dlBar->setRange(0, 0);
    m_dlBar->show();
    return true;   // the mask is added now and appears when the model is ready
}

void DevelopPanel::setDownloadProgress(qint64 got, qint64 total) {
    if (!m_dlBar) return;
    if (total > 0) { m_dlBar->setRange(0, 1000); m_dlBar->setValue(int(got * 1000 / total)); }
    m_dlBar->setVisible(total <= 0 || got < total);
}

int DevelopPanel::personEffect(int ai, bool invert, double LocalAdjust::*field, double value) {
    int idx = -1;
    for (int i = 0; i < m_extra.masks.size(); ++i)
        if (m_extra.masks[i].type == 4 && m_extra.masks[i].ai == ai && m_extra.masks[i].invert == invert) { idx = i; break; }
    Q_EMIT editStarted();
    if (idx < 0) {
        if (m_extra.masks.size() >= 16) return -1;
        Adjust::Mask m;
        m.type = 4; m.ai = ai; m.invert = invert; m.local.exposure = 0; m.feather = 40;
        m_extra.masks << m;
        idx = int(m_extra.masks.size()) - 1;
    }
    if (field) m_extra.masks[idx].local.*field = value;
    selectMask(idx);
    emitChange();
    return idx;
}

void DevelopPanel::setAdvanced(bool on) {
    for (QWidget *w : m_advanced) w->setVisible(on);
}

void DevelopPanel::setPresetAmount(int pct) {
    const QSignalBlocker b(m_presetAmount);
    m_presetAmount->setEnabled(true);
    m_presetAmount->setValue(pct);
    m_presetAmountLabel->setText(QStringLiteral("Preset amount %1%").arg(pct));
}

void DevelopPanel::reloadLuts() {
    if (!m_luts) return;
    const bool was = m_quiet;
    m_quiet = true;
    m_luts->clear();
    m_luts->addItem(QStringLiteral("No .cube LUT"), QString());
    for (const QString &f : listCubeLuts()) {
        QString label = QFileInfo(f).completeBaseName();
        m_luts->addItem(label, f);
    }
    m_quiet = was;
    refreshColour();
}

void DevelopPanel::setSkinHueShift(double deg) {
    if (!m_skinHueWarn) return;
    if (std::abs(deg) > 3.0) {
        const QString sign = deg >= 0 ? QStringLiteral("+") : QString();
        m_skinHueWarn->setText(QStringLiteral("Skin hue shifted %1%2° — pull LUT Amount back or check colour").arg(sign).arg(deg, 0, 'f', 1));
        m_skinHueWarn->setVisible(true);
    } else {
        m_skinHueWarn->setVisible(false);
    }
}
