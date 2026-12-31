#include "PenSettingsPanel.h"
#include "Lang.h"
#include "Palette.h"
#include "model/AnnotationPainter.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

// Sample stroke drawn with the current settings: a gentle S-curve whose simulated pen pressure
// rises and falls, with a little hand jitter so the stabilizer's effect is visible.
class PenPreview : public QWidget {
public:
    explicit PenPreview(QWidget* parent) : QWidget(parent)
    {
        setObjectName("PenPreview");
        setFixedHeight(64);
        setAccessibleName(L("Pen preview", "펜 미리보기"));
    }
    void set(const PenSettings& s, const QColor& ink)
    {
        m_settings = s;
        if (ink.isValid()) m_ink = ink;  // invalid: keep the current ink
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Pal::border, 1));
        p.setBrush(Pal::viewer);
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        const QSizeF media(width(), height());
        Annotation a;
        a.type = QStringLiteral("stroke");
        a.penStyle = QStringLiteral("pen");
        a.color = m_ink;
        a.size = 9;
        // Simulated capture in widget pixels, then normalised like the viewport does.
        QPointF ink(width() * 0.07, height() * 0.5);
        const double string = PenShaping::stringLengthPx(m_settings.stabilizer) * 0.5;
        for (int i = 0; i <= 220; ++i) {
            const double t = i / 220.0;
            const QPointF raw(width() * (0.07 + 0.86 * t),
                              height() * (0.5 + 0.22 * std::sin(t * 6.2831853)) + ((i % 3) - 1) * 1.6);
            ink = PenShaping::stabilize(ink, raw, string);
            if (!a.points.isEmpty()) {
                const QPointF last(a.points.last().x() * width(), a.points.last().y() * height());
                if (std::hypot(ink.x() - last.x(), ink.y() - last.y()) < 0.75) continue;
            }
            a.points.append(QPointF(ink.x() / width(), ink.y() / height()));
            const float pressure = float(0.12 + 0.88 * std::pow(std::sin(t * 3.14159265), 0.7));
            a.pressures.append(PenShaping::shapePressure(pressure, m_settings));
        }
        PenShaping::applyTaper(a, media, m_settings);
        AnnotationPainter::paint(p, a, media, 1.0, false);
    }

private:
    PenSettings m_settings;
    QColor m_ink = Pal::textStrong;
};

