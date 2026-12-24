#pragma once
// Analytic surfaces of the scene: spheres and unbounded planes under an affine transform, and the "Analytic" provider
// of scene query interface v2 (scene_query.slang includes this file). The provider scans every packed surface, so a
// plane needs no bounds: it stays outside the triangle BVH and the finite scene bounds.
//
// Conventions. A sphere is the unit sphere |p| = 1 and a plane is z = 0 of the surface's local space; the transform may
// scale unevenly or mirror. The outward side of a sphere and the local +Z side of a plane are the front, also under a
// mirroring transform. A ray parallel to a plane misses it, including a ray inside the plane. A ray may hit a sphere
// from inside, at its far side. Distances are along the unit world direction.
//
// Thanks to Eric Haines, Johannes Guenther and Tomas Akenine-Moeller, "Precision Improvements for Ray/Sphere
// Intersection", Ray Tracing Gems (2019), chapter 7, https://doi.org/10.1007/978-1-4842-4427-2_7, for measuring the
// discriminant from the ray's closest point and for taking the second root as a quotient. Ludus applies both in the
// local space of an affine transform and factors the constant term as (|o| - 1)(|o| + 1).

/// Relative rounding bound of a reconstructed analytic position, the triangle profile's POSITION_ROUNDING.
static const float SCENE_ANALYTIC_POSITION_ROUNDING = 0.000002;
/// Smallest position error of an analytic hit, in metres. A position on an axis-aligned plane reconstructs exactly; a
/// ray leaving it must still start off the plane, or a surface coincident with it would be hit at distance zero.
static const float SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD = 0.000001;
/// Largest |dot(p, p) - 1| of a stored sphere position; larger values cannot come from this provider.
static const float SCENE_ANALYTIC_UNIT_TOLERANCE = 0.00001;
/// Maximum distance of a shadow ray toward an infinite light in a view with unbounded planes, in metres. The scene
/// bounds cannot limit it, because a plane blocks far beyond them.
static const float SCENE_ANALYTIC_UNBOUNDED_DISTANCE = 1000000000000.0;

/// Shape of an analytic surface; the values are the ScenePrimitiveKind tags of its primitives.
enum SceneAnalyticKind : uint
{
    Sphere = LUDUS_SCENE_PRIMITIVE_KIND_SPHERE, ///< The local unit sphere.
    Plane = LUDUS_SCENE_PRIMITIVE_KIND_PLANE,   ///< The unbounded local plane z = 0.
};
/// One analytic surface (graphics::renderer::AnalyticSurface). The rows map a world offset from OriginWorld to local
/// space and a local position to a world offset from OriginWorld.
struct SceneAnalyticSurface
{
    SceneAnalyticKind Kind;
    uint InstanceIndex;
    uint2 SourceId;
    float3 OriginWorld; ///< World position of the local origin, in metres.
    float3x3 WorldToLocal;
    float3x3 LocalToWorld;
    uint MaterialIndex;       ///< GetMaterial index.
    uint SourceMaterialIndex; ///< Material in the submitted scene material table.
    SceneMaterialKind MaterialKind;
    bool IsValid; ///< False when the index is not below GetAnalyticSurfaceCount; every other field is then zero.
};
/// A hit of the analytic provider before its interaction is reconstructed.
struct SceneAnalyticHit
{
    uint Index; ///< GetAnalyticSurface index, or SCENE_INVALID_INDEX for a miss.
    float DistanceWorld;
    float3 PointLocal; ///< Unit position on a sphere; x and y on a plane, with z zero.
};

