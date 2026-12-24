// Traveling gust delay at separated points.
//
// Thanks to Mikio Shinya and Alain Fournier, "Stochastic Motion - Motion Under the Influence of Wind", Eurographics
// '92, sections 3.1-3.3, pages 121-122 (https://diglib.eg.org/items/53db8ff0-dd78-4763-b4dd-c16930ee8b20), whose
// cross-spectrum of the wind at two points motivates this comparison along and across the mean wind. The gust here is
// deterministic, so the check verifies the provider's authored travel, not the statistics of natural wind.
#include "weather_wind_corpus.h"

#include <ludus/content/weather/climate_cook.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::weather::testing
{
namespace
{
namespace cook = content::weather;
using foundation::Array;
using foundation::StaticArray;
using foundation::math::Vector3;
using foundation::math::Vector3d;

// The gust and the mean wind point along this unit vector; the across-wind probe lies along its perpendicular.
constexpr float64 DIRECTION_X = 0.8;
constexpr float64 DIRECTION_Z = 0.6;
// The ground wind height, so the probes read the authored mean without any of the faster cloud wind.
constexpr float64 PROBE_HEIGHT_METRES = 0;
constexpr uint32 PERIOD_TICKS =
    static_cast<uint32>(GUST_WAVELENGTH_METRES / GUST_TRAVEL_SPEED_METRES_PER_SECOND * GUST_TICKS_PER_SECOND);
// Two gusts, so that every lag below one gust compares a whole gust.
constexpr uint32 SERIES_TICKS = 2 * PERIOD_TICKS;
constexpr uint32 REBASE_TICK = PERIOD_TICKS / 2;
constexpr float64 REBASE_METRES = 1000;
constexpr uint64 FAR_PERIODS = uint64{1} << 32U;
constexpr uint64 SEED = 0x5eedULL;
constexpr usize PROBE_COUNT = 3;
constexpr usize UPWIND = 0;
constexpr usize DOWNWIND = 1;
constexpr usize ACROSS_WIND = 2;

constexpr float64 PROBE_OFFSET_LONG_METRES = GUST_PROBE_SPACING_METRES * DIRECTION_X;
constexpr float64 PROBE_OFFSET_SHORT_METRES = GUST_PROBE_SPACING_METRES * DIRECTION_Z;
constexpr StaticArray<Vector3d, PROBE_COUNT> PROBES{
    Vector3d{0, PROBE_HEIGHT_METRES, 0},
    Vector3d{PROBE_OFFSET_LONG_METRES, PROBE_HEIGHT_METRES, PROBE_OFFSET_SHORT_METRES},
    Vector3d{-PROBE_OFFSET_SHORT_METRES, PROBE_HEIGHT_METRES, PROBE_OFFSET_LONG_METRES},
};

struct GustSeries final
{
    /// Speed along the mean direction, per tick, in metres per second.
    StaticArray<Array<float64>, PROBE_COUNT> Speeds;
};

float64 ProjectAlongWind(const Vector3d& velocity) noexcept
{
    return velocity.X * DIRECTION_X + velocity.Z * DIRECTION_Z;
}

/// Evaluate a snapshot captured at an origin at one World position.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): where the snapshot is captured, then where it is read.
bool TrySampleSnapshot(const WeatherSimulation& simulation,
                       const Vector3d& originWorld,
                       const Vector3d& positionWorld,
                       Vector3d& outVelocity) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    WindSnapshot snapshot;
    if (simulation.TryCaptureWind(originWorld, snapshot) != WeatherSimulationStatus::Success)
    {
        return false;
    }
    const Vector3d offset = positionWorld - snapshot.OriginWorld;
    const Vector3 velocity = SampleWind(snapshot,
                                        {
                                            static_cast<foundation::float32>(offset.X),
                                            static_cast<foundation::float32>(offset.Y),
                                            static_cast<foundation::float32>(offset.Z),
                                        });
    outVelocity = {
        static_cast<float64>(velocity.X),
        static_cast<float64>(velocity.Y),
        static_cast<float64>(velocity.Z),
    };
    return true;
}

bool TryReadProbe(const WeatherSimulation& simulation,
                  GustProbeMode mode,
                  uint32 tick,
                  const Vector3d& positionWorld,
                  Vector3d& outVelocity) noexcept
{
    if (mode == GustProbeMode::RebasedSnapshot)
    {
        const Vector3d origin{tick < REBASE_TICK ? 0 : REBASE_METRES, 0, tick < REBASE_TICK ? 0 : -REBASE_METRES};
        return TrySampleSnapshot(simulation, origin, positionWorld, outVelocity);
    }
    WindSample sample;
    const WeatherSimulationStatus status = mode == GustProbeMode::Tick
                                               ? simulation.TrySampleWind(positionWorld, sample)
                                               : simulation.TryPreviewWind(WeatherPreviewMode::Authored,
                                                                           FAR_PERIODS * PERIOD_TICKS + tick,
                                                                           positionWorld,
                                                                           sample);
    if (status != WeatherSimulationStatus::Success)
    {
        return false;
    }
    outVelocity = ConvertWindVelocity(sample.Velocity);
    return true;
}

bool TryRecordSeries(const Climate& climate, GustProbeMode mode, GustSeries& outSeries) noexcept
{
    WeatherSimulation simulation;
    if (WeatherSimulation::TryMount(climate, GUST_TICKS_PER_SECOND, SEED, simulation) !=
        WeatherSimulationStatus::Success)
    {
        return false;
    }
    StaticArray<WeatherEvent, MAX_WEATHER_EVENTS_PER_TICK> events;
    for (uint32 tick = 0; tick < SERIES_TICKS; ++tick)
    {
        for (usize i = 0; i < PROBE_COUNT; ++i)
        {
            Vector3d velocity;
            if (TryReadProbe(simulation, mode, tick, PROBES[i], velocity) == false)
            {
                return false;
            }
            outSeries.Speeds[i].Add(ProjectAlongWind(velocity));
        }
        usize eventCount = 0;
        if (mode != GustProbeMode::FarClock &&
            simulation.TryAdvance(1, events.AsView(), eventCount) != WeatherSimulationStatus::Success)
        {
            return false;
        }
    }
    return true;
}

struct SeriesPeak final
{
    float64 Speed = 0;
    float64 Tick = 0;
};

/// Fastest speed of the first gust. Rounding to codes flattens the top, so its tick is the middle of the flat part.
SeriesPeak FindPeak(const Array<float64>& speeds) noexcept
{
    uint32 first = 0;
    uint32 last = 0;
    for (uint32 tick = 1; tick < PERIOD_TICKS; ++tick)
    {
        if (speeds[tick] > speeds[first])
        {
            first = tick;
            last = tick;
        }
        else if (speeds[tick] == speeds[first])
        {
            last = tick;
        }
    }
    return { .Speed = speeds[first], .Tick = 0.5 * (static_cast<float64>(first) + static_cast<float64>(last)) };
}

struct SeriesLag final
{
    float64 Correlation = -1;
    uint32 Ticks = 0;
};

/// Lag below one gust at which a later series correlates best with an earlier one, over one whole gust.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the reference series, then the delayed one, as named.
SeriesLag FindLag(const Array<float64>& earlier, const Array<float64>& later) noexcept
{
    SeriesLag best;
    for (uint32 lag = 0; lag < PERIOD_TICKS; ++lag)
    {
        float64 earlierSum = 0;
        float64 laterSum = 0;
        for (uint32 i = 0; i < PERIOD_TICKS; ++i)
        {
            earlierSum += earlier[i];
            laterSum += later[i + lag];
        }
        const float64 earlierMean = earlierSum / PERIOD_TICKS;
        const float64 laterMean = laterSum / PERIOD_TICKS;
        float64 product = 0;
        float64 earlierSquares = 0;
        float64 laterSquares = 0;
        for (uint32 i = 0; i < PERIOD_TICKS; ++i)
        {
            const float64 earlierDifference = earlier[i] - earlierMean;
            const float64 laterDifference = later[i + lag] - laterMean;
            product += earlierDifference * laterDifference;
            earlierSquares += earlierDifference * earlierDifference;
            laterSquares += laterDifference * laterDifference;
        }
        const float64 scale = foundation::math::Sqrt(earlierSquares * laterSquares);
        const float64 correlation = scale > 0 ? product / scale : 0;
        if (correlation > best.Correlation)
        {
            best = { .Correlation = correlation, .Ticks = lag };
        }
    }
    return best;
}
} // namespace

