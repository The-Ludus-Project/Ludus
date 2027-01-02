#include <ludus/content/sequence_content/camera_take.h>

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/tracking.hpp>
#include <ludus/gameplay/sequencer/sequence.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

using namespace ludus::content::sequence_content;
using Catch::Approx;
using ludus::content::Bytes;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace camera = ludus::gameplay::camera;
namespace foundation = ludus::foundation;
namespace identity = foundation::identity;
namespace math = foundation::math;
namespace sequencer = ludus::gameplay::sequencer;

namespace
{
constexpr uint64 SECOND = sequencer::FLICKS_PER_SECOND;
constexpr uint64 SECOND_US = 1000000;
constexpr uint64 POSE_US = 16667;
constexpr uint64 CLOCK_OFFSET_US = 81234567;
constexpr usize POSE_COUNT = 301;
constexpr float64 SHAKE_HERTZ = 7;
constexpr float64 SHAKE_METRES = 0.004;
constexpr float64 SHAKE_RADIANS = 0.006;
constexpr float64 EXACT = 1e-4;

math::Quaternion Turn(math::Vector3 axis, float64 radians)
{
    math::Quaternion rotation;
    REQUIRE(math::TryFromAxisAngle(axis, static_cast<float32>(radians), rotation) == math::MathStatus::Success);
    return rotation;
}

/// The operator walks one metre right and half a metre forward while panning left, then returns to the start mark.
camera::CameraPose GetKnownPose(float64 seconds)
{
    constexpr float64 TAKE_SECONDS = 5;
    const float64 travel = 0.5 - 0.5 * math::Cos(2 * math::kPi * seconds / TAKE_SECONDS);
    return
    {
        .Position = {travel, 0, -0.5 * travel},
        .Orientation = Turn({0, 1, 0}, 0.35 * travel),
    };
}

/// Hand shake with known frequency and amplitude, zero at the start.
camera::CameraPose Shake(const camera::CameraPose& pose, float64 seconds)
{
    const float64 wave = math::Sin(2 * math::kPi * SHAKE_HERTZ * seconds);
    return
    {
        .Position = pose.Position + math::Vector3d{0, SHAKE_METRES * wave, 0},
        .Orientation = pose.Orientation * Turn({1, 0, 0}, SHAKE_RADIANS * wave),
    };
}

/// A shaken five-second move. The tracking frame is turned and offset, so an importer cannot ignore calibration.
CameraTake MakeTake(bool isShaken)
{
    CameraTake take;
    REQUIRE(take.Device.Set("Synthetic handheld trace") == true);
    REQUIRE(take.Method.Set("Analytic walk with 7 Hz shake") == true);
    take.IsSynthetic = true;
    take.SubjectStart = {0.5, 0, -4};
    take.HasSubject = true;
    // The lens sits beside the tracked point and the device is held in portrait.
    const camera::CameraPose lensToDevice{ .Position = {0.03, 0.05, 0}, .Orientation = Turn({0, 0, 1}, 1.2) };
    const math::Quaternion startToTracking = Turn({0, 1, 0}, 2.1);
    const math::Vector3d startTracking{12, 1.4, -7};
    REQUIRE(take.Calibrations.TryAdd({1, lensToDevice}) == true);
    for (usize index = 0; index < POSE_COUNT; ++index)
    {
        const float64 seconds = static_cast<float64>(index * POSE_US) / static_cast<float64>(SECOND_US);
        const camera::CameraPose known = GetKnownPose(seconds);
        const camera::CameraPose lens = isShaken == true ? Shake(known, seconds) : known;
        CameraTakeSample sample{ .CaptureUs = CLOCK_OFFSET_US + index * POSE_US, .Origin = 1 };
        const math::Quaternion lensToTracking = startToTracking * lens.Orientation;
        math::Quaternion deviceToTracking;
        REQUIRE(math::TryNormalize(lensToTracking * math::Conjugate(lensToDevice.Orientation), deviceToTracking) ==
                math::MathStatus::Success);
        const auto widen = [](math::Vector3 value) {
            return math::Vector3d{static_cast<float64>(value.X),
                                  static_cast<float64>(value.Y),
                                  static_cast<float64>(value.Z)};
        };
        const math::Vector3 local{static_cast<float32>(lens.Position.X),
                                  static_cast<float32>(lens.Position.Y),
                                  static_cast<float32>(lens.Position.Z)};
        sample.DeviceToTracking = {
            startTracking + widen(math::Rotate(startToTracking, local)) -
                widen(math::Rotate(deviceToTracking, {0.03F, 0.05F, 0})),
            deviceToTracking,
        };
        REQUIRE(take.Samples.TryAdd(sample) == true);
    }
    for (const usize index : {usize{0}, usize{75}, usize{150}, usize{225}, POSE_COUNT - 1})
    {
        const float64 seconds = static_cast<float64>(index * POSE_US) / static_cast<float64>(SECOND_US);
        const CameraTakeMark mark
        {
            .CaptureUs = CLOCK_OFFSET_US + index * POSE_US,
            .LensToStart = GetKnownPose(seconds),
            .HasRotation = true,
        };
        REQUIRE(take.Marks.TryAdd(mark) == true);
    }
    return take;
}

CameraTakeImport MakeImport()
{
    CameraTakeImport settings;
    settings.Camera.Camera.Pose = { .Position = {100, 1.6, 20}, .Orientation = Turn({0, 1, 0}, -0.6) };
    settings.Camera.Camera.Lens =
    {
        .Projection = camera::CameraProjection::PerspectiveInfinite,
        .VerticalFov = 0.8F,
        .NearPlane = 0.1F,
    };
    settings.StartTick = SECOND;
    settings.PositionError = 0.002;
    settings.RotationError = 0.001;
    settings.MaxKeys = 4096;
    REQUIRE(settings.Camera.Label.Set("Handheld") == true);
    REQUIRE(settings.Generation.Set("v1 camera-take") == true);
    return settings;
}

/// A sequence whose own camera is selected for eight seconds.
SequenceDocument MakeDocument()
{
    SequenceDocument document;
    constexpr std::string_view ASSET = "8a2b4c6d-1e3f-4a5b-9c7d-2e4f6a8b0c1d";
    REQUIRE(identity::TryParseUuid(ASSET.data(),
                                   ASSET.size(),
                                   identity::UuidPolicy::RequireVersion4,
                                   document.Sequence.Value) == identity::UuidStatus::Success);
    document.World.HasContentDigest = true;
    document.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    document.PlaybackEndTick = 8 * SECOND;
    SequenceBindingRecord wide;
    wide.BindingId = 1;
    wide.Camera.Lens = MakeImport().Camera.Camera.Lens;
    SequenceContentError error;
    REQUIRE(TryAddSequenceBinding(wide, document, error) == SequenceContentStatus::Success);
    return document;
}

void RequireImport(const CameraTake& take,
                   const CameraTakeImport& settings,
                   SequenceDocument& inoutDocument,
                   CameraTakeReport& outReport)
{
    SequenceContentError error;
    const SequenceContentStatus status = TryImportCameraTake(take, settings, inoutDocument, outReport, error);
    INFO(error.Field.View() << ": " << error.Reason.View());
    REQUIRE(status == SequenceContentStatus::Success);
}

/// Cook, decode and prepare a document, as the packaged game does.
void PrepareCooked(const SequenceDocument& document, uint64 bindingId, sequencer::PreparedSequence& outSequence)
{
    Bytes cooked;
    SequenceContentError error;
    REQUIRE(TryCookSequence(document, cooked, error) == SequenceContentStatus::Success);
    SequenceDocument decoded;
    REQUIRE(TryDecodeSequence(cooked.Data(), decoded, error) == SequenceContentStatus::Success);
    sequencer::SequenceCameraTrack source{ .BindingId = bindingId };
    source.BaseSample = decoded.Bindings[FindSequenceBinding(decoded, bindingId)].Camera;
    for (const SequenceTrackRecord& track : decoded.Tracks)
    {
        if (track.Channel == sequencer::SequenceChannel::CameraPosition)
        {
            source.PositionKeys = {decoded.PositionKeys.GetData() + track.KeyOffset, track.KeyCount};
        }
        else
        {
            source.RotationKeys = {decoded.RotationKeys.GetData() + track.KeyOffset, track.KeyCount};
        }
    }
    REQUIRE(sequencer::TryPrepareSequence({ .Cameras = {&source, 1} }, {}, outSequence) ==
            sequencer::SequenceStatus::Success);
}

camera::CameraPose SamplePose(const sequencer::PreparedSequence& sequence, uint64 bindingId, uint64 tick)
{
    camera::CameraSample sample;
    REQUIRE(sequencer::TryEvaluateSequenceCamera(sequence, bindingId, {tick}, sample) ==
            sequencer::SequenceStatus::Success);
    return sample.Pose;
}

std::string WriteSource(const SequenceDocument& document)
{
    Bytes bytes;
    SequenceContentError error;
    REQUIRE(TryWriteSequenceSource(document, bytes, error) == SequenceContentStatus::Success);
    return {reinterpret_cast<const char*>(bytes.Data().data()), bytes.Data().size()};
}
} // namespace

