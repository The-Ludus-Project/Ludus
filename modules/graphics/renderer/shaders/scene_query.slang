// Generated from scene_query.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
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
// Analytic spheres and unbounded planes, and their provider.
// A packed triangle hit of the v2 triangle provider.
// The nearest hit over every provider, before reconstruction.
// Excluded primitives resolved to each provider's own indices.
// The full-scan control: every packed triangle through the BVH provider's own intersection, coverage and tie rules.
// Triangles come in ascending order, so the lower packed index already wins between equal keys.
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
// True when candidate replaces chosen: closer, or first in the stable order at exactly the same distance.
// Fold the analytic provider's answer into hit.
// Visit the kernel's providers in the package's order and keep the nearest answer, or stop at the first blocker of a
// visibility query. Each later provider only searches up to the hit kept so far.
// The interface version and a view this build can serve; latches the failure otherwise.
// A current triangle reference: this generation, an in-range index and the owning instance its triangle records.
// A current analytic reference: this generation, an in-range index of the same shape and its owning instance.
// Resolve one exclusion to a provider index, SCENE_INVALID_INDEX for the other provider; latch HitRecord otherwise.
// The interaction of a triangle hit, reconstructed exactly as GetSurfaceHit does for v1 consumers.
// The tangent of a sphere's longitude at a unit local position: +X at the poles, where longitude is undefined.
// Longitude over [0, 1) from local +X towards +Y, then colatitude over [0, 1] from local +Z.
// The interaction of an analytic hit. The normal is the inverse transpose of the surface's transform applied to the
// local outward normal, so an uneven or mirroring transform keeps the front side. Nothing refers to a triangle.
// True for a view that this kernel serves and that admits the representation.
// Apply the same analytic contract before packing, after unpacking and at direct interaction consumers.
// The payload's local position: a plane's stored x and y, or a sphere's three words.
// Apply the same triangle contract before packing, after unpacking and at direct interaction consumers.
// The packed triangle and barycentrics of a current, well-formed triangle interaction, without failing.
// A current, well-formed interaction of any admitted representation, whose codec matches its primitive.
// Admit an interaction for a consumer, latching InvalidArgument for an invalid or empty interaction, HitRecord for
// another generation, an unknown representation or codec or malformed data.
// Payload words a codec stores; zero for a miss, a failure and an unknown codec.
// The primitive kind a stored codec implies; None for an unknown codec.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "scene_analytic.slang"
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
static
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
BvhHit LudusSceneQueryZero0()
{
    BvhHit value;
    value.Triangle = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.HasExceededStack = false;
    return value;
}
SceneProviderHit LudusSceneQueryZero1()
#else
SceneProviderHit LudusSceneQueryZero0()
#endif
#else
SceneTriangleHit LudusSceneQueryZero0()
{
    SceneTriangleHit value;
    value.Triangle = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.HasExceededStack = false;
    return value;
}
SceneProviderHit LudusSceneQueryZero1()
#endif
{
    SceneProviderHit value;
    value.Kind = ScenePrimitiveKind(0u);
    value.Index = 0u;
    value.DistanceWorld = 0.0f;
    value.Parameters = float3(0.0f);
    value.HasExceededStack = false;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
SceneProviderExclusions LudusSceneQueryZero2()
#else
SceneProviderExclusions LudusSceneQueryZero1()
#endif
#else
SceneProviderExclusions LudusSceneQueryZero2()
#endif
{
    SceneProviderExclusions value;
    value.Triangles = uint2(0u);
    value.Analytics = uint2(0u);
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
Ray LudusSceneQueryZero3()
#else
Ray LudusSceneQueryZero2()
#endif
#else
Ray LudusSceneQueryZero3()
#endif
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
ScenePrimitive LudusSceneQueryZero4()
#else
ScenePrimitive LudusSceneQueryZero3()
#endif
#else
ScenePrimitive LudusSceneQueryZero4()
#endif
{
    ScenePrimitive value;
    value.Kind = ScenePrimitiveKind(0u);
    value.InstanceIndex = 0u;
    value.PrimitiveIndex = 0u;
    value.Generation = uint2(0u);
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
SceneInteraction LudusSceneQueryZero5()
#else
SceneInteraction LudusSceneQueryZero4()
#endif
#else
SceneInteraction LudusSceneQueryZero5()
#endif
{
    SceneInteraction value;
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    value.IncomingRay = LudusSceneQueryZero3();
    value.Primitive = LudusSceneQueryZero4();
#else
    value.IncomingRay = LudusSceneQueryZero2();
    value.Primitive = LudusSceneQueryZero3();
#endif
#else
    value.IncomingRay = LudusSceneQueryZero3();
    value.Primitive = LudusSceneQueryZero4();
#endif
    value.SourceId = uint2(0u);
    value.FeatureKey = 0u;
    value.DistanceWorld = 0.0f;
    value.PositionWorld = float3(0.0f);
    value.PositionErrorWorld = float3(0.0f);
    value.GeometricNormalWorld = float3(0.0f);
    value.ShadingNormalWorld = float3(0.0f);
    value.TangentWorld = float4(0.0f);
    value.TexcoordUv = float2(0.0f);
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialSlot = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.EmitterIndex = 0u;
    value.Codec = SceneHitCodec(0u);
    value.Payload = uint4(0u);
    value.IsFrontFace = false;
    value.IsValid = false;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
SurfaceHit LudusSceneQueryZero6()
#else
SurfaceHit LudusSceneQueryZero5()
#endif
#else
SurfaceHit LudusSceneQueryZero6()
#endif
{
    SurfaceHit value;
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    value.IncomingRay = LudusSceneQueryZero3();
#else
    value.IncomingRay = LudusSceneQueryZero2();
#endif
#else
    value.IncomingRay = LudusSceneQueryZero3();
#endif
    value.PositionWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.PositionErrorWorld = float3(0.0f);
    value.GeometricNormalWorld = float3(0.0f);
    value.ShadingNormalWorld = float3(0.0f);
    value.TangentWorld = float4(0.0f);
    value.TriangleIndex = 0u;
    value.Primitive = 0u;
    value.InstanceIndex = 0u;
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialSlot = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.EmitterIndex = 0u;
    value.SourceId = uint2(0u);
    value.Barycentric = float2(0.0f);
    value.TexcoordUv = float2(0.0f);
    value.IsFrontFace = false;
    value.IsValid = false;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
MaterialSample LudusSceneQueryZero7()
#else
MaterialSample LudusSceneQueryZero6()
#endif
#else
MaterialSample LudusSceneQueryZero7()
#endif
{
    MaterialSample value;
    value.Model = MaterialModel(0u);
    value.ProgramOffset = 0u;
    value.Eta = float3(0.0f);
    value.K = float3(0.0f);
    value.AlphaU = 0.0f;
    value.AlphaV = 0.0f;
    value.CoatingEta = 0.0f;
    value.CoatingThickness = 0.0f;
    value.IndexSpectrum = ConductorSpectrum(0u);
    value.BaseColor = float3(0.0f);
    value.Metallic = 0.0f;
    value.Roughness = 0.0f;
    value.Emission = float3(0.0f);
    value.ShadingNormalWorld = float3(0.0f);
    value.TangentWorld = float4(0.0f);
    value.IsEmissionTwoSided = false;
    value.TexcoordTransformUv = float4(0.0f);
    value.NormalScaleTangent = 0.0f;
    value.HasColorMap = false;
    value.HasSurfaceMap = false;
    value.HasEmissionMap = false;
    value.IsValid = false;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
RayLightEvaluation LudusSceneQueryZero8()
#else
RayLightEvaluation LudusSceneQueryZero7()
#endif
#else
RayLightEvaluation LudusSceneQueryZero8()
#endif
{
    RayLightEvaluation value;
    value.Radiance = float3(0.0f);
    value.SelectionPmf = 0.0f;
    value.ConditionalPdfSolidAngle = 0.0f;
    return value;
}
#line 209 "scene_query.lusl"
static const uint SCENE_QUERY_API_VERSION = 2u;
#line 211 "scene_query.lusl"
static const uint SCENE_PRIMITIVE_EXCLUSION_CAPACITY = 2u;
#line 213 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_WORDS = 3u;
static const uint SCENE_HIT_RECORD_BYTES = 48u;
#line 216 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_REVISION = 1u;
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 219 "scene_query.lusl"
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES | SCENE_REPRESENTATION_ANALYTIC;
#else
#line 221 "scene_query.lusl"
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES;
#endif
#line 224 "scene_query.lusl"
static const uint SCENE_TIE_KEY_WORDS = 4u;
#line 227 "scene_query.lusl"
enum class ScenePrimitiveKind : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Plane = 3u,
};
#line 235 "scene_query.lusl"
enum class SceneHitCodec : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Plane = 3u,
};
#line 246 "scene_query.lusl"
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;
    uint PrimitiveIndex;
    uint2 Generation;
};
#line 254 "scene_query.lusl"
ScenePrimitive MakeEmptyScenePrimitive()
{
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::None;
    result.InstanceIndex = SCENE_INVALID_INDEX;
    result.PrimitiveIndex = SCENE_INVALID_INDEX;
    result.Generation = uint2(0u);
    return result;
}
#line 264 "scene_query.lusl"
bool AreScenePrimitivesEqual(ScenePrimitive first, ScenePrimitive second)
{
    return (((first.Kind == second.Kind) && (first.InstanceIndex == second.InstanceIndex)) && (first.PrimitiveIndex == second.PrimitiveIndex)) && (all(first.Generation == second.Generation) == true);
}
#line 272 "scene_query.lusl"
struct ScenePrimitiveExclusions
{
    ScenePrimitive First;
    ScenePrimitive Second;
};
#line 278 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions()
{
    ScenePrimitiveExclusions result;
    result.First = MakeEmptyScenePrimitive();
    result.Second = MakeEmptyScenePrimitive();
    return result;
}
#line 286 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first)
{
    ScenePrimitiveExclusions result = MakeScenePrimitiveExclusions();
    result.First = first;
    return result;
}
#line 293 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first, ScenePrimitive second)
{
    ScenePrimitiveExclusions result;
    result.First = first;
    result.Second = second;
    return result;
}
#line 304 "scene_query.lusl"
struct SceneInteraction
{
    Ray IncomingRay;
    ScenePrimitive Primitive;
    uint2 SourceId;
    uint FeatureKey;
    float DistanceWorld;
    float3 PositionWorld;
    float3 PositionErrorWorld;
    float3 GeometricNormalWorld;
    float3 ShadingNormalWorld;
    float4 TangentWorld;
    float2 TexcoordUv;
    uint MaterialIndex;
    uint SourceMaterialIndex;
    uint MaterialSlot;
    SceneMaterialKind MaterialKind;
    uint EmitterIndex;
    SceneHitCodec Codec;
    uint4 Payload;
    bool IsFrontFace;
    bool IsValid;
};
#line 330 "scene_query.lusl"
struct SceneHitRecord
{
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
};
#line 375 "scene_query.lusl"
uint4 GetSceneTriangleTieKey(uint triangleIndex)
{
    uint base = triangleIndex * 16u;
    uint2 sourceId = asuint(SceneValue(base + 7u).zw);
    return uint4(sourceId.y, sourceId.x, asuint(SceneValue(base + 3u).w), asuint(SceneValue(base + 2u).w));
}
#line 385 "scene_query.lusl"
struct SceneTriangleHit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack;
};
#line 393 "scene_query.lusl"
struct SceneProviderHit
{
    ScenePrimitiveKind Kind;
    uint Index;
    float DistanceWorld;
    float3 Parameters;
    bool HasExceededStack;
};
#line 402 "scene_query.lusl"
struct SceneProviderExclusions
{
    uint2 Triangles;
    uint2 Analytics;
};
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 418 "scene_query.lusl"
BvhHit ScanSceneTriangles(BvhRay ray, bool isVisibility, uint2 excludedTriangles)
{
    BvhHit result = LudusSceneQueryZero0();
    result.Triangle = 4294967295u;
    float closestWorld = ray.MaximumDistanceWorld;
    for (uint triangle = 0u; triangle < Counts.x; triangle++)
    {
        if (any(uint2(triangle) == excludedTriangles) == true)
        {
#line 426 "scene_query.lusl"
            continue;
        }
#line 427 "scene_query.lusl"
        float distanceWorld;
        float2 barycentric;
        if (IntersectBvhTriangle(triangle, ray, closestWorld, distanceWorld, barycentric) == false)
        {
#line 430 "scene_query.lusl"
            continue;
        }
#line 431 "scene_query.lusl"
        if (((result.Triangle != 4294967295u) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(GetSceneTriangleTieKey(triangle), GetSceneTriangleTieKey(result.Triangle)) == false))
        {
            continue;
        }
#line 434 "scene_query.lusl"
        if (IsBvhCandidateAccepted(triangle, barycentric) == false)
        {
#line 435 "scene_query.lusl"
            continue;
        }
#line 436 "scene_query.lusl"
        closestWorld = distanceWorld;
        result.Triangle = triangle;
        result.DistanceWorld = distanceWorld;
        result.Barycentric = barycentric;
        if (isVisibility == true)
        {
#line 441 "scene_query.lusl"
            return result;
        }
    }
#line 443 "scene_query.lusl"
    return result;
}
#endif
#line 446 "scene_query.lusl"
#else
#line 470 "scene_query.lusl"
#endif
SceneTriangleHit TraceSceneTriangles(Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 449 "scene_query.lusl"
    BvhRay bvhRay;
    bvhRay.OriginWorld = ray.OriginWorld;
    bvhRay.DirectionWorld = ray.DirectionWorld;
    bvhRay.MinimumDistanceWorld = ray.MinDistanceWorld;
    bvhRay.MaximumDistanceWorld = maximumDistanceWorld;
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 455 "scene_query.lusl"
    BvhHit traced = ScanSceneTriangles(bvhRay, isVisibility, excludedTriangles);
#else
#line 457 "scene_query.lusl"
    SceneStableTieOrder order;
    BvhHit traced = TraceBvhInTieOrder(bvhRay, isVisibility, excludedTriangles, order);
#endif
#line 460 "scene_query.lusl"
    SceneTriangleHit hit;
    hit.Triangle = traced.Triangle;
    hit.DistanceWorld = traced.DistanceWorld;
    hit.Barycentric = traced.Barycentric;
    hit.HasExceededStack = traced.HasExceededStack;
#else
#line 473 "scene_query.lusl"
    SceneTriangleHit hit = LudusSceneQueryZero0();
    hit.Triangle = SCENE_INVALID_INDEX;
#endif
    return hit;
}
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 480 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
#line 483 "scene_query.lusl"
        return GetSceneTriangleTieKey(hit.Index);
    }
#line 484 "scene_query.lusl"
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 487 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
#line 490 "scene_query.lusl"
        return true;
    }
