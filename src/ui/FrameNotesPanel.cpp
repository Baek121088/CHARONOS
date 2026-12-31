#include "FrameNotesPanel.h"
#include "Icons.h"
#include "Lang.h"
#include "Metrics.h"
#include "Palette.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QMenu>
#include <QStyleOptionButton>
#include <QPointer>
#include <QTimer>
#include <QDesktopServices>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QAction>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextList>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <QStyle>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

const QRegularExpression& reTask()
{
    static const QRegularExpression re(QStringLiteral(R"(^(\s*[-*+]\s+)\[([ xX])\](\s|$))"));
    return re;
}
const QRegularExpression& reFence()
{
    static const QRegularExpression re(QStringLiteral(R"(^\s*(```|~~~))"));
    return re;
}
// indent, task marker, bullet, number, rest
const QRegularExpression& reList()
{
    static const QRegularExpression re(QStringLiteral(R"(^(\s*)(?:([-*+])\s+\[([ xX])\]\s+|([-*+])\s+|(\d+)([.)])\s+)(.*)$)"));
    return re;
}
const QRegularExpression& reHeading()
{
    static const QRegularExpression re(QStringLiteral(R"(^(#{1,6})\s+)"));
    return re;
}
const QRegularExpression& reQuote()
{
    static const QRegularExpression re(QStringLiteral(R"(^>\s?)"));
    return re;
}