TEST_CASE("A camera take document reproduces every recorded value", "[sequence][camera-take]")
{
    CameraTake take = MakeTake(true);
    take.Lens = CameraTakeLens::Device;
    take.VerticalFov = 0.9F;
    take.HasStart = true;
    take.StartToWorld.Position = {1, 2, 3};
    take.Samples[7].Origin = 0;
    take.Samples[7].DeviceToTracking = {};
    take.Marks[1].HasRotation = false;
    take.Marks[1].LensToStart.Orientation = {};
    Bytes first;
    SequenceContentError error;
    REQUIRE(TryWriteCameraTake(take, first, error) == SequenceContentStatus::Success);
    const std::string_view text{reinterpret_cast<const char*>(first.Data().data()), first.Data().size()};
    CameraTake read;
    const SequenceContentStatus status = TryReadCameraTake(text, read, error);
    INFO(error.Field.View() << ": " << error.Reason.View());
    REQUIRE(status == SequenceContentStatus::Success);
    REQUIRE(read.Samples.GetSize() == take.Samples.GetSize());
    CHECK(read.Samples[7].Origin == 0);
    CHECK(read.Samples[8].DeviceToTracking == take.Samples[8].DeviceToTracking);
    CHECK(read.Samples[8].CaptureUs == take.Samples[8].CaptureUs);
    CHECK(read.Calibrations[0].LensToDevice == take.Calibrations[0].LensToDevice);
    CHECK(read.Marks[2].LensToStart == take.Marks[2].LensToStart);
    CHECK(read.Marks[1].HasRotation == false);
    CHECK(read.VerticalFov == take.VerticalFov);
    CHECK(read.StartToWorld == take.StartToWorld);
    CHECK(read.SubjectStart == take.SubjectStart);
    Bytes second;
    REQUIRE(TryWriteCameraTake(read, second, error) == SequenceContentStatus::Success);
    CHECK(std::string_view{reinterpret_cast<const char*>(second.Data().data()), second.Data().size()} == text);
}

