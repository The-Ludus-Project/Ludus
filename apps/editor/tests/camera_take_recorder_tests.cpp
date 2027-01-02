#include "internal/camera_take_recorder.h"

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/sequencer/binding.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace camera = gameplay::camera;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
constexpr uint64 WORLD = 1;
constexpr uint64 POSE_US = 16667;

/// A handheld pose in a tracking frame that restarts at every origin.
camera::CameraPose MakeDevicePose(usize index, uint64 origin)
{
    const float64 time = static_cast<float64>(index) / 60;
    math::Quaternion turn;
    math::Quaternion portrait;
    REQUIRE(math::TryFromAxisAngle({0, 1, 0},
                                   static_cast<float32>(0.3 * math::Sin(time)) + static_cast<float32>(origin),
                                   turn) == math::MathStatus::Success);
    REQUIRE(math::TryFromAxisAngle({0, 0, 1}, math::DegreesToRadians(90.0F), portrait) == math::MathStatus::Success);
    return
    {
        .Position = {math::Sin(time), 0.1 * time, static_cast<float64>(origin) * 5 - 0.4 * time},
        .Orientation = turn * portrait,
    };
}
} // namespace

TEST_CASE("A recorded take replays the live tracked shot through loss and recentering without the device",
          "[editor][virtual-camera][tracker][camera-take]")
{
    constexpr usize RECORD_START = 20;
    constexpr usize LOST = 90;
    constexpr usize RESUMED = 110;
    constexpr usize END = 200;
    camera::CameraSample primary;
    primary.Pose.Position = {40, 2, -7};
    REQUIRE(math::TryFromAxisAngle({0, 1, 0}, 0.8F, primary.Pose.Orientation) == math::MathStatus::Success);
    primary.Lens =
    {
        .Projection = camera::CameraProjection::PerspectiveInfinite,
        .VerticalFov = 0.8F,
        .NearPlane = 0.1F,
    };
    LiveCamera live;
    CameraTakeRecorder recorder;
    LiveMeasurement measurement;
    measurement.UncertaintyUs = 400;
    Array<camera::CameraPose> shown;
    Array<uint64> times;
    camera::CameraSample shot = primary;
    for (usize index = 0; index < END; ++index)
    {
        const uint64 origin = index < RESUMED ? 1 : 2;
        measurement.Sample.Stream.Origin = origin;
        measurement.Sample.Sequence = index + 1;
        measurement.Sample.CaptureUs = 5000000 + index * POSE_US;
        measurement.Sample.DeviceToTracking = MakeDevicePose(index, origin);
        measurement.NowUs = measurement.Sample.CaptureUs + 1000;
        if (index == LOST)
        {
            live.Hold();
            recorder.Lose();
            recorder.Lose();
        }
        if (index == 0)
        {
            REQUIRE(live.Calibrate(primary, WORLD, measurement) == true);
        }
        else if (index == RESUMED)
        {
            REQUIRE(live.Rebase(shot, WORLD, measurement) == true);
            REQUIRE(recorder.Calibrate(live.GetLensToDevice()) == true);
        }
        if (index == RECORD_START)
        {
            // Recording can begin long after calibration.
            REQUIRE(recorder.Start("Synthetic", "Analytic walk") == true);
            REQUIRE(recorder.Calibrate(live.GetLensToDevice()) == true);
        }
        if (live.IsTracking() == false)
        {
            continue;
        }
        REQUIRE(live.Present(measurement, WORLD, shot) == true);
        REQUIRE(recorder.Record(measurement, shot) == true);
        REQUIRE(recorder.Record(measurement, shot) == true);
        if (index >= RECORD_START)
        {
            REQUIRE(shown.TryAdd(shot.Pose) == true);
            REQUIRE(times.TryAdd(measurement.Sample.CaptureUs) == true);
        }
    }
    CHECK(recorder.Mark(recorder.GetLastCaptureUs(), {1, 0, 0}) == true);
    CHECK(recorder.Mark(recorder.GetLastCaptureUs(), {1, 0, 0}) == false);
    recorder.Stop();
    CHECK(recorder.IsRecording() == false);
    CHECK(recorder.GetTake().Samples.GetSize() == shown.GetSize() + 1);
    CHECK(recorder.GetTake().TimingUncertaintyUs == measurement.UncertaintyUs);

    content::Bytes bytes;
    sequence::SequenceContentError error;
    const sequence::SequenceContentStatus written = sequence::TryWriteCameraTake(recorder.GetTake(), bytes, error);
    INFO(error.Field.View() << ": " << error.Reason.View());
    REQUIRE(written == sequence::SequenceContentStatus::Success);
    sequence::CameraTake take;
    REQUIRE(sequence::TryReadCameraTake({reinterpret_cast<const char*>(bytes.Data().data()), bytes.Data().size()},
                                        take,
                                        error) == sequence::SequenceContentStatus::Success);

    sequence::CameraTakeImport settings;
    settings.Camera.Camera = primary;
    settings.Camera.Camera.Pose = take.StartToWorld;
    settings.PositionError = 0.0005;
    settings.RotationError = 0.0005;
    settings.MaxKeys = 4096;
    sequence::SequenceDocument document;
    constexpr std::string_view ASSET = "0a6d1a7e-9a52-4f4f-9d0b-4b8cf0a6b6c2";
    REQUIRE(identity::TryParseUuid(ASSET.data(),
                                   ASSET.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   document.Sequence.Value) == identity::UuidStatus::Success);
    document.World.HasContentDigest = true;
    document.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    document.PlaybackEndTick = 1;
    sequence::CameraTakeReport report;
    REQUIRE(sequence::TryImportCameraTake(take, settings, document, report, error) ==
            sequence::SequenceContentStatus::Success);
    REQUIRE(report.Gaps.GetSize() == 1);
    sequence::SequenceDefinitionView definition;
    sequencer::PreparedSequencePlan plan;
    sequencer::SequenceDiagnostic diagnostic;
    sequencer::SequenceSceneCatalog catalog;
    catalog.HasContentDigest = true;
    REQUIRE(sequence::TryMakeSequenceDefinition(document, definition) == sequence::SequenceContentStatus::Success);
    REQUIRE(sequencer::TryPrepareSequencePlan(definition.GetDefinition(),
                                              catalog,
                                              sequence::GetSequenceContentLimits(),
                                              plan,
                                              diagnostic) == sequencer::SequenceStatus::Success);
    for (usize index = 0; index < shown.GetSize(); ++index)
    {
        const uint64 tick = ((times[index] - times[0]) * sequencer::FLICKS_PER_SECOND + 500000) / 1000000;
        camera::CameraSample replayed;
        REQUIRE(sequencer::TryEvaluateSequenceCamera(plan.GetSequence(), report.BindingId, {tick}, replayed) ==
                sequencer::SequenceStatus::Success);
        CHECK(math::Distance(replayed.Pose.Position, shown[index].Position) < 0.001);
        CHECK(math::SameRotation(replayed.Pose.Orientation, shown[index].Orientation, 0.002F) == true);
    }
}

