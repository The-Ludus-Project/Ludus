#include <ludus/gameplay/sequencer/camera_rail.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::gameplay::sequencer;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace foundation = ludus::foundation;
namespace geometry = foundation::geometry;
namespace math = foundation::math;

namespace
{
constexpr uint64 EPOCH = uint64{1} << 55;
constexpr uint64 TICKS_PER_SECOND = 8;
constexpr uint64 FIRST_CAMERA = 1;
constexpr uint64 SECOND_CAMERA = 2;
constexpr uint64 PATH_REVISION = 41;
constexpr uint64 CAMERA_REVISION = 52;
constexpr usize SHOT_COUNT = 2;
constexpr usize ENDPOINT_COUNT = 2;
constexpr usize KEY_COUNT = 3;
constexpr usize TIMING_KEY_COUNT = 4;
constexpr float64 WORLD_ORIGIN_X = 1.0e12;
constexpr float64 DISTANCE_TOLERANCE = 0.001;
constexpr float64 POSITION_TOLERANCE = 0.002;
constexpr float32 ROTATION_TOLERANCE = 2.0e-5F;
constexpr float32 ANGULAR_VELOCITY_TOLERANCE = 0.001F;
constexpr float32 QUARTER_TURN_COMPONENT = 0.7071067811865476F;
constexpr math::Vector3 FORWARD_LOCAL{0, 0, -1};
constexpr math::Vector3 UP_LOCAL{0, 1, 0};
constexpr geometry::WorkLimits FIXTURE_LIMITS
{
    .MaxSpans = 16,
    .MaxLeaves = 4096,
    .MaxDepth = 30,
    .MaxSubdivisions = 8192,
    .MaxPreparedBytes = 1U << 20U,
};
constexpr geometry::PathPreparation PATH_PREPARATION
{
    .Tolerance =
    {
        .PositionError = 0.0001,
        .DistanceError = DISTANCE_TOLERANCE,
        .TangentAngleError = 0.001,
        .ProjectionGap = 0.001,
        .ContinuityPosition = 0.000001,
        .NormalAngleError = 0.01,
        .CoincidenceDistance = 0.000001,
    },
    .Limits = FIXTURE_LIMITS,
};
constexpr geometry::DistancePreparation DISTANCE_PREPARATION{ .Limits = FIXTURE_LIMITS };

void PrepareParabola(uint64 revision, float64 originX, geometry::PreparedPath& outPath)
{
    // P(u) = origin + (3u, 3u², 0). The integer controls survive narrowing exactly.
    const geometry::PathSpanSource span
    {
        .Control = {{{originX, 0, 0}, {originX + 1, 0, 0}, {originX + 2, 1, 0}, {originX + 3, 3, 0}}},
    };
    const geometry::PathSource source{ .Origin = {originX, 0, 0}, .Spans = {&span, 1}, .Revision = revision };
    REQUIRE(geometry::TryPreparePath(source, PATH_PREPARATION, outPath, nullptr) == geometry::GeometryStatus::Success);
}

void PrepareRail(uint64 revision, float64 originX, PreparedCameraRail& outRail, bool shouldBuildFrames = false)
{
    geometry::PreparedPath path;
    PrepareParabola(revision, originX, path);
    const geometry::FramePreparation frames{ .SeedUp = {0, 1, 0}, .Limits = FIXTURE_LIMITS };
    REQUIRE(TryPrepareCameraRail(foundation::Move(path),
                                 DISTANCE_PREPARATION,
                                 shouldBuildFrames ? &frames : nullptr,
                                 outRail) == geometry::GeometryStatus::Success);
    REQUIRE(path.IsEmpty() == true);
    REQUIRE(outRail.IsPrepared() == true);
}

void PreparePlan(foundation::BorrowedView<const SequenceRotationKey> rotationKeys,
                 PreparedSequencePlan& outPlan,
                 bool shouldAddPositionKeys = false)
{
    const uint64 cut = EPOCH + 4 * TICKS_PER_SECOND;
    const uint64 end = cut + 2 * TICKS_PER_SECOND;
    foundation::StaticArray<SequenceBinding, SHOT_COUNT> bindings{{
    {
        .BindingId = FIRST_CAMERA,
    },
                                                                   {
                                                                       .BindingId = SECOND_CAMERA,
                                                                   }}};
    bindings[0].Camera.DiscontinuityRevision = CAMERA_REVISION;
    bindings[1].Camera.Pose.Position = {0, 0, 8};

    const SequencePositionKey position{EPOCH, {0, 1, 2}};
    ludus::gameplay::camera::CameraLens wideLens;
    wideLens.VerticalSpan = 10.0F;
    ludus::gameplay::camera::CameraLens narrowLens = wideLens;
    narrowLens.VerticalSpan = 5.0F;
    const foundation::StaticArray<SequenceLensKey, ENDPOINT_COUNT> lenses{{{EPOCH, wideLens}, {cut, narrowLens}}};
    const foundation::StaticArray<SequenceTrack, KEY_COUNT> tracks{{
        { .TrackId = 1, .BindingId = FIRST_CAMERA, .Channel = SequenceChannel::CameraLens, .LensKeys = lenses },
        {
            .TrackId = 2,
            .BindingId = FIRST_CAMERA,
            .Channel = SequenceChannel::CameraRotation,
            .RotationKeys = rotationKeys,
        },
        {
            .TrackId = 3,
            .BindingId = FIRST_CAMERA,
            .Channel = SequenceChannel::CameraPosition,
            .PositionKeys = {&position, 1},
        },
    }};
    const foundation::StaticArray<SequenceCameraInterval, SHOT_COUNT> intervals{{
        {EPOCH, cut, FIRST_CAMERA},
        {cut, end, SECOND_CAMERA},
    }};
    const SequenceDefinition definition
    {
        .TicksPerSecond = static_cast<foundation::uint32>(TICKS_PER_SECOND),
        .PlaybackStartTick = EPOCH,
        .PlaybackEndTick = end,
        .Bindings = bindings,
        .Tracks = {tracks.GetData(), shouldAddPositionKeys ? tracks.GetSize() : tracks.GetSize() - 1},
        .CameraSelection = intervals,
    };
    SequenceDiagnostic diagnostic;
    REQUIRE(TryPrepareSequencePlan(definition, {}, {}, outPlan, diagnostic) == SequenceStatus::Success);
}

constexpr SequenceRotationKey BASE_ROTATION{EPOCH, {}};

SequenceRailCameraSample Evaluate(const PreparedSequencePlan& plan, const SequenceRailShot& shot, SequenceTime time)
{
    const foundation::StaticArray<SequenceRailShot, SHOT_COUNT> shots{{shot, {}}};
    SequenceRailCameraSample sample;
    REQUIRE(TryEvaluateSequenceRailCamera(plan, time, false, shots, sample) == SequenceStatus::Success);
    return sample;
}

float64 GetParabolaDistance(float64 parameter)
{
    return 1.5 * parameter * std::sqrt(1.0 + 4.0 * parameter * parameter) + 0.75 * std::asinh(2.0 * parameter);
}

void CheckParabolaPosition(math::Vector3d positionWorld, float64 distance)
{
    float64 first = 0.0;
    float64 end = 1.0;
    constexpr usize REFERENCE_ITERATIONS = 48;
    for (usize iteration = 0; iteration < REFERENCE_ITERATIONS; ++iteration)
    {
        const float64 middle = (first + end) * 0.5;
        if (GetParabolaDistance(middle) < distance)
        {
            first = middle;
        }
        else
        {
            end = middle;
        }
    }
    const float64 parameter = (first + end) * 0.5;
    CHECK(std::abs(positionWorld.X - (WORLD_ORIGIN_X + 3.0 * parameter)) < POSITION_TOLERANCE);
    CHECK(std::abs(positionWorld.Y - 3.0 * parameter * parameter) < POSITION_TOLERANCE);
    CHECK(positionWorld.Z == 0);
}

math::Vector3 RotateWorldReference(math::Vector3 value, math::Vector3 unitAxisWorld, float64 angle)
{
    const float32 cosine = static_cast<float32>(std::cos(angle));
    const float32 sine = static_cast<float32>(std::sin(angle));
    return value * cosine + math::Cross(unitAxisWorld, value) * sine +
           unitAxisWorld * (math::Dot(unitAxisWorld, value) * (1.0F - cosine));
}

struct ExpectedCameraAxes final
{
    math::Vector3 ForwardWorld;
    math::Vector3 UpWorld;
};

void CheckAxes(math::Quaternion orientation, const ExpectedCameraAxes& expected)
{
    CHECK(math::Length(math::Rotate(orientation, FORWARD_LOCAL) - expected.ForwardWorld) < ROTATION_TOLERANCE);
    CHECK(math::Length(math::Rotate(orientation, UP_LOCAL) - expected.UpWorld) < ROTATION_TOLERANCE);
}

math::Vector3 EstimateAngularVelocityWorld(math::Quaternion before, math::Quaternion after, float64 seconds)
{
    const math::Quaternion change = after * math::Conjugate(before);
    const math::Vector3 vector{change.X, change.Y, change.Z};
    const float64 length = static_cast<float64>(math::Length(vector));
    const float32 factor =
        static_cast<float32>((2.0 * std::atan2(length, static_cast<float64>(change.W))) / (seconds * length));
    return vector * factor;
}
} // namespace

