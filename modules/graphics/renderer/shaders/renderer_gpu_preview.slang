#include "display_tone_mapping.slang"
#include "material_scattering.slang"
#include "math.slang"
#include "raster_bindings.slang"
#include "renderer_gpu_preview_layout.h"
#include "renderer_surface_functions.slang"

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
float4 SceneValue(uint index)
{
    return asfloat(sceneWords[index]);
}
#include "material_program.slang"
/// A camera ray built about the eye, its world origin added last.
struct CameraRaySegment
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinDistanceWorld;
    /// Distance to the far plane; zero when HasFarPlane is false.
    float MaxDistanceWorld;
    /// False when the far point is at infinity: an infinite far plane.
    bool HasFarPlane;
};
/// The camera ray through clip position positionClip. clipToEye maps clip to eye-relative world: world axes with
/// the origin at eyeWorld. A world-space inverse of a camera far from the origin with a centimetre near plane carries
/// eye * w terms that cost float32 directions a sizeable fraction of a pixel (issue #1761); the eye-relative points
/// keep them. A pinhole ray starts at the eye and points at its far-plane point: the float32 projection's centre lies
/// micrometres from the eye, which would turn the direction to a centimetre-near point by up to a pixel, while the far
/// point's cancelling w only scales its offset; an infinite far plane gives the direction itself. An orthographic ray
/// starts on the near plane. nearClipZ is the near plane's clip depth: 0, or 1 under reverse Z. The RT1 CPU oracle's
/// CameraRay (reference_scene.cpp) builds the same ray.
CameraRaySegment
MakeCameraRaySegment(float4x4 clipToEye, float3 eyeWorld, bool isOrthographic, float2 positionClip, float nearClipZ)
{
    float4 nearHomogeneousEye = mul(clipToEye, float4(positionClip, nearClipZ, 1));
    float4 farHomogeneousEye = mul(clipToEye, float4(positionClip, 1 - nearClipZ, 1));
    float3 nearPositionEye = nearHomogeneousEye.xyz / nearHomogeneousEye.w;
    float3 originEye = isOrthographic == true ? nearPositionEye : float3(0);
    CameraRaySegment ray;
    ray.HasFarPlane = farHomogeneousEye.w != 0;
    float3 farPositionEye = ray.HasFarPlane == true ? farHomogeneousEye.xyz / farHomogeneousEye.w : float3(0);
    ray.OriginWorld = eyeWorld + originEye;
    ray.DirectionWorld = NormalizeOrZero(ray.HasFarPlane == true ? farPositionEye - originEye : farHomogeneousEye.xyz);
    ray.MinDistanceWorld = isOrthographic == true ? 0 : dot(nearPositionEye, ray.DirectionWorld);
    ray.MaxDistanceWorld = ray.HasFarPlane == true ? dot(farPositionEye - originEye, ray.DirectionWorld) : 0;
    return ray;
}
/// The world-space clip-to-world matrix of clipToEye and eyeWorld: the eye added to the position rows.
float4x4 MakeCameraClipToWorld(float4x4 clipToEye, float3 eyeWorld)
{
    float4x4 clipToWorld = clipToEye;
    clipToWorld[0] += eyeWorld.x * clipToEye[3];
    clipToWorld[1] += eyeWorld.y * clipToEye[3];
    clipToWorld[2] += eyeWorld.z * clipToEye[3];
    return clipToWorld;
}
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
// Mirrors the CPU reference path's addresses: Scope is the 32-bit pixel index,
// Event is the sample and dimensions follow LUDUS_PATH_RANDOM_* in
// renderer_gpu_preview_layout.h. Host admission bounds depth, so every
// dimension stays inside addressed-random layout v1.
RandomAddress PixelRandomAddress(uint pixel, uint sample, uint dimension)
{
    return MakeRandomAddress(uint2(pixel, 0), sample, dimension);
}
float Random01(uint pixel, uint sample, uint dimension)
{
    return SampleRandomFloat01(Sampling.xy, PixelRandomAddress(pixel, sample, dimension));
}
float3 PositionWorld(uint t, float2 uv)
{
    uint b = t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    return SceneValue(b).xyz * (1 - uv.x - uv.y) + SceneValue(b + 1).xyz * uv.x + SceneValue(b + 2).xyz * uv.y;
}
// Unnormalized shading normal at barycentric uv.
float3 ShadingNormalWorld(uint t, float2 uv)
{
    uint b = t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    return SceneValue(b + 3).xyz * (1 - uv.x - uv.y) + SceneValue(b + 4).xyz * uv.x + SceneValue(b + 5).xyz * uv.y;
}
// OrientReferenceGeometricNormal: pbrt-v4's FaceForward of the geometric normal into the hemisphere of the
// interpolated shading normal (Pharr, Jakob and Humphreys, PBR 4th edition, section 6.5.3).
float3 OrientedGeometricNormalWorld(uint t, float2 uv)
{
    float3 geometricNormalWorld =
        SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + LUDUS_GPU_PREVIEW_GEOMETRIC_NORMAL_WORD).xyz;
    return dot(ShadingNormalWorld(t, uv), geometricNormalWorld) < 0 ? -geometricNormalWorld : geometricNormalWorld;
}
float2 TexcoordUv(uint t, float2 uv)
{
    uint b = t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    return SceneValue(b + 6).xy * (1 - uv.x - uv.y) + SceneValue(b + 6).zw * uv.x + SceneValue(b + 7).xy * uv.y;
}
float4 Surface(uint t, uint field)
{
    uint i = asuint(SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).w);
    return SceneValue(Offsets.w + i * SurfaceLayout.x + field);
}
int Address(int i, int extent, bool repeat)
{
    if (!repeat)
        return clamp(i, 0, extent - 1);
    int v = i % extent;
    return v < 0 ? v + extent : v;
}
float4 Texel(uint t, int x, int y, uint map)
{
    uint4 layout = asuint(Surface(t, map == 2 ? 8 : map == 1 ? 7 : 5));
    uint2 size = map == 2 ? asuint(Surface(t, 8).zw) : map == 1 ? asuint(Surface(t, 6).yz) : asuint(Surface(t, 1).zw);
    uint flags = layout.y;
    x = Address(x, int(size.x), (flags & 2) != 0);
    y = Address(y, int(size.y), (flags & 4) != 0);
    uint index = uint(y) * size.x + uint(x);
    uint word = textureWords[layout.x + (index >> 2)][index & 3];
    float4 c = float4(word & 255, (word >> 8) & 255, (word >> 16) & 255, word >> 24) / 255.0;
    if ((flags & 8) != 0)
        c.xyz = float3(DecodeNormalizedSrgb(c.x), DecodeNormalizedSrgb(c.y), DecodeNormalizedSrgb(c.z));
    return c;
}
// Thanks to the Slang authors, core module noinline attribute reference:
// https://docs.shader-slang.org/en/latest/external/core-module-reference/attributes/noinline.html
// Keep the four-texel bilinear filter out of line in SPIR-V. Slang's default
// optimizer otherwise copies it into every material, emission and alpha-test
// site, which made translated ray-graph Metal sources exceed the 2 MiB stage
// artifact limit. SPIRV-Cross still marks the MSL function always_inline, and
// Slang emits no inlining hint for Metal, WGSL or GLSL source; Vulkan drivers
// make their own inlining decision when compiling the SPIR-V. DXIL keeps it inline:
// DXC's SM 6.0 validator rejects the vector values left at an out-of-line call.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED
float4 Texture(uint t, float2 uv, uint map = 0)
{
    if ((map == 2 ? asuint(Surface(t, 8).z) : asuint(Surface(t, map == 1 ? 6 : 4).w)) == 0)
        return float4(1);
    float4 transform = Surface(t, 3);
    uv = uv * transform.xy + transform.zw;
    uint flags = asuint(Surface(t, map == 2 ? 8 : map == 1 ? 7 : 5).y);
    uint2 size = map == 2 ? asuint(Surface(t, 8).zw) : map == 1 ? asuint(Surface(t, 6).yz) : asuint(Surface(t, 1).zw);
    uv.x = (flags & 2) != 0 ? frac(uv.x) : saturate(uv.x);
    uv.y = (flags & 4) != 0 ? frac(uv.y) : saturate(uv.y);
    float2 p = uv * float2(size);
    if ((flags & 1) == 0)
        return Texel(t, int(floor(p.x)), int(floor(p.y)), map);
    p -= .5;
    int2 cell = int2(floor(p));
    float2 f = frac(p);
    return lerp(lerp(Texel(t, cell.x, cell.y, map), Texel(t, cell.x + 1, cell.y, map), f.x),
                lerp(Texel(t, cell.x, cell.y + 1, map), Texel(t, cell.x + 1, cell.y + 1, map), f.x),
                f.y);
}

