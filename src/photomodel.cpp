#include "photomodel.h"
#include "analysis.h"
#include <QDir>
#include <QSet>
#include "theme.h"
#include "thumbcache.h"
#include <QFileInfo>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>

QColor labelColor(int label) {
    switch (label) {
    case Red: return QColor(255, 59, 92);
    case Yellow: return QColor(255, 214, 10);
    case Green: return QColor(57, 255, 136);
    case Blue: return QColor(0, 200, 255);
    case Purple: return QColor(190, 90, 255);
    default: return {};
    }
}

PhotoModel::PhotoModel(ThumbCache *thumbs, QObject *parent) : QAbstractListModel(parent), m_thumbs(thumbs) {
    connect(m_thumbs, &ThumbCache::ready, this, &PhotoModel::onThumb);
}

QVector<Photo> PhotoModel::pairRawJpeg(QVector<Photo> photos) {
    auto key = [](const Photo &p) { const QFileInfo fi(p.path); return (fi.path() + '/' + fi.completeBaseName()).toLower(); };
    QHash<QString, int> rawAt;
    for (int i = 0; i < photos.size(); ++i)
        if (isRawSuffix(QFileInfo(photos[i].path).suffix())) rawAt.insert(key(photos[i]), i);
    QVector<Photo> out;
    out.reserve(photos.size());
    QSet<int> merged;
    for (int i = 0; i < photos.size(); ++i) {
        const QString suf = QFileInfo(photos[i].path).suffix().toLower();
        if (suf != "jpg" && suf != "jpeg") continue;
        const auto r = rawAt.constFind(key(photos[i]));
        if (r == rawAt.constEnd() || photos[*r].pairId) continue;
        photos[*r].pairId = photos[i].id;
        photos[*r].pairPath = photos[i].path;
        merged.insert(i);
    }
    for (int i = 0; i < photos.size(); ++i)
        if (!merged.contains(i)) out << photos[i];
    return out;
}

QStringList PhotoModel::keywords() const {
    QSet<QString> s;
    for (const Photo &p : m_photos) for (const QString &k : p.keywords) s.insert(k);
    QStringList l(s.begin(), s.end());
    l.sort(Qt::CaseInsensitive);
    return l;
}

QStringList PhotoModel::cameras() const {
    QSet<QString> s;
    for (const Photo &p : m_photos) if (!p.camera.isEmpty()) s.insert(p.camera);
    QStringList l(s.begin(), s.end());
    l.sort();
    return l;
}

void PhotoModel::setPhotos(QVector<Photo> photos) {
    beginResetModel();
    m_pix.clear();
    m_photos = pairRawJpeg(std::move(photos));
    // Capture-time order (Lightroom's default); untimed files keep path order.
    std::stable_sort(m_photos.begin(), m_photos.end(), [](const Photo &a, const Photo &b) {
        if (!a.taken || !b.taken) return a.path < b.path;
        if (a.taken != b.taken) return a.taken < b.taken;
        if (a.subsec != b.subsec) return a.subsec < b.subsec;
        return a.path < b.path;
    });
    computeStacks();
    m_rowOf.clear();
    for (int i = 0; i < m_photos.size(); ++i) m_rowOf.insert(m_photos[i].id, i);
    endResetModel();
}

void PhotoModel::setPhoto(int row, const Photo &p) {
    m_photos[row] = p;
    const QModelIndex i = index(row);
    Q_EMIT dataChanged(i, i);
}

void PhotoModel::computeStacks() {
    const int n = int(m_photos.size());
    m_stackIndex = QVector<int>(n, 0);
    m_stackSize = QVector<int>(n, 1);
    m_stackStart = QVector<int>(n, 0);
    int start = 0;
    for (int i = 1; i <= n; ++i) {
        const bool joins = i < n && m_photos[i].taken && m_photos[i - 1].taken &&
                           m_photos[i].camera == m_photos[i - 1].camera &&
                           m_photos[i].taken - m_photos[i - 1].taken <= 2;
        if (joins) continue;
        for (int k = start; k < i; ++k) { m_stackIndex[k] = k - start; m_stackSize[k] = i - start; m_stackStart[k] = start; }
        start = i;
    }
}