TEST_CASE("Rail distance separates constant speed and authored pacing on one curved revision",
          "[sequencer][camera-rail]")
{
    PreparedCameraRail rail;
    PrepareRail(PATH_REVISION, WORLD_ORIGIN_X, rail);
    CHECK(std::abs(rail.GetLength() - GetParabolaDistance(1.0)) < DISTANCE_TOLERANCE);
    PreparedSequencePlan plan;
    PreparePlan({&BASE_ROTATION, 1}, plan);

    const foundation::StaticArray<geometry::TrackKey, TIMING_KEY_COUNT> keys{{
        {0, 0, 2, 2, geometry::TrackInterpolation::Hermite},
        {1, 1.5F, 0.5F, 0.5F, geometry::TrackInterpolation::Hermite},
        {2, 2, 0.5F, 0.5F, geometry::TrackInterpolation::Hermite},
        {3, 3.5F, 2, 2},
    }};
    geometry::PreparedTrack timing;
    REQUIRE(geometry::TryPrepareTrack(keys, FIXTURE_LIMITS, timing, nullptr) == geometry::GeometryStatus::Success);
    const SequenceRailShot constant{ .RailOrNull = &rail, .Speed = 1 };
    const SequenceRailShot paced{ .RailOrNull = &rail, .TimingOrNull = &timing };
    const SequenceRailCameraSample directSeek = Evaluate(plan, paced, {EPOCH + 2 * TICKS_PER_SECOND});

    struct Probe
    {
        uint64 Ticks;
        float64 Distance;
        float64 Speed;
    };
    // Exact distances and derivatives from the authored Hermite polynomials at these times.
    constexpr usize PROBE_COUNT = 9;
    const foundation::StaticArray<Probe, PROBE_COUNT> probes{{
        {0, 0.0, 2.0},
        {7, 1.4150390625, 0.8515625},
        {8, 1.5, 0.5},
        {9, 1.5625, 0.5},
        {15, 1.9375, 0.5},
        {16, 2.0, 0.5},
        {17, 2.0849609375, 0.8515625},
        {20, 2.5625, 1.625},
        {24, 3.5, 2.0},
    }};
    for (const Probe& probe : probes)
    {
        CAPTURE(probe.Ticks);
        const SequenceTime time{EPOCH + probe.Ticks};
        const SequenceRailCameraSample control = Evaluate(plan, constant, time);
        const SequenceRailCameraSample authored = Evaluate(plan, paced, time);
        const float64 controlDistance = static_cast<float64>(probe.Ticks) / TICKS_PER_SECOND;
        CHECK(control.RequestedDistance == controlDistance);
        CHECK(control.RequestedSpeed == 1.0);
        CHECK(std::abs(authored.RequestedDistance - probe.Distance) < 1.0e-6);
        CHECK(std::abs(authored.RequestedSpeed - probe.Speed) < 1.0e-6);
        CHECK(control.PathRevision == PATH_REVISION);
        CHECK(authored.PathRevision == control.PathRevision);
        CHECK(authored.Camera.Pose.Orientation == control.Camera.Pose.Orientation);
        CHECK(authored.Camera.Lens == control.Camera.Lens);
        CheckParabolaPosition(control.Camera.Pose.Position, controlDistance);
        CheckParabolaPosition(authored.Camera.Pose.Position, probe.Distance);
        if (probe.Ticks == 2 * TICKS_PER_SECOND)
        {
            CHECK(authored.Camera.Pose == directSeek.Camera.Pose);
        }
    }

    const SequenceRailCameraSample distanceOneAndHalf = Evaluate(plan, constant, {EPOCH + 12});
    CHECK(distanceOneAndHalf.Camera.Pose.Position == Evaluate(plan, paced, {EPOCH + 8}).Camera.Pose.Position);
    CHECK(Evaluate(plan, constant, {EPOCH + 28}).Camera.Pose.Position ==
          Evaluate(plan, paced, {EPOCH + 24}).Camera.Pose.Position);

    const SequenceRailCameraSample fractional = Evaluate(plan, paced, {EPOCH + 8, 1, 2});
    CHECK(fractional.RequestedDistance == 1.53125);
    CheckParabolaPosition(fractional.Camera.Pose.Position, 1.53125);
    CHECK(Evaluate(plan, constant, {EPOCH + 12, 1, 4}).Camera.Pose.Position == fractional.Camera.Pose.Position);

    for (const uint64 keyTick : {EPOCH + TICKS_PER_SECOND, EPOCH + 2 * TICKS_PER_SECOND})
    {
        const SequenceRailCameraSample before = Evaluate(plan, paced, {keyTick - 1, 1023, 1024});
        const SequenceRailCameraSample after = Evaluate(plan, paced, {keyTick, 1, 1024});
        CHECK(std::abs(before.RequestedSpeed - after.RequestedSpeed) < 0.001);
    }
}

