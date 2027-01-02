#include "player_camera_shot.h"
#include "player_sequence.h"

#include <ludus/content/sequence_content/camera_take.h>
#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace ludus::first_person;
using namespace ludus::foundation;
namespace camera = ludus::gameplay::camera;
namespace sequence = ludus::content::sequence_content;
namespace sequencer = ludus::gameplay::sequencer;

namespace
{
constexpr std::string_view MARKER = "take-marker";
constexpr uint64 SAMPLE_US = 20000;
constexpr usize SAMPLE_COUNT = 101;
constexpr usize LOST_FIRST = 50;
constexpr usize LOST_END = 60;
constexpr float64 METRES_PER_SECOND = 0.5;
constexpr float64 SHOT_SECONDS = 2;
constexpr float32 ASPECT = 16.0F / 9.0F;
constexpr float32 FOV = 0.7F;
constexpr float64 NO_CLOSER_INTERACTION = 100;
constexpr math::Vector3d START{10, 2, 5};

/// Import a two-second handheld slide with 0.2 s of lost tracking, as the Editor does, and cook it.
void MountShot(PlayableSnapshot& inoutWorld, bool isOrthographic = false)
{
    sequence::CameraTake take;
    REQUIRE(take.Device.Set("Synthetic") == true);
    REQUIRE(take.Method.Set("Analytic slide") == true);
    take.IsSynthetic = true;
    REQUIRE(take.Calibrations.TryAdd({1, {}}) == true);
    for (usize index = 0; index < SAMPLE_COUNT; ++index)
    {
        sequence::CameraTakeSample sample{ .CaptureUs = index * SAMPLE_US };
        if (index < LOST_FIRST || index >= LOST_END)
        {
            sample.Origin = 1;
            sample.DeviceToTracking.Position.X = METRES_PER_SECOND * static_cast<float64>(sample.CaptureUs) / 1'000'000;
        }
        REQUIRE(take.Samples.TryAdd(sample) == true);
    }
    sequence::CameraTakeImport settings;
    settings.Camera.Camera.Pose.Position = START;
    settings.Camera.Camera.Lens =
    {
        .Projection = camera::CameraProjection::PerspectiveInfinite,
        .VerticalFov = FOV,
        .NearPlane = 0.1F,
    };
    settings.PositionError = 0.001;
    settings.RotationError = 0.001;
    settings.MaxKeys = 1000;

    sequence::SequenceDocument clip;
    constexpr std::string_view ASSET = "2f0c1f0e-4c55-4a63-8d0e-52cc5d2b9a11";
    REQUIRE(identity::TryParseUuid(ASSET.data(),
                                   ASSET.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   clip.Sequence.Value) == identity::UuidStatus::Success);
    clip.World.HasContentDigest = true;
    clip.World.ContentDigest[0] = 7;
    clip.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    clip.PlaybackEndTick = 1;
    sequence::CameraTakeReport report;
    sequence::SequenceContentError error;
    const sequence::SequenceContentStatus imported = sequence::TryImportCameraTake(take, settings, clip, report, error);
    INFO(error.Field.View() << ": " << error.Reason.View());
    REQUIRE(imported == sequence::SequenceContentStatus::Success);
    REQUIRE(report.Gaps.GetSize() == 1);
    if (isOrthographic == true)
    {
        camera::CameraLens& lens = clip.Bindings[0].Camera.Lens;
        lens = {};
        lens.Projection = camera::CameraProjection::OrthographicFinite;
        lens.VerticalSpan = 2;
        lens.NearPlane = 0.1F;
        lens.FarPlane = 100;
    }
    ludus::content::Bytes cooked;
    REQUIRE(sequence::TryCookSequence(clip, cooked, error) == sequence::SequenceContentStatus::Success);
    PlayerSequenceBinding binding;
    binding.Entity = MARKER;
    binding.ReachMetres = 2;
    REQUIRE(binding.Clip.TryAddRange({cooked.Data().data(), cooked.Data().size()}) == true);
    REQUIRE(inoutWorld.Sequences.TryAdd(Move(binding)) == true);
}

float64 GetX(const PlayerCameraShots& shots)
{
    const camera::CameraSample* viewOrNull = shots.GetViewOrNull();
    REQUIRE(viewOrNull != nullptr);
    return viewOrNull->Pose.Position.X;
}
} // namespace

