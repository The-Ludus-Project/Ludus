// Generated from scene_query.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Scene query interface v2 with its triangle provider: generation-scoped primitive references, primitive exclusions,
// reconstructed interactions, a versioned 48-byte hit record codec and an explicit adapter to the interface v1
// SurfaceHit. scene_shader.slang includes this file, so every scene compute and ray program can opt in by calling
// these functions; the v1 operations, records and packages are unchanged. The contract is
// docs/architecture/shared-scene-shader-contract.md#mixed-geometry-inoutQueries-proposed-v2 and the authoring guide is
// docs/development/render-graph-authoring.md#query-scenes-through-interface-v2.
//
// The triangle provider always walks the renderer's packed BVH in compute (ray_bvh_traversal.slang) over the closed
// interval [MinDistanceWorld, MaxDistanceWorld], whatever traversal strategy the package selects, so CPU and GPU
// resolve exact distance ties in the same stable order: source identity, then instance, then mesh-local primitive.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly Approach to Deferred
// Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ : like their buffer, a hit record stores identity
// and barycentrics and later passes reconstruct attributes; this record also binds generation, sample, slot, view
// and codec revision so a stale record fails instead of shading.
// A packed triangle hit of the v2 triangle provider.
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
// The interface version and a view this build can serve; latches the failure otherwise.
// A current triangle reference: this generation, an in-range index and the owning instance its triangle records.
// Resolve one exclusion to a packed triangle, SCENE_INVALID_INDEX when unused; latch HitRecord otherwise.
// The interaction of a triangle hit, reconstructed exactly as GetSurfaceHit does for v1 consumers.
// Apply the same triangle contract before packing, after unpacking and at direct interaction consumers.
// The packed triangle and barycentrics of a current, well-formed triangle interaction, without failing.
// Resolve an interaction for a consumer, latching InvalidArgument for an invalid or empty interaction, HitRecord for
// another generation, an unknown representation or codec or malformed data.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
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
Ray LudusSceneQueryZero0()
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
Ray LudusSceneQueryZero1()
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
ScenePrimitive LudusSceneQueryZero1()
#else
ScenePrimitive LudusSceneQueryZero2()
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
SceneInteraction LudusSceneQueryZero2()
#else
SceneInteraction LudusSceneQueryZero3()
#endif
{
    SceneInteraction value;
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    value.IncomingRay = LudusSceneQueryZero0();
    value.Primitive = LudusSceneQueryZero1();
#else
    value.IncomingRay = LudusSceneQueryZero1();
    value.Primitive = LudusSceneQueryZero2();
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
SurfaceHit LudusSceneQueryZero3()
#else
SurfaceHit LudusSceneQueryZero4()
#endif
{
    SurfaceHit value;
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    value.IncomingRay = LudusSceneQueryZero0();
#else
    value.IncomingRay = LudusSceneQueryZero1();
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
MaterialSample LudusSceneQueryZero4()
#else
MaterialSample LudusSceneQueryZero5()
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
#line 188 "scene_query.lusl"
static const uint SCENE_QUERY_API_VERSION = 2u;
#line 190 "scene_query.lusl"
static const uint SCENE_PRIMITIVE_EXCLUSION_CAPACITY = 2u;
#line 192 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_WORDS = 3u;
static const uint SCENE_HIT_RECORD_BYTES = 48u;
#line 195 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_REVISION = 1u;
#line 197 "scene_query.lusl"
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES;
#line 199 "scene_query.lusl"
static const uint SCENE_TIE_KEY_WORDS = 4u;
#line 202 "scene_query.lusl"
enum class ScenePrimitiveKind : uint
{
    None = 0u,
    Triangle = 1u,
};
#line 208 "scene_query.lusl"
enum class SceneHitCodec : uint
{
    None = 0u,
    Triangle = 1u,
};
#line 217 "scene_query.lusl"
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;
    uint PrimitiveIndex;
    uint2 Generation;
};
#line 225 "scene_query.lusl"
ScenePrimitive MakeEmptyScenePrimitive()
{
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::None;
    result.InstanceIndex = SCENE_INVALID_INDEX;
    result.PrimitiveIndex = SCENE_INVALID_INDEX;
    result.Generation = uint2(0u);
    return result;
}
#line 235 "scene_query.lusl"
bool AreScenePrimitivesEqual(ScenePrimitive first, ScenePrimitive second)
{
    return (((first.Kind == second.Kind) && (first.InstanceIndex == second.InstanceIndex)) && (first.PrimitiveIndex == second.PrimitiveIndex)) && (all(first.Generation == second.Generation) == true);
}
#line 242 "scene_query.lusl"
struct ScenePrimitiveExclusions
{
    ScenePrimitive First;
    ScenePrimitive Second;
};
#line 248 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions()
{
    ScenePrimitiveExclusions result;
    result.First = MakeEmptyScenePrimitive();
    result.Second = MakeEmptyScenePrimitive();
    return result;
}
#line 256 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first)
{
    ScenePrimitiveExclusions result = MakeScenePrimitiveExclusions();
    result.First = first;
    return result;
}
#line 263 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first, ScenePrimitive second)
{
    ScenePrimitiveExclusions result;
    result.First = first;
    result.Second = second;
    return result;
}
#line 274 "scene_query.lusl"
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
#line 300 "scene_query.lusl"
struct SceneHitRecord
{
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
};
#line 308 "scene_query.lusl"
uint4 GetSceneTriangleTieKey(uint triangleIndex)
{
    uint base = triangleIndex * 16u;
    uint2 sourceId = asuint(SceneValue(base + 7u).zw);
    return uint4(sourceId.y, sourceId.x, asuint(SceneValue(base + 3u).w), asuint(SceneValue(base + 2u).w));
}
#line 318 "scene_query.lusl"
struct SceneTriangleHit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack;
};
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 331 "scene_query.lusl"
#else
#line 350 "scene_query.lusl"
#endif
SceneTriangleHit TraceSceneTriangles(Ray ray, bool isVisibility, uint2 excludedTriangles)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    BvhRay bvhRay;
    bvhRay.OriginWorld = ray.OriginWorld;
    bvhRay.DirectionWorld = ray.DirectionWorld;
    bvhRay.MinimumDistanceWorld = ray.MinDistanceWorld;
    bvhRay.MaximumDistanceWorld = ray.MaxDistanceWorld;
    SceneStableTieOrder order;
    BvhHit traced = TraceBvhInTieOrder(bvhRay, isVisibility, excludedTriangles, order);
    SceneTriangleHit hit;
    hit.Triangle = traced.Triangle;
    hit.DistanceWorld = traced.DistanceWorld;
    hit.Barycentric = traced.Barycentric;
    hit.HasExceededStack = traced.HasExceededStack;
