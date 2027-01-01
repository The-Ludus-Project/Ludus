#include "internal/world_environment_session.h"

#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_earth_time_field.h"
#include "internal/world_weather_start.h"
#include "internal/world_wind_preview.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/weather/rain.h>
#include <ludus/gameplay/world/celestial_transform.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace weather = gameplay::weather;
namespace format = content::weather_format;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr uint32 TICKS_PER_SECOND = content::scene_format::PLAYABLE_WORLD_TICKS_PER_SECOND;
constexpr float64 MILLIMETRES_PER_METRE = 1000.0;
constexpr float64 METRES_PER_KILOMETRE = 1000.0;
constexpr float64 PERCENT = 100.0;
constexpr int VALUE_DECIMALS = 2;
constexpr int FOG_DECIMALS = 5;

QString FormatNumber(float64 value, const char* unit, int decimals = VALUE_DECIMALS)
{
    return QStringLiteral("%1 %2").arg(value, 0, 'f', decimals).arg(QString::fromUtf8(unit)).trimmed();
}

QString FormatWind(const math::Vector3d& windWorld)
{
    return QStringLiteral("(%1, %2, %3) m/s")
        .arg(windWorld.X, 0, 'f', VALUE_DECIMALS)
        .arg(windWorld.Y, 0, 'f', VALUE_DECIMALS)
        .arg(windWorld.Z, 0, 'f', VALUE_DECIMALS);
}

/// Where a state's weather is read: the centre of its region, or the reference point for the shared cloud base.
struct ReadingPosition final
{
    float64 XWorld = 0;
    float64 ZWorld = 0;
    /// Clouds use the regional map, but visual rain still uses the shared reference point.
    bool HasRainSample = true;
};

ReadingPosition LocateReading(const weather::Climate& climate, uint32 regionId)
{
    ReadingPosition position;
    weather::GetCloudDeckSamplePosition(climate, position.XWorld, position.ZWorld);
    for (const format::WeatherRegionRecord& region : climate.GetRegions())
    {
        if (region.Id != regionId || regionId == weather::DEFAULT_WEATHER_REGION_ID)
        {
            continue;
        }
        const float64 minimumX = static_cast<float64>(region.BoundsWorld.MinimumX) / MILLIMETRES_PER_METRE;
        const float64 minimumZ = static_cast<float64>(region.BoundsWorld.MinimumZ) / MILLIMETRES_PER_METRE;
        const float64 maximumX = static_cast<float64>(region.BoundsWorld.MaximumX) / MILLIMETRES_PER_METRE;
        const float64 maximumZ = static_cast<float64>(region.BoundsWorld.MaximumZ) / MILLIMETRES_PER_METRE;
        position.HasRainSample = position.XWorld >= minimumX && position.XWorld <= maximumX &&
                                 position.ZWorld >= minimumZ && position.ZWorld <= maximumZ;
        position.XWorld = (minimumX + maximumX) / 2;
        position.ZWorld = (minimumZ + maximumZ) / 2;
    }
    return position;
}
} // namespace

bool WorldEnvironmentSession::TryOpen(const QJsonObject& world, const WorldEnvironmentState& state, QString& outError)
{
    first_person::PlayableRain rain;
    if (TryReadWorldRain(world.value(WORLD_RAIN), rain, outError) == false)
    {
        return false;
    }
    weather::WeatherSimulation simulation;
    QString climateProblem;
    if (world.contains(WORLD_CLIMATE) == true)
    {
        if (TryMountWorldWeather(world, state.Weather, simulation, outError) == false)
        {
            return false;
        }
        if (MakeClimateFingerprintText(simulation.GetClimate()) != state.ClimateFingerprint)
        {
            climateProblem = QStringLiteral("The climate changed after this state was saved, so cloud movement cannot "
                                            "be reconstructed. Update the state to use the current climate.");
        }
    }
    else if (state.ClimateFingerprint.isEmpty() == false)
    {
        climateProblem = QStringLiteral("The World no longer has the climate this state was saved with. Restore the "
                                        "climate in the Environment tab, or update the state.");
    }
    const QJsonObject observer = GetWorldEarthObserver(world);
    mDayLengthSeconds = observer.value(WORLD_DAY_NIGHT_CYCLE).toBool() == true
                            ? observer.value(WORLD_DAY_LENGTH)
                                  .toDouble(static_cast<float64>(content::scene_format::DEFAULT_PLAYABLE_DAY_SECONDS))
                            : 0;
    mState = state;
    mSimulation = foundation::Move(simulation);
    mRain = rain;
    mClimateProblem = foundation::Move(climateProblem);
    mTick = state.Weather.Tick;
    mIsOpen = true;
    return true;
}