TEST_CASE("Interact replays a saved handheld take without the device and returns to the walking view",
          "[world][sequence][camera-take]")
{
    PlayableSnapshot snapshot;
    MountShot(snapshot);
    PlayerCameraShots shots;
    REQUIRE(shots.Open(snapshot) == true);
    PlayerSequences objects;
    PlayerScene scene;
    CHECK(objects.Open(snapshot, scene) == true);

    CHECK(shots.Start({3, 0, 0}, 1) == false);
    CHECK(shots.GetReachableDistanceSquared({3, 0, 0}, NO_CLOSER_INTERACTION) == NO_CLOSER_INTERACTION);
    CHECK(shots.GetReachableDistanceSquared({1, 0, 0}, NO_CLOSER_INTERACTION) == 1);
    CHECK(shots.GetReachableDistanceSquared({1, 0, 0}, 0.5) == 0.5);
    CHECK(shots.Stage(1, ASPECT) == false);
    REQUIRE(shots.Start({1, 0, 0}, 1) == true);
    REQUIRE(shots.Stage(1, ASPECT) == true);
    CHECK(shots.GetViewOrNull()->Pose.Position == START);
    CHECK(shots.GetViewOrNull()->Lens.VerticalFov == FOV);
    shots.Finish(true);
    CHECK(shots.Stage(1, ASPECT) == false);
    REQUIRE(shots.Stage(1.5, ASPECT) == true);
    CHECK(GetX(shots) == Catch::Approx(START.X + 0.25).margin(0.0011));
    shots.Finish(true);

    // Lost tracking holds the last measured view, then cuts.
    REQUIRE(shots.Stage(2.1, ASPECT) == true);
    CHECK(GetX(shots) == Catch::Approx(START.X + 0.49).margin(0.0011));
    shots.Finish(true);
    REQUIRE(shots.Stage(2.2001, ASPECT) == true);
    CHECK(GetX(shots) == Catch::Approx(START.X + 0.6).margin(0.0011));
    shots.Finish(true);

    REQUIRE(shots.Stage(1 + SHOT_SECONDS, ASPECT) == true);
    CHECK(GetX(shots) == Catch::Approx(START.X + 1).margin(0.0011));
    shots.Finish(true);
    CHECK(shots.HasCompletedShot() == false);
    REQUIRE(shots.Stage(3.1, ASPECT) == true);
    CHECK(shots.GetViewOrNull() == nullptr);
    shots.Finish(true);
    CHECK(shots.HasCompletedShot() == true);
    CHECK(shots.Stage(3.2, ASPECT) == false);

    // The shot can be played again from its first frame.
    REQUIRE(shots.Start({0, 0, 0}, 8) == true);
    REQUIRE(shots.Stage(8, ASPECT) == true);
    CHECK(shots.GetViewOrNull()->Pose.Position == START);
}

TEST_CASE("Seeking a saved shot shows the same view as playing to that time", "[world][sequence][camera-take]")
{
    PlayableSnapshot snapshot;
    MountShot(snapshot);
    PlayerCameraShots played;
    PlayerCameraShots sought;
    REQUIRE(played.Open(snapshot) == true);
    REQUIRE(sought.Open(snapshot) == true);
    REQUIRE(played.Start({0, 0, 0}, 0) == true);
    REQUIRE(sought.Start({0, 0, 0}, 0) == true);
    for (const float64 seconds : {1.75, 0.25, 1.1, 0.5, 1.3})
    {
        sought.Seek(seconds - sought.GetShotSeconds(0), 0);
        static_cast<void>(sought.Stage(0, ASPECT));
        static_cast<void>(played.Stage(seconds, ASPECT));
        CHECK(sought.GetShotSeconds(0) == Catch::Approx(seconds));
        CHECK(GetX(sought) == Catch::Approx(GetX(played)).margin(1e-6));
        sought.Finish(true);
        played.Finish(true);
    }
    // Seeking stops at both ends instead of leaving the shot.
    sought.Seek(-10, 0);
    REQUIRE(sought.Stage(0, ASPECT) == true);
    CHECK(sought.GetViewOrNull()->Pose.Position == START);
    sought.Seek(10, 0);
    REQUIRE(sought.Stage(0, ASPECT) == true);
    CHECK(sought.IsPlaying() == true);
    CHECK(GetX(sought) == Catch::Approx(START.X + 1).margin(0.0011));
    sought.Stop();
    static_cast<void>(sought.Stage(0, ASPECT));
    CHECK(sought.GetViewOrNull() == nullptr);
}

TEST_CASE("A rejected shot view keeps the previous camera", "[world][sequence][camera-take]")
{
    PlayableSnapshot snapshot;
    MountShot(snapshot);
    PlayerCameraShots shots;
    REQUIRE(shots.Open(snapshot) == true);
    REQUIRE(shots.Start({0, 0, 0}, 0) == true);
    REQUIRE(shots.Stage(0, ASPECT) == true);
    shots.Finish(false);
    CHECK(shots.GetViewOrNull() == nullptr);
    CHECK(shots.IsPlaying() == false);

    REQUIRE(shots.Start({0, 0, 0}, 1) == true);
    REQUIRE(shots.Stage(1.5, ASPECT) == true);
    shots.Finish(true);
    const camera::CameraSample accepted = *shots.GetViewOrNull();
    REQUIRE(shots.Stage(1.8, ASPECT) == true);
    shots.Finish(false);
    REQUIRE(shots.GetViewOrNull() != nullptr);
    CHECK(*shots.GetViewOrNull() == accepted);

    // An unusable clip is refused as a whole, and the shots that were open stay usable.
    PlayableSnapshot orthographic;
    MountShot(orthographic, true);
    CHECK(shots.Open(orthographic) == false);
    PlayableSnapshot damaged;
    MountShot(damaged);
    damaged.Sequences[0].Clip[damaged.Sequences[0].Clip.GetSize() / 2] ^= 1;
    CHECK(shots.Open(damaged) == false);
    CHECK(shots.Start({0, 0, 0}, 3) == true);
}
