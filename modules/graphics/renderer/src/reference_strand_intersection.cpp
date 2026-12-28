#include "internal/reference_strand_intersection.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/orthonormal_basis.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
namespace
{
constexpr usize CUBIC_DEGREE = 3;
constexpr float32 CUBIC_DERIVATIVE_SCALE = 3;
constexpr float32 ROUNDING = LUDUS_REFERENCE_STRAND_RELATIVE_ROUNDING;
constexpr float32 PLANE_TOLERANCE = LUDUS_REFERENCE_STRAND_PLANE_TOLERANCE;
constexpr uint32 BOTH_HALVES = LUDUS_REFERENCE_STRAND_FRONT_HALF | LUDUS_REFERENCE_STRAND_BACK_HALF;

struct Interval final
{
    float32 Lower = 0;
    float32 Upper = 0;
};

struct ParameterInterval final
{
    Interval Parameter;
    uint32 Depth = 0;
    uint32 Halves = BOTH_HALVES;
};

struct ProjectedSpan final
{
    math::CubicBezier3 CurveView;
    math::Vector3 MaximumSpeedView;
    math::Vector3 MaximumAccelerationView;
    math::Vector3 PositionErrorView;
    math::OrthonormalBasis Basis;
    float32 AnchorDistanceWorld = 0;
    float32 RadiusRateWorld = 0;
};

[[nodiscard]] math::Vector3 AbsComponents(math::Vector3 value) noexcept
{
    return {math::Abs(value.X), math::Abs(value.Y), math::Abs(value.Z)};
}

[[nodiscard]] math::Vector3 MaxComponents(math::Vector3 first, math::Vector3 second) noexcept
{
    return {math::Max(first.X, second.X), math::Max(first.Y, second.Y), math::Max(first.Z, second.Z)};
}

[[nodiscard]] Interval Enclose(float32 lower, float32 upper) noexcept
{
    return {math::NextFloatDown(lower), -math::NextFloatDown(-upper)};
}

[[nodiscard]] Interval EncloseValue(float32 value, float32 error) noexcept
{
    return Enclose(value - error, value + error);
}

[[nodiscard]] Interval AddIntervals(Interval first, Interval second) noexcept
{
    return Enclose(first.Lower + second.Lower, first.Upper + second.Upper);
}

[[nodiscard]] Interval SubtractIntervals(Interval first, Interval second) noexcept
{
    return Enclose(first.Lower - second.Upper, first.Upper - second.Lower);
}

[[nodiscard]] Interval MultiplyIntervals(Interval first, Interval second) noexcept
{
    const float32 a = first.Lower * second.Lower;
    const float32 b = first.Lower * second.Upper;
    const float32 c = first.Upper * second.Lower;
    const float32 d = first.Upper * second.Upper;
    return Enclose(math::Min(math::Min(a, b), math::Min(c, d)), math::Max(math::Max(a, b), math::Max(c, d)));
}

[[nodiscard]] Interval SquareInterval(Interval value) noexcept
{
    const float32 a = value.Lower * value.Lower;
    const float32 b = value.Upper * value.Upper;
    const bool hasZero = value.Lower <= 0 && value.Upper >= 0;
    return Enclose(hasZero == true ? 0 : math::Min(a, b), math::Max(a, b));
}

[[nodiscard]] bool ContainsZero(Interval value) noexcept
{
    return value.Lower <= 0 && value.Upper >= 0;
}

[[nodiscard]] bool OverlapsInterval(Interval first, Interval second) noexcept
{
    return first.Upper >= second.Lower && second.Upper >= first.Lower;
}

[[nodiscard]] ProjectedSpan ProjectSpan(const ReferenceStrandSpan& span, const math::Ray3& ray) noexcept
{
    ProjectedSpan projected;
    projected.Basis = math::MakeOrthonormalBasis(ray.Direction);
    const math::Vector3 anchorWorld = span.CurveWorld.Control[0];
    projected.AnchorDistanceWorld = math::Dot(anchorWorld - ray.Origin, ray.Direction);
    projected.RadiusRateWorld = span.EndRadiusWorld - span.StartRadiusWorld;
    for (usize i = 0; i <= CUBIC_DEGREE; ++i)
    {
        const math::Vector3 coordinateWorld = span.CurveWorld.Control[i];
        const math::Vector3 relativeWorld = coordinateWorld - ray.Origin;
        const math::Vector3 controlRay{math::Dot(relativeWorld, projected.Basis.Tangent),
                                       math::Dot(relativeWorld, projected.Basis.Bitangent),
                                       math::Dot(coordinateWorld - anchorWorld, ray.Direction)};
        projected.CurveView.Control[i] = controlRay;
        projected.PositionErrorView = MaxComponents(projected.PositionErrorView, AbsComponents(controlRay));
    }
    math::Vector3 previousSpeedView;
    for (usize i = 0; i < CUBIC_DEGREE; ++i)
    {
        const math::Vector3 speedRay =
            CUBIC_DERIVATIVE_SCALE * (projected.CurveView.Control[i + 1] - projected.CurveView.Control[i]);
        projected.MaximumSpeedView = MaxComponents(projected.MaximumSpeedView, AbsComponents(speedRay));
        if (i != 0)
        {
            projected.MaximumAccelerationView =
                MaxComponents(projected.MaximumAccelerationView, AbsComponents(2 * (speedRay - previousSpeedView)));
        }
        previousSpeedView = speedRay;
    }
    projected.PositionErrorView = ROUNDING * projected.PositionErrorView;
    return projected;
}

[[nodiscard]] float32 ComputeRadius(const ReferenceStrandSpan& span, float32 parameter) noexcept
{
    return math::Lerp(span.StartRadiusWorld, span.EndRadiusWorld, parameter);
}

// The cubic position and its derivative are in the convex hulls of their
// respective Bernstein controls. Their maximum component derivatives bound the
// change from the midpoint to either end of this interval. Project the two
// constraints of the high-precision oracle before eliminating the ray distance.
// Thanks to Reshetov and Luebke, HPG 2017, §§3–5, for rejecting curve parameter
// intervals before solving: https://doi.org/10.1145/3105762.3105783.
struct SideIntervalQuery final
{
    Interval RadiusWorld;
    Interval DistanceView;
    float32 HalfWidth;
    uint32 Halves;
};

[[nodiscard]] uint32 GetPossibleHalves(const ProjectedSpan& projected,
                                       const math::CubicSample3& middle,
                                       const SideIntervalQuery& query) noexcept
{
    const math::Vector3 velocityBoundRay = AbsComponents(middle.FirstDerivative) +
                                           projected.MaximumAccelerationView * (0.5F * query.HalfWidth) +
                                           projected.MaximumSpeedView * ROUNDING;
    const math::Vector3 positionErrorRay = velocityBoundRay * query.HalfWidth + projected.PositionErrorView;
    const Interval x = EncloseValue(middle.Position.X, positionErrorRay.X);
    const Interval y = EncloseValue(middle.Position.Y, positionErrorRay.Y);
    const Interval z = EncloseValue(middle.Position.Z, positionErrorRay.Z);
    const Interval separation =
        SubtractIntervals(SquareInterval(query.RadiusWorld), AddIntervals(SquareInterval(x), SquareInterval(y)));
    if (separation.Upper < 0)
    {
        return 0;
    }
    const Interval chord = Enclose(math::Sqrt(math::Max(0.0F, separation.Lower)), math::Sqrt(separation.Upper));
    const math::Vector3 speedErrorRay =
        projected.MaximumAccelerationView * query.HalfWidth + projected.MaximumSpeedView * ROUNDING;
    const Interval xSpeed = EncloseValue(middle.FirstDerivative.X, speedErrorRay.X);
    const Interval ySpeed = EncloseValue(middle.FirstDerivative.Y, speedErrorRay.Y);
    const Interval zSpeed = EncloseValue(middle.FirstDerivative.Z, speedErrorRay.Z);
    const Interval transverse = AddIntervals(MultiplyIntervals(x, xSpeed), MultiplyIntervals(y, ySpeed));
    const Interval axial = MultiplyIntervals(chord, zSpeed);
    uint32 possible = 0;
    if ((query.Halves & LUDUS_REFERENCE_STRAND_FRONT_HALF) != 0 &&
        OverlapsInterval(SubtractIntervals(z, chord), query.DistanceView) == true &&
        ContainsZero(AddIntervals(transverse, axial)) == true)
    {
        possible |= LUDUS_REFERENCE_STRAND_FRONT_HALF;
    }
    if ((query.Halves & LUDUS_REFERENCE_STRAND_BACK_HALF) != 0 &&
        OverlapsInterval(AddIntervals(z, chord), query.DistanceView) == true &&
        ContainsZero(SubtractIntervals(transverse, axial)) == true)
    {
        possible |= LUDUS_REFERENCE_STRAND_BACK_HALF;
    }
    return possible;
}

[[nodiscard]] math::Vector3
ReconstructWorld(const ProjectedSpan& projected, math::Vector3 directionWorld, math::Vector3 vectorRay) noexcept
{
    return projected.Basis.Tangent * vectorRay.X + projected.Basis.Bitangent * vectorRay.Y +
           directionWorld * vectorRay.Z;
}

struct Candidate final
{
    float32 DistanceView;
    float32 Parameter;
    bool IsCap;
};

[[nodiscard]] bool StoreCandidate(const ProjectedSpan& projected,
                                  const ReferenceStrandSpan& span,
                                  const ReferenceStrandRay& ray,
                                  const math::CubicSample3& sample,
                                  Candidate candidate,
                                  ReferenceStrandHit& inoutHit) noexcept
{
    const float32 distanceWorld = projected.AnchorDistanceWorld + candidate.DistanceView;
    if (distanceWorld < ray.MinimumDistanceWorld || distanceWorld > inoutHit.DistanceWorld ||
        (distanceWorld == inoutHit.DistanceWorld && inoutHit.IsCap == true && candidate.IsCap == false))
    {
        return true;
    }
    const float32 length = math::Length(sample.FirstDerivative);
    if (length == 0)
    {
        return false;
    }
    const math::Vector3 tangentRay = sample.FirstDerivative / length;
    const math::Vector3 radialRay{-sample.Position.X, -sample.Position.Y, candidate.DistanceView - sample.Position.Z};
    math::Vector3 normalRay;
    float32 signedOffset = 0;
    if (candidate.IsCap == true)
    {
        normalRay = candidate.Parameter == 0 ? -tangentRay : tangentRay;
    }
    else
    {
        const float32 radiusWorld = ComputeRadius(span, candidate.Parameter);
        const math::Vector3 radialNormalRay = radialRay / radiusWorld;
        const float32 axialRate = length - radiusWorld * math::Dot(sample.SecondDerivative, radialNormalRay) / length;
        if (axialRate <= 0 || math::TryNormalize(radialNormalRay - tangentRay * (projected.RadiusRateWorld / axialRate),
                                                 normalRay) != math::MathStatus::Success)
        {
            return false;
        }
        const float32 projectedLength = math::Length(math::Vector2{tangentRay.X, tangentRay.Y});
        if (projectedLength > 0)
        {
            const float32 offset =
                (radialNormalRay.X * tangentRay.Y - radialNormalRay.Y * tangentRay.X) / projectedLength;
            signedOffset = math::Clamp(offset, -1.0F, 1.0F);
        }
    }
    inoutHit =
    {
        .TangentWorld = ReconstructWorld(projected, ray.RayWorld.Direction, tangentRay),
        .NormalWorld = ReconstructWorld(projected, ray.RayWorld.Direction, normalRay),
        .DistanceWorld = distanceWorld,
        .Parameter = candidate.Parameter,
        .SignedOffset = signedOffset,
        .Strand = span.Strand,
        .IsCap = candidate.IsCap,
    };
    return true;
}

[[nodiscard]] bool IntersectCaps(const ProjectedSpan& projected,
                                 const ReferenceStrandSpan& span,
                                 const ReferenceStrandRay& ray,
                                 ReferenceStrandHit& inoutHit,
                                 bool& inoutHasHit) noexcept
{
    for (const float32 parameter : {0.0F, 1.0F})
    {
        const uint32 cap = parameter == 0 ? LUDUS_REFERENCE_STRAND_CAP_START : LUDUS_REFERENCE_STRAND_CAP_END;
        if ((span.Caps & cap) == 0)
        {
            continue;
        }
        math::CubicSample3 sample;
        if (math::TryEvaluateCubic(projected.CurveView, float64(parameter), sample) != math::MathStatus::Success)
        {
            return false;
        }
        if (sample.FirstDerivative.Z == 0)
        {
            continue;
        }
        const float32 transverse =
            sample.Position.X * sample.FirstDerivative.X + sample.Position.Y * sample.FirstDerivative.Y;
        const float32 height = transverse / sample.FirstDerivative.Z;
        const math::Vector3 radialRay{-sample.Position.X, -sample.Position.Y, height};
        const float32 radius = ComputeRadius(span, parameter);
        const float32 distanceRay = sample.Position.Z + height;
        const float32 distanceWorld = distanceRay + projected.AnchorDistanceWorld;
        if (distanceWorld < ray.MinimumDistanceWorld || distanceWorld > inoutHit.DistanceWorld ||
            math::Dot(radialRay, radialRay) > radius * radius)
        {
            continue;
        }
        if (StoreCandidate(projected,
                           span,
                           ray,
                           sample,
                           { .DistanceView = distanceRay, .Parameter = parameter, .IsCap = true },
                           inoutHit) == false)
        {
            return false;
        }
        inoutHasHit = true;
    }
    return true;
}

struct SideSample final
{
    math::CubicSample3 Curve;
    float32 Parameter;
    float32 Equation;
};

[[nodiscard]] SideSample
EvaluateSideEquation(const ProjectedSpan& projected, const ReferenceStrandSpan& span, float32 parameter) noexcept
{
    math::CubicSample3 curve;
    static_cast<void>(math::TryEvaluateCubic(projected.CurveView, float64(parameter), curve));
    const float32 radius = ComputeRadius(span, parameter);
    const float32 separation =
        radius * radius - curve.Position.X * curve.Position.X - curve.Position.Y * curve.Position.Y;
    const float32 transverse = curve.Position.X * curve.FirstDerivative.X + curve.Position.Y * curve.FirstDerivative.Y;
    const float32 axisSpeed = curve.FirstDerivative.Z;
    return {curve, parameter, transverse * transverse - separation * axisSpeed * axisSpeed};
}

// A simple side root satisfies H² - E Z′² = 0. Away from Z′ = 0 this
// equation is smoother than the half-chord near E = 0. Use a sign bracket
// within the retained interval before recovering distance from the plane.
[[nodiscard]] SideSample RefineSideBracket(const ProjectedSpan& projected,
                                           const ReferenceStrandSpan& span,
                                           SideSample lower,
                                           SideSample upper) noexcept
{
    for (uint32 i = 0; i < LUDUS_REFERENCE_STRAND_REFINEMENT_STEPS; ++i)
    {
        const float32 parameter = (lower.Parameter + upper.Parameter) * 0.5F;
        if (parameter == lower.Parameter || parameter == upper.Parameter)
        {
            break;
        }
        const SideSample middle = EvaluateSideEquation(projected, span, parameter);
        if ((middle.Equation < 0) == (lower.Equation < 0))
        {
            lower = middle;
        }
        else
        {
            upper = middle;
        }
    }
    return math::Abs(lower.Equation) <= math::Abs(upper.Equation) ? lower : upper;
}

[[nodiscard]] bool RecoverSideBracket(const ProjectedSpan& projected,
                                      const ReferenceStrandSpan& span,
                                      const ReferenceStrandRay& ray,
                                      const ParameterInterval& interval,
                                      const SideSample& sample,
                                      ReferenceStrandHit& inoutHit,
                                      bool& inoutHasHit) noexcept
{
    const math::Vector3 positionRay = sample.Curve.Position;
    const math::Vector3 speedRay = sample.Curve.FirstDerivative;
    if (speedRay.Z == 0)
    {
        return true;
    }
    // A nearly perpendicular tangent magnifies parameter rounding in the plane quotient.
    // Recover the signed chord instead when that quotient misses the cylinder. Require the
    // original plane residual too, before clipping or committing the corrected distance.
    const float32 transverse = positionRay.X * speedRay.X + positionRay.Y * speedRay.Y;
    float32 height = transverse / speedRay.Z;
    const float32 radius = ComputeRadius(span, sample.Parameter);
    const float32 chordSquared = radius * radius - positionRay.X * positionRay.X - positionRay.Y * positionRay.Y;
    if (math::Abs(height * height - chordSquared) > LUDUS_REFERENCE_STRAND_RADIAL_TOLERANCE * radius * radius)
    {
        if (chordSquared < -LUDUS_REFERENCE_STRAND_RELATIVE_ROUNDING * radius * radius)
        {
            return false;
        }
        const float32 chord = math::Sqrt(math::Max(0.0F, chordSquared));
        height = height < 0 ? -chord : chord;
        if (math::Abs(height * speedRay.Z - transverse) >
            LUDUS_REFERENCE_STRAND_PLANE_TOLERANCE * radius * math::Length(speedRay))
        {
            return false;
        }
    }
    const uint32 side = height < 0 ? LUDUS_REFERENCE_STRAND_FRONT_HALF : LUDUS_REFERENCE_STRAND_BACK_HALF;
    const float32 distanceRay = positionRay.Z + height;
    const float32 distanceWorld = distanceRay + projected.AnchorDistanceWorld;
    if ((side & interval.Halves) == 0 || distanceWorld < ray.MinimumDistanceWorld ||
        distanceWorld > inoutHit.DistanceWorld)
    {
        return true;
    }
    if (StoreCandidate(projected,
                       span,
                       ray,
                       sample.Curve,
                       { .DistanceView = distanceRay, .Parameter = sample.Parameter, .IsCap = false },
                       inoutHit) == false)
    {
        return false;
    }
    inoutHasHit = true;
    return true;
}

[[nodiscard]] bool IntersectLeaf(const ProjectedSpan& projected,
                                 const ReferenceStrandSpan& span,
                                 const ReferenceStrandRay& ray,
                                 const ParameterInterval& interval,
                                 ReferenceStrandHit& inoutHit,
                                 bool& inoutHasHit) noexcept
{
    if (projected.MaximumSpeedView.Z > 0)
    {
        const SideSample lower = EvaluateSideEquation(projected, span, interval.Parameter.Lower);
        const SideSample upper = EvaluateSideEquation(projected, span, interval.Parameter.Upper);
        if ((lower.Equation < 0) != (upper.Equation < 0))
        {
            const SideSample root = RefineSideBracket(projected, span, lower, upper);
            return RecoverSideBracket(projected, span, ray, interval, root, inoutHit, inoutHasHit);
        }
    }
    for (const float32 parameter : {interval.Parameter.Lower,
                                    (interval.Parameter.Lower + interval.Parameter.Upper) * 0.5F,
                                    interval.Parameter.Upper})
    {
        math::CubicSample3 sample;
        if (math::TryEvaluateCubic(projected.CurveView, float64(parameter), sample) != math::MathStatus::Success)
        {
            return false;
        }
        const float32 radius = ComputeRadius(span, parameter);
        const float32 transverseSquared = sample.Position.X * sample.Position.X + sample.Position.Y * sample.Position.Y;
        const float32 separation = radius * radius - transverseSquared;
        if (separation < -ROUNDING * radius * radius)
        {
            continue;
        }
        const float32 chord = math::Sqrt(math::Max(0.0F, separation));
        const float32 speed = math::Length(sample.FirstDerivative);
        if (speed == 0)
        {
            return false;
        }
        for (const float32 sign : {-1.0F, 1.0F})
        {
            const uint32 half = sign < 0 ? LUDUS_REFERENCE_STRAND_FRONT_HALF : LUDUS_REFERENCE_STRAND_BACK_HALF;
            const math::Vector3 radialRay{-sample.Position.X, -sample.Position.Y, sign * chord};
            const float32 distanceRay = sample.Position.Z + radialRay.Z;
            const float32 distanceWorld = projected.AnchorDistanceWorld + distanceRay;
            if ((interval.Halves & half) == 0 || distanceWorld < ray.MinimumDistanceWorld ||
                distanceWorld > inoutHit.DistanceWorld ||
                math::Abs(math::Dot(radialRay, sample.FirstDerivative)) > PLANE_TOLERANCE * radius * speed)
            {
                continue;
            }
            if (StoreCandidate(projected,
                               span,
                               ray,
                               sample,
                               { .DistanceView = distanceRay, .Parameter = parameter, .IsCap = false },
                               inoutHit) == false)
            {
                return false;
            }
            inoutHasHit = true;
        }
    }
    return true;
}
// The projected cubic stays inside its control hull. Test the normal of the endpoint
// chord first, widening the hull for radius and roundoff. A zero chord never rejects.
[[nodiscard]] bool IsOutsideHull(const ProjectedSpan& projected, float32 radius) noexcept
{
    const math::Vector3 chordView = projected.CurveView.Control[CUBIC_DEGREE] - projected.CurveView.Control[0];
    const math::Vector3 error = projected.PositionErrorView;
    const float32 margin =
        math::Abs(chordView.Y) * (radius + 2 * error.X) + math::Abs(chordView.X) * (radius + 2 * error.Y);
    bool isAbove = true;
    bool isBelow = true;
    for (const math::Vector3 pointView : projected.CurveView.Control)
    {
        const float32 side = pointView.X * chordView.Y - pointView.Y * chordView.X;
        isAbove = isAbove == true && side > margin;
        isBelow = isBelow == true && side < -margin;
    }
    return isAbove == true || isBelow == true;
}

[[nodiscard]] bool HasAxialContinuum(const ProjectedSpan& projected,
                                     const ReferenceStrandSpan& span,
                                     const ReferenceStrandRay& ray) noexcept
{
    if (projected.MaximumSpeedView.X != 0 || projected.MaximumSpeedView.Y != 0 || projected.RadiusRateWorld != 0)
    {
        return false;
    }
    const math::Vector3 first = projected.CurveView.Control[0];
    const float32 radius = span.StartRadiusWorld;
    if (first.X * first.X + first.Y * first.Y != radius * radius)
    {
        return false;
    }
    float32 lower = first.Z;
    float32 upper = first.Z;
    for (const math::Vector3 controlView : projected.CurveView.Control)
    {
        lower = math::Min(lower, controlView.Z);
        upper = math::Max(upper, controlView.Z);
    }
    return projected.AnchorDistanceWorld + upper >= ray.MinimumDistanceWorld &&
           projected.AnchorDistanceWorld + lower <= ray.MaximumDistanceWorld;
}
} // namespace

