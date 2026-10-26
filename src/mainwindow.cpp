#include "mainwindow.h"
#include "catalog.h"
#include "exporter.h"
#include "imageview.h"
#include "panels.h"
#include "photomodel.h"
#include "theme.h"
#include "thumbcache.h"
#include "xmp.h"
#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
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
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <memory>

static constexpr int kPreviewCache = 16;
static constexpr int kFullCache = 4;

// One writer thread keeps sidecar writes for the same photo in order.
static QThreadPool &xmpPool() {
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    return pool;
}

MainWindow::MainWindow(Catalog &catalog, ThumbCache &thumbs)
    : m_catalog(catalog), m_thumbs(thumbs) {
    setWindowTitle(QStringLiteral("こだわり Kodawari"));
    setWindowIcon(theme::appIcon());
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
    m_grid->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_grid->setModel(m_filter);
    m_grid->setItemDelegate(new PhotoDelegate(QSize(232, 236), false, m_grid));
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
    buildToolbar();
    m_status = new QLabel;
    statusBar()->addWidget(m_status, 1);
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
    row->addWidget(m_loupe, 1);
    row->addWidget(m_develop);
    l->addLayout(row, 1);
    l->addWidget(makeFilmstrip());
    connect(m_loupe, &ImageView::fullResolutionWanted, this, [this] { requestFull(m_loupe, currentProxyRow()); });
    connect(m_develop, &DevelopPanel::editStarted, this, [this] {
        QVector<Photo> before;
        for (int r : targetRows()) before << m_model->photo(r);
        if (!before.isEmpty()) m_undo << before;
    });
    connect(m_develop, &DevelopPanel::adjustChanged, this, [this](const Adjust &a) {
        const QString s = a.serialize();
        edit([s](Photo &p) { p.develop = s; }, false, false);
    });
    connect(m_develop, &DevelopPanel::presetChosen, this, [this](const Preset &p) {
        const QString s = p.adjust.serialize();
        edit([s](Photo &ph) { ph.develop = s; }, false);
    });
    connect(m_develop, &DevelopPanel::importPresetRequested, this, &MainWindow::importPreset);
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
    tb->setMovable(false);
    tb->setFocusPolicy(Qt::NoFocus);
    auto *mark = new QLabel(QStringLiteral("こだわり"));
    mark->setObjectName("wordmark");
    tb->addWidget(mark);
    tb->addAction(QStringLiteral("Import…"), this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("Import folder (files stay where they are)"));
        if (!d.isEmpty()) importFolder(d);
    });
    tb->addAction(QStringLiteral("Export…"), this, &MainWindow::exportDialog);
    tb->addSeparator();
    auto *group = new QActionGroup(this);
    const QStringList names = {QStringLiteral("Grid  G"), QStringLiteral("Loupe  E"), QStringLiteral("Compare  C"),
                               QStringLiteral("Survey  N")};
    for (int i = 0; i < names.size(); ++i) {
        QAction *a = tb->addAction(names[i], this, [this, i] { showView(View(i)); });
        a->setCheckable(true);
        group->addAction(a);
        m_viewActions << a;
    }
    m_viewActions[0]->setChecked(true);
    tb->addSeparator();

    auto combo = [tb](const QStringList &items) {
        auto *c = new QComboBox;
        c->addItems(items);
        c->setFocusPolicy(Qt::NoFocus);
        tb->addWidget(c);
        return c;
    };
    m_flagBox = combo({"All flags", "Picks", "Unflagged", "Rejected", "Not rejected"});
    m_ratingBox = combo({"Any rating", "★ 1+", "★ 2+", "★ 3+", "★ 4+", "★ 5"});
    m_labelBox = combo({"Any label", "Red", "Yellow", "Green", "Blue", "Purple"});
    auto refilter = [this] { setCurrentProxyRow(qMin(qMax(currentProxyRow(), 0), visibleCount() - 1)); updateStatus(); };
    connect(m_flagBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setFlagFilter(i); refilter(); });
    connect(m_ratingBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setMinRating(i); refilter(); });
    connect(m_labelBox, &QComboBox::currentIndexChanged, this, [this, refilter](int i) { m_filter->setLabel(i); refilter(); });
    m_search = new QLineEdit;
    m_search->setPlaceholderText(QStringLiteral("Search name, keyword, camera  (Ctrl+F)"));
    m_search->setClearButtonEnabled(true);
    m_search->setMinimumWidth(240);
    tb->addWidget(m_search);
    connect(m_search, &QLineEdit::textChanged, this, [this, refilter](const QString &t) { m_filter->setSearch(t); refilter(); });

    tb->addSeparator();
    m_stacks = tb->addAction(QStringLiteral("Stacks  S"));
    m_stacks->setCheckable(true);
    m_stacks->setToolTip(QStringLiteral("Collapse bursts to their first frame"));
    connect(m_stacks, &QAction::toggled, this, [this, refilter](bool on) { m_filter->setCollapseStacks(on); refilter(); });
    m_autoAdvance = tb->addAction(QStringLiteral("Auto-advance ⇪"));
    m_autoAdvance->setCheckable(true);
    connect(m_autoAdvance, &QAction::toggled, this, [this] { updateStatus(); });
    tb->addAction(QStringLiteral("Sidecars → Lightroom"), this, &MainWindow::sidecarsBeside)
        ->setToolTip(QStringLiteral("Copy XMP sidecars next to the selected photos (or all in view) for Lightroom/darktable"));
    tb->addAction(QStringLiteral("⚙"), this, &MainWindow::preferences)->setToolTip(QStringLiteral("Preferences (Ctrl+,)"));
}