TEST_CASE("An invalid camera take is rejected with its field and keeps the previous take", "[sequence][camera-take]")
{
    Bytes bytes;
    SequenceContentError error;
    REQUIRE(TryWriteCameraTake(MakeTake(false), bytes, error) == SequenceContentStatus::Success);
    const std::string valid(reinterpret_cast<const char*>(bytes.Data().data()), bytes.Data().size());
    CameraTake take = MakeTake(true);
    const auto reject = [&](std::string_view from, std::string_view to, std::string_view field) {
        std::string text = valid;
        const std::string::size_type offset = text.find(from);
        REQUIRE(offset != std::string::npos);
        text.replace(offset, from.size(), to);
        INFO(from << " -> " << to);
        CHECK(TryReadCameraTake(text, take, error) != SequenceContentStatus::Success);
        CHECK(error.Field.View() == field);
        CHECK(error.Reason.View().empty() == false);
        CHECK(take.Samples.GetSize() == POSE_COUNT);
    };
    reject("\"version\": 1", "\"version\": 2", "format");
    reject("\"method\"", "\"solver\"", "device.method");
    reject("\"policy\": \"sequence\"", "\"policy\": \"phone\"", "lens.policy");
    reject("\"policy\": \"sequence\"", "\"policy\": \"device\"", "lens.vertical_fov_radians");
    reject("\"capture_us\": 81251234", "\"capture_us\": 81234567", "samples[1].capture_us");
    reject("\"origin\": 1, \"position\"", "\"origin\": 2, \"position\"", "samples[0].origin");
    reject("\"maximum_gap_us\": 100000", "\"maximum_gap_us\": 0", "device.maximum_gap_us");
    reject("\"samples\": [", "\"extra\": 1, \"samples\": [", "take.extra");
    CHECK(TryReadCameraTake(valid.substr(0, valid.size() / 2), take, error) == SequenceContentStatus::Malformed);
}

