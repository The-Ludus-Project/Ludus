#include <ludus/gameplay/weather/rain.h>

#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::weather
{
bool IsValidRainShelter(const RainShelter& shelter) noexcept
{
    using foundation::math::IsFinite;
    return shelter.IsEnabled == false ||
           (IsFinite(shelter.MinimumXWorld) == true && IsFinite(shelter.MinimumZWorld) == true &&
            IsFinite(shelter.MaximumXWorld) == true && IsFinite(shelter.MaximumZWorld) == true &&
            IsFinite(shelter.RoofYWorld) == true && shelter.MinimumXWorld < shelter.MaximumXWorld &&
            shelter.MinimumZWorld < shelter.MaximumZWorld);
}

bool IsRainSheltered(const RainShelter& shelter, foundation::math::Vector3d positionWorld) noexcept
{
    return shelter.IsEnabled == true && positionWorld.Y < shelter.RoofYWorld &&
           positionWorld.X >= shelter.MinimumXWorld && positionWorld.X < shelter.MaximumXWorld &&
           positionWorld.Z >= shelter.MinimumZWorld && positionWorld.Z < shelter.MaximumZWorld;
}

WeatherSimulationStatus TrySampleRain(const WeatherSimulation& simulation,
                                      const RainShelter& shelter,
                                      foundation::math::Vector3d positionWorld,
                                      RainSample& outSample) noexcept
{
    if (IsValidRainShelter(shelter) == false)
    {
        return WeatherSimulationStatus::InvalidArgument;
    }
    WindSample wind;
    WeatherSample weather;
    WeatherSimulationStatus status = simulation.TrySampleWind(positionWorld, wind);
    if (status == WeatherSimulationStatus::Success)
    {
        status = simulation.TrySample(positionWorld.X, positionWorld.Z, weather);
    }
    if (status == WeatherSimulationStatus::Success)
    {
        const uint32 rate = static_cast<uint32>(weather.Channels.Get(weather_format::WeatherChannel::Precipitation));
        outSample =
        {
            .OutdoorRate = rate,
            .ExposedRate = IsRainSheltered(shelter, positionWorld) == true ? 0U : rate,
            .WindWorld = wind.Velocity,
        };
    }
    return status;
}

// Thanks to Colin Weick and Emily Zhou, "Simulating Tropical Weather in Far Cry 6", GDC 2022,
// https://www.gdcvault.com/play/1027725, for separating regional precipitation and retained surface film.
// Thanks to Square Enix, "How to Build a Fantasy World based on Reality", SIGGRAPH Asia 2017, Part I,
// Wet Materials, https://sa2017.siggraph.org/attendees/courses/session/14.htm, for the moving shelter case.
// The fixed-point rates here are Ludus policy. A moving receiver carries its own value across the boundary.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): stored value, rate, clock, duration
uint32 AdvanceWetness(uint32 wetness, uint32 exposedRate, uint32 ticksPerSecond, uint64 tickCount) noexcept
{
    // A thin film fills in one second at 25 mm/h and drains in eight seconds after interception or cessation.
    // Round the single-tick change up so a schedule seek and a sequence of individual steps agree exactly.
    constexpr uint64 FILL_RATE = uint64{25} * weather_format::PRECIPITATION_CODES_PER_MILLIMETRE_PER_HOUR;
    constexpr uint64 DRY_SECONDS = 8;
    LUDUS_ASSERT(wetness <= SATURATED_WETNESS && exposedRate <= weather_format::MAX_PRECIPITATION_CODE);
    LUDUS_ASSERT(ticksPerSecond >= weather_format::MIN_TICKS_PER_SECOND &&
                 ticksPerSecond <= weather_format::MAX_TICKS_PER_SECOND && tickCount <= MAX_WEATHER_START_TICK);
    const uint64 denominator = ticksPerSecond * (exposedRate == 0 ? DRY_SECONDS : FILL_RATE);
    const uint64 numerator = uint64{SATURATED_WETNESS} * (exposedRate == 0 ? 1U : exposedRate);
    const uint64 change = ((numerator + denominator - 1) / denominator) * tickCount;
    if (exposedRate == 0)
    {
        return change >= wetness ? 0U : wetness - static_cast<uint32>(change);
    }
    return change >= SATURATED_WETNESS - wetness ? SATURATED_WETNESS : wetness + static_cast<uint32>(change);
}
} // namespace ludus::gameplay::weather
