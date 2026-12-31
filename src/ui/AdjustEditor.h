#pragma once
// Editor for a clip's adjustment stack (fx), in Clip Properties and the Adjustments dock (1.2.9).
// Rows top to bottom = the order the adjustments apply. Each row: on/off switch, name, amount
// (with keyframes at source frames), its own values, move up / down, reset and remove.
// "Bypass all" switches the whole stack off; Presets saves / applies named stacks.

#include "model/Adjust.h"

#include <QPointer>
#include <QWidget>

class QCheckBox;
class QLabel;
class QSlider;
class QToolButton;
class QVBoxLayout;

class AdjustEditor : public QWidget {
    Q_OBJECT
public:
    explicit AdjustEditor(const AdjustStack& stack, QWidget* parent = nullptr);
    AdjustStack stack() const { return m_stack; }
    // Shows `stack` without emitting changed() (the owner already has it).
    void setStack(const AdjustStack& stack);
    void add(Adjustment::Kind kind);
    // Source frame the amount sliders show and where keys are set; -1 = no frame (keys off).
    void setFrame(int64_t sourceFrame);
    int64_t frame() const { return m_frame; }
    // Sets (or, if one is there, removes) an amount key of row `row` at the current frame.
    void toggleKey(int row);
    void applyPreset(const QString& name);
    // Narrow layout (docks): each value's slider gets its own full-width line.
    void setCompact(bool on);

    static QString kindName(Adjustment::Kind k);

signals:
    void changed();

private:
    struct RowRefs {
        QPointer<QSlider> amount;
        QPointer<QLabel> number;
        QPointer<QToolButton> key;
    };
    void rebuild();
    void refreshAmounts();  // amount sliders / key buttons for the current frame
    void fillPresetMenu();

    AdjustStack m_stack;
    int64_t m_frame = -1;
    bool m_compact = false;
    QVector<RowRefs> m_refs;
    QCheckBox* m_bypass = nullptr;
    QToolButton* m_add = nullptr;
    QToolButton* m_presets = nullptr;
    QVBoxLayout* m_rows = nullptr;
    QWidget* m_rowsHost = nullptr;
};
