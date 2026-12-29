#include <ludus/gameplay/sequencer/camera_rail.hpp>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace
{
bool ExerciseInstalledCameraRail() noexcept
{
    using namespace ludus::gameplay::sequencer;
    namespace foundation = ludus::foundation;
    namespace geometry = foundation::geometry;
    namespace math = foundation::math;

    // P(u) = (3u, 3u², 0), with analytic arc distance 0.75 * (sqrt(2) + asinh(1)) at u = 0.5.
    const geometry::PathSpanSource span{ .Control = {{{0, 0, 0}, {1, 0, 0}, {2, 1, 0}, {3, 3, 0}}} };
    constexpr foundation::uint64 PATH_REVISION = 7;
    constexpr foundation::float32 LANDMARK_DISTANCE = 1.7216904F;
    constexpr foundation::float64 LANDMARK_TIME_SECONDS = 1.0;
    constexpr foundation::float64 DISTANCE_TOLERANCE = 0.001;
    constexpr foundation::float64 POSITION_TOLERANCE = 0.002;
    constexpr geometry::WorkLimits LIMITS
    {
        .MaxSpans = 8,
        .MaxLeaves = 4096,
        .MaxDepth = 30,
        .MaxSubdivisions = 8192,
        .MaxPreparedBytes = 1U << 20U,
    };
    const geometry::PathPreparation pathSettings
    {
        .Tolerance =
        {
            .PositionError = 0.0001,
            .DistanceError = DISTANCE_TOLERANCE,
            .TangentAngleError = 0.001,
            .ProjectionGap = 0.001,
            .NormalAngleError = 0.01,
            .CoincidenceDistance = 0.000001,
        },
        .Limits = LIMITS,
    };
    const geometry::DistancePreparation distanceSettings{ .Limits = LIMITS };
    geometry::PreparedPath path;
    PreparedCameraRail rail;
    if (geometry::TryPreparePath({ .Spans = {&span, 1}, .Revision = PATH_REVISION }, pathSettings, path, nullptr) !=
            geometry::GeometryStatus::Success ||
        TryPrepareCameraRail(foundation::Move(path), distanceSettings, nullptr, rail) !=
            geometry::GeometryStatus::Success)
    {
        return false;
    }
    constexpr foundation::usize TIMING_KEY_COUNT = 2;
    const foundation::StaticArray<geometry::TrackKey, TIMING_KEY_COUNT> timingKeys{{
        {0, 0, 2, 2, geometry::TrackInterpolation::Hermite},
        {LANDMARK_TIME_SECONDS, LANDMARK_DISTANCE, 0.5F, 0.5F},
    }};
    geometry::PreparedTrack timing;
    if (geometry::TryPrepareTrack(timingKeys, LIMITS, timing, nullptr) != geometry::GeometryStatus::Success)
    {
        return false;
    }

    constexpr foundation::uint64 START = 20;
    constexpr foundation::uint32 TICKS_PER_SECOND = 8;
    constexpr foundation::uint64 CUT = START + 2 * TICKS_PER_SECOND;
    constexpr foundation::uint64 END = CUT + TICKS_PER_SECOND;
    constexpr foundation::usize SHOT_COUNT = 2;
    const foundation::StaticArray<SequenceBinding, SHOT_COUNT> bindings{{{ .BindingId = 1 }, { .BindingId = 2 }}};
    const foundation::StaticArray<SequenceCameraInterval, SHOT_COUNT> intervals{{{START, CUT, 1}, {CUT, END, 2}}};
    const SequenceDefinition definition
    {
        .TicksPerSecond = TICKS_PER_SECOND,
        .PlaybackStartTick = START,
        .PlaybackEndTick = END,
        .Bindings = bindings,
        .CameraSelection = intervals,
    };
    SequenceDiagnostic diagnostic;
    PreparedSequencePlan plan;
    if (TryPrepareSequencePlan(definition, {}, {}, plan, diagnostic) != SequenceStatus::Success)
    {
        return false;
    }
    const foundation::StaticArray<SequenceRailShot, SHOT_COUNT> shots{
        {{ .RailOrNull = &rail, .TimingOrNull = &timing }, {}}};
    const SequenceTime landmark{START + TICKS_PER_SECOND};
    SequenceRailCameraSample sample;
    if (TryEvaluateSequenceRailCamera(plan, landmark, true, shots, sample) != SequenceStatus::Success ||
        sample.HasRail == false || sample.PathRevision != PATH_REVISION ||
        sample.RequestedDistance != static_cast<foundation::float64>(LANDMARK_DISTANCE) ||
        math::Abs(sample.Camera.Pose.Position.X - 1.5) >= POSITION_TOLERANCE ||
        math::Abs(sample.Camera.Pose.Position.Y - 0.75) >= POSITION_TOLERANCE)
    {
        return false;
    }
    const SequenceRailCameraSample direct = sample;
    return TryEvaluateSequenceRailCamera(plan, {CUT}, true, shots, sample) == SequenceStatus::Success &&
           sample.HasRail == false && sample.Selection.CameraBindingId == 2 &&
           TryEvaluateSequenceRailCamera(plan, {landmark.Tick + END - START}, true, shots, sample) ==
               SequenceStatus::Success &&
           sample.LoopIndex == 1 && sample.Camera.Pose == direct.Camera.Pose &&
           sample.Camera.Lens == direct.Camera.Lens;
}

// An f-number pull from f/2 to f/8 passes f/4 halfway: equal times are equal stops.
bool ExerciseInstalledLensTrack() noexcept
{
    using namespace ludus::gameplay::sequencer;
    namespace camera = ludus::gameplay::camera;
    constexpr ludus::foundation::float32 APERTURE_WORLD = 0.0125F;
    constexpr ludus::foundation::float32 APERTURE_TOLERANCE = 1.0e-6F;
    const ludus::foundation::StaticArray<SequenceOpticsKey, 2> stops{
        SequenceOpticsKey{ .Tick = 0, .Value = 2 },
        SequenceOpticsKey{ .Tick = 2, .Value = 8 }, // ludus-style: magic-number f/8, two stops of two from f/2
    };
    SequenceCameraTrack track{ .BindingId = 1, .HasPhysicalSettings = true };
    track.BaseSample.Lens = { .Projection = camera::CameraProjection::PerspectiveInfinite, .NearPlane = 0.5F };
    track.Physical.Lens.Authority = camera::CameraFieldOfViewAuthority::FocalLength;
    track.Physical.Lens.VerticalFov = 0;
    track.Physical.Lens.FocalLengthMillimetres = 50; // ludus-style: magic-number a 50 mm lens
    track.Physical.Effects.DepthOfField = camera::CameraEffectPolicy::Physical;
    track.FNumberKeys = {stops.GetData(), stops.GetSize()};
    PreparedSequence sequence;
    camera::CameraSample sample;
    return TryPrepareSequence({ .Cameras = {&track, 1} }, {}, sequence) == SequenceStatus::Success &&
           TryEvaluateSequenceCamera(sequence, 1, { .Tick = 1 }, sample) == SequenceStatus::Success &&
           ludus::foundation::math::Abs(sample.Optics.ApertureDiameter - APERTURE_WORLD) <= APERTURE_TOLERANCE;
}

/// A moved parent carries its untracked child, halfway between two keys.
bool ExerciseInstalledSceneExtraction() noexcept
{
    using namespace ludus::gameplay::sequencer;
    namespace foundation = ludus::foundation;
    namespace identity = foundation::identity;

    constexpr std::string_view PARENT = "2f0c4f0e-6a53-4d43-9d3e-0c3b9f7a1b52";
    constexpr std::string_view WORLD = "8a9f6f4e-1f64-4c0b-8f55-7a3f0d6c2e11";
    constexpr foundation::uint64 END = 25;
    constexpr foundation::uint64 LAST_KEY = END - 1;
    identity::SourceObjectId parent;
    identity::AssetId world;
    if (identity::TryParseUuid(PARENT.data(), PARENT.size(), identity::UuidPolicy::RequireVersion4, parent.Value) !=
            identity::UuidStatus::Success ||
        identity::TryParseUuid(WORLD.data(), WORLD.size(), identity::UuidPolicy::RequireVersion4, world.Value) !=
            identity::UuidStatus::Success)
    {
        return false;
    }
    foundation::StaticArray<SequenceSceneTarget, 2> targets{};
    targets[0].Object = parent;
    targets[0].CanWriteLocalTransform = true;
    targets[1].LegacyKey = "child";
    targets[1].BaseTransformLocal.Translation = {0, 1, 0};
    targets[1].ParentIndex = 0;
    const SequenceBinding binding{ .BindingId = 1, .Kind = SequenceBindingKind::WorldObject, .Object = parent };
    const foundation::StaticArray<SequenceVectorKey, 2> keys{{{0, {0, 0, 0}}, {LAST_KEY, {4, 0, 0}}}};
    const SequenceTrack track
    {
        .TrackId = 1,
        .BindingId = binding.BindingId,
        .Channel = SequenceChannel::Translation,
        .VectorKeys = keys.AsView(),
    };
    PreparedSequenceScene scene;
    SequenceDiagnostic diagnostic;
    foundation::StaticArray<SequenceTargetOverride, 2> overrides{};
    return TryPrepareSequenceScene(
               {
                   .World = { .Document = world },
                   .TicksPerSecond = LAST_KEY,
                   .PlaybackEndTick = END,
                   .Bindings = {&binding, 1},
                   .Tracks = {&track, 1},
               },
               { .WorldDocument = world, .SceneRevision = 1, .Targets = targets.AsView() },
               {},
               scene,
               diagnostic) == SequenceStatus::Success &&
           scene.GetOverrideCount() == overrides.GetSize() &&
           TryExtractSequenceOverrides(scene, { .Tick = LAST_KEY / 2 }, {overrides.GetData(), overrides.GetSize()}) ==
               SequenceStatus::Success &&
           overrides[1].TargetIndex == 1 && overrides[1].LocalToWorld.Translation.X == 2 &&
           overrides[1].LocalToWorld.Translation.Y == 1;
}
} // namespace

