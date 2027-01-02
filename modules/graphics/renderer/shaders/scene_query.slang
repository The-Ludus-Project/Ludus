// Generated from scene_query.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Scene query interface v2 with its triangle and analytic providers: generation-scoped primitive references,
// primitive exclusions, reconstructed interactions, a versioned 48-byte hit record codec and an explicit adapter to
// the interface v1 SurfaceHit. scene_shader.slang includes this file, so every scene compute and ray program can opt in
// by calling these functions; the v1 operations, records and packages are unchanged. The contract is
// docs/architecture/shared-scene-shader-contract.md#mixed-geometry-queries-proposed-v2 and the authoring guide is
// docs/development/render-graph-scene-shaders.md#query-scenes-through-interface-v2.
//
// The package's scene_interface.scene_query_providers chooses the providers at build time; the authored shader does not
// change with them. TriangleBvh, the default, walks the renderer's packed BVH in compute (ray_bvh_traversal.slang) and
// TriangleScan tests every packed triangle, its full-scan control. Analytic scans spheres, planes, half-planes and masks
// (scene_analytic.slang), Voxel walks cooked grids and Field marches bounded distance fields within a step budget
// (scene_field.slang). Every provider answers over the closed interval [MinDistanceWorld, MaxDistanceWorld],
// whatever traversal strategy the package selects, and the nearest answer wins. Exact distance ties resolve in one
// stable order: source identity, then instance, then local feature. The order of the providers changes no result.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly Approach to Deferred
// Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ : like their buffer, a hit record stores identity
// and barycentrics and later passes reconstruct attributes; this record also binds generation, sample, slot, view
// and codec revision so a stale record fails instead of shading.
// Analytic spheres, unbounded planes, half-planes and planar masks, and their provider.
// Bounded distance fields and their provider.
// Thanks to Ulschmid et al., NAADF §§3.1–3.3 (doi:10.1111/cgf.70413), for the shared three-level
// hierarchy and inline 30-bit directional empty-space bounds, and to Amanatides and Woo, "A Fast
// Voxel Traversal Algorithm for Ray Tracing", Eurographics 1987, pp. 3–10, for grid stepping.
// Zero bound bits always mean "skip only this node" so bounds remain a derived cache.
// A packed triangle hit of the v2 triangle provider.
// The nearest hit over every provider, before reconstruction.
// Excluded primitives resolved to each provider's own indices.
// The full-scan control: every packed triangle through the BVH provider's own intersection, coverage and tie rules.
// Triangles come in ascending order, so the lower packed index already wins between equal keys.
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
// True when candidate replaces chosen: closer, or first in the stable order at exactly the same distance.
// Fold the analytic provider's answer into hit.
// Fold the field provider's answer into hit. An exhausted march leaves its mark beside whatever hit is kept.
// Narrow the caller's view only for traversal. Exclusions, hit records and interaction replay
// still validate against the caller's generation and the full shared representation inventory.
// Visit only non-triangle (procedural) providers: analytic spheres/planes, cooked voxel grids and
// bounded fields.
// Visit the kernel's providers in the package's order and keep the nearest answer, or stop at the first blocker of a
// visibility query. Each later provider only searches up to the hit kept so far.
// True when a provider could not finish and what it left open could change a closest answer: any full traversal stack,
// or an exhausted field march whose undecided part begins no farther than the kept hit.
// The interface version and a view this build can serve; latches the failure otherwise.
// A current triangle reference: this generation, an in-range index and the owning instance its triangle records.
// A current analytic reference: this generation, an in-range index of the same shape and its owning instance.
// A current field reference: this generation, an in-range index and its owning instance.
// Resolve one exclusion to a provider index, SCENE_INVALID_INDEX for the other providers; latch HitRecord otherwise.
// The interaction of a triangle hit, reconstructed exactly as GetSurfaceHit does for v1 consumers.
// The tangent of a sphere's longitude at a unit local position: +X at the poles, where longitude is undefined.
// Longitude over [0, 1) from local +X towards +Y, then colatitude over [0, 1] from local +Z.
// The interaction of an analytic hit. The normal is the inverse transpose of the surface's transform applied to the
// local outward normal, so an uneven or mirroring transform keeps the front side. Nothing refers to a triangle.
// The interaction of a field hit at a converged local position, invalid where the field has no normal. The normal is the
// inverse transpose of the field's transform applied to the confirmed local gradient. A field has no surface
// parameterization, so its texture coordinates are zero and its tangent is an arbitrary one.
// True for a view that this kernel serves and that admits the representation.
// Apply the same analytic contract before packing, after unpacking and at direct interaction consumers.
// Apply the same field contract before packing, after unpacking and at direct interaction consumers: the stored position
// must lie on the field's surface, within the tolerance a march converges to, and have a normal there.
// The payload's local position: the stored x and y on a plane or screen, or a sphere's three words.
// Apply the same triangle contract before packing, after unpacking and at direct interaction consumers.
// The packed triangle and barycentrics of a current, well-formed triangle interaction, without failing.
// A current, well-formed interaction of any admitted representation, whose codec matches its primitive.
// Admit an interaction for a consumer, latching InvalidArgument for an invalid or empty interaction, HitRecord for
// another generation, an unknown representation or codec or malformed data.
// A sphere, plane or field: one constant, opaque, non-emissive material and no triangle.
// Payload words a codec stores; zero for a miss, a failure and an unknown codec.
// The primitive kind a stored codec implies; None for an unknown codec.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "scene_analytic.slang"
#include "scene_field.slang"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
// The graph linker binds both masks together. Keep standalone kernels and legacy provider lists unchanged.
uint GetSceneCollectionRepresentations(uint admitted, bool isVisibility)
{
#if defined(LUDUS_SCENE_SURFACE_COLLECTION) && defined(LUDUS_SCENE_BLOCKER_COLLECTION)
    return admitted & (isVisibility == true ? LUDUS_SCENE_BLOCKER_COLLECTION : LUDUS_SCENE_SURFACE_COLLECTION);
#else
    return admitted;
#endif
}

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
#endif
Ray LudusSceneQueryZero0()
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
ScenePrimitive LudusSceneQueryZero1()
{
    ScenePrimitive value;
    value.Kind = ScenePrimitiveKind(0u);
    value.InstanceIndex = 0u;
    value.PrimitiveIndex = 0u;
    value.Generation = uint2(0u);
    return value;
}
SceneInteraction LudusSceneQueryZero2()
{
    SceneInteraction value;
    value.IncomingRay = LudusSceneQueryZero0();
    value.Primitive = LudusSceneQueryZero1();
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
BvhHit LudusSceneQueryZero3()
{
    BvhHit value;
    value.Triangle = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.HasExceededStack = false;
    return value;
}
SceneProviderHit LudusSceneQueryZero4()
#else
SceneProviderHit LudusSceneQueryZero3()
#endif
#else
SceneTriangleHit LudusSceneQueryZero3()
{
    SceneTriangleHit value;
    value.Triangle = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.HasExceededStack = false;
    return value;
}
SceneProviderHit LudusSceneQueryZero4()
#endif
{
    SceneProviderHit value;
    value.Kind = ScenePrimitiveKind(0u);
    value.Index = 0u;
    value.VoxelPayload = uint4(0u);
    value.VoxelKey = uint4(0u);
    value.DistanceWorld = 0.0f;
    value.Parameters = float3(0.0f);
    value.HasExceededStack = false;
    value.IsFieldUndecided = false;
    value.FieldUndecidedWorld = 0.0f;
    return value;
}
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
SceneProviderExclusions LudusSceneQueryZero5()
#else
SceneProviderExclusions LudusSceneQueryZero4()
#endif
#else
SceneProviderExclusions LudusSceneQueryZero5()
#endif
{
    SceneProviderExclusions value;
    value.Triangles = uint2(0u);
    value.Analytics = uint2(0u);
    value.Fields = uint2(0u);
    value.FirstVoxel = uint2(0u);
    value.SecondVoxel = uint2(0u);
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
    value.IncomingRay = LudusSceneQueryZero0();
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
#line 212 "scene_query.lusl"
static const uint SCENE_QUERY_API_VERSION = 2u;
#line 214 "scene_query.lusl"
static const uint SCENE_PRIMITIVE_EXCLUSION_CAPACITY = 2u;
#line 216 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_WORDS = 3u;
static const uint SCENE_HIT_RECORD_BYTES = 48u;
#line 219 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_REVISION = 1u;
#line 221 "scene_query.lusl"
static const uint SCENE_REPRESENTATION_VOXEL = 4u;
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 223 "scene_query.lusl"
static const uint SCENE_VOXEL_MASK = SCENE_REPRESENTATION_VOXEL;
#else
#line 225 "scene_query.lusl"
static const uint SCENE_VOXEL_MASK = 0u;
#endif
#line 228 "scene_query.lusl"
static const uint SCENE_REPRESENTATION_FIELD = 8u;
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 230 "scene_query.lusl"
static const uint SCENE_FIELD_MASK = SCENE_REPRESENTATION_FIELD;
#else
#line 232 "scene_query.lusl"
static const uint SCENE_FIELD_MASK = 0u;
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 236 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = (12u | SCENE_REPRESENTATION_TRIANGLES) | SCENE_REPRESENTATION_ANALYTIC;
#else
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = (4u | SCENE_REPRESENTATION_TRIANGLES) | SCENE_REPRESENTATION_ANALYTIC;
#endif
#else
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = (8u | SCENE_REPRESENTATION_TRIANGLES) | SCENE_REPRESENTATION_ANALYTIC;
#else
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = (0u | SCENE_REPRESENTATION_TRIANGLES) | SCENE_REPRESENTATION_ANALYTIC;
#endif
#endif
#else
#line 238 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = 12u | SCENE_REPRESENTATION_TRIANGLES;
#else
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = 4u | SCENE_REPRESENTATION_TRIANGLES;
#endif
#else
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = 8u | SCENE_REPRESENTATION_TRIANGLES;
#else
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = 0u | SCENE_REPRESENTATION_TRIANGLES;
#endif
#endif
#endif
#line 241 "scene_query.lusl"
static const uint SCENE_TIE_KEY_WORDS = 4u;
#line 244 "scene_query.lusl"
enum class ScenePrimitiveKind : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Voxel = 4u,
    Plane = 3u,
    HalfPlane = 5u,
    PlanarMask = 7u,
    Field = 6u,
};
#line 256 "scene_query.lusl"
enum class SceneHitCodec : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Voxel = 4u,
    Plane = 3u,
    HalfPlane = 5u,
    PlanarMask = 7u,
    Field = 6u,
};
#line 271 "scene_query.lusl"
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;
    uint PrimitiveIndex;
    uint2 Generation;
};
#line 279 "scene_query.lusl"
ScenePrimitive MakeEmptyScenePrimitive()
{
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::None;
    result.InstanceIndex = SCENE_INVALID_INDEX;
    result.PrimitiveIndex = SCENE_INVALID_INDEX;
    result.Generation = uint2(0u);
    return result;
}
#line 289 "scene_query.lusl"
bool AreScenePrimitivesEqual(ScenePrimitive first, ScenePrimitive second)
{
    return (((first.Kind == second.Kind) && (first.InstanceIndex == second.InstanceIndex)) && (first.PrimitiveIndex == second.PrimitiveIndex)) && (all(first.Generation == second.Generation) == true);
}
#line 297 "scene_query.lusl"
struct ScenePrimitiveExclusions
{
    ScenePrimitive First;
    ScenePrimitive Second;
};
#line 303 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions()
{
    ScenePrimitiveExclusions result;
    result.First = MakeEmptyScenePrimitive();
    result.Second = MakeEmptyScenePrimitive();
    return result;
}
#line 311 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first)
{
    ScenePrimitiveExclusions result = MakeScenePrimitiveExclusions();
    result.First = first;
    return result;
}
#line 318 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first, ScenePrimitive second)
{
    ScenePrimitiveExclusions result;
    result.First = first;
    result.Second = second;
    return result;
}
#line 329 "scene_query.lusl"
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
#line 355 "scene_query.lusl"
struct SceneHitRecord
{
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
};
#line 362 "scene_query.lusl"
enum class PrimaryVisibilityRoute : uint
{
    RayOnly = 0u,
    Hybrid = 1u,
};
#line 368 "scene_query.lusl"
struct PrimarySensorContract
{
    float2 JitterPixel;
    bool HasThinLens;
    float ShutterOffset;
};
#line 375 "scene_query.lusl"
PrimarySensorContract MakeCenterPinholeSensorContract()
{
    PrimarySensorContract contract;
    contract.JitterPixel = float2(0.5f);
    contract.HasThinLens = false;
    contract.ShutterOffset = 0.0f;
    return contract;
}
#line 384 "scene_query.lusl"
bool CanUseVisibilityPrimary(PrimarySensorContract contract)
{
    return ((all(contract.JitterPixel == float2(0.5f)) == true) && (contract.HasThinLens == false)) && (contract.ShutterOffset == 0.0f);
}
#line 391 "scene_query.lusl"
PrimaryVisibilityRoute SelectPrimaryVisibilityRoute(PrimaryVisibilityRoute requested, PrimarySensorContract contract)
{
    return ((requested == PrimaryVisibilityRoute::Hybrid) && (CanUseVisibilityPrimary(contract) == true)) ? PrimaryVisibilityRoute::Hybrid : PrimaryVisibilityRoute::RayOnly;
}
#line 493 "scene_query.lusl"
struct SceneVoxelGrid
{
    uint3 Size;
    uint Nodes;
    uint FirstMaterial;
    uint2 SourceId;
    float3 OriginWorld;
    float3x3 WorldToCell;
};
#line 503 "scene_query.lusl"
uint GetVoxelDirectory(SceneContext scene)
{
    uint4 header = LoadSceneAnalyticHeader(scene);
    return header.w + (header.z * 8u);
}
#line 509 "scene_query.lusl"
SceneVoxelGrid GetSceneVoxelGrid(uint directory, uint index)
{
    uint base = (directory + 1u) + (index * 6u);
    float4 origin = SceneValue(base + 3u);
    uint4 size = asuint(SceneValue(base + 4u));
    SceneVoxelGrid grid;
    grid.Size = size.xyz;
    grid.Nodes = directory + size.w;
    grid.SourceId = asuint(SceneValue(base + 5u).xy);
    grid.FirstMaterial = asuint(origin.w);
    grid.OriginWorld = origin.xyz;
    grid.WorldToCell = float3x3(SceneValue(base).xyz, SceneValue(base + 1u).xyz, SceneValue(base + 2u).xyz);
    return grid;
}
#line 524 "scene_query.lusl"
uint GetVoxelLinearIndex(uint3 cell, uint3 size)
{
    return (((cell.z * size.y) + cell.y) * size.x) + cell.x;
}
#line 529 "scene_query.lusl"
uint GetVoxelNode(SceneVoxelGrid grid, uint index)
{
    uint4 nodes = asuint(SceneValue(grid.Nodes + (index / 4u)));
    return nodes[index % 4u];
}
#line 535 "scene_query.lusl"
uint GetVoxelMaterial(SceneVoxelGrid grid, uint3 cell, out uint outEdge, out uint outBounds)
{
    outEdge = 16u;
    uint3 chunks = (grid.Size + uint3(outEdge - 1u)) / outEdge;
    uint node = GetVoxelNode(grid, GetVoxelLinearIndex(cell / outEdge, chunks));
    for (uint level = 0u; (level < 2u) && ((node & 3u) == 2u); level++)
    {
        outEdge /= 4u;
        uint3 local = (cell / outEdge) % 4u;
        node = GetVoxelNode(grid, (node >> 2u) + GetVoxelLinearIndex(local, uint3(4u)));
    }
    if ((node & 3u) == 1u)
    {
        outBounds = 0u;
        return node >> 2u;
    }
    outBounds = node >> 2u;
    return 0u;
}
#line 555 "scene_query.lusl"
bool IsVoxelPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if (((primitive.Kind != ScenePrimitiveKind::Voxel) || ((scene.Representations & SCENE_REPRESENTATION_VOXEL) == 0u)) || (all(primitive.Generation == scene.Generation) == false))
    {
#line 560 "scene_query.lusl"
        return false;
    }
    uint directory = GetVoxelDirectory(scene);
    uint2 header = asuint(SceneValue(directory).xy);
    uint index = primitive.InstanceIndex - header.y;
    if (index >= header.x)
    {
        return false;
    }
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, index);
    return primitive.PrimitiveIndex < ((grid.Size.x * grid.Size.y) * grid.Size.z);
}
#line 573 "scene_query.lusl"
bool IsVoxelHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if ((((IsVoxelPrimitiveCurrent(scene, primitive) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (payload.w > 6u))
    {
#line 578 "scene_query.lusl"
        return false;
    }
    uint directory = GetVoxelDirectory(scene);
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, primitive.InstanceIndex - asuint(SceneValue(directory).y));
    if ((any(payload.xyz >= grid.Size) == true) || (GetVoxelLinearIndex(payload.xyz, grid.Size) != primitive.PrimitiveIndex))
    {
        return false;
    }
    uint edge;
    uint bounds;
    return GetVoxelMaterial(grid, payload.xyz, edge, bounds) != 0u;
}
#line 591 "scene_query.lusl"
SceneInteraction MakeVoxelInteraction(SceneContext scene, uint instance, uint4 payload, Ray ray, float distanceWorld, bool isFrontFace)
{
#line 594 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    uint directory = GetVoxelDirectory(scene);
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, instance - asuint(SceneValue(directory).y));
    uint edge;
    uint bounds;
    uint material = GetVoxelMaterial(grid, payload.xyz, edge, bounds);
    result.IncomingRay = ray;
    result.Primitive.Kind = ScenePrimitiveKind::Voxel;
    result.Primitive.InstanceIndex = instance;
    result.Primitive.PrimitiveIndex = GetVoxelLinearIndex(payload.xyz, grid.Size);
    result.Primitive.Generation = scene.Generation;
    result.FeatureKey = result.Primitive.PrimitiveIndex;
    result.Payload = payload;
    result.Codec = SceneHitCodec::Voxel;
    result.SourceId = grid.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = ray.OriginWorld + (ray.DirectionWorld * distanceWorld);
    result.PositionErrorWorld = max((abs(ray.OriginWorld) + abs(ray.DirectionWorld * distanceWorld)) * SCENE_ANALYTIC_POSITION_ROUNDING, float3(SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD));
#line 613 "scene_query.lusl"
    if (payload.w != 0u)
    {
        float3 normalWorld = NormalizeOrZero(grid.WorldToCell[(payload.w - 1u) / 2u]);
        if ((payload.w % 2u) != 0u)
        {
            normalWorld = -normalWorld;
        }
        result.GeometricNormalWorld = normalWorld;
        result.ShadingNormalWorld = normalWorld;
        float3 tangentAxis = (abs(normalWorld.x) < 0.5f) ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
        result.TangentWorld = float4(NormalizeOrZero(cross(tangentAxis, normalWorld)), 1.0f);
    }
    result.MaterialIndex = (grid.FirstMaterial + material) - 1u;
    result.SourceMaterialIndex = material;
    result.MaterialSlot = material;
    result.MaterialKind = SceneMaterialKind::Assigned;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.IsFrontFace = isFrontFace;
    result.IsValid = material != 0u;
    return result;
}
#line 636 "scene_query.lusl"
uint4 GetSceneTriangleTieKey(uint triangleIndex)
{
    uint base = triangleIndex * 16u;
    uint2 sourceId = asuint(SceneValue(base + 7u).zw);
    return uint4(sourceId.y, sourceId.x, asuint(SceneValue(base + 3u).w), asuint(SceneValue(base + 2u).w));
}
#line 646 "scene_query.lusl"
struct SceneTriangleHit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack;
};
#line 654 "scene_query.lusl"
struct SceneProviderHit
{
    ScenePrimitiveKind Kind;
    uint Index;
    uint4 VoxelPayload;
    uint4 VoxelKey;
    float DistanceWorld;
    float3 Parameters;
    bool HasExceededStack;
    bool IsFieldUndecided;
    float FieldUndecidedWorld;
};
#line 667 "scene_query.lusl"
struct SceneProviderExclusions
{
    uint2 Triangles;
    uint2 Analytics;
    uint2 Fields;
    uint2 FirstVoxel;
    uint2 SecondVoxel;
};
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 687 "scene_query.lusl"
BvhHit ScanSceneTriangles(BvhRay ray, bool isVisibility, uint2 excludedTriangles)
{
    BvhHit result = LudusSceneQueryZero3();
    result.Triangle = 4294967295u;
    float closestWorld = ray.MaximumDistanceWorld;
    for (uint triangle = 0u; triangle < Counts.x; triangle++)
    {
        if (any(uint2(triangle) == excludedTriangles) == true)
        {
            continue;
        }
        float distanceWorld;
        float2 barycentric;
        if (IntersectBvhTriangle(triangle, ray, closestWorld, distanceWorld, barycentric) == false)
        {
            continue;
        }
        if (((result.Triangle != 4294967295u) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(GetSceneTriangleTieKey(triangle), GetSceneTriangleTieKey(result.Triangle)) == false))
        {
#line 707 "scene_query.lusl"
            continue;
        }
        if (IsBvhCandidateAccepted(triangle, barycentric) == false)
        {
            continue;
        }
        closestWorld = distanceWorld;
        result.Triangle = triangle;
        result.DistanceWorld = distanceWorld;
        result.Barycentric = barycentric;
        if (isVisibility == true)
        {
            return result;
        }
    }
    return result;
}
#endif
#line 725 "scene_query.lusl"
#else
#line 749 "scene_query.lusl"
#endif
SceneTriangleHit TraceSceneTriangles(Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 728 "scene_query.lusl"
    BvhRay bvhRay;
    bvhRay.OriginWorld = ray.OriginWorld;
    bvhRay.DirectionWorld = ray.DirectionWorld;
    bvhRay.MinimumDistanceWorld = ray.MinDistanceWorld;
    bvhRay.MaximumDistanceWorld = maximumDistanceWorld;
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 734 "scene_query.lusl"
    BvhHit traced = ScanSceneTriangles(bvhRay, isVisibility, excludedTriangles);
#else
#line 736 "scene_query.lusl"
    SceneStableTieOrder order;
    BvhHit traced = TraceBvhInTieOrder(bvhRay, isVisibility, excludedTriangles, order);
#endif
#line 739 "scene_query.lusl"
    SceneTriangleHit hit;
    hit.Triangle = traced.Triangle;
    hit.DistanceWorld = traced.DistanceWorld;
    hit.Barycentric = traced.Barycentric;
    hit.HasExceededStack = traced.HasExceededStack;
#else
#line 752 "scene_query.lusl"
    SceneTriangleHit hit = LudusSceneQueryZero3();
    hit.Triangle = SCENE_INVALID_INDEX;
#endif
    return hit;
}
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 759 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
        return GetSceneTriangleTieKey(hit.Index);
    }
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
        return hit.VoxelKey;
    }
    if (hit.Kind == ScenePrimitiveKind::Field)
    {
        return GetSceneFieldTieKey(GetSceneField(scene, hit.Index));
    }
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 776 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
        return true;
    }
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 786 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 791 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 811 "scene_query.lusl"
void TraceVoxelGrid(SceneContext scene, SceneVoxelGrid grid, uint instance, Ray ray, SceneProviderExclusions excluded, inout SceneProviderHit inoutHit)
{
#line 814 "scene_query.lusl"
    float3 originCell = mul(grid.WorldToCell, ray.OriginWorld - grid.OriginWorld);
    float3 directionCell = mul(grid.WorldToCell, ray.DirectionWorld);
    float distanceWorld = ray.MinDistanceWorld;
    float farWorld = FLOAT32_MAX;
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    uint face = 0u;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        float origin = originCell[axis];
        float direction = directionCell[axis];
        if (direction == 0.0f)
        {
            if ((origin < 0.0f) || (origin >= float(grid.Size[axis])))
            {
                return;
            }
            continue;
        }
        float lower = (-origin) / direction;
        float upper = (float(grid.Size[axis]) - origin) / direction;
        float nearWorld = min(lower, upper);
        farWorld = min(farWorld, max(lower, upper));
        if ((nearWorld > distanceWorld) || ((nearWorld == distanceWorld) && (face == 0u)))
        {
            distanceWorld = nearWorld;
            face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
        }
    }
