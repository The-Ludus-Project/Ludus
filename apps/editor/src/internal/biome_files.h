#pragma once

// Project files of the biome tools: finding, reading and writing *.biome.json, palette, recipe and habitat sources.

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <string_view>

namespace ludus::editor
{
/// Copy engine UTF-8 text.
[[nodiscard]] QString ToQString(std::string_view text);
/// Copy engine bytes.
[[nodiscard]] QByteArray ToByteArray(const foundation::Array<foundation::uint8>& bytes);
/// View Qt bytes as engine text; valid while bytes stays unchanged.
[[nodiscard]] std::string_view ToView(const QByteArray& bytes);

/// Read a file of at most cap bytes. outBytes is unchanged on failure.
[[nodiscard]] bool TryReadFileBytes(const QString& path, qint64 cap, QByteArray& outBytes);

/// Files below a project folder whose name ends with suffix, sorted. Hidden folders and build output are left out.
[[nodiscard]] QStringList ListProjectSources(const QString& projectRoot, std::string_view suffix);

/// Replace a source file with canonical bytes, unless it changed on disk since it was loaded.
/// @param savedBytes Bytes last read from or written to the file.
/// @param outError On failure, names the file and the next step.
[[nodiscard]] bool
TrySaveSource(const QString& path, const QByteArray& savedBytes, const QByteArray& canonical, QString& outError);
} // namespace ludus::editor
