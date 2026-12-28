#include "capture_fixture.h"

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/sequence_capture/runner.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::runtime::sequence_capture;
using namespace ludus::runtime::sequence_capture::test;
namespace sequencer = ludus::gameplay::sequencer;
namespace camera = ludus::gameplay::camera;
namespace sequence_content = ludus::content::sequence_content;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::int64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

namespace
{
constexpr uint64 FRAME_COUNT = 96;
constexpr uint64 CUT_ORDINAL = 48;
constexpr uint64 TICKS_PER_FRAME = 2000;
constexpr uint64 ENTRANCE_CAMERA = 1;
constexpr uint64 TARGET_CAMERA = 2;
constexpr float64 POSITION_TOLERANCE = 1e-9;
constexpr float32 FOV_TOLERANCE = 1e-6F;
constexpr uint64 FRAMES_PER_SECOND = 24;
constexpr uint64 REFRAMED_CAMERA = 20;
constexpr usize OBJECT_COUNT = 3;
constexpr usize LANDMARK_TARGET = 0;
constexpr usize NEAR_TARGET = 1;
constexpr usize FAR_TARGET = 2;
/// Composed float32 coordinates here stay below 8 units.
constexpr float32 OBJECT_TOLERANCE = 2e-6F;
constexpr float32 THREE_QUARTER_TURN = 1.5F * ludus::foundation::math::kPiF;

using Overrides = ludus::foundation::Array<sequencer::SequenceTargetOverride>;

SequenceCaptureFrame GetFrame(const SequenceCapturePlan& plan, uint64 ordinal)
{
    SequenceCaptureFrame frame;
    REQUIRE(TryGetSequenceCaptureFrame(plan, ordinal, frame) == SequenceCaptureStatus::Success);
    return frame;
}

Overrides GetOverrides(const SequenceCapturePlan& plan, uint64 ordinal)
{
    Overrides overrides;
    REQUIRE(overrides.TryResize(plan.GetScene().GetOverrideCount()) == true);
    REQUIRE(TryExtractSequenceCaptureOverrides(plan, ordinal, {overrides.GetData(), overrides.GetSize()}) ==
            SequenceCaptureStatus::Success);
    return overrides;
}

const sequencer::SequenceTargetOverride& Find(const Overrides& overrides, usize target)
{
    usize found = overrides.GetSize();
    for (usize index = 0; index < overrides.GetSize(); ++index)
    {
        found = overrides[index].TargetIndex == target ? index : found;
    }
    REQUIRE(found < overrides.GetSize());
    return overrides[found];
}
} // namespace

TEST_CASE("The corridor fixture admits exactly 96 frames at 24 fps", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, plan) == SequenceCaptureStatus::Success);
    REQUIRE(plan.GetFrameCount() == FRAME_COUNT);
    REQUIRE(plan.GetPlaybackFrameCount() == FRAME_COUNT);
    REQUIRE(plan.GetFirstOrdinal() == 0);
    REQUIRE(plan.GetEndOrdinal() == FRAME_COUNT);

    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        const SequenceCaptureFrame frame = GetFrame(plan, ordinal);
        CHECK(frame.Ordinal == ordinal);
        CHECK(frame.Time.Tick == ordinal * TICKS_PER_FRAME);
        CHECK(frame.Time.Numerator == 0);
        CHECK(frame.Camera.PresentationSequence == ordinal);
    }
    // The terminal key at 4 seconds is not a frame.
    SequenceCaptureFrame unchanged;
    unchanged.Ordinal = 7;
    CHECK(TryGetSequenceCaptureFrame(plan, FRAME_COUNT, unchanged) == SequenceCaptureStatus::OutOfRange);
    CHECK(unchanged.Ordinal == 7);
}

