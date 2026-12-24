#pragma once

// Environment generation slice EG5: climate profiles. A profile states the seasonal normals of one kind of
// place in natural units, how terrain height and exposure change them, and where the numbers came from. The
// weather formats own every runtime limit; a profile may state values beyond them, and generation reports it.
// See docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::content::procedural
{
using foundation::float64;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

/// Schema of a *.climateprofile.json source.
inline constexpr uint32 CLIMATE_PROFILE_SCHEMA_VERSION = 1;
/// Most seasons in one profile.
inline constexpr usize MAX_CLIMATE_PROFILE_SEASONS = 8;
/// Most weather states in one season. Together with the seasons this exceeds the weather format's preset limit on
/// purpose, so generation can name the excess instead of the reader rejecting it.
inline constexpr usize MAX_CLIMATE_SEASON_STATES = 8;
/// Longest season or state name in bytes, so a composed preset name fits MAX_CLIMATE_LABEL_BYTES.
inline constexpr usize MAX_CLIMATE_NAME_BYTES = 20;
/// Longest profile, zone or generated record name in bytes.
inline constexpr usize MAX_CLIMATE_LABEL_BYTES = 64;
/// Longest JSON path of a profile finding in bytes.
inline constexpr usize MAX_CLIMATE_PROPERTY_BYTES = 128;
/// Largest profile source in bytes.
inline constexpr usize MAX_CLIMATE_PROFILE_BYTES = usize{64} * 1024;

/// Name of a season or weather state.
using ClimateNameText = foundation::StaticString<MAX_CLIMATE_NAME_BYTES>;
/// Name of a profile, zone or generated record.
using ClimateLabelText = foundation::StaticString<MAX_CLIMATE_LABEL_BYTES>;
/// Provenance text, such as a dataset, station and period.
using ClimateSourceText = foundation::StaticString<content::MAX_MESSAGE_BYTES>;
/// JSON path of a profile property, such as "seasons[1].states[0].temperature".
using ClimatePropertyPath = foundation::StaticString<MAX_CLIMATE_PROPERTY_BYTES>;

/// @brief Typical weather that holds for one share of a season, at the profile's reference height on flat ground.
struct ClimateSeasonState final
{
    /// Name, unique in its season.
    ClimateNameText Name{};
    /// Relative share of the season, greater than zero. Shares are normalised over the season.
    float64 Share = 1;
    /// Air temperature in degrees Celsius.
    float64 TemperatureCelsius = 0;
    /// Relative humidity as a fraction.
    float64 RelativeHumidity = 0;
    /// Ground wind speed in metres per second, at least zero.
    float64 GroundWindMetresPerSecond = 0;
    /// Cloud-layer wind speed in metres per second, at least zero.
    float64 CloudWindMetresPerSecond = 0;
    /// Horizontal cloud coverage as a fraction.
    float64 CloudCoverage = 0;
    /// Cloud type from stratiform (0) to cumuliform (1).
    float64 CloudType = 0;
    /// Dimensionless cloud density multiplier.
    float64 CloudDensityScale = 1;
    /// Excess fog extinction in inverse metres.
    float64 FogExtinctionPerMetre = 0;
    /// Fog scale height in metres.
    float64 FogScaleHeightMetres = 0;
    /// Liquid-water-equivalent precipitation in millimetres per hour, at least zero.
    float64 PrecipitationMillimetresPerHour = 0;
};

/// @brief One season of a profile.
struct ClimateSeason final
{
    /// Name, unique in the profile.
    ClimateNameText Name{};
    /// Prevailing wind direction in degrees clockwise from World north (-Z), naming where the wind comes from.
    float64 WindFromDegrees = 0;
    /// Weather states in playback order; at least one.
    foundation::FixedArray<ClimateSeasonState, MAX_CLIMATE_SEASON_STATES> States;
};

/// @brief Seasonal normals of one kind of place and their response to terrain.
struct ClimateProfile final
{
    /// Display name.
    ClimateLabelText Name{};
    /// Source of the seasonal values, such as a dataset, station and period. Empty marks them as assumptions.
    ClimateSourceText NormalsSource{};
    /// Source of the terrain response coefficients. Empty marks them as assumptions.
    ClimateSourceText TerrainResponseSource{};
    /// World height in metres at which the seasonal values hold.
    float64 ReferenceHeightMetres = 0;
    /// Temperature change in degrees Celsius per kilometre above the reference height; normally negative.
    float64 TemperaturePerKilometre = 0;
    /// Temperature change in degrees Celsius when reference exposure rises by one from its flat-ground value.
    float64 TemperaturePerExposure = 0;
    /// Relative precipitation change per kilometre above the reference height; 0.5 adds half.
    float64 PrecipitationGainPerKilometre = 0;
    /// Relative wind speed change per kilometre above the reference height.
    float64 WindGainPerKilometre = 0;
    /// Seasons in calendar order; at least one. Every season lasts equally long in a generated schedule.
    foundation::FixedArray<ClimateSeason, MAX_CLIMATE_PROFILE_SEASONS> Seasons;
};

/// @brief Outcome of reading or checking a climate profile.
enum class ClimateProfileStatus : uint8
{
    Success,           ///< The profile is usable.
    MalformedSource,   ///< The text is not JSON, or a member is missing, unknown or has the wrong type.
    UnsupportedSchema, ///< The schema version is not CLIMATE_PROFILE_SCHEMA_VERSION.
    InvalidValue,      ///< A value breaks a profile rule, such as a repeated name or a share of zero.
    CapacityExceeded,  ///< The source, a name or a list exceeds a MAX_CLIMATE_* limit.
};

/// @brief First profile problem and its next step; empty on success.
struct ClimateProfileFailure final
{
    /// JSON path of the property at fault; empty for the document.
    ClimatePropertyPath Property{};
    /// What is wrong.
    content::MessageText Message{};
    /// Concrete next step.
    content::MessageText Repair{};
};

/// Check the profile rules: names, counts, finite values, positive shares and nonnegative speeds and rates.
/// Weather format ranges are not checked here; TryGenerateClimate reports them with the terrain applied.
/// @param profile Profile to check.
/// @param outFailure Cleared on Success, otherwise names the first problem.
/// @return Success, InvalidValue or CapacityExceeded.
[[nodiscard]] ClimateProfileStatus ValidateClimateProfile(const ClimateProfile& profile,
                                                          ClimateProfileFailure& outFailure) noexcept;

/// Read and check a *.climateprofile.json source. Every member is required except normalsSource and
/// terrainResponseSource; unknown members are rejected.
/// @param text UTF-8 JSON, at most MAX_CLIMATE_PROFILE_BYTES; borrowed for the call.
/// @param outProfile Replaced only on Success.
/// @param outFailure Cleared on Success, otherwise names the first problem.
/// @return Success or the first failure.
[[nodiscard]] ClimateProfileStatus
TryReadClimateProfile(std::string_view text, ClimateProfile& outProfile, ClimateProfileFailure& outFailure) noexcept;
} // namespace ludus::content::procedural