// Strips inline Markdown from one line for card titles / excerpts.
QString stripInline(QString s)
{
    static const QRegularExpression link(QStringLiteral(R"(!?\[([^\]]*)\]\([^)]*\))"));
    static const QRegularExpression tags(QStringLiteral(R"(</?(u|b|i|s|em|strong|code|br|span|mark|font)(\s[^>]*)?\s*/?>)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression marks(QStringLiteral(R"((\*\*|__|~~|`|\*))"));
    s.replace(link, QStringLiteral("\\1"));
    s.replace(tags, QString());
    s.replace(marks, QString());
    return s.trimmed();
}

// One display line per source line: list / quote / heading syntax replaced by glyphs.
QStringList displayLines(const QString& markdown)
{
    QStringList out;
    bool fence = false;
    for (const QString& raw : markdown.split('\n')) {
        if (reFence().match(raw).hasMatch()) {
            fence = !fence;
            continue;
        }
        QString line = raw;
        if (!fence) {
            if (QRegularExpression(QStringLiteral(R"(^\s*([-*_])(\s*\1){2,}\s*$)")).match(line).hasMatch()) continue;  // rule
            line.remove(reHeading());
            line.remove(reQuote());
            const auto m = reList().match(line);
            if (m.hasMatch()) {
                QString prefix;
                if (m.capturedLength(2) || m.capturedLength(4)) prefix = QStringLiteral("• ");  // the card badge counts the checklist
                else prefix = m.captured(5) + QStringLiteral(". ");
                line = prefix + m.captured(7);
            }
            line = stripInline(line);
        }
        line = line.trimmed();
        if (!line.isEmpty()) out << line;
    }
    return out;
}

// Label that never forces its parent wider: elided to its width over at most `maxLines` lines.
class ElideLabel final : public QLabel {
public:
    ElideLabel(const QString& text, int maxLines, QWidget* parent)
        : QLabel(text, parent)
        , m_lines(maxLines)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override { return { QLabel::sizeHint().width(), m_lines * fontMetrics().lineSpacing() }; }
    QSize minimumSizeHint() const override { return { 0, m_lines * fontMetrics().lineSpacing() }; }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setPen(palette().color(foregroundRole()));
        const QRect r = contentsRect();
        const QFontMetrics fm = fontMetrics();
        const QString t = text();
        QTextLayout layout(t, font());
        layout.beginLayout();
        int y = r.top();
        for (int n = 1;; ++n) {
            QTextLine line = layout.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(r.width());
            QString part = t.mid(line.textStart(), line.textLength());
            if (n == m_lines && line.textStart() + line.textLength() < t.size())
                part = fm.elidedText(t.mid(line.textStart()), Qt::ElideRight, r.width());
            else if (fm.horizontalAdvance(part.trimmed()) > r.width())
                part = fm.elidedText(part, Qt::ElideRight, r.width());
            p.drawText(QPoint(r.left(), y + fm.ascent()), part);
            y += fm.lineSpacing();
            if (n == m_lines) break;
        }
        layout.endLayout();
    }

private:
    int m_lines = 1;
};

} // namespace

// ============================================================================ NoteMarkdown

namespace NoteMarkdown {

void render(QTextDocument* doc, const QString& markdown, qreal baseFontPx)
{
    QFont base = doc->defaultFont();
    base.setPixelSize(int(std::lround(baseFontPx)));
    doc->setDefaultFont(base);
    doc->setMarkdown(withLineBreaks(markdown), QTextDocument::MarkdownDialectGitHub);
    // Item #36: text colour and highlight come from inline <span style=...>; remember them so
    // the heading / quote / checklist colours below do not paint over them.
    struct Painted {
        int pos, len;
        QBrush fg, bg;
        bool hasFg, hasBg;
    };
    QVector<Painted> painted;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next())
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid() || f.charFormat().isAnchor()) continue;
            const QTextCharFormat cf = f.charFormat();
            const bool fg = cf.hasProperty(QTextFormat::ForegroundBrush), bg = cf.hasProperty(QTextFormat::BackgroundBrush);
            if (fg || bg) painted.push_back({ f.position(), f.length(), cf.foreground(), cf.background(), fg, bg });
        }
    QTextCursor c(doc);
    c.beginEditBlock();
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        // Item #34: Qt draws checklist markers as a thin square with an X. Take the item out of
        // its list (no bullet either) at the same indent and let MarkdownView paint the
        // application's checkbox in front of it.
        if (const auto marker = b.blockFormat().marker(); marker != QTextBlockFormat::MarkerType::NoMarker) {
            int indent = b.blockFormat().indent();
            if (QTextList* list = b.textList()) {
                indent = std::max(indent, list->format().indent());
                list->remove(b);
            }
            QTextBlockFormat tf = b.blockFormat();
            tf.setMarker(QTextBlockFormat::MarkerType::NoMarker);
            tf.setProperty(NoteMarkdown::TaskProperty, marker == QTextBlockFormat::MarkerType::Checked ? 2 : 1);
            tf.setIndent(std::max(1, indent));
            tf.setTextIndent(0);
            c.setPosition(b.position());
            c.setBlockFormat(tf);
        }
        QTextBlockFormat bf = b.blockFormat();
        const int level = bf.headingLevel();
        QTextCharFormat cf;
        bool change = false;
        if (level > 0) {
            static const qreal scale[] = { 1.0, 1.45, 1.25, 1.12, 1.05, 1.0, 1.0 };
            cf.setProperty(QTextFormat::FontSizeAdjustment, 0);
            cf.setProperty(QTextFormat::FontPixelSize, int(std::lround(baseFontPx * scale[std::clamp(level, 1, 6)])));
            cf.setFontWeight(QFont::Bold);
            cf.setForeground(Pal::textStrong);
            bf.setTopMargin(level <= 2 ? 6 : 4);
            bf.setBottomMargin(4);
            change = true;
        }
        if (bf.hasProperty(QTextFormat::BlockQuoteLevel) && bf.intProperty(QTextFormat::BlockQuoteLevel) > 0) {
            cf.setForeground(Pal::textDim);
            cf.setFontItalic(true);
            change = true;
        }
        if (bf.intProperty(NoteMarkdown::TaskProperty) == 2) {
            cf.setForeground(Pal::textFaint);
            cf.setFontStrikeOut(true);
            change = true;
        }
        if (bf.hasProperty(QTextFormat::BlockCodeFence) || bf.nonBreakableLines()) {
            bf.setBackground(Pal::window);
            cf.setFontFamilies({ QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("monospace") });
            cf.setForeground(Pal::marker);
            change = true;
        }
        if (change) {
            c.setPosition(b.position());
            c.setBlockFormat(bf);
            c.setPosition(b.position() + b.length() - 1, QTextCursor::KeepAnchor);
            c.mergeCharFormat(cf);
        }
        // Inline code and links: fragment by fragment.
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            QTextCharFormat ff;
            bool fragChange = false;
            if (f.charFormat().fontFixedPitch() && !bf.hasProperty(QTextFormat::BlockCodeFence)) {
                ff.setFontFamilies({ QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("monospace") });
                ff.setBackground(Pal::hover);
                ff.setForeground(Pal::marker);
                fragChange = true;
            }
            if (f.charFormat().isAnchor()) {
                ff.setForeground(Pal::marker);
                ff.setFontUnderline(true);
                fragChange = true;
            }
            if (fragChange) {
                QTextCursor fc(doc);
                fc.setPosition(f.position());
                fc.setPosition(f.position() + f.length(), QTextCursor::KeepAnchor);
                fc.mergeCharFormat(ff);
            }
        }
    }
    for (const Painted& p : painted) {
        QTextCharFormat f;
        if (p.hasFg) f.setForeground(p.fg);
        if (p.hasBg) {
            f.setBackground(p.bg);
            if (!p.hasFg) f.setForeground(QColor(0x1b, 0x1b, 0x1b));  // highlighter pens are light: dark text on them
        }
        QTextCursor pc(doc);
        pc.setPosition(p.pos);
        pc.setPosition(p.pos + p.len, QTextCursor::KeepAnchor);
        pc.mergeCharFormat(f);
    }
    c.endEditBlock();
}

QString title(const QString& markdown)
{
    const QStringList lines = displayLines(markdown);
    return lines.isEmpty() ? QString() : lines.front();
}

QString withLineBreaks(const QString& markdown)
{
    // Item #41 (1): Enter in a note is a line break. Markdown joins consecutive lines into one
    // paragraph, so a text line followed by another text line gets a hard break ("  ").
    QStringList lines = markdown.split(QLatin1Char('\n'));
    bool fence = false;
    for (qsizetype i = 0; i + 1 < lines.size(); ++i) {
        QString& line = lines[i];
        if (reFence().match(line).hasMatch()) {
            fence = !fence;
            continue;
        }
        if (fence) continue;
        const QString t = line.trimmed();
        if (t.isEmpty() || lines[i + 1].trimmed().isEmpty()) continue;
        if (line.endsWith(QLatin1String("  ")) || line.endsWith(QLatin1Char('\\'))) continue;
        if (t.startsWith(QLatin1Char('|'))) continue;  // table rows
        line += QStringLiteral("  ");
    }
    return lines.join(QLatin1Char('\n'));
}

QString plainExcerpt(const QString& markdown)
{
    QStringList lines = displayLines(markdown);
    if (!lines.isEmpty()) lines.removeFirst();
    return lines.join(QStringLiteral("   "));
}

QString displayTitle(const QString& title, const QString& markdown)
{
    const QString t = title.trimmed();
    return t.isEmpty() ? NoteMarkdown::title(markdown) : t;
}

QString displayExcerpt(const QString& title, const QString& markdown)
{
    return title.trimmed().isEmpty() ? plainExcerpt(markdown) : displayLines(markdown).join(QStringLiteral("   "));
}

Tasks tasks(const QString& markdown)
{
    Tasks t;
    bool fence = false;
    for (const QString& line : markdown.split('\n')) {
        if (reFence().match(line).hasMatch()) {
            fence = !fence;
            continue;
        }
        if (fence) continue;
        const auto m = reTask().match(line);
        if (!m.hasMatch()) continue;
        ++t.total;
        if (m.captured(2) != QLatin1String(" ")) ++t.done;
    }
    return t;
}

QString toggleTask(const QString& markdown, int index)
{
    QStringList lines = markdown.split('\n');
    bool fence = false;
    int n = 0;
    for (QString& line : lines) {
        if (reFence().match(line).hasMatch()) {
            fence = !fence;
            continue;
        }
        if (fence) continue;
        const auto m = reTask().match(line);
        if (!m.hasMatch()) continue;
        if (n++ != index) continue;
        const int at = m.capturedStart(2);
        line[at] = m.captured(2) == QLatin1String(" ") ? QChar('x') : QChar(' ');
        return lines.join('\n');
    }
    return markdown;
}

} // namespace NoteMarkdown

// ============================================================================ highlighter

MarkdownHighlighter::MarkdownHighlighter(QTextDocument* doc)
    : QSyntaxHighlighter(doc)
{
}

void MarkdownHighlighter::highlightBlock(const QString& text)
{
    const int basePx = std::max(10, QFontInfo(document()->defaultFont()).pixelSize());
    QTextCharFormat faint;
    faint.setForeground(Pal::textFaint);
    QTextCharFormat mono;
    mono.setFontFamilies({ QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("monospace") });
    mono.setForeground(Pal::marker);

    // Fenced code: state 1 inside a fence.
    const bool fenceLine = reFence().match(text).hasMatch();
    const bool inFence = previousBlockState() == 1;
    if (fenceLine || inFence) {
        setFormat(0, int(text.size()), fenceLine ? faint : mono);
        setCurrentBlockState(fenceLine ? (inFence ? 0 : 1) : 1);
        return;
    }
    setCurrentBlockState(0);

    if (QRegularExpression(QStringLiteral(R"(^\s*([-*_])(\s*\1){2,}\s*$)")).match(text).hasMatch()) {
        setFormat(0, int(text.size()), faint);
        return;
    }
    if (const auto h = reHeading().match(text); h.hasMatch()) {
        static const qreal scale[] = { 1.0, 1.45, 1.25, 1.12, 1.05, 1.0, 1.0 };
        QTextCharFormat f;
        f.setFontWeight(QFont::Bold);
        f.setForeground(Pal::textStrong);
        f.setProperty(QTextFormat::FontPixelSize, int(std::lround(basePx * scale[std::clamp(int(h.capturedLength(1)), 1, 6)])));
        setFormat(0, int(text.size()), f);
        QTextCharFormat mark = f;
        mark.setForeground(Pal::textFaint);
        setFormat(0, int(h.capturedLength(0)), mark);
    }
    int contentStart = 0;
    if (const auto q = reQuote().match(text); q.hasMatch()) {
        QTextCharFormat f;
        f.setForeground(Pal::textDim);
        f.setFontItalic(true);
        setFormat(0, int(text.size()), f);
        setFormat(0, int(q.capturedLength(0)), faint);
        contentStart = int(q.capturedLength(0));
    }
    if (const auto m = reList().match(text); m.hasMatch()) {
        QTextCharFormat bullet;
        bullet.setForeground(Pal::textStrong);
        bullet.setFontWeight(QFont::Bold);
        const int restAt = int(m.capturedStart(7));
        setFormat(int(m.capturedLength(1)), restAt - int(m.capturedLength(1)), bullet);
        if (m.capturedLength(2) && m.captured(3) != QLatin1String(" ")) {
            QTextCharFormat done;
            done.setForeground(Pal::textFaint);
            done.setFontStrikeOut(true);
            setFormat(restAt, int(text.size()) - restAt, done);
        }
        contentStart = restAt;
    }

    auto apply = [&](const QString& pattern, const QTextCharFormat& body, int markLen, int closeLen) {
        static QHash<QString, QRegularExpression> cache;
        auto it = cache.find(pattern);
        if (it == cache.end()) it = cache.insert(pattern, QRegularExpression(pattern));
        for (auto m = it->globalMatch(text, contentStart); m.hasNext();) {
            const auto r = m.next();
            const int s = int(r.capturedStart(0)), len = int(r.capturedLength(0));
            for (int i = s + markLen; i < s + len - closeLen; ++i) {
                QTextCharFormat merged = format(i);
                merged.merge(body);
                setFormat(i, 1, merged);
            }
            for (int i : { s, s + len - closeLen }) {
                QTextCharFormat mark = format(i);
                mark.setForeground(Pal::textFaint);
                mark.setFontWeight(QFont::Normal);
                mark.setFontItalic(false);
                mark.setFontUnderline(false);
                mark.setFontStrikeOut(false);
                setFormat(i, i == s ? markLen : closeLen, mark);
            }
        }
    };
    QTextCharFormat bold;
    bold.setFontWeight(QFont::Bold);
    bold.setForeground(Pal::textStrong);
    QTextCharFormat italic;
    italic.setFontItalic(true);
    QTextCharFormat underline;
    underline.setFontUnderline(true);
    QTextCharFormat strike;
    strike.setFontStrikeOut(true);
    strike.setForeground(Pal::textDim);
    QTextCharFormat linkText;
    linkText.setForeground(Pal::marker);
    linkText.setFontUnderline(true);

    apply(QStringLiteral(R"(\*\*(?=\S)(.+?)(?<=\S)\*\*)"), bold, 2, 2);
    apply(QStringLiteral(R"((?<![\w*])__(?=\S)(.+?)(?<=\S)__(?![\w*]))"), bold, 2, 2);
    apply(QStringLiteral(R"((?<!\*)\*(?![\s*])([^*]+?)(?<![\s*])\*(?!\*))"), italic, 1, 1);
    apply(QStringLiteral(R"(<u>(.+?)</u>)"), underline, 3, 4);
    apply(QStringLiteral(R"(~~(?=\S)(.+?)(?<=\S)~~)"), strike, 2, 2);
    // Item #36: <span style="color:#rrggbb">text</span> and background-color: the text in that
    // colour / on that highlight, the tags faint.
    {
        static const QRegularExpression re(QStringLiteral(R"re(<span style="(color|background-color):(#[0-9a-fA-F]{6})">(.*?)</span>)re"));
        for (auto m = re.globalMatch(text, contentStart); m.hasNext();) {
            const auto r = m.next();
            const QColor color(r.captured(2));
            const bool bg = r.captured(1) == QLatin1String("background-color");
            for (int i = int(r.capturedStart(3)); i < int(r.capturedEnd(3)); ++i) {
                QTextCharFormat merged = format(i);
                if (bg) {
                    merged.setBackground(color);
                    merged.setForeground(QColor(0x1b, 0x1b, 0x1b));  // dark text on the light highlighter
                } else {
                    merged.setForeground(color);
                }
                setFormat(i, 1, merged);
            }
            // The tags are long: small and faint, so the coloured words stand out while typing.
            QTextCharFormat tag = faint;
            tag.setProperty(QTextFormat::FontPixelSize, std::max(8, int(std::lround(basePx * 0.62))));
            setFormat(int(r.capturedStart(0)), int(r.capturedStart(3) - r.capturedStart(0)), tag);
            setFormat(int(r.capturedEnd(3)), int(r.capturedEnd(0) - r.capturedEnd(3)), tag);
        }
    }
    // Links: [text](url) -- the text styled, brackets and url faint.
    {
        static const QRegularExpression re(QStringLiteral(R"(\[([^\]]+)\]\(([^)\s]*)\))"));
        for (auto m = re.globalMatch(text, contentStart); m.hasNext();) {
            const auto r = m.next();
            setFormat(int(r.capturedStart(0)), int(r.capturedLength(0)), faint);
            setFormat(int(r.capturedStart(1)), int(r.capturedLength(1)), linkText);
        }
    }
    // Inline code last: nothing inside it is formatting.
    {
        static const QRegularExpression re(QStringLiteral(R"(`([^`]+)`)"));
        QTextCharFormat code = mono;
        code.setBackground(Pal::hover);
        for (auto m = re.globalMatch(text, contentStart); m.hasNext();) {
            const auto r = m.next();
            setFormat(int(r.capturedStart(0)), int(r.capturedLength(0)), code);
            QTextCharFormat tick = code;
            tick.setForeground(Pal::textFaint);
            setFormat(int(r.capturedStart(0)), 1, tick);
            setFormat(int(r.capturedEnd(0)) - 1, 1, tick);
        }
    }
}

// ============================================================================ editor

MarkdownNoteEdit::MarkdownNoteEdit(QWidget* parent)
    : QPlainTextEdit(parent)
{
    setObjectName(QStringLiteral("FrameNoteEdit"));
    m_highlighter = new MarkdownHighlighter(document());
    setTabChangesFocus(false);
    setLineWrapMode(QPlainTextEdit::WidgetWidth);
}

bool MarkdownNoteEdit::event(QEvent* e)
{
    if (e->type() == QEvent::ShortcutOverride) {
        // The editor's own format keys win over the window shortcuts (Ctrl+B splits clips there).
        auto* k = static_cast<QKeyEvent*>(e);
        const auto mods = k->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
        if (mods == Qt::ControlModifier && (k->key() == Qt::Key_B || k->key() == Qt::Key_I || k->key() == Qt::Key_U
                                            || k->key() == Qt::Key_K || k->key() == Qt::Key_E)) {
            e->accept();
            return true;
        }
        if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && (k->key() == Qt::Key_X || k->key() == Qt::Key_7
                                                                  || k->key() == Qt::Key_8 || k->key() == Qt::Key_9)) {
            e->accept();
            return true;
        }
    } else if (e->type() == QEvent::FontChange) {
        if (m_highlighter) m_highlighter->rehighlight();
    }
    return QPlainTextEdit::event(e);
}

void MarkdownNoteEdit::keyPressEvent(QKeyEvent* e)
{
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    if (mods == Qt::ControlModifier) {
        switch (e->key()) {
        case Qt::Key_B: toggleInline(Bold); return;
        case Qt::Key_I: toggleInline(Italic); return;
        case Qt::Key_U: toggleInline(Underline); return;
        case Qt::Key_E: toggleInline(Code); return;
        case Qt::Key_K: insertLink(); return;
        default: break;
        }
    } else if (mods == (Qt::ControlModifier | Qt::ShiftModifier)) {
        switch (e->key()) {
        case Qt::Key_X: toggleInline(Strike); return;
        case Qt::Key_7: toggleBlock(Numbers); return;
        case Qt::Key_8: toggleBlock(Bullets); return;
        case Qt::Key_9: toggleBlock(Checklist); return;
        default: break;
        }
    } else if (mods == Qt::NoModifier && (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
        if (continueList()) return;
    } else if ((e->key() == Qt::Key_Tab || e->key() == Qt::Key_Backtab) && !textCursor().hasSelection()) {
        // Tab / Shift+Tab on a list line nests / un-nests it.
        QTextCursor c = textCursor();
        const QString line = c.block().text();
        if (reList().match(line).hasMatch()) {
            c.beginEditBlock();
            QTextCursor at(c.block());
            if (e->key() == Qt::Key_Tab && mods != Qt::ShiftModifier) {
                at.insertText(QStringLiteral("  "));
            } else {
                const int spaces = int(line.size() - QString(line).remove(QRegularExpression(QStringLiteral("^ {1,2}"))).size());
                at.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, spaces);
                at.removeSelectedText();
            }
            c.endEditBlock();
            return;
        }
    }
    QPlainTextEdit::keyPressEvent(e);
}

void MarkdownNoteEdit::toggleInline(Inline kind)
{
    static const char* open[] = { "**", "*", "<u>", "~~", "`" };
    static const char* close[] = { "**", "*", "</u>", "~~", "`" };
    const QString o = QLatin1String(open[kind]), cl = QLatin1String(close[kind]);
    QTextCursor c = textCursor();
    if (!c.hasSelection()) {
        // Caret inside a word: format the word.
        QTextCursor w = c;
        w.select(QTextCursor::WordUnderCursor);
        if (w.hasSelection() && !w.selectedText().trimmed().isEmpty() && w.selectedText().at(0).isLetterOrNumber()) c = w;
    }
    const QString all = toPlainText();
    int s = c.selectionStart(), e = c.selectionEnd();
    c.beginEditBlock();
    if (s == e) {
        c.insertText(o + cl);
        c.setPosition(s + int(o.size()));
        c.endEditBlock();
        setTextCursor(c);
        return;
    }
    // Star runs: "**" is bold, "*" italic, "***" both.
    auto starsBefore = [&](int at) {
        int n = 0;
        while (at - n - 1 >= 0 && all.at(at - n - 1) == '*') ++n;
        return n;
    };
    auto starsAfter = [&](int at) {
        int n = 0;
        while (at + n < all.size() && all.at(at + n) == '*') ++n;
        return n;
    };
    bool outside = false;
    if (kind == Bold || kind == Italic) {
        const int nb = starsBefore(s), na = starsAfter(e);
        const int need = kind == Bold ? 2 : 1;
        const bool has = kind == Bold ? (nb >= 2 && na >= 2) : (nb % 2 == 1 && na % 2 == 1);
        if (has) {
            QTextCursor r(document());
            r.setPosition(e);
            r.setPosition(e + need, QTextCursor::KeepAnchor);
            r.removeSelectedText();
            r.setPosition(s - need);
            r.setPosition(s, QTextCursor::KeepAnchor);
            r.removeSelectedText();
            s -= need;
            e -= need;
            outside = true;
        }
    } else if (s >= o.size() && all.mid(s - o.size(), o.size()) == o && all.mid(e, cl.size()) == cl) {
        QTextCursor r(document());
        r.setPosition(e);
        r.setPosition(e + int(cl.size()), QTextCursor::KeepAnchor);
        r.removeSelectedText();
        r.setPosition(s - int(o.size()));
        r.setPosition(s, QTextCursor::KeepAnchor);
        r.removeSelectedText();
        s -= int(o.size());
        e -= int(o.size());
        outside = true;
    }
    if (!outside) {
        const QString sel = all.mid(s, e - s);
        const bool inside = sel.size() > o.size() + cl.size() && sel.startsWith(o) && sel.endsWith(cl)
                            && (kind != Italic || !sel.startsWith(QLatin1String("**")));
        QTextCursor r(document());
        r.setPosition(s);
        r.setPosition(e, QTextCursor::KeepAnchor);
        if (inside) {
            const QString core = sel.mid(o.size(), sel.size() - o.size() - cl.size());
            r.insertText(core);
            e = s + int(core.size());
        } else {
            // Keep the spaces of a sloppy selection outside the markers ("** word**" is not bold).
            const int lead = int(sel.size() - QString(sel).remove(QRegularExpression(QStringLiteral(R"(^\s+)"))).size());
            const int trail = int(sel.size() - QString(sel).remove(QRegularExpression(QStringLiteral(R"(\s+$)"))).size());
            if (lead + trail < sel.size()) {
                const QString core = sel.mid(lead, sel.size() - lead - trail);
                r.insertText(sel.left(lead) + o + core + cl + sel.right(trail));
                s += lead + int(o.size());
                e = s + int(core.size());
            }
        }
    }
    c.endEditBlock();
    QTextCursor sel(document());
    sel.setPosition(s);
    sel.setPosition(e, QTextCursor::KeepAnchor);
    setTextCursor(sel);
}

void MarkdownNoteEdit::toggleBlock(Block kind)
{
    QTextCursor c = textCursor();
    QTextBlock first = document()->findBlock(c.selectionStart());
    QTextBlock last = document()->findBlock(c.selectionEnd());
    if (c.hasSelection() && c.selectionEnd() == last.position() && last != first) last = last.previous();
    QVector<QTextBlock> blocks;
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        blocks << b;
        if (b == last) break;
    }
    auto isKind = [&](const QString& line) {
        switch (kind) {
        case Heading: return reHeading().match(line).hasMatch();
        case Quote: return reQuote().match(line).hasMatch();
        default: break;
        }
        const auto m = reList().match(line);
        if (!m.hasMatch()) return false;
        if (kind == Checklist) return m.capturedLength(2) > 0;
        if (kind == Bullets) return m.capturedLength(4) > 0;
        return m.capturedLength(5) > 0;
    };
    bool allHave = true;
    for (const QTextBlock& b : blocks)
        if (!b.text().trimmed().isEmpty() || blocks.size() == 1) allHave = allHave && isKind(b.text());
    int headingLevel = 0;
    if (kind == Heading) {
        const auto h = reHeading().match(first.text());
        headingLevel = h.hasMatch() ? int(h.capturedLength(1)) : 0;
    }

    const int caretInBlock = c.positionInBlock();
    const int caretBlockNo = c.blockNumber();
    const bool caretOnly = !c.hasSelection();
    int caretDelta = 0;
    int number = 1;
    c.beginEditBlock();
    for (const QTextBlock& b : blocks) {
        const QString line = b.text();
        if (line.trimmed().isEmpty() && blocks.size() > 1) continue;
        QString out = line;
        if (kind == Heading) {
            const int next = headingLevel >= 3 ? 0 : headingLevel + 1;  // # -> ## -> ### -> plain
            out.remove(reHeading());
            if (next > 0) out = QString(next, '#') + ' ' + out;
        } else if (kind == Quote) {
            if (allHave) out.remove(reQuote());
            else out = QStringLiteral("> ") + out;
        } else {
            const auto m = reList().match(line);
            const QString indent = m.hasMatch() ? m.captured(1) : line.left(line.size() - QString(line).remove(QRegularExpression(QStringLiteral("^\\s+"))).size());
            const QString rest = m.hasMatch() ? m.captured(7) : line.mid(indent.size());
            if (allHave) out = indent + rest;
            else if (kind == Bullets) out = indent + QStringLiteral("- ") + rest;
            else if (kind == Checklist) out = indent + QStringLiteral("- [ ] ") + rest;
            else out = indent + QString::number(number++) + QStringLiteral(". ") + rest;
        }
        if (out == line) continue;
        if (b.blockNumber() == caretBlockNo) caretDelta = int(out.size() - line.size());
        QTextCursor r(b);
        r.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        r.insertText(out);
    }
    c.endEditBlock();
    if (caretOnly) {
        const QTextBlock b = document()->findBlockByNumber(caretBlockNo);
        QTextCursor k(b);
        if (caretInBlock == 0) k.movePosition(QTextCursor::EndOfBlock);
        else k.setPosition(b.position() + std::clamp(caretInBlock + caretDelta, 0, b.length() - 1));
        setTextCursor(k);
    }
}

bool MarkdownNoteEdit::continueList()
{
    QTextCursor c = textCursor();
    if (c.hasSelection()) return false;
    const QString line = c.block().text();
    const bool atEnd = c.positionInBlock() == line.size();
    if (const auto q = reQuote().match(line); q.hasMatch() && atEnd) {
        if (line.mid(q.capturedLength(0)).trimmed().isEmpty()) {
            QTextCursor r(c.block());
            r.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            r.removeSelectedText();
            return true;
        }
        c.insertText(QStringLiteral("\n> "));
        setTextCursor(c);
        return true;
    }
    const auto m = reList().match(line);
    if (!m.hasMatch() || !atEnd) return false;
    if (m.captured(7).trimmed().isEmpty()) {  // Enter on an empty item ends the list
        QTextCursor r(c.block());
        r.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        r.insertText(m.captured(1));
        return true;
    }
    QString next = m.captured(1);
    if (m.capturedLength(2)) next += m.captured(2) + QStringLiteral(" [ ] ");
    else if (m.capturedLength(4)) next += m.captured(4) + ' ';
    else next += QString::number(m.captured(5).toInt() + 1) + m.captured(6) + ' ';
    c.insertText('\n' + next);
    setTextCursor(c);
    ensureCursorVisible();
    return true;
}

bool MarkdownNoteEdit::toggleTaskAtCursor(const QPoint& pos)
{
    QTextCursor c = cursorForPosition(pos);
    const QTextBlock b = c.block();
    const auto m = reTask().match(b.text());
    if (!m.hasMatch()) return false;
    const int open = int(m.capturedStart(2)) - 1;  // '['
    const int at = c.positionInBlock();
    if (at < open || at > open + 3) return false;
    QTextCursor r(b);
    r.setPosition(b.position() + open + 1);
    r.setPosition(b.position() + open + 2, QTextCursor::KeepAnchor);
    r.insertText(m.captured(2) == QLatin1String(" ") ? QStringLiteral("x") : QStringLiteral(" "));
    return true;
}

void MarkdownNoteEdit::mouseReleaseEvent(QMouseEvent* e)
{
    QPlainTextEdit::mouseReleaseEvent(e);
    if (e->button() == Qt::LeftButton && !textCursor().hasSelection() && !isReadOnly()) toggleTaskAtCursor(e->position().toPoint());
}

void MarkdownNoteEdit::insertLink()
{
    QTextCursor c = textCursor();
    const QString sel = c.selectedText();
    const bool isUrl = sel.startsWith(QLatin1String("http://")) || sel.startsWith(QLatin1String("https://"));
    const int s = c.selectionStart();
    c.beginEditBlock();
    if (isUrl) {
        c.insertText(QStringLiteral("[](") + sel + ')');
        c.setPosition(s + 1);
    } else {
        const QString text = sel.isEmpty() ? L("link", "링크") : sel;
        c.insertText('[' + text + QStringLiteral("](https://)"));
        c.setPosition(s + int(text.size()) + 3);
        c.setPosition(s + int(text.size()) + 11, QTextCursor::KeepAnchor);
    }
    c.endEditBlock();
    setTextCursor(c);
}

void MarkdownNoteEdit::setTextColor(const QString& hex)
{
    applySpan(QStringLiteral("color"), hex);
}

void MarkdownNoteEdit::setHighlight(const QString& hex)
{
    applySpan(QStringLiteral("background-color"), hex);
}

void MarkdownNoteEdit::applySpan(const QString& property, const QString& hex)
{
    const QString openStart = QStringLiteral("<span style=\"%1:").arg(property);
    const QString close = QStringLiteral("</span>");
    const int openLen = int(openStart.size()) + 7 + 2;  // + "#rrggbb" + "\">"
    const QString open = hex.isEmpty() ? QString() : QStringLiteral("%1%2\">").arg(openStart, QColor(hex).name());
    QTextCursor c = textCursor();
    if (!c.hasSelection()) {
        QTextCursor w = c;
        w.select(QTextCursor::WordUnderCursor);
        if (w.hasSelection() && !w.selectedText().trimmed().isEmpty() && w.selectedText().at(0).isLetterOrNumber()) c = w;
    }
    const QString all = toPlainText();
    int s = c.selectionStart(), e = c.selectionEnd();
    auto isOpenAt = [&](int at) {
        return at >= 0 && at + openLen <= all.size() && all.mid(at, openStart.size()) == openStart && all.at(at + int(openStart.size())) == '#'
               && all.mid(at + int(openStart.size()) + 7, 2) == QLatin1String("\">");
    };
    c.beginEditBlock();
    // The selection is the whole span (tags included): work on its text.
    if (e - s > openLen + close.size() && isOpenAt(s) && all.mid(e - int(close.size()), close.size()) == close
        && all.mid(s + openLen, e - s - openLen - int(close.size())).indexOf(QLatin1String("<span")) < 0) {
        QTextCursor r(document());
        r.setPosition(e - int(close.size()));
        r.setPosition(e, QTextCursor::KeepAnchor);
        r.removeSelectedText();
        r.setPosition(s);
        r.setPosition(s + openLen, QTextCursor::KeepAnchor);
        r.removeSelectedText();
        e -= openLen + int(close.size());
    } else if (s >= openLen && isOpenAt(s - openLen) && all.mid(e, close.size()) == close) {
        // Already wrapped in this kind of span: take it off (and re-wrap below with the new colour).
        QTextCursor r(document());
        r.setPosition(e);
        r.setPosition(e + int(close.size()), QTextCursor::KeepAnchor);
        r.removeSelectedText();
        r.setPosition(s - openLen);
        r.setPosition(s, QTextCursor::KeepAnchor);
        r.removeSelectedText();
        s -= openLen;
        e -= openLen;
    }
    if (!open.isEmpty()) {
        QTextCursor r(document());
        r.setPosition(e);
        r.insertText(close);
        r.setPosition(s);
        r.insertText(open);
        s += int(open.size());
        e += int(open.size());
    }
    c.endEditBlock();
    c.setPosition(s);
    c.setPosition(e, QTextCursor::KeepAnchor);
    setTextCursor(c);
}

void MarkdownNoteEdit::insertDivider()
{
    QTextCursor c = textCursor();
    c.beginEditBlock();
    c.clearSelection();
    c.movePosition(QTextCursor::EndOfBlock);
    if (!c.block().text().isEmpty()) c.insertText(QStringLiteral("\n"));
    c.insertText(QStringLiteral("---\n"));
    c.endEditBlock();
    setTextCursor(c);
}

// ============================================================================ rendered view

MarkdownView::MarkdownView(bool autoHeight, QWidget* parent)
    : QTextBrowser(parent)
    , m_autoHeight(autoHeight)
{
    setOpenLinks(false);
    setFrameShape(QFrame::NoFrame);
    viewport()->setMouseTracking(true);
    QPalette p = palette();
    p.setColor(QPalette::Link, Pal::marker);
    p.setColor(QPalette::LinkVisited, Pal::marker);
    setPalette(p);
    if (m_autoHeight) {
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        document()->setDocumentMargin(2);
    } else {
        document()->setDocumentMargin(6);
    }
    connect(this, &QTextBrowser::anchorClicked, this, [](const QUrl& url) {
        if (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("mailto"))
            QDesktopServices::openUrl(url);
    });
}

void MarkdownView::setNote(const QString& markdown)
{
    ensurePolished();
    m_markdown = markdown;
    const int px = std::max(10, QFontInfo(font()).pixelSize());
    document()->setDefaultFont(font());
    NoteMarkdown::render(document(), markdown, px);
    fitHeight();
}

QSize MarkdownView::sizeHint() const
{
    if (!m_autoHeight) return QTextBrowser::sizeHint();
    return { 120, minimumHeight() };
}

QSize MarkdownView::minimumSizeHint() const
{
    if (!m_autoHeight) return QTextBrowser::minimumSizeHint();
    return { 60, minimumHeight() };
}

void MarkdownView::fitHeight()
{
    if (!m_autoHeight) return;
    const int w = std::max(60, viewport()->width());
    document()->setTextWidth(w);
    const int h = int(std::ceil(document()->size().height())) + 2 * frameWidth();
    if (minimumHeight() != h || maximumHeight() != h) {
        setFixedHeight(h);
        updateGeometry();
    }
}

void MarkdownView::resizeEvent(QResizeEvent* e)
{
    QTextBrowser::resizeEvent(e);
    fitHeight();
}

QVector<QRect> MarkdownView::taskBoxes() const
{
    QVector<QRect> boxes;
    const QPointF offset(-horizontalScrollBar()->value(), -verticalScrollBar()->value());
    const int px = std::max(10, QFontInfo(document()->defaultFont()).pixelSize());
    const int size = std::clamp(int(std::lround(px * 1.15)), 14, 20);
    const int gap = std::max(6, size / 2);
    QAbstractTextDocumentLayout* docLayout = document()->documentLayout();
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
        if (b.blockFormat().intProperty(NoteMarkdown::TaskProperty) == 0) continue;
        const QTextLayout* layout = b.layout();
        if (!layout || layout->lineCount() == 0) {
            boxes << QRect();
            continue;
        }
        const QRectF r = docLayout->blockBoundingRect(b);
        const QTextLine line = layout->lineAt(0);
        const qreal textLeft = r.left() + line.x();
        const qreal top = r.top() + line.y() + (line.height() - size) / 2.0;
        boxes << QRect(QPoint(int(std::lround(textLeft - gap - size + offset.x())), int(std::lround(top + offset.y()))), QSize(size, size));
    }
    return boxes;
}

int MarkdownView::taskAt(const QPoint& viewportPos) const
{
    const QVector<QRect> boxes = taskBoxes();
    for (int i = 0; i < boxes.size(); ++i) {
        if (boxes[i].isNull()) continue;
        // The box plus the gap up to the text: easy to hit, never steals a text click.
        if (boxes[i].adjusted(-6, -4, std::max(6, boxes[i].width() / 2), 4).contains(viewportPos)) return i;
    }
    return -1;
}

void MarkdownView::paintEvent(QPaintEvent* e)
{
    QTextBrowser::paintEvent(e);
    const QVector<QRect> boxes = taskBoxes();
    if (boxes.isEmpty()) return;
    QPainter p(viewport());
    int index = 0;
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
        const int state = b.blockFormat().intProperty(NoteMarkdown::TaskProperty);
        if (state == 0) continue;
        const QRect box = boxes.value(index);
        if (!box.isNull() && box.intersects(e->rect())) {
            QStyleOptionButton opt;
            opt.initFrom(this);
            opt.rect = box;
            opt.state &= ~(QStyle::State_HasFocus | QStyle::State_MouseOver);
            opt.state |= QStyle::State_Enabled | (state == 2 ? QStyle::State_On : QStyle::State_Off);
            if (index == m_hoverTask) opt.state |= QStyle::State_MouseOver;
            style()->drawPrimitive(QStyle::PE_IndicatorCheckBox, &opt, &p, this);
        }
        ++index;
    }
}

