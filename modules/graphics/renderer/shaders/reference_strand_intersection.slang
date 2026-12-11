#pragma once

#include "orthonormal_basis.slang"
#include "reference_strand_layout.h"

// Device mirror of reference_strand_intersection.cpp. The two half-chords
// satisfy the side boundary identically. Bounds reject them using the original
// disc plane equation and the finite nearest-ray interval.
struct ReferenceStrandSpan
{
    float3 ControlWorld[4];
    float StartRadiusWorld;
    float EndRadiusWorld;
    uint Strand;
    uint Caps;
};

struct ReferenceStrandRay
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinimumDistanceWorld;
    float MaximumDistanceWorld;
};

enum ReferenceStrandIntersection : uint
{
    Miss = LUDUS_REFERENCE_STRAND_MISS,
    Hit = LUDUS_REFERENCE_STRAND_HIT,
    Unresolved = LUDUS_REFERENCE_STRAND_UNRESOLVED,
};

struct ReferenceStrandHit
{
    float3 TangentWorld;
    float3 NormalWorld;
    float DistanceWorld;
    float Parameter;
    float SignedOffset;
    uint Strand;
    uint Primitive;
    bool IsCap;
};

struct StrandParameterInterval
{
    float2 Parameter;
    uint Depth;
    uint Halves;
};

struct ProjectedStrandSpan
{
    float3 ControlView[4];
    float3 MaximumSpeedView;
    float3 MaximumAccelerationView;
    float3 PositionErrorView;
    float3 BasisFirstWorld;
    float3 BasisSecondWorld;
    float AnchorDistanceWorld;
    float RadiusRateWorld;
};

struct StrandCurveSample
{
    float3 PositionView;
    float3 SpeedView;
    float3 AccelerationView;
};

static const uint STRAND_CUBIC_DEGREE = 3;
static const uint STRAND_BOTH_HALVES = LUDUS_REFERENCE_STRAND_FRONT_HALF | LUDUS_REFERENCE_STRAND_BACK_HALF;
static const float STRAND_ROUNDING = LUDUS_REFERENCE_STRAND_RELATIVE_ROUNDING;
static const uint STRAND_MAXIMUM_STACK = LUDUS_REFERENCE_STRAND_MAXIMUM_DEPTH + 1;

float ComputeStrandFloatDown(float value)
{
    const uint NEGATIVE_MINIMUM_SUBNORMAL = 0x80000001;
    uint bits = asuint(value);
    return value > 0 ? asfloat(bits - 1) : value < 0 ? asfloat(bits + 1) : asfloat(NEGATIVE_MINIMUM_SUBNORMAL);
}

float2 EncloseStrandInterval(float lower, float upper)
{
    return float2(ComputeStrandFloatDown(lower), -ComputeStrandFloatDown(-upper));
}
float2 EncloseStrandValue(float value, float error)
{
    return EncloseStrandInterval(value - error, value + error);
}
float2 AddStrandIntervals(float2 first, float2 second)
{
    return EncloseStrandInterval(first.x + second.x, first.y + second.y);
}
float2 SubtractStrandIntervals(float2 first, float2 second)
{
    return EncloseStrandInterval(first.x - second.y, first.y - second.x);
}
float2 MultiplyStrandIntervals(float2 first, float2 second)
{
    float4 products = first.xxyy * second.xyxy;
    return EncloseStrandInterval(min(min(products.x, products.y), min(products.z, products.w)),
                                 max(max(products.x, products.y), max(products.z, products.w)));
}
bool ContainsStrandZero(float2 value)
{
    return value.x <= 0 && value.y >= 0;
}
float2 SquareStrandInterval(float2 value)
{
    float2 products = value * value;
    return EncloseStrandInterval(ContainsStrandZero(value) == true ? 0 : min(products.x, products.y),
                                 max(products.x, products.y));
}
bool OverlapsStrandInterval(float2 first, float2 second)
{
    return first.y >= second.x && second.y >= first.x;
}

