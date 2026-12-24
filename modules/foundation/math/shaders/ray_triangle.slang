// Generated from ray_triangle.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Where a ray from a point meets a triangle, and how far a point lies from one: a port of FoundationMath's
// ludus/foundation/math/ray_triangle.hpp with the same operations and arithmetic order.
// tests/sdk_consumer/random_parity_corpus.h compares it with the CPU reference. Finiteness is read from the bits
// (IsFiniteBits), which Metal fast math keeps.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#line 14 "ray_triangle.lusl"
bool TryIntersectRayTriangle(float3 origin, float3 direction, float3 position0, float3 position1, float3 position2, out float outDistance, out float2 outBarycentric)
{
#line 22 "ray_triangle.lusl"
    outDistance = 0.0f;
    outBarycentric = float2(0.0f);
    float3 edge1 = position1 - position0;
    float3 edge2 = position2 - position0;
    float3 normal = cross(edge1, edge2);
    float normalLengthSquared = dot(normal, normal);
    float denominator = dot(normal, direction);
#line 30 "ray_triangle.lusl"
    if (((normalLengthSquared > 0.0f) == false) || (((denominator > 0.0f) || (denominator < 0.0f)) == false))
    {
#line 31 "ray_triangle.lusl"
        return false;
    }
#line 32 "ray_triangle.lusl"
    float planeDistance = dot(normal, position0 - origin) / denominator;
    if ((IsFiniteBits(planeDistance) == false) || ((planeDistance > 0.0f) == false))
    {
#line 34 "ray_triangle.lusl"
        return false;
    }
#line 35 "ray_triangle.lusl"
    float3 offset = (origin + (direction * planeDistance)) - position0;
    float2 hitBarycentric = float2(dot(normal, cross(offset, edge2)), dot(normal, cross(edge1, offset))) / normalLengthSquared;
#line 38 "ray_triangle.lusl"
    if ((((IsFiniteBits(hitBarycentric.x) == false) || (IsFiniteBits(hitBarycentric.y) == false)) || (any(hitBarycentric < float2(0.0f)) == true)) || ((hitBarycentric.x + hitBarycentric.y) > 1.0f))
    {
        return false;
    }
#line 41 "ray_triangle.lusl"
    outDistance = planeDistance;
    outBarycentric = hitBarycentric;
    return true;
}
#line 47 "ray_triangle.lusl"
float3 ComputeSegmentOffset(float3 begin, float3 end)
{
    float3 edge = end - begin;
    float lengthSquared = dot(edge, edge);
    float along = (lengthSquared > 0.0f) ? saturate((-dot(begin, edge)) / lengthSquared) : 0.0f;
    return begin + (edge * along);
}
#line 57 "ray_triangle.lusl"
float3 ComputeTriangleOffset(float3 point, float3 position0, float3 position1, float3 position2)
{
    float3 offset0 = position0 - point;
    float3 offset1 = position1 - point;
    float3 offset2 = position2 - point;
    float3 nearest = ComputeSegmentOffset(offset0, offset1);
    float3 candidate = ComputeSegmentOffset(offset1, offset2);
    if (dot(candidate, candidate) < dot(nearest, nearest))
    {
#line 65 "ray_triangle.lusl"
        nearest = candidate;
    }
#line 66 "ray_triangle.lusl"
    candidate = ComputeSegmentOffset(offset2, offset0);
    if (dot(candidate, candidate) < dot(nearest, nearest))
    {
#line 68 "ray_triangle.lusl"
        nearest = candidate;
    }
    float3 normal = cross(offset1 - offset0, offset2 - offset0);
    float normalLengthSquared = dot(normal, normal);
    if ((((normalLengthSquared > 0.0f) && (dot(normal, cross(offset0, offset1)) >= 0.0f)) && (dot(normal, cross(offset1, offset2)) >= 0.0f)) && (dot(normal, cross(offset2, offset0)) >= 0.0f))
    {
#line 75 "ray_triangle.lusl"
        candidate = normal * (dot(normal, offset0) / normalLengthSquared);
        if (dot(candidate, candidate) < dot(nearest, nearest))
        {
#line 77 "ray_triangle.lusl"
            nearest = candidate;
        }
    }
#line 79 "ray_triangle.lusl"
    return nearest;
}
// clang-format on
