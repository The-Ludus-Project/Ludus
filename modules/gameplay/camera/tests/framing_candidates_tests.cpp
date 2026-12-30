// Screen order and target visibility chosen between authored views, checked with projections and ray coverage that do
// not use the module's own projection.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/framing_candidates.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace ludus::gameplay::camera;
namespace math = ludus::foundation::math;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint64;
using ludus::foundation::usize;

namespace
{
constexpr usize VIEW_COUNT = 2;
constexpr float32 WIDE_ASPECT = 16.0F / 9.0F;
constexpr float32 TALL_ASPECT = 9.0F / 16.0F;
constexpr float64 TOLERANCE = 1.0e-5;
using Views = StaticArray<CameraSample, VIEW_COUNT>;
using Targets = StaticArray<CameraFramingTarget, VIEW_COUNT>;

CameraFramingParameters MakeFraming()
{
    return
    {
        .IsEnabled = true,
        .Composition = {0.5F, 0.5F},
        .SafeRectangle = { .Minimum = {0.1F, 0.1F}, .Maximum = {0.9F, 0.9F} },
        .MaximumDolly = 10,
    };
}

CameraSample MakeView()
{
    CameraSample view;
    view.Pose.Position = {0, 0.5, 5};
    view.Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 0.9F, .NearPlane = 0.1F };
    return view;
}

math::Vector3d GetAxis(const CameraPose& pose, math::Vector3 axisCamera)
{
    const math::Vector3 axisWorld = math::Rotate(pose.Orientation, axisCamera);
    return {static_cast<float64>(axisWorld.X), static_cast<float64>(axisWorld.Y), static_cast<float64>(axisWorld.Z)};
}

/// Image position in [0, 1] from the pose's axes and the lens formula, with Y down.
math::Vector2d ProjectPoint(const CameraSample& sample, float32 aspect, math::Vector3d pointWorld)
{
    const math::Vector3d offset = pointWorld - sample.Pose.Position;
    const float64 depth = math::Dot(offset, GetAxis(sample.Pose, {0, 0, -1}));
    REQUIRE(depth > 0);
    const float64 height = 2 * depth * std::tan(static_cast<float64>(sample.Lens.VerticalFov) / 2);
    return {0.5 + math::Dot(offset, GetAxis(sample.Pose, {1, 0, 0})) / (height * static_cast<float64>(aspect)),
            0.5 - math::Dot(offset, GetAxis(sample.Pose, {0, 1, 0})) / height};
}

void CheckContained(const CameraSample& sample, float32 aspect, const Targets& targets, bool isFirstLeft)
{
    for (const CameraFramingTarget& target : targets)
    {
        for (const math::Vector3 axis : {math::Vector3{1, 0, 0}, math::Vector3{0, 1, 0}})
        {
            for (const float64 side : {-1.0, 1.0})
            {
                const math::Vector2d image = ProjectPoint(
                    sample,
                    aspect,
                    target.CenterWorld + GetAxis(sample.Pose, axis) * (side * static_cast<float64>(target.Radius)));
                CHECK(image.X >= 0.1 - TOLERANCE);
                CHECK(image.X <= 0.9 + TOLERANCE);
                CHECK(image.Y >= 0.1 - TOLERANCE);
                CHECK(image.Y <= 0.9 + TOLERANCE);
            }
        }
    }
    const float64 first = ProjectPoint(sample, aspect, targets[0].CenterWorld).X;
    const float64 second = ProjectPoint(sample, aspect, targets[1].CenterWorld).X;
    CHECK((first < second) == isFirstLeft);
}

/// Opaque rectangle in a plane of constant Z.
class PanelQueries final : public CameraCollisionQueries
{
public:
    float64 PlaneZ = 2;
    float64 MinimumX = 0;
    float64 MaximumX = 0;
    bool IsAvailable = true;
    mutable usize Casts = 0;

    [[nodiscard]] bool IsBlocked(math::Vector3d start, math::Vector3d translation) const noexcept
    {
        const float64 fraction = (PlaneZ - start.Z) / translation.Z;
        const float64 crossing = start.X + translation.X * fraction;
        return fraction > 0 && fraction < 1 && crossing >= MinimumX && crossing <= MaximumX;
    }

    [[nodiscard]] uint64 GetSceneRevision() const noexcept override
    {
        return 1;
    }

