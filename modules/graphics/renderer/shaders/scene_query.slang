#pragma once
// Scene query interface v2 with its triangle provider: generation-scoped primitive references, primitive exclusions,
// reconstructed interactions, a versioned 48-byte hit record codec and an explicit adapter to the interface v1
// SurfaceHit. scene_shader.slang includes this file, so every scene compute and ray program can opt in by calling
// these functions; the v1 operations, records and packages are unchanged. The contract is
// docs/architecture/shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2 and the authoring guide is
// docs/development/render-graph-authoring.md#query-scenes-through-interface-v2.
//
// The triangle provider always walks the renderer's packed BVH in compute (ray_bvh_traversal.slang) over the closed
// interval [MinDistanceWorld, MaxDistanceWorld], whatever traversal strategy the package selects, so CPU and GPU
// resolve exact distance ties in the same stable order: source identity, then instance, then mesh-local primitive.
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
/// Representation bits the triangle provider serves; a v2 query fails for any other bit.
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_REPRESENTATION_TRIANGLES;
/// Words of the stable tie key GetSceneTriangleTieKey returns.
static const uint SCENE_TIE_KEY_WORDS = 4;

/// Representation tag of a ScenePrimitive.
enum ScenePrimitiveKind : uint
{
    None = LUDUS_SCENE_PRIMITIVE_KIND_NONE,         ///< No primitive: a miss, a failure or an unused exclusion.
    Triangle = LUDUS_SCENE_PRIMITIVE_KIND_TRIANGLE, ///< A packed scene triangle (GetTriangle).
};
/// How a hit record's payload words reconstruct its interaction.
enum SceneHitCodec : uint
{
    None = LUDUS_SCENE_HIT_CODEC_NONE,         ///< No payload: a miss or a failure.
    Triangle = LUDUS_SCENE_HIT_CODEC_TRIANGLE, ///< Two words: asuint of the hit's two barycentrics.
};