#line 491 "scene_query.lusl"
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 495 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
        return;
    }
#line 500 "scene_query.lusl"
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
#line 503 "scene_query.lusl"
        return;
    }
#line 504 "scene_query.lusl"
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
#line 510 "scene_query.lusl"
        inoutHit = candidate;
    }
}
#endif
#line 515 "scene_query.lusl"
SceneProviderHit TraceSceneProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
#line 518 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    SceneProviderHit result = LudusSceneQueryZero1();
#else
    SceneProviderHit result = LudusSceneQueryZero0();
#endif
#else
    SceneProviderHit result = LudusSceneQueryZero1();
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#line 520 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#endif
#line 522 "scene_query.lusl"
    if (((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) != 0u) && ((isVisibility == false) || (result.Kind == ScenePrimitiveKind::None)))
    {
#line 525 "scene_query.lusl"
        float maximumWorld = (result.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : result.DistanceWorld;
        SceneTriangleHit traced = TraceSceneTriangles(ray, maximumWorld, isVisibility, exclusions.Triangles);
        result.HasExceededStack = traced.HasExceededStack;
        if ((traced.HasExceededStack == false) && (traced.Triangle != SCENE_INVALID_INDEX))
        {
            SceneProviderHit candidate = result;
            candidate.Kind = ScenePrimitiveKind::Triangle;
            candidate.Index = traced.Triangle;
            candidate.DistanceWorld = traced.DistanceWorld;
            candidate.Parameters = float3(traced.Barycentric, 0.0f);
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 536 "scene_query.lusl"
            if (IsSceneHitCloser(scene, candidate, result) == true)
            {
#line 537 "scene_query.lusl"
                result = candidate;
            }
#else
#line 539 "scene_query.lusl"
            result = candidate;
#endif
        }
    }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#else
#line 545 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#endif
#line 548 "scene_query.lusl"
    return result;
}
#line 551 "scene_query.lusl"
bool IsSceneQueryViewServed(SceneContext scene, inout RayQueryContext inoutQueries)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 554 "scene_query.lusl"
    bool hasProvider = true;