    [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept override
    {
        ++Casts;
        if (IsAvailable == false)
        {
            return CameraQueryStatus::Unavailable;
        }
        outResult = {};
        if (IsBlocked(sweep.StartWorld, sweep.TranslationWorld) == true)
        {
            outResult = { .Outcome = CameraSweepOutcome::Hit, .Fraction = 0.5 };
        }
        return CameraQueryStatus::Success;
    }

    [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap&,
                                                     CameraOverlapResult& outResult) const noexcept override
    {
        outResult = {};
        return CameraQueryStatus::Success;
    }
};

/// Fraction of the target's own pixels that a ray-traced image of the view shows, by exact ray intersection.
float64 RenderCoverage(const CameraSample& sample, const CameraFramingTarget& target, const PanelQueries& panel)
{
    constexpr usize IMAGE_SIZE = 400;
    const float64 halfHeight = std::tan(static_cast<float64>(sample.Lens.VerticalFov) / 2);
    const math::Vector3d right = GetAxis(sample.Pose, {1, 0, 0});
    const math::Vector3d up = GetAxis(sample.Pose, {0, 1, 0});
    const math::Vector3d forward = GetAxis(sample.Pose, {0, 0, -1});
    const math::Vector3d toCenter = target.CenterWorld - sample.Pose.Position;
    usize covered = 0;
    usize visible = 0;
    for (usize row = 0; row < IMAGE_SIZE; ++row)
    {
        for (usize column = 0; column < IMAGE_SIZE; ++column)
        {
            const float64 x = (2 * (static_cast<float64>(column) + 0.5) / static_cast<float64>(IMAGE_SIZE) - 1) *
                              halfHeight * static_cast<float64>(WIDE_ASPECT);
            const float64 y =
                (1 - 2 * (static_cast<float64>(row) + 0.5) / static_cast<float64>(IMAGE_SIZE)) * halfHeight;
            const math::Vector3d direction = forward + right * x + up * y;
            const float64 along = math::Dot(toCenter, direction) / math::LengthSquared(direction);
            const float64 radius = static_cast<float64>(target.Radius);
            const float64 inside = radius * radius - math::LengthSquared(toCenter - direction * along);
            if (inside < 0)
            {
                continue;
            }
            ++covered;
            const float64 hit = along - std::sqrt(inside / math::LengthSquared(direction));
            visible += panel.IsBlocked(sample.Pose.Position, direction * hit) == true ? 0 : 1;
        }
    }
    REQUIRE(covered > 0);
    return static_cast<float64>(visible) / static_cast<float64>(covered);
}
} // namespace

TEST_CASE("Opposite sides of the target line give opposite screen orders", "[camera]")
{
    Targets targets{
        {{ .CenterWorld = {-1.2, 0.4, 0.6}, .Radius = 0.4F }, { .CenterWorld = {1.1, 0.6, -0.7}, .Radius = 0.5F }}};
    Views views{{MakeView(), {}}};
    REQUIRE(TryTurnFramingView(views[0], {targets.GetData(), VIEW_COUNT}, math::kPiF, views[1]) ==
            CameraStatus::Success);
    CameraFramingSelectionInput input
    {
        .NominalViews = {views.GetData(), VIEW_COUNT},
        .Framing = MakeFraming(),
        .Targets = {targets.GetData(), VIEW_COUNT},
    };
    for (const float32 aspect : {WIDE_ASPECT, TALL_ASPECT})
    {
        input.ViewportAspect = aspect;
        CameraFramingSelection selection;
        // Fitting alone accepts the first view and leaves the order to its side.
        input.Order = CameraScreenOrder::Any;
        REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
        CHECK(selection.Index == 0);
        CHECK(selection.Candidates[1].Outcome == CameraFramingOutcome::Accepted);
        CheckContained(selection.Candidates[0].Sample, aspect, targets, true);
        CheckContained(selection.Candidates[1].Sample, aspect, targets, false);

        input.Order = CameraScreenOrder::FirstRightOfSecond;
        REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
        CHECK(selection.Index == 1);
        CHECK(selection.HasSwitched == false);
        CHECK(selection.Candidates[0].Outcome == CameraFramingOutcome::OrderReversed);

        input.Order = CameraScreenOrder::FirstLeftOfSecond;
        REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
        CHECK(selection.Index == 0);
        CHECK(selection.Candidates[1].Outcome == CameraFramingOutcome::OrderReversed);
    }

    CameraSample restored;
    REQUIRE(TryTurnFramingView(views[1], {targets.GetData(), VIEW_COUNT}, math::kPiF, restored) ==
            CameraStatus::Success);
    CHECK(math::Distance(restored.Pose.Position, views[0].Pose.Position) < TOLERANCE);
    CHECK(math::Distance(GetAxis(restored.Pose, {0, 0, -1}), GetAxis(views[0].Pose, {0, 0, -1})) < TOLERANCE);
}

