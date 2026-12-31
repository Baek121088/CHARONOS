#pragma once

#include <QWidget>
#include <QVector>
#include "plugins/PluginManager.h"

class QTabWidget;
class QPushButton;
class QLabel;
class QLineEdit;
class QFrame;
class QScrollArea;

namespace charonos::plugins {

class PluginHost;
class PluginManager;
struct PluginRecord;

// Host-owned Plugin Manager window, laid out like an app store: a search field and an
// "Install from file" button on top, then Discover / Installed / Updates / Developer tabs that
// show every plugin as a card (icon, name, short description, one obvious action button), and a
// detail panel on the right for the selected card. Talks directly to the real PluginHost backend.
class PluginManagerDock : public QWidget {
    Q_OBJECT
public:
    explicit PluginManagerDock(PluginHost* host, QWidget* parent = nullptr);

    void refresh();
    bool confirmInstall();
    void setAutoConfirmForTesting(bool on) { m_autoConfirm = on; }
    static QString trustWarningText();
    QTabWidget* tabWidget() const { return m_tabs; }

    // Test / QA accessors (the cards replace the former tables).
    int installedCount() const { return m_installedIds.size(); }
    QString installedId(int row) const { return m_installedIds.value(row); }
    QString installedStateText(int row) const;  // English state name, e.g. "Loaded", "Disabled"
    int discoverCount() const { return m_packages.size(); }
    int updateCount() const { return m_updateCount; }

    // Opens docs/PLUGIN_GUIDE.html next to the executable, or the copy on GitHub when the file
    // is not there. Returns the URL that was opened.
    static QString guideUrl();

protected:
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    enum class Sel { None, Package, Record };

    void buildUi();
    QWidget* buildCardPage(QWidget*& grid, QLabel*& empty, const QString& emptyText);
    QWidget* buildDetailPanel();
    void buildDeveloper();
    void rebuildCards();
    void applyFilter();
    void select(Sel kind, const QString& key);
    void updateDetails();
    void syncSelectionToTab();

    void installPath(const QString& path);
    void onInstall();
    void onToggle(const QString& id);
    void onUpdate(const QString& id);
    void onUninstall(const QString& id);
    void onRefreshClicked();
    void onGuide();
    void onDeveloperDocs();
    void onOpenSdk();
    void onRevealPlugins();

    const PluginManager::LocalPackage* packageForPath(const QString& path) const;
    const PluginManager::LocalPackage* newerPackageFor(const QString& id) const;

    PluginHost* m_host = nullptr;
    QLineEdit* m_filterEdit = nullptr;
    QTabWidget* m_tabs = nullptr;
    QWidget* m_discoverGrid = nullptr;
    QWidget* m_installedGrid = nullptr;
    QWidget* m_updatesGrid = nullptr;
    QLabel* m_discoverEmpty = nullptr;
    QLabel* m_installedEmpty = nullptr;
    QLabel* m_updatesEmpty = nullptr;
    QLabel* m_statusText = nullptr;

    // detail panel
    QFrame* m_detail = nullptr;
    QLabel* m_detailIcon = nullptr;
    QLabel* m_detailName = nullptr;
    QLabel* m_detailMeta = nullptr;
    QLabel* m_detailBadge = nullptr;
    QLabel* m_detailDesc = nullptr;
    QLabel* m_detailPerms = nullptr;
    QLabel* m_detailSize = nullptr;
    QLabel* m_detailPath = nullptr;
    QLabel* m_detailError = nullptr;
    QLabel* m_detailHint = nullptr;
    QPushButton* m_detailPrimary = nullptr;
    QPushButton* m_detailUpdate = nullptr;
    QPushButton* m_detailUninstall = nullptr;

    QVector<PluginManager::LocalPackage> m_packages;
    QVector<QString> m_installedIds;
    int m_updateCount = 0;
    Sel m_selKind = Sel::None;
    QString m_selKey;
    bool m_autoConfirm = false;
};

}  // namespace charonos::plugins
