#include "internal/composition.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <limits>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::usize;

namespace
{
constexpr float64 FRAMING_EDGE_TOLERANCE = 1.0e-6;
constexpr usize FRAMING_DOLLY_ITERATIONS = 24;

struct CameraAxes final
{
    math::Vector3d RightWorld;
    math::Vector3d DownWorld;
    math::Vector3d ForwardWorld;
};

/// Conservative bounds in normalized framebuffer coordinates.
struct ImageBounds final
{
    float64 Left = 0;
    float64 Right = 0;
    float64 Top = 0;
    float64 Bottom = 0;
};

[[nodiscard]] math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

[[nodiscard]] CameraAxes GetCameraAxes(math::Quaternion orientation) noexcept
{
    return {Widen(math::Rotate(orientation, {1, 0, 0})),
            Widen(math::Rotate(orientation, {0, -1, 0})),
            Widen(math::Rotate(orientation, {0, 0, -1}))};
}

[[nodiscard]] math::Vector3d GetCameraCoordinates(const CameraAxes& axes, math::Vector3d deltaWorld) noexcept
{
    return {math::Dot(axes.RightWorld, deltaWorld),
            math::Dot(axes.DownWorld, deltaWorld),
            math::Dot(axes.ForwardWorld, deltaWorld)};
}

[[nodiscard]] float32 GetAuthoredExtent(const CameraLens& lens) noexcept
{
    return lens.Projection == CameraProjection::OrthographicFinite ? lens.VerticalSpan : lens.VerticalFov;
}

[[nodiscard]] float64
GetProjectionScale(bool isPerspective, float32 extent, float32 minimumWidth, float64 aspect) noexcept
{
    if (isPerspective == true)
    {
        const float64 half = 0.5 * static_cast<float64>(extent);
        return 0.5 * math::Cos(half) / math::Sin(half);
    }
    return 1.0 / math::Max(static_cast<float64>(extent), static_cast<float64>(minimumWidth) / aspect);
}

[[nodiscard]] bool IsInside(float64 value, float32 lower, float32 upper) noexcept
{
    return value >= static_cast<float64>(lower) - FRAMING_EDGE_TOLERANCE &&
           value <= static_cast<float64>(upper) + FRAMING_EDGE_TOLERANCE;
}

// Thanks to Michael Gleicher and Andrew Witkin, Through-the-Lens Camera Control,
// SIGGRAPH 1992, pp. 331–340, https://graphics.cs.wisc.edu/Papers/1992/GW92/camera.pdf.
// We use their image-space constraint formulation with a fixed orientation and bounded dolly/lens search.
[[nodiscard]] CameraFramingTrace ProjectFraming(const CameraFramingParameters& parameters,
                                                const CameraFrameInput& input,
                                                const CameraSample& stable) noexcept
{
    CameraFramingTrace trace;
    trace.SafeRectangle = parameters.SafeRectangle;
    trace.Status = CameraFramingStatus::FramingLimited;
    const CameraAxes axes = GetCameraAxes(stable.Pose.Orientation);
    const CameraLens& lens = stable.Lens;
    const bool isPerspective = lens.Projection != CameraProjection::OrthographicFinite;
    const float64 aspect = static_cast<float64>(input.ViewportAspect);
    const float64 scale = GetProjectionScale(isPerspective, GetAuthoredExtent(lens), lens.MinimumVisibleWidth, aspect);
    constexpr float64 LARGEST = std::numeric_limits<float64>::max();
    float64 left = LARGEST;
    float64 right = -LARGEST;
    float64 top = LARGEST;
    float64 bottom = -LARGEST;
    math::Vector3d centerCamera{};
    const float64 inverseCount = 1.0 / static_cast<float64>(input.FramingTargets.GetSize());
    bool hasDepthFit = true;
    foundation::StaticArray<ImageBounds, MAX_CAMERA_FRAMING_TARGETS> targetBounds{};
    for (usize index = 0; index < input.FramingTargets.GetSize(); ++index)
    {
        const CameraFramingTarget& target = input.FramingTargets[index];
        const math::Vector3d pointCamera = GetCameraCoordinates(axes, target.CenterWorld - stable.Pose.Position);
        const float64 radius = static_cast<float64>(target.Radius);
        const float64 nearest = pointCamera.Z - radius;
        const float64 farthest = pointCamera.Z + radius;
        if (math::IsFinite(pointCamera) == false || (isPerspective == true && nearest <= 0))
        {
            return trace;
        }
        hasDepthFit = hasDepthFit == true && nearest >= static_cast<float64>(lens.NearPlane) &&
                      (lens.Projection == CameraProjection::PerspectiveInfinite ||
                       farthest <= static_cast<float64>(lens.FarPlane));
        centerCamera = centerCamera + pointCamera * inverseCount;
        const float64 nearScale = isPerspective == true ? scale / nearest : scale;
        const float64 farScale = isPerspective == true ? scale / farthest : scale;
        const float64 lowX = pointCamera.X - radius;
        const float64 highX = pointCamera.X + radius;
        const float64 lowY = pointCamera.Y - radius;
        const float64 highY = pointCamera.Y + radius;
        const ImageBounds bounds
        {
            .Left = 0.5 + math::Min(lowX * nearScale, lowX * farScale) / aspect,
            .Right = 0.5 + math::Max(highX * nearScale, highX * farScale) / aspect,
            .Top = 0.5 + math::Min(lowY * nearScale, lowY * farScale),
            .Bottom = 0.5 + math::Max(highY * nearScale, highY * farScale),
        };
        targetBounds[index] = bounds;
        left = math::Min(left, bounds.Left);
        right = math::Max(right, bounds.Right);
        top = math::Min(top, bounds.Top);
        bottom = math::Max(bottom, bounds.Bottom);
    }
    const float64 centerScale = isPerspective == true ? scale / centerCamera.Z : scale;
    constexpr float64 MAX_OUTPUT = static_cast<float64>(std::numeric_limits<float32>::max());
    const float64 residualX =
        0.5 + centerCamera.X * centerScale / aspect - static_cast<float64>(parameters.Composition.X);
    const float64 residualY = 0.5 + centerCamera.Y * centerScale - static_cast<float64>(parameters.Composition.Y);
    if (math::IsFinite(left) == false || math::IsFinite(right) == false || math::IsFinite(top) == false ||
        math::IsFinite(bottom) == false || left < -MAX_OUTPUT || right > MAX_OUTPUT || top < -MAX_OUTPUT ||
        bottom > MAX_OUTPUT || math::IsFinite(residualX) == false || math::IsFinite(residualY) == false ||
        math::Abs(residualX) > MAX_OUTPUT || math::Abs(residualY) > MAX_OUTPUT)
    {
        return trace;
    }
    trace.HasProjection = true;
    trace.ProjectedBounds =
    {
        .Minimum = {static_cast<float32>(left), static_cast<float32>(top)},
        .Maximum = {static_cast<float32>(right), static_cast<float32>(bottom)},
    };
    trace.CompositionResidual = {static_cast<float32>(residualX), static_cast<float32>(residualY)};
    trace.TargetCount = input.FramingTargets.GetSize();
    for (usize index = 0; index < trace.TargetCount; ++index)
    {
        const ImageBounds& bounds = targetBounds[index];
        trace.TargetBounds[index] =
        {
            .Minimum = {static_cast<float32>(bounds.Left), static_cast<float32>(bounds.Top)},
            .Maximum = {static_cast<float32>(bounds.Right), static_cast<float32>(bounds.Bottom)},
        };
    }
    if (hasDepthFit == true && IsInside(left, parameters.SafeRectangle.Minimum.X, parameters.SafeRectangle.Maximum.X) &&
        IsInside(right, parameters.SafeRectangle.Minimum.X, parameters.SafeRectangle.Maximum.X) &&
        IsInside(top, parameters.SafeRectangle.Minimum.Y, parameters.SafeRectangle.Maximum.Y) &&
        IsInside(bottom, parameters.SafeRectangle.Minimum.Y, parameters.SafeRectangle.Maximum.Y))
    {
        trace.Status = CameraFramingStatus::Fits;
    }
    return trace;
}

struct FramingLensTrial final
{
    float64 Dolly = 0;
    float32 VerticalExtent = 0;
};

[[nodiscard]] CameraSample ComposeFraming(const CameraSample& nominal,
                                          const CameraAxes& axes,
                                          const CameraFramingParameters& parameters,
                                          math::Vector3d centerCamera,
                                          float64 aspect,
                                          FramingLensTrial trial) noexcept
{
    CameraSample candidate = nominal;
    const bool isPerspective = candidate.Lens.Projection != CameraProjection::OrthographicFinite;
    if (isPerspective == true)
    {
        candidate.Lens.VerticalFov = trial.VerticalExtent;
    }
    else
    {
        candidate.Lens.VerticalSpan = trial.VerticalExtent;
    }
    const float64 scale =
        GetProjectionScale(isPerspective, trial.VerticalExtent, candidate.Lens.MinimumVisibleWidth, aspect);
    const float64 size = (isPerspective == true ? centerCamera.Z + trial.Dolly : 1.0) / scale;
    const float64 offsetRight = centerCamera.X - (static_cast<float64>(parameters.Composition.X) - 0.5) * aspect * size;
    const float64 offsetDown = centerCamera.Y - (static_cast<float64>(parameters.Composition.Y) - 0.5) * size;
    candidate.Pose.Position = nominal.Pose.Position + axes.RightWorld * offsetRight + axes.DownWorld * offsetDown -
                              axes.ForwardWorld * trial.Dolly;
    return candidate;
}
} // namespace

