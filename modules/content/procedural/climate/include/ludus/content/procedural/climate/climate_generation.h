#pragma once

// Environment generation slice EG5: ordinary weather presets, seasonal schedules and feathered regions derived
// from a climate profile, a start season and the EG0 height and exposure fields. The output is authored-source
// data for Ludus::ContentWeather; nothing here runs in Play or reads live weather. See
// docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/climate/climate_profile.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/content/weather/climate_cook.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Version of the generation rules. A change that alters generated values for the same inputs raises it.
inline constexpr uint32 CLIMATE_GENERATION_VERSION = 1;
/// Most zones: the area outside every region, and one per weather region.
inline constexpr usize MAX_CLIMATE_ZONES = weather_format::MAX_WEATHER_REGIONS + 1;
/// First ID of a generated record. Generated IDs occupy [FIRST_GENERATED_CLIMATE_ID, END_GENERATED_CLIMATE_ID), so
/// they never meet the small IDs of hand-authored records.
inline constexpr uint32 FIRST_GENERATED_CLIMATE_ID = 1000000;
/// Distance between the preset IDs of consecutive zones.
inline constexpr uint32 GENERATED_CLIMATE_ZONE_STRIDE = 10000;
/// Distance between the preset IDs of consecutive seasons.
inline constexpr uint32 GENERATED_CLIMATE_SEASON_STRIDE = 100;
/// End of the generated ID range.
inline constexpr uint32 END_GENERATED_CLIMATE_ID =
    FIRST_GENERATED_CLIMATE_ID + (static_cast<uint32>(MAX_CLIMATE_ZONES) * GENERATED_CLIMATE_ZONE_STRIDE);
/// Default number of regions derived from terrain.
inline constexpr uint32 DEFAULT_CLIMATE_REGIONS = 2;
/// Default smallest departure from the terrain mean that forms a region, in degrees Celsius.
inline constexpr float64 DEFAULT_CLIMATE_CONTRAST_CELSIUS = 0.5;

/// Whether an ID belongs to a generated preset, schedule or region.
[[nodiscard]] constexpr bool IsGeneratedClimateId(uint32 id) noexcept
{
    return id >= FIRST_GENERATED_CLIMATE_ID && id < END_GENERATED_CLIMATE_ID;
}

/// ID of the schedule, and of the region, of a zone.
/// @param zoneKey ClimateZone::Key, below MAX_CLIMATE_ZONES.
[[nodiscard]] constexpr uint32 GetGeneratedClimateZoneId(uint32 zoneKey) noexcept
{
    return FIRST_GENERATED_CLIMATE_ID + zoneKey;
}

/// ID of a generated preset. It names the season by its position in the profile, so another start season keeps it.
/// @param zoneKey ClimateZone::Key, below MAX_CLIMATE_ZONES.
/// @param season Season index in the profile.
/// @param state State index in the season.
[[nodiscard]] constexpr uint32 GetGeneratedClimatePresetId(uint32 zoneKey, uint32 season, uint32 state) noexcept
{
    return FIRST_GENERATED_CLIMATE_ID + (zoneKey * GENERATED_CLIMATE_ZONE_STRIDE) +
           (season * GENERATED_CLIMATE_SEASON_STRIDE) + state;
}

/// @brief Area that shares one set of generated presets.
struct ClimateZone final
{
    /// Stable number: zero is the area outside every region.
    uint32 Key = 0;
    /// Display name, derived from the terrain property that sets the zone apart.
    ClimateLabelText Name{};
    /// World XZ rectangle in metres of the region; unused for key zero.
    weather::WeatherBoundsMetres BoundsWorld{};
    /// Inward feather in metres of the region; unused for key zero.
    float64 FeatherMetres = 0;
    /// Mean World height in metres over the zone's terrain samples; meaningful with HasTerrainEvidence.
    float64 HeightMetres = 0;
    /// Mean reference exposure minus the value of flat ground; meaningful with HasTerrainEvidence.
    float64 ExposureDeparture = 0;
    /// Whether terrain samples support HeightMetres and ExposureDeparture.
    bool HasTerrainEvidence = false;
};

/// Zones of one climate. The first entry is the area outside every region.
using ClimateZones = foundation::FixedArray<ClimateZone, MAX_CLIMATE_ZONES>;