ProjectedStrandSpan ProjectReferenceStrand(in ReferenceStrandSpan span, in ReferenceStrandRay ray)
{
    ProjectedStrandSpan projected;
    MakeOrthonormalBasis(ray.DirectionWorld, projected.BasisFirstWorld, projected.BasisSecondWorld);
    float3 anchorWorld = span.ControlWorld[0];
    projected.AnchorDistanceWorld = dot(anchorWorld - ray.OriginWorld, ray.DirectionWorld);
    projected.RadiusRateWorld = span.EndRadiusWorld - span.StartRadiusWorld;
    projected.PositionErrorView = 0;
    for (uint i = 0; i <= STRAND_CUBIC_DEGREE; ++i)
    {
        float3 coordinateWorld = span.ControlWorld[i];
        float3 relativeWorld = coordinateWorld - ray.OriginWorld;
        float3 controlRay = float3(dot(relativeWorld, projected.BasisFirstWorld),
                                   dot(relativeWorld, projected.BasisSecondWorld),
                                   dot(coordinateWorld - anchorWorld, ray.DirectionWorld));
        projected.ControlView[i] = controlRay;
        projected.PositionErrorView = max(projected.PositionErrorView, abs(controlRay));
    }
    float3 previousSpeedView = 0;
    projected.MaximumSpeedView = 0;
    projected.MaximumAccelerationView = 0;
    for (uint i = 0; i < STRAND_CUBIC_DEGREE; ++i)
    {
        float3 speedRay = float(STRAND_CUBIC_DEGREE) * (projected.ControlView[i + 1] - projected.ControlView[i]);
        projected.MaximumSpeedView = max(projected.MaximumSpeedView, abs(speedRay));
        if (i != 0)
            projected.MaximumAccelerationView =
                max(projected.MaximumAccelerationView, abs(2 * (speedRay - previousSpeedView)));
        previousSpeedView = speedRay;
    }
    projected.PositionErrorView *= STRAND_ROUNDING;
    return projected;
}

StrandCurveSample EvaluateStrandCurve(in ProjectedStrandSpan projected, float parameter)
{
    // de Casteljau and its degree-reduced Bernstein derivatives, as in
    // FoundationMath's CPU cubic evaluator. Keep Z relative to the first point.
    float complement = 1 - parameter;
    float3 firstRay = complement * projected.ControlView[0] + parameter * projected.ControlView[1];
    float3 secondRay = complement * projected.ControlView[1] + parameter * projected.ControlView[2];
    float3 thirdRay = complement * projected.ControlView[2] + parameter * projected.ControlView[STRAND_CUBIC_DEGREE];
    float3 leftRay = complement * firstRay + parameter * secondRay;
    float3 rightRay = complement * secondRay + parameter * thirdRay;
    float3 firstEdgeRay = projected.ControlView[1] - projected.ControlView[0];
    float3 secondEdgeRay = projected.ControlView[2] - projected.ControlView[1];
    float3 thirdEdgeRay = projected.ControlView[STRAND_CUBIC_DEGREE] - projected.ControlView[2];
    float3 leftEdgeRay = complement * firstEdgeRay + parameter * secondEdgeRay;
    float3 rightEdgeRay = complement * secondEdgeRay + parameter * thirdEdgeRay;
    StrandCurveSample sample;
    sample.PositionView = complement * leftRay + parameter * rightRay;
    sample.SpeedView = float(STRAND_CUBIC_DEGREE) * (complement * leftEdgeRay + parameter * rightEdgeRay);
    sample.AccelerationView = (2 * float(STRAND_CUBIC_DEGREE)) * (complement * (secondEdgeRay - firstEdgeRay) +
                                                                  parameter * (thirdEdgeRay - secondEdgeRay));
    return sample;
}

float ComputeStrandRadius(in ReferenceStrandSpan span, float parameter)
{
    return (1 - parameter) * span.StartRadiusWorld + parameter * span.EndRadiusWorld;
}