#else
#line 556 "scene_query.lusl"
    bool hasProvider = false;
#endif
#line 558 "scene_query.lusl"
    if ((scene.Version != SCENE_INTERFACE_VERSION) || (hasProvider == false))
    {
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    if ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) != 0u)
    {
        FailSceneQuery(inoutQueries, 9u);
        return false;
    }
    return true;
}
#line 571 "scene_query.lusl"
bool IsSceneTrianglePrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    return (((primitive.Kind == ScenePrimitiveKind::Triangle) && (all(primitive.Generation == scene.Generation) == true)) && (primitive.PrimitiveIndex < Counts.x)) && (asuint(SceneValue((primitive.PrimitiveIndex * 16u) + 3u).w) == primitive.InstanceIndex);
}
#line 580 "scene_query.lusl"
bool IsSceneAnalyticPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if (((primitive.Kind != ScenePrimitiveKind::Sphere) && (primitive.Kind != ScenePrimitiveKind::Plane)) || (all(primitive.Generation == scene.Generation) == false))
    {
        return false;
    }
#line 585 "scene_query.lusl"
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, primitive.PrimitiveIndex);
    return ((surface.IsValid == true) && (uint(surface.Kind) == uint(primitive.Kind))) && (surface.InstanceIndex == primitive.InstanceIndex);
}
#line 590 "scene_query.lusl"
bool TryResolveSceneExclusion(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitive primitive, out uint outTriangle, out uint outAnalytic)
{
#line 596 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outAnalytic = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
    {
#line 599 "scene_query.lusl"
        return true;
    }
#line 600 "scene_query.lusl"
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
    FailSceneQuery(inoutQueries, 31u);
    return false;
}
bool TryResolveSceneExclusions(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitiveExclusions exclusions, out SceneProviderExclusions outResolved)
{
#line 618 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    outResolved = LudusSceneQueryZero2();
#else
    outResolved = LudusSceneQueryZero1();
#endif
#else
    outResolved = LudusSceneQueryZero2();
#endif
    outResolved.Triangles = uint2(SCENE_INVALID_INDEX);
    outResolved.Analytics = uint2(SCENE_INVALID_INDEX);
    uint firstTriangle;
    uint firstAnalytic;
    uint secondTriangle;
    uint secondAnalytic;
    if ((TryResolveSceneExclusion(scene, inoutQueries, exclusions.First, firstTriangle, firstAnalytic) == false) || (TryResolveSceneExclusion(scene, inoutQueries, exclusions.Second, secondTriangle, secondAnalytic) == false))
    {
        return false;
    }
#line 628 "scene_query.lusl"
    outResolved.Triangles = uint2(firstTriangle, secondTriangle);
    outResolved.Analytics = uint2(firstAnalytic, secondAnalytic);
    return true;
}
#line 633 "scene_query.lusl"
SceneInteraction MakeSceneTriangleInteraction(SceneContext scene, uint triangleIndex, float2 barycentric, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 640 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    SceneInteraction result = LudusSceneQueryZero5();
#else
    SceneInteraction result = LudusSceneQueryZero4();
#endif
#else
    SceneInteraction result = LudusSceneQueryZero5();
#endif
    SurfaceHit hit = GetSurfaceHit(scene, triangleIndex, barycentric);
    if (hit.IsValid == false)
    {
#line 643 "scene_query.lusl"
        return result;
    }
#line 644 "scene_query.lusl"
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
    result.Payload = uint4(asuint(barycentric), 0u, 0u);
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
#line 670 "scene_query.lusl"
float3 GetSceneSphereTangentLocal(float3 positionLocal)
{
    float3 tangentLocal = float3(-positionLocal.y, positionLocal.x, 0.0f);
    return (dot(tangentLocal, tangentLocal) > SCENE_ANALYTIC_UNIT_TOLERANCE) ? tangentLocal : float3(1.0f, 0.0f, 0.0f);
}
#line 676 "scene_query.lusl"
float2 GetSceneSphereTexcoordUv(float3 positionLocal)
{
    bool isPole = dot(positionLocal.xy, positionLocal.xy) <= SCENE_ANALYTIC_UNIT_TOLERANCE;
    float longitude = (isPole == true) ? 0.0f : (atan2(positionLocal.y, positionLocal.x) / (2.0f * PI));
    return float2((longitude < 0.0f) ? (longitude + 1.0f) : longitude, acos(clamp(positionLocal.z, -1.0f, 1.0f)) / PI);
}
#line 684 "scene_query.lusl"
SceneInteraction MakeSceneAnalyticInteraction(SceneContext scene, uint analyticIndex, float3 positionLocal, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 691 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    SceneInteraction result = LudusSceneQueryZero5();
#else
    SceneInteraction result = LudusSceneQueryZero4();
#endif
#else
    SceneInteraction result = LudusSceneQueryZero5();
#endif
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, analyticIndex);
    if (surface.IsValid == false)
    {
#line 694 "scene_query.lusl"
        return result;
    }
#line 695 "scene_query.lusl"
    bool isSphere = surface.Kind == SceneAnalyticKind::Sphere;
    float3 normalLocal = (isSphere == true) ? positionLocal : float3(0.0f, 0.0f, 1.0f);
    float3 normalWorld = NormalizeOrZero(mul(transpose(surface.WorldToLocal), normalLocal));
    float3 tangentLocal = (isSphere == true) ? GetSceneSphereTangentLocal(positionLocal) : float3(1.0f, 0.0f, 0.0f);
    float3 tangentWorld = mul(surface.LocalToWorld, tangentLocal);
    tangentWorld = NormalizeOrZero(tangentWorld - (normalWorld * dot(normalWorld, tangentWorld)));
    float3x3 magnitudeToWorld = float3x3(abs(surface.LocalToWorld[0u]), abs(surface.LocalToWorld[1u]), abs(surface.LocalToWorld[2u]));
#line 703 "scene_query.lusl"
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind(uint(surface.Kind));
    result.Primitive.InstanceIndex = surface.InstanceIndex;
    result.Primitive.PrimitiveIndex = analyticIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = surface.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = surface.OriginWorld + mul(surface.LocalToWorld, positionLocal);
    result.PositionErrorWorld = max((mul(magnitudeToWorld, abs(positionLocal)) + abs(surface.OriginWorld)) * SCENE_ANALYTIC_POSITION_ROUNDING, float3(SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD));
#line 714 "scene_query.lusl"
    result.GeometricNormalWorld = normalWorld;
    result.ShadingNormalWorld = normalWorld;
    result.TangentWorld = float4(tangentWorld, 1.0f);
    result.TexcoordUv = (isSphere == true) ? GetSceneSphereTexcoordUv(positionLocal) : positionLocal.xy;
    result.MaterialIndex = surface.MaterialIndex;
    result.SourceMaterialIndex = surface.SourceMaterialIndex;
    result.MaterialKind = surface.MaterialKind;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.Codec = (isSphere == true) ? SceneHitCodec::Sphere : SceneHitCodec::Plane;
    result.Payload = (isSphere == true) ? uint4(asuint(positionLocal), 0u) : uint4(asuint(positionLocal.xy), 0u, 0u);
#line 725 "scene_query.lusl"
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
#line 730 "scene_query.lusl"
bool IsSceneRepresentationAdmitted(SceneContext scene, uint representation)
{
    return ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u) && ((scene.Representations & representation) != 0u);
}
#line 736 "scene_query.lusl"
bool IsSceneAnalyticHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if ((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_ANALYTIC) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (IsSceneAnalyticPrimitiveCurrent(scene, primitive) == false))
    {
#line 741 "scene_query.lusl"
        return false;
    }
