#include "theme.h"
#include <QApplication>
#include <QFile>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>

namespace theme {

void apply(QApplication &app) {
    app.setStyle("Fusion");
    QPalette p;
    p.setColor(QPalette::Window, kBg);
    p.setColor(QPalette::Base, kBg);
    p.setColor(QPalette::AlternateBase, kPanel);
    p.setColor(QPalette::Button, kPanel);
    p.setColor(QPalette::WindowText, kText);
    p.setColor(QPalette::Text, kText);
    p.setColor(QPalette::ButtonText, kText);
    p.setColor(QPalette::Highlight, kPanelHi);
    p.setColor(QPalette::HighlightedText, kCyan);
    p.setColor(QPalette::ToolTipBase, kPanel);
    p.setColor(QPalette::ToolTipText, kText);
    app.setPalette(p);
    app.setStyleSheet(QStringLiteral(R"(
        QWidget { background: #0b0b12; color: #e2e4f0; font-size: 10pt; }
        QToolBar { background: #12121d; border: none; border-bottom: 1px solid #ff2bd6; spacing: 6px; padding: 4px; }
        QToolButton, QPushButton { background: #141420; border: 1px solid #2a2a44; border-radius: 4px; padding: 4px 10px; }
        QToolButton:hover, QPushButton:hover { border-color: #00f0ff; color: #00f0ff; }
        QToolButton:checked { border-color: #ff2bd6; color: #ff2bd6; background: #1e1530; }
        QComboBox { background: #141420; border: 1px solid #2a2a44; border-radius: 4px; padding: 3px 8px; }
        QComboBox:hover { border-color: #00f0ff; }
        QComboBox QAbstractItemView { background: #141420; selection-background-color: #22203a; selection-color: #00f0ff; }
        QListView { background: #0b0b12; border: none; }
        QStatusBar { background: #12121d; border-top: 1px solid #00f0ff; color: #8f92b8; }
        QLabel#wordmark { color: #ff2bd6; font-size: 15pt; font-weight: 600; padding: 0 10px; background: transparent; }
        QScrollBar:vertical, QScrollBar:horizontal { background: #0b0b12; width: 10px; height: 10px; }
        QScrollBar::handle { background: #2a2a44; border-radius: 4px; min-height: 30px; min-width: 30px; }
        QScrollBar::handle:hover { background: #00f0ff; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
        QSplitter::handle { background: #1a1a2a; }
    )"));
}

QImage renderIcon(int size) {
    QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal s = size;
    QPainterPath tile;
    tile.addRoundedRect(QRectF(s * .04, s * .04, s * .92, s * .92), s * .2, s * .2);
    p.fillPath(tile, kBg);
    QLinearGradient g(0, 0, s, s);
    g.setColorAt(0, kCyan);
    g.setColorAt(1, kMagenta);
    p.setPen(QPen(QBrush(g), s * .045));
    p.drawPath(tile);
    QFont f(QStringLiteral("Noto Sans CJK JP"));
    f.setPixelSize(int(s * .19));
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    // Soft glow, then the crisp glyphs.
    const QRectF text(0, 0, s, s);
    p.setPen(QColor(255, 43, 214, 90));
    for (int dx = -2; dx <= 2; ++dx) p.drawText(text.translated(dx * s / 256, 0), Qt::AlignCenter, QStringLiteral("こだわり"));
    p.setPen(kText);
    p.drawText(text, Qt::AlignCenter, QStringLiteral("こだわり"));
    return img;
}

QIcon appIcon() {
    if (QFile::exists(QStringLiteral(":/kodawari.png"))) return QIcon(QStringLiteral(":/kodawari.png"));
    return QIcon(QPixmap::fromImage(renderIcon(256)));
}

} // namespace theme
