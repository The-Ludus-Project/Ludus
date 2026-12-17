#include "player_cloud_weather.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace weather = gameplay::weather;
namespace rr = graphics::renderer;

math::Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
} // namespace

bool PlayerCloudWeather::Start(const rr::AtmosphereDescription& atmosphere,
                               weather::WeatherSimulation& inoutWeather) noexcept
{
    *this = {};
    const rr::CloudLayerDescription& clouds = atmosphere.Clouds;
    if (atmosphere.IsEnabled == false || clouds.IsEnabled == false || clouds.Weather.IsEnabled == false ||
        inoutWeather.IsMounted() == false)
    {
        return false;
    }
    // The renderer's layer frame (TryPackCloudLayer): +X is the cloud axis made perpendicular to up, +Z is X x up.
    math::Vector3 upWorld;
    math::Vector3 axisXWorld;
    if (math::TryNormalize(atmosphere.SurfaceUpWorld, upWorld) != math::MathStatus::Success ||
        math::TryNormalize(clouds.AxisXWorld - upWorld * math::Dot(clouds.AxisXWorld, upWorld), axisXWorld) !=
            math::MathStatus::Success)
    {
        return false;
    }
    mAxisXWorld = ToDouble(axisXWorld);
    mAxisZWorld = ToDouble(math::Cross(axisXWorld, upWorld));
    weather::GetCloudDeckSamplePosition(inoutWeather.GetClimate(), mSampleXWorld, mSampleZWorld);
    mWeatherOrNull = &inoutWeather;
    if (sampleDeck() == false)
    {
        *this = {};
        return false;
    }
    return true;
}

bool PlayerCloudWeather::Advance(float64 elapsedSeconds) noexcept
{
    if (mWeatherOrNull == nullptr || math::IsFinite(elapsedSeconds) == false || elapsedSeconds < 0)
    {
        return false;
    }
    const float64 ticksPerSecond = mWeatherOrNull->GetClimate().GetHeader().TicksPerSecond;
    const float64 tickSeconds = 1 / ticksPerSecond;
    // Count in ticks, not seconds: value - Floor(value) is exact, whereas subtracting ticks * tickSeconds from a
    // seconds total can leave a tiny negative remainder (a fused multiply-add) and drop a tick later.
    mPendingTicks += elapsedSeconds * ticksPerSecond;
    float64 ticks = math::Floor(mPendingTicks);
    mPendingTicks -= ticks;
    constexpr float64 MAX_TICKS = MAX_TICKS_PER_ADVANCE;
    if (ticks > MAX_TICKS)
    {
        ticks = MAX_TICKS;
        mPendingTicks = 0;
    }
    StaticArray<weather::WeatherEvent, weather::MAX_WEATHER_EVENTS_PER_TICK> events;
    for (uint32 tick = 0; tick < static_cast<uint32>(ticks); ++tick)
    {
        // The wind of the tick being left carries the map across it.
        mDisplacementXMetres += math::Dot(mCloudWindWorld, mAxisXWorld) * tickSeconds;
        mDisplacementZMetres += math::Dot(mCloudWindWorld, mAxisZWorld) * tickSeconds;
        usize eventCount = 0;
        if (mWeatherOrNull->TryAdvance(1, {events.GetData(), events.GetSize()}, eventCount) !=
                weather::WeatherSimulationStatus::Success ||
            sampleDeck() == false)
        {
            return false;
        }
    }
    return true;
}

void PlayerCloudWeather::Apply(rr::AtmosphereDescription& inoutAtmosphere) const noexcept
{
    if (mWeatherOrNull == nullptr)
    {
        return;
    }
    rr::CloudLayerDescription& clouds = inoutAtmosphere.Clouds;
    clouds.BaseHeightMetres =
        static_cast<float32>(weather::ComputeCloudBaseAboveAnchorMetres(inoutAtmosphere.SurfaceAnchorWorld,
                                                                        inoutAtmosphere.SurfaceUpWorld,
                                                                        mDeck));
    clouds.ThicknessMetres = static_cast<float32>(mDeck.ThicknessMetres);
    clouds.Density = static_cast<float32>(mDeck.DensityScale);
    clouds.ExtinctionPerMetre = static_cast<float32>(mDeck.ExtinctionPerMetre);
    clouds.Weather.Coverage = static_cast<float32>(mDeck.Coverage);
    clouds.Weather.Type = static_cast<float32>(mDeck.Type);
    clouds.Weather.DisplacementXMetres = mDisplacementXMetres;
    clouds.Weather.DisplacementZMetres = mDisplacementZMetres;
}

bool PlayerCloudWeather::sampleDeck() noexcept
{
    weather::WeatherSample sample;
    if (mWeatherOrNull->TrySample(mSampleXWorld, mSampleZWorld, sample) != weather::WeatherSimulationStatus::Success)
    {
        return false;
    }
    const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    mDeck = weather::ResolveCloudDeck(conditions);
    mCloudWindWorld = conditions.CloudWindWorld;
    return true;
}
} // namespace ludus::first_person
