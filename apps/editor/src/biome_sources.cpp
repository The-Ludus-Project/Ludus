#include "internal/biome_sources.h"

#include <QDir>
#include <QDirIterator>

namespace ludus::editor
{
namespace
{
[[nodiscard]] bool IsScannedPath(const QString& relativePath)
{
    const QStringList parts = relativePath.split(QLatin1Char('/'));
    for (qsizetype i = 0; i + 1 < parts.size(); ++i)
    {
        if (parts[i].startsWith(QLatin1Char('.')) == true ||
            (i == 0 && (parts[i] == QStringLiteral("out") || parts[i] == QStringLiteral("build"))))
        {
            return false;
        }
    }
    return true;
}
} // namespace

QStringList ListBiomeSources(const QString& projectRoot, const QStringList& suffixes)
{
    QStringList paths;
    if (projectRoot.isEmpty() == true)
    {
        return paths;
    }
    QStringList patterns;
    for (const QString& suffix : suffixes)
    {
        patterns.append(QStringLiteral("*") + suffix);
    }
    const QDir root(projectRoot);
    QDirIterator iterator(projectRoot, patterns, QDir::Files, QDirIterator::Subdirectories);
    while (iterator.hasNext() == true)
    {
        const QString path = iterator.next();
        if (IsScannedPath(root.relativeFilePath(path)) == true)
        {
            paths.append(path);
        }
    }
    paths.sort();
    return paths;
}
} // namespace ludus::editor