uint GetPossibleStrandHalves(in ProjectedStrandSpan projected,
                             in StrandCurveSample middle,
                             float2 radiusWorld,
                             float2 rayDistance,
                             float halfWidth,
                             uint halves)
{
    float3 velocityBoundRay = abs(middle.SpeedView) + projected.MaximumAccelerationView * (0.5 * halfWidth) +
                              projected.MaximumSpeedView * STRAND_ROUNDING;
    float3 positionErrorRay = velocityBoundRay * halfWidth + projected.PositionErrorView;
    float2 x = EncloseStrandValue(middle.PositionView.x, positionErrorRay.x);
    float2 y = EncloseStrandValue(middle.PositionView.y, positionErrorRay.y);
    float2 z = EncloseStrandValue(middle.PositionView.z, positionErrorRay.z);
    float2 separation = SubtractStrandIntervals(SquareStrandInterval(radiusWorld),
                                                AddStrandIntervals(SquareStrandInterval(x), SquareStrandInterval(y)));
    if (separation.y < 0)
        return 0;
    float2 chord = EncloseStrandInterval(sqrt(max(0, separation.x)), sqrt(separation.y));
    float3 speedErrorRay = projected.MaximumAccelerationView * halfWidth + projected.MaximumSpeedView * STRAND_ROUNDING;
    float2 xSpeed = EncloseStrandValue(middle.SpeedView.x, speedErrorRay.x);
    float2 ySpeed = EncloseStrandValue(middle.SpeedView.y, speedErrorRay.y);
    float2 zSpeed = EncloseStrandValue(middle.SpeedView.z, speedErrorRay.z);
    float2 transverse = AddStrandIntervals(MultiplyStrandIntervals(x, xSpeed), MultiplyStrandIntervals(y, ySpeed));
    float2 axial = MultiplyStrandIntervals(chord, zSpeed);
    uint possible = 0;
    if ((halves & LUDUS_REFERENCE_STRAND_FRONT_HALF) != 0 &&
        OverlapsStrandInterval(SubtractStrandIntervals(z, chord), rayDistance) == true &&
        ContainsStrandZero(AddStrandIntervals(transverse, axial)) == true)
        possible |= LUDUS_REFERENCE_STRAND_FRONT_HALF;
    if ((halves & LUDUS_REFERENCE_STRAND_BACK_HALF) != 0 &&
        OverlapsStrandInterval(AddStrandIntervals(z, chord), rayDistance) == true &&
        ContainsStrandZero(SubtractStrandIntervals(transverse, axial)) == true)
        possible |= LUDUS_REFERENCE_STRAND_BACK_HALF;
    return possible;
}

float3 ReconstructStrandWorld(in ProjectedStrandSpan projected, in float3 directionWorld, in float3 vectorRay)
{
    return projected.BasisFirstWorld * vectorRay.x + projected.BasisSecondWorld * vectorRay.y +
           directionWorld * vectorRay.z;
}

struct StrandCandidate
{
    float DistanceView;
    float Parameter;
    bool IsCap;
};

bool StoreStrandCandidate(in ProjectedStrandSpan projected,
                          in ReferenceStrandSpan span,
                          in ReferenceStrandRay ray,
                          in StrandCurveSample sample,
                          in StrandCandidate candidate,
                          inout ReferenceStrandHit inoutHit)
{
    float distanceWorld = projected.AnchorDistanceWorld + candidate.DistanceView;
    if (distanceWorld < ray.MinimumDistanceWorld || distanceWorld > inoutHit.DistanceWorld ||
        (distanceWorld == inoutHit.DistanceWorld && inoutHit.IsCap == true && candidate.IsCap == false))
        return true;
    float speed = length(sample.SpeedView);
    if (speed == 0)
        return false;
    float3 tangentRay = sample.SpeedView / speed;
    float3 radialRay = float3(-sample.PositionView.xy, candidate.DistanceView - sample.PositionView.z);
    float3 normalRay;
    float signedOffset = 0;
    if (candidate.IsCap == true)
        normalRay = candidate.Parameter == 0 ? -tangentRay : tangentRay;
    else
    {
        float radius = ComputeStrandRadius(span, candidate.Parameter);
        float3 radialNormalRay = radialRay / radius;
        float axialRate = speed - radius * dot(sample.AccelerationView, radialNormalRay) / speed;
        if (axialRate <= 0)
            return false;
        normalRay = normalize(radialNormalRay - tangentRay * (projected.RadiusRateWorld / axialRate));
        float projectedLength = length(tangentRay.xy);
        if (projectedLength > 0)
        {
            float offset = (radialNormalRay.x * tangentRay.y - radialNormalRay.y * tangentRay.x) / projectedLength;
            signedOffset = clamp(offset, -1, 1);
        }
    }
    inoutHit.TangentWorld = ReconstructStrandWorld(projected, ray.DirectionWorld, tangentRay);
    inoutHit.NormalWorld = ReconstructStrandWorld(projected, ray.DirectionWorld, normalRay);
    inoutHit.DistanceWorld = distanceWorld;
    inoutHit.Parameter = candidate.Parameter;
    inoutHit.SignedOffset = signedOffset;
    inoutHit.Strand = span.Strand;
    inoutHit.IsCap = candidate.IsCap;
    return true;
}

