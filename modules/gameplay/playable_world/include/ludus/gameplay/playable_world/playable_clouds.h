#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/weather/cloud_deck.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

namespace ludus::first_person
{
/// One immutable tick of cloud geometry and regional weather shared by the World viewport and Play.
struct PlayableClouds final
{
    /// Temperature and humidity set the shared base. The reference cloud type sets the thickness.
    gameplay::weather::CloudDeck Deck{};
    /// Regional coverage, type and density. A uniform climate uses the deck alone.
    graphics::renderer::CloudWeatherMap Map{};

    /// Ground extinction in inverse metres at the climate reference position.
    foundation::float32 FogExtinctionPerMetre = 0;
    /// E-folding height in metres, zero for an absent profile.
    foundation::float32 FogScaleHeightMetres = 0;

    /// Compare the resolved samples, independently of the wind integral.
    [[nodiscard]] friend constexpr bool operator==(const PlayableClouds&, const PlayableClouds&) noexcept = default;
};

/// Sample the mounted climate at its current tick, including overrides. No allocations or simulation advances.
/// @param simulation Mounted simulation held fixed for the call.
/// @param outClouds Replaced only when all samples succeed.
/// @return False for an unmounted climate or a failed sample.
[[nodiscard]] bool TrySamplePlayableClouds(const gameplay::weather::WeatherSimulation& simulation,
                                           PlayableClouds& outClouds) noexcept;

/// Apply a resolved tick to an enabled weather layer, projecting wind onto its frame.
/// @param clouds Owned samples from TrySamplePlayableClouds.
/// @param displacementWorld Accumulated cloud travel in World metres at the same tick.
/// @param inoutAtmosphere Preserves the anchor, optical material, lighting and unrelated sky inputs.
/// @return False without modifying the atmosphere if its layer frame is degenerate.
[[nodiscard]] bool TryApplyPlayableClouds(const PlayableClouds& clouds,
                                          foundation::math::Vector3d displacementWorld,
                                          graphics::renderer::AtmosphereDescription& inoutAtmosphere) noexcept;
} // namespace ludus::first_person
