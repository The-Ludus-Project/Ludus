// Generated from primary_hit_record.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Per-pixel primary hit records for scene compute graphs that trace camera rays in one pass and shade the
// recorded hits in later passes. Every scene compute program receives this file through scene_shader.slang;
// the caller passes the render-graph Buffer that holds the records (for example resources.Hits.Words), sized with
// PRIMARY_HIT_RECORD_BYTES per pixel. See
// docs/development/render-graph-authoring.md#share-primary-hit-records-between-passes. Thanks to Samuli Laine, Tero
// Karras and Timo Aila, "Megakernels Considered Harmful: Wavefront Path Tracing on GPUs", HPG 2013,
// https://doi.org/10.1145/2492045.2492060 : their stage split motivates generating hits and shading them in separate
// kernels. These records cover every pixel; there are no ray queues or compaction. Thanks to Christopher A. Burns and
// Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly Approach to Deferred Shading", JCGT 2(2), 2013,
// https://jcgt.org/published/0002/02/04/ : the record stores hit identity (triangle and barycentrics), not shaded
// attributes.
//
// Two uint4 words per pixel:
//   word 0: packed triangle + 1 (0 = miss or never written), asuint(DistanceWorld),
//           asuint(Barycentric.x), asuint(Barycentric.y)
//   word 1: asuint(jitterPixel.x), asuint(jitterPixel.y), primary SampleIndex, flags
//           (bit 0: front face; bit 1: the primary query failed)
// The triangle is the renderer's packed scene index, which is identical in every pass of one
// sequence. Zeroed memory (a new or resized buffer) decodes as "no hit", never as triangle 0.
// A reader rejects a record whose sample index differs from its own sample.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
uint LudusPrimaryHitRecordDimensions0(RWStructuredBuffer<uint4> resource)
{
    uint count;
    uint stride;
    resource.GetDimensions(count, stride);
    return count;
}
PrimaryHitRecord LudusPrimaryHitRecordZero1()
{
    PrimaryHitRecord value;
    value.IsHit = false;
    value.TriangleIndex = 0u;
    value.DistanceWorld = 0.0f;
    value.Barycentric = float2(0.0f);
    value.JitterPixel = float2(0.0f);
    value.SampleIndex = 0u;
    value.IsFrontFace = false;
    value.HasFailed = false;
    return value;
}
Ray LudusPrimaryHitRecordZero2()
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
SurfaceHit LudusPrimaryHitRecordZero3()
{
    SurfaceHit value;
    value.IncomingRay = LudusPrimaryHitRecordZero2();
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
MaterialSample LudusPrimaryHitRecordZero4()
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
PrimaryShadingPoint LudusPrimaryHitRecordZero5()
{
    PrimaryShadingPoint value;
    value.Hit = LudusPrimaryHitRecordZero3();
    value.Material = LudusPrimaryHitRecordZero4();
    value.ShadingNormalWorld = float3(0.0f);
    value.ViewDirectionWorld = float3(0.0f);
    value.Throughput = float3(0.0f);
    value.Bounce = 0u;
    return value;
}
#line 240 "primary_hit_record.lusl"
static const uint PRIMARY_HIT_RECORD_WORDS = 2u;
#line 242 "primary_hit_record.lusl"
static const uint PRIMARY_HIT_RECORD_WORD_BYTES = 16u;
#line 244 "primary_hit_record.lusl"
static const uint PRIMARY_HIT_RECORD_BYTES = 32u;
static const uint PRIMARY_HIT_RECORD_FLAG_FRONT_FACE = 1u;
static const uint PRIMARY_HIT_RECORD_FLAG_FAILED = 2u;
#line 248 "primary_hit_record.lusl"
static const uint PRIMARY_HIT_RANDOM_DIMENSION_COUNT = 2u;
#line 251 "primary_hit_record.lusl"
struct PrimaryHitRecord
{
    bool IsHit;
    uint TriangleIndex;
    float DistanceWorld;
    float2 Barycentric;
    float2 JitterPixel;
    uint SampleIndex;
    bool IsFrontFace;
    bool HasFailed;
};
#line 264 "primary_hit_record.lusl"
bool HasPrimaryHitRecordCapacity(RWStructuredBuffer<uint4> hits, RayLaunch launch)
{
    uint wordCount = LudusPrimaryHitRecordDimensions0(hits);
    uint capacity = wordCount / PRIMARY_HIT_RECORD_WORDS;
    return ((launch.ExtentPixel.x > 0u) && (launch.ExtentPixel.y > 0u)) && (launch.ExtentPixel.x <= (capacity / launch.ExtentPixel.y));
}
#line 273 "primary_hit_record.lusl"
uint GetPrimaryHitRecordBase(RayLaunch launch)
{
    return GetRayLaunchPixelIndex(launch) * PRIMARY_HIT_RECORD_WORDS;
}
#line 279 "primary_hit_record.lusl"
void StorePrimaryHitRecord(RWStructuredBuffer<uint4> hits, RayLaunch launch, PrimaryHitRecord record)
{
    uint base = GetPrimaryHitRecordBase(launch);
    hits[base] = uint4((record.IsHit == true) ? (record.TriangleIndex + 1u) : 0u, asuint(record.DistanceWorld), asuint(record.Barycentric.x), asuint(record.Barycentric.y));
#line 286 "primary_hit_record.lusl"
    hits[base + 1u] = uint4(asuint(record.JitterPixel.x), asuint(record.JitterPixel.y), record.SampleIndex, ((record.IsFrontFace == true) ? PRIMARY_HIT_RECORD_FLAG_FRONT_FACE : 0u) | ((record.HasFailed == true) ? PRIMARY_HIT_RECORD_FLAG_FAILED : 0u));
}
#line 296 "primary_hit_record.lusl"
bool TryLoadPrimaryHitRecord(RWStructuredBuffer<uint4> hits, SceneContext scene, RayLaunch launch, out PrimaryHitRecord outRecord)
{
#line 301 "primary_hit_record.lusl"
    outRecord = LudusPrimaryHitRecordZero1();
    uint base = GetPrimaryHitRecordBase(launch);
    uint4 surfaceWord = hits[base];
    uint4 sampleWord = hits[base + 1u];
    outRecord.IsHit = surfaceWord.x != 0u;
    outRecord.TriangleIndex = (outRecord.IsHit == true) ? (surfaceWord.x - 1u) : SCENE_INVALID_INDEX;
    outRecord.DistanceWorld = asfloat(surfaceWord.y);
    outRecord.Barycentric = asfloat(surfaceWord.zw);
    outRecord.JitterPixel = asfloat(sampleWord.xy);
    outRecord.SampleIndex = sampleWord.z;
    outRecord.IsFrontFace = (sampleWord.w & PRIMARY_HIT_RECORD_FLAG_FRONT_FACE) != 0u;
    outRecord.HasFailed = sampleWord.w != (sampleWord.w & PRIMARY_HIT_RECORD_FLAG_FRONT_FACE);
    if (((((outRecord.HasFailed == true) || (outRecord.SampleIndex != launch.SampleIndex)) || (IsFiniteBits(outRecord.JitterPixel) == false)) || (any(outRecord.JitterPixel < float2(0.0f)) == true)) || (any(outRecord.JitterPixel >= float2(1.0f)) == true))
    {
#line 316 "primary_hit_record.lusl"
        return false;
    }
#line 317 "primary_hit_record.lusl"
    if (outRecord.IsHit == false)
    {
#line 318 "primary_hit_record.lusl"
        return true;
    }
#line 319 "primary_hit_record.lusl"
    return ((outRecord.TriangleIndex < GetSceneInfo(scene).TriangleCount) && (IsFiniteBits(outRecord.DistanceWorld) == true)) && (outRecord.DistanceWorld >= 0.0f);
}
#line 327 "primary_hit_record.lusl"
SceneQuery TraceAndStorePrimaryHit(RWStructuredBuffer<uint4> hits, SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, uint jitterDimensionFirst)
{
#line 333 "primary_hit_record.lusl"
    if (HasPrimaryHitRecordCapacity(hits, launch) == false)
    {
        FailSceneQuery(inoutQueries, 11u);
        return SceneQuery::Failure;
    }
    PrimaryHitRecord record = LudusPrimaryHitRecordZero1();
    record.JitterPixel = float2(SampleUniformFloat01(launch, jitterDimensionFirst), SampleUniformFloat01(launch, jitterDimensionFirst + 1u));
#line 341 "primary_hit_record.lusl"
    record.SampleIndex = launch.SampleIndex;
    SurfaceHit hit;
    SceneQuery status = TraceClosest(scene, inoutQueries, MakeCameraRay(launch, record.JitterPixel), hit);
    record.HasFailed = status == SceneQuery::Failure;
    record.IsHit = status == SceneQuery::Surface;
    if (record.IsHit == true)
    {
        record.TriangleIndex = hit.TriangleIndex;
        record.DistanceWorld = hit.DistanceWorld;
        record.Barycentric = hit.Barycentric;
        record.IsFrontFace = hit.IsFrontFace;
    }
    StorePrimaryHitRecord(hits, launch, record);
    return status;
}
#line 362 "primary_hit_record.lusl"
SceneQuery LoadPrimaryHitSurface(RWStructuredBuffer<uint4> hits, SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, out SurfaceHit outHit)
{
#line 368 "primary_hit_record.lusl"
    outHit = LudusPrimaryHitRecordZero3();
    if (HasPrimaryHitRecordCapacity(hits, launch) == false)
    {
        FailSceneQuery(inoutQueries, 11u);
        return SceneQuery::Failure;
    }
    PrimaryHitRecord record;
    if (TryLoadPrimaryHitRecord(hits, scene, launch, record) == false)
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    Ray cameraRay = MakeCameraRay(launch, record.JitterPixel);
    if (record.IsHit == false)
    {
        outHit.IncomingRay = cameraRay;
        return SceneQuery::Miss;
    }
    outHit = GetSurfaceHit(scene, record.TriangleIndex, record.Barycentric);
    if (outHit.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return SceneQuery::Failure;
    }
    outHit.IncomingRay = cameraRay;
    outHit.DistanceWorld = record.DistanceWorld;
    outHit.IsFrontFace = record.IsFrontFace;
    return SceneQuery::Surface;
}
#line 399 "primary_hit_record.lusl"
struct PrimaryShadingPoint
{
    SurfaceHit Hit;
    MaterialSample Material;
    float3 ShadingNormalWorld;
    float3 ViewDirectionWorld;
    float3 Throughput;
    uint Bounce;
};
#line 416 "primary_hit_record.lusl"
bool TryLoadPrimaryShadingPoint(RWStructuredBuffer<uint4> hits, SceneContext scene, RayLaunch launch, uint specularChainDimensionFirst, inout RayQueryContext inoutQueries, out PrimaryShadingPoint outPoint, out float3 outRadiance)
{
#line 424 "primary_hit_record.lusl"
    outPoint = LudusPrimaryHitRecordZero5();
    outRadiance = float3(0.0f);
    SceneQuery recordStatus = LoadPrimaryHitSurface(hits, scene, launch, inoutQueries, outPoint.Hit);
    if (recordStatus == SceneQuery::Failure)
    {
#line 428 "primary_hit_record.lusl"
        return false;
    }
#line 429 "primary_hit_record.lusl"
    if (recordStatus == SceneQuery::Miss)
    {
#line 432 "primary_hit_record.lusl"
        outRadiance = EvaluateEnvironment(scene, outPoint.Hit.IncomingRay.DirectionWorld);
        RecordPathDecision(0u, RayPathTerm::Environment, RayPathDecision::Accepted, float3(1.0f), outRadiance, RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 445 "primary_hit_record.lusl"
        RecordPathDecision(0u, RayPathTerm::Termination, RayPathDecision::Miss, float3(1.0f), float3((-1.0f)), RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 457 "primary_hit_record.lusl"
        return false;
    }
    SpecularChain chain = FollowSpecularChain(scene, launch, inoutQueries, outPoint.Hit, specularChainDimensionFirst);
    outRadiance = chain.Radiance;
    if (chain.IsSurface == false)
    {
#line 462 "primary_hit_record.lusl"
        return false;
    }
#line 463 "primary_hit_record.lusl"
    outPoint.Hit = chain.Hit;
    outPoint.Throughput = chain.Throughput;
    outPoint.Bounce = chain.Events;
    outPoint.ViewDirectionWorld = chain.ViewDirectionWorld;
    outPoint.Material = EvaluateMaterial(scene, outPoint.Hit);
    float normalLengthSquared = dot(outPoint.Material.ShadingNormalWorld, outPoint.Material.ShadingNormalWorld);
    if ((outPoint.Material.IsValid == false) || (normalLengthSquared <= 0.0f))
    {
        FailSceneQuery(inoutQueries, 13u);
        return false;
    }
    outPoint.ShadingNormalWorld = outPoint.Material.ShadingNormalWorld * rsqrt(normalLengthSquared);
    float3 emission = outPoint.Throughput * EvaluateEmission(scene, outPoint.Hit, outPoint.ViewDirectionWorld);
    outRadiance += emission;
    RecordPathDecision(chain.Events, RayPathTerm::Emission, RayPathDecision::Accepted, chain.Throughput, emission, RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 489 "primary_hit_record.lusl"
    return true;
}
// clang-format on