TEST_CASE("First, middle and last frames sample the analytic cameras across the cut", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, plan) == SequenceCaptureStatus::Success);

    const SequenceCaptureFrame first = GetFrame(plan, 0);
    CHECK(first.CameraBindingId == ENTRANCE_CAMERA);
    CHECK(first.CameraIntervalIndex == 0);
    CHECK(first.Camera.Pose.Position.Z == 10.0);
    CHECK(first.Camera.Lens.VerticalFov == 1.0F);

    const SequenceCaptureFrame beforeCut = GetFrame(plan, CUT_ORDINAL - 1);
    CHECK(beforeCut.CameraBindingId == ENTRANCE_CAMERA);
    CHECK(std::abs(beforeCut.Camera.Pose.Position.Z - (10.0 - 20.0 * 47.0 / 96.0)) < POSITION_TOLERANCE);
    CHECK(beforeCut.Camera.DiscontinuityRevision == 0);

    const SequenceCaptureFrame atCut = GetFrame(plan, CUT_ORDINAL);
    CHECK(atCut.CameraBindingId == TARGET_CAMERA);
    CHECK(atCut.CameraIntervalIndex == 1);
    CHECK(atCut.Camera.DiscontinuityRevision == 1);
    CHECK(atCut.Camera.Pose.Position.Z == -20.0);
    CHECK(atCut.Camera.Pose.Orientation.Y == 1.0F);
    CHECK(atCut.Camera.Lens.VerticalFov == 0.75F);

    const SequenceCaptureFrame last = GetFrame(plan, FRAME_COUNT - 1);
    CHECK(last.CameraBindingId == TARGET_CAMERA);
    CHECK(std::abs(last.Camera.Lens.VerticalFov - (0.75F - 0.25F * 94.0F / 96.0F)) < FOV_TOLERANCE);
}

TEST_CASE("A subset samples each ordinal exactly as the complete run does", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan complete;
    SequenceCapturePlan subset;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, complete) == SequenceCaptureStatus::Success);
    REQUIRE(fixture.Prepare({ .FirstOrdinal = CUT_ORDINAL - 1, .FrameCount = 2, .Width = 64, .Height = 36 }, subset) ==
            SequenceCaptureStatus::Success);
    REQUIRE(subset.GetFirstOrdinal() == CUT_ORDINAL - 1);
    REQUIRE(subset.GetFrameCount() == 2);
    for (uint64 ordinal = CUT_ORDINAL - 1; ordinal <= CUT_ORDINAL; ++ordinal)
    {
        const SequenceCaptureFrame alone = GetFrame(subset, ordinal);
        const SequenceCaptureFrame together = GetFrame(complete, ordinal);
        CHECK(alone.Time.Tick == together.Time.Tick);
        CHECK(alone.CameraBindingId == together.CameraBindingId);
        CHECK(alone.Camera == together.Camera);
    }
    SequenceCaptureFrame outside;
    CHECK(TryGetSequenceCaptureFrame(subset, CUT_ORDINAL + 1, outside) == SequenceCaptureStatus::OutOfRange);
    CHECK(TryGetSequenceCaptureFrame(subset, 0, outside) == SequenceCaptureStatus::OutOfRange);
}

TEST_CASE("A rational NTSC rate keeps exact fractional tick times", "[sequence_capture]")
{
    constexpr uint32 NTSC_NUMERATOR = 30000;
    constexpr uint32 NTSC_DENOMINATOR = 1001;
    constexpr uint64 TICKS_PER_SECOND = 48000;
    constexpr uint64 PLAYBACK_TICKS = 192000;
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Rate = {NTSC_NUMERATOR, NTSC_DENOMINATOR}, .Width = 64, .Height = 36 }, plan) ==
            SequenceCaptureStatus::Success);
    // n * 1601.6 ticks < 192000 for n < 119.88.
    REQUIRE(plan.GetFrameCount() == 120);
    for (uint64 ordinal = 0; ordinal < plan.GetFrameCount(); ++ordinal)
    {
        const SequenceCaptureFrame frame = GetFrame(plan, ordinal);
        // (Tick + Numerator / Denominator) * 30000 == ordinal * 48000 * 1001, cross-multiplied.
        const uint64 scaled = (frame.Time.Tick * frame.Time.Denominator + frame.Time.Numerator) * NTSC_NUMERATOR;
        CHECK(scaled == ordinal * TICKS_PER_SECOND * NTSC_DENOMINATOR * frame.Time.Denominator);
        CHECK(frame.Time.Tick < PLAYBACK_TICKS);
    }
}

