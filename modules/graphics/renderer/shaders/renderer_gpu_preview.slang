// Generated from renderer_gpu_preview.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU preview ports Ludus's frozen RGB transport, not the CPU transport loop.
// Thanks to Khronos Group, Vulkan Ray Traversal, Ray Query,
// https://docs.vulkan.org/spec/latest/chapters/raytraversal.html: native traversal
// produces candidates; the shared fixed-mip material alpha test accepts them.
// Thanks to John K. Salmon et al., "Parallel Random Numbers: As Easy as 1, 2, 3",
// SC11 (2011), section 4.3, for Philox4x32-10
// (https://www.thesalmons.org/john/random123/papers/random123sc11.pdf).
// Thanks to Eric Heitz, "Sampling the GGX Distribution of Visible Normals",
// JCGT 7(4) (2018), sections 3-4/Appendix B, visible-GGX
// (https://jcgt.org/published/0007/04/01/paper.pdf), Google, "Physically Based
// Rendering in Filament", sections 4.4/5.2.2
// (https://google.github.io/filament/main/filament.html), and Matt Pharr, Wenzel
// Jakob and Greg Humphreys, "Physically Based Rendering", 4e, section 13.4
// (https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer)
// for the shared reflection, MIS and roulette conventions. Original ports from
// reference_bsdf.cpp/reference_path.cpp; renderer-systems.md owns quality limits.
// Mirrors the CPU reference path's addresses: Scope is the 32-bit pixel index,
// Event is the sample and dimensions follow LUDUS_PATH_RANDOM_* in
// renderer_gpu_preview_layout.h. Host admission bounds depth, so every
// dimension stays inside addressed-random layout v1.
// Unnormalized shading normal at barycentric uv.
// OrientReferenceGeometricNormal: pbrt-v4's FaceForward of the geometric normal into the hemisphere of the
// interpolated shading normal (Pharr, Jakob and Humphreys, PBR 4th edition, section 6.5.3).
// Thanks to the Slang authors, core module noinline attribute reference:
// https://docs.shader-slang.org/en/latest/external/core-module-reference/attributes/noinline.html
// Keep the four-texel bilinear filter out of line in SPIR-V. Slang's default
// optimizer otherwise copies it into every material, emission and alpha-test
// site, which made translated ray-graph Metal sources exceed the 2 MiB stage
// artifact limit. SPIRV-Cross still marks the MSL function always_inline, and
// Slang emits no inlining hint for Metal, WGSL or GLSL source; Vulkan drivers
// make their own inlining decision when compiling the SPIR-V. DXIL keeps it inline:
// DXC's SM 6.0 validator rejects the vector values left at an out-of-line call.
// Three outcomes preserve the existing software traversal failure contract.
// Thanks to Dirk Gerrit van Antwerpen, "Solving Self-Intersection Artifacts in
// DirectX Raytracing", NVIDIA Technical Blog (2023), "Error bounds":
// https://developer.nvidia.com/blog/solving-self-intersection-artifacts-in-directx-raytracing/
// Use the reference scene's conservative world-space error allowance, then the
// representable-neighbor offset convention from FoundationMath, not RTX bounds.
// Emitter words: ascending triangle index in X, inclusive integer power CDF in Y.
// Matches the CPU reference's SelectReferenceEmitter/FindReferenceEmitter/ComputeEmitterSelection.
// GetReferenceEmitterProbability: the power CDF's probability of emitter, zero for an empty total.
// Legacy authored shaders retain their existing metallic/roughness helper signatures.
// Match InterpolateReferenceColor: mesh vertex multipliers have an admitted [0,1]
// domain. Preserve invalid arithmetic for the GPU reference's failure reporting.
// The graph wrapper owns the entry point when this kernel is included as a helper.
// Calling another annotated compute entry point hangs Slang 2026.1.2's parameter transform.
// A tiled capture dispatches one row band per submission; Tile places the band in the full image, so pixel
// indices, sample streams and accumulation are those of an untiled dispatch.
#include "display_tone_mapping.slang"
#include "material_scattering.slang"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "material.h"
#include "raster_bindings.slang"
#include "renderer_gpu_preview_layout.h"
#include "renderer_surface_functions.slang"
LUDUS_SHADER_BINDING(0) cbuffer Parameters
{
    column_major float4x4 ClipToEye; // clip to eye-relative world: world axes, origin at CameraPositionWorld.xyz
    float4 CameraPositionWorld;      // w: orthographic flag
    uint4 Dimensions;                // width, height, depth, roulette
    uint4 Offsets;                   // nodes, order, emitters, surfaces
    uint4 Counts;                    // triangles, nodes, emitters, analytic lights
    uint4 Sampling;                  // key lo, key hi, flags (reverse/infinite/center), target
    float4 Environment;
    float4
        Options; // secondary range, exposure (zero bypasses graph ToneMap), material count bits, scene data group bits
    float4 BoundsMinimumWorld;
    float4 BoundsMaximumWorld;
    uint4 SurfaceLayout; // surface stride, analytic offset, private kernel ABI, see renderer_gpu_preview_layout.h,
                         // reserved
    uint4 Tile;          // dispatched pixel region: origin x, y, then exclusive end x, y within Dimensions.xy
};
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_SCENE_BINDING)
StructuredBuffer<uint4> sceneWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GPU_PREVIEW_SCENE_BINDING);
LUDUS_SHADER_BINDING(2)
RWStructuredBuffer<float4> accumulation LUDUS_SHADER_DXIL_STORAGE_REGISTER(2); // sum/count, compensation/error
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
// An authored weighted estimator owns its numerator/denominator in persistent storage.
// Its resolved image replaces the previous estimate, rather than averaging ratios.
static bool graphRadianceIsResolved = false;
#endif
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_COLORS_BINDING)
RWStructuredBuffer<float4> colors
    LUDUS_SHADER_DXIL_STORAGE_REGISTER(LUDUS_GPU_PREVIEW_COLORS_BINDING); // Encoded RGB and binary32-exact pixel index.
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_TEXELS_BINDING)
StructuredBuffer<uint4> textureWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GPU_PREVIEW_TEXELS_BINDING);
#ifndef LUDUS_SOFTWARE_RAY_TRAVERSAL
LUDUS_SHADER_BINDING(LUDUS_GPU_PREVIEW_RAY_SCENE_BINDING) RaytracingAccelerationStructure rayScene;
#endif
#include "material_program.slang"
#ifdef LUDUS_GRAPH_CUSTOM_RAY_TRAVERSAL
// Generated per-pass dispatch to the authored compute query source. The source
// shares the packed World hit contract with the engine's triangle-loop strategy.
Hit TraceCustomWorld(float3 originWorld,
                     float3 directionWorld,
                     float nearDistanceWorld,
                     float farDistanceWorld,
                     bool isVisibility);