#line 742 "scene_query.lusl"
    float3 positionLocal = asfloat(payload.xyz);
    if (primitive.Kind == ScenePrimitiveKind::Plane)
    {
#line 744 "scene_query.lusl"
        return (all(payload.zw == uint2(0u)) == true) && (IsFiniteBits(positionLocal.xy) == true);
    }
#line 745 "scene_query.lusl"
    return ((payload.w == 0u) && (IsFiniteBits(positionLocal) == true)) && (abs(dot(positionLocal, positionLocal) - 1.0f) <= SCENE_ANALYTIC_UNIT_TOLERANCE);
}
#line 749 "scene_query.lusl"
float3 GetSceneAnalyticPayloadPosition(ScenePrimitiveKind kind, uint4 payload)
{
    return (kind == ScenePrimitiveKind::Plane) ? float3(asfloat(payload.xy), 0.0f) : asfloat(payload.xyz);
}
#line 754 "scene_query.lusl"
bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return (((((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_TRIANGLES) == true) && (IsFiniteBits(distanceWorld) == true)) && (distanceWorld >= 0.0f)) && (all(payload.zw == uint2(0u)) == true)) && (IsFiniteBits(barycentric) == true)) && (all(barycentric >= float2(0.0f)) == true)) && ((barycentric.x + barycentric.y) <= 1.0f)) && (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true);
}
#line 764 "scene_query.lusl"
bool IsSceneTriangleInteractionCurrent(SceneContext scene, SceneInteraction interaction, out uint outTriangle, out float2 outBarycentric)
{
#line 769 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    if (((interaction.IsValid == false) || (interaction.Codec != SceneHitCodec::Triangle)) || (IsSceneTriangleHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == false))
    {
        return false;
    }
#line 774 "scene_query.lusl"
    outTriangle = interaction.Primitive.PrimitiveIndex;
    outBarycentric = asfloat(interaction.Payload.xy);
    return true;
}
#line 779 "scene_query.lusl"
bool IsSceneInteractionCurrent(SceneContext scene, SceneInteraction interaction)
{
    uint triangleIndex;
    float2 barycentric;
    if (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true)
    {
#line 784 "scene_query.lusl"
        return true;
    }
#line 785 "scene_query.lusl"
    bool hasAnalyticCodec = ((interaction.Codec == SceneHitCodec::Sphere) && (interaction.Primitive.Kind == ScenePrimitiveKind::Sphere)) || ((interaction.Codec == SceneHitCodec::Plane) && (interaction.Primitive.Kind == ScenePrimitiveKind::Plane));
#line 788 "scene_query.lusl"
    return ((interaction.IsValid == true) && (hasAnalyticCodec == true)) && (IsSceneAnalyticHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
}
#line 793 "scene_query.lusl"
bool RequireSceneInteraction(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 796 "scene_query.lusl"
        return false;
    }
#line 797 "scene_query.lusl"
    if ((interaction.IsValid == false) || (interaction.Primitive.Kind == ScenePrimitiveKind::None))
    {
        FailSceneQuery(inoutQueries, 9u);
        return false;
    }
    if (IsSceneInteractionCurrent(scene, interaction) == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return false;
    }
    return true;
}
bool IsSceneAnalyticInteraction(SceneInteraction interaction)
{
    return (interaction.Primitive.Kind == ScenePrimitiveKind::Sphere) || (interaction.Primitive.Kind == ScenePrimitiveKind::Plane);
}
#line 821 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 827 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    outInteraction = LudusSceneQueryZero5();
#else
    outInteraction = LudusSceneQueryZero4();