bool PhotoModel::bestOfBurst(int row) const {
    if (row < 0 || row >= m_stackSize.size() || m_stackSize[row] < 2) return false;
    int best = -1;
    float bestScore = -1e9f;
    for (int k = m_stackStart[row]; k < m_stackStart[row] + m_stackSize[row]; ++k) {
        const Photo &q = m_photos[k];
        const float score = q.sharp - (q.eyes == 2 ? 1000.f : 0.f);
        if (score > bestScore) { bestScore = score; best = k; }
    }
    return best == row && m_photos[row].sharp >= 0;
}

QVector<int> PhotoModel::stackRows(int row) const {
    QVector<int> out;
    if (row < 0 || row >= m_photos.size()) return out;
    for (int k = m_stackStart[row]; k < m_stackStart[row] + m_stackSize[row]; ++k) out << k;
    return out;
}

int PhotoModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(m_photos.size()); }

QPixmap PhotoModel::thumb(int row) const {
    const Photo &p = m_photos[row];
    auto it = m_pix.constFind(p.id);
    if (it != m_pix.constEnd()) return *it;
    m_thumbs->request(p.id, p.path, p.mtime);
    return {};
}

QVariant PhotoModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_photos.size()) return {};
    const Photo &p = m_photos[index.row()];
    switch (role) {
    case Qt::DisplayRole: return QFileInfo(p.path).fileName();
    case Qt::ToolTipRole: return p.path;
    case PhotoRole: return QVariant::fromValue(p);
    case ThumbRole: return thumb(index.row());
    default: return {};
    }
}

void PhotoModel::onThumb(qint64 id, const QImage &img) {
    const auto row = m_rowOf.constFind(id);
    if (row == m_rowOf.constEnd()) return;
    // Grid cells are ~230 px; keep 320 px pixmaps so a 1,000-photo shoot stays ~250 MB.
    m_pix.insert(id, img.isNull() ? QPixmap(1, 1)
                                  : QPixmap::fromImage(img.width() > 320 || img.height() > 320
                                                           ? img.scaled(320, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation) : img));
    const QModelIndex i = index(*row);
    Q_EMIT dataChanged(i, i, {ThumbRole});
}

bool PhotoFilter::filterAcceptsRow(int row, const QModelIndex &parent) const {
    const Photo p = sourceModel()->index(row, 0, parent).data(PhotoModel::PhotoRole).value<Photo>();
    switch (m_flag) {
    case PicksOnly: if (p.flag != Flag::Pick) return false; break;
    case Unflagged: if (p.flag != Flag::None) return false; break;
    case RejectsOnly: if (p.flag != Flag::Reject) return false; break;
    case NotRejected: if (p.flag == Flag::Reject) return false; break;
    default: break;
    }
    if (p.rating < m_minRating) return false;
    if (m_label > 0 && p.label != m_label) return false;
    if (m_collapse) {
        const auto *m = static_cast<const PhotoModel *>(sourceModel());
        if (m->stackIndex(row) != 0) return false;
    }
    if (!m_keyword.isEmpty() && !p.keywords.contains(m_keyword)) return false;
    if (!m_camera.isEmpty() && p.camera != m_camera) return false;
    if (m_suggest) {
        const auto *m = static_cast<const PhotoModel *>(sourceModel());
        if (m_suggest == 1 && p.eyes != 2) return false;
        if (m_suggest == 2 && m->stackSize(row) > 1 && !m->bestOfBurst(row)) return false;
    }
    if (m_sharp > 0 && p.sharp < float(m_sharp)) return false;
    if (m_sharp < 0 && (p.sharp < 0 || p.sharp >= float(-m_sharp))) return false;
    if (m_similar && (!p.phash || hammingDistance(p.phash, m_hash) > kSimilarBits)) return false;
    if (!m_search.isEmpty()) {
        const QString hay = QFileInfo(p.path).fileName() + ' ' + p.keywords.join(' ') + ' ' + p.camera + ' ' + p.lens;
        for (const QString &w : m_search.split(' ', Qt::SkipEmptyParts))
            if (!hay.contains(w, Qt::CaseInsensitive)) return false;
    }
    return true;
}

