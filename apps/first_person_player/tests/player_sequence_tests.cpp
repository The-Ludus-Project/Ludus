#include "player_sequence.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::first_person;
using namespace ludus::foundation;
namespace sequence = ludus::content::sequence_content;
namespace sequencer = ludus::gameplay::sequencer;
using ludus::gameplay::traversal::StaticColliderInstance;
using ludus::gameplay::traversal::WalkingController;

namespace
{
constexpr std::string_view HINGE = "north-door";
constexpr uint64 OPEN_TICK = sequencer::FLICKS_PER_SECOND;
constexpr float32 OPEN_ANGLE_DEGREES = 25;

void MountDoor(PlayableSnapshot& outWorld, PlayerScene& outScene)
{
    sequence::SequenceDocument clip;
    constexpr std::string_view ASSET = "879cb6c7-c0bc-43e9-8d00-6a99d56b7acf";
    REQUIRE(identity::TryParseUuid(ASSET.data(),
                                   ASSET.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   clip.Sequence.Value) == identity::UuidStatus::Success);
    clip.World.HasContentDigest = true;
    clip.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    clip.PlaybackEndTick = OPEN_TICK + 1;
    sequence::SequenceBindingRecord authored;
    authored.BindingId = 1;
    authored.Kind = sequencer::SequenceBindingKind::LegacyWorldObject;
    REQUIRE(authored.LegacyKey.Set(HINGE) == true);
    REQUIRE(clip.Bindings.TryAdd(authored) == true);
    sequence::SequenceContentError error;
    REQUIRE(sequence::TryAddSequenceObjectRotationTrack(1, 1, {}, clip, error) ==
            sequence::SequenceContentStatus::Success);
    math::Quaternion open;
    REQUIRE(math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(OPEN_ANGLE_DEGREES), open) ==
            math::MathStatus::Success);
    REQUIRE(sequence::TrySetSequenceObjectRotationKey(1, {OPEN_TICK, open}, clip, error) ==
            sequence::SequenceContentStatus::Success);
    ludus::content::Bytes cooked;
    REQUIRE(sequence::TryCookSequence(clip, cooked, error) == sequence::SequenceContentStatus::Success);
    PlayerSequenceBinding binding;
    binding.Entity = HINGE;
    binding.ReachMetres = 2;
    binding.PivotToWorld.Translation = {4, 0, 0};
    binding.WorldToRest.Translation = {-4, 0, 0};
    REQUIRE(binding.Objects.TryAdd(0) == true);
    REQUIRE(binding.Objects.TryAdd(1) == true);
    REQUIRE(binding.Clip.TryAddRange({cooked.Data().data(), cooked.Data().size()}) == true);
    REQUIRE(outWorld.Sequences.TryAdd(Move(binding)) == true);
    using Item = ludus::graphics::renderer::RenderGraphItem;
    Item leaf;
    leaf.MeshToWorld.Translation = {4, 0, 0};
    Item handle;
    handle.MeshToWorld.Translation = {5, 1, 0};
    REQUIRE(outScene.Items.TryAdd(leaf) == true);
    REQUIRE(outScene.Items.TryAdd(handle) == true);
}
} // namespace

