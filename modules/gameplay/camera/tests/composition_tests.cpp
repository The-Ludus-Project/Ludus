#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/director.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::gameplay::camera;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

namespace
{
constexpr usize TARGET_COUNT = 2;
constexpr float64 FRAME_SECONDS = 0.1;
constexpr float64 PROJECTION_TOLERANCE = 2.0e-6;
constexpr float32 TALL_ASPECT = 0.55F;
constexpr float32 WIDE_ASPECT = 1.8F;

CameraRigDefinition MakeFramingDefinition()
{
    return
    {
        .Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 0.8F, .NearPlane = 0.1F },
        .Framing =
        {
            .IsEnabled = true,
            .Composition = {0.38F, 0.56F},
            .SafeRectangle = { .Minimum = {0.1F, 0.15F}, .Maximum = {0.9F, 0.85F} },
            .MaximumDolly = 12,
            .MaximumVerticalExtent = 1.15F,
        },
    };
}

class EffectBlocker final : public CameraCollisionQueries
{
public:
    bool ShouldFail = false;
    mutable bool HasEffectSweep = false;

    uint64 GetSceneRevision() const noexcept override
    {
        return 1;
    }

    CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                     CameraSweepResult& outResult) const noexcept override
    {
        if (sweep.TranslationWorld.X != 0)
        {
            HasEffectSweep = true;
            if (ShouldFail == true)
            {
                return CameraQueryStatus::Unavailable;
            }
            outResult = { .Outcome = CameraSweepOutcome::Hit, .Fraction = 0.5 };
            return CameraQueryStatus::Success;
        }
        outResult = {};
        return CameraQueryStatus::Success;
    }

    CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap&,
                                       CameraOverlapResult& outResult) const noexcept override
    {
        outResult = {};
        return CameraQueryStatus::Success;
    }
};
} // namespace

TEST_CASE("Live framing measures the stable camera at wide and tall physical extents", "[camera]")
{
    using ludus::foundation::StaticArray;
    const StaticArray<CameraFramingTarget, TARGET_COUNT> targets{
        {{ .CenterWorld = {-1.1, 0.15, -3.0}, .Radius = 0.5F }, { .CenterWorld = {1.3, -0.25, -5.0}, .Radius = 0.7F }}};
    CameraDirector director;
    CameraRigDefinition definition = MakeFramingDefinition();
    REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    CameraFrameInput frame{ .ViewportAspect = WIDE_ASPECT, .FramingTargets = {targets.GetData(), targets.GetSize()} };
    CameraSample sample;
    CameraDirectorTrace trace;
    for (const float32 aspect : {WIDE_ASPECT, TALL_ASPECT})
    {
        frame.ViewportAspect = aspect;
        REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
        REQUIRE(trace.Framing.Status == CameraFramingStatus::Fits);
        REQUIRE(trace.Framing.HasProjection);
        CHECK(sample == trace.Stable);
        const float64 heightScale = std::tan(static_cast<float64>(sample.Lens.VerticalFov) / 2);
        float64 left = 1;
        float64 right = 0;
        float64 top = 1;
        float64 bottom = 0;
        for (const CameraFramingTarget& target : targets)
        {
            const math::Vector3d center = target.CenterWorld - sample.Pose.Position;
            const float64 radius = static_cast<float64>(target.Radius);
            for (const float64 depthSign : {-1.0, 1.0})
            {
                const float64 depth = -center.Z + depthSign * radius;
                left = math::Min(left,
                                 0.5 + (center.X - radius) / (2 * heightScale * static_cast<float64>(aspect) * depth));
                right = math::Max(right,
                                  0.5 + (center.X + radius) / (2 * heightScale * static_cast<float64>(aspect) * depth));
                top = math::Min(top, 0.5 - (center.Y + radius) / (2 * heightScale * depth));
                bottom = math::Max(bottom, 0.5 - (center.Y - radius) / (2 * heightScale * depth));
            }
        }
        CHECK(math::Abs(left - static_cast<float64>(trace.Framing.ProjectedBounds.Minimum.X)) < PROJECTION_TOLERANCE);
        CHECK(math::Abs(right - static_cast<float64>(trace.Framing.ProjectedBounds.Maximum.X)) < PROJECTION_TOLERANCE);
        CHECK(math::Abs(top - static_cast<float64>(trace.Framing.ProjectedBounds.Minimum.Y)) < PROJECTION_TOLERANCE);
        CHECK(math::Abs(bottom - static_cast<float64>(trace.Framing.ProjectedBounds.Maximum.Y)) < PROJECTION_TOLERANCE);
        CHECK(static_cast<float64>(math::Length(trace.Framing.CompositionResidual)) < PROJECTION_TOLERANCE);
        ++definition.Revision;
        definition.Framing.Composition.X = 0.46F;
        REQUIRE(director.TryEditBaseRig(definition) == CameraEditField::None);
    }
    const uint64 revision = sample.DiscontinuityRevision;
    ++definition.Revision;
    definition.Framing.Composition.X = 1;
    CHECK(director.TryEditBaseRig(definition) == CameraEditField::Framing);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(sample.DefinitionRevision == definition.Revision - 1);
    definition.Framing.Composition.X = 0.38F;
    definition.Framing.MaximumDolly = 0;
    definition.Framing.MaximumVerticalExtent = 0;
    REQUIRE(director.TryEditBaseRig(definition) == CameraEditField::None);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.Framing.Status == CameraFramingStatus::FramingLimited);
    CHECK(ValidateCameraSample(sample) == CameraStatus::Success);
    CHECK(sample.DiscontinuityRevision == revision);

    const CameraSample accepted = sample;
    frame.FramingTargets = {nullptr, MAX_CAMERA_FRAMING_TARGETS + 1};
    CHECK(director.TryUpdate(frame, sample) == CameraStatus::CapacityExceeded);
    CHECK(sample == accepted);
}

