#include <QAbstractButton>
#include <QComboBox>
#include <QLabel>
#include <QSlider>
#include "mainwindow.h"
#include "aimask.h"
#include <QGuiApplication>
#include <QScreen>
#include <QSlider>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <QSpinBox>
#include "catalog.h"
#include "exporter.h"
#include "analysis.h"
#include "imageview.h"
#include "panels.h"
#include "photomodel.h"
#include "theme.h"
#include "thumbcache.h"
#include "xmp.h"
#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileSystemModel>
#include <QFileSystemWatcher>
#include <QListWidget>
#include <QMenu>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTreeView>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QImageReader>
#include <QImageIOHandler>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QThreadPool>
#include <QMetaObject>
#include <QTimer>
#include <QProgressBar>
#include <QMouseEvent>
#include <QStyle>
#include <QToolBar>
#include <cstdio>
#include <QVBoxLayout>
#include <memory>

static constexpr int kPreviewCache = 16;
static constexpr int kFullCache = 4;
// Memory budgets: the newest entry is always kept, older ones go first.
static constexpr qint64 kPreviewBudget = 192LL << 20, kFullBudget = 256LL << 20;

template <typename Map, typename Bytes>
static void evict(Map &map, QList<qint64> &order, int maxCount, qint64 budget, Bytes bytes) {
    qint64 total = 0;
    for (qint64 id : order) total += bytes(map.value(id));
    bool freed = false;
    while (order.size() > 1 && (order.size() > maxCount || total > budget)) {
        const qint64 id = order.takeFirst();
        total -= bytes(map.value(id));
        map.remove(id);
        freed = true;
    }
#ifdef __GLIBC__
    if (freed) malloc_trim(0);   // hand freed decode buffers back to the OS
#else
    Q_UNUSED(freed);
#endif
}

// One writer thread keeps sidecar writes for the same photo in order.
// Full RAW decodes are memory-heavy; one at a time.
static QThreadPool &fullPool() {
    static QThreadPool *pool = [] { auto *p = new QThreadPool; p->setMaxThreadCount(1); return p; }();
    return *pool;
}

// Background jobs post results back to the window; wait for them so none
// lands on a destroyed window.
// Background analysis (sharpness, hash): two workers at low priority, so thumbnails and the
// loupe stay ahead of it.
static QThreadPool &analysisPool() {
    static QThreadPool *p = [] {
        auto *q = new QThreadPool;
        q->setMaxThreadCount(2);
        q->setThreadPriority(QThread::LowPriority);
        return q;
    }();
    return *p;
}

// Loupe previews and other one-off decodes: 3 workers, not one per core.
static QThreadPool &previewPool() {
    static QThreadPool *p = [] { auto *q = new QThreadPool; q->setMaxThreadCount(3); return q; }();
    return *p;
}

// Export: each job holds a full-resolution develop (~1 GB at 24 MP), so two at a time.
static QThreadPool &exportPool() {
    static QThreadPool *p = [] { auto *q = new QThreadPool; q->setMaxThreadCount(2); return q; }();
    return *p;
}

static QThreadPool &scanPool() {
    static QThreadPool p;
    p.setMaxThreadCount(1);
    return p;
}

MainWindow::~MainWindow() {
    if (m_timing.on && qEnvironmentVariableIsSet("KODAWARI_TIMING")) std::printf("unfinished %s\n", qPrintable(timingReport()));
    ++m_scanGen;
    ++m_analysisGen;
    scanPool().waitForDone();
    analysisPool().clear();
    previewPool().clear();
    previewPool().waitForDone();
    exportPool().waitForDone();
    analysisPool().waitForDone();
    aimask::setModelReadyCallback({});
    aimask::setProgressCallback({});
    QThreadPool::globalInstance()->waitForDone();
    fullPool().waitForDone();
}

static QThreadPool &xmpPool() {
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    return pool;
}

MainWindow::MainWindow(Catalog &catalog, ThumbCache &thumbs)
    : m_catalog(catalog), m_thumbs(thumbs) {
    setWindowTitle(QStringLiteral("こだわり Kodawari"));
    setWindowIcon(theme::appIcon());
    aimask::setModelReadyCallback([this](bool, const QString &msg) {
        statusBar()->showMessage(msg, 5000);
        refreshViews();
        syncOverlay();
        if (m_suggestBox && m_suggestBox->currentIndex() && aimask::eyeModelsPresent()) startEyeCheck();
    });
    resize(1500, 950);
    m_exportDir = QSettings().value("export/dir", defaultExportDir()).toString();

    m_model = new PhotoModel(&m_thumbs, this);
    m_filter = new PhotoFilter(this);
    m_filter->setSourceModel(m_model);

    m_grid = new QListView;
    m_grid->setViewMode(QListView::IconMode);
    m_grid->setResizeMode(QListView::Adjust);
    m_grid->setMovement(QListView::Static);
    m_grid->setUniformItemSizes(true);
    m_grid->viewport()->installEventFilter(this);
    {
        auto *tick = m_timingTick = new QTimer(this);
        tick->setInterval(5);
        connect(tick, &QTimer::timeout, this, [this] {
            timingCheck();
            if (m_timing.on && timingDone()) {
                if (qEnvironmentVariableIsSet("KODAWARI_TIMING")) std::printf("%s\n", qPrintable(timingReport()));
                std::fflush(stdout);
                m_timing.on = false;
                m_timingTick->stop();
            }
        });
    }
    m_grid->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_grid->setModel(m_filter);
    m_gridDelegate = new PhotoDelegate(QSize(232, 236), false, m_grid);
    m_grid->setItemDelegate(m_gridDelegate);
    m_grid->setSpacing(2);
    connect(m_grid, &QListView::doubleClicked, this, [this] { showView(Loupe); });

    m_survey = new SurveyView;
    connect(m_survey, &SurveyView::tileClicked, this, [this](int i) {
        if (i < m_surveyRows.size()) setCurrentProxyRow(m_filter->mapFromSource(m_model->index(m_surveyRows[i])).row());
    });

    m_stack = new QStackedWidget;
    m_stack->addWidget(m_grid);
    m_stack->addWidget(buildLoupe());
    m_stack->addWidget(buildCompare());
    m_stack->addWidget(m_survey);
    setCentralWidget(m_stack);

    m_dwell = new QTimer(this);
    m_dwell->setSingleShot(true);
    m_dwell->setInterval(300);
    connect(m_dwell, &QTimer::timeout, this, [this] {
        if (m_view == Loupe) requestFull(m_loupe, currentProxyRow(), true);
    });

    connect(m_grid->selectionModel(), &QItemSelectionModel::currentChanged, this, &MainWindow::onCurrentChanged);
    connect(m_grid->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateStatus(); });
    m_grid->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_grid, &QListView::customContextMenuRequested, this, [this](const QPoint &pos) {
        const QModelIndex i = m_grid->indexAt(pos);
        if (i.isValid() && !m_grid->selectionModel()->isSelected(i)) setCurrentProxyRow(i.row());
        contextMenu(m_grid->viewport()->mapToGlobal(pos));
    });
    // Watch folder: new files (tethering, card copy in progress) appear on their own.
    m_watcher = new QFileSystemWatcher(this);
    m_rescan = new QTimer(this);
    m_rescan->setSingleShot(true);
    m_rescan->setInterval(1500);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, m_rescan, qOverload<>(&QTimer::start));
    connect(m_rescan, &QTimer::timeout, this, &MainWindow::rescanFolder);
    buildToolbar();
    buildSidebar();
    m_status = new QLabel;
    statusBar()->addWidget(m_status, 1);
    // Lightroom-style grid zoom (also Ctrl+= / Ctrl+-).
    m_zoomSlider = new QSlider(Qt::Horizontal);
    m_zoomSlider->setRange(110, 420);
    m_zoomSlider->setFixedWidth(140);
    m_zoomSlider->setFocusPolicy(Qt::NoFocus);
    m_zoomSlider->setToolTip(QStringLiteral("Thumbnail size (Ctrl+= / Ctrl+-)"));
    for (int i = 1; i <= 5; ++i) {
        auto *b = new QToolButton;
        b->setAutoRaise(true);
        b->setFocusPolicy(Qt::NoFocus);
        b->setText(QStringLiteral("☆"));
        b->setToolTip(QStringLiteral("Rate %1 star%2 (key %1). Click again to clear (key 0)").arg(i).arg(i > 1 ? "s" : ""));
        connect(b, &QToolButton::clicked, this, [this, i] { rateCurrent(i); });
        statusBar()->addPermanentWidget(b);
        m_starButtons << b;
    }
    statusBar()->addPermanentWidget(new QLabel(QStringLiteral("▫")));
    statusBar()->addPermanentWidget(m_zoomSlider);
    statusBar()->addPermanentWidget(new QLabel(QStringLiteral("◻")));
    connect(m_zoomSlider, &QSlider::valueChanged, this, &MainWindow::setGridCell);
    m_zoomSlider->setValue(QSettings().value("grid/cell", 232).toInt());
    // Loupe previews only need screen resolution; 100% uses the full decode.
    if (QScreen *sc = QGuiApplication::primaryScreen())
        m_previewEdge = qMax(2560, int(qMax(sc->size().width(), sc->size().height()) * sc->devicePixelRatio()));
    connect(m_loupe, &ImageView::painted, this, [this] {
        if (!m_flipPending) return;
        m_flipPending = false;
        m_flipMs << double(m_flipClock.nsecsElapsed()) / 1e6;
        if (m_loupeSharp) ++m_flipHits;
    });
    qApp->installEventFilter(this);
    updateStatus();
}

QListView *MainWindow::makeFilmstrip() {
    auto *s = new QListView;
    s->setFlow(QListView::LeftToRight);
    s->setWrapping(false);
    s->setUniformItemSizes(true);
    s->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    s->setModel(m_filter);
    s->setSelectionModel(m_grid->selectionModel());
    s->setItemDelegate(new PhotoDelegate(QSize(128, 104), true, s));
    s->setFixedHeight(122);
    s->setFocusPolicy(Qt::NoFocus);
    m_strips << s;
    return s;
}

QWidget *MainWindow::buildLoupe() {
    auto *w = new QWidget;
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);
    auto *row = new QHBoxLayout;
    row->setSpacing(0);
    m_loupe = new ImageView;
    m_develop = new DevelopPanel;
    m_develop->setAdvanced(QSettings().value("ui/advanced", false).toBool());
    aimask::setProgressCallback([this](qint64 got, qint64 total) { m_develop->setDownloadProgress(got, total); });
    row->addWidget(m_loupe, 1);
    row->addWidget(m_develop);
    l->addLayout(row, 1);
    l->addWidget(makeFilmstrip());
    connect(m_loupe, &ImageView::fullResolutionWanted, this, [this] { requestFull(m_loupe, currentProxyRow()); });
    connect(m_develop, &DevelopPanel::editStarted, this, [this] {
        QVector<Photo> before;
        for (int r : targetRows()) before << m_model->photo(r);
        if (m_autoSync) for (int r : selectedSourceRows()) { bool have = false; for (const Photo &b : before) have |= b.id == m_model->photo(r).id; if (!have) before << m_model->photo(r); }
        if (!before.isEmpty()) m_undo << before;
    });
    connect(m_develop, &DevelopPanel::adjustChanged, this, [this](const Adjust &a) {
        const QString s = a.serialize();
        edit([s](Photo &p) { p.develop = s; }, false, false);
    });
    connect(m_develop, &DevelopPanel::presetChosen, this, &MainWindow::applyPreset);
    connect(m_develop, &DevelopPanel::presetAmountChanged, this, &MainWindow::applyPresetAmount);
    connect(m_develop, &DevelopPanel::browsePresetsRequested, this, [this] { browsePresets(); });
    connect(m_develop, &DevelopPanel::syncRequested, this, [this] { syncSettings(); });
    connect(m_develop, &DevelopPanel::cropToolToggled, this, [this](bool on) { if (on != m_cropMode) setCropMode(on); });
    connect(m_develop, &DevelopPanel::straightenDragged, this, [this](bool on) { m_loupe->setRotating(on); });
    connect(m_develop, &DevelopPanel::cropAction, this, [this](int action) { cropAction(action); });
    connect(m_develop, &DevelopPanel::aspectChanged, this, [this](double ratioIn) {
        double ratio = ratioIn;
        if (m_develop->aspectIndex() == 8) {   // Custom…
            bool ok = false;
            const QString t = QInputDialog::getText(this, QStringLiteral("Custom aspect ratio"), QStringLiteral("Width : height, e.g. 5:7"),
                                                    QLineEdit::Normal, QStringLiteral("5:7"), &ok);
            const double w = t.section(':', 0, 0).trimmed().toDouble(), h = t.section(':', 1, 1).trimmed().toDouble();
            if (!ok || w <= 0 || h <= 0) { m_develop->setAspectIndex(0); return; }
            ratio = std::max(w, h) / std::min(w, h);
            m_develop->setCustomRatio(ratio);
        }
        if (ratio == -1) { const QSize fs = currentFullSize(); ratio = fs.isEmpty() ? 0 : double(std::max(fs.width(), fs.height())) / std::min(fs.width(), fs.height()); }
        if (ratio > 0 && m_develop->aspectPortrait()) ratio = 1 / ratio;
        else if (ratio > 0 && currentProxyRow() >= 0) {
            const QSize fs = currentFullSize();
            if (!fs.isEmpty() && fs.height() > fs.width()) ratio = 1 / ratio;   // follow the photo's own orientation
        }
        m_loupe->setAspect(ratio);
        if (ratio <= 0 || currentProxyRow() < 0) return;
        Adjust g = Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop);
        g.cropL = g.cropT = g.cropR = g.cropB = 0; g.masks.clear();
        const QSize fs = m_loupe->imageSize();
        const QSizeF frame = m_cropMode ? QSizeF(fs) : QSizeF(applyGeometry(QImage(qMax(1, fs.width()), qMax(1, fs.height()), QImage::Format_Mono), g).size());
        const bool portrait = ratio > 0 && ratio < 1;
        if (ratio > 0) ratio = std::max(ratio, 1 / ratio);
        m_loupe->setAspect(ratio);
        editDevelop([ratio, frame, portrait](Adjust &a) {
            constrainCrop(a, ratio, frame);
            if (ratio > 1 && !frame.isEmpty()) {   // match the requested orientation
                const double cw = frame.width() * (1 - (a.cropL + a.cropR) / 100), ch = frame.height() * (1 - (a.cropT + a.cropB) / 100);
                if ((ch > cw) != portrait) swapCropOrientation(a, frame);
            }
        }, true);
        m_loupe->setAspect(ratio);
        updateCropReadout();
    });
    connect(m_develop, &DevelopPanel::autoWhiteBalanceRequested, this, [this] { autoAdjust(true); });
    connect(m_develop, &DevelopPanel::pickToolRequested, this, [this](int mode) { setPickMode(mode); });
    connect(m_develop, &DevelopPanel::autoToneRequested, this, [this] { autoAdjust(false); });
    connect(m_develop, &DevelopPanel::maskSelected, this, [this](int i) {
        refreshViews();   // a selected mask shows the whole uncropped photo
        syncOverlay();
        if (currentProxyRow() < 0 || i < 0) return;
        const Adjust a = Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop);
        if (i < a.masks.size() && a.masks[i].type == 4) {
            if (!aimask::available()) statusBar()->showMessage(QStringLiteral("AI masks need ONNX Runtime (this build has none)"), 5000);
            else if (!aimask::modelPresent(a.masks[i].ai)) statusBar()->showMessage(QStringLiteral("AI model missing from %1; downloading to cache…").arg(aimask::sharedModelDir()), 8000);
        } else if (i < a.masks.size() && a.masks[i].type == 3 && a.masks[i].ai == 6) {
            if (!aimask::lamaPresent()) statusBar()->showMessage(QStringLiteral("LaMa model (lama_fp32.onnx) missing: put it in %1").arg(aimask::sharedModelDir()), 8000);
        }
    });
    connect(m_loupe, &ImageView::editBegan, this, [this] {
        QVector<Photo> before;
        for (int r : targetRows()) before << m_model->photo(r);
        if (m_autoSync) for (int r : selectedSourceRows()) { bool have = false; for (const Photo &b : before) have |= b.id == m_model->photo(r).id; if (!have) before << m_model->photo(r); }
        if (!before.isEmpty()) m_undo << before;
    });
    connect(m_loupe, &ImageView::cropEdited, this, [this](const QRectF &r) {
        editDevelop([r](Adjust &a) {
            a.cropL = r.left() * 100; a.cropT = r.top() * 100;
            a.cropR = (1 - r.right()) * 100; a.cropB = (1 - r.bottom()) * 100;
        }, false);
    });
    connect(m_loupe, &ImageView::straightenLine, this, [this](double dev) {
        editDevelop([dev](Adjust &a) { a.angle = std::clamp(std::round((a.angle - dev) * 10) / 10, -45.0, 45.0); }, true);
        statusBar()->showMessage(QStringLiteral("Straightened by %1°").arg(-dev, 0, 'f', 1), 3000);
    });
    connect(m_loupe, &ImageView::maskEdited, this, [this](const Adjust::Mask &m) {
        const int i = m_develop->currentMask();
        editDevelop([i, m](Adjust &a) { if (i >= 0 && i < a.masks.size()) a.masks[i] = m; }, false);
    });
    connect(m_loupe, &ImageView::brushDab, this, [this](QPointF n, bool erase) {
        const int i = m_develop->currentMask();
        const DevelopPanel::BrushSettings b = m_develop->brush();
        editDevelop([&](Adjust &a) {
            if (i >= 0 && i < a.masks.size() && a.masks[i].type == 4 && a.masks[i].ai == 5) { a.masks[i].a = n.x(); a.masks[i].b = n.y(); return; }
            if (i < 0 || i >= a.masks.size() || a.masks[i].type < 3 || a.masks[i].dabs.size() >= 20000) return;   // brush, or AI refine
            a.masks[i].dabs << Adjust::Dab{n.x(), n.y(), b.size, b.flow, b.feather, erase || b.erase};
        }, false);
        syncOverlay();
    });
    connect(m_loupe, &ImageView::spotPlaced, this, [this](QPointF c, QPointF src, bool manual) {
        Adjust::Spot sp = m_develop->spotTemplate();
        sp.x = c.x(); sp.y = c.y();
        if (!manual) src = autoSpotSource(currentBase(), c, sp.r);
        sp.sx = src.x(); sp.sy = src.y();
        editDevelop([&](Adjust &a) { if (a.spots.size() < 500) { a.spots << sp; m_spotSel = int(a.spots.size()) - 1; } }, true);
        syncOverlay();
    });
    connect(m_loupe, &ImageView::spotSelected, this, [this](int i) { m_spotSel = i; syncOverlay(); });
    m_spotDragTimer = new QTimer(this);
    m_spotDragTimer->setSingleShot(true);
    m_spotDragTimer->setInterval(30);
    connect(m_spotDragTimer, &QTimer::timeout, this, [this] {
        const int i = m_dragSpot;
        const QPointF src = m_dragSrc;
        editDevelop([&](Adjust &a) { if (i >= 0 && i < a.spots.size()) { a.spots[i].sx = src.x(); a.spots[i].sy = src.y(); } }, false);
        syncOverlay();
    });
    connect(m_loupe, &ImageView::spotSourceMoved, this, [this](int i, QPointF src) {
        // Mouse moves arrive far faster than renders; keep only the latest position.
        m_dragSpot = i;
        m_dragSrc = src;
        if (!m_spotDragTimer->isActive()) m_spotDragTimer->start();
    });
    connect(m_develop, &DevelopPanel::deleteSpotRequested, this, [this] {
        const int i = m_spotSel;
        editDevelop([i](Adjust &a) { if (i >= 0 && i < a.spots.size()) a.spots.remove(i); }, true);
        m_spotSel = -1;
        syncOverlay();
    });
    connect(m_develop, &DevelopPanel::clearSpotsRequested, this, [this] {
        editDevelop([](Adjust &a) { a.spots.clear(); }, true);
        m_spotSel = -1;
        syncOverlay();
    });
    connect(m_develop, &DevelopPanel::healToolToggled, this, [this](bool on) { if (on != m_healMode) setHealMode(on); });
    connect(m_develop, &DevelopPanel::overlayToggled, this, [this](bool) { syncOverlay(); });
    connect(m_develop, &DevelopPanel::importPresetRequested, this, &MainWindow::importPreset);
    connect(m_develop, &DevelopPanel::importCubeLutRequested, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Import .cube LUT"), QDir::homePath(), QStringLiteral("Cube LUTs (*.cube *.CUBE)"));
        if (path.isEmpty()) return;
        QString fp, err;
        const QString name = importCubeLut(path, &fp, &err);
        if (name.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Import .cube LUT"), err.isEmpty() ? QStringLiteral("Could not import LUT.") : err);
            return;
        }
        m_develop->reloadLuts();
        if (currentProxyRow() >= 0) {
            Adjust a = m_develop->adjust();
            a.lut = name;
            a.lutHash = fp;
            a.lutAmount = 100;
            m_develop->setAdjust(a);
            const QString saved = a.serialize(); edit([saved](Photo &p) { p.develop = saved; }, false, false);
        }
        statusBar()->showMessage(QStringLiteral("Imported LUT %1 (sha256 %2)").arg(name, fp.left(12)), 4000);
    });
    connect(m_develop, &DevelopPanel::savePresetRequested, this, &MainWindow::savePreset);
    return w;
}

