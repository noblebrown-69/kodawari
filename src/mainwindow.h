#pragma once
#include "develop.h"
#include "imageio.h"
#include "photo.h"
#include <QHash>
#include <QList>
#include <QElapsedTimer>
#include <QMainWindow>
#include <atomic>
#include <functional>

class Catalog;
class DevelopPanel;
class ImageView;
class PhotoFilter;
class PhotoModel;
class QAction;
class QComboBox;
class QDockWidget;
class QFileSystemModel;
class QFileSystemWatcher;
class QListWidget;
class QMenu;
class QTreeView;
class QLabel;
class QLineEdit;
class QListView;
class QStackedWidget;
class QTimer;
class SurveyView;
class ThumbCache;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    enum View { Grid, Loupe, Compare, Survey };
    MainWindow(Catalog &catalog, ThumbCache &thumbs);
    ~MainWindow() override;
    void importFolder(const QString &dir, bool sync = false);
    void showView(View v);
    int visibleCount() const;
    QString debugState() const;   // for --script checks
    QString flipStats() const;    // loupe flip latency: n, median, p95, preview hit rate
    // --script verbs: collect:NAME, smart:NAME, open:NAME, folder:PATH, filter:STATE, rate:N
    bool scriptCommand(const QString &verb, const QString &arg);
    bool pressKey(int key) { return handleKey(key, Qt::NoModifier); }   // self-test

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;
    void setPickMode(int mode);           // 0 off, 1 WB eyedropper, 2 targeted-adjust drag
    int m_pickMode = 0, m_pickBand = -1;
    double m_pickY = 0;
    bool m_pickStarted = false;
    bool m_pickSwallowRelease = false;

private:
    QWidget *buildLoupe();
    QWidget *buildCompare();
    QListView *makeFilmstrip();
    void buildToolbar();
    bool handleKey(int key, Qt::KeyboardModifiers mods);
    int currentProxyRow() const;
    int sourceRow(int proxyRow) const;
    QVector<int> targetRows() const;      // source rows an edit applies to
    void setCurrentProxyRow(int row);
    void move(int delta);
    void edit(const std::function<void(Photo &)> &fn, bool advance, bool newUndoStep = true);
    void commit(int row, const Photo &p);
    void undo();
    void onCurrentChanged();
    void refreshViews();
    void setCropMode(bool on);
    void syncOverlay();
    void editDevelop(const std::function<void(Adjust &)> &fn, bool newUndoStep);
    void autoAdjust(bool whiteBalance);
    void applyPreset(const Preset &p);
    void applyPresetAmount(int pct);
    void browsePresets(int hoverForShot = -1, const QString &shot = {});
    void syncSettings(int groups = -1);   // -1: ask
    // 0.8 batch editing. pickGroups shows the checkbox picker; -1 = cancelled.
    int pickGroups(const QString &title, const QString &okText, int initial);
    void copySettings();                  // Ctrl+Shift+C: picker, then remember the chosen groups
    void pasteSettings(int groups = -1);  // Ctrl+Shift+V: picker (or given groups), onto the selection
    void applyPrevious();                 // settings of the frame edited or viewed before this one
    void setAutoSync(bool on);
    QVector<int> selectedSourceRows() const;
    void autoSyncFrom(const QString &beforeDevelop, qint64 editedId);
    void cropAction(int action);
    void updateCropReadout();
    void updateHistogram();
    QSize currentFullSize() const;
    int m_cropOverlay = 0;
    bool m_clipping = false;          // J: clipping overlay
    QImage currentBase() const;
    void showIn(ImageView *view, int proxyRow);
    QImage developed(const Photo &p, const QImage &img) const;
    void requestPreview(qint64 id, const QString &path);
    void requestFull(ImageView *view, int proxyRow, bool prefetchOnly = false);
    void refreshSurvey();
    void updateStatus();
    void editKeywords();
    void importPreset();
    void savePreset();
    void exportDialog();
    void preferences();
    void sidecarsBeside();
    void buildSidebar();
    void refreshSidebar();
    void highlightSidebar();
    void setCullMode(bool on);   // F11: full-screen first-pass cull
    void setPass(int pass);      // Ctrl+1 all, Ctrl+2 picks, Ctrl+3 rated picks
    void setGridCell(int width);
    void prefetchAround(int row);
    void refreshFilterChoices();
    void setPhotos(const QVector<Photo> &photos);
    void rescanFolder();
    static QStringList photoFilesIn(const QString &dir);
    void startAnalysis();
    void startEyeCheck();
    void findSimilar();
    void openCollection(qint64 id);
    QString filterState() const;
    void applyFilterState(const QString &state);
    void saveSmartAlbum(QString name = {});
    void addToCollection(qint64 cid, QString name = {});
    void contextMenu(const QPoint &globalPos);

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
    SurveyView *m_survey;
    DevelopPanel *m_develop = nullptr;
    QComboBox *m_flagBox, *m_ratingBox, *m_labelBox, *m_keywordBox, *m_cameraBox, *m_sharpBox, *m_suggestBox = nullptr, *m_sortBox, *m_showBox = nullptr;
    QList<class QToolButton *> m_starButtons;
    QList<QAction *> m_advancedActions;   // hidden until the Advanced toggle is on
    void setAdvanced(bool on);