/// @brief Outcome of deriving zones or generating a climate. Every failure leaves the output unchanged.
enum class ClimateGenerationStatus : uint8
{
    Success,          ///< The output was written.
    InvalidArgument,  ///< A parameter or zone breaks its documented rule.
    InvalidProfile,   ///< ValidateClimateProfile rejects the profile.
    LimitExceeded,    ///< The climate needs more presets, entries, schedules or regions than the weather format holds.
    ValueOutOfRange,  ///< A generated value lies outside its weather channel's range.
    AllocationFailed, ///< Storage could not be allocated.
};

/// @brief Cause and next step of a failed derivation or generation; empty on success.
struct ClimateGenerationFailure final
{
    /// Whether Zone, Season and State name the record at fault.
    bool HasRecord = false;
    /// Index in the zones.
    uint32 Zone = 0;
    /// Season index in the profile.
    uint32 Season = 0;
    /// State index in the season.
    uint32 State = 0;
    /// Weather channel at fault; meaningful for ValueOutOfRange.
    weather_format::WeatherChannel Channel = weather_format::WeatherChannel::Temperature;
    /// Number required; meaningful for LimitExceeded.
    uint32 Required = 0;
    /// Number the weather format holds; meaningful for LimitExceeded.
    uint32 Limit = 0;
    /// What is wrong.
    content::MessageText Message{};
    /// Concrete next step.
    content::MessageText Repair{};
};

/// @brief Inputs of TryDeriveClimateZones besides the fields and the profile.
struct ClimateZoneParameters final
{
    /// World domain of the climate; derived regions stay inside it.
    weather::WeatherBoundsMetres DomainWorld{};
    /// Most regions, including pinned ones, at most weather_format::MAX_WEATHER_REGIONS.
    uint32 MaximumRegions = DEFAULT_CLIMATE_REGIONS;
    /// Smallest temperature departure from the terrain mean, in degrees Celsius, that forms a region; above zero.
    float64 ContrastCelsius = DEFAULT_CLIMATE_CONTRAST_CELSIUS;
};

/// Divide a climate domain into zones of contrasting height and exposure.
///
/// The terrain is averaged over a coarse analysis grid. Each cell's temperature departure follows from the profile's
/// height and exposure response; the largest departures form rectangles, because weather regions are rectangles.
/// Flat terrain, or fields without terrain, give the single default zone. The result depends only on the
/// arguments: live weather and climate normals are not read.
/// @param fields EG0 fields; fields without terrain are accepted.
/// @param profile Profile whose terrain response applies.
/// @param parameters Domain, region limit and contrast.
/// @param pinnedZones Regions whose key, name, bounds and feather the author owns. They are kept in order, and only
///        their terrain evidence is measured again. Keys are in [1, MAX_CLIMATE_ZONES) and unique.
/// @param outZones Replaced only on Success; the default zone first, then pinned zones, then derived zones.
/// @param outFailure Cleared on Success, otherwise names the problem.
/// @return Success, InvalidArgument, InvalidProfile or AllocationFailed.
[[nodiscard]] ClimateGenerationStatus TryDeriveClimateZones(const EnvironmentFieldSet& fields,
                                                            const ClimateProfile& profile,
                                                            const ClimateZoneParameters& parameters,
                                                            foundation::BorrowedView<const ClimateZone> pinnedZones,
                                                            ClimateZones& outZones,
                                                            ClimateGenerationFailure& outFailure) noexcept;

/// @brief A statement that stands in for local data the inputs do not contain.
enum class ClimateAssumption : uint8
{
    SeasonalNormals, ///< The profile names no source for its seasonal values.
    TerrainResponse, ///< The profile names no source for its height and exposure response.
    NoTerrain,       ///< No terrain was sampled, so one zone holds everywhere at the reference height.
    EqualSeasons,    ///< Every season is compressed to the same authored number of ticks.
    UniformMoisture, ///< Humidity, cloud and fog do not change with height or exposure.
    ReferenceSun,    ///< Exposure uses one static sun direction in every season.
};

/// Number of ClimateAssumption values.
inline constexpr usize CLIMATE_ASSUMPTION_COUNT = static_cast<usize>(ClimateAssumption::ReferenceSun) + 1;

/// One-sentence description for display and reports; static storage.
[[nodiscard]] std::string_view GetClimateAssumptionText(ClimateAssumption assumption) noexcept;

/// @brief Identity, clock and calendar of a generated climate.
struct ClimateGenerationParameters final
{
    /// Nonzero climate asset ID.
    uint32 ClimateId = 1;
    /// Nonzero revision, also given to every preset.
    uint32 Revision = 1;
    /// Session ticks per second.
    uint32 TicksPerSecond = 0;
    /// World domain of the climate; it contains every zone.
    weather::WeatherBoundsMetres DomainWorld{};
    /// Season index in the profile that begins at tick zero.
    uint32 StartSeason = 0;
    /// Length of each season in ticks, above zero.
    uint32 SeasonTicks = 0;
    /// Length of each transition in ticks, at most the shortest state. A transition ends its state's share, so a
    /// season begins with exactly the values of its first state.
    uint32 BlendTicks = 0;
};