void MarkdownView::leaveEvent(QEvent* e)
{
    QTextBrowser::leaveEvent(e);
    if (m_hoverTask >= 0) {
        m_hoverTask = -1;
        viewport()->update();
    }
}

void MarkdownView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) {
        const int task = taskAt(e->position().toPoint());
        if (task >= 0) {
            emit taskToggled(task);
            e->accept();
            return;
        }
    }
    QTextBrowser::mousePressEvent(e);
}

void MarkdownView::mouseMoveEvent(QMouseEvent* e)
{
    QTextBrowser::mouseMoveEvent(e);
    const int task = taskAt(e->position().toPoint());
    if (task >= 0) viewport()->setCursor(Qt::PointingHandCursor);
    if (task != m_hoverTask) {
        m_hoverTask = task;
        viewport()->update();
    }
}

// ============================================================================ card

FrameNoteCard::FrameNoteCard(const FrameNoteEntry& entry, QWidget* parent)
    : QFrame(parent)
    , m_entry(entry)
{
    setObjectName(QStringLiteral("FrameNoteCard"));
    setAttribute(Qt::WA_StyledBackground, true);
    setCursor(Qt::PointingHandCursor);
    setProperty("expanded", false);
    setProperty("current", false);

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(14, Ui::space3, 14, Ui::space3);  // as the plugin cards
    v->setSpacing(6);

    auto* top = new QHBoxLayout;
    top->setSpacing(Ui::space3);
    auto* tile = new QLabel(entry.timelineFrame >= 0 ? QString::number(entry.timelineFrame) : QStringLiteral("–"), this);
    tile->setObjectName(QStringLiteral("NoteFrameTile"));
    tile->setAlignment(Qt::AlignCenter);
    tile->setFixedHeight(44);  // the plugin card tile size; wider only for long frame numbers
    tile->setMinimumWidth(44);
    tile->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    tile->setToolTip(entry.timelineFrame >= 0 ? L("Timeline frame %1", "타임라인 프레임 %1").arg(entry.timelineFrame)
                                              : L("Not on the timeline", "타임라인에 없음"));
    top->addWidget(tile, 0, Qt::AlignTop);
    auto* names = new QVBoxLayout;
    names->setSpacing(1);
    QString title = NoteMarkdown::displayTitle(entry.title, entry.text);
    auto* name = new ElideLabel(title, 1, this);
    name->setObjectName(QStringLiteral("NoteCardTitle"));
    names->addWidget(name);
    QStringList meta{ entry.clip, entry.time, L("source %1", "소스 %1").arg(entry.frame) };
    meta.removeAll(QString());
    auto* metaLabel = new ElideLabel(meta.join(QStringLiteral("  ·  ")), 1, this);
    metaLabel->setObjectName(QStringLiteral("NoteCardMeta"));
    names->addWidget(metaLabel);
    top->addLayout(names, 1);
    m_chevron = new QLabel(this);
    m_chevron->setFixedSize(16, 16);
    m_chevron->setPixmap(Icons::pixmap(QStringLiteral("chevron-down"), Pal::textDim, 16, devicePixelRatioF()));
    top->addWidget(m_chevron, 0, Qt::AlignTop);
    v->addLayout(top);

    const QString excerpt = NoteMarkdown::displayExcerpt(entry.title, entry.text);
    const NoteMarkdown::Tasks t = NoteMarkdown::tasks(entry.text);
    auto* excerptBox = new QWidget(this);
    auto* ev = new QVBoxLayout(excerptBox);
    ev->setContentsMargins(0, 0, 0, 0);
    ev->setSpacing(Ui::space1);
    if (!excerpt.isEmpty()) {
        auto* ex = new ElideLabel(excerpt, 2, excerptBox);
        ex->setObjectName(QStringLiteral("NoteCardExcerpt"));
        ev->addWidget(ex);
    }
    if (t.total > 0) {
        auto* row = new QHBoxLayout;
        auto* badge = new QFrame(excerptBox);
        badge->setObjectName(QStringLiteral("NoteTaskBadge"));
        badge->setProperty("done", t.done == t.total);
        badge->setToolTip(L("Checklist: %1 of %2 done", "체크리스트: %2개 중 %1개 완료").arg(t.done).arg(t.total));
        auto* bl = new QHBoxLayout(badge);
        bl->setContentsMargins(7, 1, 9, 1);
        bl->setSpacing(4);
        auto* tick = new QLabel(badge);
        tick->setFixedSize(12, 12);
        tick->setPixmap(Icons::pixmap(QStringLiteral("md-checklist"), t.done == t.total ? QColor(0xa6, 0xdc, 0xb5) : Pal::textDim, 12, devicePixelRatioF()));
        bl->addWidget(tick);
        auto* count = new QLabel(QStringLiteral("%1/%2").arg(t.done).arg(t.total), badge);
        count->setObjectName(QStringLiteral("NoteTaskCount"));
        bl->addWidget(count);
        row->addWidget(badge);
        row->addStretch(1);
        ev->addLayout(row);
    }
    m_hasExcerpt = !excerpt.isEmpty() || t.total > 0;
    excerptBox->setVisible(m_hasExcerpt);
    m_excerpt = excerptBox;
    v->addWidget(excerptBox);

    m_detail = new QWidget(this);
    auto* dv = new QVBoxLayout(m_detail);
    dv->setContentsMargins(0, Ui::space1, 0, 0);
    dv->setSpacing(Ui::space2);
    auto* rule = new QFrame(m_detail);
    rule->setObjectName(QStringLiteral("NoteCardRule"));
    rule->setFixedHeight(1);
    dv->addWidget(rule);
    m_view = new MarkdownView(true, m_detail);
    m_view->setObjectName(QStringLiteral("NoteCardBody"));
    m_view->setContextMenuPolicy(Qt::NoContextMenu);  // right-click opens the card's menu (Item #34)
    dv->addWidget(m_view);
    auto* actions = new QHBoxLayout;
    actions->setSpacing(Ui::space2);
    actions->addStretch(1);
    auto* edit = new QPushButton(Icons::icon(QStringLiteral("note-edit")), L("Edit", "편집"), m_detail);
    edit->setObjectName(QStringLiteral("NoteCardAction"));
    edit->setFixedHeight(Ui::controlSm);
    edit->setCursor(Qt::PointingHandCursor);
    auto* del = new QPushButton(Icons::icon(QStringLiteral("trash")), L("Delete", "삭제"), m_detail);
    del->setObjectName(QStringLiteral("NoteCardAction"));
    del->setFixedHeight(Ui::controlSm);
    del->setCursor(Qt::PointingHandCursor);
    auto* details = new QPushButton(Icons::icon(QStringLiteral("fullscreen")), L("Details", "자세히 보기"), m_detail);
    details->setObjectName(QStringLiteral("NoteCardAction"));
    details->setFixedHeight(Ui::controlSm);
    details->setCursor(Qt::PointingHandCursor);
    details->setToolTip(L("Open this note in a larger window", "이 메모를 큰 창에서 봅니다"));
    actions->addWidget(details);
    actions->addWidget(edit);
    actions->addWidget(del);
    m_actions = { details, edit, del };
    for (QPushButton* b : m_actions) {
        m_actionTexts << b->text();
        b->setAccessibleName(b->text());
    }
    connect(details, &QPushButton::clicked, this, &FrameNoteCard::detailsRequested);
    dv->addLayout(actions);
    m_detail->hide();
    v->addWidget(m_detail);

    connect(edit, &QPushButton::clicked, this, &FrameNoteCard::editRequested);
    connect(del, &QPushButton::clicked, this, &FrameNoteCard::deleteRequested);
    connect(m_view, &MarkdownView::taskToggled, this, &FrameNoteCard::taskToggled);
    setAccessibleName(L("Note at frame %1", "프레임 %1 메모").arg(entry.timelineFrame >= 0 ? entry.timelineFrame : entry.frame));
    setAccessibleDescription(title);
}