TEST_CASE("An imported take follows known positions, rotations and framing after cooking", "[sequence][camera-take]")
{
    const CameraTake take = MakeTake(false);
    const CameraTakeImport settings = MakeImport();
    SequenceDocument document = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, document, report);

    CHECK(report.TrackedCount == POSE_COUNT);
    CHECK(report.Gaps.IsEmpty() == true);
    CHECK(report.PositionKeyCount < POSE_COUNT / 4);
    CHECK(report.PositionError <= settings.PositionError);
    CHECK(report.RotationError <= settings.RotationError + EXACT);
    CHECK(report.TimingError <= 1.0 / static_cast<float64>(SECOND));
    CHECK(report.FittedScale == Approx(1).margin(EXACT));
    REQUIRE(report.Marks.GetSize() == take.Marks.GetSize());
    for (const CameraTakeMarkReport& mark : report.Marks)
    {
        CHECK(mark.IsTracked == true);
        CHECK(mark.HasFraming == true);
        CHECK(mark.Raw.Position < EXACT);
        CHECK(mark.Raw.Rotation < EXACT);
        CHECK(mark.Raw.Framing < EXACT);
    }

    sequencer::PreparedSequence playback;
    PrepareCooked(document, report.BindingId, playback);
    const camera::CameraPose& start = settings.Camera.Camera.Pose;
    // Seek backwards. Every sample must be independent of the previous one.
    for (usize index = take.Marks.GetSize(); index-- > 0;)
    {
        const CameraTakeMark& mark = take.Marks[index];
        const uint64 tick = SECOND + (mark.CaptureUs - CLOCK_OFFSET_US) * (SECOND / SECOND_US) +
                            (mark.CaptureUs - CLOCK_OFFSET_US) * (SECOND % SECOND_US) / SECOND_US;
        const camera::CameraPose pose = SamplePose(playback, report.BindingId, tick);
        const math::Vector3 offset = math::Rotate(start.Orientation,
                                                  {static_cast<float32>(mark.LensToStart.Position.X),
                                                   static_cast<float32>(mark.LensToStart.Position.Y),
                                                   static_cast<float32>(mark.LensToStart.Position.Z)});
        CHECK(pose.Position.X == Approx(start.Position.X + static_cast<float64>(offset.X)).margin(0.0021));
        CHECK(pose.Position.Y == Approx(start.Position.Y + static_cast<float64>(offset.Y)).margin(0.0021));
        CHECK(pose.Position.Z == Approx(start.Position.Z + static_cast<float64>(offset.Z)).margin(0.0021));
        CHECK(math::SameRotation(pose.Orientation, start.Orientation * mark.LensToStart.Orientation, 0.0015F) == true);
    }

    // The earlier camera is untouched and shows before and after the take.
    REQUIRE(document.CameraSelection.GetSize() == 3);
    CHECK(document.CameraSelection[0].CameraBindingId == 1);
    CHECK(document.CameraSelection[1].CameraBindingId == report.BindingId);
    CHECK(document.CameraSelection[1].StartTick == SECOND);
    CHECK(document.CameraSelection[2].CameraBindingId == 1);
    CHECK(document.CameraSelection[2].StartTick == report.LastTick + 1);
    CHECK(document.PlaybackEndTick == 8 * SECOND);
    for (const SequenceTrackRecord& track : document.Tracks)
    {
        CHECK(track.Generation.View() == "v1 camera-take");
    }
}

