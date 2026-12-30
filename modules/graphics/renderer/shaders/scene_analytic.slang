// Generated from scene_analytic.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Analytic surfaces of the scene: spheres, unbounded planes, half-planes and planar masks under an affine transform,
// the diffraction edges of the last two (SCENE_PLANAR_MASK_API_VERSION), and the "Analytic" provider of scene query
// interface v2 (scene_query.slang includes this file). The provider scans every packed surface, so a plane needs no
// bounds: it stays outside the triangle BVH and the finite scene bounds.
//
// Conventions. A sphere is the unit sphere |p| = 1, a plane is z = 0 and a half-plane is z = 0 with x >= 0 of the
// surface's local space, so a half-plane's only edge is the local Y axis, a line without ends. A planar mask at
// z = 0 uses either one or two open intervals along local X, or closed contours in local XY. Only unbounded edges
// along local Y are available to the built-in diffraction model. The transform may scale unevenly or mirror. The outward side of a sphere and the local
// +Z side of a plane are the front, also under a mirroring transform. A ray parallel to a plane misses it, including a
// ray inside the plane. A ray through an edge hits the screen. A ray may hit a sphere from inside, at its far side.
// Distances are along the unit world direction.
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
ScenePlanarMask LudusSceneAnalyticZero0()
{
    ScenePlanarMask value;
    value.BoundariesLocal = float4(0.0f);
    value.BoundaryCount = 0u;
    value.FirstSegmentWord = 0u;
    value.SegmentCount = 0u;
    value.IsOccupiedAtInfinity = false;
    value.IsOpenBelow = false;
    return value;
}
SceneAnalyticSurface LudusSceneAnalyticZero1()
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
    value.Mask = LudusSceneAnalyticZero0();
    value.IsValid = false;
    return value;
}
SceneAnalyticHit LudusSceneAnalyticZero2()
{
    SceneAnalyticHit value;
    value.Index = 0u;
    value.DistanceWorld = 0.0f;
    value.PointLocal = float3(0.0f);
    return value;
}
SceneScreenEdge LudusSceneAnalyticZero3()
{
    SceneScreenEdge value;
    value.SurfaceIndex = 0u;
    value.BoundaryId = 0u;
    value.SourceId = uint2(0u);
    value.LengthWorld = 0.0f;
    value.BoundaryLocal = 0.0f;
    value.PointWorld = float3(0.0f);
    value.TangentWorld = float3(0.0f);
    value.OpaqueSideWorld = float3(0.0f);
    value.IsValid = false;
    return value;
}
#line 53 "scene_analytic.lusl"
static const uint SCENE_PLANAR_MASK_API_VERSION = 2u;
#line 55 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_POSITION_ROUNDING = 0.000002f;
#line 58 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD = 0.000001f;
#line 60 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_UNIT_TOLERANCE = 0.00001f;
#line 63 "scene_analytic.lusl"
static const float SCENE_ANALYTIC_UNBOUNDED_DISTANCE = 1000000000000.0f;
#line 66 "scene_analytic.lusl"
enum class SceneAnalyticKind : uint
{
    Sphere = 2u,
    Plane = 3u,
    HalfPlane = 5u,
    PlanarMask = 7u,
};
#line 75 "scene_analytic.lusl"
struct ScenePlanarMask
{
    float4 BoundariesLocal;
    uint BoundaryCount;
    uint FirstSegmentWord;
    uint SegmentCount;
    bool IsOccupiedAtInfinity;
    bool IsOpenBelow;
};
#line 86 "scene_analytic.lusl"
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
    ScenePlanarMask Mask;
    bool IsValid;
};
#line 101 "scene_analytic.lusl"
struct SceneAnalyticHit
{
    uint Index;
    float DistanceWorld;
    float3 PointLocal;
};
#line 108 "scene_analytic.lusl"
struct SceneScreenEdge
{
    uint SurfaceIndex;
    uint BoundaryId;
    uint2 SourceId;
    float LengthWorld;
    float BoundaryLocal;
    float3 PointWorld;
    float3 TangentWorld;
    float3 OpaqueSideWorld;
    bool IsValid;
};
#line 121 "scene_analytic.lusl"
uint4 LoadSceneAnalyticHeader(SceneContext scene)
{
    return (scene.Version == SCENE_INTERFACE_VERSION) ? asuint(SceneValue(SurfaceLayout.y + (Counts.w * 4u))) : uint4(0u);
}
#line 129 "scene_analytic.lusl"
uint GetAnalyticSurfaceCount(SceneContext scene)
{
    return LoadSceneAnalyticHeader(scene).z;
}
#line 134 "scene_analytic.lusl"
SceneAnalyticSurface GetAnalyticSurface(SceneContext scene, uint index)
{
    SceneAnalyticSurface result = LudusSceneAnalyticZero1();
    uint4 header = LoadSceneAnalyticHeader(scene);
    if (index >= header.z)
    {
        return result;
    }
    uint base = header.w + (index * 8u);
    uint4 identity = asuint(SceneValue(base + 3u));
    uint4 material = asuint(SceneValue(base + 7u));
    float4 inverseX = SceneValue(base);
    float4 inverseY = SceneValue(base + 1u);
    float4 inverseZ = SceneValue(base + 2u);
    uint shapeToWorld = base + 4u;
    float4 rowX = SceneValue(shapeToWorld);
    float4 rowY = SceneValue(shapeToWorld + 1u);
    float4 rowZ = SceneValue(shapeToWorld + 2u);
    result.Kind = SceneAnalyticKind(identity.x & 255u);
    result.InstanceIndex = identity.y;
    result.SourceId = identity.zw;
    result.OriginWorld = float3(rowX.w, rowY.w, rowZ.w);
    result.WorldToLocal = float3x3(inverseX.xyz, inverseY.xyz, inverseZ.xyz);
    result.LocalToWorld = float3x3(rowX.xyz, rowY.xyz, rowZ.xyz);
    result.MaterialIndex = material.x;
    result.SourceMaterialIndex = material.y;
    result.MaterialKind = SceneMaterialKind(material.z);
    if (result.Kind == SceneAnalyticKind::HalfPlane)
    {
        result.Mask.BoundaryCount = 1u;
        result.Mask.IsOpenBelow = true;
    }
    else
    {
#line 166 "scene_analytic.lusl"
        if (result.Kind == SceneAnalyticKind::PlanarMask)
        {
            result.Mask.BoundariesLocal = float4(inverseX.w, inverseY.w, inverseZ.w, asfloat(material.w));
            result.Mask.BoundaryCount = (identity.x >> 8u) & 255u;
#line 171 "scene_analytic.lusl"
            if (result.Mask.BoundaryCount == 0u)
            {
                result.Mask.FirstSegmentWord = asuint(inverseX.w);
                result.Mask.SegmentCount = asuint(inverseY.w);
                result.Mask.IsOccupiedAtInfinity = inverseZ.w != 0.0f;
                result.Mask.BoundariesLocal = float4(0.0f);
            }
            result.Mask.IsOpenBelow = (identity.x & 65536u) != 0u;
        }
    }
#line 180 "scene_analytic.lusl"
    result.IsValid = true;
    return result;
}
#line 184 "scene_analytic.lusl"
bool IsScenePlanarMaskOpen(ScenePlanarMask mask, float x)
{
    bool isOpen = mask.IsOpenBelow;
    for (uint index = 0u; index < mask.BoundaryCount; index++)
    {
        float boundary = mask.BoundariesLocal[index];
        if (x == boundary)
        {
            return false;
        }
        if (x > boundary)
        {
            isOpen = isOpen == false;
        }
    }
    return isOpen;
}
#line 202 "scene_analytic.lusl"
bool IsSceneScreenOpen(ScenePlanarMask mask, float2 pointLocal)
{
    if (mask.SegmentCount == 0u)
    {
        return IsScenePlanarMaskOpen(mask, pointLocal.x);
    }
    bool isOccupied = mask.IsOccupiedAtInfinity;
    for (uint index = 0u; index < mask.SegmentCount; index++)
    {
        float4 edge = SceneValue(mask.FirstSegmentWord + index);
        float2 delta = edge.zw - edge.xy;
        float2 offset = pointLocal - edge.xy;
        float side = (delta.x * offset.y) - (delta.y * offset.x);
        if ((side == 0.0f) && (dot(offset, pointLocal - edge.zw) <= 0.0f))
        {
            return false;
        }
        if (((edge.y > pointLocal.y) != (edge.w > pointLocal.y)) && ((edge.w > edge.y) == (side > 0.0f)))
        {
            isOccupied = isOccupied == false;
        }
    }
    return isOccupied == false;
}
#line 228 "scene_analytic.lusl"
bool IntersectAnalyticSurface(SceneAnalyticSurface surface, Ray ray, float maximumDistanceWorld, out float outDistanceWorld, out float3 outPositionLocal)
{
#line 234 "scene_analytic.lusl"
    outDistanceWorld = 0.0f;
    outPositionLocal = float3(0.0f);
    float3 originLocal = mul(surface.WorldToLocal, ray.OriginWorld - surface.OriginWorld);
    float3 directionLocal = mul(surface.WorldToLocal, ray.DirectionWorld);
    if (surface.Kind != SceneAnalyticKind::Sphere)
    {
        if (directionLocal.z == 0.0f)
        {
            return false;
        }
        float planeWorld = (-originLocal.z) / directionLocal.z;
        if (((planeWorld >= ray.MinDistanceWorld) && (planeWorld <= maximumDistanceWorld)) == false)
        {
            return false;
        }
        float3 planeLocal = float3(originLocal.xy + (directionLocal.xy * planeWorld), 0.0f);
        if (IsSceneScreenOpen(surface.Mask, planeLocal.xy) == true)
        {
            return false;
        }
        outDistanceWorld = planeWorld;
        outPositionLocal = planeLocal;
        return true;
    }
    float quadratic = dot(directionLocal, directionLocal);
    if ((quadratic > 0.0f) == false)
    {
        return false;
    }
    float halfLinear = -dot(originLocal, directionLocal);
    float3 closestLocal = originLocal + (directionLocal * (halfLinear / quadratic));
    float discriminant = 1.0f - dot(closestLocal, closestLocal);
    if ((discriminant >= 0.0f) == false)
    {
        return false;
    }
    float root = sqrt(quadratic * discriminant);
    float sum = halfLinear + ((halfLinear < 0.0f) ? (-root) : root);
    float originLength = length(originLocal);
    float constant = (originLength - 1.0f) * (originLength + 1.0f);
#line 275 "scene_analytic.lusl"
    float first = (sum == 0.0f) ? 0.0f : (constant / sum);
    float second = sum / quadratic;
    float nearWorld = min(first, second);
    float farWorld = max(first, second);
    float chosenWorld = nearWorld;
    if (((nearWorld >= ray.MinDistanceWorld) && (nearWorld <= maximumDistanceWorld)) == false)
    {
        if (((farWorld >= ray.MinDistanceWorld) && (farWorld <= maximumDistanceWorld)) == false)
        {
            return false;
        }
        chosenWorld = farWorld;
    }
    outDistanceWorld = chosenWorld;
    outPositionLocal = NormalizeOrZero(originLocal + (directionLocal * chosenWorld));
    return true;
}
#line 293 "scene_analytic.lusl"
uint4 GetSceneAnalyticTieKey(SceneAnalyticSurface surface)
{
    return uint4(surface.SourceId.y, surface.SourceId.x, surface.InstanceIndex, 0u);
}
#line 298 "scene_analytic.lusl"
bool IsSceneTieKeyBefore(uint4 candidate, uint4 chosen)
{
    if (candidate.x != chosen.x)
    {
        return candidate.x < chosen.x;
    }
    if (candidate.y != chosen.y)
    {
        return candidate.y < chosen.y;
    }
    if (candidate.z != chosen.z)
    {
        return candidate.z < chosen.z;
    }
    return candidate.w < chosen.w;
}
#line 316 "scene_analytic.lusl"
SceneAnalyticHit TraceSceneAnalytics(SceneContext scene, Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excluded)
{
#line 319 "scene_analytic.lusl"
    SceneAnalyticHit result = LudusSceneAnalyticZero2();
    result.Index = SCENE_INVALID_INDEX;
    float closestWorld = maximumDistanceWorld;
    uint4 chosenKey = uint4(0u);
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        if (any(uint2(index) == excluded) == true)
        {
            continue;
        }
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if (IntersectAnalyticSurface(surface, ray, closestWorld, distanceWorld, positionLocal) == false)
        {
            continue;
        }
        uint4 key = GetSceneAnalyticTieKey(surface);
        if (((result.Index != SCENE_INVALID_INDEX) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(key, chosenKey) == false))
        {
#line 341 "scene_analytic.lusl"
            continue;
        }
        closestWorld = distanceWorld;
        chosenKey = key;
        result.Index = index;
        result.DistanceWorld = distanceWorld;
        result.PointLocal = positionLocal;
        if (isVisibility == true)
        {
            return result;
        }
    }
    return result;
}
#line 356 "scene_analytic.lusl"
SceneScreenEdge MakeSceneScreenEdge(SceneAnalyticSurface surface, uint surfaceIndex, uint edgeIndex)
{
    SceneScreenEdge edge = LudusSceneAnalyticZero3();
    if ((surface.IsValid == false) || (edgeIndex >= surface.Mask.BoundaryCount))
    {
        return edge;
    }
    edge.SurfaceIndex = surfaceIndex;
    edge.BoundaryId = edgeIndex + ((surface.Mask.IsOpenBelow == true) ? 1u : 0u);
    edge.SourceId = surface.SourceId;
    edge.BoundaryLocal = surface.Mask.BoundariesLocal[edgeIndex];
    edge.PointWorld = surface.OriginWorld + mul(surface.LocalToWorld, float3(edge.BoundaryLocal, 0.0f, 0.0f));
    edge.TangentWorld = normalize(mul(surface.LocalToWorld, float3(0.0f, 1.0f, 0.0f)));
    float3 acrossWorld = mul(surface.LocalToWorld, float3(1.0f, 0.0f, 0.0f));
    acrossWorld = normalize(acrossWorld - (edge.TangentWorld * dot(acrossWorld, edge.TangentWorld)));
#line 372 "scene_analytic.lusl"
    edge.OpaqueSideWorld = ((edge.BoundaryId & 1u) != 0u) ? acrossWorld : (-acrossWorld);
    edge.IsValid = true;
    return edge;
}
#line 378 "scene_analytic.lusl"
uint GetSceneScreenEdgeCount(SceneContext scene, uint surfaceIndex)
{
    return GetAnalyticSurface(scene, surfaceIndex).Mask.BoundaryCount;
}
#line 383 "scene_analytic.lusl"
SceneScreenEdge GetSceneScreenEdge(SceneContext scene, uint surfaceIndex, uint edgeIndex)
{
    return MakeSceneScreenEdge(GetAnalyticSurface(scene, surfaceIndex), surfaceIndex, edgeIndex);
}
#line 388 "scene_analytic.lusl"
SceneScreenEdge GetSceneContourEdge(SceneContext scene, uint surfaceIndex, uint segmentIndex)
{
    SceneScreenEdge edge = LudusSceneAnalyticZero3();
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, surfaceIndex);
    if (segmentIndex >= surface.Mask.SegmentCount)
    {
        return edge;
    }
    float4 side = SceneValue(surface.Mask.FirstSegmentWord + segmentIndex);
    float3 spanWorld = mul(surface.LocalToWorld, float3(side.zw - side.xy, 0.0f));
    float3 uWorld = mul(surface.LocalToWorld, float3(1.0f, 0.0f, 0.0f));
    float3 vWorld = mul(surface.LocalToWorld, float3(0.0f, 1.0f, 0.0f));
    edge.SurfaceIndex = surfaceIndex;
    edge.BoundaryId = segmentIndex;
    edge.SourceId = surface.SourceId;
    edge.PointWorld = surface.OriginWorld + mul(surface.LocalToWorld, float3(side.xy, 0.0f));
    edge.LengthWorld = length(spanWorld);
    edge.TangentWorld = normalize(spanWorld);
    edge.OpaqueSideWorld = normalize(cross(edge.TangentWorld, cross(uWorld, vWorld)));
    edge.IsValid = edge.LengthWorld > 0.0f;
    return edge;
}
float GetSceneEdgeDistance(SceneScreenEdge edge, float3 positionWorld)
{
    float3 deltaWorld = positionWorld - edge.PointWorld;
    if (edge.LengthWorld > 0.0f)
    {
        float along = clamp(dot(deltaWorld, edge.TangentWorld), 0.0f, edge.LengthWorld);
        return length(deltaWorld - (along * edge.TangentWorld));
    }
    return length(cross(deltaWorld, edge.TangentWorld));
}
#line 421 "scene_analytic.lusl"
bool IsSceneSegmentEndOnEdge(Ray segment, SceneScreenEdge edge)
{
    float marginWorld = segment.MinDistanceWorld;
    float3 endWorld = segment.OriginWorld + (segment.DirectionWorld * (segment.MaxDistanceWorld + marginWorld));
    return (edge.IsValid == true) && ((GetSceneEdgeDistance(edge, segment.OriginWorld) <= marginWorld) || (GetSceneEdgeDistance(edge, endWorld) <= marginWorld));
}
#line 436 "scene_analytic.lusl"
bool IsSceneScreenSegmentBlocked(SceneContext scene, Ray segment, SceneScreenEdge owned)
{
    bool isOwnerExcluded = IsSceneSegmentEndOnEdge(segment, owned);
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        if (((isOwnerExcluded == true) && (index == owned.SurfaceIndex)) && (all(owned.SourceId == surface.SourceId) == true))
        {
            continue;
        }
        float distanceWorld;
        float3 positionLocal;
        if (((surface.Mask.BoundaryCount > 0u) || (surface.Mask.SegmentCount > 0u)) && (IntersectAnalyticSurface(surface, segment, segment.MaxDistanceWorld, distanceWorld, positionLocal) == true))
        {
#line 452 "scene_analytic.lusl"
            return true;
        }
    }
    return false;
}
// clang-format on
