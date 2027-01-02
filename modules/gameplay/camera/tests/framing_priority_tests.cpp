// Prioritized group framing through the director: what stays in frame when a group cannot fit, and how the view moves
// while targets are admitted, removed or pass the eye.
//
// Thanks to Phil Wilkins, "Iterating on a Dynamic Camera System", GDC 2011, Sony Santa Monica, slides 97-141, for the
// three situations reproduced here: a combat group wider than the lens, a target that appears at the frame edge, and a
// target that runs behind the camera.

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/director.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace ludus::gameplay::camera;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;

namespace
{
constexpr float32 ASPECT = 16.0F / 9.0F;
constexpr float64 TWO_PI = 2 * static_cast<float64>(math::kPiF);
constexpr float64 IMAGE_TOLERANCE = 2.0e-5;
constexpr StaticArray<uint32, 4> FRAME_RATES{{30, 60, 120, 240}};
using Targets = StaticArray<CameraFramingTarget, MAX_CAMERA_FRAMING_TARGETS>;

CameraRigDefinition MakeCombatDefinition()
{
    return
    {
        .Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 0.8F, .NearPlane = 0.1F },
        .Framing =
        {
            .IsEnabled = true,
            .Composition = {0.5F, 0.55F},
            .SafeRectangle = { .Minimum = {0.1F, 0.12F}, .Maximum = {0.9F, 0.88F} },
            .MaximumDolly = 4,
            .MaximumVerticalExtent = 1.0F,
        },
    };
}

/// The same framing for each projection in turn, with a far plane inside the range of the random groups.
CameraRigDefinition MakeLensDefinition(usize index)
{
    constexpr StaticArray<CameraProjection, 3> PROJECTIONS{{
        CameraProjection::PerspectiveInfinite,
        CameraProjection::PerspectiveFinite,
        CameraProjection::OrthographicFinite,
    }};
    CameraRigDefinition definition = MakeCombatDefinition();
    definition.Lens.Projection = PROJECTIONS[index % PROJECTIONS.GetSize()];
    definition.Lens.FarPlane = 20;
    definition.Lens.VerticalSpan = 5;
    if (definition.Lens.Projection == CameraProjection::OrthographicFinite)
    {
        definition.Framing.MaximumVerticalExtent = 9;
    }
    return definition;
}

/// Image position from the pose and lens alone. The fixtures keep the identity orientation.
struct ImagePosition final
{
    float64 X = 0;
    float64 Y = 0;
};

ImagePosition Project(const CameraSample& sample, math::Vector3d pointWorld)
{
    const math::Vector3d offset = pointWorld - sample.Pose.Position;
    const float64 height = sample.Lens.Projection == CameraProjection::OrthographicFinite
                               ? static_cast<float64>(sample.Lens.VerticalSpan)
                               : -2 * offset.Z * std::tan(static_cast<float64>(sample.Lens.VerticalFov) / 2);
    return { .X = 0.5 + offset.X / (height * static_cast<float64>(ASPECT)), .Y = 0.5 - offset.Y / height };
}

/// Whether the eight corners of the box around a target are drawn inside the safe rectangle.
bool IsFramed(const CameraSample& sample, const CameraFramingTarget& target, const CameraFramingRectangle& safe)
{
    const float64 radius = static_cast<float64>(target.Radius);
    for (const float64 x : {-radius, radius})
    {
        for (const float64 y : {-radius, radius})
        {
            for (const float64 z : {-radius, radius})
            {
                const math::Vector3d corner = target.CenterWorld + math::Vector3d{x, y, z};
                const ImagePosition image = Project(sample, corner);
                if (corner.Z >= sample.Pose.Position.Z ||
                    image.X < static_cast<float64>(safe.Minimum.X) - IMAGE_TOLERANCE ||
                    image.X > static_cast<float64>(safe.Maximum.X) + IMAGE_TOLERANCE ||
                    image.Y < static_cast<float64>(safe.Minimum.Y) - IMAGE_TOLERANCE ||
                    image.Y > static_cast<float64>(safe.Maximum.Y) + IMAGE_TOLERANCE)
                {
                    return false;
                }
            }
        }
    }
    return true;
}

