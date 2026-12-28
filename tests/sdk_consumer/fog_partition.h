#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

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
} // namespace ludus::testing
