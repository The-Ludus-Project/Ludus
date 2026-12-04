#include <ludus/gameplay/world/light_flicker.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::gameplay::world
{
using namespace foundation;

TEST_CASE("An intermittent dip reserves its complete envelope in the window", "[world][light-flicker]")
{
    LightFlicker flicker;
    CHECK(EvaluateLightFlicker(flicker, 1, 0) == 1);
    flicker.IsEnabled = true;
    flicker.DipsPerMinute = 60;
    flicker.IrregularityPercent = 0;
    flicker.MinimumPercent = 0;
    flicker.FadeDownMilliseconds = 200;
    flicker.HoldMilliseconds = 100;
    flicker.RecoveryMilliseconds = 200;
    LightFlickerDip dip;
    REQUIRE(TryGetLightFlickerDip(flicker, 1, 0, dip) == true);
    CHECK(dip.StartSeconds == 0.25);
    CHECK(EvaluateLightFlicker(flicker, 1, 0.125) == 1);
    CHECK(EvaluateLightFlicker(flicker, 1, 0.35) == Catch::Approx(0.5));
    CHECK(EvaluateLightFlicker(flicker, 1, 0.5) == 0);
    CHECK(EvaluateLightFlicker(flicker, 1, 0.65) == Catch::Approx(0.5));
    CHECK(EvaluateLightFlicker(flicker, 1, 0.75) == 1);

    flicker.IrregularityPercent = 100;
    LightFlickerDip previous;
    for (uint32 window = 0; window < 100; ++window)
    {
        REQUIRE(TryGetLightFlickerDip(flicker, 1, window, dip) == true);
        CHECK(dip.StartSeconds >= window);
        CHECK(dip.StartSeconds >= previous.EndSeconds);
        CHECK(dip.EndSeconds <= window + 1);
        previous = dip;
    }
    LightFlickerDip other;
    REQUIRE(TryGetLightFlickerDip(flicker, 2, 99, other) == true);
    CHECK(other.StartSeconds != dip.StartSeconds);
    ++flicker.Seed;
    REQUIRE(TryGetLightFlickerDip(flicker, 1, 99, other) == true);
    CHECK(other.StartSeconds != dip.StartSeconds);

    flicker.FadeDownMilliseconds = 500;
    flicker.RecoveryMilliseconds = 500;
    CHECK(IsLightFlickerValid(flicker) == false);
    CHECK(TryGetLightFlickerDip(flicker, 1, 0, dip) == false);
    CHECK(dip.EndSeconds == previous.EndSeconds);
    CHECK(EvaluateLightFlicker(flicker, 1, 0.5) == 1);
}

TEST_CASE("Flicker replay agrees across frame cadences, seeks and retries", "[world][light-flicker]")
{
    LightFlicker flicker;
    flicker.IsEnabled = true;
    constexpr uint64 FLICKERING_LIGHT = 42;
    constexpr usize FRAMES_PER_SECOND = 30;
    constexpr usize SECONDS = 20;
    constexpr usize FRAME_COUNT = FRAMES_PER_SECOND * SECONDS;
    constexpr usize CADENCE_RATIO = 4;
    StaticArray<float32, FRAME_COUNT> samples;
    bool hasDip = false;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        const float64 seconds = static_cast<float64>(frame) / FRAMES_PER_SECOND;
        samples[frame] = EvaluateLightFlicker(flicker, FLICKERING_LIGHT, seconds);
        hasDip = hasDip == true || samples[frame] < 1;
        CHECK(EvaluateLightFlicker({}, 1, seconds) == 1);
    }
    REQUIRE(hasDip == true);
    for (usize frame = 0; frame < FRAME_COUNT * CADENCE_RATIO; ++frame)
    {
        const float64 seconds = static_cast<float64>(frame) / (FRAMES_PER_SECOND * CADENCE_RATIO);
        const float32 sample = EvaluateLightFlicker(flicker, FLICKERING_LIGHT, seconds);
        if (frame % CADENCE_RATIO == 0)
        {
            CHECK(sample == samples[frame / CADENCE_RATIO]);
        }
    }
    for (usize frame = FRAME_COUNT; frame > 0; --frame)
    {
        const float64 seconds = static_cast<float64>(frame - 1) / FRAMES_PER_SECOND;
        CHECK(EvaluateLightFlicker(flicker, FLICKERING_LIGHT, seconds) == samples[frame - 1]);
        CHECK(EvaluateLightFlicker(flicker, FLICKERING_LIGHT, seconds) == samples[frame - 1]);
    }
}
TEST_CASE("Weighted dips select authored envelopes and replay without a stream", "[world][light-flicker]")
{
    LightFlicker flicker;
    flicker.IsEnabled = true;
    flicker.HasWeightedDips = true;
    flicker.DipsPerMinute = 60;
    flicker.Variants[0] = {75, 65, 80, 100, 120};
    flicker.Variants[1] = {25, 0, 0, 200, 250};
    flicker.Variants[2] = {0, 30, 500, 500, 500};
    REQUIRE(IsLightFlickerValid(flicker) == true);
    constexpr uint64 LIGHT = 42;
    constexpr uint32 WINDOW_COUNT = 1024;
    uint32 cutoutCount = 0;
    for (uint32 window = WINDOW_COUNT; window != 0; --window)
    {
        LightFlickerDip dip;
        REQUIRE(TryGetLightFlickerDip(flicker, LIGHT, window, dip) == true);
        CHECK(dip.StartSeconds >= window);
        CHECK(dip.EndSeconds <= window + 1);
        const float64 holdMiddle = (dip.HoldStartSeconds + dip.RecoveryStartSeconds) * 0.5;
        const float32 sampled = EvaluateLightFlicker(flicker, LIGHT, holdMiddle);
        CHECK(sampled == Catch::Approx(static_cast<float64>(dip.MinimumPercent) / LightFlicker::MAX_PERCENT));
        CHECK(EvaluateLightFlicker(flicker, LIGHT, dip.EndSeconds) == 1);
        CHECK(EvaluateLightFlicker(flicker, LIGHT, holdMiddle) == sampled);
        if (dip.MinimumPercent == flicker.Variants[1].MinimumPercent)
        {
            CHECK(dip.EndSeconds - dip.StartSeconds == Catch::Approx(0.45));
            ++cutoutCount;
        }
        else
        {
            CHECK(dip.MinimumPercent == flicker.Variants[0].MinimumPercent);
            CHECK(dip.EndSeconds - dip.StartSeconds == Catch::Approx(0.30));
        }
    }
    CHECK(cutoutCount > WINDOW_COUNT / 5);
    CHECK(cutoutCount < WINDOW_COUNT / 3);

    flicker.Variants[2].Weight = 1;
    CHECK(IsLightFlickerValid(flicker) == false);
    flicker.Variants[2].Weight = 0;
    flicker.Variants[0].Weight = 0;
    flicker.Variants[1].Weight = 0;
    CHECK(IsLightFlickerValid(flicker) == false);

    flicker.Variants[0] = { .Weight = 1 };
    REQUIRE(IsLightFlickerValid(flicker) == true);
    LightFlickerDip dip{ .StartSeconds = 42 };
    CHECK(TryGetLightFlickerDip(flicker, LIGHT, 4, dip) == false);
    CHECK(dip.StartSeconds == 42);
    CHECK(EvaluateLightFlicker(flicker, LIGHT, 4.5) == 1);
}
TEST_CASE("Random intensity holds chance-selected brightness for each absolute sample", "[world][light-flicker]")
{
    LightFlicker flicker;
    flicker.IsEnabled = true;
    flicker.HasIntensityDistribution = true;
    flicker.DipsPerMinute = 0;
    flicker.IntensityOutcomes[0] = { .IntensityPercent = 0, .ChancePercent = 25 };
    flicker.IntensityOutcomes[1] = { .IntensityPercent = 50, .ChancePercent = 25 };
    flicker.IntensityOutcomes[2] = { .IntensityPercent = 100, .ChancePercent = 0 };
    REQUIRE(IsLightFlickerValid(flicker) == true);
    constexpr uint64 LIGHT = 42;
    constexpr uint32 COUNT = 1000;
    uint32 cutouts = 0;
    uint32 halfIntensity = 0;
    for (uint32 index = COUNT; index != 0; --index)
    {
        const float64 start = static_cast<float64>(index) / LightFlicker::INTENSITY_SAMPLES_PER_SECOND;
        const float32 first = EvaluateLightFlicker(flicker, LIGHT, start + 0.02);
        CHECK(EvaluateLightFlicker(flicker, LIGHT, start + 0.09) == first);
        CHECK(EvaluateLightFlicker(flicker, LIGHT, start + 0.02) == first);
        if (first == 0)
        {
            ++cutouts;
        }
        else if (first == 0.5F)
        {
            ++halfIntensity;
        }
        else
        {
            CHECK(first == 1);
        }
    }
    CHECK(cutouts > 180);
    CHECK(cutouts < 320);
    CHECK(halfIntensity > 180);
    CHECK(halfIntensity < 320);
    LightFlickerDip dip{ .StartSeconds = 42 };
    CHECK(TryGetLightFlickerDip(flicker, LIGHT, 0, dip) == false);
    CHECK(dip.StartSeconds == 42);
    flicker.IntensityOutcomes[0].ChancePercent = 100;
    CHECK(IsLightFlickerValid(flicker) == false);
    CHECK(EvaluateLightFlicker(flicker, LIGHT, 0) == 1);
    flicker.IntensityOutcomes[1].ChancePercent = 0;
    REQUIRE(IsLightFlickerValid(flicker) == true);
    CHECK(EvaluateLightFlicker(flicker, LIGHT, 0) == 0);
    flicker.IntensityOutcomes[0].ChancePercent = 0;
    REQUIRE(IsLightFlickerValid(flicker) == true);
    CHECK(EvaluateLightFlicker(flicker, LIGHT, 0) == 1);
}
} // namespace ludus::gameplay::world
