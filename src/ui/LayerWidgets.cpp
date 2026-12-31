#include "LayerWidgets.h"

#include "Icons.h"

#include <QApplication>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>

#include <algorithm>

// ============================================================================ layout helpers

LayerRowLayout layerRowLayout(const QRect& r)
{
    LayerRowLayout l;
    const int x = r.left() + layerui::kPad;
    l.eye = QRect(x, r.center().y() - 9, layerui::kEyeW, 18);
    l.thumb = QRect(l.eye.right() + 4, r.top() + 5, layerui::kThumbW, layerui::kThumbH);
    l.lock = QRect(r.right() - layerui::kPad - layerui::kLockW, r.center().y() - 9, layerui::kLockW, 18);
    l.text = QRect(l.thumb.right() + 6, r.top(), qMax(0, l.lock.left() - l.thumb.right() - 8), r.height());
    return l;
}

void paintCheckerboard(QPainter& p, const QRect& r, int cell)
{
    const QColor a(255, 255, 255, 255), b(228, 228, 228, 255);
    p.fillRect(r, a);
    p.setPen(Qt::NoPen);
    p.setBrush(b);
    for (int y = 0; y < r.height(); y += cell)
        for (int x = 0; x < r.width(); x += cell)
            if (((x / cell) + (y / cell)) % 2 == 0) p.drawRect(r.x() + x, r.y() + y, cell, cell);
    p.setBrush(Qt::NoBrush);
}

// ============================================================================ layer list

LayerListWidget::LayerListWidget(QWidget* parent) : QListWidget(parent) {}

void LayerListWidget::dropEvent(QDropEvent* e)
{
    QListWidget::dropEvent(e);
    if (e->isAccepted() && onReordered) onReordered();
}

LayerViewportFilter::LayerViewportFilter(Handler h, QObject* parent)
    : QObject(parent), m_handler(std::move(h))
{
}

bool LayerViewportFilter::eventFilter(QObject* obj, QEvent* e)
{
    if (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonDblClick) {
        auto* me = static_cast<QMouseEvent*>(e);
        if (m_handler(me->pos(), e->type() == QEvent::MouseButtonDblClick)) return true;
    }
    return QObject::eventFilter(obj, e);
}

// ============================================================================ frame strip items

QSize AnimFrameDelegate::sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const
{
    const auto* view = qobject_cast<const QListView*>(opt.widget);
    const bool horizontal = view && view->viewMode() == QListView::IconMode;
    return horizontal ? QSize(layerui::kItemW, layerui::kItemH) : QSize(layerui::kListRowW, layerui::kListRowH);
}

void AnimFrameDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const
{
    const auto* view = qobject_cast<const QListView*>(opt.widget);
    const bool horizontal = view && view->viewMode() == QListView::IconMode;
    const QRect cell = opt.rect;

    p->save();
    p->setRenderHint(QPainter::Antialiasing, false);
    if (opt.state & QStyle::State_Selected)
        p->fillRect(cell, opt.palette.color(QPalette::Highlight));
    else if (opt.state & QStyle::State_MouseOver)
        p->fillRect(cell, opt.palette.color(QPalette::Window).lighter(114));

    const QImage img = idx.data(RoleFrameImage).value<QImage>();
    // The preview keeps the canvas's shape: centred in the fixed box, never stretched to fill it.
    auto fitted = [&](const QRect& box) {
        if (img.isNull()) return box;
        const QSize s = img.size().scaled(box.size(), Qt::KeepAspectRatio);
        return QRect(box.left() + (box.width() - s.width()) / 2, box.top() + (box.height() - s.height()) / 2, s.width(), s.height());
    };
    auto drawThumb = [&](const QRect& box) {
        const QRect r = fitted(box);
        if (img.isNull()) {
            p->fillRect(r, opt.palette.color(QPalette::Window).darker(115));
            return;
        }
        p->drawImage(r, img);
        p->setPen(QColor(255, 255, 255, 46));  // the slide's edge, also on a canvas the colour of the strip
        p->setBrush(Qt::NoBrush);
        p->drawRect(r.adjusted(0, 0, -1, -1));
    };
    if (horizontal) {
        const QRect target(cell.left() + (cell.width() - layerui::kFrameThumbW) / 2, cell.top() + 6,
                           layerui::kFrameThumbW, layerui::kFrameThumbH);
        drawThumb(target);
        p->setPen(opt.palette.color(QPalette::Text));
        p->setFont(opt.font);
        p->drawText(QRect(cell.left(), target.bottom() + 4, cell.width(), cell.bottom() - target.bottom() - 4),
                    Qt::AlignCenter, idx.data(Qt::DisplayRole).toString());
    } else {
        const QRect target(cell.left() + 4, cell.top() + (cell.height() - layerui::kListThumbH) / 2,
                           layerui::kListThumbW, layerui::kListThumbH);
        drawThumb(target);
        p->setPen(opt.palette.color(QPalette::Text));
        p->setFont(opt.font);
        p->drawText(QRect(target.right() + 8, cell.top(), qMax(0, cell.right() - target.right() - 8), cell.height()),
                    Qt::AlignLeft | Qt::AlignVCenter, idx.data(Qt::DisplayRole).toString());
    }
    p->restore();
}

