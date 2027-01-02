#include "internal/composition.h"
#include "internal/framing_group.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <limits>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::usize;

namespace
{
constexpr float64 FRAMING_EDGE_TOLERANCE = 1.0e-6;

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

/// Where one sphere projects, or why it cannot.
struct SphereProjection final
{
    ImageBounds Bounds;
    bool HasBounds = false;
    bool HasDepthFit = false;
};

[[nodiscard]] bool IsRepresentable(const ImageBounds& bounds) noexcept
{
    constexpr float64 MAX_OUTPUT = static_cast<float64>(std::numeric_limits<float32>::max());
    return math::IsFinite(bounds.Left) == true && math::IsFinite(bounds.Right) == true &&
           math::IsFinite(bounds.Top) == true && math::IsFinite(bounds.Bottom) == true && bounds.Left >= -MAX_OUTPUT &&
           bounds.Right <= MAX_OUTPUT && bounds.Top >= -MAX_OUTPUT && bounds.Bottom <= MAX_OUTPUT;
}

[[nodiscard]] SphereProjection ProjectSphere(math::Vector3d pointCamera,
                                             float64 radius,
                                             const CameraLens& lens,
                                             float64 scale,
                                             float64 aspect) noexcept
{
    const bool isPerspective = lens.Projection != CameraProjection::OrthographicFinite;
    const float64 nearest = pointCamera.Z - radius;
    const float64 farthest = pointCamera.Z + radius;
    if (math::IsFinite(pointCamera) == false || (isPerspective == true && nearest <= 0))
    {
        return {};
    }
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
    return
    {
        .Bounds = bounds,
        .HasBounds = IsRepresentable(bounds),
        .HasDepthFit = nearest >= static_cast<float64>(lens.NearPlane) &&
                       (lens.Projection == CameraProjection::PerspectiveInfinite ||
                        farthest <= static_cast<float64>(lens.FarPlane)),
    };
}

[[nodiscard]] bool IsInsideRectangle(const ImageBounds& bounds, const CameraFramingRectangle& rectangle) noexcept
{
    return IsInside(bounds.Left, rectangle.Minimum.X, rectangle.Maximum.X) == true &&
           IsInside(bounds.Right, rectangle.Minimum.X, rectangle.Maximum.X) == true &&
           IsInside(bounds.Top, rectangle.Minimum.Y, rectangle.Maximum.Y) == true &&
           IsInside(bounds.Bottom, rectangle.Minimum.Y, rectangle.Maximum.Y) == true;
}

[[nodiscard]] CameraFramingRectangle MakeRectangle(const ImageBounds& bounds) noexcept
{
    return
    {
        .Minimum = {static_cast<float32>(bounds.Left), static_cast<float32>(bounds.Top)},
        .Maximum = {static_cast<float32>(bounds.Right), static_cast<float32>(bounds.Bottom)},
    };
}

// Thanks to Michael Gleicher and Andrew Witkin, Through-the-Lens Camera Control,
// SIGGRAPH 1992, pp. 331–340, https://graphics.cs.wisc.edu/Papers/1992/GW92/camera.pdf.
// We use their image-space constraint formulation with a fixed orientation and bounded dolly/lens search.
[[nodiscard]] CameraFramingTrace ProjectFraming(const CameraFramingParameters& parameters,
                                                const FramingGroup& group,
                                                float64 aspect,
                                                const CameraSample& stable) noexcept
{
    CameraFramingTrace trace;
    trace.SafeRectangle = parameters.SafeRectangle;
    trace.Status = CameraFramingStatus::FramingLimited;
    const CameraAxes axes = GetCameraAxes(stable.Pose.Orientation);
    const CameraLens& lens = stable.Lens;
    const bool isPerspective = lens.Projection != CameraProjection::OrthographicFinite;
    const float64 scale = GetProjectionScale(isPerspective, GetAuthoredExtent(lens), lens.MinimumVisibleWidth, aspect);
    constexpr float64 LARGEST = std::numeric_limits<float64>::max();
    ImageBounds groupBounds{ .Left = LARGEST, .Right = -LARGEST, .Top = LARGEST, .Bottom = -LARGEST };
    math::Vector3d centerCamera{};
    bool hasProjection = true;
    for (usize index = 0; index < group.Count; ++index)
    {
        const FramingSphere& sphere = group.Spheres[index];
        const math::Vector3d pointCamera = GetCameraCoordinates(axes, sphere.CenterWorld - stable.Pose.Position);
        centerCamera = centerCamera + pointCamera * sphere.Share;
        const SphereProjection projection = ProjectSphere(pointCamera, sphere.Radius, lens, scale, aspect);
        trace.HasTargetBounds[index] = projection.HasBounds;
        if (projection.HasBounds == true)
        {
            trace.TargetBounds[index] = MakeRectangle(projection.Bounds);
        }
        if (sphere.Weight == 0)
        {
            continue;
        }
        if (projection.HasBounds == true)
        {
            groupBounds.Left = math::Min(groupBounds.Left, projection.Bounds.Left);
            groupBounds.Right = math::Max(groupBounds.Right, projection.Bounds.Right);
            groupBounds.Top = math::Min(groupBounds.Top, projection.Bounds.Top);
            groupBounds.Bottom = math::Max(groupBounds.Bottom, projection.Bounds.Bottom);
        }
        else
        {
            hasProjection = false;
        }
        if (projection.HasBounds == false || projection.HasDepthFit == false ||
            IsInsideRectangle(projection.Bounds, parameters.SafeRectangle) == false)
        {
            trace.LostPriority =
                trace.HasLostPriority == true ? math::Max(trace.LostPriority, sphere.Priority) : sphere.Priority;
            trace.HasLostPriority = true;
        }
    }
    if (hasProjection == false)
    {
        return trace;
    }
    // The center lies among projected spheres, so its projection is as finite as their bounds.
    const float64 centerScale = isPerspective == true ? scale / centerCamera.Z : scale;
    trace.HasProjection = true;
    trace.ProjectedBounds = MakeRectangle(groupBounds);
    trace.CompositionResidual = {
        static_cast<float32>(0.5 + centerCamera.X * centerScale / aspect -
                             static_cast<float64>(parameters.Composition.X)),
        static_cast<float32>(0.5 + centerCamera.Y * centerScale - static_cast<float64>(parameters.Composition.Y)),
    };
    trace.TargetCount = group.Count;
    if (trace.HasLostPriority == false)
    {
        trace.Status = CameraFramingStatus::Fits;
    }
    return trace;
}

/// One axis of a sphere's image box at its nearest or farthest depth, in camera coordinates.
struct FramingEdge final
{
    float64 Low = 0;
    float64 High = 0;
    /// Camera depth for a perspective lens, one for an orthographic lens.
    float64 Depth = 0;
    /// Image sizes by which the edge may cross the safe rectangle.
    float64 Slack = 0;
};

/// Safe interval of one image axis, relative to the image center.
struct FramingAxis final
{
    float64 Lower = 0;
    float64 Upper = 0;
    float64 Composition = 0;
    /// Image extent on this axis per unit of depth and lens factor.
    float64 Size = 1;
};

/// Least values found so far, each within its limit.
struct FramingView final
{
    float64 Dolly = 0;
    /// Image height per unit of depth: twice the tangent of half the vertical angle, or the orthographic span.
    float64 LensFactor = 0;
};

constexpr usize EDGES_PER_SPHERE = 2;

struct FramingEdges final
{
    foundation::StaticArray<FramingEdge, MAX_CAMERA_FRAMING_TARGETS * EDGES_PER_SPHERE> Items{};
    usize Count = 0;
};

/// Places the nominal camera for one group.
///
/// A sphere is inside an edge of the safe rectangle when a linear sum of its position, its depth and the lens factor
/// has the right sign. Each requirement therefore states directly how far to retreat, how much to widen the lens, or
/// how far to move across the image, and the view takes the largest of the least amounts. These are continuous in the
/// targets and the limits. The fit needs no history to avoid jumps, and has no case that could alternate between
/// frames.
//
// Thanks to Phil Wilkins, "Iterating on a Dynamic Camera System", GDC 2011, Sony Santa Monica, slides 97-141.
// Adopted: frame the lowest priority first and the highest last, and keep logical target positions in front of the
// camera. Departure: the orientation stays authored, so each priority moves the eye across the image by the least
// distance instead of turning the camera.
class FramingSolver final
{
public:
    FramingSolver(const CameraFramingParameters& parameters,
                  const FramingGroup& group,
                  float64 aspect,
                  const CameraSample& nominal) noexcept
        : mParameters(parameters), mGroup(group), mNominal(nominal), mAxes(GetCameraAxes(nominal.Pose.Orientation)),
          mIsPerspective(nominal.Lens.Projection != CameraProjection::OrthographicFinite),
          mAuthoredFactor(getLensFactor(GetAuthoredExtent(nominal.Lens), aspect)),
          mMaximumFactor(math::Max(
              mAuthoredFactor,
              getLensFactor(math::Max(GetAuthoredExtent(nominal.Lens), parameters.MaximumVerticalExtent), aspect))),
          mHorizontal(makeAxis(parameters.SafeRectangle.Minimum.X,
                               parameters.SafeRectangle.Maximum.X,
                               parameters.Composition.X,
                               aspect)),
          mVertical(makeAxis(parameters.SafeRectangle.Minimum.Y,
                             parameters.SafeRectangle.Maximum.Y,
                             parameters.Composition.Y,
                             1))
    {
        for (usize index = 0; index < group.Count; ++index)
        {
            mPointsCamera[index] =
                GetCameraCoordinates(mAxes, group.Spheres[index].CenterWorld - nominal.Pose.Position);
        }
    }

