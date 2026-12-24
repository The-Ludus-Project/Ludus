// Generated from reference_strand_intersection.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Device mirror of reference_strand_intersection.cpp. The two half-chords
// satisfy the side boundary identically. Bounds reject them using the original
// disc plane equation and the finite nearest-ray interval.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "orthonormal_basis.slang"
#include "reference_strand_layout.h"
StrandCandidate LudusReferenceStrandIntersectionInit0(float luslParameter0, float luslParameter1, bool luslParameter2)
{
    StrandCandidate value;
    value.DistanceView = luslParameter0;
    value.Parameter = luslParameter1;
    value.IsCap = luslParameter2;
    return value;
}
StrandCurveSample LudusReferenceStrandIntersectionZero1()
{
    StrandCurveSample value;
    value.PositionView = float3(0.0f);
    value.SpeedView = float3(0.0f);
    value.AccelerationView = float3(0.0f);
    return value;
}
StrandSideSample LudusReferenceStrandIntersectionInit2(StrandCurveSample luslParameter0, float luslParameter1, float luslParameter2)
{
    StrandSideSample value;
    value.Curve = luslParameter0;
    value.Parameter = luslParameter1;
    value.Equation = luslParameter2;
    return value;
}
void LudusReferenceStrandIntersectionWrap3(inout int target, int value)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + asuint(value));
        return;
    default:
        target = target + value;
        return;
    }
}
ReferenceStrandHit LudusReferenceStrandIntersectionZero4()
{
    ReferenceStrandHit value;
    value.TangentWorld = float3(0.0f);
    value.NormalWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.Parameter = 0.0f;
    value.SignedOffset = 0.0f;
    value.Strand = 0u;
    value.Primitive = 0u;
    value.IsCap = false;
    return value;
}
StrandParameterInterval LudusReferenceStrandIntersectionInit5(float2 luslParameter0, uint luslParameter1, uint luslParameter2)
{
    StrandParameterInterval value;
    value.Parameter = luslParameter0;
    value.Depth = luslParameter1;
    value.Halves = luslParameter2;
    return value;
}
#line 16 "reference_strand_intersection.lusl"
static const uint STRAND_CONTROL_COUNT = 4u;
struct ReferenceStrandSpan
{
    float3 ControlWorld[4];
    float StartRadiusWorld;
    float EndRadiusWorld;
    uint Strand;
    uint Caps;
};
#line 26 "reference_strand_intersection.lusl"
struct ReferenceStrandRay
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinimumDistanceWorld;
    float MaximumDistanceWorld;
};
#line 34 "reference_strand_intersection.lusl"
enum class ReferenceStrandIntersection : uint
{
    Miss = 0u,
    Hit = 1u,
    Unresolved = 2u,
};
#line 41 "reference_strand_intersection.lusl"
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
#line 53 "reference_strand_intersection.lusl"
struct StrandParameterInterval
{
    float2 Parameter;
    uint Depth;
    uint Halves;
};
#line 60 "reference_strand_intersection.lusl"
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
#line 72 "reference_strand_intersection.lusl"
struct StrandCurveSample
{
    float3 PositionView;
    float3 SpeedView;
    float3 AccelerationView;
};
#line 79 "reference_strand_intersection.lusl"
static const uint STRAND_CUBIC_DEGREE = 3u;
static const uint STRAND_BOTH_HALVES = 3u;
static const float STRAND_ROUNDING = 0.000001f;
static const uint STRAND_MAXIMUM_STACK = 20u;
#line 84 "reference_strand_intersection.lusl"
float ComputeStrandFloatDown(float value)
{
    uint NEGATIVE_MINIMUM_SUBNORMAL = 2147483649u;
    uint bits = asuint(value);
    return (value > 0.0f) ? asfloat(bits - 1u) : ((value < 0.0f) ? asfloat(bits + 1u) : asfloat(NEGATIVE_MINIMUM_SUBNORMAL));
}
#line 91 "reference_strand_intersection.lusl"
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
    return EncloseStrandInterval(min(min(products.x, products.y), min(products.z, products.w)), max(max(products.x, products.y), max(products.z, products.w)));
}
#line 113 "reference_strand_intersection.lusl"
bool ContainsStrandZero(float2 value)
{
    return (value.x <= 0.0f) && (value.y >= 0.0f);
}
float2 SquareStrandInterval(float2 value)
{
    float2 products = value * value;
    return EncloseStrandInterval((ContainsStrandZero(value) == true) ? 0.0f : min(products.x, products.y), max(products.x, products.y));
}
#line 123 "reference_strand_intersection.lusl"
bool OverlapsStrandInterval(float2 first, float2 second)
{
    return (first.y >= second.x) && (second.y >= first.x);
}
#line 128 "reference_strand_intersection.lusl"
ProjectedStrandSpan ProjectReferenceStrand(ReferenceStrandSpan span, ReferenceStrandRay ray)
{
    ProjectedStrandSpan projected;
    MakeOrthonormalBasis(ray.DirectionWorld, projected.BasisFirstWorld, projected.BasisSecondWorld);
    float3 anchorWorld = span.ControlWorld[0u];
    projected.AnchorDistanceWorld = dot(anchorWorld - ray.OriginWorld, ray.DirectionWorld);
    projected.RadiusRateWorld = span.EndRadiusWorld - span.StartRadiusWorld;
    projected.PositionErrorView = float3(0.0f);
    for (uint i = 0u; i <= STRAND_CUBIC_DEGREE; i++)
    {
        float3 coordinateWorld = span.ControlWorld[i];
        float3 relativeWorld = coordinateWorld - ray.OriginWorld;
        float3 controlRay = float3(dot(relativeWorld, projected.BasisFirstWorld), dot(relativeWorld, projected.BasisSecondWorld), dot(coordinateWorld - anchorWorld, ray.DirectionWorld));
#line 143 "reference_strand_intersection.lusl"
        projected.ControlView[i] = controlRay;
        projected.PositionErrorView = max(projected.PositionErrorView, abs(controlRay));
    }
    float3 previousSpeedView = float3(0.0f);
    projected.MaximumSpeedView = float3(0.0f);
    projected.MaximumAccelerationView = float3(0.0f);
    for (uint i = 0u; i < STRAND_CUBIC_DEGREE; i++)
    {
        float3 speedRay = float(STRAND_CUBIC_DEGREE) * (projected.ControlView[i + 1u] - projected.ControlView[i]);
        projected.MaximumSpeedView = max(projected.MaximumSpeedView, abs(speedRay));
        if (i != 0u)
        {
#line 154 "reference_strand_intersection.lusl"
            projected.MaximumAccelerationView = max(projected.MaximumAccelerationView, abs(2.0f * (speedRay - previousSpeedView)));
        }
        previousSpeedView = speedRay;
    }
    projected.PositionErrorView *= STRAND_ROUNDING;
    return projected;
}
#line 162 "reference_strand_intersection.lusl"
StrandCurveSample EvaluateStrandCurve(ProjectedStrandSpan projected, float parameter)
{
#line 166 "reference_strand_intersection.lusl"
    float complement = 1.0f - parameter;
    float3 firstRay = (complement * projected.ControlView[0u]) + (parameter * projected.ControlView[1u]);
    float3 secondRay = (complement * projected.ControlView[1u]) + (parameter * projected.ControlView[2u]);
    float3 thirdRay = (complement * projected.ControlView[2u]) + (parameter * projected.ControlView[STRAND_CUBIC_DEGREE]);
    float3 leftRay = (complement * firstRay) + (parameter * secondRay);
    float3 rightRay = (complement * secondRay) + (parameter * thirdRay);
    float3 firstEdgeRay = projected.ControlView[1u] - projected.ControlView[0u];
    float3 secondEdgeRay = projected.ControlView[2u] - projected.ControlView[1u];
    float3 thirdEdgeRay = projected.ControlView[STRAND_CUBIC_DEGREE] - projected.ControlView[2u];
    float3 leftEdgeRay = (complement * firstEdgeRay) + (parameter * secondEdgeRay);
    float3 rightEdgeRay = (complement * secondEdgeRay) + (parameter * thirdEdgeRay);
    StrandCurveSample sample;
    sample.PositionView = (complement * leftRay) + (parameter * rightRay);
    sample.SpeedView = float(STRAND_CUBIC_DEGREE) * ((complement * leftEdgeRay) + (parameter * rightEdgeRay));
    sample.AccelerationView = (2.0f * float(STRAND_CUBIC_DEGREE)) * ((complement * (secondEdgeRay - firstEdgeRay)) + (parameter * (thirdEdgeRay - secondEdgeRay)));
#line 182 "reference_strand_intersection.lusl"
    return sample;
}
#line 185 "reference_strand_intersection.lusl"
float ComputeStrandRadius(ReferenceStrandSpan span, float parameter)
{
    return ((1.0f - parameter) * span.StartRadiusWorld) + (parameter * span.EndRadiusWorld);
}
#line 190 "reference_strand_intersection.lusl"
uint GetPossibleStrandHalves(ProjectedStrandSpan projected, StrandCurveSample middle, float2 radiusWorld, float2 rayDistance, float halfWidth, uint halves)
{
#line 197 "reference_strand_intersection.lusl"
    float3 velocityBoundRay = (abs(middle.SpeedView) + (projected.MaximumAccelerationView * (0.5f * halfWidth))) + (projected.MaximumSpeedView * STRAND_ROUNDING);
#line 199 "reference_strand_intersection.lusl"
    float3 positionErrorRay = (velocityBoundRay * halfWidth) + projected.PositionErrorView;
    float2 x = EncloseStrandValue(middle.PositionView.x, positionErrorRay.x);
    float2 y = EncloseStrandValue(middle.PositionView.y, positionErrorRay.y);
    float2 z = EncloseStrandValue(middle.PositionView.z, positionErrorRay.z);
    float2 separation = SubtractStrandIntervals(SquareStrandInterval(radiusWorld), AddStrandIntervals(SquareStrandInterval(x), SquareStrandInterval(y)));
#line 205 "reference_strand_intersection.lusl"
    if (separation.y < 0.0f)
    {
#line 206 "reference_strand_intersection.lusl"
        return 0u;
    }
#line 207 "reference_strand_intersection.lusl"
    float2 chord = EncloseStrandInterval(sqrt(max(0.0f, separation.x)), sqrt(separation.y));
    float3 speedErrorRay = (projected.MaximumAccelerationView * halfWidth) + (projected.MaximumSpeedView * STRAND_ROUNDING);
    float2 xSpeed = EncloseStrandValue(middle.SpeedView.x, speedErrorRay.x);
    float2 ySpeed = EncloseStrandValue(middle.SpeedView.y, speedErrorRay.y);
    float2 zSpeed = EncloseStrandValue(middle.SpeedView.z, speedErrorRay.z);
    float2 transverse = AddStrandIntervals(MultiplyStrandIntervals(x, xSpeed), MultiplyStrandIntervals(y, ySpeed));
    float2 axial = MultiplyStrandIntervals(chord, zSpeed);
    uint possible = 0u;
    if ((((halves & 1u) != 0u) && (OverlapsStrandInterval(SubtractStrandIntervals(z, chord), rayDistance) == true)) && (ContainsStrandZero(AddStrandIntervals(transverse, axial)) == true))
    {
#line 218 "reference_strand_intersection.lusl"
        possible |= 1u;
    }
#line 219 "reference_strand_intersection.lusl"
    if ((((halves & 2u) != 0u) && (OverlapsStrandInterval(AddStrandIntervals(z, chord), rayDistance) == true)) && (ContainsStrandZero(SubtractStrandIntervals(transverse, axial)) == true))
    {
#line 222 "reference_strand_intersection.lusl"
        possible |= 2u;
    }
#line 223 "reference_strand_intersection.lusl"
    return possible;
}
#line 226 "reference_strand_intersection.lusl"
float3 ReconstructStrandWorld(ProjectedStrandSpan projected, float3 directionWorld, float3 vectorRay)
{
    return ((projected.BasisFirstWorld * vectorRay.x) + (projected.BasisSecondWorld * vectorRay.y)) + (directionWorld * vectorRay.z);
}
#line 232 "reference_strand_intersection.lusl"
struct StrandCandidate
{
    float DistanceView;
    float Parameter;
    bool IsCap;
};
#line 239 "reference_strand_intersection.lusl"
bool StoreStrandCandidate(ProjectedStrandSpan projected, ReferenceStrandSpan span, ReferenceStrandRay ray, StrandCurveSample sample, StrandCandidate candidate, inout ReferenceStrandHit inoutHit)
{
#line 246 "reference_strand_intersection.lusl"
    float distanceWorld = projected.AnchorDistanceWorld + candidate.DistanceView;
    if (((distanceWorld < ray.MinimumDistanceWorld) || (distanceWorld > inoutHit.DistanceWorld)) || (((distanceWorld == inoutHit.DistanceWorld) && (inoutHit.IsCap == true)) && (candidate.IsCap == false)))
    {
        return true;
    }
#line 250 "reference_strand_intersection.lusl"
    float speed = length(sample.SpeedView);
    if (speed == 0.0f)
    {
#line 252 "reference_strand_intersection.lusl"
        return false;
    }
#line 253 "reference_strand_intersection.lusl"
    float3 tangentRay = sample.SpeedView / speed;
    float3 radialRay = float3(-sample.PositionView.xy, candidate.DistanceView - sample.PositionView.z);
    float3 normalRay;
    float signedOffset = 0.0f;
    if (candidate.IsCap == true)
    {
#line 258 "reference_strand_intersection.lusl"
        normalRay = (candidate.Parameter == 0.0f) ? (-tangentRay) : tangentRay;
    }
    else
    {
#line 261 "reference_strand_intersection.lusl"
        float radius = ComputeStrandRadius(span, candidate.Parameter);
        float3 radialNormalRay = radialRay / radius;
        float axialRate = speed - ((radius * dot(sample.AccelerationView, radialNormalRay)) / speed);
        if (axialRate <= 0.0f)
        {
#line 265 "reference_strand_intersection.lusl"
            return false;
        }
#line 266 "reference_strand_intersection.lusl"
        normalRay = normalize(radialNormalRay - (tangentRay * (projected.RadiusRateWorld / axialRate)));
        float projectedLength = length(tangentRay.xy);
        if (projectedLength > 0.0f)
        {
            float offset = ((radialNormalRay.x * tangentRay.y) - (radialNormalRay.y * tangentRay.x)) / projectedLength;
            signedOffset = clamp(offset, (-1.0f), 1.0f);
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
#line 284 "reference_strand_intersection.lusl"
bool IntersectStrandCaps(ProjectedStrandSpan projected, ReferenceStrandSpan span, ReferenceStrandRay ray, inout ReferenceStrandHit inoutHit, inout bool inoutHasHit)
{
#line 290 "reference_strand_intersection.lusl"
    for (uint end = 0u; end <= 1u; end++)
    {
        uint cap = (end == 0u) ? 1u : 2u;
        if ((span.Caps & cap) == 0u)
        {
#line 294 "reference_strand_intersection.lusl"
            continue;
        }
#line 295 "reference_strand_intersection.lusl"
        float parameter = float(end);
        StrandCurveSample sample = EvaluateStrandCurve(projected, parameter);
        if (sample.SpeedView.z == 0.0f)
        {
#line 298 "reference_strand_intersection.lusl"
            continue;
        }
#line 299 "reference_strand_intersection.lusl"
        float height = dot(sample.PositionView.xy, sample.SpeedView.xy) / sample.SpeedView.z;
        float3 radialRay = float3(-sample.PositionView.xy, height);
        float radius = ComputeStrandRadius(span, parameter);
        float distanceRay = sample.PositionView.z + height;
        float distanceWorld = projected.AnchorDistanceWorld + distanceRay;
        if (((distanceWorld < ray.MinimumDistanceWorld) || (distanceWorld > inoutHit.DistanceWorld)) || (dot(radialRay, radialRay) > (radius * radius)))
        {
            continue;
        }
#line 307 "reference_strand_intersection.lusl"
        StrandCandidate candidate = LudusReferenceStrandIntersectionInit0(distanceRay, parameter, true);
        if (StoreStrandCandidate(projected, span, ray, sample, candidate, inoutHit) == false)
        {
#line 309 "reference_strand_intersection.lusl"
            return false;
        }
#line 310 "reference_strand_intersection.lusl"
        inoutHasHit = true;
    }
    return true;
}
#line 315 "reference_strand_intersection.lusl"
struct StrandSideSample
{
    StrandCurveSample Curve;
    float Parameter;
    float Equation;
};
#line 322 "reference_strand_intersection.lusl"
StrandSideSample EvaluateStrandSideEquation(ProjectedStrandSpan projected, ReferenceStrandSpan span, float parameter)
{
#line 325 "reference_strand_intersection.lusl"
    StrandCurveSample curve = EvaluateStrandCurve(projected, parameter);
    float radius = ComputeStrandRadius(span, parameter);
    float separation = ((radius * radius) - (curve.PositionView.x * curve.PositionView.x)) - (curve.PositionView.y * curve.PositionView.y);
#line 329 "reference_strand_intersection.lusl"
    float transverse = (curve.PositionView.x * curve.SpeedView.x) + (curve.PositionView.y * curve.SpeedView.y);
    float axisSpeed = curve.SpeedView.z;
    StrandSideSample sample = LudusReferenceStrandIntersectionInit2(curve, parameter, (transverse * transverse) - ((separation * axisSpeed) * axisSpeed));
    return sample;
}
#line 335 "reference_strand_intersection.lusl"
StrandSideSample RefineStrandSideBracket(ProjectedStrandSpan projected, ReferenceStrandSpan span, StrandSideSample lower, StrandSideSample upper)
{
#line 340 "reference_strand_intersection.lusl"
    for (uint i = 0u; i < 10u; i++)
    {
        float parameter = (lower.Parameter + upper.Parameter) * 0.5f;
        if ((parameter == lower.Parameter) || (parameter == upper.Parameter))
        {
#line 344 "reference_strand_intersection.lusl"
            break;
        }
#line 345 "reference_strand_intersection.lusl"
        StrandSideSample middle = EvaluateStrandSideEquation(projected, span, parameter);
        if ((middle.Equation < 0.0f) == (lower.Equation < 0.0f))
        {
#line 347 "reference_strand_intersection.lusl"
            lower = middle;
        }
        else
        {
#line 349 "reference_strand_intersection.lusl"
            upper = middle;
        }
    }
#line 351 "reference_strand_intersection.lusl"
    return (abs(lower.Equation) <= abs(upper.Equation)) ? lower : upper;
}
#line 354 "reference_strand_intersection.lusl"
bool RecoverStrandSideBracket(ProjectedStrandSpan projected, ReferenceStrandSpan span, ReferenceStrandRay ray, StrandParameterInterval interval, StrandSideSample sample, inout ReferenceStrandHit inoutHit, inout bool inoutHasHit)
{
#line 362 "reference_strand_intersection.lusl"
    float3 positionRay = sample.Curve.PositionView;
    float3 speedRay = sample.Curve.SpeedView;
    if (speedRay.z == 0.0f)
    {
#line 365 "reference_strand_intersection.lusl"
        return true;
    }
#line 366 "reference_strand_intersection.lusl"
    float height = ((positionRay.x * speedRay.x) + (positionRay.y * speedRay.y)) / speedRay.z;
    uint side = (height < 0.0f) ? 1u : 2u;
    float distanceRay = positionRay.z + height;
    float distanceWorld = distanceRay + projected.AnchorDistanceWorld;
    if ((((side & interval.Halves) == 0u) || (distanceWorld < ray.MinimumDistanceWorld)) || (distanceWorld > inoutHit.DistanceWorld))
    {
        return true;
    }
#line 373 "reference_strand_intersection.lusl"
    float radius = ComputeStrandRadius(span, sample.Parameter);
    float radialSquared = ((positionRay.x * positionRay.x) + (positionRay.y * positionRay.y)) + (height * height);
    if (abs(radialSquared - (radius * radius)) > ((0.004f * radius) * radius))
    {
#line 376 "reference_strand_intersection.lusl"
        return false;
    }
#line 377 "reference_strand_intersection.lusl"
    StrandCandidate candidate = LudusReferenceStrandIntersectionInit0(distanceRay, sample.Parameter, false);
    if (StoreStrandCandidate(projected, span, ray, sample.Curve, candidate, inoutHit) == false)
    {
#line 379 "reference_strand_intersection.lusl"
        return false;
    }
#line 380 "reference_strand_intersection.lusl"
    inoutHasHit = true;
    return true;
}
#line 384 "reference_strand_intersection.lusl"
bool IntersectStrandLeaf(ProjectedStrandSpan projected, ReferenceStrandSpan span, ReferenceStrandRay ray, StrandParameterInterval interval, inout ReferenceStrandHit inoutHit, inout bool inoutHasHit)
{
#line 391 "reference_strand_intersection.lusl"
    if (projected.MaximumSpeedView.z > 0.0f)
    {
        StrandSideSample lower = EvaluateStrandSideEquation(projected, span, interval.Parameter.x);
        StrandSideSample upper = EvaluateStrandSideEquation(projected, span, interval.Parameter.y);
        if ((lower.Equation < 0.0f) != (upper.Equation < 0.0f))
        {
            StrandSideSample root = RefineStrandSideBracket(projected, span, lower, upper);
            return RecoverStrandSideBracket(projected, span, ray, interval, root, inoutHit, inoutHasHit);
        }
    }
    uint LAST_NODE = 2u;
    for (uint node = 0u; node <= LAST_NODE; node++)
    {
        float parameter = (node == 0u) ? interval.Parameter.x : ((node == LAST_NODE) ? interval.Parameter.y : ((interval.Parameter.x + interval.Parameter.y) * 0.5f));
#line 407 "reference_strand_intersection.lusl"
        StrandCurveSample sample = EvaluateStrandCurve(projected, parameter);
        float radius = ComputeStrandRadius(span, parameter);
        float separation = (radius * radius) - dot(sample.PositionView.xy, sample.PositionView.xy);
        if (separation < (((-STRAND_ROUNDING) * radius) * radius))
        {
#line 411 "reference_strand_intersection.lusl"
            continue;
        }
#line 412 "reference_strand_intersection.lusl"
        float chord = sqrt(max(0.0f, separation));
        float speed = length(sample.SpeedView);
        if (speed == 0.0f)
        {
#line 415 "reference_strand_intersection.lusl"
            return false;
        }
#line 416 "reference_strand_intersection.lusl"
        for (int sign = (-1); sign <= 1; LudusReferenceStrandIntersectionWrap3(sign, 2))
        {
            uint sideFlag = (sign < 0) ? 1u : 2u;
            float3 radialRay = float3(-sample.PositionView.xy, float(sign) * chord);
            float distanceRay = sample.PositionView.z + radialRay.z;
            float distanceWorld = projected.AnchorDistanceWorld + distanceRay;
            if (((((interval.Halves & sideFlag) == 0u) || (distanceWorld < ray.MinimumDistanceWorld)) || (distanceWorld > inoutHit.DistanceWorld)) || (abs(dot(radialRay, sample.SpeedView)) > ((0.00012f * radius) * speed)))
            {
#line 425 "reference_strand_intersection.lusl"
                continue;
            }
#line 426 "reference_strand_intersection.lusl"
            StrandCandidate candidate = LudusReferenceStrandIntersectionInit0(distanceRay, parameter, false);
            if (StoreStrandCandidate(projected, span, ray, sample, candidate, inoutHit) == false)
            {
#line 428 "reference_strand_intersection.lusl"
                return false;
            }
#line 429 "reference_strand_intersection.lusl"
            inoutHasHit = true;
        }
    }
    return true;
}
#line 435 "reference_strand_intersection.lusl"
bool HasStrandAxialContinuum(ProjectedStrandSpan projected, ReferenceStrandSpan span, ReferenceStrandRay ray)
{
    if (((projected.MaximumSpeedView.x != 0.0f) || (projected.MaximumSpeedView.y != 0.0f)) || (projected.RadiusRateWorld != 0.0f))
    {
#line 438 "reference_strand_intersection.lusl"
        return false;
    }
#line 439 "reference_strand_intersection.lusl"
    float3 firstView = projected.ControlView[0u];
    float radius = span.StartRadiusWorld;
    if (((firstView.x * firstView.x) + (firstView.y * firstView.y)) != (radius * radius))
    {
#line 442 "reference_strand_intersection.lusl"
        return false;
    }
#line 443 "reference_strand_intersection.lusl"
    float lower = firstView.z;
    float upper = firstView.z;
    for (uint i = 1u; i <= STRAND_CUBIC_DEGREE; i++)
    {
        lower = min(lower, projected.ControlView[i].z);
        upper = max(upper, projected.ControlView[i].z);
    }
    return ((projected.AnchorDistanceWorld + upper) >= ray.MinimumDistanceWorld) && ((projected.AnchorDistanceWorld + lower) <= ray.MaximumDistanceWorld);
}
#line 454 "reference_strand_intersection.lusl"
ReferenceStrandIntersection IntersectReferenceStrand(ReferenceStrandSpan span, ReferenceStrandRay ray, out ReferenceStrandHit outHit)
{
#line 457 "reference_strand_intersection.lusl"
    ProjectedStrandSpan projected = ProjectReferenceStrand(span, ray);
    outHit = LudusReferenceStrandIntersectionZero4();
    if (HasStrandAxialContinuum(projected, span, ray) == true)
    {
#line 460 "reference_strand_intersection.lusl"
        return ReferenceStrandIntersection::Unresolved;
    }
#line 461 "reference_strand_intersection.lusl"
    ReferenceStrandHit nearestHit = LudusReferenceStrandIntersectionZero4();
    nearestHit.DistanceWorld = ray.MaximumDistanceWorld;
    bool hasHit = false;
    if (IntersectStrandCaps(projected, span, ray, nearestHit, hasHit) == false)
    {
#line 465 "reference_strand_intersection.lusl"
        return ReferenceStrandIntersection::Unresolved;
    }
#line 466 "reference_strand_intersection.lusl"
    StrandParameterInterval stack[20];
    stack[0u] = LudusReferenceStrandIntersectionInit5(float2(0.0f, 1.0f), 0u, STRAND_BOTH_HALVES);
    uint pending = 1u;
    uint visited = 0u;
    while (pending != 0u)
    {
        visited++;
        if (visited > 1536u)
        {
#line 474 "reference_strand_intersection.lusl"
            return ReferenceStrandIntersection::Unresolved;
        }
#line 475 "reference_strand_intersection.lusl"
        pending--;
        StrandParameterInterval interval = stack[pending];
        float midpoint = (interval.Parameter.x + interval.Parameter.y) * 0.5f;
        float halfWidth = midpoint - interval.Parameter.x;
        StrandCurveSample middle = EvaluateStrandCurve(projected, midpoint);
        float2 radii = EncloseStrandValue(ComputeStrandRadius(span, midpoint), abs(projected.RadiusRateWorld) * halfWidth);
#line 482 "reference_strand_intersection.lusl"
        float2 distances = EncloseStrandInterval(ray.MinimumDistanceWorld - projected.AnchorDistanceWorld, nearestHit.DistanceWorld - projected.AnchorDistanceWorld);
#line 484 "reference_strand_intersection.lusl"
        interval.Halves = GetPossibleStrandHalves(projected, middle, radii, distances, halfWidth, interval.Halves);
        if (interval.Halves == 0u)
        {
#line 486 "reference_strand_intersection.lusl"
            continue;
        }
#line 487 "reference_strand_intersection.lusl"
        if (interval.Depth == 19u)
        {
            if (IntersectStrandLeaf(projected, span, ray, interval, nearestHit, hasHit) == false)
            {
#line 490 "reference_strand_intersection.lusl"
                return ReferenceStrandIntersection::Unresolved;
            }
#line 491 "reference_strand_intersection.lusl"
            continue;
        }
        stack[pending] = LudusReferenceStrandIntersectionInit5(float2(midpoint, interval.Parameter.y), interval.Depth + 1u, interval.Halves);
        pending++;
        stack[pending] = LudusReferenceStrandIntersectionInit5(float2(interval.Parameter.x, midpoint), interval.Depth + 1u, interval.Halves);
        pending++;
    }
    if (hasHit == false)
    {
#line 499 "reference_strand_intersection.lusl"
        return ReferenceStrandIntersection::Miss;
    }
#line 500 "reference_strand_intersection.lusl"
    outHit = nearestHit;
    return ReferenceStrandIntersection::Hit;
}
// clang-format on
