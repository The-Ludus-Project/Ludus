#pragma once

#include <QString>
#include <QStringList>

namespace ludus::editor
{
/// Absolute paths of a project's files that end in any of the suffixes, sorted. Hidden folders and build output, which
/// never hold authored biome sources, are skipped.
[[nodiscard]] QStringList ListBiomeSources(const QString& projectRoot, const QStringList& suffixes);
} // namespace ludus::editor