bool PhotoFilter::lessThan(const QModelIndex &a, const QModelIndex &b) const {
    const Photo pa = a.data(PhotoModel::PhotoRole).value<Photo>(), pb = b.data(PhotoModel::PhotoRole).value<Photo>();
    switch (m_sort) {
    case ByName: return QFileInfo(pa.path).fileName().compare(QFileInfo(pb.path).fileName(), Qt::CaseInsensitive) < 0;
    case ByRating: if (pa.rating != pb.rating) return pa.rating > pb.rating; break;
    case BySharpness: if (pa.sharp != pb.sharp) return pa.sharp > pb.sharp; break;
    default: break;
    }
    return a.row() < b.row();   // capture-time order from the source
}

QRect PhotoDelegate::starRect(const QRect &itemRect, int i) const {
    const QRect cell = itemRect.adjusted(3, 3, -3, -3);
    const int sz = m_compact ? 14 : 18;
    if (m_compact) {
        const int x0 = cell.center().x() - 5 * sz / 2;
        return QRect(x0 + i * sz, cell.bottom() - 6 - sz, sz, sz);
    }
    const int foot = 34;
    return QRect(cell.left() + 6 + i * sz, cell.bottom() - foot + 14, sz, sz);
}

int PhotoDelegate::starAt(const QRect &itemRect, QPoint pos) const {
    for (int i = 0; i < 5; ++i)
        if (starRect(itemRect, i).adjusted(-1, -2, 1, 2).contains(pos)) return i + 1;
    return 0;
}

