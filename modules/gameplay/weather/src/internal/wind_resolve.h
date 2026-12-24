#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/weather/wind.h>

// Integer wind evaluation shared by tick queries and previews, and the snapshot capture that mirrors it.
namespace ludus::gameplay::weather::internal
{
/// World position in millimetre codes.
struct WindPositionCodes final
{
    int64 X = 0;
    int64 Y = 0;
    int64 Z = 0;
};

/// Quantize a World position in metres. X and Z must round into the bounds and Y into the admitted coordinate range.
[[nodiscard]] bool TryQuantizeWindPosition(const foundation::math::Vector3d& positionWorld,
                                           const weather_format::WeatherBoundsWorld& boundsWorld,
                                           WindPositionCodes& outPosition) noexcept;

/// Largest integer whose square does not exceed the value.
[[nodiscard]] uint32 ComputeFloorSquareRoot(uint64 value) noexcept;

/// Gust phase of a position at a tick, in units of 2^-64 turns.
[[nodiscard]] uint64 ComputeGustPhase(const weather_format::WindProfileRecord& profile,
                                      uint64 tick,
                                      const WindPositionCodes& position) noexcept;

/// Resolve the wind from the climate's channel codes at the same position and tick.
[[nodiscard]] WindSample ResolveWind(const Climate& climate,
                                     const weather_format::WeatherChannelCodes& channels,
                                     uint64 tick,
                                     const WindPositionCodes& position) noexcept;

/// Capture the wind of a state relative to an origin. The cloud displacement is left zero.
[[nodiscard]] WindSnapshot
CaptureWind(const Climate& climate, const WeatherSimulationState& state, const WindPositionCodes& origin) noexcept;
} // namespace ludus::gameplay::weather::internal