TEST_CASE("Raster Interact samples and retains one saved rotation with its children", "[world][sequence]")
{
    PlayableSnapshot snapshot;
    PlayerScene scene;
    MountDoor(snapshot, scene);
    PlayerSequences player;
    REQUIRE(player.Open(snapshot, scene) == true);
    WalkingController walk;
    const math::Affine3 restHandle = scene.Items[1].MeshToWorld;

    constexpr float64 NO_CLOSER_INTERACTION = 100;
    SequenceInteraction interaction
    {
        .EyeWorld = {0, 0, 0},
        .SimulationSeconds = 0,
        .OtherDistanceSquared = NO_CLOSER_INTERACTION,
    };
    CHECK(player.Interact(interaction) == false);
    interaction.EyeWorld = {5, 0, 0};
    interaction.OtherDistanceSquared = 0.5;
    CHECK(player.Interact(interaction) == false);
    CHECK(player.Stage(0.5, scene, walk) == false);
    interaction.SimulationSeconds = 1;
    interaction.OtherDistanceSquared = NO_CLOSER_INTERACTION;
    REQUIRE(player.Interact(interaction) == true);
    CHECK(player.Stage(1, scene, walk) == false);
    REQUIRE(player.Stage(1.5, scene, walk) == true);
    const math::Affine3 halfway = scene.Items[1].MeshToWorld;
    CHECK(scene.Items[0].MeshToWorld.Translation == math::Vector3{4, 0, 0});
    const float32 halfAngle = math::DegreesToRadians(OPEN_ANGLE_DEGREES * 0.5F);
    CHECK(halfway.Translation.X == Catch::Approx(4 + math::Cos(halfAngle)));
    CHECK(halfway.Translation.Y == 1);
    CHECK(halfway.Translation.Z == Catch::Approx(-math::Sin(halfAngle)));
    CHECK(halfway.Columns[0] == scene.Items[0].MeshToWorld.Columns[0]);
    player.Finish(true, scene, walk);

    interaction.SimulationSeconds = 1.5;
    REQUIRE(player.Interact(interaction) == true);
    REQUIRE(player.Stage(2, scene, walk) == true);
    CHECK(scene.Items[1].MeshToWorld != halfway);
    player.Finish(false, scene, walk);
    CHECK(scene.Items[1].MeshToWorld == halfway);
    CHECK(player.Stage(2.5, scene, walk) == false);
    interaction.SimulationSeconds = 3;
    REQUIRE(player.Interact(interaction) == true);
    REQUIRE(player.Stage(3, scene, walk) == true);
    CHECK(scene.Items[1].MeshToWorld == restHandle);
    player.Finish(true, scene, walk);

    REQUIRE(player.Stage(4, scene, walk) == true);
    player.Finish(true, scene, walk);
    const math::Affine3 opened = scene.Items[1].MeshToWorld;
    CHECK(opened.Translation.Z == Catch::Approx(-math::Sin(math::DegreesToRadians(OPEN_ANGLE_DEGREES))));
    interaction.SimulationSeconds = 5;
    CHECK(player.Interact(interaction) == false);
    CHECK(player.Stage(5, scene, walk) == false);
    CHECK(scene.Items[1].MeshToWorld == opened);
}

