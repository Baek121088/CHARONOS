#include "Style.h"

#include "Palette.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QMenu>
#include <QScreen>
#include <QPushButton>
#include <QToolButton>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>

#include <algorithm>
#include <cmath>

namespace {

QString hex(const QColor& c) { return c.name(QColor::HexRgb); }
QString rgba(const QColor& c) { return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha()); }

// App-wide guard against labels clipped on both sides: buttons and combo boxes given a fixed (or
// maximum) width that is too narrow for their text -- typically after translation (ko / ja / zh)
// or with a larger system font -- are widened to their size hint when they are shown. Widgets
// whose width is decided by a layout are left alone (the layout already honours the size hint).
class TextFitFilter final : public QObject {
public:
    using QObject::QObject;

    bool eventFilter(QObject* obj, QEvent* e) override
    {
        if (e->type() == QEvent::Show && obj->isWidgetType()) fit(static_cast<QWidget*>(obj));
        return false;
    }

private:
    static void fit(QWidget* w)
    {
        int cap = QWIDGETSIZE_MAX;
        if (auto* b = qobject_cast<QAbstractButton*>(w)) {
            if (b->text().isEmpty()) return;
            if (auto* tb = qobject_cast<QToolButton*>(b))
                if (tb->toolButtonStyle() == Qt::ToolButtonIconOnly && !tb->icon().isNull()) return;
            if (!qobject_cast<QPushButton*>(b) && !qobject_cast<QToolButton*>(b)) return;
        } else if (auto* cb = qobject_cast<QComboBox*>(w)) {
            if (cb->count() == 0) return;
            cap = std::max(cb->maximumWidth(), cb->maximumWidth() + 160);  // long item lists: grow, but not unbounded
        } else {
            return;
        }
        const int need = w->sizeHint().width();
        const int maxW = w->maximumWidth();
        if (auto* cb = qobject_cast<QComboBox*>(w); cb && maxW >= QWIDGETSIZE_MAX) {
            // A styled combo's size hint can be smaller than its text area needs, and a layout may
            // squeeze it further: measure the real text field for the longest item and ask for the
            // missing width, bounded so a very long item can't blow up a dialog.
            QStyleOptionComboBox opt;
            opt.initFrom(cb);
            opt.editable = cb->isEditable();
            opt.subControls = QStyle::SC_All;
            const QRect field = cb->style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, cb);
            int longest = 0;
            for (int i = 0; i < cb->count(); ++i)
                longest = std::max(longest, cb->fontMetrics().horizontalAdvance(cb->itemText(i)) +
                                                (cb->itemIcon(i).isNull() ? 0 : cb->iconSize().width() + 4));
            const int missing = longest + 2 - field.width();
            if (missing > 0) cb->setMinimumWidth(std::min(cb->width() + missing, 420));
            return;
        }
        if (maxW >= QWIDGETSIZE_MAX || need <= maxW) return;
        const int target = std::min(need, cap);
        if (w->minimumWidth() == maxW) w->setFixedWidth(target);  // fixed width: keep it fixed, just wide enough
        else w->setMaximumWidth(target);
    }
};

enum class Chevron { Up, Down, Left, Right };

// Indicators (checks, radios, spin arrows, tree branches) are painted here instead of using
// rasterised stylesheet images. QPainter draws them at the screen's real device resolution, so
// they stay crisp at 125%, 150% and 200% scaling.
class CharonosStyle final : public QProxyStyle {
public:
    CharonosStyle()
        : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion")))
    {
    }

    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr, const QWidget* widget = nullptr) const override
    {
        switch (metric) {
        case PM_IndicatorWidth:
        case PM_IndicatorHeight:
        case PM_ExclusiveIndicatorWidth:
        case PM_ExclusiveIndicatorHeight:
            return 16;
        case PM_SmallIconSize:
            return 16;
        case PM_ToolBarExtensionExtent:
            if (widget && widget->objectName() == QLatin1String("NoteFormatBar")) return 28;
            return QProxyStyle::pixelMetric(metric, option, widget);
        default:
            return QProxyStyle::pixelMetric(metric, option, widget);
        }
    }

    QSize sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& size,
                           const QWidget* widget) const override
    {
        QSize s = QProxyStyle::sizeFromContents(type, option, size, widget);
        if (type == CT_CheckBox || type == CT_RadioButton) {
            s.setHeight(std::max(s.height(), 24));
            s.setWidth(s.width() + 2);
        }
        return s;
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter,
                       const QWidget* widget) const override
    {
        if (!option || !painter) {
            QProxyStyle::drawPrimitive(element, option, painter, widget);
            return;
        }

        switch (element) {
        case PE_IndicatorCheckBox:
        case PE_IndicatorItemViewItemCheck:
            drawCheck(*painter, option->rect, option->state, element == PE_IndicatorItemViewItemCheck);
            return;
        case PE_IndicatorRadioButton:
            drawRadio(*painter, option->rect, option->state);
            return;
        case PE_IndicatorSpinUp:
            drawChevron(*painter, option->rect, Chevron::Up, indicatorColor(option->state));
            return;
        case PE_IndicatorSpinDown:
            drawChevron(*painter, option->rect, Chevron::Down, indicatorColor(option->state));
            return;
        case PE_IndicatorArrowUp:
        case PE_IndicatorHeaderArrow:
            drawChevron(*painter, option->rect, (option->state & State_UpArrow) ? Chevron::Up : Chevron::Down,
                        indicatorColor(option->state));
            return;
        case PE_IndicatorArrowDown:
            drawChevron(*painter, option->rect, Chevron::Down, indicatorColor(option->state));
            return;
        case PE_IndicatorArrowLeft:
            drawChevron(*painter, option->rect, Chevron::Left, indicatorColor(option->state));
            return;
        case PE_IndicatorArrowRight:
            drawChevron(*painter, option->rect, Chevron::Right, indicatorColor(option->state));
            return;
        case PE_IndicatorBranch:
            drawBranch(*painter, option->rect, option->state);
            return;
        case PE_IndicatorMenuCheckMark:
            drawCheckMark(*painter, option->rect, option->palette.color(QPalette::Text));
            return;
        default:
            QProxyStyle::drawPrimitive(element, option, painter, widget);
            return;
        }
    }

