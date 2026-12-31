#pragma once

#include "plugins/PluginRuntime.h"

namespace charonos::plugins {

// pybind11 backend, compiled only when CHARONOS_HAVE_PYTHON is defined.
// Embedded Python is NOT a sandbox: a plugin runs in the CHARONOS process.
class PythonPluginRuntime final : public PluginRuntime {
public:
    QString name() const override { return QStringLiteral("python"); }
    bool initialize(const PluginRecord&, PluginHost*, QString* error) override;
    bool load(const PluginRecord& record, PluginHost* host, QString* error) override;
    bool call(const QString& method, const QJsonObject& params, QJsonObject* result, QString* error) override;
    void unload(const PluginRecord&) override;
    void shutdown() override;

private:
#ifdef CHARONOS_HAVE_PYTHON
    struct Impl;
    Impl* m_impl = nullptr;
#endif
};

}  // namespace charonos::plugins