QWidget *MainWindow::buildCompare() {
    auto *w = new QWidget;
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);
    auto *split = new QSplitter;
    m_compareA = new ImageView;
    m_compareB = new ImageView;
    split->addWidget(m_compareA);
    split->addWidget(m_compareB);
    l->addWidget(split, 1);
    l->addWidget(makeFilmstrip());
    connect(m_compareA, &ImageView::fullResolutionWanted, this, [this] { requestFull(m_compareA, currentProxyRow()); });
    connect(m_compareB, &ImageView::fullResolutionWanted, this, [this] { requestFull(m_compareB, currentProxyRow() + 1); });
    return w;
}

void MainWindow::buildToolbar() {
    auto *tb = addToolBar(QStringLiteral("Library"));
    tb->setObjectName("library");
    tb->setMovable(false);
    tb->setFocusPolicy(Qt::NoFocus);
    auto *mark = new QLabel(QStringLiteral("こだわり"));
    mark->setObjectName("wordmark");
    tb->addWidget(mark);
    auto groupLabel = [tb](const QString &t) {
        auto *l = new QLabel(t);
        l->setStyleSheet(QStringLiteral("color:#8a8cff; font-size:8pt; letter-spacing:1px; margin:0 4px 0 10px;"));
        tb->addWidget(l);
    };
    groupLabel(QStringLiteral("BROWSE"));
    auto *importBtn = new QToolButton;
    importBtn->setText(QStringLiteral("Open folder…"));
    importBtn->setToolTip(QStringLiteral("Add a folder of photos to the library. Files stay where they are. The arrow lists recent folders"));
    importBtn->setPopupMode(QToolButton::MenuButtonPopup);
    importBtn->setFocusPolicy(Qt::NoFocus);
    m_recentMenu = new QMenu(importBtn);
    importBtn->setMenu(m_recentMenu);
    connect(importBtn, &QToolButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Import folder (files stay where they are)"), m_folder,
            QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks | QFileDialog::ReadOnly);
        if (!d.isEmpty()) importFolder(d);
    });
    tb->addWidget(importBtn);
    auto *group = new QActionGroup(this);
    const QStringList names = {QStringLiteral("Grid  G"), QStringLiteral("One photo  E"), QStringLiteral("Side by side  C"),
                               QStringLiteral("Pick from several  N")};
    const QStringList tips = {QStringLiteral("All photos as thumbnails (G)"),
                              QStringLiteral("One photo, large. Rate, flag and edit here (E or Enter)"),
                              QStringLiteral("Two photos next to each other to choose the better one (C)"),
                              QStringLiteral("The selected photos side by side; click one to drop it (N)")};
    for (int i = 0; i < names.size(); ++i) {
        QAction *a = tb->addAction(names[i], this, [this, i] { showView(View(i)); });
        a->setToolTip(tips[i]);
        a->setCheckable(true);
        group->addAction(a);
        m_viewActions << a;
    }
    m_viewActions[0]->setChecked(true);
    tb->addSeparator();
    groupLabel(QStringLiteral("RATE"));
    m_autoAdvance = tb->addAction(QStringLiteral("Next after rating"));
    m_autoAdvance->setToolTip(QStringLiteral("Jump to the next photo after each star, pick or reject (Caps Lock)"));
    m_autoAdvance->setCheckable(true);
    connect(m_autoAdvance, &QAction::toggled, this, [this] { updateStatus(); });
    tb->addSeparator();
    groupLabel(QStringLiteral("EDIT"));
    tb->addAction(QStringLiteral("Edit photo"), this, [this] { showView(Loupe); m_develop->setFocus(); })
        ->setToolTip(QStringLiteral("Open the current photo with the editing panel (E)"));
    tb->addSeparator();
    groupLabel(QStringLiteral("EXPORT"));
    {
        auto *batch = new QToolButton;
        batch->setText(QStringLiteral("Batch"));
        batch->setPopupMode(QToolButton::InstantPopup);
        batch->setToolTip(QStringLiteral("Copy, paste and sync develop settings across photos"));
        auto *bm = new QMenu(batch);
        bm->addAction(QStringLiteral("Copy settings…  Ctrl+Shift+C"), this, [this] { copySettings(); })
            ->setToolTip(QStringLiteral("Copy the current photo's settings; pick which groups"));
        bm->addAction(QStringLiteral("Paste settings…  Ctrl+Shift+V"), this, [this] { pasteSettings(); })
            ->setToolTip(QStringLiteral("Paste copied settings onto the selected photos; pick which groups"));
        bm->addAction(QStringLiteral("Sync settings…  Ctrl+Shift+S"), this, [this] { syncSettings(); })
            ->setToolTip(QStringLiteral("Apply the current photo's settings to the other selected photos"));
        m_autoSyncAction = bm->addAction(QStringLiteral("Auto Sync"));
        m_autoSyncAction->setCheckable(true);
        m_autoSyncAction->setToolTip(QStringLiteral("While on, every edit to the current photo is also applied to the other selected photos"));
        connect(m_autoSyncAction, &QAction::toggled, this, [this](bool on) { if (on != m_autoSync) setAutoSync(on); });
        bm->addAction(QStringLiteral("Previous  Ctrl+Alt+V"), this, [this] { applyPrevious(); })
            ->setToolTip(QStringLiteral("Apply the settings of the photo you were on before this one"));
        batch->setMenu(bm);
        tb->addWidget(batch);
    }
    tb->addAction(QStringLiteral("Export…"), this, &MainWindow::exportDialog)
        ->setToolTip(QStringLiteral("Save edited copies as JPEG, TIFF or PNG (Ctrl+Shift+E)"));
    QAction *lr = tb->addAction(QStringLiteral("Share edits with Lightroom"), this, &MainWindow::sidecarsBeside);
    lr->setToolTip(QStringLiteral("Write .xmp files next to the photos so Lightroom or darktable sees your ratings and edits"));
    m_advancedActions << lr;
    tb->addSeparator();
    QAction *adv = tb->addAction(QStringLiteral("Advanced"));
    adv->setCheckable(true);
    adv->setToolTip(QStringLiteral("Show extra filters and rarely used controls"));
    connect(adv, &QAction::toggled, this, [this](bool on) { setAdvanced(on); QSettings().setValue("ui/advanced", on); });
    auto *help = new QToolButton;
    help->setText(QStringLiteral("Help"));
    help->setPopupMode(QToolButton::InstantPopup);
    help->setFocusPolicy(Qt::NoFocus);
    help->setToolTip(QStringLiteral("Quick tour of the main actions and keys (?)"));
    auto *helpMenu = new QMenu(help);
    helpMenu->addAction(QStringLiteral("Quick tour  ?"), this, &MainWindow::showQuickTour);
    helpMenu->addAction(QStringLiteral("Preferences…  Ctrl+,"), this, &MainWindow::preferences);
    help->setMenu(helpMenu);
    tb->addWidget(help);
    tb->addAction(QStringLiteral("⚙"), this, &MainWindow::preferences)->setToolTip(QStringLiteral("Preferences (Ctrl+,)"));

    // Filter bar (second row).
    addToolBarBreak();
    auto *fb = addToolBar(QStringLiteral("Filter"));
    fb->setObjectName("filter");
    fb->setMovable(false);
    auto combo = [fb](const QStringList &items, const QString &tip) {
        auto *c = new QComboBox;
        c->addItems(items);
        c->setFocusPolicy(Qt::NoFocus);
        c->setToolTip(tip);
        c->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        fb->addWidget(c);
        return c;
    };
    m_flagBox = combo({"All flags", "Picks", "Unflagged", "Rejected", "Not rejected"}, "Show photos by pick/reject flag (P, X, U)");
    m_ratingBox = combo({"Any rating", "★ 1+", "★ 2+", "★ 3+", "★ 4+", "★ 5"}, "Show photos with at least this many stars");
    m_labelBox = combo({"Any label", "Red", "Yellow", "Green", "Blue", "Purple"}, "Show photos with this colour label (keys 6-9)");
    m_keywordBox = combo({"Any keyword"}, "Show photos tagged with this keyword");
    m_cameraBox = combo({"Any camera"}, "Show photos from this camera");
    m_sharpBox = combo({"Any focus", "In focus", "Acceptable focus", "Blurry"}, "Show photos by how sharp they look");
    m_suggestBox = combo({"No suggestions", "Eyes closed", "Best of each series"},
                         "Suggestions only, never changes ratings: find blinks, or keep the best frame of each run of similar shots");
    m_showBox = combo({"Show: All", "Show: 3★+", "Show: 4★+", "Show: 5★", "Show: Picks"},
                      "Quick filter by stars or picks. Ctrl+4 toggles 4★ and up");
    m_sortBox = combo({"Sort by: Date", "Sort by: Name", "Sort by: Rating (highest first)", "Sort by: Sharpness"},
                      "Order of the photos. Rating puts your best-rated photos first");
    auto refilter = [this] { setCurrentProxyRow(qMin(qMax(currentProxyRow(), 0), visibleCount() - 1)); updateStatus(); };
    connect(m_flagBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setFlagFilter(i); refilter(); });
    connect(m_ratingBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setMinRating(i); refilter(); });
    connect(m_labelBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setLabel(i); refilter(); });
    connect(m_keywordBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) {
        m_filter->setKeyword(i > 0 ? m_keywordBox->itemText(i) : QString()); refilter(); });
    connect(m_cameraBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) {
        m_filter->setCamera(i > 0 ? m_cameraBox->itemText(i) : QString()); refilter(); });
    connect(m_sharpBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) {
        m_filter->setSharpness(i == 1 ? 60 : i == 2 ? 40 : i == 3 ? -40 : 0); refilter(); });
    connect(m_suggestBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) {
        m_filter->setSuggest(i); refilter();
        if (i) startEyeCheck();
    });
    connect(m_sortBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) {
        m_filter->setSortMode(i); refilter();
        QSettings().setValue("grid/sort", i);
    });
    connect(m_showBox, &QComboBox::currentIndexChanged, this, [this](int i) {
        static const int minStars[] = {0, 3, 4, 5, 0};
        m_ratingBox->setCurrentIndex(minStars[i]);
        if (i == 4) m_flagBox->setCurrentIndex(PhotoFilter::PicksOnly);
        else if (m_flagBox->currentIndex() == PhotoFilter::PicksOnly) m_flagBox->setCurrentIndex(PhotoFilter::AllFlags);
        QSettings().setValue("grid/show", i);
    });
    m_sortBox->setCurrentIndex(QSettings().value("grid/sort", 0).toInt());
    m_showBox->setCurrentIndex(QSettings().value("grid/show", 0).toInt());
    if (!QSettings().value("hint/ratings").toBool()) {   // first-run hint
        QSettings().setValue("hint/ratings", true);
        QTimer::singleShot(1200, this, [this] {
            statusBar()->showMessage(QStringLiteral("Tip: rate photos with the stars under each thumbnail or keys 1-5 (0 clears). "
                                                    "Then Sort by: Rating to see your best first. Press ? for all keys."), 20000);
        });
    }
    m_search = new QLineEdit;
    m_search->setPlaceholderText(QStringLiteral("Search name, keyword, camera, lens  (Ctrl+F)"));
    m_search->setClearButtonEnabled(true);
    m_search->setToolTip(QStringLiteral("Type part of a file name, keyword, camera or lens (Ctrl+F)"));
    m_search->setMinimumWidth(200);
    fb->addWidget(m_search);
    connect(m_search, &QLineEdit::textChanged, this, [this, refilter](const QString &t) { m_filter->setSearch(t); refilter(); });
    m_stacks = fb->addAction(QStringLiteral("Group series  S"));
    m_stacks->setCheckable(true);
    m_stacks->setToolTip(QStringLiteral("Show one thumbnail per run of shots taken seconds apart"));
    connect(m_stacks, &QAction::toggled, this, [this, refilter](bool on) { m_filter->setCollapseStacks(on); refilter(); });
    m_similar = fb->addAction(QStringLiteral("Look-alikes  F"));
    m_similar->setCheckable(true);
    m_similar->setToolTip(QStringLiteral("Show only photos that look like the current one"));
    connect(m_similar, &QAction::triggered, this, [this] { findSimilar(); });
    QAction *smart = fb->addAction(QStringLiteral("Save filter…"), this, [this] { saveSmartAlbum(); });
    smart->setToolTip(QStringLiteral("Keep the current filters as an album in the sidebar that updates itself"));
    for (QComboBox *c : {m_flagBox, m_ratingBox, m_labelBox, m_keywordBox, m_cameraBox, m_sharpBox, m_suggestBox})
        for (QAction *a : fb->actions()) if (fb->widgetForAction(a) == c) m_advancedActions << a;
    m_advancedActions << m_similar << smart;
    const bool advOn = QSettings().value("ui/advanced", false).toBool();
    adv->setChecked(advOn);
    setAdvanced(advOn);
}

void MainWindow::setAdvanced(bool on) {
    for (QAction *a : m_advancedActions) a->setVisible(on);
    if (m_develop) m_develop->setAdvanced(on);
}

void MainWindow::showQuickTour() {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Quick tour"));
    auto *l = new QVBoxLayout(&d);
    auto *t = new QLabel(QStringLiteral(
        "<h3>Kodawari in one screen</h3>"
        "<table cellspacing=6>"
        "<tr><td colspan=2><b>Browse</b></td></tr>"
        "<tr><td>G / E / C / N</td><td>Grid, one photo, side by side, pick from several</td></tr>"
        "<tr><td>← → Home End</td><td>Previous / next / first / last photo</td></tr>"
        "<tr><td>F11</td><td>Full-screen culling</td></tr>"
        "<tr><td colspan=2><b>Rate</b></td></tr>"
        "<tr><td>1-5, 0</td><td>Stars (or click the stars under a thumbnail); 0 clears</td></tr>"
        "<tr><td>P / X / U</td><td>Pick, reject, unflag</td></tr>"
        "<tr><td>Ctrl+4</td><td>Show only 4 stars and up</td></tr>"
        "<tr><td>Sort by: Rating</td><td>Best-rated first (toolbar, second row)</td></tr>"
        "<tr><td colspan=2><b>Edit</b></td></tr>"
        "<tr><td>Select Person</td><td>Mask the model, then Smooth skin, Brighten, Blur background</td></tr>"
        "<tr><td>H / R</td><td>Spot heal, crop</td></tr>"
        "<tr><td>Wheel, Z, Space+drag</td><td>Zoom at the cursor, fit/1:1, pan</td></tr>"
        "<tr><td>\\ (hold)</td><td>Before / after</td></tr>"
        "<tr><td>Ctrl+Z</td><td>Undo</td></tr>"
        "<tr><td colspan=2><b>Export</b></td></tr>"
        "<tr><td>Ctrl+Shift+E</td><td>Export the selection</td></tr>"
        "</table><p>Press <b>?</b> any time to see this again. <b>Advanced</b> in the toolbar shows extra filters.</p>"));
    t->setTextFormat(Qt::RichText);
    l->addWidget(t);
    auto *ok = new QPushButton(QStringLiteral("Got it"));
    connect(ok, &QPushButton::clicked, &d, &QDialog::accept);
    l->addWidget(ok);
    d.exec();
}

