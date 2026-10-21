#pragma once
#include <QColor>
#include <QIcon>

class QApplication;

// BushidOS neon: ink-black panels, cyan and magenta edges, amber stars.
namespace theme {
inline const QColor kBg{11, 11, 18};
inline const QColor kPanel{20, 20, 32};
inline const QColor kPanelHi{34, 30, 54};
inline const QColor kText{226, 228, 240};
inline const QColor kDim{110, 112, 140};
inline const QColor kCyan{0, 240, 255};
inline const QColor kMagenta{255, 43, 214};
inline const QColor kAmber{255, 190, 60};
void apply(QApplication &app);
QImage renderIcon(int size);   // こだわり glyph on a neon tile
QIcon appIcon();
}