TEST_CASE("Camera impulses expire without drift and respect admission and comfort limits", "[camera]")
{
    CameraDirector director;
    REQUIRE(director.SetBaseRig({}) == CameraStatus::Success);
    CameraImpulse impulse{ .EventId = 1, .DurationSeconds = 0.5F, .RotationLocal = {0, 0, 0.15F} };
    REQUIRE(director.AddImpulse(impulse) == CameraStatus::Success);
    REQUIRE(director.AddImpulse(impulse) == CameraStatus::Success);
    for (usize i = 1; i < MAX_CAMERA_IMPULSES; ++i)
    {
        CameraImpulse inactive{ .EventId = i + 1, .DurationSeconds = 0.5F };
        REQUIRE(director.AddImpulse(inactive) == CameraStatus::Success);
    }
    CameraImpulse next{ .EventId = MAX_CAMERA_IMPULSES + 1, .DurationSeconds = 1 };
    CHECK(director.AddImpulse(next) == CameraStatus::CapacityExceeded);

    CameraSample sample;
    CameraDirectorTrace trace;
    CameraFrameInput frame{ .DeltaSeconds = FRAME_SECONDS };
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(sample.Pose.Orientation != trace.Stable.Pose.Orientation);
    const CameraPose effected = sample.Pose;
    frame.DeltaSeconds = 0;
    REQUIRE(director.TryUpdate(frame, sample) == CameraStatus::Success);
    CHECK(sample.Pose == effected);
    REQUIRE(director.TrySetComfort({ .Roll = 0 }) == CameraStatus::Success);
    CHECK(director.TrySetComfort({ .Roll = 2 }) == CameraStatus::InvalidInput);
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(sample == trace.Stable);
    REQUIRE(director.TrySetComfort({}) == CameraStatus::Success);
    REQUIRE(director.TryUpdate(frame, sample) == CameraStatus::Success);
    CHECK(sample.Pose == effected);
    frame.DeltaSeconds = FRAME_SECONDS;
    for (usize i = 0; i < 8; ++i)
    {
        REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    }
    CHECK(sample == trace.Stable);
    CHECK(sample.Pose == CameraPose{});
    CHECK(director.AddImpulse(next) == CameraStatus::Success);
}

TEST_CASE("Blocked or incomplete camera effect sweeps retain the safe base", "[camera]")
{
    CameraDirector director;
    CameraRigRequest request;
    request.Definition.Collision.IsEnabled = true;
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    REQUIRE(director.AddImpulse({ .EventId = 1, .DurationSeconds = 1, .TranslationLocal = {1, 0, 0} }) ==
            CameraStatus::Success);
    EffectBlocker queries;
    const CameraFrameInput frame
    {
        .DeltaSeconds = FRAME_SECONDS,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = 1,
    };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(queries.HasEffectSweep);
    CHECK(trace.IsEffectSuppressed);
    CHECK(sample == trace.Stable);
    queries.ShouldFail = true;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.IsEffectSuppressed);
    CHECK(sample == trace.Stable);
}