TEST_CASE("Rail rotation follows physical shortest arcs with a world angular-velocity corner",
          "[sequencer][camera-rail]")
{
    const float32 component = QUARTER_TURN_COMPONENT;
    const foundation::StaticArray<SequenceRotationKey, KEY_COUNT> keys{{
        {EPOCH, {component, 0, 0, component}},
        {EPOCH + TICKS_PER_SECOND, {0, component, 0, component}},
        {EPOCH + 2 * TICKS_PER_SECOND, {0, 0, component, component}},
    }};
    foundation::StaticArray<SequenceRotationKey, KEY_COUNT> signChanged = keys;
    signChanged[1].Value = {0, -component, 0, -component};
    PreparedSequencePlan plan;
    PreparedSequencePlan equivalent;
    PreparePlan(keys, plan);
    PreparePlan(signChanged, equivalent);
    PreparedCameraRail rail;
    PrepareRail(PATH_REVISION, WORLD_ORIGIN_X, rail);
    const SequenceRailShot shot{ .RailOrNull = &rail, .Speed = 1 };
    const SequenceRailCameraSample directSeek = Evaluate(plan, shot, {EPOCH + TICKS_PER_SECOND, 1, 2});

    const float32 axisComponent = static_cast<float32>(1.0 / std::sqrt(3.0));
    const math::Vector3 incomingAxisWorld{-axisComponent, axisComponent, axisComponent};
    const math::Vector3 outgoingAxisWorld{axisComponent, -axisComponent, axisComponent};
    const math::Vector3 startForwardWorld{0, 1, 0};
    const math::Vector3 startUpWorld{0, 0, 1};
    const math::Vector3 middleForwardWorld{-1, 0, 0};
    const math::Vector3 middleUpWorld{0, 1, 0};
    const float64 turningRate = 2.0 * std::acos(-1.0) / 3.0;
    for (uint64 tick = 0; tick <= 2 * TICKS_PER_SECOND; ++tick)
    {
        const SequenceTime time{EPOCH + tick};
        const math::Quaternion orientation = Evaluate(plan, shot, time).Camera.Pose.Orientation;
        const math::Quaternion alternate = Evaluate(equivalent, shot, time).Camera.Pose.Orientation;
        const bool isIncoming = tick < TICKS_PER_SECOND;
        const uint64 localTick = isIncoming ? tick : tick - TICKS_PER_SECOND;
        const float64 turn = turningRate * static_cast<float64>(localTick) / TICKS_PER_SECOND;
        const math::Vector3 axisWorld = isIncoming ? incomingAxisWorld : outgoingAxisWorld;
        const math::Vector3 forwardWorld =
            RotateWorldReference(isIncoming ? startForwardWorld : middleForwardWorld, axisWorld, turn);
        const math::Vector3 upWorld = RotateWorldReference(isIncoming ? startUpWorld : middleUpWorld, axisWorld, turn);
        const ExpectedCameraAxes expected{ .ForwardWorld = forwardWorld, .UpWorld = upWorld };
        CheckAxes(orientation, expected);
        CheckAxes(alternate, expected);
    }
    const SequenceTime middle{EPOCH + TICKS_PER_SECOND};
    const SequenceRailCameraSample before = Evaluate(plan, shot, {middle.Tick - 1, 7, 8});
    const SequenceRailCameraSample exact = Evaluate(plan, shot, middle);
    const SequenceRailCameraSample after = Evaluate(plan, shot, {middle.Tick, 1, 8});
    const float64 seconds = 1.0 / (8.0 * TICKS_PER_SECOND);
    const math::Vector3 incomingVelocityWorld =
        EstimateAngularVelocityWorld(before.Camera.Pose.Orientation, exact.Camera.Pose.Orientation, seconds);
    const math::Vector3 outgoingVelocityWorld =
        EstimateAngularVelocityWorld(exact.Camera.Pose.Orientation, after.Camera.Pose.Orientation, seconds);
    CHECK(math::Length(incomingVelocityWorld - incomingAxisWorld * static_cast<float32>(turningRate)) <
          ANGULAR_VELOCITY_TOLERANCE);
    CHECK(math::Length(outgoingVelocityWorld - outgoingAxisWorld * static_cast<float32>(turningRate)) <
          ANGULAR_VELOCITY_TOLERANCE);
    CHECK(math::Length(incomingVelocityWorld - outgoingVelocityWorld) > 3.0F);
    CHECK(directSeek.Camera.Pose == Evaluate(plan, shot, {middle.Tick, 1, 2}).Camera.Pose);
}