/// A primitive of one scene generation. Kind with PrimitiveIndex is unique within Generation; InstanceIndex names
/// the scene item that owns the primitive. A reference from another generation fails every operation with
/// LUDUS_SCENE_FAILURE_HIT_RECORD instead of naming whatever primitive now has its index.
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;  ///< The owning scene item's graph instance, or SCENE_INVALID_INDEX for no primitive.
    uint PrimitiveIndex; ///< Representation-local index; for a triangle the packed GetTriangle index.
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
/// primitives, never every primitive of an instance or material. Unused entries hold MakeEmptyScenePrimitive.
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
    uint2 SourceId;      ///< Stable identity of the source mesh instance (SurfaceHit.SourceId).
    uint FeatureKey;     ///< Stable local feature: the triangle's mesh-local primitive (SurfaceHit.Primitive).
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
static SceneTriangleHit TraceSceneTriangles(Ray ray, bool isVisibility, uint2 excludedTriangles)
{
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
    return hit;
}
#else
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
static SceneTriangleHit TraceSceneTriangles(Ray ray, bool isVisibility, uint2 excludedTriangles)
{
    SceneTriangleHit hit = (SceneTriangleHit)0;
    hit.Triangle = SCENE_INVALID_INDEX;
    return hit;
}
#endif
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
// Resolve one exclusion to a packed triangle, SCENE_INVALID_INDEX when unused; latch HitRecord otherwise.
static bool TryResolveSceneExclusion(SceneContext scene,
                                     inout RayQueryContext queries,
                                     ScenePrimitive primitive,
                                     out uint outTriangle)
{
    outTriangle = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
        return true;
    if (IsSceneTrianglePrimitiveCurrent(scene, primitive) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return false;
    }
    outTriangle = primitive.PrimitiveIndex;
    return true;
}
static bool TryResolveSceneExclusions(SceneContext scene,
                                      inout RayQueryContext queries,
                                      ScenePrimitiveExclusions exclusions,
                                      out uint2 outTriangles)
{
    outTriangles = uint2(SCENE_INVALID_INDEX);
    uint first;
    uint second;
    if (TryResolveSceneExclusion(scene, queries, exclusions.First, first) == false ||
        TryResolveSceneExclusion(scene, queries, exclusions.Second, second) == false)
        return false;
    outTriangles = uint2(first, second);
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
// Apply the same triangle contract before packing, after unpacking and at direct interaction consumers.
static bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return scene.Representations == SCENE_REPRESENTATION_TRIANGLES && isfinite(distanceWorld) == true &&
           distanceWorld >= 0 && all(payload.zw == uint2(0)) == true && all(isfinite(barycentric)) == true &&
           all(barycentric >= 0) == true && barycentric.x + barycentric.y <= 1 &&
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
// Resolve an interaction for a consumer, latching InvalidArgument for an invalid or empty interaction, HitRecord for
// another generation, an unknown representation or codec or malformed data.
static bool TryResolveSceneTriangleInteraction(SceneContext scene,
                                               inout RayQueryContext queries,
                                               SceneInteraction interaction,
                                               out uint outTriangle,
                                               out float2 outBarycentric)
{
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0);
    if (queries.HasFailed == true || IsSceneQueryViewServed(scene, queries) == false)
        return false;
    if (interaction.IsValid == false || interaction.Primitive.Kind == ScenePrimitiveKind::None)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return false;
    }
    if (IsSceneTriangleInteractionCurrent(scene, interaction, outTriangle, outBarycentric) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return false;
    }
    return true;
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
    uint2 excludedTriangles;
    if (TryResolveSceneExclusions(scene, queries, exclusions, excludedTriangles) == false)
        return SceneQuery::Failure;
    queries.SurfaceQueries += 1;
    if ((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) == 0)
        return SceneQuery::Miss;
    SceneTriangleHit hit = TraceSceneTriangles(ray, false, excludedTriangles);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    if (hit.Triangle == SCENE_INVALID_INDEX)
        return SceneQuery::Miss;
    outInteraction = MakeSceneTriangleInteraction(scene, hit.Triangle, hit.Barycentric, ray, hit.DistanceWorld, false);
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
    uint2 excludedTriangles;
    if (TryResolveSceneExclusions(scene, queries, exclusions, excludedTriangles) == false)
        return SceneQuery::Failure;
    queries.VisibilityQueries += 1;
    if ((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) == 0)
        return SceneQuery::Miss;
    SceneTriangleHit hit = TraceSceneTriangles(segment, true, excludedTriangles);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    return hit.Triangle == SCENE_INVALID_INDEX ? SceneQuery::Miss : SceneQuery::Surface;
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
    uint triangleIndex;
    float2 barycentric;
    if (TryResolveSceneTriangleInteraction(scene, queries, interaction, triangleIndex, barycentric) == false)
        return ray;
    ray.OriginWorld = OffsetPositionWorld(interaction.PositionWorld, triangleIndex, directionWorld);
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
/// Test visibility from an interaction to an incident light sample with TestRayVisibility, building the segment as
/// TestVisibility does from a SurfaceHit: the origin leaves the receiver toward the light and a mesh endpoint is offset
/// back toward the receiver. Charges one visibility query. A sample without HasSample latches LightSample.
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
    return TestRayVisibility(scene, queries, MakeSceneShadowRay(leaving.OriginWorld, light), exclusions);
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
    if (TryResolveSceneTriangleInteraction(scene, queries, interaction, triangleIndex, barycentric) == false)
        return false;
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
/// The material at an interaction, as EvaluateMaterial gives for the equivalent SurfaceHit. An invalid, stale or
/// malformed interaction latches InvalidArgument or HitRecord and returns a material with IsValid false.
MaterialSample
EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext queries, SceneInteraction interaction)
{
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, queries, interaction, hit) == false)
        return (MaterialSample)0;
    return EvaluateMaterial(scene, hit);
}
/// Emitted radiance leaving an interaction toward directionAwayWorld, as EvaluateEmission gives for the equivalent
/// SurfaceHit. An invalid, stale or malformed interaction latches InvalidArgument or HitRecord and returns zero.
float3 EvaluateInteractionEmission(SceneContext scene,
                                   inout RayQueryContext queries,
                                   SceneInteraction interaction,
                                   float3 directionAwayWorld)
{
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, queries, interaction, hit) == false)
        return float3(0);
    return EvaluateEmission(scene, hit, directionAwayWorld);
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
    uint triangleIndex;
    float2 barycentric;
    bool isSurface = isSupportedView == true && result == SceneQuery::Surface &&
                     IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true;
    SceneQuery stored = isSurface == true                                       ? SceneQuery::Surface
                        : isSupportedView == true && result == SceneQuery::Miss ? SceneQuery::Miss
                                                                                : SceneQuery::Failure;
    uint codec = isSurface == true ? LUDUS_SCENE_HIT_CODEC_TRIANGLE : LUDUS_SCENE_HIT_CODEC_NONE;
    uint payloadWords = isSurface == true ? LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS : 0;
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
        record.Identity.yzw =
            uint3(interaction.Primitive.InstanceIndex, triangleIndex, asuint(interaction.DistanceWorld));
        record.Payload = uint4(asuint(barycentric), 0, 0);
    }
    return record;
}
/// Validate and decode a record that EncodeSceneHitRecord wrote for this sampleIndex and slot, reconstructing the
/// interaction with incomingRay, the reader's ray (its direction is not validated). Returns Surface, Miss, or Failure
/// with queries latched: StoredRecord for an unwritten (zero) record, another sample or slot, or a stored failure;
/// HitRecord for another generation or view, an unknown revision, result, codec or primitive, a wrong payload count,
/// nonzero reserved or unused bits, or out-of-range identity, distance or barycentrics. Charges no query; a stale or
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
    primitive.Kind = ScenePrimitiveKind::Triangle;
    primitive.InstanceIndex = record.Identity.y;
    primitive.PrimitiveIndex = record.Identity.z;
    primitive.Generation = scene.Generation;
    float distanceWorld = asfloat(record.Identity.w);
    float2 barycentric = asfloat(record.Payload.xy);
    if (result != uint(SceneQuery::Surface) || codec != LUDUS_SCENE_HIT_CODEC_TRIANGLE ||
        payloadWords != LUDUS_SCENE_HIT_TRIANGLE_PAYLOAD_WORDS ||
        IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_HIT_RECORD);
        return SceneQuery::Failure;
    }
    outInteraction = MakeSceneTriangleInteraction(scene,
                                                  primitive.PrimitiveIndex,
                                                  barycentric,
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