TEST_CASE("Preflight rejects bad settings and ranges without replacing the plan", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, plan) == SequenceCaptureStatus::Success);

    CHECK(fixture.Prepare({ .Width = 0, .Height = 36 }, plan) == SequenceCaptureStatus::InvalidArgument);
    CHECK(fixture.Prepare({ .Width = MAX_SEQUENCE_CAPTURE_EXTENT + 1, .Height = 36 }, plan) ==
          SequenceCaptureStatus::InvalidArgument);
    CHECK(fixture.Prepare(
              {
                  .Rate = {0, 1},
                  .Width = 64,
                  .Height = 36,
              },
              plan) == SequenceCaptureStatus::InvalidArgument);
    // A full-size RGBA image of this extent cannot be published as one file.
    CHECK(fixture.Prepare({ .Width = MAX_SEQUENCE_CAPTURE_EXTENT, .Height = MAX_SEQUENCE_CAPTURE_EXTENT }, plan) ==
          SequenceCaptureStatus::LimitExceeded);
    CHECK(fixture.Prepare({ .FirstOrdinal = FRAME_COUNT, .Width = 64, .Height = 36 }, plan) ==
          SequenceCaptureStatus::OutOfRange);
    CHECK(fixture.Prepare({ .FirstOrdinal = 90, .FrameCount = 7, .Width = 64, .Height = 36 }, plan) ==
          SequenceCaptureStatus::OutOfRange);
    CHECK(fixture.Prepare({ .FirstOrdinal = ~uint64{0}, .FrameCount = 2, .Width = 64, .Height = 36 }, plan) ==
          SequenceCaptureStatus::OutOfRange);
    // Every rejection preserved the accepted plan.
    CHECK(plan.IsPrepared() == true);
    CHECK(plan.GetFrameCount() == FRAME_COUNT);

    SequenceCapturePlan unprepared;
    SequenceCaptureFrame frame;
    CHECK(TryGetSequenceCaptureFrame(unprepared, 0, frame) == SequenceCaptureStatus::InvalidState);
}

TEST_CASE("A track that its scene object cannot accept is unsupported rather than ignored", "[sequence_capture]")
{
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan plan;
    SequenceCaptureDiagnostic diagnostic;
    fixture.Targets[FAR_TARGET].CanWriteVisibility = false;
    CHECK(fixture.Prepare({ .Width = 64, .Height = 36 }, plan, &diagnostic) ==
          SequenceCaptureStatus::UnsupportedAnimation);
    CHECK(diagnostic.Status == SequenceCaptureStatus::UnsupportedAnimation);
    CHECK(diagnostic.TrackId == HIDE_TRACK_ID);
    CHECK(plan.IsPrepared() == false);

    fixture.Catalog.Targets = {};
    CHECK(fixture.Prepare({ .Width = 64, .Height = 36 }, plan, &diagnostic) == SequenceCaptureStatus::InvalidSequence);
    CHECK(diagnostic.Sequence.Status == sequencer::SequenceStatus::MissingBinding);
}

