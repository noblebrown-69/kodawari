#include "mainwindow.h"
#include "catalog.h"
#include "imageview.h"
#include "photomodel.h"
#include "theme.h"
#include "thumbcache.h"
#include "xmp.h"
#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QThreadPool>
#include <QToolBar>
#include <QVBoxLayout>

static constexpr int kPreviewCache = 16;

MainWindow::MainWindow(Catalog &catalog, ThumbCache &thumbs)
    : m_catalog(catalog), m_thumbs(thumbs) {
    setWindowTitle(QStringLiteral("こだわり Kodawari"));
    setWindowIcon(theme::appIcon());
    resize(1500, 950);

    m_model = new PhotoModel(&m_thumbs, this);
    m_filter = new PhotoFilter(this);
    m_filter->setSourceModel(m_model);

    m_grid = new QListView;
    m_grid->setViewMode(QListView::IconMode);
    m_grid->setResizeMode(QListView::Adjust);
    m_grid->setMovement(QListView::Static);
    m_grid->setUniformItemSizes(true);
    m_grid->setSelectionMode(QAbstractItemView::SingleSelection);
    m_grid->setModel(m_filter);
    m_grid->setItemDelegate(new PhotoDelegate(QSize(232, 236), false, m_grid));
    m_grid->setSpacing(2);
    connect(m_grid, &QListView::doubleClicked, this, [this] { showView(Loupe); });

    m_stack = new QStackedWidget;
    m_stack->addWidget(m_grid);
    m_stack->addWidget(buildLoupe());
    m_stack->addWidget(buildCompare());
    setCentralWidget(m_stack);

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
    m_loupe = new ImageView;
    l->addWidget(m_loupe, 1);
    l->addWidget(makeFilmstrip());
    connect(m_loupe, &ImageView::fullResolutionWanted, this, [this] { requestFull(m_loupe, currentProxyRow()); });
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
    tb->addSeparator();
    auto *group = new QActionGroup(this);
    const QStringList names = {QStringLiteral("Grid  G"), QStringLiteral("Loupe  E"), QStringLiteral("Compare  C")};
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

    tb->addSeparator();
    m_autoAdvance = tb->addAction(QStringLiteral("Auto-advance ⇪"));
    m_autoAdvance->setCheckable(true);
    connect(m_autoAdvance, &QAction::toggled, this, [this] { updateStatus(); });
}

void MainWindow::importFolder(const QString &dir) {
    m_model->setPhotos(m_catalog.importFolder(dir));
    setWindowTitle(QStringLiteral("こだわり Kodawari — ") + QFileInfo(dir).fileName());
    setCurrentProxyRow(0);
    updateStatus();
}

int MainWindow::visibleCount() const { return m_filter->rowCount(); }
int MainWindow::currentProxyRow() const { return m_grid->selectionModel()->currentIndex().row(); }
int MainWindow::sourceRow(int proxyRow) const {
    return m_filter->mapToSource(m_filter->index(proxyRow, 0)).row();
}

void MainWindow::setCurrentProxyRow(int row) {
    if (row < 0 || row >= visibleCount()) { onCurrentChanged(); return; }
    const QModelIndex i = m_filter->index(row, 0);
    m_grid->selectionModel()->setCurrentIndex(i, QItemSelectionModel::ClearAndSelect);
    m_grid->scrollTo(i);
    for (auto *s : m_strips) s->scrollTo(i, QAbstractItemView::PositionAtCenter);
}

void MainWindow::move(int delta) {
    const int n = visibleCount();
    if (n == 0) return;
    setCurrentProxyRow(qBound(0, currentProxyRow() + delta, n - 1));
}

void MainWindow::showView(View v) {
    m_view = v;
    m_stack->setCurrentIndex(int(v));
    m_viewActions[int(v)]->setChecked(true);
    if (v == Grid) m_grid->setFocus();
    onCurrentChanged();
}

void MainWindow::setAutoAdvance(bool on) { m_autoAdvance->setChecked(on); }

