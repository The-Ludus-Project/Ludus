#include "capture_fixture.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::runtime::sequence_capture;
using namespace ludus::runtime::sequence_capture::test;
namespace sequencer = ludus::gameplay::sequencer;
namespace camera = ludus::gameplay::camera;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;

namespace
{
constexpr uint64 FRAME_COUNT = 96;
constexpr uint64 CUT_ORDINAL = 48;
constexpr uint64 TICKS_PER_FRAME = 2000;
constexpr uint64 ENTRANCE_CAMERA = 1;
constexpr uint64 TARGET_CAMERA = 2;
constexpr float64 POSITION_TOLERANCE = 1e-9;
constexpr float32 FOV_TOLERANCE = 1e-6F;

SequenceCaptureFrame GetFrame(const SequenceCapturePlan& plan, uint64 ordinal)
{
    SequenceCaptureFrame frame;
    REQUIRE(TryGetSequenceCaptureFrame(plan, ordinal, frame) == SequenceCaptureStatus::Success);
    return frame;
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

TEST_CASE("An enabled object track is unsupported rather than ignored", "[sequence_capture]")
{
    CorridorFixture fixture(WithObjectTrack{ .IsEnabled = true });
    SequenceCapturePlan plan;
    SequenceCaptureDiagnostic diagnostic;
    CHECK(fixture.Prepare({ .Width = 64, .Height = 36 }, plan, &diagnostic) ==
          SequenceCaptureStatus::UnsupportedAnimation);
    CHECK(diagnostic.Status == SequenceCaptureStatus::UnsupportedAnimation);
    CHECK(diagnostic.TrackId == OBJECT_TRACK_ID);
    CHECK(plan.IsPrepared() == false);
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
