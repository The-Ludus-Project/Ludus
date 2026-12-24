#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/array.hpp>

#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QString>

// Authored regional climate of a built-in World: the optional root member "climate", its validation by the
// engine cooker, and its cooked LUWTH bytes for Play. See docs/modules/gameplay/weather.md#author-a-world-climate.
namespace ludus::editor
{
/// World root member holding the World's authored climate. Absent means the World has no weather.
inline constexpr QLatin1StringView WORLD_CLIMATE{"climate"};
/// Layout version of a "climate" member with neither "wind" nor "generation".
inline constexpr foundation::int32 WORLD_CLIMATE_VERSION = 1;
/// Layout version of a "climate" member that also holds "wind", "generation" (world_climate_generation.h) or both.
inline constexpr foundation::int32 WORLD_CLIMATE_EXTENDED_VERSION = 2;
/// Member of the climate that holds its height profile, gust, speed cap and wind sources.
inline constexpr QLatin1StringView WORLD_CLIMATE_WIND{"wind"};
/// Longest authored preset, schedule, region or wind source name, in UTF-16 code units.
inline constexpr qsizetype MAX_WORLD_CLIMATE_NAME_LENGTH = 64;

/// Cook a World's "climate" member to LUWTH bytes with the engine cooker, so the Editor admits exactly the
/// climates the runtime loads. Durations are in Play's fixed ticks (PLAYABLE_WORLD_TICKS_PER_SECOND).
/// @param climate The member's value.
/// @param outBytes Replaced by the canonical blob only on success.
/// @param outError On failure, names the failing preset, schedule entry, region or wind source and the repair.
/// @return Whether the member is a valid climate.
[[nodiscard]] bool
TryCookWorldClimate(const QJsonValue& climate, foundation::Array<foundation::uint8>& outBytes, QString& outError);

/// Wind that adds nothing to the climate: the heights of a climate without wind, no gust and no sources. The gust keeps
/// a usable direction, speed and wavelength, so raising its strength is enough to start it.
[[nodiscard]] QJsonObject MakeDefaultWorldClimateWind();

/// Replace a climate's wind and set the layout version that goes with it.
/// @param climate Climate member.
/// @param wind Wind object; an empty object removes the wind.
[[nodiscard]] QJsonObject WithWorldClimateWind(QJsonObject climate, const QJsonObject& wind);

/// Prepare a committed climate edit: keep the climate revision when nothing changed, otherwise raise it by one,
/// and raise the revision of each preset whose values changed, so saved weather detects the edit. The generation
/// member does not reach Play, so a change to it alone keeps the climate revision.
/// @param previous The member before the edit; undefined when the World had no climate.
/// @param edited The edited member; its revisions are replaced.
/// @return The member to commit.
[[nodiscard]] QJsonObject ReviseWorldClimate(const QJsonValue& previous, const QJsonObject& edited);
} // namespace ludus::editor
