#pragma once

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
// Companion files use the descriptor directory, regardless of source_dir or run.cwd.
struct ProjectConfigurationPaths
{
    QString Root;

    [[nodiscard]] QString Manifest() const;
    [[nodiscard]] QString Startup() const;
    [[nodiscard]] QString Preferences() const;
    [[nodiscard]] bool IsConfigured() const;
    [[nodiscard]] bool CanUseStateDirectory() const;
};

[[nodiscard]] bool ReadConfigurationBytes(const QString& path, QByteArray& outBytes);
} // namespace ludus::editor