TEST_CASE("Each frame samples object overrides at its own exact time", "[sequence_capture]")
{
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, plan) == SequenceCaptureStatus::Success);
    REQUIRE(plan.GetFrameCount() == FRAME_COUNT);
    REQUIRE(plan.GetScene().GetOverrideCount() == OBJECT_COUNT);
    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        const SequenceCaptureFrame frame = GetFrame(plan, ordinal);
        CHECK(frame.Time.Tick == ordinal * (sequencer::FLICKS_PER_SECOND / FRAMES_PER_SECOND));
        CHECK(frame.Time.Numerator == 0);
        const Overrides overrides = GetOverrides(plan, ordinal);
        const float32 fraction = static_cast<float32>(ordinal) / static_cast<float32>(FRAME_COUNT);
        const sequencer::SequenceTargetOverride& landmark = Find(overrides, LANDMARK_TARGET);
        CHECK(std::abs(landmark.LocalToWorld.Translation.X - (1 - 2 * fraction)) < OBJECT_TOLERANCE);
        CHECK(std::abs(landmark.LocalToWorld.Translation.Y - (1 + 1.5F * fraction)) < OBJECT_TOLERANCE);
        CHECK(landmark.LocalToWorld.Translation.Z == -5.0F);
        // The middle key at 135 degrees keeps the three-quarter turn from taking the short way back.
        const float32 angle = fraction * THREE_QUARTER_TURN;
        const sequencer::SequenceTargetOverride& near = Find(overrides, NEAR_TARGET);
        CHECK(std::abs(near.LocalToWorld.Columns[0].X - std::cos(angle)) < OBJECT_TOLERANCE);
        CHECK(std::abs(near.LocalToWorld.Columns[0].Z + std::sin(angle)) < OBJECT_TOLERANCE);
        CHECK(Find(overrides, FAR_TARGET).IsVisible == (ordinal < FRAME_COUNT / 2));
    }
    Overrides wrong;
    REQUIRE(wrong.TryResize(1) == true);
    CHECK(TryExtractSequenceCaptureOverrides(plan, 0, {wrong.GetData(), 1}) == SequenceCaptureStatus::InvalidArgument);
    CHECK(TryExtractSequenceCaptureOverrides(plan, FRAME_COUNT, {wrong.GetData(), 1}) ==
          SequenceCaptureStatus::OutOfRange);
}

TEST_CASE("Retiming one object channel leaves the camera and the other channels unchanged", "[sequence_capture]")
{
    constexpr uint64 OFFSET_FRAMES = 12;
    constexpr uint64 FRAME_TICKS = sequencer::FLICKS_PER_SECOND / FRAMES_PER_SECOND;
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan before;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, before) == SequenceCaptureStatus::Success);
    sequence_content::SequenceContentError error;
    REQUIRE(sequence_content::TryShiftSequenceKeys(TURN_TRACK_ID,
                                                   0,
                                                   ~uint64{0},
                                                   static_cast<int64>(OFFSET_FRAMES * FRAME_TICKS),
                                                   fixture.Document,
                                                   error) == sequence_content::SequenceContentStatus::Success);
    fixture.Rebuild();
    SequenceCapturePlan after;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, after) == SequenceCaptureStatus::Success);
    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        const Overrides original = GetOverrides(before, ordinal);
        const Overrides retimed = GetOverrides(after, ordinal);
        CHECK(GetFrame(before, ordinal).Camera.Pose.Position.Z == GetFrame(after, ordinal).Camera.Pose.Position.Z);
        CHECK(Find(original, LANDMARK_TARGET).LocalToWorld == Find(retimed, LANDMARK_TARGET).LocalToWorld);
        CHECK(Find(original, FAR_TARGET).IsVisible == Find(retimed, FAR_TARGET).IsVisible);
        // Keys on whole frames keep every sampled fraction exact, so the moved poses match bit for bit.
        const Overrides source = GetOverrides(before, ordinal < OFFSET_FRAMES ? 0 : ordinal - OFFSET_FRAMES);
        CHECK(Find(source, NEAR_TARGET).LocalToWorld == Find(retimed, NEAR_TARGET).LocalToWorld);
    }
}