#else
    SceneTriangleHit hit = LudusSceneQueryZero0();
    hit.Triangle = SCENE_INVALID_INDEX;
#endif
    return hit;
}
#line 358 "scene_query.lusl"
bool IsSceneQueryViewServed(SceneContext scene, inout RayQueryContext inoutQueries)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 361 "scene_query.lusl"
    bool hasProvider = true;
#else
#line 363 "scene_query.lusl"
    bool hasProvider = false;
#endif
#line 365 "scene_query.lusl"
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
#line 378 "scene_query.lusl"
bool IsSceneTrianglePrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    return (((primitive.Kind == ScenePrimitiveKind::Triangle) && (all(primitive.Generation == scene.Generation) == true)) && (primitive.PrimitiveIndex < Counts.x)) && (asuint(SceneValue((primitive.PrimitiveIndex * 16u) + 3u).w) == primitive.InstanceIndex);
}
#line 387 "scene_query.lusl"
bool TryResolveSceneExclusion(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitive primitive, out uint outTriangle)
{
#line 392 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
    {
#line 394 "scene_query.lusl"
        return true;
    }
#line 395 "scene_query.lusl"
    if (IsSceneTrianglePrimitiveCurrent(scene, primitive) == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return false;
    }
    outTriangle = primitive.PrimitiveIndex;
    return true;
}
bool TryResolveSceneExclusions(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitiveExclusions exclusions, out uint2 outTriangles)
{
#line 408 "scene_query.lusl"
    outTriangles = uint2(SCENE_INVALID_INDEX);
    uint first;
    uint second;
    if ((TryResolveSceneExclusion(scene, inoutQueries, exclusions.First, first) == false) || (TryResolveSceneExclusion(scene, inoutQueries, exclusions.Second, second) == false))
    {
        return false;
    }
#line 414 "scene_query.lusl"
    outTriangles = uint2(first, second);
    return true;
}
#line 418 "scene_query.lusl"
SceneInteraction MakeSceneTriangleInteraction(SceneContext scene, uint triangleIndex, float2 barycentric, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 425 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    SceneInteraction result = LudusSceneQueryZero2();
#else
    SceneInteraction result = LudusSceneQueryZero3();
#endif
    SurfaceHit hit = GetSurfaceHit(scene, triangleIndex, barycentric);
    if (hit.IsValid == false)
    {
#line 428 "scene_query.lusl"
        return result;
    }
#line 429 "scene_query.lusl"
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
#line 455 "scene_query.lusl"
bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return (((((((scene.Representations == SCENE_REPRESENTATION_TRIANGLES) && (IsFiniteBits(distanceWorld) == true)) && (distanceWorld >= 0.0f)) && (all(payload.zw == uint2(0u)) == true)) && (IsFiniteBits(barycentric) == true)) && (all(barycentric >= float2(0.0f)) == true)) && ((barycentric.x + barycentric.y) <= 1.0f)) && (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true);
}
#line 464 "scene_query.lusl"
bool IsSceneTriangleInteractionCurrent(SceneContext scene, SceneInteraction interaction, out uint outTriangle, out float2 outBarycentric)
{
#line 469 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    if (((interaction.IsValid == false) || (interaction.Codec != SceneHitCodec::Triangle)) || (IsSceneTriangleHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == false))
    {
        return false;
    }
#line 474 "scene_query.lusl"
    outTriangle = interaction.Primitive.PrimitiveIndex;
    outBarycentric = asfloat(interaction.Payload.xy);
    return true;
}
#line 480 "scene_query.lusl"
bool TryResolveSceneTriangleInteraction(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, out uint outTriangle, out float2 outBarycentric)
{
#line 486 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 489 "scene_query.lusl"
        return false;
    }
