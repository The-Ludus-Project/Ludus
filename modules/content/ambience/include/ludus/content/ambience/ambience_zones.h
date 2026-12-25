#pragma once

// Spatial ambience zones of a World: where a cue is heard, how loud, and when. The Editor authors and generates them,
// a prepared playable World carries them, and Ludus::GameplayAmbience mixes them for one listener. The contract is
// docs/architecture/world-building.md#spatial-ambience-zones-wb10-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::content::ambience
{
/// Version of the zone document written by TryWriteAmbienceZones.
inline constexpr uint32 AMBIENCE_ZONES_SCHEMA_VERSION = 1;
/// Most zones in one World.
inline constexpr usize MAX_AMBIENCE_ZONES = 32;
/// Most distinct cues the zones of one World bind. Every cue is staged beside a prepared World.
inline constexpr usize MAX_AMBIENCE_CUES = 16;
/// Capacity of a zone ID in bytes.
inline constexpr usize MAX_AMBIENCE_ZONE_ID_BYTES = 80;
/// Capacity of a zone's display name in UTF-8 bytes.
inline constexpr usize MAX_AMBIENCE_ZONE_NAME_BYTES = 128;
/// Capacity of the terrain key and recipe path that generated zones record, in UTF-8 bytes.
inline constexpr usize MAX_AMBIENCE_INPUT_BYTES = 512;
/// Most coverage samples along one axis of a grid.
inline constexpr uint32 MAX_AMBIENCE_GRID_SAMPLES = 65;
/// Fewest coverage samples along one axis of a grid.
inline constexpr uint32 MIN_AMBIENCE_GRID_SAMPLES = 2;
/// Coverage of a sample completely inside a zone.
inline constexpr uint32 AMBIENCE_FULL_COVERAGE = 255;
/// Largest zone priority; the smallest is zero.
inline constexpr uint32 MAX_AMBIENCE_PRIORITY = 100;
/// Shortest full fade of a zone in milliseconds. A shorter change of a playing loop is audible as a click.
inline constexpr uint32 MIN_AMBIENCE_ZONE_FADE_MILLISECONDS = 20;
/// Longest full fade of a zone in milliseconds, shared with the World's own loop.
inline constexpr uint32 MAX_AMBIENCE_ZONE_FADE_MILLISECONDS = scene_format::MAX_AMBIENCE_FADE_MILLISECONDS;
/// Fade of a new zone in milliseconds.
inline constexpr uint32 DEFAULT_AMBIENCE_ZONE_FADE_MILLISECONDS = 2000;
/// Hours of one solar day.
inline constexpr float64 AMBIENCE_HOURS_PER_DAY = 24;
/// Local solar hour used when a World has no day and night cycle.
inline constexpr float64 DEFAULT_AMBIENCE_SOLAR_HOUR = 12;
/// Hour at which a new time of day response starts.
inline constexpr float64 DEFAULT_AMBIENCE_START_HOUR = 6;
/// Hour at which a new time of day response ends.
inline constexpr float64 DEFAULT_AMBIENCE_END_HOUR = 18;
/// Largest absolute World coordinate of a zone shape, in metres.
inline constexpr float64 MAX_AMBIENCE_COORDINATE_METRES = 1.0e7;
/// Largest precipitation a weather response may name, in millimetres per hour; the weather contract's own limit.
inline constexpr float64 MAX_AMBIENCE_PRECIPITATION = static_cast<float64>(weather_format::MAX_PRECIPITATION_CODE) /
                                                      weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
/// Precipitation at which a new rain response is complete, in millimetres per hour: moderate rain.
inline constexpr float64 DEFAULT_AMBIENCE_PRECIPITATION = 4;
/// Largest wind speed a weather response may name, in metres per second.
inline constexpr float64 MAX_AMBIENCE_WIND_SPEED = 100;
/// Largest fade distance around a box, in metres.
inline constexpr float64 MAX_AMBIENCE_BOX_FADE_METRES = 1000;
/// Largest distance over which water is heard, in metres.
inline constexpr float64 MAX_AMBIENCE_WATER_REACH_METRES = 1000;
/// Distance over which water is heard in a new generation, in metres.
inline constexpr float64 DEFAULT_AMBIENCE_WATER_REACH_METRES = 20;
/// Most bytes of one zone document.
inline constexpr usize MAX_AMBIENCE_DOCUMENT_BYTES = usize{1024} * 1024;

/// Stable identity of a zone: lowercase or uppercase ASCII letters, digits, '.', '_', '-' and '/'.
using AmbienceZoneId = foundation::StaticString<MAX_AMBIENCE_ZONE_ID_BYTES>;
/// Display name of a zone.
using AmbienceZoneName = foundation::StaticString<MAX_AMBIENCE_ZONE_NAME_BYTES>;
/// Terrain key or recipe path recorded by a generation.
using AmbienceInputText = foundation::StaticString<MAX_AMBIENCE_INPUT_BYTES>;

/// @brief What a zone was made from.
enum class AmbienceZoneOrigin : uint8
{
    Author, ///< "author": added by hand; regeneration never changes it.
    Biome,  ///< "biome": the weights of one biome over a terrain.
    Water,  ///< "water": closeness to the water of a terrain.
};
/// @brief A zone field an author can change, name in a diagnostic, or keep through regeneration.
enum class AmbienceZoneProperty : uint8
{
    Name,         ///< "name"
    Enabled,      ///< "enabled"
    Silence,      ///< "silence"
    Cue,          ///< "cue"
    Gain,         ///< "gain"
    Priority,     ///< "priority"
    Fade,         ///< "fadeMilliseconds"
    Transmission, ///< "transmission"
    Hours,        ///< "hours"
    Weather,      ///< "weather"
    Shape,        ///< "shape"
};
/// Number of AmbienceZoneProperty values.
inline constexpr uint32 AMBIENCE_ZONE_PROPERTY_COUNT = 11;

/// @brief Shape of the region where a zone is heard.
enum class AmbienceShapeKind : uint8
{
    Box,  ///< "box": an axis-aligned World box, for a shelter or a hand-placed region.
    Grid, ///< "grid": coverage samples over World X and Z, at any height.
};
/// @brief Weather value that changes a zone's level.
enum class AmbienceWeatherChannel : uint8
{
    Precipitation, ///< "precipitation": rain and snow as liquid water, in millimetres per hour.
    Wind,          ///< "wind": wind speed in metres per second.
};

/// @brief Hours of the local solar day when a zone is heard.
///
/// Each boundary fades over FadeHours centred on the authored hour, so a day zone and a night zone that share their
/// boundary hours always add up to one full zone.
struct AmbienceHours final
{
    bool IsEnabled = false;                          ///< Whether the zone depends on the time of day.
    float64 StartHour = DEFAULT_AMBIENCE_START_HOUR; ///< Hour the zone starts, in [0, 24).
    /// Hour the zone ends, in [0, 24); before StartHour for a range across midnight.
    float64 EndHour = DEFAULT_AMBIENCE_END_HOUR;
    float64 FadeHours = 1; ///< Width of both boundaries; at most the shorter of the range and the rest of the day.
};
/// @brief Weather range over which a zone fades in, or out when From is greater than To.
struct AmbienceWeather final
{
    bool IsEnabled = false;                                                 ///< Whether the zone depends on weather.
    AmbienceWeatherChannel Channel = AmbienceWeatherChannel::Precipitation; ///< Value that is read.
    float64 From = 0;                                                       ///< Value at which the zone is silent.
    float64 To = DEFAULT_AMBIENCE_PRECIPITATION;                            ///< Value at which the zone is complete.
};
/// @brief Axis-aligned World box. Coverage is complete inside and fades to zero over FadeMetres outside.
struct AmbienceBox final
{
    foundation::math::Vector3d MinimumWorld{}; ///< Smallest corner in metres.
    foundation::math::Vector3d MaximumWorld{}; ///< Largest corner in metres, greater than the smallest on each axis.
    float64 FadeMetres = 1;                    ///< Distance from the surface where coverage reaches zero.
};
/// @brief Coverage samples over World X and Z, interpolated between samples and faded over one spacing outside.
struct AmbienceGrid final
{
    float64 OriginXWorld = 0;          ///< World X of the first sample, in metres.
    float64 OriginZWorld = 0;          ///< World Z of the first sample, in metres.
    float64 SpacingXMetres = 1;        ///< Positive distance between columns.
    float64 SpacingZMetres = 1;        ///< Positive distance between rows.
    uint32 Columns = 0;                ///< Samples along X.
    uint32 Rows = 0;                   ///< Samples along Z.
    foundation::Array<uint8> Coverage; ///< Rows of columns in [0, AMBIENCE_FULL_COVERAGE].
};

/// @brief One region with a bound cue, or an intentionally silent one.
struct AmbienceZone final
{
    AmbienceZoneId Id{};                                    ///< Identity, unique in the World.
    AmbienceZoneName Name{};                                ///< Name shown to authors.
    AmbienceZoneOrigin Origin = AmbienceZoneOrigin::Author; ///< What the zone was made from.
    uint32 Overrides = 0;   ///< Bits of the AmbienceZoneProperty values that regeneration keeps.
    bool IsEnabled = true;  ///< Whether the zone takes part in the mix.
    bool IsSilence = false; ///< Whether the zone covers others without a cue of its own.
    ResourceId Cue{};       ///< AudioContent music ID. Empty for silence, or while no cue is bound yet.
    float64 Gain = 1;       ///< Linear gain in [0, 1] on the cue's own gain.
    uint32 Priority = 0;    ///< Higher zones cover lower ones; equal zones share.
    uint32 FadeMilliseconds = DEFAULT_AMBIENCE_ZONE_FADE_MILLISECONDS; ///< Shortest time for a complete change.
    float64 Transmission = 0;  ///< Share of lower priorities still heard at full coverage, in [0, 1].
    AmbienceHours Hours{};     ///< Time of day response.
    AmbienceWeather Weather{}; ///< Weather response.
    AmbienceShapeKind Shape = AmbienceShapeKind::Box; ///< Which of Box and Grid applies.
    AmbienceBox Box{};                                ///< Region of a Box zone.
    AmbienceGrid Grid{};                              ///< Region of a Grid zone.

    /// Whether regeneration keeps a field.
    [[nodiscard]] LUDUS_INLINE bool IsOverridden(AmbienceZoneProperty property) const noexcept
    {
        return ((Overrides >> static_cast<uint32>(property)) & 1U) != 0;
    }
    /// Keep a field through regeneration, or let regeneration replace it.
    LUDUS_INLINE void SetOverridden(AmbienceZoneProperty property, bool isOverridden) noexcept
    {
        const uint32 bit = uint32{1} << static_cast<uint32>(property);
        Overrides = isOverridden == true ? (Overrides | bit) : (Overrides & ~bit);
    }
    /// Whether the zone takes part in the mix: enabled, and either silent on purpose or bound to a cue.
    [[nodiscard]] LUDUS_INLINE bool IsHeard() const noexcept
    {
        return IsEnabled == true && (IsSilence == true || Cue.Length > 0);
    }
};

/// @brief Inputs of the last generation, kept so that it can be repeated.
struct AmbienceGeneration final
{
    bool IsPresent = false;         ///< Whether zones were generated.
    AmbienceInputText Terrain{};    ///< World entity key of the terrain.
    AmbienceInputText Recipe{};     ///< Project-relative path of the biome classification recipe; empty without biomes.
    bool ShouldIncludeWater = true; ///< Whether a shoreline zone is generated.
    float64 WaterReachMetres = DEFAULT_AMBIENCE_WATER_REACH_METRES; ///< Distance over which water is heard.
    /// Generated zones the author removed; they are not made again.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::Array<AmbienceZoneId> Removed{};
};

/// @brief Every zone of a World. Copy it explicitly with TryCopyAmbienceZones.
struct AmbienceZones final
{
    foundation::Array<AmbienceZone> Zones; ///< At most MAX_AMBIENCE_ZONES zones.
    AmbienceGeneration Generation{};       ///< Inputs of the last generation.
};

/// @brief Weather and time at the listener.
struct AmbienceConditions final
{
    float64 SolarHour = DEFAULT_AMBIENCE_SOLAR_HOUR; ///< Local solar hour in [0, 24).
    float64 Precipitation = 0;                       ///< Rain and snow in millimetres of liquid water per hour.
    float64 WindSpeed = 0;                           ///< Wind speed in metres per second.
};

/// @brief Outcome of reading, checking, copying or writing zones.
enum class AmbienceStatus : uint8
{
    Success,          ///< Completed.
    Invalid,          ///< The document or a value is wrong; the diagnostic names it.
    AllocationFailed, ///< Storage could not be allocated.
};
/// @brief The first problem found, with the zone and field to repair.
struct AmbienceDiagnostic final
{
    bool HasZone = false;                                       ///< Whether ZoneIndex names the zone at fault.
    usize ZoneIndex = 0;                                        ///< Index of the zone at fault.
    AmbienceZoneId Zone{};                                      ///< ID of the zone at fault, when it has one.
    bool HasProperty = false;                                   ///< Whether Property names the field at fault.
    AmbienceZoneProperty Property = AmbienceZoneProperty::Name; ///< Field at fault.
    MessageText Message{};                                      ///< What is wrong.
    MessageText Repair{};                                       ///< Concrete next step.
};
/// @brief How much of a document TryWriteAmbienceZones writes.
enum class AmbienceDocumentKind : uint8
{
    Authored, ///< Everything, for a World source.
    Prepared, ///< Only zones that are heard, without generation inputs or overrides, for a prepared World.
};

/// Document spelling of a zone field, for example "fadeMilliseconds".
[[nodiscard]] std::string_view GetAmbiencePropertyName(AmbienceZoneProperty property) noexcept;
/// Document spelling of a zone origin, for example "biome".
[[nodiscard]] std::string_view GetAmbienceOriginName(AmbienceZoneOrigin origin) noexcept;
/// Whether a zone ID is nonempty and uses only the characters of AmbienceZoneId.
[[nodiscard]] bool IsAmbienceZoneIdValid(std::string_view zoneId) noexcept;

/// @brief Coverage of a zone's shape at a World position, before time and weather.
/// @return A value in [0, 1]; zero for a nonfinite position or a grid without samples.
[[nodiscard]] float64 SampleAmbienceCoverage(const AmbienceZone& zone,
                                             const foundation::math::Vector3d& positionWorld) noexcept;
/// @brief Level of a time of day response at a local solar hour. Any finite hour is wrapped into the day.
/// @return A value in [0, 1]; one when the response is disabled.
[[nodiscard]] float64 SampleAmbienceHours(const AmbienceHours& hours, float64 solarHour) noexcept;
/// @brief Level of a weather response.
/// @return A value in [0, 1]; one when the response is disabled.
[[nodiscard]] float64 SampleAmbienceWeather(const AmbienceWeather& weather,
                                            const AmbienceConditions& conditions) noexcept;
/// @brief Local solar hour of an instant.
/// @param utcDaysSinceJ2000 UTC days since 2000-01-01 12:00.
/// @param longitudeDegrees Longitude, positive to the east.
/// @return An hour in [0, 24), or DEFAULT_AMBIENCE_SOLAR_HOUR for a nonfinite input. The equation of time is ignored.
[[nodiscard]] float64 ComputeAmbienceSolarHour(float64 utcDaysSinceJ2000, float64 longitudeDegrees) noexcept;

/// @brief Check every zone. A zone without a cue is valid: an author may still have to bind it.
/// @param zones Zones to check.
/// @param outDiagnostic Replaced; empty text on success.
/// @return Success or Invalid with the first problem in zone order.
[[nodiscard]] AmbienceStatus ValidateAmbienceZones(const AmbienceZones& zones,
                                                   AmbienceDiagnostic& outDiagnostic) noexcept;
/// @brief Copy zones into new storage.
/// @param zones Source.
/// @param outZones Replaced only on success; may not alias zones.
/// @return Success or AllocationFailed.
[[nodiscard]] AmbienceStatus TryCopyAmbienceZones(const AmbienceZones& zones, AmbienceZones& outZones) noexcept;
/// @brief Copy one zone into new storage.
/// @param zone Source.
/// @param outZone Replaced only on success; may not alias zone.
/// @return Success or AllocationFailed.
[[nodiscard]] AmbienceStatus TryCopyAmbienceZone(const AmbienceZone& zone, AmbienceZone& outZone) noexcept;
/// @brief Read and check a parsed zone document.
/// @param root Object written by TryWriteAmbienceZones. Unknown members are errors.
/// @param outZones Replaced only on success.
/// @param outDiagnostic Replaced; names the zone and field at fault.
[[nodiscard]] AmbienceStatus TryReadAmbienceZones(foundation::parsing::JsonValue root,
                                                  AmbienceZones& outZones,
                                                  AmbienceDiagnostic& outDiagnostic) noexcept;
/// @brief Parse, read and check a zone document.
/// @param text JSON text of at most MAX_AMBIENCE_DOCUMENT_BYTES.
/// @param outZones Replaced only on success.
/// @param outDiagnostic Replaced; names the zone and field at fault.
[[nodiscard]] AmbienceStatus
TryParseAmbienceZones(std::string_view text, AmbienceZones& outZones, AmbienceDiagnostic& outDiagnostic) noexcept;
/// @brief Write a zone document as one line of JSON. Equal zones always give equal bytes.
/// @param zones Zones that pass ValidateAmbienceZones.
/// @param kind Authored source or prepared World content.
/// @param outBytes Replaced only on success.
/// @return Success, AllocationFailed, or Invalid when the zones do not pass validation.
[[nodiscard]] AmbienceStatus TryWriteAmbienceZones(const AmbienceZones& zones,
                                                   AmbienceDocumentKind kind,
                                                   foundation::Array<uint8>& outBytes) noexcept;
} // namespace ludus::content::ambience
