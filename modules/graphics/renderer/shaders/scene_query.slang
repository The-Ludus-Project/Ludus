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
// Thanks to Ulschmid et al., NAADF §§3.1–3.2 (doi:10.1111/cgf.70413), for the shared three-level
// hierarchy and to Amanatides and Woo, "A Fast Voxel Traversal Algorithm for Ray Tracing", Eurographics
// 1987, pp. 3–10, for grid stepping. As in voxel_query.cpp we jump across empty nodes without a cache.
// A packed triangle hit of the v2 triangle provider.
// The nearest hit over every provider, before reconstruction.
// Excluded primitives resolved to each provider's own indices.
// The full-scan control: every packed triangle through the BVH provider's own intersection, coverage and tie rules.
// Triangles come in ascending order, so the lower packed index already wins between equal keys.
// A kernel without the packed BVH (a renderer unit kernel that includes scene_shader.slang directly) serves no v2
// query: IsSceneQueryViewServed fails first, so this is never reached.
// True when candidate replaces chosen: closer, or first in the stable order at exactly the same distance.
// Fold the analytic provider's answer into hit.
// Visit only non-triangle (procedural) providers: analytic spheres/planes and cooked voxel grids.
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
#line 210 "scene_query.lusl"
static const uint SCENE_QUERY_API_VERSION = 2u;
#line 212 "scene_query.lusl"
static const uint SCENE_PRIMITIVE_EXCLUSION_CAPACITY = 2u;
#line 214 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_WORDS = 3u;
static const uint SCENE_HIT_RECORD_BYTES = 48u;
#line 217 "scene_query.lusl"
static const uint SCENE_HIT_RECORD_REVISION = 1u;
#line 219 "scene_query.lusl"
static const uint SCENE_REPRESENTATION_VOXEL = 4u;
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 221 "scene_query.lusl"
static const uint SCENE_VOXEL_MASK = SCENE_REPRESENTATION_VOXEL;
#else
#line 223 "scene_query.lusl"
static const uint SCENE_VOXEL_MASK = 0u;
#endif
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 227 "scene_query.lusl"
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = (SCENE_VOXEL_MASK | SCENE_REPRESENTATION_TRIANGLES) | SCENE_REPRESENTATION_ANALYTIC;
#else
#line 229 "scene_query.lusl"
static const uint SCENE_QUERY_KNOWN_REPRESENTATIONS = SCENE_VOXEL_MASK | SCENE_REPRESENTATION_TRIANGLES;
#endif
#line 232 "scene_query.lusl"
static const uint SCENE_TIE_KEY_WORDS = 4u;
#line 235 "scene_query.lusl"
enum class ScenePrimitiveKind : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Voxel = 4u,
    Plane = 3u,
};
#line 244 "scene_query.lusl"
enum class SceneHitCodec : uint
{
    None = 0u,
    Triangle = 1u,
    Sphere = 2u,
    Voxel = 4u,
    Plane = 3u,
};
#line 256 "scene_query.lusl"
struct ScenePrimitive
{
    ScenePrimitiveKind Kind;
    uint InstanceIndex;
    uint PrimitiveIndex;
    uint2 Generation;
};
#line 264 "scene_query.lusl"
ScenePrimitive MakeEmptyScenePrimitive()
{
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::None;
    result.InstanceIndex = SCENE_INVALID_INDEX;
    result.PrimitiveIndex = SCENE_INVALID_INDEX;
    result.Generation = uint2(0u);
    return result;
}
#line 274 "scene_query.lusl"
bool AreScenePrimitivesEqual(ScenePrimitive first, ScenePrimitive second)
{
    return (((first.Kind == second.Kind) && (first.InstanceIndex == second.InstanceIndex)) && (first.PrimitiveIndex == second.PrimitiveIndex)) && (all(first.Generation == second.Generation) == true);
}
#line 282 "scene_query.lusl"
struct ScenePrimitiveExclusions
{
    ScenePrimitive First;
    ScenePrimitive Second;
};
#line 288 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions()
{
    ScenePrimitiveExclusions result;
    result.First = MakeEmptyScenePrimitive();
    result.Second = MakeEmptyScenePrimitive();
    return result;
}
#line 296 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first)
{
    ScenePrimitiveExclusions result = MakeScenePrimitiveExclusions();
    result.First = first;
    return result;
}
#line 303 "scene_query.lusl"
ScenePrimitiveExclusions MakeScenePrimitiveExclusions(ScenePrimitive first, ScenePrimitive second)
{
    ScenePrimitiveExclusions result;
    result.First = first;
    result.Second = second;
    return result;
}
#line 314 "scene_query.lusl"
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
#line 340 "scene_query.lusl"
struct SceneHitRecord
{
    uint4 Header;
    uint4 Identity;
    uint4 Payload;
};
#line 347 "scene_query.lusl"
enum class PrimaryVisibilityRoute : uint
{
    RayOnly = 0u,
    Hybrid = 1u,
};
#line 353 "scene_query.lusl"
struct PrimarySensorContract
{
    float2 JitterPixel;
    bool HasThinLens;
    float ShutterOffset;
};
#line 360 "scene_query.lusl"
PrimarySensorContract MakeCenterPinholeSensorContract()
{
    PrimarySensorContract contract;
    contract.JitterPixel = float2(0.5f);
    contract.HasThinLens = false;
    contract.ShutterOffset = 0.0f;
    return contract;
}
#line 369 "scene_query.lusl"
bool CanUseVisibilityPrimary(PrimarySensorContract contract)
{
    return ((all(contract.JitterPixel == float2(0.5f)) == true) && (contract.HasThinLens == false)) && (contract.ShutterOffset == 0.0f);
}
#line 376 "scene_query.lusl"
PrimaryVisibilityRoute SelectPrimaryVisibilityRoute(PrimaryVisibilityRoute requested, PrimarySensorContract contract)
{
    return ((requested == PrimaryVisibilityRoute::Hybrid) && (CanUseVisibilityPrimary(contract) == true)) ? PrimaryVisibilityRoute::Hybrid : PrimaryVisibilityRoute::RayOnly;
}
#line 424 "scene_query.lusl"
struct SceneVoxelGrid
{
    uint3 Size;
    uint Nodes;
    uint FirstMaterial;
    uint2 SourceId;
    float3 OriginWorld;
    float3x3 WorldToCell;
};
#line 434 "scene_query.lusl"
uint GetVoxelDirectory(SceneContext scene)
{
    uint4 header = LoadSceneAnalyticHeader(scene);
    return header.w + (header.z * 8u);
}
#line 440 "scene_query.lusl"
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
#line 455 "scene_query.lusl"
uint GetVoxelLinearIndex(uint3 cell, uint3 size)
{
    return (((cell.z * size.y) + cell.y) * size.x) + cell.x;
}
#line 460 "scene_query.lusl"
uint GetVoxelNode(SceneVoxelGrid grid, uint index)
{
    uint4 nodes = asuint(SceneValue(grid.Nodes + (index / 4u)));
    return nodes[index % 4u];
}
#line 466 "scene_query.lusl"
uint GetVoxelMaterial(SceneVoxelGrid grid, uint3 cell, out uint outEdge)
{
    outEdge = 16u;
    uint3 chunks = (grid.Size + uint3(outEdge - 1u)) / outEdge;
    uint node = GetVoxelNode(grid, GetVoxelLinearIndex(cell / outEdge, chunks));
    for (uint level = 0u; (level < 2u) && (node >= 65536u); level++)
    {
        outEdge /= 4u;
        uint3 local = (cell / outEdge) % 4u;
        node = GetVoxelNode(grid, (node - 65536u) + GetVoxelLinearIndex(local, uint3(4u)));
    }
    return node;
}
#line 480 "scene_query.lusl"
bool IsVoxelPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if (((primitive.Kind != ScenePrimitiveKind::Voxel) || ((scene.Representations & SCENE_REPRESENTATION_VOXEL) == 0u)) || (all(primitive.Generation == scene.Generation) == false))
    {
        return false;
    }