    /// Whether a target near the far plane leaves less retreat than authored.
    [[nodiscard]] bool IsLimitedByFarPlane() const noexcept
    {
        return getMaximumDolly() < static_cast<float64>(mParameters.MaximumDolly);
    }

    [[nodiscard]] CameraSample Solve() const noexcept
    {
        FramingView view{ .LensFactor = mAuthoredFactor };
        retreatForGroup(view);
        widenForGroup(view);
        // The whole group may still not fit. Then each raised priority takes what its own targets need.
        uint32 level = 0;
        while (tryAdvanceLevel(level) == true)
        {
            retreatForLevel(level, view);
            widenForLevel(level, view);
        }
        const math::Vector3d center = getCenter(view.Dolly);
        float64 right = getCompositionOffset(mHorizontal, center.X, center.Z, view);
        float64 down = getCompositionOffset(mVertical, center.Y, center.Z, view);
        level = 0;
        while (tryAdvanceLevel(level) == true)
        {
            right = moveInside(right, mHorizontal, makeEdges(&math::Vector3d::X, view.Dolly, level, level), view);
            down = moveInside(down, mVertical, makeEdges(&math::Vector3d::Y, view.Dolly, level, level), view);
        }
        return makeSample(view, right, down);
    }

private:
    static constexpr uint32 HIGHEST_LEVEL = std::numeric_limits<uint32>::max();
    /// Least effect of a wider lens that counts, as a fraction of the image at a target's depth. A target much nearer
    /// than the group center hardly gains from the lens; the limit lets its demand grow gradually to the widest lens.
    static constexpr float64 MINIMUM_LENS_GAIN = 0.05;

