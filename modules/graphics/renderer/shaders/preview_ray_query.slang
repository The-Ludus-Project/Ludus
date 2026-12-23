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
