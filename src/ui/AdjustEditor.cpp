#include "AdjustEditor.h"
#include "Lang.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>
#include <functional>

namespace {

// Sliders are integers: values move in steps of 1/100 of their unit.
constexpr int kSteps = 100;

QString shown(double v, double uiScale, int decimals)
{
    const double s = v * uiScale;
    return decimals > 0 ? QString::number(s, 'f', decimals) : QString::number(int(std::lround(s)));
}

QToolButton* smallButton(const QString& text, const QString& tip, const QString& name)
{
    auto* b = new QToolButton;
    b->setText(text);
    b->setToolTip(tip);
    b->setObjectName(name);
    b->setAutoRaise(true);
    b->setFixedSize(24, 22);
    return b;
}

} // namespace

QString AdjustEditor::kindName(Adjustment::Kind k)
{
    switch (k) {
    case Adjustment::Kind::Exposure: return L("Exposure", "노출");
    case Adjustment::Kind::BrightnessContrast: return L("Brightness / Contrast", "밝기 / 대비");
    case Adjustment::Kind::Saturation: return L("Saturation", "채도");
    case Adjustment::Kind::Opacity: return L("Opacity", "불투명도");
    case Adjustment::Kind::Levels: return L("Levels", "레벨");
    case Adjustment::Kind::Gamma: return L("Gamma", "감마");
    case Adjustment::Kind::Hue: return L("Hue", "색조");
    case Adjustment::Kind::ColorBalance: return L("Color Balance (RGB)", "컬러 밸런스 (RGB)");
    case Adjustment::Kind::Invert: return L("Invert", "반전");
    case Adjustment::Kind::Grayscale: return L("Grayscale", "흑백");
    case Adjustment::Kind::DropShadow: return L("Drop Shadow", "그림자");
    case Adjustment::Kind::Stroke: return L("Stroke", "테두리");
    case Adjustment::Kind::OuterGlow: return L("Outer Glow", "외부 광선");
    default: return L("Unknown adjustment", "알 수 없는 보정");
    }
}

AdjustEditor::AdjustEditor(const AdjustStack& stack, QWidget* parent)
    : QWidget(parent)
    , m_stack(stack)
{
    setObjectName("AdjustEditor");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(6);
    auto* top = new QHBoxLayout;
    m_add = new QToolButton;
    m_add->setObjectName("AdjustAdd");
    m_add->setText(L("+ fx", "+ fx"));
    m_add->setToolTip(L("Add an adjustment", "보정 추가"));
    m_add->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(m_add);
    for (Adjustment::Kind k : adjust::kinds()) {
        if (k == Adjustment::Kind::DropShadow) menu->addSection(L("Layer styles (around the picture)", "레이어 스타일 (화면 둘레)"));
        menu->addAction(kindName(k), this, [this, k] { add(k); });
    }
    m_add->setMenu(menu);
    m_presets = new QToolButton;
    m_presets->setObjectName("AdjustPresets");
    m_presets->setText(L("Presets", "프리셋"));
    m_presets->setToolTip(L("Save this stack, or apply a saved one", "이 보정을 저장하거나 저장한 보정을 적용합니다"));
    m_presets->setPopupMode(QToolButton::InstantPopup);
    m_presets->setMenu(new QMenu(m_presets));
    connect(m_presets->menu(), &QMenu::aboutToShow, this, &AdjustEditor::fillPresetMenu);
    m_bypass = new QCheckBox(L("Bypass all", "모두 끄기 (원본 보기)"));
    m_bypass->setObjectName("AdjustBypass");
    m_bypass->setToolTip(L("Show the clip without its adjustments (they are kept)", "보정을 지우지 않고 원본으로 봅니다"));
    connect(m_bypass, &QCheckBox::toggled, this, [this](bool on) {
        m_stack.bypass = on;
        emit changed();
    });
    top->addWidget(m_add);
    top->addWidget(m_presets);
    top->addStretch(1);
    top->addWidget(m_bypass);
    v->addLayout(top);
    m_rowsHost = new QWidget;
    m_rows = new QVBoxLayout(m_rowsHost);
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(4);
    v->addWidget(m_rowsHost);
    rebuild();
}

void AdjustEditor::setStack(const AdjustStack& stack)
{
    if (stack == m_stack) return;
    m_stack = stack;
    rebuild();
}