bool IntersectStrandCaps(in ProjectedStrandSpan projected,
                         in ReferenceStrandSpan span,
                         in ReferenceStrandRay ray,
                         inout ReferenceStrandHit inoutHit,
                         inout bool inoutHasHit)
{
    for (uint end = 0; end <= 1; ++end)
    {
        uint cap = end == 0 ? LUDUS_REFERENCE_STRAND_CAP_START : LUDUS_REFERENCE_STRAND_CAP_END;
        if ((span.Caps & cap) == 0)
            continue;
        float parameter = float(end);
        StrandCurveSample sample = EvaluateStrandCurve(projected, parameter);
        if (sample.SpeedView.z == 0)
            continue;
        float height = dot(sample.PositionView.xy, sample.SpeedView.xy) / sample.SpeedView.z;
        float3 radialRay = float3(-sample.PositionView.xy, height);
        float radius = ComputeStrandRadius(span, parameter);
        float distanceRay = sample.PositionView.z + height;
        float distanceWorld = projected.AnchorDistanceWorld + distanceRay;
        if (distanceWorld < ray.MinimumDistanceWorld || distanceWorld > inoutHit.DistanceWorld ||
            dot(radialRay, radialRay) > radius * radius)
            continue;
        StrandCandidate candidate = {distanceRay, parameter, true};
        if (StoreStrandCandidate(projected, span, ray, sample, candidate, inoutHit) == false)
            return false;
        inoutHasHit = true;
    }
    return true;
}

struct StrandSideSample
{
    StrandCurveSample Curve;
    float Parameter;
    float Equation;
};

StrandSideSample
EvaluateStrandSideEquation(in ProjectedStrandSpan projected, in ReferenceStrandSpan span, float parameter)
{
    StrandCurveSample curve = EvaluateStrandCurve(projected, parameter);
    float radius = ComputeStrandRadius(span, parameter);
    float separation =
        radius * radius - curve.PositionView.x * curve.PositionView.x - curve.PositionView.y * curve.PositionView.y;
    float transverse = curve.PositionView.x * curve.SpeedView.x + curve.PositionView.y * curve.SpeedView.y;
    float axisSpeed = curve.SpeedView.z;
    StrandSideSample sample = {curve, parameter, transverse * transverse - separation * axisSpeed * axisSpeed};
    return sample;
}

StrandSideSample RefineStrandSideBracket(in ProjectedStrandSpan projected,
                                         in ReferenceStrandSpan span,
                                         StrandSideSample lower,
                                         StrandSideSample upper)
{
    for (uint i = 0; i < LUDUS_REFERENCE_STRAND_REFINEMENT_STEPS; ++i)
    {
        float parameter = (lower.Parameter + upper.Parameter) * 0.5;
        if (parameter == lower.Parameter || parameter == upper.Parameter)
            break;
        StrandSideSample middle = EvaluateStrandSideEquation(projected, span, parameter);
        if ((middle.Equation < 0) == (lower.Equation < 0))
            lower = middle;
        else
            upper = middle;
    }
    return abs(lower.Equation) <= abs(upper.Equation) ? lower : upper;
}