#line 844 "scene_query.lusl"
    uint limit = (grid.Size.x + grid.Size.y) + grid.Size.z;
    for (uint stepIndex = 0u; stepIndex < limit; stepIndex++)
    {
        if ((distanceWorld >= farWorld) || (distanceWorld > maximumWorld))
        {
            return;
        }
        uint3 cell = uint3(0u);
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            float positionCell = originCell[axis] + (distanceWorld * direction);
            float plane = floor(positionCell + 0.5f);
            if ((direction != 0.0f) && (((plane - originCell[axis]) / direction) == distanceWorld))
            {
                positionCell = plane;
                if ((stepIndex != 0u) && (face == 0u))
                {
                    face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
                }
            }
            float coordinate = (direction < 0.0f) ? ((-floor(-positionCell)) - 1.0f) : floor(positionCell);
            if ((coordinate < 0.0f) || (coordinate >= float(grid.Size[axis])))
            {
                return;
            }
            cell[axis] = uint(coordinate);
        }
        uint edge;
        uint bounds;
        uint material = GetVoxelMaterial(grid, cell, edge, bounds);
        uint feature = GetVoxelLinearIndex(cell, grid.Size);
        uint2 identity = uint2(instance, feature);
        if (((material != 0u) && (all(excluded.FirstVoxel == identity) == false)) && (all(excluded.SecondVoxel == identity) == false))
        {
            uint4 key = uint4(grid.SourceId.yx, instance, feature);
            if (((inoutHit.Kind == ScenePrimitiveKind::None) || (distanceWorld < inoutHit.DistanceWorld)) || (IsSceneTieKeyBefore(key, GetSceneHitTieKey(scene, inoutHit)) == true))
            {
#line 883 "scene_query.lusl"
                inoutHit.Kind = ScenePrimitiveKind::Voxel;
                inoutHit.Index = instance;
                inoutHit.DistanceWorld = distanceWorld;
                inoutHit.VoxelPayload = uint4(cell, face);
                inoutHit.VoxelKey = key;
            }
            return;
        }
        if (material != 0u)
        {
            edge = 1u;
        }
        float nextWorld = farWorld;
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            if (direction != 0.0f)
            {
                uint nodeCoordinate = cell[axis] / edge;
                uint minNode = nodeCoordinate;
                uint maxNode = nodeCoordinate + 1u;
                if (material == 0u)
                {
                    uint negativeBound = (bounds >> (((axis * 2u) * 5u) & 31u)) & 31u;
                    uint positiveBound = (bounds >> ((((axis * 2u) + 1u) * 5u) & 31u)) & 31u;
                    minNode = nodeCoordinate - negativeBound;
                    maxNode = (nodeCoordinate + positiveBound) + 1u;
                }
                uint boundary = ((direction > 0.0f) ? maxNode : minNode) * edge;
                nextWorld = min(nextWorld, (float(boundary) - originCell[axis]) / direction);
            }
        }
        if (nextWorld <= distanceWorld)
        {
            inoutHit.HasExceededStack = true;
            return;
        }
        face = 0u;
        distanceWorld = nextWorld;
    }
    if ((distanceWorld < farWorld) && (distanceWorld <= maximumWorld))
    {
        inoutHit.HasExceededStack = true;
    }
}
#endif
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 931 "scene_query.lusl"
void ReduceSceneFields(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_FIELD) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 936 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneFieldHit traced = TraceSceneFields(scene, ray, maximumWorld, isVisibility, excluded);
    inoutHit.IsFieldUndecided = traced.IsUndecided;
    inoutHit.FieldUndecidedWorld = traced.UndecidedWorld;
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind::Field;
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#endif
#else
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 759 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
        return GetSceneTriangleTieKey(hit.Index);
    }
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
        return hit.VoxelKey;
    }
    if (hit.Kind == ScenePrimitiveKind::Field)
    {
        return GetSceneFieldTieKey(GetSceneField(scene, hit.Index));
    }
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 776 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
        return true;
    }
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 786 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 791 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#line 811 "scene_query.lusl"
void TraceVoxelGrid(SceneContext scene, SceneVoxelGrid grid, uint instance, Ray ray, SceneProviderExclusions excluded, inout SceneProviderHit inoutHit)
{
#line 814 "scene_query.lusl"
    float3 originCell = mul(grid.WorldToCell, ray.OriginWorld - grid.OriginWorld);
    float3 directionCell = mul(grid.WorldToCell, ray.DirectionWorld);
    float distanceWorld = ray.MinDistanceWorld;
    float farWorld = FLOAT32_MAX;
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    uint face = 0u;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        float origin = originCell[axis];
        float direction = directionCell[axis];
        if (direction == 0.0f)
        {
            if ((origin < 0.0f) || (origin >= float(grid.Size[axis])))
            {
                return;
            }
            continue;
        }
        float lower = (-origin) / direction;
        float upper = (float(grid.Size[axis]) - origin) / direction;
        float nearWorld = min(lower, upper);
        farWorld = min(farWorld, max(lower, upper));
        if ((nearWorld > distanceWorld) || ((nearWorld == distanceWorld) && (face == 0u)))
        {
            distanceWorld = nearWorld;
            face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
        }
    }