TEST_CASE("Rail rotation chooses the same exact half-turn arc for either quaternion sign", "[sequencer][camera-rail]")
{
    foundation::StaticArray<SequenceRotationKey, ENDPOINT_COUNT> keys{{
        BASE_ROTATION,
        {EPOCH + TICKS_PER_SECOND, {0, -1, 0, 0}},
    }};
    PreparedSequencePlan negative;
    PreparePlan(keys, negative);
    keys[1].Value.Y = 1;
    PreparedSequencePlan positive;
    PreparePlan(keys, positive);
    PreparedCameraRail rail;
    PrepareRail(PATH_REVISION, WORLD_ORIGIN_X, rail);
    const SequenceRailShot shot{ .RailOrNull = &rail, .Speed = 1 };
    const SequenceTime middle{EPOCH + TICKS_PER_SECOND / 2};
    const ExpectedCameraAxes expected{ .ForwardWorld = {-1, 0, 0}, .UpWorld = {0, 1, 0} };
    CheckAxes(Evaluate(negative, shot, middle).Camera.Pose.Orientation, expected);
    CheckAxes(Evaluate(positive, shot, middle).Camera.Pose.Orientation, expected);
}

TEST_CASE("Rail shots cut and loop in exact sequence time and retain distinct rail revisions",
          "[sequencer][camera-rail]")
{
    PreparedSequencePlan plan;
    PreparePlan({&BASE_ROTATION, 1}, plan);
    PreparedCameraRail accepted;
    PrepareRail(PATH_REVISION, WORLD_ORIGIN_X, accepted, true);
    PreparedCameraRail prior = foundation::Move(accepted);
    CHECK(accepted.IsPrepared() == false);
    const uint64 replacementRevision = PATH_REVISION + 1;
    PrepareRail(replacementRevision, 0.0, accepted);

    geometry::PreparedPath rejected;
    PrepareParabola(replacementRevision + 1, 0.0, rejected);
    geometry::DistancePreparation noLeaves = DISTANCE_PREPARATION;
    noLeaves.Limits.MaxLeaves = 0;
    CHECK(TryPrepareCameraRail(foundation::Move(rejected), noLeaves, nullptr, accepted) !=
          geometry::GeometryStatus::Success);
    CHECK(rejected.IsEmpty() == false);
    const geometry::FramePreparation unsupportedFrames
    {
        .Precision = geometry::PrecisionProfile::Strict,
        .Limits = FIXTURE_LIMITS,
    };
    CHECK(TryPrepareCameraRail(foundation::Move(rejected), DISTANCE_PREPARATION, &unsupportedFrames, accepted) ==
          geometry::GeometryStatus::UnsupportedPrecision);
    CHECK(rejected.IsEmpty() == false);

    const foundation::StaticArray<SequenceRailShot, SHOT_COUNT> shots{{
        { .RailOrNull = &prior, .Speed = 1 },
        { .RailOrNull = &accepted, .StartDistance = 0.5, .Speed = 1 },
    }};
    const uint64 cut = plan.GetCameraSelection()[1].StartTick;
    const uint64 end = plan.GetPlaybackEndTick();

    SequenceRailCameraSample sample;
    REQUIRE(TryEvaluateSequenceRailCamera(plan, {cut - 1, 15, 16}, false, shots, sample) == SequenceStatus::Success);
    CHECK(sample.Selection.CameraBindingId == FIRST_CAMERA);
    CHECK(sample.PathRevision == PATH_REVISION);
    CHECK(sample.Camera.DiscontinuityRevision == CAMERA_REVISION);
    CHECK(sample.Camera.Pose.Position.X > WORLD_ORIGIN_X);
    REQUIRE(TryEvaluateSequenceRailCamera(plan, {cut}, false, shots, sample) == SequenceStatus::Success);
    CHECK(sample.Selection.CameraBindingId == SECOND_CAMERA);
    CHECK(sample.Selection.IntervalIndex == 1);
    CHECK(sample.PathRevision == replacementRevision);
    CHECK(sample.RequestedDistance == 0.5);
    CHECK(sample.Camera.Pose.Position.X < 0.5);

    CHECK(TryEvaluateSequenceRailCamera(plan, {end}, false, shots, sample) == SequenceStatus::OutOfRange);
    CHECK(sample.PathRevision == replacementRevision);
    REQUIRE(TryEvaluateSequenceRailCamera(plan, {end}, true, shots, sample) == SequenceStatus::Success);
    CHECK(sample.LoopIndex == 1);
    CHECK(sample.PathRevision == PATH_REVISION);
    CHECK(sample.RequestedDistance == 0);
    REQUIRE(TryEvaluateSequenceRailCamera(plan, {end + (end - EPOCH), 1, 2}, true, shots, sample) ==
            SequenceStatus::Success);
    CHECK(sample.LoopIndex == 2);
    CHECK(sample.RequestedDistance == 0.0625);
    const SequenceRailCameraSample direct = Evaluate(plan, shots[0], {EPOCH, 1, 2});
    CHECK(sample.Camera.Pose == direct.Camera.Pose);
    CHECK(TryEvaluateSequenceRailCamera(plan, {EPOCH - 1}, true, shots, sample) == SequenceStatus::OutOfRange);
    CHECK(TryEvaluateSequenceRailCamera(plan, {end, 2, 2}, true, shots, sample) == SequenceStatus::InvalidArgument);
    CHECK(sample.Camera.Pose == direct.Camera.Pose);

    REQUIRE(TryEvaluateSequenceRailCamera(plan, {cut}, false, {}, sample) == SequenceStatus::Success);
    CHECK(sample.HasRail == false);
    CHECK(sample.Camera.Pose.Position == math::Vector3d{0, 0, 8});
}

