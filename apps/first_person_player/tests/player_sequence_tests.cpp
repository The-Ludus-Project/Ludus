#include "player_sequence.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::first_person;
using namespace ludus::foundation;
namespace sequence = ludus::content::sequence_content;
namespace sequencer = ludus::gameplay::sequencer;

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
    CHECK(player.Stage(0.5, scene) == false);
    interaction.SimulationSeconds = 1;
    interaction.OtherDistanceSquared = NO_CLOSER_INTERACTION;
    REQUIRE(player.Interact(interaction) == true);
    CHECK(player.Stage(1, scene) == false);
    REQUIRE(player.Stage(1.5, scene) == true);
    const math::Affine3 halfway = scene.Items[1].MeshToWorld;
    CHECK(scene.Items[0].MeshToWorld.Translation == math::Vector3{4, 0, 0});
    const float32 halfAngle = math::DegreesToRadians(OPEN_ANGLE_DEGREES * 0.5F);
    CHECK(halfway.Translation.X == Catch::Approx(4 + math::Cos(halfAngle)));
    CHECK(halfway.Translation.Y == 1);
    CHECK(halfway.Translation.Z == Catch::Approx(-math::Sin(halfAngle)));
    CHECK(halfway.Columns[0] == scene.Items[0].MeshToWorld.Columns[0]);
    player.Finish(true, scene);

    interaction.SimulationSeconds = 1.5;
    REQUIRE(player.Interact(interaction) == true);
    REQUIRE(player.Stage(2, scene) == true);
    CHECK(scene.Items[1].MeshToWorld != halfway);
    player.Finish(false, scene);
    CHECK(scene.Items[1].MeshToWorld == halfway);
    CHECK(player.Stage(2.5, scene) == false);
    interaction.SimulationSeconds = 3;
    REQUIRE(player.Interact(interaction) == true);
    REQUIRE(player.Stage(3, scene) == true);
    CHECK(scene.Items[1].MeshToWorld == restHandle);
    player.Finish(true, scene);

    REQUIRE(player.Stage(4, scene) == true);
    player.Finish(true, scene);
    const math::Affine3 opened = scene.Items[1].MeshToWorld;
    CHECK(opened.Translation.Z == Catch::Approx(-math::Sin(math::DegreesToRadians(OPEN_ANGLE_DEGREES))));
    interaction.SimulationSeconds = 5;
    CHECK(player.Interact(interaction) == false);
    CHECK(player.Stage(5, scene) == false);
    CHECK(scene.Items[1].MeshToWorld == opened);
}