bool ExerciseInstalledSequencer() noexcept
{
    using namespace ludus::gameplay::sequencer;
    const SequencePositionKey position{0, {1.0e12 + 0.25, 2, 3}};
    const SequenceCameraTrack cameraTrack{ .BindingId = 1, .PositionKeys = {&position, 1} };
    PreparedSequence sequence;
    if (TryPrepareSequence({ .Cameras = {&cameraTrack, 1} }, {}, sequence) != SequenceStatus::Success)
    {
        return false;
    }
    SequenceTime time;
    if (TryGetSequenceFrameTime({ .Rate = {30000, 1001}, .TicksPerSecond = 24, .StartTick = 0 }, 1, time) !=
            SequenceStatus::Success ||
        time.Tick != 0 || time.Numerator != 1001 || time.Denominator != 1250)
    {
        return false;
    }
    ludus::gameplay::camera::CameraSample sample;
    return TryEvaluateSequenceCamera(sequence, 1, time, sample) == SequenceStatus::Success &&
           sequence.GetCameraCount() == 1 && sample.Pose.Position.X == position.PositionWorld.X &&
           sample.Pose.Position.Y == 2 && sample.Pose.Position.Z == 3 && ExerciseInstalledCameraRail() == true &&
           ExerciseInstalledLensTrack() == true && ExerciseInstalledSceneExtraction() == true;
}