#endif
#else
    outInteraction = LudusSceneQueryZero5();
#endif
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 829 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 830 "scene_query.lusl"
    if (inoutQueries.SurfaceQueries >= inoutQueries.MaximumSurfaceQueries)
    {
        FailSceneQuery(inoutQueries, 3u);
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excluded) == false)
    {
#line 842 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 843 "scene_query.lusl"
    inoutQueries.SurfaceQueries += 1u;
    SceneProviderHit hit = TraceSceneProviders(scene, ray, false, excluded);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
    {
#line 851 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 852 "scene_query.lusl"
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
#line 853 "scene_query.lusl"
        outInteraction = MakeSceneTriangleInteraction(scene, hit.Index, hit.Parameters.xy, ray, hit.DistanceWorld, false);
    }
    else
    {
#line 855 "scene_query.lusl"
        outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
    }
#line 856 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 865 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 868 "scene_query.lusl"
    return TraceClosestInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 873 "scene_query.lusl"
SceneQuery TestRayVisibility(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment, ScenePrimitiveExclusions exclusions)
{
#line 876 "scene_query.lusl"
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 877 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 878 "scene_query.lusl"
    if (inoutQueries.VisibilityQueries >= inoutQueries.MaximumVisibilityQueries)
    {
        FailSceneQuery(inoutQueries, 4u);
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(segment) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excluded) == false)
    {
#line 890 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 891 "scene_query.lusl"
    inoutQueries.VisibilityQueries += 1u;
    SceneProviderHit hit = TraceSceneProviders(scene, segment, true, excluded);
#line 894 "scene_query.lusl"
    if (hit.Kind != ScenePrimitiveKind::None)
    {
#line 895 "scene_query.lusl"
        return SceneQuery::Surface;
    }
#line 896 "scene_query.lusl"
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Miss;
}
#line 906 "scene_query.lusl"
Ray SpawnInteractionRay(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionWorld, float maximumDistanceWorld)
{
#line 912 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    Ray ray = LudusSceneQueryZero3();
#else
    Ray ray = LudusSceneQueryZero2();
#endif
#else
    Ray ray = LudusSceneQueryZero3();
#endif
    if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
    {
#line 914 "scene_query.lusl"
        return ray;
    }
#line 915 "scene_query.lusl"
    ray.OriginWorld = OffsetPositionByErrorWorld(interaction.PositionWorld, interaction.GeometricNormalWorld, interaction.PositionErrorWorld, directionWorld);
#line 919 "scene_query.lusl"
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
#line 928 "scene_query.lusl"
SceneQuery TestInteractionVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction receiver, IncidentLightSample light, ScenePrimitiveExclusions exclusions)
{
#line 934 "scene_query.lusl"
    Ray leaving = SpawnInteractionRay(scene, inoutQueries, receiver, light.DirectionWorld, 0.0f);
    if (inoutQueries.HasFailed == true)
    {
#line 936 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 937 "scene_query.lusl"
    if (light.HasSample == false)
    {
        FailSceneQuery(inoutQueries, 10u);
        return SceneQuery::Failure;
    }
    Ray shadow = MakeSceneShadowRay(leaving.OriginWorld, light);
    if ((light.HasFiniteEndpoint == false) && ((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) != 0u))
    {
#line 944 "scene_query.lusl"
        shadow.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    }
#line 945 "scene_query.lusl"
    return TestRayVisibility(scene, inoutQueries, shadow, exclusions);
}
#line 949 "scene_query.lusl"
bool TryGetInteractionTriangle(SceneContext scene, SceneInteraction interaction, out uint outTriangleIndex, out float2 outBarycentric)
{
#line 954 "scene_query.lusl"
    return IsSceneTriangleInteractionCurrent(scene, interaction, outTriangleIndex, outBarycentric);
}
#line 959 "scene_query.lusl"
bool TryGetSurfaceHit(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, out SurfaceHit outHit)
{
#line 964 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    outHit = LudusSceneQueryZero6();
#else
    outHit = LudusSceneQueryZero5();
#endif
#else
    outHit = LudusSceneQueryZero6();
#endif
    if (inoutQueries.HasFailed == true)
    {
#line 966 "scene_query.lusl"
        return false;
    }
#line 967 "scene_query.lusl"
    if (((interaction.IsValid == true) && (interaction.Primitive.Kind != ScenePrimitiveKind::None)) && (interaction.Primitive.Kind != ScenePrimitiveKind::Triangle))
    {
#line 970 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    uint triangleIndex;
    float2 barycentric;
    if ((RequireSceneInteraction(scene, inoutQueries, interaction) == false) || (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == false))
    {
        return false;
    }
#line 978 "scene_query.lusl"
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
#line 988 "scene_query.lusl"
MaterialSample EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
#line 991 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    MaterialSample material = LudusSceneQueryZero7();
#else
    MaterialSample material = LudusSceneQueryZero6();
#endif
#else
    MaterialSample material = LudusSceneQueryZero7();
#endif
    if (IsSceneAnalyticInteraction(interaction) == true)
    {
        if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
        {
#line 995 "scene_query.lusl"
            return material;
        }
#line 996 "scene_query.lusl"
        material = GetMaterial(scene, interaction.MaterialIndex);
        material.ShadingNormalWorld = interaction.ShadingNormalWorld;
        material.TangentWorld = interaction.TangentWorld;
        return material;
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#line 1003 "scene_query.lusl"
        return material;
    }
#line 1004 "scene_query.lusl"
    return EvaluateMaterial(scene, hit);
}
#line 1009 "scene_query.lusl"
float3 EvaluateInteractionEmission(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionAwayWorld)
{
#line 1014 "scene_query.lusl"
    if (IsSceneAnalyticInteraction(interaction) == true)
    {
        RequireSceneInteraction(scene, inoutQueries, interaction);
        return float3(0.0f);
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#line 1021 "scene_query.lusl"
        return float3(0.0f);
    }
#line 1022 "scene_query.lusl"
    return EvaluateEmission(scene, hit, directionAwayWorld);
}
#line 1027 "scene_query.lusl"
RayLightEvaluation EvaluateInteractionLightAlongRay(SceneContext scene, inout RayQueryContext inoutQueries, float3 receiverPositionWorld, float3 directionWorld, SceneQuery status, SceneInteraction endpoint, LightSelectionPolicy policy)
{
#line 1035 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    RayLightEvaluation none = LudusSceneQueryZero8();
    SurfaceHit hit = LudusSceneQueryZero6();
#else
    RayLightEvaluation none = LudusSceneQueryZero7();
    SurfaceHit hit = LudusSceneQueryZero5();
#endif
#else
    RayLightEvaluation none = LudusSceneQueryZero8();
    SurfaceHit hit = LudusSceneQueryZero6();
#endif
    if (status == SceneQuery::Surface)
    {
        if (IsSceneAnalyticInteraction(endpoint) == true)
        {
            RequireSceneInteraction(scene, inoutQueries, endpoint);
            return none;
        }
        if (TryGetSurfaceHit(scene, inoutQueries, endpoint, hit) == false)
        {
#line 1045 "scene_query.lusl"
            return none;
        }
    }
#line 1047 "scene_query.lusl"
    return EvaluateLightAlongRay(scene, receiverPositionWorld, directionWorld, status, hit, policy);
}
#line 1050 "scene_query.lusl"
ScenePrimitive GetSurfaceHitPrimitive(SceneContext scene, SurfaceHit hit)
{
    if ((hit.IsValid == false) || (hit.TriangleIndex >= Counts.x))
    {
#line 1053 "scene_query.lusl"
        return MakeEmptyScenePrimitive();
    }
#line 1054 "scene_query.lusl"
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::Triangle;
    result.InstanceIndex = hit.InstanceIndex;
    result.PrimitiveIndex = hit.TriangleIndex;
    result.Generation = scene.Generation;
    return result;
}
#line 1063 "scene_query.lusl"
uint GetSceneCodecPayloadWords(uint codec)
{
    if (codec == 2u)
    {
#line 1066 "scene_query.lusl"
        return 3u;
    }
#line 1067 "scene_query.lusl"
    if (codec == 3u)
    {
#line 1068 "scene_query.lusl"
        return 2u;
    }
#line 1069 "scene_query.lusl"
    return (codec == 1u) ? 2u : 0u;
}
#line 1072 "scene_query.lusl"
ScenePrimitiveKind GetSceneCodecPrimitiveKind(uint codec)
{
    if (codec == 2u)
    {
#line 1075 "scene_query.lusl"
        return ScenePrimitiveKind::Sphere;
    }
#line 1076 "scene_query.lusl"
    if (codec == 3u)
    {
#line 1077 "scene_query.lusl"
        return ScenePrimitiveKind::Plane;
    }
#line 1078 "scene_query.lusl"
    return (codec == 1u) ? ScenePrimitiveKind::Triangle : ScenePrimitiveKind::None;
}
#line 1084 "scene_query.lusl"
SceneHitRecord EncodeSceneHitRecord(SceneContext scene, uint sampleIndex, uint slot, SceneQuery result, SceneInteraction interaction)
{
#line 1088 "scene_query.lusl"
    bool isSupportedView = (scene.Version == SCENE_INTERFACE_VERSION) && ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u);
#line 1090 "scene_query.lusl"
    bool isSurface = ((isSupportedView == true) && (result == SceneQuery::Surface)) && (IsSceneInteractionCurrent(scene, interaction) == true);
#line 1092 "scene_query.lusl"
    SceneQuery stored = (isSurface == true) ? SceneQuery::Surface : (((isSupportedView == true) && (result == SceneQuery::Miss)) ? SceneQuery::Miss : SceneQuery::Failure);
#line 1095 "scene_query.lusl"
    uint codec = (isSurface == true) ? uint(interaction.Codec) : 0u;
    uint payloadWords = GetSceneCodecPayloadWords(codec);
    SceneHitRecord record;
    record.Header = uint4(((((SCENE_HIT_RECORD_REVISION | (uint(stored) << 8u)) | (codec << 16u)) | (payloadWords << 24u)) | (((isSurface == true) && (interaction.IsFrontFace == true)) ? 134217728u : 0u)) | ((scene.Representations & 15u) << 28u), scene.Generation, sampleIndex);
#line 1105 "scene_query.lusl"
    record.Identity = uint4(slot, SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0u);
    record.Payload = uint4(0u);
    if (isSurface == true)
    {
        record.Identity.yzw = uint3(interaction.Primitive.InstanceIndex, interaction.Primitive.PrimitiveIndex, asuint(interaction.DistanceWorld));
#line 1113 "scene_query.lusl"
        record.Payload = interaction.Payload;
    }
    return record;
}
#line 1123 "scene_query.lusl"
SceneQuery DecodeSceneHitRecord(SceneContext scene, inout RayQueryContext inoutQueries, SceneHitRecord record, uint sampleIndex, uint slot, Ray incomingRay, out SceneInteraction outInteraction)
{
#line 1131 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    outInteraction = LudusSceneQueryZero5();
#else
    outInteraction = LudusSceneQueryZero4();
#endif
#else
    outInteraction = LudusSceneQueryZero5();
#endif
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1133 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1134 "scene_query.lusl"
    uint header = record.Header.x;
    uint revision = header & 255u;
    if (((revision == 0u) || (record.Header.w != sampleIndex)) || (record.Identity.x != slot))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    uint view = (header >> 28u) & 15u;
    if ((((revision != SCENE_HIT_RECORD_REVISION) || ((header & 64512u) != 0u)) || (any(record.Header.yz != scene.Generation) == true)) || (view != (scene.Representations & 15u)))
    {
#line 1146 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    uint result = (header >> 8u) & 3u;
    uint codec = (header >> 16u) & 255u;
    uint payloadWords = (header >> 24u) & 7u;
    bool isFrontFace = (header & 134217728u) != 0u;
    if (result == 2u)
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    if (result == 0u)
    {
        if (((((codec != 0u) || (payloadWords != 0u)) || (isFrontFace == true)) || (any(record.Identity.yzw != uint3(SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0u)) == true)) || (any(record.Payload != uint4(0u)) == true))
        {
#line 1164 "scene_query.lusl"
            FailSceneQuery(inoutQueries, 31u);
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
    bool isTriangle = primitive.Kind == ScenePrimitiveKind::Triangle;
    bool isHitValid = (isTriangle == true) ? IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload) : IsSceneAnalyticHitValid(scene, primitive, distanceWorld, record.Payload);
#line 1179 "scene_query.lusl"
    if ((((result != 1u) || (primitive.Kind == ScenePrimitiveKind::None)) || (payloadWords != GetSceneCodecPayloadWords(codec))) || (isHitValid == false))
    {
#line 1182 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    if (isTriangle == true)
    {
#line 1186 "scene_query.lusl"
        outInteraction = MakeSceneTriangleInteraction(scene, primitive.PrimitiveIndex, asfloat(record.Payload.xy), incomingRay, distanceWorld, isFrontFace);
    }
    else
    {
#line 1193 "scene_query.lusl"
        outInteraction = MakeSceneAnalyticInteraction(scene, primitive.PrimitiveIndex, GetSceneAnalyticPayloadPosition(primitive.Kind, record.Payload), incomingRay, distanceWorld, isFrontFace);
    }
#line 1199 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
// clang-format on