TEST_CASE("Rail frame orientation uses geometric forward and authored roll", "[sequencer][camera-rail]")
{
    PreparedSequencePlan plan;
    PreparePlan({&BASE_ROTATION, 1}, plan);
    PreparedCameraRail rail;
    PrepareRail(PATH_REVISION, 0.0, rail, true);
    const float32 rollRadians = static_cast<float32>(std::acos(-1.0) * 0.5);
    const foundation::StaticArray<geometry::TrackKey, ENDPOINT_COUNT> rollKeys{{{0, 0}, {2, rollRadians}}};
    geometry::PreparedTrack roll;
    REQUIRE(geometry::TryPrepareTrack(rollKeys, FIXTURE_LIMITS, roll, nullptr) == geometry::GeometryStatus::Success);
    const SequenceRailShot shot
    {
        .RailOrNull = &rail,
        .ShouldUseTransportedFrame = true,
        .RollOrNull = &roll,
    };
    CheckAxes(Evaluate(plan, shot, {EPOCH}).Camera.Pose.Orientation,
              {
                  .ForwardWorld = {1, 0, 0},
                  .UpWorld = {0, 1, 0},
              });
    CheckAxes(Evaluate(plan, shot, {EPOCH + 2 * TICKS_PER_SECOND}).Camera.Pose.Orientation,
              { .ForwardWorld = {1, 0, 0}, .UpWorld = {0, 0, 1} });
    SequenceRailShot travelling = shot;
    travelling.Speed = 1;
    const ludus::gameplay::camera::CameraPose pose =
        Evaluate(plan, travelling, {EPOCH + 2 * TICKS_PER_SECOND}).Camera.Pose;
    const math::Vector3 forwardWorld = math::Rotate(pose.Orientation, FORWARD_LOCAL);
    const float64 slope = 2.0 * pose.Position.X / 3.0;
    CHECK(std::abs(static_cast<float64>(forwardWorld.Y / forwardWorld.X) - slope) < POSITION_TOLERANCE);
    CHECK(math::Length(math::Rotate(pose.Orientation, UP_LOCAL) - math::Vector3{0, 0, 1}) < ROTATION_TOLERANCE);
}

