#include <ludus/gameplay/world/light_flicker.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::world
{
using namespace foundation;
namespace
{
constexpr uint32 LIGHT_FLICKER_DOMAIN = 0x464C4B52; // FLKR
constexpr uint32 SECONDS_PER_MINUTE = 60;
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;
constexpr uint16 VARIANT_RANDOM_DIMENSION = 1;
constexpr uint16 INTENSITY_RANDOM_DIMENSION = 2;
constexpr uint32 LAST_WINDOW = ~uint32{0};

LightFlickerVariant MakeSingleDip(const LightFlicker& flicker) noexcept
{
    return
    {
        .Weight = 1,
        .MinimumPercent = flicker.MinimumPercent,
        .FadeDownMilliseconds = flicker.FadeDownMilliseconds,
        .HoldMilliseconds = flicker.HoldMilliseconds,
        .RecoveryMilliseconds = flicker.RecoveryMilliseconds,
    };
}

uint32 GetEnvelopeMilliseconds(const LightFlickerVariant& variant) noexcept
{
    return variant.FadeDownMilliseconds + variant.HoldMilliseconds + variant.RecoveryMilliseconds;
}

bool IsEnvelopeInRange(const LightFlickerVariant& variant) noexcept
{
    return variant.MinimumPercent <= LightFlicker::MAX_PERCENT &&
           variant.FadeDownMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS &&
           variant.HoldMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS &&
           variant.RecoveryMilliseconds <= LightFlicker::MAX_SEGMENT_MILLISECONDS;
}

bool DoesEnvelopeFitWindow(const LightFlickerVariant& variant, uint32 dipsPerMinute) noexcept
{
    return GetEnvelopeMilliseconds(variant) * dipsPerMinute < SECONDS_PER_MINUTE * MILLISECONDS_PER_SECOND;
}

float64 GetWindowSeconds(const LightFlicker& flicker) noexcept
{
    return static_cast<float64>(SECONDS_PER_MINUTE) / flicker.DipsPerMinute;
}

bool TrySelectDip(const LightFlicker& flicker,
                  math::RandomKey random,
                  math::RandomAddress address,
                  LightFlickerVariant& outVariant) noexcept
{
    if (flicker.HasWeightedDips == false)
    {
        outVariant = MakeSingleDip(flicker);
        return true;
    }
    core::StaticArray<uint32, LightFlicker::VARIANT_COUNT> weights{};
    for (usize index = 0; index < weights.GetSize(); ++index)
    {
        weights[index] = flicker.Variants[index].Weight;
    }
    address.Dimension = VARIANT_RANDOM_DIMENSION;
    uint32 totalWeight = 0;
    uint32 ticket = 0;
    usize selected = 0;
    if (math::TryGetWeightTotal(weights.AsView(), totalWeight) != math::MathStatus::Success ||
        math::TrySampleBounded(random, address, totalWeight, ticket) != math::MathStatus::Success ||
        math::TrySelectWeightedIndex(weights.AsView(), ticket, selected) != math::MathStatus::Success)
    {
        return false;
    }
    outVariant = flicker.Variants[selected];
    return true;
}

float32 SampleIntensityDistribution(uint64 lightId, const LightFlicker& flicker, float64 simulationSeconds) noexcept
{
    const float64 sample = math::Floor(simulationSeconds * LightFlicker::INTENSITY_SAMPLES_PER_SECOND);
    math::RandomKey random;
    if (lightId == 0 || sample > LAST_WINDOW || IsLightFlickerValid(flicker) == false ||
        math::TryMakeRandomKey(flicker.Seed, LIGHT_FLICKER_DOMAIN, random) != math::MathStatus::Success)
    {
        return 1;
    }
    const math::RandomAddress address
    {
        .Scope = lightId,
        .Event = static_cast<uint32>(sample),
        .Dimension = INTENSITY_RANDOM_DIMENSION,
    };
    uint32 ticket = 0;
    if (math::TrySampleBounded(random, address, LightFlicker::MAX_PERCENT, ticket) != math::MathStatus::Success)
    {
        return 1;
    }
    constexpr usize WEIGHT_COUNT = LightFlicker::INTENSITY_OUTCOME_COUNT + 1;
    core::StaticArray<uint32, WEIGHT_COUNT> weights{};
    uint32 remainder = LightFlicker::MAX_PERCENT;
    for (usize index = 0; index < flicker.IntensityOutcomes.GetSize(); ++index)
    {
        const uint32 chance = flicker.IntensityOutcomes[index].ChancePercent;
        weights[index] = chance;
        remainder -= chance;
    }
    weights.GetLast() = remainder;
    usize selected = 0;
    if (math::TrySelectWeightedIndex(weights.AsView(), ticket, selected) != math::MathStatus::Success ||
        selected == flicker.IntensityOutcomes.GetSize())
    {
        return 1;
    }
    return static_cast<float32>(flicker.IntensityOutcomes[selected].IntensityPercent) / LightFlicker::MAX_PERCENT;
}
} // namespace

bool IsLightFlickerValid(const LightFlicker& flicker) noexcept
{
    if (flicker.Seed > LightFlicker::MAX_SEED)
    {
        return false;
    }
    if (flicker.HasIntensityDistribution == true)
    {
        if (flicker.HasWeightedDips == true)
        {
            return false;
        }
        uint32 totalChance = 0;
        for (const LightFlickerIntensityOutcome& outcome : flicker.IntensityOutcomes)
        {
            if (outcome.ChancePercent > LightFlicker::MAX_PERCENT ||
                outcome.IntensityPercent > LightFlicker::MAX_PERCENT)
            {
                return false;
            }
            totalChance += outcome.ChancePercent;
        }
        return totalChance <= LightFlicker::MAX_PERCENT;
    }
    const LightFlickerVariant single = MakeSingleDip(flicker);
    if (flicker.DipsPerMinute == 0 || flicker.DipsPerMinute > LightFlicker::MAX_DIPS_PER_MINUTE ||
        flicker.IrregularityPercent > LightFlicker::MAX_PERCENT || IsEnvelopeInRange(single) == false)
    {
        return false;
    }
    if (flicker.HasWeightedDips == false)
    {
        return DoesEnvelopeFitWindow(single, flicker.DipsPerMinute);
    }
    uint32 totalWeight = 0;
    for (const LightFlickerVariant& variant : flicker.Variants)
    {
        if (variant.Weight > LightFlicker::MAX_VARIANT_WEIGHT || IsEnvelopeInRange(variant) == false ||
            (variant.Weight != 0 && DoesEnvelopeFitWindow(variant, flicker.DipsPerMinute) == false))
        {
            return false;
        }
        totalWeight += variant.Weight;
    }
    return totalWeight != 0;
}

bool TryGetLightFlickerDip(const LightFlicker& flicker,
                           uint64 lightId,
                           uint32 windowIndex,
                           LightFlickerDip& outDip) noexcept
{
    if (flicker.IsEnabled == false || flicker.HasIntensityDistribution == true ||
        IsLightFlickerValid(flicker) == false || lightId == 0)
    {
        return false;
    }
    math::RandomKey random;
    if (math::TryMakeRandomKey(flicker.Seed, LIGHT_FLICKER_DOMAIN, random) != math::MathStatus::Success)
    {
        return false;
    }
    const math::RandomAddress address{ .Scope = lightId, .Event = windowIndex };
    LightFlickerVariant variant;
    if (TrySelectDip(flicker, random, address, variant) == false || GetEnvelopeMilliseconds(variant) == 0)
    {
        return false;
    }
    const float64 windowSeconds = GetWindowSeconds(flicker);
    const float64 envelopeSeconds = static_cast<float64>(GetEnvelopeMilliseconds(variant)) / MILLISECONDS_PER_SECOND;
    const float64 uniform = static_cast<float64>(math::SampleFloat01(random, address));
    const float64 irregularity = static_cast<float64>(flicker.IrregularityPercent) / LightFlicker::MAX_PERCENT;
    const float64 startSeconds =
        windowIndex * windowSeconds + (windowSeconds - envelopeSeconds) * (0.5 + irregularity * (uniform - 0.5));
    outDip =
    {
        .StartSeconds = startSeconds,
        .HoldStartSeconds = startSeconds + static_cast<float64>(variant.FadeDownMilliseconds) / MILLISECONDS_PER_SECOND,
        .RecoveryStartSeconds =
            startSeconds +
            static_cast<float64>(variant.FadeDownMilliseconds + variant.HoldMilliseconds) / MILLISECONDS_PER_SECOND,
        .EndSeconds = startSeconds + envelopeSeconds,
        .MinimumPercent = variant.MinimumPercent,
    };
    return true;
}

float32 EvaluateLightFlicker(const LightFlicker& flicker, uint64 lightId, float64 simulationSeconds) noexcept
{
    if (flicker.IsEnabled == false || math::IsFinite(simulationSeconds) == false || simulationSeconds < 0)
    {
        return 1;
    }
    if (flicker.HasIntensityDistribution == true)
    {
        return SampleIntensityDistribution(lightId, flicker, simulationSeconds);
    }
    if (flicker.DipsPerMinute == 0)
    {
        return 1;
    }
    const float64 window = math::Floor(simulationSeconds / GetWindowSeconds(flicker));
    LightFlickerDip dip;
    if (window > LAST_WINDOW || TryGetLightFlickerDip(flicker, lightId, static_cast<uint32>(window), dip) == false ||
        simulationSeconds < dip.StartSeconds || simulationSeconds >= dip.EndSeconds)
    {
        return 1;
    }
    const float64 minimum = static_cast<float64>(dip.MinimumPercent) / LightFlicker::MAX_PERCENT;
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