TEST_CASE("Moving targets keep the accepted side until the order is lost and then switch once", "[camera]")
{
    constexpr usize STEP_COUNT = 240;
    constexpr float64 WAVER = 0.01;
    Targets targets{};
    targets[0].Radius = 0.3F;
    targets[1].Radius = 0.3F;
    const CameraSample view = MakeView();
    usize incumbent = NO_CAMERA_FRAMING_CANDIDATE;
    usize switchCount = 0;
    for (usize step = 0; step < STEP_COUNT; ++step)
    {
        // The pair turns half a turn about its center, wavering every step.
        const float64 angle = math::kPi * static_cast<float64>(step) / static_cast<float64>(STEP_COUNT - 1) +
                              (step % 2 == 0 ? WAVER : -WAVER);
        targets[0].CenterWorld = {-std::cos(angle), 0.5, -std::sin(angle)};
        targets[1].CenterWorld = {std::cos(angle), 0.5, std::sin(angle)};
        Views views{{view, {}}};
        REQUIRE(TryTurnFramingView(view, {targets.GetData(), VIEW_COUNT}, math::kPiF, views[1]) ==
                CameraStatus::Success);
        CameraFramingSelection selection;
        REQUIRE(TrySelectCameraFraming(
                    {
                        .NominalViews = {views.GetData(), VIEW_COUNT},
                        .Framing = MakeFraming(),
                        .Targets = {targets.GetData(), VIEW_COUNT},
                        .ViewportAspect = WIDE_ASPECT,
                        .Order = CameraScreenOrder::FirstLeftOfSecond,
                        .Incumbent = incumbent,
                    },
                    selection) == CameraStatus::Success);
        const CameraFramingCandidate& chosen = selection.Candidates[selection.Index];
        REQUIRE(chosen.Outcome == CameraFramingOutcome::Accepted);
        const float64 first = ProjectPoint(chosen.Sample, WIDE_ASPECT, targets[0].CenterWorld).X;
        const float64 second = ProjectPoint(chosen.Sample, WIDE_ASPECT, targets[1].CenterWorld).X;
        CHECK((second - first) * static_cast<float64>(WIDE_ASPECT) >
              -static_cast<float64>(DEFAULT_CAMERA_ORDER_TOLERANCE) - TOLERANCE);
        switchCount += selection.HasSwitched == true ? 1 : 0;
        incumbent = selection.Index;
    }
    CHECK(switchCount == 1);
    CHECK(incumbent == 1);
}

TEST_CASE("A shot without an acceptable view keeps a drawable fallback and its reason", "[camera]")
{
    const Targets targets{
        {{ .CenterWorld = {-4, 0.5, 0}, .Radius = 0.5F }, { .CenterWorld = {4, 0.5, 0}, .Radius = 0.5F }}};
    Views views{{MakeView(), {}}};
    REQUIRE(TryTurnFramingView(views[0], {targets.GetData(), VIEW_COUNT}, math::kPiF, views[1]) ==
            CameraStatus::Success);
    CameraFramingSelectionInput input
    {
        .NominalViews = {views.GetData(), VIEW_COUNT},
        .Framing = MakeFraming(),
        .Targets = {targets.GetData(), VIEW_COUNT},
        .ViewportAspect = TALL_ASPECT,
        .Order = CameraScreenOrder::FirstRightOfSecond,
        .Incumbent = 0,
    };
    input.Framing.MaximumDolly = 0;
    CameraFramingSelection selection;
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Index == 0);
    CHECK(selection.HasSwitched == false);
    const CameraFramingCandidate& kept = selection.Candidates[0];
    CHECK(kept.Outcome == CameraFramingOutcome::FramingLimited);
    CHECK(kept.Framing.Limit == CameraFramingLimit::AuthoredLimits);
    CHECK(ValidateCameraSample(kept.Sample) == CameraStatus::Success);
    CHECK(kept.Sample.Pose.Orientation == views[0].Pose.Orientation);

    // A fitting view in the wrong order is a better first shot than one that does not fit.
    input.Incumbent = NO_CAMERA_FRAMING_CANDIDATE;
    input.Framing.MaximumDolly = 40;
    input.NominalViews = {views.GetData(), 1};
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Index == 0);
    CHECK(selection.Candidates[0].Outcome == CameraFramingOutcome::OrderReversed);

    const CameraFramingSelection accepted = selection;
    input.Framing.IsEnabled = false;
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::InvalidInput);
    input.Framing = MakeFraming();
    input.Incumbent = 1;
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::InvalidInput);
    input.Incumbent = NO_CAMERA_FRAMING_CANDIDATE;
    input.OrderTolerance = std::numeric_limits<float32>::infinity();
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::InvalidInput);
    input.OrderTolerance = 0;
    input.Targets = {targets.GetData(), 1};
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::InvalidInput);
    input.Targets = {nullptr, 0};
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::MissingTarget);
    input.NominalViews = {views.GetData(), MAX_CAMERA_FRAMING_CANDIDATES + 1};
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::CapacityExceeded);
    CHECK(selection.CandidateCount == accepted.CandidateCount);
    CHECK(selection.Candidates[0].Sample == accepted.Candidates[0].Sample);
}

