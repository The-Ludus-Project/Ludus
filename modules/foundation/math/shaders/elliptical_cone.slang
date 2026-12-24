// Generated from elliptical_cone.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU counterpart of elliptical_cone.cpp, independently executing the same vertex/edge/plane extrema.
// Thanks to Emre, Kanak and Steinberg, "High-Performance Elliptical Cone Tracing", CGF 44(7), e70230,
// 2025, Section 3, https://doi.org/10.1111/cgf.70230 . See the C++ owner for the derivation and contract.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "projected_solid_angle.slang"
ConeTriangleIntersection LudusEllipticalConeZero0()
{
    ConeTriangleIntersection value;
    value.IsHit = false;
    value.NearWorld = 0.0f;
    value.FarWorld = 0.0f;
    value.NearBarycentric = float3(0.0f);
    value.FarBarycentric = float3(0.0f);
    return value;
}
#line 12 "elliptical_cone.lusl"
static const float CONE_FRAME_SQUARED_LENGTH_TOLERANCE = 0.000001f;
static const float CONE_FRAME_ORTHOGONALITY_TOLERANCE = 0.000001f;
static const float CONE_DIAGONAL_COMPONENT = 0.7071067811865475244f;
static const float CONE_AXIAL_ROUNDOFF_SCALE = 0.00000095367431640625f;
static const uint CONE_SIDE_COUNT = 8u;
#line 18 "elliptical_cone.lusl"
struct EllipticalCone
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float3 AxisXWorld;
    float RadiusWorld;
    float Slope;
    float MinorToMajor;
    float NearWorld;
    float FarWorld;
};
struct ConeTriangle
{
    float3 FirstWorld;
    float3 SecondWorld;
    float3 ThirdWorld;
};
struct ConeTriangleIntersection
{
    bool IsHit;
    float NearWorld;
    float FarWorld;
    float3 NearBarycentric;
    float3 FarBarycentric;
};
#line 44 "elliptical_cone.lusl"
bool IsValidEllipticalCone(EllipticalCone cone)
{
    return (((((((((((((((((IsFiniteBits(cone.OriginWorld) == true) && (IsFiniteBits(cone.DirectionWorld) == true)) && (IsFiniteBits(cone.AxisXWorld) == true)) && (IsFiniteBits(cone.RadiusWorld) == true)) && (cone.RadiusWorld >= 0.0f)) && (IsFiniteBits(cone.Slope) == true)) && (cone.Slope >= 0.0f)) && (IsFiniteBits(cone.MinorToMajor) == true)) && (cone.MinorToMajor > 0.0f)) && (cone.MinorToMajor <= 1.0f)) && (IsFiniteBits(cone.NearWorld) == true)) && (cone.NearWorld >= 0.0f)) && (IsFiniteBits(cone.FarWorld) == true)) && (cone.FarWorld >= cone.NearWorld)) && (IsFiniteBits(cone.RadiusWorld + (cone.Slope * cone.FarWorld)) == true)) && (abs(dot(cone.DirectionWorld, cone.DirectionWorld) - 1.0f) <= CONE_FRAME_SQUARED_LENGTH_TOLERANCE)) && (abs(dot(cone.AxisXWorld, cone.AxisXWorld) - 1.0f) <= CONE_FRAME_SQUARED_LENGTH_TOLERANCE)) && (abs(dot(cone.AxisXWorld, cone.DirectionWorld)) <= CONE_FRAME_ORTHOGONALITY_TOLERANCE);
}
#line 56 "elliptical_cone.lusl"
float3 TransformToEllipticalCone(EllipticalCone cone, float3 pointWorld)
{
    float3 offsetWorld = pointWorld - cone.OriginWorld;
    return float3(dot(offsetWorld, cone.AxisXWorld), dot(offsetWorld, cross(cone.DirectionWorld, cone.AxisXWorld)) / cone.MinorToMajor, dot(offsetWorld, cone.DirectionWorld));
}
#line 63 "elliptical_cone.lusl"
float ComputeConeMaximumComponent(float3 value)
{
    return max(abs(value.x), max(abs(value.y), abs(value.z)));
}
bool ClipConeLowerBound(float coefficient, float value, inout float inoutNear, inout float inoutFar)
{
    if (coefficient > 0.0f)
    {
#line 70 "elliptical_cone.lusl"
        inoutNear = max(inoutNear, value / coefficient);
    }
    else
    {
#line 71 "elliptical_cone.lusl"
        if (coefficient < 0.0f)
        {
#line 72 "elliptical_cone.lusl"
            inoutFar = min(inoutFar, value / coefficient);
        }
        else
        {
#line 73 "elliptical_cone.lusl"
            if (value > 0.0f)
            {
#line 74 "elliptical_cone.lusl"
                return false;
            }
        }
    }
#line 75 "elliptical_cone.lusl"
    return inoutNear <= inoutFar;
}
bool TryComputeConeBarycentric(float3 first, float3 second, float3 third, float3 point, out float3 outBarycentric)
{
    outBarycentric = float3(0.0f);
    float3 normal = ComputeStableCross(second - first, third - first);
    float denominator = dot(normal, normal);
    if ((denominator <= 0.0f) || (IsFiniteBits(denominator) == false))
    {
#line 83 "elliptical_cone.lusl"
        return false;
    }
#line 84 "elliptical_cone.lusl"
    float secondWeight = dot(ComputeStableCross(point - first, third - first), normal) / denominator;
    float thirdWeight = dot(ComputeStableCross(second - first, point - first), normal) / denominator;
    if (((((IsFiniteBits(secondWeight) == false) || (IsFiniteBits(thirdWeight) == false)) || (secondWeight < 0.0f)) || (thirdWeight < 0.0f)) || ((secondWeight + thirdWeight) > 1.0f))
    {
        return false;
    }
#line 89 "elliptical_cone.lusl"
    outBarycentric = float3((1.0f - secondWeight) - thirdWeight, secondWeight, thirdWeight);
    return true;
}
void AddConeCandidate(float distance, float3 barycentric, inout ConeTriangleIntersection inoutIntersection)
{
    if ((inoutIntersection.IsHit == false) || (distance < inoutIntersection.NearWorld))
    {
        inoutIntersection.NearWorld = distance;
        inoutIntersection.NearBarycentric = barycentric;
    }
    if ((inoutIntersection.IsHit == false) || (distance > inoutIntersection.FarWorld))
    {
        inoutIntersection.FarWorld = distance;
        inoutIntersection.FarBarycentric = barycentric;
    }
    inoutIntersection.IsHit = true;
}
void AddConeEdgeParameter(float parameter, float3 first, float3 delta, float3 firstBarycentric, float3 deltaBarycentric, inout ConeTriangleIntersection inoutIntersection)
{
#line 113 "elliptical_cone.lusl"
    AddConeCandidate(first.z + (parameter * delta.z), firstBarycentric + (deltaBarycentric * parameter), inoutIntersection);
}
bool IntersectConeEdge(EllipticalCone cone, float3 first, float3 second, float3 firstBarycentric, float3 secondBarycentric, inout ConeTriangleIntersection inoutIntersection)
{
#line 122 "elliptical_cone.lusl"
    float3 delta = second - first;
    float3 deltaBarycentric = secondBarycentric - firstBarycentric;
    float nearParameter = 0.0f;
    float farParameter = 1.0f;
    if ((ClipConeLowerBound(delta.z, cone.NearWorld - first.z, nearParameter, farParameter) == false) || (ClipConeLowerBound(-delta.z, first.z - cone.FarWorld, nearParameter, farParameter) == false))
    {
        return true;
    }
#line 129 "elliptical_cone.lusl"
    float radius = cone.RadiusWorld + (cone.Slope * first.z);
    float radiusDelta = cone.Slope * delta.z;
    float a = dot(delta.xy, delta.xy) - (radiusDelta * radiusDelta);
    float b = dot(first.xy, delta.xy) - (radius * radiusDelta);
    float c = dot(first.xy, first.xy) - (radius * radius);
    if (((IsFiniteBits(a) == false) || (IsFiniteBits(b) == false)) || (IsFiniteBits(c) == false))
    {
#line 135 "elliptical_cone.lusl"
        return false;
    }
#line 136 "elliptical_cone.lusl"
    float nearValue = (((a * nearParameter) + (2.0f * b)) * nearParameter) + c;
    float farValue = (((a * farParameter) + (2.0f * b)) * farParameter) + c;
    if (nearValue <= 0.0f)
    {
#line 139 "elliptical_cone.lusl"
        AddConeEdgeParameter(nearParameter, first, delta, firstBarycentric, deltaBarycentric, inoutIntersection);
    }
#line 140 "elliptical_cone.lusl"
    if (farValue <= 0.0f)
    {
#line 141 "elliptical_cone.lusl"
        AddConeEdgeParameter(farParameter, first, delta, firstBarycentric, deltaBarycentric, inoutIntersection);
    }
#line 142 "elliptical_cone.lusl"
    if (a == 0.0f)
    {
        if (b != 0.0f)
        {
            float root = (-c) / (2.0f * b);
            if ((root >= nearParameter) && (root <= farParameter))
            {
#line 148 "elliptical_cone.lusl"
                AddConeEdgeParameter(root, first, delta, firstBarycentric, deltaBarycentric, inoutIntersection);
            }
        }
#line 150 "elliptical_cone.lusl"
        return true;
    }
    float discriminant = ComputeDifferenceOfProducts(b, b, a, c);
    if (IsFiniteBits(discriminant) == false)
    {
#line 154 "elliptical_cone.lusl"
        return false;
    }
#line 155 "elliptical_cone.lusl"
    if (discriminant < 0.0f)
    {
#line 156 "elliptical_cone.lusl"
        return true;
    }
#line 157 "elliptical_cone.lusl"
    float rootDiscriminant = sqrt(discriminant);
    float q = (-b) - ((b < 0.0f) ? (-rootDiscriminant) : rootDiscriminant);
    float firstRoot = q / a;
    float secondRoot = (q == 0.0f) ? firstRoot : (c / q);
    if ((firstRoot >= nearParameter) && (firstRoot <= farParameter))
    {
#line 162 "elliptical_cone.lusl"
        AddConeEdgeParameter(firstRoot, first, delta, firstBarycentric, deltaBarycentric, inoutIntersection);
    }
#line 163 "elliptical_cone.lusl"
    if ((secondRoot >= nearParameter) && (secondRoot <= farParameter))
    {
#line 164 "elliptical_cone.lusl"
        AddConeEdgeParameter(secondRoot, first, delta, firstBarycentric, deltaBarycentric, inoutIntersection);
    }
#line 165 "elliptical_cone.lusl"
    return true;
}
#line 168 "elliptical_cone.lusl"
void AddConePlaneCandidate(float distance, float3 normal, float planeDistance, float3 first, float3 second, float3 third, inout ConeTriangleIntersection inoutIntersection)
{
#line 176 "elliptical_cone.lusl"
    float transverseSquared = dot(normal.xy, normal.xy);
    float3 point = float3(0.0f, 0.0f, distance);
    if (transverseSquared > 0.0f)
    {
#line 179 "elliptical_cone.lusl"
        point.xy = normal.xy * ((planeDistance - (normal.z * distance)) / transverseSquared);
    }
#line 180 "elliptical_cone.lusl"
    float3 barycentric;
    if (TryComputeConeBarycentric(first, second, third, point, barycentric) == true)
    {
#line 182 "elliptical_cone.lusl"
        AddConeCandidate(distance, barycentric, inoutIntersection);
    }
}
bool TryIntersectEllipticalConeTriangle(EllipticalCone cone, ConeTriangle triangle, inout ConeTriangleIntersection inoutIntersection)
{
#line 189 "elliptical_cone.lusl"
    if ((((IsValidEllipticalCone(cone) == false) || (IsFiniteBits(triangle.FirstWorld) == false)) || (IsFiniteBits(triangle.SecondWorld) == false)) || (IsFiniteBits(triangle.ThirdWorld) == false))
    {
        return false;
    }
#line 192 "elliptical_cone.lusl"
    float3 first = TransformToEllipticalCone(cone, triangle.FirstWorld);
    float3 second = TransformToEllipticalCone(cone, triangle.SecondWorld);
    float3 third = TransformToEllipticalCone(cone, triangle.ThirdWorld);
    if (((IsFiniteBits(first) == false) || (IsFiniteBits(second) == false)) || (IsFiniteBits(third) == false))
    {
#line 196 "elliptical_cone.lusl"
        return false;
    }
#line 197 "elliptical_cone.lusl"
    float scale = max(1.0f, max(cone.RadiusWorld + (cone.FarWorld * cone.Slope), max(ComputeConeMaximumComponent(first), max(ComputeConeMaximumComponent(second), ComputeConeMaximumComponent(third)))));
#line 201 "elliptical_cone.lusl"
    first /= scale;
    second /= scale;
    third /= scale;
    EllipticalCone normalized = cone;
    normalized.RadiusWorld /= scale;
    normalized.NearWorld /= scale;
    normalized.FarWorld /= scale;
    ConeTriangleIntersection candidateIntersection = LudusEllipticalConeZero0();
    float3 normal = ComputeStableCross(second - first, third - first);
    if (dot(normal, normal) > 0.0f)
    {
        float planeDistance = dot(normal, first);
        float transverse = length(normal.xy);
        if (IsFiniteBits(transverse * cone.Slope) == false)
        {
#line 215 "elliptical_cone.lusl"
            return false;
        }
#line 216 "elliptical_cone.lusl"
        float nearDistance = normalized.NearWorld;
        float farDistance = normalized.FarWorld;
        if ((ClipConeLowerBound(normal.z + (transverse * cone.Slope), planeDistance - (transverse * normalized.RadiusWorld), nearDistance, farDistance) == true) && (ClipConeLowerBound((-normal.z) + (transverse * cone.Slope), (-planeDistance) - (transverse * normalized.RadiusWorld), nearDistance, farDistance) == true))
        {
#line 227 "elliptical_cone.lusl"
            AddConePlaneCandidate(nearDistance, normal, planeDistance, first, second, third, candidateIntersection);
            AddConePlaneCandidate(farDistance, normal, planeDistance, first, second, third, candidateIntersection);
            if (((IntersectConeEdge(normalized, first, second, float3(1.0f, 0.0f, 0.0f), float3(0.0f, 1.0f, 0.0f), candidateIntersection) == false) || (IntersectConeEdge(normalized, second, third, float3(0.0f, 1.0f, 0.0f), float3(0.0f, 0.0f, 1.0f), candidateIntersection) == false)) || (IntersectConeEdge(normalized, third, first, float3(0.0f, 0.0f, 1.0f), float3(1.0f, 0.0f, 0.0f), candidateIntersection) == false))
            {
#line 232 "elliptical_cone.lusl"
                return false;
            }
        }
    }
#line 235 "elliptical_cone.lusl"
    candidateIntersection.NearWorld = (candidateIntersection.IsHit == true) ? clamp((candidateIntersection.NearWorld * scale) - (CONE_AXIAL_ROUNDOFF_SCALE * scale), cone.NearWorld, cone.FarWorld) : 0.0f;
#line 239 "elliptical_cone.lusl"
    candidateIntersection.FarWorld = (candidateIntersection.IsHit == true) ? clamp((candidateIntersection.FarWorld * scale) + (CONE_AXIAL_ROUNDOFF_SCALE * scale), candidateIntersection.NearWorld, cone.FarWorld) : 0.0f;
#line 244 "elliptical_cone.lusl"
    inoutIntersection = candidateIntersection;
    return true;
}
#line 248 "elliptical_cone.lusl"
bool TryTestEllipticalConeBounds(EllipticalCone cone, float3 minimumWorld, float3 maximumWorld, out bool outCanIntersect)
{
#line 253 "elliptical_cone.lusl"
    outCanIntersect = false;
    if (((IsValidEllipticalCone(cone) == false) || (IsFiniteBits(minimumWorld) == false)) || (IsFiniteBits(maximumWorld) == false))
    {
        return false;
    }
#line 257 "elliptical_cone.lusl"
    bool isCandidate = all(minimumWorld <= maximumWorld) == true;
    float3 centre = ((minimumWorld * 0.5f) + (maximumWorld * 0.5f)) - cone.OriginWorld;
    float3 halfExtent = (maximumWorld * 0.5f) - (minimumWorld * 0.5f);
    float3 axisYWorld = cross(cone.DirectionWorld, cone.AxisXWorld) / cone.MinorToMajor;
    float3 direction = cone.DirectionWorld;
    float centreDistance = dot(centre, direction);
    float halfDistance = dot(halfExtent, abs(direction));
    if (((centreDistance + halfDistance) < cone.NearWorld) || ((centreDistance - halfDistance) > cone.FarWorld))
    {
#line 265 "elliptical_cone.lusl"
        isCandidate = false;
    }
#line 266 "elliptical_cone.lusl"
    for (uint side = 0u; (isCandidate == true) && (side < CONE_SIDE_COUNT); side++)
    {
        float x = (side < 4u) ? (((side % 2u) == 0u) ? 1.0f : (-1.0f)) : (((side % 2u) == 0u) ? CONE_DIAGONAL_COMPONENT : (-CONE_DIAGONAL_COMPONENT));
#line 270 "elliptical_cone.lusl"
        float y = (side < 4u) ? 0.0f : ((side < 6u) ? CONE_DIAGONAL_COMPONENT : (-CONE_DIAGONAL_COMPONENT));
#line 273 "elliptical_cone.lusl"
        float3 sideNormal = (side < 2u) ? ((cone.AxisXWorld * x) - (direction * cone.Slope)) : ((side < 4u) ? ((axisYWorld * (((side % 2u) == 0u) ? 1.0f : (-1.0f))) - (direction * cone.Slope)) : (((cone.AxisXWorld * x) + (axisYWorld * y)) - (direction * cone.Slope)));
#line 277 "elliptical_cone.lusl"
        if ((dot(centre, sideNormal) - dot(halfExtent, abs(sideNormal))) > cone.RadiusWorld)
        {
#line 278 "elliptical_cone.lusl"
            isCandidate = false;
        }
    }
#line 280 "elliptical_cone.lusl"
    outCanIntersect = isCandidate;
    return true;
}
// clang-format on
