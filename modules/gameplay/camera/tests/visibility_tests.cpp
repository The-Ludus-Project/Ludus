// Optional target visibility: the weighted sample pattern against analytic disc coverage, separate cast accounting,
// exhaustion and failure outcomes, and scored recovery that never overrides a clearance decision.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/visibility.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::gameplay::camera;
namespace math = ludus::foundation::math;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

namespace
{
constexpr usize MAX_PANELS = 2;
constexpr float64 TOLERANCE = 1.0e-6;
constexpr float32 WIDE_ASPECT = 16.0F / 9.0F;
constexpr float64 TICK_SECONDS = 1.0 / 60.0;
constexpr uint64 PLAYER = 3;
constexpr uint64 WALL = 12;
constexpr float32 INFINITE_VALUE = std::numeric_limits<float32>::infinity();

/// Opaque rectangle in a plane of constant Z. Only visibility casts see it.
struct Panel final
{
    float64 PlaneZ = 0;
    float64 MinimumX = 0;
    float64 MaximumX = 0;
    float64 MinimumY = 0;
    float64 MaximumY = 0;
};

/// Separates the mandatory guard queries from the thin visibility casts by radius, so each can be scripted alone.
/// The body scene is a floor-to-ceiling wall whose solid side is Z >= WallZ.
class ScriptedQueries final : public CameraCollisionQueries
{
public:
    Panel Panels[MAX_PANELS]{};
    usize PanelCount = 0;
    float64 WallZ = 1.0e6;
    /// Eyes with X below this overlap at their endpoint.
    float64 BlockedBelowX = -1.0e6;
    /// First body query index and first visibility cast index that fail.
    usize FailingBodyQuery = 1000;
    /// One-based body sweep that hits halfway; zero for none.
    usize HittingBodyQuery = 0;
    usize FailingCast = 1000;
    bool ShouldReturnMalformedCast = false;
    mutable usize BodyQueries = 0;
    mutable usize Casts = 0;

    [[nodiscard]] uint64 GetSceneRevision() const noexcept override
    {
        return 5;
    }