#line 485 "scene_query.lusl"
    uint directory = GetVoxelDirectory(scene);
    uint2 header = asuint(SceneValue(directory).xy);
    uint index = primitive.InstanceIndex - header.y;
    if (index >= header.x)
    {
#line 489 "scene_query.lusl"
        return false;
    }
#line 490 "scene_query.lusl"
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, index);
    return primitive.PrimitiveIndex < ((grid.Size.x * grid.Size.y) * grid.Size.z);
}
#line 494 "scene_query.lusl"
bool IsVoxelHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if ((((IsVoxelPrimitiveCurrent(scene, primitive) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (payload.w > 6u))
    {
        return false;
    }
#line 499 "scene_query.lusl"
    uint directory = GetVoxelDirectory(scene);
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, primitive.InstanceIndex - asuint(SceneValue(directory).y));
    if ((any(payload.xyz >= grid.Size) == true) || (GetVoxelLinearIndex(payload.xyz, grid.Size) != primitive.PrimitiveIndex))
    {
#line 502 "scene_query.lusl"
        return false;
    }
#line 503 "scene_query.lusl"
    uint edge;
    return GetVoxelMaterial(grid, payload.xyz, edge) != 0u;
}
#line 507 "scene_query.lusl"
SceneInteraction MakeVoxelInteraction(SceneContext scene, uint instance, uint4 payload, Ray ray, float distanceWorld, bool isFrontFace)
{
#line 510 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    uint directory = GetVoxelDirectory(scene);
    SceneVoxelGrid grid = GetSceneVoxelGrid(directory, instance - asuint(SceneValue(directory).y));
    uint edge;
    uint material = GetVoxelMaterial(grid, payload.xyz, edge);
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
#line 528 "scene_query.lusl"
    if (payload.w != 0u)
    {
        float3 normalWorld = NormalizeOrZero(grid.WorldToCell[(payload.w - 1u) / 2u]);
        if ((payload.w % 2u) != 0u)
        {
#line 532 "scene_query.lusl"
            normalWorld = -normalWorld;
        }
#line 533 "scene_query.lusl"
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
#line 549 "scene_query.lusl"
uint4 GetSceneTriangleTieKey(uint triangleIndex)
{
    uint base = triangleIndex * 16u;
    uint2 sourceId = asuint(SceneValue(base + 7u).zw);
    return uint4(sourceId.y, sourceId.x, asuint(SceneValue(base + 3u).w), asuint(SceneValue(base + 2u).w));
}
#line 559 "scene_query.lusl"
struct SceneTriangleHit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
    bool HasExceededStack;
};
#line 567 "scene_query.lusl"
struct SceneProviderHit
{
    ScenePrimitiveKind Kind;
    uint Index;
    uint4 VoxelPayload;
    uint4 VoxelKey;
    float DistanceWorld;
    float3 Parameters;
    bool HasExceededStack;
};
#line 578 "scene_query.lusl"
struct SceneProviderExclusions
{
    uint2 Triangles;
    uint2 Analytics;
    uint2 FirstVoxel;
    uint2 SecondVoxel;
};
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 596 "scene_query.lusl"
BvhHit ScanSceneTriangles(BvhRay ray, bool isVisibility, uint2 excludedTriangles)
{
    BvhHit result = LudusSceneQueryZero3();
    result.Triangle = 4294967295u;
    float closestWorld = ray.MaximumDistanceWorld;
    for (uint triangle = 0u; triangle < Counts.x; triangle++)
    {
        if (any(uint2(triangle) == excludedTriangles) == true)
        {
#line 604 "scene_query.lusl"
            continue;
        }
#line 605 "scene_query.lusl"
        float distanceWorld;
        float2 barycentric;
        if (IntersectBvhTriangle(triangle, ray, closestWorld, distanceWorld, barycentric) == false)
        {
#line 608 "scene_query.lusl"
            continue;
        }
#line 609 "scene_query.lusl"
        if (((result.Triangle != 4294967295u) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(GetSceneTriangleTieKey(triangle), GetSceneTriangleTieKey(result.Triangle)) == false))
        {
            continue;
        }
#line 612 "scene_query.lusl"
        if (IsBvhCandidateAccepted(triangle, barycentric) == false)
        {
#line 613 "scene_query.lusl"
            continue;
        }
#line 614 "scene_query.lusl"
        closestWorld = distanceWorld;
        result.Triangle = triangle;
        result.DistanceWorld = distanceWorld;
        result.Barycentric = barycentric;
        if (isVisibility == true)
        {
#line 619 "scene_query.lusl"
            return result;
        }
    }
#line 621 "scene_query.lusl"
    return result;
}
#endif
#line 624 "scene_query.lusl"
#else
#line 648 "scene_query.lusl"
#endif
SceneTriangleHit TraceSceneTriangles(Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excludedTriangles)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 627 "scene_query.lusl"
    BvhRay bvhRay;
    bvhRay.OriginWorld = ray.OriginWorld;
    bvhRay.DirectionWorld = ray.DirectionWorld;
    bvhRay.MinimumDistanceWorld = ray.MinDistanceWorld;
    bvhRay.MaximumDistanceWorld = maximumDistanceWorld;
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
#line 633 "scene_query.lusl"
    BvhHit traced = ScanSceneTriangles(bvhRay, isVisibility, excludedTriangles);
#else
#line 635 "scene_query.lusl"
    SceneStableTieOrder order;
    BvhHit traced = TraceBvhInTieOrder(bvhRay, isVisibility, excludedTriangles, order);
#endif
#line 638 "scene_query.lusl"
    SceneTriangleHit hit;
    hit.Triangle = traced.Triangle;
    hit.DistanceWorld = traced.DistanceWorld;
    hit.Barycentric = traced.Barycentric;
    hit.HasExceededStack = traced.HasExceededStack;
#else
#line 651 "scene_query.lusl"
    SceneTriangleHit hit = LudusSceneQueryZero3();
    hit.Triangle = SCENE_INVALID_INDEX;
#endif
    return hit;
}
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#line 658 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
#line 661 "scene_query.lusl"
        return GetSceneTriangleTieKey(hit.Index);
    }