void MainWindow::refreshFilterChoices() {
    auto fill = [](QComboBox *c, const QString &any, const QStringList &items) {
        const QString cur = c->currentText();
        QSignalBlocker b(c);
        c->clear();
        c->addItem(any);
        c->addItems(items);
        const int i = c->findText(cur);
        c->setCurrentIndex(i < 0 ? 0 : i);
    };
    fill(m_keywordBox, QStringLiteral("Any keyword"), m_model->keywords());
    fill(m_cameraBox, QStringLiteral("Any camera"), m_model->cameras());
    m_filter->setKeyword(m_keywordBox->currentIndex() > 0 ? m_keywordBox->currentText() : QString());
    m_filter->setCamera(m_cameraBox->currentIndex() > 0 ? m_cameraBox->currentText() : QString());
}

void MainWindow::buildSidebar() {
    auto *dock = new QDockWidget(QStringLiteral("Library"), this);
    dock->setObjectName("sidebar");
    dock->setFeatures(QDockWidget::DockWidgetClosable);
    auto *w = new QWidget;
    auto *l = new QVBoxLayout(w);
    l->setContentsMargins(6, 6, 6, 6);
    auto heading = [l](const QString &t) {
        auto *h = new QLabel(t);
        h->setStyleSheet(QStringLiteral("color:#ff2bd6; font-weight:600; letter-spacing:2px;"));
        l->addWidget(h);
    };
    heading(QStringLiteral("RECENT"));
    m_recentList = new QListWidget;
    m_recentList->setMaximumHeight(130);
    m_recentList->setFocusPolicy(Qt::NoFocus);
    l->addWidget(m_recentList);
    connect(m_recentList, &QListWidget::itemClicked, this, [this](QListWidgetItem *it) { importFolder(it->data(Qt::UserRole).toString()); });
    heading(QStringLiteral("COLLECTIONS"));
    m_collectionList = new QListWidget;
    m_collectionList->setMaximumHeight(150);
    m_collectionList->setFocusPolicy(Qt::NoFocus);
    m_collectionList->setContextMenuPolicy(Qt::CustomContextMenu);
    l->addWidget(m_collectionList);
    connect(m_collectionList, &QListWidget::itemClicked, this, [this](QListWidgetItem *it) { openCollection(it->data(Qt::UserRole).toLongLong()); });
    connect(m_collectionList, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QListWidgetItem *it = m_collectionList->itemAt(pos);
        if (!it) return;
        QMenu m;
        m.addAction(QStringLiteral("Delete collection"), this, [this, it] {
            m_catalog.removeCollection(it->data(Qt::UserRole).toLongLong());
            refreshSidebar();
        });
        m.exec(m_collectionList->mapToGlobal(pos));
    });
    heading(QStringLiteral("FOLDERS"));
    m_fs = new QFileSystemModel(this);
    m_fs->setFilter(QDir::AllDirs | QDir::NoDotAndDotDot);
    m_fs->setOptions(QFileSystemModel::DontWatchForChanges | QFileSystemModel::DontUseCustomDirectoryIcons
                     | QFileSystemModel::DontResolveSymlinks);
    m_fs->setRootPath(QDir::homePath());
    m_tree = new QTreeView;
    m_tree->setModel(m_fs);
    m_tree->setRootIndex(m_fs->index(QDir::homePath()));
    for (int c = 1; c < m_fs->columnCount(); ++c) m_tree->hideColumn(c);
    m_tree->setHeaderHidden(true);
    m_tree->setFocusPolicy(Qt::NoFocus);
    l->addWidget(m_tree, 1);
    // Only a double-click (or Enter) opens a folder, so clicking through parents to reach a deep
    // folder never imports a whole tree. (activated fires on a single click in some styles.)
    connect(m_tree, &QTreeView::activated, this, [this](const QModelIndex &i) {
        if (!style()->styleHint(QStyle::SH_ItemView_ActivateItemOnSingleClick, nullptr, m_tree)) importFolder(m_fs->filePath(i));
    });
    connect(m_tree, &QTreeView::doubleClicked, this, [this](const QModelIndex &i) { importFolder(m_fs->filePath(i)); });
    dock->setWidget(w);
    dock->setMinimumWidth(220);
    addDockWidget(Qt::LeftDockWidgetArea, dock);
    m_sidebar = dock;
    refreshSidebar();
}

void MainWindow::refreshSidebar() {
    const QStringList recent = QSettings().value("recent").toStringList();
    m_recentList->clear();
    m_recentMenu->clear();
    for (const QString &r : recent) {
        auto *it = new QListWidgetItem(QFileInfo(r).fileName().isEmpty() ? r : QFileInfo(r).fileName());
        it->setData(Qt::UserRole, r);
        it->setToolTip(r);
        m_recentList->addItem(it);
        m_recentMenu->addAction(r, this, [this, r] { importFolder(r); });
    }
    m_collectionList->clear();
    for (const Catalog::Collection &c : m_catalog.collections()) {
        auto *it = new QListWidgetItem((c.smart.isEmpty() ? QStringLiteral("▣ ") : QStringLiteral("⚡ ")) + c.name);
        it->setData(Qt::UserRole, c.id);
        it->setToolTip(c.smart.isEmpty() ? QStringLiteral("Collection") : QStringLiteral("Smart album: ") + c.smart);
        m_collectionList->addItem(it);
    }
    highlightSidebar();
}

// Marks the open collection (or the open folder under RECENT) in the sidebar.
void MainWindow::highlightSidebar() {
    auto mark = [](QListWidget *list, const QVariant &key) {
        QSignalBlocker block(list);
        list->clearSelection();
        list->setCurrentItem(nullptr);
        for (int i = 0; i < list->count(); ++i) {
            QListWidgetItem *it = list->item(i);
            const bool on = key.isValid() && it->data(Qt::UserRole) == key;
            QFont f = it->font();
            f.setBold(on);
            it->setFont(f);
            it->setForeground(on ? QColor(0x00, 0xe5, 0xff) : QColor(0xd8, 0xd8, 0xe8));
            if (on) list->setCurrentItem(it);
        }
    };
    mark(m_collectionList, m_collection ? QVariant(m_collection) : QVariant());
    mark(m_recentList, m_collection ? QVariant() : QVariant(m_folder));
}

void MainWindow::importFolder(const QString &dir, bool sync) {
    const QString canon = QDir(dir).canonicalPath();
    if (canon.isEmpty()) return;
    scanFolder(canon, false, sync);
}

