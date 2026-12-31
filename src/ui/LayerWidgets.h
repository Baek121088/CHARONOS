#pragma once

#include <QImage>
#include <QListWidget>
#include <QObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QStyledItemDelegate>

#include <functional>

class QDropEvent;
class QEvent;
class QPainter;
class QStyleOptionViewItem;
class QModelIndex;

// Item data role carrying the already-rendered frame thumbnail (QImage). Qt::UserRole itself
// holds the frame index, or the "+" marker of the Add Frame tile.
inline constexpr int RoleFrameImage = Qt::UserRole + 2;

// Shared geometry for the Easy 2D Animation frame list and the Photoshop-style layer rows.
// The delegates paint these rectangles and the list's event filter hit-tests the same values,
// so the painted zones and the clickable zones cannot drift apart.
namespace layerui {

// Layer row
constexpr int kPad = 4;
constexpr int kEyeW = 18;
constexpr int kThumbW = 44;
constexpr int kThumbH = 28;
constexpr int kLockW = 18;
constexpr int kRowH = 38;

// Easy 2D Animation frame items
constexpr int kFrameThumbW = 150;   // preview box; the preview inside keeps the canvas's shape
constexpr int kFrameThumbH = 84;
constexpr int kItemW = 170;    // bottom strip cell (preview + frame number)
constexpr int kItemH = 118;
constexpr int kListThumbW = 48;  // right-hand list preview
constexpr int kListThumbH = 32;
constexpr int kListRowW = 160;
constexpr int kListRowH = 44;

// A canvas frame's preview keeps the canvas's own shape (4:3, 1:1, portrait...) fitted inside
// `box`; the box, and so every cell of the strip, stays the same size whatever the canvas.
inline QSize fitFrameThumb(const QSize& box, const QSize& canvas)
{
    if (canvas.width() <= 0 || canvas.height() <= 0) return box;
    return canvas.scaled(box, Qt::KeepAspectRatio).expandedTo(QSize(4, 4)).boundedTo(box);
}

} // namespace layerui

struct LayerRowLayout {
    QRect eye;
    QRect thumb;
    QRect lock;
    QRect text;
};

LayerRowLayout layerRowLayout(const QRect& row);

// Checkerboard behind transparent layer content, the way Photoshop shows alpha.
void paintCheckerboard(QPainter& p, const QRect& r, int cell = 4);

// QListWidget has no "rows moved" signal, so the reorder is detected in dropEvent(). The
// callback is a plain std::function to keep this class out of moc (it lives in a .cpp).
class LayerListWidget final : public QListWidget {
public:
    explicit LayerListWidget(QWidget* parent = nullptr);
    std::function<void()> onReordered;

protected:
    void dropEvent(QDropEvent* e) override;
};

// Turns clicks in the eye / lock zones of a layer row into toggles, and swallows double-clicks
// outside the name so they do not open the rename dialog.
class LayerViewportFilter final : public QObject {
public:
    using Handler = std::function<bool(const QPoint&, bool)>;
    LayerViewportFilter(Handler h, QObject* parent);
    bool eventFilter(QObject* obj, QEvent* e) override;

private:
    Handler m_handler;
};

// The Easy 2D Animation frame strip. Free positioning is disabled (movement = Static, no Qt
// drag/drop); reordering is implemented here so a drag can only ever mean "insert between two
// frames". `onFrameDrop(from, to)` reports the dragged frame index and the insertion index in
// 0..frameCount (in list coordinates, i.e. including the dragged item).
class AnimFrameList final : public QListWidget {
public:
    explicit AnimFrameList(QWidget* parent = nullptr);
    std::function<void(int from, int to)> onFrameDrop;
    std::function<void()> onDeletePressed;  // Delete/Backspace on the focused frame
    int frameItemCount() const;  // real frames (the trailing "+ Add Frame" tile excluded)

protected:
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void paintEvent(QPaintEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    int dropIndexAt(const QPoint& pos) const;
    double insertionX(int index) const;

    QPoint m_pressPos;
    int m_pressRow = -1;
    bool m_dragging = false;
    int m_dropIndex = -1;  // -1 = no insertion indicator
};

// The Easy 2D Animation frame list owns its geometry here rather than leaving it to Qt's
// default icon-view delegate, which derives the item size from icon + text height and collapses
// to a thin strip when the dock gives the view little vertical room.
class AnimFrameDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;
};

// Row: [eye] [thumbnail] [name] [lock].
class LayerRowDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& idx) const override;
};

// Applies the bottom-strip (horizontal row of thumbnails) or right-list (single column) geometry
// to `list`, then re-asserts AnimFrameDelegate. Qt swaps its internal delegate when the view mode
// changes, so this must run after every viewMode() change.
void configureAnimList(QListWidget* list, bool bottom);