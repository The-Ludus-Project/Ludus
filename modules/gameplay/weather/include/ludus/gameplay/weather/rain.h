#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>

/// @file
/// Precipitation phase, shelter and retained surface water, independent of any view.
namespace ludus::gameplay::weather
{
/// Horizontal roof footprint in World metres. The roof itself gets wet. All heights strictly below it are sheltered.
struct RainShelter final
{
    /// False for open terrain. No coordinates are read in that case.
    bool IsEnabled = false;
    /// West edge, inclusive.
    float64 MinimumXWorld = 0;
    /// North edge, inclusive.
    float64 MinimumZWorld = 0;
    /// East edge, exclusive.
    float64 MaximumXWorld = 0;
    /// South edge, exclusive.
    float64 MaximumZWorld = 0;
    /// Height of the top surface along World +Y, in metres.
    float64 RoofYWorld = 0;

    /// Compare the authored footprint and height exactly.
    [[nodiscard]] friend constexpr bool operator==(const RainShelter&, const RainShelter&) noexcept = default;
};

/// Whether the shelter is disabled or has a finite, positive-area footprint and finite roof height.
[[nodiscard]] bool IsValidRainShelter(const RainShelter& shelter) noexcept;

/// Test vertical cover at a finite World position in metres under a validated shelter.
[[nodiscard]] bool IsRainSheltered(const RainShelter& shelter, foundation::math::Vector3d positionWorld) noexcept;

/// Water-equivalent rates in micrometres per hour after blending temperature and total precipitation.
struct PrecipitationRates final
{
    /// Liquid portion of incoming precipitation.
    uint32 Rain = 0;
    /// Frozen portion. The two portions sum to the input rate exactly.
    uint32 Snow = 0;
    /// Potential loss from existing snow, independent of interception.
    uint32 Melt = 0;
};

/// Split validated weather channels linearly from all snow at −1 °C to all rain at +1 °C.
[[nodiscard]] PrecipitationRates ResolvePrecipitation(const weather_format::WeatherChannelCodes& channels) noexcept;

/// Full coverage at one millimetre of water, in micrometre/hour × ticks for the mounted tick rate.
[[nodiscard]] uint32 GetSnowCapacity(uint32 ticksPerSecond) noexcept;

/// Balance over a held interval. All fields use micrometre/hour × ticks.
struct SnowBalance final
{
    /// Water retained at the end, at most GetSnowCapacity(ticksPerSecond).
    uint32 Retained = 0;
    /// Water removed by thaw, limited to available snow.
    uint32 Melted = 0;
    /// Excess above full coverage, lost to runoff.
    uint64 Overflow = 0;
};

/// Fixed interval over which the precipitation sample holds.
struct WeatherTickInterval final
{
    /// Mounted climate tick rate, from MIN_TICKS_PER_SECOND through MAX_TICKS_PER_SECOND.
    uint32 TicksPerSecond;
    /// Consecutive ticks, at most MAX_WEATHER_START_TICK. Sample moving receivers every tick.
    uint64 TickCount = 1;
};

/// Integrate a receiver with constant exposed rates. Initial snow plus Snow × TickCount equals the three outputs.
/// @param snow Previously retained water at this tick rate, at most GetSnowCapacity(ticksPerSecond).
/// @param rates Resolved rates after shelter. Melt and snowfall are mutually exclusive.
/// @param interval Valid tick rate and number of ticks to integrate.
[[nodiscard]] SnowBalance AdvanceSnow(uint32 snow, PrecipitationRates rates, WeatherTickInterval interval) noexcept;

/// Resolved weather at a receiver. Shelter intercepts precipitation without changing wind or thaw.
struct RainSample final
{
    /// Liquid water above the receiver in micrometres per hour.
    uint32 OutdoorRate = 0;
    /// Liquid water reaching the receiver in micrometres per hour.
    uint32 ExposedRate = 0;
    /// Local wind including gusts and sources, in World millimetres per second.
    WindVelocityCodes WindWorld{};
    /// Snowfall above the receiver in micrometres of water per hour.
    uint32 OutdoorSnowRate = 0;
    /// Local rates after interception, including thaw under shelter. Rain equals ExposedRate.
    PrecipitationRates Exposed{};
};

/// Sample at a position in World metres. InvalidArgument for invalid shelter or unmounted weather,
/// OutsideDomain for an unsupported position. Only Success replaces outSample.
[[nodiscard]] WeatherSimulationStatus TrySampleRain(const WeatherSimulation& simulation,
                                                    const RainShelter& shelter,
                                                    foundation::math::Vector3d positionWorld,
                                                    RainSample& outSample) noexcept;

/// Integrate the incoming rate of a held interval, saturating at full coverage. Use one tick per moving receiver
/// sample. Retain the result on the object across shelter transitions. Replaying a held interval is exact.
/// @param wetness Initial coverage from zero to SATURATED_WETNESS.
/// @param exposedRate Micrometres per hour after interception, at most MAX_PRECIPITATION_CODE.
/// @param ticksPerSecond Mounted climate tick rate.
/// @param tickCount Consecutive ticks with the same incoming rate, at most MAX_WEATHER_START_TICK.
[[nodiscard]] uint32
AdvanceWetness(uint32 wetness, uint32 exposedRate, uint32 ticksPerSecond, uint64 tickCount = 1) noexcept;
} // namespace ludus::gameplay::weather