    [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept override
    {
        if (sweep.Radius <= CAMERA_VISIBILITY_CAST_RADIUS)
        {
            return castVisibility(sweep, outResult);
        }
        ++BodyQueries;
        if (BodyQueries > FailingBodyQuery)
        {
            return CameraQueryStatus::Unavailable;
        }
        CameraSweepResult result;
        if (BodyQueries == HittingBodyQuery)
        {
            outResult = { .Outcome = CameraSweepOutcome::Hit, .Fraction = 0.5, .BlockerId = WALL };
            return CameraQueryStatus::Success;
        }
        const float64 separation = WallZ - sweep.StartWorld.Z - sweep.Radius;
        if (separation < 0)
        {
            result = { .Outcome = CameraSweepOutcome::StartedOverlapping, .Fraction = 0, .BlockerId = WALL };
        }
        else if (sweep.TranslationWorld.Z > separation)
        {
            result =
            {
                .Outcome = CameraSweepOutcome::Hit,
                .Fraction = separation / sweep.TranslationWorld.Z,
                .BlockerId = WALL,
            };
        }
        outResult = result;
        return CameraQueryStatus::Success;
    }

    [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                     CameraOverlapResult& outResult) const noexcept override
    {
        ++BodyQueries;
        if (BodyQueries > FailingBodyQuery)
        {
            return CameraQueryStatus::Unavailable;
        }
        outResult =
        {
            .IsOverlapping = overlap.CenterWorld.X < BlockedBelowX || overlap.CenterWorld.Z + overlap.Radius > WallZ,
        };
        return CameraQueryStatus::Success;
    }

private:
    [[nodiscard]] CameraQueryStatus castVisibility(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept
    {
        ++Casts;
        if (Casts > FailingCast)
        {
            return CameraQueryStatus::Unavailable;
        }
        CameraSweepResult result;
        for (usize index = 0; index < PanelCount; ++index)
        {
            const Panel& panel = Panels[index];
            const float64 fraction = (panel.PlaneZ - sweep.StartWorld.Z) / sweep.TranslationWorld.Z;
            const math::Vector3d crossing = sweep.StartWorld + sweep.TranslationWorld * fraction;
            if (fraction > 0 && fraction < 1 && crossing.X >= panel.MinimumX && crossing.X <= panel.MaximumX &&
                crossing.Y >= panel.MinimumY && crossing.Y <= panel.MaximumY)
            {
                result = { .Outcome = CameraSweepOutcome::Hit, .Fraction = fraction };
            }
        }
        if (ShouldReturnMalformedCast == true)
        {
            result.Fraction = -1;
        }
        outResult = result;
        return CameraQueryStatus::Success;
    }
};

/// Head and torso of a subject at the origin, 0.4 and 0.6 of the weight.
constexpr CameraVisibilityTarget BODY[] = {
    { .CenterWorld = {0, 0.4, 0}, .Radius = 0.13F, .Weight = 0.4F },
    { .CenterWorld = {0, -0.5, 0}, .Radius = 0.3F, .Weight = 0.6F },
};

/// Right-shoulder shot four units behind the anchor, with both alternates and visibility enabled.
CameraCollisionInput MakeInput()
{
    return
    {
        .Desired = { .Position = {0.8, 0, 4} },
        .Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 1.0F, .NearPlane = 0.1F },
        .ViewportAspect = WIDE_ASPECT,
        .DeltaSeconds = TICK_SECONDS,
        .Parameters =
        {
            .IsEnabled = true,
            .BodyRadius = 0.05F,
            .ShouldTryAlternateShoulder = true,
            .ShouldTryCenteredBoom = true,
            .Visibility = { .IsEnabled = true },
        },
        .VisibilityTargets = BODY,
    };
}

/// Hides everything from the right shoulder at X 0.8 and from the centered boom, and nothing from the left shoulder.
Panel MakeRightPanel()
{
    return { .PlaneZ = 2, .MinimumX = -0.1, .MaximumX = 2, .MinimumY = -2, .MaximumY = 2 };
}

bool AreMeasurementsEqual(const CameraVisibilityMeasurement& first, const CameraVisibilityMeasurement& second)
{
    return first.Status == second.Status && first.VisibleWeight == second.VisibleWeight &&
           first.UnknownWeight == second.UnknownWeight && first.CastCount == second.CastCount;
}

/// Fraction of a unit disc above a horizontal edge at the given height.
float64 GetUncoveredFraction(float64 edge)
{
    const float64 height = math::Clamp(edge, -1.0, 1.0);
    const float64 halfChord = math::Sqrt(1.0 - height * height);
    return (math::Atan2(halfChord, height) - height * halfChord) / math::kPi;
}
} // namespace

TEST_CASE("Region samples follow the analytic coverage of a sliding edge", "[camera][visibility]")
{
    constexpr float64 RADIUS = 0.5;
    constexpr float64 DISTANCE = 100;
    constexpr uint32 STEPS = 200;
    const CameraVisibilityTarget target{ .CenterWorld = {0, 0, -DISTANCE}, .Radius = 0.5F };
    const CameraVisibilityTarget point{ .CenterWorld = {0, 0, -DISTANCE} };
    float64 largestError = 0;
    float64 largestPointError = 0;
    uint32 distinctLevels = 1;
    float64 previousWeight = 1;
    for (uint32 step = 0; step <= STEPS; ++step)
    {
        // The edge rises through the projected disc, halfway between the eye and the target.
        const float64 edge = -1.1 + 2.2 * static_cast<float64>(step) / STEPS;
        ScriptedQueries queries;
        queries.Panels[0] =
        {
            .PlaneZ = -DISTANCE / 2,
            .MinimumX = -2,
            .MaximumX = 2,
            .MinimumY = -2,
            .MaximumY = 0.5 * RADIUS * edge,
        };
        queries.PanelCount = 1;
        CameraVisibilityMeasurement region;
        CameraVisibilityMeasurement single;
        REQUIRE(TryMeasureCameraVisibility({}, {&target, 1}, queries, 4, region) == CameraStatus::Success);
        REQUIRE(TryMeasureCameraVisibility({}, {&point, 1}, queries, 4, single) == CameraStatus::Success);
        REQUIRE(region.Status == CameraVisibilityStatus::Complete);
        CHECK(region.CastCount == CAMERA_VISIBILITY_SAMPLES_PER_TARGET);
        CHECK(single.CastCount == 1);
        const float64 coverage = GetUncoveredFraction(edge);
        largestError = math::Max(largestError, math::Abs(region.VisibleWeight - coverage));
        largestPointError = math::Max(largestPointError, math::Abs(single.VisibleWeight - coverage));
        // The rotated pattern loses one sample at a time.
        CHECK(previousWeight - region.VisibleWeight <= 0.25 + TOLERANCE);
        distinctLevels += region.VisibleWeight < previousWeight ? 1U : 0U;
        previousWeight = region.VisibleWeight;
    }
    CHECK(distinctLevels == 5);
    CHECK(largestError < 0.2);
    CHECK(largestPointError > 0.45);
    SUCCEED("largest coverage error: region " << largestError << ", center ray " << largestPointError);
}

TEST_CASE("Weights combine regions and any viewing direction orients the disc", "[camera][visibility]")
{
    ScriptedQueries queries;
    queries.Panels[0] = { .PlaneZ = 2, .MinimumX = -2, .MaximumX = 2, .MinimumY = -2, .MaximumY = 0 };
    queries.PanelCount = 1;
    CameraVisibilityMeasurement measurement;
    REQUIRE(TryMeasureCameraVisibility({ .Position = {0, 0, 4} }, BODY, queries, 8, measurement) ==
            CameraStatus::Success);
    CHECK(measurement.Status == CameraVisibilityStatus::Complete);
    CHECK(math::Abs(measurement.VisibleWeight - 0.4) < TOLERANCE);
    CHECK(measurement.UnknownWeight == 0);

    // Along camera right, at the eye itself, and behind the camera: every direction has a usable disc.
    const CameraVisibilityTarget awkward[] = {
        { .CenterWorld = {5, 0, 0}, .Radius = 0.5F },
        { .CenterWorld = {}, .Radius = 0.5F },
        { .CenterWorld = {0, 0, 5}, .Radius = 0.5F },
    };
    const ScriptedQueries open;
    REQUIRE(TryMeasureCameraVisibility({}, awkward, open, 12, measurement) == CameraStatus::Success);
    CHECK(measurement.VisibleWeight == 1);
    CHECK(measurement.CastCount == 12);
}

TEST_CASE("Malformed measurement input preserves the output", "[camera][visibility]")
{
    const ScriptedQueries queries;
    const CameraVisibilityMeasurement sentinel{ .VisibleWeight = 0.125, .CastCount = 99 };
    CameraVisibilityMeasurement measurement = sentinel;
    const CameraVisibilityTarget five[MAX_CAMERA_VISIBILITY_TARGETS + 1]{};
    CHECK(TryMeasureCameraVisibility({}, five, queries, 8, measurement) == CameraStatus::CapacityExceeded);
    const CameraVisibilityTarget malformed[] = {
        { .CenterWorld = {static_cast<float64>(INFINITE_VALUE), 0, 0} },
        { .Radius = -1 },
        { .Radius = INFINITE_VALUE },
        { .Weight = 0 },
        { .Weight = -1 },
        { .Weight = INFINITE_VALUE },
    };
    for (const CameraVisibilityTarget& target : malformed)
    {
        CHECK(TryMeasureCameraVisibility({}, {&target, 1}, queries, 8, measurement) == CameraStatus::InvalidInput);
    }
    CHECK(TryMeasureCameraVisibility({}, {nullptr, 1}, queries, 8, measurement) == CameraStatus::InvalidInput);
    CHECK(TryMeasureCameraVisibility({ .Orientation = {0, 0, 0, 2} }, BODY, queries, 8, measurement) ==
          CameraStatus::InvalidInput);
    CHECK(AreMeasurementsEqual(measurement, sentinel) == true);
    CHECK(queries.Casts == 0);
    REQUIRE(TryMeasureCameraVisibility({}, {}, queries, 8, measurement) == CameraStatus::Success);
    CHECK(measurement.Status == CameraVisibilityStatus::NoTargets);
    CHECK(measurement.VisibleWeight == 0);

    CameraCollisionInput input = MakeInput();
    input.VisibilityTargets = malformed;
    CameraCollisionState state;
    CameraCollisionResult result;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::CapacityExceeded);
    input.VisibilityTargets = {malformed, 1};
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::InvalidInput);
    CHECK(state.IsPrimed == false);
    // A rig that did not enable the stage ignores the regions.
    input.Parameters.Visibility.IsEnabled = false;
    CHECK(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Visibility.Status == CameraVisibilityStatus::Disabled);
}

