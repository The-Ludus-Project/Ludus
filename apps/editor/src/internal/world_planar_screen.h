#pragma once

#include <ludus/content/scene_format/planar_mask.h>

#include <QByteArray>
#include <QHash>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>

namespace ludus::editor
{
inline constexpr QLatin1StringView WORLD_PLANAR_SCREEN{"construction"};

/// Local masks keyed by the complete construction, independent of entity placement, colour and document history.
/// A candidate collects only its own validated entries. An undo can always reconstruct a missing entry.
using WorldPlanarScreens = QHash<QByteArray, content::scene_format::PlanarMask>;

/// Resolve one World construction without changing outMask or the candidate cache on failure.
[[nodiscard]] bool ReadWorldPlanarScreen(const QJsonValue& value,
                                         const WorldPlanarScreens& accepted,
                                         content::scene_format::PlanarMask& outMask,
                                         QString& outError,
                                         WorldPlanarScreens* outCandidateOrNull = nullptr);
} // namespace ludus::editor