#line 662 "scene_query.lusl"
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
#line 663 "scene_query.lusl"
        return hit.VoxelKey;
    }
#line 664 "scene_query.lusl"
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 667 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
#line 670 "scene_query.lusl"
        return true;
    }
#line 671 "scene_query.lusl"
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 675 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
        return;
    }
#line 680 "scene_query.lusl"
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
#line 683 "scene_query.lusl"
        return;
    }
#line 684 "scene_query.lusl"
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
#line 690 "scene_query.lusl"
        inoutHit = candidate;
    }
}
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 694 "scene_query.lusl"
void TraceVoxelGrid(SceneContext scene, SceneVoxelGrid grid, uint instance, Ray ray, SceneProviderExclusions excluded, inout SceneProviderHit inoutHit)
{
#line 697 "scene_query.lusl"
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
#line 710 "scene_query.lusl"
                return;
            }
#line 711 "scene_query.lusl"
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
#line 725 "scene_query.lusl"
    uint limit = (grid.Size.x + grid.Size.y) + grid.Size.z;
    for (uint stepIndex = 0u; stepIndex < limit; stepIndex++)
    {
        if ((distanceWorld >= farWorld) || (distanceWorld > maximumWorld))
        {
#line 729 "scene_query.lusl"
            return;
        }
#line 730 "scene_query.lusl"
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
#line 740 "scene_query.lusl"
                    face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
                }
            }
#line 742 "scene_query.lusl"
            float coordinate = (direction < 0.0f) ? ((-floor(-positionCell)) - 1.0f) : floor(positionCell);
            if ((coordinate < 0.0f) || (coordinate >= float(grid.Size[axis])))
            {
#line 744 "scene_query.lusl"
                return;
            }
#line 745 "scene_query.lusl"
            cell[axis] = uint(coordinate);
        }
        uint edge;
        uint material = GetVoxelMaterial(grid, cell, edge);
        uint feature = GetVoxelLinearIndex(cell, grid.Size);
        uint2 identity = uint2(instance, feature);
        if (((material != 0u) && (all(excluded.FirstVoxel == identity) == false)) && (all(excluded.SecondVoxel == identity) == false))
        {
            uint4 key = uint4(grid.SourceId.yx, instance, feature);
            if (((inoutHit.Kind == ScenePrimitiveKind::None) || (distanceWorld < inoutHit.DistanceWorld)) || (IsSceneTieKeyBefore(key, GetSceneHitTieKey(scene, inoutHit)) == true))
            {
#line 757 "scene_query.lusl"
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
#line 766 "scene_query.lusl"
            edge = 1u;
        }
#line 767 "scene_query.lusl"
        float nextWorld = farWorld;
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            if (direction != 0.0f)
            {
                uint boundary = ((cell[axis] / edge) + ((direction > 0.0f) ? 1u : 0u)) * edge;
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
#line 786 "scene_query.lusl"
        inoutHit.HasExceededStack = true;
    }
}
#endif
#else
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 658 "scene_query.lusl"
uint4 GetSceneHitTieKey(SceneContext scene, SceneProviderHit hit)
{
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
#line 661 "scene_query.lusl"
        return GetSceneTriangleTieKey(hit.Index);
    }
#line 662 "scene_query.lusl"
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
#line 663 "scene_query.lusl"
        return hit.VoxelKey;
    }
#line 664 "scene_query.lusl"
    return GetSceneAnalyticTieKey(GetAnalyticSurface(scene, hit.Index));
}
#line 667 "scene_query.lusl"
bool IsSceneHitCloser(SceneContext scene, SceneProviderHit candidate, SceneProviderHit chosen)
{
    if ((chosen.Kind == ScenePrimitiveKind::None) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
#line 670 "scene_query.lusl"
        return true;
    }
#line 671 "scene_query.lusl"
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneHitTieKey(scene, candidate), GetSceneHitTieKey(scene, chosen)) == true);
}
#line 675 "scene_query.lusl"
void ReduceSceneAnalytics(SceneContext scene, Ray ray, bool isVisibility, uint2 excluded, inout SceneProviderHit inoutHit)
{
    if (((scene.Representations & SCENE_REPRESENTATION_ANALYTIC) == 0u) || ((isVisibility == true) && (inoutHit.Kind != ScenePrimitiveKind::None)))
    {
        return;
    }
#line 680 "scene_query.lusl"
    float maximumWorld = (inoutHit.Kind == ScenePrimitiveKind::None) ? ray.MaxDistanceWorld : inoutHit.DistanceWorld;
    SceneAnalyticHit traced = TraceSceneAnalytics(scene, ray, maximumWorld, isVisibility, excluded);
    if (traced.Index == SCENE_INVALID_INDEX)
    {
#line 683 "scene_query.lusl"
        return;
    }
#line 684 "scene_query.lusl"
    SceneProviderHit candidate = inoutHit;
    candidate.Kind = ScenePrimitiveKind(uint(GetAnalyticSurface(scene, traced.Index).Kind));
    candidate.Index = traced.Index;
    candidate.DistanceWorld = traced.DistanceWorld;
    candidate.Parameters = traced.PointLocal;
    if (IsSceneHitCloser(scene, candidate, inoutHit) == true)
    {
#line 690 "scene_query.lusl"
        inoutHit = candidate;
    }
}
#line 694 "scene_query.lusl"
void TraceVoxelGrid(SceneContext scene, SceneVoxelGrid grid, uint instance, Ray ray, SceneProviderExclusions excluded, inout SceneProviderHit inoutHit)
{
#line 697 "scene_query.lusl"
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
#line 710 "scene_query.lusl"
                return;
            }