#endif
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
#    include "scene_shader_layout.h"
// Pixels that latched each failure reason; the renderer reads it to name the failing check. Its native register keeps
// slot 14 on Metal whatever the declaration order (Slang otherwise numbers Metal buffers by declaration).
LUDUS_SHADER_BINDING(LUDUS_GRAPH_FAILURE_BINDING)
RWStructuredBuffer<Atomic<uint>> graphFailures LUDUS_SHADER_STORAGE_REGISTER(LUDUS_GRAPH_FAILURE_BINDING);
// Reason of the invocation EvaluateGraphRay just returned; a returned value that is not finite or is negative, without
// a recorded reason, is invalid radiance.
static uint graphFailureReason = LUDUS_SCENE_FAILURE_INVALID_RADIANCE;
// Count one pixel latching reason; called only when the pixel's history turns failed. Atomic<uint> elements, unlike
// InterlockedAdd on plain uints, also lower to WGSL, so a software-traversal kernel stays browser-compilable.
void CountGraphFailure(uint reason)
{
    graphFailures[min(reason, uint(LUDUS_SCENE_FAILURE_REASON_COUNT - 1))].add(1u);
}
#    if defined(LUDUS_GRAPH_BOUNDS_CHECKS)
float3 ReportGraphBoundsFailure(uint line)
{
    graphFailures[LUDUS_GRAPH_FAILURE_BOUNDS_LINE_WORD].max(line);
    graphFailureReason = LUDUS_SCENE_FAILURE_LUSL_BOUNDS;
    return float3(-1);
}
#    endif
#    define LUDUS_COUNT_GRAPH_FAILURE(reason) CountGraphFailure(reason)
#else
#    define LUDUS_COUNT_GRAPH_FAILURE(reason)
#endif
#ifdef LUDUS_RAY_PATH_CAPTURE
// Diagnostic ray path capture; see render-graph-authoring.md#ray-path-inspection-proposed.
// Selected invocations append each Trace() call to this buffer. Capture writes only the
// buffer and the private statics below: it consumes no random dimension or query budget
// and never changes a transport value, so color and accumulation match the plain kernel.
LUDUS_SHADER_BINDING(LUDUS_RAY_PATH_CAPTURE_BINDING)
RWStructuredBuffer<uint> rayPathCapture LUDUS_SHADER_DXIL_STORAGE_REGISTER(LUDUS_RAY_PATH_CAPTURE_BINDING);
enum RayPathCallback : uint
{
    Entry = LUDUS_RAY_PATH_CALLBACK_ENTRY,
    Miss = LUDUS_RAY_PATH_CALLBACK_MISS,
    ClosestHit = LUDUS_RAY_PATH_CALLBACK_CLOSEST_HIT,
};
static RayPathCallback rayPathCallback = RayPathCallback::Entry;
static bool isRayPathSelected = false;
static bool hasRayPathFailure = false;
static uint rayPathSummary = 0;
static uint2 rayPathPixel = 0;
static uint rayPathSample = 0;
static uint rayPathPass = 0;
static uint rayPathSequence = 0;
static uint rayPathRejected = 0;
/// Select this invocation when the header's pixel rectangle and sample range contain it.
void BeginRayPathCapture(uint2 positionPixel, uint sampleIndex)
{
    isRayPathSelected = false;
    rayPathCallback = RayPathCallback::Entry;
    hasRayPathFailure = false;
    rayPathSequence = 0;
    rayPathRejected = 0;
    if (rayPathCapture[LUDUS_RAY_PATH_HEADER_VERSION_WORD] != LUDUS_RAY_PATH_CAPTURE_VERSION)
        return;
    uint2 firstPixel =
        uint2(rayPathCapture[LUDUS_RAY_PATH_HEADER_PIXEL_X_WORD], rayPathCapture[LUDUS_RAY_PATH_HEADER_PIXEL_Y_WORD]);
    uint2 extentPixel =
        uint2(rayPathCapture[LUDUS_RAY_PATH_HEADER_WIDTH_WORD], rayPathCapture[LUDUS_RAY_PATH_HEADER_HEIGHT_WORD]);
    uint firstSample = rayPathCapture[LUDUS_RAY_PATH_HEADER_FIRST_SAMPLE_WORD];
    uint sampleCount = rayPathCapture[LUDUS_RAY_PATH_HEADER_SAMPLE_COUNT_WORD];
    if (any(positionPixel < firstPixel) || any(positionPixel - firstPixel >= extentPixel) ||
        sampleIndex < firstSample || sampleIndex - firstSample >= sampleCount)
        return;
    uint2 offsetPixel = positionPixel - firstPixel;
    rayPathPixel = positionPixel;
    rayPathSample = sampleIndex;
    rayPathPass = (Sampling.z >> LUDUS_GRAPH_PASS_INDEX_SHIFT) & LUDUS_GRAPH_PASS_INDEX_MASK;
    rayPathSummary = ((offsetPixel.y * extentPixel.x + offsetPixel.x) * sampleCount + sampleIndex - firstSample) *
                         LUDUS_RAY_PATH_CAPTURE_PASS_COUNT +
                     rayPathPass;
    isRayPathSelected = true;
}
/// Zero is inside the header, never a record. Count dropped decisions and rays identically.
uint ReserveRayPathEvent(uint kind, uint outcome)
{
    if (isRayPathSelected == false)
        return 0;
    uint sequence = rayPathSequence;
    rayPathSequence += 1;
    if (outcome == LUDUS_RAY_PATH_OUTCOME_FAILURE)
        hasRayPathFailure = true;
    uint record = 0;
    InterlockedAdd(rayPathCapture[LUDUS_RAY_PATH_HEADER_APPENDED_WORD], 1, record);
    if (record >= rayPathCapture[LUDUS_RAY_PATH_HEADER_RECORD_CAPACITY_WORD])
    {
        InterlockedAdd(rayPathCapture[LUDUS_RAY_PATH_HEADER_DROPPED_WORD], 1);
        return 0;
    }
    uint summaryCount = rayPathCapture[LUDUS_RAY_PATH_HEADER_WIDTH_WORD] *
                        rayPathCapture[LUDUS_RAY_PATH_HEADER_HEIGHT_WORD] *
                        rayPathCapture[LUDUS_RAY_PATH_HEADER_SAMPLE_COUNT_WORD] * LUDUS_RAY_PATH_CAPTURE_PASS_COUNT;
    uint base = LUDUS_RAY_PATH_HEADER_WORDS + summaryCount * LUDUS_RAY_PATH_SUMMARY_WORDS +
                record * LUDUS_RAY_PATH_RECORD_WORDS;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_PIXEL_X_WORD] = rayPathPixel.x;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_PIXEL_Y_WORD] = rayPathPixel.y;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_SAMPLE_WORD] = rayPathSample;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_PASS_WORD] = rayPathPass;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_SEQUENCE_WORD] = sequence;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_KIND_WORD] =
        kind | (uint(rayPathCallback) << LUDUS_RAY_PATH_CALLBACK_SHIFT);
    return base;
}
void AppendRayPathEvent(uint kind,
                        float3 originWorld,
                        float3 directionWorld,
                        float minimumDistanceWorld,
                        float maximumDistanceWorld,
                        uint outcome,
                        float hitDistanceWorld,
                        uint triangle)
{
    uint rejected = rayPathRejected;
    rayPathRejected = 0;
    uint base = ReserveRayPathEvent(kind, outcome);
    if (base == 0)
        return;
    bool isHit = outcome == LUDUS_RAY_PATH_OUTCOME_HIT && triangle < Counts.x;
    uint triangleWord = triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_OUTCOME_WORD] = outcome;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_REJECTED_WORD] = rejected;
    for (uint axis = 0; axis < 3; ++axis)
    {
        rayPathCapture[base + LUDUS_RAY_PATH_RECORD_ORIGIN_WORD + axis] = asuint(originWorld[axis]);
        rayPathCapture[base + LUDUS_RAY_PATH_RECORD_DIRECTION_WORD + axis] = asuint(directionWorld[axis]);
    }
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_MIN_DISTANCE_WORD] = asuint(minimumDistanceWorld);
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_MAX_DISTANCE_WORD] = asuint(maximumDistanceWorld);
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_HIT_DISTANCE_WORD] = asuint(hitDistanceWorld);
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_TRIANGLE_WORD] =
        isHit == true ? triangle : LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_INSTANCE_WORD] =
        isHit == true ? asuint(SceneValue(triangleWord + LUDUS_GRAPH_INSTANCE_WORD).w)
                      : LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_PRIMITIVE_WORD] =
        isHit == true ? asuint(SceneValue(triangleWord + 2).w) : LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    uint2 sourceId = isHit == true ? asuint(SceneValue(triangleWord + LUDUS_GRAPH_SOURCE_WORD).zw) : uint2(0);
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_SOURCE_LOW_WORD] = sourceId.x;
    rayPathCapture[base + LUDUS_RAY_PATH_RECORD_SOURCE_HIGH_WORD] = sourceId.y;
}
/// Write the selected invocation's summary: final sequence count, failure and sample radiance.
void EndRayPathCapture(float3 radiance)
{
    if (isRayPathSelected == false)
        return;
    bool hasFailed = hasRayPathFailure == true || any(isfinite(radiance) == false) || any(radiance < 0);
    uint base = LUDUS_RAY_PATH_HEADER_WORDS + rayPathSummary * LUDUS_RAY_PATH_SUMMARY_WORDS;
    rayPathCapture[base + LUDUS_RAY_PATH_SUMMARY_SAMPLE_WORD] = rayPathSample;
    rayPathCapture[base + LUDUS_RAY_PATH_SUMMARY_PASS_WORD] = rayPathPass;
    rayPathCapture[base + LUDUS_RAY_PATH_SUMMARY_EVENT_COUNT_WORD] = rayPathSequence;
    for (uint channel = 0; channel < 3; ++channel)
        rayPathCapture[base + LUDUS_RAY_PATH_SUMMARY_RADIANCE_WORD + channel] = asuint(radiance[channel]);
    rayPathCapture[base + LUDUS_RAY_PATH_SUMMARY_FLAGS_WORD] =
        LUDUS_RAY_PATH_SUMMARY_WRITTEN_FLAG | (hasFailed == true ? LUDUS_RAY_PATH_SUMMARY_FAILED_FLAG : 0u);
    isRayPathSelected = false;
}
#endif
#if defined(LUDUS_NATIVE_METAL_RAY_PIPELINE)
#    include "native_metal_ray.slang"
#elif !defined(LUDUS_SOFTWARE_RAY_TRAVERSAL)
// Visibility consumes only committed status; candidate attributes remain necessary
// for exactly the same masked-coverage test used by closest-hit traversal. Out of line, as TraceNative below.
[noinline] bool
TraceNativeVisibility(float3 originWorld, float3 directionWorld, float nearDistanceWorld, float farDistanceWorld)
{
    RayQuery<RAY_FLAG_NONE> query;
    TraceNativeQuery(originWorld,
                     directionWorld,
                     nearDistanceWorld,
                     farDistanceWorld,
                     true,
                     uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE),
                     query);
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

void TraceNativeQuery(float3 originWorld,
                      float3 directionWorld,
                      float nearDistanceWorld,
                      float farDistanceWorld,
                      bool isVisibility,
                      uint2 excludedTriangles,
                      inout RayQuery<RAY_FLAG_NONE> inoutQuery)
{
    RayDesc ray;
    ray.Origin = originWorld;
    ray.Direction = directionWorld;
    ray.TMin = nearDistanceWorld;
    ray.TMax = farDistanceWorld;
    // Keep closest-hit acceptance on the existing path: automatic opaque closest
    // hits did not meet the native CPU-oracle image tolerance.
    // Visibility needs only hit/miss and can bypass opaque candidates natively.
    uint flags = (Sampling.z & LUDUS_GPU_PREVIEW_OPAQUE_FLAG) != 0 ? RAY_FLAG_FORCE_OPAQUE : RAY_FLAG_FORCE_NON_OPAQUE;
    if (isVisibility == true)
        flags = ((Sampling.z & LUDUS_GPU_PREVIEW_OPAQUE_FLAG) != 0          ? RAY_FLAG_FORCE_OPAQUE
                 : (Sampling.z & LUDUS_GPU_PREVIEW_MIXED_OPACITY_FLAG) != 0 ? RAY_FLAG_NONE
                                                                            : RAY_FLAG_FORCE_NON_OPAQUE) |
                RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
    // Force candidate processing when a packed triangle can be excluded, including opaque geometry.
    const bool hasExclusions = any(excludedTriangles != uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE));
    if (hasExclusions == true)
        flags = RAY_FLAG_FORCE_NON_OPAQUE |
                (isVisibility == true ? RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH : RAY_FLAG_NONE);
    inoutQuery.TraceRayInline(rayScene, flags, LUDUS_GPU_PREVIEW_RAY_MASK, ray);
    while (inoutQuery.Proceed() == true)
    {
        if (inoutQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        uint candidatePrimitive = inoutQuery.CandidatePrimitiveIndex();
        const bool isMixedOpacity = (Sampling.z & LUDUS_GPU_PREVIEW_MIXED_OPACITY_FLAG) != 0;
        const bool isOpaqueGeometry = isMixedOpacity == true && inoutQuery.CandidateGeometryIndex() == 0;
        if (isOpaqueGeometry == true && hasExclusions == false)
        {
            inoutQuery.CommitNonOpaqueTriangleHit();
            continue;
        }
        if (isMixedOpacity == true && isOpaqueGeometry == false)
            candidatePrimitive += asuint(SceneValue(Offsets.y).y);
        const uint triangle = asuint(SceneValue(Offsets.y + candidatePrimitive).x);
        if (any(triangle == excludedTriangles) == true)
            continue;
        if (isOpaqueGeometry == true || (Sampling.z & LUDUS_GPU_PREVIEW_OPAQUE_FLAG) != 0)
        {
            inoutQuery.CommitNonOpaqueTriangleHit();
            continue;
        }
        float2 barycentric = inoutQuery.CandidateTriangleBarycentrics();
        if (asuint(Surface(triangle, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).z) != 0 &&
            Texture(triangle, TexcoordUv(triangle, barycentric)).w * Surface(triangle, 2).w *
                    InterpolateTriangleColor(triangle, barycentric).w <
                Surface(triangle, 1).y)
        {
#    ifdef LUDUS_RAY_PATH_CAPTURE
            rayPathRejected += 1;
#    endif
            continue;
        }
        inoutQuery.CommitNonOpaqueTriangleHit();
    }
}

// Every native query of a kernel runs in TraceNative or TraceNativeVisibility, which stay out of line: the Metal
// translation emits each as a noinline function (isolate_metal_ray_queries in cmake/shaders/compile_graph_stage.py).
// Inlined into a large merged kernel, Metal ray queries corrupted live state in pixels that varied between identical
// runs. The steinberg-physical-optics template's camera paths, with several surface and visibility queries per
// invocation, returned infinite radiance and failure flags without a reason; the same queries out of line are clean.
[noinline] Hit TraceNative(float3 originWorld,
                           float3 directionWorld,
                           float nearDistanceWorld,
                           float farDistanceWorld,
                           bool isVisibility = false,
                           uint2 excludedTriangles = uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE))
{
    Hit hit;
    hit.Triangle = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    hit.DistanceWorld = farDistanceWorld;
    hit.Barycentric = 0;
    RayQuery<RAY_FLAG_NONE> query;
    TraceNativeQuery(originWorld,
                     directionWorld,
                     nearDistanceWorld,
                     farDistanceWorld,
                     isVisibility,
                     excludedTriangles,
                     query);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        uint primitive = query.CommittedPrimitiveIndex();
        if ((Sampling.z & LUDUS_GPU_PREVIEW_MIXED_OPACITY_FLAG) != 0)
        {
            if (query.CommittedGeometryIndex() != 0)
                primitive += asuint(SceneValue(Offsets.y).y);
        }
        hit.Triangle = asuint(SceneValue(Offsets.y + primitive).x);
        hit.DistanceWorld = query.CommittedRayT();
        hit.Barycentric = ClampBarycentricToTriangle(query.CommittedTriangleBarycentrics());
    }
    return hit;
}