PenSettingsPanel::PenSettingsPanel(QWidget* parent)
    : QFrame(parent, Qt::Popup)
{
    setObjectName("PenSettingsPanel");
    setStyleSheet(QStringLiteral("#PenSettingsPanel { background: %1; border: 1px solid %2; border-radius: 10px; }")
                      .arg(Pal::panel.name(), Pal::border.name()));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(14, 12, 14, 12);
    v->setSpacing(10);

    auto* title = new QLabel(L("Pen Settings", "펜 설정"), this);
    title->setObjectName("PenSettingsTitle");
    QFont tf = title->font();
    tf.setBold(true);
    title->setFont(tf);
    v->addWidget(title);

    m_preview = new PenPreview(this);
    v->addWidget(m_preview);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);
    int row = 0;
    auto key = [&](const QString& text) {
        auto* l = new QLabel(text, this);
        l->setObjectName("FormKey");
        grid->addWidget(l, row, 0);
        return l;
    };
    auto sliderRow = [&](const char* name, const QString& label, const QString& tip, int max, const QString& suffix,
                         QSlider*& slider, QSpinBox*& spin) {
        key(label)->setToolTip(tip);
        slider = new QSlider(Qt::Horizontal, this);
        slider->setRange(0, max);
        slider->setFocusPolicy(Qt::NoFocus);
        slider->setToolTip(tip);
        spin = new QSpinBox(this);
        spin->setObjectName(name);
        spin->setRange(0, max);
        spin->setSuffix(suffix);
        spin->setFixedWidth(76);
        spin->setKeyboardTracking(false);
        spin->setToolTip(tip);
        spin->setAccessibleName(label);
        grid->addWidget(slider, row, 1);
        grid->addWidget(spin, row, 2);
        QSlider* sl = slider;
        QSpinBox* sp = spin;
        connect(sl, &QSlider::valueChanged, sp, &QSpinBox::setValue);
        connect(sp, &QSpinBox::valueChanged, sl, [sl](int value) { QSignalBlocker b(sl); sl->setValue(value); });
        connect(sp, &QSpinBox::valueChanged, this, &PenSettingsPanel::emitChange);
        ++row;
    };

    key(L("Pressure", "필압"));
    m_usePressure = new QCheckBox(L("Use pen pressure", "펜 필압 사용"), this);
    m_usePressure->setObjectName("PenUsePressure");
    m_usePressure->setToolTip(L("Tablet pressure changes the line width", "태블릿 필압으로 선 굵기가 바뀝니다"));
    grid->addWidget(m_usePressure, row++, 1, 1, 2);

    key(L("Pressure curve", "필압 곡선"));
    m_curve = new QComboBox(this);
    m_curve->setObjectName("PenPressureCurve");
    m_curve->addItem(L("Soft", "부드럽게"), int(PenSettings::Soft));
    m_curve->addItem(L("Linear", "선형"), int(PenSettings::Linear));
    m_curve->addItem(L("Firm", "단단하게"), int(PenSettings::Firm));
    m_curve->setToolTip(L("Soft: light touches already draw wide. Firm: press harder for width.",
                          "부드럽게: 가볍게 눌러도 굵게. 단단하게: 세게 눌러야 굵게."));
    grid->addWidget(m_curve, row++, 1, 1, 2);

    sliderRow("PenMinPressure", L("Minimum width", "최소 굵기"),
              L("Width of the lightest touch, in % of the brush width", "가장 가벼운 터치의 굵기 (브러시 굵기의 %)"),
              100, QStringLiteral(" %"), m_minSlider, m_min);
    sliderRow("PenStabilizer", L("Stabilizer", "손떨림 보정"),
              L("Smooths hand jitter: the line trails the cursor on a string (0 = off)",
                "손떨림을 줄입니다: 선이 줄에 끌리듯 커서를 따라옵니다 (0 = 끔)"),
              100, QString(), m_stabSlider, m_stab);

    key(L("Taper", "끝 가늘게"));
    m_taper = new QComboBox(this);
    m_taper->setObjectName("PenTaper");
    m_taper->addItem(L("Off", "끔"), int(PenSettings::TaperOff));
    m_taper->addItem(L("Both ends", "양쪽 끝"), int(PenSettings::TaperBoth));
    m_taper->addItem(L("Start", "시작"), int(PenSettings::TaperStart));
    m_taper->addItem(L("End", "끝"), int(PenSettings::TaperEnd));
    m_taper->setToolTip(L("Thin the stroke ends (Pen and Pencil; also for the mouse)",
                          "획의 끝을 가늘게 합니다 (펜과 연필, 마우스에도 적용)"));
    m_taperLength = new QSpinBox(this);
    m_taperLength->setObjectName("PenTaperLength");
    m_taperLength->setRange(1, 40);
    m_taperLength->setPrefix(QStringLiteral("× "));
    m_taperLength->setFixedWidth(76);
    m_taperLength->setKeyboardTracking(false);
    m_taperLength->setToolTip(L("Taper length in brush widths", "가늘어지는 길이 (브러시 굵기의 배수)"));
    m_taperLength->setAccessibleName(m_taperLength->toolTip());
    grid->addWidget(m_taper, row, 1);
    grid->addWidget(m_taperLength, row++, 2);
    v->addLayout(grid);

    auto* buttons = new QHBoxLayout;
    auto* hint = new QLabel(L("Applies to Pencil, Pen and Highlighter.", "연필, 펜, 형광펜에 적용됩니다."), this);
    hint->setObjectName("Muted");
    hint->setWordWrap(true);
    buttons->addWidget(hint, 1);
    auto* reset = new QPushButton(L("Reset", "초기화"), this);
    reset->setObjectName("PenReset");
    reset->setToolTip(L("Restore the default pen settings", "펜 설정을 기본값으로 되돌립니다"));
    buttons->addWidget(reset);
    v->addLayout(buttons);

    connect(m_usePressure, &QCheckBox::toggled, this, &PenSettingsPanel::emitChange);
    connect(m_curve, &QComboBox::currentIndexChanged, this, &PenSettingsPanel::emitChange);
    connect(m_taper, &QComboBox::currentIndexChanged, this, &PenSettingsPanel::emitChange);
    connect(m_taperLength, &QSpinBox::valueChanged, this, &PenSettingsPanel::emitChange);
    connect(reset, &QPushButton::clicked, this, [this] {
        setSettings(PenSettings(), QColor());
        emitChange();
    });
    setMinimumWidth(380);
    setSettings(PenSettings(), QColor());
}

void PenSettingsPanel::setSettings(const PenSettings& settings, const QColor& ink)
{
    const PenSettings s = settings.normalized();
    m_syncing = true;
    m_usePressure->setChecked(s.usePressure);
    m_curve->setCurrentIndex(m_curve->findData(s.pressureCurve));
    m_min->setValue(s.minPressure);
    m_stab->setValue(s.stabilizer);
    m_taper->setCurrentIndex(m_taper->findData(s.taper));
    m_taperLength->setValue(s.taperLength);
    m_syncing = false;
    syncEnabled();
    m_preview->set(s, ink);
}

PenSettings PenSettingsPanel::settings() const
{
    PenSettings s;
    s.usePressure = m_usePressure->isChecked();
    s.pressureCurve = m_curve->currentData().toInt();
    s.minPressure = m_min->value();
    s.stabilizer = m_stab->value();
    s.taper = m_taper->currentData().toInt();
    s.taperLength = m_taperLength->value();
    return s.normalized();
}

void PenSettingsPanel::syncEnabled()
{
    const bool pressure = m_usePressure->isChecked();
    m_curve->setEnabled(pressure);
    m_min->setEnabled(pressure);
    m_minSlider->setEnabled(pressure);
    m_taperLength->setEnabled(m_taper->currentData().toInt() != PenSettings::TaperOff);
}

void PenSettingsPanel::emitChange()
{
    if (m_syncing) return;
    syncEnabled();
    const PenSettings s = settings();
    m_preview->set(s, QColor());
    emit settingsChanged(s);
}

void PenSettingsPanel::popupAt(QPoint global)
{
    adjustSize();
    QScreen* screen = QGuiApplication::screenAt(global);
    const QRect area = screen ? screen->availableGeometry() : QRect(global, size());
    move(std::clamp(global.x(), area.left(), std::max(area.left(), area.right() - width())),
         std::clamp(global.y(), area.top(), std::max(area.top(), area.bottom() - height())));
    show();
}