void FrameNoteCard::setExpanded(bool on)
{
    if (on == m_expanded) return;
    m_expanded = on;
    if (on && m_view->note() != m_entry.text) m_view->setNote(m_entry.text);
    m_detail->setVisible(on);
    m_excerpt->setVisible(!on && m_hasExcerpt);
    QPixmap chevron = Icons::pixmap(QStringLiteral("chevron-down"), on ? Pal::textStrong : Pal::textDim, 16, devicePixelRatioF());
    if (on) {
        chevron = chevron.transformed(QTransform().rotate(180));
        chevron.setDevicePixelRatio(devicePixelRatioF());
    }
    m_chevron->setPixmap(chevron);
    setProperty("expanded", on);
    style()->unpolish(this);
    style()->polish(this);
    if (on) m_view->setNote(m_entry.text);  // re-fit now that the width is known
}

void FrameNoteCard::setCompactActions(bool on)
{
    if (on == m_compact) return;
    m_compact = on;
    for (int i = 0; i < m_actions.size(); ++i) {
        m_actions[i]->setText(on ? QString() : m_actionTexts[i]);
        m_actions[i]->setToolTip(on ? m_actionTexts[i] : (i == 0 ? L("Open this note in a larger window", "이 메모를 큰 창에서 봅니다") : QString()));
        m_actions[i]->setAccessibleName(m_actionTexts[i]);
    }
}