bool RecoverStrandSideBracket(in ProjectedStrandSpan projected,
                              in ReferenceStrandSpan span,
                              in ReferenceStrandRay ray,
                              in StrandParameterInterval interval,
                              in StrandSideSample sample,
                              inout ReferenceStrandHit inoutHit,
                              inout bool inoutHasHit)
{
    float3 positionRay = sample.Curve.PositionView;
    float3 speedRay = sample.Curve.SpeedView;
    if (speedRay.z == 0)
        return true;
    float height = (positionRay.x * speedRay.x + positionRay.y * speedRay.y) / speedRay.z;
    uint side = height < 0 ? LUDUS_REFERENCE_STRAND_FRONT_HALF : LUDUS_REFERENCE_STRAND_BACK_HALF;
    float distanceRay = positionRay.z + height;
    float distanceWorld = distanceRay + projected.AnchorDistanceWorld;
    if ((side & interval.Halves) == 0 || distanceWorld < ray.MinimumDistanceWorld ||
        distanceWorld > inoutHit.DistanceWorld)
        return true;
    float radius = ComputeStrandRadius(span, sample.Parameter);
    float radialSquared = positionRay.x * positionRay.x + positionRay.y * positionRay.y + height * height;
    if (abs(radialSquared - radius * radius) > LUDUS_REFERENCE_STRAND_RADIAL_TOLERANCE * radius * radius)
        return false;
    StrandCandidate candidate = {distanceRay, sample.Parameter, false};
    if (StoreStrandCandidate(projected, span, ray, sample.Curve, candidate, inoutHit) == false)
        return false;
    inoutHasHit = true;
    return true;
}

bool IntersectStrandLeaf(in ProjectedStrandSpan projected,
                         in ReferenceStrandSpan span,
                         in ReferenceStrandRay ray,
                         in StrandParameterInterval interval,
                         inout ReferenceStrandHit inoutHit,
                         inout bool inoutHasHit)
{
    if (projected.MaximumSpeedView.z > 0)
    {
        StrandSideSample lower = EvaluateStrandSideEquation(projected, span, interval.Parameter.x);
        StrandSideSample upper = EvaluateStrandSideEquation(projected, span, interval.Parameter.y);
        if ((lower.Equation < 0) != (upper.Equation < 0))
        {
            StrandSideSample root = RefineStrandSideBracket(projected, span, lower, upper);
            return RecoverStrandSideBracket(projected, span, ray, interval, root, inoutHit, inoutHasHit);
        }
    }
    const uint LAST_NODE = 2;
    for (uint node = 0; node <= LAST_NODE; ++node)
    {
        float parameter = node == 0           ? interval.Parameter.x
                          : node == LAST_NODE ? interval.Parameter.y
                                              : (interval.Parameter.x + interval.Parameter.y) * 0.5;
        StrandCurveSample sample = EvaluateStrandCurve(projected, parameter);
        float radius = ComputeStrandRadius(span, parameter);
        float separation = radius * radius - dot(sample.PositionView.xy, sample.PositionView.xy);
        if (separation < -STRAND_ROUNDING * radius * radius)
            continue;
        float chord = sqrt(max(0, separation));
        float speed = length(sample.SpeedView);
        if (speed == 0)
            return false;
        for (int sign = -1; sign <= 1; sign += 2)
        {
            uint sideFlag = sign < 0 ? LUDUS_REFERENCE_STRAND_FRONT_HALF : LUDUS_REFERENCE_STRAND_BACK_HALF;
            float3 radialRay = float3(-sample.PositionView.xy, float(sign) * chord);
            float distanceRay = sample.PositionView.z + radialRay.z;
            float distanceWorld = projected.AnchorDistanceWorld + distanceRay;
            if ((interval.Halves & sideFlag) == 0 || distanceWorld < ray.MinimumDistanceWorld ||
                distanceWorld > inoutHit.DistanceWorld ||
                abs(dot(radialRay, sample.SpeedView)) > LUDUS_REFERENCE_STRAND_PLANE_TOLERANCE * radius * speed)
                continue;
            StrandCandidate candidate = {distanceRay, parameter, false};
            if (StoreStrandCandidate(projected, span, ray, sample, candidate, inoutHit) == false)
                return false;
            inoutHasHit = true;
        }
    }
    return true;
}