#line 844 "scene_query.lusl"
    uint limit = (grid.Size.x + grid.Size.y) + grid.Size.z;
    for (uint stepIndex = 0u; stepIndex < limit; stepIndex++)
    {
        if ((distanceWorld >= farWorld) || (distanceWorld > maximumWorld))
        {
            return;
        }
        uint3 cell = uint3(0u);
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            float positionCell = originCell[axis] + (distanceWorld * direction);
            float plane = floor(positionCell + 0.5f);
            if ((direction != 0.0f) && (((plane - originCell[axis]) / direction) == distanceWorld))
            {
                positionCell = plane;
                if ((stepIndex != 0u) && (face == 0u))
                {
                    face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
                }
            }
            float coordinate = (direction < 0.0f) ? ((-floor(-positionCell)) - 1.0f) : floor(positionCell);
            if ((coordinate < 0.0f) || (coordinate >= float(grid.Size[axis])))
            {
                return;
            }
            cell[axis] = uint(coordinate);
        }
        uint edge;
        uint bounds;
        uint material = GetVoxelMaterial(grid, cell, edge, bounds);
        uint feature = GetVoxelLinearIndex(cell, grid.Size);
        uint2 identity = uint2(instance, feature);
        if (((material != 0u) && (all(excluded.FirstVoxel == identity) == false)) && (all(excluded.SecondVoxel == identity) == false))
        {
            uint4 key = uint4(grid.SourceId.yx, instance, feature);
            if (((inoutHit.Kind == ScenePrimitiveKind::None) || (distanceWorld < inoutHit.DistanceWorld)) || (IsSceneTieKeyBefore(key, GetSceneHitTieKey(scene, inoutHit)) == true))
            {
#line 883 "scene_query.lusl"
                inoutHit.Kind = ScenePrimitiveKind::Voxel;
                inoutHit.Index = instance;
                inoutHit.DistanceWorld = distanceWorld;
                inoutHit.VoxelPayload = uint4(cell, face);
                inoutHit.VoxelKey = key;
            }
            return;
        }
        if (material != 0u)
        {
            edge = 1u;
        }
        float nextWorld = farWorld;
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            if (direction != 0.0f)
            {
                uint nodeCoordinate = cell[axis] / edge;
                uint minNode = nodeCoordinate;
                uint maxNode = nodeCoordinate + 1u;
                if (material == 0u)
                {
                    uint negativeBound = (bounds >> (((axis * 2u) * 5u) & 31u)) & 31u;
                    uint positiveBound = (bounds >> ((((axis * 2u) + 1u) * 5u) & 31u)) & 31u;
                    minNode = nodeCoordinate - negativeBound;
                    maxNode = (nodeCoordinate + positiveBound) + 1u;
                }
                uint boundary = ((direction > 0.0f) ? maxNode : minNode) * edge;
                nextWorld = min(nextWorld, (float(boundary) - originCell[axis]) / direction);
            }
        }
        if (nextWorld <= distanceWorld)
        {
            inoutHit.HasExceededStack = true;
            return;
        }
        face = 0u;
        distanceWorld = nextWorld;
    }
    if ((distanceWorld < farWorld) && (distanceWorld <= maximumWorld))
    {
        inoutHit.HasExceededStack = true;
    }
}
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 931 "scene_query.lusl"
void ReduceSceneFields(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_FIELD) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 936 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneFieldHit traced = TraceSceneFields(scene, ray, maximumWorld, isVisibility, excluded);
    inoutHit.IsFieldUndecided = traced.IsUndecided;
    inoutHit.FieldUndecidedWorld = traced.UndecidedWorld;
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind::Field;
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#endif
#else
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 759 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
        return GetSceneTriangleTieKey(hit.Index);
    }
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
        return hit.VoxelKey;
    }
    if (hit.Kind == ScenePrimitiveKind::Field)
    {
        return GetSceneFieldTieKey(GetSceneField(scene, hit.Index));
    }
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 776 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
        return true;
    }
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 786 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 791 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#line 931 "scene_query.lusl"
void ReduceSceneFields(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_FIELD) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
#line 936 "scene_query.lusl"
        return;
    }
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneFieldHit traced = TraceSceneFields(scene, ray, maximumWorld, isVisibility, excluded);
    inoutHit.IsFieldUndecided = traced.IsUndecided;
    inoutHit.FieldUndecidedWorld = traced.UndecidedWorld;
    if (traced.Index == SCENE_INVALID_INDEX)
    {
        return;
    }
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind::Field;
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
        inoutHit = candidate;
    }
}
#endif
#endif
#endif
#line 959 "scene_query.lusl"
uint4 GetSceneInteractionTieKey(SceneInteraction interaction)
{
    return uint4(interaction.SourceId.y, interaction.SourceId.x, interaction.Primitive.InstanceIndex, interaction.FeatureKey);
}
#line 968 "scene_query.lusl"
bool IsSceneInteractionCloser(SceneInteraction candidate, SceneInteraction chosen)
{
    if (((chosen.IsValid == false) || (chosen.Primitive.Kind == ScenePrimitiveKind::None)) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
#line 973 "scene_query.lusl"
        return true;
    }
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneInteractionTieKey(candidate), GetSceneInteractionTieKey(chosen)) == true);
}
#line 980 "scene_query.lusl"
SceneContext SelectSceneQueryCollection(SceneContext scene, bool isVisibility)
{
    SceneContext view = scene;
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 984 "scene_query.lusl"
    view.Representations = GetSceneCollectionRepresentations(scene.Representations, isVisibility);
#endif
#line 986 "scene_query.lusl"
    return view;
}
#line 990 "scene_query.lusl"
SceneProviderHit TraceSceneProceduralProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
#line 993 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    SceneProviderHit result = LudusSceneQueryZero4();
#else
    SceneProviderHit result = LudusSceneQueryZero3();