int FrameNoteCard::fullActionsWidth() const
{
    int w = 0;
    for (int i = 0; i < m_actions.size(); ++i)
        w += QFontMetrics(m_actions[i]->font()).horizontalAdvance(m_actionTexts[i]) + Ui::iconMd + 6 + 28 + 2;  // text, icon, padding 14 + 14, border
    const QMargins m = layout()->contentsMargins();
    return w + Ui::space2 * int(m_actions.size() - 1) + m.left() + m.right() + 2 + 8;
}

void FrameNoteCard::setCurrent(bool on)
{
    if (property("current").toBool() == on) return;
    setProperty("current", on);
    style()->unpolish(this);
    style()->polish(this);
}

void FrameNoteCard::mousePressEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) emit clicked();
    QFrame::mousePressEvent(e);
}

void FrameNoteCard::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton) emit editRequested();
    QFrame::mouseDoubleClickEvent(e);
}

void FrameNoteCard::contextMenuEvent(QContextMenuEvent* e)
{
    emit contextMenuRequested(e->globalPos());
    e->accept();
}

// ============================================================================ list

FrameNotesList::FrameNotesList(QWidget* parent)
    : QScrollArea(parent)
{
    setObjectName(QStringLiteral("FrameNotesList"));
    setWidgetResizable(true);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_content = new QWidget;
    m_content->setObjectName(QStringLiteral("FrameNotesListBody"));
    m_layout = new QVBoxLayout(m_content);
    m_layout->setContentsMargins(0, 0, Ui::space1, 0);
    m_layout->setSpacing(Ui::space2);
    m_empty = new QLabel(m_content);
    m_empty->setObjectName(QStringLiteral("NoteEmpty"));
    m_empty->setAlignment(Qt::AlignCenter);
    m_empty->setWordWrap(true);
    m_layout->addWidget(m_empty);
    m_layout->addStretch(1);
    setWidget(m_content);
    applyFilter();
}

void FrameNotesList::setEntries(const QVector<FrameNoteEntry>& entries)
{
    const int scroll = verticalScrollBar()->value();
    for (FrameNoteCard* c : std::as_const(m_cards)) {
        c->hide();
        c->deleteLater();  // a card's own button may be the sender of this refresh
    }
    m_cards.clear();
    QVector<FrameNoteEntry> sorted = entries;
    std::stable_sort(sorted.begin(), sorted.end(), [](const FrameNoteEntry& a, const FrameNoteEntry& b) {
        if ((a.timelineFrame < 0) != (b.timelineFrame < 0)) return a.timelineFrame >= 0;
        if (a.timelineFrame != b.timelineFrame) return a.timelineFrame < b.timelineFrame;
        if (a.clip != b.clip) return a.clip < b.clip;
        return a.frame < b.frame;
    });
    int at = m_layout->indexOf(m_empty);
    for (const FrameNoteEntry& e : sorted) {
        auto* card = new FrameNoteCard(e, m_content);
        m_layout->insertWidget(at++, card);
        m_cards << card;
        const QString id = e.sourceId;
        const int frame = e.frame;
        connect(card, &FrameNoteCard::clicked, this, [this, card, id, frame] {
            emit cardClicked(id, frame);
            const bool open = !card->isExpanded();
            expand(open ? card : nullptr);
            if (open) emit goToRequested(id, frame);
        });
        connect(card, &FrameNoteCard::editRequested, this, [this, id, frame] { emit editRequested(id, frame); });
        connect(card, &FrameNoteCard::deleteRequested, this, [this, id, frame] { emit deleteRequested(id, frame); });
        connect(card, &FrameNoteCard::detailsRequested, this, [this, id, frame] { emit detailsRequested(id, frame); });
        connect(card, &FrameNoteCard::taskToggled, this, [this, id, frame](int index) { emit taskToggled(id, frame, index); });
        connect(card, &FrameNoteCard::contextMenuRequested, this, [this, card](const QPoint& pos) { showContextMenu(card, pos); });
        card->setCurrent(id == m_currentId && frame == m_currentFrame);
        if (id == m_expandedId && frame == m_expandedFrame) card->setExpanded(true);
    }
    if (!cardFor(m_expandedId, m_expandedFrame)) {
        m_expandedId.clear();
        m_expandedFrame = -1;
    }
    fitCards();
    applyFilter();
    m_content->adjustSize();
    verticalScrollBar()->setValue(scroll);
}

void FrameNotesList::setCurrent(const QString& sourceId, int frame)
{
    m_currentId = sourceId;
    m_currentFrame = frame;
    for (FrameNoteCard* c : std::as_const(m_cards)) {
        const bool on = c->entry().sourceId == sourceId && c->entry().frame == frame;
        c->setCurrent(on);
        if (on && c->isVisible()) ensureWidgetVisible(c, 0, 8);
    }
}

void FrameNotesList::setFilter(const QString& text)
{
    m_filter = text.trimmed();
    applyFilter();
}

int FrameNotesList::visibleCount() const
{
    return int(std::count_if(m_cards.begin(), m_cards.end(), [](FrameNoteCard* c) { return !c->isHidden(); }));
}

FrameNoteCard* FrameNotesList::cardFor(const QString& sourceId, int frame) const
{
    for (FrameNoteCard* c : m_cards)
        if (c->entry().sourceId == sourceId && c->entry().frame == frame) return c;
    return nullptr;
}

void FrameNotesList::expand(FrameNoteCard* card)
{
    for (FrameNoteCard* c : std::as_const(m_cards)) c->setExpanded(c == card);
    m_expandedId = card ? card->entry().sourceId : QString();
    m_expandedFrame = card ? card->entry().frame : -1;
    if (card) {
        fitCards();
        m_content->adjustSize();
        ensureWidgetVisible(card, 0, 8);
        horizontalScrollBar()->setValue(0);
    }
}

QMenu* FrameNotesList::buildContextMenu(FrameNoteCard* card, QWidget* parent)
{
    auto* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("NoteContextMenu"));
    auto add = [menu](const char* icon, const QString& text, auto&& run) {
        QAction* a = *icon ? menu->addAction(Icons::icon(QString::fromLatin1(icon)), text) : menu->addAction(text);
        QObject::connect(a, &QAction::triggered, menu, run);
        return a;
    };
    if (card) {
        const FrameNoteEntry e = card->entry();
        const QString id = e.sourceId;
        const int frame = e.frame;
        QPointer<FrameNoteCard> guard(card);
        add("chevron-down", card->isExpanded() ? L("Collapse", "접기") : L("Expand", "펼치기"), [this, guard] {
            if (guard) expand(guard->isExpanded() ? nullptr : guard.data());
        })->setObjectName(QStringLiteral("NoteMenu/Expand"));
        add("target", L("Go to Frame", "프레임으로 이동"), [this, id, frame] { emit goToRequested(id, frame); })->setObjectName(QStringLiteral("NoteMenu/GoTo"));
        add("fullscreen", L("Details", "자세히 보기"), [this, id, frame] { emit detailsRequested(id, frame); })->setObjectName(QStringLiteral("NoteMenu/Details"));
        menu->addSeparator();
        // Item #41 (6): notes are edited in the note window only.
        add("note-edit", L("Edit", "편집"), [this, id, frame] { emit editInWindowRequested(id, frame); })->setObjectName(QStringLiteral("NoteMenu/Edit"));
        add("duplicate", L("Copy Note", "메모 복사"), [e] {
            const QString title = e.title.trimmed();
            QApplication::clipboard()->setText(title.isEmpty() ? e.text : QStringLiteral("# %1\n\n%2").arg(title, e.text));
        })->setObjectName(QStringLiteral("NoteMenu/Copy"));
        menu->addSeparator();
        add("trash", L("Delete Note", "메모 삭제"), [this, id, frame] { emit deleteRequested(id, frame); })->setObjectName(QStringLiteral("NoteMenu/Delete"));
    } else {
        const bool anyOpen = std::any_of(m_cards.begin(), m_cards.end(), [](FrameNoteCard* c) { return c->isExpanded(); });
        add("chevron-down", L("Collapse All", "모두 접기"), [this] { expand(nullptr); })->setEnabled(anyOpen);
        add("export", L("Export Notes...", "메모 내보내기..."), [this] { emit exportRequested(); })->setEnabled(!m_cards.isEmpty());
    }
    return menu;
}