#endif
#if defined(LUDUS_GRAPH_TRAVERSAL_STRATEGIES) || defined(LUDUS_SOFTWARE_RAY_TRAVERSAL) ||                              \
    defined(LUDUS_SCENE_RAY_INTERFACE)
#    include "ray_triangle_loop.slang"
#endif
// Scene interface kernels walk the packed BVH for scene query v2 (scene_query.slang) whatever their strategy.
#if defined(LUDUS_GRAPH_COMPUTE_BVH_TRAVERSAL) || defined(LUDUS_SCENE_RAY_INTERFACE)
#    include "ray_bvh_traversal.slang"
// scene_query.slang serves v2 queries only where the packed BVH traversal is compiled in.
#    define LUDUS_SCENE_QUERY_BVH_PROVIDER 1
// Graph passes accept BVH candidates with the same fixed-mip masked coverage as the other strategies.
// On Apple M5 the merged RIS kernel intermittently reports traversal stack overflow
// when the opacity test is inlined. Isolate just this test. Moving the entire walk
// out of line instead makes the Metal compiler fail on guided ReSTIR FG+.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED
bool IsBvhCandidateAccepted(uint triangle, float2 barycentric)
{
    if ((Sampling.z & LUDUS_GPU_PREVIEW_OPAQUE_FLAG) != 0 ||
        asuint(Surface(triangle, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).z) == 0)
        return true;
    bool isAccepted = Texture(triangle, TexcoordUv(triangle, barycentric)).w * Surface(triangle, 2).w *
                          InterpolateTriangleColor(triangle, barycentric).w >=
                      Surface(triangle, 1).y;
#    ifdef LUDUS_RAY_PATH_CAPTURE
    if (isAccepted == false)
        rayPathRejected += 1;
#    endif
    return isAccepted;
}
#endif
#ifdef LUDUS_GRAPH_COMPUTE_BVH_TRAVERSAL
/// Trace the renderer's packed BVH in ordinary compute. A miss retains farDistanceWorld and the
/// invalid-triangle sentinel; a traversal stack overflow reports the failed-triangle sentinel.
Hit TraceComputeBvh(float3 originWorld,
                    float3 directionWorld,
                    float nearDistanceWorld,
                    float farDistanceWorld,
                    bool isVisibility,
                    uint2 excludedTriangles = uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE))
{
    BvhRay ray;
    ray.OriginWorld = originWorld;
    ray.DirectionWorld = directionWorld;
    ray.MinimumDistanceWorld = nearDistanceWorld;
    ray.MaximumDistanceWorld = farDistanceWorld;
    BvhHit traced = TraceBvh(ray, isVisibility, excludedTriangles);
    Hit hit;
    hit.Triangle = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    hit.DistanceWorld = farDistanceWorld;
    hit.Barycentric = 0;
    if (traced.HasExceededStack == true)
        hit.Triangle = LUDUS_GPU_PREVIEW_FAILED_TRIANGLE;
    else if (traced.Triangle != LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)
    {
        hit.Triangle = traced.Triangle;
        hit.DistanceWorld = traced.DistanceWorld;
        hit.Barycentric = traced.Barycentric;
    }
    return hit;
}
#endif
Hit TraceWorld(float3 originWorld,
               float3 directionWorld,
               float nearDistanceWorld,
               float farDistanceWorld,
               bool isVisibility,
               uint2 excludedTriangles)
{
#ifdef LUDUS_GRAPH_CUSTOM_RAY_TRAVERSAL
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_CUSTOM)
    {
        // The authored traversal callback has no triangle-exclusion parameter.
        if (any(excludedTriangles != uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)) == true)
            return TraceTriangleLoop(originWorld,
                                     directionWorld,
                                     nearDistanceWorld,
                                     farDistanceWorld,
                                     isVisibility,
                                     excludedTriangles);
        Hit hit = TraceCustomWorld(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, isVisibility);
        if (hit.Triangle == LUDUS_GPU_PREVIEW_INVALID_TRIANGLE || hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE)
            return hit;
        if (hit.Triangle >= Counts.x || isfinite(hit.DistanceWorld) == false || hit.DistanceWorld < nearDistanceWorld ||
            hit.DistanceWorld >= farDistanceWorld || all(isfinite(hit.Barycentric)) == false ||
            any(hit.Barycentric < 0) || hit.Barycentric.x + hit.Barycentric.y > 1)
        {
            hit.Triangle = LUDUS_GPU_PREVIEW_FAILED_TRIANGLE;
        }
        return hit;
    }
#endif
#ifdef LUDUS_GRAPH_COMPUTE_BVH_TRAVERSAL
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_COMPUTE_BVH)
        return TraceComputeBvh(originWorld,
                               directionWorld,
                               nearDistanceWorld,
                               farDistanceWorld,
                               isVisibility,
                               excludedTriangles);
#endif
#ifdef LUDUS_SOFTWARE_RAY_TRAVERSAL
    return TraceTriangleLoop(originWorld,
                             directionWorld,
                             nearDistanceWorld,
                             farDistanceWorld,
                             isVisibility,
                             excludedTriangles);
#else
#    ifdef LUDUS_GRAPH_TRAVERSAL_STRATEGIES
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_TRIANGLE_LOOP)
        return TraceTriangleLoop(originWorld,
                                 directionWorld,
                                 nearDistanceWorld,
                                 farDistanceWorld,
                                 isVisibility,
                                 excludedTriangles);
#    endif
    return TraceNative(originWorld,
                       directionWorld,
                       nearDistanceWorld,
                       farDistanceWorld,
                       isVisibility,
                       excludedTriangles);
#endif
}
/// Every scene traversal of the kernel; capture variants record the submitted ray and its result.
Hit Trace(float3 originWorld,
          float3 directionWorld,
          float nearDistanceWorld,
          float farDistanceWorld,
          bool isVisibility = false,
          uint2 excludedTriangles = uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE))
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    rayPathRejected = 0;
    Hit hit =
        TraceWorld(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, isVisibility, excludedTriangles);
    bool isValidRay = all(isfinite(originWorld)) == true && all(isfinite(directionWorld)) == true &&
                      isfinite(nearDistanceWorld) == true && isfinite(farDistanceWorld) == true &&
                      nearDistanceWorld >= 0 && farDistanceWorld >= nearDistanceWorld;
    uint outcome = isValidRay == false || hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE
                       ? LUDUS_RAY_PATH_OUTCOME_FAILURE
                   : hit.Triangle == LUDUS_GPU_PREVIEW_INVALID_TRIANGLE ? LUDUS_RAY_PATH_OUTCOME_MISS
                                                                        : LUDUS_RAY_PATH_OUTCOME_HIT;
    AppendRayPathEvent(isVisibility == true ? LUDUS_RAY_PATH_KIND_VISIBILITY : LUDUS_RAY_PATH_KIND_CLOSEST,
                       originWorld,
                       directionWorld,
                       nearDistanceWorld,
                       farDistanceWorld,
                       outcome,
                       hit.DistanceWorld,
                       hit.Triangle);
    return hit;
#else
    return TraceWorld(originWorld,
                      directionWorld,
                      nearDistanceWorld,
                      farDistanceWorld,
                      isVisibility,
                      excludedTriangles);
#endif
}
VisibilityResult
TraceVisibility(float3 originWorld, float3 directionWorld, float nearDistanceWorld, float farDistanceWorld)
{
// Capture requires committed hit identity/distance for visibility event records.
#if defined(LUDUS_RAY_PATH_CAPTURE) || defined(LUDUS_GPU_PREVIEW_VISIBILITY_FULL_HIT) ||                               \
    defined(LUDUS_SOFTWARE_RAY_TRAVERSAL)
    return ResolveVisibility(Trace(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, true));
#else
#    ifdef LUDUS_GRAPH_CUSTOM_RAY_TRAVERSAL
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_CUSTOM)
        return ResolveVisibility(Trace(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, true));
#    endif
#    ifdef LUDUS_GRAPH_COMPUTE_BVH_TRAVERSAL
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_COMPUTE_BVH)
        return ResolveVisibility(
            TraceComputeBvh(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, true));
#    endif
#    ifdef LUDUS_GRAPH_TRAVERSAL_STRATEGIES
    if (GetGraphTraversalStrategy() == LUDUS_GRAPH_TRAVERSAL_TRIANGLE_LOOP)
        return ResolveVisibility(
            TraceTriangleLoop(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld, true));
#    endif
    VisibilityResult result;
    result.HasFailed = false;
    result.IsOccluded = TraceNativeVisibility(originWorld, directionWorld, nearDistanceWorld, farDistanceWorld);
    return result;
#endif
}