void MainWindow::importFolder(const QString &dir) {
    m_model->setPhotos(m_catalog.importFolder(dir));
    m_undo.clear();
    setWindowTitle(QStringLiteral("こだわり Kodawari — ") + QFileInfo(dir).fileName());
    setCurrentProxyRow(0);
    updateStatus();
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

void MainWindow::move(int delta) {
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
    const QString path = p.path;
    xmpPool().start([path, x] { writeXmp(path, x); });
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
        case Qt::Key_K: editKeywords(); return true;
        case Qt::Key_F: m_search->setFocus(); m_search->selectAll(); return true;
        case Qt::Key_Comma: preferences(); return true;
        case Qt::Key_E: if (shift) { exportDialog(); return true; } return false;
        case Qt::Key_C:
            if (!shift || currentProxyRow() < 0) return false;
            m_clipboard = m_model->photo(sourceRow(currentProxyRow())).develop;
            statusBar()->showMessage(QStringLiteral("Copied develop settings"), 2000);
            return true;
        case Qt::Key_V: {
            if (!shift) return false;
            const QString s = m_clipboard;
            edit([s](Photo &p) { p.develop = s; }, false);
            statusBar()->showMessage(QStringLiteral("Pasted develop settings"), 2000);
            return true;
        }
        default: return false;
        }
    }
    const bool adv = shift;   // Lightroom: Shift+key also advances
    switch (key) {
    case Qt::Key_P: edit([](Photo &p) { p.flag = Flag::Pick; }, adv); return true;
    case Qt::Key_X: edit([](Photo &p) { p.flag = Flag::Reject; }, adv); return true;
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
    case Qt::Key_G: case Qt::Key_Escape: showView(Grid); return true;
    case Qt::Key_E: case Qt::Key_Return: case Qt::Key_Enter: showView(Loupe); return true;
    case Qt::Key_C: showView(Compare); return true;
    case Qt::Key_N: showView(Survey); return true;
    case Qt::Key_S: m_stacks->setChecked(!m_stacks->isChecked()); return true;
    case Qt::Key_I: m_info = !m_info; refreshViews(); return true;
    case Qt::Key_Backslash: m_before = !m_before; refreshViews();
        statusBar()->showMessage(m_before ? QStringLiteral("Before") : QStringLiteral("After"), 1500);
        return true;
    case Qt::Key_Z: case Qt::Key_Space:
        if (m_view != Loupe) showView(Loupe);
        m_loupe->toggleZoom();
        return true;
    default: return false;
    }
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev) {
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
        if (k->modifiers() & (Qt::AltModifier | Qt::MetaModifier)) return false;
        return handleKey(k->key(), k->modifiers());
    }
    return QMainWindow::eventFilter(obj, ev);
}

void MainWindow::onCurrentChanged() {
    const int row = currentProxyRow();
    refreshViews();
    if (row >= 0 && row < visibleCount()) m_develop->setAdjust(Adjust::parse(m_model->photo(sourceRow(row)).develop));
    // Prefetch the next two so arrowing through a shoot never waits.
    if (m_view != Grid)
        for (int d = 1; d <= 2; ++d)
            if (row + d < visibleCount()) {
                const Photo &p = m_model->photo(sourceRow(row + d));
                requestPreview(p.id, p.path);
            }
    if (m_view == Loupe) m_dwell->start();
    updateStatus();
}