struct HitMaterial
{
    uint Triangle;
#ifndef LUDUS_GPU_PREVIEW_CACHE_HIT
    float2 Barycentric;
#else
    uint SurfaceAddress;
    float2 TexcoordUv;
#endif
};
HitMaterial LoadHitMaterial(uint triangle, float2 barycentric)
{
    HitMaterial material;
    material.Triangle = triangle;
#ifndef LUDUS_GPU_PREVIEW_CACHE_HIT
    material.Barycentric = barycentric;
#else
    uint index = asuint(SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).w);
    material.SurfaceAddress = Offsets.w + index * SurfaceLayout.x;
    material.TexcoordUv = TexcoordUv(triangle, barycentric);
#endif
    return material;
}
float4 ReadHitSurface(in HitMaterial material, uint field)
{
#ifndef LUDUS_GPU_PREVIEW_CACHE_HIT
    return Surface(material.Triangle, field);
#else
    return SceneValue(material.SurfaceAddress + field);
#endif
}
float4 SampleHitTexture(in HitMaterial material, uint map = 0)
{
#ifndef LUDUS_GPU_PREVIEW_CACHE_HIT
    return Texture(material.Triangle, TexcoordUv(material.Triangle, material.Barycentric), map);
#else
    return Texture(material.Triangle, material.TexcoordUv, map);
#endif
}

struct Hit
{
    uint Triangle;
    float DistanceWorld;
    float2 Barycentric;
};
/// Clamp a native intersector's barycentrics to the closed triangle, which GetSurfaceHit requires of a recorded hit.
/// The hardware reports the two coordinates as separately rounded values, so a hit near the edge opposite corner 0 can
/// sum just above one (Metal, on a wall's top edge in the Veach and Guibas template). As in IntersectBvhTriangle,
/// 1 - second is exact or within half an ulp, so the float32 sum rounds to at most one; the change is within rounding.
float2 ClampBarycentricToTriangle(float2 barycentric)
{
    float second = saturate(barycentric.x);
    return float2(second, min(saturate(barycentric.y), 1 - second));
}
#ifdef LUDUS_GRAPH_CUSTOM_RAY_TRAVERSAL
// Generated per-pass dispatch to the authored compute query source. The source
// shares the packed World hit contract with the engine's triangle-loop strategy.
Hit TraceCustomWorld(float3 originWorld,
                     float3 directionWorld,
                     float nearDistanceWorld,
                     float farDistanceWorld,
                     bool isVisibility);