#endif
#else
    SceneProviderHit result = LudusSceneQueryZero4();
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 995 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 998 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
                break;
            }
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
        }
    }
#endif
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 1014 "scene_query.lusl"
    ReduceSceneFields(scene, ray, isVisibility, exclusions.Fields, result);
#endif
#line 1016 "scene_query.lusl"
    return result;
}
#line 1020 "scene_query.lusl"
SceneProviderHit TraceSceneProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
#line 1023 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    SceneProviderHit result = LudusSceneQueryZero4();
#else
    SceneProviderHit result = LudusSceneQueryZero3();
#endif
#else
    SceneProviderHit result = LudusSceneQueryZero4();
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#line 1025 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#endif
#line 1027 "scene_query.lusl"
    if (((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) != 0u) && ((isVisibility == false) || (result.Kind == ScenePrimitiveKind::None)))
    {
#line 1030 "scene_query.lusl"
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
#line 1041 "scene_query.lusl"
            if (IsSceneHitCloser(scene, candidate, result) == true)
            {
                result = candidate;
            }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
        }
    }
#line 1056 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
                break;
            }
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
#endif
#endif
#else
#line 1046 "scene_query.lusl"
            result = candidate;
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
        }
    }
#line 1056 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
                break;
            }
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
#endif
#endif
        }
    }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#else