/// Highest priority among the targets that are not drawn inside the safe rectangle.
struct LostLevel final
{
    bool HasLost = false;
    uint32 Priority = 0;
};

LostLevel FindLostLevel(const CameraSample& sample, const Targets& targets, const CameraFramingRectangle& safe)
{
    LostLevel lost;
    for (const CameraFramingTarget& target : targets)
    {
        if (IsFramed(sample, target, safe) == false)
        {
            lost.Priority = math::Max(lost.Priority, target.Priority);
            lost.HasLost = true;
        }
    }
    return lost;
}

/// A followed fighter, an elite enemy and six others that spread to one side of a route until no lens could show them
/// all.
constexpr uint32 FOLLOWED_PRIORITY = 3;
constexpr uint32 ELITE_PRIORITY = 2;

Targets MakeCombatGroup(float64 progress)
{
    constexpr float64 NARROW = 1;
    constexpr float64 SPREAD = 13;
    constexpr float64 DEPTH_RATIO = 0.35;
    constexpr float64 ROUTE_LENGTH = 6;
    constexpr float64 GROUP_DEPTH = -9;
    const float64 followedX = ROUTE_LENGTH * std::sin(TWO_PI * progress);
    const float64 ring = NARROW + SPREAD * std::sin(TWO_PI * progress / 2);
    Targets targets{};
    for (usize index = 0; index < targets.GetSize(); ++index)
    {
        const float64 angle =
            TWO_PI * (progress + static_cast<float64>(index) / static_cast<float64>(targets.GetSize()));
        targets[index] =
        {
            .CenterWorld = {followedX + ring * (std::cos(angle) - 1),
                            0,
                            GROUP_DEPTH + DEPTH_RATIO * ring * std::sin(angle)},
            .Radius = 0.9F,
            .Priority = index == 1 ? ELITE_PRIORITY : 1,
        };
    }
    targets[0].CenterWorld = {followedX, 0, GROUP_DEPTH};
    targets[0].Priority = FOLLOWED_PRIORITY;
    return targets;
}

/// Reproducible values in [0, 1).
class Sequence final
{
public:
    float64 Next()
    {
        constexpr uint64 MULTIPLIER = 6364136223846793005ULL;
        constexpr uint64 INCREMENT = 1442695040888963407ULL;
        constexpr uint32 DROPPED_BITS = 33;
        constexpr float64 RANGE = 2147483648.0;
        mState = mState * MULTIPLIER + INCREMENT;
        return static_cast<float64>(mState >> DROPPED_BITS) / RANGE;
    }

    float64 Next(float64 minimum, float64 maximum)
    {
        return minimum + Next() * (maximum - minimum);
    }

private:
    uint64 mState = 1;
};

/// The collision service with one wall across the lateral path to the framed eye.
class WallQueries final : public CameraCollisionQueries
{
public:
    uint64 GetSceneRevision() const noexcept override
    {
        return 1;
    }

    CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                     CameraSweepResult& outResult) const noexcept override
    {
        outResult = {};
        const float64 end = sweep.StartWorld.X + sweep.TranslationWorld.X;
        if (end > WALL_X && sweep.StartWorld.X <= WALL_X)
        {
            outResult =
            {
                .Outcome = CameraSweepOutcome::Hit,
                .Fraction = (WALL_X - sweep.StartWorld.X) / sweep.TranslationWorld.X,
                .HasNormal = true,
                .NormalWorld = {-1, 0, 0},
            };
        }
        return CameraQueryStatus::Success;
    }

    CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                       CameraOverlapResult& outResult) const noexcept override
    {
        outResult = {};
        outResult.IsOverlapping = overlap.CenterWorld.X > WALL_X;
        return CameraQueryStatus::Success;
    }

    static constexpr float64 WALL_X = 1;
};

float64 SmoothStep(float64 value)
{
    constexpr float64 SLOPE = 3;
    const float64 clamped = math::Clamp(value, 0.0, 1.0);
    return clamped * clamped * (SLOPE - 2 * clamped);
}

/// Largest change between two consecutive frames.
struct LargestStep final
{
    float64 Eye = 0;
    float64 Image = 0;
};