bool AreFramingParametersValid(const CameraFramingParameters& parameters, const CameraLens& lens) noexcept
{
    if (parameters.IsEnabled == false)
    {
        return true;
    }
    const CameraFramingRectangle& rectangle = parameters.SafeRectangle;
    if (math::IsFinite(parameters.Composition) == false || math::IsFinite(rectangle.Minimum) == false ||
        math::IsFinite(rectangle.Maximum) == false || rectangle.Minimum.X < 0 || rectangle.Minimum.Y < 0 ||
        rectangle.Maximum.X > 1 || rectangle.Maximum.Y > 1 || parameters.Composition.X <= rectangle.Minimum.X ||
        parameters.Composition.X >= rectangle.Maximum.X || parameters.Composition.Y <= rectangle.Minimum.Y ||
        parameters.Composition.Y >= rectangle.Maximum.Y || math::IsFinite(parameters.MaximumDolly) == false ||
        parameters.MaximumDolly < 0 || math::IsFinite(parameters.MaximumVerticalExtent) == false)
    {
        return false;
    }
    const float32 extent = parameters.MaximumVerticalExtent;
    if (extent == 0)
    {
        return true;
    }
    return extent >= GetAuthoredExtent(lens) &&
           (lens.Projection == CameraProjection::OrthographicFinite || extent < math::kPiF);
}