TEST_CASE("Rail rejects position writer conflicts and handles open distance boundaries", "[sequencer][camera-rail]")
{
    PreparedCameraRail rail;
    PrepareRail(PATH_REVISION, 0.0, rail);
    PreparedSequencePlan plan;
    PreparePlan({&BASE_ROTATION, 1}, plan);
    foundation::StaticArray<SequenceRailShot, SHOT_COUNT> shots{{{ .RailOrNull = &rail, .Speed = -1 }, {}}};
    SequenceRailCameraSample sample;
    sample.PathRevision = PATH_REVISION + 1;
    CHECK(TryEvaluateSequenceRailCamera(plan, {EPOCH + 1}, false, shots, sample) == SequenceStatus::OutOfRange);
    CHECK(sample.PathRevision == PATH_REVISION + 1);
    shots[0].DistanceBoundary = geometry::BoundaryPolicy::Wrap;
    CHECK(TryEvaluateSequenceRailCamera(plan, {EPOCH + 1}, false, shots, sample) == SequenceStatus::InvalidArgument);
    shots[0].DistanceBoundary = geometry::BoundaryPolicy::Clamp;
    REQUIRE(TryEvaluateSequenceRailCamera(plan, {EPOCH + 1}, false, shots, sample) == SequenceStatus::Success);
    CHECK(sample.Camera.Pose.Position == math::Vector3d{});
    CHECK(sample.RequestedSpeed == -1.0);
    shots[0].ShouldUseTransportedFrame = true;
    CHECK(TryEvaluateSequenceRailCamera(plan, {EPOCH + 1}, false, shots, sample) == SequenceStatus::Unprepared);

    PreparedSequencePlan conflict;
    PreparePlan({&BASE_ROTATION, 1}, conflict, true);
    CHECK(TryEvaluateSequenceRailCamera(conflict, {EPOCH}, false, shots, sample) == SequenceStatus::ConflictingWriter);
    REQUIRE(TryEvaluateSequenceRailCamera(conflict, {EPOCH}, false, {}, sample) == SequenceStatus::Success);
    CHECK(sample.Camera.Pose.Position == math::Vector3d{0, 1, 2});
}

