#pragma once

#include <ludus/content/scene_format/planar_mask.h>

#include <ludus/foundation/math/transform.hpp>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QList>
#include <QString>

namespace ludus::foundation::geometry
{
struct PlanarRegion;
struct PlanarContours;
} // namespace ludus::foundation::geometry

namespace ludus::editor
{
inline constexpr QLatin1StringView WORLD_PLANAR_SCREEN{"construction"};

inline constexpr foundation::usize SCREEN_INSTANCES = 4096;
inline constexpr foundation::int32 SCREEN_VERSION = 1;
inline constexpr foundation::int32 SCREEN_ARRAY_VERSION = 2;
inline constexpr foundation::int32 SCREEN_CONTOUR_VERSION = 3;

/// An empty list represents an uncut plane. Multiple records partition disjoint opaque intervals.
using WorldScreenMasks = QList<content::scene_format::PlanarMask>;

/// Local masks keyed by the complete construction, independent of entity placement, colour and document history.
/// A candidate collects only its own validated entries. An undo can always reconstruct a missing entry.
using WorldPlanarScreens = QHash<QByteArray, WorldScreenMasks>;

/// Resolve one World construction without changing outMasks or the candidate cache on failure.
[[nodiscard]] bool ReadWorldPlanarScreen(const QJsonValue& value,
                                         const WorldPlanarScreens& accepted,
                                         WorldScreenMasks& outMasks,
                                         QString& outError,
                                         WorldPlanarScreens* outCandidateOrNull = nullptr);

/// Resolve provenance in the same local frame and with the same evaluation budgets as publication.
[[nodiscard]] bool
InspectWorldPlanarScreen(const QJsonObject& screen, foundation::geometry::PlanarRegion& outRegion, QString& outError);

[[nodiscard]] bool
InspectWorldContours(const QJsonObject& screen, foundation::geometry::PlanarContours& outContours, QString& outError);
/// Shared local rotation about the screen normal, before the entity transform.
[[nodiscard]] foundation::math::Affine3 GetScreenToEntity(const QJsonObject& screen) noexcept;
} // namespace ludus::editor
