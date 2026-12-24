#pragma once
// Scene query interface v2 with its triangle and analytic providers: generation-scoped primitive references,
// primitive exclusions, reconstructed interactions, a versioned 48-byte hit record codec and an explicit adapter to
// the interface v1 SurfaceHit. scene_shader.slang includes this file, so every scene compute and ray program can opt in
// by calling these functions; the v1 operations, records and packages are unchanged. The contract is
// docs/architecture/shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2 and the authoring guide is
// docs/development/render-graph-authoring.md#query-scenes-through-interface-v2.
//
// The package's scene_interface.scene_query_providers chooses the providers at build time; the authored shader does not
// change with them. TriangleBvh, the default, walks the renderer's packed BVH in compute (ray_bvh_traversal.slang) and
// TriangleScan tests every packed triangle, its full-scan control. Analytic scans spheres and unbounded planes
// (scene_analytic.slang). Every provider answers over the closed interval [MinDistanceWorld, MaxDistanceWorld],
// whatever traversal strategy the package selects, and the nearest answer wins. Exact distance ties resolve in one
// stable order: source identity, then instance, then local feature. The order of the providers changes no result.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly Approach to Deferred
// Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ : like their buffer, a hit record stores identity
// and barycentrics and later passes reconstruct attributes; this record also binds generation, sample, slot, view
// and codec revision so a stale record fails instead of shading.

/// Logical revision of the v2 query operations (scene_query_layout.h), independent of SCENE_INTERFACE_VERSION.
static const uint SCENE_QUERY_API_VERSION = LUDUS_SCENE_QUERY_API_VERSION;
/// Primitive references one ScenePrimitiveExclusions holds.
static const uint SCENE_PRIMITIVE_EXCLUSION_CAPACITY = 2;
/// uint4 words of one SceneHitRecord and its size in bytes, the stride of a graph Buffer that stores records.
static const uint SCENE_HIT_RECORD_WORDS = LUDUS_SCENE_HIT_RECORD_WORDS;
static const uint SCENE_HIT_RECORD_BYTES = LUDUS_SCENE_HIT_RECORD_BYTES;
/// Revision of the hit record layout that EncodeSceneHitRecord writes and DecodeSceneHitRecord accepts.
static const uint SCENE_HIT_RECORD_REVISION = LUDUS_SCENE_HIT_RECORD_REVISION;
/// Representation bits this kernel's providers serve; a v2 query fails for any other bit.
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES | SCENE_REPRESENTATION_ANALYTIC;
#else
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES;
#endif
/// Words of the stable tie key GetSceneTriangleTieKey returns.
static const uint SCENE_TIE_KEY_WORDS = 4;

/// Representation tag of a ScenePrimitive.
enum ScenePrimitiveKind : uint
{
    None = LUDUS_SCENE_PRIMITIVE_KIND_NONE,         ///< No primitive: a miss, a failure or an unused exclusion.
    Triangle = LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE, ///< A packed scene triangle (GetTriangle).
    Sphere = LUDUS_SCENE_PRIMITIVE_KIND_SPHERE,     ///< An analytic sphere (GetAnalyticSurface).
    Plane = LUDUS_SCENE_PRIMITIVE_KIND_PLANE,       ///< An unbounded analytic plane (GetAnalyticSurface).
};
/// How a hit record's payload words reconstruct its interaction.
enum SceneHitCodec : uint
{
    None = LUDUS_SCENE_HIT_CODEC_NONE,         ///< No payload: a miss or a failure.
    Triangle = LUDUS_SCENE_HIT_CODEC_TRIANGLE, ///< Two words: asuint of the hit's two barycentrics.
    Sphere = LUDUS_SCENE_HIT_CODEC_SPHERE,     ///< Three words: asuint of the hit's unit local position.
    Plane = LUDUS_SCENE_HIT_CODEC_PLANE,       ///< Two words: asuint of the hit's local x and y.
};

/// A primitive of one scene generation. Kind with PrimitiveIndex is unique within Generation; InstanceIndex names
/// the scene item that owns the primitive. A reference from another generation fails every operation with
/// LUDUS_SCENE_FAILURE_HIT_RECORD instead of naming whatever primitive now has its index.
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;  ///< The owning scene item's graph instance, or SCENE_INVALID_INDEX for no primitive.
    uint PrimitiveIndex; ///< Representation-local index: the packed GetTriangle or GetAnalyticSurface index.
    uint2 Generation;    ///< SceneContext.Generation of the scene the reference belongs to.
};
/// No primitive, for an unused exclusion.
ScenePrimitive MakeEmptyScenePrimitive()
{
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::None;
    result.InstanceIndex = SCENE_INVALID_INDEX;
    result.PrimitiveIndex = SCENE_INVALID_INDEX;
    result.Generation = uint2(0);
    return result;
}
/// True when both references name the same primitive of the same generation.
bool AreScenePrimitivesEqual(ScenePrimitive first, ScenePrimitive second)
{
    return first.Kind == second.Kind && first.InstanceIndex == second.InstanceIndex &&
           first.PrimitiveIndex == second.PrimitiveIndex && all(first.Generation == second.Generation) == true;
}
/// Primitives a query ignores, such as the surface a ray leaves and the light it aims at. Exclusions name actual
/// primitives, never every primitive of an instance or material. Unused entries hold MakeEmptyScenePrimitive. A sphere
/// is one primitive: excluding it also removes its far side, so leave it in the query for rays inside it.
struct ScenePrimitiveExclusions
{
    ScenePrimitive First;
    ScenePrimitive Second;
};
/// No exclusions.
ScenePrimitiveExclusions MakeScenePrimitiveExclusions()
{
    ScenePrimitiveExclusions result;
    result.First = MakeEmptyScenePrimitive();
    result.Second = MakeEmptyScenePrimitive();
    return result;
}
/// Exclude one primitive.
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first)
{
    ScenePrimitiveExclusions result = MakeScenePrimitiveExclusions();
    result.First = first;
    return result;
}
/// Exclude two primitives.
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first, ScenePrimitive second)
{
    ScenePrimitiveExclusions result;
    result.First = first;
    result.Second = second;
    return result;
}