#endif
// Legacy authored shaders retain their existing metallic/roughness helper signatures.
void Evaluate(float3 color,
              float metallic,
              float roughness,
              float3 normalWorld,
              float3 viewWorld,
              float3 lightWorld,
              out float3 outValue,
              out float outPdf)
{
    EvaluateScattering(color,
                       metallic,
                       roughness,
                       MaterialModel::MetallicRoughness,
                       float3(1),
                       float3(0),
                       1,
                       0,
                       normalWorld,
                       viewWorld,
                       lightWorld,
                       outValue,
                       outPdf);
}
float3 SampleBsdf(float3 normalWorld, float3 viewWorld, float roughness, float probability, float3 samples)
{
    return SampleScatteringBsdf(normalWorld, viewWorld, roughness * roughness, probability, samples);
}
float4 InterpolateTriangle(uint triangle, uint first, in float2 barycentric);
float4 InterpolateTriangleColor(uint triangle, in float2 barycentric);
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
// Three outcomes preserve the existing software traversal failure contract.
struct VisibilityResult
{
    bool HasFailed;
    bool IsOccluded;
};
VisibilityResult ResolveVisibility(in Hit hit)
{
    VisibilityResult result;
    result.HasFailed = hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE;
    result.IsOccluded = result.HasFailed == false && hit.Triangle != LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
    return result;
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
// Thanks to Dirk Gerrit van Antwerpen, "Solving Self-Intersection Artifacts in
// DirectX Raytracing", NVIDIA Technical Blog (2023), "Error bounds":
// https://developer.nvidia.com/blog/solving-self-intersection-artifacts-in-directx-raytracing/
// Use the reference scene's conservative world-space error allowance, then the
// representable-neighbor offset convention from FoundationMath, not RTX bounds.
/// Move positionWorld off its surface toward the side of directionWorld by the projection of the conservative
/// per-axis positionErrorWorld on the unit normal, then one ulp further, so a ray that leaves cannot hit the surface.
float3 OffsetPositionByErrorWorld(float3 positionWorld,
                                  float3 normalWorld,
                                  float3 positionErrorWorld,
                                  float3 directionWorld)
{
    float3 offsetWorld =
        normalWorld * dot(abs(normalWorld), positionErrorWorld) * (dot(normalWorld, directionWorld) < 0 ? -1 : 1);
    float3 offsetPositionWorld = positionWorld + offsetWorld;
    for (uint i = 0; i < 3; ++i)
        if (offsetWorld[i] != 0)
        {
            uint b = asuint(offsetPositionWorld[i]);
            if (offsetPositionWorld[i] == 0)
                b = offsetWorld[i] > 0 ? 0x00800000 : 0x80800000;
            else
                b += (offsetPositionWorld[i] > 0) == (offsetWorld[i] > 0) ? 1u : 0xffffffffu;
            offsetPositionWorld[i] = asfloat(b);
        }
    return offsetPositionWorld;
}
float3 OffsetPositionWorld(float3 positionWorld, uint t, float3 directionWorld)
{
    return OffsetPositionByErrorWorld(positionWorld,
                                      SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 8).xyz,
                                      SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 9).xyz,
                                      directionWorld);
}
float PowerWeight(float a, float b)
{
    if (a <= 0)
        return 0;
    if (b <= 0)
        return 1;
    float m = max(a, b);
    a /= m;
    b /= m;
    return a * a / (a * a + b * b);
}
float AreaPdf(uint t, float3 fromPositionWorld, float3 toPositionWorld, float selection)
{
    if (selection <= 0)
        return 0;
    float3 offsetWorld = toPositionWorld - fromPositionWorld;
    float cosine = abs(dot(SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 8).xyz, -NormalizeOrZero(offsetWorld)));
    return cosine > 0 ? selection * dot(offsetWorld, offsetWorld) /
                            (SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 1).w * cosine)
                      : 0;
}
// Emitter words: ascending triangle index in X, inclusive integer power CDF in Y.
// Matches the CPU reference's SelectReferenceEmitter/FindReferenceEmitter/ComputeEmitterSelection.
uint EmitterCumulative(uint emitter)
{
    return sceneWords[Offsets.z + emitter].y;
}
uint SelectEmitter(uint value)
{
    uint low = 0;
    uint high = Counts.z - 1;
    while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (EmitterCumulative(middle) <= value)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}