public:
    void showQuickTour();
private:   // rating strip in the status bar (loupe and cull too)
    void rateCurrent(int stars);   // same star again clears
    QAction *m_similar = nullptr;
    QMenu *m_recentMenu = nullptr;
    QListWidget *m_recentList = nullptr, *m_collectionList = nullptr;
    QTreeView *m_tree = nullptr;
    QFileSystemModel *m_fs = nullptr;
    QDockWidget *m_sidebar = nullptr;
    QFileSystemWatcher *m_watcher = nullptr;
    // Open-folder timing (KODAWARI_TIMING=1, or the perf self-test): open -> grid painted ->
    // visible thumbnails -> analysis done, plus the longest GUI-thread stall in between.
    struct OpenTiming { QElapsedTimer clock, tick; qint64 gridMs = -1, thumbsMs = -1, scanMs = -1, analysedMs = -1, maxStall = 0; bool on = false; };
    OpenTiming m_timing;
    class QTimer *m_timingTick = nullptr;
    void timingCheck();
public:
    QString timingReport() const;
    int photoCount() const;
    bool timingDone() const { return m_timing.thumbsMs >= 0 && m_timing.scanMs >= 0 && m_timing.analysedMs >= 0; }
private:
    std::atomic<int> m_scanGen{0};   // folder scans run off the GUI thread; a newer one cancels older
    void scanFolder(const QString &canon, bool rescan, bool sync);
    void finishScan(const QString &canon, bool rescan, qint64 startedMs, const QVector<struct Catalog_ScanRec> &recs);
    QTimer *m_rescan = nullptr;
    QTimer *m_spotDragTimer = nullptr;   // coalesces heal source drags to one render per 30 ms
    int m_dragSpot = -1;
    QPointF m_dragSrc;
    QString m_folder;
    bool m_cull = false;
    int m_pass = 1;
    bool m_cullWasMax = false, m_cullAuto = false;
    QByteArray m_cullState;
    QElapsedTimer m_flipClock;
    bool m_flipPending = false, m_loupeSharp = false;
    QVector<double> m_flipMs;
    int m_flipHits = 0;
    int m_previewEdge = 2560;
    class PhotoDelegate *m_gridDelegate = nullptr;
    class QSlider *m_zoomSlider = nullptr;
    QStringList m_folderFiles;
    qint64 m_collection = 0;
    std::atomic<int> m_analysisGen{0}, m_eyeGen{0};
    QLineEdit *m_search;
    QAction *m_autoAdvance = nullptr;
    QAction *m_stacks = nullptr;
    QList<QAction *> m_viewActions;
    QLabel *m_status = nullptr;
    QTimer *m_dwell;
    View m_view = Grid;
    bool m_cropMode = false;          // R: on-image crop
    bool m_healMode = false;          // H: spot heal (shows the whole original frame)
    int m_spotSel = -1;
    void setHealMode(bool on);
    mutable QString m_healJobKey, m_healConvKey;   // progressive heal: background full-resolution solve
    mutable QImage m_healConv;
    mutable QTimer *m_healTimer = nullptr;
    mutable QImage m_healSrc;
    mutable Adjust m_healAdj;
    mutable quint32 m_healSeed = 0;
    mutable bool m_healClip = false;
    bool m_before = false;            // "\" before/after
    bool m_info = true;               // "I" info overlay
    QVector<int> m_surveyRows;        // source rows shown in survey
    QString m_clipboard;              // copied develop settings
    int m_clipGroups = 0;             // groups chosen when copying
    bool m_clipValid = false;
    bool m_autoSync = false;
    int m_syncGroups = 15;            // Auto Sync groups (default: all but crop, masks, spots)
    QString m_prevDevelop;            // develop string of the previously viewed frame
    QString m_prevBefore;             // ... and what it had before its last edit
    qint64 m_prevId = -1, m_lastId = -1;
    QString m_lastDevelop;
    class QProgressBar *m_exportBar = nullptr;
    class QAction *m_autoSyncAction = nullptr;
    QVector<QVector<Photo>> m_undo;   // each step: photos before the edit
    // Loupe preview cache (embedded JPEG at native size), most recent last.
    QHash<qint64, imageio::Preview> m_previews;
    QList<qint64> m_previewOrder;
    QHash<qint64, int> m_previewPending;
    // Full-resolution decodes, prefetched after a short dwell in the loupe.
    QHash<qint64, QImage> m_full;
    QList<qint64> m_fullOrder;
    QHash<qint64, int> m_fullPending;
    QString m_exportDir;
    Preset m_lastPreset;
    QHash<qint64, QString> m_presetBefore;
};
