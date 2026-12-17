#pragma once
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

/// uint4 words of one pixel's record.
static const uint PRIMARY_HIT_RECORD_WORDS = 2;
/// Bytes of one uint4 record word.
static const uint PRIMARY_HIT_RECORD_WORD_BYTES = 16;
/// Bytes of one pixel's record: the bytes_per_pixel of the Buffer node that holds the records.
static const uint PRIMARY_HIT_RECORD_BYTES = PRIMARY_HIT_RECORD_WORDS * PRIMARY_HIT_RECORD_WORD_BYTES;
static const uint PRIMARY_HIT_RECORD_FLAG_FRONT_FACE = 1;
static const uint PRIMARY_HIT_RECORD_FLAG_FAILED = 2;
/// Random dimensions TraceAndStorePrimaryHit draws for the subpixel jitter, from its first dimension.
static const uint PRIMARY_HIT_RANDOM_DIMENSION_COUNT = 2;

/// One pixel's decoded primary hit. A miss has IsHit false and keeps the jitter and sample index.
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

/// True when hits holds a record for every pixel of the launch.
bool HasPrimaryHitRecordCapacity(RWStructuredBuffer<uint4> hits, RayLaunch launch)
{
    uint wordCount;
    uint stride;
    hits.GetDimensions(wordCount, stride);
    uint capacity = wordCount / PRIMARY_HIT_RECORD_WORDS;
    return launch.ExtentPixel.x > 0 && launch.ExtentPixel.y > 0 &&
           launch.ExtentPixel.x <= capacity / launch.ExtentPixel.y;
}

/// First word of this launch pixel's record.
uint GetPrimaryHitRecordBase(RayLaunch launch)
{
    return GetRayLaunchPixelIndex(launch) * PRIMARY_HIT_RECORD_WORDS;
}

/// Encode record at this launch pixel. The caller checks HasPrimaryHitRecordCapacity first.
void StorePrimaryHitRecord(RWStructuredBuffer<uint4> hits, RayLaunch launch, PrimaryHitRecord record)
{
    uint base = GetPrimaryHitRecordBase(launch);
    hits[base] = uint4(record.IsHit == true ? record.TriangleIndex + 1 : 0,
                       asuint(record.DistanceWorld),
                       asuint(record.Barycentric.x),
                       asuint(record.Barycentric.y));
    hits[base + 1] = uint4(asuint(record.JitterPixel.x),
                           asuint(record.JitterPixel.y),
                           record.SampleIndex,
                           (record.IsFrontFace == true ? PRIMARY_HIT_RECORD_FLAG_FRONT_FACE : 0) |
                               (record.HasFailed == true ? PRIMARY_HIT_RECORD_FLAG_FAILED : 0));
}

/// Decode this pixel's record. Returns false for a failed primary query, a record that this
/// frame's primary pass did not write (another sample) or out-of-range fields; a miss is valid.
/// The caller checks HasPrimaryHitRecordCapacity first.
bool TryLoadPrimaryHitRecord(RWStructuredBuffer<uint4> hits,
                             SceneContext scene,
                             RayLaunch launch,
                             out PrimaryHitRecord outRecord)
{
    outRecord = (PrimaryHitRecord)0;
    uint base = GetPrimaryHitRecordBase(launch);
    uint4 surfaceWord = hits[base];
    uint4 sampleWord = hits[base + 1];
    outRecord.IsHit = surfaceWord.x != 0;
    outRecord.TriangleIndex = outRecord.IsHit == true ? surfaceWord.x - 1 : SCENE_INVALID_INDEX;
    outRecord.DistanceWorld = asfloat(surfaceWord.y);
    outRecord.Barycentric = asfloat(surfaceWord.zw);
    outRecord.JitterPixel = asfloat(sampleWord.xy);
    outRecord.SampleIndex = sampleWord.z;
    outRecord.IsFrontFace = (sampleWord.w & PRIMARY_HIT_RECORD_FLAG_FRONT_FACE) != 0;
    outRecord.HasFailed = sampleWord.w != (sampleWord.w & PRIMARY_HIT_RECORD_FLAG_FRONT_FACE);
    if (outRecord.HasFailed == true || outRecord.SampleIndex != launch.SampleIndex ||
        all(isfinite(outRecord.JitterPixel)) == false || any(outRecord.JitterPixel < 0) == true ||
        any(outRecord.JitterPixel >= 1) == true)
        return false;
    if (outRecord.IsHit == false)
        return true;
    return outRecord.TriangleIndex < GetSceneInfo(scene).TriangleCount && isfinite(outRecord.DistanceWorld) == true &&
           outRecord.DistanceWorld >= 0;
}

/// Trace this pixel's camera ray, jittered by the two random dimensions from jitterDimensionFirst, and record
/// what it hit. A failed query is recorded too, so the passes that read the record show the error color for
/// this sample. Issues one surface query. Returns the trace status, or Failure with
/// LUDUS_SCENE_FAILURE_STORAGE_CAPACITY (nothing written) when hits is too small for the launch.
SceneQuery TraceAndStorePrimaryHit(RWStructuredBuffer<uint4> hits,
                                   SceneContext scene,
                                   RayLaunch launch,
                                   inout RayQueryContext inoutQueries,
                                   uint jitterDimensionFirst)
{
    if (HasPrimaryHitRecordCapacity(hits, launch) == false)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
        return SceneQuery::Failure;
    }
    PrimaryHitRecord record = (PrimaryHitRecord)0;
    record.JitterPixel = float2(SampleUniformFloat01(launch, jitterDimensionFirst),
                                SampleUniformFloat01(launch, jitterDimensionFirst + 1));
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

