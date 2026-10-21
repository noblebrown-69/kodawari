#pragma once
#include "imageio.h"
#include <QHash>
#include <QList>
#include <QMainWindow>
#include <functional>

class Catalog;
class ImageView;
class PhotoFilter;
class PhotoModel;
class QAction;
class QComboBox;
class QLabel;
class QListView;
class QStackedWidget;
class ThumbCache;
struct Photo;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    enum View { Grid, Loupe, Compare };
    MainWindow(Catalog &catalog, ThumbCache &thumbs);
    void importFolder(const QString &dir);
    void showView(View v);
    int visibleCount() const;
    ThumbCache &thumbs() { return m_thumbs; }

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    QWidget *buildLoupe();
    QWidget *buildCompare();
    QListView *makeFilmstrip();
    void buildToolbar();
    bool handleKey(int key, Qt::KeyboardModifiers mods);
    int currentProxyRow() const;
    int sourceRow(int proxyRow) const;
    void setCurrentProxyRow(int row);
    void move(int delta);
    void edit(const std::function<void(Photo &)> &fn, bool advance);
    void onCurrentChanged();
    void showIn(ImageView *view, int proxyRow);
    void requestPreview(qint64 id, const QString &path);
    void requestFull(ImageView *view, int proxyRow);
    void updateStatus();
    void setAutoAdvance(bool on);

    Catalog &m_catalog;
    ThumbCache &m_thumbs;
    PhotoModel *m_model;
    PhotoFilter *m_filter;
    QStackedWidget *m_stack;
    QListView *m_grid;
    QList<QListView *> m_strips;
    ImageView *m_loupe;
    ImageView *m_compareA;
    ImageView *m_compareB;
    QComboBox *m_flagBox, *m_ratingBox, *m_labelBox;
    QAction *m_autoAdvance = nullptr;
    QList<QAction *> m_viewActions;
    QLabel *m_status = nullptr;
    View m_view = Grid;
    // Loupe preview cache (embedded JPEG at native size), most recent last.
    QHash<qint64, imageio::Preview> m_previews;
    QList<qint64> m_previewOrder;
    QHash<qint64, int> m_previewPending;
    quint64 m_fullToken = 0;
};