    [[nodiscard]] static FramingAxis
    makeAxis(float32 minimum, float32 maximum, float32 composition, float64 size) noexcept
    {
        return
        {
            .Lower = static_cast<float64>(minimum) - 0.5,
            .Upper = static_cast<float64>(maximum) - 0.5,
            .Composition = static_cast<float64>(composition) - 0.5,
            .Size = size,
        };
    }

    [[nodiscard]] float64 getLensFactor(float32 extent, float64 aspect) const noexcept
    {
        return 1 / GetProjectionScale(mIsPerspective, extent, mNominal.Lens.MinimumVisibleWidth, aspect);
    }

    [[nodiscard]] float64 getNearPlane() const noexcept
    {
        return static_cast<float64>(mNominal.Lens.NearPlane);
    }

    /// Image sizes by which a partly active target may cross an edge. It has no limit near weight zero, so a target
    /// gains the hold of its priority gradually.
    [[nodiscard]] static float64 getSlack(const FramingSphere& sphere) noexcept
    {
        return (1 - sphere.Weight) / sphere.Weight;
    }

    /// The same allowance at a clipping plane, in world units.
    [[nodiscard]] float64 getDepthSlack(const FramingSphere& sphere) const noexcept
    {
        return getSlack(sphere) * static_cast<float64>(mParameters.MaximumDolly);
    }