#line 711 "scene_query.lusl"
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
#line 725 "scene_query.lusl"
    uint limit = (grid.Size.x + grid.Size.y) + grid.Size.z;
    for (uint stepIndex = 0u; stepIndex < limit; stepIndex++)
    {
        if ((distanceWorld >= farWorld) || (distanceWorld > maximumWorld))
        {
#line 729 "scene_query.lusl"
            return;
        }
#line 730 "scene_query.lusl"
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
#line 740 "scene_query.lusl"
                    face = (axis * 2u) + ((direction > 0.0f) ? 1u : 2u);
                }
            }
#line 742 "scene_query.lusl"
            float coordinate = (direction < 0.0f) ? ((-floor(-positionCell)) - 1.0f) : floor(positionCell);
            if ((coordinate < 0.0f) || (coordinate >= float(grid.Size[axis])))
            {
#line 744 "scene_query.lusl"
                return;
            }
#line 745 "scene_query.lusl"
            cell[axis] = uint(coordinate);
        }
        uint edge;
        uint material = GetVoxelMaterial(grid, cell, edge);
        uint feature = GetVoxelLinearIndex(cell, grid.Size);
        uint2 identity = uint2(instance, feature);
        if (((material != 0u) && (all(excluded.FirstVoxel == identity) == false)) && (all(excluded.SecondVoxel == identity) == false))
        {
            uint4 key = uint4(grid.SourceId.yx, instance, feature);
            if (((inoutHit.Kind == ScenePrimitiveKind::None) || (distanceWorld < inoutHit.DistanceWorld)) || (IsSceneTieKeyBefore(key, GetSceneHitTieKey(scene, inoutHit)) == true))
            {
#line 757 "scene_query.lusl"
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
#line 766 "scene_query.lusl"
            edge = 1u;
        }
#line 767 "scene_query.lusl"
        float nextWorld = farWorld;
        for (uint axis = 0u; axis < 3u; axis++)
        {
            float direction = directionCell[axis];
            if (direction != 0.0f)
            {
                uint boundary = ((cell[axis] / edge) + ((direction > 0.0f) ? 1u : 0u)) * edge;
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
#line 786 "scene_query.lusl"
        inoutHit.HasExceededStack = true;
    }
}
#endif
#endif
#line 791 "scene_query.lusl"
uint4 GetSceneInteractionTieKey(SceneInteraction interaction)
{
    return uint4(interaction.SourceId.y, interaction.SourceId.x, interaction.Primitive.InstanceIndex, interaction.FeatureKey);
}
#line 800 "scene_query.lusl"
bool IsSceneInteractionCloser(SceneInteraction candidate, SceneInteraction chosen)
{
    if (((chosen.IsValid == false) || (chosen.Primitive.Kind == ScenePrimitiveKind::None)) || (candidate.DistanceWorld < chosen.DistanceWorld))
    {
        return true;
    }
#line 805 "scene_query.lusl"
    return (candidate.DistanceWorld == chosen.DistanceWorld) && (IsSceneTieKeyBefore(GetSceneInteractionTieKey(candidate), GetSceneInteractionTieKey(chosen)) == true);
}
#line 809 "scene_query.lusl"
SceneProviderHit TraceSceneProceduralProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
#line 812 "scene_query.lusl"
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
#line 814 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 817 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
#line 824 "scene_query.lusl"
                break;
            }
#line 825 "scene_query.lusl"
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
        }
    }
#endif
#line 830 "scene_query.lusl"
    return result;
}
#line 834 "scene_query.lusl"
SceneProviderHit TraceSceneProviders(SceneContext scene, Ray ray, bool isVisibility, SceneProviderExclusions exclusions)
{
#line 837 "scene_query.lusl"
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
#line 839 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#endif
#endif
#line 841 "scene_query.lusl"
    if (((scene.Representations & SCENE_REPRESENTATION_TRIANGLES) != 0u) && ((isVisibility == false) || (result.Kind == ScenePrimitiveKind::None)))
    {
#line 844 "scene_query.lusl"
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
#line 855 "scene_query.lusl"
            if (IsSceneHitCloser(scene, candidate, result) == true)
            {
#line 856 "scene_query.lusl"
                result = candidate;
            }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
        }
    }
#line 868 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
#line 875 "scene_query.lusl"
                break;
            }
#line 876 "scene_query.lusl"
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
#endif
#endif
#else
#line 858 "scene_query.lusl"
            result = candidate;
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
        }
    }
#line 868 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
#line 875 "scene_query.lusl"
                break;
            }
#line 876 "scene_query.lusl"
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
#endif
#endif
        }
    }
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_ANALYTIC_FIRST)
#else
#line 864 "scene_query.lusl"
    ReduceSceneAnalytics(scene, ray, isVisibility, exclusions.Analytics, result);
