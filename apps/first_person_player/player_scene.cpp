#include "player_scene.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/gameplay/world/light_flicker.h>

namespace ludus::first_person
{
using namespace foundation;
namespace rr = graphics::renderer;
gameplay::camera::CameraControlView ComputeSpawnAim(const PlayerSpawn& spawn) noexcept
{
    // Near vertical, float32 cancellation can swamp the projected forward axis.
    // Camera right is horizontal there and still gives the authored heading.
    constexpr float32 MINIMUM_HORIZONTAL_FORWARD_LENGTH = 1e-6F;
    const math::Vector3 spawnForwardWorld = math::Rotate(spawn.Pose.Orientation, {0, 0, -1});
    const float32 horizontalForwardLength =
        math::Sqrt(spawnForwardWorld.X * spawnForwardWorld.X + spawnForwardWorld.Z * spawnForwardWorld.Z);
    float32 yaw;
    if (horizontalForwardLength > MINIMUM_HORIZONTAL_FORWARD_LENGTH)
    {
        yaw = math::Atan2(-spawnForwardWorld.X, -spawnForwardWorld.Z);
    }
    else
    {
        const math::Vector3 rightWorld = math::Rotate(spawn.Pose.Orientation, {1, 0, 0});
        yaw = math::Atan2(-rightWorld.Z, rightWorld.X);
    }
    return {yaw,
            math::Clamp(math::Atan2(spawnForwardWorld.Y, horizontalForwardLength),
                        LOOK_SETTINGS.Pitch.Minimum,
                        LOOK_SETTINGS.Pitch.Maximum)};
}

bool PlayerScene::Build(const PlayableSnapshot& snapshot) noexcept
{
    if (CookedSceneInputs::Build(snapshot.Scene, snapshot.RasterUnshadowedLightIds.AsView()) == false)
    {
        return false;
    }
    for (const PlayerEarthLight& earth : snapshot.Earth.Lights)
    {
        usize index = 0;
        while (index < Lights.GetSize() && Lights[index].SourceId != earth.SourceId)
        {
            ++index;
        }
        if (index == Lights.GetSize() || EarthLights.TryAdd({index, true}) == false)
        {
            return false;
        }
    }
    for (const PlayerLightFlicker& entry : snapshot.LightFlickers)
    {
        usize index = 0;
        while (index < Lights.GetSize() && Lights[index].SourceId != entry.SourceId)
        {
            ++index;
        }
        if (index == Lights.GetSize() || LightFlickers.TryAdd({index, entry.Settings}) == false)
        {
            return false;
        }
    }
    for (const PlayerFixtureGlow& glow : snapshot.FixtureGlows)
    {
        FixtureGlowBinding binding;
        binding.ItemIndex = glow.ObjectIndex;
        for (usize index = 0; index < Lights.GetSize(); ++index)
        {
            if (Lights[index].SourceId == glow.LightSourceId)
            {
                binding.LightIndex = index;
                binding.AuthoredIntensity = Lights[index].Intensity;
            }
        }
        if (FixtureGlows.TryAdd(binding) == false)
        {
            return false;
        }
    }
    static_cast<void>(SampleFixtureGlow());
    for (const PlayerFluidSurface& fluid : snapshot.FluidSurfaces)
    {
        if (fluid.ShouldUseProceduralWater == false)
        {
            continue;
        }
        if (HasProceduralWater == false)
        {
            rr::SceneShaderMaterial water;
            water.IsRasterWater = true;
            if (Materials.TryAdd(water) == false)
            {
                return false;
            }
            HasProceduralWater = true;
        }
        MaterialBindings[fluid.ObjectIndex] = static_cast<uint32>(Materials.GetSize() - 1);
    }
    Inputs.SurfaceCharts = snapshot.Lighting.Charts.AsView();
    Inputs.BakedLightIds = snapshot.Lighting.SelectedLightIds.AsView();
    Inputs.ProbeReceiverIds = snapshot.Lighting.ProbeReceiverIds.AsView();
    Inputs.ProbeVolume = snapshot.Lighting.ProbeVolume;
    // Procedural water may have added a material after the scene conversion.
    PublishTables();
    return true;
}
PlayerScene::EarthLightState* PlayerScene::FindEarthLightOrNull(usize lightIndex) noexcept
{
    for (EarthLightState& state : EarthLights)
    {
        if (state.LightIndex == lightIndex)
        {
            return &state;
        }
    }
    return nullptr;
}

bool PlayerScene::SampleLightFlicker(float64 simulationSeconds) noexcept
{
    bool hasChanged = false;
    for (const LightFlickerBinding& binding : LightFlickers)
    {
        rr::DirectLight& light = Lights[binding.LightIndex];
        const float32 multiplier =
            light.Intensity > 0
                ? gameplay::world::EvaluateLightFlicker(binding.Settings, light.SourceId, simulationSeconds)
                : 1.0F;
        hasChanged = hasChanged == true || light.RasterIntensityMultiplier != multiplier;
        light.RasterIntensityMultiplier = multiplier;
    }
    return hasChanged;
}

// Thanks to Design Spells, Spell 020, "Flickering light effect on GitHub's 404 page", 1.0-3.5 s
// (https://designspells.com/spells/flickering-light-effect-on-github's-404-page), where a sign's glow and the light it
// casts dim together. Ludus adopts only that pairing: one light's brightness scales its lamp. The sign's start-up
// stutter is not reproduced; the author's Flicker setting decides the pattern.
bool PlayerScene::SampleFixtureGlow() noexcept
{
    bool hasChanged = false;
    for (const FixtureGlowBinding& binding : FixtureGlows)
    {
        float32 scale = 0;
        if (binding.AuthoredIntensity > 0)
        {
            const rr::DirectLight& light = Lights[binding.LightIndex];
            // An unchanged intensity divides to exactly 1, so switching back on restores the authored glow.
            scale =
                math::Clamp(light.Intensity / binding.AuthoredIntensity, 0.0F, 1.0F) * light.RasterIntensityMultiplier;
        }
        rr::RenderGraphItem& item = Items[binding.ItemIndex];
        hasChanged = hasChanged == true || item.DisplayEmissionScale != scale;
        item.DisplayEmissionScale = scale;
    }
    return hasChanged;
}

gameplay::traversal::WalkingController::StartStatus
StartWalking(const PlayableSnapshot& snapshot,
             const PlayerSpawn& spawn,
             gameplay::traversal::WalkingController& outController,
             BorrowedView<const gameplay::traversal::StaticColliderInstance> additional) noexcept
{
    Array<gameplay::traversal::StaticColliderInstance> instances;
    for (const usize index : snapshot.ColliderObjects)
    {
        const resources::SceneObject& object = snapshot.Scene.Objects[index];
        const resources::SceneMesh& mesh = snapshot.Scene.Meshes[object.Mesh];
        uint32 group = 0;
        for (const PlayerBehaviorBinding& binding : snapshot.Behaviors)
        {
            for (const usize door : binding.DoorObjects)
            {
                group = door == index ? GetDoorColliderGroup(index) : group;
            }
        }
        if (group == 0)
        {
            for (const PlayerSequenceBinding& sequence : snapshot.Sequences)
            {
                for (const usize objectIndex : sequence.Objects)
                {
                    if (objectIndex == index)
                    {
                        group = GetSequenceColliderGroup(sequence);
                        break;
                    }
                }
                if (group != 0)
                {
                    break;
                }
            }
        }
        if (instances.TryAdd({mesh.Positions.AsView(), mesh.Indices.AsView(), object.Transform, group}) == false)
        {
            return gameplay::traversal::WalkingController::StartStatus::GeometryUnavailable;
        }
    }
    if (instances.TryAddRange(additional) == false)
    {
        return gameplay::traversal::WalkingController::StartStatus::GeometryUnavailable;
    }
    return outController.Start(instances.AsView(), spawn.Pose.Position);
}
} // namespace ludus::first_person