private:
    static QColor indicatorColor(QStyle::State state)
    {
        if (!(state & State_Enabled)) return Pal::textFaint;
        if (state & State_MouseOver) return Pal::text;
        return Pal::textDim;
    }

    static void drawChevron(QPainter& p, const QRect& rect, Chevron direction, const QColor& color)
    {
        if (rect.isEmpty()) return;
        const QPointF c = QRectF(rect).center();
        const qreal hw = std::max<qreal>(3.0, std::min(rect.width(), rect.height()) * 0.30);
        const qreal hh = hw * 0.62;
        QPainterPath path;
        switch (direction) {
        case Chevron::Down:
            path.moveTo(c.x() - hw, c.y() - hh * 0.65);
            path.lineTo(c.x(), c.y() + hh * 0.65);
            path.lineTo(c.x() + hw, c.y() - hh * 0.65);
            break;
        case Chevron::Up:
            path.moveTo(c.x() - hw, c.y() + hh * 0.65);
            path.lineTo(c.x(), c.y() - hh * 0.65);
            path.lineTo(c.x() + hw, c.y() + hh * 0.65);
            break;
        case Chevron::Left:
            path.moveTo(c.x() + hh * 0.65, c.y() - hw);
            path.lineTo(c.x() - hh * 0.65, c.y());
            path.lineTo(c.x() + hh * 0.65, c.y() + hw);
            break;
        case Chevron::Right:
            path.moveTo(c.x() - hh * 0.65, c.y() - hw);
            path.lineTo(c.x() + hh * 0.65, c.y());
            path.lineTo(c.x() - hh * 0.65, c.y() + hw);
            break;
        }
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
        p.restore();
    }

    static void drawCheckMark(QPainter& p, const QRectF& r, const QColor& color)
    {
        QPainterPath path;
        path.moveTo(r.left() + r.width() * 0.27, r.top() + r.height() * 0.53);
        path.lineTo(r.left() + r.width() * 0.43, r.top() + r.height() * 0.69);
        path.lineTo(r.left() + r.width() * 0.74, r.top() + r.height() * 0.34);
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(color, std::max<qreal>(1.6, r.width() * 0.12), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(path);
        p.restore();
    }

    static void drawCheck(QPainter& p, const QRect& rect, QStyle::State state, bool compact)
    {
        const bool enabled = state & State_Enabled;
        const bool on = state & State_On;
        const bool partial = state & State_NoChange && !on;
        const qreal inset = compact ? 1.0 : 0.5;
        const QRectF r = QRectF(rect).adjusted(inset, inset, -inset, -inset);

        QColor fill = on ? Pal::text : Pal::raised;
        QColor border = on ? Pal::text : (state & State_MouseOver ? Pal::textDim : Pal::textFaint);
        if (!enabled) {
            fill = on ? Pal::divider : Pal::raised;
            border = Pal::textFaint.darker(120);
        } else if (state & State_HasFocus) {
            border = Pal::text;
        }

        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(border, 1.0));
        p.setBrush(fill);
        p.drawRoundedRect(r, 4, 4);
        if (on) drawCheckMark(p, r, enabled ? Pal::window : Pal::textFaint);
        if (partial) {
            p.setPen(QPen(enabled ? Pal::window : Pal::textFaint, 1.6, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(r.left() + r.width() * 0.30, r.center().y()),
                       QPointF(r.left() + r.width() * 0.70, r.center().y()));
        }
        p.restore();
    }

    static void drawRadio(QPainter& p, const QRect& rect, QStyle::State state)
    {
        const bool enabled = state & State_Enabled;
        const bool on = state & State_On;
        const QRectF r = QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5);
        QColor border = on ? Pal::text : (state & State_MouseOver ? Pal::textDim : Pal::textFaint);
        if (!enabled) border = Pal::textFaint.darker(120);
        else if (state & State_HasFocus) border = Pal::text;
        const QColor fill = enabled ? Pal::raised : Pal::raised.darker(110);

        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(border, 1.0));
        p.setBrush(fill);
        p.drawEllipse(r);
        if (on) {
            const qreal d = r.width() * 0.44;
            p.setPen(Qt::NoPen);
            p.setBrush(enabled ? Pal::text : Pal::textFaint);
            p.drawEllipse(r.center(), d / 2, d / 2);
        }
        p.restore();
    }

    static void drawBranch(QPainter& p, const QRect& rect, QStyle::State state)
    {
        if (!(state & State_Children)) return;
        const bool open = state & State_Open;
        QColor color = Pal::textFaint;
        if (!(state & State_Enabled)) color = Pal::textFaint.darker(120);
        else if (state & (State_Selected | State_MouseOver)) color = Pal::textDim;
        drawChevron(p, rect, open ? Chevron::Down : Chevron::Right, color);
    }
};

} // namespace

