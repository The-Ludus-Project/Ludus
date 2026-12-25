#pragma once

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QLatin1StringView>
#include <QString>

// The World document's ambience zones (docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented).
namespace ludus::editor
{
/// World root member that holds the zones and the inputs of their last generation.
inline constexpr QLatin1StringView WORLD_AMBIENCE_ZONES{"ambienceZones"};

/// Read a World's zones. A World without the member has none.
/// @param world World document.
/// @param outZones Replaced only on success.
/// @param outError On failure, names the zone, the field and the repair.
[[nodiscard]] bool
TryReadWorldAmbienceZones(const QJsonObject& world, content::ambience::AmbienceZones& outZones, QString& outError);
/// Encode zones as the World member or as the document of a prepared World.
/// @param outMember Replaced only on success.
/// @param outError On failure, names the zone, the field and the repair.
[[nodiscard]] bool TryWriteWorldAmbienceZones(const content::ambience::AmbienceZones& zones,
                                              content::ambience::AmbienceDocumentKind kind,
                                              QJsonObject& outMember,
                                              QString& outError);
/// Check the zones of a World, and that no zone plays the World loop a second time.
[[nodiscard]] bool ValidateWorldAmbienceZones(const QJsonObject& world, QString& outError);
/// The problem and its repair, naming the zone.
[[nodiscard]] QString DescribeAmbienceProblem(const content::ambience::AmbienceZones& zones,
                                              const content::ambience::AmbienceDiagnostic& diagnostic);
/// Local solar hour of the World's authored date and place.
[[nodiscard]] foundation::float64 GetWorldAmbienceHour(const QJsonObject& world);
} // namespace ludus::editor