#line 1052 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 1056 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
                break;
            }
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
        }
    }
#endif
#endif
#endif
#if defined(LUDUS_SCENE_QUERY_FIELD_PROVIDER)
#line 1072 "scene_query.lusl"
    ReduceSceneFields(scene, ray, isVisibility, exclusions.Fields, result);
#endif
#line 1074 "scene_query.lusl"
    return result;
}
#line 1078 "scene_query.lusl"
bool IsSceneClosestUndecided(SceneProviderHit hit)
{
    return (hit.HasExceededStack == true) || ((hit.IsFieldUndecided == true) && ((hit.Kind == ScenePrimitiveKind::None) || (hit.FieldUndecidedWorld <= hit.DistanceWorld)));
}
#line 1085 "scene_query.lusl"
bool IsSceneQueryViewServed(SceneContext scene, inout RayQueryContext inoutQueries)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 1088 "scene_query.lusl"
    bool hasProvider = true;
#else
#line 1090 "scene_query.lusl"
    bool hasProvider = false;
#endif
#line 1092 "scene_query.lusl"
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
#line 1105 "scene_query.lusl"
bool IsSceneTrianglePrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    return (((primitive.Kind == ScenePrimitiveKind::Triangle) && (all(primitive.Generation == scene.Generation) == true)) && (primitive.PrimitiveIndex < Counts.x)) && (asuint(SceneValue((primitive.PrimitiveIndex * 16u) + 3u).w) == primitive.InstanceIndex);
}
#line 1113 "scene_query.lusl"
bool IsSceneAnalyticKind(ScenePrimitiveKind kind)
{
    return (((kind == ScenePrimitiveKind::Sphere) || (kind == ScenePrimitiveKind::Plane)) || (kind == ScenePrimitiveKind::HalfPlane)) || (kind == ScenePrimitiveKind::PlanarMask);
}
#line 1119 "scene_query.lusl"
bool IsSceneAnalyticPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if ((IsSceneAnalyticKind(primitive.Kind) == false) || (all(primitive.Generation == scene.Generation) == false))
    {
#line 1124 "scene_query.lusl"
        return false;
    }
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, primitive.PrimitiveIndex);
    return ((surface.IsValid == true) && (uint(surface.Kind) == uint(primitive.Kind))) && (surface.InstanceIndex == primitive.InstanceIndex);
}
#line 1131 "scene_query.lusl"
bool IsSceneFieldPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if ((primitive.Kind != ScenePrimitiveKind::Field) || (all(primitive.Generation == scene.Generation) == false))
    {
        return false;
    }
    SceneField field = GetSceneField(scene, primitive.PrimitiveIndex);
    return (field.IsValid == true) && (field.InstanceIndex == primitive.InstanceIndex);
}
#line 1141 "scene_query.lusl"
bool TryResolveSceneExclusion(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitive primitive, out uint outTriangle, out uint outAnalytic, out uint outField)
{
#line 1148 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outAnalytic = SCENE_INVALID_INDEX;
    outField = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
    {
        return true;
    }
    if (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true)
    {
        outTriangle = primitive.PrimitiveIndex;
        return true;
    }
    if (IsVoxelPrimitiveCurrent(scene, primitive) == true)
    {
        return true;
    }
    if (IsSceneAnalyticPrimitiveCurrent(scene, primitive) == true)
    {
        outAnalytic = primitive.PrimitiveIndex;
        return true;
    }
    if (IsSceneFieldPrimitiveCurrent(scene, primitive) == true)
    {
        outField = primitive.PrimitiveIndex;
        return true;
    }
    FailSceneQuery(inoutQueries, 31u);
    return false;
}
bool TryResolveSceneExclusions(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitiveExclusions exclusions, out SceneProviderExclusions outResolved)
{
#line 1182 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    outResolved = LudusSceneQueryZero5();
#else
    outResolved = LudusSceneQueryZero4();
#endif
#else
    outResolved = LudusSceneQueryZero5();
#endif
    outResolved.Triangles = uint2(SCENE_INVALID_INDEX);
    outResolved.Analytics = uint2(SCENE_INVALID_INDEX);
    outResolved.Fields = uint2(SCENE_INVALID_INDEX);
    uint firstTriangle;
    uint firstAnalytic;
    uint firstField;
    uint secondTriangle;
    uint secondAnalytic;
    uint secondField;
    if ((TryResolveSceneExclusion(scene, inoutQueries, exclusions.First, firstTriangle, firstAnalytic, firstField) == false) || (TryResolveSceneExclusion(scene, inoutQueries, exclusions.Second, secondTriangle, secondAnalytic, secondField) == false))
    {
#line 1195 "scene_query.lusl"
        return false;
    }
    outResolved.Triangles = uint2(firstTriangle, secondTriangle);
    outResolved.Analytics = uint2(firstAnalytic, secondAnalytic);
    outResolved.Fields = uint2(firstField, secondField);
    outResolved.FirstVoxel = (exclusions.First.Kind == ScenePrimitiveKind::Voxel) ? uint2(exclusions.First.InstanceIndex, exclusions.First.PrimitiveIndex) : uint2(SCENE_INVALID_INDEX);
#line 1202 "scene_query.lusl"
    outResolved.SecondVoxel = (exclusions.Second.Kind == ScenePrimitiveKind::Voxel) ? uint2(exclusions.Second.InstanceIndex, exclusions.Second.PrimitiveIndex) : uint2(SCENE_INVALID_INDEX);
#line 1204 "scene_query.lusl"
    return true;
}
#line 1207 "scene_query.lusl"
SceneInteraction MakeSceneTriangleInteraction(SceneContext scene, uint triangleIndex, float2 barycentric, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 1214 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    SurfaceHit hit = GetSurfaceHit(scene, triangleIndex, barycentric);
    if (hit.IsValid == false)
    {
        return result;
    }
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
#line 1246 "scene_query.lusl"
float3 GetSceneSphereTangentLocal(float3 positionLocal)
{
    float3 tangentLocal = float3(-positionLocal.y, positionLocal.x, 0.0f);
    return (dot(tangentLocal, tangentLocal) > SCENE_ANALYTIC_UNIT_TOLERANCE) ? tangentLocal : float3(1.0f, 0.0f, 0.0f);
}
#line 1252 "scene_query.lusl"
float2 GetSceneSphereTexcoordUv(float3 positionLocal)
{
    bool isPole = dot(positionLocal.xy, positionLocal.xy) <= SCENE_ANALYTIC_UNIT_TOLERANCE;
    float longitude = (isPole == true) ? 0.0f : (atan2(positionLocal.y, positionLocal.x) / (2.0f * PI));
    return float2((longitude < 0.0f) ? (longitude + 1.0f) : longitude, acos(clamp(positionLocal.z, -1.0f, 1.0f)) / PI);
}
#line 1260 "scene_query.lusl"
SceneInteraction MakeSceneAnalyticInteraction(SceneContext scene, uint analyticIndex, float3 positionLocal, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 1267 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, analyticIndex);
    if (surface.IsValid == false)
    {
        return result;
    }
    bool isSphere = surface.Kind == SceneAnalyticKind::Sphere;
    float3 normalLocal = (isSphere == true) ? positionLocal : float3(0.0f, 0.0f, 1.0f);
    float3 normalWorld = NormalizeOrZero(mul(transpose(surface.WorldToLocal), normalLocal));
    float3 tangentLocal = (isSphere == true) ? GetSceneSphereTangentLocal(positionLocal) : float3(1.0f, 0.0f, 0.0f);
    float3 tangentWorld = mul(surface.LocalToWorld, tangentLocal);
    tangentWorld = NormalizeOrZero(tangentWorld - (normalWorld * dot(normalWorld, tangentWorld)));
    float3x3 magnitudeToWorld = float3x3(abs(surface.LocalToWorld[0u]), abs(surface.LocalToWorld[1u]), abs(surface.LocalToWorld[2u]));
#line 1281 "scene_query.lusl"
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind(uint(surface.Kind));
    result.Primitive.InstanceIndex = surface.InstanceIndex;
    result.Primitive.PrimitiveIndex = analyticIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = surface.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = surface.OriginWorld + mul(surface.LocalToWorld, positionLocal);
    result.PositionErrorWorld = max((mul(magnitudeToWorld, abs(positionLocal)) + abs(surface.OriginWorld)) * SCENE_ANALYTIC_POSITION_ROUNDING, float3(SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD));
#line 1292 "scene_query.lusl"
    result.GeometricNormalWorld = normalWorld;
    result.ShadingNormalWorld = normalWorld;
    result.TangentWorld = float4(tangentWorld, 1.0f);
    result.TexcoordUv = (isSphere == true) ? GetSceneSphereTexcoordUv(positionLocal) : positionLocal.xy;
    result.MaterialIndex = surface.MaterialIndex;
    result.SourceMaterialIndex = surface.SourceMaterialIndex;
    result.MaterialKind = surface.MaterialKind;
    result.EmitterIndex = SCENE_INVALID_INDEX;
#line 1301 "scene_query.lusl"
    result.Codec = SceneHitCodec(uint(surface.Kind));
    result.Payload = (isSphere == true) ? uint4(asuint(positionLocal), 0u) : uint4(asuint(positionLocal.xy), 0u, 0u);
#line 1304 "scene_query.lusl"
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
#line 1311 "scene_query.lusl"
SceneInteraction MakeSceneFieldInteraction(SceneContext scene, uint fieldIndex, float3 positionLocal, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 1318 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    SceneField field = GetSceneField(scene, fieldIndex);
    float3 normalLocal;
    if ((field.IsValid == false) || (TryGetSceneFieldNormal(field, positionLocal, normalLocal) == false))
    {
        return result;
    }
    float3 normalWorld = NormalizeOrZero(mul(transpose(field.WorldToLocal), normalLocal));
    float3 tangentAxis = (abs(normalWorld.x) < 0.5f) ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f);
    float3x3 magnitudeToWorld = float3x3(abs(field.LocalToWorld[0u]), abs(field.LocalToWorld[1u]), abs(field.LocalToWorld[2u]));
#line 1330 "scene_query.lusl"
    float reach = (2.0f * length(positionLocal)) + length(field.HalfExtentLocal + float3(field.RadiusLocal));
    float toleranceWorld = max(field.ToleranceLocal, 0.000001f * reach) * field.UnitLengthWorld;
#line 1333 "scene_query.lusl"
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind::Field;
    result.Primitive.InstanceIndex = field.InstanceIndex;
    result.Primitive.PrimitiveIndex = fieldIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = field.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = field.OriginWorld + mul(field.LocalToWorld, positionLocal);
    result.PositionErrorWorld = ((mul(magnitudeToWorld, abs(positionLocal)) + abs(field.OriginWorld)) * SCENE_ANALYTIC_POSITION_ROUNDING) + float3(2.0f * toleranceWorld);
#line 1344 "scene_query.lusl"
    result.GeometricNormalWorld = normalWorld;
    result.ShadingNormalWorld = normalWorld;
    result.TangentWorld = float4(NormalizeOrZero(cross(tangentAxis, normalWorld)), 1.0f);
    result.MaterialIndex = field.MaterialIndex;
    result.SourceMaterialIndex = field.SourceMaterialIndex;
    result.MaterialKind = field.MaterialKind;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.Codec = SceneHitCodec::Field;
    result.Payload = uint4(asuint(positionLocal), 0u);
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
#line 1358 "scene_query.lusl"
bool IsSceneRepresentationAdmitted(SceneContext scene, uint representation)
{
    return ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u) && ((scene.Representations & representation) != 0u);
}
#line 1364 "scene_query.lusl"
bool IsSceneAnalyticHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if ((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_ANALYTIC) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (IsSceneAnalyticPrimitiveCurrent(scene, primitive) == false))
    {
#line 1370 "scene_query.lusl"
        return false;
    }
    float3 positionLocal = asfloat(payload.xyz);
    if (primitive.Kind != ScenePrimitiveKind::Sphere)
    {
#line 1376 "scene_query.lusl"
        ScenePlanarMask mask = GetAnalyticSurface(scene, primitive.PrimitiveIndex).Mask;
        return ((all(payload.zw == uint2(0u)) == true) && (IsFiniteBits(positionLocal.xy) == true)) && (IsSceneScreenOpen(mask, positionLocal.xy) == false);
    }