/// A reconstructed surface interaction. Every representation fills these attributes; representation data such as
/// triangle barycentrics is reachable only through an explicit request (TryGetInteractionTriangle, TryGetSurfaceHit).
/// SourceId and FeatureKey are stable across repacking and serve diagnostics and tie resolution, not lookups.
struct SceneInteraction
{
    Ray IncomingRay;
    ScenePrimitive Primitive;
    uint2 SourceId;      ///< Stable identity of the source instance (SurfaceHit.SourceId).
    uint FeatureKey;     ///< Stable local feature: a triangle's mesh-local primitive, or zero for an analytic surface.
    float DistanceWorld; ///< Distance along IncomingRay's unit direction, in metres.
    float3 PositionWorld;
    float3 PositionErrorWorld; ///< Conservative absolute position error per axis, in metres.
    float3 GeometricNormalWorld;
    float3 ShadingNormalWorld;
    float4 TangentWorld;
    float2 TexcoordUv;
    uint MaterialIndex;
    uint SourceMaterialIndex;
    uint MaterialSlot;
    SceneMaterialKind MaterialKind;
    uint EmitterIndex; ///< The emitter the surface belongs to, or SCENE_INVALID_INDEX.
    SceneHitCodec Codec;
    uint4 Payload; ///< The codec's reconstruction words; unused words are zero.
    bool IsFrontFace;
    bool IsValid;
};
/// One logical hit record: Header (bits, generation, sample), Identity (slot, instance, primitive, distance) and
/// Payload (codec words); scene_query_layout.h owns the layout. Store the three words in a graph Buffer with
/// SCENE_HIT_RECORD_BYTES per record and load them back in the same order. Zeroed memory decodes as unwritten.
struct SceneHitRecord
{
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
};

#include "scene_analytic.slang"

/// Stable tie key of a packed triangle: source identity high and low words, owning instance, mesh-local primitive.
uint4 GetSceneTriangleTieKey(uint triangleIndex)
{
    uint base = triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    uint2 sourceId = asuint(SceneValue(base + LUDUS_GRAPH_SOURCE_WORD).zw);
    return uint4(sourceId.y,
                 sourceId.x,
                 asuint(SceneValue(base + LUDUS_GRAPH_INSTANCE_WORD).w),
                 asuint(SceneValue(base + 2).w));
}
// A packed triangle hit of the v2 triangle provider.
struct SceneTriangleHit
{
    uint Triangle; ///< Packed triangle, or SCENE_INVALID_INDEX for a miss.
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack; ///< The traversal stack overflowed; Triangle is meaningless.
};
// The nearest hit over every provider, before reconstruction.
struct SceneProviderHit
{
    ScenePrimitiveKind Kind; ///< None for a miss.
    uint Index;              ///< Packed triangle or analytic surface.
    float DistanceWorld;
    float3 Parameters;     ///< Barycentrics in xy for a triangle; SceneAnalyticHit.PointLocal otherwise.
    bool HasExceededStack; ///< The triangle provider overflowed its stack, so a closer or blocking hit may be missing.
};
// Excluded primitives resolved to each provider's own indices.
struct SceneProviderExclusions
{
    uint2 Triangles;
    uint2 Analytics;
};
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
/// The v2 exact-distance order: the lower GetSceneTriangleTieKey wins, then the lower packed index.
struct SceneStableTieOrder : IBvhTieOrder
{
    bool IsBefore(uint candidate, uint chosen)
    {
        if (chosen == SCENE_INVALID_INDEX)
            return true;
        uint4 candidateKey = GetSceneTriangleTieKey(candidate);
        uint4 chosenKey = GetSceneTriangleTieKey(chosen);
        for (uint i = 0; i < SCENE_TIE_KEY_WORDS; ++i)
        {
            if (candidateKey[i] != chosenKey[i])
                return candidateKey[i] < chosenKey[i];
        }
        return candidate < chosen;
    }
};
#    if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
// The full-scan control: every packed triangle through the BVH provider's own intersection, coverage and tie rules.
static BvhHit ScanSceneTriangles(BvhRay ray, bool isVisibility, uint2 excludedTriangles, SceneStableTieOrder order)
{
    BvhHit result = (BvhHit)0;
    result.Triangle = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    float closestWorld = ray.MaximumDistanceWorld;
    for (uint triangle = 0; triangle < Counts.x; ++triangle)
    {
        if (any(triangle == excludedTriangles) == true)
            continue;
        float distanceWorld;
        float2 barycentric;
        if (IntersectBvhTriangle(triangle, ray, closestWorld, distanceWorld, barycentric) == false ||
            (distanceWorld == closestWorld && order.IsBefore(triangle, result.Triangle) == false) ||
            IsBvhCandidateAccepted(triangle, barycentric) == false)
            continue;
        closestWorld = distanceWorld;
        result.Triangle = triangle;
        result.DistanceWorld = distanceWorld;
        result.Barycentric = barycentric;
        if (isVisibility == true)
            return result;
    }
    return result;
}
#    endif
static SceneTriangleHit
TraceSceneTriangles(Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
    BvhRay bvhRay;
    bvhRay.OriginWorld = ray.OriginWorld;
    bvhRay.DirectionWorld = ray.DirectionWorld;
    bvhRay.MinimumDistanceWorld = ray.MinDistanceWorld;
    bvhRay.MaximumDistanceWorld = maximumDistanceWorld;
    SceneStableTieOrder order;
#    if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    BvhHit traced = ScanSceneTriangles(bvhRay, isVisibility, excludedTriangles, order);
#    else
    BvhHit traced = TraceBvhInTieOrder(bvhRay, isVisibility, excludedTriangles, order);
#    endif
    SceneTriangleHit hit;
    hit.Triangle = traced.Triangle;
    hit.DistanceWorld = traced.DistanceWorld;
    hit.Barycentric = traced.Barycentric;
    hit.HasExceededStack = traced.HasExceededStack;
    return hit;
}
#else
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
static SceneTriangleHit
TraceSceneTriangles(Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
    SceneTriangleHit hit = (SceneTriangleHit)0;
    hit.Triangle = SCENE_INVALID_INDEX;
    return hit;
}
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
/// Stable tie key of any hit primitive, comparable across representations.
static uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    return hit.Kind == ScenePrimitiveKind::Triangle ? GetSceneTriangleTieKey(hit.Index)
                                                    : GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
