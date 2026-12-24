#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>

// Gust travel measurement shared by ludus_gameplay_weather_tests, tools/web-weather-probe, the weather player and the
// installed SDK consumer. Exception-free; Catch2 stays in the tests.
namespace ludus::gameplay::weather::testing
{
/// Fixed tick rate of the gust climate.
inline constexpr uint32 GUST_TICKS_PER_SECOND = 60;
/// Speed of the gust front in the gust climate, in metres per second.
inline constexpr float64 GUST_TRAVEL_SPEED_METRES_PER_SECOND = 12;
/// Distance between gust peaks in the gust climate, in metres.
inline constexpr float64 GUST_WAVELENGTH_METRES = 240;
/// Constant mean wind of the gust climate, in metres per second along the gust direction (0.8, 0, 0.6).
inline constexpr float64 GUST_MEAN_SPEED_METRES_PER_SECOND = 6;
/// Gust amplitude as a fraction of the mean.
inline constexpr float64 GUST_STRENGTH = 0.5;
/// Distance from the upwind probe to the downwind and across-wind probes, in metres.
inline constexpr float64 GUST_PROBE_SPACING_METRES = 90;

/// How the probes are read.
enum class GustProbeMode : uint8
{
    /// The gameplay query on every live tick.
    Tick,
    /// A presentation snapshot on every live tick, whose origin moves by a kilometre halfway through.
    RebasedSnapshot,
    /// The gameplay query at the same gust phase about 2,700 years into the clock.
    FarClock,
};

/// Peak, lag and correlation of one gust at an upwind, a downwind and an across-wind probe.
struct GustDelayReport final
{
    /// Probe spacing divided by the authored travel speed.
    float64 AuthoredDelaySeconds = 0;
    /// Time from the peak at the upwind probe to the peak at the downwind probe.
    float64 PeakDelaySeconds = 0;
    /// Lag that maximizes the correlation of the upwind and downwind series.
    float64 CorrelationDelaySeconds = 0;
    /// Correlation coefficient at that lag.
    float64 Correlation = 0;
    /// Lag that maximizes the correlation of the upwind and across-wind series.
    float64 AcrossWindDelaySeconds = 0;
    /// Correlation coefficient at the across-wind lag.
    float64 AcrossWindCorrelation = 0;
    /// Fastest wind along the mean direction at the upwind probe.
    float64 UpwindPeakMetresPerSecond = 0;
    /// Fastest wind along the mean direction at the downwind probe.
    float64 DownwindPeakMetresPerSecond = 0;
};

/// Cook a climate with one steady wind and one directional gust.
bool TryCookGustClimate(foundation::Array<uint8>& outBytes) noexcept;

/// Record two gusts at the three probes and measure the delays.
/// @param climate Climate from TryCookGustClimate.
/// @param mode How the probes are read.
/// @param outReport Written only on success.
bool TryMeasureGustDelay(const Climate& climate, GustProbeMode mode, GustDelayReport& outReport) noexcept;

/// Whether a report matches the authored gust: both delays within one tick of the authored delay, no across-wind delay,
/// near-perfect correlation and the authored peak speed.
bool IsGustDelayAsAuthored(const GustDelayReport& report) noexcept;

/// Whether every probe mode measures the authored gust.
bool RunGustDelayCorpus() noexcept;

/// Whether snapshots of the live tick captured at the position itself and a kilometre away agree with the gameplay wind
/// there to the tolerance SampleWind documents.
bool DoSnapshotsMatchTick(const WeatherSimulation& simulation,
                          const foundation::math::Vector3d& positionWorld) noexcept;
} // namespace ludus::gameplay::weather::testing