TEST_CASE("Closed rail distance wraps in either direction inside a shot", "[sequencer][camera-rail]")
{
    const math::Vector3d start{0, 0, 0};
    const math::Vector3d turn{2, 0, 0};
    constexpr usize CLOSED_SPAN_COUNT = 2;
    const foundation::StaticArray<geometry::PathSpanSource, CLOSED_SPAN_COUNT> spans{{
        { .Kind = geometry::SpanKind::Line, .Control = {{start, {}, {}, turn}} },
        { .Kind = geometry::SpanKind::Line, .Control = {{turn, {}, {}, start}} },
    }};
    geometry::PreparedPath path;
    REQUIRE(geometry::TryPreparePath({ .Spans = spans, .IsClosed = true }, PATH_PREPARATION, path, nullptr) ==
            geometry::GeometryStatus::Success);
    PreparedCameraRail rail;
    REQUIRE(TryPrepareCameraRail(foundation::Move(path), DISTANCE_PREPARATION, nullptr, rail) ==
            geometry::GeometryStatus::Success);
    PreparedSequencePlan plan;
    PreparePlan({&BASE_ROTATION, 1}, plan);
    SequenceRailShot shot
    {
        .RailOrNull = &rail,
        .StartDistance = rail.GetLength() - 0.5,
        .Speed = 1,
        .DistanceBoundary = geometry::BoundaryPolicy::Wrap,
    };
    CHECK(Evaluate(plan, shot, {EPOCH + TICKS_PER_SECOND / 2}).Camera.Pose.Position == start);
    const SequenceRailCameraSample wrapped = Evaluate(plan, shot, {EPOCH + TICKS_PER_SECOND});
    CHECK(wrapped.LoopIndex == 0);
    CHECK(std::abs(wrapped.Camera.Pose.Position.X - 0.5) < POSITION_TOLERANCE);
    shot.StartDistance = 0.5;
    shot.Speed = -1;
    CHECK(Evaluate(plan, shot, {EPOCH + TICKS_PER_SECOND}).Camera.Pose.Position == wrapped.Camera.Pose.Position);
}