TEST_CASE("Raw keys reproduce the live tracking view", "[sequence][camera-take]")
{
    const CameraTake take = MakeTake(true);
    CameraTakeImport settings = MakeImport();
    settings.UnitsPerMetre = 2;
    settings.PositionError = EXACT;
    settings.RotationError = EXACT;
    SequenceDocument document = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, document, report);
    sequencer::PreparedSequence playback;
    PrepareCooked(document, report.BindingId, playback);

    camera::TrackedCamera live;
    camera::TrackingSample tracking
    {
        .Sequence = 1,
        .CaptureUs = take.Samples[0].CaptureUs,
        .DeviceToTracking = take.Samples[0].DeviceToTracking,
    };
    REQUIRE(live.Start(
                {
                    .Start = settings.Camera.Camera,
                    .LensToDevice = take.Calibrations[0].LensToDevice,
                    .UnitsPerMetre = settings.UnitsPerMetre,
                },
                tracking) == camera::CameraStatus::Success);
    for (usize index = 1; index < take.Samples.GetSize(); ++index)
    {
        tracking.Sequence = index + 1;
        tracking.CaptureUs = take.Samples[index].CaptureUs;
        tracking.DeviceToTracking = take.Samples[index].DeviceToTracking;
        camera::CameraSample shown;
        REQUIRE(live.Submit(tracking) == camera::CameraStatus::Success);
        REQUIRE(live.Present({1, tracking.CaptureUs}, shown) == camera::CameraStatus::Success);
        const uint64 ticks = ((tracking.CaptureUs - CLOCK_OFFSET_US) * SECOND + SECOND_US / 2) / SECOND_US;
        const camera::CameraPose pose = SamplePose(playback, report.BindingId, SECOND + ticks);
        CHECK(math::Distance(pose.Position, shown.Pose.Position) < 2 * EXACT);
        CHECK(math::SameRotation(pose.Orientation, shown.Pose.Orientation, 0.001F) == true);
    }
}

TEST_CASE("Stabilization removes shake, keeps both ends and reports raw and stabilized error at marks",
          "[sequence][camera-take]")
{
    CameraTake take = MakeTake(true);
    // Put the interior marks at shake peaks, a quarter period after a zero crossing.
    for (usize index = 1; index + 1 < take.Marks.GetSize(); ++index)
    {
        const float64 cycles = math::Floor(static_cast<float64>(index) * 1.2 * SHAKE_HERTZ) + 0.25;
        const uint64 offset = static_cast<uint64>(cycles / SHAKE_HERTZ * static_cast<float64>(SECOND_US));
        take.Marks[index].CaptureUs = CLOCK_OFFSET_US + offset;
        take.Marks[index].LensToStart = GetKnownPose(static_cast<float64>(offset) / static_cast<float64>(SECOND_US));
    }
    CameraTakeImport settings = MakeImport();
    settings.PositionError = 0.0005;
    settings.RotationError = 0.0005;
    SequenceDocument raw = MakeDocument();
    CameraTakeReport rawReport;
    RequireImport(take, settings, raw, rawReport);
    CHECK(rawReport.PositionChange == 0);
    settings.SmoothingUs = 250000;
    SequenceDocument stabilized = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, stabilized, report);
    CHECK(report.PositionKeyCount < rawReport.PositionKeyCount);
    CHECK(report.PositionChange > SHAKE_METRES / 2);
    CHECK(report.PositionChange < 2 * SHAKE_METRES);
    for (usize index = 1; index + 1 < report.Marks.GetSize(); ++index)
    {
        const CameraTakeMarkReport& mark = report.Marks[index];
        CHECK(mark.Raw.Position > SHAKE_METRES * 0.8);
        CHECK(mark.Raw.Rotation > SHAKE_RADIANS * 0.8);
        CHECK(mark.Stabilized.Position < mark.Raw.Position / 2);
        CHECK(mark.Stabilized.Rotation < mark.Raw.Rotation / 2);
        CHECK(mark.Stabilized.Framing < mark.Raw.Framing / 2);
    }
    sequencer::PreparedSequence rawPlayback;
    sequencer::PreparedSequence playback;
    PrepareCooked(raw, rawReport.BindingId, rawPlayback);
    PrepareCooked(stabilized, report.BindingId, playback);
    for (const uint64 tick : {report.FirstTick, report.LastTick})
    {
        CHECK(SamplePose(playback, report.BindingId, tick) == SamplePose(rawPlayback, rawReport.BindingId, tick));
    }
}