TEST_CASE("Sequence door collision follows accepted pose, rolls back cleanly, and pauses when closing hits the player",
          "[world][sequence][collision]")
{
    sequence::SequenceDocument clip;
    constexpr std::string_view ASSET = "5c7d2f18-8c29-4a1d-9c52-7e11898aa1b4";
    REQUIRE(identity::TryParseUuid(ASSET.data(),
                                   ASSET.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   clip.Sequence.Value) == identity::UuidStatus::Success);
    clip.World.HasContentDigest = true;
    clip.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    constexpr uint64 OPEN_END_TICK = sequencer::FLICKS_PER_SECOND;
    constexpr uint64 CLOSE_END_TICK = OPEN_END_TICK * 2;
    clip.PlaybackEndTick = CLOSE_END_TICK + 1;
    sequence::SequenceBindingRecord authored;
    authored.BindingId = 1;
    authored.Kind = sequencer::SequenceBindingKind::LegacyWorldObject;
    REQUIRE(authored.LegacyKey.Set(HINGE) == true);
    REQUIRE(clip.Bindings.TryAdd(authored) == true);
    sequence::SequenceContentError error;
    REQUIRE(sequence::TryAddSequenceObjectRotationTrack(1, 1, {}, clip, error) ==
            sequence::SequenceContentStatus::Success);
    math::Quaternion openRotation;
    REQUIRE(math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(90.0F), openRotation) ==
            math::MathStatus::Success);
    REQUIRE(sequence::TrySetSequenceObjectRotationKey(1, {OPEN_END_TICK, openRotation}, clip, error) ==
            sequence::SequenceContentStatus::Success);
    REQUIRE(sequence::TrySetSequenceObjectRotationKey(1, {CLOSE_END_TICK, math::QuaternionIdentity()}, clip, error) ==
            sequence::SequenceContentStatus::Success);
    ludus::content::Bytes cooked;
    REQUIRE(sequence::TryCookSequence(clip, cooked, error) == sequence::SequenceContentStatus::Success);

    PlayableSnapshot snapshot;
    PlayerScene scene;
    PlayerSequenceBinding binding;
    binding.Entity = HINGE;
    binding.ReachMetres = 3.0F;
    binding.PivotToWorld.Translation = {2.0F, 0.0F, -0.5F};
    binding.WorldToRest.Translation = {-2.0F, 0.0F, 0.5F};
    REQUIRE(binding.Objects.TryAdd(0) == true);
    REQUIRE(binding.Clip.TryAddRange({cooked.Data().data(), cooked.Data().size()}) == true);
    const uint32 doorGroup = GetSequenceColliderGroup(binding);
    REQUIRE(snapshot.Sequences.TryAdd(Move(binding)) == true);
    REQUIRE(snapshot.ColliderObjects.TryAdd(0) == true);
    ludus::graphics::renderer::RenderGraphItem leaf;
    leaf.MeshToWorld.Translation = {2.0F, 0.0F, -0.5F};
    REQUIRE(scene.Items.TryAdd(leaf) == true);

    constexpr math::Vector3 FLOOR_VERTICES[]{
        {-10.0F, 0.0F, -10.0F},
        {10.0F, 0.0F, -10.0F},
        {10.0F, 0.0F, 10.0F},
        {-10.0F, 0.0F, 10.0F},
    };
    constexpr uint32 FLOOR_INDICES[]{0, 1, 2, 0, 2, 3};
    // Leaf spans X in [1.95, 2.05], Z in [-0.5, 0.5], hinged at (2.0, 0, -0.5).
    constexpr math::Vector3 LEAF_VERTICES[]{
        {1.95F, 0.0F, -0.5F},
        {2.05F, 0.0F, -0.5F},
        {2.05F, 2.2F, -0.5F},
        {1.95F, 2.2F, -0.5F},
        {1.95F, 0.0F, 0.5F},
        {2.05F, 0.0F, 0.5F},
        {2.05F, 2.2F, 0.5F},
        {1.95F, 2.2F, 0.5F},
    };
    constexpr uint32 LEAF_INDICES[]{
        0, 1, 2, 0, 2, 3, 5, 4, 7, 5, 7, 6, 4, 0, 3, 4, 3, 7, 1, 5, 6, 1, 6, 2, 3, 2, 6, 3, 6, 7,
    };
    const StaticColliderInstance instances[]{
        {FLOOR_VERTICES, FLOOR_INDICES, {}, 0},
        {LEAF_VERTICES, LEAF_INDICES, {}, doorGroup},
    };
    WalkingController walk;
    constexpr math::Vector3d EYE_START{0.5, 1.6, 0.0};
    REQUIRE(walk.Start({instances}, EYE_START) == WalkingController::StartStatus::Ready);
    CHECK(walk.HasLineOfSight({3.5, 1.6, 0.0}) == false);

    PlayerSequences player;
    REQUIRE(player.Open(snapshot, scene) == true);
    SequenceInteraction interaction
    {
        .EyeWorld = EYE_START,
        .SimulationSeconds = 0.0,
        .OtherDistanceSquared = 100.0,
    };
    REQUIRE(player.Interact(interaction) == true);

    // Open to 45 degrees and reject in Raster: both render pose and collision remain closed.
    REQUIRE(player.Stage(0.5, scene, walk) == true);
    const math::Affine3 stagedPose = scene.Items[0].MeshToWorld;
    CHECK(stagedPose.Columns[0].X == Catch::Approx(math::Cos(math::DegreesToRadians(45.0F))));
    player.Finish(false, scene, walk);
    CHECK(scene.Items[0].MeshToWorld == leaf.MeshToWorld);
    CHECK(walk.HasLineOfSight({3.5, 1.6, 0.0}) == false);

    // Stand inside the 45-degree intermediate swing (outside both 0 and 90 degrees): playback freezes instead of
    // jumping through the player at later timestamps, then resumes once the player clears.
    const math::Vector3d intermediateEyeWorld{
        2.0 + 0.5 * static_cast<float64>(math::Cos(math::DegreesToRadians(45.0F))),
        1.6,
        -0.5 + 0.5 * static_cast<float64>(math::Sin(math::DegreesToRadians(45.0F)))};
    interaction.SimulationSeconds = 1.0;
    REQUIRE(walk.Place(intermediateEyeWorld) == WalkingController::StartStatus::Ready);
    REQUIRE(player.Interact(interaction) == true);
    CHECK(player.Stage(1.5, scene, walk) == false);
    CHECK(scene.Items[0].MeshToWorld == leaf.MeshToWorld);
    CHECK(player.Stage(2.0, scene, walk) == false);
    CHECK(scene.Items[0].MeshToWorld == leaf.MeshToWorld);
    CHECK(player.HasCompletedClip() == false);

    // Step clear: the clip resumes at the frozen 45-degree pose rather than jumping directly to 90 degrees.
    REQUIRE(walk.Place(EYE_START) == WalkingController::StartStatus::Ready);
    REQUIRE(player.Stage(2.0, scene, walk) == true);
    CHECK(scene.Items[0].MeshToWorld.Columns[0].X == Catch::Approx(math::Cos(math::DegreesToRadians(45.0F))));
    player.Finish(true, scene, walk);
    CHECK(player.HasCompletedClip() == false);

    // Now advance to 90 degrees (0.5 s after resuming at t = 2.0): player can walk through the clear opening.
    REQUIRE(player.Stage(2.5, scene, walk) == true);
    player.Finish(true, scene, walk);
    const math::Affine3 openPose = scene.Items[0].MeshToWorld;
    CHECK(walk.HasLineOfSight({3.5, 1.6, 0.0}) == true);
    math::Vector3d eyeWorld = EYE_START;
    for (usize frame = 0; frame < 60; ++frame)
    {
        eyeWorld = walk.Advance({3.0, 0.0, 0.0}, 1.0 / 60.0, false);
    }
    CHECK(eyeWorld.X > 2.5);

    // Stand in the closed doorway while the clip is closing: render and collision pause together at the open pose.
    REQUIRE(walk.Place({2.0, 1.6, 0.0}) == WalkingController::StartStatus::Ready);
    CHECK(player.Stage(3.5, scene, walk) == false);
    CHECK(scene.Items[0].MeshToWorld == openPose);
    CHECK(walk.HasLineOfSight({3.5, 1.6, 0.0}) == true);
    CHECK(player.HasCompletedClip() == false);

    // Step clear of the doorway: the clip completes closing and blocks the doorway again.
    REQUIRE(walk.Place(EYE_START) == WalkingController::StartStatus::Ready);
    REQUIRE(player.Stage(3.6, scene, walk) == true);
    player.Finish(true, scene, walk);
    CHECK(player.HasCompletedClip() == true);
    CHECK(scene.Items[0].MeshToWorld.Columns[0].X == Catch::Approx(1.0F));
    CHECK(walk.HasLineOfSight({3.5, 1.6, 0.0}) == false);
}

TEST_CASE("Sequence open rejects a moving collider with a non-uniformly scaled parent frame",
          "[world][sequence][collision]")
{
    PlayableSnapshot snapshot;
    PlayerScene scene;
    MountDoor(snapshot, scene);
    snapshot.Sequences[0].PivotToWorld.Columns[0].X = 2.0F;
    REQUIRE(snapshot.ColliderObjects.TryAdd(0) == true);
    PlayerSequences player;
    CHECK(player.Open(snapshot, scene) == false);
}