void FrameNotesList::showContextMenu(FrameNoteCard* card, const QPoint& globalPos)
{
    QMenu* menu = buildContextMenu(card, this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->popup(globalPos);
}

void FrameNotesList::resizeEvent(QResizeEvent* e)
{
    QScrollArea::resizeEvent(e);
    fitCards();
}

void FrameNotesList::fitCards()
{
    const int avail = viewport()->width() - m_layout->contentsMargins().left() - m_layout->contentsMargins().right();
    for (FrameNoteCard* c : std::as_const(m_cards)) c->setCompactActions(c->fullActionsWidth() > avail);
    horizontalScrollBar()->setValue(0);
}

void FrameNotesList::contextMenuEvent(QContextMenuEvent* e)
{
    showContextMenu(nullptr, e->globalPos());
    e->accept();
}

void FrameNotesList::applyFilter()
{
    int shown = 0;
    for (FrameNoteCard* c : std::as_const(m_cards)) {
        const FrameNoteEntry& e = c->entry();
        const bool match = m_filter.isEmpty() || e.text.contains(m_filter, Qt::CaseInsensitive) || e.title.contains(m_filter, Qt::CaseInsensitive)
                           || e.clip.contains(m_filter, Qt::CaseInsensitive)
                           || QString::number(e.timelineFrame) == m_filter || QString::number(e.frame) == m_filter;
        c->setVisible(match);
        shown += match ? 1 : 0;
    }
    if (m_cards.isEmpty())
        m_empty->setText(L("No notes yet.\nWrite one above for the current frame.", "아직 메모가 없습니다.\n위에서 현재 프레임의 메모를 작성하세요."));
    else
        m_empty->setText(L("No notes match \"%1\".", "\"%1\"와 일치하는 메모가 없습니다.").arg(m_filter));
    m_empty->setVisible(shown == 0);
}

// ============================================================================ format bar

namespace {

// Item #36: text colour / highlight. Colours chosen to read on the dark panels (text) and to
// look like highlighter pens (highlight, with dark text on them).
struct NoteColor {
    const char* hex;
    const char* en;
    const char* ko;
};
const NoteColor kTextColors[] = {
    { "#ff6b6b", "Red", "빨강" },     { "#ffa94d", "Orange", "주황" }, { "#ffd43b", "Yellow", "노랑" }, { "#69db7c", "Green", "초록" },
    { "#4dabf7", "Blue", "파랑" },    { "#b197fc", "Purple", "보라" }, { "#f783ac", "Pink", "분홍" },   { "#adb5bd", "Gray", "회색" },
};
const NoteColor kHighlights[] = {
    { "#ffe066", "Yellow", "노랑" }, { "#8ce99a", "Green", "초록" }, { "#74c0fc", "Blue", "파랑" },
    { "#faa2c1", "Pink", "분홍" },   { "#ffc078", "Orange", "주황" },
};

QIcon swatchIcon(const QColor& color, bool highlight)
{
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm(QSize(16, 16) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(Pal::border, 1.0));
    p.setBrush(color);
    p.drawRoundedRect(QRectF(1.5, 1.5, 13, 13), 3, 3);
    if (highlight) {
        p.setPen(QColor(0x1b, 0x1b, 0x1b));
        QFont f = p.font();
        f.setPixelSize(10);
        f.setBold(true);
        p.setFont(f);
        p.drawText(QRectF(1.5, 1.5, 13, 13), Qt::AlignCenter, QStringLiteral("A"));
    }
    return QIcon(pm);
}

void addColorActions(QToolBar* bar, MarkdownNoteEdit* edit, const std::function<void()>& before)
{
    struct Kind {
        const char* icon;
        const char* en;
        const char* ko;
        const char* noneEn;
        const char* noneKo;
        bool highlight;
    };
    const Kind kinds[] = {
        { "md-color", "Text Color", "글자 색", "Default Color", "기본 색", false },
        { "highlighter", "Highlight", "형광펜", "No Highlight", "형광펜 없음", true },
    };
    for (const Kind& k : kinds) {
        const QString name = L(k.en, k.ko);
        auto* menu = new QMenu(bar);
        menu->setObjectName(QStringLiteral("NoteColorMenu"));
        menu->setProperty("format", QString::fromLatin1(k.icon));
        auto apply = [edit, before, highlight = k.highlight](const QString& hex) {
            if (before) before();
            if (highlight) edit->setHighlight(hex);
            else edit->setTextColor(hex);
            edit->setFocus();
        };
        if (k.highlight) {
            for (const NoteColor& c : kHighlights) {
                QAction* a = menu->addAction(swatchIcon(QColor(QLatin1String(c.hex)), true), L(c.en, c.ko));
                a->setProperty("color", QString::fromLatin1(c.hex));
                QObject::connect(a, &QAction::triggered, menu, [apply, hex = QString::fromLatin1(c.hex)] { apply(hex); });
            }
        } else {
            for (const NoteColor& c : kTextColors) {
                QAction* a = menu->addAction(swatchIcon(QColor(QLatin1String(c.hex)), false), L(c.en, c.ko));
                a->setProperty("color", QString::fromLatin1(c.hex));
                QObject::connect(a, &QAction::triggered, menu, [apply, hex = QString::fromLatin1(c.hex)] { apply(hex); });
            }
        }
        menu->addSeparator();
        QAction* none = menu->addAction(Icons::icon(QStringLiteral("clear")), L(k.noneEn, k.noneKo));
        none->setProperty("color", QString());
        QObject::connect(none, &QAction::triggered, menu, [apply] { apply(QString()); });

        auto* a = new QAction(Icons::icon(QString::fromLatin1(k.icon)), name, bar);
        a->setObjectName(QStringLiteral("Format/") + QString::fromLatin1(k.icon));
        a->setProperty("format", QString::fromLatin1(k.icon));
        a->setToolTip(name);
        a->setMenu(menu);
        bar->addAction(a);
        if (auto* b = qobject_cast<QToolButton*>(bar->widgetForAction(a))) {
            b->setObjectName(QStringLiteral("NoteFormatButton"));
            b->setProperty("format", QString::fromLatin1(k.icon));
            b->setPopupMode(QToolButton::InstantPopup);
            b->setFixedSize(Ui::controlSm, Ui::controlSm);
            b->setFocusPolicy(Qt::NoFocus);
            b->setCursor(Qt::PointingHandCursor);
            b->setAccessibleName(name);
        }
    }
}

// The Markdown format buttons, shared by the panel and the note window (Item #34).
QToolBar* buildFormatBar(QWidget* parent, MarkdownNoteEdit* edit, const std::function<void()>& before)
{
    auto* bar = new QToolBar(parent);
    bar->setObjectName(QStringLiteral("NoteFormatBar"));
    bar->setMovable(false);
    bar->setFloatable(false);
    bar->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
    bar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    struct Spec {
        const char* icon;
        const char* en;
        const char* ko;
        const char* keys;
        std::function<void(MarkdownNoteEdit*)> run;
        bool sepAfter;
    };
    const Spec specs[] = {
        { "md-heading", "Heading (click again for a smaller one)", "제목 (다시 누르면 더 작은 제목)", "", [](MarkdownNoteEdit* e) { e->toggleBlock(MarkdownNoteEdit::Heading); }, true },
        { "md-bold", "Bold", "굵게", "Ctrl+B", [](MarkdownNoteEdit* e) { e->toggleInline(MarkdownNoteEdit::Bold); }, false },
        { "md-italic", "Italic", "기울임", "Ctrl+I", [](MarkdownNoteEdit* e) { e->toggleInline(MarkdownNoteEdit::Italic); }, false },
        { "md-underline", "Underline", "밑줄", "Ctrl+U", [](MarkdownNoteEdit* e) { e->toggleInline(MarkdownNoteEdit::Underline); }, false },
        { "md-strike", "Strikethrough", "취소선", "Ctrl+Shift+X", [](MarkdownNoteEdit* e) { e->toggleInline(MarkdownNoteEdit::Strike); }, true },
        { "md-bullets", "Bulleted list", "글머리 기호 목록", "Ctrl+Shift+8", [](MarkdownNoteEdit* e) { e->toggleBlock(MarkdownNoteEdit::Bullets); }, false },
        { "md-numbers", "Numbered list", "번호 목록", "Ctrl+Shift+7", [](MarkdownNoteEdit* e) { e->toggleBlock(MarkdownNoteEdit::Numbers); }, false },
        { "md-checklist", "Checklist", "체크리스트", "Ctrl+Shift+9", [](MarkdownNoteEdit* e) { e->toggleBlock(MarkdownNoteEdit::Checklist); }, true },
        { "md-quote", "Quote", "인용", "", [](MarkdownNoteEdit* e) { e->toggleBlock(MarkdownNoteEdit::Quote); }, false },
        { "md-code", "Inline code", "인라인 코드", "Ctrl+E", [](MarkdownNoteEdit* e) { e->toggleInline(MarkdownNoteEdit::Code); }, false },
        { "link", "Link", "링크", "Ctrl+K", [](MarkdownNoteEdit* e) { e->insertLink(); }, false },
        { "md-divider", "Divider", "구분선", "", [](MarkdownNoteEdit* e) { e->insertDivider(); }, false },
    };
    for (const Spec& s : specs) {
        const QString name = L(s.en, s.ko);
        auto* a = new QAction(Icons::icon(QString::fromLatin1(s.icon)), name, bar);
        a->setObjectName(QStringLiteral("Format/") + QString::fromLatin1(s.icon));
        a->setProperty("format", QString::fromLatin1(s.icon));
        a->setToolTip(*s.keys ? QStringLiteral("%1 (%2)").arg(name, QLatin1String(s.keys)) : name);
        auto run = s.run;
        QObject::connect(a, &QAction::triggered, bar, [edit, before, run] {
            if (before) before();
            run(edit);
            edit->setFocus();
        });
        bar->addAction(a);
        if (auto* b = qobject_cast<QToolButton*>(bar->widgetForAction(a))) {
            b->setObjectName(QStringLiteral("NoteFormatButton"));
            b->setProperty("format", QString::fromLatin1(s.icon));
            b->setFixedSize(Ui::controlSm, Ui::controlSm);
            b->setFocusPolicy(Qt::NoFocus);  // the editor keeps focus and its selection
            b->setCursor(Qt::PointingHandCursor);
            b->setAccessibleName(name);
        }
        if (QString::fromLatin1(s.icon) == QLatin1String("md-strike")) addColorActions(bar, edit, before);
        if (s.sepAfter) bar->addSeparator();
    }
    if (auto* more = bar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"))) {
        more->setIcon(Icons::icon(QStringLiteral("more")));
        more->setToolTip(L("More formatting", "서식 더 보기"));
        more->setCursor(Qt::PointingHandCursor);
    }
    return bar;
}

} // namespace

// ============================================================================ panel

FrameNotesPanel::FrameNotesPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("FrameNotesPanel"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(Ui::space2, Ui::space2, Ui::space2, Ui::space2);  // as the Layers dock
    outer->setSpacing(Ui::space2);

    // Item #41 (6): the dock lists the saved notes only; notes are written and edited in the note
    // window. The top row is a compact header: the current frame, then small icon buttons for
    // + (write a note on this frame), edit (this frame's note), details and export.
    auto* headBar = new QFrame(this);
    headBar->setObjectName(QStringLiteral("NoteHeaderBar"));
    auto* head = new QHBoxLayout(headBar);
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(Ui::space1);
    auto* glyph = new QLabel(headBar);
    glyph->setPixmap(Icons::pixmap(QStringLiteral("notes"), Pal::textDim, 16, devicePixelRatioF()));
    glyph->setFixedSize(16, 16);
    head->addWidget(glyph);
    head->addSpacing(Ui::space1);
    m_header = new ElideLabel(QString(), 1, headBar);
    m_header->setObjectName(QStringLiteral("NoteHeader"));
    head->addWidget(m_header, 1);
    auto iconButton = [&](const char* icon, const QString& tip, const QString& accessible) {
        auto* b = new QToolButton(headBar);
        b->setObjectName(QStringLiteral("NoteModeButton"));
        b->setIcon(Icons::icon(QString::fromLatin1(icon)));
        b->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
        b->setFixedSize(Ui::controlSm, Ui::controlSm);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        b->setAccessibleName(accessible);
        head->addWidget(b);
        return b;
    };
    m_add = iconButton("plus", L("New note on this frame (Ctrl+Shift+N)", "이 프레임에 새 메모 (Ctrl+Shift+N)"), L("New Note", "새 메모"));
    m_editNote = iconButton("note-edit", L("Edit this frame's note in the note window", "이 프레임의 메모를 메모 창에서 편집"), L("Edit Note", "메모 편집"));
    m_details = iconButton("fullscreen", L("Details: open this note in a larger window", "자세히 보기: 이 메모를 큰 창에서 봅니다"), L("Details", "자세히 보기"));
    auto* exportBtn = iconButton("export", L("Export notes (CSV, Markdown, text)", "메모 내보내기 (CSV, 마크다운, 텍스트)"), L("Export...", "내보내기..."));
    outer->addWidget(headBar);

    // The former inline editor is kept as a hidden buffer for the current frame's text (the
    // main window syncs it); it is never shown.
    auto* editorCard = new QFrame(this);
    editorCard->setObjectName(QStringLiteral("NoteEditorCard"));
    editorCard->hide();
    auto* ev = new QVBoxLayout(editorCard);
    ev->setContentsMargins(0, 0, 0, 0);
    auto* modes = new QButtonGroup(this);
    m_editTab = new QToolButton(editorCard);
    m_editTab->setCheckable(true);
    m_editTab->setChecked(true);
    m_previewTab = new QToolButton(editorCard);
    m_previewTab->setCheckable(true);
    modes->addButton(m_editTab);
    modes->addButton(m_previewTab);
    modes->setExclusive(true);

    // Item #33: the note's title, above the Markdown body.
    m_title = new QLineEdit(editorCard);
    m_title->setObjectName(QStringLiteral("NoteTitleEdit"));
    m_title->setPlaceholderText(L("Title (optional)", "제목 (선택)"));
    m_title->setMaxLength(200);
    m_title->setClearButtonEnabled(true);
    ev->addWidget(m_title);

    m_edit = new MarkdownNoteEdit(editorCard);
    m_edit->setPlaceholderText(L("Write a note for this frame: timing, spacing, pose, acting…\nUse the buttons above for bold, lists and checklists. Ctrl+Enter saves.",
                                 "이 프레임의 메모를 작성하세요: 타이밍, 간격, 포즈, 연기…\n굵게, 목록, 체크리스트는 위 버튼으로 넣을 수 있습니다. Ctrl+Enter로 저장합니다."));
    m_edit->setMinimumHeight(110);
    m_preview = new MarkdownView(false, editorCard);
    m_preview->setObjectName(QStringLiteral("FrameNotePreview"));
    m_preview->setMinimumHeight(110);

    // Format toolbar: one row; what does not fit in a narrow dock goes to its overflow menu.
    m_toolbar = buildFormatBar(editorCard, m_edit, [this] {
        if (isPreviewing()) setPreviewing(false);
    });
    ev->addWidget(m_toolbar);

    m_stack = new QStackedWidget(editorCard);
    m_stack->addWidget(m_edit);
    m_stack->addWidget(m_preview);
    ev->addWidget(m_stack, 1);

    auto* row = new QHBoxLayout;
    row->setSpacing(Ui::space2);
    m_save = new QPushButton(L("Save Note", "메모 저장"), editorCard);
    m_save->setObjectName(QStringLiteral("Primary"));
    m_save->setCursor(Qt::PointingHandCursor);
    m_save->setToolTip(QStringLiteral("Ctrl+Enter"));
    m_delete = new QPushButton(L("Delete", "삭제"), editorCard);
    m_delete->setCursor(Qt::PointingHandCursor);
    row->addWidget(m_save);
    row->addWidget(m_delete);
    row->addStretch(1);
    ev->addLayout(row);

    // ---- list section (saved notes)
    auto* listBox = new QWidget(this);
    listBox->setObjectName(QStringLiteral("FrameNotesListBox"));
    auto* lv = new QVBoxLayout(listBox);
    lv->setContentsMargins(0, Ui::space1, 0, 0);
    lv->setSpacing(Ui::space2);
    auto* listHead = new QHBoxLayout;
    listHead->setSpacing(Ui::space2);
    auto* title = new QLabel(L("All Notes", "전체 메모"), listBox);
    title->setObjectName(QStringLiteral("NoteSectionTitle"));
    listHead->addWidget(title);
    m_countLabel = new QLabel(QStringLiteral("0"), listBox);
    m_countLabel->setObjectName(QStringLiteral("NoteCountBadge"));
    m_countLabel->setAlignment(Qt::AlignCenter);
    m_countLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    listHead->addWidget(m_countLabel);
    listHead->addStretch(1);
    m_filter = new QLineEdit(listBox);
    m_filter->setObjectName(QStringLiteral("NoteFilter"));
    m_filter->setPlaceholderText(L("Search", "검색"));
    m_filter->setToolTip(L("Search notes", "메모 검색"));
    m_filter->setClearButtonEnabled(true);
    m_filter->addAction(Icons::icon(QStringLiteral("zoom")), QLineEdit::LeadingPosition);
    m_filter->setMinimumWidth(100);
    m_filter->setMaximumWidth(220);
    listHead->addWidget(m_filter, 4);  // takes the room first, up to its maximum width
    lv->addLayout(listHead);
    m_list = new FrameNotesList(listBox);
    lv->addWidget(m_list, 1);
    outer->addWidget(listBox, 1);

    connect(m_editTab, &QToolButton::clicked, this, [this] {
        setPreviewing(false);
        QSettings().setValue("notes/preview", false);
        m_edit->setFocus();
    });
    connect(m_previewTab, &QToolButton::clicked, this, [this] {
        setPreviewing(true);
        QSettings().setValue("notes/preview", true);
    });
    connect(m_edit, &QPlainTextEdit::textChanged, this, [this] {
        if (isPreviewing()) m_preview->setNote(m_edit->toPlainText());
    });
    connect(m_preview, &MarkdownView::taskToggled, this, &FrameNotesPanel::previewTaskToggled);
    connect(m_save, &QPushButton::clicked, this, &FrameNotesPanel::saveRequested);
    connect(m_details, &QToolButton::clicked, this, &FrameNotesPanel::detailsRequested);
    connect(m_add, &QToolButton::clicked, this, &FrameNotesPanel::addRequested);
    connect(m_editNote, &QToolButton::clicked, this, &FrameNotesPanel::editNoteRequested);
    connect(m_delete, &QPushButton::clicked, this, &FrameNotesPanel::deleteRequested);
    connect(exportBtn, &QToolButton::clicked, this, &FrameNotesPanel::exportRequested);
    connect(m_filter, &QLineEdit::textChanged, m_list, &FrameNotesList::setFilter);
    connect(m_list, &FrameNotesList::exportRequested, this, &FrameNotesPanel::exportRequested);
}

QAction* FrameNotesPanel::formatAction(const QString& name) const
{
    for (QAction* a : m_toolbar->actions())
        if (a->property("format").toString() == name) return a;
    return nullptr;
}

QToolButton* FrameNotesPanel::formatButton(const QString& name) const
{
    for (QToolButton* b : m_toolbar->findChildren<QToolButton*>())
        if (b->property("format").toString() == name) return b;
    return nullptr;
}

bool FrameNotesPanel::isPreviewing() const
{
    return m_stack->currentWidget() == m_preview;
}

void FrameNotesPanel::setPreviewing(bool on)
{
    if (on && !isPreviewing()) {
        m_preview->setNote(m_edit->toPlainText());
        m_preview->verticalScrollBar()->setValue(0);
    }
    m_stack->setCurrentWidget(on ? static_cast<QWidget*>(m_preview) : m_edit);
    m_editTab->setChecked(!on);
    m_previewTab->setChecked(on);
    m_toolbar->setEnabled(m_edit->isEnabled());
}

void FrameNotesPanel::setCurrentHasNote(bool on)
{
    m_hasNote = on;
    m_editNote->setEnabled(m_editable && on);
    m_details->setEnabled(m_editable && on);
}

void FrameNotesPanel::setEditable(bool on)
{
    m_editable = on;
    m_add->setEnabled(on);
    m_editNote->setEnabled(on && m_hasNote);
    m_edit->setEnabled(on);
    m_title->setEnabled(on);
    m_details->setEnabled(on && m_hasNote);
    m_save->setEnabled(on);
    m_delete->setEnabled(on);
    m_toolbar->setEnabled(on);
}

void FrameNotesPanel::setNoteCount(int count)
{
    m_countLabel->setText(QString::number(count));
}

// ============================================================================ details window

FrameNoteWindow::FrameNoteWindow(QWidget* parent)
    : QWidget(parent, Qt::Window)
{
    setObjectName(QStringLiteral("FrameNoteWindow"));
    setAttribute(Qt::WA_StyledBackground, true);
    setWindowTitle(L("Frame Note", "프레임 메모"));
    resize(720, 640);
    setMinimumSize(460, 340);
    // Item #34: on a wide (full) screen the text keeps a readable width, centred (resizeEvent).
    auto* outer = new QHBoxLayout(this);
    outer->setContentsMargins(Ui::dialogMargin, Ui::space4, Ui::dialogMargin, Ui::space4);
    outer->setSpacing(0);
    m_column = new QWidget(this);
    outer->addWidget(m_column, 1);
    auto* v = new QVBoxLayout(m_column);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(Ui::space2);

    auto* head = new QHBoxLayout;
    m_head = head;
    head->setSpacing(Ui::space2);
    m_titleLabel = new QLabel(m_column);
    m_titleLabel->setObjectName(QStringLiteral("NoteWindowTitle"));
    m_titleLabel->setWordWrap(true);
    m_titleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    head->addWidget(m_titleLabel, 1);
    m_titleEdit = new QLineEdit(m_column);
    m_titleEdit->setObjectName(QStringLiteral("NoteWindowTitleEdit"));
    m_titleEdit->setPlaceholderText(L("Title (optional)", "제목 (선택)"));
    m_titleEdit->setMaxLength(200);
    m_titleEdit->setClearButtonEnabled(true);
    m_titleEdit->hide();
    head->addWidget(m_titleEdit, 1);
    m_full = new QToolButton(m_column);
    m_full->setObjectName(QStringLiteral("NoteModeButton"));
    m_full->setIcon(Icons::icon(QStringLiteral("fullscreen")));
    m_full->setIconSize(QSize(Ui::iconMd, Ui::iconMd));
    m_full->setFixedSize(Ui::controlSm, Ui::controlSm);
    m_full->setCheckable(true);
    m_full->setCursor(Qt::PointingHandCursor);
    m_full->setFocusPolicy(Qt::NoFocus);
    m_full->setToolTip(L("Full Screen (F11)", "전체 화면 (F11)"));
    m_full->setAccessibleName(L("Full Screen", "전체 화면"));
    head->addWidget(m_full, 0, Qt::AlignTop);
    v->addLayout(head);
    m_meta = new QLabel(m_column);
    m_meta->setObjectName(QStringLiteral("NoteWindowMeta"));
    m_meta->setWordWrap(true);
    v->addWidget(m_meta);

    m_pages = new QStackedWidget(m_column);
    m_view = new MarkdownView(false, m_pages);
    m_view->setObjectName(QStringLiteral("NoteWindowBody"));
    m_pages->addWidget(m_view);
    m_editPage = new QWidget(m_pages);
    auto* ev = new QVBoxLayout(m_editPage);
    ev->setContentsMargins(0, 0, 0, 0);
    ev->setSpacing(Ui::space2);
    m_editor = new MarkdownNoteEdit(m_editPage);
    m_editor->setObjectName(QStringLiteral("NoteWindowEditor"));
    m_editor->setPlaceholderText(L("Write a note for this frame: timing, spacing, pose, acting…\nUse the buttons above for bold, lists and checklists. Ctrl+Enter saves.",
                                   "이 프레임의 메모를 작성하세요: 타이밍, 간격, 포즈, 연기…\n굵게, 목록, 체크리스트는 위 버튼으로 넣을 수 있습니다. Ctrl+Enter로 저장합니다."));
    m_bar = buildFormatBar(m_editPage, m_editor, {});
    ev->addWidget(m_bar);
    ev->addWidget(m_editor, 1);
    m_pages->addWidget(m_editPage);
    v->addWidget(m_pages, 1);

    // Reading: previous / next, go to frame, edit, close.
    m_readRow = new QWidget(m_column);
    auto* row = new QHBoxLayout(m_readRow);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(Ui::space2);
    m_prev = new QPushButton(Icons::icon(QStringLiteral("step-back")), L("Previous", "이전"), m_readRow);
    m_next = new QPushButton(Icons::icon(QStringLiteral("step-fwd")), L("Next", "다음"), m_readRow);
    m_position = new QLabel(m_readRow);
    m_position->setObjectName(QStringLiteral("Muted"));
    m_goTo = new QPushButton(Icons::icon(QStringLiteral("target")), L("Go to Frame", "프레임으로 이동"), m_readRow);
    m_edit = new QPushButton(Icons::icon(QStringLiteral("note-edit")), L("Edit", "편집"), m_readRow);
    auto* close = new QPushButton(L("Close", "닫기"), m_readRow);
    close->setObjectName(QStringLiteral("Primary"));
    for (QPushButton* b : { m_prev, m_next, m_goTo, m_edit, close }) b->setCursor(Qt::PointingHandCursor);
    m_prev->setToolTip(L("Previous note (Page Up)", "이전 메모 (Page Up)"));
    m_next->setToolTip(L("Next note (Page Down)", "다음 메모 (Page Down)"));
    m_edit->setToolTip(L("Edit this note here", "이 창에서 메모를 편집합니다"));
    row->addWidget(m_prev);
    row->addWidget(m_next);
    row->addWidget(m_position);
    row->addStretch(1);
    row->addWidget(m_goTo);
    row->addWidget(m_edit);
    row->addWidget(close);
    v->addWidget(m_readRow);

    // Writing: save / cancel.
    m_editRow = new QWidget(m_column);
    auto* erow = new QHBoxLayout(m_editRow);
    erow->setContentsMargins(0, 0, 0, 0);
    erow->setSpacing(Ui::space2);
    auto* hint = new ElideLabel(L("Ctrl+Enter saves · Esc finishes editing", "Ctrl+Enter 저장 · Esc 편집 마침"), 1, m_editRow);
    hint->setObjectName(QStringLiteral("NoteWindowMeta"));
    erow->addWidget(hint, 1);
    auto* cancel = new QPushButton(L("Cancel", "취소"), m_editRow);
    cancel->setObjectName(QStringLiteral("NoteWindowCancel"));
    m_save = new QPushButton(L("Save Note", "메모 저장"), m_editRow);
    m_save->setObjectName(QStringLiteral("Primary"));
    m_save->setToolTip(QStringLiteral("Ctrl+Enter"));
    for (QPushButton* b : { cancel, m_save }) b->setCursor(Qt::PointingHandCursor);
    erow->addWidget(cancel);
    erow->addWidget(m_save);
    m_editRow->hide();
    v->addWidget(m_editRow);

    connect(m_prev, &QPushButton::clicked, this, [this] { step(-1); });
    connect(m_next, &QPushButton::clicked, this, [this] { step(1); });
    connect(m_goTo, &QPushButton::clicked, this, [this] { emit goToRequested(m_id, m_frame); });
    connect(m_edit, &QPushButton::clicked, this, [this] {
        const int i = indexOf(m_id, m_frame);
        if (i >= 0) editNote(m_entries[i]);
    });
    connect(close, &QPushButton::clicked, this, &QWidget::close);
    connect(cancel, &QPushButton::clicked, this, [this] { finishEdit(false); });
    connect(m_save, &QPushButton::clicked, this, [this] { finishEdit(true); });
    connect(m_full, &QToolButton::clicked, this, [this] { toggleFullScreen(); });
    connect(m_view, &MarkdownView::taskToggled, this, [this](int index) { emit taskToggled(m_id, m_frame, index); });
    m_editor->installEventFilter(this);
    m_titleEdit->installEventFilter(this);

    const QByteArray geometry = QSettings().value("notes/windowGeometry").toByteArray();
    if (!geometry.isEmpty()) restoreGeometry(geometry);
    setWindowState(windowState() & ~Qt::WindowFullScreen);
}

void FrameNoteWindow::closeEvent(QCloseEvent* e)
{
    if (m_editing) finishEdit(true);  // like the panel: leaving the editor keeps what was typed
    if (!isFullScreen()) QSettings().setValue("notes/windowGeometry", saveGeometry());
    else QTimer::singleShot(0, this, [this] {
        if (!isVisible()) setWindowState(windowState() & ~Qt::WindowFullScreen);  // opens normal next time
    });
    QWidget::closeEvent(e);
}

void FrameNoteWindow::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_F11) {
        toggleFullScreen();
        return;
    }
    if (e->key() == Qt::Key_Escape) {
        if (m_editing) finishEdit(true);
        else if (isFullScreen()) toggleFullScreen();
        else close();
        return;
    }
    if (!m_editing && e->key() == Qt::Key_PageUp) {
        step(-1);
        return;
    }
    if (!m_editing && e->key() == Qt::Key_PageDown) {
        step(1);
        return;
    }
    QWidget::keyPressEvent(e);
}