bool HasStrandAxialContinuum(in ProjectedStrandSpan projected, in ReferenceStrandSpan span, in ReferenceStrandRay ray)
{
    if (projected.MaximumSpeedView.x != 0 || projected.MaximumSpeedView.y != 0 || projected.RadiusRateWorld != 0)
        return false;
    float3 firstView = projected.ControlView[0];
    float radius = span.StartRadiusWorld;
    if (firstView.x * firstView.x + firstView.y * firstView.y != radius * radius)
        return false;
    float lower = firstView.z;
    float upper = firstView.z;
    for (uint i = 1; i <= STRAND_CUBIC_DEGREE; ++i)
    {
        lower = min(lower, projected.ControlView[i].z);
        upper = max(upper, projected.ControlView[i].z);
    }
    return projected.AnchorDistanceWorld + upper >= ray.MinimumDistanceWorld &&
           projected.AnchorDistanceWorld + lower <= ray.MaximumDistanceWorld;
}

ReferenceStrandIntersection
IntersectReferenceStrand(in ReferenceStrandSpan span, in ReferenceStrandRay ray, out ReferenceStrandHit outHit)
{
    ProjectedStrandSpan projected = ProjectReferenceStrand(span, ray);
    outHit = (ReferenceStrandHit)0;
    if (HasStrandAxialContinuum(projected, span, ray) == true)
        return ReferenceStrandIntersection::Unresolved;
    ReferenceStrandHit hit = (ReferenceStrandHit)0;
    hit.DistanceWorld = ray.MaximumDistanceWorld;
    bool hasHit = false;
    if (IntersectStrandCaps(projected, span, ray, hit, hasHit) == false)
        return ReferenceStrandIntersection::Unresolved;
    StrandParameterInterval stack[STRAND_MAXIMUM_STACK];
    stack[0] = {float2(0, 1), 0, STRAND_BOTH_HALVES};
    uint pending = 1;
    uint visited = 0;
    while (pending != 0)
    {
        if (++visited > LUDUS_REFERENCE_STRAND_MAXIMUM_NODES)
            return ReferenceStrandIntersection::Unresolved;
        StrandParameterInterval interval = stack[--pending];
        float midpoint = (interval.Parameter.x + interval.Parameter.y) * 0.5;
        float halfWidth = midpoint - interval.Parameter.x;
        StrandCurveSample middle = EvaluateStrandCurve(projected, midpoint);
        float2 radii =
            EncloseStrandValue(ComputeStrandRadius(span, midpoint), abs(projected.RadiusRateWorld) * halfWidth);
        float2 distances = EncloseStrandInterval(ray.MinimumDistanceWorld - projected.AnchorDistanceWorld,
                                                 hit.DistanceWorld - projected.AnchorDistanceWorld);
        interval.Halves = GetPossibleStrandHalves(projected, middle, radii, distances, halfWidth, interval.Halves);
        if (interval.Halves == 0)
            continue;
        if (interval.Depth == LUDUS_REFERENCE_STRAND_MAXIMUM_DEPTH)
        {
            if (IntersectStrandLeaf(projected, span, ray, interval, hit, hasHit) == false)
                return ReferenceStrandIntersection::Unresolved;
            continue;
        }
        stack[pending++] = {float2(midpoint, interval.Parameter.y), interval.Depth + 1, interval.Halves};
        stack[pending++] = {float2(interval.Parameter.x, midpoint), interval.Depth + 1, interval.Halves};
    }
    if (hasHit == false)
        return ReferenceStrandIntersection::Miss;
    outHit = hit;
    return ReferenceStrandIntersection::Hit;
}