void MainWindow::refreshViews() {
    const int row = currentProxyRow();
    if (m_view == Loupe) showIn(m_loupe, row);
    if (m_view == Compare) { showIn(m_compareA, row); showIn(m_compareB, row + 1); }
    if (m_view == Survey) refreshSurvey();
}

QImage MainWindow::developed(const Photo &p, const QImage &img) const {
    if (m_before || p.develop.isEmpty() || img.isNull()) return img;
    return applyAdjust(img, Adjust::parse(p.develop));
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
        if (m_model->stackSize(row) > 1)
            cap += QStringLiteral("   ·   burst %1/%2").arg(m_model->stackIndex(row) + 1).arg(m_model->stackSize(row));
        if (m_before) cap += QStringLiteral("   ·   BEFORE");
    }
    view->setCaption(cap);
    if (view->zoomed()) {
        if (auto f = m_full.constFind(p.id); f != m_full.constEnd()) { view->setImage(developed(p, *f), f->size()); return; }
    }
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) {
        view->setImage(developed(p, it->image), it->fullSize);
        return;
    }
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
    QThreadPool::globalInstance()->start([this, id, path] {
        imageio::Preview pv = imageio::loadPreview(path, 0);
        QMetaObject::invokeMethod(this, [this, id, pv] {
            m_previewPending.remove(id);
            m_previews.insert(id, pv);
            m_previewOrder.removeAll(id);
            m_previewOrder << id;
            while (m_previewOrder.size() > kPreviewCache) m_previews.remove(m_previewOrder.takeFirst());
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
    QThreadPool::globalInstance()->start([this, id, path] {
        QImage full = isRawSuffix(QFileInfo(path).suffix()) ? imageio::decodeFull(path) : imageio::loadPreview(path, 0).image;
        QMetaObject::invokeMethod(this, [this, id, full] {
            m_fullPending.remove(id);
            if (full.isNull()) return;
            m_full.insert(id, full);
            m_fullOrder.removeAll(id);
            m_fullOrder << id;
            while (m_fullOrder.size() > kFullCache) m_full.remove(m_fullOrder.takeFirst());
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
    ::savePreset(Preset{name.trimmed(), m_develop->adjust(), {}});
}

void MainWindow::exportDialog() {
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("Export"));
    auto *form = new QFormLayout(&d);
    auto *profile = new QComboBox;
    const QVector<ExportProfile> profiles = builtinProfiles();
    for (const ExportProfile &p : profiles)
        profile->addItem(QStringLiteral("%1 — %2, JPEG q%3").arg(p.name, p.longEdge ? QString::number(p.longEdge) + " px" : QStringLiteral("full size")).arg(p.quality));
    auto *which = new QComboBox;
    which->addItems({QStringLiteral("Selected photos"), QStringLiteral("Picks in view"), QStringLiteral("All photos in view")});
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
    connect(profile, &QComboBox::currentIndexChanged, &d, [&](int i) { wm->setText(profiles[i].watermark); });
    form->addRow(QStringLiteral("Profile"), profile);
    form->addRow(QStringLiteral("Photos"), which);
    form->addRow(QStringLiteral("Folder"), dirRow);
    form->addRow(QStringLiteral("Watermark"), wm);
    form->addRow(new QLabel(QStringLiteral("sRGB JPEG, metadata stripped (no GPS). Existing files are never overwritten.")));
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("Export"));
    form->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;

    QVector<Photo> photos;
    if (which->currentIndex() == 0) {
        for (int r : targetRows()) photos << m_model->photo(r);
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
    auto done = std::make_shared<int>(0);
    const int total = int(photos.size());
    const QString outDir = m_exportDir;
    for (const Photo &p : photos) {
        QThreadPool::globalInstance()->start([this, p, prof, outDir, done, total] {
            exportPhoto(p, prof, outDir);
            QMetaObject::invokeMethod(this, [this, done, total, outDir] {
                ++*done;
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

void MainWindow::updateStatus() {
    if (!m_status) return;
    const int n = visibleCount();
    const int row = currentProxyRow();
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
