#include "plugins/PluginManagerDock.h"

#include "Lang.h"
#include "app/Edition.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginManifest.h"
#include "ui/Icons.h"
#include "ui/Palette.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTextLayout>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace charonos::plugins {

namespace {

constexpr int kCardMinW = 250;
constexpr int kCardH = 132;
constexpr int kGap = 12;

QString humanSize(qint64 bytes)
{
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
}

qint64 dirSize(const QString& path)
{
    qint64 total = 0;
    QDirIterator it(path, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

bool isOfficialOrBuiltin(const PluginRecord& record)
{
    return record.rootKind == QLatin1String("official") || record.rootKind == QLatin1String("builtin");
}

QString localizedPluginName(const QString& id, const QString& name)
{
    if (id == QLatin1String("org.charonos.timeline")) return L("Timeline", "타임라인");
    if (id == QLatin1String("org.charonos.tracking")) return L("Tracking", "트래킹");
    if (id == QLatin1String("org.charonos.viewport3d")) return L("3D Viewport", "3D 뷰포트");
    if (id == QLatin1String("org.charonos.maya")) return L("Maya", "Maya 플러그인");
    return name.isEmpty() ? id : name;
}

QString pluginDescription(const QString& id, const QString& manifestText)
{
    if (id == QLatin1String("org.charonos.timeline"))
        return L("Edit your cut on a multi-track timeline: trim, move and fade clips.",
                 "여러 트랙 타임라인에서 컷을 편집합니다. 클립을 자르고, 옮기고, 페이드를 겁니다.");
    if (id == QLatin1String("org.charonos.tracking"))
        return L("Follow a point or an object across frames and keep notes attached to it.",
                 "프레임을 따라 점이나 물체를 추적하고, 그 위에 메모를 붙여 둡니다.");
    if (id == QLatin1String("org.charonos.viewport3d"))
        return L("Open 3D models and animated scenes right next to your footage.",
                 "3D 모델과 애니메이션 장면을 영상 바로 옆에 열어 봅니다.");
    if (id == QLatin1String("org.charonos.maya"))
        return L("Receive the live Maya viewport and playblasts directly in CHARONOS.",
                 "Maya 뷰포트와 플레이블라스트를 CHARONOS에서 바로 받아 봅니다.");
    if (!manifestText.isEmpty()) return manifestText;
    return L("No description provided.", "설명이 없습니다.");
}

QString localizedOrigin(const QString& rootKind)
{
    if (rootKind == QLatin1String("official")) return L("Official", "공식");
    if (rootKind == QLatin1String("builtin")) return L("Built-in", "내장");
    return L("User", "사용자");
}

QString localizedState(PluginState state)
{
    switch (state) {
    case PluginState::Loaded:
    case PluginState::Enabled: return L("On", "켜짐");
    case PluginState::Failed: return L("Failed", "실패");
    case PluginState::Disabled:
    case PluginState::Installed:
    case PluginState::Discovered: return L("Off", "꺼짐");
    case PluginState::Uninstalled: return L("Removed", "제거됨");
    }
    return pluginStateName(state);
}

QString stateTone(PluginState state)
{
    switch (state) {
    case PluginState::Loaded:
    case PluginState::Enabled: return QStringLiteral("on");
    case PluginState::Failed: return QStringLiteral("error");
    default: return QStringLiteral("off");
    }
}

QString friendlyPermission(const QString& p)
{
    if (p == QLatin1String("official")) return {};
    if (p.startsWith(QLatin1String("ui:"))) return L("Adds menus and panels", "메뉴와 패널 추가");
    if (p == QLatin1String("timeline:edit")) return L("Edits the timeline", "타임라인 편집");
    if (p == QLatin1String("tracking:edit")) return L("Edits tracking data", "트래킹 데이터 편집");
    if (p == QLatin1String("media:3d")) return L("Opens 3D files", "3D 파일 열기");
    if (p == QLatin1String("bridge:maya")) return L("Connects to Maya", "Maya와 연결");
    return p;
}

QString glyphFor(const QString& id)
{
    if (id == QLatin1String("org.charonos.timeline")) return QStringLiteral("film");
    if (id == QLatin1String("org.charonos.tracking")) return QStringLiteral("target");
    if (id == QLatin1String("org.charonos.viewport3d")) return QStringLiteral("box");
    if (id == QLatin1String("org.charonos.maya")) return QStringLiteral("monitor");
    return {};
}

QColor tileColor(const QString& id)
{
    // Muted tones that sit well on the warm dark chrome; official plugins get fixed colours.
    static const QColor tones[] = { QColor(0x5b, 0x84, 0xb1), QColor(0x6f, 0x8a, 0x55), QColor(0x8a, 0x76, 0xb0),
                                    QColor(0x4f, 0x8a, 0x86), QColor(0xb8, 0x6e, 0x52), QColor(0xa8, 0x86, 0x4e),
                                    QColor(0xa0, 0x67, 0x7f) };
    if (id == QLatin1String("org.charonos.timeline")) return tones[0];
    if (id == QLatin1String("org.charonos.tracking")) return tones[1];
    if (id == QLatin1String("org.charonos.viewport3d")) return tones[2];
    if (id == QLatin1String("org.charonos.maya")) return tones[3];
    if (id.isEmpty()) return Pal::raised;
    return tones[qHash(id) % (sizeof(tones) / sizeof(tones[0]))];
}

// App-icon style tile: rounded square in the plugin's colour with a glyph or its initial.
QPixmap tilePixmap(const QString& id, const QString& name, const QString& glyph, int size, qreal dpr)
{
    QPixmap pm(QSize(size, size) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor c = tileColor(id);
    QLinearGradient g(0, 0, 0, size);
    g.setColorAt(0, c.lighter(118));
    g.setColorAt(1, c.darker(112));
    p.setPen(Qt::NoPen);
    p.setBrush(g);
    p.drawRoundedRect(QRectF(0, 0, size, size), size * 0.24, size * 0.24);
    const QColor ink(255, 255, 255, 235);
    if (!glyph.isEmpty()) {
        const int gs = qRound(size * 0.58);
        p.drawPixmap(QRect((size - gs) / 2, (size - gs) / 2, gs, gs), Icons::pixmap(glyph, ink, gs, dpr));
    } else {
        QFont f;
        f.setPixelSize(qRound(size * 0.46));
        f.setBold(true);
        p.setFont(f);
        p.setPen(ink);
        const QString letter = (name.isEmpty() ? id : name).left(1).toUpper();
        p.drawText(QRectF(0, 0, size, size), Qt::AlignCenter, letter);
    }
    return pm;
}

void repolish(QWidget* w)
{
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

// Label that never forces its parent wider: the text is elided to the width it gets, over at
// most `maxLines` lines. The full text is in the tool tip when it does not fit.
class ElideLabel final : public QLabel {
public:
    ElideLabel(const QString& text, int maxLines, QWidget* parent)
        : QLabel(text, parent)
        , m_lines(maxLines)
    {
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
        bool elided = false;
        QTextLayout layout(t, font());
        layout.beginLayout();
        int y = r.top();
        for (int n = 1;; ++n) {
            QTextLine line = layout.createLine();
            if (!line.isValid()) break;
            line.setLineWidth(r.width());
            QString part = t.mid(line.textStart(), line.textLength());
            if (n == m_lines && line.textStart() + line.textLength() < t.size()) {
                part = fm.elidedText(t.mid(line.textStart()), Qt::ElideRight, r.width());
                elided = true;
            } else if (fm.horizontalAdvance(part.trimmed()) > r.width()) {
                part = fm.elidedText(part, Qt::ElideRight, r.width());
                elided = true;
            }
            p.drawText(QPoint(r.left(), y + fm.ascent()), part);
            y += fm.lineSpacing();
            if (n == m_lines) break;
        }
        layout.endLayout();
        const QString tip = elided ? t : QString();
        if (toolTip() != tip) const_cast<ElideLabel*>(this)->setToolTip(tip);
    }

private:
    int m_lines = 1;
};

// Clickable card frame (no moc needed: the click is a plain callback).
class PluginCard final : public QFrame {
public:
    explicit PluginCard(QWidget* parent)
        : QFrame(parent)
    {
        setObjectName(QStringLiteral("PluginCard"));
        setAttribute(Qt::WA_StyledBackground, true);
        setCursor(Qt::PointingHandCursor);
    }
    std::function<void()> onClick;

protected:
    void mousePressEvent(QMouseEvent* e) override
    {
        if (e->button() == Qt::LeftButton && onClick) onClick();
        QFrame::mousePressEvent(e);
    }
};

// Responsive card grid: as many equal columns as fit, cards fill the width. Cards are placed by
// hand (no QLayout) so the grid never forces the window wider than it is; its height follows
// the number of rows.
class CardGrid final : public QWidget {
public:
    explicit CardGrid(QWidget* parent)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }
    void setCards(const QVector<QWidget*>& cards)
    {
        for (QWidget* w : std::as_const(m_cards)) {
            w->hide();
            w->deleteLater();  // a card's own button may be the sender of the refresh
        }
        m_cards = cards;
        relayout();
    }
    const QVector<QWidget*>& cards() const { return m_cards; }
    QSize sizeHint() const override { return { kCardMinW, height() }; }
    QSize minimumSizeHint() const override { return { kCardMinW, height() }; }
    // Row height = the tallest card's content (styled fonts, the 44 px tile, two description
    // lines, the action row), never less than kCardH. A fixed height squeezed the layout on larger
    // fonts / DPI scales so the description slid up under the icon tile.
    static int contentHeight(QWidget* w)
    {
        w->ensurePolished();
        for (QWidget* child : w->findChildren<QWidget*>()) child->ensurePolished();
        QLayout* l = w->layout();
        if (!l) return kCardH;
        l->invalidate();
        return std::max(kCardH, l->minimumSize().height());
    }
    void relayout()
    {
        const int avail = std::max(kCardMinW, width());
        const int cols = std::max(1, (avail + kGap) / (kCardMinW + kGap));
        const int cardW = (avail - (cols - 1) * kGap) / cols;
        int rowH = kCardH;
        for (QWidget* w : std::as_const(m_cards))
            if (!w->property("filteredOut").toBool()) rowH = std::max(rowH, contentHeight(w));
        int i = 0;
        for (QWidget* w : std::as_const(m_cards)) {
            if (w->property("filteredOut").toBool()) {
                w->hide();
                continue;
            }
            w->setGeometry((i % cols) * (cardW + kGap), (i / cols) * (rowH + kGap), cardW, rowH);
            w->show();
            ++i;
        }
        const int rows = (i + cols - 1) / cols;
        const int h = rows > 0 ? rows * rowH + (rows - 1) * kGap : 0;
        if (height() != h) {
            setFixedHeight(h);
            updateGeometry();
        }
    }

protected:
    void resizeEvent(QResizeEvent* e) override
    {
        QWidget::resizeEvent(e);
        relayout();
    }

private:
    QVector<QWidget*> m_cards;
};

QPushButton* makeButton(const QString& text, QWidget* parent, const char* objectName = nullptr)
{
    auto* b = new QPushButton(text, parent);
    b->setFixedHeight(30);
    b->setCursor(Qt::PointingHandCursor);
    if (objectName) b->setObjectName(QLatin1String(objectName));
    return b;
}

QLabel* makeBadge(const QString& text, const QString& tone, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setObjectName(QStringLiteral("PluginBadge"));
    l->setProperty("tone", tone);
    l->setAlignment(Qt::AlignCenter);
    return l;
}

struct CardSpec {
    QString kind;   // "package" | "record"
    QString key;    // package path or plugin id
    QString id;
    QString name;
    QString meta;
    QString description;
    QString badge;
    QString tone;
    QString action;
    bool actionEnabled = true;
    bool primaryAction = false;
    QString glyph;
    QString search;
};

PluginCard* makeCard(const CardSpec& s, QWidget* parent, std::function<void()> onSelect, std::function<void()> onAction)
{
    auto* card = new PluginCard(parent);
    card->setProperty("selKind", s.kind);
    card->setProperty("selKey", s.key);
    card->setProperty("search", s.search);
    card->onClick = std::move(onSelect);

    auto* v = new QVBoxLayout(card);
    v->setContentsMargins(14, 12, 14, 12);
    v->setSpacing(6);

    auto* top = new QHBoxLayout;
    top->setSpacing(12);
    auto* tile = new QLabel(card);
    tile->setFixedSize(44, 44);
    tile->setPixmap(tilePixmap(s.id, s.name, s.glyph, 44, card->devicePixelRatioF()));
    top->addWidget(tile, 0, Qt::AlignTop);
    auto* names = new QVBoxLayout;
    names->setSpacing(1);
    auto* name = new ElideLabel(s.name, 1, card);
    name->setObjectName(QStringLiteral("PluginCardName"));
    names->addWidget(name);
    auto* meta = new ElideLabel(s.meta, 1, card);
    meta->setObjectName(QStringLiteral("PluginCardMeta"));
    names->addWidget(meta);
    names->addStretch(1);
    top->addLayout(names, 1);
    v->addLayout(top);

    auto* desc = new ElideLabel(s.description, 2, card);
    desc->setObjectName(QStringLiteral("PluginCardDesc"));
    v->addWidget(desc);
    v->addStretch(1);

    auto* bottom = new QHBoxLayout;
    bottom->setSpacing(8);
    if (!s.badge.isEmpty()) bottom->addWidget(makeBadge(s.badge, s.tone, card));
    bottom->addStretch(1);
    if (!s.action.isEmpty()) {
        auto* act = makeButton(s.action, card, s.primaryAction ? "Primary" : "PluginCardAction");
        act->setFixedHeight(28);
        act->setEnabled(s.actionEnabled);
        QObject::connect(act, &QPushButton::clicked, card, [onAction] {
            if (onAction) onAction();
        });
        bottom->addWidget(act);
    }
    v->addLayout(bottom);
    return card;
}

QScrollArea* wrapScroll(QWidget* content, QWidget* parent)
{
    auto* scroll = new QScrollArea(parent);
    scroll->setObjectName(QStringLiteral("PluginScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    return scroll;
}

bool isPluginArchive(const QUrl& url)
{
    if (!url.isLocalFile()) return false;
    const QString suffix = QFileInfo(url.toLocalFile()).suffix().toLower();
    return suffix == QLatin1String("zip") || suffix == QLatin1String("chplugin");
}

}  // namespace

PluginManagerDock::PluginManagerDock(PluginHost* host, QWidget* parent)
    : QWidget(parent)
    , m_host(host)
{
    setAttribute(Qt::WA_StyledBackground, true);
    setAcceptDrops(true);
    buildUi();
    if (m_host)
        connect(m_host, &PluginHost::pluginsChanged, this, &PluginManagerDock::refresh);
    refresh();
    // Open where there is something to do: new packages first, otherwise what is installed.
    m_tabs->setCurrentIndex(m_packages.isEmpty() ? 1 : 0);
    syncSelectionToTab();
}

void PluginManagerDock::buildUi()
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // --- header: title, search, guide, install ---------------------------------------------
    auto* header = new QWidget(this);
    header->setObjectName(QStringLiteral("PluginToolbar"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    auto* hl = new QHBoxLayout(header);
    hl->setContentsMargins(18, 12, 18, 12);
    hl->setSpacing(10);

    auto* titles = new QVBoxLayout;
    titles->setSpacing(2);
    auto* title = new QLabel(L("Plugins", "플러그인"), header);
    title->setObjectName(QStringLiteral("PluginTitle"));
    auto* subtitle = new ElideLabel(L("Add features to CHARONOS. Turn them on or off at any time.",
                                      "CHARONOS에 기능을 더하세요. 언제든 켜고 끌 수 있습니다."),
                                    1, header);
    subtitle->setObjectName(QStringLiteral("Muted"));
    titles->addWidget(title);
    titles->addWidget(subtitle);
    hl->addLayout(titles, 1);

    m_filterEdit = new QLineEdit(header);
    m_filterEdit->setObjectName(QStringLiteral("PluginFilterEdit"));
    m_filterEdit->setPlaceholderText(L("Search plugins", "플러그인 검색"));
    m_filterEdit->setClearButtonEnabled(true);
    m_filterEdit->setFixedHeight(32);
    m_filterEdit->setMinimumWidth(180);
    m_filterEdit->setMaximumWidth(260);
    connect(m_filterEdit, &QLineEdit::textChanged, this, &PluginManagerDock::applyFilter);
    hl->addWidget(m_filterEdit, 1);

    auto* refreshBtn = new QToolButton(header);
    refreshBtn->setObjectName(QStringLiteral("PluginRefreshButton"));
    refreshBtn->setIcon(Icons::icon(QStringLiteral("refresh")));
    refreshBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    refreshBtn->setFixedSize(32, 32);
    refreshBtn->setToolTip(L("Refresh", "새로고침"));
    refreshBtn->setCursor(Qt::PointingHandCursor);
    connect(refreshBtn, &QToolButton::clicked, this, &PluginManagerDock::onRefreshClicked);
    hl->addWidget(refreshBtn);

    auto* guideBtn = makeButton(L("Guide", "가이드"), header, "PluginGuideButton");
    guideBtn->setFixedHeight(32);
    guideBtn->setIcon(Icons::icon(QStringLiteral("help")));
    guideBtn->setToolTip(L("How to install, use and make plugins", "플러그인 설치·사용·제작 방법"));
    connect(guideBtn, &QPushButton::clicked, this, &PluginManagerDock::onGuide);
    hl->addWidget(guideBtn);

    auto* installTop = makeButton(L("Install from File…", "파일에서 설치…"), header, "Primary");
    installTop->setFixedHeight(32);
    installTop->setProperty("pluginInstallTop", true);
    installTop->setToolTip(L("Install a .chplugin or .zip plugin package. You can also drag one into this window.",
                             ".chplugin 또는 .zip 플러그인 패키지를 설치합니다. 이 창으로 끌어다 놓아도 됩니다."));
    connect(installTop, &QPushButton::clicked, this, &PluginManagerDock::onInstall);
    hl->addWidget(installTop);
    root->addWidget(header);

    // --- body: tabs with card grids + detail panel -------------------------------------------
    auto* body = new QWidget(this);
    body->setObjectName(QStringLiteral("PluginBody"));
    auto* bl = new QHBoxLayout(body);
    bl->setContentsMargins(18, 8, 18, 12);
    bl->setSpacing(14);

    m_tabs = new QTabWidget(body);
    m_tabs->setObjectName(QStringLiteral("PluginManagerTabs"));
    m_tabs->setDocumentMode(true);
    m_tabs->tabBar()->setDrawBase(false);
    m_tabs->addTab(buildCardPage(m_discoverGrid, m_discoverEmpty,
                                 L("No plugin packages are waiting in the packages folder. Use Install from File… "
                                   "or drop a .chplugin / .zip file here.",
                                   "packages 폴더에 설치할 패키지가 없습니다. ‘파일에서 설치…’를 누르거나 "
                                   ".chplugin / .zip 파일을 여기로 끌어다 놓으세요.")),
                   L("Discover", "둘러보기"));
    m_tabs->addTab(buildCardPage(m_installedGrid, m_installedEmpty,
                                 L("No plugins installed yet.", "설치된 플러그인이 없습니다.")),
                   L("Installed", "설치됨"));
    m_tabs->addTab(buildCardPage(m_updatesGrid, m_updatesEmpty,
                                 L("Everything is up to date.", "모든 플러그인이 최신입니다.")),
                   L("Updates", "업데이트"));
    buildDeveloper();
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int) { syncSelectionToTab(); });
    bl->addWidget(m_tabs, 1);
    bl->addWidget(buildDetailPanel());
    root->addWidget(body, 1);

    // --- footer ---------------------------------------------------------------------------
    auto* footer = new QWidget(this);
    footer->setObjectName(QStringLiteral("PluginStatusBar"));
    footer->setAttribute(Qt::WA_StyledBackground, true);
    footer->setFixedHeight(40);
    auto* fl = new QHBoxLayout(footer);
    fl->setContentsMargins(18, 0, 12, 0);
    fl->setSpacing(10);
    m_statusText = new QLabel(footer);
    m_statusText->setObjectName(QStringLiteral("Muted"));
    fl->addWidget(m_statusText, 1);
    auto* closeBtn = makeButton(L("Close", "닫기"), footer);
    closeBtn->setMinimumWidth(80);
    connect(closeBtn, &QPushButton::clicked, this, &QWidget::close);
    fl->addWidget(closeBtn);
    root->addWidget(footer);
}

QWidget* PluginManagerDock::buildCardPage(QWidget*& grid, QLabel*& empty, const QString& emptyText)
{
    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("PluginCardPage"));
    auto* v = new QVBoxLayout(content);
    v->setContentsMargins(0, 12, 4, 4);
    v->setSpacing(12);
    grid = new CardGrid(content);
    v->addWidget(grid);
    empty = new QLabel(emptyText, content);
    empty->setObjectName(QStringLiteral("PluginEmpty"));
    empty->setWordWrap(true);
    empty->setAlignment(Qt::AlignCenter);
    v->addWidget(empty);
    v->addStretch(1);
    return wrapScroll(content, m_tabs);
}

QWidget* PluginManagerDock::buildDetailPanel()
{
    m_detail = new QFrame(this);
    m_detail->setObjectName(QStringLiteral("PluginDetail"));
    m_detail->setAttribute(Qt::WA_StyledBackground, true);
    m_detail->setFixedWidth(290);
    // The content scrolls when the window is short (800x540): a squeezed layout stacked the icon
    // over the name and the Enable button over the description.
    auto* outer = new QVBoxLayout(m_detail);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* scroll = new QScrollArea(m_detail);
    scroll->setObjectName(QStringLiteral("PluginDetailScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("PluginDetailBody"));
    auto* v = new QVBoxLayout(body);
    v->setContentsMargins(18, 18, 18, 16);
    v->setSpacing(8);

    m_detailIcon = new QLabel(m_detail);
    m_detailIcon->setFixedSize(64, 64);
    v->addWidget(m_detailIcon);

    m_detailName = new QLabel(m_detail);
    m_detailName->setObjectName(QStringLiteral("PluginDetailName"));
    m_detailName->setWordWrap(true);
    v->addWidget(m_detailName);

    m_detailMeta = new QLabel(m_detail);
    m_detailMeta->setObjectName(QStringLiteral("Muted"));
    m_detailMeta->setWordWrap(true);
    v->addWidget(m_detailMeta);

    auto* badgeRow = new QHBoxLayout;
    m_detailBadge = makeBadge(QString(), QStringLiteral("off"), m_detail);
    badgeRow->addWidget(m_detailBadge);
    badgeRow->addStretch(1);
    v->addLayout(badgeRow);

    // Actions come first so they are always visible without scrolling.
    auto* actions = new QHBoxLayout;
    actions->setSpacing(8);
    m_detailPrimary = makeButton(QString(), m_detail, "Primary");
    m_detailPrimary->setProperty("pluginDetailPrimary", true);
    m_detailUpdate = makeButton(L("Update", "업데이트"), m_detail, "PluginDetailUpdate");
    actions->addWidget(m_detailPrimary, 1);
    actions->addWidget(m_detailUpdate, 1);
    v->addLayout(actions);

    m_detailDesc = new QLabel(m_detail);
    m_detailDesc->setObjectName(QStringLiteral("PluginDetailDesc"));
    m_detailDesc->setWordWrap(true);
    v->addWidget(m_detailDesc);

    auto addKey = [&](const QString& text) {
        auto* k = new QLabel(text, m_detail);
        k->setObjectName(QStringLiteral("PluginDetailKey"));
        v->addWidget(k);
    };
    addKey(L("What it can do", "할 수 있는 일"));
    m_detailPerms = new QLabel(m_detail);
    m_detailPerms->setWordWrap(true);
    v->addWidget(m_detailPerms);

    addKey(L("Size", "크기"));
    m_detailSize = new QLabel(m_detail);
    v->addWidget(m_detailSize);

    addKey(L("Location", "위치"));
    m_detailPath = new QLabel(m_detail);
    m_detailPath->setObjectName(QStringLiteral("PluginMonoValue"));
    m_detailPath->setWordWrap(true);
    m_detailPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(m_detailPath);

    m_detailError = new QLabel(m_detail);
    m_detailError->setObjectName(QStringLiteral("PluginErrorText"));
    m_detailError->setWordWrap(true);
    m_detailError->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(m_detailError);

    v->addStretch(1);
    m_detailHint = new QLabel(m_detail);
    m_detailHint->setObjectName(QStringLiteral("Muted"));
    m_detailHint->setWordWrap(true);
    v->addWidget(m_detailHint);

    m_detailUninstall = makeButton(L("Uninstall", "제거"), m_detail, "SettingsDanger");
    v->addWidget(m_detailUninstall);
    scroll->setWidget(body);
    outer->addWidget(scroll);

    connect(m_detailPrimary, &QPushButton::clicked, this, [this] {
        if (m_selKind == Sel::Record) {
            onToggle(m_selKey);
        } else if (m_selKind == Sel::Package) {
            if (const auto* pkg = packageForPath(m_selKey)) {
                if (m_host && m_host->find(pkg->id)) onUpdate(pkg->id);
                else installPath(pkg->path);
            }
        }
    });
    connect(m_detailUpdate, &QPushButton::clicked, this, [this] {
        if (m_selKind == Sel::Record) onUpdate(m_selKey);
    });
    connect(m_detailUninstall, &QPushButton::clicked, this, [this] {
        if (m_selKind == Sel::Record) onUninstall(m_selKey);
    });
    return m_detail;
}

void PluginManagerDock::buildDeveloper()
{
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 16, 4, 4);
    layout->setSpacing(14);

    auto* intro = new QLabel(L("Build your own plugin with Python. Start from an SDK example, then package the "
                               "folder as a .chplugin (zip) and install it from this window.",
                               "Python으로 직접 플러그인을 만들 수 있습니다. SDK 예제에서 시작해 폴더를 "
                               ".chplugin(zip)으로 묶은 뒤 이 창에서 설치하세요."),
                             page);
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(8);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto addRow = [&](const QString& keyText, const QString& valText) {
        auto* k = new QLabel(keyText, page);
        k->setObjectName(QStringLiteral("FormKey"));
        auto* val = new QLabel(valText, page);
        val->setObjectName(QStringLiteral("PluginMonoValue"));
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        val->setWordWrap(true);
        form->addRow(k, val);
    };
    const QString runtimeName = m_host && !m_host->runtimeName().isEmpty() ? m_host->runtimeName()
                                                                            : QStringLiteral("null");
    const QString rootPath = m_host ? QDir::toNativeSeparators(m_host->manager()->root()) : QString();
    addRow(L("Host", "호스트"), QString::fromLatin1(PluginManifest::kHostVersion));
    addRow(L("Runtime", "런타임"), QStringLiteral("%1 (API v1)").arg(runtimeName));
    addRow(L("Directory", "경로"), rootPath);
    layout->addLayout(form);

    auto* actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    auto* guideBtn = makeButton(L("Guide", "가이드"), page);
    auto* docsBtn = makeButton(L("SDK Documentation", "SDK 문서"), page);
    auto* sdkBtn = makeButton(L("SDK Examples", "SDK 예제 폴더"), page);
    auto* revealBtn = makeButton(L("Open Plugins Folder", "플러그인 폴더 열기"), page);
    connect(guideBtn, &QPushButton::clicked, this, &PluginManagerDock::onGuide);
    connect(docsBtn, &QPushButton::clicked, this, &PluginManagerDock::onDeveloperDocs);
    connect(sdkBtn, &QPushButton::clicked, this, &PluginManagerDock::onOpenSdk);
    connect(revealBtn, &QPushButton::clicked, this, &PluginManagerDock::onRevealPlugins);
    actionRow->addWidget(guideBtn);
    actionRow->addWidget(docsBtn);
    actionRow->addWidget(sdkBtn);
    actionRow->addWidget(revealBtn);
    actionRow->addStretch(1);
    layout->addLayout(actionRow);
    layout->addStretch(1);
    m_tabs->addTab(wrapScroll(page, m_tabs), L("Developer", "개발자"));
}

const PluginManager::LocalPackage* PluginManagerDock::packageForPath(const QString& path) const
{
    for (const PluginManager::LocalPackage& p : m_packages)
        if (p.path == path) return &p;
    return nullptr;
}

const PluginManager::LocalPackage* PluginManagerDock::newerPackageFor(const QString& id) const
{
    const PluginRecord* record = m_host ? m_host->find(id) : nullptr;
    if (!record) return nullptr;
    const PluginManager::LocalPackage* best = nullptr;
    for (const PluginManager::LocalPackage& p : m_packages) {
        if (p.id != id || PluginManifest::compareSemver(p.version, record->version) <= 0) continue;
        if (!best || PluginManifest::compareSemver(p.version, best->version) > 0) best = &p;
    }
    return best;
}

QString PluginManagerDock::installedStateText(int row) const
{
    const QString id = m_installedIds.value(row);
    const PluginRecord* record = (m_host && !id.isEmpty()) ? m_host->find(id) : nullptr;
    return record ? pluginStateName(record->state) : QString();
}

void PluginManagerDock::refresh()
{
    if (!m_host) return;
    m_packages = m_host->manager()->localPackages();
    rebuildCards();
}

void PluginManagerDock::rebuildCards()
{
    const QVector<PluginRecord> records = m_host->records();
    auto selectCb = [this](Sel kind, const QString& key) { return [this, kind, key] { select(kind, key); }; };

    // Discover: the "install from file" card, then every package in packages/.
    QVector<QWidget*> discover;
    {
        CardSpec s;
        s.kind = QStringLiteral("install");
        s.name = L("Install from file", "파일에서 설치");
        s.meta = QStringLiteral(".chplugin · .zip");
        s.description = L("Choose a plugin package, or drag one into this window.",
                          "플러그인 패키지를 고르거나 이 창으로 끌어다 놓으세요.");
        s.action = L("Choose File…", "파일 선택…");
        s.glyph = QStringLiteral("plus");
        auto* card = makeCard(s, m_discoverGrid, [this] { onInstall(); }, [this] { onInstall(); });
        card->setObjectName(QStringLiteral("PluginInstallCard"));
        discover.append(card);
    }
    for (const PluginManager::LocalPackage& pkg : std::as_const(m_packages)) {
        const PluginRecord* rec = m_host->find(pkg.id);
        CardSpec s;
        s.kind = QStringLiteral("package");
        s.key = pkg.path;
        s.id = pkg.id;
        s.name = localizedPluginName(pkg.id, pkg.name);
        s.meta = QStringLiteral("v%1 · %2").arg(pkg.version, pkg.author.isEmpty() ? L("Local package", "로컬 패키지") : pkg.author);
        s.description = pluginDescription(pkg.id, pkg.description);
        s.glyph = glyphFor(pkg.id);
        s.search = s.name + QLatin1Char(' ') + pkg.id + QLatin1Char(' ') + s.description;
        if (!rec) {
            s.badge = L("New", "새 플러그인");
            s.tone = QStringLiteral("new");
            s.action = L("Install", "설치");
            s.primaryAction = true;
        } else if (PluginManifest::compareSemver(pkg.version, rec->version) > 0) {
            s.badge = L("Update available", "업데이트 있음");
            s.tone = QStringLiteral("new");
            s.action = L("Update", "업데이트");
            s.primaryAction = true;
        } else {
            s.badge = L("Installed", "설치됨");
            s.tone = QStringLiteral("off");
            s.action = L("Installed", "설치됨");
            s.actionEnabled = false;
        }
        const QString path = pkg.path, id = pkg.id;
        const bool installed = rec != nullptr;
        discover.append(makeCard(s, m_discoverGrid, selectCb(Sel::Package, path), [this, path, id, installed] {
            select(Sel::Package, path);
            if (installed) onUpdate(id);
            else installPath(path);
        }));
    }

    // Installed and Updates.
    QVector<QWidget*> installed, updates;
    m_installedIds.clear();
    int active = 0, failed = 0;
    for (const PluginRecord& rec : records) {
        m_installedIds.append(rec.id);
        const bool on = rec.enabled || rec.loaded;
        if (rec.state == PluginState::Loaded || rec.enabled) ++active;
        if (rec.state == PluginState::Failed) ++failed;

        CardSpec s;
        s.kind = QStringLiteral("record");
        s.key = rec.id;
        s.id = rec.id;
        s.name = localizedPluginName(rec.id, rec.name);
        s.meta = QStringLiteral("%1 · v%2").arg(localizedOrigin(rec.rootKind), rec.version);
        if (!rec.author.isEmpty()) s.meta += QStringLiteral(" · ") + rec.author;
        s.description = rec.state == PluginState::Failed && !rec.lastError.isEmpty()
                            ? rec.lastError
                            : pluginDescription(rec.id, rec.description);
        s.glyph = glyphFor(rec.id);
        s.badge = localizedState(rec.state);
        s.tone = stateTone(rec.state);
        s.search = s.name + QLatin1Char(' ') + rec.id + QLatin1Char(' ') + s.description;
        s.action = on ? L("Disable", "끄기") : L("Enable", "켜기");
        const QString id = rec.id;
        installed.append(makeCard(s, m_installedGrid, selectCb(Sel::Record, id), [this, id] {
            select(Sel::Record, id);
            onToggle(id);
        }));

        if (const auto* pkg = newerPackageFor(rec.id)) {
            CardSpec u = s;
            u.meta = QStringLiteral("v%1  →  v%2").arg(rec.version, pkg->version);
            u.badge = L("Update available", "업데이트 있음");
            u.tone = QStringLiteral("new");
            u.action = L("Update", "업데이트");
            u.primaryAction = true;
            updates.append(makeCard(u, m_updatesGrid, selectCb(Sel::Record, id), [this, id] {
                select(Sel::Record, id);
                onUpdate(id);
            }));
        }
    }
    m_updateCount = updates.size();

    static_cast<CardGrid*>(m_discoverGrid)->setCards(discover);
    static_cast<CardGrid*>(m_installedGrid)->setCards(installed);
    static_cast<CardGrid*>(m_updatesGrid)->setCards(updates);
    m_tabs->setTabText(2, m_updateCount > 0 ? QStringLiteral("%1 (%2)").arg(L("Updates", "업데이트")).arg(m_updateCount)
                                            : L("Updates", "업데이트"));

    if (m_statusText) {
        const QString runtimeLabel = !m_host->runtimeName().isEmpty() ? m_host->runtimeName() : QStringLiteral("none");
        QString s = L("%1 plugins (%2 active)  ·  Runtime: %3  ·  Host %4",
                      "플러그인 %1개 (%2개 활성)  ·  런타임: %3  ·  호스트 %4")
                        .arg(records.size())
                        .arg(active)
                        .arg(runtimeLabel, QString::fromLatin1(PluginManifest::kHostVersion));
        if (failed > 0) s += QStringLiteral("  ·  %1 ").arg(failed) + L("failed", "실패");
        m_statusText->setText(s);
    }

    // Keep the selection if it still exists.
    if (m_selKind == Sel::Record && !m_host->find(m_selKey)) m_selKind = Sel::None;
    if (m_selKind == Sel::Package && !packageForPath(m_selKey)) m_selKind = Sel::None;
    applyFilter();
    if (m_selKind == Sel::None) syncSelectionToTab();
    else select(m_selKind, m_selKey);
}

void PluginManagerDock::applyFilter()
{
    const QString q = m_filterEdit ? m_filterEdit->text().trimmed() : QString();
    auto filter = [&](QWidget* gridWidget, QLabel* empty) {
        auto* grid = static_cast<CardGrid*>(gridWidget);
        int real = 0;
        for (QWidget* w : grid->cards()) {
            const QString kind = w->property("selKind").toString();
            bool out = false;
            if (kind == QLatin1String("install")) out = !q.isEmpty();  // hide the helper card while searching
            else out = !q.isEmpty() && !w->property("search").toString().contains(q, Qt::CaseInsensitive);
            w->setProperty("filteredOut", out);
            if (kind != QLatin1String("install") && !out) ++real;
        }
        grid->relayout();
        if (empty) {
            if (!q.isEmpty()) empty->setText(L("No plugins match your search.", "검색과 일치하는 플러그인이 없습니다."));
            else empty->setText(empty->property("defaultText").toString());
            empty->setVisible(real == 0);
        }
    };
    for (QLabel* e : { m_discoverEmpty, m_installedEmpty, m_updatesEmpty })
        if (e && !e->property("defaultText").isValid()) e->setProperty("defaultText", e->text());
    filter(m_discoverGrid, m_discoverEmpty);
    filter(m_installedGrid, m_installedEmpty);
    filter(m_updatesGrid, m_updatesEmpty);
}

void PluginManagerDock::syncSelectionToTab()
{
    QWidget* grid = nullptr;
    switch (m_tabs->currentIndex()) {
    case 0: grid = m_discoverGrid; break;
    case 1: grid = m_installedGrid; break;
    case 2: grid = m_updatesGrid; break;
    default: break;
    }
    if (!grid) {
        m_detail->setVisible(false);
        return;
    }
    const QString want = m_selKind == Sel::Package ? QStringLiteral("package")
                         : m_selKind == Sel::Record ? QStringLiteral("record")
                                                    : QString();
    QWidget* first = nullptr;
    for (QWidget* w : static_cast<CardGrid*>(grid)->cards()) {
        const QString kind = w->property("selKind").toString();
        if (kind == QLatin1String("install") || w->property("filteredOut").toBool()) continue;
        if (kind == want && w->property("selKey").toString() == m_selKey) return select(m_selKind, m_selKey);
        if (!first) first = w;
    }
    if (first)
        select(first->property("selKind").toString() == QLatin1String("package") ? Sel::Package : Sel::Record,
               first->property("selKey").toString());
    else
        select(Sel::None, QString());
}

void PluginManagerDock::select(Sel kind, const QString& key)
{
    m_selKind = kind;
    m_selKey = key;
    const QString want = kind == Sel::Package ? QStringLiteral("package") : kind == Sel::Record ? QStringLiteral("record") : QString();
    for (QWidget* gridWidget : { m_discoverGrid, m_installedGrid, m_updatesGrid }) {
        for (QWidget* w : static_cast<CardGrid*>(gridWidget)->cards()) {
            const bool on = !want.isEmpty() && w->property("selKind").toString() == want && w->property("selKey").toString() == key;
            if (w->property("selected").toBool() != on) {
                w->setProperty("selected", on);
                repolish(w);
            }
        }
    }
    updateDetails();
}

void PluginManagerDock::updateDetails()
{
    if (!m_detail) return;
    const qreal dpr = devicePixelRatioF();
    const PluginRecord* rec = (m_selKind == Sel::Record && m_host) ? m_host->find(m_selKey) : nullptr;
    const PluginManager::LocalPackage* pkg = m_selKind == Sel::Package ? packageForPath(m_selKey) : nullptr;

    const bool any = rec || pkg;
    m_detail->setVisible(any && m_tabs->currentIndex() <= 2);
    if (!any) return;
    for (QWidget* w : m_detail->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) w->setVisible(true);

    QString id, name, glyph, desc, sizeText, path, error, hint;
    QStringList perms;
    if (rec) {
        id = rec->id;
        name = localizedPluginName(rec->id, rec->name);
        QString meta = QStringLiteral("%1 · v%2").arg(localizedOrigin(rec->rootKind), rec->version);
        if (!rec->author.isEmpty()) meta += QStringLiteral(" · ") + rec->author;
        m_detailMeta->setText(meta + QStringLiteral("\n") + rec->id);
        m_detailBadge->setText(localizedState(rec->state));
        m_detailBadge->setProperty("tone", stateTone(rec->state));
        desc = pluginDescription(rec->id, rec->description);
        for (const QString& p : rec->permissions) {
            const QString f = friendlyPermission(p);
            if (!f.isEmpty() && !perms.contains(f)) perms << f;
        }
        sizeText = humanSize(dirSize(rec->installDir));
        path = QDir::toNativeSeparators(rec->installDir);
        error = rec->lastError;
        const bool on = rec->enabled || rec->loaded;
        m_detailPrimary->setText(on ? L("Disable", "끄기") : L("Enable", "켜기"));
        m_detailPrimary->setEnabled(true);
        m_detailUpdate->setVisible(newerPackageFor(rec->id) != nullptr);
        const bool official = isOfficialOrBuiltin(*rec);
        m_detailUninstall->setEnabled(!official);
        m_detailUninstall->setToolTip(official ? L("Official plugins can be turned off but not removed.",
                                                   "공식 플러그인은 끌 수는 있지만 제거할 수는 없습니다.")
                                               : QString());
        hint = official ? L("Made by the CHARONOS team.", "CHARONOS 팀이 만든 플러그인입니다.")
                        : L("Plugins run with the same access as CHARONOS. Only use plugins you trust.",
                            "플러그인은 CHARONOS와 같은 권한으로 실행됩니다. 믿을 수 있는 플러그인만 사용하세요.");
    } else {
        const PluginRecord* installed = m_host ? m_host->find(pkg->id) : nullptr;
        id = pkg->id;
        name = localizedPluginName(pkg->id, pkg->name);
        m_detailMeta->setText(QStringLiteral("v%1 · %2\n%3")
                                  .arg(pkg->version, pkg->author.isEmpty() ? L("Local package", "로컬 패키지") : pkg->author, pkg->id));
        desc = pluginDescription(pkg->id, pkg->description);
        sizeText = humanSize(QFileInfo(pkg->path).size());
        path = QDir::toNativeSeparators(pkg->path);
        m_detailUpdate->setVisible(false);
        m_detailUninstall->setVisible(false);
        if (!installed) {
            m_detailBadge->setText(L("New", "새 플러그인"));
            m_detailBadge->setProperty("tone", QStringLiteral("new"));
            m_detailPrimary->setText(L("Install", "설치"));
            m_detailPrimary->setEnabled(true);
        } else if (PluginManifest::compareSemver(pkg->version, installed->version) > 0) {
            m_detailBadge->setText(L("Update available", "업데이트 있음"));
            m_detailBadge->setProperty("tone", QStringLiteral("new"));
            m_detailPrimary->setText(L("Update", "업데이트"));
            m_detailPrimary->setEnabled(true);
        } else {
            m_detailBadge->setText(L("Installed", "설치됨"));
            m_detailBadge->setProperty("tone", QStringLiteral("off"));
            m_detailPrimary->setText(L("Installed", "설치됨"));
            m_detailPrimary->setEnabled(false);
        }
        hint = L("Plugins run with the same access as CHARONOS. Only install plugins you trust.",
                 "플러그인은 CHARONOS와 같은 권한으로 실행됩니다. 믿을 수 있는 플러그인만 설치하세요.");
    }
    repolish(m_detailBadge);
    m_detailIcon->setPixmap(tilePixmap(id, name, glyphFor(id), 64, dpr));
    m_detailName->setText(name);
    m_detailDesc->setText(desc);
    m_detailPerms->setText(perms.isEmpty() ? QStringLiteral("—") : QStringLiteral("• ") + perms.join(QStringLiteral("\n• ")));
    m_detailSize->setText(sizeText);
    QString wrappable = path;
    const QChar zwsp(0x200B);  // zero-width break opportunity after each separator
    wrappable.replace(QLatin1Char('\\'), QStringLiteral("\\") + zwsp).replace(QLatin1Char('/'), QStringLiteral("/") + zwsp);
    m_detailPath->setText(wrappable);
    m_detailPath->setToolTip(path);
    m_detailError->setText(error.isEmpty() ? QString() : L("Error: %1", "오류: %1").arg(error));
    m_detailError->setVisible(!error.isEmpty());
    m_detailHint->setText(hint);
    // Only the two "what it can do" rows belong to installed plugins.
    m_detailPerms->setVisible(rec != nullptr);
    for (QLabel* k : m_detail->findChildren<QLabel*>(QStringLiteral("PluginDetailKey"), Qt::FindDirectChildrenOnly))
        if (k->text() == L("What it can do", "할 수 있는 일")) k->setVisible(rec != nullptr);
}

QString PluginManagerDock::trustWarningText()
{
    return L("Third-party plugins can modify CHARONOS and access data available to the application.\n"
             "You install and execute third-party plugins at your own risk.\n"
             "CHARONOS does not guarantee the safety or reliability of community plugins.",
             "외부 플러그인은 CHARONOS를 변경하고 앱이 접근할 수 있는 데이터에 접근할 수 있습니다.\n"
             "외부 플러그인의 설치와 실행에 따른 위험은 사용자 책임입니다.\n"
             "CHARONOS는 커뮤니티 플러그인의 안전성이나 신뢰성을 보장하지 않습니다.");
}

bool PluginManagerDock::confirmInstall()
{
    if (m_autoConfirm) return true;
    QMessageBox box(QMessageBox::Warning, L("Install plugin?", "플러그인을 설치할까요?"), trustWarningText(),
                    QMessageBox::NoButton, this);
    auto* ok = box.addButton(L("Install", "설치"), QMessageBox::AcceptRole);
    box.addButton(L("Cancel", "취소"), QMessageBox::RejectRole);
    box.setDefaultButton(qobject_cast<QPushButton*>(box.buttons().last()));  // Cancel is the safe default
    box.exec();
    return box.clickedButton() == ok;
}

void PluginManagerDock::installPath(const QString& path)
{
    if (path.isEmpty() || !m_host) return;
    if (!confirmInstall()) return;
    QString error;
    if (!m_host->installArchive(path, &error)) {
        QMessageBox::warning(this, L("Install failed", "설치 실패"), error);
        return;
    }
    const auto* pkg = packageForPath(path);
    const QString id = pkg ? pkg->id : QString();
    refresh();
    m_tabs->setCurrentIndex(1);
    if (!id.isEmpty() && m_host->find(id)) select(Sel::Record, id);
}

void PluginManagerDock::onInstall()
{
    const QString path = QFileDialog::getOpenFileName(this, L("Install plugin", "플러그인 설치"), QString(),
                                                      L("Plugin package (*.chplugin *.zip)", "플러그인 패키지 (*.chplugin *.zip)"));
    installPath(path);
}

void PluginManagerDock::onToggle(const QString& id)
{
    const PluginRecord* record = (m_host && !id.isEmpty()) ? m_host->find(id) : nullptr;
    if (!record) return;
    const bool turnOn = !(record->enabled || record->loaded);
    QString error;
    if (!m_host->setEnabled(id, turnOn, &error))
        QMessageBox::warning(this, turnOn ? L("Could not turn on", "켜지 못했습니다") : L("Could not turn off", "끄지 못했습니다"),
                             error);
    refresh();
}

void PluginManagerDock::onUpdate(const QString& id)
{
    const auto* pkg = newerPackageFor(id);
    if (!pkg || !m_host) return;
    // An update replaces the plugin's code, so a third-party update needs the same consent as an install.
    const PluginRecord* record = m_host->find(id);
    if (record && !isOfficialOrBuiltin(*record) && !confirmInstall()) return;
    QString error;
    if (!m_host->updateArchive(pkg->path, &error)) QMessageBox::warning(this, L("Update failed", "업데이트 실패"), error);
    refresh();
}

void PluginManagerDock::onUninstall(const QString& id)
{
    const PluginRecord* record = (m_host && !id.isEmpty()) ? m_host->find(id) : nullptr;
    if (!record || isOfficialOrBuiltin(*record)) return;
    const QString name = localizedPluginName(record->id, record->name);
    if (QMessageBox::question(this, L("Uninstall plugin", "플러그인 제거"),
                              L("Remove %1 from CHARONOS?", "%1 플러그인을 제거할까요?").arg(name)) != QMessageBox::Yes)
        return;
    QString error;
    if (!m_host->uninstall(id, &error)) QMessageBox::warning(this, L("Uninstall failed", "제거 실패"), error);
    refresh();
}

void PluginManagerDock::onRefreshClicked()
{
    if (!m_host) return;
    m_host->discover();
    refresh();
}

QString PluginManagerDock::guideUrl()
{
    const QString local = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("docs/PLUGIN_GUIDE.html"));
    if (QFileInfo::exists(local)) return QUrl::fromLocalFile(local).toString();
    return QStringLiteral("https://github.com/%1/blob/main/docs/PLUGIN_GUIDE.html").arg(Edition::repository());
}

void PluginManagerDock::onGuide()
{
    QDesktopServices::openUrl(QUrl(guideUrl()));
}

void PluginManagerDock::onDeveloperDocs()
{
    const QString path = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("docs/PLUGIN_SDK.md"));
    if (!QFileInfo::exists(path)) {
        QMessageBox::information(this, QStringLiteral("Plugin SDK"),
                                 L("docs/PLUGIN_SDK.md is not next to CHARONOS.exe.", "docs/PLUGIN_SDK.md 파일이 CHARONOS.exe 옆에 없습니다."));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void PluginManagerDock::onOpenSdk()
{
    const QString path = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("sdk"));
    if (!QFileInfo::exists(path)) {
        QMessageBox::information(this, QStringLiteral("Plugin SDK"),
                                 L("The sdk folder is not next to CHARONOS.exe.", "sdk 폴더가 CHARONOS.exe 옆에 없습니다."));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void PluginManagerDock::onRevealPlugins()
{
    if (m_host) QDesktopServices::openUrl(QUrl::fromLocalFile(m_host->manager()->root()));
}

void PluginManagerDock::dragEnterEvent(QDragEnterEvent* e)
{
    if (e->mimeData()->hasUrls())
        for (const QUrl& url : e->mimeData()->urls())
            if (isPluginArchive(url)) {
                e->acceptProposedAction();
                return;
            }
    QWidget::dragEnterEvent(e);
}

void PluginManagerDock::dropEvent(QDropEvent* e)
{
    for (const QUrl& url : e->mimeData()->urls())
        if (isPluginArchive(url)) {
            e->acceptProposedAction();
            const QString path = url.toLocalFile();
            // install after the drop returns so the drag source is released first
            QMetaObject::invokeMethod(this, [this, path] { installPath(path); }, Qt::QueuedConnection);
            return;
        }
}

}  // namespace charonos::plugins
