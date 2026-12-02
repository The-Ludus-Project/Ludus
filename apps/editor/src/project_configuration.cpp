#include "internal/project_configuration.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/config/json.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace ludus::editor
{
namespace
{
bool ExistsOrIsLink(const QString& path)
{
    const QFileInfo entry(path);
    return entry.exists() || entry.isSymLink();
}
} // namespace

QString ProjectConfigurationPaths::Manifest() const
{
    return QDir(Root).filePath(QStringLiteral("config/startup.toml"));
}

QString ProjectConfigurationPaths::Startup() const
{
    return QDir(Root).filePath(QStringLiteral(".ludus/startup.config.json"));
}

QString ProjectConfigurationPaths::Preferences() const
{
    return QDir(Root).filePath(QStringLiteral(".ludus/preferences.config.json"));
}

bool ProjectConfigurationPaths::IsConfigured() const
{
    return Root.isEmpty() == false &&
           (ExistsOrIsLink(Manifest()) || ExistsOrIsLink(Startup()) || ExistsOrIsLink(Preferences()));
}

bool ProjectConfigurationPaths::CanUseStateDirectory() const
{
    const QFileInfo directory(QDir(Root).filePath(QStringLiteral(".ludus")));
    return Root.isEmpty() == false && directory.isSymLink() == false &&
           (directory.exists() == false || directory.isDir());
}

bool ReadConfigurationBytes(const QString& path, QByteArray& outBytes)
{
    constexpr qint64 MAX_BYTES = static_cast<qint64>(foundation::config::MAX_BUNDLE_BYTES);
    const QFileInfo entry(path);
    QFile file(path);
    if (entry.isSymLink() || entry.isFile() == false || file.open(QIODevice::ReadOnly) == false ||
        file.size() > MAX_BYTES)
    {
        return false;
    }
    QByteArray bytes = file.read(MAX_BYTES + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > MAX_BYTES)
    {
        return false;
    }
    outBytes = foundation::Move(bytes);
    return true;
}
} // namespace ludus::editor