TEST_CASE("Rig definitions validate visibility parameters", "[camera][visibility]")
{
    CameraRigDefinition definition;
    CHECK(ValidateCameraRigDefinition(definition) == CameraStatus::Success);
    const auto isRejected = [&](const CameraVisibilityParameters& parameters) {
        definition.Collision.Visibility = parameters;
        return ValidateCameraRigDefinition(definition) == CameraStatus::InvalidInput;
    };
    CHECK(isRejected({ .TargetVisibleWeight = 0 }) == true);
    CHECK(isRejected({ .TargetVisibleWeight = 1.01F }) == true);
    CHECK(isRejected({ .TargetVisibleWeight = std::numeric_limits<float32>::quiet_NaN() }) == true);
    CHECK(isRejected({ .MaximumCasts = static_cast<uint32>(MAX_CAMERA_VISIBILITY_CASTS) + 1 }) == true);
    CHECK(isRejected({ .Costs = { .Visibility = -1 } }) == true);
    CHECK(isRejected({ .Costs = { .Composition = -1 } }) == true);
    CHECK(isRejected({ .Costs = { .ControlDeviation = INFINITE_VALUE } }) == true);
    CHECK(isRejected({ .Costs = { .Travel = -1 } }) == true);
    CHECK(isRejected({ .IsEnabled = true, .TargetVisibleWeight = 1, .MaximumCasts = 0 }) == false);
}

