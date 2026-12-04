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
} // namespace ludus::gameplay::world