#if defined(LUDUS_SCENE_QUERY_VOXEL_PROVIDER)
#line 868 "scene_query.lusl"
    if ((scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0u)
    {
        uint directory = GetVoxelDirectory(scene);
        uint2 header = asuint(SceneValue(directory).xy);
        for (uint i = 0u; i < header.x; i++)
        {
            if ((isVisibility == true) && (result.Kind != ScenePrimitiveKind::None))
            {
#line 875 "scene_query.lusl"
                break;
            }
#line 876 "scene_query.lusl"
            TraceVoxelGrid(scene, GetSceneVoxelGrid(directory, i), header.y + i, ray, exclusions, result);
        }
    }
#endif
#endif
#endif
#line 881 "scene_query.lusl"
    return result;
}
#line 884 "scene_query.lusl"
bool IsSceneQueryViewServed(SceneContext scene, inout RayQueryContext inoutQueries)
{
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#line 887 "scene_query.lusl"
    bool hasProvider = true;
#else
#line 889 "scene_query.lusl"
    bool hasProvider = false;
#endif
#line 891 "scene_query.lusl"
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
#line 904 "scene_query.lusl"
bool IsSceneTrianglePrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    return (((primitive.Kind == ScenePrimitiveKind::Triangle) && (all(primitive.Generation == scene.Generation) == true)) && (primitive.PrimitiveIndex < Counts.x)) && (asuint(SceneValue((primitive.PrimitiveIndex * 16u) + 3u).w) == primitive.InstanceIndex);
}
#line 913 "scene_query.lusl"
bool IsSceneAnalyticPrimitiveCurrent(SceneContext scene, ScenePrimitive primitive)
{
    if (((primitive.Kind != ScenePrimitiveKind::Sphere) && (primitive.Kind != ScenePrimitiveKind::Plane)) || (all(primitive.Generation == scene.Generation) == false))
    {
        return false;
    }
#line 918 "scene_query.lusl"
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, primitive.PrimitiveIndex);
    return ((surface.IsValid == true) && (uint(surface.Kind) == uint(primitive.Kind))) && (surface.InstanceIndex == primitive.InstanceIndex);
}
#line 923 "scene_query.lusl"
bool TryResolveSceneExclusion(SceneContext scene, inout RayQueryContext inoutQueries, ScenePrimitive primitive, out uint outTriangle, out uint outAnalytic)
{
#line 929 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outAnalytic = SCENE_INVALID_INDEX;
    if (primitive.Kind == ScenePrimitiveKind::None)
    {
#line 932 "scene_query.lusl"
        return true;
    }
#line 933 "scene_query.lusl"
    if (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true)
    {
        outTriangle = primitive.PrimitiveIndex;
        return true;
    }
    if (IsVoxelPrimitiveCurrent(scene, primitive) == true)
    {
#line 939 "scene_query.lusl"
        return true;
    }
#line 940 "scene_query.lusl"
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
#line 953 "scene_query.lusl"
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
    uint firstTriangle;
    uint firstAnalytic;
    uint secondTriangle;
    uint secondAnalytic;
    if ((TryResolveSceneExclusion(scene, inoutQueries, exclusions.First, firstTriangle, firstAnalytic) == false) || (TryResolveSceneExclusion(scene, inoutQueries, exclusions.Second, secondTriangle, secondAnalytic) == false))
    {
        return false;
    }
#line 963 "scene_query.lusl"
    outResolved.Triangles = uint2(firstTriangle, secondTriangle);
    outResolved.Analytics = uint2(firstAnalytic, secondAnalytic);
    outResolved.FirstVoxel = (exclusions.First.Kind == ScenePrimitiveKind::Voxel) ? uint2(exclusions.First.InstanceIndex, exclusions.First.PrimitiveIndex) : uint2(SCENE_INVALID_INDEX);
#line 967 "scene_query.lusl"
    outResolved.SecondVoxel = (exclusions.Second.Kind == ScenePrimitiveKind::Voxel) ? uint2(exclusions.Second.InstanceIndex, exclusions.Second.PrimitiveIndex) : uint2(SCENE_INVALID_INDEX);
#line 969 "scene_query.lusl"
    return true;
}
#line 972 "scene_query.lusl"
SceneInteraction MakeSceneTriangleInteraction(SceneContext scene, uint triangleIndex, float2 barycentric, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 979 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    SurfaceHit hit = GetSurfaceHit(scene, triangleIndex, barycentric);
    if (hit.IsValid == false)
    {
#line 982 "scene_query.lusl"
        return result;
    }
#line 983 "scene_query.lusl"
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
#line 1009 "scene_query.lusl"
float3 GetSceneSphereTangentLocal(float3 positionLocal)
{
    float3 tangentLocal = float3(-positionLocal.y, positionLocal.x, 0.0f);
    return (dot(tangentLocal, tangentLocal) > SCENE_ANALYTIC_UNIT_TOLERANCE) ? tangentLocal : float3(1.0f, 0.0f, 0.0f);
}
#line 1015 "scene_query.lusl"
float2 GetSceneSphereTexcoordUv(float3 positionLocal)
{
    bool isPole = dot(positionLocal.xy, positionLocal.xy) <= SCENE_ANALYTIC_UNIT_TOLERANCE;
    float longitude = (isPole == true) ? 0.0f : (atan2(positionLocal.y, positionLocal.x) / (2.0f * PI));
    return float2((longitude < 0.0f) ? (longitude + 1.0f) : longitude, acos(clamp(positionLocal.z, -1.0f, 1.0f)) / PI);
}
#line 1023 "scene_query.lusl"
SceneInteraction MakeSceneAnalyticInteraction(SceneContext scene, uint analyticIndex, float3 positionLocal, Ray incomingRay, float distanceWorld, bool isFrontFace)
{
#line 1030 "scene_query.lusl"
    SceneInteraction result = LudusSceneQueryZero2();
    SceneAnalyticSurface surface = GetAnalyticSurface(scene, analyticIndex);
    if (surface.IsValid == false)
    {
#line 1033 "scene_query.lusl"
        return result;
    }
#line 1034 "scene_query.lusl"
    bool isSphere = surface.Kind == SceneAnalyticKind::Sphere;
    float3 normalLocal = (isSphere == true) ? positionLocal : float3(0.0f, 0.0f, 1.0f);
    float3 normalWorld = NormalizeOrZero(mul(transpose(surface.WorldToLocal), normalLocal));
    float3 tangentLocal = (isSphere == true) ? GetSceneSphereTangentLocal(positionLocal) : float3(1.0f, 0.0f, 0.0f);
    float3 tangentWorld = mul(surface.LocalToWorld, tangentLocal);
    tangentWorld = NormalizeOrZero(tangentWorld - (normalWorld * dot(normalWorld, tangentWorld)));
    float3x3 magnitudeToWorld = float3x3(abs(surface.LocalToWorld[0u]), abs(surface.LocalToWorld[1u]), abs(surface.LocalToWorld[2u]));
#line 1042 "scene_query.lusl"
    result.IncomingRay = incomingRay;
    result.Primitive.Kind = ScenePrimitiveKind(uint(surface.Kind));
    result.Primitive.InstanceIndex = surface.InstanceIndex;
    result.Primitive.PrimitiveIndex = analyticIndex;
    result.Primitive.Generation = scene.Generation;
    result.SourceId = surface.SourceId;
    result.DistanceWorld = distanceWorld;
    result.PositionWorld = surface.OriginWorld + mul(surface.LocalToWorld, positionLocal);
    result.PositionErrorWorld = max((mul(magnitudeToWorld, abs(positionLocal)) + abs(surface.OriginWorld)) * SCENE_ANALYTIC_POSITION_ROUNDING, float3(SCENE_ANALYTIC_MINIMUM_POSITION_ERROR_WORLD));
#line 1053 "scene_query.lusl"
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
#line 1064 "scene_query.lusl"
    result.IsFrontFace = isFrontFace;
    result.IsValid = true;
    return result;
}
#line 1069 "scene_query.lusl"
bool IsSceneRepresentationAdmitted(SceneContext scene, uint representation)
{
    return ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u) && ((scene.Representations & representation) != 0u);
}
#line 1075 "scene_query.lusl"
bool IsSceneAnalyticHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    if ((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_ANALYTIC) == false) || (IsFiniteBits(distanceWorld) == false)) || (distanceWorld < 0.0f)) || (IsSceneAnalyticPrimitiveCurrent(scene, primitive) == false))
    {
#line 1080 "scene_query.lusl"
        return false;
    }