void configureAnimList(QListWidget* list, bool bottom)
{
    if (!list) return;
    // Free positioning must never be possible in the frame strip: Qt enables movement=Free
    // whenever the view mode becomes IconMode, which is what let frames be dropped anywhere.
    list->setMovement(QListView::Static);
    list->setDragDropMode(QAbstractItemView::NoDragDrop);
    list->setDragEnabled(false);
    list->setAcceptDrops(false);
    list->setDropIndicatorShown(false);
    list->setLayoutMode(QListView::SinglePass);
    list->setUniformItemSizes(true);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    if (bottom) {
        // PowerPoint-style: one horizontal row of thumbnails (each in the canvas's shape), horizontal scroll only.
        list->setViewMode(QListView::IconMode);
        list->setFlow(QListView::LeftToRight);
        list->setWrapping(false);
        list->setGridSize(QSize(layerui::kItemW, layerui::kItemH));
        list->setIconSize(QSize(layerui::kFrameThumbW, layerui::kFrameThumbH));
        list->setSpacing(6);
        list->setMinimumSize(QSize(0, layerui::kItemH));
        list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    } else {
        // Right sidebar: a single column, one frame per row, vertical scroll.
        list->setViewMode(QListView::ListMode);
        list->setFlow(QListView::TopToBottom);
        list->setWrapping(false);
        list->setGridSize(QSize());
        list->setIconSize(QSize(layerui::kListThumbW, layerui::kListThumbH));
        list->setSpacing(3);
        list->setMinimumSize(QSize(0, 0));
        list->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }
    // QListView swaps its internal delegate when the mode changes; re-assert ours.
    list->setItemDelegate(new AnimFrameDelegate(list));
}

// ============================================================================ frame strip

AnimFrameList::AnimFrameList(QWidget* parent) : QListWidget(parent)
{
    setMouseTracking(true);
}

int AnimFrameList::frameItemCount() const
{
    int n = 0;
    for (int i = 0; i < count(); ++i) {
        const QListWidgetItem* it = item(i);
        if (!it) continue;
        // The trailing Add Frame tile stores "+" instead of a frame number.
        if (it->data(Qt::UserRole).typeId() == QMetaType::QString) break;
        ++n;
    }
    return n;
}

int AnimFrameList::dropIndexAt(const QPoint& pos) const
{
    const int n = frameItemCount();
    for (int i = 0; i < n; ++i) {
        const QRect r = visualItemRect(item(i));
        if (pos.x() < r.center().x()) return i;
    }
    return n;  // past the last frame -> before the Add Frame tile
}

double AnimFrameList::insertionX(int index) const
{
    const int n = frameItemCount();
    if (index < 0) return 0.0;
    if (index < n) return visualItemRect(item(index)).left() - spacing() / 2.0;
    const QRect last = n > 0 ? visualItemRect(item(n - 1)) : QRect();
    return last.isNull() ? 0.0 : last.right() + spacing() / 2.0;
}

void AnimFrameList::mousePressEvent(QMouseEvent* e)
{
    m_pressPos = e->pos();
    m_pressRow = indexAt(e->pos()).row();
    m_dragging = false;
    QListWidget::mousePressEvent(e);
}

void AnimFrameList::mouseMoveEvent(QMouseEvent* e)
{
    if (!(e->buttons() & Qt::LeftButton) || m_pressRow < 0) {
        QListWidget::mouseMoveEvent(e);
        return;
    }
    if (!m_dragging && (e->pos() - m_pressPos).manhattanLength() > QApplication::startDragDistance()) {
        // Never drag the Add Frame tile.
        const QListWidgetItem* pressed = item(m_pressRow);
        if (!pressed || pressed->data(Qt::UserRole).typeId() == QMetaType::QString) {
            m_pressRow = -1;
            return;
        }
        m_dragging = true;
        setCursor(Qt::ClosedHandCursor);
    }
    if (m_dragging) {
        m_dropIndex = dropIndexAt(e->pos());
        viewport()->update();
        return;
    }
    QListWidget::mouseMoveEvent(e);
}