TEST_CASE("A take recorder stops at its limits and keeps what it measured",
          "[editor][virtual-camera][tracker][camera-take]")
{
    CameraTakeRecorder recorder;
    camera::CameraSample shot;
    LiveMeasurement measurement;
    measurement.Sample.CaptureUs = 1;
    CHECK(recorder.Record(measurement, shot) == true);
    CHECK(recorder.GetTake().Samples.IsEmpty() == true);
    REQUIRE(recorder.Start("Synthetic", "Still") == true);
    for (usize index = 0; index < sequence::MAX_CAMERA_TAKE_CALIBRATIONS; ++index)
    {
        REQUIRE(recorder.Calibrate({}) == true);
    }
    REQUIRE(recorder.Record(measurement, shot) == true);
    measurement.Sample.CaptureUs += sequence::MAX_CAMERA_TAKE_DURATION_US + 1;
    CHECK(recorder.Record(measurement, shot) == false);
    CHECK(recorder.IsRecording() == false);
    CHECK(recorder.GetTake().Samples.GetSize() == 1);

    REQUIRE(recorder.Start("Synthetic", "Still") == true);
    CHECK(recorder.GetTake().Samples.IsEmpty() == true);
    for (usize index = 0; index < sequence::MAX_CAMERA_TAKE_CALIBRATIONS; ++index)
    {
        REQUIRE(recorder.Calibrate({}) == true);
    }
    CHECK(recorder.Calibrate({}) == false);
    CHECK(recorder.IsRecording() == false);
}
} // namespace ludus::editor
