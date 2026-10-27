#pragma once
#include "photo.h"
#include <QAbstractListModel>
#include <QHash>
#include <QPixmap>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QVector>

class ThumbCache;

class PhotoModel : public QAbstractListModel {
    Q_OBJECT
public:
    enum Roles { PhotoRole = Qt::UserRole + 1, ThumbRole };
    PhotoModel(ThumbCache *thumbs, QObject *parent = nullptr);
    void setPhotos(QVector<Photo> photos);
    const Photo &photo(int row) const { return m_photos[row]; }
    int rowOfId(qint64 id) const { return m_rowOf.value(id, -1); }
    void setPhoto(int row, const Photo &p);
    QVector<Photo> photos() const { return m_photos; }
    QStringList keywords() const;   // all keywords in use, sorted
    QStringList cameras() const;
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QPixmap thumb(int row) const;
    bool hasThumb(int row) const { return row >= 0 && row < m_photos.size() && m_pix.contains(m_photos[row].id); }
    // Bursts: consecutive frames from one camera <= 2 s apart form a stack.
    int stackIndex(int row) const { return m_stackIndex.value(row); }
    int stackSize(int row) const { return m_stackSize.value(row, 1); }
    QVector<int> stackRows(int row) const;
    // Suggested keeper of a burst: sharpest frame without a blink (suggestion only; never rates).
    bool bestOfBurst(int row) const;
private:
    void computeStacks();
    QVector<int> m_stackIndex, m_stackSize, m_stackStart;
    void onThumb(qint64 id, const QImage &img);
public:
    // RAW+JPEG twins (same folder and base name) collapse into the RAW row.
    static QVector<Photo> pairRawJpeg(QVector<Photo> photos);
private:
    ThumbCache *m_thumbs;
    QVector<Photo> m_photos;
    QHash<qint64, int> m_rowOf;
    mutable QHash<qint64, QPixmap> m_pix;
};

// Lightroom-style library filter: flag, minimum rating, colour label.
class PhotoFilter : public QSortFilterProxyModel {
    Q_OBJECT
public:
    enum FlagFilter { AllFlags, PicksOnly, Unflagged, RejectsOnly, NotRejected };
    using QSortFilterProxyModel::QSortFilterProxyModel;
    void setFlagFilter(int f) { m_flag = f; invalidateFilter(); }
    void setMinRating(int r) { m_minRating = r; invalidateFilter(); }
    void setLabel(int l) { m_label = l; invalidateFilter(); }
    void setSearch(const QString &s) { m_search = s.trimmed(); invalidateFilter(); }
    void setCollapseStacks(bool on) { m_collapse = on; invalidateFilter(); }
    void setKeyword(const QString &k) { m_keyword = k; invalidateFilter(); }
    void setCamera(const QString &c) { m_camera = c; invalidateFilter(); }
    // Sharpness: 0 any, >0 minimum score, <0 only frames softer than -value.
    void setSharpness(int s) { m_sharp = s; invalidateFilter(); }
    // Cull suggestions: 0 off, 1 only blinks, 2 only the best frame of each burst (singles pass).
    void setSuggest(int s) { m_suggest = s; invalidateFilter(); }
    void setSimilarTo(bool on, quint64 hash = 0) { m_similar = on; m_hash = hash; invalidateFilter(); }
    bool similarActive() const { return m_similar; }
    enum SortMode { ByTime, ByName, ByRating, BySharpness };
    void setSortMode(int m) { m_sort = m; invalidate(); sort(0); }
    bool collapseStacks() const { return m_collapse; }
    void refilter() { invalidateFilter(); }
protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &a, const QModelIndex &b) const override;
private:
    QString m_keyword, m_camera;
    int m_sharp = 0, m_sort = ByTime, m_suggest = 0;
    bool m_similar = false;
    quint64 m_hash = 0;
    int m_flag = AllFlags, m_minRating = 0, m_label = 0;
    QString m_search;
    bool m_collapse = false;
};

// Draws a cell: thumbnail, pick/reject flag, stars, label chip, file name.
class PhotoDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    PhotoDelegate(QSize cell, bool compact, QObject *parent = nullptr)
        : QStyledItemDelegate(parent), m_cell(cell), m_compact(compact) {}
    void setCell(QSize s) { m_cell = s; }
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return m_cell; }
    // Clickable star i (0..4) inside an item rect; starAt returns 1..5 or 0 when pos misses the strip.
    QRect starRect(const QRect &itemRect, int i) const;
    int starAt(const QRect &itemRect, QPoint pos) const;
private:
    QSize m_cell;
    bool m_compact;
};

QColor labelColor(int label);