void AnimFrameList::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_dragging) {
        const int from = m_pressRow;
        const int to = m_dropIndex;
        m_dragging = false;
        m_dropIndex = -1;
        setCursor(Qt::ArrowCursor);
        viewport()->update();
        m_pressRow = -1;
        if (onFrameDrop && from >= 0 && to >= 0 && from != to && from + 1 != to)
            onFrameDrop(from, to);
        return;
    }
    QListWidget::mouseReleaseEvent(e);
}

void AnimFrameList::leaveEvent(QEvent* e)
{
    if (m_dragging) {
        m_dropIndex = -1;
        viewport()->update();
    }
    QListWidget::leaveEvent(e);
}

void AnimFrameList::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
        if (onDeletePressed) {
            onDeletePressed();
            e->accept();
            return;
        }
    }
    QListWidget::keyPressEvent(e);
}

void AnimFrameList::paintEvent(QPaintEvent* e)
{
    QListWidget::paintEvent(e);
    if (m_dropIndex < 0) return;
    const int n = frameItemCount();
    const int i = std::clamp(m_dropIndex, 0, n);
    const double x = insertionX(i);
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing, false);
    QPen pen(palette().color(QPalette::Highlight), 3.0);
    p.setPen(pen);
    p.drawLine(QPointF(x, 2), QPointF(x, viewport()->height() - 2));
}

// ============================================================================ layer rows

QSize LayerRowDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const
{
    return QSize(0, layerui::kRowH);
}

void LayerRowDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const
{
    const QRect cell = opt.rect;
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    if (opt.state & QStyle::State_Selected)
        p->fillRect(cell, opt.palette.color(QPalette::Highlight));
    else if (opt.state & QStyle::State_MouseOver)
        p->fillRect(cell, opt.palette.color(QPalette::Window).lighter(114));

    const LayerRowLayout l = layerRowLayout(cell);
    const QImage thumb = idx.data(Qt::UserRole + 1).value<QImage>();
    const bool visible = idx.data(Qt::UserRole + 2).toBool();
    const bool locked = idx.data(Qt::UserRole + 3).toBool();
    const bool active = idx.data(Qt::UserRole + 4).toBool();

    const qreal dpr = p->device() ? p->device()->devicePixelRatioF() : 1.0;

    // Eye / eye-off
    p->drawPixmap(l.eye, Icons::pixmap(visible ? QStringLiteral("eye") : QStringLiteral("eye-off"),
                                      opt.palette.color(QPalette::Text), 16, dpr));

    // Thumbnail with a checkerboard so transparent content is readable. It has the canvas's shape,
    // centred in the box (l.thumb stays the click zone).
    QRect shown = l.thumb;
    if (!thumb.isNull()) {
        const QSize s = thumb.size().scaled(l.thumb.size(), Qt::KeepAspectRatio);
        shown = QRect(l.thumb.left() + (l.thumb.width() - s.width()) / 2, l.thumb.top() + (l.thumb.height() - s.height()) / 2,
                      s.width(), s.height());
    }
    paintCheckerboard(*p, shown);
    if (!thumb.isNull()) {
        p->setRenderHint(QPainter::SmoothPixmapTransform, true);
        p->drawImage(shown, thumb);
        p->setRenderHint(QPainter::SmoothPixmapTransform, false);
    }
    p->setPen(QPen(opt.palette.color(QPalette::Mid), 1));
    p->drawRect(shown.adjusted(0, 0, -1, -1));

    // Lock
    p->drawPixmap(l.lock, Icons::pixmap(locked ? QStringLiteral("lock") : QStringLiteral("unlock"),
                                        locked ? opt.palette.color(QPalette::Text)
                                               : opt.palette.color(QPalette::Mid), 16, dpr));

    // Name (bold for the active layer)
    QFont f = opt.font;
    f.setBold(active);
    p->setFont(f);
    p->setPen(opt.palette.color(QPalette::Text));
    p->drawText(l.text, Qt::AlignLeft | Qt::AlignVCenter,
                opt.fontMetrics.elidedText(idx.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, l.text.width()));
    p->restore();
}