void AdjustEditor::setCompact(bool on)
{
    if (on == m_compact) return;
    m_compact = on;
    // Compact: "Bypass all" gets its own line under + fx / Presets.
    auto* v = static_cast<QVBoxLayout*>(layout());
    auto* top = static_cast<QHBoxLayout*>(v->itemAt(0)->layout());
    m_bypass->setMinimumWidth(on ? 48 : 0);
    if (on) {
        top->removeWidget(m_bypass);
        v->insertWidget(1, m_bypass);
    } else {
        v->removeWidget(m_bypass);
        top->addWidget(m_bypass);
    }
    rebuild();
}

void AdjustEditor::setFrame(int64_t sourceFrame)
{
    if (sourceFrame == m_frame) return;
    m_frame = sourceFrame;
    refreshAmounts();
}

void AdjustEditor::add(Adjustment::Kind kind)
{
    if (m_stack.items.size() >= adjust::kMaxItems) return;
    m_stack.items << adjust::make(kind);
    rebuild();
    emit changed();
}

void AdjustEditor::toggleKey(int row)
{
    if (row < 0 || row >= m_stack.items.size() || m_frame < 0) return;
    Adjustment& a = m_stack.items[row];
    const int f = int(m_frame);
    if (a.amountKeys.count(f)) {
        const double here = a.amountKeys[f];
        a.amountKeys.erase(f);
        if (a.amountKeys.empty()) a.amount = here;  // the last key leaves its value as the plain amount
    } else {
        a.amountKeys[f] = adjust::amountAt(a, f);
    }
    refreshAmounts();
    emit changed();
}

void AdjustEditor::applyPreset(const QString& name)
{
    if (const auto preset = adjust::presets::load(name)) {
        m_stack = *preset;
        if (m_stack.items.size() > adjust::kMaxItems) m_stack.items.resize(adjust::kMaxItems);
        rebuild();
        emit changed();
    }
}

void AdjustEditor::fillPresetMenu()
{
    QMenu* menu = m_presets->menu();
    menu->clear();
    const QStringList names = adjust::presets::names();
    for (const QString& name : names) menu->addAction(name, this, [this, name] { applyPreset(name); });
    if (names.isEmpty()) menu->addAction(L("No presets yet", "저장한 프리셋 없음"))->setEnabled(false);
    menu->addSeparator();
    QAction* save = menu->addAction(L("Save as Preset...", "프리셋으로 저장..."), this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, L("Save Preset", "프리셋 저장"), L("Name", "이름"), QLineEdit::Normal,
                                                   QString(), &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        if (adjust::presets::names().contains(name) &&
            QMessageBox::question(this, L("Save Preset", "프리셋 저장"),
                                  L("Replace the preset \"%1\"?", "\"%1\" 프리셋을 바꿀까요?").arg(name)) != QMessageBox::Yes)
            return;
        adjust::presets::save(name, m_stack);
    });
    save->setEnabled(!m_stack.isEmpty());
    if (!names.isEmpty()) {
        QMenu* del = menu->addMenu(L("Delete Preset", "프리셋 삭제"));
        for (const QString& name : names) del->addAction(name, this, [name] { adjust::presets::remove(name); });
    }
}

void AdjustEditor::refreshAmounts()
{
    for (qsizetype i = 0; i < m_refs.size() && i < m_stack.items.size(); ++i) {
        const Adjustment& a = m_stack.items[i];
        const RowRefs& r = m_refs[i];
        const double v = m_frame >= 0 ? adjust::amountAt(a, m_frame) : a.amount;
        if (r.amount) {
            const QSignalBlocker block(r.amount);
            r.amount->setValue(int(std::lround(v * kSteps)));
        }
        if (r.number) r.number->setText(shown(v, 100, 0));
        if (r.key) {
            const bool on = m_frame >= 0 && a.amountKeys.count(int(m_frame));
            r.key->setEnabled(m_frame >= 0);
            r.key->setText(on ? QStringLiteral("◆") : QStringLiteral("◇"));
            r.key->setToolTip(m_frame < 0 ? L("Amount keys need a frame (use the Adjustments dock)", "강도 키는 프레임이 있어야 합니다 (보정 도크에서)")
                              : on ? L("Remove the amount key at this frame (%1 keys)", "이 프레임의 강도 키 삭제 (키 %1개)").arg(a.amountKeys.size())
                                   : L("Set an amount key at this frame (%1 keys)", "이 프레임에 강도 키 추가 (키 %1개)").arg(a.amountKeys.size()));
        }
    }
}