// True when candidate replaces chosen: closer, or first in the stable order at exactly the same distance.
static bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if (chosen.Kind == ScenePrimitiveKind::None || candidate.DistanceWorld < chosen.DistanceWorld)
        return true;
    return candidate.DistanceWorld == chosen.DistanceWorld &&
           IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true;
}
// Fold the analytic provider's answer into inoutHit.
static void
ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if ((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0 ||
        (isVisibility == true && inoutHit.Kind != ScenePrimitiveKind::None))
        return;
    const float maximumWorld =
        inoutHit.Kind == ScenePrimitiveKind::None ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    const SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
        return;
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
        inoutHit = candidate;
}
#endif
// Visit the kernel's providers in the package's order and keep the nearest answer, or stop at the first blocker of a
// visibility query. Each later provider only searches up to the hit kept so far.
static SceneProviderHit
TraceSceneProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
    SceneProviderHit result = (SceneProviderHit)0;
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER) && defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
    if ((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) != 0 &&
        (isVisibility == false || result.Kind == ScenePrimitiveKind::None))
    {
        const float maximumWorld =
            result.Kind == ScenePrimitiveKind::None ? ray.MaxDistanceWorld : result.DistanceWorld;
        const SceneTriangleHit traced = TraceSceneTriangles(ray, maximumWorld, isVisibility, exclusions.Triangles);
        result.HasExceededStack = traced.HasExceededStack;
        if (traced.HasExceededStack == false && traced.Triangle != SCENE_INVALID_INDEX)
        {
            SceneProviderHit candidate = result;
            candidate.Kind = ScenePrimitiveKind::Triangle;
            candidate.Index = traced.Triangle;
            candidate.DistanceWorld = traced.DistanceWorld;
            candidate.Parameters = float3(traced.Barycentric, 0);
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
            if (IsSceneHitCloser(scene, candidate, result) == true)
                result = candidate;
#else
            result = candidate;
#endif
        }
    }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER) && !defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
    return result;
}
// The interface version and a view this build can serve; latches the failure otherwise.
static bool IsSceneQueryViewServed(SceneContext scene, inout RayQueryContext queries)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    bool hasProvider = true;
#else
    bool hasProvider = false;