    /// Retreat at which a sphere leaves the near plane.
    [[nodiscard]] float64 getNearDistance(usize index) const noexcept
    {
        return getNearPlane() + mGroup.Spheres[index].Radius - mPointsCamera[index].Z;
    }

    /// Retreat at which a sphere reaches the far plane.
    [[nodiscard]] float64 getFarDistance(usize index) const noexcept
    {
        return mNominal.Lens.Projection == CameraProjection::PerspectiveInfinite
                   ? std::numeric_limits<float64>::max()
                   : static_cast<float64>(mNominal.Lens.FarPlane) - mPointsCamera[index].Z -
                         mGroup.Spheres[index].Radius;
    }

    /// Farthest retreat that keeps the whole group before a finite far plane.
    [[nodiscard]] float64 getMaximumDolly() const noexcept
    {
        float64 maximum = static_cast<float64>(mParameters.MaximumDolly);
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            if (mGroup.Spheres[index].Weight > 0)
            {
                maximum = math::Min(maximum, getFarDistance(index));
            }
        }
        return math::Max(maximum, 0.0);
    }

    /// Depth of a sphere's center from the retreated eye, held where the sphere touches the near plane. A target that
    /// passes the eye then pulls on the view like one just in front of it, instead of inverting the projection.
    [[nodiscard]] float64 getDepth(usize index, float64 dolly) const noexcept
    {
        return math::Max(mPointsCamera[index].Z + dolly, getNearPlane() + mGroup.Spheres[index].Radius);
    }