TEST_CASE("Steady motion survives stabilization at uneven sample times", "[sequence][camera-take]")
{
    CameraTake take = MakeTake(false);
    take.Marks = {};
    for (usize index = 0; index < take.Samples.GetSize(); ++index)
    {
        CameraTakeSample& sample = take.Samples[index];
        sample.CaptureUs += index % 3 * 4000;
        const float64 seconds = static_cast<float64>(sample.CaptureUs - CLOCK_OFFSET_US) / 1e6;
        sample.DeviceToTracking = { .Position = {seconds, 0, 0}, .Orientation = Turn({0, 1, 0}, 0.2 * seconds) };
    }
    CameraTakeImport settings = MakeImport();
    settings.SmoothingUs = 300000;
    SequenceDocument document = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, document, report);
    CHECK(report.PositionChange < EXACT);
    CHECK(report.RotationChange < EXACT);
}

TEST_CASE("Tracking loss cuts, recentering continues from the held shot and both stay visible",
          "[sequence][camera-take]")
{
    CameraTake take = MakeTake(true);
    constexpr usize LOST = 100;
    constexpr usize RESUMED = 130;
    constexpr usize RECENTERED = 200;
    for (usize index = LOST; index < RESUMED; ++index)
    {
        take.Samples[index].Origin = 0;
    }
    // ARKit restarts in an unrelated coordinate frame.
    REQUIRE(take.Calibrations.TryAdd({2, take.Calibrations[0].LensToDevice}) == true);
    const math::Quaternion turned = Turn({0, 1, 0}, 1);
    for (usize index = RECENTERED; index < POSE_COUNT; ++index)
    {
        CameraTakeSample& sample = take.Samples[index];
        sample.Origin = 2;
        const math::Vector3 position = math::Rotate(turned,
                                                    {static_cast<float32>(sample.DeviceToTracking.Position.X),
                                                     static_cast<float32>(sample.DeviceToTracking.Position.Y),
                                                     static_cast<float32>(sample.DeviceToTracking.Position.Z)});
        sample.DeviceToTracking.Position = {static_cast<float64>(position.X) + 50,
                                            static_cast<float64>(position.Y),
                                            static_cast<float64>(position.Z)};
        REQUIRE(math::TryNormalize(turned * sample.DeviceToTracking.Orientation, sample.DeviceToTracking.Orientation) ==
                math::MathStatus::Success);
    }
    take.Marks[1].CaptureUs = take.Samples[115].CaptureUs;
    CameraTakeImport settings = MakeImport();
    settings.SmoothingUs = 200000;
    SequenceDocument document = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, document, report);

    REQUIRE(report.Gaps.GetSize() == 2);
    CHECK(report.Gaps[0].Kind == CameraTakeBreak::TrackingLost);
    CHECK(report.Gaps[1].Kind == CameraTakeBreak::Recentered);
    CHECK(report.Marks[1].IsTracked == false);
    sequencer::PreparedSequence playback;
    PrepareCooked(document, report.BindingId, playback);
    const camera::CameraPose held = SamplePose(playback, report.BindingId, report.Gaps[0].FirstTick);
    // The camera never glides through the gap: it holds to the last tick, then shows the measured pose.
    CHECK(SamplePose(playback, report.BindingId, report.Gaps[0].LastTick - 1) == held);
    const camera::CameraPose resumed = SamplePose(playback, report.BindingId, report.Gaps[0].LastTick);
    CHECK(math::Distance(resumed.Position, held.Position) > 0.1);
    const camera::CameraPose before = SamplePose(playback, report.BindingId, report.Gaps[1].FirstTick);
    CHECK(math::Distance(SamplePose(playback, report.BindingId, report.Gaps[1].LastTick).Position, before.Position) <
          EXACT);
    // Each resumption is a camera selection boundary, which the timeline draws as a cut.
    REQUIRE(document.CameraSelection.GetSize() == 5);
    CHECK(document.CameraSelection[2].StartTick == report.Gaps[0].LastTick);
    CHECK(document.CameraSelection[3].StartTick == report.Gaps[1].LastTick);

    // A silent dropout is found from the sample times.
    take = MakeTake(false);
    take.Samples.RemoveRange(50, 70);
    document = MakeDocument();
    RequireImport(take, MakeImport(), document, report);
    REQUIRE(report.Gaps.GetSize() == 1);
    CHECK(report.Gaps[0].Kind == CameraTakeBreak::Interval);
}

