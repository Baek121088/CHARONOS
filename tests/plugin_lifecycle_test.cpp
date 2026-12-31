// Phase 1: lifecycle without Python, broken plugin containment, disabled entry.

#include "plugins/HostContext.h"
#include "plugins/NullPluginRuntime.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginRuntime.h"
#include "plugins/PluginSettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtCore/private/qzipwriter_p.h>

#include <cstdio>

using namespace charonos::plugins;

namespace {

int g_failures = 0;

void check(bool condition, const char* what)
{
    if (!condition) {
        std::printf("FAIL  %s\n", what);
        ++g_failures;
    }
}

const char* kManifest = R"({"id":"demo-plugin","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["read_metadata"]})";
const char* kManifestNoPerms = R"({"id":"noperms-plugin","name":"NoPerms","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["ui:register","media:read","arbitrary"]})";
const char* kManifestV2 = R"({"id":"demo-plugin","name":"Demo","version":"2.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["read_metadata"]})";

bool makeZip(const QString& path, const QList<QPair<QString, QByteArray>>& files)
{
    QZipWriter writer(path);
    for (const auto& file : files) writer.addFile(file.first, file.second);
    writer.close();
    return QFile::exists(path);
}

bool writeManifest(const QString& root, const QString& kind, const QString& id, const QString& json)
{
    const QString dir = QDir(root).filePath(kind + QStringLiteral("/") + id);
    if (!QDir().mkpath(dir)) return false;
    QFile file(QDir(dir).filePath(QStringLiteral("manifest.json")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    file.write(json.toUtf8());
    return true;
}

class CountingRuntime final : public PluginRuntime {
public:
    QString name() const override { return QStringLiteral("counting"); }
    bool initialize(const PluginRecord&, PluginHost*, QString*) override {
        ++initializes;
        return true;
    }
    bool load(const PluginRecord&, PluginHost*, QString*) override {
        ++loads;
        return true;
    }
    bool call(const QString&, const QJsonObject&, QJsonObject*, QString* error) override {
        if (error) *error = QStringLiteral("not used");
        return false;
    }
    void unload(const PluginRecord&) override { ++unloads; }
    void shutdown() override { ++shutdowns; }

    int initializes = 0;
    int loads = 0;
    int unloads = 0;
    int shutdowns = 0;
};

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir root;
    if (!root.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root.filePath(QStringLiteral("settings")));
    QDir().mkpath(root.filePath(QStringLiteral("user")));

    const QString archive = root.filePath(QStringLiteral("demo.chplugin"));
    check(makeZip(archive,
                  { { QStringLiteral("manifest.json"), QByteArray(kManifest) },
                    { QStringLiteral("python/demo_plugin.py"), QByteArray("def activate():\n    pass\n") } }),
          "demo archive is created");

    auto runtime = std::make_unique<CountingRuntime>();
    auto* counting = runtime.get();
    PluginHost host(nullptr, root.path(), std::move(runtime));
    QString error;
    check(host.installArchive(archive, &error), "archive installs");
    check(host.find(QStringLiteral("demo-plugin")) != nullptr, "plugin is registered");
    check(host.find(QStringLiteral("demo-plugin"))->state == PluginState::Installed,
          "installed state");
    check(!host.find(QStringLiteral("demo-plugin"))->enabled, "new plugin is disabled by default");

    check(host.initialize(), "host initializes");
    check(counting->loads == 0, "disabled plugin entry point is not executed");

    check(host.setEnabled(QStringLiteral("demo-plugin"), true, &error), "enable succeeds");
    check(counting->loads == 1, "enabled plugin entry point executes once");
    check(PluginSettings(QStringLiteral("demo-plugin")).enabled(), "enabled state is isolated in QSettings");
    check(!PluginSettings(QStringLiteral("other-plugin")).enabled(), "another plugin cannot see the enabled flag");
    check(QFile::exists(root.filePath(QStringLiteral("logs/demo-plugin.log"))), "per-plugin log file is written");
    check(host.find(QStringLiteral("demo-plugin"))->state == PluginState::Loaded, "loaded state");

    // Update preserves settings and re-enables/loads only the same id.
    const QString updateArchive = root.filePath(QStringLiteral("demo-v2.chplugin"));
    check(makeZip(updateArchive,
                  { { QStringLiteral("manifest.json"), QByteArray(kManifestV2) },
                    { QStringLiteral("python/demo_plugin.py"), QByteArray("def activate():\n    pass\n") } }),
          "v2 archive is created");
    PluginSettings(QStringLiteral("demo-plugin")).setValue(QStringLiteral("marker"), QStringLiteral("keep"));
    check(host.updateArchive(updateArchive, &error), "update succeeds");
    check(host.find(QStringLiteral("demo-plugin"))->version == QStringLiteral("2.0.0"), "version updated");
    check(PluginSettings(QStringLiteral("demo-plugin")).value(QStringLiteral("marker")).toString() ==
              QStringLiteral("keep"),
          "settings survive update");
    check(host.find(QStringLiteral("demo-plugin"))->enabled, "enabled state survives update");

    check(host.setEnabled(QStringLiteral("demo-plugin"), false, &error), "disable succeeds");
    check(counting->unloads == 2, "update + disable unload the plugin");
    check(host.find(QStringLiteral("demo-plugin"))->state == PluginState::Disabled,
          "disabled state");

    QFile keep(root.filePath(QStringLiteral("user/keep.txt")));
    keep.open(QIODevice::WriteOnly);
    keep.write("unrelated");
    keep.close();

    check(host.uninstall(QStringLiteral("demo-plugin"), &error), "uninstall succeeds");
    check(host.find(QStringLiteral("demo-plugin")) == nullptr, "plugin is unregistered");
    check(!QDir(root.filePath(QStringLiteral("user/demo-plugin"))).exists(),
          "plugin-owned directory is removed");
    check(QFile::exists(root.filePath(QStringLiteral("user/keep.txt"))),
          "uninstall leaves unrelated user files");

    // A malformed plugin must not block startup or crash the host.
    const QString brokenDir = root.filePath(QStringLiteral("builtin/broken"));
    QDir().mkpath(brokenDir);
    QFile brokenManifest(QDir(brokenDir).filePath(QStringLiteral("manifest.json")));
    check(brokenManifest.open(QIODevice::WriteOnly | QIODevice::Truncate), "broken manifest created");
    brokenManifest.write("{not json");
    brokenManifest.close();

    PluginHost brokenHost(nullptr, root.path(), std::make_unique<NullPluginRuntime>());
    check(brokenHost.initialize(), "broken plugin does not block initialization");
    check(brokenHost.records().isEmpty(), "broken plugin is not registered");
    brokenHost.shutdown();

    // Missing entry point, unsupported api_version, host_min_version too high.
    writeManifest(root.path(), QStringLiteral("builtin"), QStringLiteral("no-entry"),
                  QStringLiteral(R"({"id":"no-entry","name":"NoEntry","version":"1.0.0","api_version":1,"host_min_version":"1.2.7"})"));
    writeManifest(root.path(), QStringLiteral("builtin"), QStringLiteral("api2"),
                  QStringLiteral(R"({"id":"api2","name":"Api2","version":"1.0.0","api_version":2,"host_min_version":"1.2.7","entry_point":"m:a"})"));
    writeManifest(root.path(), QStringLiteral("builtin"), QStringLiteral("future-host"),
                  QStringLiteral(R"({"id":"future-host","name":"Future","version":"1.0.0","api_version":1,"host_min_version":"1.3.0","entry_point":"m:a"})"));
    PluginHost invalidHost(nullptr, root.path(), std::make_unique<NullPluginRuntime>());
    check(invalidHost.initialize(), "invalid manifests do not block initialization");
    check(invalidHost.find(QStringLiteral("no-entry")) == nullptr, "missing entry_point rejected");
    check(invalidHost.find(QStringLiteral("api2")) == nullptr, "api_version 2 rejected");
    check(invalidHost.find(QStringLiteral("future-host")) == nullptr, "host_min_version too high rejected");
    invalidHost.shutdown();

    // Duplicate ids: user wins over builtin deterministically.
    writeManifest(root.path(), QStringLiteral("user"), QStringLiteral("dup"),
                  QStringLiteral(R"({"id":"dup","name":"UserDup","version":"2.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})"));
    writeManifest(root.path(), QStringLiteral("builtin"), QStringLiteral("dup"),
                  QStringLiteral(R"({"id":"dup","name":"BuiltinDup","version":"9.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})"));
    PluginHost duplicateHost(nullptr, root.path(), std::make_unique<NullPluginRuntime>());
    check(duplicateHost.initialize(), "duplicate ids do not block initialization");
    const PluginRecord* duplicate = duplicateHost.find(QStringLiteral("dup"));
    check(duplicate != nullptr, "duplicate id is registered once");
    check(duplicate && duplicate->rootKind == QStringLiteral("user"), "user root wins duplicate id");
    check(duplicate && duplicate->version == QStringLiteral("2.0.0"), "user version is selected");
    check(duplicateHost.manager()->duplicateIds().contains(QStringLiteral("dup")), "duplicate id is reported");
    duplicateHost.shutdown();

    // Arbitrary permission identifiers are accepted (informational only).
    const QString permArchive = root.filePath(QStringLiteral("noperms.chplugin"));
    check(makeZip(permArchive,
                  { { QStringLiteral("manifest.json"), QByteArray(kManifestNoPerms) } }),
          "permission-free manifest archive is created");
    PluginHost permHost(nullptr, root.path(), std::make_unique<NullPluginRuntime>());
    check(permHost.installArchive(permArchive, &error), "arbitrary permissions install");
    check(permHost.setEnabled(QStringLiteral("noperms-plugin"), true, &error), "arbitrary permissions enable");
    check(permHost.initialize(), "arbitrary permissions plugin initializes");
    check(permHost.find(QStringLiteral("noperms-plugin")) != nullptr &&
              permHost.find(QStringLiteral("noperms-plugin"))->state == PluginState::Loaded,
          "arbitrary permission identifiers are accepted");
    permHost.shutdown();

    // Manager open must discover without loading/executing plugins.
    auto discoverRuntime = std::make_unique<CountingRuntime>();
    auto* discoverCounting = discoverRuntime.get();
    PluginHost discoverHost(nullptr, root.path(), std::move(discoverRuntime));
    check(discoverHost.installArchive(archive, &error), "discover host installs demo");
    check(discoverHost.discover(), "discover succeeds");
    check(discoverHost.find(QStringLiteral("demo-plugin")) != nullptr, "discover registers the plugin");
    check(discoverCounting->loads == 0, "discover does not load or execute the plugin");
    check(discoverHost.setEnabled(QStringLiteral("demo-plugin"), true, &error), "explicit enable loads the plugin");
    check(discoverCounting->loads >= 1, "explicit enable loads the plugin");
    discoverHost.shutdown();

    // localPackages accepts standard .zip packages.
    QDir().mkpath(root.filePath(QStringLiteral("packages")));
    const QString zipPackage = root.filePath(QStringLiteral("packages/zip-plugin.zip"));
    check(makeZip(zipPackage,
                  { { QStringLiteral("manifest.json"), QByteArray(R"({"id":"zip-plugin","name":"Zip","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})") } }),
          "zip package is created");
    PluginManager packageManager(root.path());
    const auto packages = packageManager.localPackages();
    check(packages.size() == 1 && packages.first().id == QStringLiteral("zip-plugin"),
          "localPackages accepts .zip");

    host.shutdown();
    check(counting->shutdowns == 1, "runtime shutdown is called");

    if (g_failures == 0) {
        std::printf("plugin_lifecycle_test: PASS\n");
        return 0;
    }
    std::printf("plugin_lifecycle_test: %d failure(s)\n", g_failures);
    return 1;
}