bool FrameNoteWindow::event(QEvent* e)
{
    // The window's own keys win over the main window's shortcuts (F11 there toggles the main
    // window's full screen, Page Up / Down step frames).
    if (e->type() == QEvent::ShortcutOverride) {
        auto* k = static_cast<QKeyEvent*>(e);
        const bool paging = !m_editing && (k->key() == Qt::Key_PageUp || k->key() == Qt::Key_PageDown);
        if (k->modifiers() == Qt::NoModifier && (k->key() == Qt::Key_F11 || k->key() == Qt::Key_Escape || paging)) {
            e->accept();
            return true;
        }
    }
    return QWidget::event(e);
}

bool FrameNoteWindow::eventFilter(QObject* obj, QEvent* e)
{
    if ((obj == m_editor || obj == m_titleEdit) && (e->type() == QEvent::ShortcutOverride || e->type() == QEvent::KeyPress)) {
        auto* k = static_cast<QKeyEvent*>(e);
        const bool enter = k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter;
        const bool ctrlEnter = enter && (k->modifiers() & Qt::ControlModifier);
        const bool titleEnter = enter && obj == m_titleEdit;
        const bool esc = k->key() == Qt::Key_Escape;
        const bool f11 = k->key() == Qt::Key_F11;
        if (e->type() == QEvent::ShortcutOverride) {
            if (ctrlEnter || titleEnter || esc || f11) e->accept();  // ours, not a window shortcut's
            return false;
        }
        if (ctrlEnter || esc) {
            finishEdit(true);
            return true;
        }
        if (titleEnter) {
            m_editor->setFocus();
            return true;
        }
        if (f11) {
            toggleFullScreen();
            return true;
        }
    }
    return QWidget::eventFilter(obj, e);
}