#line 1380 "scene_query.lusl"
    return ((payload.w == 0u) && (IsFiniteBits(positionLocal) == true)) && (abs(dot(positionLocal, positionLocal) - 1.0f) <= SCENE_ANALYTIC_UNIT_TOLERANCE);
}
#line 1385 "scene_query.lusl"
bool IsSceneFieldHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float3 positionLocal = asfloat(payload.xyz);
    if ((((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_FIELD) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (payload.w != 0u)) || (IsFiniteBits(positionLocal) == false)) || (IsSceneFieldPrimitiveCurrent(scene, primitive) == false))
    {
#line 1392 "scene_query.lusl"
        return false;
    }
    SceneField field = GetSceneField(scene, primitive.PrimitiveIndex);
    float3 normalLocal;
    return (abs(EvaluateSceneField(field, positionLocal).DistanceLocal) <= field.ToleranceLocal) && (TryGetSceneFieldNormal(field, positionLocal, normalLocal) == true);
}
#line 1400 "scene_query.lusl"
float3 GetSceneAnalyticPayloadPosition(ScenePrimitiveKind kind, uint4 payload)
{
    return (kind == ScenePrimitiveKind::Sphere) ? asfloat(payload.xyz) : float3(asfloat(payload.xy), 0.0f);
}
#line 1405 "scene_query.lusl"
bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return (((((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_TRIANGLES) == true) && (IsFiniteBits(distanceWorld) == true)) && (distanceWorld >= 0.0f)) && (all(payload.zw == uint2(0u)) == true)) && (IsFiniteBits(barycentric) == true)) && (all(barycentric >= float2(0.0f)) == true)) && ((barycentric.x + barycentric.y) <= 1.0f)) && (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true);
}
#line 1415 "scene_query.lusl"
bool IsSceneTriangleInteractionCurrent(SceneContext scene, SceneInteraction interaction, out uint outTriangle, out float2 outBarycentric)
{
#line 1420 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    if (((interaction.IsValid == false) || (interaction.Codec != SceneHitCodec::Triangle)) || (IsSceneTriangleHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == false))
    {
#line 1425 "scene_query.lusl"
        return false;
    }
    outTriangle = interaction.Primitive.PrimitiveIndex;
    outBarycentric = asfloat(interaction.Payload.xy);
    return true;
}
#line 1432 "scene_query.lusl"
bool IsSceneInteractionCurrent(SceneContext scene, SceneInteraction interaction)
{
    uint triangleIndex;
    float2 barycentric;
    if (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true)
    {
        return true;
    }
    if (interaction.Codec == SceneHitCodec::Voxel)
    {
        return (interaction.IsValid == true) && (IsVoxelHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
    }
    if (interaction.Codec == SceneHitCodec::Field)
    {
        return (interaction.IsValid == true) && (IsSceneFieldHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
    }
    bool hasAnalyticCodec = (IsSceneAnalyticKind(interaction.Primitive.Kind) == true) && (uint(interaction.Codec) == uint(interaction.Primitive.Kind));
#line 1450 "scene_query.lusl"
    return ((interaction.IsValid == true) && (hasAnalyticCodec == true)) && (IsSceneAnalyticHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
}
#line 1455 "scene_query.lusl"
bool RequireSceneInteraction(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
        return false;
    }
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
#line 1474 "scene_query.lusl"
bool IsSceneProceduralInteraction(SceneInteraction interaction)
{
    return (IsSceneAnalyticKind(interaction.Primitive.Kind) == true) || (interaction.Primitive.Kind == ScenePrimitiveKind::Field);
}
#line 1487 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 1493 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
        return SceneQuery::Failure;
    }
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
        return SceneQuery::Failure;
    }
    inoutQueries.SurfaceQueries += 1u;
    SceneContext collection = SelectSceneQueryCollection(scene, false);
    SceneProviderHit hit = TraceSceneProviders(collection, ray, false, excluded);
    if (IsSceneClosestUndecided(hit) == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
    {
        return SceneQuery::Miss;
    }
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
        outInteraction = MakeSceneTriangleInteraction(scene, hit.Index, hit.Parameters.xy, ray, hit.DistanceWorld, false);
    }
    else
    {
#line 1529 "scene_query.lusl"
        if (hit.Kind == ScenePrimitiveKind::Voxel)
        {
            outInteraction = MakeVoxelInteraction(scene, hit.Index, hit.VoxelPayload, ray, hit.DistanceWorld, false);
        }
        else
        {
#line 1533 "scene_query.lusl"
            if (hit.Kind == ScenePrimitiveKind::Field)
            {
                outInteraction = MakeSceneFieldInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
            }
            else
            {
                outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
            }
        }
    }
#line 1541 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 1550 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 1553 "scene_query.lusl"
    return TraceClosestInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 1558 "scene_query.lusl"
SceneQuery TraceClosestProceduralInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 1564 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    if ((scene.Representations & ((SCENE_REPRESENTATION_ANALYTIC | SCENE_REPRESENTATION_VOXEL) | SCENE_REPRESENTATION_FIELD)) == 0u)
    {
        return SceneQuery::Miss;
    }
    if (inoutQueries.SurfaceQueries >= inoutQueries.MaximumSurfaceQueries)
    {
        FailSceneQuery(inoutQueries, 3u);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excluded) == false)
    {
        return SceneQuery::Failure;
    }
    inoutQueries.SurfaceQueries += 1u;
    SceneContext collection = SelectSceneQueryCollection(scene, false);
    SceneProviderHit hit = TraceSceneProceduralProviders(collection, ray, false, excluded);
    if (IsSceneClosestUndecided(hit) == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
    {
        return SceneQuery::Miss;
    }
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
        outInteraction = MakeVoxelInteraction(scene, hit.Index, hit.VoxelPayload, ray, hit.DistanceWorld, false);
    }
    else
    {
#line 1604 "scene_query.lusl"
        if (hit.Kind == ScenePrimitiveKind::Field)
        {
            outInteraction = MakeSceneFieldInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
        }
        else
        {
            outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
        }
    }
