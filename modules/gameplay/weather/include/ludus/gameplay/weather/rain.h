#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/weather_simulation.h>

/// @file
/// Rain intercepted by a flat roof and the retained water on a receiver, independent of any view.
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

/// Resolved weather at a receiver. Shelter intercepts the incoming rain without changing the surrounding weather.
struct RainSample final
{
    /// Liquid water above the receiver in micrometres per hour.
    uint32 OutdoorRate = 0;
    /// Liquid water reaching the receiver in micrometres per hour.
    uint32 ExposedRate = 0;
    /// Local wind including gusts and sources, in World millimetres per second.
    WindVelocityCodes WindWorld{};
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