void FrameNoteWindow::changeEvent(QEvent* e)
{
    QWidget::changeEvent(e);
    if (e->type() != QEvent::WindowStateChange) return;
    const bool full = isFullScreen();
    m_full->setChecked(full);
    m_full->setToolTip(full ? L("Exit Full Screen (F11)", "전체 화면 끝내기 (F11)") : L("Full Screen (F11)", "전체 화면 (F11)"));
}

void FrameNoteWindow::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);
    constexpr int kMaxColumn = 1120;
    const int side = std::max<int>(Ui::dialogMargin, (width() - kMaxColumn) / 2);
    if (layout()->contentsMargins().left() != side) layout()->setContentsMargins(side, Ui::space4, side, Ui::space4);
}

void FrameNoteWindow::toggleFullScreen()
{
    if (isFullScreen()) showNormal();
    else showFullScreen();
    m_full->setChecked(isFullScreen());
    activateWindow();
}

int FrameNoteWindow::indexOf(const QString& sourceId, int frame) const
{
    for (int i = 0; i < m_entries.size(); ++i)
        if (m_entries[i].sourceId == sourceId && m_entries[i].frame == frame) return i;
    return -1;
}

bool FrameNoteWindow::hasNote() const
{
    return indexOf(m_id, m_frame) >= 0;
}

void FrameNoteWindow::setEntries(const QVector<FrameNoteEntry>& entries)
{
    m_entries = entries;
    std::stable_sort(m_entries.begin(), m_entries.end(), [](const FrameNoteEntry& a, const FrameNoteEntry& b) {
        if ((a.timelineFrame < 0) != (b.timelineFrame < 0)) return a.timelineFrame >= 0;
        if (a.timelineFrame != b.timelineFrame) return a.timelineFrame < b.timelineFrame;
        if (a.clip != b.clip) return a.clip < b.clip;
        return a.frame < b.frame;
    });
    render();
}

void FrameNoteWindow::showNote(const QString& sourceId, int frame)
{
    if (m_editing && (sourceId != m_id || frame != m_frame)) finishEdit(true);
    m_id = sourceId;
    m_frame = frame;
    render();
    show();
    raise();
    activateWindow();
}

void FrameNoteWindow::step(int delta)
{
    if (m_editing) return;
    const int i = indexOf(m_id, m_frame);
    const int n = i + delta;
    if (i < 0 || n < 0 || n >= m_entries.size()) return;
    m_id = m_entries[n].sourceId;
    m_frame = m_entries[n].frame;
    render();
    emit goToRequested(m_id, m_frame);  // the viewer follows the note being read
}

void FrameNoteWindow::editNote(const FrameNoteEntry& draft)
{
    if (m_editing && (draft.sourceId != m_id || draft.frame != m_frame)) finishEdit(true);
    const bool same = m_editing && draft.sourceId == m_id && draft.frame == m_frame;
    m_id = draft.sourceId;
    m_frame = draft.frame;
    if (!same) {
        m_draft = draft;
        m_titleEdit->setText(draft.title);
        m_editor->setPlainText(draft.text);
        m_editor->moveCursor(QTextCursor::End);
    }
    m_editing = true;
    render();
    show();
    raise();
    activateWindow();
    m_editor->setFocus();
}

void FrameNoteWindow::finishEdit(bool save)
{
    if (!m_editing) return;
    const QString title = m_titleEdit->text();
    const QString text = m_editor->toPlainText();
    m_editing = false;
    const bool changed = title.simplified() != m_draft.title.simplified() || text.trimmed() != m_draft.text.trimmed();
    if (save && changed) emit saveRequested(m_id, m_frame, title, text);
    render();
    m_view->setFocus();
    // A new note that was not written (or a note emptied): nothing left to show.
    if (!hasNote() && isVisible()) QTimer::singleShot(0, this, [this] {
        if (!m_editing && !hasNote()) close();
    });
}

void FrameNoteWindow::setMeta(const FrameNoteEntry& e)
{
    QStringList meta{ e.timelineFrame >= 0 ? L("Frame %1", "프레임 %1").arg(e.timelineFrame) : L("Not on the timeline", "타임라인에 없음"), e.clip, e.time,
                      L("source %1", "소스 %1").arg(e.frame) };
    meta.removeAll(QString());
    m_meta->setText(meta.join(QStringLiteral("  ·  ")));
}

void FrameNoteWindow::render()
{
    const int i = indexOf(m_id, m_frame);
    const bool ok = i >= 0;
    m_titleLabel->setVisible(!m_editing);
    m_titleEdit->setVisible(m_editing);
    // Item #36: the full-screen button is exactly as tall as the title field beside it (square),
    // and centred on the title line when reading.
    m_titleEdit->ensurePolished();
    const int side = m_editing ? m_titleEdit->sizeHint().height() : Ui::controlSm;
    if (m_full->height() != side || m_full->width() != side) m_full->setFixedSize(side, side);
    m_head->setAlignment(m_full, m_editing ? Qt::AlignVCenter : Qt::AlignTop);
    m_pages->setCurrentWidget(m_editing ? m_editPage : static_cast<QWidget*>(m_view));
    m_readRow->setVisible(!m_editing);
    m_editRow->setVisible(m_editing);
    if (m_editing) {
        setMeta(ok ? m_entries[i] : m_draft);
        setWindowTitle(QStringLiteral("%1 — %2").arg(L("Edit Frame Note", "프레임 메모 편집"), m_draft.clip));
        return;
    }
    if (ok) {
        const FrameNoteEntry& e = m_entries[i];
        const QString title = NoteMarkdown::displayTitle(e.title, e.text);
        m_titleLabel->setText(title.isEmpty() ? L("(Untitled note)", "(제목 없는 메모)") : title);
        setMeta(e);
        if (m_view->note() != e.text) {
            const int scroll = m_view->verticalScrollBar()->value();
            m_view->setNote(e.text);
            m_view->verticalScrollBar()->setValue(scroll);
        }
        m_position->setText(QStringLiteral("%1 / %2").arg(i + 1).arg(m_entries.size()));
        setWindowTitle(QStringLiteral("%1 — %2").arg(L("Frame Note", "프레임 메모"), title.isEmpty() ? e.clip : title));
    } else {
        m_titleLabel->setText(L("This note was deleted.", "이 메모는 삭제되었습니다."));
        m_meta->clear();
        m_view->setNote(QString());
        m_position->clear();
    }
    m_prev->setEnabled(ok && i > 0);
    m_next->setEnabled(ok && i + 1 < m_entries.size());
    m_goTo->setEnabled(ok);
    m_edit->setEnabled(ok);
}