namespace {

// With the menu stylesheet (border + padding) Qt opens every submenu ~8px over its parent's right
// edge, covering the parent's submenu arrow and the end of its text. Once a submenu is shown to the
// right of its parent, slide it so it starts just beside the parent (never off screen).
class SubmenuPlacementFilter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* obj, QEvent* event) override
    {
        if (event->type() != QEvent::Show) return false;
        auto* sub = qobject_cast<QMenu*>(obj);
        if (!sub || !sub->isWindow()) return false;
        // The parent is the visible menu that owns the action opening this submenu.
        QMenu* parent = nullptr;
        for (QObject* o : sub->menuAction()->associatedObjects()) {
            auto* m = qobject_cast<QMenu*>(o);
            if (m && m != sub) { parent = m; break; }
        }
        if (!parent) return false;
        const QRect pr = parent->geometry();
        QRect sr = sub->geometry();
        if (sr.left() <= pr.left() || sr.top() >= pr.bottom() || sr.bottom() <= pr.top()) return false;  // opened to the left / elsewhere
        const int wantLeft = pr.right() + 1;
        if (sr.left() >= wantLeft) return false;
        sr.moveLeft(wantLeft);
        if (const QScreen* sc = sub->screen()) {
            const QRect avail = sc->availableGeometry();
            if (sr.right() > avail.right()) return false;  // no room: keep Qt's own placement
        }
        sub->move(sr.topLeft());
        return false;
    }
};

}  // namespace

