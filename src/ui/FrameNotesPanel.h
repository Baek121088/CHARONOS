#pragma once

#include <QFrame>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSyntaxHighlighter>
#include <QTextBrowser>
#include <QVector>
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QToolBar;
class QToolButton;
class QAction;
class QBoxLayout;
class QMenu;
class QVBoxLayout;

// Item #31: the Frame Notes panel. A note is plain Markdown text (Source::notes), written with a
// formatting toolbar instead of typed syntax, shown rendered, and listed as cards.

namespace NoteMarkdown {
// Renders a note the same way everywhere (preview, card, detail): GitHub-flavoured Markdown with
// <u>underline</u>, tuned colours and sizes.
void render(QTextDocument* doc, const QString& markdown, qreal baseFontPx);
QString title(const QString& markdown);       // first meaningful line, syntax stripped
QString plainExcerpt(const QString& markdown); // the rest, syntax stripped, lines joined
// Item #41 (1): every Enter is a line break: text lines followed by text lines get a Markdown hard
// break (outside code fences and tables). render() applies it.
QString withLineBreaks(const QString& markdown);
// Item #33: what a card / window shows as the heading: the note's own title, else its first line.
QString displayTitle(const QString& title, const QString& markdown);
QString displayExcerpt(const QString& title, const QString& markdown);
struct Tasks {
    int done = 0;
    int total = 0;
};
Tasks tasks(const QString& markdown);
// Toggles the index-th checklist item ("- [ ]" <-> "- [x]"); returns the text unchanged when
// there is no such item.
QString toggleTask(const QString& markdown, int index);
// Item #34: render() turns checklist items into plain blocks carrying this property (1 open,
// 2 done); MarkdownView paints them with the application's own checkbox.
constexpr int TaskProperty = 0x100000 + 41;  // QTextFormat::UserProperty + 41
} // namespace NoteMarkdown

// Colours Markdown while it is typed: headings large, **bold** bold, syntax characters faint.
class MarkdownHighlighter final : public QSyntaxHighlighter {
public:
    explicit MarkdownHighlighter(QTextDocument* doc);

protected:
    void highlightBlock(const QString& text) override;
};