bool TryDispatchGraphWork(uint3 dispatchPixel)
{
#if defined(LUDUS_GRAPH_BUFFER_DISPATCH)
    if ((Sampling.z & LUDUS_GPU_PREVIEW_SCENE_WORK_FLAG) != 0)
    {
        uint rowWidth = min(Dimensions.w, LUDUS_GPU_PREVIEW_SCENE_WORK_ROW_WIDTH);
        uint workItem = dispatchPixel.y * rowWidth + dispatchPixel.x;
        if (dispatchPixel.x < rowWidth && workItem < Dimensions.w)
        {
            graphFailureReason = LUDUS_SCENE_FAILURE_INVALID_RADIANCE;
            graphRadianceIsResolved = false;
            if (SurfaceLayout.x == LUDUS_GPU_PREVIEW_SURFACE_WORDS &&
                SurfaceLayout.z == LUDUS_GPU_PREVIEW_KERNEL_VERSION)
            {
                float3 status = EvaluateGraphRay(workItem);
                if (any(isfinite(status) == false) || any(status < 0))
                    LUDUS_COUNT_GRAPH_FAILURE(graphFailureReason);
            }
            else
                LUDUS_COUNT_GRAPH_FAILURE(LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        }
        return true;
    }
#endif

    return false;
}
float3 EvaluatePreviewSample(uint2 positionPixel, uint pixel, uint sampleCount)
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    BeginRayPathCapture(positionPixel.xy, sampleCount);
#endif
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
    graphFailureReason = LUDUS_SCENE_FAILURE_INVALID_RADIANCE;
    graphRadianceIsResolved = false;
    // A package compiled against another scene kernel ABI would decode materials with its stale copy of the
    // evaluator, so the renderer's packed layout must match the one this package was compiled with.
    float3 sample = float3(-1);
    if (SurfaceLayout.x == LUDUS_GPU_PREVIEW_SURFACE_WORDS && SurfaceLayout.z == LUDUS_GPU_PREVIEW_KERNEL_VERSION)
        // Keep one callback invocation: duplicating it for raw/mean output expands large estimators twice.
        sample = EvaluateGraphRay(pixel);
    else
        graphFailureReason = LUDUS_SCENE_FAILURE_INTERFACE_VERSION;
#else
    float3 sample = Integrate(pixel, sampleCount);
#endif
#ifdef LUDUS_RAY_PATH_CAPTURE
    EndRayPathCapture(sample);
#endif

    return sample;
}
uint ReadPreviewCount(float value)
{
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
    return asuint(value);
#else
    return uint(value);
#endif
}
float WritePreviewCount(uint count)
{
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
    return asfloat(count);
#else
    return float(count);
#endif
}
bool HasResolvedGraphRadiance()
{
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
    return graphRadianceIsResolved;
#else
    return false;
#endif
}
void CountPreviewFailure()
{
    LUDUS_COUNT_GRAPH_FAILURE(graphFailureReason);
}
void CountInvalidPreviewRadiance()
{
    LUDUS_COUNT_GRAPH_FAILURE(LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
}
int LudusRendererGpuPreviewWrap0(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
int LudusRendererGpuPreviewWrap1(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
#line 84 "renderer_gpu_preview.lusl"
float4 SceneValue(uint index)
{
    return asfloat(sceneWords[index]);
}
#line 90 "renderer_gpu_preview.lusl"
struct CameraRaySegment
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinDistanceWorld;
#line 96 "renderer_gpu_preview.lusl"
    float MaxDistanceWorld;
#line 98 "renderer_gpu_preview.lusl"
    bool HasFarPlane;
};
#line 108 "renderer_gpu_preview.lusl"
CameraRaySegment MakeCameraRaySegment(float4x4 clipToEye, float3 eyeWorld, bool isOrthographic, float2 positionClip, float nearClipZ)
{
#line 111 "renderer_gpu_preview.lusl"
    float4 nearHomogeneousEye = mul(clipToEye, float4(positionClip, nearClipZ, 1.0f));
    float4 farHomogeneousEye = mul(clipToEye, float4(positionClip, 1.0f - nearClipZ, 1.0f));
    float3 nearPositionEye = nearHomogeneousEye.xyz / nearHomogeneousEye.w;
    float3 originEye = (isOrthographic == true) ? nearPositionEye : float3(0.0f);
    CameraRaySegment ray;
    ray.HasFarPlane = farHomogeneousEye.w != 0.0f;
    float3 farPositionEye = (ray.HasFarPlane == true) ? (farHomogeneousEye.xyz / farHomogeneousEye.w) : float3(0.0f);
    ray.OriginWorld = eyeWorld + originEye;
    ray.DirectionWorld = NormalizeOrZero((ray.HasFarPlane == true) ? (farPositionEye - originEye) : farHomogeneousEye.xyz);
    ray.MinDistanceWorld = (isOrthographic == true) ? 0.0f : dot(nearPositionEye, ray.DirectionWorld);
    ray.MaxDistanceWorld = (ray.HasFarPlane == true) ? dot(farPositionEye - originEye, ray.DirectionWorld) : 0.0f;
    return ray;
}
#line 125 "renderer_gpu_preview.lusl"
float4x4 MakeCameraClipToWorld(float4x4 clipToEye, float3 eyeWorld)
{
    float4x4 clipToWorld = clipToEye;
    clipToWorld[0u] += eyeWorld.x * clipToEye[3u];
    clipToWorld[1u] += eyeWorld.y * clipToEye[3u];
    clipToWorld[2u] += eyeWorld.z * clipToEye[3u];
    return clipToWorld;
}
#line 137 "renderer_gpu_preview.lusl"
RandomAddress PixelRandomAddress(uint pixel, uint sample, uint dimension)
{
    return MakeRandomAddress(uint2(pixel, 0u), sample, dimension);
}
float Random01(uint pixel, uint sample, uint dimension)
{
    return SampleRandomFloat01(Sampling.xy, PixelRandomAddress(pixel, sample, dimension));
}
float3 PositionWorld(uint t, float2 uv)
{
    uint b = t * 16u;
    return ((SceneValue(b).xyz * ((1.0f - uv.x) - uv.y)) + (SceneValue(b + 1u).xyz * uv.x)) + (SceneValue(b + 2u).xyz * uv.y);
}
#line 151 "renderer_gpu_preview.lusl"
float3 ShadingNormalWorld(uint t, float2 uv)
{
    uint b = t * 16u;
    return ((SceneValue(b + 3u).xyz * ((1.0f - uv.x) - uv.y)) + (SceneValue(b + 4u).xyz * uv.x)) + (SceneValue(b + 5u).xyz * uv.y);
}
#line 158 "renderer_gpu_preview.lusl"
float3 OrientedGeometricNormalWorld(uint t, float2 uv)
{
    float3 geometricNormalWorld = SceneValue((t * 16u) + 8u).xyz;
#line 162 "renderer_gpu_preview.lusl"
    return (dot(ShadingNormalWorld(t, uv), geometricNormalWorld) < 0.0f) ? (-geometricNormalWorld) : geometricNormalWorld;
}
float2 TexcoordUv(uint t, float2 uv)
{
    uint b = t * 16u;
    return ((SceneValue(b + 6u).xy * ((1.0f - uv.x) - uv.y)) + (SceneValue(b + 6u).zw * uv.x)) + (SceneValue(b + 7u).xy * uv.y);
}
float4 Surface(uint t, uint field)
{
    uint i = asuint(SceneValue(t * 16u).w);
    return SceneValue((Offsets.w + (i * SurfaceLayout.x)) + field);
}
int Address(int i, int extent, bool isRepeat)
{
    if (isRepeat == false)
    {
#line 177 "renderer_gpu_preview.lusl"
        return clamp(i, 0, LudusRendererGpuPreviewWrap0(extent, 1));
    }
#line 178 "renderer_gpu_preview.lusl"
    int v = i % extent;
    return (v < 0) ? LudusRendererGpuPreviewWrap1(v, extent) : v;
}
float4 Texel(uint t, int x, int y, uint map)
{
    uint4 layout = asuint(Surface(t, (map == 2u) ? 8u : ((map == 1u) ? 7u : 5u)));
    uint2 size = (map == 2u) ? asuint(Surface(t, 8u).zw) : ((map == 1u) ? asuint(Surface(t, 6u).yz) : asuint(Surface(t, 1u).zw));
    uint flags = layout.y;
    x = Address(x, int(size.x), (flags & 2u) != 0u);
    y = Address(y, int(size.y), (flags & 4u) != 0u);
    uint index = (uint(y) * size.x) + uint(x);
    uint word = textureWords[layout.x + (index >> 2u)][index & 3u];
    float4 c = float4(uint4(word & 255u, (word >> 8u) & 255u, (word >> 16u) & 255u, word >> 24u)) / 255.0f;
    if ((flags & 8u) != 0u)
    {
#line 192 "renderer_gpu_preview.lusl"
        c.xyz = float3(DecodeNormalizedSrgb(c.x), DecodeNormalizedSrgb(c.y), DecodeNormalizedSrgb(c.z));
    }
#line 193 "renderer_gpu_preview.lusl"
    return c;
}
#line 204 "renderer_gpu_preview.lusl"
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED
float4 Texture(uint t, float2 uv, uint map)
{
    if (((map == 2u) ? asuint(Surface(t, 8u).z) : asuint(Surface(t, (map == 1u) ? 6u : 4u).w)) == 0u)
    {
#line 208 "renderer_gpu_preview.lusl"
        return float4(1.0f);
    }
#line 209 "renderer_gpu_preview.lusl"
    float4 transform = Surface(t, 3u);
    uv = (uv * transform.xy) + transform.zw;
    uint flags = asuint(Surface(t, (map == 2u) ? 8u : ((map == 1u) ? 7u : 5u)).y);
    uint2 size = (map == 2u) ? asuint(Surface(t, 8u).zw) : ((map == 1u) ? asuint(Surface(t, 6u).yz) : asuint(Surface(t, 1u).zw));
    uv.x = ((flags & 2u) != 0u) ? frac(uv.x) : saturate(uv.x);
    uv.y = ((flags & 4u) != 0u) ? frac(uv.y) : saturate(uv.y);
    float2 p = uv * float2(size);
    if ((flags & 1u) == 0u)
    {
#line 217 "renderer_gpu_preview.lusl"
        return Texel(t, int(floor(p.x)), int(floor(p.y)), map);
    }
#line 218 "renderer_gpu_preview.lusl"
    p -= 0.5f;
    int2 cell = int2(floor(p));
    float2 f = frac(p);
    return lerp(lerp(Texel(t, cell.x, cell.y, map), Texel(t, LudusRendererGpuPreviewWrap1(cell.x, 1), cell.y, map), f.x), lerp(Texel(t, cell.x, LudusRendererGpuPreviewWrap1(cell.y, 1), map), Texel(t, LudusRendererGpuPreviewWrap1(cell.x, 1), LudusRendererGpuPreviewWrap1(cell.y, 1), map), f.x), f.y);
}
#line 226 "renderer_gpu_preview.lusl"
struct HitMaterial
{
    uint Triangle;
#if defined(LUDUS_GPU_PREVIEW_CACHE_HIT)
#line 232 "renderer_gpu_preview.lusl"
    uint SurfaceAddress;
    float2 TexcoordUv;
#else
#line 230 "renderer_gpu_preview.lusl"
    float2 Barycentric;
#endif
};
#line 236 "renderer_gpu_preview.lusl"
HitMaterial LoadHitMaterial(uint triangle, float2 barycentric)
{
    HitMaterial material;
    material.Triangle = triangle;
#if defined(LUDUS_GPU_PREVIEW_CACHE_HIT)
#line 243 "renderer_gpu_preview.lusl"
    uint index = asuint(SceneValue(triangle * 16u).w);
    material.SurfaceAddress = Offsets.w + (index * SurfaceLayout.x);
    material.TexcoordUv = TexcoordUv(triangle, barycentric);
#else
#line 241 "renderer_gpu_preview.lusl"
    material.Barycentric = barycentric;
#endif
#line 247 "renderer_gpu_preview.lusl"
    return material;
}
float4 ReadHitSurface(HitMaterial material, uint field)
{
#if defined(LUDUS_GPU_PREVIEW_CACHE_HIT)
#line 254 "renderer_gpu_preview.lusl"
    return SceneValue(material.SurfaceAddress + field);
#else
#line 252 "renderer_gpu_preview.lusl"
    return Surface(material.Triangle, field);
#endif
}
#line 257 "renderer_gpu_preview.lusl"
float4 SampleHitTexture(HitMaterial material, uint map)
{
#if defined(LUDUS_GPU_PREVIEW_CACHE_HIT)
#line 262 "renderer_gpu_preview.lusl"
    return Texture(material.Triangle, material.TexcoordUv, map);
#else
#line 260 "renderer_gpu_preview.lusl"
    return Texture(material.Triangle, TexcoordUv(material.Triangle, material.Barycentric), map);
#endif
}
#line 266 "renderer_gpu_preview.lusl"
struct Hit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
};
#line 276 "renderer_gpu_preview.lusl"
float2 ClampBarycentricToTriangle(float2 barycentric)
{
    float second = saturate(barycentric.x);
    return float2(second, min(saturate(barycentric.y), 1.0f - second));
}
#line 282 "renderer_gpu_preview.lusl"
struct VisibilityResult
{
    bool HasFailed;
    bool IsOccluded;
};
VisibilityResult ResolveVisibility(Hit hit)
{
    VisibilityResult result;
    result.HasFailed = hit.Triangle == 4294967294u;
    result.IsOccluded = (result.HasFailed == false) && (hit.Triangle != 4294967295u);
    return result;
}
#line 314 "renderer_gpu_preview.lusl"
float3 OffsetPositionByErrorWorld(float3 positionWorld, float3 normalWorld, float3 positionErrorWorld, float3 directionWorld)
{
#line 319 "renderer_gpu_preview.lusl"
    float3 offsetWorld = (normalWorld * dot(abs(normalWorld), positionErrorWorld)) * ((dot(normalWorld, directionWorld) < 0.0f) ? (-1.0f) : 1.0f);
#line 321 "renderer_gpu_preview.lusl"
    float3 offsetPositionWorld = positionWorld + offsetWorld;
    for (uint i = 0u; i < 3u; i++)
    {
#line 323 "renderer_gpu_preview.lusl"
        if (offsetWorld[i] != 0.0f)
        {
            uint b = asuint(offsetPositionWorld[i]);
            if (offsetPositionWorld[i] == 0.0f)
            {
#line 327 "renderer_gpu_preview.lusl"
                b = (offsetWorld[i] > 0.0f) ? 8388608u : 2155872256u;
            }
            else
            {
#line 329 "renderer_gpu_preview.lusl"
                b += ((offsetPositionWorld[i] > 0.0f) == (offsetWorld[i] > 0.0f)) ? 1u : 4294967295u;
            }
#line 330 "renderer_gpu_preview.lusl"
            offsetPositionWorld[i] = asfloat(b);
        }
    }
#line 332 "renderer_gpu_preview.lusl"
    return offsetPositionWorld;
}
float3 OffsetPositionWorld(float3 positionWorld, uint t, float3 directionWorld)
{
    return OffsetPositionByErrorWorld(positionWorld, SceneValue((t * 16u) + 8u).xyz, SceneValue((t * 16u) + 9u).xyz, directionWorld);
}
#line 341 "renderer_gpu_preview.lusl"
float PowerWeight(float a, float b)
{
    if (a <= 0.0f)
    {
#line 344 "renderer_gpu_preview.lusl"
        return 0.0f;
    }
#line 345 "renderer_gpu_preview.lusl"
    if (b <= 0.0f)
    {
#line 346 "renderer_gpu_preview.lusl"
        return 1.0f;
    }
#line 347 "renderer_gpu_preview.lusl"
    float m = max(a, b);
    a /= m;
    b /= m;
    return (a * a) / ((a * a) + (b * b));
}
float AreaPdf(uint t, float3 fromPositionWorld, float3 toPositionWorld, float selection)
{
    if (selection <= 0.0f)
    {
#line 355 "renderer_gpu_preview.lusl"
        return 0.0f;
    }
#line 356 "renderer_gpu_preview.lusl"
    float3 offsetWorld = toPositionWorld - fromPositionWorld;
    float cosine = abs(dot(SceneValue((t * 16u) + 8u).xyz, -NormalizeOrZero(offsetWorld)));
    return (cosine > 0.0f) ? ((selection * dot(offsetWorld, offsetWorld)) / (SceneValue((t * 16u) + 1u).w * cosine)) : 0.0f;
}
#line 364 "renderer_gpu_preview.lusl"
uint EmitterCumulative(uint emitter)
{
    return sceneWords[Offsets.z + emitter].y;
}
uint SelectEmitter(uint value)
{
    uint low = 0u;
    uint high = Counts.z - 1u;
    while (low < high)
    {
        uint middle = low + ((high - low) / 2u);
        if (EmitterCumulative(middle) <= value)
        {
#line 376 "renderer_gpu_preview.lusl"
            low = middle + 1u;
        }
        else
        {
#line 378 "renderer_gpu_preview.lusl"
            high = middle;
        }
    }
#line 380 "renderer_gpu_preview.lusl"
    return low;
}
bool FindEmitter(uint t, out uint outEmitter)
{
    outEmitter = 0u;
    uint low = 0u;
    uint high = Counts.z;
    while (low < high)
    {
        uint middle = low + ((high - low) / 2u);
        if (sceneWords[Offsets.z + middle].x < t)
        {
#line 391 "renderer_gpu_preview.lusl"
            low = middle + 1u;
        }
        else
        {
#line 393 "renderer_gpu_preview.lusl"
            high = middle;
        }
    }
#line 395 "renderer_gpu_preview.lusl"
    if ((low == Counts.z) || (sceneWords[Offsets.z + low].x != t))
    {
#line 396 "renderer_gpu_preview.lusl"
        return false;
    }
#line 397 "renderer_gpu_preview.lusl"
    outEmitter = low;
    return true;
}
#line 401 "renderer_gpu_preview.lusl"
float EmitterProbability(uint emitter)
{
    uint total = (Counts.z == 0u) ? 0u : EmitterCumulative(Counts.z - 1u);
    if ((emitter >= Counts.z) || (total == 0u))
    {
#line 405 "renderer_gpu_preview.lusl"
        return 0.0f;
    }
#line 406 "renderer_gpu_preview.lusl"
    uint previous = (emitter == 0u) ? 0u : EmitterCumulative(emitter - 1u);
    return float(EmitterCumulative(emitter) - previous) / float(total);
}
float EmitterSelection(uint emitter, uint lightCount)
{
    if (lightCount == 0u)
    {
#line 412 "renderer_gpu_preview.lusl"
        return 0.0f;
    }
#line 413 "renderer_gpu_preview.lusl"
    return EmitterProbability(emitter) * (float(Counts.z) / float(lightCount));
}
float HitEmitterSelection(uint t, uint lightCount)
{
    uint emitter;
    return (FindEmitter(t, emitter) == true) ? EmitterSelection(emitter, lightCount) : 0.0f;
}
#line 423 "renderer_gpu_preview.lusl"
struct GgxReflectionTerms
{
    float3 Fresnel;
    float Distribution;
    float Visibility;
    float ViewLambda;
};
GgxReflectionTerms EvaluateGgxReflectionTerms(float3 color, float metallic, MaterialModel model, float3 eta, float3 extinction, float alpha, float3 normalWorld, float3 v, float3 l, float nv, float nl)
{
#line 442 "renderer_gpu_preview.lusl"
    GgxReflectionTerms result;
    float3 halfWorld = NormalizeOrZero(v + l);
    float vh = saturate(dot(v, halfWorld));
    float a2 = alpha * alpha;
    result.Distribution = ComputeGgxNormalDistribution(normalWorld, halfWorld, a2);
    result.ViewLambda = sqrt(((nv * nv) * (1.0f - a2)) + a2);
    float gl = sqrt(((nl * nl) * (1.0f - a2)) + a2);
    result.Visibility = 0.5f / max((nl * result.ViewLambda) + (nv * gl), 1e-6f);
    float3 f0 = (0.04f * (1.0f - metallic)) + (color * metallic);
    float term = 1.0f - vh;
    result.Fresnel = f0 + ((((((1.0f - f0) * term) * term) * term) * term) * term);
    if (HasRoughConductorLobe(model) == true)
    {
#line 454 "renderer_gpu_preview.lusl"
        result.Fresnel = ComputeConductorFresnelRgb(vh, eta, extinction);
    }
#line 455 "renderer_gpu_preview.lusl"
    return result;
}
void EvaluateScattering(float3 color, float metallic, float roughness, MaterialModel model, float3 eta, float3 extinction, float conductorAlpha, uint programOffset, float3 normalWorld, float3 v, float3 l, out float3 outValue, out float outPdf)
{
#line 471 "renderer_gpu_preview.lusl"
    outValue = float3(0.0f);
    outPdf = 0.0f;
    float nv = dot(normalWorld, v);
    float nl = dot(normalWorld, l);
    if ((nv <= 0.0f) || (nl <= 0.0f))
    {
#line 476 "renderer_gpu_preview.lusl"
        return;
    }
#line 477 "renderer_gpu_preview.lusl"
    if (model == MaterialModel::Program)
    {
        MaterialProgramInputs inputs;
        inputs.BaseColor = color;
        inputs.Roughness = roughness;
        inputs.Metallic = metallic;
        float4 evaluated = EvaluateMaterialProgram(programOffset, inputs, normalWorld, v, l);
        outValue = evaluated.xyz;
        outPdf = evaluated.w;
        return;
    }
    if (model == MaterialModel::ProjectBrdf)
    {
        float4 evaluated = EvaluateProjectBrdf(color, roughness, eta, extinction, nv, nl);
        outValue = evaluated.xyz;
        outPdf = evaluated.w;
        return;
    }
    bool isMix = model == MaterialModel::DiffuseConductorMix;
    if ((model == MaterialModel::Diffuse) || ((isMix == true) && (metallic == 0.0f)))
    {
        outValue = color / PI;
        outPdf = nl / PI;
        return;
    }
    GgxReflectionTerms specular = EvaluateGgxReflectionTerms(color, metallic, model, eta, extinction, ComputeMaterialAlpha(model, roughness, conductorAlpha), normalWorld, v, l, nv, nl);
#line 513 "renderer_gpu_preview.lusl"
    float3 fresnel = specular.Fresnel;
    bool isConductor = model == MaterialModel::Conductor;
    float diffuseFraction = (isConductor == true) ? 0.0f : (1.0f - metallic);
    outValue = (fresnel * (specular.Distribution * specular.Visibility)) + ((color * (1.0f - fresnel)) * (diffuseFraction / PI));
    float probability = ComputeMaterialSpecularProbability(model, metallic);
    if (isMix == true)
    {
#line 519 "renderer_gpu_preview.lusl"
        outValue = (fresnel * ((specular.Distribution * specular.Visibility) * probability)) + (color * ((1.0f - probability) / PI));
    }
    outPdf = ((probability * specular.Distribution) / (2.0f * (nv + specular.ViewLambda))) + (((1.0f - probability) * nl) / PI);
}
#line 528 "renderer_gpu_preview.lusl"
void EvaluateScatteringSpecularLobe(float3 color, float metallic, float roughness, MaterialModel model, float3 eta, float3 extinction, float conductorAlpha, float3 normalWorld, float3 v, float3 l, out float3 outValue, out float outPdf)
{
#line 541 "renderer_gpu_preview.lusl"
    outValue = float3(0.0f);
    outPdf = 0.0f;
    float nv = dot(normalWorld, v);
    float nl = dot(normalWorld, l);
    bool isMix = model == MaterialModel::DiffuseConductorMix;
    if ((((((nv <= 0.0f) || (nl <= 0.0f)) || (model == MaterialModel::Diffuse)) || (model == MaterialModel::ProjectBrdf)) || (model == MaterialModel::Program)) || ((isMix == true) && (metallic == 0.0f)))
    {
        return;
    }
#line 549 "renderer_gpu_preview.lusl"
    GgxReflectionTerms specular = EvaluateGgxReflectionTerms(color, metallic, model, eta, extinction, ComputeMaterialAlpha(model, roughness, conductorAlpha), normalWorld, v, l, nv, nl);
#line 560 "renderer_gpu_preview.lusl"
    float weight = (isMix == true) ? ComputeMaterialSpecularProbability(model, metallic) : 1.0f;
    outValue = specular.Fresnel * ((specular.Distribution * specular.Visibility) * weight);
    outPdf = specular.Distribution / (2.0f * (nv + specular.ViewLambda));
}
float3 SampleScatteringBsdf(float3 normalWorld, float3 viewDirectionWorld, float alpha, float probability, float3 u)
{
    if (dot(normalWorld, viewDirectionWorld) <= 0.0f)
    {
#line 567 "renderer_gpu_preview.lusl"
        return float3(0.0f);
    }
#line 568 "renderer_gpu_preview.lusl"
    float3 x = NormalizeOrZero(cross((abs(normalWorld.z) < 0.999f) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f), normalWorld));
    float3 y = cross(normalWorld, x);
    float radius = sqrt(u.y);
    float angle = (2.0f * PI) * u.z;
    float dx = radius * cos(angle);
    float dy = radius * sin(angle);
    float3 local;
    if (u.x >= probability)
    {
#line 576 "renderer_gpu_preview.lusl"
        local = float3(dx, dy, sqrt(max(0.0f, 1.0f - u.y)));
    }
    else
    {
#line 579 "renderer_gpu_preview.lusl"
        float3 lv = float3(dot(viewDirectionWorld, x), dot(viewDirectionWorld, y), dot(viewDirectionWorld, normalWorld));
#line 581 "renderer_gpu_preview.lusl"
        float a = alpha;
        float3 stretch = NormalizeOrZero(float3(a * lv.xy, lv.z));
        float len = dot(stretch.xy, stretch.xy);
        float3 tangent = (len > 0.0f) ? (float3(-stretch.y, stretch.x, 0.0f) / sqrt(len)) : float3(1.0f, 0.0f, 0.0f);
        float3 bitangent = cross(stretch, tangent);
        float blend = 0.5f * (1.0f + stretch.z);
        float wy = ((1.0f - blend) * sqrt(max(0.0f, 1.0f - (dx * dx)))) + (blend * dy);
        float3 hemisphere = ((tangent * dx) + (bitangent * wy)) + (stretch * sqrt(max(0.0f, (1.0f - (dx * dx)) - (wy * wy))));
        float3 hl = NormalizeOrZero(float3(a * hemisphere.xy, max(0.0f, hemisphere.z)));
        float3 h = ((x * hl.x) + (y * hl.y)) + (normalWorld * hl.z);
        return NormalizeOrZero((h * (2.0f * dot(viewDirectionWorld, h))) - viewDirectionWorld);
    }
    return NormalizeOrZero(((x * local.x) + (y * local.y)) + (normalWorld * local.z));
}
#line 596 "renderer_gpu_preview.lusl"
void Evaluate(float3 color, float metallic, float roughness, float3 normalWorld, float3 viewWorld, float3 lightWorld, out float3 outValue, out float outPdf)
{
#line 605 "renderer_gpu_preview.lusl"
    EvaluateScattering(color, metallic, roughness, MaterialModel::MetallicRoughness, float3(1.0f), float3(0.0f), 1.0f, 0u, normalWorld, viewWorld, lightWorld, outValue, outPdf);
}
#line 619 "renderer_gpu_preview.lusl"
float3 SampleBsdf(float3 normalWorld, float3 viewWorld, float roughness, float probability, float3 samples)
{
    return SampleScatteringBsdf(normalWorld, viewWorld, roughness * roughness, probability, samples);
}
#line 624 "renderer_gpu_preview.lusl"
float4 InterpolateTriangle(uint triangle, uint first, float2 barycentric)
{
    return ((SceneValue((triangle * 16u) + first) * ((1.0f - barycentric.x) - barycentric.y)) + (SceneValue(((triangle * 16u) + first) + 1u) * barycentric.x)) + (SceneValue(((triangle * 16u) + first) + 2u) * barycentric.y);
}
#line 632 "renderer_gpu_preview.lusl"
float4 InterpolateTriangleColor(uint triangle, float2 barycentric)
{
    float4 color = InterpolateTriangle(triangle, 13u, barycentric);
    return (IsFiniteBits(color) == true) ? saturate(color) : color;
}
float2 ComputeEnvironmentCoordinates(float3 directionWorld)
{
    float longitude = atan2(directionWorld.z, directionWorld.x) / (2.0f * PI);
    return float2(longitude - floor(longitude), atan2(length(directionWorld.xz), directionWorld.y) / PI);
}
float ComputeEnvironmentSolidAngle(uint row, uint width, uint height)
{
#line 645 "renderer_gpu_preview.lusl"
    return ((((2.0f * PI) / float(width)) * 2.0f) * sin((PI * (float(row) + 0.5f)) / float(height))) * sin(PI / (2.0f * float(height)));
}
float4 EvaluateEnvironmentWorld(float3 directionWorld)
{
    if (SurfaceLayout.w == 0u)
    {
#line 650 "renderer_gpu_preview.lusl"
        return float4(Environment.xyz, 1.0f / (4.0f * PI));
    }
#line 651 "renderer_gpu_preview.lusl"
    uint width = asuint(SceneValue(SurfaceLayout.w - 1u).x);
    uint height = asuint(SceneValue(SurfaceLayout.w - 1u).y);
    uint2 cell = min(uint2(ComputeEnvironmentCoordinates(directionWorld) * float2(uint2(width, height))), uint2(width - 1u, height - 1u));
#line 655 "renderer_gpu_preview.lusl"
    uint pixel = (cell.y * width) + cell.x;
    float4 value = SceneValue(SurfaceLayout.w + pixel);
    float previous = (pixel == 0u) ? 0.0f : SceneValue((SurfaceLayout.w + pixel) - 1u).w;
    value.w = (value.w - previous) / ComputeEnvironmentSolidAngle(cell.y, width, height);
    return value;
}
void SampleEnvironmentWorld(float selector, float latitude, out float3 outDirectionWorld, out float3 outRadiance, out float outPdf)
{
#line 667 "renderer_gpu_preview.lusl"
    if (SurfaceLayout.w == 0u)
    {
        float cosine = 1.0f - (2.0f * selector);
        float radius = sqrt(max(0.0f, 1.0f - (cosine * cosine)));
        outDirectionWorld = float3(radius * cos((2.0f * PI) * latitude), radius * sin((2.0f * PI) * latitude), cosine);
        outRadiance = Environment.xyz;
        outPdf = 1.0f / (4.0f * PI);
        return;
    }
    uint width = asuint(SceneValue(SurfaceLayout.w - 1u).x);
    uint height = asuint(SceneValue(SurfaceLayout.w - 1u).y);
    uint low = 0u;
    uint high = (width * height) - 1u;
    while (low < high)
    {
        uint middle = low + ((high - low) / 2u);
        if (SceneValue(SurfaceLayout.w + middle).w <= selector)
        {
#line 684 "renderer_gpu_preview.lusl"
            low = middle + 1u;
        }
        else
        {
#line 686 "renderer_gpu_preview.lusl"
            high = middle;
        }
    }
#line 688 "renderer_gpu_preview.lusl"
    float4 value = SceneValue(SurfaceLayout.w + low);
    float previous = (low == 0u) ? 0.0f : SceneValue((SurfaceLayout.w + low) - 1u).w;
    float probability = value.w - previous;
    float longitude = (float(low % width) + ((selector - previous) / probability)) * ((2.0f * PI) / float(width));
    float row = float(low / width);
    float cosine = lerp(cos((PI * row) / float(height)), cos((PI * (row + 1.0f)) / float(height)), latitude);
    float radius = sqrt(max(0.0f, 1.0f - (cosine * cosine)));
    outDirectionWorld = float3(radius * cos(longitude), cosine, radius * sin(longitude));
    outRadiance = value.xyz;
    outPdf = probability / ComputeEnvironmentSolidAngle(low / width, width, height);
}
float3 Integrate(uint pixel, uint sample)
{
    if ((SurfaceLayout.x != 12u) || (SurfaceLayout.z != 22u))
    {
#line 702 "renderer_gpu_preview.lusl"
        return float3((-1.0f));
    }
#line 703 "renderer_gpu_preview.lusl"
    float2 jitter = ((Sampling.z & 4u) != 0u) ? float2(0.5f) : float2(Random01(pixel, sample, 0u), Random01(pixel, sample, 1u));
    float2 positionUv = (float2(uint2(pixel % Dimensions.x, pixel / Dimensions.x)) + jitter) / float2(Dimensions.xy);
    float nearClipZ = ((Sampling.z & 1u) != 0u) ? 1.0f : 0.0f;
#line 707 "renderer_gpu_preview.lusl"
    CameraRaySegment camera = MakeCameraRaySegment(ClipToEye, CameraPositionWorld.xyz, CameraPositionWorld.w != 0.0f, float2((positionUv.x * 2.0f) - 1.0f, 1.0f - (positionUv.y * 2.0f)), nearClipZ);
#line 712 "renderer_gpu_preview.lusl"
    float3 originWorld = camera.OriginWorld;
    float3 directionWorld = camera.DirectionWorld;
    float minimum = camera.MinDistanceWorld;
    float maximum = Options.x;
    if (camera.HasFarPlane == true)
    {
#line 717 "renderer_gpu_preview.lusl"
        maximum = camera.MaxDistanceWorld;
    }
    else
    {
#line 720 "renderer_gpu_preview.lusl"
        maximum = 0.0f;
        for (uint corner = 0u; corner < 8u; corner++)
        {
            float3 boundsCornerWorld = float3(((corner & 1u) != 0u) ? BoundsMaximumWorld.x : BoundsMinimumWorld.x, ((corner & 2u) != 0u) ? BoundsMaximumWorld.y : BoundsMinimumWorld.y, ((corner & 4u) != 0u) ? BoundsMaximumWorld.z : BoundsMinimumWorld.z);
#line 726 "renderer_gpu_preview.lusl"
            maximum = max(maximum, length(boundsCornerWorld - originWorld));
        }
        maximum = (maximum * 1.000001f) + 1.0f;
    }
    float3 radiance = float3(0.0f);
    float3 throughput = float3(1.0f);
    float3 previousPositionWorld = float3(0.0f);
    float previousPdf = 0.0f;
    uint lights = (Counts.w + Counts.z) + (((SurfaceLayout.w != 0u) || (HasPositiveComponent(Environment.xyz) == true)) ? 1u : 0u);
    for (uint depth = 0u; depth <= Dimensions.z; depth++)
    {
        Hit hit = Trace(originWorld, directionWorld, minimum, maximum, false, uint2(4294967295u));
        if (hit.Triangle == 4294967294u)
        {
#line 739 "renderer_gpu_preview.lusl"
            return float3((-1.0f));
        }
#line 740 "renderer_gpu_preview.lusl"
        if (hit.Triangle == 4294967295u)
        {
            float4 environment = EvaluateEnvironmentWorld(directionWorld);
            float w = (depth == 0u) ? 1.0f : PowerWeight(previousPdf, (lights > 0u) ? (environment.w / float(lights)) : 0.0f);
            radiance += (throughput * environment.xyz) * w;
            break;
        }
        uint t = hit.Triangle;
        HitMaterial material = LoadHitMaterial(t, hit.Barycentric);
        float3 positionWorld = PositionWorld(t, hit.Barycentric);
        float3 geometricNormalWorld = OrientedGeometricNormalWorld(t, hit.Barycentric);
        float3 viewDirectionWorld = -directionWorld;
        float3 emission = ReadHitSurface(material, 4u).xyz * SampleHitTexture(material, 2u).xyz;
#line 754 "renderer_gpu_preview.lusl"
        if ((asuint(ReadHitSurface(material, 5u).w) == 0u) && (dot(geometricNormalWorld, viewDirectionWorld) <= 0.0f))
        {
            emission = float3(0.0f);
        }
#line 757 "renderer_gpu_preview.lusl"
        radiance += (throughput * emission) * ((depth == 0u) ? 1.0f : PowerWeight(previousPdf, AreaPdf(t, previousPositionWorld, positionWorld, HitEmitterSelection(t, lights))));
#line 765 "renderer_gpu_preview.lusl"
        bool isBackFace = dot(geometricNormalWorld, viewDirectionWorld) < 0.0f;
        float3 scatteringNormalWorld = (isBackFace == true) ? (-geometricNormalWorld) : geometricNormalWorld;
        if ((depth >= Dimensions.z) || (dot(scatteringNormalWorld, viewDirectionWorld) <= 0.0f))
        {
#line 768 "renderer_gpu_preview.lusl"
            break;
        }
        float3 normalWorld = NormalizeOrZero(ShadingNormalWorld(t, hit.Barycentric));
        if (all(normalWorld == float3(0.0f)) == true)
        {
#line 772 "renderer_gpu_preview.lusl"
            normalWorld = geometricNormalWorld;
        }
#line 773 "renderer_gpu_preview.lusl"
        float3 color = saturate(ReadHitSurface(material, 0u).xyz * SampleHitTexture(material, 0u).xyz);
#line 775 "renderer_gpu_preview.lusl"
        if (asuint(ReadHitSurface(material, 7u).z) != 0u)
        {
#line 776 "renderer_gpu_preview.lusl"
            color *= InterpolateTriangleColor(t, hit.Barycentric).xyz;
        }
#line 777 "renderer_gpu_preview.lusl"
        float metallic = ReadHitSurface(material, 0u).w;
        float roughness = ReadHitSurface(material, 1u).x;
        float4 etaAndModel = ReadHitSurface(material, 9u);
        float4 extinctionAndAlpha = ReadHitSurface(material, 10u);
        MaterialModel model = MaterialModel(asuint(etaAndModel.w));
        uint programOffset = asuint(ReadHitSurface(material, 11u).w);
        if (asuint(ReadHitSurface(material, 6u).w) != 0u)
        {
            SurfaceParameters parameters = DecodeSurfaceParameters(SampleHitTexture(material, 1u), metallic, roughness, ReadHitSurface(material, 6u).x);
#line 790 "renderer_gpu_preview.lusl"
            metallic = parameters.Metallic;
            roughness = parameters.Roughness;
            float2 uvScale = ReadHitSurface(material, 3u).xy;
            float4 authoredTangentWorld = InterpolateTriangle(t, 10u, hit.Barycentric);
            if ((asuint(ReadHitSurface(material, 7u).z) != 0u) && (abs(authoredTangentWorld.w) > 0.5f))
            {
#line 797 "renderer_gpu_preview.lusl"
                float3 tangentWorld = NormalizeOrZero(authoredTangentWorld.xyz - (normalWorld * dot(normalWorld, authoredTangentWorld.xyz)));
#line 799 "renderer_gpu_preview.lusl"
                normalWorld = NormalizeOrZero(((tangentWorld * parameters.NormalTangent.x) + ((cross(normalWorld, tangentWorld) * ((authoredTangentWorld.w < 0.0f) ? (-1.0f) : 1.0f)) * parameters.NormalTangent.y)) + (normalWorld * parameters.NormalTangent.z));
            }
            else
            {
#line 805 "renderer_gpu_preview.lusl"
                normalWorld = ApplyNormalWorld(normalWorld, parameters.NormalTangent, SceneValue((t * 16u) + 1u).xyz - SceneValue(t * 16u).xyz, SceneValue((t * 16u) + 2u).xyz - SceneValue(t * 16u).xyz, (SceneValue((t * 16u) + 6u).zw - SceneValue((t * 16u) + 6u).xy) * uvScale, (SceneValue((t * 16u) + 7u).xy - SceneValue((t * 16u) + 6u).xy) * uvScale);
            }
        }
#line 818 "renderer_gpu_preview.lusl"
        if (isBackFace == true)
        {
#line 819 "renderer_gpu_preview.lusl"
            normalWorld = -normalWorld;
        }
#line 820 "renderer_gpu_preview.lusl"
        uint dimension = 2u + (depth * 8u);
        if (lights > 0u)
        {
            uint selected;
            if (TrySampleRandomBounded(Sampling.xy, PixelRandomAddress(pixel, sample, dimension), lights, selected) == false)
            {
                return float3((-1.0f));
            }
#line 827 "renderer_gpu_preview.lusl"
            float3 lightDirectionWorld;
            float3 lightColor = float3(0.0f);
            float3 lightPositionWorld = float3(0.0f);
            float pdf = 0.0f;
            float range = Options.x;
            uint emitter = 4294967295u;
            bool isDelta = false;
            bool hasFiniteEndpoint = false;
            if (selected < Counts.w)
            {
                uint light = SurfaceLayout.y + (selected * 4u);
                float4 colorAndKind = SceneValue(light);
                float4 positionAndRangeWorld = SceneValue(light + 1u);
                float4 directionAndConeWorld = SceneValue(light + 2u);
                lightColor = colorAndKind.xyz;
                lightDirectionWorld = -directionAndConeWorld.xyz;
                pdf = 1.0f / float(lights);
                isDelta = true;
                if (colorAndKind.w != 0.0f)
                {
                    lightPositionWorld = positionAndRangeWorld.xyz;
                    float3 offsetWorld = lightPositionWorld - positionWorld;
                    float distanceSquared = dot(offsetWorld, offsetWorld);
                    if (distanceSquared <= 0.0f)
                    {
#line 851 "renderer_gpu_preview.lusl"
                        return float3((-1.0f));
                    }
#line 852 "renderer_gpu_preview.lusl"
                    range = sqrt(distanceSquared);
                    lightDirectionWorld = offsetWorld / range;
                    hasFiniteEndpoint = true;
                    float ratio = range / positionAndRangeWorld.w;
                    float window = max(1.0f - (((ratio * ratio) * ratio) * ratio), 0.0f);
                    float angular = 1.0f;
                    if (colorAndKind.w == 2.0f)
                    {
                        float cone = saturate((dot(-lightDirectionWorld, directionAndConeWorld.xyz) - directionAndConeWorld.w) / (SceneValue(light + 3u).x - directionAndConeWorld.w));
#line 863 "renderer_gpu_preview.lusl"
                        angular = cone * cone;
                    }
                    if ((colorAndKind.w == 3.0f) || (colorAndKind.w == 4.0f))
                    {
                        float emitterCosine = dot(-lightDirectionWorld, directionAndConeWorld.xyz);
                        angular = (colorAndKind.w == 4.0f) ? abs(emitterCosine) : max(emitterCosine, 0.0f);
                    }
                    lightColor *= (range <= Options.x) ? (((window * window) * angular) / max(distanceSquared, 1e-4f)) : 0.0f;
                }
            }
            else
            {
#line 873 "renderer_gpu_preview.lusl"
                if ((selected - Counts.w) < Counts.z)
                {
                    uint total = EmitterCumulative(Counts.z - 1u);
                    uint value = 0u;
                    if ((total != 0u) && (TrySampleRandomBounded(Sampling.xy, PixelRandomAddress(pixel, sample, dimension + 7u), total, value) == false))
                    {
#line 882 "renderer_gpu_preview.lusl"
                        return float3((-1.0f));
                    }
#line 883 "renderer_gpu_preview.lusl"
                    uint selectedEmitter = (total == 0u) ? 0u : SelectEmitter(value);
                    emitter = asuint(SceneValue(Offsets.z + selectedEmitter).x);
                    float root = sqrt(Random01(pixel, sample, dimension + 1u));
                    float2 uv = float2(root * (1.0f - Random01(pixel, sample, dimension + 2u)), 0.0f);
                    uv.y = root - uv.x;
                    lightPositionWorld = PositionWorld(emitter, uv);
                    float3 offsetWorld = lightPositionWorld - positionWorld;
                    range = length(offsetWorld);
                    lightDirectionWorld = NormalizeOrZero(offsetWorld);
                    pdf = (total == 0u) ? 0.0f : AreaPdf(emitter, positionWorld, lightPositionWorld, EmitterSelection(selectedEmitter, lights));
#line 897 "renderer_gpu_preview.lusl"
                    if ((((asuint(Surface(emitter, 5u).w) != 0u) || (dot(OrientedGeometricNormalWorld(emitter, uv), -lightDirectionWorld) > 0.0f)) && (range <= Options.x)) && ((asuint(Surface(emitter, 5u).z) == 0u) || (((Texture(emitter, TexcoordUv(emitter, uv), 0u).w * Surface(emitter, 2u).w) * InterpolateTriangleColor(emitter, uv).w) >= Surface(emitter, 1u).y)))
                    {
#line 904 "renderer_gpu_preview.lusl"
                        lightColor = Surface(emitter, 4u).xyz * Texture(emitter, TexcoordUv(emitter, uv), 2u).xyz;
                    }
                }
                else
                {
#line 908 "renderer_gpu_preview.lusl"
                    SampleEnvironmentWorld(Random01(pixel, sample, dimension + 1u), Random01(pixel, sample, dimension + 2u), lightDirectionWorld, lightColor, pdf);
#line 913 "renderer_gpu_preview.lusl"
                    pdf /= float(lights);
                }
            }
#line 915 "renderer_gpu_preview.lusl"
            float3 value;
            float bsdfPdf;
            EvaluateScattering(color, metallic, roughness, model, etaAndModel.xyz, extinctionAndAlpha.xyz, extinctionAndAlpha.w, programOffset, normalWorld, viewDirectionWorld, lightDirectionWorld, value, bsdfPdf);
#line 930 "renderer_gpu_preview.lusl"
            if ((((pdf > 0.0f) && (HasPositiveComponent(lightColor) == true)) && (dot(normalWorld, lightDirectionWorld) > 0.0f)) && (dot(scatteringNormalWorld, lightDirectionWorld) > 0.0f))
            {
#line 933 "renderer_gpu_preview.lusl"
                float3 shadowOriginWorld = OffsetPositionWorld(positionWorld, t, lightDirectionWorld);
                float3 shadowDirectionWorld = lightDirectionWorld;
                float distance = range;
                if (emitter != 4294967295u)
                {
                    float3 shadowEndWorld = OffsetPositionWorld(lightPositionWorld, emitter, -lightDirectionWorld);
                    float3 offsetWorld = shadowEndWorld - shadowOriginWorld;
                    distance = length(offsetWorld);
                    shadowDirectionWorld = NormalizeOrZero(offsetWorld);
                    distance = asfloat(asuint(distance) - 1u);
                }
                else
                {
#line 944 "renderer_gpu_preview.lusl"
                    if (hasFiniteEndpoint == true)
                    {
                        float3 offsetWorld = lightPositionWorld - shadowOriginWorld;
                        distance = length(offsetWorld);
                        shadowDirectionWorld = NormalizeOrZero(offsetWorld);
                        distance = asfloat(asuint(distance) - 1u);
                    }
                }
#line 951 "renderer_gpu_preview.lusl"
                VisibilityResult shadow = TraceVisibility(shadowOriginWorld, shadowDirectionWorld, 0.0f, distance);
                if (shadow.HasFailed == true)
                {
#line 953 "renderer_gpu_preview.lusl"
                    return float3((-1.0f));
                }
#line 954 "renderer_gpu_preview.lusl"
                if (shadow.IsOccluded == false)
                {
#line 955 "renderer_gpu_preview.lusl"
                    radiance += ((throughput * value) * lightColor) * ((dot(normalWorld, lightDirectionWorld) * ((isDelta == true) ? 1.0f : PowerWeight(pdf, bsdfPdf))) / pdf);
                }
            }
        }
#line 960 "renderer_gpu_preview.lusl"
        float3 samples = float3(Random01(pixel, sample, dimension + 3u), Random01(pixel, sample, dimension + 4u), Random01(pixel, sample, dimension + 5u));
#line 963 "renderer_gpu_preview.lusl"
        MaterialProgramInputs programInputs;
        programInputs.BaseColor = color;
        programInputs.Roughness = roughness;
        programInputs.Metallic = metallic;
        float3 outgoingDirectionWorld = (model == MaterialModel::Program) ? SampleMaterialProgramDirection(programOffset, programInputs, normalWorld, viewDirectionWorld, samples) : ((model == MaterialModel::ProjectBrdf) ? SampleProjectBrdfDirection(roughness, etaAndModel.xyz, extinctionAndAlpha.xyz, normalWorld, viewDirectionWorld, samples) : SampleScatteringBsdf(normalWorld, viewDirectionWorld, ComputeMaterialAlpha(model, roughness, extinctionAndAlpha.w), ComputeMaterialSpecularProbability(model, metallic), samples));
#line 982 "renderer_gpu_preview.lusl"
        if ((dot(normalWorld, outgoingDirectionWorld) <= 0.0f) || (dot(scatteringNormalWorld, outgoingDirectionWorld) <= 0.0f))
        {
#line 983 "renderer_gpu_preview.lusl"
            break;
        }
#line 984 "renderer_gpu_preview.lusl"
        float3 value;
        float pdf;
        EvaluateScattering(color, metallic, roughness, model, etaAndModel.xyz, extinctionAndAlpha.xyz, extinctionAndAlpha.w, programOffset, normalWorld, viewDirectionWorld, outgoingDirectionWorld, value, pdf);
#line 999 "renderer_gpu_preview.lusl"
        if (pdf <= 0.0f)
        {
#line 1000 "renderer_gpu_preview.lusl"
            break;
        }
#line 1001 "renderer_gpu_preview.lusl"
        throughput *= value * (dot(normalWorld, outgoingDirectionWorld) / pdf);
        if (HasPositiveComponent(throughput) == false)
        {
#line 1003 "renderer_gpu_preview.lusl"
            break;
        }
#line 1004 "renderer_gpu_preview.lusl"
        if ((depth + 1u) >= Dimensions.w)
        {
            float keep = clamp(max(throughput.x, max(throughput.y, throughput.z)), 0.05f, 0.95f);
#line 1008 "renderer_gpu_preview.lusl"
            uint rouletteDimension = (dimension + 8u) + 6u;
#line 1010 "renderer_gpu_preview.lusl"
            if (Random01(pixel, sample, rouletteDimension) >= keep)
            {
#line 1011 "renderer_gpu_preview.lusl"
                break;
            }
#line 1012 "renderer_gpu_preview.lusl"
            throughput /= keep;
        }
        previousPdf = pdf;
        previousPositionWorld = positionWorld;
        originWorld = OffsetPositionWorld(positionWorld, t, outgoingDirectionWorld);
        directionWorld = outgoingDirectionWorld;
        minimum = 0.0f;
        maximum = Options.x;
    }
    return radiance;
}
#line 1027 "renderer_gpu_preview.lusl"
#ifndef LUDUS_RENDER_GRAPH_RAY_PIPELINE
[numthreads(LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_WIDTH, LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_HEIGHT, 1)]
#endif
void ComputeMain(uint3 dispatchPixel : SV_DispatchThreadID)
{
#line 1030 "renderer_gpu_preview.lusl"
    if (TryDispatchGraphWork(dispatchPixel) == true)
    {
#line 1031 "renderer_gpu_preview.lusl"
        return;
    }
#line 1032 "renderer_gpu_preview.lusl"
    uint3 positionPixel = uint3(dispatchPixel.xy + Tile.xy, dispatchPixel.z);
    if ((positionPixel.x >= Tile.z) || (positionPixel.y >= Tile.w))
    {
#line 1034 "renderer_gpu_preview.lusl"
        return;
    }
#line 1035 "renderer_gpu_preview.lusl"
    uint pixel = (positionPixel.y * Dimensions.x) + positionPixel.x;
    float4 sum = accumulation[pixel * 2u];
    float4 compensation = accumulation[(pixel * 2u) + 1u];
    float historyTag = float((Sampling.z >> 12u) * 2u);
    if ((compensation.w != historyTag) && (compensation.w != (historyTag + 1.0f)))
    {
        sum = float4(0.0f);
        accumulation[pixel * 2u] = float4(0.0f);
        compensation = float4(0.0f, 0.0f, 0.0f, historyTag);
    }
    uint sampleCount = ReadPreviewCount(sum.w);
#line 1047 "renderer_gpu_preview.lusl"
    bool hasAccumulation = Sampling.w != 0u;
    bool shouldSample = (hasAccumulation == false) || ((sampleCount < Sampling.w) && (compensation.w == historyTag));
    if (shouldSample == true)
    {
        float3 sample = EvaluatePreviewSample(positionPixel.xy, pixel, sampleCount);
        bool isInvalid = (IsFiniteBits(sample) == false) || (any(sample < float3(0.0f)) == true);
        if (hasAccumulation == false)
        {
            sum.xyz = sample;
            sampleCount += 1u;
#line 1058 "renderer_gpu_preview.lusl"
            if ((isInvalid == true) && (compensation.w == historyTag))
            {
#line 1059 "renderer_gpu_preview.lusl"
                CountPreviewFailure();
            }
#line 1060 "renderer_gpu_preview.lusl"
            compensation.w = (isInvalid == true) ? (historyTag + 1.0f) : historyTag;
        }
        else
        {
#line 1062 "renderer_gpu_preview.lusl"
            if (isInvalid == true)
            {
#line 1065 "renderer_gpu_preview.lusl"
                CountPreviewFailure();
                compensation.w = historyTag + 1.0f;
            }
            else
            {
                if (HasResolvedGraphRadiance() == true)
                {
#line 1074 "renderer_gpu_preview.lusl"
                    float3 next = sample * float(sampleCount + 1u);
                    if (IsFiniteBits(next) == false)
                    {
                        CountInvalidPreviewRadiance();
                        compensation.w = historyTag + 1.0f;
                    }
                    else
                    {
                        sum.xyz = next;
                        compensation.xyz = float3(0.0f);
                        sampleCount += 1u;
                    }
                }
                else
                {
                    float3 adjusted = sample - compensation.xyz;
                    float3 next = sum.xyz + adjusted;
                    compensation.xyz = (next - sum.xyz) - adjusted;
                    if ((IsFiniteBits(next) == false) || (IsFiniteBits(compensation.xyz) == false))
                    {
                        CountInvalidPreviewRadiance();
                        compensation.w = historyTag + 1.0f;
                    }
                    else
                    {
                        sum.xyz = next;
                        sampleCount += 1u;
                    }
                }
            }
        }
#line 1104 "renderer_gpu_preview.lusl"
        sum.w = WritePreviewCount(sampleCount);
        accumulation[pixel * 2u] = sum;
        accumulation[(pixel * 2u) + 1u] = compensation;
    }
    float3 mean = ((hasAccumulation == true) && (sampleCount > 0u)) ? (sum.xyz / float(sampleCount)) : sum.xyz;
#line 1111 "renderer_gpu_preview.lusl"
    if ((Sampling.z & 16u) != 0u)
    {
        colors[pixel] = float4((compensation.w != historyTag) ? float3(1.0f, 0.0f, 1.0f) : mean, (compensation.w != historyTag) ? (-1.0f) : float(pixel));
#line 1115 "renderer_gpu_preview.lusl"
        return;
    }
    uint TONE_MAPPING_CHANNEL_COUNT = 3u;
    float SRGB_LINEAR_THRESHOLD = 0.0031308f;
    float SRGB_POWER_SCALE = 1.055f;
    float SRGB_GAMMA = 2.4f;
    float SRGB_POWER_OFFSET = 0.055f;
    float SRGB_LINEAR_SCALE = 12.92f;
    float3 displayColor = mean;
    if ((Options.y > 0.0f) && ((Sampling.z & 64u) != 0u))
    {
        displayColor = MapSceneToDisplay(mean, Options.y, DISPLAY_CURVE_PBR_NEUTRAL);
    }
    else
    {
#line 1128 "renderer_gpu_preview.lusl"
        if (Options.y > 0.0f)
        {
            float3 linear = mean * Options.y;
            for (uint channel = 0u; channel < TONE_MAPPING_CHANNEL_COUNT; channel++)
            {
#line 1135 "renderer_gpu_preview.lusl"
                linear[channel] = (IsFiniteBits(linear[channel]) == true) ? (linear[channel] / (1.0f + linear[channel])) : 1.0f;
            }
            float3 encoded = select(linear > float3(SRGB_LINEAR_THRESHOLD), (SRGB_POWER_SCALE * pow(linear, 1.0f / SRGB_GAMMA)) - SRGB_POWER_OFFSET, linear * SRGB_LINEAR_SCALE);
#line 1140 "renderer_gpu_preview.lusl"
            displayColor = encoded;
        }
    }
#line 1142 "renderer_gpu_preview.lusl"
    colors[pixel] = float4((compensation.w != historyTag) ? float3(1.0f, 0.0f, 1.0f) : saturate(displayColor), float(pixel));
}
#line 1145 "renderer_gpu_preview.lusl"
float4 Texture(uint t, float2 uv)
{
    return Texture(t, uv, 0u);
}
#line 1150 "renderer_gpu_preview.lusl"
float4 SampleHitTexture(HitMaterial material)
{
    return SampleHitTexture(material, 0u);
}
// clang-format on
