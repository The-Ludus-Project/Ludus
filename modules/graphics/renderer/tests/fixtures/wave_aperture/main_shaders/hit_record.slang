#pragma once
// Per-pixel primary hit record: the primary-hits pass of this template writes it and its wave-optics,
// radiometric and coherence passes read it. The layout is the steinberg-plt template's.
// Thanks to Samuli Laine, Tero Karras and Timo Aila, "Megakernels Considered Harmful: Wavefront
// Path Tracing on GPUs", HPG 2013, https://doi.org/10.1145/2492045.2492060 : their stage split
// motivates generating hits and shading them in separate kernels. This template stops at two
// passes over every pixel; it has no ray queues or compaction.
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly
// Approach to Deferred Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ :
// the record stores hit identity (triangle and barycentrics), not shaded attributes.
//
// Two uint4 words per pixel in the 32-byte-per-pixel `hits` Buffer:
//   word 0: packed triangle + 1 (0 = miss or never written), asuint(DistanceWorld),
//           asuint(Barycentric.x), asuint(Barycentric.y)
//   word 1: asuint(jitterPixel.x), asuint(jitterPixel.y), primary SampleIndex, flags
//           (bit 0: front face; bit 1: the primary query failed)
// The triangle is the renderer's packed scene index, which is identical in every pass of one
// sequence. Zeroed memory (a new or resized buffer) decodes as "no hit", never as triangle 0.
// A shade pass rejects a record whose sample index differs from its own sample.
//
// Random dimensions: each pass draws from its own explicit, disjoint range through the
// RayLaunch address overloads, so neither depends on the other's automatic stream.

static const uint HIT_RECORD_WORDS = 2;
static const uint HIT_RECORD_FLAG_FRONT_FACE = 1;
static const uint HIT_RECORD_FLAG_FAILED = 2;
// Primary pass: subpixel jitter x, y.
static const uint PRIMARY_RANDOM_DIMENSION_FIRST = 0;
static const uint PRIMARY_RANDOM_DIMENSION_COUNT = 2;
// Shade passes, all three with one layout, so the wave-optics and radiometric images trace the same wavelengths,
// lights, lobes and directions wherever their materials agree: the hero wavelength rotation, then for each path
// vertex its light selection, the three SampleIncidentLight shape coordinates, the lobe selection, the two
// coordinates of the continuation direction and the offset of the wavelength-window quadrature.
static const uint SHADE_RANDOM_DIMENSION_FIRST = PRIMARY_RANDOM_DIMENSION_FIRST + PRIMARY_RANDOM_DIMENSION_COUNT;
static const uint SHADE_WAVELENGTH_DIMENSION = SHADE_RANDOM_DIMENSION_FIRST;
static const uint SHADE_VERTEX_DIMENSION_FIRST = SHADE_WAVELENGTH_DIMENSION + 1;
static const uint SHADE_VERTEX_LIGHT_SELECTION_DIMENSION = 0;
static const uint SHADE_VERTEX_LIGHT_SHAPE_DIMENSION_FIRST = SHADE_VERTEX_LIGHT_SELECTION_DIMENSION + 1;
static const uint SHADE_VERTEX_LOBE_DIMENSION = SHADE_VERTEX_LIGHT_SHAPE_DIMENSION_FIRST + 3;
static const uint SHADE_VERTEX_DIRECTION_DIMENSION_FIRST = SHADE_VERTEX_LOBE_DIMENSION + 1;
static const uint SHADE_VERTEX_WINDOW_DIMENSION = SHADE_VERTEX_DIRECTION_DIMENSION_FIRST + 2;
static const uint SHADE_VERTEX_DIMENSION_COUNT = SHADE_VERTEX_WINDOW_DIMENSION + 1;

/// Explicit random dimension of one per-vertex draw; vertexIndex 0 is the primary hit.
uint GetShadeVertexDimension(uint vertexIndex, uint offset)
{
    return SHADE_VERTEX_DIMENSION_FIRST + vertexIndex * SHADE_VERTEX_DIMENSION_COUNT + offset;
}

struct HitRecord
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

/// True when the connected buffer holds a record for every pixel of the launch.
bool HasHitRecordCapacity(RWStructuredBuffer<uint4> inputWords, RayLaunch launch)
{
    uint wordCount;
    uint stride;
    inputWords.GetDimensions(wordCount, stride);
    uint capacity = wordCount / HIT_RECORD_WORDS;
    return launch.ExtentPixel.x > 0 && launch.ExtentPixel.y > 0 &&
           launch.ExtentPixel.x <= capacity / launch.ExtentPixel.y;
}

uint GetHitRecordBase(RayLaunch launch)
{
    return (launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x) * HIT_RECORD_WORDS;
}

void StoreHitRecord(RWStructuredBuffer<uint4> inputWords, RayLaunch launch, HitRecord record)
{
    uint base = GetHitRecordBase(launch);
    inputWords[base] = uint4(record.IsHit == true ? record.TriangleIndex + 1 : 0,
                             asuint(record.DistanceWorld),
                             asuint(record.Barycentric.x),
                             asuint(record.Barycentric.y));
    inputWords[base + 1] = uint4(asuint(record.JitterPixel.x),
                                 asuint(record.JitterPixel.y),
                                 record.SampleIndex,
                                 (record.IsFrontFace == true ? HIT_RECORD_FLAG_FRONT_FACE : 0) |
                                     (record.HasFailed == true ? HIT_RECORD_FLAG_FAILED : 0));
}

/// Decode this pixel's record. Returns false for a failed primary query, a record that this
/// frame's primary pass did not write (another sample) or out-of-range fields; a miss is valid.
bool TryLoadHitRecord(RWStructuredBuffer<uint4> inputWords,
                      SceneContext scene,
                      RayLaunch launch,
                      out HitRecord outRecord)
{
    outRecord = (HitRecord)0;
    uint base = GetHitRecordBase(launch);
    uint4 surfaceWord = inputWords[base];
    uint4 sampleWord = inputWords[base + 1];
    outRecord.IsHit = surfaceWord.x != 0;
    outRecord.TriangleIndex = outRecord.IsHit == true ? surfaceWord.x - 1 : SCENE_INVALID_INDEX;
    outRecord.DistanceWorld = asfloat(surfaceWord.y);
    outRecord.Barycentric = asfloat(surfaceWord.zw);
    outRecord.JitterPixel = asfloat(sampleWord.xy);
    outRecord.SampleIndex = sampleWord.z;
    outRecord.IsFrontFace = (sampleWord.w & HIT_RECORD_FLAG_FRONT_FACE) != 0;
    outRecord.HasFailed = sampleWord.w != (sampleWord.w & HIT_RECORD_FLAG_FRONT_FACE);
    if (outRecord.HasFailed == true || outRecord.SampleIndex != launch.SampleIndex ||
        all(isfinite(outRecord.JitterPixel)) == false || any(outRecord.JitterPixel < 0) == true ||
        any(outRecord.JitterPixel >= 1) == true)
        return false;
    if (outRecord.IsHit == false)
        return true;
    return outRecord.TriangleIndex < GetSceneInfo(scene).TriangleCount && isfinite(outRecord.DistanceWorld) == true &&
           outRecord.DistanceWorld >= 0;
}