bool FindEmitter(uint t, out uint outEmitter)
{
    outEmitter = 0;
    uint low = 0;
    uint high = Counts.z;
    while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (sceneWords[Offsets.z + middle].x < t)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == Counts.z || sceneWords[Offsets.z + low].x != t)
        return false;
    outEmitter = low;
    return true;
}
// GetReferenceEmitterProbability: the power CDF's probability of emitter, zero for an empty total.
float EmitterProbability(uint emitter)
{
    uint total = Counts.z == 0 ? 0 : EmitterCumulative(Counts.z - 1);
    if (emitter >= Counts.z || total == 0)
        return 0;
    uint previous = emitter == 0 ? 0 : EmitterCumulative(emitter - 1);
    return float(EmitterCumulative(emitter) - previous) / float(total);
}
float EmitterSelection(uint emitter, uint lightCount)
{
    if (lightCount == 0)
        return 0;
    return EmitterProbability(emitter) * (float(Counts.z) / float(lightCount));
}
float HitEmitterSelection(uint t, uint lightCount)
{
    uint emitter;
    return FindEmitter(t, emitter) == true ? EmitterSelection(emitter, lightCount) : 0;
}
/// GGX terms of the shared specular reflection lobe for unit view and light directions above the shading hemisphere,
/// whose cosines are nv and nl: Fresnel (Schlick, or complex-IOR for the conductor lobes), Filament's distribution and
/// the height-correlated Smith visibility, with ViewLambda the view term of the visible-normal density.
struct GgxReflectionTerms
{
    float3 Fresnel;
    float Distribution;
    float Visibility;
    float ViewLambda;
};
GgxReflectionTerms EvaluateGgxReflectionTerms(float3 color,
                                              float metallic,
                                              MaterialModel model,
                                              float3 eta,
                                              float3 extinction,
                                              float alpha,
                                              float3 normalWorld,
                                              float3 v,
                                              float3 l,
                                              float nv,
                                              float nl)
{
    GgxReflectionTerms result;
    float3 halfWorld = NormalizeOrZero(v + l);
    float vh = saturate(dot(v, halfWorld));
    float a2 = alpha * alpha;
    result.Distribution = ComputeGgxNormalDistribution(normalWorld, halfWorld, a2);
    result.ViewLambda = sqrt(nv * nv * (1 - a2) + a2);
    float gl = sqrt(nl * nl * (1 - a2) + a2);
    result.Visibility = .5 / max(nl * result.ViewLambda + nv * gl, 1e-6);
    float3 f0 = .04 * (1 - metallic) + color * metallic;
    float term = 1 - vh;
    result.Fresnel = f0 + (1 - f0) * term * term * term * term * term;
    if (HasRoughConductorLobe(model) == true)
        result.Fresnel = ComputeConductorFresnelRgb(vh, eta, extinction);
    return result;
}
void EvaluateScattering(float3 color,
                        float metallic,
                        float roughness,
                        MaterialModel model,
                        float3 eta,
                        float3 extinction,
                        float conductorAlpha,
                        uint programOffset,
                        float3 normalWorld,
                        float3 v,
                        float3 l,
                        out float3 outValue,
                        out float outPdf)
{
    outValue = 0;
    outPdf = 0;
    float nv = dot(normalWorld, v);
    float nl = dot(normalWorld, l);
    if (nv <= 0 || nl <= 0)
        return;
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
    if (model == MaterialModel::Diffuse || (isMix == true && metallic == 0))
    {
        outValue = color / PI;
        outPdf = nl / PI;
        return;
    }
    GgxReflectionTerms specular = EvaluateGgxReflectionTerms(color,
                                                             metallic,
                                                             model,
                                                             eta,
                                                             extinction,
                                                             ComputeMaterialAlpha(model, roughness, conductorAlpha),
                                                             normalWorld,
                                                             v,
                                                             l,
                                                             nv,
                                                             nl);
    float3 fresnel = specular.Fresnel;
    bool isConductor = model == MaterialModel::Conductor;
    float diffuseFraction = isConductor == true ? 0 : 1 - metallic;
    outValue = fresnel * (specular.Distribution * specular.Visibility) + color * (1 - fresnel) * (diffuseFraction / PI);
    float probability = ComputeMaterialSpecularProbability(model, metallic);
    if (isMix == true)
        outValue =
            fresnel * (specular.Distribution * specular.Visibility * probability) + color * ((1 - probability) / PI);
    outPdf = probability * specular.Distribution / (2 * (nv + specular.ViewLambda)) + (1 - probability) * nl / PI;
}
/// The GGX specular lobe of EvaluateScattering alone: its value without the lobe's mixture weight, which is one
/// except for DiffuseConductorMix, times that weight, and the visible-normal reflection density SampleScatteringBsdf
/// proposes with probability one. Zero for directions outside the shading hemisphere and for models without the lobe
/// (Diffuse, a DiffuseConductorMix of conductor weight zero, ProjectBrdf and Program). The remaining lobe of
/// EvaluateScattering is diffuse. For MetallicRoughness that remainder still depends on the specular Fresnel term.
void EvaluateScatteringSpecularLobe(float3 color,
                                    float metallic,
                                    float roughness,
                                    MaterialModel model,
                                    float3 eta,
                                    float3 extinction,
                                    float conductorAlpha,
                                    float3 normalWorld,
                                    float3 v,
                                    float3 l,
                                    out float3 outValue,
                                    out float outPdf)
{
    outValue = 0;
    outPdf = 0;
    float nv = dot(normalWorld, v);
    float nl = dot(normalWorld, l);
    bool isMix = model == MaterialModel::DiffuseConductorMix;
    if (nv <= 0 || nl <= 0 || model == MaterialModel::Diffuse || model == MaterialModel::ProjectBrdf ||
        model == MaterialModel::Program || (isMix == true && metallic == 0))
        return;
    GgxReflectionTerms specular = EvaluateGgxReflectionTerms(color,
                                                             metallic,
                                                             model,
                                                             eta,
                                                             extinction,
                                                             ComputeMaterialAlpha(model, roughness, conductorAlpha),
                                                             normalWorld,
                                                             v,
                                                             l,
                                                             nv,
                                                             nl);
    float weight = isMix == true ? ComputeMaterialSpecularProbability(model, metallic) : 1;
    outValue = specular.Fresnel * (specular.Distribution * specular.Visibility * weight);
    outPdf = specular.Distribution / (2 * (nv + specular.ViewLambda));
}
float3 SampleScatteringBsdf(float3 normalWorld, float3 viewDirectionWorld, float alpha, float probability, float3 u)
{
    if (dot(normalWorld, viewDirectionWorld) <= 0)
        return float3(0);
    float3 x = NormalizeOrZero(cross(abs(normalWorld.z) < .999 ? float3(0, 0, 1) : float3(0, 1, 0), normalWorld));
    float3 y = cross(normalWorld, x);
    float radius = sqrt(u.y);
    float angle = 2 * PI * u.z;
    float dx = radius * cos(angle);
    float dy = radius * sin(angle);
    float3 local;
    if (u.x >= probability)
        local = float3(dx, dy, sqrt(max(0, 1 - u.y)));
    else
    {
        float3 lv =
            float3(dot(viewDirectionWorld, x), dot(viewDirectionWorld, y), dot(viewDirectionWorld, normalWorld));
        float a = alpha;
        float3 stretch = NormalizeOrZero(float3(a * lv.xy, lv.z));
        float len = dot(stretch.xy, stretch.xy);
        float3 tangent = len > 0 ? float3(-stretch.y, stretch.x, 0) / sqrt(len) : float3(1, 0, 0);
        float3 bitangent = cross(stretch, tangent);
        float blend = .5 * (1 + stretch.z);
        float wy = (1 - blend) * sqrt(max(0, 1 - dx * dx)) + blend * dy;
        float3 hemisphere = tangent * dx + bitangent * wy + stretch * sqrt(max(0, 1 - dx * dx - wy * wy));
        float3 hl = NormalizeOrZero(float3(a * hemisphere.xy, max(0, hemisphere.z)));
        float3 h = x * hl.x + y * hl.y + normalWorld * hl.z;
        return NormalizeOrZero(h * (2 * dot(viewDirectionWorld, h)) - viewDirectionWorld);
    }
    return NormalizeOrZero(x * local.x + y * local.y + normalWorld * local.z);
}
float4 InterpolateTriangle(uint triangle, uint first, in float2 barycentric)
{
    return SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + first) * (1 - barycentric.x - barycentric.y) +
           SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + first + 1) * barycentric.x +
           SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + first + 2) * barycentric.y;
}
// Match InterpolateReferenceColor: mesh vertex multipliers have an admitted [0,1]
// domain. Preserve invalid arithmetic for the GPU reference's failure reporting.
float4 InterpolateTriangleColor(uint triangle, in float2 barycentric)
{
    float4 color = InterpolateTriangle(triangle, LUDUS_GPU_PREVIEW_VERTEX_COLOR_WORD, barycentric);
    return all(isfinite(color)) == true ? saturate(color) : color;
}
float2 ComputeEnvironmentCoordinates(in float3 directionWorld)
{
    float longitude = atan2(directionWorld.z, directionWorld.x) / (2 * PI);
    return float2(longitude - floor(longitude), atan2(length(directionWorld.xz), directionWorld.y) / PI);
}
float ComputeEnvironmentSolidAngle(uint row, uint width, uint height)
{
    // Subtractive cosine loses FP32 precision near poles; use the sine identity.
    return (2 * PI / float(width)) * 2 * sin(PI * (float(row) + .5) / float(height)) * sin(PI / (2 * float(height)));
}
float4 EvaluateEnvironmentWorld(in float3 directionWorld)
{
    if (SurfaceLayout.w == 0)
        return float4(Environment.xyz, 1 / (4 * PI));
    uint width = asuint(SceneValue(SurfaceLayout.w - 1).x);
    uint height = asuint(SceneValue(SurfaceLayout.w - 1).y);
    uint2 cell =
        min(uint2(ComputeEnvironmentCoordinates(directionWorld) * float2(width, height)), uint2(width - 1, height - 1));
    uint pixel = cell.y * width + cell.x;
    float4 value = SceneValue(SurfaceLayout.w + pixel);
    float previous = pixel == 0 ? 0 : SceneValue(SurfaceLayout.w + pixel - 1).w;
    value.w = (value.w - previous) / ComputeEnvironmentSolidAngle(cell.y, width, height);
    return value;
}
void SampleEnvironmentWorld(float selector,
                            float latitude,
                            out float3 outDirectionWorld,
                            out float3 outRadiance,
                            out float outPdf)
{
    if (SurfaceLayout.w == 0)
    {
        float cosine = 1 - 2 * selector;
        float radius = sqrt(max(0, 1 - cosine * cosine));
        outDirectionWorld = float3(radius * cos(2 * PI * latitude), radius * sin(2 * PI * latitude), cosine);
        outRadiance = Environment.xyz;
        outPdf = 1 / (4 * PI);
        return;
    }
    uint width = asuint(SceneValue(SurfaceLayout.w - 1).x);
    uint height = asuint(SceneValue(SurfaceLayout.w - 1).y);
    uint low = 0;
    uint high = width * height - 1;
    while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (SceneValue(SurfaceLayout.w + middle).w <= selector)
            low = middle + 1;
        else
            high = middle;
    }
    float4 value = SceneValue(SurfaceLayout.w + low);
    float previous = low == 0 ? 0 : SceneValue(SurfaceLayout.w + low - 1).w;
    float probability = value.w - previous;
    float longitude = (float(low % width) + (selector - previous) / probability) * (2 * PI / float(width));
    float row = float(low / width);
    float cosine = lerp(cos(PI * row / float(height)), cos(PI * (row + 1) / float(height)), latitude);
    float radius = sqrt(max(0, 1 - cosine * cosine));
    outDirectionWorld = float3(radius * cos(longitude), cosine, radius * sin(longitude));
    outRadiance = value.xyz;
    outPdf = probability / ComputeEnvironmentSolidAngle(low / width, width, height);
}
float3 Integrate(uint pixel, uint sample)
{
    if (SurfaceLayout.x != LUDUS_GPU_PREVIEW_SURFACE_WORDS || SurfaceLayout.z != LUDUS_GPU_PREVIEW_KERNEL_VERSION)
        return float3(-1);
    float2 jitter = (Sampling.z & 4) != 0 ? float2(.5) : float2(Random01(pixel, sample, 0), Random01(pixel, sample, 1));
    float2 positionUv = (float2(pixel % Dimensions.x, pixel / Dimensions.x) + jitter) / float2(Dimensions.xy);
    float nearClipZ = (Sampling.z & 1) != 0 ? 1 : 0;
    // Match RT1's eye-relative camera ray (GenerateCameraRay), including its infinite far plane.
    CameraRaySegment camera = MakeCameraRaySegment(ClipToEye,
                                                   CameraPositionWorld.xyz,
                                                   CameraPositionWorld.w != 0,
                                                   float2(positionUv.x * 2 - 1, 1 - positionUv.y * 2),
                                                   nearClipZ);
    float3 originWorld = camera.OriginWorld;
    float3 directionWorld = camera.DirectionWorld;
    float minimum = camera.MinDistanceWorld;
    float maximum = Options.x;
    if (camera.HasFarPlane == true)
        maximum = camera.MaxDistanceWorld;
    else
    {
        maximum = 0;
        for (uint corner = 0; corner < 8; ++corner)
        {
            float3 boundsCornerWorld = float3((corner & 1) != 0 ? BoundsMaximumWorld.x : BoundsMinimumWorld.x,
                                              (corner & 2) != 0 ? BoundsMaximumWorld.y : BoundsMinimumWorld.y,
                                              (corner & 4) != 0 ? BoundsMaximumWorld.z : BoundsMinimumWorld.z);
            maximum = max(maximum, length(boundsCornerWorld - originWorld));
        }
        maximum = maximum * 1.000001 + 1;
    }
    float3 radiance = 0;
    float3 throughput = 1;
    float3 previousPositionWorld = 0;
    float previousPdf = 0;
    uint lights = Counts.w + Counts.z + ((SurfaceLayout.w != 0 || HasPositiveComponent(Environment.xyz)) ? 1u : 0u);
    for (uint depth = 0; depth <= Dimensions.z; ++depth)
    {
        Hit hit = Trace(originWorld, directionWorld, minimum, maximum);
        if (hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE)
            return float3(-1);
        if (hit.Triangle == LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)
        {
            float4 environment = EvaluateEnvironmentWorld(directionWorld);
            float w = depth == 0 ? 1 : PowerWeight(previousPdf, lights > 0 ? environment.w / float(lights) : 0);
            radiance += throughput * environment.xyz * w;
            break;
        }
        uint t = hit.Triangle;
        HitMaterial material = LoadHitMaterial(t, hit.Barycentric);
        float3 positionWorld = PositionWorld(t, hit.Barycentric);
        float3 geometricNormalWorld = OrientedGeometricNormalWorld(t, hit.Barycentric);
        float3 viewDirectionWorld = -directionWorld;
        float3 emission =
            ReadHitSurface(material, LUDUS_GPU_PREVIEW_EMISSION_WORD).xyz * SampleHitTexture(material, 2).xyz;
        if (asuint(ReadHitSurface(material, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).w) == 0 &&
            dot(geometricNormalWorld, viewDirectionWorld) <= 0)
            emission = float3(0);
        radiance +=
            throughput * emission *
            (depth == 0
                 ? 1
                 : PowerWeight(previousPdf,
                               AreaPdf(t, previousPositionWorld, positionWorld, HitEmitterSelection(t, lights))));
        // pbrt-v4's reflection models scatter on the viewer's side of the surface (reference_path.cpp cites the
        // source); emission above stays one-sided.
        bool isBackFace = dot(geometricNormalWorld, viewDirectionWorld) < 0;
        float3 scatteringNormalWorld = isBackFace == true ? -geometricNormalWorld : geometricNormalWorld;
        if (depth >= Dimensions.z || dot(scatteringNormalWorld, viewDirectionWorld) <= 0)
            break;
        // Corner normals on both sides of the face can cancel; pbrt-v4 then shades with the geometric normal.
        float3 normalWorld = NormalizeOrZero(ShadingNormalWorld(t, hit.Barycentric));
        if (all(normalWorld == float3(0)) == true)
            normalWorld = geometricNormalWorld;
        float3 color =
            saturate(ReadHitSurface(material, LUDUS_GPU_PREVIEW_BASE_COLOR_WORD).xyz * SampleHitTexture(material).xyz);
        if (asuint(ReadHitSurface(material, LUDUS_GPU_PREVIEW_SURFACE_OPTIONS_WORD).z) != 0)
            color *= InterpolateTriangleColor(t, hit.Barycentric).xyz;
        float metallic = ReadHitSurface(material, LUDUS_GPU_PREVIEW_BASE_COLOR_WORD).w;
        float roughness = ReadHitSurface(material, LUDUS_GPU_PREVIEW_ROUGHNESS_WORD).x;
        float4 etaAndModel = ReadHitSurface(material, LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD);
        float4 extinctionAndAlpha = ReadHitSurface(material, LUDUS_GPU_PREVIEW_SCATTERING_K_WORD);
        MaterialModel model = MaterialModel(asuint(etaAndModel.w));
        uint programOffset = asuint(ReadHitSurface(material, LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD).w);
        if (asuint(ReadHitSurface(material, LUDUS_GPU_PREVIEW_SURFACE_MAP_WORD).w) != 0)
        {
            SurfaceParameters parameters =
                DecodeSurfaceParameters(SampleHitTexture(material, 1),
                                        metallic,
                                        roughness,
                                        ReadHitSurface(material, LUDUS_GPU_PREVIEW_SURFACE_MAP_WORD).x);
            metallic = parameters.Metallic;
            roughness = parameters.Roughness;
            float2 uvScale = ReadHitSurface(material, LUDUS_GPU_PREVIEW_UV_TRANSFORM_WORD).xy;
            float4 authoredTangentWorld = InterpolateTriangle(t, 10, hit.Barycentric);
            if (asuint(ReadHitSurface(material, LUDUS_GPU_PREVIEW_SURFACE_OPTIONS_WORD).z) != 0 &&
                abs(authoredTangentWorld.w) > .5)
            {
                float3 tangentWorld = NormalizeOrZero(authoredTangentWorld.xyz -
                                                      normalWorld * dot(normalWorld, authoredTangentWorld.xyz));
                normalWorld = NormalizeOrZero(tangentWorld * parameters.NormalTangent.x +
                                              cross(normalWorld, tangentWorld) * (authoredTangentWorld.w < 0 ? -1 : 1) *
                                                  parameters.NormalTangent.y +
                                              normalWorld * parameters.NormalTangent.z);
            }
            else
                normalWorld = ApplyNormalWorld(normalWorld,
                                               parameters.NormalTangent,
                                               SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 1).xyz -
                                                   SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).xyz,
                                               SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 2).xyz -
                                                   SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).xyz,
                                               (SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 6).zw -
                                                SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 6).xy) *
                                                   uvScale,
                                               (SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 7).xy -
                                                SceneValue(t * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 6).xy) *
                                                   uvScale);
        }
        if (isBackFace == true)
            normalWorld = -normalWorld;
        uint dimension = LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION + depth * LUDUS_PATH_RANDOM_DIMENSIONS_PER_BOUNCE;
        if (lights > 0)
        {
            uint selected;
            if (TrySampleRandomBounded(Sampling.xy, PixelRandomAddress(pixel, sample, dimension), lights, selected) ==
                false)
                return float3(-1);
            float3 lightDirectionWorld;
            float3 lightColor = 0;
            float3 lightPositionWorld = 0;
            float pdf = 0;
            float range = Options.x;
            uint emitter = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
            bool isDelta = false;
            bool hasFiniteEndpoint = false;
            if (selected < Counts.w)
            {
                uint light = SurfaceLayout.y + selected * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
                float4 colorAndKind = SceneValue(light);
                float4 positionAndRangeWorld = SceneValue(light + 1);
                float4 directionAndConeWorld = SceneValue(light + 2);
                lightColor = colorAndKind.xyz;
                lightDirectionWorld = -directionAndConeWorld.xyz;
                pdf = 1 / float(lights);
                isDelta = true;
                if (colorAndKind.w != 0)
                {
                    lightPositionWorld = positionAndRangeWorld.xyz;
                    float3 offsetWorld = lightPositionWorld - positionWorld;
                    float distanceSquared = dot(offsetWorld, offsetWorld);
                    if (distanceSquared <= 0)
                        return float3(-1);
                    range = sqrt(distanceSquared);
                    lightDirectionWorld = offsetWorld / range;
                    hasFiniteEndpoint = true;
                    float ratio = range / positionAndRangeWorld.w;
                    float window = max(1 - ratio * ratio * ratio * ratio, 0);
                    float angular = 1;
                    if (colorAndKind.w == 2)
                    {
                        float cone =
                            saturate((dot(-lightDirectionWorld, directionAndConeWorld.xyz) - directionAndConeWorld.w) /
                                     (SceneValue(light + 3).x - directionAndConeWorld.w));
                        angular = cone * cone;
                    }
                    if (colorAndKind.w == 3 || colorAndKind.w == 4)
                    {
                        float emitterCosine = dot(-lightDirectionWorld, directionAndConeWorld.xyz);
                        angular = colorAndKind.w == 4 ? abs(emitterCosine) : max(emitterCosine, 0);
                    }
                    lightColor *= range <= Options.x ? window * window * angular / max(distanceSquared, 1e-4) : 0;
                }
            }
            else if (selected - Counts.w < Counts.z)
            {
                uint total = EmitterCumulative(Counts.z - 1);
                uint value = 0;
                if (total != 0 && TrySampleRandomBounded(
                                      Sampling.xy,
                                      PixelRandomAddress(pixel, sample, dimension + LUDUS_PATH_RANDOM_EMITTER_SLOT),
                                      total,
                                      value) == false)
                    return float3(-1);
                uint selectedEmitter = total == 0 ? 0 : SelectEmitter(value);
                emitter = asuint(SceneValue(Offsets.z + selectedEmitter).x);
                float root = sqrt(Random01(pixel, sample, dimension + 1));
                float2 uv = float2(root * (1 - Random01(pixel, sample, dimension + 2)), 0);
                uv.y = root - uv.x;
                lightPositionWorld = PositionWorld(emitter, uv);
                float3 offsetWorld = lightPositionWorld - positionWorld;
                range = length(offsetWorld);
                lightDirectionWorld = NormalizeOrZero(offsetWorld);
                pdf = total == 0 ? 0
                                 : AreaPdf(emitter,
                                           positionWorld,
                                           lightPositionWorld,
                                           EmitterSelection(selectedEmitter, lights));
                if ((asuint(Surface(emitter, 5).w) != 0 ||
                     dot(OrientedGeometricNormalWorld(emitter, uv), -lightDirectionWorld) > 0) &&
                    range <= Options.x &&
                    (asuint(Surface(emitter, 5).z) == 0 || Texture(emitter, TexcoordUv(emitter, uv)).w *
                                                                   Surface(emitter, 2).w *
                                                                   InterpolateTriangleColor(emitter, uv).w >=
                                                               Surface(emitter, 1).y))
                    lightColor = Surface(emitter, 4).xyz * Texture(emitter, TexcoordUv(emitter, uv), 2).xyz;
            }
            else
            {
                SampleEnvironmentWorld(Random01(pixel, sample, dimension + 1),
                                       Random01(pixel, sample, dimension + 2),
                                       lightDirectionWorld,
                                       lightColor,
                                       pdf);
                pdf /= float(lights);
            }
            float3 value;
            float bsdfPdf;
            EvaluateScattering(color,
                               metallic,
                               roughness,
                               model,
                               etaAndModel.xyz,
                               extinctionAndAlpha.xyz,
                               extinctionAndAlpha.w,
                               programOffset,
                               normalWorld,
                               viewDirectionWorld,
                               lightDirectionWorld,
                               value,
                               bsdfPdf);
            if (pdf > 0 && HasPositiveComponent(lightColor) && dot(normalWorld, lightDirectionWorld) > 0 &&
                dot(scatteringNormalWorld, lightDirectionWorld) > 0)
            {
                float3 shadowOriginWorld = OffsetPositionWorld(positionWorld, t, lightDirectionWorld);
                float3 shadowDirectionWorld = lightDirectionWorld;
                float distance = range;
                if (emitter != LUDUS_GPU_PREVIEW_INVALID_TRIANGLE)
                {
                    float3 shadowEndWorld = OffsetPositionWorld(lightPositionWorld, emitter, -lightDirectionWorld);
                    float3 offsetWorld = shadowEndWorld - shadowOriginWorld;
                    distance = length(offsetWorld);
                    shadowDirectionWorld = NormalizeOrZero(offsetWorld);
                    distance = asfloat(asuint(distance) - 1);
                }
                else if (hasFiniteEndpoint)
                {
                    float3 offsetWorld = lightPositionWorld - shadowOriginWorld;
                    distance = length(offsetWorld);
                    shadowDirectionWorld = NormalizeOrZero(offsetWorld);
                    distance = asfloat(asuint(distance) - 1);
                }
                VisibilityResult shadow = TraceVisibility(shadowOriginWorld, shadowDirectionWorld, 0, distance);
                if (shadow.HasFailed == true)
                    return float3(-1);
                if (shadow.IsOccluded == false)
                    radiance +=
                        throughput * value * lightColor *
                        (dot(normalWorld, lightDirectionWorld) * (isDelta ? 1 : PowerWeight(pdf, bsdfPdf)) / pdf);
            }
        }
        float3 samples = float3(Random01(pixel, sample, dimension + 3),
                                Random01(pixel, sample, dimension + 4),
                                Random01(pixel, sample, dimension + 5));
        MaterialProgramInputs programInputs;
        programInputs.BaseColor = color;
        programInputs.Roughness = roughness;
        programInputs.Metallic = metallic;
        float3 outgoingDirectionWorld =
            model == MaterialModel::Program
                ? SampleMaterialProgramDirection(programOffset, programInputs, normalWorld, viewDirectionWorld, samples)
            : model == MaterialModel::ProjectBrdf
                ? SampleProjectBrdfDirection(roughness,
                                             etaAndModel.xyz,
                                             extinctionAndAlpha.xyz,
                                             normalWorld,
                                             viewDirectionWorld,
                                             samples)
                : SampleScatteringBsdf(normalWorld,
                                       viewDirectionWorld,
                                       ComputeMaterialAlpha(model, roughness, extinctionAndAlpha.w),
                                       ComputeMaterialSpecularProbability(model, metallic),
                                       samples);
        if (dot(normalWorld, outgoingDirectionWorld) <= 0 || dot(scatteringNormalWorld, outgoingDirectionWorld) <= 0)
            break;
        float3 value;
        float pdf;
        EvaluateScattering(color,
                           metallic,
                           roughness,
                           model,
                           etaAndModel.xyz,
                           extinctionAndAlpha.xyz,
                           extinctionAndAlpha.w,
                           programOffset,
                           normalWorld,
                           viewDirectionWorld,
                           outgoingDirectionWorld,
                           value,
                           pdf);
        if (pdf <= 0)
            break;
        throughput *= value * (dot(normalWorld, outgoingDirectionWorld) / pdf);
        if (!HasPositiveComponent(throughput))
            break;
        if (depth + 1 >= Dimensions.w)
        {
            float keep = clamp(max(throughput.x, max(throughput.y, throughput.z)), .05, .95);
            if (Random01(pixel, sample, dimension + 6) >= keep)
                break;
            throughput /= keep;
        }
        previousPdf = pdf;
        previousPositionWorld = positionWorld;
        originWorld = OffsetPositionWorld(positionWorld, t, outgoingDirectionWorld);
        directionWorld = outgoingDirectionWorld;
        minimum = 0;
        maximum = Options.x;
    }
    return radiance;
}
// The graph wrapper owns the entry point when this kernel is included as a helper.
// Calling another annotated compute entry point hangs Slang 2026.1.2's parameter transform.
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
#    define LUDUS_GPU_PREVIEW_COMPUTE_ENTRY
#else
#    define LUDUS_GPU_PREVIEW_COMPUTE_ENTRY                                                                            \
        [numthreads(LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_WIDTH, LUDUS_GPU_PREVIEW_TRANSPORT_GROUP_HEIGHT, 1)]