#line 1081 "scene_query.lusl"
    float3 positionLocal = asfloat(payload.xyz);
    if (primitive.Kind == ScenePrimitiveKind::Plane)
    {
#line 1083 "scene_query.lusl"
        return (all(payload.zw == uint2(0u)) == true) && (IsFiniteBits(positionLocal.xy) == true);
    }
#line 1084 "scene_query.lusl"
    return ((payload.w == 0u) && (IsFiniteBits(positionLocal) == true)) && (abs(dot(positionLocal, positionLocal) - 1.0f) <= SCENE_ANALYTIC_UNIT_TOLERANCE);
}
#line 1088 "scene_query.lusl"
float3 GetSceneAnalyticPayloadPosition(ScenePrimitiveKind kind, uint4 payload)
{
    return (kind == ScenePrimitiveKind::Plane) ? float3(asfloat(payload.xy), 0.0f) : asfloat(payload.xyz);
}
#line 1093 "scene_query.lusl"
bool IsSceneTriangleHitValid(SceneContext scene, ScenePrimitive primitive, float distanceWorld, uint4 payload)
{
    float2 barycentric = asfloat(payload.xy);
    return (((((((IsSceneRepresentationAdmitted(scene, SCENE_REPRESENTATION_TRIANGLES) == true) && (IsFiniteBits(distanceWorld) == true)) && (distanceWorld >= 0.0f)) && (all(payload.zw == uint2(0u)) == true)) && (IsFiniteBits(barycentric) == true)) && (all(barycentric >= float2(0.0f)) == true)) && ((barycentric.x + barycentric.y) <= 1.0f)) && (IsSceneTrianglePrimitiveCurrent(scene, primitive) == true);
}
#line 1103 "scene_query.lusl"
bool IsSceneTriangleInteractionCurrent(SceneContext scene, SceneInteraction interaction, out uint outTriangle, out float2 outBarycentric)
{
#line 1108 "scene_query.lusl"
    outTriangle = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    if (((interaction.IsValid == false) || (interaction.Codec != SceneHitCodec::Triangle)) || (IsSceneTriangleHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == false))
    {
        return false;
    }
#line 1113 "scene_query.lusl"
    outTriangle = interaction.Primitive.PrimitiveIndex;
    outBarycentric = asfloat(interaction.Payload.xy);
    return true;
}
#line 1118 "scene_query.lusl"
bool IsSceneInteractionCurrent(SceneContext scene, SceneInteraction interaction)
{
    uint triangleIndex;
    float2 barycentric;
    if (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == true)
    {
#line 1123 "scene_query.lusl"
        return true;
    }
#line 1124 "scene_query.lusl"
    if (interaction.Codec == SceneHitCodec::Voxel)
    {
#line 1125 "scene_query.lusl"
        return (interaction.IsValid == true) && (IsVoxelHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
    }
#line 1126 "scene_query.lusl"
    bool hasAnalyticCodec = ((interaction.Codec == SceneHitCodec::Sphere) && (interaction.Primitive.Kind == ScenePrimitiveKind::Sphere)) || ((interaction.Codec == SceneHitCodec::Plane) && (interaction.Primitive.Kind == ScenePrimitiveKind::Plane));
#line 1129 "scene_query.lusl"
    return ((interaction.IsValid == true) && (hasAnalyticCodec == true)) && (IsSceneAnalyticHitValid(scene, interaction.Primitive, interaction.DistanceWorld, interaction.Payload) == true);
}
#line 1134 "scene_query.lusl"
bool RequireSceneInteraction(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1137 "scene_query.lusl"
        return false;
    }
#line 1138 "scene_query.lusl"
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
#line 1162 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 1168 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1170 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1171 "scene_query.lusl"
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
#line 1183 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1184 "scene_query.lusl"
    inoutQueries.SurfaceQueries += 1u;
    SceneProviderHit hit = TraceSceneProviders(scene, ray, false, excluded);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
    {
#line 1192 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 1193 "scene_query.lusl"
    if (hit.Kind == ScenePrimitiveKind::Triangle)
    {
#line 1194 "scene_query.lusl"
        outInteraction = MakeSceneTriangleInteraction(scene, hit.Index, hit.Parameters.xy, ray, hit.DistanceWorld, false);
    }
    else
    {
#line 1195 "scene_query.lusl"
        if (hit.Kind == ScenePrimitiveKind::Voxel)
        {
#line 1196 "scene_query.lusl"
            outInteraction = MakeVoxelInteraction(scene, hit.Index, hit.VoxelPayload, ray, hit.DistanceWorld, false);
        }
        else
        {
#line 1198 "scene_query.lusl"
            outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
        }
    }
#line 1199 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 1208 "scene_query.lusl"
SceneQuery TraceClosestInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 1211 "scene_query.lusl"
    return TraceClosestInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 1216 "scene_query.lusl"
SceneQuery TraceClosestProceduralInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, ScenePrimitiveExclusions exclusions, out SceneInteraction outInteraction)
{
#line 1222 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1224 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1225 "scene_query.lusl"
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    if ((scene.Representations & (SCENE_REPRESENTATION_ANALYTIC | SCENE_REPRESENTATION_VOXEL)) == 0u)
    {
#line 1231 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 1232 "scene_query.lusl"
    if (inoutQueries.SurfaceQueries >= inoutQueries.MaximumSurfaceQueries)
    {
        FailSceneQuery(inoutQueries, 3u);
        return SceneQuery::Failure;
    }
    SceneProviderExclusions excluded;
    if (TryResolveSceneExclusions(scene, inoutQueries, exclusions, excluded) == false)
    {
#line 1239 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1240 "scene_query.lusl"
    inoutQueries.SurfaceQueries += 1u;
    SceneProviderHit hit = TraceSceneProceduralProviders(scene, ray, false, excluded);
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (hit.Kind == ScenePrimitiveKind::None)
    {
#line 1248 "scene_query.lusl"
        return SceneQuery::Miss;
    }
#line 1249 "scene_query.lusl"
    if (hit.Kind == ScenePrimitiveKind::Voxel)
    {
#line 1250 "scene_query.lusl"
        outInteraction = MakeVoxelInteraction(scene, hit.Index, hit.VoxelPayload, ray, hit.DistanceWorld, false);
    }
    else
    {
#line 1252 "scene_query.lusl"
        outInteraction = MakeSceneAnalyticInteraction(scene, hit.Index, hit.Parameters, ray, hit.DistanceWorld, false);
    }
#line 1253 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 1262 "scene_query.lusl"
SceneQuery TraceClosestProceduralInteraction(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 1267 "scene_query.lusl"
    return TraceClosestProceduralInteraction(scene, inoutQueries, ray, MakeScenePrimitiveExclusions(), outInteraction);
}
#line 1276 "scene_query.lusl"
SceneQuery TestRayVisibility(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment, ScenePrimitiveExclusions exclusions)
{
#line 1279 "scene_query.lusl"
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1280 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1281 "scene_query.lusl"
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
#line 1293 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1294 "scene_query.lusl"
    inoutQueries.VisibilityQueries += 1u;
    SceneProviderHit hit = TraceSceneProviders(scene, segment, true, excluded);
#line 1297 "scene_query.lusl"
    if (hit.Kind != ScenePrimitiveKind::None)
    {
#line 1298 "scene_query.lusl"
        return SceneQuery::Surface;
    }
#line 1299 "scene_query.lusl"
    if (hit.HasExceededStack == true)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Miss;
}
#line 1309 "scene_query.lusl"
Ray SpawnInteractionRay(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionWorld, float maximumDistanceWorld)
{
#line 1315 "scene_query.lusl"
    Ray ray = LudusSceneQueryZero0();
    if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
    {
#line 1317 "scene_query.lusl"
        return ray;
    }
#line 1318 "scene_query.lusl"
    ray.OriginWorld = OffsetPositionByErrorWorld(interaction.PositionWorld, interaction.GeometricNormalWorld, interaction.PositionErrorWorld, directionWorld);
#line 1322 "scene_query.lusl"
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
#line 1331 "scene_query.lusl"
SceneQuery TestInteractionVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction receiver, IncidentLightSample light, ScenePrimitiveExclusions exclusions)
{
#line 1337 "scene_query.lusl"
    Ray leaving = SpawnInteractionRay(scene, inoutQueries, receiver, light.DirectionWorld, 0.0f);
    if (inoutQueries.HasFailed == true)
    {
#line 1339 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1340 "scene_query.lusl"
    if (light.HasSample == false)
    {
        FailSceneQuery(inoutQueries, 10u);
        return SceneQuery::Failure;
    }
    Ray shadow = MakeSceneShadowRay(leaving.OriginWorld, light);
    if ((light.HasFiniteEndpoint == false) && ((scene.Representations & (SCENE_REPRESENTATION_ANALYTIC | SCENE_REPRESENTATION_VOXEL)) != 0u))
    {
#line 1347 "scene_query.lusl"
        shadow.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    }
#line 1348 "scene_query.lusl"
    return TestRayVisibility(scene, inoutQueries, shadow, exclusions);
}
#line 1352 "scene_query.lusl"
bool TryGetInteractionTriangle(SceneContext scene, SceneInteraction interaction, out uint outTriangleIndex, out float2 outBarycentric)
{
#line 1357 "scene_query.lusl"
    return IsSceneTriangleInteractionCurrent(scene, interaction, outTriangleIndex, outBarycentric);
}
#line 1362 "scene_query.lusl"
bool TryGetSurfaceHit(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, out SurfaceHit outHit)
{
#line 1367 "scene_query.lusl"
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
#line 1369 "scene_query.lusl"
        return false;
    }
#line 1370 "scene_query.lusl"
    if (((interaction.IsValid == true) && (interaction.Primitive.Kind != ScenePrimitiveKind::None)) && (interaction.Primitive.Kind != ScenePrimitiveKind::Triangle))
    {
#line 1373 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    uint triangleIndex;
    float2 barycentric;
    if ((RequireSceneInteraction(scene, inoutQueries, interaction) == false) || (IsSceneTriangleInteractionCurrent(scene, interaction, triangleIndex, barycentric) == false))
    {
        return false;
    }
#line 1381 "scene_query.lusl"
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = interaction.IncomingRay;
    outHit.DistanceWorld = interaction.DistanceWorld;
    outHit.IsFrontFace = interaction.IsFrontFace;
    return outHit.IsValid;
}
#line 1391 "scene_query.lusl"
MaterialSample EvaluateInteractionMaterial(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction)
{
#line 1394 "scene_query.lusl"
#if defined(LUDUS_SCENE_QUERY_BVH_PROVIDER)
#if defined(LUDUS_SCENE_QUERY_TRIANGLE_SCAN)
    MaterialSample material = LudusSceneQueryZero7();
#else
    MaterialSample material = LudusSceneQueryZero6();
#endif
#else
    MaterialSample material = LudusSceneQueryZero7();
#endif
    if ((IsSceneAnalyticInteraction(interaction) == true) || (interaction.Primitive.Kind == ScenePrimitiveKind::Voxel))
    {
        if (RequireSceneInteraction(scene, inoutQueries, interaction) == false)
        {
#line 1398 "scene_query.lusl"
            return material;
        }
#line 1399 "scene_query.lusl"
        material = GetMaterial(scene, interaction.MaterialIndex);
        material.ShadingNormalWorld = interaction.ShadingNormalWorld;
        material.TangentWorld = interaction.TangentWorld;
        return material;
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#line 1406 "scene_query.lusl"
        return material;
    }
#line 1407 "scene_query.lusl"
    return EvaluateMaterial(scene, hit);
}
#line 1412 "scene_query.lusl"
float3 EvaluateInteractionEmission(SceneContext scene, inout RayQueryContext inoutQueries, SceneInteraction interaction, float3 directionAwayWorld)
{
#line 1417 "scene_query.lusl"
    if (interaction.Primitive.Kind == ScenePrimitiveKind::Voxel)
    {
        MaterialSample material = EvaluateInteractionMaterial(scene, inoutQueries, interaction);
        return material.Emission;
    }
    if (IsSceneAnalyticInteraction(interaction) == true)
    {
        RequireSceneInteraction(scene, inoutQueries, interaction);
        return float3(0.0f);
    }
    SurfaceHit hit;
    if (TryGetSurfaceHit(scene, inoutQueries, interaction, hit) == false)
    {
#line 1429 "scene_query.lusl"
        return float3(0.0f);
    }
#line 1430 "scene_query.lusl"
    return EvaluateEmission(scene, hit, directionAwayWorld);
}
#line 1435 "scene_query.lusl"
RayLightEvaluation EvaluateInteractionLightAlongRay(SceneContext scene, inout RayQueryContext inoutQueries, float3 receiverPositionWorld, float3 directionWorld, SceneQuery status, SceneInteraction endpoint, LightSelectionPolicy policy)
{
#line 1443 "scene_query.lusl"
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
        if (IsSceneAnalyticInteraction(endpoint) == true)
        {
            RequireSceneInteraction(scene, inoutQueries, endpoint);
            return none;
        }
        if (TryGetSurfaceHit(scene, inoutQueries, endpoint, hit) == false)
        {
#line 1458 "scene_query.lusl"
            return none;
        }
    }
#line 1460 "scene_query.lusl"
    return EvaluateLightAlongRay(scene, receiverPositionWorld, directionWorld, status, hit, policy);
}
#line 1463 "scene_query.lusl"
ScenePrimitive GetSurfaceHitPrimitive(SceneContext scene, SurfaceHit hit)
{
    if ((hit.IsValid == false) || (hit.TriangleIndex >= Counts.x))
    {
#line 1466 "scene_query.lusl"
        return MakeEmptyScenePrimitive();
    }
#line 1467 "scene_query.lusl"
    ScenePrimitive result;
    result.Kind = ScenePrimitiveKind::Triangle;
    result.InstanceIndex = hit.InstanceIndex;
    result.PrimitiveIndex = hit.TriangleIndex;
    result.Generation = scene.Generation;
    return result;
}
#line 1476 "scene_query.lusl"
uint GetSceneCodecPayloadWords(uint codec)
{
    if (codec == 4u)
    {
#line 1479 "scene_query.lusl"
        return 4u;
    }
#line 1480 "scene_query.lusl"
    if (codec == 2u)
    {
#line 1481 "scene_query.lusl"
        return 3u;
    }
#line 1482 "scene_query.lusl"
    if (codec == 3u)
    {
#line 1483 "scene_query.lusl"
        return 2u;
    }
#line 1484 "scene_query.lusl"
    return (codec == 1u) ? 2u : 0u;
}
#line 1487 "scene_query.lusl"
ScenePrimitiveKind GetSceneCodecPrimitiveKind(uint codec)
{
    if (codec == 4u)
    {
#line 1490 "scene_query.lusl"
        return ScenePrimitiveKind::Voxel;
    }
#line 1491 "scene_query.lusl"
    if (codec == 2u)
    {
#line 1492 "scene_query.lusl"
        return ScenePrimitiveKind::Sphere;
    }
#line 1493 "scene_query.lusl"
    if (codec == 3u)
    {
#line 1494 "scene_query.lusl"
        return ScenePrimitiveKind::Plane;
    }
#line 1495 "scene_query.lusl"
    return (codec == 1u) ? ScenePrimitiveKind::Triangle : ScenePrimitiveKind::None;
}
#line 1501 "scene_query.lusl"
SceneHitRecord EncodeSceneHitRecord(SceneContext scene, uint sampleIndex, uint slot, SceneQuery result, SceneInteraction interaction)
{
#line 1505 "scene_query.lusl"
    bool isSupportedView = (scene.Version == SCENE_INTERFACE_VERSION) && ((scene.Representations & (~SCENE_QUERY_KNOWN_REPRESENTATIONS)) == 0u);
#line 1507 "scene_query.lusl"
    bool isSurface = ((isSupportedView == true) && (result == SceneQuery::Surface)) && (IsSceneInteractionCurrent(scene, interaction) == true);
#line 1509 "scene_query.lusl"
    SceneQuery stored = (isSurface == true) ? SceneQuery::Surface : (((isSupportedView == true) && (result == SceneQuery::Miss)) ? SceneQuery::Miss : SceneQuery::Failure);
#line 1512 "scene_query.lusl"
    uint codec = (isSurface == true) ? uint(interaction.Codec) : 0u;
    uint payloadWords = GetSceneCodecPayloadWords(codec);
    SceneHitRecord record;
    record.Header = uint4(((((SCENE_HIT_RECORD_REVISION | (uint(stored) << 8u)) | (codec << 16u)) | (payloadWords << 24u)) | (((isSurface == true) && (interaction.IsFrontFace == true)) ? 134217728u : 0u)) | ((scene.Representations & 15u) << 28u), scene.Generation, sampleIndex);
#line 1522 "scene_query.lusl"
    record.Identity = uint4(slot, SCENE_INVALID_INDEX, SCENE_INVALID_INDEX, 0u);
    record.Payload = uint4(0u);
    if (isSurface == true)
    {
        record.Identity.yzw = uint3(interaction.Primitive.InstanceIndex, interaction.Primitive.PrimitiveIndex, asuint(interaction.DistanceWorld));
#line 1530 "scene_query.lusl"
        record.Payload = interaction.Payload;
    }
    return record;
}
#line 1540 "scene_query.lusl"
SceneQuery DecodeSceneHitRecord(SceneContext scene, inout RayQueryContext inoutQueries, SceneHitRecord record, uint sampleIndex, uint slot, Ray incomingRay, out SceneInteraction outInteraction)
{
#line 1548 "scene_query.lusl"
    outInteraction = LudusSceneQueryZero2();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 1550 "scene_query.lusl"
        return SceneQuery::Failure;
    }
#line 1551 "scene_query.lusl"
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
#line 1563 "scene_query.lusl"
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
#line 1581 "scene_query.lusl"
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
    bool isHitValid = (isTriangle == true) ? IsSceneTriangleHitValid(scene, primitive, distanceWorld, record.Payload) : ((primitive.Kind == ScenePrimitiveKind::Voxel) ? IsVoxelHitValid(scene, primitive, distanceWorld, record.Payload) : IsSceneAnalyticHitValid(scene, primitive, distanceWorld, record.Payload));
#line 1597 "scene_query.lusl"
    if ((((result != 1u) || (primitive.Kind == ScenePrimitiveKind::None)) || (payloadWords != GetSceneCodecPayloadWords(codec))) || (isHitValid == false))
    {
#line 1600 "scene_query.lusl"
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    if (isTriangle == true)
    {
#line 1604 "scene_query.lusl"
        outInteraction = MakeSceneTriangleInteraction(scene, primitive.PrimitiveIndex, asfloat(record.Payload.xy), incomingRay, distanceWorld, isFrontFace);
    }
    else
    {
#line 1610 "scene_query.lusl"
        if (primitive.Kind == ScenePrimitiveKind::Voxel)
        {
#line 1611 "scene_query.lusl"
            outInteraction = MakeVoxelInteraction(scene, primitive.InstanceIndex, record.Payload, incomingRay, distanceWorld, isFrontFace);
        }
        else
        {
#line 1613 "scene_query.lusl"
            outInteraction = MakeSceneAnalyticInteraction(scene, primitive.PrimitiveIndex, GetSceneAnalyticPayloadPosition(primitive.Kind, record.Payload), incomingRay, distanceWorld, isFrontFace);
        }
    }
#line 1619 "scene_query.lusl"
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 31u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
// clang-format on
