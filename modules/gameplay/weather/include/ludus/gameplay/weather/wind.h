#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/climate.h>

/// @file
/// Shared analytic World wind (Ludus::GameplayWeather).
///
/// The wind at a position is the climate's ground and cloud wind interpolated by height, scaled by one travelling
/// gust, plus every bounded wind source that reaches the position, limited to the climate's speed cap. Gameplay
/// queries it on a tick as integer codes (WeatherSimulation::TrySampleWind). Presentation captures a WindSnapshot of
/// the same tick and evaluates it in binary32 (SampleWind). See docs/modules/gameplay/weather.md, "World wind".
namespace ludus::gameplay::weather
{
/// Most climate layers in a snapshot: every region and the default schedule.
inline constexpr uint32 MAX_WIND_CLIMATE_LAYERS = weather_format::MAX_WEATHER_REGIONS + 1;

/// Wind velocity in World millimetres per second, toward the direction the air moves.
struct WindVelocityCodes final
{
    /// Toward +X (east).
    int32 X = 0;
    /// Toward +Y (up).
    int32 Y = 0;
    /// Toward +Z (south).
    int32 Z = 0;

    /// Velocities compare equal component by component.
    [[nodiscard]] friend constexpr bool operator==(const WindVelocityCodes&,
                                                   const WindVelocityCodes&) noexcept = default;
};

/// Authoritative wind at one World position and tick, with the parts that make it up.
struct WindSample final
{
    /// Tick the sample describes.
    uint64 Tick = 0;
    /// Resolved wind: Mean + Gust + Sources, scaled down to the speed cap when it is faster.
    WindVelocityCodes Velocity{};
    /// Climate wind interpolated between the ground and cloud heights.
    WindVelocityCodes Mean{};
    /// Change the travelling gust makes to the mean; opposite to the mean in a lull.
    WindVelocityCodes Gust{};
    /// Sum of the wind sources that reach the position, in ascending ID order.
    WindVelocityCodes Sources{};
    /// Number of wind sources whose volume contains the position.
    uint32 SourceCount = 0;
    /// Whether the speed cap reduced the sum.
    bool IsCapped = false;

    /// Samples compare equal field by field.
    [[nodiscard]] friend constexpr bool operator==(const WindSample&, const WindSample&) noexcept = default;
};

/// Convert velocity codes to World metres per second.
[[nodiscard]] foundation::math::Vector3d ConvertWindVelocity(const WindVelocityCodes& velocity) noexcept;

/// One layer of climate wind in a snapshot, relative to the snapshot origin.
struct WindSnapshotLayer final
{
    /// Ground wind in World metres per second.
    foundation::math::Vector3 GroundWindWorld{};
    /// Cloud wind in World metres per second.
    foundation::math::Vector3 CloudWindWorld{};
    /// Western edge in metres from the origin.
    foundation::float32 MinimumX = 0;
    /// Northern edge in metres from the origin.
    foundation::float32 MinimumZ = 0;
    /// Eastern edge in metres from the origin.
    foundation::float32 MaximumX = 0;
    /// Southern edge in metres from the origin.
    foundation::float32 MaximumZ = 0;
    /// Inward feather distance in metres; zero gives a hard edge.
    foundation::float32 FeatherMetres = 0;
    /// Weight inside the feather, in [0, 1].
    foundation::float32 Weight = 1;
    /// Whether the layer has no edges; the bounds and feather are then zero.
    bool IsUnbounded = false;
    /// Whether the layer supplies the ground wind.
    bool HasGroundWind = true;
    /// Whether the layer supplies the cloud wind.
    bool HasCloudWind = true;
};

/// One wind source in a snapshot, relative to the snapshot origin.
struct WindSnapshotSource final
{
    /// Velocity field shape.
    weather_format::WindSourceKind Kind = weather_format::WindSourceKind::Directional;
    /// Centre in metres from the origin.
    foundation::math::Vector3 Center{};
    /// Radius in metres.
    foundation::float32 RadiusMetres = 0;
    /// Inward falloff distance in metres; positive.
    foundation::float32 FalloffMetres = 0;
    /// Directional velocity in World metres per second.
    foundation::math::Vector3 VelocityWorld{};
    /// Radial speed in metres per second.
    foundation::float32 RadialSpeedMetresPerSecond = 0;
};

/// Immutable wind of one tick for presentation: everything SampleWind needs, as plain binary32 values relative to an
/// origin near the viewer, so a renderer can pack it for a shader. It holds no reference to the simulation.
struct WindSnapshot final
{
    /// Tick the snapshot describes.
    uint64 Tick = 0;
    /// World position, in metres, that offsets are measured from. Capture rounds the requested origin to a millimetre.
    foundation::math::Vector3d OriginWorld{};
    /// Distance the cloud wind has carried the cloud layer since the authored baseline, in World metres.
    foundation::math::Vector3d CloudDisplacementWorld{};
    /// Regions in resolution order, then the default schedule, which has no edges.
    foundation::FixedArray<WindSnapshotLayer, MAX_WIND_CLIMATE_LAYERS> ClimateLayers;
    /// Active overrides that replace a wind, in resolution order.
    foundation::FixedArray<WindSnapshotLayer, MAX_ACTIVE_WEATHER_OVERRIDES> OverrideLayers;
    /// Wind sources in ascending ID order.
    foundation::FixedArray<WindSnapshotSource, weather_format::MAX_WIND_SOURCES> Sources;
    /// Height of the ground wind above the origin, in metres.
    foundation::float32 GroundHeightMetres = 0;
    /// Height of the cloud wind above the origin, in metres.
    foundation::float32 CloudHeightMetres = 0;
    /// Speed cap in metres per second.
    foundation::float32 MaximumSpeedMetresPerSecond = 0;
    /// Gust amplitude as a fraction of the mean, in [0, 1].
    foundation::float32 GustStrength = 0;
    /// Gust phase at the origin, in turns in [0, 1). Zero is the lull and 0.5 the peak.
    foundation::float32 GustPhaseTurns = 0;
    /// Gust phase lost per metre toward +X, in turns.
    foundation::float32 GustWaveXTurnsPerMetre = 0;
    /// Gust phase lost per metre toward +Z, in turns.
    foundation::float32 GustWaveZTurnsPerMetre = 0;
};

/// Evaluate a snapshot's wind, in World metres per second.
///
/// The formulas match WeatherSimulation::TrySampleWind. Within 4 km of the origin, with feathers and falloffs of at
/// least 10 m, the two agree to 0.02 m/s per component. The error grows with the distance from the origin and with
/// steeper edges, so capture near the consumer.
/// @param snapshot Snapshot from WeatherSimulation::TryCaptureWind.
/// @param offsetFromOrigin Finite World-axis offset from WindSnapshot::OriginWorld, in metres. The climate domain is
/// not
///        checked; outside it the default schedule continues.
[[nodiscard]] foundation::math::Vector3 SampleWind(const WindSnapshot& snapshot,
                                                   foundation::math::Vector3 offsetFromOrigin) noexcept;
} // namespace ludus::gameplay::weather