void applyDarkTheme(QApplication& app)
{
    app.setStyle(new CharonosStyle);
    app.installEventFilter(new SubmenuPlacementFilter(&app));

    QPalette pal;
    pal.setColor(QPalette::Window, Pal::window);
    pal.setColor(QPalette::WindowText, Pal::text);
    pal.setColor(QPalette::Base, Pal::panel);
    pal.setColor(QPalette::AlternateBase, Pal::raised);
    pal.setColor(QPalette::ToolTipBase, Pal::raised);
    pal.setColor(QPalette::ToolTipText, Pal::text);
    pal.setColor(QPalette::Text, Pal::text);
    pal.setColor(QPalette::Button, Pal::raised);
    pal.setColor(QPalette::ButtonText, Pal::text);
    pal.setColor(QPalette::Highlight, Pal::selected);
    pal.setColor(QPalette::HighlightedText, Pal::textStrong);
    pal.setColor(QPalette::PlaceholderText, Pal::textFaint);
    pal.setColor(QPalette::Mid, Pal::border);
    pal.setColor(QPalette::Dark, Pal::divider);
    pal.setColor(QPalette::Disabled, QPalette::Text, Pal::textFaint);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, Pal::textFaint);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, Pal::textFaint);
    app.setPalette(pal);

    QString css = R"(
        * { font-family: "Segoe UI Variable Text", "Segoe UI", "Malgun Gothic", "Yu Gothic UI", "Meiryo", "Microsoft YaHei UI", "Microsoft YaHei"; font-size: 13px; outline: 0; }
        QMainWindow, QDialog { background: @window; }
        QToolTip { background: @raised; color: @text; border: 1px solid @border; padding: 5px 7px; border-radius: 6px; font-size: 12px; }

        QMenuBar { background: @window; color: @text; padding: 2px 6px; }
        QMenuBar::item { padding: 5px 10px; border-radius: 6px; background: transparent; }
        QMenuBar::item:selected { background: @hover; }
        QMenu { background: @panel; border: 1px solid @border; border-radius: 8px; padding: 5px; }
        QMenu::item { padding: 6px 28px 6px 12px; border-radius: 5px; color: @text; }
        QMenu::item:selected { background: @hover; }
        QMenu::item:disabled { color: @faint; }
        QMenu::separator { height: 1px; background: @border; margin: 5px 6px; }

        #Panel { background: @panel; }
        #PanelHeader { background: @panel; border-bottom: 1px solid @divider; }
        #PanelTitle { color: @dim; font-size: 12px; font-weight: 600; }
        #PanelFooter { background: @panel; border-top: 1px solid @divider; }
        #ToolStrip { background: @window; border-left: 1px solid @divider; border-right: 1px solid @divider; }
        #ClipBar, #TimelineBar { background: @viewer; }
        #BottomBar { background: @window; border-top: 1px solid @divider; }
        QSplitter::handle { background: @divider; }
        QSplitter::handle:horizontal { width: 1px; }
        QSplitter::handle:vertical { height: 1px; }

        QToolButton { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 3px; color: @text; }
        QToolButton:hover { background: @hover; }
        QToolButton:pressed { background: @selected; }
        QToolButton:checked { background: @selected; }
        QToolButton:focus { border-color: @dim; }
        QToolButton#PlayButton { border-radius: 18px; }
        QToolButton#Swatch { border-radius: 6px; }
        QToolButton#ResolutionButton { padding: 3px 18px 3px 6px; font-size: 11px; font-weight: 600; }
        QToolButton#ZoomButton { padding: 3px 18px 3px 6px; }
        QToolButton#ResolutionButton::menu-indicator, QToolButton#ZoomButton::menu-indicator { subcontrol-origin: padding; subcontrol-position: center right; right: 4px; }
        QToolButton#MayaReceiveButton { padding: 3px 8px; font-size: 11px; font-weight: 600; color: @dim; border: 1px solid @border; border-radius: 6px; }
        QToolButton#MayaReceiveButton:hover { background: @hover; color: @text; }
        QToolButton#MayaReceiveButton:checked { background: @selected; color: @strong; border-color: @dim; }
        QToolButton#RefreshInfo { background: @raised; border: 1px solid @border; border-radius: 6px; }
        QToolButton#RefreshInfo:hover { background: @hover; }

        QPushButton { background: @raised; border: 1px solid @border; border-radius: 6px; padding: 6px 14px; color: @text; }
        QPushButton:hover { background: @hover; }
        QPushButton:pressed { background: @selected; }
        QPushButton:focus { border-color: @dim; }
        QPushButton:default, QPushButton#Primary { background: @text; color: @window; border-color: @text; font-weight: 600; }
        QPushButton:default:hover, QPushButton#Primary:hover { background: @strong; }
        QPushButton:default:focus, QPushButton#Primary:focus { border-color: @strong; }
        QPushButton:disabled { color: @faint; background: @raised; border-color: @border; }
        QPushButton#Primary:disabled { background: @raised; color: @faint; border-color: @border; }

        QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox {
            background: @raised; border: 1px solid @border; border-radius: 6px; padding: 5px 8px; color: @text;
            selection-background-color: @selected;
        }
        QPlainTextEdit, QTextEdit { background: @panel; border: 1px solid @divider; border-radius: 6px; padding: 4px; color: @text; selection-background-color: @selected; }
        QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus { border-color: @dim; }
        QLineEdit:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QComboBox:disabled { color: @faint; }
        QComboBox::drop-down { border: 0; width: 22px; }
        QComboBox QAbstractItemView { background: @panel; border: 1px solid @border; selection-background-color: @hover; padding: 4px; }
        QComboBox QAbstractItemView::item { min-height: 28px; padding: 0 8px; }

        QCheckBox { color: @text; spacing: 8px; }
        QCheckBox:focus { color: @strong; }
        QCheckBox:disabled { color: @faint; }
        QRadioButton { color: @text; spacing: 8px; }
        QRadioButton:focus { color: @strong; }
        QRadioButton:disabled { color: @faint; }

        QTreeWidget, QListWidget { background: @panel; border: 0; color: @text; padding: 5px 2px; }
        QTreeWidget::item, QListWidget::item { height: 26px; border-radius: 5px; padding-left: 2px; }
        QTreeWidget::item:hover, QListWidget::item:hover { background: @raised; }
        QTreeWidget::item:selected, QListWidget::item:selected { background: @selected; color: @strong; }
        QTableView, QTableWidget {
            background: @panel; alternate-background-color: #2a2a28; border: 1px solid @divider;
            border-radius: 8px; color: @text; gridline-color: @divider;
            selection-background-color: @selected; selection-color: @strong;
        }
        QTableView::item, QTableWidget::item { padding: 5px 10px; border: 0; }
        QTableView::item:hover, QTableWidget::item:hover { background: @raised; }
        QTableView::item:selected, QTableWidget::item:selected { background: @selected; color: @strong; }
        QTableCornerButton::section { background: @panel; border: 0; }
        QHeaderView::section { background: @panel; color: @dim; border: 0; border-bottom: 1px solid @divider; padding: 6px 10px; font-size: 12px; font-weight: 600; }

        QTabWidget::pane { border: 0; border-top: 1px solid @divider; }
        QTabBar::tab { background: transparent; color: @dim; padding: 7px 12px; border: 0; margin-left: 4px; }
        QTabBar::tab:selected { color: @strong; border-bottom: 2px solid @text; }
        QTabBar::tab:hover { color: @text; }

        QScrollBar:vertical { background: transparent; width: 12px; margin: 2px; }
        QScrollBar::handle:vertical { background: @border; border-radius: 4px; min-height: 30px; }
        QScrollBar::handle:vertical:hover { background: @dim; }
        QScrollBar:horizontal { background: transparent; height: 12px; margin: 2px; }
        QScrollBar::handle:horizontal { background: @border; border-radius: 4px; min-width: 30px; }
        QScrollBar::handle:horizontal:hover { background: @dim; }
        QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
        QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }

        QSlider::groove:horizontal { height: 3px; background: @border; border-radius: 1px; }
        QSlider::sub-page:horizontal { background: @dim; border-radius: 1px; }
        QSlider::handle:horizontal { width: 14px; height: 14px; margin: -6px 0; border-radius: 7px; background: @text; }
        QSlider::handle:horizontal:hover { background: @strong; }

        QProgressBar { background: @raised; border: 0; border-radius: 4px; height: 8px; text-align: center; color: transparent; }
        QProgressBar::chunk { background: @text; border-radius: 4px; }

        QLabel#Readout { color: @text; font-family: "Cascadia Mono", Consolas, monospace; font-size: 13px; }
        QPlainTextEdit#ConsoleLog { font-family: "Cascadia Mono", Consolas, monospace; font-size: 12px; }
        QLabel#Muted { color: @dim; font-size: 12px; }
        QLabel#FormKey { color: @dim; font-size: 12px; }
        QLabel#VideoTitle { color: @text; font-weight: 600; }
        #TextOptions, #ShapeOptions { background: @raised; border: 1px solid @border; border-radius: 8px; }
        #TextOptions QLabel, #ShapeOptions QLabel { color: @text; }
        QSpinBox#TextOpacity, QSpinBox#TextBgOpacity, QSpinBox#TextBgRadius { font-size: 13px; font-weight: 600; }
        QSpinBox#ShapeOpacity, QSpinBox#ShapeFillOpacity, QSpinBox#ShapeRadius, QDoubleSpinBox#ShapeThickness { font-size: 13px; font-weight: 600; }
        #TextOptions QSpinBox, #TextOptions QDoubleSpinBox, #TextOptions QComboBox { padding: 1px 4px; }
        #ShapeOptions QSpinBox, #ShapeOptions QDoubleSpinBox { padding: 1px 4px; }
        #TextOptions QPushButton, #ShapeOptions QPushButton { padding: 0; border-radius: 5px; }
        #TextOptions QPushButton:checked { background: @selected; border-color: @text; }
        #TextOptions QCheckBox, #ShapeOptions QCheckBox { spacing: 4px; }
        QPushButton#TextDone, QPushButton#ShapeDone { background: @strong; color: @window; border-color: @strong; font-weight: 600; }
        QPushButton#TextDone:hover, QPushButton#ShapeDone:hover { background: @text; }
        /* Item #41 (2): colour dialogs get large, easy OK / Cancel buttons */
        QColorDialog QDialogButtonBox QPushButton { min-width: 84px; min-height: 24px; padding: 6px 14px; }
        QStatusBar { background: @window; color: @dim; }

        /* docks share the panel chrome instead of the native Windows title bar look */
        QDockWidget { color: @dim; font-size: 12px; titlebar-close-icon: url(:/icons/close-light.svg); titlebar-normal-icon: url(:/icons/float-light.svg); }
        QDockWidget::title { background: @panel; border-bottom: 1px solid @divider; padding: 7px 10px; font-weight: 600; }
        QDockWidget::close-button, QDockWidget::float-button { background: transparent; border: 0; padding: 2px; width: 16px; height: 16px; }
        QDockWidget::close-button:hover, QDockWidget::float-button:hover { background: @hover; border-radius: 4px; }

        QGroupBox { border: 1px solid @divider; border-radius: 8px; margin-top: 14px; padding: 10px; }
        QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: @dim; font-weight: 600; }

        /* first-run setup */
        #WizardSide { background: @panel; border-right: 1px solid @divider; }
        QLabel#WizardBrand { color: @strong; font-size: 16px; font-weight: 600; }
        QLabel#WizardStep { color: @dim; padding: 8px 10px; border-radius: 6px; }
        QLabel#WizardStep[done="true"] { color: @dim; }
        QLabel#WizardStep[current="true"] { color: @strong; background: @selected; }
        QLabel#WizardTitle { color: @strong; font-size: 20px; font-weight: 600; }
        QLabel#WizardSubtitle { color: @dim; font-size: 13px; }
        QRadioButton#BigChoice { font-size: 14px; padding: 4px 0; }

        /* new project dialog: refined dark shell matching Settings & Plugin Manager. */
    )";
    css += R"(
        #NewProjectDialog { background: @window; }
        QFrame#NPDivider { background: @divider; border: 0; height: 1px; }
        QFrame#NPVerticalDivider { background: @border; border: 0; width: 1px; }
        #TypeSidebar { background: @panel; border-right: 1px solid @divider; }
        QLabel#SidebarSectionLabel { color: @faint; font-size: 10px; font-weight: 700; letter-spacing: 0.8px; padding: 0 4px 2px 4px; }
        QPushButton#TypeCard { background: transparent; border: 1px solid transparent; border-radius: 9px; color: @dim; font-size: 12px; }
        QPushButton#TypeCard:hover { background: @hover; border-color: @border; color: @text; }
        QPushButton#TypeCard:checked { background: @selected; border: 1px solid @border; color: @strong; font-weight: 600; }
        QLabel#TypeCardLabel { color: @dim; font-size: 12px; font-weight: 500; }
        QPushButton#TypeCard:checked QLabel#TypeCardLabel { color: @strong; font-weight: 600; }
        QLabel#TypeCardSub { color: @faint; font-size: 10px; }
        QPushButton#TypeCard:checked QLabel#TypeCardSub { color: @dim; }
        #CustomizePanel { background: @window; }
        QLabel#DialogTitle { color: @strong; font-size: 17px; font-weight: 600; }
        QLabel#DialogSubtitle { color: @dim; font-size: 12px; }
        QLabel#SectionHeading { color: @text; font-size: 12px; font-weight: 600; }
        QLabel#FormatPill { background: @raised; color: @dim; border: 1px solid @border; border-radius: 5px; padding: 2px 8px; font-family: "Cascadia Mono", Consolas, monospace; font-size: 11px; font-weight: 600; }
        QLabel#MayaNavHint { background: @panel; color: @dim; border: 1px solid @divider; border-left: 3px solid @accentSolid; border-radius: 6px; padding: 8px 12px; font-size: 11px; }
        QPushButton#PresetCard { background: @raised; border: 1px solid @border; border-radius: 8px; color: @text; }
        QPushButton#PresetCard:hover { background: @hover; border-color: @dim; }
        QPushButton#PresetCard:checked { background: @selected; border: 1px solid @strong; }
        QLabel#PresetName { color: @strong; font-size: 12px; font-weight: 600; }
        QLabel#PresetSize { color: @dim; font-size: 11px; }
        QToolButton#AspectLock, QToolButton#CanvasColor { background: @raised; border: 1px solid @border; border-radius: 6px; padding: 2px; }
        QToolButton#AspectLock:hover, QToolButton#CanvasColor:hover { background: @hover; }
        QToolButton#AspectLock:checked { background: @selected; border-color: @dim; }
        #DialogFooter { background: @panel; border-top: 1px solid @divider; }
        QLabel#FooterHint { color: @faint; font-size: 11px; }
        QPushButton#CreateButton { background: @strong; color: @window; border: 1px solid @strong; border-radius: 7px; font-size: 13px; font-weight: 600; }
        QPushButton#CreateButton:hover { background: @text; }
        QPushButton#CancelButton { background: @raised; color: @text; border: 1px solid @border; border-radius: 7px; font-size: 13px; }
        QPushButton#CancelButton:hover { background: @hover; }

        /* settings dialog: same shell as the new project dialog. */
        #SettingsDialog { background: @window; }
        QPushButton#SettingsNav { background: transparent; border: 1px solid transparent; border-radius: 7px; color: @dim; font-size: 13px; text-align: left; }
        QPushButton#SettingsNav:hover { background: @hover; color: @text; }
        QPushButton#SettingsNav:checked { background: @selected; color: @strong; font-weight: 600; }
        QLabel#SettingsNavLabel { color: @dim; font-size: 13px; }
        QPushButton#SettingsNav:checked QLabel#SettingsNavLabel { color: @strong; }
        QLabel#SettingsSubtitle { color: @dim; font-size: 12px; }
        QLabel#SettingsHint { color: @dim; font-size: 12px; }
        QLabel#SettingsValue { color: @text; font-family: "Cascadia Mono", Consolas, monospace; font-size: 12px; }
        #SettingsCard { background: @panel; border: 1px solid @divider; border-radius: 8px; }
        QFrame#SettingsDivider { background: @divider; border: 0; }
        QPushButton#SettingsButton { background: @raised; color: @text; border: 1px solid @border; border-radius: 6px; padding: 6px 12px; font-size: 12px; }
        QPushButton#SettingsButton:hover { background: @hover; }
        QPushButton#SettingsDanger, QPushButton[danger="true"] { background: @raised; color: @danger; border: 1px solid @border; border-radius: 6px; padding: 6px 14px; font-size: 12px; }
        QPushButton#SettingsDanger:hover, QPushButton[danger="true"]:hover { background: @hover; border-color: @danger; }
        QPushButton#SettingsDanger:disabled, QPushButton[danger="true"]:disabled { color: @faint; border-color: @border; }

        /* plugin manager: understated native studio tool layout */
        #PluginManagerPopup { background: @window; }
        #PluginToolbar { background: @panel; border-bottom: 1px solid @divider; }
        #PluginStatusBar { background: @panel; border-top: 1px solid @divider; }
        QLabel#PluginMonoValue { color: @text; font-family: "Cascadia Mono", Consolas, monospace; font-size: 12px; }
        QLabel#PluginErrorText { color: @danger; font-size: 12px; }
        QLabel#PluginTitle { color: @strong; font-size: 18px; font-weight: 700; }
        QLineEdit#PluginFilterEdit { border-radius: 16px; padding: 5px 12px; }
        QToolButton#PluginRefreshButton { border: 1px solid @border; background: @raised; border-radius: 6px; }
        QToolButton#PluginRefreshButton:hover { background: @hover; }
        #PluginScroll, #PluginScroll > QWidget > QWidget, #PluginCardPage { background: transparent; }
        #PluginDetailScroll, #PluginDetailScroll > QWidget > QWidget, #PluginDetailBody { background: transparent; }
        #PluginCard { background: @panel; border: 1px solid @border; border-radius: 12px; }
        #PluginCard:hover { background: @raised; border-color: @dim; }
        #PluginCard[selected="true"] { background: @raised; border: 1px solid @strong; }
        #PluginInstallCard { background: transparent; border: 1px dashed @dim; border-radius: 12px; }
        #PluginInstallCard:hover { background: @panel; border-color: @text; }
        QLabel#PluginCardName { color: @strong; font-size: 14px; font-weight: 600; }
        QLabel#PluginCardMeta { color: @dim; font-size: 11px; }
        QLabel#PluginCardDesc { color: @text; font-size: 12px; }
        QPushButton#PluginCardAction { padding: 4px 14px; border-radius: 14px; }
        #PluginCard QPushButton#Primary { padding: 4px 16px; border-radius: 14px; }
        QLabel#PluginBadge { border-radius: 9px; padding: 1px 9px; font-size: 11px; font-weight: 600; background: @raised; color: @dim; border: 1px solid @border; }
        QLabel#PluginBadge[tone="on"] { color: #a6dcb5; border-color: #4f7a5c; background: #26352b; }
        QLabel#PluginBadge[tone="error"] { color: @danger; border-color: @danger; background: #3a2526; }
        QLabel#PluginBadge[tone="new"] { color: @strong; border-color: @strong; background: rgba(255,255,255,24); }
        #PluginDetail { background: @panel; border: 1px solid @border; border-radius: 12px; }
        QLabel#PluginDetailName { color: @strong; font-size: 17px; font-weight: 700; }
        QLabel#PluginDetailDesc { color: @text; font-size: 12px; }
        QLabel#PluginDetailKey { color: @faint; font-size: 11px; font-weight: 600; margin-top: 6px; }
        QLabel#PluginEmpty { color: @dim; font-size: 12px; padding: 24px; }

        /* frame notes (Item #31, #32): a flat dock like the others; cards, badges, search and card
           buttons use the plugin manager's exact styles (#PluginCard, #PluginBadge, ...). */
        #NoteEditorCard, #FrameNotesList, #FrameNotesListBody { background: transparent; border: 0; }
        #FrameNotesListBox { background: transparent; border: 0; border-top: 1px solid @divider; }
        #FrameNotesSplit::handle { background: transparent; }
        QLabel#NoteHeader { color: @strong; font-size: 13px; font-weight: 600; }
        #NoteModeBox { background: transparent; border: 0; }
        QToolButton#NoteModeButton { border: 1px solid @border; background: @raised; border-radius: 6px; padding: 0; }
        QToolButton#NoteModeButton:hover { background: @hover; }
        QToolButton#NoteModeButton:checked { background: @selected; border-color: @dim; }
        QToolBar#NoteFormatBar { background: transparent; border: 0; spacing: 2px; padding: 0; }
        QToolBar#NoteFormatBar::separator { background: @border; width: 1px; margin: 6px 4px; }
        QToolButton#NoteFormatButton, QToolBar#NoteFormatBar QToolButton#qt_toolbar_ext_button { padding: 0; border-radius: 6px; }
        QToolButton#NoteFormatButton:disabled { background: transparent; }
        QToolButton#NoteFormatButton::menu-indicator { image: none; width: 0; }  /* Item #36: colour / highlight menus */
        QPlainTextEdit#FrameNoteEdit, QTextBrowser#FrameNotePreview { padding: 6px 8px; font-size: 14px; }
        QPlainTextEdit#FrameNoteEdit:focus { border-color: @dim; }
        QPlainTextEdit#FrameNoteEdit:disabled { color: @faint; }
        QLabel#NoteSectionTitle { color: @strong; font-size: 13px; font-weight: 600; }
        QLabel#NoteCountBadge { border-radius: 9px; padding: 1px 9px; font-size: 11px; font-weight: 600; background: @raised; color: @dim; border: 1px solid @border; }
        QFrame#NoteTaskBadge { border-radius: 9px; background: @raised; border: 1px solid @border; }
        QFrame#NoteTaskBadge[done="true"] { border-color: #4f7a5c; background: #26352b; }
        QFrame#NoteTaskBadge QLabel { background: transparent; border: 0; padding: 0; }
        QLabel#NoteTaskCount { font-size: 11px; font-weight: 600; color: @dim; }
        QFrame#NoteTaskBadge[done="true"] QLabel#NoteTaskCount { color: #a6dcb5; }
        QLineEdit#NoteFilter { border-radius: 16px; padding: 5px 12px; }
        QLabel#NoteEmpty { color: @dim; font-size: 12px; padding: 24px; }
        #FrameNoteCard { background: @panel; border: 1px solid @border; border-radius: 12px; }
        #FrameNoteCard:hover { background: @raised; border-color: @dim; }
        #FrameNoteCard[expanded="true"] { background: @raised; border-color: @dim; }
        #FrameNoteCard[current="true"] { background: @raised; border: 1px solid @strong; }
        QLabel#NoteFrameTile { background: @raised; border: 1px solid @border; border-radius: 10px; color: @strong; font-size: 14px; font-weight: 600; padding: 0 6px; }
        QLabel#NoteCardTitle { color: @strong; font-size: 14px; font-weight: 600; }
        QLabel#NoteCardMeta { color: @dim; font-size: 11px; }
        QLabel#NoteCardExcerpt { color: @text; font-size: 12px; }
        #NoteCardRule { background: @divider; }
        QTextBrowser#NoteCardBody { background: transparent; border: 0; padding: 0; color: @text; font-size: 13px; }
        QPushButton#NoteCardAction { padding: 4px 14px; border-radius: 14px; }
        QLineEdit#NoteTitleEdit { font-size: 14px; font-weight: 600; color: @strong; }
        /* Item #33: the Details window */
        #FrameNoteWindow { background: @window; }
        QLabel#NoteWindowTitle { color: @strong; font-size: 20px; font-weight: 600; }
        QLabel#NoteWindowMeta { color: @dim; font-size: 12px; }
        QTextBrowser#NoteWindowBody { background: @panel; border: 1px solid @divider; border-radius: 8px; padding: 12px 16px; color: @text; font-size: 16px; }
        /* Item #34: editing in the window */
        QLineEdit#NoteWindowTitleEdit { font-size: 18px; font-weight: 600; color: @strong; padding: 4px 10px; }
        QPlainTextEdit#NoteWindowEditor { background: @panel; border: 1px solid @divider; border-radius: 8px; padding: 10px 14px; font-size: 16px; }
        QPlainTextEdit#NoteWindowEditor:focus { border-color: @dim; }

        /* 3D viewport toolbar */
        #Viewport3DToolbar { background: @window; border-bottom: 1px solid @divider; }
        QLabel#Viewport3DInfo { color: @dim; font-family: "Cascadia Mono", Consolas, monospace; font-size: 11px; padding: 0 4px; }
        QPushButton#Viewport3DOpenBtn, QPushButton#Viewport3DTextureBtn { background: @raised; border: 1px solid @border; border-radius: 6px; padding: 3px 10px; font-size: 12px; }
        QPushButton#Viewport3DOpenBtn:hover, QPushButton#Viewport3DTextureBtn:hover { background: @hover; }

        /* compare bar */
        #CompareBar { background: @window; border-bottom: 1px solid @divider; }
        QLabel#BadgeA { background: @strong; color: @window; border-radius: 5px; font-weight: 700; }
        QLabel#BadgeB { background: @dim; color: @window; border-radius: 5px; font-weight: 700; }
        QLabel#CompareCaption { color: @dim; padding: 0 2px 0 4px; font-size: 12px; }
        #CompareDivider { background: @border; }
        QToolButton#Segment { background: @raised; border: 1px solid @border; border-radius: 6px; padding: 4px 10px; font-size: 12px; }
        QToolButton#Segment:hover { background: @hover; }
        QToolButton#Segment:checked { background: @text; color: @window; border-color: @text; }
        QToolButton#CompareButton { padding-right: 12px; }
        QToolButton#CompareButton::menu-button { width: 12px; border: 0; }

        /* export */
        QLabel#SectionTitle { color: @dim; font-size: 11px; font-weight: 600; }
        #Section { background: @panel; border: 1px solid @divider; border-radius: 8px; }
        #ExportSummary { background: @panel; border: 1px solid @divider; border-radius: 8px; }
        QLabel#ExportPreview { background: @viewer; border-radius: 6px; color: @faint; }
        QLabel#Estimate { color: @strong; font-size: 14px; font-weight: 600; }
        QListWidget#PresetList { background: @panel; border: 1px solid @divider; border-radius: 8px; padding: 4px; }
        QListWidget#PresetList::item { height: 36px; padding-left: 8px; }
        QFrame#Divider { background: @divider; border: 0; }
        QScrollArea { background: transparent; }
        QScrollArea > QWidget > QWidget { background: transparent; }
    )";