bool TryCookGustClimate(Array<uint8>& outBytes) noexcept
{
    constexpr float64 HALF_DOMAIN_METRES = 2000;
    constexpr float64 CLOUD_HEIGHT_METRES = 1500;
    constexpr float64 SPEED_CAP_METRES_PER_SECOND = 40;
    const Vector3d mean = Vector3d{DIRECTION_X, 0, DIRECTION_Z} * GUST_MEAN_SPEED_METRES_PER_SECOND;
    const StaticArray<cook::WeatherPresetSource, 1> presets{
        cook::WeatherPresetSource{ .Id = 1, .GroundWindWorld = mean, .CloudWindWorld = mean * 2.0 },
    };
    const StaticArray<cook::WeatherScheduleEntrySource, 1> entries{
        cook::WeatherScheduleEntrySource{ .PresetId = 1, .HoldTicks = GUST_TICKS_PER_SECOND },
    };
    const StaticArray<cook::WeatherScheduleSource, 1> schedules{
        cook::WeatherScheduleSource{ .Id = 1, .Entries = entries.AsView() },
    };
    const cook::ClimateWindDescription wind
    {
        .GroundHeightMetres = 0,
        .CloudHeightMetres = CLOUD_HEIGHT_METRES,
        .MaximumSpeedMetresPerSecond = SPEED_CAP_METRES_PER_SECOND,
        .Gust =
        {
            .Strength = GUST_STRENGTH,
            .DirectionX = DIRECTION_X,
            .DirectionZ = DIRECTION_Z,
            .TravelSpeedMetresPerSecond = GUST_TRAVEL_SPEED_METRES_PER_SECOND,
            .WavelengthMetres = GUST_WAVELENGTH_METRES,
        },
        .Sources = {},
    };
    const cook::ClimateSource source
    {
        .Id = 2,
        .TicksPerSecond = GUST_TICKS_PER_SECOND,
        .DomainWorld =
        {
            .MinimumX = -HALF_DOMAIN_METRES,
            .MinimumZ = -HALF_DOMAIN_METRES,
            .MaximumX = HALF_DOMAIN_METRES,
            .MaximumZ = HALF_DOMAIN_METRES,
        },
        .DefaultScheduleId = 1,
        .Presets = presets.AsView(),
        .Schedules = schedules.AsView(),
        .Regions = {},
        .WindOrNull = &wind,
    };
    return cook::TryCookClimate(source, outBytes).Status == cook::ClimateCookStatus::Success;
}