#line 1612 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 1621 "scene_query.lusl"
SceneQuery TraceClosestProceduralInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 1626 "scene_query.lusl"
    return TraceClosestProceduralInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 1635 "scene_query.lusl"
SceneQuery TestRayVisibility(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment, ScenePrimitiveExclusions exclusions)
{
#line 1638 "scene_query.lusl"
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
        return SceneQuery::Failure;
    }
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
        return SceneQuery::Failure;
    }
    inoutQueries.VisibilityQueries += 1u;
    SceneContext collection = SelectSceneQueryCollection(scene, true);
    SceneProviderHit hit = TraceSceneProviders(collection, segment, true, excluded);
#line 1661 "scene_query.lusl"
    if (hit.Kind != ScenePrimitiveKind::None)
    {
        return SceneQuery::Surface;
    }
    if ((hit.HasExceededStack == true) || (hit.IsFieldUndecided == true))
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Miss;
}
#line 1675 "scene_query.lusl"
Ray SpawnInteractionRay(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionWorld, float maximumDistanceWorld)
{
#line 1681 "scene_query.lusl"
    Ray ray = LudusSceneQueryZero0();
    if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
    {
        return ray;
    }
    ray.OriginWorld = OffsetPositionByErrorWorld(interaction.PositionWorld, interaction.GeometricNormalWorld, interaction.PositionErrorWorld, directionWorld);
#line 1690 "scene_query.lusl"
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
#line 1699 "scene_query.lusl"
SceneQuery TestInteractionVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction receiver, IncidentLightSample light, ScenePrimitiveExclusions exclusions)
{
#line 1705 "scene_query.lusl"
    Ray leaving = SpawnInteractionRay(scene, inoutQueries, receiver, light.DirectionWorld, 0.0f);
    if (inoutQueries.HasFailed == true)
    {
        return SceneQuery::Failure;
    }
    if (light.HasSample == false)
    {
        FailSceneQuery(inoutQueries, 10u);
        return SceneQuery::Failure;
    }
    Ray shadow = MakeSceneShadowRay(leaving.OriginWorld, light);
    if ((light.HasFiniteEndpoint == false) && ((scene.Representations & ((SCENE_REPRESENTATION_ANALYTIC | SCENE_REPRESENTATION_VOXEL) | SCENE_REPRESENTATION_FIELD)) != 0u))
    {
        shadow.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    }
    return TestRayVisibility(scene, inoutQueries, shadow, exclusions);
}
#line 1724 "scene_query.lusl"
bool TryGetInteractionTriangle(SceneContext scene, SceneInteraction interaction, out uint outTriangleIndex, out float2 outBarycentric)
{
#line 1729 "scene_query.lusl"
    return IsSceneTriangleInteractionCurrent(scene, interaction, outTriangleIndex, outBarycentric);
}
#line 1734 "scene_query.lusl"
bool TryGetSurfaceHit(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, out SurfaceHit outHit)
{
#line 1739 "scene_query.lusl"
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
        return false;
    }
    if (((interaction.IsValid == true) && (interaction.Primitive.Kind != ScenePrimitiveKind::None)) && (interaction.Primitive.Kind != ScenePrimitiveKind::Triangle))
    {
#line 1747 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    uint triangleIndex;
    float2 barycentric;
    if ((RequireSceneInteraction(scene, inoutQueries, interaction) == false) || (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == false))
    {
#line 1755 "scene_query.lusl"
        return false;
    }
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
#line 1767 "scene_query.lusl"
MaterialSample EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
#line 1770 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    MaterialSample material = LudusSceneQueryZero7();
#else
    MaterialSample material = LudusSceneQueryZero6();
#endif
#else
    MaterialSample material = LudusSceneQueryZero7();
#endif
    if ((IsSceneProceduralInteraction(interaction) == true) || (interaction.Primitive.Kind == ScenePrimitiveKind::Voxel))
    {
        if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
        {
            return material;
        }
        material = GetMaterial(scene, interaction.MaterialIndex);
        material.ShadingNormalWorld = interaction.ShadingNormalWorld;
        material.TangentWorld = interaction.TangentWorld;
        return material;
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
        return material;
    }
    return EvaluateMaterial(scene, hit);
}
#line 1792 "scene_query.lusl"
float3 EvaluateInteractionEmission(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionAwayWorld)
{
#line 1797 "scene_query.lusl"
    if (interaction.Primitive.Kind == ScenePrimitiveKind::Voxel)
    {
        MaterialSample material = EvaluateInteractionMaterial(scene, inoutQueries, interaction);
        return material.Emission;
    }
    if (IsSceneProceduralInteraction(interaction) == true)
    {
        RequireSceneInteraction(scene, inoutQueries, interaction);
        return float3(0.0f);
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
        return float3(0.0f);
    }
    return EvaluateEmission(scene, hit, directionAwayWorld);
}
#line 1817 "scene_query.lusl"
RayLightEvaluation EvaluateInteractionLightAlongRay(SceneContext scene, inout RayQueryContext inoutQueries, float3 receiverPositionWorld, float3 directionWorld, SceneQuery status, SceneInteraction endpoint, LightSelectionPolicy policy)
{
#line 1825 "scene_query.lusl"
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
        if (endpoint.Primitive.Kind == ScenePrimitiveKind::Voxel)
        {
            none.Radiance = EvaluateInteractionEmission(scene, inoutQueries, endpoint, -directionWorld);
            return none;
        }
        if (IsSceneProceduralInteraction(endpoint) == true)
        {
            RequireSceneInteraction(scene, inoutQueries, endpoint);
            return none;
        }
        if (TryGetSurfaceHit(scene, inoutQueries, endpoint, hit) == false)
        {
            return none;
        }
    }
    return EvaluateLightAlongRay(scene, receiverPositionWorld, directionWorld, status, hit, policy);
}
#line 1847 "scene_query.lusl"
ScenePrimitive GetSurfaceHitPrimitive(SceneContext scene, SurfaceHit hit)
{
    if ((hit.IsValid == false) || (hit.TriangleIndex >= Counts.x))
    {
        return MakeEmptyScenePrimitive();
    }
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::Triangle;
    result.InstanceIndex = hit.InstanceIndex;
    result.PrimitiveIndex = hit.TriangleIndex;
    result.Generation = scene.Generation;
    return result;
}
#line 1862 "scene_query.lusl"
uint GetSceneCodecPayloadWords(uint codec)
{
    if (codec == 4u)
    {
        return 4u;
    }
    if (codec == 6u)
    {
        return 3u;
    }
    if (codec == 2u)
    {
        return 3u;
    }
    if (((codec == 3u) || (codec == 5u)) || (codec == 7u))
    {
#line 1879 "scene_query.lusl"
        return 2u;
    }
    return (codec == 1u) ? 2u : 0u;
}
#line 1884 "scene_query.lusl"
ScenePrimitiveKind GetSceneCodecPrimitiveKind(uint codec)
{
    if (codec == 4u)
    {
        return ScenePrimitiveKind::Voxel;
    }
    if (codec == 6u)
    {
        return ScenePrimitiveKind::Field;
    }
    if (codec == 2u)
    {
        return ScenePrimitiveKind::Sphere;
    }
    if (codec == 3u)
    {
        return ScenePrimitiveKind::Plane;
    }
    if (codec == 5u)
    {
        return ScenePrimitiveKind::HalfPlane;
    }
    if (codec == 7u)
    {
        return ScenePrimitiveKind::PlanarMask;
    }
    return (codec == 1u) ? ScenePrimitiveKind::Triangle : ScenePrimitiveKind::None;
}
#line 1916 "scene_query.lusl"
SceneHitRecord EncodeSceneHitRecord(SceneContext scene, uint sampleIndex, uint slot, SceneQuery result, SceneInteraction interaction)
{
#line 1920 "scene_query.lusl"
    bool isSupportedView = (scene.Version == SCENE_INTERFACE_VERSION) && ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u);
