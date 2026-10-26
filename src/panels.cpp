#include "panels.h"
#include <QFrame>
#include <QScrollArea>
#include "photomodel.h"
#include "theme.h"
#include <QComboBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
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

// --- Develop panel ------------------------------------------------------------

namespace {
struct SliderDef { const char *section; const char *label; double &(*ref)(Adjust &); double scale; int lo, hi; };
#define KREF(expr) [](Adjust &a) -> double & { return a.expr; }
const SliderDef kSliders[] = {
    {"LIGHT", "Exposure", KREF(exposure), 100, -500, 500}, {nullptr, "Contrast", KREF(contrast), 1, -100, 100},
    {nullptr, "Highlights", KREF(highlights), 1, -100, 100}, {nullptr, "Shadows", KREF(shadows), 1, -100, 100},
    {"TONE CURVE", "Blacks", KREF(curve[0]), 1, -50, 50}, {nullptr, "Darks", KREF(curve[1]), 1, -50, 50},
    {nullptr, "Mids", KREF(curve[2]), 1, -50, 50}, {nullptr, "Lights", KREF(curve[3]), 1, -50, 50},
    {nullptr, "Whites", KREF(curve[4]), 1, -50, 50},
    {"COLOUR", "Warmth", KREF(warmth), 1, -100, 100}, {nullptr, "Tint", KREF(tint), 1, -100, 100},
    {nullptr, "Vibrance", KREF(vibrance), 1, -100, 100}, {nullptr, "Saturation", KREF(saturation), 1, -100, 100},
    {nullptr, "Skin saturation", KREF(skinSat), 1, -100, 100}, {nullptr, "Skin brightness", KREF(skinLum), 1, -100, 100},
    {"PRESENCE", "Clarity", KREF(clarity), 1, -100, 100}, {nullptr, "Texture", KREF(texture), 1, -100, 100},
    {"CROP", "Straighten °", KREF(angle), 10, -450, 450}, {nullptr, "Crop left %", KREF(cropL), 1, 0, 45},
    {nullptr, "Crop top %", KREF(cropT), 1, 0, 45}, {nullptr, "Crop right %", KREF(cropR), 1, 0, 45},
    {nullptr, "Crop bottom %", KREF(cropB), 1, 0, 45}};
#undef KREF
}

DevelopPanel::DevelopPanel(QWidget *parent) : QWidget(parent) {
    setFixedWidth(290);
    setFocusPolicy(Qt::NoFocus);
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(12, 10, 12, 10);
    auto *title = new QLabel(QStringLiteral("DEVELOP"));
    title->setStyleSheet(QStringLiteral("color:#ff2bd6; font-weight:600; letter-spacing:2px;"));
    v->addWidget(title);

    m_presets = new QComboBox;
    m_presets->setFocusPolicy(Qt::NoFocus);
    v->addWidget(m_presets);
    connect(m_presets, &QComboBox::activated, this, [this](int i) {
        if (i > 0 && i <= m_presetList.size()) Q_EMIT presetChosen(m_presetList[i - 1]);
        m_presets->setCurrentIndex(0);
    });

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *inner = new QWidget;
    auto *grid = new QGridLayout(inner);
    grid->setContentsMargins(0, 0, 8, 0);
    grid->setVerticalSpacing(3);
    int r = 0;
    for (const SliderDef &d : kSliders) {
        if (d.section) {
            auto *sec = new QLabel(QString::fromUtf8(d.section));
            sec->setStyleSheet(QStringLiteral("color:#8a8cff; font-size:8pt; letter-spacing:1px; margin-top:6px;"));
            grid->addWidget(sec, r++, 0, 1, 2);
        }
        auto *name = new QLabel(QString::fromUtf8(d.label));
        auto *val = new QLabel(QStringLiteral("0"));
        val->setAlignment(Qt::AlignRight);
        val->setMinimumWidth(44);
        auto *s = new QSlider(Qt::Horizontal);
        s->setFocusPolicy(Qt::NoFocus);
        s->setRange(d.lo, d.hi);
        grid->addWidget(name, r, 0);
        grid->addWidget(val, r, 1);
        grid->addWidget(s, r + 1, 0, 1, 2);
        r += 2;
        const int idx = int(m_rows.size());
        m_rows.push_back({s, val, d.scale});
        connect(s, &QSlider::sliderPressed, this, [this] { Q_EMIT editStarted(); });
        connect(s, &QSlider::valueChanged, this, [this, idx](int value) {
            const Row &row = m_rows[idx];
            row.value->setText(row.scale > 1 ? QString::number(value / row.scale, 'f', row.scale >= 100 ? 2 : 1) : QString::number(value));
            if (m_quiet) return;
            if (!row.slider->isSliderDown()) Q_EMIT editStarted();
            Q_EMIT adjustChanged(adjust());
        });
    }
    scroll->setWidget(inner);
    v->addWidget(scroll, 1);

    auto *buttons = new QGridLayout;
    auto button = [this](const QString &t) { auto *b = new QPushButton(t); b->setFocusPolicy(Qt::NoFocus); return b; };
    QPushButton *reset = button(QStringLiteral("Reset")), *imp = button(QStringLiteral("Import LR preset…")),
                *save = button(QStringLiteral("Save preset…"));
    buttons->addWidget(reset, 0, 0);
    buttons->addWidget(save, 0, 1);
    buttons->addWidget(imp, 1, 0, 1, 2);
    v->addLayout(buttons);
    auto *hint = new QLabel(QStringLiteral("\\ before/after   Ctrl+Shift+C/V copy/paste\nCtrl+Z undo   Ctrl+Shift+E export"));
    hint->setStyleSheet(QStringLiteral("color:#6e708c; font-size:8pt;"));
    v->addWidget(hint);
    connect(reset, &QPushButton::clicked, this, [this] { Q_EMIT editStarted(); setAdjust({}); Q_EMIT adjustChanged({}); });
    connect(imp, &QPushButton::clicked, this, &DevelopPanel::importPresetRequested);
    connect(save, &QPushButton::clicked, this, &DevelopPanel::savePresetRequested);
    reloadPresets();
}

void DevelopPanel::reloadPresets() {
    m_presetList = loadPresets();
    m_presets->clear();
    m_presets->addItem(m_presetList.isEmpty() ? QStringLiteral("No presets yet") : QStringLiteral("Apply preset…"));
    for (const Preset &p : m_presetList) m_presets->addItem(p.name);
}

void DevelopPanel::setAdjust(const Adjust &a) {
    m_quiet = true;
    Adjust copy = a;
    for (int i = 0; i < m_rows.size(); ++i)
        m_rows[i].slider->setValue(int(std::lround(kSliders[i].ref(copy) * m_rows[i].scale)));
    m_quiet = false;
}

Adjust DevelopPanel::adjust() const {
    Adjust a;
    for (int i = 0; i < m_rows.size(); ++i) kSliders[i].ref(a) = m_rows[i].slider->value() / m_rows[i].scale;
    return a;
}