bool TryMeasureGustDelay(const Climate& climate, GustProbeMode mode, GustDelayReport& outReport) noexcept
{
    GustSeries series;
    if (TryRecordSeries(climate, mode, series) == false)
    {
        return false;
    }
    const SeriesPeak upwindPeak = FindPeak(series.Speeds[UPWIND]);
    const SeriesPeak downwindPeak = FindPeak(series.Speeds[DOWNWIND]);
    const SeriesLag downwindLag = FindLag(series.Speeds[UPWIND], series.Speeds[DOWNWIND]);
    const SeriesLag acrossWindLag = FindLag(series.Speeds[UPWIND], series.Speeds[ACROSS_WIND]);
    const float64 ticksPerSecond = GUST_TICKS_PER_SECOND;
    outReport =
    {
        .AuthoredDelaySeconds = GUST_PROBE_SPACING_METRES / GUST_TRAVEL_SPEED_METRES_PER_SECOND,
        .PeakDelaySeconds = (downwindPeak.Tick - upwindPeak.Tick) / ticksPerSecond,
        .CorrelationDelaySeconds = downwindLag.Ticks / ticksPerSecond,
        .Correlation = downwindLag.Correlation,
        .AcrossWindDelaySeconds = acrossWindLag.Ticks / ticksPerSecond,
        .AcrossWindCorrelation = acrossWindLag.Correlation,
        .UpwindPeakMetresPerSecond = upwindPeak.Speed,
        .DownwindPeakMetresPerSecond = downwindPeak.Speed,
    };
    return true;
}

