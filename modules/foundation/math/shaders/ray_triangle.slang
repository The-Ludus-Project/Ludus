// Generated from ray_triangle.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Where a ray from a point meets a triangle: a port of FoundationMath's ludus/foundation/math/ray_triangle.hpp with
// the same operations and arithmetic order. tests/sdk_consumer/random_parity_corpus.h compares it with the CPU
// reference. Finiteness is read from the bits (IsFiniteBits), which Metal fast math keeps.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#line 13 "ray_triangle.lusl"
bool TryIntersectRayTriangle(float3 origin, float3 direction, float3 position0, float3 position1, float3 position2, out float outDistance, out float2 outBarycentric)
{
#line 21 "ray_triangle.lusl"
    outDistance = 0.0f;
    outBarycentric = float2(0.0f);
    float3 edge1 = position1 - position0;
    float3 edge2 = position2 - position0;
    float3 normal = cross(edge1, edge2);
    float normalLengthSquared = dot(normal, normal);
    float denominator = dot(normal, direction);
#line 29 "ray_triangle.lusl"
    if (((normalLengthSquared > 0.0f) == false) || (((denominator > 0.0f) || (denominator < 0.0f)) == false))
    {
#line 30 "ray_triangle.lusl"
        return false;
    }
#line 31 "ray_triangle.lusl"
    float planeDistance = dot(normal, position0 - origin) / denominator;
    if ((IsFiniteBits(planeDistance) == false) || ((planeDistance > 0.0f) == false))
    {
#line 33 "ray_triangle.lusl"
        return false;
    }
#line 34 "ray_triangle.lusl"
    float3 offset = (origin + (direction * planeDistance)) - position0;
    float2 hitBarycentric = float2(dot(normal, cross(offset, edge2)), dot(normal, cross(edge1, offset))) / normalLengthSquared;
#line 37 "ray_triangle.lusl"
    if ((((IsFiniteBits(hitBarycentric.x) == false) || (IsFiniteBits(hitBarycentric.y) == false)) || (any(hitBarycentric < float2(0.0f)) == true)) || ((hitBarycentric.x + hitBarycentric.y) > 1.0f))
    {
        return false;
    }
#line 40 "ray_triangle.lusl"
    outDistance = planeDistance;
    outBarycentric = hitBarycentric;
    return true;
}
// clang-format on