void WorldEnvironmentSession::Close()
{
    *this = {};
}

float64 WorldEnvironmentSession::GetUtcDays() const noexcept
{
    if (mDayLengthSeconds <= 0)
    {
        return mState.UtcDays;
    }
    const float64 elapsedTicks = static_cast<float64>(mTick) - static_cast<float64>(mState.Weather.Tick);
    return math::Clamp(mState.UtcDays + elapsedTicks / static_cast<float64>(TICKS_PER_SECOND) / mDayLengthSeconds,
                       -gameplay::world::MAX_EARTH_CELESTIAL_DAYS,
                       gameplay::world::MAX_EARTH_CELESTIAL_DAYS);
}

void WorldEnvironmentSession::Advance(uint32 tickCount)
{
    foundation::StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events{};
    for (uint32 i = 0; i < tickCount && mTick < weather::MAX_WEATHER_START_TICK; ++i)
    {
        usize eventCount = 0;
        if (HasWeather() == true && mSimulation.TryAdvance(1, {events.GetData(), events.GetSize()}, eventCount) !=
                                        weather::WeatherSimulationStatus::Success)
        {
            return;
        }
        ++mTick;
    }
}

bool WorldEnvironmentSession::TryJumpTo(uint64 tick, QString& outError)
{
    if (tick > weather::MAX_WEATHER_START_TICK)
    {
        outError = QStringLiteral("Choose a tick up to %1.").arg(weather::MAX_WEATHER_START_TICK);
        return false;
    }
    if (HasWeather() == true)
    {
        weather::WeatherStart start = mState.Weather;
        start.Tick = tick;
        const weather::Climate climate = mSimulation.GetClimate();
        if (weather::WeatherSimulation::TryMountAt(climate, TICKS_PER_SECOND, 0, start, mSimulation) !=
            weather::WeatherSimulationStatus::Success)
        {
            outError = QStringLiteral("The weather cannot be simulated to tick %1. Choose an earlier tick.").arg(tick);
            return false;
        }
    }
    mTick = tick;
    return true;
}

bool WorldEnvironmentSession::TryReset(QString& outError)
{
    return TryJumpTo(mState.Weather.Tick, outError);
}

PreviewEnvironment WorldEnvironmentSession::MakeEnvironment() const
{
    PreviewEnvironment environment;
    if (mIsOpen == false)
    {
        return environment;
    }
    environment.HasCalendar = true;
    environment.UtcDays = GetUtcDays();
    if (HasWeather() == true && first_person::TrySamplePlayableClouds(mSimulation, environment.CloudDeck) == true)
    {
        environment.HasWeather = true;
        environment.Rain = first_person::MakePlayableRain(mRain, mSimulation);
        if (mClimateProblem.isEmpty() == true)
        {
            environment.CloudDisplacementWorld = mSimulation.GetCloudDisplacementWorld();
        }
        weather::WindSnapshot windSnapshot;
        if (mSimulation.TryCaptureWind({}, windSnapshot) == weather::WeatherSimulationStatus::Success)
        {
            constexpr uint64 DETAIL_CLOCK_WRAP_SECONDS = 1024;
            const uint64 wrappedTicks = mTick % (static_cast<uint64>(TICKS_PER_SECOND) * DETAIL_CLOCK_WRAP_SECONDS);
            const foundation::float32 timeSeconds =
                static_cast<foundation::float32>(wrappedTicks) / static_cast<foundation::float32>(TICKS_PER_SECOND);
            environment.FoliageWind = MakeFoliageWind(windSnapshot, timeSeconds);
        }
    }
    return environment;
}