    /// Weighted mean of the held positions.
    [[nodiscard]] math::Vector3d getCenter(float64 dolly) const noexcept
    {
        math::Vector3d centerCamera{};
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            const math::Vector3d pointCamera{mPointsCamera[index].X, mPointsCamera[index].Y, getDepth(index, dolly)};
            centerCamera = centerCamera + pointCamera * mGroup.Spheres[index].Share;
        }
        centerCamera.Z = mIsPerspective == true ? centerCamera.Z : 1;
        return centerCamera;
    }

    /// Edges of the active spheres with priorities from `lowest` to `highest`.
    [[nodiscard]] FramingEdges
    makeEdges(float64 math::Vector3d::* axis, float64 dolly, uint32 lowest, uint32 highest) const noexcept
    {
        FramingEdges edges;
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            const FramingSphere& sphere = mGroup.Spheres[index];
            if (sphere.Weight == 0 || sphere.Priority < lowest || sphere.Priority > highest)
            {
                continue;
            }
            const float64 depth = getDepth(index, dolly);
            for (const float64 side : {-1.0, 1.0})
            {
                edges.Items[edges.Count] =
                {
                    .Low = mPointsCamera[index].*axis - sphere.Radius,
                    .High = mPointsCamera[index].*axis + sphere.Radius,
                    .Depth = mIsPerspective == true ? depth + side * sphere.Radius : 1,
                    .Slack = getSlack(sphere),
                };
                ++edges.Count;
            }
        }
        return edges;
    }

    [[nodiscard]] static float64
    getCompositionOffset(const FramingAxis& axis, float64 center, float64 centerDepth, const FramingView& view) noexcept
    {
        return center - axis.Composition * axis.Size * view.LensFactor * centerDepth;
    }

    /// Retreat until the group fits around the composition point, within the limits.
    void retreatForGroup(FramingView& inoutView) const noexcept
    {
        float64 dolly = 0;
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            if (mGroup.Spheres[index].Weight > 0)
            {
                dolly = math::Max(dolly, getNearDistance(index));
            }
        }
        inoutView.Dolly = dolly;
        if (mIsPerspective == true)
        {
            const math::Vector3d center = getCenter(dolly);
            dolly += math::Max(getGroupRetreat(mHorizontal, &math::Vector3d::X, center, inoutView),
                               getGroupRetreat(mVertical, &math::Vector3d::Y, center, inoutView));
        }
        inoutView.Dolly = math::Min(dolly, getMaximumDolly());
    }

    [[nodiscard]] float64 getGroupRetreat(const FramingAxis& axis,
                                          float64 math::Vector3d::* component,
                                          const math::Vector3d& center,
                                          const FramingView& view) const noexcept
    {
        const FramingEdges edges = makeEdges(component, view.Dolly, 0, HIGHEST_LEVEL);
        const float64 offset = getCompositionOffset(axis, center.*component, center.Z, view);
        const float64 size = axis.Size * view.LensFactor;
        float64 retreat = 0;
        for (usize index = 0; index < edges.Count; ++index)
        {
            const FramingEdge& edge = edges.Items[index];
            const float64 beyondLower = offset + axis.Lower * size * edge.Depth - edge.Low;
            const float64 beyondUpper = edge.High - offset - axis.Upper * size * edge.Depth;
            retreat = math::Max(retreat, beyondLower / (size * (axis.Composition - axis.Lower)));
            retreat = math::Max(retreat, beyondUpper / (size * (axis.Upper - axis.Composition)));
        }
        return retreat;
    }

    /// Widen the lens until the group fits around the composition point, within the limit.
    void widenForGroup(FramingView& inoutView) const noexcept
    {
        const math::Vector3d center = getCenter(inoutView.Dolly);
        const float64 widening = math::Max(getGroupWidening(mHorizontal, &math::Vector3d::X, center, inoutView),
                                           getGroupWidening(mVertical, &math::Vector3d::Y, center, inoutView));
        inoutView.LensFactor = math::Min(inoutView.LensFactor + widening, mMaximumFactor);
    }

    [[nodiscard]] float64 getGroupWidening(const FramingAxis& axis,
                                           float64 math::Vector3d::* component,
                                           const math::Vector3d& center,
                                           const FramingView& view) const noexcept
    {
        const FramingEdges edges = makeEdges(component, view.Dolly, 0, HIGHEST_LEVEL);
        const float64 offset = getCompositionOffset(axis, center.*component, center.Z, view);
        const float64 centerShift = axis.Composition * center.Z;
        float64 widening = 0;
        for (usize index = 0; index < edges.Count; ++index)
        {
            const FramingEdge& edge = edges.Items[index];
            const float64 minimumGain = MINIMUM_LENS_GAIN * edge.Depth;
            const float64 lowerGain = math::Max(centerShift - axis.Lower * edge.Depth, minimumGain);
            const float64 upperGain = math::Max(axis.Upper * edge.Depth - centerShift, minimumGain);
            const float64 size = axis.Size * view.LensFactor * edge.Depth;
            widening = math::Max(widening, (offset + axis.Lower * size - edge.Low) / (axis.Size * lowerGain));
            widening = math::Max(widening, (edge.High - offset - axis.Upper * size) / (axis.Size * upperGain));
        }
        return widening;
    }

    /// Advance to the next higher active priority. Returns false, leaving the level, after the highest one.
    [[nodiscard]] bool tryAdvanceLevel(uint32& inoutLevel) const noexcept
    {
        bool hasNext = false;
        uint32 next = 0;
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            const FramingSphere& sphere = mGroup.Spheres[index];
            if (sphere.Weight > 0 && sphere.Priority > inoutLevel && (hasNext == false || sphere.Priority < next))
            {
                next = sphere.Priority;
                hasNext = true;
            }
        }
        inoutLevel = hasNext == true ? next : inoutLevel;
        return hasNext;
    }

    /// Retreat until the spheres of at least `level` fit somewhere. A less important target near the far plane holds
    /// the group closer than they may need.
    void retreatForLevel(uint32 level, FramingView& inoutView) const noexcept
    {
        float64 maximum = static_cast<float64>(mParameters.MaximumDolly);
        float64 dolly = inoutView.Dolly;
        for (usize index = 0; index < mGroup.Count; ++index)
        {
            const FramingSphere& sphere = mGroup.Spheres[index];
            if (sphere.Weight > 0 && sphere.Priority >= level)
            {
                const float64 slack = getDepthSlack(sphere);
                maximum = math::Min(maximum, getFarDistance(index) + slack);
                dolly = math::Max(dolly, getNearDistance(index) - slack);
            }
        }
        // Both limits hold: never closer than the group's retreat, nor farther than this level allows.
        maximum = math::Max(maximum, inoutView.Dolly);
        inoutView.Dolly = math::Min(dolly, maximum);
        if (mIsPerspective == true)
        {
            const float64 retreat = math::Max(getLevelRetreat(mHorizontal, &math::Vector3d::X, level, inoutView),
                                              getLevelRetreat(mVertical, &math::Vector3d::Y, level, inoutView));
            inoutView.Dolly = math::Min(inoutView.Dolly + retreat, maximum);
        }
    }

    [[nodiscard]] float64 getLevelRetreat(const FramingAxis& axis,
                                          float64 math::Vector3d::* component,
                                          uint32 level,
                                          const FramingView& view) const noexcept
    {
        const FramingEdges edges = makeEdges(component, view.Dolly, level, HIGHEST_LEVEL);
        const float64 size = axis.Size * view.LensFactor;
        float64 retreat = 0;
        for (usize upper = 0; upper < edges.Count; ++upper)
        {
            for (usize lower = 0; lower < edges.Count; ++lower)
            {
                const FramingEdge& upperEdge = edges.Items[upper];
                const FramingEdge& lowerEdge = edges.Items[lower];
                const float64 excess =
                    getMinimumOffset(axis, upperEdge, view) - getMaximumOffset(axis, lowerEdge, view);
                const float64 gain = size * (axis.Upper - axis.Lower + upperEdge.Slack + lowerEdge.Slack);
                retreat = math::Max(retreat, excess / gain);
            }
        }
        return retreat;
    }

    /// Widen the lens until the spheres of at least `level` fit somewhere, within the limit.
    void widenForLevel(uint32 level, FramingView& inoutView) const noexcept
    {
        const float64 widening = math::Max(getLevelWidening(mHorizontal, &math::Vector3d::X, level, inoutView),
                                           getLevelWidening(mVertical, &math::Vector3d::Y, level, inoutView));
        inoutView.LensFactor = math::Min(inoutView.LensFactor + widening, mMaximumFactor);
    }

    [[nodiscard]] float64 getLevelWidening(const FramingAxis& axis,
                                           float64 math::Vector3d::* component,
                                           uint32 level,
                                           const FramingView& view) const noexcept
    {
        const FramingEdges edges = makeEdges(component, view.Dolly, level, HIGHEST_LEVEL);
        float64 widening = 0;
        for (usize upper = 0; upper < edges.Count; ++upper)
        {
            for (usize lower = 0; lower < edges.Count; ++lower)
            {
                const FramingEdge& upperEdge = edges.Items[upper];
                const FramingEdge& lowerEdge = edges.Items[lower];
                const float64 excess =
                    getMinimumOffset(axis, upperEdge, view) - getMaximumOffset(axis, lowerEdge, view);
                const float64 gain = math::Max((axis.Upper + upperEdge.Slack) * upperEdge.Depth -
                                                   (axis.Lower - lowerEdge.Slack) * lowerEdge.Depth,
                                               MINIMUM_LENS_GAIN * math::Min(upperEdge.Depth, lowerEdge.Depth));
                widening = math::Max(widening, excess / (axis.Size * gain));
            }
        }
        return widening;
    }

    /// Least offset of the eye that keeps an edge inside the upper side of the safe interval.
    [[nodiscard]] static float64
    getMinimumOffset(const FramingAxis& axis, const FramingEdge& edge, const FramingView& view) noexcept
    {
        return edge.High - (axis.Upper + edge.Slack) * axis.Size * view.LensFactor * edge.Depth;
    }

    /// Greatest offset of the eye that keeps an edge inside the lower side of the safe interval.
    [[nodiscard]] static float64
    getMaximumOffset(const FramingAxis& axis, const FramingEdge& edge, const FramingView& view) noexcept
    {
        return edge.Low - (axis.Lower - edge.Slack) * axis.Size * view.LensFactor * edge.Depth;
    }

    /// The nearest offset that keeps every edge inside, or the one that overflows both sides equally. Both cases meet
    /// where one offset remains, so the result has no jump when the edges stop fitting.
    [[nodiscard]] static float64
    moveInside(float64 offset, const FramingAxis& axis, const FramingEdges& edges, const FramingView& view) noexcept
    {
        float64 minimum = -std::numeric_limits<float64>::max();
        float64 maximum = std::numeric_limits<float64>::max();
        for (usize index = 0; index < edges.Count; ++index)
        {
            minimum = math::Max(minimum, getMinimumOffset(axis, edges.Items[index], view));
            maximum = math::Min(maximum, getMaximumOffset(axis, edges.Items[index], view));
        }
        return minimum > maximum ? minimum + (maximum - minimum) * 0.5 : math::Clamp(offset, minimum, maximum);
    }

    [[nodiscard]] CameraSample makeSample(const FramingView& view, float64 right, float64 down) const noexcept
    {
        CameraSample sample = mNominal;
        // An unchanged factor keeps the authored lens exactly.
        if (view.LensFactor > mAuthoredFactor)
        {
            (mIsPerspective == true ? sample.Lens.VerticalFov : sample.Lens.VerticalSpan) =
                static_cast<float32>(mIsPerspective == true ? 2 * math::Atan2(view.LensFactor, 2.0) : view.LensFactor);
        }
        sample.Pose.Position = mNominal.Pose.Position + mAxes.RightWorld * right + mAxes.DownWorld * down -
                               mAxes.ForwardWorld * view.Dolly;
        return sample;
    }

    const CameraFramingParameters& mParameters;
    const FramingGroup& mGroup;
    const CameraSample& mNominal;
    CameraAxes mAxes;
    bool mIsPerspective = true;
    float64 mAuthoredFactor = 0;
    float64 mMaximumFactor = 0;
    FramingAxis mHorizontal;
    FramingAxis mVertical;
    foundation::StaticArray<math::Vector3d, MAX_CAMERA_FRAMING_TARGETS> mPointsCamera{};
};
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
    bool hasActiveTarget = false;
    for (const CameraFramingTarget& target : targets)
    {
        hasActiveTarget = hasActiveTarget == true || target.Weight > 0;
        if (math::IsFinite(target.CenterWorld) == false || math::IsFinite(target.Radius) == false ||
            target.Radius < 0 || math::IsFinite(target.Weight) == false || target.Weight < 0 || target.Weight > 1)
        {
            return CameraStatus::InvalidInput;
        }
    }
    return hasActiveTarget == true ? CameraStatus::Success : CameraStatus::MissingTarget;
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
    const FramingGroup group = ResolveFramingGroup(input.FramingTargets);
    const float64 aspect = static_cast<float64>(input.ViewportAspect);
    const FramingSolver solver(parameters, group, aspect, inoutSample);
    const CameraFramingLimit limit =
        solver.IsLimitedByFarPlane() == true ? CameraFramingLimit::FarPlane : CameraFramingLimit::AuthoredLimits;
    const CameraSample candidate = solver.Solve();
    if (ValidateCameraSample(candidate) != CameraStatus::Success)
    {
        return limit;
    }
    inoutSample = candidate;
    return ProjectFraming(parameters, group, aspect, candidate).Status == CameraFramingStatus::Fits
               ? CameraFramingLimit::None
               : limit;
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
    CameraFramingTrace trace = ProjectFraming(parameters,
                                              ResolveFramingGroup(input.FramingTargets),
                                              static_cast<float64>(input.ViewportAspect),
                                              stable);
    if (trace.Status == CameraFramingStatus::FramingLimited)
    {
        trace.Limit = fitLimit == CameraFramingLimit::None ? CameraFramingLimit::Collision : fitLimit;
    }
    return trace;
}
} // namespace ludus::gameplay::camera