void PhotoDelegate::paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    const Photo ph = idx.data(PhotoModel::PhotoRole).value<Photo>();
    const QPixmap pix = idx.data(PhotoModel::ThumbRole).value<QPixmap>();
    const bool sel = opt.state & QStyle::State_Selected;
    const QRect cell = opt.rect.adjusted(3, 3, -3, -3);
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setRenderHint(QPainter::SmoothPixmapTransform);
    QPainterPath bg;
    bg.addRoundedRect(cell, 6, 6);
    p->fillPath(bg, sel ? theme::kPanelHi : theme::kPanel);
    if (sel) { p->setPen(QPen(theme::kCyan, 2)); p->drawPath(bg); }

    const int footer = m_compact ? 0 : 34;
    const QRect imgArea = cell.adjusted(6, 6, -6, -6 - footer);
    if (!pix.isNull() && pix.width() > 1) {
        const QSize s = pix.size().scaled(imgArea.size(), Qt::KeepAspectRatio);
        const QRect r(imgArea.center() - QPoint(s.width() / 2, s.height() / 2), s);
        p->setOpacity(ph.flag == Flag::Reject ? 0.28 : 1.0);
        p->drawPixmap(r, pix);
        p->setOpacity(1.0);
    } else {
        p->setPen(theme::kDim);
        p->drawText(imgArea, Qt::AlignCenter, pix.isNull() ? QStringLiteral("…") : QStringLiteral("no preview"));
    }

    // Flag badge, top-left.
    if (ph.flag != Flag::None) {
        const QRect b(imgArea.left(), imgArea.top(), 22, 22);
        QPainterPath c; c.addEllipse(b);
        p->fillPath(c, ph.flag == Flag::Pick ? theme::kCyan : theme::kMagenta);
        p->setPen(theme::kBg);
        QFont f = p->font(); f.setBold(true); p->setFont(f);
        p->drawText(b, Qt::AlignCenter, ph.flag == Flag::Pick ? QStringLiteral("P") : QStringLiteral("✕"));
    }
    // Label chip, top-right.
    if (ph.label != NoLabel) {
        const QRect b(imgArea.right() - 14, imgArea.top() + 4, 14, 14);
        QPainterPath c; c.addRoundedRect(b, 3, 3);
        p->fillPath(c, labelColor(ph.label));
    }
    // Stack badge, bottom-right of the image: position in burst / burst size.
    const auto *pm = qobject_cast<const PhotoModel *>(idx.model()) ? static_cast<const PhotoModel *>(idx.model()) : nullptr;
    int srow = idx.row();
    if (!pm) {
        if (auto *proxy = qobject_cast<const QSortFilterProxyModel *>(idx.model())) {
            pm = qobject_cast<const PhotoModel *>(proxy->sourceModel());
            srow = proxy->mapToSource(idx).row();
        }
    }
    if (pm && pm->stackSize(srow) > 1) {
        p->save();
        const QString t = QStringLiteral("%1/%2").arg(pm->stackIndex(srow) + 1).arg(pm->stackSize(srow));
        QFont f = p->font(); f.setPointSizeF(f.pointSizeF() * 0.8); f.setBold(true); p->setFont(f);
        const int w = p->fontMetrics().horizontalAdvance(t) + 10;
        const QRect b(imgArea.right() - w, imgArea.bottom() - 18, w, 18);
        QPainterPath c; c.addRoundedRect(b, 4, 4);
        p->fillPath(c, QColor(0, 0, 0, 170));
        p->setPen(theme::kCyan);
        p->drawText(b, Qt::AlignCenter, t);
        p->restore();
    }
    // RAW+JPEG pair and soft-focus badges, bottom-left.
    {
        int x = imgArea.left();
        auto badge = [&](const QString &t, const QColor &c) {
            p->save();
            QFont f = p->font(); f.setPointSizeF(f.pointSizeF() * 0.75); f.setBold(true); p->setFont(f);
            const int w = p->fontMetrics().horizontalAdvance(t) + 10;
            const QRect b(x, imgArea.bottom() - 18, w, 18);
            QPainterPath c2; c2.addRoundedRect(b, 4, 4);
            p->fillPath(c2, QColor(0, 0, 0, 170));
            p->setPen(c);
            p->drawText(b, Qt::AlignCenter, t);
            p->restore();
            x += w + 4;
        };
        if (ph.pairId) badge(QStringLiteral("RAW+JPG"), theme::kText);
        if (ph.sharp >= 0 && ph.sharp < 40) badge(QStringLiteral("BLURRY"), theme::kAmber);
        if (ph.eyes == 2) badge(QStringLiteral("BLINK"), theme::kAmber);
        if (pm && pm->bestOfBurst(srow)) badge(QStringLiteral("BEST OF SERIES"), theme::kCyan);   // suggestion only
    }
    if (!m_compact) {
        const QRect foot(cell.left() + 8, cell.bottom() - footer + 2, cell.width() - 16, footer - 4);
        QFont f = p->font(); f.setPointSizeF(f.pointSizeF() * 0.85); p->setFont(f);
        p->setPen(theme::kText);
        p->drawText(foot, Qt::AlignLeft | Qt::AlignTop,
                    p->fontMetrics().elidedText(idx.data().toString(), Qt::ElideMiddle, foot.width()));
    }
    // Five-star strip on every cell: click a star to rate, click it again to clear.
    {
        p->save();
        QFont f = p->font(); f.setPixelSize(m_compact ? 13 : 16); p->setFont(f);
        if (m_compact) {
            const QRect strip = starRect(opt.rect, 0).united(starRect(opt.rect, 4)).adjusted(-3, 0, 3, 0);
            QPainterPath c; c.addRoundedRect(strip, 4, 4);
            p->fillPath(c, QColor(0, 0, 0, 140));
        }
        for (int i = 0; i < 5; ++i) {
            const bool on = i < ph.rating;
            p->setPen(on ? theme::kAmber : QColor(150, 150, 150, 150));
            p->drawText(starRect(opt.rect, i), Qt::AlignCenter, on ? QStringLiteral("★") : QStringLiteral("☆"));
        }
        p->restore();
    }
    p->restore();
}