WorldEnvironmentState WorldEnvironmentSession::MakeCurrentState() const
{
    WorldEnvironmentState state = mState;
    state.UtcDays = GetUtcDays();
    state.Weather.Tick = mTick;
    return state;
}

QList<EnvironmentChannel> WorldEnvironmentSession::DescribeChannels(const RenderScene& scene) const
{
    using Support = EnvironmentChannelSupport;
    QList<EnvironmentChannel> channels;
    if (mIsOpen == false)
    {
        return channels;
    }
    const bool hasEarthLight = scene.EarthLights.isEmpty() == false;
    channels.append(
    {
        .Name = QStringLiteral("Sun, Moon and sky"),
        .Value = WorldEarthTimeField::FormatDaysSinceEpoch(GetUtcDays()),
        .Support = hasEarthLight == true ? Support::Shown : Support::Unavailable,
        .Detail = hasEarthLight == false
                      ? QStringLiteral("Set a directional light to Dynamic Celestial → Earth Sun to follow the date.")
                  : mDayLengthSeconds > 0
                      ? QStringLiteral("Moves with the World's day–night cycle.")
                      : QStringLiteral("Stays at this time: the World's day–night cycle is off, as in Play."),
    });
    appendWeatherChannels(scene, channels);
    channels.append(
    {
        .Name = QStringLiteral("Wet surfaces"),
        .Value =
            FormatNumber(static_cast<float64>(mSimulation.GetState().Wetness) * PERCENT / weather::SATURATED_WETNESS,
                         "%"),
        .Support = HasWeather() == true ? Support::Shown : Support::Unavailable,
        .Detail = QStringLiteral(
            "Exposed film at the cloud sample. Use the default raster graph to see drying. Covered ground stays dry."),
    });
    channels.append(
    {
        .Name = QStringLiteral("Seasonal foliage"),
        .Support = Support::NotSimulated,
        .Detail = QStringLiteral("The date moves the Sun but does not change terrain or plants."),
    });
    if (scene.GiProbeReceiverIds.isEmpty() == false)
    {
        channels.append(
        {
            .Name = QStringLiteral("Baked indirect light"),
            .Support = Support::Unavailable,
            .Detail = QStringLiteral("The bake keeps the light of the World's saved start."),
        });
    }
    return channels;
}