#line 490 "scene_query.lusl"
    if ((interaction.IsValid == false) || (interaction.Primitive.Kind == ScenePrimitiveKind::None))
    {
        FailSceneQuery(inoutQueries, 9u);
        return false;
    }
    if (IsSceneTriangleInteractionCurrent(scene, interaction, outTriangle, outBarycentric) == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return false;
    }
    return true;
}
#line 509 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 515 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    outInteraction = LudusSceneQueryZero2();
#else
    outInteraction = LudusSceneQueryZero3();
#endif
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 517 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 518 "scene_query.lusl"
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
    uint2 excludedTriangles;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excludedTriangles) == false)
    {
#line 530 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 531 "scene_query.lusl"
    inoutQueries.SurfaceQueries += 1u;
    if ((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) == 0u)
    {
#line 533 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 534 "scene_query.lusl"
    SceneTriangleHit hit = TraceSceneTriangles(ray, false, excludedTriangles);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Triangle == SCENE_INVALID_INDEX)
    {
#line 541 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 542 "scene_query.lusl"
    outInteraction = MakeSceneTriangleInteraction(scene, hit.Triangle, hit.Barycentric, ray, hit.DistanceWorld, false);
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 552 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 555 "scene_query.lusl"
    return TraceClosestInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 560 "scene_query.lusl"
SceneQuery TestRayVisibility(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment, ScenePrimitiveExclusions exclusions)
{
#line 563 "scene_query.lusl"
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 564 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 565 "scene_query.lusl"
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
    uint2 excludedTriangles;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excludedTriangles) == false)
    {
#line 577 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 578 "scene_query.lusl"
    inoutQueries.VisibilityQueries += 1u;
    if ((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) == 0u)
    {
#line 580 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 581 "scene_query.lusl"
    SceneTriangleHit hit = TraceSceneTriangles(segment, true, excludedTriangles);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    return (hit.Triangle == SCENE_INVALID_INDEX) ? SceneQuery::Miss : SceneQuery::Surface;
}
#line 592 "scene_query.lusl"
Ray SpawnInteractionRay(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionWorld, float maximumDistanceWorld)
{
#line 598 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    Ray ray = LudusSceneQueryZero0();
#else
    Ray ray = LudusSceneQueryZero1();
#endif
    uint triangleIndex;
    float2 barycentric;
    if (TryResolveSceneTriangleInteraction(scene, inoutQueries, interaction, triangleIndex, barycentric) == false)
    {
#line 602 "scene_query.lusl"
        return ray;
    }
#line 603 "scene_query.lusl"
    ray.OriginWorld = OffsetPositionWorld(interaction.PositionWorld, triangleIndex, directionWorld);
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
#line 611 "scene_query.lusl"
SceneQuery TestInteractionVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction receiver, IncidentLightSample light, ScenePrimitiveExclusions exclusions)
{
#line 617 "scene_query.lusl"
    Ray leaving = SpawnInteractionRay(scene, inoutQueries, receiver, light.DirectionWorld, 0.0f);
    if (inoutQueries.HasFailed == true)
    {
#line 619 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 620 "scene_query.lusl"
    if (light.HasSample == false)
    {
        FailSceneQuery(inoutQueries, 10u);
        return SceneQuery::Failure;
    }
    return TestRayVisibility(scene, inoutQueries, MakeSceneShadowRay(leaving.OriginWorld, light), exclusions);
}
#line 629 "scene_query.lusl"
bool TryGetInteractionTriangle(SceneContext scene, SceneInteraction interaction, out uint outTriangleIndex, out float2 outBarycentric)
{
#line 634 "scene_query.lusl"
    return IsSceneTriangleInteractionCurrent(scene, interaction, outTriangleIndex, outBarycentric);
}
#line 639 "scene_query.lusl"
bool TryGetSurfaceHit(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, out SurfaceHit outHit)
{
#line 644 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    outHit = LudusSceneQueryZero3();
#else
    outHit = LudusSceneQueryZero4();
#endif
    if (inoutQueries.HasFailed == true)
    {
#line 646 "scene_query.lusl"
        return false;
    }
#line 647 "scene_query.lusl"
    if (((interaction.IsValid == true) && (interaction.Primitive.Kind != ScenePrimitiveKind::None)) && (interaction.Primitive.Kind != ScenePrimitiveKind::Triangle))
    {
#line 650 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    uint triangleIndex;
    float2 barycentric;
    if (TryResolveSceneTriangleInteraction(scene, inoutQueries, interaction, triangleIndex, barycentric) == false)
    {
#line 656 "scene_query.lusl"
        return false;
    }
#line 657 "scene_query.lusl"
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
#line 665 "scene_query.lusl"
MaterialSample EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
#line 668 "scene_query.lusl"
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
        MaterialSample empty = LudusSceneQueryZero4();
#else
        MaterialSample empty = LudusSceneQueryZero5();
#endif
        return empty;
    }
    return EvaluateMaterial(scene, hit);
}
#line 678 "scene_query.lusl"
float3 EvaluateInteractionEmission(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionAwayWorld)
{
#line 683 "scene_query.lusl"
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#line 685 "scene_query.lusl"
        return float3(0.0f);
    }
#line 686 "scene_query.lusl"
    return EvaluateEmission(scene, hit, directionAwayWorld);
}
#line 689 "scene_query.lusl"
ScenePrimitive GetSurfaceHitPrimitive(SceneContext scene, SurfaceHit hit)
{
    if ((hit.IsValid == false) || (hit.TriangleIndex >= Counts.x))
    {
#line 692 "scene_query.lusl"
        return MakeEmptyScenePrimitive();
    }
#line 693 "scene_query.lusl"
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::Triangle;
    result.InstanceIndex = hit.InstanceIndex;
    result.PrimitiveIndex = hit.TriangleIndex;
    result.Generation = scene.Generation;
    return result;
}
#line 705 "scene_query.lusl"
SceneHitRecord EncodeSceneHitRecord(SceneContext scene, uint sampleIndex, uint slot, SceneQuery result, SceneInteraction interaction)
{
#line 709 "scene_query.lusl"
    bool isSupportedView = (scene.Version == SCENE_INTERFACE_VERSION) && ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u);
#line 711 "scene_query.lusl"
    uint triangleIndex;
    float2 barycentric;
    bool isSurface = ((isSupportedView == true) && (result == SceneQuery::Surface)) && (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true);
#line 715 "scene_query.lusl"
    SceneQuery stored = (isSurface == true) ? SceneQuery::Surface : (((isSupportedView == true) && (result == SceneQuery::Miss)) ? SceneQuery::Miss : SceneQuery::Failure);
#line 718 "scene_query.lusl"
    uint codec = (isSurface == true) ? 1u : 0u;
    uint payloadWords = (isSurface == true) ? 2u : 0u;
    SceneHitRecord record;
    record.Header = uint4(((((SCENE_HIT_RECORD_REVISION | (uint(stored) << 8u)) | (codec << 16u)) | (payloadWords << 24u)) | (((isSurface == true) && (interaction.IsFrontFace == true)) ? 134217728u : 0u)) | ((scene.Representations & 15u) << 28u), scene.Generation, sampleIndex);
#line 728 "scene_query.lusl"
    record.Identity = uint4(slot, SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0u);
    record.Payload = uint4(0u);
    if (isSurface == true)
    {
        record.Identity.yzw = uint3(interaction.Primitive.InstanceIndex, triangleIndex, asuint(interaction.DistanceWorld));
#line 734 "scene_query.lusl"
        record.Payload = uint4(asuint(barycentric), 0u, 0u);
    }
    return record;
}
#line 744 "scene_query.lusl"
SceneQuery DecodeSceneHitRecord(SceneContext scene, inout RayQueryContext inoutQueries, SceneHitRecord record, uint sampleIndex, uint slot, Ray incomingRay, out SceneInteraction outInteraction)
{
#line 752 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
    outInteraction = LudusSceneQueryZero2();
#else
    outInteraction = LudusSceneQueryZero3();
#endif
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 754 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 755 "scene_query.lusl"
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
#line 767 "scene_query.lusl"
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
#line 785 "scene_query.lusl"
            FailSceneQuery(inoutQueries, 31u);
            return SceneQuery::Failure;
        }
        return SceneQuery::Miss;
    }
    ScenePrimitive primitive;
    primitive.Kind = ScenePrimitiveKind::Triangle;
    primitive.InstanceIndex = record.Identity.y;
    primitive.PrimitiveIndex = record.Identity.z;
    primitive.Generation = scene.Generation;
    float distanceWorld = asfloat(record.Identity.w);
    float2 barycentric = asfloat(record.Payload.xy);
    if ((((result != 1u) || (codec != 1u)) || (payloadWords != 2u)) || (IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload) == false))
    {
#line 801 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    outInteraction = MakeSceneTriangleInteraction(scene, primitive.PrimitiveIndex, barycentric, incomingRay, distanceWorld, isFrontFace);
#line 810 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
// clang-format on