void MainWindow::edit(const std::function<void(Photo &)> &fn, bool advance) {
    const int prow = currentProxyRow();
    if (prow < 0) return;
    const int row = sourceRow(prow);
    Photo p = m_model->photo(row);
    fn(p);
    m_model->setPhoto(row, p);
    m_catalog.update(p);
    XmpMeta x;
    x.rating = p.rating;
    x.label = p.label;
    x.flag = p.flag;
    const QString path = p.path;
    QThreadPool::globalInstance()->start([path, x] { writeXmp(path, x); });

    // If the edit filtered the photo out, the next one slides into this slot.
    const bool stillVisible = m_filter->mapFromSource(m_model->index(row)).isValid();
    if (!stillVisible) setCurrentProxyRow(qMin(prow, visibleCount() - 1));
    else if (advance || m_autoAdvance->isChecked()) move(1);
    updateStatus();
}

bool MainWindow::handleKey(int key, Qt::KeyboardModifiers mods) {
    const bool adv = mods & Qt::ShiftModifier;   // Lightroom: Shift+key also advances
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
    case Qt::Key_CapsLock: setAutoAdvance(!m_autoAdvance->isChecked()); return true;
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
        if (k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return false;
        if (qobject_cast<QComboBox *>(QApplication::focusWidget())) return false;
        return handleKey(k->key(), k->modifiers());
    }
    return QMainWindow::eventFilter(obj, ev);
}

void MainWindow::onCurrentChanged() {
    const int row = currentProxyRow();
    if (m_view == Loupe) showIn(m_loupe, row);
    if (m_view == Compare) { showIn(m_compareA, row); showIn(m_compareB, row + 1); }
    // Prefetch the next two so arrowing through a shoot never waits.
    if (m_view != Grid)
        for (int d = 1; d <= 2; ++d)
            if (row + d < visibleCount()) {
                const Photo &p = m_model->photo(sourceRow(row + d));
                requestPreview(p.id, p.path);
            }
    updateStatus();
}

void MainWindow::showIn(ImageView *view, int proxyRow) {
    if (proxyRow < 0 || proxyRow >= visibleCount()) { view->setImage({}, {}); view->setCaption({}); return; }
    const int row = sourceRow(proxyRow);
    const Photo &p = m_model->photo(row);
    if (view->zoomed()) view->toggleZoom();
    QString cap = QFileInfo(p.path).fileName();
    if (view != m_loupe) cap = (view == m_compareA ? QStringLiteral("SELECT  ") : QStringLiteral("CANDIDATE  ")) + cap;
    view->setCaption(cap);
    if (auto it = m_previews.constFind(p.id); it != m_previews.constEnd()) {
        view->setImage(it->image, it->fullSize);
        return;
    }
    const QPixmap t = m_model->thumb(row);   // instant placeholder
    view->setImage(t.isNull() ? QImage() : t.toImage(), {});
    requestPreview(p.id, p.path);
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
            onCurrentChanged();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::requestFull(ImageView *view, int proxyRow) {
    if (proxyRow < 0 || proxyRow >= visibleCount()) return;
    const Photo &p = m_model->photo(sourceRow(proxyRow));
    const quint64 token = ++m_fullToken;
    const qint64 id = p.id;
    const QString path = p.path;
    QThreadPool::globalInstance()->start([this, view, token, id, path] {
        QImage full = imageio::decodeFull(path);
        QMetaObject::invokeMethod(this, [this, view, token, id, full] {
            if (token != m_fullToken || full.isNull()) return;
            if (auto it = m_previews.find(id); it != m_previews.end()) { it->image = full; it->fullSize = full.size(); }
            view->upgrade(full);
        }, Qt::QueuedConnection);
    });
}

void MainWindow::updateStatus() {
    if (!m_status) return;
    const int n = visibleCount();
    const int row = currentProxyRow();
    QString s = QStringLiteral("%1 of %2 photos").arg(n).arg(m_model->rowCount());
    if (row >= 0 && row < n) {
        const Photo &p = m_model->photo(sourceRow(row));
        s += QStringLiteral("   ·   %1   ·   %2").arg(QFileInfo(p.path).fileName(),
                                                    p.rating ? QString(p.rating, QChar(0x2605)) : QStringLiteral("unrated"));
        if (p.flag == Flag::Pick) s += QStringLiteral("   ·   PICK");
        if (p.flag == Flag::Reject) s += QStringLiteral("   ·   REJECT");
        if (p.label) s += QStringLiteral("   ·   ") + labelName(p.label);
    }
    if (m_autoAdvance && m_autoAdvance->isChecked()) s += QStringLiteral("   ·   AUTO-ADVANCE");
    m_status->setText(s);
}
