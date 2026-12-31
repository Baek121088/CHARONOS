#pragma once

#include "model/PenShaping.h"

#include <QFrame>

class QCheckBox;
class QComboBox;
class QSlider;
class QSpinBox;
class PenPreview;

// Item #29: popup with the professional pen options (pressure on/off, response curve, minimum
// width, stabilizer, tapered ends) and a live preview stroke. Opened from the pen tool's
// right-click menu. Every change is emitted at once; the caller stores and applies it.
class PenSettingsPanel : public QFrame {
    Q_OBJECT
public:
    explicit PenSettingsPanel(QWidget* parent = nullptr);

    void setSettings(const PenSettings& settings, const QColor& ink);
    PenSettings settings() const;
    void popupAt(QPoint global);

signals:
    void settingsChanged(const PenSettings& settings);

private:
    void emitChange();
    void syncEnabled();

    QCheckBox* m_usePressure = nullptr;
    QComboBox* m_curve = nullptr;
    QSlider* m_minSlider = nullptr;
    QSpinBox* m_min = nullptr;
    QSlider* m_stabSlider = nullptr;
    QSpinBox* m_stab = nullptr;
    QComboBox* m_taper = nullptr;
    QSpinBox* m_taperLength = nullptr;
    PenPreview* m_preview = nullptr;
    bool m_syncing = false;
};