/// The followed target, an ally, and an enemy at the edge of the frame that joins and later leaves.
LargestStep RunAdmission(uint32 rate, bool shouldEase, float64 enemyDistance, const CameraRigDefinition& definition)
{
    constexpr float64 EASE_SECONDS = 0.5;
    constexpr float64 ADMIT_SECONDS = 0.25;
    constexpr float64 REMOVE_SECONDS = 1.25;
    constexpr float64 END_SECONDS = 2;
    constexpr usize ALL = 3;
    Targets targets{};
    targets[0] = { .CenterWorld = {0, 0, -8}, .Radius = 0.9F, .Priority = 2 };
    targets[1] = { .CenterWorld = {1.5, 0, -9}, .Radius = 0.9F, .Priority = 1 };
    targets[2] = { .CenterWorld = {-enemyDistance, 0.5, -10}, .Radius = 0.9F, .Priority = 1 };
    CameraDirector director;
    REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    LargestStep largest;
    math::Vector3d previousEye;
    ImagePosition previousImage;
    const uint32 frames = static_cast<uint32>(END_SECONDS * rate);
    for (uint32 frame = 0; frame <= frames; ++frame)
    {
        const float64 seconds = static_cast<float64>(frame) / rate;
        const bool isPresent = seconds >= ADMIT_SECONDS && seconds < REMOVE_SECONDS;
        const float64 eased = SmoothStep((seconds - ADMIT_SECONDS) / EASE_SECONDS) -
                              SmoothStep((seconds - REMOVE_SECONDS) / EASE_SECONDS);
        targets[2].Weight = static_cast<float32>(eased);
        if (shouldEase == false)
        {
            targets[2].Weight = 1;
        }
        const bool isSubmitted = shouldEase == true ? eased > 0 : isPresent;
        CameraSample sample;
        REQUIRE(director.TryUpdate(
                    {
                        .DeltaSeconds = 1.0 / rate,
                        .ViewportAspect = ASPECT,
                        .FramingTargets = {targets.GetData(), isSubmitted == true ? ALL : ALL - 1},
                    },
                    sample) == CameraStatus::Success);
        const ImagePosition image = Project(sample, targets[0].CenterWorld);
        if (frame > 0)
        {
            largest.Eye = math::Max(largest.Eye, math::Distance(sample.Pose.Position, previousEye));
            largest.Image = math::Max(largest.Image, std::hypot(image.X - previousImage.X, image.Y - previousImage.Y));
        }
        previousEye = sample.Pose.Position;
        previousImage = image;
    }
    return largest;
}
} // namespace