#ifdef Q_OS_ANDROID
    // Fingers and pens: taller rows, bigger hit targets, wider scroll bars.
    css += R"(
        * { font-family: "Roboto", "Noto Sans CJK KR", "Noto Sans KR"; font-size: 14px; }
        QMenu::item { padding: 10px 30px 10px 14px; }
        QMenuBar::item { padding: 8px 14px; }
        QPushButton { padding: 9px 18px; }
        QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox { padding: 7px 9px; }
        QTreeWidget::item, QListWidget::item { height: 40px; }
        QScrollBar:vertical { width: 16px; }
        QScrollBar:horizontal { height: 16px; }
        QToolButton { padding: 6px; }
    )";
#endif
    css.replace("@window", hex(Pal::window))
        .replace("@panel", hex(Pal::panel))
        .replace("@raised", hex(Pal::raised))
        .replace("@hover", hex(Pal::hover))
        .replace("@selected", hex(Pal::selected))
        .replace("@border", hex(Pal::border))
        .replace("@divider", hex(Pal::divider))
        .replace("@viewer", hex(Pal::viewer))
        .replace("@strong", hex(Pal::textStrong))
        .replace("@text", hex(Pal::text))
        .replace("@dim", hex(Pal::textDim))
        .replace("@faint", hex(Pal::textFaint))
        .replace("@accentSolid", hex(Pal::accent))
        .replace("@accent", rgba(Pal::accent))
        .replace("@danger", hex(Pal::review));
    app.setStyleSheet(css);
    // Labels never clip: fixed-width buttons / combo boxes too narrow for their (translated) text
    // are widened when shown.
    static TextFitFilter* fit = nullptr;
    if (!fit) {
        fit = new TextFitFilter(&app);
        app.installEventFilter(fit);
    }
}