// Walking a big tree and reading EXIF/XMP of new files runs on a worker; the grid shows the
// photos already in the catalog at once, then the new ones when the scan is done.
void MainWindow::scanFolder(const QString &canon, bool rescan, bool sync) {
    const int gen = ++m_scanGen;
    QElapsedTimer t;
    t.start();
    const QSet<QString> known = m_catalog.knownPaths(canon);
    if (!rescan) {
        m_timing = {};
        m_timing.on = true;
        m_timing.clock.start();
        m_timing.tick.start();
        m_timingTick->start();
        m_undo.clear();
        applyFilterState({});   // filters from the previous folder would hide this one
        m_folder = canon;
        m_collection = 0;
        setPhotos(m_catalog.commitScan(canon, {}));   // what the catalog already has, instantly
        setWindowTitle(QStringLiteral("こだわり Kodawari — ") + QFileInfo(canon).fileName());
        QStringList recent = QSettings().value("recent").toStringList();
        recent.removeAll(canon);
        recent.prepend(canon);
        while (recent.size() > 10) recent.removeLast();
        QSettings().setValue("recent", recent);
        refreshSidebar();
        if (!m_watcher->directories().isEmpty()) m_watcher->removePaths(m_watcher->directories());
        m_watcher->addPath(canon);
        statusBar()->showMessage(QStringLiteral("Loading %1…").arg(QFileInfo(canon).fileName()));
    }
    if (sync) { finishScan(canon, rescan, t.elapsed(), Catalog::scanFolder(canon, known)); return; }
    const qint64 started = t.elapsed();
    scanPool().start([this, canon, rescan, known, gen, started] {
        QElapsedTimer w;
        w.start();
        const QVector<Catalog::ScanRec> recs = Catalog::scanFolder(canon, known, &m_scanGen, gen);
        if (m_scanGen.load() != gen) return;
        const qint64 ms = started + w.elapsed();
        QMetaObject::invokeMethod(this, [this, canon, rescan, recs, gen, ms] {
            if (m_scanGen.load() == gen) finishScan(canon, rescan, ms, recs);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::finishScan(const QString &canon, bool rescan, qint64 ms, const QVector<Catalog::ScanRec> &recs) {
    if (!rescan && m_timing.on) m_timing.scanMs = m_timing.clock.elapsed();
    const int before = m_model->rowCount();
    if (!recs.isEmpty() || !rescan) setPhotos(m_catalog.commitScan(canon, recs));
    m_folderFiles = photoFilesIn(canon);
    if (rescan) {
        if (m_model->rowCount() != before)
            statusBar()->showMessage(QStringLiteral("Watch folder: %1 new photo%2").arg(m_model->rowCount() - before)
                                         .arg(m_model->rowCount() - before == 1 ? "" : "s"), 5000);
    } else {
        statusBar()->showMessage(QStringLiteral("Imported %1 photos in %2 ms").arg(m_model->rowCount()).arg(ms), 4000);
    }
}

// Shows a photo set, keeping the current photo when it is still there.
void MainWindow::setPhotos(const QVector<Photo> &photos) {
    const qint64 keep = currentProxyRow() >= 0 ? m_model->photo(sourceRow(currentProxyRow())).id : 0;
    statusBar()->clearMessage();   // messages about the previous set no longer apply
    m_model->setPhotos(photos);
    m_filter->setSimilarTo(false);
    m_similar->setChecked(false);
    refreshFilterChoices();
    const int row = m_model->rowOfId(keep);
    const QModelIndex pi = row >= 0 ? m_filter->mapFromSource(m_model->index(row)) : QModelIndex();
    setCurrentProxyRow(pi.isValid() ? pi.row() : 0);
    startAnalysis();
    updateStatus();
}

QStringList MainWindow::photoFilesIn(const QString &dir) {
    QStringList out;
    for (const QFileInfo &fi : QDir(dir).entryInfoList(QDir::Files))
        if (isSupportedSuffix(fi.suffix())) out << fi.fileName() + '@' + QString::number(fi.size());
    out.sort();
    return out;
}

void MainWindow::rescanFolder() {
    if (m_folder.isEmpty() || m_collection) return;
    // Sidecar writes also touch the folder; only reload when photos changed.
    const QStringList now = photoFilesIn(m_folder);
    if (now == m_folderFiles) return;
    m_folderFiles = now;
    scanFolder(m_folder, true, false);
}

// Sharpness, focus point and perceptual hash for photos not yet analysed, in
// the background from the disk thumbnail cache (which this also warms).
// Eye check (blink hints) on the cached thumbnails, one background task; results only feed the
// BLINK / BEST badges and the cull-hint filter, never ratings or flags.
void MainWindow::startEyeCheck() {
    if (!aimask::available()) { statusBar()->showMessage(QStringLiteral("Cull hints need ONNX Runtime (this build has none)"), 5000); return; }
    if (!aimask::eyeModelsPresent()) {
        aimask::checkEyes(QImage());   // starts the first-use download (about 0.3 MB)
        statusBar()->showMessage(QStringLiteral("Downloading the eye-check models (first use)…"), 6000);
        return;   // the ready callback re-runs this
    }
    const int gen = ++m_eyeGen;
    QVector<QPair<qint64, QString>> todo;
    for (const Photo &p : m_model->photos()) if (p.eyes < 0) todo << qMakePair(p.id, m_thumbs.cacheFile(p.path, p.mtime) + '\n' + p.path);
    if (todo.isEmpty()) return;
    QThreadPool::globalInstance()->start([this, gen, todo] {
        QElapsedTimer t; t.start();
        int done = 0, blinks = 0;
        for (const auto &it : todo) {
            if (gen != m_eyeGen.load()) return;
            const int e = aimask::checkEyes(ThumbCache::loadOrMake(it.second.section('\n', 0, 0), it.second.section('\n', 1)));
            if (e < 0) continue;
            ++done; blinks += e == 2;
            QMetaObject::invokeMethod(this, [this, gen, id = it.first, e] {
                if (gen != m_eyeGen.load()) return;
                m_catalog.beginBatch();
                m_catalog.setEyes(id, e);
                QTimer::singleShot(250, this, [this] { m_catalog.endBatch(); });
                const int row = m_model->rowOfId(id);
                if (row >= 0) { Photo q = m_model->photo(row); q.eyes = e; m_model->setPhoto(row, q); }
            }, Qt::QueuedConnection);
        }
        const qint64 ms = t.elapsed();
        QMetaObject::invokeMethod(this, [this, gen, done, blinks, ms] {
            if (gen != m_eyeGen.load()) return;
            m_filter->refilter();
            updateStatus();
            statusBar()->showMessage(QStringLiteral("Eye check: %1 photos, %2 possible blinks (%3 ms each). Suggestions only")
                                         .arg(done).arg(blinks).arg(done ? ms / done : 0), 6000);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::startAnalysis() {
    const int gen = ++m_analysisGen;
    QVector<Photo> todo;
    for (const Photo &p : m_model->photos()) if (p.sharp < 0) todo << p;
    if (todo.isEmpty()) { if (m_timing.on && m_timing.scanMs >= 0) m_timing.analysedMs = m_timing.clock.elapsed(); return; }
    auto remaining = std::make_shared<std::atomic<int>>(int(todo.size()));
    const int total = int(todo.size());
    for (const Photo &p : todo) {
        const QString cacheFile = m_thumbs.cacheFile(p.path, p.mtime);
        analysisPool().start([this, gen, p, cacheFile, remaining, total] {
            if (gen != m_analysisGen.load()) return;
            const Analysis a = analyze(ThumbCache::loadOrMake(cacheFile, p.path));
            const int left = --*remaining;
            // (tasks of a superseded set return above without counting, so no stale "done" message)
            QMetaObject::invokeMethod(this, [this, gen, id = p.id, a, left, total] {
                if (gen != m_analysisGen.load()) return;
                m_catalog.beginBatch();
                m_catalog.setAnalysis(id, a.dhash, a.sharp, a.focusX, a.focusY);
                if (left == 0) m_catalog.endBatch();
                else QTimer::singleShot(250, this, [this] { m_catalog.endBatch(); });
                const int row = m_model->rowOfId(id);
                if (row >= 0) {
                    Photo q = m_model->photo(row);
                    q.phash = a.dhash; q.sharp = a.sharp; q.focusX = a.focusX; q.focusY = a.focusY;
                    m_model->setPhoto(row, q);
                }
                if (left == 0) {
                    if (m_timing.on && m_timing.analysedMs < 0) m_timing.analysedMs = m_timing.clock.elapsed();
                    if (m_sharpBox->currentIndex() || m_sortBox->currentIndex() == 3 || m_filter->similarActive()) {
                        m_filter->refilter();
                        if (m_sortBox->currentIndex() == 3) m_filter->setSortMode(3);
                    }
                    statusBar()->showMessage(QStringLiteral("Analysed %1 new photo%2 in %3 (sharpness, focus point, similarity)")
                                                 .arg(total).arg(total == 1 ? "" : "s").arg(windowTitle().section(QStringLiteral(" — "), 1)), 4000);
                }
            }, Qt::QueuedConnection);
        });
    }
}

void MainWindow::findSimilar() {
    if (m_filter->similarActive()) {
        m_filter->setSimilarTo(false);
        m_similar->setChecked(false);
        setCurrentProxyRow(qMax(0, currentProxyRow()));
        updateStatus();
        return;
    }
    const int row = currentProxyRow();
    if (row < 0) return;
    const Photo &p = m_model->photo(sourceRow(row));
    if (!p.phash) { m_similar->setChecked(false); statusBar()->showMessage(QStringLiteral("Still analysing this photo…"), 3000); return; }
    const qint64 id = p.id;
    m_filter->setSimilarTo(true, p.phash);
    m_similar->setChecked(true);
    const QModelIndex pi = m_filter->mapFromSource(m_model->index(m_model->rowOfId(id)));
    setCurrentProxyRow(pi.isValid() ? pi.row() : 0);
    statusBar()->showMessage(QStringLiteral("%1 similar photo%2 (F or Esc to clear)").arg(visibleCount()).arg(visibleCount() == 1 ? "" : "s"), 5000);
}

void MainWindow::openCollection(qint64 id) {
    for (const Catalog::Collection &c : m_catalog.collections()) {
        if (c.id != id) continue;
        m_collection = id;
        m_undo.clear();
        applyFilterState({});   // a new source starts unfiltered (smart albums set their own)
        setPhotos(c.smart.isEmpty() ? m_catalog.collectionPhotos(id) : m_catalog.all());
        if (!c.smart.isEmpty()) applyFilterState(c.smart);
        setWindowTitle(QStringLiteral("こだわり Kodawari — ") + c.name);
        highlightSidebar();
        return;
    }
}

QString MainWindow::filterState() const {
    QStringList s;
    if (m_flagBox->currentIndex()) s << "flag=" + QString::number(m_flagBox->currentIndex());
    if (m_ratingBox->currentIndex()) s << "rating=" + QString::number(m_ratingBox->currentIndex());
    if (m_labelBox->currentIndex()) s << "label=" + QString::number(m_labelBox->currentIndex());
    if (m_keywordBox->currentIndex()) s << "keyword=" + m_keywordBox->currentText();
    if (m_cameraBox->currentIndex()) s << "camera=" + m_cameraBox->currentText();
    if (m_sharpBox->currentIndex()) s << "sharp=" + QString::number(m_sharpBox->currentIndex());
    if (m_suggestBox->currentIndex()) s << "suggest=" + QString::number(m_suggestBox->currentIndex());
    if (!m_search->text().isEmpty()) s << "search=" + m_search->text();
    return s.join(';');
}

void MainWindow::applyFilterState(const QString &state) {
    m_flagBox->setCurrentIndex(0); m_ratingBox->setCurrentIndex(0); m_labelBox->setCurrentIndex(0);
    m_keywordBox->setCurrentIndex(0); m_cameraBox->setCurrentIndex(0); m_sharpBox->setCurrentIndex(0);
    m_suggestBox->setCurrentIndex(0);
    m_search->clear();
    for (const QString &kv : state.split(';', Qt::SkipEmptyParts)) {
        const QString k = kv.section('=', 0, 0), v = kv.section('=', 1);
        if (k == "flag") m_flagBox->setCurrentIndex(v.toInt());
        else if (k == "rating") m_ratingBox->setCurrentIndex(v.toInt());
        else if (k == "label") m_labelBox->setCurrentIndex(v.toInt());
        else if (k == "keyword") m_keywordBox->setCurrentIndex(qMax(0, m_keywordBox->findText(v)));
        else if (k == "camera") m_cameraBox->setCurrentIndex(qMax(0, m_cameraBox->findText(v)));
        else if (k == "sharp") m_sharpBox->setCurrentIndex(v.toInt());
        else if (k == "suggest") m_suggestBox->setCurrentIndex(v.toInt());
        else if (k == "search") m_search->setText(v);
    }
}

void MainWindow::saveSmartAlbum(QString name) {
    const QString state = filterState();
    if (state.isEmpty()) { statusBar()->showMessage(QStringLiteral("Set a filter first; a smart album saves it"), 4000); return; }
    if (name.isEmpty()) {
        bool ok = false;
        name = QInputDialog::getText(this, QStringLiteral("Smart album"),
            QStringLiteral("Name for this filter (across the whole catalog):"), QLineEdit::Normal, {}, &ok);
        if (!ok) return;
    }
    if (name.trimmed().isEmpty()) return;
    m_catalog.addCollection(name.trimmed(), state);
    refreshSidebar();
}

void MainWindow::addToCollection(qint64 cid, QString name) {
    QVector<qint64> ids;
    for (int r : targetRows()) {
        ids << m_model->photo(r).id;
        if (m_model->photo(r).pairId) ids << m_model->photo(r).pairId;
    }
    if (cid == 0) {
        if (name.isEmpty()) {
            bool ok = false;
            name = QInputDialog::getText(this, QStringLiteral("New collection"), QStringLiteral("Name:"), QLineEdit::Normal, {}, &ok);
            if (!ok) return;
        }
        if (name.trimmed().isEmpty()) return;
        cid = m_catalog.addCollection(name.trimmed());
    }
    m_catalog.addToCollection(cid, ids);
    refreshSidebar();
    statusBar()->showMessage(QStringLiteral("Added %1 photo%2 to the collection").arg(targetRows().size()).arg(targetRows().size() == 1 ? "" : "s"), 3000);
}

void MainWindow::contextMenu(const QPoint &globalPos) {
    if (currentProxyRow() < 0) return;
    QMenu m;
    auto set = [this](std::function<void(Photo &)> fn) { return [this, fn] { edit(fn, false); }; };
    QMenu *flag = m.addMenu(QStringLiteral("Flag"));
    flag->addAction(QStringLiteral("Pick\tP"), this, set([](Photo &p) { p.flag = Flag::Pick; }));
    flag->addAction(QStringLiteral("Reject\tX"), this, set([](Photo &p) { p.flag = Flag::Reject; }));
    flag->addAction(QStringLiteral("Unflag\tU"), this, set([](Photo &p) { p.flag = Flag::None; }));
    QMenu *rating = m.addMenu(QStringLiteral("Rating"));
    for (int r = 0; r <= 5; ++r)
        rating->addAction((r ? QString(r, QChar(0x2605)) : QStringLiteral("None")) + "\t" + QString::number(r), this,
                          set([r](Photo &p) { p.rating = r; }));
    QMenu *label = m.addMenu(QStringLiteral("Colour label"));
    const QStringList keys = {"", "6", "7", "8", "9", ""};
    for (int l = Red; l <= Purple; ++l) {
        QPixmap chip(12, 12);
        chip.fill(labelColor(l));
        label->addAction(QIcon(chip), labelName(l) + (keys[l].isEmpty() ? QString() : "\t" + keys[l]), this,
                         set([l](Photo &p) { p.label = l; }));
    }
    label->addAction(QStringLiteral("None"), this, set([](Photo &p) { p.label = NoLabel; }));
    m.addAction(QStringLiteral("Keywords…\tCtrl+K"), this, &MainWindow::editKeywords);
    m.addAction(QStringLiteral("Find similar\tF"), this, &MainWindow::findSimilar);
    QMenu *coll = m.addMenu(QStringLiteral("Add to collection"));
    for (const Catalog::Collection &c : m_catalog.collections())
        if (c.smart.isEmpty()) coll->addAction(c.name, this, [this, id = c.id] { addToCollection(id); });
    coll->addAction(QStringLiteral("New collection…"), this, [this] { addToCollection(0); });
    m.addSeparator();
    m.addAction(QStringLiteral("Copy sidecars next to photos (Lightroom)"), this, &MainWindow::sidecarsBeside);
    m.exec(globalPos);
}

int MainWindow::visibleCount() const { return m_filter->rowCount(); }
int MainWindow::currentProxyRow() const { return m_grid->selectionModel()->currentIndex().row(); }
int MainWindow::sourceRow(int proxyRow) const {
    return m_filter->mapToSource(m_filter->index(proxyRow, 0)).row();
}

QVector<int> MainWindow::targetRows() const {
    QVector<int> rows;
    if (m_view == Grid) {
        const QModelIndexList sel = m_grid->selectionModel()->selectedIndexes();
        if (sel.size() > 1)
            for (const QModelIndex &i : sel) rows << m_filter->mapToSource(i).row();
    }
    if (rows.isEmpty() && currentProxyRow() >= 0) rows << sourceRow(currentProxyRow());
    return rows;
}

void MainWindow::setCurrentProxyRow(int row) {
    if (row < 0 || row >= visibleCount()) { onCurrentChanged(); return; }
    const QModelIndex i = m_filter->index(row, 0);
    m_grid->selectionModel()->setCurrentIndex(i, QItemSelectionModel::ClearAndSelect);
    m_grid->scrollTo(i);
    for (auto *s : m_strips) s->scrollTo(i, QAbstractItemView::PositionAtCenter);
}

void MainWindow::setGridCell(int width) {
    m_gridDelegate->setCell(QSize(width, width + 4));
    m_grid->setSpacing(m_grid->spacing());   // relayout
    QSettings().setValue("grid/cell", width);
}

void MainWindow::setCullMode(bool on) {
    if (on == m_cull) return;
    m_cull = on;
    if (on) {   // save before hiding anything, so leaving restores the layout exactly
        m_cullState = saveState();
        m_cullWasMax = isMaximized();
        m_cullAuto = m_autoAdvance->isChecked();
    }
    for (QToolBar *t : findChildren<QToolBar *>()) t->setVisible(!on);
    for (QListView *s : m_strips) s->setVisible(!on);
    m_develop->setVisible(!on);
    statusBar()->setVisible(!on);
    if (on) {
        m_sidebar->hide();
        m_autoAdvance->setChecked(true);
        if (m_view != Loupe) showView(Loupe);
        showFullScreen();
    } else {
        restoreState(m_cullState);
        for (QToolBar *t : findChildren<QToolBar *>()) t->setVisible(true);
        m_autoAdvance->setChecked(m_cullAuto);
        if (m_cullWasMax) showMaximized(); else showNormal();
    }
    refreshViews();
    onCurrentChanged();
}

void MainWindow::setPass(int pass) {
    m_pass = qBound(1, pass, 3);
    // 1: everything, P/X.  2: picks only, rate them.  3: rated picks, best first.
    m_flagBox->setCurrentIndex(m_pass == 1 ? PhotoFilter::AllFlags : PhotoFilter::PicksOnly);
    m_ratingBox->setCurrentIndex(m_pass == 3 ? 1 : 0);
    m_sortBox->setCurrentIndex(m_pass == 3 ? 2 : 0);
    setCurrentProxyRow(0);
    statusBar()->showMessage(QStringLiteral("Pass %1: %2 (%3 photos)").arg(m_pass)
        .arg(m_pass == 1 ? QStringLiteral("pick or reject everything") : m_pass == 2 ? QStringLiteral("rate the picks") : QStringLiteral("rated picks, best first"))
        .arg(visibleCount()), 4000);
    refreshViews();
}

QString MainWindow::flipStats() const {
    if (m_flipMs.isEmpty()) return QStringLiteral("flips=0");
    QVector<double> v = m_flipMs;
    std::sort(v.begin(), v.end());
    auto q = [&v](double f) { return v[qMin(v.size() - 1, qsizetype(f * double(v.size())))]; };
    return QStringLiteral("flips=%1 median=%2ms p95=%3ms max=%4ms sharp=%5%")
        .arg(v.size()).arg(q(0.5), 0, 'f', 1).arg(q(0.95), 0, 'f', 1).arg(v.last(), 0, 'f', 1)
        .arg(100.0 * m_flipHits / double(v.size()), 0, 'f', 0);
}

void MainWindow::move(int delta) {
    if (m_view == Loupe) { m_flipClock.start(); m_flipPending = true; }
    if (m_view == Survey && !m_surveyRows.isEmpty()) {
        const int cur = sourceRow(currentProxyRow());
        const int at = qBound(0, int(m_surveyRows.indexOf(cur)) + delta, int(m_surveyRows.size()) - 1);
        const QModelIndex pi = m_filter->mapFromSource(m_model->index(m_surveyRows[at]));
        if (pi.isValid()) setCurrentProxyRow(pi.row());
        return;
    }
    const int n = visibleCount();
    if (n == 0) return;
    setCurrentProxyRow(qBound(0, currentProxyRow() + delta, n - 1));
}

void MainWindow::showView(View v) {
    if (v == Survey) {
        m_surveyRows.clear();
        const QModelIndexList sel = m_grid->selectionModel()->selectedIndexes();
        if (sel.size() > 1) {
            for (const QModelIndex &i : sel) m_surveyRows << m_filter->mapToSource(i).row();
            std::sort(m_surveyRows.begin(), m_surveyRows.end());
        } else if (currentProxyRow() >= 0) {
            const int cur = sourceRow(currentProxyRow());
            if (m_model->stackSize(cur) > 1) {
                m_surveyRows = m_model->stackRows(cur);   // a whole burst
            } else {
                for (int r = currentProxyRow(); r < qMin(visibleCount(), currentProxyRow() + 6); ++r) m_surveyRows << sourceRow(r);
            }
        }
        if (m_surveyRows.size() > 12) m_surveyRows.resize(12);
    }
    m_view = v;
    m_stack->setCurrentIndex(int(v));
    m_viewActions[int(v)]->setChecked(true);
    if (v == Grid) m_grid->setFocus();
    else if (qobject_cast<QLineEdit *>(QApplication::focusWidget()) || !QApplication::focusWidget()) setFocus();   // keys go to culling, not the search box
    onCurrentChanged();
}

void MainWindow::commit(int row, const Photo &p) {
    m_model->setPhoto(row, p);
    m_catalog.update(p);
    XmpMeta x;
    x.rating = p.rating;
    x.label = p.label;
    x.flag = p.flag;
    x.keywords = p.keywords;
    x.develop = p.develop;
    const QString path = p.path, twin = p.pairPath;
    if (p.pairId) {   // a RAW+JPEG pair is one frame: keep the JPEG's record in step
        Photo j = p;
        j.id = p.pairId;
        j.path = p.pairPath;
        m_catalog.update(j);
    }
    xmpPool().start([path, twin, x] { writeXmp(path, x); if (!twin.isEmpty()) writeXmp(twin, x); });
}

void MainWindow::edit(const std::function<void(Photo &)> &fn, bool advance, bool newUndoStep) {
    const int prow = currentProxyRow();
    const QVector<int> rows = targetRows();
    if (prow < 0 || rows.isEmpty()) return;
    QVector<Photo> before;
    bool developChanged = false;
    for (int row : rows) {
        Photo p = m_model->photo(row);
        before << p;
        fn(p);
        developChanged |= p.develop != before.back().develop;
        commit(row, p);
    }
    if (newUndoStep) m_undo << before;
    if (m_undo.size() > 500) m_undo.removeFirst();
    if (m_autoSync && developChanged && rows.size() == 1 && selectedSourceRows().size() > 1) {
        QVector<Photo> othersBefore;
        for (int r : selectedSourceRows()) if (r != rows[0]) othersBefore << m_model->photo(r);
        autoSyncFrom(before[0].develop, before[0].id);
        if (newUndoStep && !m_undo.isEmpty()) m_undo.last() << othersBefore;
        else m_undo << (QVector<Photo>(before) << othersBefore);
    }
    const int cur = sourceRow(prow);
    const bool stillVisible = m_filter->mapFromSource(m_model->index(cur)).isValid();
    if (!stillVisible) setCurrentProxyRow(qMin(prow, visibleCount() - 1));
    else if (rows.size() == 1 && (advance || m_autoAdvance->isChecked())) move(1);
    else if (developChanged || m_view == Survey) refreshViews();
    updateStatus();
}

void MainWindow::undo() {
    if (m_undo.isEmpty()) { statusBar()->showMessage(QStringLiteral("Nothing to undo"), 2000); return; }
    const QVector<Photo> step = m_undo.takeLast();
    for (const Photo &p : step) {
        const int row = m_model->rowOfId(p.id);
        if (row >= 0) commit(row, p);
    }
    m_filter->refilter();
    statusBar()->showMessage(QStringLiteral("Undid %1 change%2").arg(step.size()).arg(step.size() == 1 ? "" : "s"), 2000);
    onCurrentChanged();
}

bool MainWindow::handleKey(int key, Qt::KeyboardModifiers mods) {
    const bool ctrl = mods & Qt::ControlModifier;
    const bool shift = mods & Qt::ShiftModifier;
    if (ctrl) {
        switch (key) {
        case Qt::Key_Z: undo(); return true;
        case Qt::Key_1: case Qt::Key_2: case Qt::Key_3: setPass(key - Qt::Key_0); return true;
        case Qt::Key_4: m_showBox->setCurrentIndex(m_showBox->currentIndex() == 2 ? 0 : 2);
            statusBar()->showMessage(m_showBox->currentText(), 2000); return true;
        case Qt::Key_Equal: case Qt::Key_Plus: if (m_view == Loupe) { m_loupe->zoomBy(1.25); return true; }
            m_zoomSlider->setValue(m_zoomSlider->value() + 40); return true;
        case Qt::Key_Minus: if (m_view == Loupe) { m_loupe->zoomBy(0.8); return true; }
            m_zoomSlider->setValue(m_zoomSlider->value() - 40); return true;
        case Qt::Key_K: editKeywords(); return true;
        case Qt::Key_S: if (shift) { syncSettings(); return true; } return false;
        case Qt::Key_F: m_search->setFocus(); m_search->selectAll(); return true;
        case Qt::Key_Comma: preferences(); return true;
        case Qt::Key_E: if (shift) { exportDialog(); return true; } return false;
        case Qt::Key_C:
            if (!shift || currentProxyRow() < 0) return false;
            copySettings();
            return true;
        case Qt::Key_V:
            if (mods & Qt::AltModifier) { applyPrevious(); return true; }
            if (!shift) return false;
            pasteSettings();
            return true;
        default: return false;
        }
    }
    const bool adv = shift;   // Lightroom: Shift+key also advances
    switch (key) {
    case Qt::Key_P: edit([](Photo &p) { p.flag = Flag::Pick; }, adv); return true;
    case Qt::Key_X:
        if (m_cropMode) { cropAction(4); return true; }
        edit([](Photo &p) { p.flag = Flag::Reject; }, adv); return true;
    case Qt::Key_U: edit([](Photo &p) { p.flag = Flag::None; }, adv); return true;
    case Qt::Key_0: case Qt::Key_1: case Qt::Key_2: case Qt::Key_3: case Qt::Key_4: case Qt::Key_5: {
        const int r = key - Qt::Key_0;
        edit([r](Photo &p) { p.rating = r; }, adv);
        return true;
    }
    case Qt::Key_6: case Qt::Key_7: case Qt::Key_8: case Qt::Key_9: {
        const int l = key - Qt::Key_6 + Red;
        edit([l](Photo &p) { p.label = p.label == l ? NoLabel : l; }, adv);
        return true;
    }
    // Shifted digits arrive as symbols on US layouts.
    case Qt::Key_ParenRight: return handleKey(Qt::Key_0, Qt::ShiftModifier);
    case Qt::Key_Exclam: return handleKey(Qt::Key_1, Qt::ShiftModifier);
    case Qt::Key_At: return handleKey(Qt::Key_2, Qt::ShiftModifier);
    case Qt::Key_NumberSign: return handleKey(Qt::Key_3, Qt::ShiftModifier);
    case Qt::Key_Dollar: return handleKey(Qt::Key_4, Qt::ShiftModifier);
    case Qt::Key_Percent: return handleKey(Qt::Key_5, Qt::ShiftModifier);
    case Qt::Key_CapsLock: m_autoAdvance->setChecked(!m_autoAdvance->isChecked()); return true;
    case Qt::Key_Left: move(-1); return true;
    case Qt::Key_Right: move(1); return true;
    case Qt::Key_Up: case Qt::Key_Down:
        if (m_view == Grid) return false;   // the grid moves by rows itself
        move(key == Qt::Key_Up ? -1 : 1);
        return true;
    case Qt::Key_Home: setCurrentProxyRow(0); return true;
    case Qt::Key_End: setCurrentProxyRow(visibleCount() - 1); return true;
    case Qt::Key_F11: setCullMode(!m_cull); return true;
    case Qt::Key_Question: case Qt::Key_F1: showQuickTour(); return true;
    case Qt::Key_Escape:
        if (m_cropMode) { setCropMode(false); return true; }
        if (m_healMode) { setHealMode(false); return true; }
        if (m_develop->currentMask() >= 0) { m_develop->selectMask(-1); return true; }
        if (m_cull) { setCullMode(false); return true; }
        if (m_filter->similarActive()) { findSimilar(); return true; }
        showView(Grid);
        return true;
    case Qt::Key_G: showView(Grid); return true;
    case Qt::Key_F: findSimilar(); return true;
    case Qt::Key_Tab: m_sidebar->setVisible(!m_sidebar->isVisible()); return true;
    case Qt::Key_R: if (m_healMode) setHealMode(false); setCropMode(!m_cropMode); return true;
    case Qt::Key_M:   // M linear gradient, Shift+M radial gradient
        if (m_view != Loupe) showView(Loupe);
        if (m_cropMode) setCropMode(false);
        if (m_healMode) setHealMode(false);
        m_develop->addGradient(shift ? 1 : 2);
        statusBar()->showMessage(shift ? QStringLiteral("Radial gradient added: drag its handles on the photo") : QStringLiteral("Linear gradient added: drag its handles on the photo"), 2500);
        return true;
    case Qt::Key_H: if (m_view != Grid) { setHealMode(!m_healMode); return true; } return false;
    case Qt::Key_J:
        if (m_view == Grid) return false;
        m_clipping = !m_clipping;
        refreshViews();
        statusBar()->showMessage(m_clipping ? QStringLiteral("Clipping overlay on: red = blown highlights, blue = crushed shadows") : QStringLiteral("Clipping overlay off"), 2500);
        return true;
    case Qt::Key_O:
        if (m_view != Loupe) return false;
        if (m_cropMode) {
            m_cropOverlay = (m_cropOverlay + 1) % 4;
            m_loupe->setCropOverlay(m_cropOverlay);
            static const char *const names[] = {"thirds", "golden ratio", "diagonal", "grid"};
            statusBar()->showMessage(QStringLiteral("Crop overlay: %1").arg(QLatin1String(names[m_cropOverlay])), 2000);
            return true;
        }
        m_develop->toggleOverlay();
        return true;
    case Qt::Key_E: case Qt::Key_Return: case Qt::Key_Enter:
        if (m_cropMode) { setCropMode(false); return true; }
        showView(Loupe);
        return true;
    case Qt::Key_C: showView(Compare); return true;
    case Qt::Key_N: showView(Survey); return true;
    case Qt::Key_S: m_stacks->setChecked(!m_stacks->isChecked()); return true;
    case Qt::Key_I: m_info = !m_info; refreshViews(); return true;
    case Qt::Key_Backslash:   // hold to see the original; release to go back to the edit
        if (!m_before) { m_before = true; refreshViews(); statusBar()->showMessage(QStringLiteral("Before (release \\ for after)"), 1500); }
        return true;
    case Qt::Key_Equal: case Qt::Key_Plus: case Qt::Key_Minus:
        if (m_view != Loupe) return false;
        m_loupe->zoomBy(key == Qt::Key_Minus ? 0.8 : 1.25);
        return true;
    case Qt::Key_Z: case Qt::Key_Space:
        if (m_view != Loupe) showView(Loupe);
        if (currentProxyRow() >= 0 && !m_loupe->zoomed()) {   // jump to the sharpest region
            const Photo &p = m_model->photo(sourceRow(currentProxyRow()));
            m_loupe->zoomToNormalized(p.sharp >= 0 ? QPointF(p.focusX, p.focusY) : QPointF(.5, .5));
        } else {
            m_loupe->toggleZoom();
        }
        return true;
    default: return false;
    }
}

void MainWindow::timingCheck() {
    if (!m_timing.on) return;
    m_timing.maxStall = qMax(m_timing.maxStall, m_timing.tick.restart());
    if (m_timing.gridMs < 0 && m_grid->isVisible()) return;   // waits for the paint event
    if (m_timing.thumbsMs < 0) {
        const QRect r = m_grid->viewport()->rect();
        const QModelIndex a = m_grid->indexAt(r.topLeft() + QPoint(4, 4));
        if (!a.isValid()) return;
        for (int row = a.row(); row < m_filter->rowCount(); ++row) {
            if (!m_grid->visualRect(m_filter->index(row, 0)).intersects(r)) break;
            if (!m_model->hasThumb(sourceRow(row))) return;
        }
        m_timing.thumbsMs = m_timing.clock.elapsed();
    }
}

int MainWindow::photoCount() const { return m_model->rowCount(); }

QString MainWindow::timingReport() const {
    return QStringLiteral("open-timing: photos %1, grid painted %2 ms, visible thumbnails %3 ms, scan done %4 ms, analysis done %5 ms, longest GUI stall %6 ms")
        .arg(m_model->rowCount()).arg(m_timing.gridMs).arg(m_timing.thumbsMs).arg(m_timing.scanMs).arg(m_timing.analysedMs).arg(m_timing.maxStall);
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev) {
    if (m_pickSwallowRelease && obj == m_loupe && ev->type() == QEvent::MouseButtonRelease) {
        m_pickSwallowRelease = false;   // WB picking ends on press; its release must not zoom the photo
        m_pickBand = -1;
        return true;
    }
    if (m_pickMode && obj == m_loupe && m_view == Loupe) {
        if (ev->type() == QEvent::MouseButtonPress || ev->type() == QEvent::MouseMove || ev->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(ev);
            const QPointF n = m_loupe->mapToImage(me->position());
            if (ev->type() == QEvent::MouseButtonPress && me->button() == Qt::LeftButton) {
                m_pickY = me->position().y();
                m_pickBand = -1;
                const QImage base = applyGeometry(currentBase(), Adjust::parse(currentProxyRow() >= 0 ? m_model->photo(sourceRow(currentProxyRow())).develop : QString()));
                if (!base.isNull() && n.x() >= 0 && n.x() <= 1 && n.y() >= 0 && n.y() <= 1) {
                    const int cx = std::clamp(int(n.x() * base.width()), 0, base.width() - 1), cy = std::clamp(int(n.y() * base.height()), 0, base.height() - 1);
                    double sr = 0, sg = 0, sb = 0; int cnt = 0;
                    for (int y = std::max(0, cy - 2); y <= std::min(base.height() - 1, cy + 2); ++y)
                        for (int x = std::max(0, cx - 2); x <= std::min(base.width() - 1, cx + 2); ++x) {
                            const QColor c = base.pixelColor(x, y); sr += c.redF(); sg += c.greenF(); sb += c.blueF(); ++cnt;
                        }
                    sr /= cnt; sg /= cnt; sb /= cnt;
                    if (m_pickMode == 1) {
                        editDevelop([&](Adjust &a) { whiteBalanceFromPixel(a, sr, sg, sb); }, true);
                        statusBar()->showMessage(QStringLiteral("White balance set from the picked spot"), 2500);
                        setPickMode(0);
                        m_pickSwallowRelease = true;
                    } else if (m_pickMode == 3) {
                        editDevelop([&](Adjust &a) {
                            a.lensFocus = -1;
                            a.lensFocusX = std::clamp(n.x(), 0.0, 1.0);
                            a.lensFocusY = std::clamp(n.y(), 0.0, 1.0);
                            if (a.lensBlur <= 1e-3) a.lensBlur = 35;
                        }, true);
                        statusBar()->showMessage(QStringLiteral("Lens blur focus set at (%1%, %2%)").arg(int(n.x() * 100)).arg(int(n.y() * 100)), 2500);
                        setPickMode(0);
                        m_pickSwallowRelease = true;
                    } else {
                        const double mx = std::max({sr, sg, sb}), mn = std::min({sr, sg, sb}), d = mx - mn;
                        double hue = 0;
                        if (d > 1e-6) {
                            if (mx == sr) hue = 60 * std::fmod((sg - sb) / d, 6.0);
                            else if (mx == sg) hue = 60 * ((sb - sr) / d + 2);
                            else hue = 60 * ((sr - sg) / d + 4);
                        }
                        if (hue < 0) hue += 360;
                        m_pickBand = hueBand(hue);
                        m_pickStarted = false;
                    }
                }
                return true;
            }
            if (ev->type() == QEvent::MouseMove && m_pickMode == 2 && m_pickBand >= 0 && (me->buttons() & Qt::LeftButton)) {
                const double dy = m_pickY - me->position().y();
                if (std::abs(dy) >= 1) {
                    if (!m_pickStarted) { QVector<Photo> before; for (int r : targetRows()) before << m_model->photo(r); if (!before.isEmpty()) m_undo << before; m_pickStarted = true; }
                    m_develop->targetedAdjust(m_pickBand, dy * 0.5);
                    m_pickY = me->position().y();
                }
                return true;
            }
            if (ev->type() == QEvent::MouseButtonRelease) { m_pickBand = -1; return true; }
            if (ev->type() == QEvent::MouseMove) return true;
        }
    }
    if (obj == m_grid->viewport() && (ev->type() == QEvent::MouseButtonPress || ev->type() == QEvent::MouseButtonDblClick)) {
        auto *me = static_cast<QMouseEvent *>(ev);
        const QModelIndex idx = m_grid->indexAt(me->pos());
        const int star = me->button() == Qt::LeftButton && idx.isValid() ? m_gridDelegate->starAt(m_grid->visualRect(idx), me->pos()) : 0;
        if (star) {
            if (ev->type() == QEvent::MouseButtonPress) { setCurrentProxyRow(idx.row()); rateCurrent(star); }
            return true;   // a star click never opens the loupe
        }
    }
    if (ev->type() == QEvent::KeyRelease && m_before && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Backslash
        && !static_cast<QKeyEvent *>(ev)->isAutoRepeat() && obj->isWidgetType() && static_cast<QWidget *>(obj)->window() == this) {
        m_before = false; refreshViews();
        statusBar()->showMessage(QStringLiteral("After"), 1000);
        return true;
    }
    if (m_timing.on && obj == m_grid->viewport() && ev->type() == QEvent::Paint && m_timing.gridMs < 0)
        m_timing.gridMs = m_timing.clock.elapsed();
    if ((ev->type() == QEvent::KeyPress || ev->type() == QEvent::KeyRelease) && obj->isWidgetType()
        && static_cast<QWidget *>(obj)->window() == this && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Space
        && m_view == Loupe && m_loupe->zoomed()
        && (m_loupe->tool() == ImageView::Tool::Brush || m_loupe->tool() == ImageView::Tool::Heal)) {
        m_loupe->setSpaceHeld(ev->type() == QEvent::KeyPress);   // hold Space and drag to pan
        return true;
    }
    if (ev->type() == QEvent::KeyPress && obj->isWidgetType() && static_cast<QWidget *>(obj)->window() == this) {
        auto *k = static_cast<QKeyEvent *>(ev);
        QWidget *focus = QApplication::focusWidget();
        if (qobject_cast<QLineEdit *>(focus)) {
            if (k->key() == Qt::Key_Escape || k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter) {
                m_grid->setFocus();
                return true;
            }
            return false;
        }
        if (qobject_cast<QComboBox *>(focus)) return false;
        if (k->modifiers() & Qt::MetaModifier) return false;
        if ((k->modifiers() & Qt::AltModifier) && !(k->key() == Qt::Key_V && (k->modifiers() & Qt::ControlModifier))) return false;   // Ctrl+Alt+V = Previous
        return handleKey(k->key(), k->modifiers());
    }
    return QMainWindow::eventFilter(obj, ev);
}

void MainWindow::onCurrentChanged() {
    const int row = currentProxyRow();
    if (row >= 0 && row < visibleCount()) {
        const Photo &cur = m_model->photo(sourceRow(row));
        if (m_lastId >= 0 && m_lastId != cur.id) {   // remember the frame we came from, for Previous
            const int pr = m_model->rowOfId(m_lastId);
            if (pr >= 0) { m_prevId = m_lastId; m_prevDevelop = m_model->photo(pr).develop; }
        }
        m_lastId = cur.id;
        m_lastDevelop = cur.develop;
    }
    if (row >= 0 && row < visibleCount()) {
        // One-time migration: pre-0.6 masks were relative to the cropped frame; store them relative to the original.
        Photo p = m_model->photo(sourceRow(row));
        Adjust a = Adjust::parse(p.develop);
        const QImage base = currentBase();
        if (!base.isNull() && migrateMasks(a, QSizeF(base.size()))) { p.develop = a.serialize(); commit(sourceRow(row), p); }
    }
    refreshViews();
    if (row >= 0 && row < visibleCount()) m_develop->setAdjust(Adjust::parse(m_model->photo(sourceRow(row)).develop));
    syncOverlay();
    if (m_view != Grid) prefetchAround(row);
    if (m_view == Loupe) m_dwell->start();
    updateStatus();
}

// Preloads neighbours, nearest first: 2 ahead / 1 back normally, 5 / 3 in cull mode,
// so flipping either way never waits on a decode.
void MainWindow::prefetchAround(int row) {
    const int ahead = m_cull ? 5 : 2, back = m_cull ? 3 : 1;
    for (int d = 1; d <= ahead; ++d) {
        for (int r : {row + d, row - d}) {
            if (r == row - d && d > back) continue;
            if (r < 0 || r >= visibleCount()) continue;
            const Photo &p = m_model->photo(sourceRow(r));
            requestPreview(p.id, p.path);
        }
    }
}

void MainWindow::refreshViews() {
    const int row = currentProxyRow();
    updateCropReadout();
    if (m_view == Loupe) showIn(m_loupe, row);
    if (m_develop) {
        double shift = 0;
        if (m_view == Loupe && currentProxyRow() >= 0) {
            const Photo &p = m_model->photo(sourceRow(currentProxyRow()));
            const QImage base = currentBase();
            if (!base.isNull() && !p.develop.isEmpty()) {
                const QString key = QString::number(base.cacheKey()) + ':' + p.develop;
                static QString lastKey;
                static double lastShift = 0;
                if (key != lastKey) {
                    QImage small = base.scaled(200, 200, Qt::KeepAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
                    Adjust a = Adjust::parse(p.develop);
                    // Compare colour only, on the same pixels; skip expensive spatial operations.
                    a.spots.clear();
                    a.angle = a.cropL = a.cropT = a.cropR = a.cropB = 0;
                    a.rot90 = 0; a.flipH = a.flipV = false;
                    a.local.smooth = 0; a.local.clarity = 0; a.local.texture = 0;
                    a.grain = 0;
                    for (int i = int(a.masks.size()) - 1; i >= 0; --i) {
                        if (a.masks[i].type == 4) a.masks.removeAt(i);
                        else { a.masks[i].local.smooth = 0; a.masks[i].local.clarity = 0; a.masks[i].local.texture = 0; }
                    }
                    const QImage after = applyAdjust(small, a);
                    lastShift = skinHueShiftDeg(small, after);
                    lastKey = key;
                }
                shift = lastShift;
            }
        }
        m_develop->setSkinHueShift(shift);
    }
    if (m_view == Compare) { showIn(m_compareA, row); showIn(m_compareB, row + 1); }
    if (m_view == Survey) refreshSurvey();
    updateHistogram();
}

QImage MainWindow::developed(const Photo &p, const QImage &img) const {
    if (m_before || p.develop.isEmpty() || img.isNull()) return img;
    Adjust a = Adjust::parse(p.develop);
    if (m_cropMode) { a.cropL = a.cropT = a.cropR = a.cropB = 0; a.masks.clear(); }   // show the whole frame
    if (m_healMode) { a.cropL = a.cropT = a.cropR = a.cropB = 0; a.angle = 0; a.rot90 = 0; a.flipH = a.flipV = false; a.masks.clear(); }   // spots live in original-image coordinates
    else if (!m_cropMode && m_develop->currentMask() >= 0) { a.cropL = a.cropT = a.cropR = a.cropB = 0; a.angle = 0; a.rot90 = 0; a.flipH = a.flipV = false; }   // so do masks (0.6)
    const bool healSpots = !a.spots.isEmpty();
    QString healKey;
    if (healSpots && !m_before) {
        healKey = QString::number(p.id) + QLatin1Char('|') + QString::number(img.cacheKey()) + QLatin1Char('|') + p.develop
                  + (m_clipping ? QStringLiteral("|clip") : QString()) + (m_healMode ? QStringLiteral("|heal") : QString())
                  + (m_cropMode ? QStringLiteral("|crop") : QString()) + QStringLiteral("|m%1").arg(m_develop->currentMask());
        if (healKey == m_healConvKey && !m_healConv.isNull()) return m_healConv;
    }
    setPreviewHeal(true);
    QImage out = applyAdjust(img, a, photoSeed(p.path));
    setPreviewHeal(false);
    if (healSpots && healKey != m_healJobKey) {
        // Progressive heal: the coarse solve is on screen now; the full-resolution solve runs in the
        // background and replaces it when it is done, unless the photo or the edit changed meanwhile.
        m_healJobKey = healKey;
        const QImage srcCopy = img;
        const Adjust adj = a;
        const quint32 sd = photoSeed(p.path);
        const bool clip = m_clipping && !m_cropMode;
        MainWindow *self = const_cast<MainWindow *>(this);
        self->m_healSrc = srcCopy; self->m_healAdj = adj; self->m_healSeed = sd; self->m_healClip = clip;
        if (!self->m_healTimer) {
            self->m_healTimer = new QTimer(self);
            self->m_healTimer->setSingleShot(true);
            QObject::connect(self->m_healTimer, &QTimer::timeout, self, [self] {
                const QImage srcCopy = self->m_healSrc;
                const Adjust adj = self->m_healAdj;
                const quint32 sd = self->m_healSeed;
                const bool clip = self->m_healClip;
                const QString healKey = self->m_healJobKey;
                self->m_healSrc = QImage();
                previewPool().start([self, srcCopy, adj, sd, clip, healKey] {
                QImage full = applyAdjust(srcCopy, adj, sd);
                QMetaObject::invokeMethod(self, [self, full, clip, healKey] {
                    if (self->m_healJobKey != healKey) return;
                    QImage shown = full;
                    if (clip && !shown.isNull()) {
                        shown = shown.convertToFormat(QImage::Format_RGB32);
                        for (int y = 0; y < shown.height(); ++y) {
                            QRgb *row = reinterpret_cast<QRgb *>(shown.scanLine(y));
                            for (int x = 0; x < shown.width(); ++x) {
                                const int r = qRed(row[x]), g = qGreen(row[x]), b = qBlue(row[x]);
                                if (r >= 253 || g >= 253 || b >= 253) row[x] = qRgb(255, 30, 30);
                                else if (r <= 2 && g <= 2 && b <= 2) row[x] = qRgb(30, 60, 255);
                            }
                        }
                    }
                    self->m_healConvKey = healKey;
                    self->m_healConv = shown;
                    self->refreshViews();
                }, Qt::QueuedConnection);
                });
            });
        }
        self->m_healTimer->start(400);   // wait until clicks pause, so the background solve never slows a click
    }
    if (m_clipping && !m_cropMode && !out.isNull()) {
        // Clipping overlay: red where a channel is blown, blue where shadows are crushed.
        out = out.convertToFormat(QImage::Format_RGB32);
        for (int y = 0; y < out.height(); ++y) {
            QRgb *row = reinterpret_cast<QRgb *>(out.scanLine(y));
            for (int x = 0; x < out.width(); ++x) {
                const int r = qRed(row[x]), g = qGreen(row[x]), b = qBlue(row[x]);
                if (r >= 253 || g >= 253 || b >= 253) row[x] = qRgb(255, 30, 30);
                else if (r <= 2 && g <= 2 && b <= 2) row[x] = qRgb(30, 60, 255);
            }
        }
    }
    return out;
}

// Applies an edit to the current develop settings (all targeted photos get the
// current photo's result, as with the sliders) and keeps the panel in step.
void MainWindow::editDevelop(const std::function<void(Adjust &)> &fn, bool newUndoStep) {
    if (currentProxyRow() < 0) return;
    Adjust a = Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop);
    fn(a);
    const QString s = a.serialize();
    edit([s](Photo &p) { p.develop = s; }, false, newUndoStep);
    m_develop->setAdjust(a);
    if (m_cropMode) m_loupe->setCropRect(QRectF(QPointF(a.cropL / 100, a.cropT / 100), QPointF(1 - a.cropR / 100, 1 - a.cropB / 100)));
}

QImage MainWindow::currentBase() const {
    const int row = currentProxyRow();
    if (row < 0 || row >= visibleCount()) return {};
    const Photo &p = m_model->photo(sourceRow(row));
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) return it->image;
    return m_model->thumb(sourceRow(row)).toImage();
}

// A preset replaces the look but keeps each photo's own crop and straighten.
void MainWindow::applyPreset(const Preset &pr) {
    // Remember each photo's look before the preset so the Amount slider can re-apply it at any strength.
    m_presetBefore.clear();
    for (int r : targetRows()) { const Photo &ph = m_model->photo(r); m_presetBefore.insert(ph.id, ph.develop); }
    m_lastPreset = pr;
    m_develop->setPresetAmount(100);
    applyPresetAmount(100);
}

void MainWindow::applyPresetAmount(int pct) {
    if (m_lastPreset.name.isEmpty()) return;
    const Preset &pr = m_lastPreset;
    const Adjust look = scaleAdjust(pr.adjust, pct / 100.0);
    const int groups = pr.groups;
    const QHash<qint64, QString> before = m_presetBefore;
    edit([look, before, groups](Photo &ph) {
        const QString base = before.contains(ph.id) ? before.value(ph.id) : ph.develop;
        ph.develop = syncAdjust(Adjust::parse(base), look, groups & ~SyncCrop).serialize();   // only the groups the preset stored
    }, false);
    if (currentProxyRow() >= 0) m_develop->setAdjust(Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop));
    statusBar()->showMessage(QStringLiteral("Preset: %1 at %4% (%2 photo%3)").arg(pr.name).arg(pct).arg(targetRows().size()).arg(targetRows().size() == 1 ? "" : "s"), 2500);
}

void MainWindow::browsePresets(int hoverForShot, const QString &shot) {
    if (currentProxyRow() < 0) return;
    PresetBrowser dlg(currentBase(), Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop), this);
    connect(&dlg, &PresetBrowser::applied, this, &MainWindow::applyPreset);
    if (!shot.isEmpty()) {   // scripted screenshot (public samples only)
        dlg.show();
        QApplication::processEvents();
        dlg.selectIndex(hoverForShot);
        QApplication::processEvents();
        dlg.grab().save(shot);
        return;
    }
    dlg.exec();
}


// ---- 0.8 batch editing -------------------------------------------------------
QVector<int> MainWindow::selectedSourceRows() const {
    QVector<int> rows;
    for (const QModelIndex &i : m_grid->selectionModel()->selectedIndexes()) rows << m_filter->mapToSource(i).row();
    std::sort(rows.begin(), rows.end());
    return rows;
}

int MainWindow::pickGroups(const QString &title, const QString &okText, int initial) {
    QDialog dlg(this);
    dlg.setWindowTitle(title);
    auto *v = new QVBoxLayout(&dlg);
    const std::pair<int, const char *> kGroups[] = {
        {SyncLight, "Light (exposure, contrast, highlights, shadows)"},
        {SyncCurve, "Tone curve and point curve"},
        {SyncColour, "Colour, skin and split toning"},
        {SyncPresence, "Detail and effects (clarity, texture, skin smoothing, vignette, grain)"},
        {SyncCrop, "Crop, straighten, rotate and flip"},
        {SyncMasks, "Masks (local adjustments)"},
        {SyncSpots, "Spot heals"}};
    QVector<QPair<QCheckBox *, int>> boxes;
    for (const auto &g : kGroups) {
        auto *cb = new QCheckBox(QString::fromUtf8(g.second));
        cb->setChecked(initial & g.first);
        if (g.first & (SyncCrop | SyncMasks | SyncSpots))
            cb->setToolTip(QStringLiteral("Off by default: each photo usually keeps its own crop, masks and spot heals."));
        v->addWidget(cb);
        boxes.push_back({cb, g.first});
    }
    auto *all = new QHBoxLayout;
    auto *bAll = new QPushButton(QStringLiteral("Check all")), *bNone = new QPushButton(QStringLiteral("Uncheck all"));
    all->addWidget(bAll); all->addWidget(bNone); all->addStretch();
    v->addLayout(all);
    connect(bAll, &QPushButton::clicked, &dlg, [boxes] { for (const auto &b : boxes) b.first->setChecked(true); });
    connect(bNone, &QPushButton::clicked, &dlg, [boxes] { for (const auto &b : boxes) b.first->setChecked(false); });
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText(okText);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return -1;
    int groups = 0;
    for (const auto &b : boxes) if (b.first->isChecked()) groups |= b.second;
    return groups;
}

void MainWindow::copySettings() {
    const int row = currentProxyRow();
    if (row < 0) return;
    QSettings st;
    const int initial = st.value("sync/copyGroups", SyncDefault).toInt();
    const int g = pickGroups(QStringLiteral("Copy settings"), QStringLiteral("Copy"), initial);
    if (g < 0) return;
    st.setValue("sync/copyGroups", g);
    m_clipboard = m_model->photo(sourceRow(row)).develop;
    m_clipGroups = g;
    m_clipValid = true;
    statusBar()->showMessage(QStringLiteral("Copied settings. Paste with Ctrl+Shift+V."), 2500);
}

void MainWindow::pasteSettings(int groups) {
    if (!m_clipValid) { statusBar()->showMessage(QStringLiteral("Nothing copied yet (Ctrl+Shift+C)"), 2500); return; }
    QVector<int> rows = selectedSourceRows();
    if (rows.isEmpty() && currentProxyRow() >= 0) rows << sourceRow(currentProxyRow());
    if (rows.isEmpty()) return;
    if (groups < 0) {
        groups = pickGroups(QStringLiteral("Paste settings onto %1 photo%2").arg(rows.size()).arg(rows.size() == 1 ? "" : "s"),
                            QStringLiteral("Paste"), m_clipGroups);
        if (groups < 0) return;
    }
    const Adjust src = Adjust::parse(m_clipboard);
    QVector<Photo> before;
    for (int r : rows) {
        Photo ph = m_model->photo(r);
        before << ph;
        ph.develop = syncAdjust(Adjust::parse(ph.develop), src, groups).serialize();
        commit(r, ph);
    }
    m_undo << before;
    refreshViews();
    if (currentProxyRow() >= 0) m_develop->setAdjust(Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop));
    statusBar()->showMessage(QStringLiteral("Pasted settings onto %1 photo%2").arg(rows.size()).arg(rows.size() == 1 ? "" : "s"), 2500);
}

void MainWindow::applyPrevious() {
    const int row = currentProxyRow();
    if (row < 0) return;
    if (m_prevId < 0) { statusBar()->showMessage(QStringLiteral("No previous photo yet"), 2500); return; }
    const Adjust src = Adjust::parse(m_prevDevelop);
    const int groups = QSettings().value("sync/groups", SyncDefault).toInt();
    QVector<int> rows = selectedSourceRows();
    const int cur = sourceRow(row);
    if (!rows.contains(cur)) rows << cur;
    QVector<Photo> before;
    for (int r : rows) {
        Photo ph = m_model->photo(r);
        before << ph;
        ph.develop = syncAdjust(Adjust::parse(ph.develop), src, groups).serialize();
        commit(r, ph);
    }
    m_undo << before;
    refreshViews();
    m_develop->setAdjust(Adjust::parse(m_model->photo(cur).develop));
    statusBar()->showMessage(QStringLiteral("Applied the previous photo's settings"), 2500);
}

void MainWindow::setAutoSync(bool on) {
    m_autoSync = on;
    if (m_autoSyncAction && m_autoSyncAction->isChecked() != on) m_autoSyncAction->setChecked(on);
    statusBar()->showMessage(on ? QStringLiteral("Auto Sync on: edits apply to all selected photos") : QStringLiteral("Auto Sync off"), 2500);
}

// After the current photo changed from beforeDevelop, carry the same change to the other selected photos.
void MainWindow::autoSyncFrom(const QString &beforeDevelop, qint64 editedId) {
    if (!m_autoSync) return;
    const int er = m_model->rowOfId(editedId);
    if (er < 0) return;
    const QString now = m_model->photo(er).develop;
    if (now == beforeDevelop) return;
    const Adjust a0 = Adjust::parse(beforeDevelop), a1 = Adjust::parse(now);
    int changed = 0;
    auto differs = [](const Adjust &x, const Adjust &y, int g) { return syncAdjust(x, y, g).serialize() != x.serialize(); };
    for (int g : {SyncLight, SyncCurve, SyncColour, SyncPresence, SyncCrop, SyncMasks, SyncSpots})
        if (differs(a0, a1, g)) changed |= g;
    const int groups = changed & m_syncGroups;
    if (!groups) return;
    for (int r : selectedSourceRows()) {
        if (r == er) continue;
        Photo ph = m_model->photo(r);
        ph.develop = syncAdjust(Adjust::parse(ph.develop), a1, groups).serialize();
        commit(r, ph);
    }
}


QSize MainWindow::currentFullSize() const {
    const int row = currentProxyRow();
    if (row < 0 || row >= visibleCount()) return {};
    const Photo &p = m_model->photo(sourceRow(row));
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd() && it->fullSize.isValid()) return it->fullSize;
    QImageReader rd(p.path);
    QSize s = rd.size();
    if (rd.transformation() & QImageIOHandler::TransformationRotate90) s.transpose();
    return s;
}

void MainWindow::cropAction(int action) {
    if (currentProxyRow() < 0) return;
    if (action == 4) {
        const Adjust a = Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop);
        Adjust g = a; g.cropL = g.cropT = g.cropR = g.cropB = 0;
        const QSize fs = currentFullSize();
        const QSizeF frame = fs.isEmpty() ? QSizeF(m_loupe->imageSize()) : QSizeF(developedSize(g, fs));
        editDevelop([frame](Adjust &x) { swapCropOrientation(x, frame); }, true);
        const double asp = m_loupe->tool() == ImageView::Tool::Crop ? m_develop->aspect() : 0;
        if (asp > 0) m_loupe->setAspect(asp);   // dragCrop keeps the current crop's portrait or landscape orientation
    } else {
        editDevelop([action](Adjust &a) {
            if (action == 0) a.rot90 = (a.rot90 + 3) % 4;
            else if (action == 1) a.rot90 = (a.rot90 + 1) % 4;
            else if (action == 2) a.flipH = !a.flipH;
            else if (action == 3) a.flipV = !a.flipV;
        }, true);
    }
    const Adjust now = Adjust::parse(m_model->photo(sourceRow(currentProxyRow())).develop);
    if (m_cropMode) m_loupe->setCropRect(QRectF(QPointF(now.cropL / 100, now.cropT / 100), QPointF(1 - now.cropR / 100, 1 - now.cropB / 100)));
    updateCropReadout();
}

void MainWindow::updateCropReadout() {
    const int row = currentProxyRow();
    if (row < 0) return;
    const Adjust a = Adjust::parse(m_model->photo(sourceRow(row)).develop);
    const QSize fs = currentFullSize();
    if (fs.isEmpty()) return;
    const QSize out = a.isIdentity() ? fs : developedSize(a, fs);
    const bool warn = std::min(out.width(), out.height()) < 1080;
    m_develop->setCropReadout(QStringLiteral("Output: %1 × %2 px%3").arg(out.width()).arg(out.height())
                                  .arg(warn ? QStringLiteral("  ·  short side under 1080 px") : QString()), warn);
}

void MainWindow::updateHistogram() {
    if (!m_develop || !m_develop->histogram()) return;
    if (m_view != Loupe || currentProxyRow() < 0) { m_develop->histogram()->setImage({}); return; }
    m_develop->histogram()->setImage(m_loupe->imageSize().isEmpty() ? QImage() : m_loupe->shownImage());
}

void MainWindow::syncSettings(int groups) {
    // Sync works from the grid or the filmstrip selection, in any view.
    const int row = currentProxyRow();
    QVector<int> rows;
    for (const QModelIndex &i : m_grid->selectionModel()->selectedIndexes()) rows << m_filter->mapToSource(i).row();
    if (row < 0) return;
    if (rows.size() < 2) { statusBar()->showMessage(QStringLiteral("Select the photos to sync to first (Ctrl/Shift-click)"), 3000); return; }
    if (groups < 0) {
        QDialog dlg(this);
        dlg.setWindowTitle(QStringLiteral("Sync settings to %1 photos").arg(rows.size() - 1));
        auto *v = new QVBoxLayout(&dlg);
        const std::pair<int, const char *> kGroups[] = {{SyncLight, "Light (exposure, contrast, highlights, shadows)"},
            {SyncCurve, "Tone curve and point curve"}, {SyncColour, "Colour and skin"}, {SyncPresence, "Clarity, texture, skin smoothing"},
            {SyncCrop, "Crop, straighten, rotate and flip"}, {SyncMasks, "Masks (local adjustments)"}, {SyncSpots, "Spot heals"}};
        QVector<QPair<QCheckBox *, int>> boxes;
        QSettings st;
        const int last = st.value("sync/groups", SyncDefault).toInt();
        for (const auto &g : kGroups) {
            auto *cb = new QCheckBox(QString::fromUtf8(g.second));
            cb->setChecked(last & g.first);
            v->addWidget(cb);
            boxes.push_back({cb, g.first});
        }
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        v->addWidget(bb);
        connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (dlg.exec() != QDialog::Accepted) return;
        groups = 0;
        for (const auto &b : boxes) if (b.first->isChecked()) groups |= b.second;
        st.setValue("sync/groups", groups);
    }
    const Adjust src = Adjust::parse(m_model->photo(sourceRow(row)).develop);
    QVector<Photo> before;
    for (int r : rows) {
        Photo ph = m_model->photo(r);
        before << ph;
        ph.develop = syncAdjust(Adjust::parse(ph.develop), src, groups).serialize();
        commit(r, ph);
    }
    m_undo << before;
    refreshViews();
    statusBar()->showMessage(QStringLiteral("Synced settings to %1 photos").arg(rows.size() - 1), 2500);
}

void MainWindow::autoAdjust(bool whiteBalance) {
    const int row = currentProxyRow();
    if (row < 0) return;
    const Photo &p = m_model->photo(sourceRow(row));
    QImage src;
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) src = it->image;
    else src = m_model->thumb(sourceRow(row)).toImage();
    if (src.isNull()) return;
    src = src.scaled(512, 512, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    editDevelop([&](Adjust &a) { if (whiteBalance) autoWhiteBalance(a, src); else autoTone(a, src); }, true);
    statusBar()->showMessage(whiteBalance ? QStringLiteral("Auto white balance") : QStringLiteral("Auto tone"), 2000);
}

void MainWindow::setHealMode(bool on) {
    if (on && m_view != Loupe) showView(Loupe);
    if (on && m_cropMode) setCropMode(false);
    m_healMode = on;
    m_develop->setHealTool(on);
    if (on) m_develop->selectMask(-1);
    m_spotSel = -1;
    refreshViews();
    syncOverlay();
    statusBar()->showMessage(on ? QStringLiteral("Spot heal: click a blemish, or drag from it to a source. H or Esc to finish") : QStringLiteral("Spot heal off"), 2500);
}

void MainWindow::setCropMode(bool on) {
    if (on && m_view != Loupe) showView(Loupe);
    if (on && m_healMode) setHealMode(false);
    m_cropMode = on;
    m_develop->setCropTool(on);
    if (on) m_develop->selectMask(-1);
    refreshViews();
    syncOverlay();
    statusBar()->showMessage(on ? QStringLiteral("Crop: drag the handles, Ctrl+drag along a horizon to straighten, R or Enter to finish") : QStringLiteral("Crop applied"), 2500);
}

void MainWindow::syncOverlay() {
    const int row = currentProxyRow();
    if (row < 0 || row >= visibleCount() || m_before) { m_loupe->setTool(ImageView::Tool::None); return; }
    const Adjust a = Adjust::parse(m_model->photo(sourceRow(row)).develop);
    if (m_cropMode) {
        m_loupe->setAspect(m_develop->aspect());
        m_loupe->setCropRect(QRectF(QPointF(a.cropL / 100, a.cropT / 100), QPointF(1 - a.cropR / 100, 1 - a.cropB / 100)));
        if (m_loupe->tool() != ImageView::Tool::Crop) m_loupe->setTool(ImageView::Tool::Crop);
        return;
    }
    if (m_healMode) {
        QVector<ImageView::SpotView> views;
        for (const Adjust::Spot &sp : a.spots) views << ImageView::SpotView{QPointF(sp.x, sp.y), QPointF(sp.sx, sp.sy), sp.r};
        if (m_spotSel >= views.size()) m_spotSel = -1;
        m_loupe->setBrushRadius(m_develop->spotTemplate().r);
        if (m_loupe->tool() != ImageView::Tool::Heal) m_loupe->setTool(ImageView::Tool::Heal);
        m_loupe->setSpots(views, m_spotSel);
        return;
    }
    const int mi = m_develop->currentMask();
    if (mi >= 0 && mi < a.masks.size() && a.masks[mi].type >= 3) {
        if (m_loupe->tool() != ImageView::Tool::Brush) m_loupe->setTool(ImageView::Tool::Brush);
        m_loupe->setBrushRadius(m_develop->brush().size);
        QImage overlay;
        if (m_develop->overlayShown()) {
            const QImage base = currentBase();
            if (!base.isNull()) {
                const QImage ref = base.scaled(384, 384, Qt::KeepAspectRatio, Qt::FastTransformation);   // masks: original-image space
                const std::vector<float> map = maskMap(a.masks[mi], ref.width(), ref.height(), ref);
                overlay = QImage(ref.size(), QImage::Format_Alpha8);
                for (int y = 0; y < ref.height(); ++y) {
                    uchar *line = overlay.scanLine(y);
                    for (int x = 0; x < ref.width(); ++x)
                        line[x] = uchar(std::clamp(map[size_t(y) * size_t(ref.width()) + size_t(x)], 0.f, 1.f) * 255.f + .5f);
                }
            }
        }
        m_loupe->setOverlay(overlay);
        return;
    }
    if (mi >= 0 && mi < a.masks.size()) {
        m_loupe->setMask(a.masks[mi]);
        if (m_loupe->tool() != ImageView::Tool::Mask) m_loupe->setTool(ImageView::Tool::Mask);
        return;
    }
    if (m_loupe->tool() != ImageView::Tool::None) m_loupe->setTool(ImageView::Tool::None);
}

void MainWindow::showIn(ImageView *view, int proxyRow) {
    if (proxyRow < 0 || proxyRow >= visibleCount()) { view->setImage({}, {}); view->setCaption({}); return; }
    const int row = sourceRow(proxyRow);
    const Photo &p = m_model->photo(row);
    QString cap = QFileInfo(p.path).fileName();
    if (view != m_loupe) cap = (view == m_compareA ? QStringLiteral("SELECT  ") : QStringLiteral("CANDIDATE  ")) + cap;
    if (m_info) {
        if (!p.camera.isEmpty()) cap += QStringLiteral("   ·   ") + p.camera;
        if (!p.exposure.isEmpty()) cap += QStringLiteral("   ·   ") + p.exposure;
        if (!p.lens.isEmpty()) cap += QStringLiteral("   ·   ") + p.lens;
        if (p.sharp >= 0) cap += QStringLiteral("   ·   sharp %1").arg(qRound(p.sharp));
        if (p.pairId) cap += QStringLiteral("   ·   RAW+JPG");
        if (m_model->stackSize(row) > 1)
            cap += QStringLiteral("   ·   burst %1/%2").arg(m_model->stackIndex(row) + 1).arg(m_model->stackSize(row));
        if (m_before) cap += QStringLiteral("   ·   BEFORE");
    }
    if (m_cull && view == m_loupe) {
        cap = QStringLiteral("PASS %1   ·   %2 / %3   ·   %4%5   ·   ").arg(m_pass).arg(proxyRow + 1).arg(visibleCount())
                  .arg(p.flag == Flag::Pick ? QStringLiteral("PICK") : p.flag == Flag::Reject ? QStringLiteral("REJECT") : QStringLiteral("—"))
                  .arg(p.rating ? QStringLiteral("   ") + QString(p.rating, QChar(0x2605)) : QString()) + cap;
    }
    view->setCaption(cap);
    if (view->zoomed()) {
        if (auto f = m_full.constFind(p.id); f != m_full.constEnd()) {
            if (view == m_loupe) m_loupeSharp = true;
            view->setImage(developed(p, *f), f->size());
            return;
        }
    }
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) {
        if (view == m_loupe) m_loupeSharp = true;
        view->setImage(developed(p, it->image), it->fullSize);
        return;
    }
    if (view == m_loupe) m_loupeSharp = false;
    const QPixmap t = m_model->thumb(row);   // instant placeholder
    view->setImage(t.isNull() ? QImage() : developed(p, t.toImage()), {});
    requestPreview(p.id, p.path);
}

void MainWindow::refreshSurvey() {
    QVector<SurveyView::Tile> tiles;
    int current = 0;
    const int cur = currentProxyRow() >= 0 ? sourceRow(currentProxyRow()) : -1;
    for (int r : m_surveyRows) {
        const Photo &p = m_model->photo(r);
        QImage img;
        if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) img = it->image;
        else { const QPixmap t = m_model->thumb(r); img = t.isNull() ? QImage() : t.toImage(); requestPreview(p.id, p.path); }
        if (r == cur) current = int(tiles.size());
        tiles.push_back({developed(p, img), p});
    }
    m_survey->setTiles(tiles, current);
}

void MainWindow::requestPreview(qint64 id, const QString &path) {
    if (m_previews.contains(id) || m_previewPending.contains(id)) return;
    m_previewPending.insert(id, 1);
    const int edge = m_previewEdge;
    previewPool().start([this, id, path, edge] {
        imageio::Preview pv = imageio::loadPreview(path, edge);
        QMetaObject::invokeMethod(this, [this, id, pv] {
            m_previewPending.remove(id);
            m_previews.insert(id, pv);
            m_previewOrder.removeAll(id);
            m_previewOrder << id;
            evict(m_previews, m_previewOrder, kPreviewCache, kPreviewBudget, [](const imageio::Preview &x) { return qint64(x.image.sizeInBytes()); });
            refreshViews();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::requestFull(ImageView *view, int proxyRow, bool prefetchOnly) {
    if (proxyRow < 0 || proxyRow >= visibleCount()) return;
    const Photo &p = m_model->photo(sourceRow(proxyRow));
    if (m_full.contains(p.id)) {
        if (!prefetchOnly && view->zoomed()) refreshViews();
        return;
    }
    // A full decode only helps when the embedded preview is smaller than the sensor.
    if (prefetchOnly) {
        auto it = m_previews.constFind(p.id);
        if (it == m_previews.constEnd() || it->image.width() >= it->fullSize.width()) return;
    }
    if (m_fullPending.contains(p.id)) return;
    m_fullPending.insert(p.id, 1);
    const qint64 id = p.id;
    const QString path = p.path;
    // Full RAW decodes are memory-heavy (LibRaw's buffers are ~3x the image);
    // run them one at a time (LibRaw already uses all cores via OpenMP).
    fullPool().start([this, id, path] {
        QImage full = isRawSuffix(QFileInfo(path).suffix()) ? imageio::decodeFull(path) : imageio::loadPreview(path, 0).image;
        QMetaObject::invokeMethod(this, [this, id, full] {
            m_fullPending.remove(id);
            if (full.isNull()) return;
            m_full.insert(id, full);
            m_fullOrder.removeAll(id);
            m_fullOrder << id;
            evict(m_full, m_fullOrder, kFullCache, kFullBudget, [](const QImage &x) { return qint64(x.sizeInBytes()); });
            refreshViews();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::editKeywords() {
    const QVector<int> rows = targetRows();
    if (rows.isEmpty()) return;
    bool ok = false;
    const QString current = m_model->photo(rows.first()).keywords.join(QStringLiteral(", "));
    const QString text = QInputDialog::getText(this, QStringLiteral("Keywords"),
        QStringLiteral("Keywords for %1 photo%2 (comma separated):").arg(rows.size()).arg(rows.size() == 1 ? "" : "s"),
        QLineEdit::Normal, current, &ok);
    if (!ok) return;
    QStringList kws;
    for (const QString &k : text.split(',', Qt::SkipEmptyParts))
        if (!k.trimmed().isEmpty() && !kws.contains(k.trimmed())) kws << k.trimmed();
    edit([kws](Photo &p) { p.keywords = kws; }, false);
}

void MainWindow::importPreset() {
    const QStringList files = QFileDialog::getOpenFileNames(this, QStringLiteral("Import Lightroom / Camera Raw presets"),
        {}, QStringLiteral("Presets (*.xmp *.XMP)"));
    QStringList report;
    for (const QString &f : files) {
        const Preset p = importAcrPreset(f);
        if (p.name.isEmpty() || !::savePreset(p)) { report << QStringLiteral("✕ %1: unreadable").arg(QFileInfo(f).fileName()); continue; }
        report << (p.unmapped.isEmpty() ? QStringLiteral("✓ %1").arg(p.name)
                                        : QStringLiteral("✓ %1 (not yet supported: %2)").arg(p.name, p.unmapped.join(", ")));
    }
    m_develop->reloadPresets();
    if (!report.isEmpty()) QMessageBox::information(this, QStringLiteral("Presets imported"), report.join('\n'));
}

void MainWindow::savePreset() {
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("Save preset"), QStringLiteral("Preset name:"),
                                               QLineEdit::Normal, {}, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    // Pick which groups the preset stores. Crop, spots and masks start unchecked.
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Save preset"));
    auto *lay = new QVBoxLayout(&d);
    lay->addWidget(new QLabel(QStringLiteral("Preset \"%1\" stores:").arg(name.trimmed())));
    struct G { const char *label; int bit; bool on; };
    const G gs[] = {{"Light (exposure, contrast, highlights, shadows, whites, blacks)", SyncLight, true},
                    {"Tone curve", SyncCurve, true},
                    {"Colour (white balance, HSL, B&W, grading, dehaze)", SyncColour, true},
                    {"Presence and effects (clarity, texture, vignette, grain)", SyncPresence, true},
                    {"Crop and straighten", SyncCrop, false},
                    {"Masks", SyncMasks, false},
                    {"Spot heals", SyncSpots, false}};
    QVector<QCheckBox *> boxes;
    for (const G &g : gs) { auto *c = new QCheckBox(QString::fromUtf8(g.label)); c->setChecked(g.on); lay->addWidget(c); boxes << c; }
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    int groups = 0;
    for (int i = 0; i < boxes.size(); ++i) if (boxes[i]->isChecked()) groups |= gs[i].bit;
    if (!groups) return;
    Preset pr{name.trimmed(), m_develop->adjust(), {}};
    pr.groups = groups;
    ::savePreset(pr);
}

void MainWindow::exportDialog() {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Export"));
    auto *form = new QFormLayout(&d);
    auto *profile = new QComboBox;
    QVector<ExportProfile> profiles = exportProfiles();
    for (const ExportProfile &p : profiles) profile->addItem(p.name);
    auto *edge = new QSpinBox;
    edge->setRange(0, 20000); edge->setSingleStep(100); edge->setSuffix(QStringLiteral(" px")); edge->setSpecialValueText(QStringLiteral("Full size"));
    auto *quality = new QSpinBox;
    quality->setRange(1, 100);
    auto *sharpen = new QSpinBox;
    sharpen->setRange(0, 100); sharpen->setSpecialValueText(QStringLiteral("Off"));
    auto *tmpl = new QLineEdit;
    tmpl->setToolTip(QStringLiteral("{name} {date} {seq} {profile} {rating}"));
    auto *preview = new QLabel;
    preview->setStyleSheet(QStringLiteral("color:#6e708c;"));
    const Photo sample = m_model->rowCount() ? m_model->photo(currentProxyRow() >= 0 ? sourceRow(currentProxyRow()) : 0) : Photo{};
    auto updatePreview = [&] {
        ExportProfile pp = profiles[profile->currentIndex()];
        preview->setText(QStringLiteral("e.g. ") + exportBaseName(tmpl->text(), sample, pp, 1) + (pp.format == QLatin1String("tiff16") ? QStringLiteral(".tif") : QStringLiteral(".jpg")));
    };
    connect(tmpl, &QLineEdit::textChanged, &d, updatePreview);
    auto *stripGps = new QCheckBox(QStringLiteral("Remove GPS location (keeps copyright and camera info)"));
    stripGps->setToolTip(QStringLiteral("On by default, so exported photos don't reveal where they were taken."));
    auto *skinSafe = new QCheckBox(QStringLiteral("Skin-safe sharpening (sharpen edges, not skin)"));
    skinSafe->setToolTip(QStringLiteral("Screen sharpening that skips skin and flat areas, so smoothed skin stays smooth."));
    auto *which = new QComboBox;
    which->addItems({QStringLiteral("Selected photos"), QStringLiteral("Picks in view"), QStringLiteral("All photos in view"),
                     QStringLiteral("All picks (ignore filters)")});
    if (targetRows().size() <= 1) which->setCurrentIndex(1);
    auto *dir = new QLineEdit(m_exportDir);
    auto *browse = new QPushButton(QStringLiteral("…"));
    auto *dirRow = new QHBoxLayout;
    dirRow->addWidget(dir, 1);
    dirRow->addWidget(browse);
    connect(browse, &QPushButton::clicked, &d, [&] {
        const QString x = QFileDialog::getExistingDirectory(&d, QStringLiteral("Export folder"), dir->text());
        if (!x.isEmpty()) dir->setText(x);
    });
    auto *wm = new QLineEdit;
    wm->setPlaceholderText(QStringLiteral("Watermark text (optional)"));
    auto *format = new QComboBox;
    format->addItems({QStringLiteral("JPEG (8-bit)"), QStringLiteral("TIFF (16-bit, uncompressed)")});
    auto *colour = new QComboBox;
    colour->addItems({QStringLiteral("sRGB"), QStringLiteral("Adobe RGB (1998)")});
    auto *wmImg = new QLineEdit;
    wmImg->setPlaceholderText(QStringLiteral("Logo PNG (optional, transparency kept)"));
    auto *wmBrowse = new QPushButton(QStringLiteral("…"));
    auto *wmRow = new QHBoxLayout;
    wmRow->addWidget(wmImg, 1);
    wmRow->addWidget(wmBrowse);
    connect(wmBrowse, &QPushButton::clicked, &d, [&] {
        const QString x = QFileDialog::getOpenFileName(&d, QStringLiteral("Watermark PNG"), wmImg->text(), QStringLiteral("PNG (*.png)"));
        if (!x.isEmpty()) wmImg->setText(x);
    });
    auto *wmPos = new QComboBox;
    wmPos->addItems({QStringLiteral("Top left"), QStringLiteral("Top centre"), QStringLiteral("Top right"), QStringLiteral("Middle left"),
                     QStringLiteral("Centre"), QStringLiteral("Middle right"), QStringLiteral("Bottom left"), QStringLiteral("Bottom centre"),
                     QStringLiteral("Bottom right")});
    auto *wmSize = new QSpinBox;
    wmSize->setRange(2, 80); wmSize->setSuffix(QStringLiteral(" % of long edge"));
    auto *wmOpacity = new QSpinBox;
    wmOpacity->setRange(0, 100); wmOpacity->setSuffix(QStringLiteral(" % opacity"));
    auto *wmPlace = new QHBoxLayout;
    wmPlace->addWidget(wmPos); wmPlace->addWidget(wmSize); wmPlace->addWidget(wmOpacity);
    auto syncFormat = [&] { quality->setEnabled(format->currentIndex() == 0); };
    connect(format, &QComboBox::currentIndexChanged, &d, syncFormat);
    auto loadProfile = [&](int i) {
        const ExportProfile &p = profiles[i];
        wm->setText(p.watermark); edge->setValue(p.longEdge); quality->setValue(p.quality);
        sharpen->setValue(p.sharpen); tmpl->setText(p.nameTemplate);
        format->setCurrentIndex(p.format == QLatin1String("tiff16") ? 1 : 0);
        colour->setCurrentIndex(p.colour == QLatin1String("adobergb") ? 1 : 0);
        wmImg->setText(p.wmImage); wmPos->setCurrentIndex(p.wmPos); wmSize->setValue(p.wmSize); wmOpacity->setValue(p.wmOpacity);
        stripGps->setChecked(p.stripGps); skinSafe->setChecked(p.skinSafe);
        if (p.boxW > 0) edge->setToolTip(QStringLiteral("This preset writes exactly %1 x %2 px (scaled to fill, centre-cropped).").arg(p.boxW).arg(p.boxH));
        else edge->setToolTip(QStringLiteral("Long edge in pixels; 0 = full size"));
        syncFormat();
        updatePreview();
    };
    connect(profile, &QComboBox::currentIndexChanged, &d, loadProfile);
    loadProfile(0);
    form->addRow(QStringLiteral("Profile"), profile);
    form->addRow(QStringLiteral("Long edge"), edge);
    form->addRow(QStringLiteral("Format"), format);
    form->addRow(QStringLiteral("Colour space"), colour);
    form->addRow(QStringLiteral("JPEG quality"), quality);
    form->addRow(QStringLiteral("Output sharpening"), sharpen);
    form->addRow(QStringLiteral("File name"), tmpl);
    form->addRow(QString(), preview);
    form->addRow(QStringLiteral("Photos"), which);
    form->addRow(QStringLiteral("Folder"), dirRow);
    form->addRow(QStringLiteral("Watermark"), wm);
    form->addRow(QStringLiteral("Logo"), wmRow);
    form->addRow(QString(), wmPlace);
    form->addRow(QString(), stripGps);
    form->addRow(QString(), skinSafe);
    form->addRow(new QLabel(QStringLiteral("Colour profile embedded. Existing files are never overwritten.")));
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Export"));
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;

    QVector<Photo> photos;
    if (which->currentIndex() == 0) {
        for (int r : targetRows()) photos << m_model->photo(r);
    } else if (which->currentIndex() == 3) {
        for (int r = 0; r < m_model->rowCount(); ++r)
            if (m_model->photo(r).flag == Flag::Pick) photos << m_model->photo(r);
    } else {
        for (int i = 0; i < visibleCount(); ++i) {
            const Photo &p = m_model->photo(sourceRow(i));
            if (which->currentIndex() == 2 || p.flag == Flag::Pick) photos << p;
        }
    }
    if (photos.isEmpty()) { statusBar()->showMessage(QStringLiteral("Nothing to export"), 3000); return; }
    m_exportDir = dir->text();
    QSettings().setValue("export/dir", m_exportDir);
    ExportProfile prof = profiles[profile->currentIndex()];
    prof.watermark = wm->text();
    prof.longEdge = edge->value(); prof.quality = quality->value(); prof.sharpen = sharpen->value();
    prof.nameTemplate = tmpl->text();
    prof.format = format->currentIndex() == 1 ? QStringLiteral("tiff16") : QStringLiteral("jpeg");
    prof.colour = colour->currentIndex() == 1 ? QStringLiteral("adobergb") : QStringLiteral("srgb");
    prof.wmImage = wmImg->text().trimmed(); prof.wmPos = wmPos->currentIndex(); prof.wmSize = wmSize->value(); prof.wmOpacity = wmOpacity->value();
    prof.stripGps = stripGps->isChecked(); prof.skinSafe = skinSafe->isChecked();
    if (prof.boxW > 0 && edge->value() != profiles[profile->currentIndex()].longEdge) prof.boxW = prof.boxH = 0;   // user chose a long edge instead
    saveExportProfile(prof);   // remembered per profile
    auto done = std::make_shared<int>(0);
    const int total = int(photos.size());
    if (!m_exportBar) {
        m_exportBar = new QProgressBar;
        m_exportBar->setMaximumWidth(220);
        m_exportBar->setTextVisible(true);
        statusBar()->addPermanentWidget(m_exportBar);
    }
    m_exportBar->setRange(0, total);
    m_exportBar->setValue(0);
    m_exportBar->setFormat(QStringLiteral("Export %v of %m"));
    m_exportBar->show();
    const QString outDir = m_exportDir;
    int seq = 0;
    for (const Photo &p : photos) {
        ++seq;
        exportPool().start([this, p, prof, outDir, done, total, seq] {
            exportPhoto(p, prof, outDir, nullptr, seq);
            QMetaObject::invokeMethod(this, [this, done, total, outDir] {
                ++*done;
                if (m_exportBar) { m_exportBar->setValue(*done); if (*done >= total) QTimer::singleShot(4000, m_exportBar, [this] { if (m_exportBar) m_exportBar->hide(); }); }
                statusBar()->showMessage(*done < total ? QStringLiteral("Exporting %1 of %2…").arg(*done).arg(total)
                                                       : QStringLiteral("Exported %1 photo%2 to %3").arg(total).arg(total == 1 ? "" : "s").arg(outDir),
                                         *done < total ? 0 : 8000);
            }, Qt::QueuedConnection);
        });
    }
}

void MainWindow::preferences() {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Preferences"));
    auto *form = new QFormLayout(&d);
    auto *mode = new QComboBox;
    mode->addItems({QStringLiteral("Sidecar subfolder: <photo folder>/.kodawari/ (default)"),
                    QStringLiteral("Next to the photo (Lightroom & darktable compatible)"),
                    QStringLiteral("Separate mirror folder"),
                    QStringLiteral("Off (catalog only)")});
    const SidecarPolicy pol = sidecarPolicy();
    mode->setCurrentIndex(int(pol.mode));
    auto *mirror = new QLineEdit(pol.mirrorRoot.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/sidecars") : pol.mirrorRoot);
    form->addRow(QStringLiteral("XMP sidecars"), mode);
    form->addRow(QStringLiteral("Mirror folder"), mirror);
    form->addRow(new QLabel(QStringLiteral("Ratings, labels, picks, keywords and develop settings always live in the catalog.\n"
                                           "Existing Lightroom/darktable sidecars next to photos are read, never changed.\n"
                                           "Use “Sidecars → Lightroom” to copy sidecars next to the photos when you need them there.")));
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    SidecarPolicy np{SidecarMode(mode->currentIndex()), mirror->text()};
    setSidecarPolicy(np);
    QSettings s;
    s.setValue("sidecars/mode", sidecarModeName(np.mode));
    s.setValue("sidecars/mirror", np.mirrorRoot);
}

void MainWindow::sidecarsBeside() {
    QVector<int> rows = targetRows();
    if (rows.size() <= 1) { rows.clear(); for (int i = 0; i < visibleCount(); ++i) rows << sourceRow(i); }
    if (rows.isEmpty()) return;
    if (QMessageBox::question(this, QStringLiteral("Copy sidecars next to photos"),
            QStringLiteral("Write NAME.xmp and NAME.EXT.xmp next to %1 photo%2 so Lightroom and darktable can read them?\n"
                           "The photos themselves are not changed.").arg(rows.size()).arg(rows.size() == 1 ? "" : "s"))
        != QMessageBox::Yes) return;
    int ok = 0;
    for (int r : rows) {
        const Photo &p = m_model->photo(r);
        XmpMeta x; x.rating = p.rating; x.label = p.label; x.flag = p.flag; x.keywords = p.keywords; x.develop = p.develop;
        ok += writeSidecarsBeside(p.path, x);
    }
    statusBar()->showMessage(QStringLiteral("Wrote sidecars next to %1 of %2 photos").arg(ok).arg(rows.size()), 6000);
}

void MainWindow::rateCurrent(int stars) {
    const int row = currentProxyRow();
    if (row < 0 || row >= visibleCount()) return;
    const int was = m_model->photo(sourceRow(row)).rating;
    const int r = was == stars ? 0 : stars;
    edit([r](Photo &p) { p.rating = r; }, false);
}

void MainWindow::updateStatus() {
    if (!m_status) return;
    const int n = visibleCount();
    const int row = currentProxyRow();
    {
        const int r = row >= 0 && row < n ? m_model->photo(sourceRow(row)).rating : 0;
        for (int i = 0; i < m_starButtons.size(); ++i) {
            m_starButtons[i]->setText(i < r ? QStringLiteral("★") : QStringLiteral("☆"));
            m_starButtons[i]->setStyleSheet(i < r ? QStringLiteral("color:#f0b429;font-size:16px") : QStringLiteral("font-size:16px"));
        }
    }
    QString s = QStringLiteral("%1 of %2 photos").arg(n).arg(m_model->rowCount());
    const QVector<int> rows = targetRows();
    if (rows.size() > 1) s += QStringLiteral("   ·   %1 selected").arg(rows.size());
    if (row >= 0 && row < n) {
        const Photo &p = m_model->photo(sourceRow(row));
        s += QStringLiteral("   ·   %1   ·   %2").arg(QFileInfo(p.path).fileName(),
                                                    p.rating ? QString(p.rating, QChar(0x2605)) : QStringLiteral("unrated"));
        if (p.flag == Flag::Pick) s += QStringLiteral("   ·   PICK");
        if (p.flag == Flag::Reject) s += QStringLiteral("   ·   REJECT");
        if (p.label) s += QStringLiteral("   ·   ") + labelName(p.label);
        if (!p.keywords.isEmpty()) s += QStringLiteral("   ·   ") + p.keywords.join(", ");
    }
    if (m_autoAdvance && m_autoAdvance->isChecked()) s += QStringLiteral("   ·   AUTO-ADVANCE");
    switch (sidecarPolicy().mode) {
    case SidecarMode::Off: s += QStringLiteral("   ·   sidecars off"); break;
    case SidecarMode::Mirror: s += QStringLiteral("   ·   sidecars mirrored"); break;
    case SidecarMode::Beside: s += QStringLiteral("   ·   sidecars next to photos"); break;
    default: break;
    }
    m_status->setText(s);
}

bool MainWindow::scriptCommand(const QString &verb, const QString &arg) {
    if (verb == "sidebar") { m_sidebar->setVisible(arg != "0"); return true; }
    if (verb == "dev") { editDevelop([arg](Adjust &a) { a = Adjust::parse(arg); }, true); return true; }
    if (verb == "preset") {
        for (const Preset &p : builtinPresets() + loadPresets()) if (p.name == arg) { applyPreset(p); return true; }
        return false;
    }
    if (verb == "sync") { syncSettings(arg.toInt()); return true; }
    if (verb == "copy") {   // copy:<groups>  (no dialog)
        if (currentProxyRow() < 0) return false;
        m_clipboard = m_model->photo(sourceRow(currentProxyRow())).develop; m_clipGroups = arg.toInt(); m_clipValid = true; return true;
    }
    if (verb == "paste") { pasteSettings(arg.isEmpty() ? m_clipGroups : arg.toInt()); return true; }
    if (verb == "prev") { applyPrevious(); return true; }
    if (verb == "autosync") { if (!arg.isEmpty() && arg != "toggle") m_syncGroups = arg.toInt(); setAutoSync(arg == "toggle" ? !m_autoSync : true); return true; }
    if (verb == "select") {   // select:a,b,c  proxy rows; current stays the first
        const QStringList f = arg.split(',', Qt::SkipEmptyParts);
        if (f.isEmpty()) return false;
        auto *sm = m_grid->selectionModel();
        sm->select(m_filter->index(f[0].toInt(), 0), QItemSelectionModel::ClearAndSelect);
        sm->setCurrentIndex(m_filter->index(f[0].toInt(), 0), QItemSelectionModel::NoUpdate);
        for (int i = 1; i < f.size(); ++i) sm->select(m_filter->index(f[i].toInt(), 0), QItemSelectionModel::Select);
        return true;
    }
    if (verb == "develop") {   // develop:<proxy row>  prints the develop string
        const int pr = arg.toInt();
        if (pr < 0 || pr >= visibleCount()) return false;
        std::printf("develop[%d]=%s\n", pr, m_model->photo(sourceRow(pr)).develop.toUtf8().constData()); std::fflush(stdout);
        return true;
    }
    if (verb == "presetshot") { browsePresets(arg.section(',', 0, 0).toInt(), arg.section(',', 1)); return true; }
    if (verb == "section") {   // section:<text>  jump the develop sidebar to a section
        auto *c = m_develop->findChild<QComboBox *>(QStringLiteral("developSections"));
        if (!c) return false;
        for (int i = 0; i < c->count(); ++i)
            if (c->itemText(i).contains(arg, Qt::CaseInsensitive)) { c->setCurrentIndex(i); Q_EMIT c->activated(i); return true; }
        return false;
    }
    if (verb == "mask") { m_develop->selectMask(arg.toInt()); return true; }
    if (verb == "button") {   // button:<object name>  click a control in the develop panel
        for (QAbstractButton *b : m_develop->findChildren<QAbstractButton *>())
            if (b->objectName() == arg) { b->click(); return true; }
        return false;
    }
    if (verb == "idrag") {   // idrag:x0,y0,x1,y1,steps  mouse drag in image coordinates; steps 0 = click
        const QStringList f = arg.split(',');
        if (f.size() < 5) return false;
        auto at = [this](double u, double v) {
            const QPointF q = m_loupe->mapFromImage(QPointF(u, v));
            return QPointF(q.x() / m_loupe->width(), q.y() / m_loupe->height());
        };
        const QPointF p0 = at(f[0].toDouble(), f[1].toDouble()), p1 = at(f[2].toDouble(), f[3].toDouble());
        return scriptCommand(QStringLiteral("drag"), QStringLiteral("%1,%2,%3,%4,%5")
            .arg(p0.x(), 0, 'f', 6).arg(p0.y(), 0, 'f', 6).arg(p1.x(), 0, 'f', 6).arg(p1.y(), 0, 'f', 6).arg(f[4]));
    }
    if (verb == "layoutcheck") {   // report controls in the develop panel that overlap the WB picker
        QWidget *wb = m_develop->findChild<QWidget *>(QStringLiteral("wbPicker"));
        if (!wb) return false;
        const QRect wr(wb->mapTo(m_develop, QPoint(0, 0)), wb->size());
        int overlaps = 0;
        for (QWidget *w : m_develop->findChildren<QWidget *>()) {
            if (w == wb || !w->isVisible()) continue;
            if (!qobject_cast<QAbstractButton *>(w) && !qobject_cast<QComboBox *>(w) && !qobject_cast<QLabel *>(w) && !qobject_cast<QSlider *>(w)) continue;
            QRect rr(w->mapTo(m_develop, QPoint(0, 0)), w->size());
            const QRect vis = w->visibleRegion().boundingRect();
            rr = QRect(w->mapTo(m_develop, vis.topLeft()), vis.size());
            if (!vis.isEmpty() && wr.intersects(rr)) { ++overlaps; std::printf("WB picker overlaps %s\n", w->metaObject()->className()); }
        }
        std::printf("WB picker geometry %d,%d %dx%d visible=%d overlaps=%d\n", wr.x(), wr.y(), wr.width(), wr.height(), int(wb->isVisible()), overlaps);
        std::fflush(stdout);
        return overlaps == 0;
    }
    if (verb == "drag") {   // drag:x0,y0,x1,y1,steps  real mouse events on the loupe (0..1 of the widget)
        const QStringList f = arg.split(',');
        if (f.size() < 5) return false;
        auto *vp = m_loupe;
        auto at = [&](double u, double v) { return QPointF(u * vp->width(), v * vp->height()); };
        const QPointF a = at(f[0].toDouble(), f[1].toDouble()), b = at(f[2].toDouble(), f[3].toDouble());
        const int n = qMax(1, f[4].toInt());
        auto send = [&](QEvent::Type t, QPointF pt, Qt::MouseButtons bs) {
            QMouseEvent ev(t, pt, vp->mapToGlobal(pt), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, bs, Qt::NoModifier);
            QApplication::sendEvent(vp, &ev);
        };
        send(QEvent::MouseButtonPress, a, Qt::LeftButton);
        for (int i = 1; i <= n; ++i) { send(QEvent::MouseMove, a + (b - a) * (double(i) / n), Qt::LeftButton); QCoreApplication::processEvents(); }
        send(QEvent::MouseButtonRelease, b, Qt::NoButton);
        return true;
    }
    if (verb == "heal") { setHealMode(arg != "off"); return true; }
    if (verb == "spot") {   // spot:x,y  (0..1 of the original frame, automatic source)
        Adjust::Spot sp = m_develop->spotTemplate();
        sp.x = arg.section(',', 0, 0).toDouble(); sp.y = arg.section(',', 1, 1).toDouble();
        const QPointF src = autoSpotSource(currentBase(), QPointF(sp.x, sp.y), sp.r);
        sp.sx = src.x(); sp.sy = src.y();
        editDevelop([&](Adjust &a) { a.spots << sp; m_spotSel = int(a.spots.size()) - 1; }, true);
        syncOverlay();
        return true;
    }
    if (verb == "brush") {   // brush:x1,y1,x2,y2  one stroke on the selected brush mask
        const QStringList f = arg.split(',');
        if (f.size() < 4) return false;
        const QPointF a0(f[0].toDouble(), f[1].toDouble()), b0(f[2].toDouble(), f[3].toDouble());
        const DevelopPanel::BrushSettings b = m_develop->brush();
        const int i = m_develop->currentMask();
        QVector<QPointF> pts{a0};
        pts += ImageView::strokePoints(a0, b0, b.size * 0.25);
        editDevelop([&](Adjust &ad) {
            if (i < 0 || i >= ad.masks.size() || ad.masks[i].type != 3) return;
            for (const QPointF &q : pts) ad.masks[i].dabs << Adjust::Dab{q.x(), q.y(), b.size, b.flow, b.feather, b.erase};
        }, true);
        syncOverlay();
        return true;
    }
    if (verb == "auto") { autoAdjust(arg == "wb"); return true; }
    if (verb == "collect") { addToCollection(0, arg); return true; }
    if (verb == "smart") { saveSmartAlbum(arg); return true; }
    if (verb == "filter") { applyFilterState(arg); return true; }
    if (verb == "folder") { importFolder(arg); return true; }
    if (verb == "open") {
        for (const Catalog::Collection &c : m_catalog.collections())
            if (c.name == arg) { openCollection(c.id); return true; }
        return false;
    }
    return false;
}

QString MainWindow::debugState() const {
    const int row = currentProxyRow();
    QString s = QStringLiteral("view=%1 row=%2 visible=%3 selected=%4 undo=%5")
                    .arg(int(m_view)).arg(row).arg(visibleCount()).arg(targetRows().size()).arg(m_undo.size());
    if (row >= 0 && row < visibleCount()) {
        const Photo &p = m_model->photo(sourceRow(row));
        s += QStringLiteral(" file=%1 rating=%2 flag=%3 label=%4 kw=[%5] dev=[%6] zoom=%7 fullcached=%8")
                 .arg(QFileInfo(p.path).fileName()).arg(p.rating).arg(int(p.flag)).arg(p.label)
                 .arg(p.keywords.join(',')).arg(p.develop).arg(m_loupe->zoomed()).arg(m_full.contains(p.id));
        s += QStringLiteral(" pair=%1 sharp=%2 lens=[%3]").arg(QFileInfo(p.pairPath).fileName()).arg(int(p.sharp)).arg(p.lens);
    }
    s += QStringLiteral(" collections=%1 album=%2 filter=[%3]").arg(m_catalog.collections().size()).arg(m_collection).arg(filterState());
    s += QStringLiteral(" cull=%1 pass=%2 cell=%3 ").arg(m_cull).arg(m_pass).arg(m_zoomSlider->value()) + flipStats();
    s += QStringLiteral(" hl=[%1|%2] status=[%3]")
             .arg(m_collectionList->currentItem() ? m_collectionList->currentItem()->text() : QString(),
                  m_recentList->currentItem() ? m_recentList->currentItem()->text() : QString(), statusBar()->currentMessage());
    return s;
}

void MainWindow::setPickMode(int mode) {
    if (mode && m_view != Loupe) showView(Loupe);
    m_pickMode = mode;
    m_pickBand = -1;
    m_develop->setPickTool(mode);
    if (mode) m_loupe->setCursor(Qt::CrossCursor); else m_loupe->unsetCursor();
    if (mode == 1) statusBar()->showMessage(QStringLiteral("White-balance picker: click a neutral spot on the photo"), 4000);
    if (mode == 2) statusBar()->showMessage(QStringLiteral("Targeted adjustment: drag up or down on a colour to change its luminance"), 4000);
}