TEST_CASE("A combat group keeps its highest priority in frame and names the lost level", "[camera]")
{
    constexpr usize FRAME_COUNT = 600;
    const CameraRigDefinition definition = MakeCombatDefinition();
    const CameraFramingRectangle& safe = definition.Framing.SafeRectangle;
    CameraDirector director;
    CameraDirector equalDirector;
    REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    REQUIRE(equalDirector.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    usize fitCount = 0;
    usize lostOthersCount = 0;
    usize lostEliteCount = 0;
    usize equalLossCount = 0;
    for (usize frame = 0; frame <= FRAME_COUNT; ++frame)
    {
        Targets targets = MakeCombatGroup(static_cast<float64>(frame) / static_cast<float64>(FRAME_COUNT));
        CameraFrameInput input{ .ViewportAspect = ASPECT, .FramingTargets = {targets.GetData(), targets.GetSize()} };
        CameraSample sample;
        CameraDirectorTrace trace;
        REQUIRE(director.TryUpdate(input, sample, &trace) == CameraStatus::Success);
        INFO("frame " << frame);
        REQUIRE(IsFramed(sample, targets[0], safe) == true);
        const LostLevel lost = FindLostLevel(sample, targets, safe);
        REQUIRE(trace.Framing.HasLostPriority == lost.HasLost);
        REQUIRE((trace.Framing.Status == CameraFramingStatus::Fits) == (lost.HasLost == false));
        if (lost.HasLost == true)
        {
            REQUIRE(trace.Framing.LostPriority == lost.Priority);
            REQUIRE(trace.Framing.Limit == CameraFramingLimit::AuthoredLimits);
        }
        fitCount += lost.HasLost == false ? 1U : 0U;
        lostOthersCount += lost.HasLost == true && lost.Priority == 1 ? 1U : 0U;
        lostEliteCount += lost.HasLost == true && lost.Priority == ELITE_PRIORITY ? 1U : 0U;

        // Without priorities the same route loses the followed target.
        for (CameraFramingTarget& target : targets)
        {
            target.Priority = 0;
        }
        REQUIRE(equalDirector.TryUpdate(input, sample) == CameraStatus::Success);
        equalLossCount += IsFramed(sample, targets[0], safe) == false ? 1U : 0U;
    }
    // The route visits every outcome, so none of the checks above passes vacuously.
    CHECK(fitCount > 0);
    CHECK(lostOthersCount > 0);
    CHECK(lostEliteCount > 0);
    CHECK(equalLossCount > 0);
}

TEST_CASE("A priority that fits alone within the limits is framed in every group", "[camera]")
{
    constexpr usize GROUP_COUNT = 4000;
    constexpr uint32 HIGHEST = 9;
    Sequence sequence;
    usize framedCount = 0;
    usize limitedCount = 0;
    for (usize trial = 0; trial < GROUP_COUNT; ++trial)
    {
        const CameraRigDefinition definition = MakeLensDefinition(trial);
        Targets targets{};
        for (CameraFramingTarget& target : targets)
        {
            target =
            {
                .CenterWorld = {sequence.Next(-15, 15), sequence.Next(-5, 5), sequence.Next(-30, 5)},
                .Radius = static_cast<float32>(sequence.Next(0, 2)),
                .Priority = static_cast<uint32>(sequence.Next(0, 4)),
            };
        }
        targets[0].Priority = HIGHEST;
        CameraDirector alone;
        CameraDirector grouped;
        REQUIRE(alone.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
        REQUIRE(grouped.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
        CameraSample sample;
        CameraDirectorTrace trace;
        REQUIRE(alone.TryUpdate(
                    {
                        .ViewportAspect = ASPECT,
                        .FramingTargets = {targets.GetData(), 1},
                    },
                    sample,
                    &trace) == CameraStatus::Success);
        if (trace.Framing.Status != CameraFramingStatus::Fits)
        {
            continue;
        }
        REQUIRE(grouped.TryUpdate(
                    {
                        .ViewportAspect = ASPECT,
                        .FramingTargets = {targets.GetData(), targets.GetSize()},
                    },
                    sample,
                    &trace) == CameraStatus::Success);
        INFO("trial " << trial);
        REQUIRE(IsFramed(sample, targets[0], definition.Framing.SafeRectangle) == true);
        REQUIRE((trace.Framing.HasLostPriority == false || trace.Framing.LostPriority < HIGHEST));
        ++framedCount;
        limitedCount += trace.Framing.Status == CameraFramingStatus::FramingLimited ? 1U : 0U;
    }
    CHECK(framedCount > GROUP_COUNT / 4);
    CHECK(limitedCount > GROUP_COUNT / 4);
}

TEST_CASE("Easing a target in and out at the frame edge bounds the view's speed at every rate", "[camera]")
{
    /// One enemy at the edge of the nominal frame and one far outside it, which the limits cannot include.
    struct Admission final
    {
        float64 EnemyDistance = 0;
        /// Bounds in world units and image sizes per second; a frame may change by its share of them.
        float64 EyeSpeed = 0;
        float64 ImageSpeed = 0;
    };
    constexpr StaticArray<Admission, 2> ADMISSIONS{{
        { .EnemyDistance = 7, .EyeSpeed = 15, .ImageSpeed = 0.85 },
        { .EnemyDistance = 14, .EyeSpeed = 45, .ImageSpeed = 1.4 },
    }};
    for (const Admission& admission : ADMISSIONS)
    {
        for (const uint32 rate : FRAME_RATES)
        {
            INFO("enemy at " << admission.EnemyDistance << ", " << rate << " Hz");
            const LargestStep eased = RunAdmission(rate, true, admission.EnemyDistance, MakeCombatDefinition());
            const LargestStep sudden = RunAdmission(rate, false, admission.EnemyDistance, MakeCombatDefinition());
            CHECK(eased.Eye < admission.EyeSpeed / rate);
            CHECK(eased.Image < admission.ImageSpeed / rate);
            // Without a weight the whole change happens in one frame, however short the frame is.
            CHECK(sudden.Eye > 4 * eased.Eye);
            CHECK(sudden.Image > 4 * eased.Image);
        }
    }
}

TEST_CASE("Group framing has no jump in any weight or position", "[camera]")
{
    constexpr usize PATH_COUNT = 90;
    constexpr usize STEP_COUNT = 4000;
    /// World units per step. The paths move targets by at most a few units over all the steps.
    constexpr float64 MAXIMUM_STEP = 0.15;
    Sequence sequence;
    for (usize path = 0; path < PATH_COUNT; ++path)
    {
        const CameraRigDefinition definition = MakeLensDefinition(path);
        CameraDirector director;
        REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
        Targets start{};
        Targets end{};
        for (usize index = 0; index < start.GetSize(); ++index)
        {
            start[index] =
            {
                .CenterWorld = {sequence.Next(-15, 15), sequence.Next(-5, 5), sequence.Next(-30, 5)},
                .Radius = static_cast<float32>(sequence.Next(0, 2)),
                .Priority = static_cast<uint32>(sequence.Next(0, 4)),
                .Weight = static_cast<float32>(math::Clamp(sequence.Next(-0.5, 1.5), 0.0, 1.0)),
            };
            end[index] = start[index];
            end[index].CenterWorld = start[index].CenterWorld +
                                     math::Vector3d{sequence.Next(-2, 2), sequence.Next(-2, 2), sequence.Next(-4, 4)};
            end[index].Weight = static_cast<float32>(math::Clamp(sequence.Next(-0.5, 1.5), 0.0, 1.0));
        }
        end[0].Weight = 1;
        start[1].Weight = 1;
        math::Vector3d previousEye;
        for (usize step = 0; step <= STEP_COUNT; ++step)
        {
            const float64 progress = static_cast<float64>(step) / static_cast<float64>(STEP_COUNT);
            Targets targets = start;
            for (usize index = 0; index < targets.GetSize(); ++index)
            {
                targets[index].CenterWorld =
                    start[index].CenterWorld + (end[index].CenterWorld - start[index].CenterWorld) * progress;
                targets[index].Weight =
                    start[index].Weight + (end[index].Weight - start[index].Weight) * static_cast<float32>(progress);
            }
            CameraSample sample;
            REQUIRE(director.TryUpdate(
                        {
                            .ViewportAspect = ASPECT,
                            .FramingTargets = {targets.GetData(), targets.GetSize()},
                        },
                        sample) == CameraStatus::Success);
            INFO("path " << path << ", step " << step);
            REQUIRE((step == 0 || math::Distance(sample.Pose.Position, previousEye) < MAXIMUM_STEP));
            previousEye = sample.Pose.Position;
        }
    }
}

TEST_CASE("A target that crosses behind the camera does not flip the view", "[camera]")
{
    constexpr usize FRAME_COUNT = 960;
    constexpr float64 START_Z = -6;
    constexpr float64 END_Z = 22;
    constexpr float64 WAVER = 0.02;
    constexpr float64 MAXIMUM_STEP = 0.12;
    const CameraRigDefinition definition = MakeCombatDefinition();
    for (const uint32 priority : {0U, 1U})
    {
        CameraDirector director;
        REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
        StaticArray<CameraFramingTarget, 2> targets{{
            { .CenterWorld = {0, 0, -8}, .Radius = 0.9F, .Priority = 2 * priority },
            { .CenterWorld = {2, 0, START_Z}, .Radius = 0.5F, .Priority = priority },
        }};
        math::Vector3d previousEye;
        bool hasPassedEye = false;
        for (usize frame = 0; frame <= FRAME_COUNT; ++frame)
        {
            // The runner also wavers every frame, so it crosses each plane back and forth.
            const float64 progress = static_cast<float64>(frame) / static_cast<float64>(FRAME_COUNT);
            targets[1].CenterWorld.Z = START_Z + (END_Z - START_Z) * progress + (frame % 2 == 0 ? WAVER : -WAVER);
            CameraSample sample;
            CameraDirectorTrace trace;
            REQUIRE(director.TryUpdate(
                        {
                            .ViewportAspect = ASPECT,
                            .FramingTargets = {targets.GetData(), targets.GetSize()},
                        },
                        sample,
                        &trace) == CameraStatus::Success);
            INFO("priority " << priority << ", frame " << frame);
            REQUIRE((frame == 0 || math::Distance(sample.Pose.Position, previousEye) < MAXIMUM_STEP));
            previousEye = sample.Pose.Position;
            if (targets[1].CenterWorld.Z > sample.Pose.Position.Z)
            {
                hasPassedEye = true;
                CHECK(trace.Framing.HasProjection == false);
                CHECK(trace.Framing.HasTargetBounds[0] == true);
                CHECK(trace.Framing.HasTargetBounds[1] == false);
                CHECK(trace.Framing.HasLostPriority == true);
            }
            if (priority > 0)
            {
                REQUIRE(IsFramed(sample, targets[0], definition.Framing.SafeRectangle) == true);
                REQUIRE((trace.Framing.HasLostPriority == false || trace.Framing.LostPriority == priority));
            }
        }
        CHECK(hasPassedEye == true);
    }
}

TEST_CASE("Collision keeps precedence over a framing priority", "[camera]")
{
    CameraRigDefinition definition = MakeCombatDefinition();
    definition.Collision.IsEnabled = true;
    CameraDirector director;
    REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    const StaticArray<CameraFramingTarget, 2> targets{{
        { .CenterWorld = {7, 0, -8}, .Radius = 0.9F, .Priority = 2 },
        { .CenterWorld = {5, 0, -8}, .Radius = 0.9F, .Priority = 1 },
    }};
    const WallQueries queries;
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.TryUpdate(
                {
                    .DeltaSeconds = 1.0 / 60,
                    .CollisionQueriesOrNull = &queries,
                    .ViewportAspect = ASPECT,
                    .FramingTargets = {targets.GetData(), targets.GetSize()},
                },
                sample,
                &trace) == CameraStatus::Success);
    CHECK(sample.Pose.Position.X <= WallQueries::WALL_X);
    CHECK(trace.Framing.Status == CameraFramingStatus::FramingLimited);
    CHECK(trace.Framing.Limit == CameraFramingLimit::Collision);
    CHECK(trace.Framing.HasLostPriority == true);
    CHECK(trace.Framing.LostPriority == 2);
    CHECK(IsFramed(sample, targets[0], definition.Framing.SafeRectangle) == false);
}

TEST_CASE("Weight zero equals an absent target, and invalid weights are refused", "[camera]")
{
    const CameraRigDefinition definition = MakeCombatDefinition();
    Targets targets{};
    targets[0] = { .CenterWorld = {0, 0, -8}, .Radius = 0.9F, .Priority = 1 };
    targets[1] = { .CenterWorld = {2, 0, -8}, .Radius = 0.9F };
    targets[2] = { .CenterWorld = {40, 0, 5}, .Radius = 3, .Priority = 9, .Weight = 0 };
    CameraDirector director;
    CameraDirector absentDirector;
    REQUIRE(director.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    REQUIRE(absentDirector.SetBaseRig({ .Definition = definition }) == CameraStatus::Success);
    const CameraFrameInput frame{ .ViewportAspect = ASPECT, .FramingTargets = {targets.GetData(), 3} };
    CameraSample sample;
    CameraSample absentSample;
    CameraDirectorTrace trace;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    REQUIRE(absentDirector.TryUpdate({ .ViewportAspect = ASPECT, .FramingTargets = {targets.GetData(), 2} },
                                     absentSample) == CameraStatus::Success);
    CHECK(sample == absentSample);
    CHECK(trace.Framing.Status == CameraFramingStatus::Fits);
    CHECK(trace.Framing.HasLostPriority == false);

    for (const float32 weight : {-0.1F, 1.1F, std::numeric_limits<float32>::quiet_NaN()})
    {
        targets[1].Weight = weight;
        CHECK(director.TryUpdate(frame, sample) == CameraStatus::InvalidInput);
    }
    targets[0].Weight = 0;
    targets[1].Weight = 0;
    CHECK(director.TryUpdate(frame, sample) == CameraStatus::MissingTarget);
    CHECK(sample == absentSample);
}