static uint4 LoadSceneAnalyticHeader(SceneContext scene)
{
    return scene.Version == SCENE_INTERFACE_VERSION
               ? asuint(SceneValue(SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS))
               : uint4(0);
}
/// Number of analytic surfaces the scene holds, whatever representations the pass admits. Constant for one scene
/// generation.
uint GetAnalyticSurfaceCount(SceneContext scene)
{
    return LoadSceneAnalyticHeader(scene).z;
}
/// Read analytic surface index, in submission order.
SceneAnalyticSurface GetAnalyticSurface(SceneContext scene, uint index)
{
    SceneAnalyticSurface result = (SceneAnalyticSurface)0;
    const uint4 header = LoadSceneAnalyticHeader(scene);
    if (index >= header.z)
        return result;
    const uint base = header.w + index * LUDUS_GPU_PREVIEW_ANALYTIC_WORDS;
    const uint4 identity = asuint(SceneValue(base + LUDUS_GPU_PREVIEW_ANALYTIC_IDENTITY_WORD));
    const uint4 material = asuint(SceneValue(base + LUDUS_GPU_PREVIEW_ANALYTIC_MATERIAL_WORD));
    const uint shapeToWorld = base + LUDUS_GPU_PREVIEW_ANALYTIC_SHAPE_TO_WORLD_WORD;
    const float4 rowX = SceneValue(shapeToWorld);
    const float4 rowY = SceneValue(shapeToWorld + 1);
    const float4 rowZ = SceneValue(shapeToWorld + 2);
    result.Kind = SceneAnalyticKind(identity.x);
    result.InstanceIndex = identity.y;
    result.SourceId = identity.zw;
    result.OriginWorld = float3(rowX.w, rowY.w, rowZ.w);
    result.WorldToLocal = float3x3(SceneValue(base).xyz, SceneValue(base + 1).xyz, SceneValue(base + 2).xyz);
    result.LocalToWorld = float3x3(rowX.xyz, rowY.xyz, rowZ.xyz);
    result.MaterialIndex = material.x;
    result.SourceMaterialIndex = material.y;
    result.MaterialKind = SceneMaterialKind(material.z);
    result.IsValid = true;
    return result;
}
/// The nearest intersection of a ray with one analytic surface over the closed interval [ray.MinDistanceWorld,
/// maximumDistanceWorld]. Returns false, leaving both outputs zero, when the interval holds none.
bool IntersectAnalyticSurface(SceneAnalyticSurface surface,
                              Ray ray,
                              float maximumDistanceWorld,
                              out float outDistanceWorld,
                              out float3 outPositionLocal)
{
    outDistanceWorld = 0;
    outPositionLocal = float3(0);
    const float3 originLocal = mul(surface.WorldToLocal, ray.OriginWorld - surface.OriginWorld);
    const float3 directionLocal = mul(surface.WorldToLocal, ray.DirectionWorld);
    if (surface.Kind == SceneAnalyticKind::Plane)
    {
        if (directionLocal.z == 0)
            return false;
        const float distanceWorld = -originLocal.z / directionLocal.z;
        if ((distanceWorld >= ray.MinDistanceWorld && distanceWorld <= maximumDistanceWorld) == false)
            return false;
        outDistanceWorld = distanceWorld;
        outPositionLocal = float3(originLocal.xy + directionLocal.xy * distanceWorld, 0);
        return true;
    }
    const float quadratic = dot(directionLocal, directionLocal);
    if ((quadratic > 0) == false)
        return false;
    const float halfLinear = -dot(originLocal, directionLocal);
    const float3 closestLocal = originLocal + directionLocal * (halfLinear / quadratic);
    const float discriminant = 1 - dot(closestLocal, closestLocal);
    if ((discriminant >= 0) == false)
        return false;
    const float root = sqrt(quadratic * discriminant);
    const float sum = halfLinear + (halfLinear < 0 ? -root : root);
    const float originLength = length(originLocal);
    const float constant = (originLength - 1) * (originLength + 1);
    // A zero sum means the origin is the ray's tangent point, where both roots are zero.
    const float first = sum == 0 ? 0 : constant / sum;
    const float second = sum / quadratic;
    const float nearWorld = min(first, second);
    const float farWorld = max(first, second);
    float distanceWorld = nearWorld;
    if ((nearWorld >= ray.MinDistanceWorld && nearWorld <= maximumDistanceWorld) == false)
    {
        if ((farWorld >= ray.MinDistanceWorld && farWorld <= maximumDistanceWorld) == false)
            return false;
        distanceWorld = farWorld;
    }
    outDistanceWorld = distanceWorld;
    outPositionLocal = NormalizeOrZero(originLocal + directionLocal * distanceWorld);
    return true;
}
/// Stable tie key of an analytic surface, in GetSceneTriangleTieKey's order. Its one local feature is zero.
uint4 GetSceneAnalyticTieKey(SceneAnalyticSurface surface)
{
    return uint4(surface.SourceId.y, surface.SourceId.x, surface.InstanceIndex, 0);
}
/// True when tie key candidate comes before chosen in the stable v2 order.
bool IsSceneTieKeyBefore(uint4 candidate, uint4 chosen)
{
    if (candidate.x != chosen.x)
        return candidate.x < chosen.x;
    if (candidate.y != chosen.y)
        return candidate.y < chosen.y;
    if (candidate.z != chosen.z)
        return candidate.z < chosen.z;
    return candidate.w < chosen.w;
}
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
// Scan every analytic surface over [ray.MinDistanceWorld, maximumDistanceWorld]: the closest hit with stable ties, or
// the first one for visibility.
static SceneAnalyticHit
TraceSceneAnalytics(SceneContext scene, Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excluded)
{
    SceneAnalyticHit result = (SceneAnalyticHit)0;
    result.Index = SCENE_INVALID_INDEX;
    float closestWorld = maximumDistanceWorld;
    uint4 chosenKey = uint4(0);
    const uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0; index < count; ++index)
    {
        if (any(index == excluded) == true)
            continue;
        const SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if (IntersectAnalyticSurface(surface, ray, closestWorld, distanceWorld, positionLocal) == false)
            continue;
        const uint4 key = GetSceneAnalyticTieKey(surface);
        if (result.Index != SCENE_INVALID_INDEX && distanceWorld == closestWorld &&
            IsSceneTieKeyBefore(key, chosenKey) == false)
            continue;
        closestWorld = distanceWorld;
        chosenKey = key;
        result.Index = index;
        result.DistanceWorld = distanceWorld;
        result.PointLocal = positionLocal;
        if (isVisibility == true)
            return result;
    }
    return result;
}
#endif