#endif
    if (scene.Version != SCENE_INTERFACE_VERSION || hasProvider == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return false;
    }
    if ((scene.Representations & ~SCENE_QUERY_KNOWN_REPRESENTATIONS) != 0)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return false;
    }
    return true;
}
// A current triangle reference: this generation, an in-range index and the owning instance its triangle records.
static bool IsSceneTrianglePrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    return primitive.Kind == ScenePrimitiveKind::Triangle && all(primitive.Generation == scene.Generation) == true &&
           primitive.PrimitiveIndex < Counts.x &&
           asuint(
               SceneValue(primitive.PrimitiveIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GRAPH_INSTANCE_WORD).w) ==
               primitive.InstanceIndex;
}
// A current analytic reference: this generation, an in-range index of the same shape and its owning instance.
static bool IsSceneAnalyticPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if ((primitive.Kind != ScenePrimitiveKind::Sphere && primitive.Kind != ScenePrimitiveKind::Plane) ||
        all(primitive.Generation == scene.Generation) == false)
        return false;
    const SceneAnalyticSurface surface = GetAnalyticSurface(scene, primitive.PrimitiveIndex);
    return surface.IsValid == true && uint(surface.Kind) == uint(primitive.Kind) &&
           surface.InstanceIndex == primitive.InstanceIndex;
}
// Resolve one exclusion to a provider index, SCENE_INVALID_INDEX for the other provider; latch HitRecord otherwise.
static bool TryResolveSceneExclusion(SceneContext scene,
                                     inout RayQueryContext queries,
                                     ScenePrimitive primitive,
                                     out uint outTriangle,
                                     out uint outAnalytic)
{
    outTriangle = SCENE_INVALID_INDEX;
    outAnalytic = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
        return true;
    if (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true)
    {
        outTriangle = primitive.PrimitiveIndex;
        return true;
    }
    if (IsSceneAnalyticPrimitiveCurrent(scene, primitive) == true)
    {
        outAnalytic = primitive.PrimitiveIndex;
        return true;
    }
    FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
    return false;
}
static bool TryResolveSceneExclusions(SceneContext scene,
                                      inout RayQueryContext queries,
                                      ScenePrimitiveExclusions exclusions,
                                      out SceneProviderExclusions outExclusions)
{
    outExclusions.Triangles = uint2(SCENE_INVALID_INDEX);
    outExclusions.Analytics = uint2(SCENE_INVALID_INDEX);
    uint2 first;
    uint2 second;
    if (TryResolveSceneExclusion(scene, queries, exclusions.First, first.x, first.y) == false ||
        TryResolveSceneExclusion(scene, queries, exclusions.Second, second.x, second.y) == false)
        return false;
    outExclusions.Triangles = uint2(first.x, second.x);
    outExclusions.Analytics = uint2(first.y, second.y);
    return true;
}
// The interaction of a triangle hit, reconstructed exactly as GetSurfaceHit does for v1 consumers.
static SceneInteraction MakeSceneTriangleInteraction(SceneContext scene,
                                                     uint triangleIndex,
                                                     float2 barycentric,
                                                     Ray incomingRay,
                                                     float distanceWorld,
                                                     bool isFrontFace)
{
    SceneInteraction result = (SceneInteraction)0;
    SurfaceHit hit = GetSurfaceHit(scene, triangleIndex, barycentric);
    if (hit.IsValid == false)
        return result;
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind::Triangle;
    result.Primitive.InstanceIndex = hit.InstanceIndex;
    result.Primitive.PrimitiveIndex = triangleIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = hit.SourceId;
    result.FeatureKey = hit.Primitive;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = hit.PositionWorld;
    result.PositionErrorWorld = hit.PositionErrorWorld;
    result.GeometricNormalWorld = hit.GeometricNormalWorld;
    result.ShadingNormalWorld = hit.ShadingNormalWorld;
    result.TangentWorld = hit.TangentWorld;
    result.TexcoordUv = hit.TexcoordUv;
    result.MaterialIndex = hit.MaterialIndex;
    result.SourceMaterialIndex = hit.SourceMaterialIndex;
    result.MaterialSlot = hit.MaterialSlot;
    result.MaterialKind = hit.MaterialKind;
    result.EmitterIndex = hit.EmitterIndex;
    result.Codec = SceneHitCodec::Triangle;
    result.Payload = uint4(asuint(barycentric), 0, 0);
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
// The tangent of a sphere's longitude at a unit local position: +X at the poles, where longitude is undefined.
static float3 GetSceneSphereTangentLocal(float3 positionLocal)
{
    const float3 tangentLocal = float3(-positionLocal.y, positionLocal.x, 0);
    return dot(tangentLocal, tangentLocal) > SCENE_ANALYTIC_UNIT_TOLERANCE ? tangentLocal : float3(1, 0, 0);
}
// Longitude over [0, 1) from local +X towards +Y, then colatitude over [0, 1] from local +Z.
static float2 GetSceneSphereTexcoordUv(float3 positionLocal)
{
    const bool isPole = dot(positionLocal.xy, positionLocal.xy) <= SCENE_ANALYTIC_UNIT_TOLERANCE;
    const float longitude = isPole == true ? 0 : atan2(positionLocal.y, positionLocal.x) / (2 * PI);
    return float2(longitude < 0 ? longitude + 1 : longitude, acos(clamp(positionLocal.z, -1.0, 1.0)) / PI);
}
// The interaction of an analytic hit. The normal is the inverse transpose of the surface's transform applied to the
// local outward normal, so an uneven or mirroring transform keeps the front side. Nothing refers to a triangle.
static SceneInteraction MakeSceneAnalyticInteraction(SceneContext scene,
                                                     uint analyticIndex,
                                                     float3 positionLocal,
                                                     Ray incomingRay,
                                                     float distanceWorld,
                                                     bool isFrontFace)
{
    SceneInteraction result = (SceneInteraction)0;
    const SceneAnalyticSurface surface = GetAnalyticSurface(scene, analyticIndex);
    if (surface.IsValid == false)
        return result;
    const bool isSphere = surface.Kind == SceneAnalyticKind::Sphere;
    const float3 normalLocal = isSphere == true ? positionLocal : float3(0, 0, 1);
    const float3 normalWorld = NormalizeOrZero(mul(normalLocal, surface.WorldToLocal));
    const float3 tangentLocal = isSphere == true ? GetSceneSphereTangentLocal(positionLocal) : float3(1, 0, 0);
    float3 tangentWorld = mul(surface.LocalToWorld, tangentLocal);
    tangentWorld = NormalizeOrZero(tangentWorld - normalWorld * dot(normalWorld, tangentWorld));
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind(uint(surface.Kind));
    result.Primitive.InstanceIndex = surface.InstanceIndex;
    result.Primitive.PrimitiveIndex = analyticIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = surface.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = surface.OriginWorld + mul(surface.LocalToWorld, positionLocal);
    result.PositionErrorWorld = max((mul(abs(surface.LocalToWorld), abs(positionLocal)) + abs(surface.OriginWorld)) *
                                        SCENE_ANALYTIC_POSITION_ROUNDING,
                                    float3(SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD));
    result.GeometricNormalWorld = normalWorld;
    result.ShadingNormalWorld = normalWorld;
    result.TangentWorld = float4(tangentWorld, 1);
    result.TexcoordUv = isSphere == true ? GetSceneSphereTexcoordUv(positionLocal) : positionLocal.xy;
    result.MaterialIndex = surface.MaterialIndex;
    result.SourceMaterialIndex = surface.SourceMaterialIndex;
    result.MaterialKind = surface.MaterialKind;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.Codec = isSphere == true ? SceneHitCodec::Sphere : SceneHitCodec::Plane;
    result.Payload = isSphere == true ? uint4(asuint(positionLocal), 0) : uint4(asuint(positionLocal.xy), 0, 0);
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
// True for a view that this kernel serves and that admits the representation.
static bool IsSceneRepresentationAdmitted(SceneContext scene, uint representation)
{
    return (scene.Representations & ~SCENE_QUERY_KNOWN_REPRESENTATIONS) == 0 &&
           (scene.Representations & representation) != 0;
}
// Apply the same analytic contract before packing, after unpacking and at direct interaction consumers.
static bool IsSceneAnalyticHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if (IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_ANALYTIC) == false ||
        isfinite(distanceWorld) == false || distanceWorld < 0 ||
        IsSceneAnalyticPrimitiveCurrent(scene, primitive) == false)
        return false;
    const float3 positionLocal = asfloat(payload.xyz);
    if (primitive.Kind == ScenePrimitiveKind::Plane)
        return all(payload.zw == uint2(0)) == true && all(isfinite(positionLocal.xy)) == true;
    return payload.w == 0 && all(isfinite(positionLocal)) == true &&
           abs(dot(positionLocal, positionLocal) - 1) <= SCENE_ANALYTIC_UNIT_TOLERANCE;
}
// The payload's local position: a plane's stored x and y, or a sphere's three words.
static float3 GetSceneAnalyticPayloadPosition(ScenePrimitiveKind kind, uint4 payload)
{
    return kind == ScenePrimitiveKind::Plane ? float3(asfloat(payload.xy), 0) : asfloat(payload.xyz);
}
// Apply the same triangle contract before packing, after unpacking and at direct interaction consumers.
static bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_TRIANGLES) == true &&
           isfinite(distanceWorld) == true && distanceWorld >= 0 && all(payload.zw == uint2(0)) == true &&
           all(isfinite(barycentric)) == true && all(barycentric >= 0) == true && barycentric.x + barycentric.y <= 1 &&
           IsSceneTrianglePrimitiveCurrent(scene, primitive) == true;
}
// The packed triangle and barycentrics of a current, well-formed triangle interaction, without failing.
static bool IsSceneTriangleInteractionCurrent(SceneContext scene,
                                              SceneInteraction interaction,
                                              out uint outTriangle,
                                              out float2 outBarycentric)
{
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0);
    if (interaction.IsValid == false || interaction.Codec != SceneHitCodec::Triangle ||
        IsSceneTriangleHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == false)
        return false;
    outTriangle = interaction.Primitive.PrimitiveIndex;
    outBarycentric = asfloat(interaction.Payload.xy);
    return true;
}
// A current, well-formed interaction of any admitted representation, whose codec matches its primitive.
static bool IsSceneInteractionCurrent(SceneContext scene, SceneInteraction interaction)
{
    uint triangleIndex;
    float2 barycentric;
    if (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true)
        return true;
    const bool hasAnalyticCodec =
        (interaction.Codec == SceneHitCodec::Sphere && interaction.Primitive.Kind == ScenePrimitiveKind::Sphere) ||
        (interaction.Codec == SceneHitCodec::Plane && interaction.Primitive.Kind == ScenePrimitiveKind::Plane);
    return interaction.IsValid == true && hasAnalyticCodec == true &&
           IsSceneAnalyticHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) ==
               true;
}
// Admit an interaction for a consumer, latching InvalidArgument for an invalid or empty interaction, HitRecord for
// another generation, an unknown representation or codec or malformed data.
static bool RequireSceneInteraction(SceneContext scene, inout RayQueryContext queries, SceneInteraction interaction)
{
    if (queries.HasFailed == true || IsSceneQueryViewServed(scene, queries) == false)
        return false;
    if (interaction.IsValid == false || interaction.Primitive.Kind == ScenePrimitiveKind::None)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return false;
    }
    if (IsSceneInteractionCurrent(scene, interaction) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return false;
    }
    return true;
}
static bool IsSceneAnalyticInteraction(SceneInteraction interaction)
{
    return interaction.Primitive.Kind == ScenePrimitiveKind::Sphere ||
           interaction.Primitive.Kind == ScenePrimitiveKind::Plane;
}

