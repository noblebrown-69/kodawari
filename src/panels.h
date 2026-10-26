#pragma once
#include "develop.h"
#include "photo.h"
#include <QImage>
#include <QWidget>

class QComboBox;
class QLabel;
class QSlider;

// Survey (N): a burst or a selection side by side, current tile outlined.
class SurveyView : public QWidget {
    Q_OBJECT
public:
    struct Tile { QImage image; Photo photo; };
    explicit SurveyView(QWidget *parent = nullptr);
    void setTiles(const QVector<Tile> &tiles, int current);
Q_SIGNALS:
    void tileClicked(int index);
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
private:
    QRect tileRect(int i) const;
    QVector<Tile> m_tiles;
    int m_current = 0;
};

// Basic develop sliders + presets, shown beside the loupe.
class DevelopPanel : public QWidget {
    Q_OBJECT
public:
    explicit DevelopPanel(QWidget *parent = nullptr);
    void setAdjust(const Adjust &a);      // no signal
    Adjust adjust() const;
    void reloadPresets();
Q_SIGNALS:
    void editStarted();                   // slider pressed: one undo step per drag
    void adjustChanged(const Adjust &a);
    void presetChosen(const Preset &p);
    void importPresetRequested();
    void savePresetRequested();
private:
    struct Row { QSlider *slider; QLabel *value; double scale; };
    QVector<Row> m_rows;
    QComboBox *m_presets;
    QVector<Preset> m_presetList;
    bool m_quiet = false;
};