CameraStatus ValidateFramingTargets(foundation::BorrowedView<const CameraFramingTarget> targets,
                                    float32 aspect) noexcept
{
    if (targets.GetSize() > MAX_CAMERA_FRAMING_TARGETS)
    {
        return CameraStatus::CapacityExceeded;
    }
    if (targets.IsValid() == false || math::IsFinite(aspect) == false || aspect <= 0)
    {
        return CameraStatus::InvalidInput;
    }
    if (targets.GetSize() == 0)
    {
        return CameraStatus::MissingTarget;
    }
    for (const CameraFramingTarget& target : targets)
    {
        if (math::IsFinite(target.CenterWorld) == false || math::IsFinite(target.Radius) == false || target.Radius < 0)
        {
            return CameraStatus::InvalidInput;
        }
    }
    return CameraStatus::Success;
}

bool TryProjectCameraPoint(const CameraPose& pose,
                           const CameraLens& lens,
                           float32 aspect,
                           math::Vector3d pointWorld,
                           CameraImagePoint& outPoint) noexcept
{
    const math::Vector3d pointCamera =
        GetCameraCoordinates(GetCameraAxes(pose.Orientation), pointWorld - pose.Position);
    const bool isPerspective = lens.Projection != CameraProjection::OrthographicFinite;
    if (isPerspective == true && pointCamera.Z <= 0)
    {
        return false;
    }
    const float64 scale = GetProjectionScale(isPerspective,
                                             GetAuthoredExtent(lens),
                                             lens.MinimumVisibleWidth,
                                             static_cast<float64>(aspect)) /
                          (isPerspective == true ? pointCamera.Z : 1.0);
    const CameraImagePoint point{ .X = pointCamera.X * scale, .Y = pointCamera.Y * scale };
    if (math::IsFinite(point.X) == false || math::IsFinite(point.Y) == false)
    {
        return false;
    }
    outPoint = point;
    return true;
}