/// Trace the closest accepted surface over the closed interval [ray.MinDistanceWorld, ray.MaxDistanceWorld], skipping
/// the excluded primitives. A masked-out front hit lets a farther hit through; exact distance ties resolve by stable
/// source identity, instance and local feature. One logical query charges one surface query, whatever the providers.
/// Returns Surface with outInteraction, Miss (also for a view that admits no representation), or Failure with
/// queries latched: InterfaceVersion, an unknown view bit (InvalidArgument), SurfaceBudget, InvalidRay, an exclusion
/// from another generation or of an unknown representation (HitRecord) or an exhausted traversal stack (Traversal).
SceneQuery TraceClosestInteraction(SceneContext scene,
                                   inout RayQueryContext queries,
                                   Ray ray,
                                   ScenePrimitiveExclusions exclusions,
                                   out SceneInteraction outInteraction)
{
    outInteraction = (SceneInteraction)0;
    if (queries.HasFailed == true || IsSceneQueryViewServed(scene, queries) == false)
        return SceneQuery::Failure;
    if (queries.SurfaceQueries >= queries.MaximumSurfaceQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SURFACE_BUDGET);
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, queries, exclusions, excluded) == false)
        return SceneQuery::Failure;
    queries.SurfaceQueries += 1;
    SceneProviderHit hit = TraceSceneProviders(scene, ray, false, excluded);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
        return SceneQuery::Miss;
    if (hit.Kind == ScenePrimitiveKind::Triangle)
        outInteraction =
            MakeSceneTriangleInteraction(scene, hit.Index, hit.Parameters.xy, ray, hit.DistanceWorld, false);
    else
        outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0;
    return SceneQuery::Surface;
}
/// TraceClosestInteraction without exclusions.
SceneQuery
TraceClosestInteraction(SceneContext scene, inout RayQueryContext queries, Ray ray, out SceneInteraction outInteraction)
{
    return TraceClosestInteraction(scene, queries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
/// Test opaque visibility over the closed segment [segment.MinDistanceWorld, segment.MaxDistanceWorld]. Any certified
/// blocker, an accepted hit of an admitted representation that is not excluded, returns Surface; a clear segment
/// returns Miss. Charges one visibility query. Failure latches like TraceClosestInteraction, with VisibilityBudget.
SceneQuery
TestRayVisibility(SceneContext scene, inout RayQueryContext queries, Ray segment, ScenePrimitiveExclusions exclusions)
{
    if (queries.HasFailed == true || IsSceneQueryViewServed(scene, queries) == false)
        return SceneQuery::Failure;
    if (queries.VisibilityQueries >= queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(segment) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, queries, exclusions, excluded) == false)
        return SceneQuery::Failure;
    queries.VisibilityQueries += 1;
    SceneProviderHit hit = TraceSceneProviders(scene, segment, true, excluded);
    // One certified blocker decides the segment, whichever provider found it; a clear answer needs every provider.
    if (hit.Kind != ScenePrimitiveKind::None)
        return SceneQuery::Surface;
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    return SceneQuery::Miss;
}
/// The ray that leaves an interaction toward directionWorld (unit), offset from the surface by its conservative
/// position error so it cannot hit the surface it leaves; the interval is [0, maximumDistanceWorld]. An invalid,
/// stale or malformed interaction latches InvalidArgument or HitRecord and returns a zero ray.
Ray SpawnInteractionRay(SceneContext scene,
                        inout RayQueryContext queries,
                        SceneInteraction interaction,
                        float3 directionWorld,
                        float maximumDistanceWorld)
{
    Ray ray = (Ray)0;
    if (RequireSceneInteraction(scene, queries, interaction) == false)
        return ray;
    ray.OriginWorld = OffsetPositionByErrorWorld(interaction.PositionWorld,
                                                 interaction.GeometricNormalWorld,
                                                 interaction.PositionErrorWorld,
                                                 directionWorld);
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
/// Test visibility from an interaction to an incident light sample with TestRayVisibility, building the segment as
/// TestVisibility does from a SurfaceHit: the origin leaves the receiver toward the light and a mesh endpoint is offset
/// back toward the receiver. In a view with analytic surfaces the segment to an infinite light continues past the
/// scene bounds, where an unbounded plane can still block it. Charges one visibility query. A sample without HasSample
/// latches LightSample.
SceneQuery TestInteractionVisibility(SceneContext scene,
                                     inout RayQueryContext queries,
                                     SceneInteraction receiver,
                                     IncidentLightSample light,
                                     ScenePrimitiveExclusions exclusions)
{
    Ray leaving = SpawnInteractionRay(scene, queries, receiver, light.DirectionWorld, 0);
    if (queries.HasFailed == true)
        return SceneQuery::Failure;
    if (light.HasSample == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
        return SceneQuery::Failure;
    }
    Ray shadow = MakeSceneShadowRay(leaving.OriginWorld, light);
    if (light.HasFiniteEndpoint == false && (scene.Representations & SCENE_REPRESENTATION_ANALYTIC) != 0)
        shadow.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    return TestRayVisibility(scene, queries, shadow, exclusions);
}
/// Explicit triangle access: the packed triangle and barycentrics of a current triangle interaction. Returns false
/// without failing for any other interaction; a procedural primitive has no triangle to report.
bool TryGetInteractionTriangle(SceneContext scene,
                               SceneInteraction interaction,
                               out uint outTriangleIndex,
                               out float2 outBarycentric)
{
    return IsSceneTriangleInteractionCurrent(scene, interaction, outTriangleIndex, outBarycentric);
}
/// Adapt a triangle interaction to the interface v1 SurfaceHit, for the v1 material, light and sampling operations.
/// A primitive of a representation other than triangles latches InterfaceVersion: v1 cannot represent it, and the
/// adapter never invents a triangle. Invalid, stale or malformed interactions latch InvalidArgument or HitRecord.
bool TryGetSurfaceHit(SceneContext scene,
                      inout RayQueryContext queries,
                      SceneInteraction interaction,
                      out SurfaceHit outHit)
{
    outHit = (SurfaceHit)0;
    if (queries.HasFailed == true)
        return false;
    if (interaction.IsValid == true && interaction.Primitive.Kind != ScenePrimitiveKind::None &&
        interaction.Primitive.Kind != ScenePrimitiveKind::Triangle)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return false;
    }
    uint triangleIndex;
    float2 barycentric;
    if (RequireSceneInteraction(scene, queries, interaction) == false ||
        IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == false)
        return false;
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
/// The material at an interaction, as EvaluateMaterial gives for the equivalent SurfaceHit. An analytic surface uses
/// its material's constant parameters with the interaction's normal and tangent; preparation admits only untextured,
/// opaque, non-emissive materials for it. An invalid, stale or malformed interaction latches InvalidArgument or
/// HitRecord and returns a material with IsValid false.
MaterialSample
EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext queries, SceneInteraction interaction)
{
    if (IsSceneAnalyticInteraction(interaction) == true)
    {
        if (RequireSceneInteraction(scene, queries, interaction) == false)
            return (MaterialSample)0;
        MaterialSample material = GetMaterial(scene, interaction.MaterialIndex);
        material.ShadingNormalWorld = interaction.ShadingNormalWorld;
        material.TangentWorld = interaction.TangentWorld;
        return material;
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, queries, interaction, hit) == false)
        return (MaterialSample)0;
    return EvaluateMaterial(scene, hit);
}
/// Emitted radiance leaving an interaction toward directionAwayWorld, as EvaluateEmission gives for the equivalent
/// SurfaceHit. An analytic surface emits nothing. An invalid, stale or malformed interaction latches InvalidArgument
/// or HitRecord and returns zero.
float3 EvaluateInteractionEmission(SceneContext scene,
                                   inout RayQueryContext queries,
                                   SceneInteraction interaction,
                                   float3 directionAwayWorld)
{
    if (IsSceneAnalyticInteraction(interaction) == true)
    {
        RequireSceneInteraction(scene, queries, interaction);
        return float3(0);
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, queries, interaction, hit) == false)
        return float3(0);
    return EvaluateEmission(scene, hit, directionAwayWorld);
}
/// EvaluateLightAlongRay for the result of a v2 closest query: the emission or background a continuation ray reaches
/// and the density with which SampleLight would have proposed it, for MIS. An analytic surface is no light, so its
/// result is zero. A failed query, or an invalid, stale or malformed interaction, gives zero.
RayLightEvaluation EvaluateInteractionLightAlongRay(SceneContext scene,
                                                    inout RayQueryContext queries,
                                                    float3 receiverPositionWorld,
                                                    float3 directionWorld,
                                                    SceneQuery status,
                                                    SceneInteraction endpoint,
                                                    LightSelectionPolicy policy)
{
    SurfaceHit hit = (SurfaceHit)0;
    if (status == SceneQuery::Surface)
    {
        if (IsSceneAnalyticInteraction(endpoint) == true)
        {
            RequireSceneInteraction(scene, queries, endpoint);
            return (RayLightEvaluation)0;
        }
        if (TryGetSurfaceHit(scene, queries, endpoint, hit) == false)
            return (RayLightEvaluation)0;
    }
    return EvaluateLightAlongRay(scene, receiverPositionWorld, directionWorld, status, hit, policy);
}
/// Primitive reference of a SurfaceHit from a v1 query or GetSurfaceHit, for v2 exclusions; empty for an invalid hit.
ScenePrimitive GetSurfaceHitPrimitive(SceneContext scene, SurfaceHit hit)
{
    if (hit.IsValid == false || hit.TriangleIndex >= Counts.x)
        return MakeEmptyScenePrimitive();
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::Triangle;
    result.InstanceIndex = hit.InstanceIndex;
    result.PrimitiveIndex = hit.TriangleIndex;
    result.Generation = scene.Generation;
    return result;
}