#endif
// A tiled capture dispatches one row band per submission; Tile places the band in the full image, so pixel
// indices, sample streams and accumulation are those of an untiled dispatch.
LUDUS_GPU_PREVIEW_COMPUTE_ENTRY void ComputeMain(uint3 dispatchPixel : SV_DispatchThreadID)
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
        return;
    }
#endif
    uint3 positionPixel = uint3(dispatchPixel.xy + Tile.xy, dispatchPixel.z);
    if (positionPixel.x >= Tile.z || positionPixel.y >= Tile.w)
        return;
    uint pixel = positionPixel.y * Dimensions.x + positionPixel.x;
    float4 sum = accumulation[pixel * 2];
    float4 compensation = accumulation[pixel * 2 + 1];
    float historyTag = float((Sampling.z >> LUDUS_GPU_PREVIEW_HISTORY_SHIFT) * 2);
    if (compensation.w != historyTag && compensation.w != historyTag + 1)
    {
        sum = 0;
        accumulation[pixel * 2] = 0; // Scene callbacks read the sample index from this buffer.
        compensation = float4(0, 0, 0, historyTag);
    }
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
    uint sampleCount = asuint(sum.w);
#else
    uint sampleCount = uint(sum.w);
#endif
    // Graphs average only when an authored Accumulate operation supplies a positive limit.
    bool hasAccumulation = Sampling.w != 0;
    bool shouldSample = hasAccumulation == false || (sampleCount < Sampling.w && compensation.w == historyTag);
    if (shouldSample == true)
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
        bool isInvalid = any(isfinite(sample) == false) || any(sample < 0);
        if (hasAccumulation == false)
        {
            sum.xyz = sample;
            sampleCount += 1;
            // A sample-only pass counts a pixel when it turns failed, not on every failing frame.
            if (isInvalid == true && compensation.w == historyTag)
                LUDUS_COUNT_GRAPH_FAILURE(graphFailureReason);
            compensation.w = isInvalid == true ? historyTag + 1 : historyTag;
        }
        else if (isInvalid == true)
        {
            // Sampling requires an unlatched history, so this is the pixel's only latch.
            LUDUS_COUNT_GRAPH_FAILURE(graphFailureReason);
            compensation.w = historyTag + 1;
        }
        else
        {
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
            if (graphRadianceIsResolved == true)
            {
                // Keep the existing raw-capture sum/count ABI. Count measures completed
                // invocations, including burn-in and unfinished RB tours, not IID samples.
                float3 next = sample * float(sampleCount + 1);
                if (all(isfinite(next)) == false)
                {
                    LUDUS_COUNT_GRAPH_FAILURE(LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
                    compensation.w = historyTag + 1;
                }
                else
                {
                    sum.xyz = next;
                    compensation.xyz = float3(0);
                    sampleCount += 1;
                }
            }
            else
#endif
            {
                float3 adjusted = sample - compensation.xyz;
                float3 next = sum.xyz + adjusted;
                compensation.xyz = (next - sum.xyz) - adjusted;
                if (any(isfinite(next) == false) || any(isfinite(compensation.xyz) == false))
                {
                    LUDUS_COUNT_GRAPH_FAILURE(LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
                    compensation.w = historyTag + 1;
                }
                else
                {
                    sum.xyz = next;
                    sampleCount += 1;
                }
            }
        }
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
        sum.w = asfloat(sampleCount);
#else
        sum.w = float(sampleCount);
#endif
        accumulation[pixel * 2] = sum;
        accumulation[pixel * 2 + 1] = compensation;
    }
    float3 mean = hasAccumulation == true && sampleCount > 0 ? sum.xyz / float(sampleCount) : sum.xyz;
    // OIDN filters linear HDR in place, preserving accumulation and the error tag.
    // Its consumer applies display conversion only after the native denoising pass.
    if ((Sampling.z & LUDUS_GPU_PREVIEW_DENOISING_FLAG) != 0)
    {
        colors[pixel] = float4(compensation.w != historyTag ? float3(1, 0, 1) : mean,
                               compensation.w != historyTag ? -1 : float(pixel));
        return;
    }
    static const uint TONE_MAPPING_CHANNEL_COUNT = 3;
    static const float SRGB_LINEAR_THRESHOLD = .0031308;
    static const float SRGB_POWER_SCALE = 1.055;
    static const float SRGB_GAMMA = 2.4;
    static const float SRGB_POWER_OFFSET = .055;
    static const float SRGB_LINEAR_SCALE = 12.92;
    float3 displayColor = mean;
    if (Options.y > 0 && (Sampling.z & LUDUS_GPU_PREVIEW_PBR_NEUTRAL_FLAG) != 0)
    {
        displayColor = MapSceneToDisplay(mean, Options.y, DISPLAY_CURVE_PBR_NEUTRAL);
    }
    else if (Options.y > 0)
    {
        float3 linear = mean * Options.y;
        for (uint channel = 0; channel < TONE_MAPPING_CHANNEL_COUNT; ++channel)
        {
            // Finite nonnegative radiance can overflow when exposure is applied.
            // Reinhard tends to one there; do not encode an infinity/infinity NaN.
            linear[channel] = isfinite(linear[channel]) == true ? linear[channel] / (1 + linear[channel]) : 1;
        }
        float3 encoded = select(linear > SRGB_LINEAR_THRESHOLD,
                                SRGB_POWER_SCALE * pow(linear, 1.0 / SRGB_GAMMA) - SRGB_POWER_OFFSET,
                                linear * SRGB_LINEAR_SCALE);
        displayColor = encoded;
    }
    colors[pixel] = float4(compensation.w != historyTag ? float3(1, 0, 1) : saturate(displayColor), float(pixel));
}
#undef LUDUS_GPU_PREVIEW_COMPUTE_ENTRY
