#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/parsing/json.hpp>
#include <ludus/gameplay/weather/rain.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/rain.hpp>

namespace ludus::first_person
{
/// Authored rain receivers shared by the World preview, Play and installed consumers.
struct PlayableRain final
{
    /// Statically sheltered ground under one rectangular overhang. Disabled for open terrain.
    gameplay::weather::RainShelter Shelter{};
    /// Ground plane in World metres for the wind sample and visual impacts.
    foundation::float32 GroundYWorld = 0;
    /// Fractional albedo response, one for porous ground and zero for hard ground.
    foundation::float32 Porosity = 1;
    /// Maximum drop candidates per view. Zero disables particles only.
    foundation::uint32 ParticleBudget = graphics::renderer::MAX_RAIN_PARTICLES;
    /// Compare the discrete height field with exact interception on the same route.
    bool ShouldSampleHeightMap = false;
};

/// Read the optional World rain object. A missing member selects the open-ground defaults.
/// Invalid fields, heights, footprints, fractions and budgets return false without changing outRain.
[[nodiscard]] bool TryReadPlayableRain(foundation::parsing::JsonValue value, PlayableRain& outRain) noexcept;

/// Resolve the current tick at the same climate position as the cloud deck. A missing simulation returns dry
/// conditions. Call once per presented weather tick, independent of the camera and number of views.
/// @param settings Validated World rain settings.
/// @param simulation Mounted World weather or an empty simulation.
[[nodiscard]] graphics::renderer::RainDescription
MakePlayableRain(const PlayableRain& settings, const gameplay::weather::WeatherSimulation& simulation) noexcept;
} // namespace ludus::first_person