TEST_CASE("Marks calibrate a scaled tracker without changing the artistic scale", "[sequence][camera-take]")
{
    CameraTake take = MakeTake(false);
    for (CameraTakeSample& sample : take.Samples)
    {
        sample.DeviceToTracking.Position = sample.DeviceToTracking.Position * 0.9;
    }
    CameraTakeImport settings = MakeImport();
    settings.UnitsPerMetre = 3;
    SequenceDocument document = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, document, report);
    CHECK(report.FittedScale == Approx(1 / 0.9).epsilon(0.02));
    CHECK(report.Marks[2].Raw.Position > 0.05);
    settings.TrackingScale = 1 / 0.9;
    document = MakeDocument();
    RequireImport(take, settings, document, report);
    CHECK(report.Marks[2].Raw.Position < EXACT);
    CHECK(report.FittedScale == Approx(1 / 0.9).epsilon(EXACT));
}

TEST_CASE("The handheld fixture stays within its declared limits at every mark", "[sequence][camera-take]")
{
    // The accuracy table in docs/architecture/phone-performance-capture.md reports these values.
    constexpr float64 POSITION_METRES = 0.005;
    // Recentering holds the last pose for one sample, so the rest of the move keeps that offset.
    constexpr float64 RECENTRED_METRES = 0.015;
    constexpr float64 ROTATION_RADIANS = 0.005;
    constexpr float64 FRAMING = 0.005;
    constexpr uint64 RECENTRED_US = 16500000;
    foundation::filesystem::Directory directory;
    foundation::filesystem::File file;
    REQUIRE(directory.Open(LUDUS_CAMERA_TAKE_FIXTURE_DIR).Succeeded() == true);
    REQUIRE(directory.OpenRead("handheld-dolly.camera-take.json", file).Succeeded() == true);
    foundation::Array<foundation::uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    REQUIRE(file.ReadAt(0, {bytes.GetData(), bytes.GetSize()}).BytesRead == bytes.GetSize());
    CameraTake take;
    SequenceContentError error;
    const SequenceContentStatus status =
        TryReadCameraTake({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, take, error);
    INFO(error.Field.View() << ": " << error.Reason.View());
    REQUIRE(status == SequenceContentStatus::Success);
    CHECK(take.IsSynthetic == true);

    CameraTakeImport settings = MakeImport();
    SequenceDocument trial = MakeDocument();
    CameraTakeReport report;
    RequireImport(take, settings, trial, report);
    CHECK(report.FittedScale == Approx(1 / 0.985).margin(0.002));
    settings.TrackingScale = report.FittedScale;
    settings.SmoothingUs = 200000;
    SequenceDocument document = MakeDocument();
    RequireImport(take, settings, document, report);
    REQUIRE(report.Gaps.GetSize() == 2);
    REQUIRE(report.Marks.GetSize() == take.Marks.GetSize());
    float64 rawSquared = 0;
    float64 stabilizedSquared = 0;
    for (usize i = 0; i < report.Marks.GetSize(); ++i)
    {
        const CameraTakeMarkReport& mark = report.Marks[i];
        INFO("Mark " << take.Marks[i].Label.View() << ": raw " << mark.Raw.Position * 1000 << " mm "
                     << math::RadiansToDegrees(mark.Raw.Rotation) << " deg " << mark.Raw.Framing * 100
                     << " % of frame, stabilized " << mark.Stabilized.Position * 1000 << " mm "
                     << math::RadiansToDegrees(mark.Stabilized.Rotation) << " deg " << mark.Stabilized.Framing * 100
                     << " % of frame");
        CHECK(mark.IsTracked == true);
        CHECK(mark.HasFraming == true);
        const bool isRecentred = take.Marks[i].CaptureUs >= RECENTRED_US;
        CHECK(mark.Raw.Position < (isRecentred == true ? RECENTRED_METRES : POSITION_METRES));
        CHECK(mark.Stabilized.Position < (isRecentred == true ? RECENTRED_METRES : POSITION_METRES));
        CHECK(mark.Raw.Rotation < ROTATION_RADIANS);
        CHECK(mark.Stabilized.Rotation < ROTATION_RADIANS);
        CHECK(mark.Stabilized.Framing < FRAMING);
        rawSquared += isRecentred == true ? 0 : mark.Raw.Position * mark.Raw.Position;
        stabilizedSquared += isRecentred == true ? 0 : mark.Stabilized.Position * mark.Stabilized.Position;
    }
    CHECK(stabilizedSquared < rawSquared);
}

TEST_CASE("The first camera of a sequence and a long take cover the whole playback range", "[sequence][camera-take]")
{
    SequenceDocument document = MakeDocument();
    SequenceContentError error;
    REQUIRE(TryRemoveSequenceBinding(1, document, error) == SequenceContentStatus::Success);
    REQUIRE(TrySetSequencePlaybackRange(0, 2 * SECOND, document, error) == SequenceContentStatus::Success);
    CameraTake take = MakeTake(false);
    take.Lens = CameraTakeLens::Device;
    take.VerticalFov = 1.1F;
    CameraTakeReport report;
    RequireImport(take, MakeImport(), document, report);
    CHECK(document.PlaybackEndTick == report.LastTick + 1);
    REQUIRE(document.CameraSelection.GetSize() == 1);
    CHECK(document.Bindings[0].Camera.Lens.VerticalFov == take.VerticalFov);
}

TEST_CASE("A rejected import preserves the sequence and names the repair", "[sequence][camera-take]")
{
    const CameraTake take = MakeTake(true);
    SequenceDocument document = MakeDocument();
    const std::string before = WriteSource(document);
    CameraTakeReport report;
    SequenceContentError error;
    const auto reject = [&](const CameraTakeImport& settings, std::string_view field) {
        CHECK(TryImportCameraTake(take, settings, document, report, error) != SequenceContentStatus::Success);
        CHECK(error.Field.View() == field);
        CHECK(error.Reason.View().empty() == false);
        CHECK(WriteSource(document) == before);
    };
    CameraTakeImport settings = MakeImport();
    settings.MaxKeys = 20;
    reject(settings, "camera take.keys");
    CHECK(report.PositionKeyCount + report.RotationKeyCount > settings.MaxKeys);
    settings = MakeImport();
    settings.TrackingScale = 0;
    reject(settings, "camera take.scale");
    settings = MakeImport();
    settings.StartTick = 8 * SECOND;
    reject(settings, "camera take.start");
    settings = MakeImport();
    settings.Camera.Camera.Lens.Projection = camera::CameraProjection::OrthographicFinite;
    reject(settings, "camera take.camera");
    settings = MakeImport();
    settings.SmoothingUs = MAX_CAMERA_TAKE_SMOOTHING_US + 1;
    reject(settings, "camera take.stabilization");

    SequenceTimebaseConflict conflict;
    REQUIRE(TryConvertSequenceTimebase(24, document, conflict, error) == SequenceContentStatus::Success);
    settings = MakeImport();
    settings.StartTick = 24;
    CHECK(TryImportCameraTake(take, settings, document, report, error) == SequenceContentStatus::InvalidSequence);
    CHECK(error.Field.View() == "samples[1]");
}