ReferenceStrandIntersection IntersectReferenceStrand(const ReferenceStrandSpan& span,
                                                     const ReferenceStrandRay& ray,
                                                     ReferenceStrandHit& outHit) noexcept
{
    const ProjectedSpan projected = ProjectSpan(span, ray.RayWorld);
    if (IsOutsideHull(projected, math::Max(span.StartRadiusWorld, span.EndRadiusWorld)) == true)
    {
        return ReferenceStrandIntersection::Miss;
    }
    if (HasAxialContinuum(projected, span, ray) == true)
    {
        return ReferenceStrandIntersection::Unresolved;
    }
    ReferenceStrandHit hit;
    hit.DistanceWorld = ray.MaximumDistanceWorld;
    bool hasHit = false;
    if (IntersectCaps(projected, span, ray, hit, hasHit) == false)
    {
        return ReferenceStrandIntersection::Unresolved;
    }
    constexpr usize STACK_SIZE = LUDUS_REFERENCE_STRAND_MAXIMUM_DEPTH + 1;
    StaticArray<ParameterInterval, STACK_SIZE> stack;
    stack[0].Parameter = {0, 1};
    usize pending = 1;
    uint32 visited = 0;
    while (pending != 0)
    {
        if (++visited > LUDUS_REFERENCE_STRAND_MAXIMUM_NODES)
        {
            return ReferenceStrandIntersection::Unresolved;
        }
        ParameterInterval interval = stack[--pending];
        const float32 midpoint = (interval.Parameter.Lower + interval.Parameter.Upper) * 0.5F;
        math::CubicSample3 sample;
        if (math::TryEvaluateCubic(projected.CurveView, float64(midpoint), sample) != math::MathStatus::Success)
        {
            return ReferenceStrandIntersection::Unresolved;
        }
        const Interval radii =
            EncloseValue(ComputeRadius(span, midpoint),
                         math::Abs(projected.RadiusRateWorld) * (midpoint - interval.Parameter.Lower));
        const Interval distances = Enclose(ray.MinimumDistanceWorld - projected.AnchorDistanceWorld,
                                           hit.DistanceWorld - projected.AnchorDistanceWorld);
        const SideIntervalQuery query
        {
            .RadiusWorld = radii,
            .DistanceView = distances,
            .HalfWidth = midpoint - interval.Parameter.Lower,
            .Halves = interval.Halves,
        };
        interval.Halves = GetPossibleHalves(projected, sample, query);
        if (interval.Halves == 0)
        {
            continue;
        }
        if (interval.Depth == LUDUS_REFERENCE_STRAND_MAXIMUM_DEPTH)
        {
            if (IntersectLeaf(projected, span, ray, interval, hit, hasHit) == false)
            {
                return ReferenceStrandIntersection::Unresolved;
            }
            continue;
        }
        stack[pending++] = {{midpoint, interval.Parameter.Upper}, interval.Depth + 1, interval.Halves};
        stack[pending++] = {{interval.Parameter.Lower, midpoint}, interval.Depth + 1, interval.Halves};
    }
    if (hasHit == false)
    {
        return ReferenceStrandIntersection::Miss;
    }
    outHit = hit;
    return ReferenceStrandIntersection::Hit;
}
} // namespace ludus::graphics::renderer::internal