TEST_CASE("Projected fit and target visibility are separate evidence", "[camera]")
{
    const Targets targets{
        {{ .CenterWorld = {-0.8, 0.5, 0}, .Radius = 0.35F }, { .CenterWorld = {0.8, 0.5, 0}, .Radius = 0.35F }}};
    StaticArray<CameraVisibilityTarget, VIEW_COUNT> regions{};
    for (usize index = 0; index < VIEW_COUNT; ++index)
    {
        regions[index] = { .CenterWorld = targets[index].CenterWorld, .Radius = targets[index].Radius };
    }
    // The second view stands to the left and looks back at the pair, still from the same side.
    constexpr float32 LATERAL_YAW = -0.6F;
    Views views{{MakeView(), MakeView()}};
    REQUIRE(TryTurnFramingView(views[0], {targets.GetData(), VIEW_COUNT}, LATERAL_YAW, views[1]) ==
            CameraStatus::Success);
    CHECK(math::Abs(math::Distance(views[1].Pose.Position, {0, 0.5, 0}) - 5) < TOLERANCE);
    PanelQueries panel;
    CameraFramingSelectionInput input
    {
        .NominalViews = {views.GetData(), VIEW_COUNT},
        .Framing = MakeFraming(),
        .Targets = {targets.GetData(), VIEW_COUNT},
        .ViewportAspect = WIDE_ASPECT,
        .Order = CameraScreenOrder::FirstLeftOfSecond,
        .VisibilityTargets = {regions.GetData(), VIEW_COUNT},
        .QueriesOrNull = &panel,
        .MinimumVisibleWeight = 0.75F,
        .Incumbent = 0,
    };
    CameraFramingSelection selection;
    // Control: nothing in front of the targets.
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Index == 0);
    CHECK(selection.Candidates[0].Visibility.VisibleWeight == 1);
    const CameraFramingTrace clearFit = selection.Candidates[0].Framing;

    // A panel covers the second target from the first view only.
    panel.MinimumX = 0.1;
    panel.MaximumX = 0.9;
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    const CameraFramingCandidate& occluded = selection.Candidates[0];
    CHECK(occluded.Framing.Status == CameraFramingStatus::Fits);
    CHECK(occluded.Framing.ProjectedBounds.Minimum == clearFit.ProjectedBounds.Minimum);
    CHECK(occluded.Framing.ProjectedBounds.Maximum == clearFit.ProjectedBounds.Maximum);
    CHECK(occluded.Outcome == CameraFramingOutcome::Occluded);
    CHECK(occluded.Visibility.VisibleWeight == 0.5);
    CHECK(selection.Index == 1);
    CHECK(selection.HasSwitched == true);
    CHECK(selection.Candidates[1].Visibility.VisibleWeight == 1);
    CheckContained(selection.Candidates[1].Sample, WIDE_ASPECT, targets, true);
    // Independent image evidence for both views.
    CHECK(RenderCoverage(occluded.Sample, targets[0], panel) == 1);
    CHECK(RenderCoverage(occluded.Sample, targets[1], panel) == 0);
    CHECK(RenderCoverage(selection.Candidates[1].Sample, targets[0], panel) == 1);
    CHECK(RenderCoverage(selection.Candidates[1].Sample, targets[1], panel) == 1);

    // Limits that exclude the revealing view leave the occluded one drawable and say why.
    input.NominalViews = {views.GetData(), 1};
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Index == 0);
    CHECK(selection.Candidates[0].Outcome == CameraFramingOutcome::Occluded);
    CHECK(ValidateCameraSample(selection.Candidates[0].Sample) == CameraStatus::Success);
    // Zero reports the same measurement without a requirement.
    input.MinimumVisibleWeight = 0;
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Candidates[0].Outcome == CameraFramingOutcome::Accepted);
    CHECK(selection.Candidates[0].Visibility.VisibleWeight == 0.5);

    input.MinimumVisibleWeight = 0.75F;
    panel.IsAvailable = false;
    REQUIRE(TrySelectCameraFraming(input, selection) == CameraStatus::Success);
    CHECK(selection.Candidates[0].Outcome == CameraFramingOutcome::VisibilityUnknown);
    input.QueriesOrNull = nullptr;
    CHECK(TrySelectCameraFraming(input, selection) == CameraStatus::InvalidInput);
}