TEST_CASE("Scores keep components separate and the clearer shoulder wins", "[camera][visibility]")
{
    ScriptedQueries queries;
    CameraCollisionInput input = MakeInput();
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
    CHECK(result.Visibility.Status == CameraVisibilityStatus::Complete);
    CHECK(result.Visibility.VisibleWeight == 1);
    CHECK(result.Visibility.IsTargetMet == true);
    // A visible base ends the search: one region set of casts and no optional sweeps.
    CHECK(result.Visibility.CastCount == 8);
    CHECK(result.Visibility.ScoreCount == 1);
    CHECK(result.QueryCount == queries.BodyQueries);
    CHECK(queries.BodyQueries == 2);
    CHECK(result.Visibility.Scores[0].Cost == 0);

    queries.Panels[0] = MakeRightPanel();
    queries.PanelCount = 1;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    const CameraVisibilityTrace& trace = result.Visibility;
    REQUIRE(trace.ScoreCount == 3);
    CHECK(trace.CastCount == 24);
    CHECK(result.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(state.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(state.SafeEyeWorld == result.Pose.Position);
    CHECK(result.Pose.Position.X < -0.79);
    CHECK(result.Pose.Orientation == input.Desired.Orientation);
    CHECK(trace.VisibleWeight == 1);
    CHECK(trace.IsTargetMet == true);
    CHECK(result.IsCut == false);

    const CameraCandidateScore& desired = trace.Scores[0];
    const CameraCandidateScore& alternate = trace.Scores[1];
    CHECK(desired.Candidate == CameraCollisionCandidate::Desired);
    CHECK(desired.VisibleWeight == 0);
    CHECK(desired.CompositionError == 0);
    CHECK(desired.ControlDeviation == 0);
    CHECK(desired.Travel == 0);
    CHECK(math::Abs(desired.Cost - 0.75) < TOLERANCE);
    CHECK(alternate.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(alternate.VisibleWeight == 1);
    // 1.6 units sideways at depth 4 with a one-radian vertical field of view.
    const float64 expectedComposition = 1.6 / (4 * 2 * math::Sin(0.5) / math::Cos(0.5));
    const float64 expectedTravel = 1.6 / math::Sqrt(0.8 * 0.8 + 4 * 4);
    CHECK(math::Abs(alternate.CompositionError - expectedComposition) < TOLERANCE);
    CHECK(math::Abs(alternate.ControlDeviation - expectedTravel) < TOLERANCE);
    CHECK(math::Abs(alternate.Travel - expectedTravel) < TOLERANCE);
    CHECK(math::Abs(alternate.Cost - (0.1 * expectedComposition + 0.1 * expectedTravel)) < TOLERANCE);
    CHECK(trace.Scores[2].Candidate == CameraCollisionCandidate::CenteredBoom);

    // Staying costs no travel; the controlled shot returns as soon as it is visible again.
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(result.Visibility.Scores[1].Travel == 0);
    queries.PanelCount = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);

    // Without a visibility cost every other component favors the controlled shot.
    queries.PanelCount = 1;
    input.Parameters.Visibility.Costs.Visibility = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
    CHECK(result.Visibility.IsTargetMet == false);
    // Equal costs keep the earlier candidate.
    input.Parameters.Visibility.Costs = { .Visibility = 0, .Composition = 0, .ControlDeviation = 0, .Travel = 0 };
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
}

TEST_CASE("Composition error uses the orthographic span and saturates behind the eye", "[camera][visibility]")
{
    ScriptedQueries queries;
    queries.Panels[0] = MakeRightPanel();
    queries.PanelCount = 1;
    CameraCollisionInput input = MakeInput();
    input.Lens =
    {
        .Projection = CameraProjection::OrthographicFinite,
        .VerticalSpan = 4,
        .NearPlane = 0.1F,
        .FarPlane = 50,
    };
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    REQUIRE(result.Visibility.ScoreCount == 3);
    CHECK(math::Abs(result.Visibility.Scores[1].CompositionError - 0.4) < TOLERANCE);

    input = MakeInput();
    const CameraVisibilityTarget behind[] = {{ .CenterWorld = {0, 0, 9} }};
    input.VisibilityTargets = behind;
    state = {};
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Visibility.Scores[0].CompositionError == 1);
}

TEST_CASE("Exhausted casts are unknown weight and keep the validated base", "[camera][visibility]")
{
    // The right panel hides the base, so only a completed search may leave it.
    for (uint32 maximumCasts = 0; maximumCasts <= 24; ++maximumCasts)
    {
        for (const usize panelCount : {usize{0}, usize{1}})
        {
            CAPTURE(maximumCasts, panelCount);
            ScriptedQueries queries;
            queries.Panels[0] = MakeRightPanel();
            queries.PanelCount = panelCount;
            CameraCollisionInput input = MakeInput();
            input.Parameters.Visibility.MaximumCasts = maximumCasts;
            CameraCollisionState state;
            CameraCollisionResult result;
            REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
            const CameraVisibilityTrace& trace = result.Visibility;
            CHECK(trace.CastCount == queries.Casts);
            CHECK(trace.CastCount <= maximumCasts);
            CHECK(result.QueryCount == queries.BodyQueries);
            const uint32 needed = panelCount == 0 ? 8U : 24U;
            if (maximumCasts >= needed)
            {
                CHECK(trace.Status == CameraVisibilityStatus::Complete);
                CHECK(trace.IsTargetMet == true);
                continue;
            }
            CHECK(trace.Status == CameraVisibilityStatus::Exhausted);
            if (maximumCasts < 8)
            {
                CHECK(result.Candidate == CameraCollisionCandidate::Desired);
                CHECK(result.Pose == input.Desired);
                CHECK(trace.UnknownWeight > 0);
                CHECK(trace.ScoreCount == 0);
                const float64 known = panelCount == 0 ? 1.0 - trace.UnknownWeight : 0.0;
                CHECK(math::Abs(trace.VisibleWeight - known) < TOLERANCE);
                // Seven of eight casts can prove 0.85 visible; anything below the target stays unmet.
                CHECK(trace.IsTargetMet == (trace.VisibleWeight >= 0.75));
            }
            else if (maximumCasts < 16)
            {
                // The base is measured, but a partly measured alternate cannot replace it.
                CHECK(result.Candidate == CameraCollisionCandidate::Desired);
                CHECK(trace.IsTargetMet == false);
                CHECK(trace.ScoreCount == 1);
            }
            else
            {
                CHECK(result.Candidate == CameraCollisionCandidate::AlternateShoulder);
                CHECK(trace.ScoreCount == 2);
            }
        }
    }
}

TEST_CASE("Failed visibility work never fails the mandatory solve", "[camera][visibility]")
{
    for (usize failingCast = 0; failingCast < 24; ++failingCast)
    {
        for (const bool isMalformed : {false, true})
        {
            CAPTURE(failingCast, isMalformed);
            ScriptedQueries queries;
            queries.Panels[0] = MakeRightPanel();
            queries.PanelCount = 1;
            queries.FailingCast = isMalformed == true ? 1000 : failingCast;
            queries.ShouldReturnMalformedCast = isMalformed;
            const CameraCollisionInput input = MakeInput();
            CameraCollisionState state;
            CameraCollisionResult result;
            REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
            CHECK(result.Visibility.Status == CameraVisibilityStatus::Unavailable);
            CHECK(result.Visibility.CastCount == queries.Casts);
            const bool isAlternateMeasured = isMalformed == false && failingCast >= 16;
            CHECK((result.Candidate == CameraCollisionCandidate::AlternateShoulder) == isAlternateMeasured);
        }
    }

    // The base takes two queries. A failure in an optional candidate's checks keeps the base; the same failure in
    // the base still aborts the update.
    for (usize failingQuery = 0; failingQuery < 6; ++failingQuery)
    {
        CAPTURE(failingQuery);
        ScriptedQueries queries;
        queries.Panels[0] = MakeRightPanel();
        queries.PanelCount = 1;
        queries.FailingBodyQuery = failingQuery;
        CameraCollisionState state;
        CameraCollisionResult result;
        const CameraStatus status = TrySolveCameraCollision(MakeInput(), queries, state, result);
        CHECK(status == (failingQuery < 2 ? CameraStatus::QueryUnavailable : CameraStatus::Success));
        CHECK(state.IsPrimed == (failingQuery >= 2));
        if (failingQuery >= 2)
        {
            CHECK(result.Visibility.Status == CameraVisibilityStatus::Unavailable);
        }
    }
}

TEST_CASE("Visibility neither delays clearance nor authorizes an unsafe eye", "[camera][visibility]")
{
    ScriptedQueries queries;
    CameraCollisionInput input = MakeInput();
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);

    // A wall arrives with the occluder on a paused tick. Whichever candidate wins is clear of the wall at once.
    queries.Panels[0] = MakeRightPanel();
    queries.Panels[0].PlaneZ = 1;
    queries.PanelCount = 1;
    queries.WallZ = 3;
    input.DeltaSeconds = 0;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Pose.Position.Z + result.GuardRadius <= 3);
    CHECK(result.IsBoomCompressed == true);
    CHECK(result.IsCut == true);

    // Exhaustion on that same transition leaves the clearance answer of a solve without the stage.
    CameraCollisionInput disabled = input;
    disabled.Parameters.Visibility.IsEnabled = false;
    input.Parameters.Visibility.MaximumCasts = 3;
    CameraCollisionState measuredState{ .IsPrimed = true, .SafeEyeWorld = input.Desired.Position };
    CameraCollisionState disabledState = measuredState;
    CameraCollisionResult disabledResult;
    REQUIRE(TrySolveCameraCollision(input, queries, measuredState, result) == CameraStatus::Success);
    REQUIRE(TrySolveCameraCollision(disabled, queries, disabledState, disabledResult) == CameraStatus::Success);
    CHECK(result.Pose == disabledResult.Pose);
    CHECK(result.QueryCount == disabledResult.QueryCount);
    CHECK(measuredState.SafeEyeWorld == disabledState.SafeEyeWorld);

    // The clearer shoulder is inside a blocker, so it is never scored.
    input = MakeInput();
    queries.WallZ = 1.0e6;
    queries.BlockedBelowX = 0.5;
    state = {};
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
    CHECK(result.Visibility.Status == CameraVisibilityStatus::Complete);
    CHECK(result.Visibility.ScoreCount == 1);
    CHECK(result.Visibility.IsTargetMet == false);
}