class MarkdownNoteEdit final : public QPlainTextEdit {
    Q_OBJECT
public:
    enum Inline { Bold, Italic, Underline, Strike, Code };
    enum Block { Heading, Bullets, Numbers, Checklist, Quote };
    explicit MarkdownNoteEdit(QWidget* parent = nullptr);
    void toggleInline(Inline kind);
    void toggleBlock(Block kind);
    void insertLink();
    void insertDivider();
    // Item #36: colour / highlight the selection (or the word at the caret) with an inline
    // <span style="color:#rrggbb"> / <span style="background-color:#rrggbb">. An empty colour
    // removes it. Re-applying to the same text replaces the colour instead of nesting.
    void setTextColor(const QString& hex);
    void setHighlight(const QString& hex);

protected:
    bool event(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;

private:
    void applySpan(const QString& property, const QString& hex);
    bool continueList();
    bool toggleTaskAtCursor(const QPoint& pos);
    MarkdownHighlighter* m_highlighter = nullptr;
};

// Read-only rendered note. With autoHeight it grows to its content (used inside cards). Clicking
// a checklist box emits taskToggled(index).
class MarkdownView final : public QTextBrowser {
    Q_OBJECT
public:
    explicit MarkdownView(bool autoHeight, QWidget* parent = nullptr);
    void setNote(const QString& markdown);
    QString note() const { return m_markdown; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void taskToggled(int index);

public:
    // Item #34: the checkbox of each checklist item, in viewport coordinates.
    QVector<QRect> taskBoxes() const;

protected:
    void resizeEvent(QResizeEvent* e) override;
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    int taskAt(const QPoint& viewportPos) const;
    void fitHeight();
    QString m_markdown;
    bool m_autoHeight = false;
    int m_hoverTask = -1;
};

struct FrameNoteEntry {
    QString sourceId;
    int frame = 0;
    qint64 timelineFrame = -1;  // -1: trimmed out of the timeline
    QString clip;
    QString time;
    QString text;
    QString title;  // Item #33: optional note title
};

class FrameNoteCard final : public QFrame {
    Q_OBJECT
public:
    FrameNoteCard(const FrameNoteEntry& entry, QWidget* parent);
    const FrameNoteEntry& entry() const { return m_entry; }
    bool isExpanded() const { return m_expanded; }
    void setExpanded(bool on);
    void setCurrent(bool on);
    MarkdownView* view() const { return m_view; }
    // Item #34: in a narrow list the Details / Edit / Delete buttons show icons only, so the
    // card never gets wider than the list (it used to scroll sideways and cut the card off).
    void setCompactActions(bool on);
    bool compactActions() const { return m_compact; }
    int fullActionsWidth() const;

signals:
    void clicked();
    void goToRequested();
    void editRequested();
    void deleteRequested();
    void detailsRequested();
    void taskToggled(int index);
    void contextMenuRequested(const QPoint& globalPos);

protected:
    void mousePressEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;

private:
    FrameNoteEntry m_entry;
    QWidget* m_excerpt = nullptr;
    QWidget* m_detail = nullptr;
    MarkdownView* m_view = nullptr;
    QLabel* m_chevron = nullptr;
    QVector<QPushButton*> m_actions;
    QStringList m_actionTexts;
    bool m_compact = false;
    bool m_expanded = false;
    bool m_hasExcerpt = false;
};

class FrameNotesList final : public QScrollArea {
    Q_OBJECT
public:
    explicit FrameNotesList(QWidget* parent = nullptr);
    void setEntries(const QVector<FrameNoteEntry>& entries);
    void setCurrent(const QString& sourceId, int frame);
    void setFilter(const QString& text);
    int count() const { return int(m_cards.size()); }
    QString currentSourceId() const { return m_currentId; }
    int currentFrame() const { return m_currentFrame; }
    int visibleCount() const;
    QVector<FrameNoteCard*> cards() const { return m_cards; }
    FrameNoteCard* cardFor(const QString& sourceId, int frame) const;
    void expand(FrameNoteCard* card);  // collapses the others; nullptr collapses all
    // Item #34: the right-click menu of a card (nullptr: the empty part of the list).
    QMenu* buildContextMenu(FrameNoteCard* card, QWidget* parent);

signals:
    void goToRequested(const QString& sourceId, int frame);
    // Item #41 (11): any click on a card (opening or closing it) makes it the target of Delete.
    void cardClicked(const QString& sourceId, int frame);
    void editRequested(const QString& sourceId, int frame);
    void editInWindowRequested(const QString& sourceId, int frame);
    void deleteRequested(const QString& sourceId, int frame);
    void detailsRequested(const QString& sourceId, int frame);
    void taskToggled(const QString& sourceId, int frame, int index);
    void exportRequested();

protected:
    void contextMenuEvent(QContextMenuEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    void fitCards();
    void showContextMenu(FrameNoteCard* card, const QPoint& globalPos);
    void applyFilter();
    QWidget* m_content = nullptr;
    QVBoxLayout* m_layout = nullptr;
    QLabel* m_empty = nullptr;
    QVector<FrameNoteCard*> m_cards;
    QString m_filter;
    QString m_currentId;
    int m_currentFrame = -1;
    QString m_expandedId;
    int m_expandedFrame = -1;
};

class FrameNotesPanel final : public QWidget {
    Q_OBJECT
public:
    explicit FrameNotesPanel(QWidget* parent = nullptr);
    MarkdownNoteEdit* editor() const { return m_edit; }
    QLineEdit* titleEdit() const { return m_title; }
    MarkdownView* preview() const { return m_preview; }
    QLabel* headerLabel() const { return m_header; }
    FrameNotesList* list() const { return m_list; }
    QAction* formatAction(const QString& name) const;
    QToolButton* formatButton(const QString& name) const;
    bool isPreviewing() const;
    void setPreviewing(bool on);
    void setEditable(bool on);
    void setNoteCount(int count);
    // Item #41 (6): the header's compact buttons; edit / details need a note on the current frame.
    QToolButton* addButton() const { return m_add; }
    QToolButton* editNoteButton() const { return m_editNote; }
    QToolButton* detailsButton() const { return m_details; }
    void setCurrentHasNote(bool on);

signals:
    void addRequested();
    void editNoteRequested();
    void saveRequested();
    void deleteRequested();
    void exportRequested();
    void detailsRequested();
    void previewTaskToggled(int index);

private:
    QLabel* m_header = nullptr;
    QLabel* m_countLabel = nullptr;
    QToolBar* m_toolbar = nullptr;
    QToolButton* m_editTab = nullptr;
    QToolButton* m_previewTab = nullptr;
    QStackedWidget* m_stack = nullptr;
    MarkdownNoteEdit* m_edit = nullptr;
    QLineEdit* m_title = nullptr;
    QToolButton* m_details = nullptr;
    QToolButton* m_add = nullptr;
    QToolButton* m_editNote = nullptr;
    bool m_editable = false;
    bool m_hasNote = false;
    MarkdownView* m_preview = nullptr;
    QPushButton* m_save = nullptr;
    QPushButton* m_delete = nullptr;
    QLineEdit* m_filter = nullptr;
    FrameNotesList* m_list = nullptr;
};

// Item #33: "Details" -- one note in its own resizable window, larger, with previous / next.
// Item #34: the window also edits the note (title, format bar, Markdown editor) and can go full
// screen (F11), so notes can be written while the main window is in full screen.
class FrameNoteWindow final : public QWidget {
    Q_OBJECT
public:
    explicit FrameNoteWindow(QWidget* parent);
    void setEntries(const QVector<FrameNoteEntry>& entries);  // in list order; keeps the shown note
    void showNote(const QString& sourceId, int frame);
    // Opens the editor on a note; draft carries the current text (empty for a new note).
    void editNote(const FrameNoteEntry& draft);
    void finishEdit(bool save);  // save: emits saveRequested when something changed
    bool isEditing() const { return m_editing; }
    void toggleFullScreen();
    QString sourceId() const { return m_id; }
    int frame() const { return m_frame; }
    bool hasNote() const;
    MarkdownView* view() const { return m_view; }
    QLabel* titleLabel() const { return m_titleLabel; }
    MarkdownNoteEdit* editor() const { return m_editor; }
    QLineEdit* titleEdit() const { return m_titleEdit; }
    QToolBar* formatBar() const { return m_bar; }
    QToolButton* fullScreenButton() const { return m_full; }
    void step(int delta);  // previous / next note

signals:
    void goToRequested(const QString& sourceId, int frame);
    void taskToggled(const QString& sourceId, int frame, int index);
    void saveRequested(const QString& sourceId, int frame, const QString& title, const QString& text);

protected:
    void closeEvent(QCloseEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    bool event(QEvent* e) override;
    bool eventFilter(QObject* obj, QEvent* e) override;
    void changeEvent(QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    int indexOf(const QString& sourceId, int frame) const;
    void render();
    void setMeta(const FrameNoteEntry& e);
    QVector<FrameNoteEntry> m_entries;
    QString m_id;
    int m_frame = -1;
    bool m_editing = false;
    FrameNoteEntry m_draft;
    QWidget* m_column = nullptr;
    QLabel* m_titleLabel = nullptr;
    QLineEdit* m_titleEdit = nullptr;
    QToolButton* m_full = nullptr;
    QBoxLayout* m_head = nullptr;
    QLabel* m_meta = nullptr;
    QLabel* m_position = nullptr;
    QStackedWidget* m_pages = nullptr;
    MarkdownView* m_view = nullptr;
    QWidget* m_editPage = nullptr;
    QToolBar* m_bar = nullptr;
    MarkdownNoteEdit* m_editor = nullptr;
    QWidget* m_readRow = nullptr;
    QWidget* m_editRow = nullptr;
    QPushButton* m_prev = nullptr;
    QPushButton* m_next = nullptr;
    QPushButton* m_goTo = nullptr;
    QPushButton* m_edit = nullptr;
    QPushButton* m_save = nullptr;
};
