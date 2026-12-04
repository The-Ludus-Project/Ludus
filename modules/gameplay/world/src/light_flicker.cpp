#include <ludus/gameplay/world/light_flicker.h>

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::world
{
using namespace foundation;
namespace
{
constexpr uint32 LIGHT_FLICKER_DOMAIN = 0x464C4B52; // FLKR
constexpr uint32 SECONDS_PER_MINUTE = 60;
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;

uint32 GetEnvelopeMilliseconds(const LightFlicker& flicker) noexcept
{
    return flicker.FadeDownMilliseconds + flicker.HoldMilliseconds + flicker.RecoveryMilliseconds;
}
float64 GetWindowSeconds(const LightFlicker& flicker) noexcept
{
    return static_cast<float64>(SECONDS_PER_MINUTE) / flicker.DipsPerMinute;
}
} // namespace

bool IsLightFlickerValid(const LightFlicker& flicker) noexcept
{
    return flicker.MinimumPercent <= LightFlicker::MAX_PERCENT && flicker.DipsPerMinute >= 1 &&
           flicker.DipsPerMinute <= LightFlicker::MAX_DIPS_PER_MINUTE &&
           flicker.FadeDownMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS &&
           flicker.HoldMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS &&
           flicker.RecoveryMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS &&
           flicker.IrregularityPercent <= LightFlicker::MAX_PERCENT && flicker.Seed <= LightFlicker::MAX_SEED &&
           GetEnvelopeMilliseconds(flicker) * flicker.DipsPerMinute < SECONDS_PER_MINUTE * MILLISECONDS_PER_SECOND;
}

bool TryGetLightFlickerDip(const LightFlicker& flicker,
                           uint64 lightId,
                           uint32 windowIndex,
                           LightFlickerDip& outDip) noexcept
{
    if (flicker.IsEnabled == false || IsLightFlickerValid(flicker) == false || lightId == 0 ||
        GetEnvelopeMilliseconds(flicker) == 0)
    {
        return false;
    }
    math::RandomKey random;
    if (math::TryMakeRandomKey(flicker.Seed, LIGHT_FLICKER_DOMAIN, random) != math::MathStatus::Success)
    {
        return false;
    }
    const float64 windowSeconds = GetWindowSeconds(flicker);
    const float64 envelopeSeconds = static_cast<float64>(GetEnvelopeMilliseconds(flicker)) / MILLISECONDS_PER_SECOND;
    const float64 uniform = static_cast<float64>(math::SampleFloat01(random,
                                                                     {
                                                                         .Scope = lightId,
                                                                         .Event = windowIndex,
                                                                     }));
    const float64 irregularity = static_cast<float64>(flicker.IrregularityPercent) / LightFlicker::MAX_PERCENT;
    const float64 startSeconds =
        windowIndex * windowSeconds + (windowSeconds - envelopeSeconds) * (0.5 + irregularity * (uniform - 0.5));
    outDip =
    {
        .StartSeconds = startSeconds,
        .HoldStartSeconds = startSeconds + static_cast<float64>(flicker.FadeDownMilliseconds) / MILLISECONDS_PER_SECOND,
        .RecoveryStartSeconds =
            startSeconds +
            static_cast<float64>(flicker.FadeDownMilliseconds + flicker.HoldMilliseconds) / MILLISECONDS_PER_SECOND,
        .EndSeconds = startSeconds + envelopeSeconds,
    };
    return true;
}

float32 EvaluateLightFlicker(const LightFlicker& flicker, uint64 lightId, float64 simulationSeconds) noexcept
{
    if (flicker.IsEnabled == false || flicker.DipsPerMinute == 0 || math::IsFinite(simulationSeconds) == false ||
        simulationSeconds < 0)
    {
        return 1;
    }
    const float64 window = math::Floor(simulationSeconds / GetWindowSeconds(flicker));
    constexpr uint32 LAST_WINDOW = ~uint32{0};
    LightFlickerDip dip;
    if (window > LAST_WINDOW || TryGetLightFlickerDip(flicker, lightId, static_cast<uint32>(window), dip) == false ||
        simulationSeconds < dip.StartSeconds || simulationSeconds >= dip.EndSeconds)
    {
        return 1;
    }
    const float64 minimum = static_cast<float64>(flicker.MinimumPercent) / LightFlicker::MAX_PERCENT;
    if (simulationSeconds < dip.HoldStartSeconds)
    {
        return static_cast<float32>(1 - (1 - minimum) * (simulationSeconds - dip.StartSeconds) /
                                            (dip.HoldStartSeconds - dip.StartSeconds));
    }
    if (simulationSeconds < dip.RecoveryStartSeconds)
    {
        return static_cast<float32>(minimum);
    }
    return static_cast<float32>(1 - (1 - minimum) * (dip.EndSeconds - simulationSeconds) /
                                        (dip.EndSeconds - dip.RecoveryStartSeconds));
}
} // namespace ludus::gameplay::world