TEST_CASE("A clearer candidate replaces the base's detour waypoint in the trace", "[camera][visibility]")
{
    for (const usize panelCount : {usize{0}, usize{1}})
    {
        CAPTURE(panelCount);
        ScriptedQueries queries;
        // The base's movement sweep is its second query; both detour legs and the waypoint reach are clear.
        queries.HittingBodyQuery = 2;
        queries.Panels[0] = MakeRightPanel();
        queries.PanelCount = panelCount;
        CameraCollisionState state{ .IsPrimed = true, .SafeEyeWorld = {0.8, 0, 3} };
        CameraCollisionResult result;
        REQUIRE(TrySolveCameraCollision(MakeInput(), queries, state, result) == CameraStatus::Success);
        const bool isReplaced = panelCount != 0;
        CHECK(result.Candidate ==
              (isReplaced == true ? CameraCollisionCandidate::AlternateShoulder : CameraCollisionCandidate::Desired));
        CHECK(result.Detour == (isReplaced == true ? CameraDetourOutcome::NotTried : CameraDetourOutcome::Waypoint));
        CHECK(result.IsMovementBlocked == (isReplaced == false));
        CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
    }
}

TEST_CASE("A held pose reports its visible weight without a score", "[camera][visibility]")
{
    ScriptedQueries queries;
    CameraCollisionInput input = MakeInput();
    input.Parameters.MinimumBoomLength = 3;
    CameraCollisionState state{ .IsPrimed = true, .SafeEyeWorld = {0.5, 0, 1} };
    queries.WallZ = 2;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(result.Visibility.Status == CameraVisibilityStatus::Complete);
    CHECK(result.Visibility.VisibleWeight == 1);
    CHECK(result.Visibility.IsTargetMet == true);
    CHECK(result.Visibility.ScoreCount == 0);
}

