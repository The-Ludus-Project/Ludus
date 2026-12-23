// Generated from ray_triangle_loop.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Tomas Moller and Ben Trumbore, "Fast, Minimum Storage Ray-Triangle
// Intersection", Journal of Graphics Tools 2(1), 1997, pp. 21-28, section 2:
// https://doi.org/10.1080/10867651.1997.10487468 . Adapted from the simple
// compute template's two-sided test to the renderer's packed scene and alpha
// acceptance contract. Equal-distance hits retain the first packed triangle.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
// Per-invocation capture state belongs to the ray wrapper.
void CountRejectedTriangle()
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    rayPathRejected += 1;
#endif
}
#line 27 "ray_triangle_loop.lusl"
static const float TRIANGLE_PARALLEL_COSINE_TOLERANCE = 0.000001f;
#line 32 "ray_triangle_loop.lusl"
Hit TraceTriangleLoop(float3 originWorld, float3 directionWorld, float nearDistanceWorld, float farDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
#line 39 "ray_triangle_loop.lusl"
    Hit hit;
    hit.Triangle = 4294967295u;
    hit.DistanceWorld = farDistanceWorld;
    hit.Barycentric = float2(0.0f);
    for (uint triangle = 0u; triangle < Counts.x; triangle++)
    {
        if (any(uint2(triangle) == excludedTriangles) == true)
        {
#line 46 "ray_triangle_loop.lusl"
            continue;
        }
#line 47 "ray_triangle_loop.lusl"
        uint firstWord = triangle * 16u;
        float3 positionWorld = SceneValue(firstWord).xyz;
        float3 edge1World = SceneValue(firstWord + 1u).xyz - positionWorld;
        float3 edge2World = SceneValue(firstWord + 2u).xyz - positionWorld;
        float3 crossDirectionWorld = cross(directionWorld, edge2World);
        float determinant = dot(edge1World, crossDirectionWorld);
        float threshold = (TRIANGLE_PARALLEL_COSINE_TOLERANCE * length(cross(edge1World, edge2World))) * length(directionWorld);
#line 55 "ray_triangle_loop.lusl"
        if ((IsFiniteBits(determinant) == false) || (abs(determinant) <= threshold))
        {
#line 56 "ray_triangle_loop.lusl"
            continue;
        }
#line 57 "ray_triangle_loop.lusl"
        float inverseDeterminant = 1.0f / determinant;
        float3 offsetWorld = originWorld - positionWorld;
        float u = dot(offsetWorld, crossDirectionWorld) * inverseDeterminant;
        float3 crossOffsetWorld = cross(offsetWorld, edge1World);
        float v = dot(directionWorld, crossOffsetWorld) * inverseDeterminant;
        float distanceWorld = dot(edge2World, crossOffsetWorld) * inverseDeterminant;
        if ((((((((IsFiniteBits(u) == false) || (IsFiniteBits(v) == false)) || (IsFiniteBits(distanceWorld) == false)) || (u < 0.0f)) || (v < 0.0f)) || ((u + v) > 1.0f)) || (distanceWorld < nearDistanceWorld)) || (distanceWorld >= hit.DistanceWorld))
        {
            continue;
        }
#line 66 "ray_triangle_loop.lusl"
        float2 barycentric = float2(u, v);
        if ((((Sampling.z & 8u) == 0u) && (asuint(Surface(triangle, 5u).z) != 0u)) && (((Texture(triangle, TexcoordUv(triangle, barycentric), 0u).w * Surface(triangle, 2u).w) * InterpolateTriangleColor(triangle, barycentric).w) < Surface(triangle, 1u).y))
        {
#line 73 "ray_triangle_loop.lusl"
            CountRejectedTriangle();
            continue;
        }
        hit.Triangle = triangle;
        hit.DistanceWorld = distanceWorld;
        hit.Barycentric = barycentric;
        if (isVisibility == true)
        {
#line 80 "ray_triangle_loop.lusl"
            return hit;
        }
    }
#line 82 "ray_triangle_loop.lusl"
    return hit;
}
#line 85 "ray_triangle_loop.lusl"
Hit TraceTriangleLoop(float3 originWorld, float3 directionWorld, float nearDistanceWorld, float farDistanceWorld, bool isVisibility)
{
#line 91 "ray_triangle_loop.lusl"
    return TraceTriangleLoop(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, isVisibility, uint2(4294967295u));
}
// clang-format on
