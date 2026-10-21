#include "photomodel.h"
#include "theme.h"
#include "thumbcache.h"
#include <QFileInfo>
#include <QPainter>
#include <QPainterPath>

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

void PhotoModel::setPhotos(QVector<Photo> photos) {
    beginResetModel();
    m_photos = std::move(photos);
    m_rowOf.clear();
    for (int i = 0; i < m_photos.size(); ++i) m_rowOf.insert(m_photos[i].id, i);
    endResetModel();
}

void PhotoModel::setPhoto(int row, const Photo &p) {
    m_photos[row] = p;
    const QModelIndex i = index(row);
    Q_EMIT dataChanged(i, i);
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
    m_pix.insert(id, img.isNull() ? QPixmap(1, 1) : QPixmap::fromImage(img));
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
    return true;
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
    if (!m_compact) {
        const QRect foot(cell.left() + 8, cell.bottom() - footer + 2, cell.width() - 16, footer - 4);
        QFont f = p->font(); f.setPointSizeF(f.pointSizeF() * 0.85); p->setFont(f);
        p->setPen(theme::kText);
        p->drawText(foot, Qt::AlignLeft | Qt::AlignTop,
                    p->fontMetrics().elidedText(idx.data().toString(), Qt::ElideMiddle, foot.width()));
        QString stars;
        for (int i = 0; i < 5; ++i) stars += i < ph.rating ? QStringLiteral("★") : QStringLiteral("·");
        p->setPen(ph.rating ? theme::kAmber : theme::kDim);
        p->drawText(foot, Qt::AlignLeft | Qt::AlignBottom, stars);
    } else if (ph.rating) {
        p->setPen(theme::kAmber);
        p->drawText(imgArea, Qt::AlignHCenter | Qt::AlignBottom, QString(ph.rating, QChar(0x2605)));
    }
    p->restore();
}