TEST_CASE("Reframing a recorded action never changes its object poses", "[sequence_capture]")
{
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan before;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, before) == SequenceCaptureStatus::Success);
    // A second camera, a cut to it and two of its own keys: only the shot is new.
    sequence_content::SequenceContentError error;
    constexpr uint64 CUT_TICK = uint64{2} * sequencer::FLICKS_PER_SECOND;
    constexpr uint64 END_TICK = uint64{4} * sequencer::FLICKS_PER_SECOND;
    sequence_content::SequenceBindingRecord shot;
    shot.BindingId = REFRAMED_CAMERA;
    shot.Kind = sequencer::SequenceBindingKind::SequenceCamera;
    shot.Camera = fixture.Document.Bindings[0].Camera;
    REQUIRE(sequence_content::TryAddSequenceBinding(shot, fixture.Document, error) ==
            sequence_content::SequenceContentStatus::Success);
    sequence_content::SequenceTrackRecord track;
    track.TrackId = sequence_content::GetNextSequenceId(fixture.Document);
    track.BindingId = REFRAMED_CAMERA;
    track.Channel = sequencer::SequenceChannel::CameraPosition;
    sequence_content::SequenceKey key;
    key.Channel = track.Channel;
    key.Tick = CUT_TICK;
    key.PositionWorld = {2, 2, 4};
    REQUIRE(sequence_content::TryAddSequenceTrack(track, key, fixture.Document, error) ==
            sequence_content::SequenceContentStatus::Success);
    key.Tick = END_TICK;
    key.PositionWorld = {-2, 2, 4};
    REQUIRE(sequence_content::TrySetSequenceKey(track.TrackId, key, fixture.Document, error) ==
            sequence_content::SequenceContentStatus::Success);
    REQUIRE(sequence_content::TrySetSequenceCameraCut(CUT_TICK, REFRAMED_CAMERA, fixture.Document, error) ==
            sequence_content::SequenceContentStatus::Success);
    fixture.Rebuild();
    SequenceCapturePlan after;
    REQUIRE(fixture.Prepare({ .Width = 64, .Height = 36 }, after) == SequenceCaptureStatus::Success);
    CHECK(GetFrame(after, FRAME_COUNT / 2 - 1).CameraBindingId == ENTRANCE_CAMERA);
    CHECK(GetFrame(after, FRAME_COUNT / 2).CameraBindingId == REFRAMED_CAMERA);
    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        const Overrides original = GetOverrides(before, ordinal);
        const Overrides reframed = GetOverrides(after, ordinal);
        CHECK(HashSequenceOverrides({original.GetData(), original.GetSize()}) ==
              HashSequenceOverrides({reframed.GetData(), reframed.GetSize()}));
    }
}

TEST_CASE("The catalog pins the World identity and digest", "[sequence_capture]")
{
    CorridorFixture fixture;
    fixture.Catalog.ContentDigest[0] ^= 1U;
    SequenceCapturePlan plan;
    SequenceCaptureDiagnostic diagnostic;
    CHECK(fixture.Prepare({ .Width = 64, .Height = 36 }, plan, &diagnostic) == SequenceCaptureStatus::InvalidSequence);
    CHECK(diagnostic.Sequence.Status == sequencer::SequenceStatus::WorldMismatch);
}

TEST_CASE("The encoded image size follows the stored-block PNG layout", "[sequence_capture]")
{
    ludus::foundation::usize bytes = 0;
    REQUIRE(TryGetSequenceCaptureImageBytes(1, 1, bytes) == SequenceCaptureStatus::Success);
    // Signature 8, IHDR 25, IDAT 12 + zlib (2 + 5 + 5 raw bytes + 4), IEND 12.
    CHECK(bytes == 73);
    CHECK(TryGetSequenceCaptureImageBytes(0, 1, bytes) == SequenceCaptureStatus::InvalidArgument);
    CHECK(bytes == 73);
}
