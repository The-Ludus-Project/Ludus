#pragma once

#include "playable_snapshot.h"
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::first_person
{
struct PlayerScene final
{
    foundation::Array<graphics::renderer::RenderGraphMesh> Meshes;
    foundation::Array<graphics::renderer::RenderGraphItem> Items;
    foundation::Array<graphics::renderer::SceneShaderMaterial> Materials;
    foundation::Array<graphics::renderer::DirectLight> Lights;
    foundation::Array<foundation::uint32> MaterialBindings;
    graphics::renderer::SceneShaderInputs Inputs;
    bool HasProceduralWater = false;
    struct LightFlickerBinding final
    {
        foundation::usize LightIndex = 0;
        gameplay::world::LightFlicker Settings;
    };
    foundation::Array<LightFlickerBinding> LightFlickers;
    /// Sample the World clock at presentation. Returns true if a raster intensity changed.
    [[nodiscard]] bool SampleLightFlicker(foundation::float64 simulationSeconds) noexcept;
    // Geometry and texture bytes borrow the immutable decoded snapshot.
    [[nodiscard]] bool Build(const PlayableSnapshot& snapshot) noexcept;
};

[[nodiscard]] gameplay::traversal::WalkingController::StartStatus
StartWalking(const PlayableSnapshot& snapshot,
             const PlayerSpawn& spawn,
             gameplay::traversal::WalkingController& outController) noexcept;
} // namespace ludus::first_person
