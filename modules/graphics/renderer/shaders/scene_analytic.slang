// Generated from scene_analytic.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Analytic surfaces of the scene: spheres, unbounded planes and half-planes under an affine transform, and the
// "Analytic" provider of scene query interface v2 (scene_query.slang includes this file). The provider scans every
// packed surface, so a plane needs no bounds: it stays outside the triangle BVH and the finite scene bounds.
//
// Conventions. A sphere is the unit sphere |p| = 1, a plane is z = 0 and a half-plane is z = 0 with x >= 0 of the
// surface's local space, so a half-plane's only edge is the local Y axis, a line without ends; the transform may scale
// unevenly or mirror. The outward side of a sphere and the local +Z side of a plane are the front, also under a
// mirroring transform. A ray parallel to a plane misses it, including a ray inside the plane. A ray through the edge
// hits the half-plane. A ray may hit a sphere from inside, at its far side. Distances are along the unit world
// direction.
//
// Thanks to Eric Haines, Johannes Guenther and Tomas Akenine-Moeller, "Precision Improvements for Ray/Sphere
// Intersection", Ray Tracing Gems (2019), chapter 7, https://doi.org/10.1007/978-1-4842-4427-2_7, for measuring the
// discriminant from the ray's closest point and for taking the second root as a quotient. Ludus applies both in the
// local space of an affine transform and factors the constant term as (|o| - 1)(|o| + 1).
// Scan every analytic surface over [ray.MinDistanceWorld, maximumDistanceWorld]: the closest hit with stable ties, or
// the first one for visibility.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
SceneAnalyticSurface LudusSceneAnalyticZero0()
{
    SceneAnalyticSurface value;
    value.Kind = SceneAnalyticKind(0u);
    value.InstanceIndex = 0u;
    value.SourceId = uint2(0u);
    value.OriginWorld = float3(0.0f);
    value.WorldToLocal = float3x3(0.0f);
    value.LocalToWorld = float3x3(0.0f);
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.IsValid = false;
    return value;
}
SceneAnalyticHit LudusSceneAnalyticZero1()
{
    SceneAnalyticHit value;
    value.Index = 0u;
    value.DistanceWorld = 0.0f;
    value.PointLocal = float3(0.0f);
    return value;
}
#line 51 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_POSITION_ROUNDING = 0.000002f;
#line 54 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD = 0.000001f;
#line 56 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_UNIT_TOLERANCE = 0.00001f;
#line 59 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_UNBOUNDED_DISTANCE = 1000000000000.0f;
#line 62 "scene_analytic.lusl"
enum class SceneAnalyticKind : uint
{
    Sphere = 2u,
    Plane = 3u,
    HalfPlane = 5u,
};
#line 70 "scene_analytic.lusl"
struct SceneAnalyticSurface
{
    SceneAnalyticKind Kind;
    uint InstanceIndex;
    uint2 SourceId;
    float3 OriginWorld;
    float3x3 WorldToLocal;
    float3x3 LocalToWorld;
    uint MaterialIndex;
    uint SourceMaterialIndex;
    SceneMaterialKind MaterialKind;
    bool IsValid;
};
#line 84 "scene_analytic.lusl"
struct SceneAnalyticHit
{
    uint Index;
    float DistanceWorld;
    float3 PointLocal;
};
#line 91 "scene_analytic.lusl"
uint4 LoadSceneAnalyticHeader(SceneContext scene)
{
    return (scene.Version == SCENE_INTERFACE_VERSION) ? asuint(SceneValue(SurfaceLayout.y + (Counts.w * 4u))) : uint4(0u);
}
#line 99 "scene_analytic.lusl"
uint GetAnalyticSurfaceCount(SceneContext scene)
{
    return LoadSceneAnalyticHeader(scene).z;
}
#line 104 "scene_analytic.lusl"
SceneAnalyticSurface GetAnalyticSurface(SceneContext scene, uint index)
{
    SceneAnalyticSurface result = LudusSceneAnalyticZero0();
    uint4 header = LoadSceneAnalyticHeader(scene);
    if (index >= header.z)
    {
#line 109 "scene_analytic.lusl"
        return result;
    }
#line 110 "scene_analytic.lusl"
    uint base = header.w + (index * 8u);
    uint4 identity = asuint(SceneValue(base + 3u));
    uint4 material = asuint(SceneValue(base + 7u));
    uint shapeToWorld = base + 4u;
    float4 rowX = SceneValue(shapeToWorld);
    float4 rowY = SceneValue(shapeToWorld + 1u);
    float4 rowZ = SceneValue(shapeToWorld + 2u);
    result.Kind = SceneAnalyticKind(identity.x);
    result.InstanceIndex = identity.y;
    result.SourceId = identity.zw;
    result.OriginWorld = float3(rowX.w, rowY.w, rowZ.w);
    result.WorldToLocal = float3x3(SceneValue(base).xyz, SceneValue(base + 1u).xyz, SceneValue(base + 2u).xyz);
    result.LocalToWorld = float3x3(rowX.xyz, rowY.xyz, rowZ.xyz);
    result.MaterialIndex = material.x;
    result.SourceMaterialIndex = material.y;
    result.MaterialKind = SceneMaterialKind(material.z);
    result.IsValid = true;
    return result;
}
#line 131 "scene_analytic.lusl"
bool IntersectAnalyticSurface(SceneAnalyticSurface surface, Ray ray, float maximumDistanceWorld, out float outDistanceWorld, out float3 outPositionLocal)
{
#line 137 "scene_analytic.lusl"
    outDistanceWorld = 0.0f;
    outPositionLocal = float3(0.0f);
    float3 originLocal = mul(surface.WorldToLocal, ray.OriginWorld - surface.OriginWorld);
    float3 directionLocal = mul(surface.WorldToLocal, ray.DirectionWorld);
    if (surface.Kind != SceneAnalyticKind::Sphere)
    {
        if (directionLocal.z == 0.0f)
        {
#line 144 "scene_analytic.lusl"
            return false;
        }
#line 145 "scene_analytic.lusl"
        float planeWorld = (-originLocal.z) / directionLocal.z;
        if (((planeWorld >= ray.MinDistanceWorld) && (planeWorld <= maximumDistanceWorld)) == false)
        {
#line 147 "scene_analytic.lusl"
            return false;
        }
#line 148 "scene_analytic.lusl"
        float3 planeLocal = float3(originLocal.xy + (directionLocal.xy * planeWorld), 0.0f);
        if ((surface.Kind == SceneAnalyticKind::HalfPlane) && ((planeLocal.x >= 0.0f) == false))
        {
#line 150 "scene_analytic.lusl"
            return false;
        }
#line 151 "scene_analytic.lusl"
        outDistanceWorld = planeWorld;
        outPositionLocal = planeLocal;
        return true;
    }
    float quadratic = dot(directionLocal, directionLocal);
    if ((quadratic > 0.0f) == false)
    {
#line 157 "scene_analytic.lusl"
        return false;
    }
#line 158 "scene_analytic.lusl"
    float halfLinear = -dot(originLocal, directionLocal);
    float3 closestLocal = originLocal + (directionLocal * (halfLinear / quadratic));
    float discriminant = 1.0f - dot(closestLocal, closestLocal);
    if ((discriminant >= 0.0f) == false)
    {
#line 162 "scene_analytic.lusl"
        return false;
    }
#line 163 "scene_analytic.lusl"
    float root = sqrt(quadratic * discriminant);
    float sum = halfLinear + ((halfLinear < 0.0f) ? (-root) : root);
    float originLength = length(originLocal);
    float constant = (originLength - 1.0f) * (originLength + 1.0f);
#line 168 "scene_analytic.lusl"
    float first = (sum == 0.0f) ? 0.0f : (constant / sum);
    float second = sum / quadratic;
    float nearWorld = min(first, second);
    float farWorld = max(first, second);
    float chosenWorld = nearWorld;
    if (((nearWorld >= ray.MinDistanceWorld) && (nearWorld <= maximumDistanceWorld)) == false)
    {
        if (((farWorld >= ray.MinDistanceWorld) && (farWorld <= maximumDistanceWorld)) == false)
        {
#line 176 "scene_analytic.lusl"
            return false;
        }
#line 177 "scene_analytic.lusl"
        chosenWorld = farWorld;
    }
    outDistanceWorld = chosenWorld;
    outPositionLocal = NormalizeOrZero(originLocal + (directionLocal * chosenWorld));
    return true;
}
#line 184 "scene_analytic.lusl"
uint4 GetSceneAnalyticTieKey(SceneAnalyticSurface surface)
{
    return uint4(surface.SourceId.y, surface.SourceId.x, surface.InstanceIndex, 0u);
}
#line 189 "scene_analytic.lusl"
bool IsSceneTieKeyBefore(uint4 candidate, uint4 chosen)
{
    if (candidate.x != chosen.x)
    {
#line 192 "scene_analytic.lusl"
        return candidate.x < chosen.x;
    }
#line 193 "scene_analytic.lusl"
    if (candidate.y != chosen.y)
    {
#line 194 "scene_analytic.lusl"
        return candidate.y < chosen.y;
    }
#line 195 "scene_analytic.lusl"
    if (candidate.z != chosen.z)
    {
#line 196 "scene_analytic.lusl"
        return candidate.z < chosen.z;
    }
#line 197 "scene_analytic.lusl"
    return candidate.w < chosen.w;
}
#line 201 "scene_analytic.lusl"
SceneAnalyticHit TraceSceneAnalytics(SceneContext scene, Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excluded)
{
#line 204 "scene_analytic.lusl"
    SceneAnalyticHit result = LudusSceneAnalyticZero1();
    result.Index = SCENE_INVALID_INDEX;
    float closestWorld = maximumDistanceWorld;
    uint4 chosenKey = uint4(0u);
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        if (any(uint2(index) == excluded) == true)
        {
#line 212 "scene_analytic.lusl"
            continue;
        }
#line 213 "scene_analytic.lusl"
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if (IntersectAnalyticSurface(surface, ray, closestWorld, distanceWorld, positionLocal) == false)
        {
#line 217 "scene_analytic.lusl"
            continue;
        }
#line 218 "scene_analytic.lusl"
        uint4 key = GetSceneAnalyticTieKey(surface);
        if (((result.Index != SCENE_INVALID_INDEX) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(key, chosenKey) == false))
        {
            continue;
        }
#line 222 "scene_analytic.lusl"
        closestWorld = distanceWorld;
        chosenKey = key;
        result.Index = index;
        result.DistanceWorld = distanceWorld;
        result.PointLocal = positionLocal;
        if (isVisibility == true)
        {
#line 228 "scene_analytic.lusl"
            return result;
        }
    }
#line 230 "scene_analytic.lusl"
    return result;
}
// clang-format on