bool IsGustDelayAsAuthored(const GustDelayReport& report) noexcept
{
    // One tick, plus binary64 rounding of the division by the tick rate.
    constexpr float64 DELAY_TOLERANCE_SECONDS = 1.0 / GUST_TICKS_PER_SECOND + 1.0e-9;
    constexpr float64 MINIMUM_CORRELATION = 0.99999;
    constexpr float64 PEAK_TOLERANCE_METRES_PER_SECOND = 0.005;
    constexpr float64 PEAK = GUST_MEAN_SPEED_METRES_PER_SECOND * (1 + GUST_STRENGTH);
    const auto isNear = [](float64 value, float64 expected, float64 tolerance) noexcept {
        return foundation::math::Abs(value - expected) <= tolerance;
    };
    return isNear(report.PeakDelaySeconds, report.AuthoredDelaySeconds, DELAY_TOLERANCE_SECONDS) == true &&
           isNear(report.CorrelationDelaySeconds, report.AuthoredDelaySeconds, DELAY_TOLERANCE_SECONDS) == true &&
           report.Correlation >= MINIMUM_CORRELATION && report.AcrossWindDelaySeconds <= DELAY_TOLERANCE_SECONDS &&
           report.AcrossWindCorrelation >= MINIMUM_CORRELATION &&
           isNear(report.UpwindPeakMetresPerSecond, PEAK, PEAK_TOLERANCE_METRES_PER_SECOND) == true &&
           isNear(report.DownwindPeakMetresPerSecond, PEAK, PEAK_TOLERANCE_METRES_PER_SECOND) == true;
}

bool RunGustDelayCorpus() noexcept
{
    Array<uint8> bytes;
    Climate climate;
    if (TryCookGustClimate(bytes) == false ||
        TryLoadClimate(bytes.AsView(), climate) != weather_format::WeatherFormatStatus::Success)
    {
        return false;
    }
    constexpr usize MODE_COUNT = 3;
    constexpr StaticArray<GustProbeMode, MODE_COUNT> MODES{
        GustProbeMode::Tick,
        GustProbeMode::RebasedSnapshot,
        GustProbeMode::FarClock,
    };
    for (const GustProbeMode mode : MODES)
    {
        GustDelayReport report;
        if (TryMeasureGustDelay(climate, mode, report) == false || IsGustDelayAsAuthored(report) == false)
        {
            return false;
        }
    }
    return true;
}

bool DoSnapshotsMatchTick(const WeatherSimulation& simulation, const Vector3d& positionWorld) noexcept
{
    constexpr float64 TOLERANCE_METRES_PER_SECOND = 0.02;
    constexpr usize ORIGIN_COUNT = 2;
    const StaticArray<Vector3d, ORIGIN_COUNT> origins{
        positionWorld,
        positionWorld + Vector3d{REBASE_METRES, 0, -REBASE_METRES},
    };
    WindSample sample;
    if (simulation.TrySampleWind(positionWorld, sample) != WeatherSimulationStatus::Success)
    {
        return false;
    }
    const Vector3d tickWind = ConvertWindVelocity(sample.Velocity);
    for (const Vector3d& origin : origins)
    {
        Vector3d presented;
        if (TrySampleSnapshot(simulation, origin, positionWorld, presented) == false)
        {
            return false;
        }
        const Vector3d difference = presented - tickWind;
        if ((foundation::math::Abs(difference.X) <= TOLERANCE_METRES_PER_SECOND &&
             foundation::math::Abs(difference.Y) <= TOLERANCE_METRES_PER_SECOND &&
             foundation::math::Abs(difference.Z) <= TOLERANCE_METRES_PER_SECOND) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::gameplay::weather::testing