#line 1922 "scene_query.lusl"
    bool isSurface = ((isSupportedView == true) && (result == SceneQuery::Surface)) && (IsSceneInteractionCurrent(scene, interaction) == true);
#line 1924 "scene_query.lusl"
    SceneQuery stored = (isSurface == true) ? SceneQuery::Surface : (((isSupportedView == true) && (result == SceneQuery::Miss)) ? SceneQuery::Miss : SceneQuery::Failure);
#line 1927 "scene_query.lusl"
    uint codec = (isSurface == true) ? uint(interaction.Codec) : 0u;
    uint payloadWords = GetSceneCodecPayloadWords(codec);
    SceneHitRecord record;
    record.Header = uint4(((((SCENE_HIT_RECORD_REVISION | (uint(stored) << 8u)) | (codec << 16u)) | (payloadWords << 24u)) | (((isSurface == true) && (interaction.IsFrontFace == true)) ? 134217728u : 0u)) | ((scene.Representations & 15u) << 28u), scene.Generation, sampleIndex);
#line 1937 "scene_query.lusl"
    record.Identity = uint4(slot, SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0u);
    record.Payload = uint4(0u);
    if (isSurface == true)
    {
        record.Identity.yzw = uint3(interaction.Primitive.InstanceIndex, interaction.Primitive.PrimitiveIndex, asuint(interaction.DistanceWorld));
#line 1945 "scene_query.lusl"
        record.Payload = interaction.Payload;
    }
    return record;
}
#line 1955 "scene_query.lusl"
SceneQuery DecodeSceneHitRecord(SceneContext scene, inout RayQueryContext inoutQueries, SceneHitRecord record, uint sampleIndex, uint slot, Ray incomingRay, out SceneInteraction outInteraction)
{
#line 1963 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
        return SceneQuery::Failure;
    }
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
#line 1980 "scene_query.lusl"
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
#line 1998 "scene_query.lusl"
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
    bool isHitValid = (isTriangle == true) ? IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload) : ((primitive.Kind == ScenePrimitiveKind::Voxel) ? IsVoxelHitValid(scene, primitive, distanceWorld, record.Payload) : ((primitive.Kind == ScenePrimitiveKind::Field) ? IsSceneFieldHitValid(scene, primitive, distanceWorld, record.Payload) : IsSceneAnalyticHitValid(scene, primitive, distanceWorld, record.Payload)));
#line 2015 "scene_query.lusl"
    if ((((result != 1u) || (primitive.Kind == ScenePrimitiveKind::None)) || (payloadWords != GetSceneCodecPayloadWords(codec))) || (isHitValid == false))
    {
#line 2018 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    if (isTriangle == true)
    {
        outInteraction = MakeSceneTriangleInteraction(scene, primitive.PrimitiveIndex, asfloat(record.Payload.xy), incomingRay, distanceWorld, isFrontFace);
    }
    else
    {
#line 2030 "scene_query.lusl"
        if (primitive.Kind == ScenePrimitiveKind::Voxel)
        {
            outInteraction = MakeVoxelInteraction(scene, primitive.InstanceIndex, record.Payload, incomingRay, distanceWorld, isFrontFace);
        }
        else
        {
#line 2034 "scene_query.lusl"
            if (primitive.Kind == ScenePrimitiveKind::Field)
            {
                outInteraction = MakeSceneFieldInteraction(scene, primitive.PrimitiveIndex, GetSceneAnalyticPayloadPosition(primitive.Kind, record.Payload), incomingRay, distanceWorld, isFrontFace);
            }
            else
            {
#line 2045 "scene_query.lusl"
                outInteraction = MakeSceneAnalyticInteraction(scene, primitive.PrimitiveIndex, GetSceneAnalyticPayloadPosition(primitive.Kind, record.Payload), incomingRay, distanceWorld, isFrontFace);
            }
        }
    }
#line 2052 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
// clang-format on
