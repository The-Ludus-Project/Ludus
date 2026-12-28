#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

#include <cmath>

namespace ludus::testing
{
// The central ray through the saved window reaches a seven metre chord before the receiver.
// Keep the World geometry, replacing just the medium and its illumination for the step control.
LUDUS_INLINE void SetFogPartition(graphics::renderer::AtmosphereDescription& inoutSky,
                                  foundation::float32 extinction,
                                  foundation::float32 stride) noexcept
{
    constexpr foundation::float32 ILLUMINANCE = 8;
    constexpr foundation::float32 ALBEDO = 0.8F;
    constexpr foundation::float32 HALF_LENGTH = 3.5F;
    inoutSky.DirectionToSunWorld = {0, 1, 0};
    inoutSky.SolarIlluminance = {ILLUMINANCE, ILLUMINANCE, ILLUMINANCE};
    inoutSky.Fog =
    {
        .LocalExtinctionPerMetre = extinction,
        .Albedo = ALBEDO,
        .Volume = {{0, 2, -HALF_LENGTH}, {2, 1, HALF_LENGTH}},
    };
    inoutSky.Fog.MinimumLocalStepMetres = stride;
}
// Keep the saved receiver and window in both replays. Only the atmosphere and camera vary.
struct FogProbe
{
    foundation::float32 EyeX = 0;
    foundation::int32 EyeZ = 0;
    foundation::float32 Sine = 0;
    foundation::float32 EdgeX = 0;
    foundation::float32 Extinction = 0;
    bool IsClipped = false;
    bool IsHorizon = false;

    void Apply(graphics::renderer::AtmosphereDescription& inoutSky) const noexcept
    {
        constexpr foundation::float32 RECEIVER_Z = -12.9F;
        constexpr foundation::float32 VOLUME_Z = -8;
        constexpr foundation::float32 SUN_SINE = 0.05F;
        constexpr foundation::float32 HALF_LENGTH = 4;
        constexpr foundation::float32 ALBEDO = 0.8F;
        inoutSky.Fog = {};
        inoutSky.Fog.LocalExtinctionPerMetre = Extinction;
        if (IsHorizon == true)
        {
            inoutSky.DirectionToSunWorld = {std::sqrt(1 - SUN_SINE * SUN_SINE), SUN_SINE, 0};
            inoutSky.SolarIlluminance = {2, 2, 2};
            inoutSky.Fog.Albedo = ALBEDO;
            inoutSky.Fog.Volume = {{EyeX, 2, static_cast<foundation::float32>(EyeZ) - HALF_LENGTH},
                                   {2, 1, HALF_LENGTH}};
        }
        else
        {
            inoutSky.Fog.Albedo = 0;
            inoutSky.Fog.Volume = {{EdgeX + 1, 2, IsClipped == true ? RECEIVER_Z : VOLUME_Z}, {1, 1, 2}};
        }
    }
};

template <typename Capture>
bool CheckFogProbes(const Capture& capture)
{
    using namespace foundation;
    constexpr float32 OFFSET = 0.02F;
    constexpr float32 EDGE = 2 * OFFSET;
    constexpr float32 HALF_EXTINCTION = 0.25F;
    constexpr float32 HORIZON_EXTINCTION = 0.15F;
    constexpr int32 DISTANT_Z = 487;
    constexpr float32 SKY_X = 12;
    constexpr float32 SINE = 0.002F;
    for (const float32 x : {-OFFSET, OFFSET})
    {
        for (const bool isClipped : {false, true})
        {
            for (const float32 edge : {-EDGE, 0.0F, EDGE})
            {
                if (capture(FogProbe{ .EyeX = x, .EdgeX = edge, .Extinction = 0.5F, .IsClipped = isClipped }) == false)
                {
                    return false;
                }
            }
        }
        if (capture(FogProbe{ .EyeX = x, .EdgeX = -EDGE, .Extinction = HALF_EXTINCTION }) == false)
        {
            return false;
        }
    }
    for (const float32 sine : {-SINE, 0.0F, SINE})
    {
        for (const float32 x : {0.0F, SKY_X})
        {
            if (capture(FogProbe
            {
                .EyeX = x,
                .EyeZ = DISTANT_Z,
                .Sine = sine,
                .Extinction = HORIZON_EXTINCTION,
                .IsHorizon = true,
            }) == false)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::testing