// Payload words a codec stores; zero for a miss, a failure and an unknown codec.
static uint GetSceneCodecPayloadWords(uint codec)
{
    if (codec == LUDUS_SCENE_HIT_CODEC_SPHERE)
        return LUDUS_SCENE_HIT_SPHERE_PAYLOAD_WORDS;
    if (codec == LUDUS_SCENE_HIT_CODEC_PLANE)
        return LUDUS_SCENE_HIT_PLANE_PAYLOAD_WORDS;
    return codec == LUDUS_SCENE_HIT_CODEC_TRIANGLE ? LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS : 0;
}
// The primitive kind a stored codec implies; None for an unknown codec.
static ScenePrimitiveKind GetSceneCodecPrimitiveKind(uint codec)
{
    if (codec == LUDUS_SCENE_HIT_CODEC_SPHERE)
        return ScenePrimitiveKind::Sphere;
    if (codec == LUDUS_SCENE_HIT_CODEC_PLANE)
        return ScenePrimitiveKind::Plane;
    return codec == LUDUS_SCENE_HIT_CODEC_TRIANGLE ? ScenePrimitiveKind::Triangle : ScenePrimitiveKind::None;
}
/// Encode the result of a query for a later pass of the same frame. sampleIndex and slot (for example the launch
/// pixel or a path vertex) bind the record to where it is stored; the view, generation and codec revision bind it to
/// the scene. An unsupported view or a Surface result with a stale or malformed interaction is stored as a
/// failure. Charges no query.
SceneHitRecord
EncodeSceneHitRecord(SceneContext scene, uint sampleIndex, uint slot, SceneQuery result, SceneInteraction interaction)
{
    // Kind is implicit in the codec. Validate the full tags and payload before narrowing any fields.
    bool isSupportedView =
        scene.Version == SCENE_INTERFACE_VERSION && (scene.Representations & ~SCENE_QUERY_KNOWN_REPRESENTATIONS) == 0;
    bool isSurface = isSupportedView == true && result == SceneQuery::Surface &&
                     IsSceneInteractionCurrent(scene, interaction) == true;
    SceneQuery stored = isSurface == true                                       ? SceneQuery::Surface
                        : isSupportedView == true && result == SceneQuery::Miss ? SceneQuery::Miss
                                                                                : SceneQuery::Failure;
    uint codec = isSurface == true ? uint(interaction.Codec) : LUDUS_SCENE_HIT_CODEC_NONE;
    uint payloadWords = GetSceneCodecPayloadWords(codec);
    SceneHitRecord record;
    record.Header = uint4(
        SCENE_HIT_RECORD_REVISION | (uint(stored) << LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT) |
            (codec << LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT) | (payloadWords << LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT) |
            (isSurface == true && interaction.IsFrontFace == true ? LUDUS_SCENE_HIT_HEADER_FRONT_FACE : 0) |
            ((scene.Representations & LUDUS_SCENE_HIT_HEADER_VIEW_MASK) << LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT),
        scene.Generation,
        sampleIndex);
    record.Identity = uint4(slot, SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0);
    record.Payload = uint4(0);
    if (isSurface == true)
    {
        record.Identity.yzw = uint3(interaction.Primitive.InstanceIndex,
                                    interaction.Primitive.PrimitiveIndex,
                                    asuint(interaction.DistanceWorld));
        record.Payload = interaction.Payload;
    }
    return record;
}
/// Validate and decode a record that EncodeSceneHitRecord wrote for this sampleIndex and slot, reconstructing the
/// interaction with incomingRay, the reader's ray (its direction is not validated). Returns Surface, Miss, or Failure
/// with queries latched: StoredRecord for an unwritten (zero) record, another sample or slot, or a stored failure;
/// HitRecord for another generation or view, an unknown revision, result, codec or primitive, a wrong payload count,
/// nonzero reserved or unused bits, or an out-of-range identity, distance or payload. Charges no query; a stale or
/// failed record never decodes as a miss.
SceneQuery DecodeSceneHitRecord(SceneContext scene,
                                inout RayQueryContext queries,
                                SceneHitRecord record,
                                uint sampleIndex,
                                uint slot,
                                Ray incomingRay,
                                out SceneInteraction outInteraction)
{
    outInteraction = (SceneInteraction)0;
    if (queries.HasFailed == true || IsSceneQueryViewServed(scene, queries) == false)
        return SceneQuery::Failure;
    uint header = record.Header.x;
    uint revision = header & LUDUS_SCENE_HIT_HEADER_REVISION_MASK;
    if (revision == 0 || record.Header.w != sampleIndex || record.Identity.x != slot)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORED_RECORD);
        return SceneQuery::Failure;
    }
    uint view = (header >> LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT) & LUDUS_SCENE_HIT_HEADER_VIEW_MASK;
    if (revision != SCENE_HIT_RECORD_REVISION || (header & LUDUS_SCENE_HIT_HEADER_RESERVED_BITS) != 0 ||
        any(record.Header.yz != scene.Generation) == true ||
        view != (scene.Representations & LUDUS_SCENE_HIT_HEADER_VIEW_MASK))
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return SceneQuery::Failure;
    }
    uint result = (header >> LUDUS_SCENE_HIT_HEADER_RESULT_SHIFT) & LUDUS_SCENE_HIT_HEADER_RESULT_MASK;
    uint codec = (header >> LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT) & LUDUS_SCENE_HIT_HEADER_CODEC_MASK;
    uint payloadWords = (header >> LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT) & LUDUS_SCENE_HIT_HEADER_PAYLOAD_MASK;
    bool isFrontFace = (header & LUDUS_SCENE_HIT_HEADER_FRONT_FACE) != 0;
    if (result == uint(SceneQuery::Failure))
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORED_RECORD);
        return SceneQuery::Failure;
    }
    if (result == uint(SceneQuery::Miss))
    {
        if (codec != LUDUS_SCENE_HIT_CODEC_NONE || payloadWords != 0 || isFrontFace == true ||
            any(record.Identity.yzw != uint3(SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0)) == true ||
            any(record.Payload != uint4(0)) == true)
        {
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
            return SceneQuery::Failure;
        }
        return SceneQuery::Miss;
    }
    ScenePrimitive primitive;
    primitive.Kind = GetSceneCodecPrimitiveKind(codec);
    primitive.InstanceIndex = record.Identity.y;
    primitive.PrimitiveIndex = record.Identity.z;
    primitive.Generation = scene.Generation;
    float distanceWorld = asfloat(record.Identity.w);
    const bool isTriangle = primitive.Kind == ScenePrimitiveKind::Triangle;
    const bool isHitValid = isTriangle == true
                                ? IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload)
                                : IsSceneAnalyticHitValid(scene, primitive, distanceWorld, record.Payload);
    if (result != uint(SceneQuery::Surface) || primitive.Kind == ScenePrimitiveKind::None ||
        payloadWords != GetSceneCodecPayloadWords(codec) || isHitValid == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return SceneQuery::Failure;
    }
    if (isTriangle == true)
        outInteraction = MakeSceneTriangleInteraction(scene,
                                                      primitive.PrimitiveIndex,
                                                      asfloat(record.Payload.xy),
                                                      incomingRay,
                                                      distanceWorld,
                                                      isFrontFace);
    else
        outInteraction = MakeSceneAnalyticInteraction(scene,
                                                      primitive.PrimitiveIndex,
                                                      GetSceneAnalyticPayloadPosition(primitive.Kind, record.Payload),
                                                      incomingRay,
                                                      distanceWorld,
                                                      isFrontFace);
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