void AdjustEditor::rebuild()
{
    while (QLayoutItem* item = m_rows->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();  // a row's own button may be what asked for this
        }
        delete item;
    }
    m_refs.clear();
    {
        const QSignalBlocker block(m_bypass);
        m_bypass->setChecked(m_stack.bypass);
    }
    m_add->setEnabled(m_stack.items.size() < adjust::kMaxItems);
    if (m_stack.items.isEmpty()) {
        auto* empty = new QLabel(L("No adjustments. Add one with + fx; each can be switched off on its own.",
                                   "보정이 없습니다. + fx로 추가하고, 하나씩 켜고 끌 수 있습니다."));
        empty->setObjectName("AdjustEmpty");
        empty->setWordWrap(true);
        empty->setEnabled(false);
        m_rows->addWidget(empty);
        return;
    }
    m_refs.resize(m_stack.items.size());
    for (qsizetype i = 0; i < m_stack.items.size(); ++i) {
        const Adjustment& a = m_stack.items[i];
        auto* row = new QFrame;
        row->setObjectName(QStringLiteral("AdjustRow%1").arg(i));
        row->setFrameShape(QFrame::StyledPanel);
        auto* g = new QGridLayout(row);
        g->setContentsMargins(6, 4, 6, 4);
        g->setHorizontalSpacing(6);
        g->setVerticalSpacing(2);
        auto* on = new QCheckBox(kindName(a.kind));
        on->setObjectName("AdjustOn");
        on->setChecked(a.enabled);
        on->setToolTip(L("Switch this adjustment on / off", "이 보정 켜기 / 끄기"));
        on->setEnabled(a.kind != Adjustment::Kind::Unknown);
        if (m_compact) {
            on->setMinimumWidth(48);  // narrow docks: the name may clip, the tooltip keeps it
            on->setToolTip(kindName(a.kind) + QStringLiteral(" — ") + on->toolTip());
        }
        connect(on, &QCheckBox::toggled, this, [this, i](bool v) {
            m_stack.items[i].enabled = v;
            emit changed();
        });
        g->addWidget(on, 0, 0, 1, 2);
        auto* up = smallButton(QStringLiteral("▲"), L("Move up (applied earlier)", "위로 (먼저 적용)"), "AdjustUp");
        auto* down = smallButton(QStringLiteral("▼"), L("Move down (applied later)", "아래로 (나중에 적용)"), "AdjustDown");
        auto* reset = smallButton(QStringLiteral("↺"), L("Reset values and keys", "값과 키 초기화"), "AdjustReset");
        auto* remove = smallButton(QStringLiteral("✕"), L("Remove", "삭제"), "AdjustRemove");
        up->setEnabled(i > 0);
        down->setEnabled(i + 1 < m_stack.items.size());
        reset->setEnabled(a.kind != Adjustment::Kind::Unknown);
        connect(up, &QToolButton::clicked, this, [this, i] { m_stack.items.swapItemsAt(i, i - 1); rebuild(); emit changed(); });
        connect(down, &QToolButton::clicked, this, [this, i] { m_stack.items.swapItemsAt(i, i + 1); rebuild(); emit changed(); });
        connect(reset, &QToolButton::clicked, this, [this, i] {
            Adjustment fresh = adjust::make(m_stack.items[i].kind);
            fresh.id = m_stack.items[i].id;
            fresh.enabled = m_stack.items[i].enabled;
            m_stack.items[i] = fresh;
            rebuild();
            emit changed();
        });
        connect(remove, &QToolButton::clicked, this, [this, i] { m_stack.items.removeAt(i); rebuild(); emit changed(); });
        auto* buttons = new QHBoxLayout;
        buttons->setSpacing(0);
        for (QToolButton* b : { up, down, reset, remove }) buttons->addWidget(b);
        g->addLayout(buttons, 0, 2, 1, 2, Qt::AlignRight);
        if (a.kind == Adjustment::Kind::Unknown) {
            m_rows->addWidget(row);
            continue;
        }

        int nextRow = 1;
        auto addSlider = [&](int, const QString& text, double min, double max, double value, double uiScale, int decimals,
                             const QString& name, std::function<void(double)> set) {
            auto* label = new QLabel(text);
            if (!m_compact) label->setMinimumWidth(110);  // the sliders of every row line up
            else label->setWordWrap(true);                // narrow docks: wrap instead of widening
            auto* slider = new QSlider(Qt::Horizontal);
            slider->setObjectName(name);
            slider->setRange(int(std::lround(min * kSteps)), int(std::lround(max * kSteps)));
            slider->setValue(int(std::lround(value * kSteps)));
            slider->setMinimumWidth(m_compact ? 60 : 160);
            auto* number = new QLabel(shown(value, uiScale, decimals));
            number->setMinimumWidth(40);
            number->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            connect(slider, &QSlider::valueChanged, this, [this, set, number, uiScale, decimals](int s) {
                const double v = double(s) / kSteps;
                set(v);
                number->setText(shown(v, uiScale, decimals));
                emit changed();
            });
            const int r = nextRow;
            if (m_compact) {
                g->addWidget(label, r, 0, 1, 2);
                g->addWidget(number, r, 2);
                g->addWidget(slider, r + 1, 0, 1, 3);
                nextRow += 2;
            } else {
                g->addWidget(label, r, 0);
                g->addWidget(slider, r, 1);
                g->addWidget(number, r, 2);
                nextRow += 1;
            }
            return std::make_pair(slider, number);
        };
        // Amount: with keys, the slider shows the current frame's value and sets the key there.
        const double amountNow = m_frame >= 0 ? adjust::amountAt(a, m_frame) : a.amount;
        const bool style = adjust::isStyle(a.kind);
        const auto amountRow = addSlider(1, style ? L("Opacity", "불투명도") : L("Amount", "강도"), 0, 1, amountNow, 100, 0, "AdjustAmount", [this, i](double v) {
            Adjustment& x = m_stack.items[i];
            if (!x.amountKeys.empty() && m_frame >= 0) x.amountKeys[int(m_frame)] = v;
            else x.amount = v;
            refreshAmounts();
        });
        auto* key = smallButton(QStringLiteral("◇"), QString(), "AdjustKey");
        connect(key, &QToolButton::clicked, this, [this, i] { toggleKey(int(i)); });
        g->addWidget(key, m_compact ? 2 : 1, 3);
        m_refs[i] = { amountRow.first, amountRow.second, key };
        const QVector<adjust::ParamInfo> info = adjust::paramInfo(a.kind);
        for (int k = 0; k < info.size(); ++k)
            addSlider(2 + k, L(info[k].en, info[k].ko), info[k].min, info[k].max, a.p[size_t(k)], info[k].uiScale, info[k].decimals,
                      QStringLiteral("AdjustParam%1").arg(k), [this, i, k](double v) { m_stack.items[i].p[size_t(k)] = v; });
        if (style) {
            // Layer styles: their colour.
            auto* colourLabel = new QLabel(L("Color", "색"));
            auto* colour = new QToolButton;
            colour->setObjectName("AdjustColor");
            colour->setToolTip(L("Choose the colour", "색 고르기"));
            colour->setAutoRaise(false);
            colour->setFixedSize(36, 20);
            auto paint = [colour](const QColor& c) {
                colour->setStyleSheet(QStringLiteral("QToolButton { background: %1; border: 1px solid #ffffff; border-radius: 3px; }").arg(c.name()));
            };
            paint(a.color.isValid() ? a.color : QColor(0, 0, 0));
            connect(colour, &QToolButton::clicked, this, [this, i, paint] {
                const QColor now = m_stack.items[i].color;
                const QColor c = QColorDialog::getColor(now.isValid() ? now : QColor(0, 0, 0), this, L("Style Colour", "스타일 색"));
                if (!c.isValid() || c == now) return;
                m_stack.items[i].color = QColor(c.red(), c.green(), c.blue());
                paint(c);
                emit changed();
            });
            g->addWidget(colourLabel, nextRow, 0);
            g->addWidget(colour, nextRow, m_compact ? 2 : 1, Qt::AlignLeft);
            ++nextRow;
        }
        g->setColumnStretch(1, 1);
        m_rows->addWidget(row);
    }
    refreshAmounts();
}