TEST_CASE("Both allowances stay within their separate bounds", "[camera][visibility]")
{
    ScriptedQueries queries;
    queries.Panels[0] = { .PlaneZ = 2, .MinimumX = -9, .MaximumX = 9, .MinimumY = -9, .MaximumY = 9 };
    queries.PanelCount = 1;
    CameraVisibilityTarget regions[MAX_CAMERA_VISIBILITY_TARGETS]{};
    for (CameraVisibilityTarget& region : regions)
    {
        region.Radius = 0.2F;
    }
    CameraCollisionInput input = MakeInput();
    input.VisibilityTargets = regions;
    CameraCollisionState state;
    CameraCollisionResult result;
    REQUIRE(TrySolveCameraCollision(input, queries, state, result) == CameraStatus::Success);
    CHECK(result.Visibility.Status == CameraVisibilityStatus::Complete);
    CHECK(result.Visibility.CastCount == MAX_CAMERA_VISIBILITY_CASTS);
    CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
    // Nothing is visible anywhere, so the controlled shot remains.
    CHECK(result.Candidate == CameraCollisionCandidate::Desired);
    CHECK(result.Visibility.VisibleWeight == 0);
}

TEST_CASE("The director measures and scores in its presentation update", "[camera][visibility][director]")
{
    const CameraCollisionInput solve = MakeInput();
    CameraDirector director;
    const CameraRigRequest request
    {
        .Definition =
        {
            .Recipe = CameraRecipe::Orbit,
            .Lens = solve.Lens,
            .Orbit = { .ShoulderOffset = {0.8F, 0, 0}, .ArmLength = 4 },
            .Collision = solve.Parameters,
        },
        .BindingId = PLAYER,
    };
    REQUIRE(director.SetBaseRig(request) == CameraStatus::Success);
    ScriptedQueries queries;
    const CameraTargetSample targets[] = {{ .BindingId = PLAYER }};
    CameraFrameInput frame
    {
        .DeltaSeconds = TICK_SECONDS,
        .Targets = targets,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = WIDE_ASPECT,
    };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.Collision.Visibility.Status == CameraVisibilityStatus::NoTargets);
    CHECK(trace.Collision.Visibility.IsTargetMet == false);
    CHECK(queries.Casts == 0);

    frame.VisibilityTargets = BODY;
    queries.Panels[0] = MakeRightPanel();
    queries.PanelCount = 1;
    REQUIRE(director.TryUpdate(frame, sample, &trace) == CameraStatus::Success);
    CHECK(trace.Collision.Candidate == CameraCollisionCandidate::AlternateShoulder);
    CHECK(trace.Collision.Visibility.VisibleWeight == 1);
    CHECK(trace.CutReason == CameraCutReason::None);
    CHECK(sample.Pose.Position.X < -0.79);

    const CameraSample published = sample;
    const CameraVisibilityTarget malformed[] = {{ .Weight = 0 }};
    frame.VisibilityTargets = malformed;
    CHECK(director.TryUpdate(frame, sample, &trace) == CameraStatus::InvalidInput);
    CHECK(sample == published);
    CHECK(director.GetPublished() == published);
}