/// @brief One generated preset with its derivation.
struct GeneratedClimatePreset final
{
    /// Preset for the weather cooker.
    weather::WeatherPresetSource Source{};
    /// "Season · State" for the default zone, with the zone name appended for a region.
    ClimateLabelText Name{};
    /// Index in GeneratedClimate::Zones.
    uint32 Zone = 0;
    /// Season index in the profile.
    uint32 Season = 0;
    /// State index in the season.
    uint32 State = 0;
    /// Seasonal temperature of the profile, in degrees Celsius.
    float64 NormalTemperatureCelsius = 0;
    /// Temperature change from height, in degrees Celsius.
    float64 HeightTemperatureCelsius = 0;
    /// Temperature change from exposure, in degrees Celsius.
    float64 ExposureTemperatureCelsius = 0;
};

/// @brief One generated schedule: a full year from the start season that loops to its first entry.
struct GeneratedClimateSchedule final
{
    /// Schedule ID.
    uint32 Id = 0;
    /// Display name.
    ClimateLabelText Name{};
    /// Index in GeneratedClimate::Zones.
    uint32 Zone = 0;
    /// First entry in GeneratedClimate::Entries.
    uint32 FirstEntry = 0;
    /// Number of entries.
    uint32 EntryCount = 0;
};

/// @brief One generated region.
struct GeneratedClimateRegion final
{
    /// Region for the weather cooker.
    weather::WeatherRegionSource Source{};
    /// Display name.
    ClimateLabelText Name{};
    /// Index in GeneratedClimate::Zones.
    uint32 Zone = 0;
};

/// @brief A generated climate in authored form, within every weather format limit.
struct GeneratedClimate final
{
    /// Identity, clock and calendar used.
    ClimateGenerationParameters Parameters{};
    /// Schedule outside and between regions.
    uint32 DefaultScheduleId = 0;
    /// Zones used, in order.
    ClimateZones Zones;
    /// Presets by zone, season and state.
    foundation::FixedArray<GeneratedClimatePreset, weather_format::MAX_WEATHER_PRESETS> Presets;
    /// One schedule per zone.
    foundation::FixedArray<GeneratedClimateSchedule, MAX_CLIMATE_ZONES> Schedules;
    /// Schedule entries, grouped by schedule.
    foundation::FixedArray<weather::WeatherScheduleEntrySource, weather_format::MAX_WEATHER_SCHEDULE_ENTRIES> Entries;
    /// One region per zone except the default zone.
    foundation::FixedArray<GeneratedClimateRegion, weather_format::MAX_WEATHER_REGIONS> Regions;
    /// Assumptions that stand in for absent local data, in enum order.
    foundation::FixedArray<ClimateAssumption, CLIMATE_ASSUMPTION_COUNT> Assumptions;
};

/// Generate presets, schedules and regions for the zones of one profile.
///
/// Temperature is the seasonal value plus the profile's height and exposure terms. Precipitation and wind scale with
/// height. Wind velocity points where the air moves: World +X is east and -Z is north. Values are rounded to the
/// decimals the Environment panel shows. Equal arguments give equal output on every host.
/// @param profile Profile that ValidateClimateProfile accepts.
/// @param zones Zones from TryDeriveClimateZones; the first has key zero.
/// @param parameters Identity, clock and calendar.
/// @param outClimate Replaced only on Success; the weather cooker accepts it.
/// @param outFailure Cleared on Success, otherwise names the zone, season, state, channel or count at fault.
/// @return Success or the first failure.
[[nodiscard]] ClimateGenerationStatus TryGenerateClimate(const ClimateProfile& profile,
                                                         const ClimateZones& zones,
                                                         const ClimateGenerationParameters& parameters,
                                                         GeneratedClimate& outClimate,
                                                         ClimateGenerationFailure& outFailure) noexcept;

/// Cook a generated climate to LUWTH bytes with the weather cooker.
/// @param climate Result of TryGenerateClimate.
/// @param outBytes Replaced only on Success.
/// @return The cooker's result.
[[nodiscard]] weather::ClimateCookResult TryCookGeneratedClimate(const GeneratedClimate& climate,
                                                                 foundation::Array<uint8>& outBytes) noexcept;
} // namespace ludus::content::procedural