/// Rebuild the surface this pixel's primary pass recorded, issuing no ray. outHit.IncomingRay is the camera ray
/// the primary pass traced (same launch and stored jitter) for Surface and Miss, so a miss can evaluate the
/// environment along it; Surface also restores the traced distance and facing, as LoadVisibilitySurface does.
/// Failure latches LUDUS_SCENE_FAILURE_STORAGE_CAPACITY, LUDUS_SCENE_FAILURE_STORED_RECORD or
/// LUDUS_SCENE_FAILURE_SCENE_DATA on inoutQueries.
SceneQuery LoadPrimaryHitSurface(RWStructuredBuffer<uint4> hits,
                                 SceneContext scene,
                                 RayLaunch launch,
                                 inout RayQueryContext inoutQueries,
                                 out SurfaceHit outHit)
{
    outHit = (SurfaceHit)0;
    if (HasPrimaryHitRecordCapacity(hits, launch) == false)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
        return SceneQuery::Failure;
    }
    PrimaryHitRecord record;
    if (TryLoadPrimaryHitRecord(hits, scene, launch, record) == false)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_STORED_RECORD);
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
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return SceneQuery::Failure;
    }
    outHit.IncomingRay = cameraRay;
    outHit.DistanceWorld = record.DistanceWorld;
    outHit.IsFrontFace = record.IsFrontFace;
    return SceneQuery::Surface;
}

/// The surface a shading pass estimates lighting at: the recorded primary hit, after any smooth-glass chain.
struct PrimaryShadingPoint
{
    SurfaceHit Hit;            ///< The first surface the chain reached that the standard BSDF shades.
    MaterialSample Material;   ///< EvaluateMaterial at Hit; IsValid.
    float3 ShadingNormalWorld; ///< Material.ShadingNormalWorld normalized.
    float3 ViewDirectionWorld; ///< Unit direction from Hit back along the ray that reached it.
    float3 Throughput;         ///< Smooth-glass chain weight from the camera to Hit.
    uint Bounce;               ///< Number of delta events between the camera and Hit.
};

/// Rebuild the surface this pixel's primary pass recorded in hits (LoadPrimaryHitSurface), follow smooth glass to
/// the first surface the standard BSDF can shade (FollowSpecularChain from specularChainDimensionFirst, up to
/// SCENE_SPECULAR_CHAIN_EVENTS surface queries, so every pass that passes the same dimension draws the same chain)
/// and evaluate its material. Returns true with outRadiance set to the emission seen at that surface, weighted by
/// the chain. Returns false when the pixel needs no estimate: a primary miss, or a chain that leaves the scene
/// (outRadiance is the environment, weighted by the chain), or a failure (inoutQueries.HasFailed is set and
/// outRadiance is 0; an invalid material latches LUDUS_SCENE_FAILURE_SCENE_DATA).
bool TryLoadPrimaryShadingPoint(RWStructuredBuffer<uint4> hits,
                                SceneContext scene,
                                RayLaunch launch,
                                uint specularChainDimensionFirst,
                                inout RayQueryContext inoutQueries,
                                out PrimaryShadingPoint outPoint,
                                out float3 outRadiance)
{
    outPoint = (PrimaryShadingPoint)0;
    outRadiance = float3(0);
    const SceneQuery recordStatus = LoadPrimaryHitSurface(hits, scene, launch, inoutQueries, outPoint.Hit);
    if (recordStatus == SceneQuery::Failure)
        return false;
    if (recordStatus == SceneQuery::Miss)
    {
        // The primary pass traced this exact ray: same launch, camera and stored jitter.
        outRadiance = EvaluateEnvironment(scene, outPoint.Hit.IncomingRay.DirectionWorld);
        RecordPathDecision(0,
                           RayPathTerm::Environment,
                           RayPathDecision::Accepted,
                           float3(1),
                           outRadiance,
                           RayPathLobe::Unavailable,
                           RayPathMeasure::Unavailable,
                           -1,
                           -1,
                           -1,
                           SCENE_INVALID_INDEX,
                           -1);
        RecordPathDecision(0,
                           RayPathTerm::Termination,
                           RayPathDecision::Miss,
                           float3(1),
                           float3(-1),
                           RayPathLobe::Unavailable,
                           RayPathMeasure::Unavailable,
                           -1,
                           -1,
                           -1,
                           SCENE_INVALID_INDEX,
                           -1);
        return false;
    }
    SpecularChain chain = FollowSpecularChain(scene, launch, inoutQueries, outPoint.Hit, specularChainDimensionFirst);
    outRadiance = chain.Radiance;
    if (chain.IsSurface == false)
        return false;
    outPoint.Hit = chain.Hit;
    outPoint.Throughput = chain.Throughput;
    outPoint.Bounce = chain.Events;
    outPoint.ViewDirectionWorld = chain.ViewDirectionWorld;
    outPoint.Material = EvaluateMaterial(scene, outPoint.Hit);
    float normalLengthSquared = dot(outPoint.Material.ShadingNormalWorld, outPoint.Material.ShadingNormalWorld);
    if (outPoint.Material.IsValid == false || normalLengthSquared <= 0)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return false;
    }
    outPoint.ShadingNormalWorld = outPoint.Material.ShadingNormalWorld * rsqrt(normalLengthSquared);
    float3 emission = outPoint.Throughput * EvaluateEmission(scene, outPoint.Hit, outPoint.ViewDirectionWorld);
    outRadiance += emission;
    RecordPathDecision(chain.Events,
                       RayPathTerm::Emission,
                       RayPathDecision::Accepted,
                       chain.Throughput,
                       emission,
                       RayPathLobe::Unavailable,
                       RayPathMeasure::Unavailable,
                       -1,
                       -1,
                       -1,
                       SCENE_INVALID_INDEX,
                       -1);
    return true;
}
