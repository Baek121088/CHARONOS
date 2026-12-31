// Phase 1: manifest validation checks (no Maya/Python required).

#include "plugins/PluginManifest.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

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

QString writeManifest(const QTemporaryDir& dir, const QString& json)
{
    const QString path = dir.filePath(QStringLiteral("manifest.json"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    file.write(json.toUtf8());
    return path;
}

void expectValid(const QString& json, const char* what)
{
    QTemporaryDir dir;
    const QString path = writeManifest(dir, json);
    QString error;
    const PluginManifest manifest = PluginManifest::fromFile(path, &error);
    check(!manifest.id.isEmpty(), what);
    if (manifest.id.isEmpty()) std::printf("      error: %s\n", qPrintable(error));
}

void expectInvalid(const QString& json, const char* what)
{
    QTemporaryDir dir;
    const QString path = writeManifest(dir, json);
    QString error;
    const PluginManifest manifest = PluginManifest::fromFile(path, &error);
    check(manifest.id.isEmpty(), what);
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    const QString valid = QStringLiteral(
        R"({"id":"demo-plugin","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["read_metadata"]})");
    expectValid(valid, "valid manifest");
    expectValid(QStringLiteral(
        R"({"id":"demo-plugin","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo_plugin:activate","permissions":["ui:register","anything","root"]})"),
        "valid manifest with arbitrary permissions");
    expectInvalid(QStringLiteral(R"({"name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})"),
                  "missing id");
    expectInvalid(QStringLiteral(R"({"id":"Bad_ID","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})"),
                  "invalid id");
    expectInvalid(QStringLiteral(R"({"id":"demo","name":"Demo","version":"1.0","api_version":1,"host_min_version":"1.2.7","entry_point":"m:a"})"),
                  "invalid semver");
    expectInvalid(QStringLiteral(R"({"id":"demo","name":"Demo","version":"1.0.0","api_version":2,"host_min_version":"1.2.7","entry_point":"m:a"})"),
                  "api_version 2");
    expectInvalid(QStringLiteral(R"({"id":"demo","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.3.0","entry_point":"m:a"})"),
                  "host_min_version too new");
    expectInvalid(QStringLiteral(R"({"id":"demo","name":"Demo","version":"1.0.0","api_version":1,"host_min_version":"1.2.7","entry_point":"demo"})"),
                  "entry point without attribute");


    if (g_failures == 0) {
        std::printf("plugin_manifest_test: PASS\n");
        return 0;
    }
    std::printf("plugin_manifest_test: %d failure(s)\n", g_failures);
    return 1;
}