CameraFramingLimit FitCameraFraming(const CameraFramingParameters& parameters,
                                    const CameraFrameInput& input,
                                    CameraSample& inoutSample) noexcept
{
    const CameraSample nominal = inoutSample;
    const CameraAxes axes = GetCameraAxes(nominal.Pose.Orientation);
    const float64 inverseCount = 1.0 / static_cast<float64>(input.FramingTargets.GetSize());
    math::Vector3d centerCamera{};
    float64 maximumDolly = static_cast<float64>(parameters.MaximumDolly);
    for (const CameraFramingTarget& target : input.FramingTargets)
    {
        const math::Vector3d pointCamera = GetCameraCoordinates(axes, target.CenterWorld - nominal.Pose.Position);
        centerCamera = centerCamera + pointCamera * inverseCount;
        if (nominal.Lens.Projection != CameraProjection::PerspectiveInfinite)
        {
            const float64 remaining =
                static_cast<float64>(nominal.Lens.FarPlane) - pointCamera.Z - static_cast<float64>(target.Radius);
            maximumDolly = math::Max(0.0, math::Min(maximumDolly, remaining));
        }
    }

    const CameraFramingLimit limit = maximumDolly < static_cast<float64>(parameters.MaximumDolly)
                                         ? CameraFramingLimit::FarPlane
                                         : CameraFramingLimit::AuthoredLimits;

    const float64 aspect = static_cast<float64>(input.ViewportAspect);
    float32 extent = GetAuthoredExtent(nominal.Lens);
    CameraSample candidate =
        ComposeFraming(nominal, axes, parameters, centerCamera, aspect, { .VerticalExtent = extent });
    if (ValidateCameraSample(candidate) == CameraStatus::Success &&
        ProjectFraming(parameters, input, candidate).Status == CameraFramingStatus::Fits)
    {
        inoutSample = candidate;
        return CameraFramingLimit::None;
    }
    candidate = ComposeFraming(nominal,
                               axes,
                               parameters,
                               centerCamera,
                               aspect,
                               { .Dolly = maximumDolly, .VerticalExtent = extent });
    if (ProjectFraming(parameters, input, candidate).Status != CameraFramingStatus::Fits &&
        parameters.MaximumVerticalExtent > extent)
    {
        extent = parameters.MaximumVerticalExtent;
        candidate = ComposeFraming(nominal,
                                   axes,
                                   parameters,
                                   centerCamera,
                                   aspect,
                                   { .Dolly = maximumDolly, .VerticalExtent = extent });
    }
    if (ValidateCameraSample(candidate) != CameraStatus::Success)
    {
        return limit;
    }
    const bool hasFit = ProjectFraming(parameters, input, candidate).Status == CameraFramingStatus::Fits;
    if (hasFit == true)
    {
        float64 lower = 0;
        float64 upper = maximumDolly;
        for (usize i = 0; i < FRAMING_DOLLY_ITERATIONS; ++i)
        {
            const float64 midpoint = (lower + upper) * 0.5;
            const CameraSample trial = ComposeFraming(nominal,
                                                      axes,
                                                      parameters,
                                                      centerCamera,
                                                      aspect,
                                                      { .Dolly = midpoint, .VerticalExtent = extent });
            if (ProjectFraming(parameters, input, trial).Status == CameraFramingStatus::Fits)
            {
                upper = midpoint;
                candidate = trial;
            }
            else
            {
                lower = midpoint;
            }
        }
    }
    inoutSample = candidate;
    return hasFit == true ? CameraFramingLimit::None : limit;
}

CameraFramingTrace MeasureCameraFraming(const CameraFramingParameters& parameters,
                                        const CameraFrameInput& input,
                                        const CameraSample& stable,
                                        CameraFramingLimit fitLimit) noexcept
{
    if (parameters.IsEnabled == false)
    {
        return {};
    }
    CameraFramingTrace trace = ProjectFraming(parameters, input, stable);
    if (trace.Status == CameraFramingStatus::FramingLimited)
    {
        trace.Limit = fitLimit == CameraFramingLimit::None ? CameraFramingLimit::Collision : fitLimit;
    }
    return trace;
}
} // namespace ludus::gameplay::camera
