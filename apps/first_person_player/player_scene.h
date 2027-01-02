#pragma once

#include <ludus/foundation/base/compiler.h>

#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "../cooked_scene/cooked_scene.h"

namespace ludus::first_person
{
inline constexpr gameplay::camera::CameraLookSettings LOOK_SETTINGS{};

/// Resolve the yaw and clamped pitch used for the first Play frame and installed player captures.
[[nodiscard]] gameplay::camera::CameraControlView ComputeSpawnAim(const PlayerSpawn& spawn) noexcept;

/// The cooked scene's renderer inputs with the Play-only lighting, water and Earth state of one snapshot.
struct PlayerScene final : cooked_scene::CookedSceneInputs
{
    bool HasProceduralWater = false;
    struct LightFlickerBinding final
    {
        foundation::usize LightIndex = 0;
        gameplay::world::LightFlicker Settings;
    };
    foundation::Array<LightFlickerBinding> LightFlickers;
    /// A lamp whose displayed glow follows its light's current share of the authored intensity.
    struct FixtureGlowBinding final
    {
        foundation::usize ItemIndex = 0;
        foundation::usize LightIndex = 0;
        foundation::float32 AuthoredIntensity =
            0; ///< Zero keeps the lamp dark: its light is disabled or emits nothing.
    };
    foundation::Array<FixtureGlowBinding> FixtureGlows;
    /// Records are in the same order as the prepared Earth bindings.
    struct EarthLightState final
    {
        foundation::usize LightIndex = 0;
        bool IsEnabled = true;
    };
    foundation::Array<EarthLightState> EarthLights;
    /// Returns null for a light whose intensity is controlled by ordinary gameplay.
    [[nodiscard]] EarthLightState* FindEarthLightOrNull(foundation::usize lightIndex) noexcept;
    /// Publish direct light and Atmosphere inputs sampled from one UTC instant.
    [[nodiscard]] bool SampleEarthSky(const PlayerEarthSettings& earth,
                                      foundation::float64 utcDays,
                                      graphics::renderer::AtmosphereDescription& inoutAtmosphere) noexcept;
    /// Sample the World clock at presentation. Returns true if a raster intensity changed.
    [[nodiscard]] bool SampleLightFlicker(foundation::float64 simulationSeconds) noexcept;
    /// Dim the linked lamps to their lights' current brightness. Call it after every other light change of a frame,
    /// and after a rejected frame restores the lights. Returns true if a lamp changed, which needs a light update.
    [[nodiscard]] bool SampleFixtureGlow() noexcept;
    // Geometry and texture bytes borrow the immutable decoded snapshot.
    [[nodiscard]] bool Build(const PlayableSnapshot& snapshot) noexcept;
};

/// Collider group of one door part in the player's walking controller. Zero is the permanent geometry.
[[nodiscard]] LUDUS_INLINE foundation::uint32 GetDoorColliderGroup(foundation::usize sceneObject) noexcept
{
    return static_cast<foundation::uint32>(sceneObject) + 1;
}

/// Collider group shared by every Static Collider inside one Interact Sequence assembly. Zero means no group.
[[nodiscard]] LUDUS_INLINE foundation::uint32 GetSequenceColliderGroup(const PlayerSequenceBinding& binding) noexcept
{
    return binding.Objects.IsEmpty() == true ? 0 : GetDoorColliderGroup(binding.Objects[0]);
}

/// First collider group free for geometry that is not a scene object, such as voxel chunks.
[[nodiscard]] LUDUS_INLINE foundation::uint32 GetFirstFreeColliderGroup(const PlayableSnapshot& snapshot) noexcept
{
    return GetDoorColliderGroup(snapshot.Scene.Objects.GetSize());
}

/// Cook the snapshot's Static Colliders and place the player at its spawn.
/// @param additional Further surfaces, such as voxel chunks, borrowed for this call.
[[nodiscard]] gameplay::traversal::WalkingController::StartStatus
StartWalking(const PlayableSnapshot& snapshot,
             const PlayerSpawn& spawn,
             gameplay::traversal::WalkingController& outController,
             foundation::BorrowedView<const gameplay::traversal::StaticColliderInstance> additional = {}) noexcept;
} // namespace ludus::first_person