void WorldEnvironmentSession::appendWeatherChannels(const RenderScene& scene,
                                                    QList<EnvironmentChannel>& inoutChannels) const
{
    using Support = EnvironmentChannelSupport;
    if (HasWeather() == false)
    {
        inoutChannels.append(
        {
            .Name = QStringLiteral("Weather"),
            .Support = Support::Unavailable,
            .Detail = QStringLiteral("The World has no climate. Add one in the Environment tab."),
        });
        return;
    }
    const ReadingPosition reading = LocateReading(mSimulation.GetClimate(), mState.Weather.RegionId);
    weather::WeatherSample sample;
    first_person::PlayableClouds clouds;
    if (mSimulation.TrySample(reading.XWorld, reading.ZWorld, sample) != weather::WeatherSimulationStatus::Success ||
        first_person::TrySamplePlayableClouds(mSimulation, clouds) == false)
    {
        inoutChannels.append(
        {
            .Name = QStringLiteral("Weather"),
            .Support = Support::Unavailable,
            .Detail = QStringLiteral("The climate cannot be read here. Check its domain in the Environment tab."),
        });
        return;
    }
    const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    const bool canDrawClouds = scene.Atmosphere.IsEnabled == true && scene.Atmosphere.Clouds.Weather.IsEnabled == true;
    const Support cloudSupport = canDrawClouds == true ? Support::Shown : Support::Unavailable;
    const QString cloudDetail =
        canDrawClouds == false ? QStringLiteral("Add an Atmosphere to the World to draw its clouds.")
        : clouds.Map.IsEnabled == true
            ? QStringLiteral("The viewport blends a 3 × 3 weather grid. Coverage here is the local reading. "
                             "The cloud base is shared across the World.")
            : QString();
    inoutChannels.append(
    {
        .Name = QStringLiteral("Clouds"),
        .Value = QStringLiteral("%1% cover, base %2 m")
                     .arg(conditions.CloudCoverage * PERCENT, 0, 'f', 0)
                     .arg(clouds.Deck.BaseAboveReferenceMetres, 0, 'f', 0),
        .Support = cloudSupport,
        .Detail = cloudDetail,
    });
    const bool hasMovement = mClimateProblem.isEmpty() == true;
    inoutChannels.append(
    {
        .Name = QStringLiteral("Cloud movement"),
        .Value = hasMovement == false
                     ? QString()
                     : FormatNumber(math::Length(mSimulation.GetCloudDisplacementWorld()) / METRES_PER_KILOMETRE, "km"),
        .Support = hasMovement == true ? cloudSupport : Support::Unavailable,
        .Detail = hasMovement == true ? cloudDetail : mClimateProblem,
    });
    const weather::PrecipitationRates rates = weather::ResolvePrecipitation(sample.Channels);
    const Support particleSupport =
        mRain.ParticleBudget > 0 && reading.HasRainSample == true ? Support::Shown : Support::SimulatedOnly;
    constexpr float64 RATE_SCALE = format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    inoutChannels.append(
    {
        .Name = QStringLiteral("Temperature"),
        .Value = FormatNumber(conditions.TemperatureCelsius, "°C"),
        .Support = Support::SimulatedOnly,
        .Detail = QStringLiteral("Sets cloud base, rain and snow fractions and snowmelt."),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Humidity"),
        .Value = FormatNumber(conditions.RelativeHumidity * PERCENT, "%", 0),
        .Support = Support::SimulatedOnly,
        .Detail = QStringLiteral("Sets the height of the cloud base."),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Rain"),
        .Value = FormatNumber(static_cast<float64>(rates.Rain) / RATE_SCALE, "mm/h"),
        .Support = particleSupport,
        .Detail = QStringLiteral(
                      "The default raster graph draws up to %1 drops and flakes together at the World reference rate.")
                      .arg(mRain.ParticleBudget),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Snowfall"),
        .Value = FormatNumber(static_cast<float64>(rates.Snow) / RATE_SCALE, "mm/h"),
        .Support = particleSupport,
        .Detail = QStringLiteral(
            "Water equivalent before shelter. Wind moves the flakes. The roof intercepts both rain and snow."),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Snow cover"),
        .Value = FormatNumber(static_cast<float64>(mSimulation.GetState().Snow) * PERCENT /
                                  weather::GetSnowCapacity(TICKS_PER_SECOND),
                              "%"),
        .Support = Support::Shown,
        .Detail = QStringLiteral("Exposed ground at the World reference point. One millimetre of retained water gives "
                                 "full cover. Snow melts above 1 °C."),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Fog"),
        .Value = FormatNumber(conditions.FogExtinctionPerMetre, "/m", FOG_DECIMALS),
        .Support = canDrawClouds == true && scene.Atmosphere.Fog.ShouldUseClimate == true ? Support::Shown
                                                                                          : Support::SimulatedOnly,
        .Detail = scene.Atmosphere.Fog.ShouldUseClimate == true
                      ? QStringLiteral("Engine Raster uses the climate reference sample for height fog.")
                      : QStringLiteral("Enable Climate fog on the Atmosphere to draw height fog in Engine Raster."),
    });
    inoutChannels.append(
    {
        .Name = QStringLiteral("Ground wind"),
        .Value = FormatWind(conditions.GroundWindWorld),
        .Support = Support::SimulatedOnly,
        .Detail = QStringLiteral("Plants and water do not respond to it in the viewport."),
    });
}
} // namespace ludus::editor
