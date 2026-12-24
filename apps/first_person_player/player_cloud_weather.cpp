#include "player_cloud_weather.h"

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
                               const weather::WeatherSimulation& simulation) noexcept
{
    *this = {};
    if (simulation.IsMounted() == false)
    {
        return false;
    }
    const rr::CloudLayerDescription& clouds = atmosphere.Clouds;
    if (atmosphere.IsEnabled == false || clouds.IsEnabled == false || clouds.Weather.IsEnabled == false)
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
    weather::GetCloudDeckSamplePosition(simulation.GetClimate(), mSampleXWorld, mSampleZWorld);
    mHasDeck = sampleDeck(simulation);
    return mHasDeck;
}

bool PlayerCloudWeather::AdvanceTick(const weather::WeatherSimulation& simulation) noexcept
{
    if (mHasDeck == false || simulation.IsMounted() == false)
    {
        return false;
    }
    const float64 tickSeconds = 1.0 / simulation.GetClimate().GetHeader().TicksPerSecond;
    mDisplacementXMetres += math::Dot(mCloudWindWorld, mAxisXWorld) * tickSeconds;
    mDisplacementZMetres += math::Dot(mCloudWindWorld, mAxisZWorld) * tickSeconds;
    return sampleDeck(simulation);
}

void PlayerCloudWeather::Apply(rr::AtmosphereDescription& inoutAtmosphere) const noexcept
{
    if (mHasDeck == false)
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

bool PlayerCloudWeather::sampleDeck(const weather::WeatherSimulation& simulation) noexcept
{
    weather::WeatherSample sample;
    if (simulation.TrySample(mSampleXWorld, mSampleZWorld, sample) != weather::WeatherSimulationStatus::Success)
    {
        return false;
    }
    const weather::WeatherConditions conditions = weather::ConvertWeatherChannels(sample.Channels);
    mDeck = weather::ResolveCloudDeck(conditions);
    mCloudWindWorld = conditions.CloudWindWorld;
    return true;
}
} // namespace ludus::first_person
