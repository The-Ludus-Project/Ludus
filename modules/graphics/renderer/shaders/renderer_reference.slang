#include "aperture.slang"
#include "coated_diffuse.slang"
#include "dielectric.slang"
#include "lighting_layout.h"
#include "material_scattering.slang"
#include "math.slang"
#include "raster_bindings.slang"
#include "renderer_atmosphere_celestial.slang"
#include "renderer_gpu_preview_layout.h"
#include "renderer_reference_layout.h"
#include "renderer_reference_sky_layout.h"
#include "renderer_surface_functions.slang"
#include "spectral_sensor.slang"
#include "wave_sampling_layout.h"

// GPU-compute implementation of the frozen RT1 reference integral. Each function
// below ports its CPU oracle counterpart in reference_scene.cpp (BVH traversal,
// triangle intersection, fixed-mip texture and opacity lookup, camera rays) or
// reference_path.cpp/reference_bsdf.cpp (light proposals, MIS, BSDF sampling,
// roulette and emission/direct/indirect transport), with the same addressed Philox
// dimensions so matching samples follow matching paths. Departures are float32
// arithmetic where the CPU oracle uses float64 (triangle edges, slab tests,
// normalization and the environment CDF); see renderer-systems.md for tolerances.
// Thanks to Sven Woop, Carsten Benthin and Ingo Wald, "Watertight Ray/Triangle
// Intersection", JCGT 2(1), 2013, section 3,
// https://jcgt.org/published/0002/01/05/paper.pdf, for the permuted/sheared edge
// test; this port omits the paper's float64 fallback for exactly-zero edges.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
// Rendering", 3rd edition, section 3.9.2, "Conservative Ray-Bounds Intersections",
// https://pbr-book.org/3ed-2018/Shapes/Managing_Rounding_Error, for widening the
// float32 slab exit by 1 + 2 * gamma(3), and 4th edition, section 13.4,
// https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer,
// for the MIS/roulette conventions shared with the CPU oracle. Thanks to Eric Heitz,
// "Sampling the GGX Distribution of Visible Normals", JCGT 7(4), 2018, sections 3-4
// and Appendix B, https://jcgt.org/published/0007/04/01/paper.pdf, Google, "Physically
// Based Rendering in Filament", sections 4.4/5.2.2,
// https://google.github.io/filament/main/filament.html, and John K. Salmon et al.,
// "Parallel Random Numbers: As Easy as 1, 2, 3", SC11 (2011), section 4.3,
// https://www.thesalmons.org/john/random123/papers/random123sc11.pdf, for Philox4x32-10.
LUDUS_SHADER_BINDING(LUDUS_REFERENCE_PARAMETERS_BINDING) cbuffer Parameters
{
    column_major float4x4 ClipToEye; // clip to eye-relative world: world axes, origin at CameraPositionWorld.xyz
    float4 CameraPositionWorld;      // w: orthographic flag
    uint4 Dimensions;                // width, height, maximum depth, roulette depth
    uint4 Offsets;                   // nodes, order, emitters, surfaces
    uint4 Counts;                    // triangles, nodes, emitters, analytic lights
    uint4 Sampling;                  // key low, key high, flags (reverse/infinite/center/opaque), target
    float4 Environment;
    float4 Options; // secondary range, unused exposure, instance count bits, scene data bits
    float4 BoundsMinimumWorld;
    float4 BoundsMaximumWorld;
    uint4 SurfaceLayout; // surface stride, analytic light offset, profile version, environment offset + 1
    uint4 Tile;          // directional prefix length, medium offset/count, optional sky offset + 1
    uint4 Band;
    uint4 LensLayout; // one-based start of the thin-lens words, reserved
};
LUDUS_SHADER_BINDING(LUDUS_REFERENCE_SCENE_BINDING)
StructuredBuffer<uint4> sceneWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_REFERENCE_SCENE_BINDING);
LUDUS_SHADER_BINDING(LUDUS_REFERENCE_ACCUMULATION_BINDING)
RWStructuredBuffer<float4> accumulation LUDUS_SHADER_DXIL_STORAGE_REGISTER(LUDUS_REFERENCE_ACCUMULATION_BINDING);
LUDUS_SHADER_BINDING(LUDUS_REFERENCE_STATUS_BINDING)
RWStructuredBuffer<uint4> status LUDUS_SHADER_DXIL_STORAGE_REGISTER(LUDUS_REFERENCE_STATUS_BINDING);
LUDUS_SHADER_BINDING(LUDUS_REFERENCE_TEXELS_BINDING)
StructuredBuffer<uint4> textureWords LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_REFERENCE_TEXELS_BINDING);
// The renderer's LTC table, read only by the resampled ReferenceLightSampling modes. Declared after every
// lower binding: Slang numbers Metal buffers in declaration order.
#define LUDUS_LTC_TABLE_BINDING LUDUS_REFERENCE_LTC_TABLE_BINDING
#include "linearly_transformed_cosine.slang"
#include "ltc_table.slang"
// RT1's GGX albedo table, read only by ReferenceMaterialProfile::MultipleScatteringGgx; declared after the LTC table.
#define LUDUS_GGX_ALBEDO_TABLE_BINDING LUDUS_REFERENCE_GGX_ALBEDO_TABLE_BINDING
#include "ggx_albedo_table.slang"
#include "reference_light_sampling.slang"
#include "weighted_reservoir.slang"

// Keeps the conventional brace layout of both kernel entry points under the pinned formatter.
#define LUDUS_REFERENCE_COMPUTE_ENTRY [numthreads(LUDUS_REFERENCE_GROUP_WIDTH, 1, 1)]
#if LUDUS_SHADER_IS_DXIL
#    define LUDUS_REFERENCE_TRACE_ENTRY [numthreads(LUDUS_REFERENCE_DXIL_TRACE_GROUP_WIDTH, 1, 1)]
#else
#    define LUDUS_REFERENCE_TRACE_ENTRY LUDUS_REFERENCE_COMPUTE_ENTRY
#endif

static const uint REVERSE_Z_FLAG = 1;
static const uint INFINITE_FAR_FLAG = 2;
static const uint CENTER_RAYS_FLAG = 4;
static const uint RESAMPLED_LIGHT_FLAG = LUDUS_REFERENCE_RESAMPLED_LIGHT_FLAG;
static const uint FORM_FACTOR_TARGET_FLAG = LUDUS_REFERENCE_FORM_FACTOR_TARGET_FLAG;
static const uint MULTIPLE_SCATTERING_FLAG = LUDUS_REFERENCE_MULTIPLE_SCATTERING_FLAG;
static const uint UTD_CONNECTION_FLAG = LUDUS_REFERENCE_UTD_CONNECTION_FLAG;
static const uint FRAUNHOFER_CONNECTION_FLAG = LUDUS_REFERENCE_FRAUNHOFER_CONNECTION_FLAG;
static const uint UTD_MULTIPLE_EDGE_CONNECTION_FLAG = LUDUS_REFERENCE_UTD_MULTIPLE_EDGE_CONNECTION_FLAG;
static const uint VISIBLE_SPECTRUM_FLAG = LUDUS_REFERENCE_VISIBLE_SPECTRUM_FLAG;
static const uint BIDIRECTIONAL_FLAG = LUDUS_REFERENCE_BIDIRECTIONAL_FLAG;
static const uint LIGHT_SUBPATHS_FLAG = LUDUS_REFERENCE_LIGHT_SUBPATHS_FLAG;
static const uint WAVE_LIGHT_SAMPLING_FLAG = LUDUS_REFERENCE_WAVE_LIGHT_SAMPLING_FLAG;
static const uint POLARIZATION_FLAG = LUDUS_REFERENCE_POLARIZATION_FLAG;
static const uint CONDUCTING_EDGE_FLAG = LUDUS_REFERENCE_CONDUCTING_EDGE_FLAG;
static const uint SPHERICAL_CAP_VNDF_FLAG = LUDUS_REFERENCE_SPHERICAL_CAP_VNDF_FLAG;
static const uint LINEAR_FILTER_FLAG = 1;
static const uint REPEAT_U_FLAG = 2;
static const uint REPEAT_V_FLAG = 4;
static const uint SRGB_FLAG = 8;
static const uint COLOR_IMAGE = 0;
static const uint SURFACE_IMAGE = 1;
static const uint EMISSION_IMAGE = 2;
static const uint NO_TRIANGLE = 0xffffffff;
static const uint DIRECTIONAL_LIGHT = 0;
static const uint SPOT_LIGHT = 2;
static const uint AREA_ONE_SIDED_LIGHT = 3;
static const uint AREA_TWO_SIDED_LIGHT = 4;
static const uint RGBA8_CHANNEL_BITS = 8;
static const uint RGBA8_CHANNEL_MASK = 0xff;
static const uint TEXELS_PER_WORD = 4;
static const float RGBA8_CHANNEL_MAXIMUM = 255;
static const float MAXIMUM_WORLD_COORDINATE = 1000000;
static const float UNIT_LENGTH_TOLERANCE = 1e-5;
static const float MINIMUM_ROUGHNESS = .045;
static const float DIELECTRIC_REFLECTANCE = .04;
// The weight of each RGB channel in a channel mean.
static const float CHANNEL_MEAN_WEIGHT = 1.0 / 3;
static const float SMITH_DENOMINATOR_FLOOR = 1e-6;
// Divisor of Schlick's cosine-weighted average reflectance: 2 * integral of mu (1 - mu)^5 dmu over [0, 1] = 1 / 21.
static const float SCHLICK_AVERAGE_DIVISOR = 21;
// Composite Simpson weight of odd nodes, and the divisor of the step.
static const float SIMPSON_ODD_WEIGHT = 4;
static const float SIMPSON_DIVISOR = 3;
static const float NEAR_LIGHT_SQUARED_DISTANCE_FLOOR = 1e-4;
static const float ROULETTE_MINIMUM_SURVIVAL = .05;
static const float ROULETTE_MAXIMUM_SURVIVAL = .95;
static const float BASIS_POLE_COSINE = .999;
static const float INFINITE_FAR_DISTANCE_SCALE = 1.000001;
static const float MINIMUM_NORMAL_FLOAT = 1.17549435e-38;
static const uint MINIMUM_NORMAL_FLOAT_BITS = 0x00800000;
static const uint SIGN_BIT = 0x80000000;
static const uint QUIET_NAN_BITS = 0x7fc00000;
static const uint BSDF_LOBE_SLOT = 3;
static const uint BSDF_FIRST_SLOT = 4;
static const uint BSDF_SECOND_SLOT = 5;
static const uint ROULETTE_SLOT = LUDUS_PATH_RANDOM_ROULETTE_SLOT;
static const uint EMITTER_SLOT = LUDUS_PATH_RANDOM_EMITTER_SLOT;
static const uint LTC_FIRST_SLOT = LUDUS_REFERENCE_LTC_FIRST_SLOT;
static const float SUBSURFACE_EVENT_PROBABILITY = LUDUS_REFERENCE_SUBSURFACE_EVENT_PROBABILITY;

float4 SceneValue(uint index)
{
    return asfloat(sceneWords[index]);
}
#include "material_program.slang"
float4 TriangleValue(uint triangle, uint word)
{
    return SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + word);
}
uint GetInstance(uint triangle)
{
    return asuint(TriangleValue(triangle, 0).w);
}
float4 SurfaceValue(uint instance, uint word)
{
    return SceneValue(Offsets.w + instance * SurfaceLayout.x + word);
}
float4 InterpolateTriangle(uint triangle, uint first, float u, float v)
{
    return TriangleValue(triangle, first) * (1 - u - v) + TriangleValue(triangle, first + 1) * u +
           TriangleValue(triangle, first + 2) * v;
}
float3 GetPositionWorld(uint triangle, float u, float v)
{
    return InterpolateTriangle(triangle, 0, u, v).xyz;
}
float2 GetTexcoordUv(uint triangle, float u, float v)
{
    float4 first = TriangleValue(triangle, 6);
    float2 last = TriangleValue(triangle, 7).xy;
    return first.xy * (1 - u - v) + first.zw * u + last * v;
}
float3 GetGeometricNormalWorld(uint triangle)
{
    return TriangleValue(triangle, LUDUS_GPU_PREVIEW_GEOMETRIC_NORMAL_WORD).xyz;
}
// OrientReferenceGeometricNormal: pbrt-v4's FaceForward of the geometric normal into the hemisphere of the
// interpolated shading normal (Pharr, Jakob and Humphreys, PBR 4th edition, section 6.5.3).
float3 GetOrientedGeometricNormalWorld(uint triangle, float u, float v)
{
    float3 geometricNormalWorld = GetGeometricNormalWorld(triangle);
    return dot(InterpolateTriangle(triangle, 3, u, v).xyz, geometricNormalWorld) < 0 ? -geometricNormalWorld
                                                                                     : geometricNormalWorld;
}
// CanReferenceTriangleFace: whether some point of the triangle faces pointWorld once oriented.
bool CanTriangleFace(uint triangle, float3 pointWorld)
{
    float3 geometricNormalWorld = GetGeometricNormalWorld(triangle);
    float side = dot(geometricNormalWorld, pointWorld - TriangleValue(triangle, 0).xyz);
    for (uint corner = 0; corner < 3; ++corner)
    {
        if ((dot(TriangleValue(triangle, 3 + corner).xyz, geometricNormalWorld) < 0 ? -side : side) > 0)
            return true;
    }
    return false;
}
float3 GetPositionErrorWorld(uint triangle)
{
    return TriangleValue(triangle, LUDUS_GRAPH_EMITTER_WORD).xyz;
}
float GetArea(uint triangle)
{
    return TriangleValue(triangle, 1).w;
}
float4 InterpolateTriangleColor(uint triangle, float u, float v)
{
    // Match the oracle and GPU preview: finite normalized colors stay in their
    // admitted range after interpolation; preserve nonfinite values for validation.
    float4 color = InterpolateTriangle(triangle, LUDUS_GPU_PREVIEW_VERTEX_COLOR_WORD, u, v);
    return all(isfinite(color)) == true ? saturate(color) : color;
}
float GetVertexAlpha(uint triangle, float u, float v)
{
    return InterpolateTriangleColor(triangle, u, v).w;
}
// Setting every exponent bit and the quiet bit makes a NaN from any value. WGSL constant expressions
// cannot hold NaN and Dawn rejects such a module, so callers pass a runtime value to derive the bits from.
float MakeQuietNan(float source)
{
    return asfloat(asuint(source) | QUIET_NAN_BITS);
}
bool IsFiniteVector(float3 value)
{
    return all(isfinite(value));
}
bool IsValidContribution(float3 value)
{
    return IsFiniteVector(value) && all(value >= 0);
}
bool IsUnit(float3 value)
{
    float square = dot(value, value);
    return IsFiniteVector(value) && square >= 1 - UNIT_LENGTH_TOLERANCE && square <= 1 + UNIT_LENGTH_TOLERANCE;
}
bool IsWithinWorld(float3 positionWorld)
{
    return IsFiniteVector(positionWorld) && all(abs(positionWorld) <= MAXIMUM_WORLD_COORDINATE);
}
float NextFloatDown(float value)
{
    return value > 0 ? asfloat(asuint(value) - 1) : value;
}
// End of a visibility ray whose far endpoint, at `distanceWorld`, lies on a surface (reference_path.cpp).
float ComputeSurfaceEndpointLimit(float distanceWorld)
{
    return distanceWorld * LUDUS_REFERENCE_SURFACE_ENDPOINT_FRACTION;
}

// --- Fixed-mip texture lookup (SampleReferenceImage) ------------------------
struct ImageLayout
{
    uint Offset;
    uint Flags;
    uint Width;
    uint Height;
    bool IsPresent;
};
ImageLayout GetImageLayout(uint instance, uint image)
{
    ImageLayout result;
    if (image == COLOR_IMAGE)
    {
        float4 options = SurfaceValue(instance, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD);
        result.Offset = asuint(options.x);
        result.Flags = asuint(options.y);
        result.Width = asuint(SurfaceValue(instance, 1).z);
        result.Height = asuint(SurfaceValue(instance, 1).w);
        result.IsPresent = asuint(SurfaceValue(instance, 4).w) != 0;
    }
    else if (image == SURFACE_IMAGE)
    {
        float4 extent = SurfaceValue(instance, 6);
        result.Offset = asuint(SurfaceValue(instance, 7).x);
        result.Flags = asuint(SurfaceValue(instance, 7).y);
        result.Width = asuint(extent.y);
        result.Height = asuint(extent.z);
        result.IsPresent = asuint(extent.w) != 0;
    }
    else
    {
        float4 options = SurfaceValue(instance, 8);
        result.Offset = asuint(options.x);
        result.Flags = asuint(options.y);
        result.Width = asuint(options.z);
        result.Height = asuint(options.w);
        result.IsPresent = result.Width != 0;
    }
    return result;
}
int AddressTexel(int coordinate, bool isRepeated, uint extent)
{
    int size = int(extent);
    if (isRepeated == false)
        return clamp(coordinate, 0, size - 1);
    int remainder = coordinate % size;
    return remainder < 0 ? remainder + size : remainder;
}
// Out of line: inlined at every bilinear and image-sampling site, its copies were the reference kernels' largest
// duplicated code and took the Metal compiler service past its memory limit (see "Metal compute compile memory" in
// docs/architecture/renderer-systems.md).
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED float4 ReadTexel(ImageLayout image, int x, int y)
{
    uint column = uint(AddressTexel(x, (image.Flags & REPEAT_U_FLAG) != 0, image.Width));
    uint row = uint(AddressTexel(y, (image.Flags & REPEAT_V_FLAG) != 0, image.Height));
    uint index = row * image.Width + column;
    uint word = textureWords[image.Offset + index / TEXELS_PER_WORD][index % TEXELS_PER_WORD];
    float4 value = float4(word & RGBA8_CHANNEL_MASK,
                          (word >> RGBA8_CHANNEL_BITS) & RGBA8_CHANNEL_MASK,
                          (word >> (2 * RGBA8_CHANNEL_BITS)) & RGBA8_CHANNEL_MASK,
                          word >> (3 * RGBA8_CHANNEL_BITS)) /
                   RGBA8_CHANNEL_MAXIMUM;
    if ((image.Flags & SRGB_FLAG) != 0)
    {
        value.x = DecodeSrgb(value.x);
        value.y = DecodeSrgb(value.y);
        value.z = DecodeSrgb(value.z);
    }
    return value;
}
float4 SampleImage(uint instance, uint image, float2 uv)
{
    ImageLayout layout = GetImageLayout(instance, image);
    if (layout.IsPresent == false)
        return float4(1);
    float4 uvTransform = SurfaceValue(instance, 3);
    uv = float2(uv.x * uvTransform.x + uvTransform.z, uv.y * uvTransform.y + uvTransform.w);
    if (all(isfinite(uv)) == false)
        return float4(MakeQuietNan(uv.x));
    uv.x = (layout.Flags & REPEAT_U_FLAG) != 0 ? uv.x - floor(uv.x) : clamp(uv.x, 0, 1);
    uv.y = (layout.Flags & REPEAT_V_FLAG) != 0 ? uv.y - floor(uv.y) : clamp(uv.y, 0, 1);
    float x = uv.x * float(layout.Width);
    float y = uv.y * float(layout.Height);
    if ((layout.Flags & LINEAR_FILTER_FLAG) == 0)
        return ReadTexel(layout, int(floor(x)), int(floor(y)));
    float px = x - .5;
    float py = y - .5;
    int ix = int(floor(px));
    int iy = int(floor(py));
    float tx = px - float(ix);
    float ty = py - float(iy);
    float4 top = ReadTexel(layout, ix, iy) * (1 - tx) + ReadTexel(layout, ix + 1, iy) * tx;
    float4 bottom = ReadTexel(layout, ix, iy + 1) * (1 - tx) + ReadTexel(layout, ix + 1, iy + 1) * tx;
    return top * (1 - ty) + bottom * ty;
}
float3 SampleEmission(uint instance, float2 uv)
{
    return SurfaceValue(instance, 4).xyz * SampleImage(instance, EMISSION_IMAGE, uv).xyz;
}
bool IsMasked(uint instance)
{
    return asuint(SurfaceValue(instance, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).z) != 0;
}
bool IsEmissionTwoSided(uint instance)
{
    return asuint(SurfaceValue(instance, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).w) != 0;
}
// ReferenceOpacity: masked coverage uses texture alpha, tint alpha and vertex alpha.
bool IsOpaque(uint instance, float2 uv, float vertexAlpha)
{
    return IsMasked(instance) == false ||
           SampleImage(instance, COLOR_IMAGE, uv).w * SurfaceValue(instance, 2).w * vertexAlpha >=
               SurfaceValue(instance, 1).y;
}

// --- BVH traversal (TraceReferenceOracle) ------------------------------------
// The node walk and watertight triangle test are shared with render-graph ComputeBvh passes.
#include "ray_bvh_traversal.slang"
#include "reference_medium.slang"
#include "reference_subsurface.slang"
struct Ray
{
    float3 OriginWorld;
    float3 DirectionWorld;
    float MinimumDistanceWorld;
    float MaximumDistanceWorld;
};
struct Hit
{
    uint Triangle; // NO_TRIANGLE for a miss
    float DistanceWorld;
    float U;
    float V;
    bool HasExceededStack;
};
// The opacity test the shared traversal applies to each nearer or lower-index candidate.
bool IsBvhCandidateAccepted(uint triangle, float2 barycentric)
{
    float u = barycentric.x;
    float v = barycentric.y;
    return IsOpaque(GetInstance(triangle), GetTexcoordUv(triangle, u, v), GetVertexAlpha(triangle, u, v));
}
// Diagnostic kernels of the wavefront hit-shading qualification (renderer-systems.md, "Qualify wavefront hit
// shading") define these before including this file; the renderer_reference recipe defines none of them.
// A repeated traversal traces the same query again after the original and must return the same hit; the extra
// device time attributes traversal cost without changing paths. A permuted kernel assigns pixels to threads in a
// fixed pseudorandom order; every pixel still traces and commits its own addressed sample.
#ifndef LUDUS_REFERENCE_REPEATED_CLOSEST_TRAVERSALS
#    define LUDUS_REFERENCE_REPEATED_CLOSEST_TRAVERSALS 0
#endif
#ifndef LUDUS_REFERENCE_REPEATED_VISIBILITY_TRAVERSALS
#    define LUDUS_REFERENCE_REPEATED_VISIBILITY_TRAVERSALS 0
#endif
#ifndef LUDUS_REFERENCE_PERMUTED_PIXELS
#    define LUDUS_REFERENCE_PERMUTED_PIXELS 0
#endif
// The renderer_reference_optical recipe sets this to compile the optical connections of a positive
// ReferenceCaptureDescription::OpticalWavelengthWorld (Options.y). Every other recipe compiles none of them: their
// interaction regions, field lattices and relay chains would otherwise enlarge the private memory and code of every
// geometric invocation. The renderer dispatches only the optical kernel for a positive wavelength.
#ifndef LUDUS_REFERENCE_OPTICAL_CONNECTIONS
#    define LUDUS_REFERENCE_OPTICAL_CONNECTIONS 0
#endif
/// True when this capture evaluates optical connections; always false in a geometric kernel.
bool HasOpticalConnections()
{
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    return Options.y > 0;
#else
    return false;
#endif
}
// The image width is below 2^31, so this shift yields zero, which the compiler cannot prove. Mixing it into a
// repeated query keeps the query identical while preventing the compiler from merging it with the original.
static const uint OPAQUE_ZERO_SHIFT = 31;
static const uint2 NO_EXCLUDED_TRIANGLES = uint2(LUDUS_GPU_PREVIEW_INVALID_TRIANGLE);
BvhHit RepeatTraversals(BvhRay query, bool isVisibility, uint2 excludedTriangles, BvhHit traced)
{
    uint repeats = isVisibility == true ? LUDUS_REFERENCE_REPEATED_VISIBILITY_TRAVERSALS
                                        : LUDUS_REFERENCE_REPEATED_CLOSEST_TRAVERSALS;
    uint opaqueZero = Dimensions.x >> OPAQUE_ZERO_SHIFT;
    for (uint repeat = 0; repeat < repeats; ++repeat)
    {
        BvhRay repeated = query;
        repeated.MaximumDistanceWorld = asfloat(asuint(query.MaximumDistanceWorld) ^ ((repeat + 1) * opaqueZero));
        BvhHit again = TraceBvh(repeated, isVisibility, excludedTriangles);
        // A disagreement fails the capture as a traversal failure instead of passing unnoticed.
        if (again.Triangle != traced.Triangle || asuint(again.DistanceWorld) != asuint(traced.DistanceWorld) ||
            again.HasExceededStack != traced.HasExceededStack)
            traced.HasExceededStack = true;
    }
    return traced;
}
Hit TraceSceneExcluding(Ray ray, bool isVisibility, uint2 excludedTriangles)
{
    BvhRay query;
    query.OriginWorld = ray.OriginWorld;
    query.DirectionWorld = ray.DirectionWorld;
    query.MinimumDistanceWorld = ray.MinimumDistanceWorld;
    query.MaximumDistanceWorld = ray.MaximumDistanceWorld;
    BvhHit traced = TraceBvh(query, isVisibility, excludedTriangles);
#if LUDUS_REFERENCE_REPEATED_CLOSEST_TRAVERSALS > 0 || LUDUS_REFERENCE_REPEATED_VISIBILITY_TRAVERSALS > 0
    traced = RepeatTraversals(query, isVisibility, excludedTriangles, traced);
#endif
    Hit result;
    result.Triangle = traced.Triangle;
    result.DistanceWorld = traced.DistanceWorld;
    result.U = traced.Barycentric.x;
    result.V = traced.Barycentric.y;
    result.HasExceededStack = traced.HasExceededStack;
    return result;
}
Hit TraceScene(Ray ray, bool isVisibility)
{
    return TraceSceneExcluding(ray, isVisibility, NO_EXCLUDED_TRIANGLES);
}

#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
#    include "wave_reference_scene.slang"
#endif

// --- Camera (CameraRay/GenerateReferencePrimary) -----------------------------
// Replace a pinhole ray by the thin-lens ray of the same film point (BendReferenceCameraRay in reference_scene.cpp).
bool BendCameraRay(uint pixel, uint sample, inout Ray inoutRay)
{
    uint lensWord = LensLayout.x - 1;
    float4 axisXAndRadius = SceneValue(lensWord + LUDUS_REFERENCE_LENS_AXIS_X_WORD);
    float4 axisYAndInverseFocus = SceneValue(lensWord + LUDUS_REFERENCE_LENS_AXIS_Y_WORD);
    float4 forwardAndBlades = SceneValue(lensWord + LUDUS_REFERENCE_LENS_FORWARD_WORD);
    float forwardCosine = dot(inoutRay.DirectionWorld, forwardAndBlades.xyz);
    if (forwardCosine <= 0)
        return false;
    float2 lensSample = float2(RandomValue(pixel, sample, LUDUS_REFERENCE_LENS_FIRST_DIMENSION),
                               RandomValue(pixel, sample, LUDUS_REFERENCE_LENS_FIRST_DIMENSION + 1));
    float2 aperturePoint = SampleUnitAperture(uint(forwardAndBlades.w), lensSample) * axisXAndRadius.w;
    float3 lensOffsetWorld = axisXAndRadius.xyz * aperturePoint.x + axisYAndInverseFocus.xyz * aperturePoint.y;
    float3 slopeWorld = inoutRay.DirectionWorld / forwardCosine - lensOffsetWorld * axisYAndInverseFocus.w;
    float3 originWorld = inoutRay.OriginWorld + lensOffsetWorld;
    float distanceScale = forwardCosine * length(slopeWorld);
    if (IsWithinWorld(originWorld) == false || isfinite(distanceScale) == false)
        return false;
    inoutRay.OriginWorld = originWorld;
    inoutRay.DirectionWorld = NormalizeOrZero(slopeWorld);
    inoutRay.MinimumDistanceWorld *= distanceScale;
    inoutRay.MaximumDistanceWorld = (Sampling.z & INFINITE_FAR_FLAG) == 0
                                        ? inoutRay.MaximumDistanceWorld * distanceScale
                                        : inoutRay.MaximumDistanceWorld + axisXAndRadius.w;
    return isfinite(inoutRay.MaximumDistanceWorld);
}
bool GenerateCameraRay(uint pixel, uint sample, out Ray outRay)
{
    uint firstProbeWord = asuint(Options.w);
    if (firstProbeWord != 0)
    {
        uint probeWord = firstProbeWord - 1 + LUDUS_REFERENCE_PROBE_RAY_WORDS * pixel;
        outRay.OriginWorld = SceneValue(probeWord).xyz;
        outRay.DirectionWorld = SceneValue(probeWord + 1).xyz;
        outRay.MinimumDistanceWorld = 0;
        outRay.MaximumDistanceWorld = Options.x;
        return true;
    }
    outRay.OriginWorld = 0;
    outRay.DirectionWorld = 0;
    outRay.MinimumDistanceWorld = 0;
    outRay.MaximumDistanceWorld = 0;
    bool isCentered = (Sampling.z & CENTER_RAYS_FLAG) != 0;
    float jitterX = isCentered == true ? .5 : RandomValue(pixel, sample, 0);
    float jitterY = isCentered == true ? .5 : RandomValue(pixel, sample, 1);
    float clipX = 2 * (float(pixel % Dimensions.x) + jitterX) / float(Dimensions.x) - 1;
    float clipY = 1 - 2 * (float(pixel / Dimensions.x) + jitterY) / float(Dimensions.y);
    float nearClipZ = (Sampling.z & REVERSE_Z_FLAG) != 0 ? 1 : 0;
    // The ray is built about the eye and translated last, as the CPU oracle's CameraRay: a world-space ClipToWorld
    // of a camera far from the origin with a centimetre near plane loses pixel-scale directions to its eye * w
    // terms (issue #1761). A pinhole ray points at its far-plane point, whose cancelling w only scales the offset.
    float4 nearHomogeneousEye = mul(ClipToEye, float4(clipX, clipY, nearClipZ, 1));
    float4 farHomogeneousEye = mul(ClipToEye, float4(clipX, clipY, 1 - nearClipZ, 1));
    if (all(isfinite(nearHomogeneousEye)) == false || all(isfinite(farHomogeneousEye)) == false ||
        nearHomogeneousEye.w == 0)
        return false;
    float3 nearPositionEye = nearHomogeneousEye.xyz / nearHomogeneousEye.w;
    bool isOrthographic = CameraPositionWorld.w != 0;
    float3 originEye = isOrthographic == true ? nearPositionEye : float3(0);
    float3 originWorld = CameraPositionWorld.xyz + originEye;
    float3 directionWorld;
    float3 farPositionEye = 0;
    if (farHomogeneousEye.w == 0)
    {
        if ((Sampling.z & INFINITE_FAR_FLAG) == 0 || isOrthographic == true)
            return false;
        directionWorld = NormalizeOrZero(farHomogeneousEye.xyz);
    }
    else
    {
        farPositionEye = farHomogeneousEye.xyz / farHomogeneousEye.w;
        directionWorld = NormalizeOrZero(farPositionEye - originEye);
    }
    if (IsWithinWorld(originWorld) == false || all(directionWorld == 0))
        return false;
    float distanceWorld = 1;
    if (farHomogeneousEye.w != 0)
        distanceWorld = dot(farPositionEye - originEye, directionWorld);
    else if (all(BoundsMinimumWorld.xyz <= BoundsMaximumWorld.xyz))
    {
        float maximumWorld = 0;
        for (uint corner = 0; corner < 8; ++corner)
        {
            float3 cornerWorld = float3((corner & 1) != 0 ? BoundsMaximumWorld.x : BoundsMinimumWorld.x,
                                        (corner & 2) != 0 ? BoundsMaximumWorld.y : BoundsMinimumWorld.y,
                                        (corner & 4) != 0 ? BoundsMaximumWorld.z : BoundsMinimumWorld.z);
            maximumWorld = max(maximumWorld, length(cornerWorld - originWorld));
        }
        distanceWorld = maximumWorld * INFINITE_FAR_DISTANCE_SCALE + 1;
    }
    float minimumWorld = isOrthographic == true ? 0 : dot(nearPositionEye, directionWorld);
    if (isfinite(distanceWorld) == false || distanceWorld < 0 || minimumWorld < 0 || minimumWorld > distanceWorld)
        return false;
    outRay.OriginWorld = originWorld;
    outRay.DirectionWorld = directionWorld;
    outRay.MinimumDistanceWorld = minimumWorld;
    outRay.MaximumDistanceWorld = distanceWorld;
    return LensLayout.x == 0 ? true : BendCameraRay(pixel, sample, outRay);
}

// --- Sampling ---------------------------------------------------------------
// Mirrors ReferenceRandom: scope is the 32-bit pixel index, event the committed
// sample and dimensions follow LUDUS_PATH_RANDOM_* in renderer_gpu_preview_layout.h.
RandomAddress PixelRandomAddress(uint pixel, uint sample, uint dimension)
{
    return MakeRandomAddress(uint2(pixel, 0), sample, dimension);
}
float RandomValue(uint pixel, uint sample, uint dimension)
{
    return SampleRandomFloat01(Sampling.xy, PixelRandomAddress(pixel, sample, dimension));
}
// The resampled ReferenceLightSampling modes: sampler versions 2 and 3 and their 128 dimensions per bounce.
bool IsResampled()
{
    return (Sampling.z & RESAMPLED_LIGHT_FLAG) != 0;
}
// ReferenceMaterialProfile::MultipleScatteringGgx: GGX lobes add the Kulla-Conty compensation lobe.
bool IsMultipleScatteringProfile()
{
    return (Sampling.z & MULTIPLE_SCATTERING_FLAG) != 0;
}
// ReferenceVisibleNormalProposal::SphericalCap: directional GGX uses Dupuy and Benyoub's spherical-cap mapping.
bool UseSphericalCapVndf()
{
    return (Sampling.z & SPHERICAL_CAP_VNDF_FLAG) != 0;
}
// ReferenceLightSampling::ResampledFormFactor, sampler version 3: the approximate target and its frozen counts.
bool HasFormFactorTarget()
{
    return (Sampling.z & FORM_FACTOR_TARGET_FLAG) != 0;
}
uint GetRisCandidateCount()
{
    return HasFormFactorTarget() == true ? LUDUS_REFERENCE_FORM_FACTOR_RIS_CANDIDATE_COUNT
                                         : LUDUS_REFERENCE_RIS_CANDIDATE_COUNT;
}
uint GetRisNormalizationCount()
{
    return HasFormFactorTarget() == true ? LUDUS_REFERENCE_FORM_FACTOR_RIS_NORMALIZATION_CANDIDATE_COUNT
                                         : LUDUS_REFERENCE_RIS_NORMALIZATION_CANDIDATE_COUNT;
}
uint GetBounceDimension(uint depth, uint slot)
{
    uint stride = IsResampled() == true ? LUDUS_PATH_RANDOM_VERSION2_DIMENSIONS_PER_BOUNCE
                                        : LUDUS_PATH_RANDOM_DIMENSIONS_PER_BOUNCE;
    return LUDUS_PATH_RANDOM_FIRST_BOUNCE_DIMENSION + depth * stride + slot;
}
float PowerWeight(float pdf, float other)
{
    if (pdf <= 0)
        return 0;
    if (other <= 0)
        return 1;
    float maximum = max(pdf, other);
    float a = pdf / maximum;
    float b = other / maximum;
    return a * a / (a * a + b * b);
}
uint GetLightCount()
{
    return Counts.w - Tile.x + Counts.z + ((SurfaceLayout.w != 0 || HasPositiveComponent(Environment.xyz)) ? 1u : 0u);
}
// EvaluateTriangleLightPdf (CPU oracle): combine the PMF and area conversion in the frozen operation order.
float EvaluateTriangleLightPdf(uint triangle, float3 fromPositionWorld, float3 toPositionWorld, float selectionPmf)
{
    float3 deltaWorld = toPositionWorld - fromPositionWorld;
    float distanceSquared = dot(deltaWorld, deltaWorld);
    float cosine = abs(dot(GetGeometricNormalWorld(triangle), -NormalizeOrZero(deltaWorld)));
    float area = GetArea(triangle);
    if (selectionPmf <= 0 || area <= 0 || cosine <= 0)
        return 0;
    return selectionPmf * distanceSquared / (area * cosine);
}
// Emitter words hold the ascending triangle index in X and the inclusive integer
// power CDF in Y (BuildReferenceEmitterSelection).
uint GetEmitterTriangle(uint emitter)
{
    return sceneWords[Offsets.z + emitter].x;
}
uint GetEmitterCumulative(uint emitter)
{
    return sceneWords[Offsets.z + emitter].y;
}
// SelectReferenceEmitter: the emitter whose CDF interval contains value.
uint SelectEmitter(uint value)
{
    uint low = 0;
    uint high = Counts.z - 1;
    while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (GetEmitterCumulative(middle) <= value)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}
// FindReferenceEmitter: false when the triangle is not a light proposal.
bool FindEmitter(uint triangle, out uint outEmitter)
{
    outEmitter = 0;
    uint low = 0;
    uint high = Counts.z;
    while (low < high)
    {
        uint middle = low + (high - low) / 2;
        if (GetEmitterTriangle(middle) < triangle)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == Counts.z || GetEmitterTriangle(low) != triangle)
        return false;
    outEmitter = low;
    return true;
}
// P_E: the uniform category draw's share of mesh emitters.
float GetEmissiveCategoryProbability(uint lightCount)
{
    return lightCount == 0 ? 0 : float(Counts.z) / float(lightCount);
}
// GetReferenceEmitterProbability: the power CDF's probability of emitter `emitter`.
float GetEmitterProbability(uint emitter)
{
    uint total = Counts.z == 0 ? 0 : GetEmitterCumulative(Counts.z - 1);
    if (emitter >= Counts.z || total == 0)
        return 0;
    uint previous = emitter == 0 ? 0 : GetEmitterCumulative(emitter - 1);
    return float(GetEmitterCumulative(emitter) - previous) / float(total);
}
// ComputeEmitterSelection: the uniform category share times the CDF probability.
float GetEmitterSelection(uint emitter, uint lightCount)
{
    return GetEmitterProbability(emitter) * GetEmissiveCategoryProbability(lightCount);
}
// TryOffsetRayOrigin: project the reconstruction error onto the oriented geometric
// normal, then step each nonzero component one representable value outward.
bool TryOffsetOrigin(float3 positionWorld,
                     float3 errorWorld,
                     float3 geometricNormalWorld,
                     float3 directionWorld,
                     out float3 outPositionWorld)
{
    outPositionWorld = positionWorld;
    if (IsFiniteVector(positionWorld) == false || IsFiniteVector(errorWorld) == false || any(errorWorld < 0) ||
        IsUnit(geometricNormalWorld) == false || IsUnit(directionWorld) == false)
        return false;
    float3 normalWorld = dot(geometricNormalWorld, directionWorld) < 0 ? -geometricNormalWorld : geometricNormalWorld;
    float distanceWorld = dot(abs(normalWorld), errorWorld);
    for (uint axis = 0; axis < 3; ++axis)
    {
        float value = positionWorld[axis] + normalWorld[axis] * distanceWorld;
        if (normalWorld[axis] != 0)
        {
            if (value == 0)
                value = asfloat(MINIMUM_NORMAL_FLOAT_BITS | (normalWorld[axis] < 0 ? SIGN_BIT : 0u));
            else
                value = asfloat(asuint(value) + ((value > 0) == (normalWorld[axis] > 0) ? 1u : 0xffffffffu));
            if (abs(value) < MINIMUM_NORMAL_FLOAT)
                value = normalWorld[axis] > 0 ? MINIMUM_NORMAL_FLOAT : -MINIMUM_NORMAL_FLOAT;
        }
        if (isfinite(value) == false)
            return false;
        outPositionWorld[axis] = value;
    }
    return true;
}
float3 OffsetOrigin(float3 positionWorld, uint triangle, float3 directionWorld)
{
    float3 resultWorld;
    if (TryOffsetOrigin(positionWorld,
                        GetPositionErrorWorld(triangle),
                        GetGeometricNormalWorld(triangle),
                        directionWorld,
                        resultWorld) == false)
        return float3(MakeQuietNan(positionWorld.x), 0, 0);
    return resultWorld;
}

// --- Environment (environment.cpp) --------------------------------------------
float2 ComputeEnvironmentCoordinates(float3 directionWorld)
{
    float longitude = atan2(directionWorld.z, directionWorld.x) / (2 * PI);
    return float2(longitude - floor(longitude), atan2(length(directionWorld.xz), directionWorld.y) / PI);
}
float ComputeEnvironmentSolidAngle(uint row, uint width, uint height)
{
    // Subtractive cosine loses FP32 precision near poles; use the sine identity.
    return (2 * PI / float(width)) * 2 * sin(PI * (float(row) + .5) / float(height)) * sin(PI / (2 * float(height)));
}
// Matches EvaluateFilteredEnvironment in environment.cpp.
float3 EvaluateFilteredEnvironment(float2 coordinates, uint width, uint height)
{
    float x = coordinates.x * float(width) - 0.5;
    float y = clamp(coordinates.y * float(height) - 0.5, 0, float(height - 1));
    int lowerX = int(floor(x));
    uint left = lowerX < 0 ? width - 1 : uint(lowerX);
    uint right = left + 1 == width ? 0 : left + 1;
    uint top = uint(y);
    uint bottom = min(top + 1, height - 1);
    uint topRow = SurfaceLayout.w + top * width;
    uint bottomRow = SurfaceLayout.w + bottom * width;
    float fractionX = x - float(lowerX);
    float3 upper = lerp(SceneValue(topRow + left).xyz, SceneValue(topRow + right).xyz, fractionX);
    float3 lower = lerp(SceneValue(bottomRow + left).xyz, SceneValue(bottomRow + right).xyz, fractionX);
    return lerp(upper, lower, y - float(top));
}

// RGB radiance and solid-angle density of the frozen environment in one direction.
float4 EvaluateEnvironmentWorld(float3 directionWorld, bool shouldFilterRadiance)
{
    if (SurfaceLayout.w == 0)
        return float4(Environment.xyz, 1 / (4 * PI));
    uint width = asuint(SceneValue(SurfaceLayout.w - 1).x);
    uint height = asuint(SceneValue(SurfaceLayout.w - 1).y);
    float2 coordinates = ComputeEnvironmentCoordinates(directionWorld);
    if (shouldFilterRadiance == true)
    {
        // This lookup is for a primary miss, which always has unit MIS weight.
        return float4(EvaluateFilteredEnvironment(coordinates, width, height), 0);
    }
    uint2 cell = min(uint2(coordinates * float2(width, height)), uint2(width - 1, height - 1));
    uint pixel = cell.y * width + cell.x;
    float4 value = SceneValue(SurfaceLayout.w + pixel);
    float previous = pixel == 0 ? 0 : SceneValue(SurfaceLayout.w + pixel - 1).w;
    value.w = (value.w - previous) / ComputeEnvironmentSolidAngle(cell.y, width, height);
    return value;
}
float3 EvaluateReferenceNightSky(uint start, float3 directionWorld, float3 directionGalactic, float footprint)
{
    float peak = SceneValue(start + LUDUS_REFERENCE_SKY_SUN_RADIANCE).w;
    float3 radiance = peak > 0 ? EvaluateCelestialStars(directionGalactic, footprint, peak) : float3(0);
    uint count = uint(SceneValue(start + LUDUS_REFERENCE_SKY_LUNAR_LIGHT_WORLD).w);
    for (uint index = 0; index < count; ++index)
    {
        uint word = start + LUDUS_REFERENCE_SKY_PLANETS + index * LUDUS_REFERENCE_SKY_PLANET_WORDS;
        float weight = ComputePlanetPointWeight(directionWorld, SceneValue(word).xyz, footprint);
        radiance += SceneValue(word + 1).xyz * weight;
    }
    return radiance;
}

float3 EvaluateReferenceSky(uint start, float3 directionWorld)
{
    float4 up = SceneValue(start + LUDUS_REFERENCE_SKY_UP_WORLD);
    float zenithCosine = dot(directionWorld, up.xyz);
    if (zenithCosine < up.w)
    {
        return 0;
    }
    float4 moon = SceneValue(start + LUDUS_REFERENCE_SKY_MOON_WORLD);
    float4 sun = SceneValue(start + LUDUS_REFERENCE_SKY_SUN_WORLD);
    float sunChord = length(directionWorld - sun.xyz);
    float3 solarRadiance = SceneValue(start + LUDUS_REFERENCE_SKY_SUN_RADIANCE).xyz;
    float3 radiance;
    if (moon.w > 0 && length(directionWorld - moon.xyz) <= moon.w)
    {
        float4 lunarRadiance = SceneValue(start + LUDUS_REFERENCE_SKY_MOON_RADIANCE);
        float3 lunarLightWorld = SceneValue(start + LUDUS_REFERENCE_SKY_LUNAR_LIGHT_WORLD).xyz;
        radiance = lunarRadiance.xyz * EvaluateLunarPhase(directionWorld, moon.xyz, lunarLightWorld, lunarRadiance.w);
    }
    else if (sunChord <= sun.w && HasPositiveComponent(solarRadiance) == true)
    {
        radiance = solarRadiance * EvaluateSolarLimb(sunChord, sun.w);
    }
    else
    {
        float4 north = SceneValue(start + LUDUS_REFERENCE_SKY_GALACTIC_NORTH_WORLD);
        float4 center = SceneValue(start + LUDUS_REFERENCE_SKY_GALACTIC_CENTER_WORLD);
        float3 directionGalactic = directionWorld;
        if (north.w > 0)
        {
            directionGalactic = float3(dot(directionWorld, center.xyz),
                                       dot(directionWorld, cross(north.xyz, center.xyz)),
                                       dot(directionWorld, north.xyz));
        }
        radiance = EvaluateReferenceNightSky(start, directionWorld, directionGalactic, center.w);
    }
    const uint LAST_SAMPLE = LUDUS_REFERENCE_SKY_TRANSMITTANCE_SAMPLES - 1;
    float coordinate = sqrt(saturate((zenithCosine - up.w) / (1 - up.w))) * LAST_SAMPLE;
    uint lower = uint(coordinate);
    uint upper = min(lower + 1, LAST_SAMPLE);
    float3 transmittance = lerp(SceneValue(start + LUDUS_REFERENCE_SKY_TRANSMITTANCE + lower).xyz,
                                SceneValue(start + LUDUS_REFERENCE_SKY_TRANSMITTANCE + upper).xyz,
                                coordinate - float(lower));
    return radiance * transmittance;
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
        float2 radial = ComputeUnitAzimuth(latitude) * radius;
        outDirectionWorld = float3(radial, cosine);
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
    float longitudeTurns = (float(low % width) + (selector - previous) / probability) / float(width);
    float row = float(low / width);
    float cosine = lerp(cos(PI * row / float(height)), cos(PI * (row + 1) / float(height)), latitude);
    float radius = sqrt(max(0, 1 - cosine * cosine));
    float2 radial = ComputeUnitAzimuth(longitudeTurns) * radius;
    outDirectionWorld = float3(radial.x, cosine, radial.y);
    outRadiance = value.xyz;
    outPdf = probability / ComputeEnvironmentSolidAngle(low / width, width, height);
}

// --- Reflection model (reference_bsdf.cpp) -------------------------------------
struct Bsdf
{
    float3 BaseColor;
    float Metallic;
    float Roughness;
    MaterialModel Model;
    uint ProgramOffset;
    float3 Eta;
    float3 K;
    float Alpha;
    float AlphaV; // GGX bitangent width, or a CoatedConductor's substrate alpha.
    float4 TangentWorld;
    float CoatingEta;
    float CoatingThickness;
    // Measured index spectrum of a rough conductor lobe (GPU preview surface options word w), or None.
    ConductorSpectrum IndexSpectrum;
    bool IsViewerInside;
    // A skin exit point's white Lambertian lobe: the entry point's view direction rotated into the exit's frame
    // (TransportSubsurfaceView), whose Fresnel transmission with the light direction scales the lobe
    // (ComputeSubsurfaceTransmission). Zero for every other surface.
    float3 SubsurfaceViewWorld;
};
// IsOpticalSmoothConductor (reference_path.cpp): an optical capture reflects a smooth conductor as a mirror.
bool IsOpticalSmoothConductor(Bsdf bsdf)
{
    return HasOpticalConnections() == true && IsSmoothConductorModel(bsdf.Model, bsdf.Alpha, bsdf.AlphaV) == true;
}
MaterialProgramInputs MakeMaterialProgramInputs(Bsdf bsdf)
{
    MaterialProgramInputs inputs;
    inputs.BaseColor = bsdf.BaseColor;
    inputs.Roughness = bsdf.Roughness;
    inputs.Metallic = bsdf.Metallic;
    return inputs;
}
CoatingMaterial MakeCoatingMaterial(Bsdf bsdf)
{
    CoatingMaterial material;
    material.BaseColor = bsdf.BaseColor;
    material.Alpha = bsdf.Alpha;
    material.Eta = bsdf.CoatingEta;
    material.Thickness = bsdf.CoatingThickness;
    material.IsConductor = bsdf.Model == MaterialModel::CoatedConductor;
    material.ConductorAlpha = bsdf.AlphaV;
    material.ConductorEta = bsdf.Eta;
    material.ConductorK = bsdf.K;
    return material;
}
CoatingRandomContext MakeMaterialRandomContext(uint pixel, uint sample, uint depth)
{
    CoatingRandomContext random;
    random.Key = Sampling.xy;
    random.Address = MakeRandomAddress(uint2(pixel, 0), sample, depth);
    return random;
}
bool IsValidBsdf(Bsdf bsdf)
{
    return IsFiniteVector(bsdf.BaseColor) && all(bsdf.BaseColor >= 0) && all(bsdf.BaseColor <= 1) &&
           isfinite(bsdf.Metallic) && bsdf.Metallic >= 0 && bsdf.Metallic <= 1 && isfinite(bsdf.Roughness) &&
           bsdf.Roughness >= MINIMUM_ROUGHNESS && bsdf.Roughness <= 1;
}

bool HasDirectionalGgx(Bsdf bsdf)
{
    return (bsdf.Model == MaterialModel::Conductor || bsdf.Model == MaterialModel::AnisotropicMetal) &&
           bsdf.Alpha != bsdf.AlphaV;
}
float GetReferenceGgxAlpha(Bsdf bsdf)
{
    return bsdf.Model == MaterialModel::AnisotropicMetal ? bsdf.Alpha
                                                         : ComputeMaterialAlpha(bsdf.Model, bsdf.Roughness, bsdf.Alpha);
}
float GetReferenceGgxRotation(Bsdf bsdf)
{
    return bsdf.Model == MaterialModel::AnisotropicMetal ? bsdf.CoatingThickness * (2 * PI) : 0;
}
float GetSpecularProbability(Bsdf bsdf)
{
    return ComputeMaterialSpecularProbability(bsdf.Model, bsdf.Metallic);
}
// reference_bsdf.cpp's ComputeFresnelAverage: exact for Schlick's approximation, composite Simpson for conductors.
float3 ComputeFresnelAverage(Bsdf bsdf, float3 reflectance)
{
    if (HasRoughConductorLobe(bsdf.Model) == false)
        return reflectance + (float3(1) - reflectance) * (1 / SCHLICK_AVERAGE_DIVISOR);
    float3 sum = 0;
    float step = 1 / float(LUDUS_GGX_FRESNEL_AVERAGE_INTERVALS);
    for (uint node = 1; node <= LUDUS_GGX_FRESNEL_AVERAGE_INTERVALS; ++node)
    {
        float cosine = float(node) * step;
        float weight = node == LUDUS_GGX_FRESNEL_AVERAGE_INTERVALS ? 1 : (node % 2 == 1 ? SIMPSON_ODD_WEIGHT : 2);
        sum += ComputeConductorFresnelRgb(cosine, bsdf.Eta, bsdf.K) * (weight * 2 * cosine);
    }
    return sum * (step / SIMPSON_DIVISOR);
}
// reference_bsdf.cpp's EvaluateGgxCompensation: Kulla and Conty's lobe with the revised Fresnel multiplier.
float3 EvaluateGgxCompensation(float alpha, float viewCosine, float lightCosine, float3 fresnelAverage)
{
    float averageDeficit = LookupGgxAverageDeficit(alpha);
    float averageAlbedo = 1 - averageDeficit;
    if (averageDeficit <= LUDUS_GGX_MINIMUM_AVERAGE_DEFICIT)
        return 0;
    float lobe = (1 - LookupGgxDirectionalAlbedo(alpha, viewCosine)) *
                 (1 - LookupGgxDirectionalAlbedo(alpha, lightCosine)) / (PI * averageDeficit);
    return fresnelAverage * fresnelAverage * averageAlbedo / (float3(1) - fresnelAverage * averageDeficit) * lobe;
}
// reference_bsdf.cpp's GetVisibleNormalProbability: the profile cosine samples the deficit 1 - E(view).
float GetVisibleNormalProbability(Bsdf bsdf, float viewCosine)
{
    float specular = GetSpecularProbability(bsdf);
    if (IsMultipleScatteringProfile() == false || HasDirectionalGgx(bsdf) == true)
        return specular;
    return specular * LookupGgxDirectionalAlbedo(GetReferenceGgxAlpha(bsdf), viewCosine);
}
// Value and full mixture density, without the cosine. outSpecularValue receives the single-scattering GGX lobe's part
// of the value (EvaluateReferenceSpecularLobe in reference_bsdf.cpp), which polarimetric captures scatter.
// Out of line like ReadTexel: its inlined copies at every connection and next-event site were the next-largest
// duplicated code in the optical kernels.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED float4 EvaluateBsdfAndSpecularLobe(Bsdf bsdf,
                                                                        float3 normalWorld,
                                                                        float3 viewWorld,
                                                                        float3 lightWorld,
                                                                        CoatingRandomContext random,
                                                                        out float3 outSpecularValue)
{
    outSpecularValue = 0;
    if (IsCoatedModel(bsdf.Model) == true)
    {
        CoatingEvaluation evaluated =
            EvaluateCoating(MakeCoatingMaterial(bsdf), normalWorld, viewWorld, lightWorld, random);
        return float4(evaluated.Value, evaluated.Pdf);
    }

    float nv = dot(normalWorld, viewWorld);
    float nl = dot(normalWorld, lightWorld);
    if (nv <= 0 || nl <= 0 || IsDielectricModel(bsdf.Model) == true)
        return 0;
    if (bsdf.Model == MaterialModel::ProjectBrdf)
        return EvaluateProjectBrdf(bsdf.BaseColor, bsdf.Roughness, bsdf.Eta, bsdf.K, nv, nl);
    if (bsdf.Model == MaterialModel::Program)
        return EvaluateMaterialProgram(bsdf.ProgramOffset,
                                       MakeMaterialProgramInputs(bsdf),
                                       normalWorld,
                                       viewWorld,
                                       lightWorld);
    bool isMix = bsdf.Model == MaterialModel::DiffuseConductorMix;
    if (bsdf.Model == MaterialModel::Diffuse || (isMix == true && bsdf.Metallic == 0))
    {
        float3 diffuse = bsdf.BaseColor / PI;
        if (any(bsdf.SubsurfaceViewWorld != 0) == true)
            diffuse *= ComputeSubsurfaceTransmission(bsdf.SubsurfaceViewWorld, lightWorld);
        return float4(diffuse, nl / PI);
    }
    float3 halfWorld = NormalizeOrZero(viewWorld + lightWorld);
    float vh = clamp(dot(viewWorld, halfWorld), 0, 1);
    float alpha = GetReferenceGgxAlpha(bsdf);
    float alphaSquared = alpha * alpha;
    float distribution = ComputeGgxNormalDistribution(normalWorld, halfWorld, alphaSquared);
    float lambdaView = sqrt(nv * nv * (1 - alphaSquared) + alphaSquared);
    float lambdaLight = sqrt(nl * nl * (1 - alphaSquared) + alphaSquared);
    float visibility = .5 / max(nl * lambdaView + nv * lambdaLight, SMITH_DENOMINATOR_FLOOR);
    float specularPdf = distribution / (2 * (nv + lambdaView));
    if (HasDirectionalGgx(bsdf) == true)
    {
        float3 terms = ComputeDirectionalGgxWorld(float2(alpha, bsdf.AlphaV),
                                                  normalWorld,
                                                  bsdf.TangentWorld,
                                                  GetReferenceGgxRotation(bsdf),
                                                  viewWorld,
                                                  lightWorld,
                                                  halfWorld);
        distribution = terms.x;
        visibility = terms.y;
        specularPdf = terms.z;
    }
    float3 reflectance = bsdf.Model == MaterialModel::AnisotropicMetal
                             ? bsdf.BaseColor
                             : float3(DIELECTRIC_REFLECTANCE) * (1 - bsdf.Metallic) + bsdf.BaseColor * bsdf.Metallic;
    float oneMinus = 1 - vh;
    float square = oneMinus * oneMinus;
    float3 fresnel = reflectance + (float3(1) - reflectance) * (square * square * oneMinus);
    bool isConductor = bsdf.Model == MaterialModel::Conductor;
    if (HasRoughConductorLobe(bsdf.Model) == true)
        fresnel = ComputeConductorFresnelRgb(vh, bsdf.Eta, bsdf.K);
    float diffuseFraction =
        isConductor == true || bsdf.Model == MaterialModel::AnisotropicMetal ? 0 : 1 - bsdf.Metallic;
    // Adding the zero compensation of SingleScattering keeps that profile's values unchanged.
    float3 compensation = 0;
    if (IsMultipleScatteringProfile() == true && HasDirectionalGgx(bsdf) == false)
        compensation = EvaluateGgxCompensation(alpha, nv, nl, ComputeFresnelAverage(bsdf, reflectance));
    float3 value = fresnel * (distribution * visibility) + compensation +
                   bsdf.BaseColor * (float3(1) - fresnel) * (diffuseFraction / PI);
    float probability = GetSpecularProbability(bsdf);
    float visibleNormalProbability = GetVisibleNormalProbability(bsdf, nv);
    outSpecularValue = fresnel * (distribution * visibility);
    if (isMix == true)
    {
        outSpecularValue = fresnel * (distribution * visibility * probability);
        value = fresnel * (distribution * visibility * probability) + compensation * probability +
                bsdf.BaseColor * ((1 - probability) / PI);
    }
    return float4(value, visibleNormalProbability * specularPdf + (1 - visibleNormalProbability) * nl / PI);
}
float4 EvaluateBsdf(Bsdf bsdf, float3 normalWorld, float3 viewWorld, float3 lightWorld, CoatingRandomContext random)
{
    float3 specularValue;
    return EvaluateBsdfAndSpecularLobe(bsdf, normalWorld, viewWorld, lightWorld, random, specularValue);
}
// SampleReferenceBsdf; returns zero for an ordinary null proposal.
float3 SampleBsdfDirection(Bsdf bsdf, float3 normalWorld, float3 viewWorld, float3 samples)
{
    if (bsdf.Model == MaterialModel::Program)
        return SampleMaterialProgramDirection(bsdf.ProgramOffset,
                                              MakeMaterialProgramInputs(bsdf),
                                              normalWorld,
                                              viewWorld,
                                              samples);
    if (bsdf.Model == MaterialModel::ProjectBrdf)
        return SampleProjectBrdfDirection(bsdf.Roughness, bsdf.Eta, bsdf.K, normalWorld, viewWorld, samples);
    if (dot(normalWorld, viewWorld) <= 0)
        return 0;
    float3 axisXWorld =
        NormalizeOrZero(cross(abs(normalWorld.z) < BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), normalWorld));
    float3 axisYWorld = cross(normalWorld, axisXWorld);
    float radius = sqrt(samples.y);
    float2 disk = ComputeUnitAzimuth(samples.z) * radius;
    float diskX = disk.x;
    float diskY = disk.y;
    if (HasDirectionalGgx(bsdf) == true)
    {
        if (UseSphericalCapVndf() == true)
            return SampleDirectionalGgxSphericalCapReflection(float2(bsdf.Alpha, bsdf.AlphaV),
                                                              normalWorld,
                                                              bsdf.TangentWorld,
                                                              GetReferenceGgxRotation(bsdf),
                                                              viewWorld,
                                                              samples.yz);
        return SampleDirectionalGgxReflection(float2(bsdf.Alpha, bsdf.AlphaV),
                                              normalWorld,
                                              bsdf.TangentWorld,
                                              GetReferenceGgxRotation(bsdf),
                                              viewWorld,
                                              float2(diskX, diskY));
    }
    float3 directionWorld;
    if (samples.x >= GetVisibleNormalProbability(bsdf, dot(normalWorld, viewWorld)))
        directionWorld = axisXWorld * diskX + axisYWorld * diskY + normalWorld * sqrt(max(0, 1 - samples.y));
    else
    {
        float3 viewTangent =
            float3(dot(viewWorld, axisXWorld), dot(viewWorld, axisYWorld), dot(viewWorld, normalWorld));
        float alpha = GetReferenceGgxAlpha(bsdf);
        float3 stretchedTangent = NormalizeOrZero(float3(alpha * viewTangent.x, alpha * viewTangent.y, viewTangent.z));
        float tangentLength = stretchedTangent.x * stretchedTangent.x + stretchedTangent.y * stretchedTangent.y;
        float3 firstTangent = tangentLength > 0
                                  ? float3(-stretchedTangent.y, stretchedTangent.x, 0) / sqrt(tangentLength)
                                  : float3(1, 0, 0);
        float3 secondTangent = cross(stretchedTangent, firstTangent);
        float blend = .5 * (1 + stretchedTangent.z);
        float warpedY = (1 - blend) * sqrt(max(0, 1 - diskX * diskX)) + blend * diskY;
        float3 hemisphereTangent = firstTangent * diskX + secondTangent * warpedY +
                                   stretchedTangent * sqrt(max(0, 1 - diskX * diskX - warpedY * warpedY));
        float3 halfTangent = NormalizeOrZero(
            float3(alpha * hemisphereTangent.x, alpha * hemisphereTangent.y, max(0, hemisphereTangent.z)));
        float3 halfWorld = axisXWorld * halfTangent.x + axisYWorld * halfTangent.y + normalWorld * halfTangent.z;
        directionWorld = halfWorld * (2 * dot(viewWorld, halfWorld)) - viewWorld;
    }
    directionWorld = NormalizeOrZero(directionWorld);
    return dot(normalWorld, directionWorld) > 0 ? directionWorld : float3(0);
}
// ApplyReferenceNormal: authored tangents when present, otherwise the UV-derived frame.
float3 ApplySurfaceNormal(uint triangle, uint instance, float3 normalWorld, float3 normalTangent, float u, float v)
{
    float4 authoredWorld = InterpolateTriangle(triangle, 10, u, v);
    if (asuint(SurfaceValue(instance, 7).z) != 0 && abs(authoredWorld.w) > .5)
    {
        float3 tangentWorld = authoredWorld.xyz - normalWorld * dot(normalWorld, authoredWorld.xyz);
        if (dot(tangentWorld, tangentWorld) <= 0)
            return normalWorld;
        tangentWorld = NormalizeOrZero(tangentWorld);
        float3 bitangentWorld = cross(normalWorld, tangentWorld) * (authoredWorld.w < 0 ? -1 : 1);
        return NormalizeOrZero(tangentWorld * normalTangent.x + bitangentWorld * normalTangent.y +
                               normalWorld * normalTangent.z);
    }
    float2 uvScale = SurfaceValue(instance, 3).xy;
    float4 firstUv = TriangleValue(triangle, 6);
    float2 lastUv = TriangleValue(triangle, 7).xy;
    float3 originWorld = TriangleValue(triangle, 0).xyz;
    return ApplyNormalWorld(normalWorld,
                            normalTangent,
                            TriangleValue(triangle, 1).xyz - originWorld,
                            TriangleValue(triangle, 2).xyz - originWorld,
                            (firstUv.zw - firstUv.xy) * uvScale,
                            (lastUv - firstUv.xy) * uvScale);
}

// --- Transport (PrepareReferenceVertex) -----------------------------------------
struct PathSample
{
    float3 Emission;
    float3 Direct;
    float3 Indirect;
    uint Status;
    uint Failure;
    uint MediumInside; // Medium inside count (0 or 1) at the current vertex; see reference_medium.slang.
    // ReferenceOpticalSpectrum::Visible: the path's sampled vacuum wavelength in nanometres; zero for RGB transport.
    float WavelengthNanometers;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    // ReferenceOpticalPolarization::Polarimetric: the camera measurement's Stokes covector, scattered back through
    // every vertex so far (wave_polarization.slang).
    WavePolarization Polarization;
#endif
};
// A polarimetric measurement that waits for its light connection: under the conducting edge model the connection's
// Jones matrix acts on the measurement before the light measures it (QueueShadow's litOrNull in reference_path.cpp).
// The vectors are a WavePolarization's, which geometric kernels do not declare; IsPending is false there.
struct ReferencePendingMeasurement
{
    bool IsPending;
    float4 Covector;
    float3 AxisWorld;
    float3 PropagationWorld;
};
ReferencePendingMeasurement MakeNoPendingMeasurement()
{
    ReferencePendingMeasurement pending = (ReferencePendingMeasurement)0;
    pending.IsPending = false;
    return pending;
}
// SelectReferenceLight in reference_path.cpp owns the same category and CDF draws.
enum ReferenceLightChoiceKind : uint
{
    None,
    Analytic,
    Triangle,
    ResampledTriangles,
    Environment,
    Invalid,
};
struct ReferenceLightChoice
{
    ReferenceLightChoiceKind Kind;
    uint Index;
    float SelectionPmf;
};
struct ReferenceIncidentLight
{
    float3 DirectionWorld;
    float3 Radiance;
    float3 PositionWorld;
    float3 ErrorWorld;
    float3 NormalWorld;
    float DistanceWorld;
    float EnvironmentPdfSolidAngle;
    // A directional light's or the environment's declared coherence width in metres; zero for every other source.
    float CoherenceWidthWorld;
    bool IsDelta;
    bool HasFiniteEndpoint;
    bool HasFailed;
};
struct LightProposal
{
    float3 DirectionWorld;
    float3 Radiance;
    float3 PositionWorld;
    float3 ErrorWorld;
    float3 NormalWorld;
    float DistanceWorld;
    float Pdf;
    // The distant source's declared coherence width in metres (ReferenceIncidentLight::CoherenceWidthWorld).
    float CoherenceWidthWorld;
    bool IsDelta;
    bool HasFiniteEndpoint;
    // A resampled mode drew the emissive category; the vertex resamples an emitter itself.
    bool IsEmissiveCategory;
    // ReferenceOpticalPathSampling::Bidirectional: the proposal's finite light endpoint, from which a light subpath
    // could also start, and its emissive triangle (NO_TRIANGLE for an analytic light).
    bool HasLightEndpoint;
    uint EndpointTriangle;
};
void MarkInvalid(inout PathSample inoutPath, uint depth, uint failure)
{
    if (inoutPath.Failure == LUDUS_REFERENCE_FAILURE_NONE)
        inoutPath.Failure = failure;
    inoutPath.Status |= LUDUS_REFERENCE_INVALID_FLAG | (depth << LUDUS_REFERENCE_DEPTH_SHIFT);
}
void CountQuery(inout PathSample inoutPath, bool isVisibility)
{
    inoutPath.Status += isVisibility == true ? 1u << LUDUS_REFERENCE_VISIBILITY_SHIFT : 1u;
}
// AddTransport: primary emission, first-surface direct, then later transport.
/// True for a ReferenceOpticalSpectrum::Visible path; always false in a geometric kernel, which samples no wavelength.
bool IsSpectralPath(PathSample path)
{
    return HasOpticalConnections() == true && path.WavelengthNanometers > 0;
}
// A ReferenceOpticalSpectrum::Visible path carries one sampled wavelength (reference_path.cpp cites Section 3 of the
// wave-tracing paper): its authored RGB factors are uplifted to their spectral values at that wavelength, in every
// channel, and the camera's sensor reads its spectral radiance. RGB paths keep both unchanged.
float3 ProjectSpectrum(PathSample path, float3 linearRgb)
{
    return IsSpectralPath(path) == true ? float3(EvaluateUpliftedSpectrum(linearRgb, path.WavelengthNanometers))
                                        : linearRgb;
}
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
// Vacuum wavelength of the path's optical connections, in world metres: the declared one, scaled by a spectral path's
// sampled wavelength relative to the light that the declared wavelength belongs to.
float GetOpticalWavelengthWorld(PathSample path)
{
    return path.WavelengthNanometers > 0
               ? Options.y * (path.WavelengthNanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS)
               : Options.y;
}
// ReferenceOpticalConnection::UtdEdgeDiffraction, FraunhoferEdgeDiffraction or UtdMultipleEdgeDiffraction, else the
// angular-spectrum lattice.
WaveConnectionOperator GetWaveConnectionOperator()
{
    if ((Sampling.z & UTD_MULTIPLE_EDGE_CONNECTION_FLAG) != 0)
        return WaveConnectionOperator::UtdMultipleEdgeDiffraction;
    return (Sampling.z & UTD_CONNECTION_FLAG) != 0
               ? WaveConnectionOperator::UtdEdgeDiffraction
               : ((Sampling.z & FRAUNHOFER_CONNECTION_FLAG) != 0 ? WaveConnectionOperator::FraunhoferEdgeDiffraction
                                                                 : WaveConnectionOperator::AngularSpectrum);
}
// ReferenceOpticalEdgeBoundary::Conducting (reference_path.cpp's IsConductingEdge).
bool IsConductingEdge()
{
    return HasOpticalConnections() == true && (Sampling.z & CONDUCTING_EDGE_FLAG) != 0;
}
// A resolved optical connection's Jones matrix in the transverse frame of AxisXWorld about its light end
// (ReferenceOpticalTransmission in reference_path.cpp); IsPolarizing is false for a scalar connection.
struct ReferenceOpticalJones
{
    bool IsPolarizing;
    WaveJonesMatrix Jones;
    float3 AxisXWorld;
};
// The Jones matrix of a connection's isotropic `field` and `anisotropy` in the frame of axisXWorld.
ReferenceOpticalJones MakeReferenceOpticalJones(float2 field, WaveJonesAnisotropy anisotropy, float3 axisXWorld)
{
    ReferenceOpticalJones result = (ReferenceOpticalJones)0;
    result.IsPolarizing = dot(anisotropy.Linear, anisotropy.Linear) > 0 ||
                          dot(anisotropy.Diagonal, anisotropy.Diagonal) > 0 ||
                          dot(anisotropy.Rotation, anisotropy.Rotation) > 0;
    result.Jones.Isotropic = field;
    result.Jones.Linear = anisotropy.Linear;
    result.Jones.Diagonal = anisotropy.Diagonal;
    result.Jones.Rotation = anisotropy.Rotation;
    result.AxisXWorld = axisXWorld;
    return result;
}
// The unpolarized power of a connection: |field|^2 for a scalar one, else its Jones matrix's power.
float GetReferenceOpticalPower(ReferenceOpticalJones jones)
{
    float power = dot(jones.Jones.Isotropic, jones.Jones.Isotropic);
    if (jones.IsPolarizing == true)
        power += dot(jones.Jones.Linear, jones.Jones.Linear) + dot(jones.Jones.Diagonal, jones.Jones.Diagonal) +
                 dot(jones.Jones.Rotation, jones.Jones.Rotation);
    return power;
}
// The power of a relayed connection's field, or false after marking the path: an operator failure records its cause
// and a relay whose media disagree records OpticalInterface (ResolveOpticalRelayTransmission in reference_path.cpp).
bool TryResolveRelayTransmission(inout PathSample inoutPath,
                                 uint depth,
                                 WaveQuery status,
                                 bool isAdmitted,
                                 ReferenceOpticalJones jones,
                                 out float outTransmission)
{
    outTransmission = 0;
    if (status != WaveQuery::Ready)
    {
        if (status != WaveQuery::Invalid)
            inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
        MarkInvalid(inoutPath,
                    depth,
                    status == WaveQuery::Capacity
                        ? LUDUS_REFERENCE_FAILURE_OPTICAL_REGION_CAPACITY
                        : (status == WaveQuery::Invalid ? LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT
                                                        : LUDUS_REFERENCE_FAILURE_OPTICAL_PROPAGATION_CAPACITY));
        return false;
    }
    if (isAdmitted == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_OPTICAL_INTERFACE);
        return false;
    }
    float transmission = GetReferenceOpticalPower(jones);
    if (isfinite(transmission) == false || transmission < 0)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
        return false;
    }
    outTransmission = transmission;
    return true;
}
// ReferenceOpticalPolarization::Polarimetric (reference_path.cpp's IsPolarimetric).
bool IsPolarimetric()
{
    return HasOpticalConnections() == true && (Sampling.z & POLARIZATION_FLAG) != 0;
}
// One of the polarizer words after the packed scene (renderer_reference_layout.h).
float4 GetPolarizerWord(uint word)
{
    return SceneValue(asuint(BoundsMaximumWorld.w) - 1 + word);
}
// MeasureReferenceEmission: the measured fraction of a light's emission; one for scalar captures.
float MeasureReferenceEmission(WavePolarization polarization)
{
    if (IsPolarimetric() == false)
        return 1;
    float4 polarizer = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_LIGHT_WORD);
    float ellipticity = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_ELLIPTICITY_WORD).y;
    return polarizer.w > 0 ? MeasureWaveEllipticalPolarizer(polarization, polarizer.xyz, ellipticity)
                           : MeasureWaveUnpolarized(polarization);
}
// MeasureReferenceConnectedEmission: the measurement carried back through the connection's Jones matrix to the light;
// the state itself unless the connection polarizes a polarimetric capture.
float MeasureReferenceConnectedEmission(WavePolarization polarization, ReferenceOpticalJones jones)
{
    if (jones.IsPolarizing == false || IsPolarimetric() == false)
        return MeasureReferenceEmission(polarization);
    WavePolarization connected = polarization;
    if (ScatterWaveJonesPolarization(connected, jones.Jones, jones.AxisXWorld) <= 0)
        return 0;
    return MeasureReferenceEmission(connected);
}
// Wait with the measurement `lit` for the light connection when the conducting edge model may polarize it.
ReferencePendingMeasurement MakePendingMeasurement(WavePolarization lit)
{
    ReferencePendingMeasurement pending = (ReferencePendingMeasurement)0;
    pending.IsPending = true;
    pending.Covector = lit.Covector;
    pending.AxisWorld = lit.AxisWorld;
    pending.PropagationWorld = lit.PropagationWorld;
    return pending;
}
// GetReferenceWaveIndex (reference_bsdf.cpp): the complex index of the GGX lobe's Fresnel term; a rough conductor
// lobe's measured IndexSpectrum at a spectral path's wavelength, otherwise the RGB fallback.
float2 GetReferenceWaveIndex(Bsdf bsdf, float wavelengthNanometers)
{
    if (HasRoughConductorLobe(bsdf.Model) == true && bsdf.IndexSpectrum != ConductorSpectrum::None &&
        wavelengthNanometers > 0)
        return ComputeConductorSpectrumIndex(bsdf.IndexSpectrum, wavelengthNanometers);
    if (HasRoughConductorLobe(bsdf.Model) == true)
        return float2((bsdf.Eta.x + bsdf.Eta.y + bsdf.Eta.z) * CHANNEL_MEAN_WEIGHT,
                      (bsdf.K.x + bsdf.K.y + bsdf.K.z) * CHANNEL_MEAN_WEIGHT);
    float3 reflectance = bsdf.Model == MaterialModel::AnisotropicMetal
                             ? bsdf.BaseColor
                             : float3(DIELECTRIC_REFLECTANCE) * (1 - bsdf.Metallic) + bsdf.BaseColor * bsdf.Metallic;
    return ConvertWaveReflectanceToIndex((reflectance.x + reflectance.y + reflectance.z) * CHANNEL_MEAN_WEIGHT);
}
// ScatterReferenceBsdfPolarization (reference_path.cpp): a rough event of value `value`, whose single-scattering GGX
// lobe's part specularValue has the half vector's Fresnel Mueller matrix at the path's wavelength in nanometres
// (zero for RGB transport); the rest depolarizes.
void ScatterReferenceBsdfPolarization(inout WavePolarization inoutState,
                                      Bsdf bsdf,
                                      float3 viewWorld,
                                      float3 lightWorld,
                                      float3 value,
                                      float3 specularValue,
                                      float wavelengthNanometers)
{
    float3 halfWorld = NormalizeOrZero(viewWorld + lightWorld);
    float4 mueller = float4(1, 0, 1, 0);
    float weight = 0;
    float total = value.x + value.y + value.z;
    if (total > 0)
    {
        weight = (specularValue.x + specularValue.y + specularValue.z) / total;
        mueller =
            MakeWaveConductorMueller(dot(viewWorld, halfWorld), GetReferenceWaveIndex(bsdf, wavelengthNanometers));
    }
    ScatterWavePolarization(inoutState, -lightWorld, halfWorld, mueller, weight);
}
#endif
void AddTransport(inout PathSample inoutPath, float3 spectralContribution, uint depth, bool isEmission)
{
    float3 contribution = IsSpectralPath(inoutPath) == true
                              ? ConvertSpectralRadiance(spectralContribution.x, inoutPath.WavelengthNanometers)
                              : spectralContribution;
    if (isEmission == true && depth == 0)
        inoutPath.Emission += contribution;
    else if ((isEmission == true && depth == 1) || (isEmission == false && depth == 0))
        inoutPath.Direct += contribution;
    else
        inoutPath.Indirect += contribution;
}
bool HasValidTransport(PathSample path)
{
    return IsValidContribution(path.Emission) && IsValidContribution(path.Direct) && IsValidContribution(path.Indirect);
}
ReferenceLightChoice MakeReferenceLightChoice(ReferenceLightChoiceKind kind, uint index, float selectionPmf)
{
    ReferenceLightChoice result;
    result.Kind = kind;
    result.Index = index;
    result.SelectionPmf = selectionPmf;
    return result;
}
// Draw a light at selectionDimension, and an emissive triangle from the power CDF at emitterDimension.
ReferenceLightChoice SelectReferenceLightAt(uint pixel,
                                            uint sample,
                                            uint lightCount,
                                            uint selectionDimension,
                                            uint emitterDimension,
                                            bool canResample)
{
    if (lightCount == 0)
        return (ReferenceLightChoice)0;
    uint selected;
    if (TrySampleRandomBounded(Sampling.xy,
                               PixelRandomAddress(pixel, sample, selectionDimension),
                               lightCount,
                               selected) == false)
        return MakeReferenceLightChoice(ReferenceLightChoiceKind::Invalid, 0, 0);
    float uniformPmf = 1 / float(lightCount);
    uint remainingAnalyticLights = Counts.w - Tile.x;
    if (selected < remainingAnalyticLights)
        return MakeReferenceLightChoice(ReferenceLightChoiceKind::Analytic, selected + Tile.x, uniformPmf);
    if (selected - remainingAnalyticLights >= Counts.z)
        return MakeReferenceLightChoice(ReferenceLightChoiceKind::Environment, 0, uniformPmf);
    if (IsResampled() == true && canResample == true)
        return MakeReferenceLightChoice(ReferenceLightChoiceKind::ResampledTriangles,
                                        0,
                                        GetEmissiveCategoryProbability(lightCount));

    uint total = GetEmitterCumulative(Counts.z - 1);
    if (total == 0)
        return (ReferenceLightChoice)0; // No emitter carries power.
    uint value;
    if (TrySampleRandomBounded(Sampling.xy, PixelRandomAddress(pixel, sample, emitterDimension), total, value) == false)
        return MakeReferenceLightChoice(ReferenceLightChoiceKind::Invalid, 0, 0);
    uint emitter = SelectEmitter(value);
    return MakeReferenceLightChoice(ReferenceLightChoiceKind::Triangle,
                                    emitter,
                                    GetEmitterSelection(emitter, lightCount));
}
ReferenceLightChoice SelectReferenceLight(uint pixel, uint sample, uint depth, uint lightCount)
{
    return SelectReferenceLightAt(pixel,
                                  sample,
                                  lightCount,
                                  GetBounceDimension(depth, LUDUS_PATH_RANDOM_LIGHT_SELECTION_SLOT),
                                  GetBounceDimension(depth, EMITTER_SLOT),
                                  true);
}
// Uniform direction in the disk of a directional light of positive angular radius; reference_path.cpp
// SampleDirectionalDisk owns the derivation, the PBRT 4e §A.5.4 attribution and the same operation order. The
// incident radiance carries E * 2 / (1 + cos r), so the disk keeps the light's illuminance at normal incidence. The
// direction draws dimensions `first` and `first + 1`.
void SampleDirectionalDisk(uint pixel,
                           uint sample,
                           uint first,
                           float angularRadius,
                           inout ReferenceIncidentLight inoutResult)
{
    float3 axisWorld = inoutResult.DirectionWorld;
    float firstSample = RandomValue(pixel, sample, first);
    float secondSample = RandomValue(pixel, sample, first + 1);
    float halfSine = sin(0.5 * angularRadius);
    float oneMinusCosMaximum = 2 * halfSine * halfSine;
    float oneMinusCos = firstSample * oneMinusCosMaximum;
    float sine = sqrt(max(0, oneMinusCos * (2 - oneMinusCos)));
    float angle = 2 * PI * secondSample;
    float3 axisXWorld =
        NormalizeOrZero(cross(abs(axisWorld.z) < BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), axisWorld));
    float3 axisYWorld = cross(axisWorld, axisXWorld);
    inoutResult.DirectionWorld =
        axisXWorld * (sine * cos(angle)) + axisYWorld * (sine * sin(angle)) + axisWorld * (1 - oneMinusCos);
    inoutResult.Radiance *= 2 / (2 - oneMinusCosMaximum);
}
// EvaluateAnalyticIncidentLight with a directional light's disk direction drawn from dimensions diskFirstDimension and
// the next (EvaluateDirectionalIncidentLight in reference_path.cpp); the direction does not depend on positionWorld.
ReferenceIncidentLight
EvaluateAnalyticIncidentLightAt(uint pixel, uint sample, uint diskFirstDimension, uint lightIndex, float3 positionWorld)
{
    ReferenceIncidentLight result = (ReferenceIncidentLight)0;
    uint light = SurfaceLayout.y + lightIndex * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
    float4 colorAndKind = SceneValue(light);
    float4 positionAndRangeWorld = SceneValue(light + 1);
    float4 directionAndOuterWorld = SceneValue(light + 2);
    uint kind = uint(colorAndKind.w);
    // A disk is still estimated only by light sampling: no BSDF-sampled path reaches it, so it takes no MIS weight.
    result.IsDelta = true;
    result.Radiance = colorAndKind.xyz;
    if (kind == DIRECTIONAL_LIGHT)
    {
        result.DirectionWorld = -directionAndOuterWorld.xyz;
        result.DistanceWorld = Options.x;
        result.CoherenceWidthWorld = SceneValue(light + LUDUS_GRAPH_LIGHT_SOURCE_WORD).x;
        float angularRadius = SceneValue(light + LUDUS_GRAPH_LIGHT_SOURCE_WORD).w;
        if (angularRadius > 0)
            SampleDirectionalDisk(pixel, sample, diskFirstDimension, angularRadius, result);
        return result;
    }
    float3 deltaWorld = positionAndRangeWorld.xyz - positionWorld;
    float square = dot(deltaWorld, deltaWorld);
    if (square <= 0)
    {
        result.HasFailed = true;
        return result;
    }
    result.DistanceWorld = sqrt(square);
    result.DirectionWorld = deltaWorld / result.DistanceWorld;
    result.PositionWorld = positionAndRangeWorld.xyz;
    result.HasFiniteEndpoint = true;
    if (result.DistanceWorld >= positionAndRangeWorld.w || result.DistanceWorld > Options.x)
    {
        result.Radiance = 0;
        return result;
    }
    float ratio = result.DistanceWorld / positionAndRangeWorld.w;
    float window = max(0, 1 - ratio * ratio * ratio * ratio);
    float angular = 1;
    if (kind == SPOT_LIGHT)
    {
        float cosine = dot(directionAndOuterWorld.xyz, -result.DirectionWorld);
        float t = clamp((cosine - directionAndOuterWorld.w) /
                            (SceneValue(light + LUDUS_GRAPH_LIGHT_SOURCE_WORD).x - directionAndOuterWorld.w),
                        0,
                        1);
        angular = t * t;
    }
    if (kind == AREA_ONE_SIDED_LIGHT || kind == AREA_TWO_SIDED_LIGHT)
    {
        float emitterCosine = dot(directionAndOuterWorld.xyz, -result.DirectionWorld);
        angular = kind == AREA_TWO_SIDED_LIGHT ? abs(emitterCosine) : max(emitterCosine, 0);
    }
    result.Radiance *= window * window * angular / max(square, NEAR_LIGHT_SQUARED_DISTANCE_FLOOR);
    return result;
}
ReferenceIncidentLight
EvaluateAnalyticIncidentLight(uint pixel, uint sample, uint depth, uint lightIndex, float3 positionWorld)
{
    return EvaluateAnalyticIncidentLightAt(pixel,
                                           sample,
                                           LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION +
                                               LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS * depth,
                                           lightIndex,
                                           positionWorld);
}
// Barycentric (u, v) of the area-uniform point that the two unit draws select on a triangle.
float2 SampleTriangleBarycentric(float first, float second)
{
    float root = sqrt(first);
    float u = root * (1 - second);
    return float2(u, root - u);
}
// The incident proposal of emitter `emitter` at `barycentric`, seen from positionWorld.
ReferenceIncidentLight EvaluateTriangleIncidentLight(uint emitter, float2 barycentric, float3 positionWorld)
{
    ReferenceIncidentLight result = (ReferenceIncidentLight)0;
    uint triangle = GetEmitterTriangle(emitter);
    float u = barycentric.x;
    float v = barycentric.y;
    result.PositionWorld = GetPositionWorld(triangle, u, v);
    float3 deltaWorld = result.PositionWorld - positionWorld;
    result.DistanceWorld = length(deltaWorld);
    if (result.DistanceWorld <= 0)
    {
        result.HasFailed = true;
        return result;
    }
    result.DirectionWorld = deltaWorld / result.DistanceWorld;
    result.ErrorWorld = GetPositionErrorWorld(triangle);
    result.NormalWorld = GetOrientedGeometricNormalWorld(triangle, u, v);
    result.HasFiniteEndpoint = true;
    uint instance = GetInstance(triangle);
    float2 uv = GetTexcoordUv(triangle, u, v);
    if ((IsEmissionTwoSided(instance) == true || dot(result.NormalWorld, -result.DirectionWorld) > 0) &&
        result.DistanceWorld <= Options.x && IsOpaque(instance, uv, GetVertexAlpha(triangle, u, v)) == true)
        result.Radiance = SampleEmission(instance, uv);
    return result;
}
ReferenceIncidentLight
SampleTriangleIncidentLight(uint pixel, uint sample, uint depth, uint emitter, float3 positionWorld)
{
    return EvaluateTriangleIncidentLight(
        emitter,
        SampleTriangleBarycentric(
            RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT)),
            RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_SECOND_SLOT))),
        positionWorld);
}
// The environment's incident proposal for the unit draws `first` and `second`, independent of the receiver.
ReferenceIncidentLight SampleEnvironmentIncidentLightAt(float first, float second)
{
    ReferenceIncidentLight result = (ReferenceIncidentLight)0;
    SampleEnvironmentWorld(first, second, result.DirectionWorld, result.Radiance, result.EnvironmentPdfSolidAngle);
    result.DistanceWorld = Options.x;
    // The environment's coherence width sits in the luminaire header after the light records.
    result.CoherenceWidthWorld = SceneValue(SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS).y;
    return result;
}
ReferenceIncidentLight SampleEnvironmentIncidentLight(uint pixel, uint sample, uint depth)
{
    return SampleEnvironmentIncidentLightAt(
        RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT)),
        RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_SECOND_SLOT)));
}
ReferenceIncidentLight
SampleReferenceIncidentLight(uint pixel, uint sample, uint depth, ReferenceLightChoice choice, float3 positionWorld)
{
    switch (choice.Kind)
    {
        case ReferenceLightChoiceKind::Analytic:
            return EvaluateAnalyticIncidentLight(pixel, sample, depth, choice.Index, positionWorld);
        case ReferenceLightChoiceKind::Triangle:
            return SampleTriangleIncidentLight(pixel, sample, depth, choice.Index, positionWorld);
        case ReferenceLightChoiceKind::Environment:
            return SampleEnvironmentIncidentLight(pixel, sample, depth);
        default:
            return (ReferenceIncidentLight)0;
    }
}
float ComputeEnvironmentLightPdf(float conditionalPdf, uint lightCount)
{
    return lightCount == 0 ? 0 : conditionalPdf / float(lightCount);
}
float EvaluateSampledLightProbability(ReferenceLightChoice choice,
                                      ReferenceIncidentLight incident,
                                      float3 positionWorld,
                                      uint lightCount)
{
    if (choice.Kind == ReferenceLightChoiceKind::Invalid || incident.HasFailed == true)
        return -1;
    switch (choice.Kind)
    {
        case ReferenceLightChoiceKind::Analytic:
            return choice.SelectionPmf; // Unit conditional mass for a deterministic incident event.
        case ReferenceLightChoiceKind::Triangle:
            return EvaluateTriangleLightPdf(GetEmitterTriangle(choice.Index),
                                            positionWorld,
                                            incident.PositionWorld,
                                            choice.SelectionPmf);
        case ReferenceLightChoiceKind::Environment:
            return ComputeEnvironmentLightPdf(incident.EnvironmentPdfSolidAngle, lightCount);
        default:
            return 0;
    }
}
// Keep source choice and incident evaluation local to the direct-light proposal.
// Inlining the split proposal into TracePath regressed the resampled L6 parity fixture on Metal.
// The proposal of `incident` for `choice` at positionWorld.
LightProposal
MakeLightProposal(ReferenceLightChoice choice, ReferenceIncidentLight incident, float3 positionWorld, uint lightCount)
{
    LightProposal result;
    result.DirectionWorld = incident.DirectionWorld;
    result.Radiance = incident.Radiance;
    result.PositionWorld = incident.PositionWorld;
    result.ErrorWorld = incident.ErrorWorld;
    result.NormalWorld = incident.NormalWorld;
    result.DistanceWorld = incident.DistanceWorld;
    result.CoherenceWidthWorld = incident.CoherenceWidthWorld;
    result.Pdf = EvaluateSampledLightProbability(choice, incident, positionWorld, lightCount);
    result.IsDelta = incident.IsDelta;
    result.HasFiniteEndpoint = incident.HasFiniteEndpoint;
    result.IsEmissiveCategory = choice.Kind == ReferenceLightChoiceKind::ResampledTriangles;
    result.HasLightEndpoint =
        incident.HasFiniteEndpoint == true &&
        (choice.Kind == ReferenceLightChoiceKind::Analytic || choice.Kind == ReferenceLightChoiceKind::Triangle);
    result.EndpointTriangle =
        choice.Kind == ReferenceLightChoiceKind::Triangle ? GetEmitterTriangle(choice.Index) : NO_TRIANGLE;
    return result;
}
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
// ReferenceOpticalLightSampling::WaveTerms (SampleWaveLightPoint in reference_path.cpp, which owns the attribution and
// declared proposal): redraw emitter `emitter`'s classical point `classical` by wave-aware rejection over the
// single-edge UTD terms of the straight connection from the triangle's centroid to positionWorld. outDensityRatio is
// the drawn point's density relative to the classical one; a model without rejection keeps the classical point and
// ratio one.
ReferenceIncidentLight SampleWaveLightPoint(uint pixel,
                                            uint sample,
                                            uint depth,
                                            uint emitter,
                                            float3 positionWorld,
                                            float wavelengthWorld,
                                            ReferenceIncidentLight classical,
                                            out float outDensityRatio)
{
    outDensityRatio = 1;
    uint triangle = GetEmitterTriangle(emitter);
    WaveSamplingModel model = MakeWaveLightSamplingModel((SceneContext)0,
                                                         TriangleValue(triangle, 0).xyz,
                                                         TriangleValue(triangle, 1).xyz,
                                                         TriangleValue(triangle, 2).xyz,
                                                         positionWorld,
                                                         wavelengthWorld);
    if (IsWaveSamplingRejecting(model) == false)
        return classical;
    uint first = LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION + LUDUS_WAVE_SAMPLING_DIMENSIONS * depth;
    float2 barycentric = SampleTriangleBarycentric(
        RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT)),
        RandomValue(pixel, sample, GetBounceDimension(depth, LUDUS_PATH_RANDOM_INCIDENT_SECOND_SLOT)));
    // Trial 0 tests the classical point; trial k draws its point from first + 3k - 2 and first + 3k - 1 and tests it
    // with first + 3k (LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS). The last trial is taken without a test.
    bool isAccepted = false;
    for (uint trial = 0; trial < LUDUS_WAVE_SAMPLING_TRIALS; ++trial)
    {
        if (isAccepted == false)
        {
            uint test = first + LUDUS_WAVE_SAMPLING_TRIAL_DIMENSIONS * trial;
            if (trial > 0)
                barycentric = SampleTriangleBarycentric(RandomValue(pixel, sample, test - 2),
                                                        RandomValue(pixel, sample, test - 1));
            isAccepted = trial + 1 == LUDUS_WAVE_SAMPLING_TRIALS ||
                         RandomValue(pixel, sample, test) < EvaluateWaveSamplingAcceptance(model, barycentric);
        }
    }
    outDensityRatio = EvaluateWaveSamplingDensityRatio(model, barycentric);
    return EvaluateTriangleIncidentLight(emitter, barycentric, positionWorld);
}
#endif
// The wavelength of next-event estimation's wave-aware light point at `depth`, or zero for the classical point: only
// ReferenceOpticalLightSampling::WaveTerms samples it, and only where no light-vertex connection or light subpath
// (hasCompetingLightSubpaths, HasCompetingLightSubpaths in reference_path.cpp) competes.
float GetWaveLightSamplingWavelengthWorld(PathSample path,
                                          uint depth,
                                          bool isPreviousSpecular,
                                          bool hasCompetingLightSubpaths)
{
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (HasOpticalConnections() == true && (Sampling.z & WAVE_LIGHT_SAMPLING_FLAG) != 0 &&
        ((Sampling.z & BIDIRECTIONAL_FLAG) == 0 || depth == 0 || isPreviousSpecular == true) &&
        ((Sampling.z & LIGHT_SUBPATHS_FLAG) == 0 || hasCompetingLightSubpaths == false))
        return GetOpticalWavelengthWorld(path);
#endif
    return 0;
}
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED LightProposal
SampleLight(uint pixel, uint sample, uint depth, float3 positionWorld, float waveWavelengthWorld)
{
    uint lightCount = GetLightCount();
    ReferenceLightChoice choice = SelectReferenceLight(pixel, sample, depth, lightCount);
    ReferenceIncidentLight incident = SampleReferenceIncidentLight(pixel, sample, depth, choice, positionWorld);
    float densityRatio = 1;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (waveWavelengthWorld > 0 && choice.Kind == ReferenceLightChoiceKind::Triangle &&
        EvaluateSampledLightProbability(choice, incident, positionWorld, lightCount) > 0)
        incident = SampleWaveLightPoint(pixel,
                                        sample,
                                        depth,
                                        choice.Index,
                                        positionWorld,
                                        waveWavelengthWorld,
                                        incident,
                                        densityRatio);
#endif
    LightProposal proposal = MakeLightProposal(choice, incident, positionWorld, lightCount);
    proposal.Pdf *= densityRatio;
    return proposal;
}
// First coherence dimension of `slot` at `depth` (LUDUS_REFERENCE_COHERENCE_* in renderer_reference_layout.h).
uint GetCoherenceDimension(uint depth, uint slot)
{
    return LUDUS_REFERENCE_COHERENCE_FIRST_DIMENSION + LUDUS_REFERENCE_COHERENCE_DIMENSIONS * depth + slot;
}
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
// One plane wave of a distant source's Gaussian Schell-model ensemble for a declared coherence width, tilted by the two
// dimensions from `first` (SampleReferenceCoherenceDirection in reference_path.cpp).
float3 SampleReferenceCoherenceDirection(uint pixel,
                                         uint sample,
                                         float3 towardLightWorld,
                                         float coherenceWidthWorld,
                                         uint first)
{
    if (coherenceWidthWorld <= 0)
        return towardLightWorld;
    return SampleDistantCoherenceDirection(
        towardLightWorld,
        ComputeDistantCoherenceDeviation(coherenceWidthWorld, Options.y),
        float2(RandomValue(pixel, sample, first), RandomValue(pixel, sample, first + 1)));
}
#endif
// Dielectric triangles that one delta-light shadow segment may cross.
static const uint MAX_SHADOW_INTERFACES = LUDUS_REFERENCE_MAX_SHADOW_INTERFACES;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS == 0
// TryPreparePaneNormal (reference_pane_shadow.cpp): the pane's shading normal on the side of viewWorld, as
// TryPrepareSurface shades a camera path's hit. False for an invalid surface-map texel.
bool TryPreparePaneNormal(uint triangle, float u, float v, float3 viewWorld, out float3 outNormalWorld)
{
    float3 geometricNormalWorld = GetOrientedGeometricNormalWorld(triangle, u, v);
    float3 shadingNormalWorld = NormalizeOrZero(InterpolateTriangle(triangle, 3, u, v).xyz);
    if (all(shadingNormalWorld == float3(0)) == true)
    {
        shadingNormalWorld = geometricNormalWorld;
    }
    outNormalWorld = 0;
    uint instance = GetInstance(triangle);
    float4 surfaceMap = SurfaceValue(instance, 6);
    if (asuint(surfaceMap.w) != 0)
    {
        float4 parametersTexel = SampleImage(instance, SURFACE_IMAGE, GetTexcoordUv(triangle, u, v));
        if (all(isfinite(parametersTexel)) == false || any(parametersTexel < float4(0.0)) == true ||
            any(parametersTexel > float4(1.0)) == true)
        {
            return false;
        }
        SurfaceParameters parameters = DecodeSurfaceParameters(parametersTexel,
                                                               SurfaceValue(instance, 0).w,
                                                               SurfaceValue(instance, 1).x,
                                                               surfaceMap.x);
        shadingNormalWorld = ApplySurfaceNormal(triangle, instance, shadingNormalWorld, parameters.NormalTangent, u, v);
    }
    outNormalWorld = dot(geometricNormalWorld, viewWorld) < 0 ? -shadingNormalWorld : shadingNormalWorld;
    return true;
}
MaterialModel GetTriangleModel(uint triangle)
{
    return MaterialModel(asuint(SurfaceValue(GetInstance(triangle), LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD).w));
}
// Cross the dielectric triangle that `hit` found on a delta light's shadow segment (AdvanceReferencePaneWalk).
// outTransmittance is a thin pane's, one for solid glass, and negative on the far side of a pane's shading normal,
// where SampleDielectric scatters nothing. outNext continues behind the triangle; no distance remains once it reaches
// the light. False reports an invalid segment. Out of line: every light sample's shadow segment reaches it.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool TryCrossShadowInterface(Hit hit,
                                                                  MaterialModel model,
                                                                  Ray shadow,
                                                                  float3 lightWorld,
                                                                  bool hasFiniteEndpoint,
                                                                  out Ray outNext,
                                                                  out float outTransmittance)
{
    outNext = shadow;
    outTransmittance = 1;
    if (model == MaterialModel::ThinDielectric)
    {
        float3 normalWorld;
        if (TryPreparePaneNormal(hit.Triangle, hit.U, hit.V, -shadow.DirectionWorld, normalWorld) == false)
        {
            return false;
        }
        float cosine = dot(normalWorld, -shadow.DirectionWorld);
        float index = SurfaceValue(GetInstance(hit.Triangle), LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD).x;
        outTransmittance = cosine > 0 ? 1 - ComputeThinDielectricReflectance(cosine, index) : -1;
    }
    float3 originWorld;
    if (TryOffsetOrigin(GetPositionWorld(hit.Triangle, hit.U, hit.V),
                        GetPositionErrorWorld(hit.Triangle),
                        GetGeometricNormalWorld(hit.Triangle),
                        shadow.DirectionWorld,
                        originWorld) == false)
    {
        return false;
    }
    outNext.OriginWorld = originWorld;
    outNext.MaximumDistanceWorld = shadow.MaximumDistanceWorld - hit.DistanceWorld;
    if (hasFiniteEndpoint == true)
    {
        // A finite light keeps its exact endpoint, excluded by one representable step as on the first query.
        float3 deltaWorld = lightWorld - originWorld;
        float distanceWorld = length(deltaWorld);
        // The offset passed a light that lies on the pane.
        outNext.MaximumDistanceWorld = dot(deltaWorld, shadow.DirectionWorld) > 0 ? NextFloatDown(distanceWorld) : 0;
        if (outNext.MaximumDistanceWorld > 0)
        {
            outNext.DirectionWorld = deltaWorld / distanceWorld;
        }
    }
    return true;
}
#endif
// TraceReferenceShadow (reference_pane_shadow.cpp), which cites the source and declares the contract: the fraction of a
// light sample that its shadow segment carries. An any-hit query decides ordinary shadows. No BSDF-sampled path reaches
// a delta light, so when glass is on its segment, nearest-hit queries follow it straight through thin panes; an opaque
// surface or solid glass still blocks it. One traversal serves both kinds of query, because each inlined copy enlarges
// every kernel. False reports an invalid segment or, with CAPACITY_FLAG in outStatus, an exceeded traversal stack.
bool TryTraceShadow(Ray shadow,
                    uint receiverTriangle,
                    float3 lightWorld,
                    bool isDelta,
                    bool hasFiniteEndpoint,
                    out float outTransmittance,
                    out uint outStatus)
{
    outTransmittance = 0;
    outStatus = 0;
    float product = 1;
    bool hasSolidGlass = false;
    uint excludedTriangle = receiverTriangle;
    // Query 0 is the any-hit query. Query i + 1 looks for the blocker behind i crossed interfaces.
    for (uint query = 0; query <= MAX_SHADOW_INTERFACES + 1; ++query)
    {
        Hit hit = TraceSceneExcluding(shadow, query == 0, uint2(excludedTriangle, NO_TRIANGLE));
        if (hit.HasExceededStack == true)
        {
            outStatus = LUDUS_REFERENCE_CAPACITY_FLAG;
            return false;
        }
        bool hasReachedLight = hit.Triangle == NO_TRIANGLE;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS == 0
        if (hasReachedLight == false && isDelta == true)
        {
            MaterialModel model = GetTriangleModel(hit.Triangle);
            if (IsDielectricModel(model) == false)
            {
                return true;
            }
            if (query == 0)
            {
                continue;
            }
            if (query > MAX_SHADOW_INTERFACES)
            {
                outStatus = LUDUS_REFERENCE_GLASS_BLOCKED_FLAG;
                return true;
            }
            Ray next;
            float transmittance;
            if (TryCrossShadowInterface(hit, model, shadow, lightWorld, hasFiniteEndpoint, next, transmittance) ==
                false)
            {
                return false;
            }
            if (transmittance < 0)
            {
                return true;
            }
            product *= transmittance;
            hasSolidGlass = hasSolidGlass == true || model != MaterialModel::ThinDielectric;
            shadow = next;
            excludedTriangle = hit.Triangle;
            hasReachedLight = shadow.MaximumDistanceWorld <= 0;
            if (hasReachedLight == false)
            {
                continue;
            }
        }
#endif
        if (hasReachedLight == true && hasSolidGlass == true)
        {
            outStatus = LUDUS_REFERENCE_GLASS_BLOCKED_FLAG;
        }
        else if (hasReachedLight == true)
        {
            outTransmittance = product;
        }
        return true;
    }
    return true;
}
// Trace one shadow segment for an accepted proposal; false reports an invalid ray. A distant proposal's declared
// coherence width tilts its optical connection by the two dimensions from coherenceDimension (GetCoherenceDimension
// of the proposal's vertex: TracePath traces the shadow segment after its depth advanced).
bool TraceProposal(inout PathSample inoutPath,
                   LightProposal proposal,
                   uint triangle,
                   float3 positionWorld,
                   uint pixel,
                   uint sample,
                   uint depth,
                   uint coherenceDimension,
                   ReferencePendingMeasurement pending,
                   out float3 outTransmission)
{
    outTransmission = 0;
    Ray shadow;
    shadow.OriginWorld = OffsetOrigin(positionWorld, triangle, proposal.DirectionWorld);
    shadow.DirectionWorld = proposal.DirectionWorld;
    shadow.MinimumDistanceWorld = 0;
    shadow.MaximumDistanceWorld = proposal.DistanceWorld;
    float3 endWorld = proposal.PositionWorld;
    if (proposal.HasFiniteEndpoint == true)
    {
        if (proposal.IsDelta == false && TryOffsetOrigin(proposal.PositionWorld,
                                                         proposal.ErrorWorld,
                                                         proposal.NormalWorld,
                                                         -shadow.DirectionWorld,
                                                         endWorld) == false)
            return false;
        float3 deltaWorld = endWorld - shadow.OriginWorld;
        float distanceWorld = length(deltaWorld);
        if (distanceWorld <= 0 || isfinite(distanceWorld) == false)
            return false;
        shadow.DirectionWorld = deltaWorld / distanceWorld;
        shadow.MaximumDistanceWorld = NextFloatDown(distanceWorld);
    }
    if (IsWithinWorld(shadow.OriginWorld) == false)
        return false;
    CountQuery(inoutPath, true);
    // The light endpoint's medium follows from the receiver's and the crossings between them.
    uint inside = inoutPath.MediumInside;
    float3 mediumTransmittance;
    if (AttenuateMediumSegment(shadow.OriginWorld,
                               shadow.DirectionWorld,
                               shadow.MaximumDistanceWorld,
                               false,
                               inside,
                               mediumTransmittance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
        return false;
    }
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (HasOpticalConnections() == true)
    {
        float3 towardLightWorld = shadow.DirectionWorld;
        if (proposal.HasFiniteEndpoint == false)
            towardLightWorld = SampleReferenceCoherenceDirection(pixel,
                                                                 sample,
                                                                 towardLightWorld,
                                                                 proposal.CoherenceWidthWorld,
                                                                 coherenceDimension);
        float2 field;
        WaveJonesAnisotropy anisotropy;
        float3 axisXWorld;
        WaveQuery status = EvaluateReferenceWaveBoundaryConnection(proposal.HasFiniteEndpoint,
                                                                   endWorld,
                                                                   shadow.OriginWorld,
                                                                   towardLightWorld,
                                                                   shadow.MaximumDistanceWorld,
                                                                   GetOpticalWavelengthWorld(inoutPath),
                                                                   GetWaveConnectionOperator(),
                                                                   IsConductingEdge(),
                                                                   field,
                                                                   anisotropy,
                                                                   axisXWorld);
        if (status != WaveQuery::Ready)
        {
            if (status != WaveQuery::Invalid)
            {
                inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
                MarkInvalid(inoutPath,
                            depth,
                            status == WaveQuery::Capacity ? LUDUS_REFERENCE_FAILURE_OPTICAL_REGION_CAPACITY
                                                          : LUDUS_REFERENCE_FAILURE_OPTICAL_PROPAGATION_CAPACITY);
            }
            return false;
        }
        float waveTransmission = dot(field, field);
        if (IsConductingEdge() == true)
        {
            ReferenceOpticalJones jones = MakeReferenceOpticalJones(field, anisotropy, axisXWorld);
            waveTransmission = GetReferenceOpticalPower(jones);
            if (pending.IsPending == true && isfinite(waveTransmission) == true && waveTransmission >= 0)
            {
                WavePolarization lit;
                lit.Covector = pending.Covector;
                lit.AxisWorld = pending.AxisWorld;
                lit.PropagationWorld = pending.PropagationWorld;
                outTransmission =
                    mediumTransmittance * (waveTransmission * MeasureReferenceConnectedEmission(lit, jones));
                return true;
            }
        }
        // A medium attenuates the connection along its straight segment.
        outTransmission = mediumTransmittance * waveTransmission;
        return isfinite(waveTransmission) == true && waveTransmission >= 0;
    }
#endif
    // Light geometry must not occlude its own sampled emission. A delta light has no geometry.
    if (proposal.HasFiniteEndpoint == true && proposal.IsDelta == false)
    {
        shadow.MaximumDistanceWorld = ComputeSurfaceEndpointLimit(shadow.MaximumDistanceWorld);
    }
    float transmittance;
    uint status;
    bool isValidSegment = TryTraceShadow(shadow,
                                         triangle,
                                         proposal.PositionWorld,
                                         proposal.IsDelta,
                                         proposal.HasFiniteEndpoint,
                                         transmittance,
                                         status);
    inoutPath.Status |= status;
    if (isValidSegment == true)
    {
        outTransmission = mediumTransmittance * transmittance;
    }
    return isValidSegment;
}
// --- Resampled emitter light (reference_light_sampling.cpp) ----------------------
bool EvaluateDirectProposal(inout PathSample inoutPath,
                            LightProposal proposal,
                            Bsdf bsdf,
                            float3 throughput,
                            float3 scatteringNormalWorld,
                            float3 normalWorld,
                            float3 viewWorld,
                            uint pixel,
                            uint sample,
                            uint depth,
                            out ReferencePendingMeasurement outPending,
                            out float3 outContribution)
{
    outContribution = 0;
    outPending = MakeNoPendingMeasurement();
    float cosine = dot(normalWorld, proposal.DirectionWorld);
    if ((proposal.Pdf > 0 && HasPositiveComponent(proposal.Radiance) == true && cosine > 0 &&
         dot(scatteringNormalWorld, proposal.DirectionWorld) > 0) == false)
        return true;
    if (IsValidBsdf(bsdf) == false || IsUnit(normalWorld) == false || IsUnit(viewWorld) == false ||
        IsUnit(proposal.DirectionWorld) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
        return false;
    }
    float3 specularValue;
    float4 evaluation = EvaluateBsdfAndSpecularLobe(bsdf,
                                                    normalWorld,
                                                    viewWorld,
                                                    proposal.DirectionWorld,
                                                    MakeMaterialRandomContext(pixel, sample, depth),
                                                    specularValue);
    if (IsFiniteVector(evaluation.xyz) == false || isfinite(evaluation.w) == false || evaluation.w < 0)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
        return false;
    }
    float weight =
        proposal.IsDelta == true || HasOpticalConnections() == true ? 1 : PowerWeight(proposal.Pdf, evaluation.w);
    outContribution = throughput * ProjectSpectrum(inoutPath, evaluation.xyz) *
                      ProjectSpectrum(inoutPath, proposal.Radiance) * (cosine * weight / proposal.Pdf);
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (IsPolarimetric() == true)
    {
        WavePolarization lit = inoutPath.Polarization;
        ScatterReferenceBsdfPolarization(lit,
                                         bsdf,
                                         viewWorld,
                                         proposal.DirectionWorld,
                                         evaluation.xyz,
                                         specularValue,
                                         inoutPath.WavelengthNanometers);
        // The conducting edge model's connection may polarize: its measurement waits for the connection.
        if (IsConductingEdge() == true)
            outPending = MakePendingMeasurement(lit);
        else
            outContribution *= MeasureReferenceEmission(lit);
    }
#endif
    if (IsValidContribution(outContribution) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
        return false;
    }
    return true;
}
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th ed.,
// §§12.3 and 12.6, https://pbr-book.org/4ed/Light_Sources/Distant_Lights and
// https://pbr-book.org/4ed/Light_Sources/Light_Sampling. The directional estimate uses its
// own draw and visibility ray, independent of the finite and environment proposals.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool TraceDirectionalLight(inout PathSample inoutPath,
                                                                uint pixel,
                                                                uint sample,
                                                                uint depth,
                                                                uint triangle,
                                                                float3 positionWorld,
                                                                Bsdf bsdf,
                                                                float3 throughput,
                                                                float3 scatteringNormalWorld,
                                                                float3 normalWorld,
                                                                float3 viewWorld)
{
    uint selected = 0;
    if (Tile.x > 1 &&
        TrySampleRandomBounded(Sampling.xy,
                               PixelRandomAddress(pixel, sample, LUDUS_REFERENCE_DIRECTIONAL_FIRST_DIMENSION + depth),
                               Tile.x,
                               selected) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    ReferenceIncidentLight incident = EvaluateAnalyticIncidentLight(pixel, sample, depth, selected, positionWorld);
    if (incident.HasFailed == true || IsValidContribution(incident.Radiance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    LightProposal proposal = (LightProposal)0;
    proposal.DirectionWorld = incident.DirectionWorld;
    proposal.Radiance = incident.Radiance;
    proposal.DistanceWorld = incident.DistanceWorld;
    proposal.IsDelta = true;
    proposal.Pdf = 1 / float(Tile.x);
    float3 contribution;
    ReferencePendingMeasurement pending;
    if (EvaluateDirectProposal(inoutPath,
                               proposal,
                               bsdf,
                               throughput,
                               scatteringNormalWorld,
                               normalWorld,
                               viewWorld,
                               pixel,
                               sample,
                               depth,
                               pending,
                               contribution) == false)
        return false;
    if (HasPositiveComponent(contribution) == false)
        return true;
    float3 transmission;
    if (TraceProposal(inoutPath,
                      proposal,
                      triangle,
                      positionWorld,
                      pixel,
                      sample,
                      depth,
                      GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT),
                      pending,
                      transmission) == false)
    {
        MarkInvalid(inoutPath,
                    depth,
                    (inoutPath.Status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0
                        ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                        : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
        return false;
    }
    if (HasPositiveComponent(transmission) == true)
        AddTransport(inoutPath, contribution * transmission, depth, false);
    return true;
}
// The resampled ReferenceLightSampling modes replace the power-CDF emitter draw of the emissive category: RIS over the
// power CDF with the LTC target (exact, or approximate for ResampledFormFactor), then one projected-solid-angle and
// one LTC sample of the selected triangle under clamped optimal MIS, each with its own shadow ray. The
// scene-independent pieces are in reference_light_sampling.slang.

// SelectReferenceEmissiveTriangle: one bounded draw over the CDF total; false without emitted power or for an
// exhausted bounded draw.
bool TrySelectEmissiveTriangle(uint pixel, uint sample, uint dimension, out uint outTriangle, out float outPmf)
{
    outTriangle = NO_TRIANGLE;
    outPmf = 0;
    uint total = Counts.z == 0 ? 0 : GetEmitterCumulative(Counts.z - 1);
    uint value;
    if (total == 0 ||
        TrySampleRandomBounded(Sampling.xy, PixelRandomAddress(pixel, sample, dimension), total, value) == false)
        return false;
    uint emitter = SelectEmitter(value);
    outTriangle = GetEmitterTriangle(emitter);
    outPmf = GetEmitterProbability(emitter);
    return true;
}
// EvaluateReferenceEmissiveTriangleSelectionPmf: zero when the triangle is not an emitter.
float EvaluateEmissiveTriangleSelectionPmf(uint triangle)
{
    uint emitter;
    return FindEmitter(triangle, emitter) == true ? GetEmitterProbability(emitter) : 0;
}

// One emissive triangle evaluated for one receiver and prepared for both light techniques.
struct EmitterTarget
{
    ReferenceTriangleLight Light;
    // (c_0, c_1) from the exact integrals: Peters' MIS coefficients.
    float2 Coefficients;
    // p-hat as the sampler version evaluates it: the coefficients' sum for version 2, the approximate integrals'
    // coefficients for version 3. Zero for a one-sided emitter seen from behind.
    float Target;
};

// TryLoadEmitter: the luminance of the emitter's constant emission factor towards the receiver.
float GetEmitterLuminanceTowards(ReferenceReceiverFrame frame, uint triangle)
{
    uint instance = GetInstance(triangle);
    // Zero only when no point of the triangle emits towards the receiver; the emitter-hit test orients each point.
    if (IsEmissionTwoSided(instance) == false && CanTriangleFace(triangle, frame.PositionWorld) == false)
        return 0;
    return ComputeReferenceLuminance(max(SurfaceValue(instance, 4).xyz, float3(0)));
}

// TryApproximateEmitterTarget: sampler version 3's p-hat for an emitter with positive emission.
bool TryApproximateEmitterTarget(ReferenceReceiverFrame frame,
                                 uint triangle,
                                 float emissionLuminance,
                                 out float outTarget)
{
    outTarget = 0;
    float2 integrals;
    if (TryApproximateReferenceTriangleIntegrals(frame,
                                                 TriangleValue(triangle, 0).xyz,
                                                 TriangleValue(triangle, 1).xyz,
                                                 TriangleValue(triangle, 2).xyz,
                                                 integrals) == false)
        return false;
    float target = emissionLuminance * frame.DiffuseAlbedoLuminance * integrals.x +
                   emissionLuminance * frame.SpecularAlbedoLuminance * integrals.y;
    if (IsFiniteBits(target) == false)
        return false;
    outTarget = target;
    return true;
}

// TryEvaluateEmitterTarget, for the selected emitter and BSDF hits. The constant emission factor bounds textured
// emission from above, so the target needs no texture lookup. False for a nonfinite polygon, coefficient or target.
// Thanks to the Slang authors, core module noinline attribute reference:
// https://docs.shader-slang.org/en/latest/external/core-module-reference/attributes/noinline.html
// One copy of the two unrolled polygon preparations serves every site.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool
TryEvaluateEmitterTarget(ReferenceReceiverFrame frame, uint triangle, out EmitterTarget outTarget)
{
    outTarget.Light = MakeEmptyReferenceTriangleLight(frame);
    outTarget.Coefficients = float2(0);
    outTarget.Target = 0;
    float emissionLuminance = GetEmitterLuminanceTowards(frame, triangle);
    if ((emissionLuminance > 0) == false)
        return true;
    if (TryPrepareReferenceTriangleLight(frame,
                                         TriangleValue(triangle, 0).xyz,
                                         TriangleValue(triangle, 1).xyz,
                                         TriangleValue(triangle, 2).xyz,
                                         outTarget.Light) == false)
        return false;
    outTarget.Coefficients =
        float2(emissionLuminance * frame.DiffuseAlbedoLuminance * outTarget.Light.DiffuseIntegral,
               emissionLuminance * frame.SpecularAlbedoLuminance * outTarget.Light.SpecularIntegral);
    outTarget.Target = outTarget.Coefficients.x + outTarget.Coefficients.y;
    if (IsFiniteBits(outTarget.Target) == false)
        return false;
    return HasFormFactorTarget() == false ||
           TryApproximateEmitterTarget(frame, triangle, emissionLuminance, outTarget.Target);
}

// ReferenceTargetTotal: Z-hat and whether this vertex has computed it.
struct TargetTotal
{
    float Value;
    bool IsReady;
};
TargetTotal MakeTargetTotal()
{
    TargetTotal result;
    result.Value = 0;
    result.IsReady = false;
    return result;
}

// TryEvaluateResamplingTarget: p-hat alone for the reservoir's and Z-hat's candidates, without preparing polygons under
// sampler version 3.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool
TryEvaluateResamplingTarget(ReferenceReceiverFrame frame, uint triangle, out float outTarget)
{
    outTarget = 0;
    if (HasFormFactorTarget() == false)
    {
        EmitterTarget target;
        bool isEvaluated = TryEvaluateEmitterTarget(frame, triangle, target);
        outTarget = target.Target;
        return isEvaluated;
    }
    float emissionLuminance = GetEmitterLuminanceTowards(frame, triangle);
    if ((emissionLuminance > 0) == false)
        return true;
    return TryApproximateEmitterTarget(frame, triangle, emissionLuminance, outTarget);
}

// TryEnsureTargetTotal: Z-hat = (1/K) sum_k p-hat(t'_k) / p_src(t'_k) over the vertex's normalization slots.
bool TryEnsureTargetTotal(uint pixel,
                          uint sample,
                          uint depth,
                          ReferenceReceiverFrame frame,
                          inout TargetTotal inoutTotal)
{
    if (inoutTotal.IsReady == true)
        return true;
    float sum = 0;
    uint normalizationCount = GetRisNormalizationCount();
    for (uint k = 0; k < normalizationCount; ++k)
    {
        uint candidate;
        float pmf;
        if (TrySelectEmissiveTriangle(pixel,
                                      sample,
                                      GetBounceDimension(depth, LUDUS_REFERENCE_RIS_NORMALIZATION_FIRST_SLOT + k),
                                      candidate,
                                      pmf) == false)
            continue;
        float target;
        if (TryEvaluateResamplingTarget(frame, candidate, target) == false)
            return false;
        sum += target / pmf;
    }
    float estimate = sum / float(normalizationCount);
    if (IsFiniteBits(estimate) == false)
        return false;
    inoutTotal.Value = estimate;
    inoutTotal.IsReady = true;
    return true;
}

// TryEvaluateSurrogate: P-tilde(t) for an evaluated emitter, computing Z-hat on first use.
bool TryEvaluateSurrogate(uint pixel,
                          uint sample,
                          uint depth,
                          ReferenceReceiverFrame frame,
                          float emissiveCategoryProbability,
                          uint triangle,
                          EmitterTarget target,
                          inout TargetTotal inoutTotal,
                          out float outProbability)
{
    outProbability = 0;
    float sourcePmf = EvaluateEmissiveTriangleSelectionPmf(triangle);
    if ((sourcePmf > 0) == false || (target.Target > 0) == false || (emissiveCategoryProbability > 0) == false)
        return true;
    if (TryEnsureTargetTotal(pixel, sample, depth, frame, inoutTotal) == false)
        return false;
    outProbability = EvaluateReferenceSurrogateProbability(emissiveCategoryProbability,
                                                           target.Target,
                                                           sourcePmf,
                                                           inoutTotal.Value,
                                                           GetRisCandidateCount());
    return true;
}

// TryResampleEmitter: stream the vertex's M power-CDF candidates through the reservoir in slot order. A zero weight
// sum succeeds without a selection. False for a failed target evaluation or reservoir update.
bool TryResampleEmitter(uint pixel,
                        uint sample,
                        uint depth,
                        ReferenceReceiverFrame frame,
                        out uint outTriangle,
                        out float outContributionWeight,
                        out bool outHasSelection)
{
    outTriangle = NO_TRIANGLE;
    outContributionWeight = 0;
    outHasSelection = false;
    WeightedReservoir reservoir = MakeWeightedReservoir();
    uint selectedTriangle = NO_TRIANGLE;
    float selectedTarget = 0;
    uint candidateCount = GetRisCandidateCount();
    for (uint i = 0; i < candidateCount; ++i)
    {
        uint slot = LUDUS_REFERENCE_RIS_CANDIDATE_FIRST_SLOT + i * LUDUS_REFERENCE_RIS_SLOTS_PER_CANDIDATE;
        uint candidate;
        float pmf;
        if (TrySelectEmissiveTriangle(pixel, sample, GetBounceDimension(depth, slot), candidate, pmf) == false)
            return true;
        float target;
        if (TryEvaluateResamplingTarget(frame, candidate, target) == false)
            return false;
        bool isSelected;
        if (TryAddReservoirCandidate(reservoir,
                                     target / pmf,
                                     RandomValue(pixel, sample, GetBounceDimension(depth, slot + 1)),
                                     isSelected) == false)
            return false;
        if (isSelected == true)
        {
            selectedTriangle = candidate;
            selectedTarget = target;
        }
    }
    if (HasReservoirSelection(reservoir) == false)
        return true;
    float contributionWeight;
    if (TryComputeReservoirContributionWeight(reservoir, selectedTarget, contributionWeight) == false)
        return false;
    outTriangle = selectedTriangle;
    outContributionWeight = contributionWeight;
    outHasSelection = true;
    return true;
}

// ReferenceResampledLightSample: one technique's sample of the resampled emitter.
struct ResampledLightSample
{
    float3 DirectionWorld;
    float3 PositionWorld;
    float3 Radiance;
    float DistanceWorld;
    float TechniqueDensity;
    float TechniqueWeight;
    float LightDensity;
    bool HasSample;
};

// SampleTechnique: the direction, where it meets the triangle and the emission found there. Densities are evaluated at
// the normalized world direction, as the BSDF-hit density evaluates them. No sample when the technique is disabled or
// cannot sample the direction, or the direction misses the triangle in FP32. Not inlined, like
// TryEvaluateEmitterTarget, so both techniques share one copy.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED ResampledLightSample SampleTechnique(ReferenceReceiverFrame frame,
                                                                          uint triangle,
                                                                          EmitterTarget target,
                                                                          uint technique,
                                                                          float2 randomNumbers,
                                                                          float surrogateProbability)
{
    ResampledLightSample result;
    result.DirectionWorld = 0;
    result.PositionWorld = 0;
    result.Radiance = 0;
    result.DistanceWorld = 0;
    result.TechniqueDensity = 0;
    result.TechniqueWeight = 0;
    result.LightDensity = 0;
    result.HasSample = false;
    float3 directionTangent = float3(0);
    bool isSampled = false;
    if (technique == REFERENCE_DIFFUSE_TECHNIQUE)
        isSampled = TrySampleProjectedSolidAnglePolygon(target.Light.Diffuse, randomNumbers, directionTangent);
    else if (target.Light.SpecularIntegral > 0)
        isSampled = TrySampleLinearlyTransformedCosinePolygon(target.Light.Specular, randomNumbers, directionTangent);
    if (isSampled == false)
        return result;
    float3 directionWorld = NormalizeOrZero(TransformReferenceTangentToWorld(frame, directionTangent));
    float2 densities = EvaluateReferenceLightTechniqueDensities(frame, target.Light, directionWorld);
    float techniqueDensity = technique == REFERENCE_DIFFUSE_TECHNIQUE ? densities.x : densities.y;
    float distanceWorld;
    float2 barycentric;
    if ((techniqueDensity > 0) == false || TryIntersectReferenceTrianglePlane(frame.PositionWorld,
                                                                              directionWorld,
                                                                              TriangleValue(triangle, 0).xyz,
                                                                              TriangleValue(triangle, 1).xyz,
                                                                              TriangleValue(triangle, 2).xyz,
                                                                              distanceWorld,
                                                                              barycentric) == false)
        return result;
    uint instance = GetInstance(triangle);
    float u = barycentric.x;
    float v = barycentric.y;
    float2 uv = GetTexcoordUv(triangle, u, v);
    result.DirectionWorld = directionWorld;
    result.PositionWorld = GetPositionWorld(triangle, u, v);
    result.DistanceWorld = distanceWorld;
    // Sidedness, range and opacity at the sampled point, as UniformArea applies them.
    if ((IsEmissionTwoSided(instance) == true ||
         dot(GetOrientedGeometricNormalWorld(triangle, u, v), -directionWorld) > 0) &&
        distanceWorld <= Options.x && IsOpaque(instance, uv, GetVertexAlpha(triangle, u, v)) == true)
        result.Radiance = SampleEmission(instance, uv);
    float2 techniqueWeights =
        ComputeReferenceLightTechniqueWeights(target.Coefficients, densities, REFERENCE_LIGHT_TECHNIQUE_VISIBILITY);
    result.TechniqueDensity = techniqueDensity;
    result.TechniqueWeight = technique == REFERENCE_DIFFUSE_TECHNIQUE ? techniqueWeights.x : techniqueWeights.y;
    result.LightDensity = surrogateProbability * (densities.x + densities.y);
    result.HasSample = true;
    return result;
}

// SampleResampledEmitter (reference_path.cpp): the emissive branch of the light draw at positionWorld. Each technique's
// sample that the BSDF and the receiver's geometric side admit traces its shadow ray at once; nothing else adds
// transport between this vertex's emission and its continuation, so the sums follow the CPU oracle's order. False
// after MarkInvalid.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool SampleResampledEmitter(inout PathSample inoutPath,
                                                                 uint pixel,
                                                                 uint sample,
                                                                 uint depth,
                                                                 uint triangle,
                                                                 float3 positionWorld,
                                                                 float3 geometricNormalWorld,
                                                                 float3 normalWorld,
                                                                 float3 viewWorld,
                                                                 Bsdf bsdf,
                                                                 float3 throughput,
                                                                 ReferenceReceiverFrame frame,
                                                                 float emissiveCategoryProbability,
                                                                 inout TargetTotal inoutTotal)
{
    uint emitter;
    float contributionWeight;
    bool hasSelection;
    if (TryResampleEmitter(pixel, sample, depth, frame, emitter, contributionWeight, hasSelection) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    if (hasSelection == false || (contributionWeight > 0) == false || (emissiveCategoryProbability > 0) == false)
        return true;
    EmitterTarget target;
    float surrogateProbability = 0;
    if (TryEvaluateEmitterTarget(frame, emitter, target) == false ||
        TryEvaluateSurrogate(pixel,
                             sample,
                             depth,
                             frame,
                             emissiveCategoryProbability,
                             emitter,
                             target,
                             inoutTotal,
                             surrogateProbability) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    // A receiver lies on its own triangle, which subtends no projected solid angle there and gets no light from it, as
    // UniformArea's geometry term gives. Rounding can leave the hit point just in front of an emissive receiver, where
    // the triangle would fill the hemisphere; shadow rays skip their source triangle, so drop that selection here.
    if (emitter == triangle)
        return true;
    float contributionScale = contributionWeight / emissiveCategoryProbability;
    for (uint technique = REFERENCE_DIFFUSE_TECHNIQUE; technique <= REFERENCE_SPECULAR_TECHNIQUE; ++technique)
    {
        uint firstSlot =
            technique == REFERENCE_DIFFUSE_TECHNIQUE ? LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT : LTC_FIRST_SLOT;
        float2 randomNumbers = float2(RandomValue(pixel, sample, GetBounceDimension(depth, firstSlot)),
                                      RandomValue(pixel, sample, GetBounceDimension(depth, firstSlot + 1)));
        ResampledLightSample light =
            SampleTechnique(frame, emitter, target, technique, randomNumbers, surrogateProbability);
        if (IsValidContribution(light.Radiance) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
            return false;
        }
        float cosine = dot(normalWorld, light.DirectionWorld);
        if (light.HasSample == false || HasPositiveComponent(light.Radiance) == false || cosine <= 0 ||
            dot(geometricNormalWorld, light.DirectionWorld) <= 0)
            continue;
        if (IsValidBsdf(bsdf) == false || IsUnit(normalWorld) == false || IsUnit(viewWorld) == false ||
            IsUnit(light.DirectionWorld) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
            return false;
        }
        float4 evaluation = EvaluateBsdf(bsdf,
                                         normalWorld,
                                         viewWorld,
                                         light.DirectionWorld,
                                         MakeMaterialRandomContext(pixel, sample, depth));
        if (IsFiniteVector(evaluation.xyz) == false || isfinite(evaluation.w) == false || evaluation.w < 0)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
            return false;
        }
        float weight = light.TechniqueWeight * PowerWeight(light.LightDensity, evaluation.w);
        float3 contribution = throughput * evaluation.xyz * light.Radiance *
                              (cosine * weight / light.TechniqueDensity * contributionScale);
        if (IsValidContribution(contribution) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
            return false;
        }
        if (HasPositiveComponent(contribution) == false)
            continue;
        LightProposal proposal;
        proposal.DirectionWorld = light.DirectionWorld;
        proposal.Radiance = light.Radiance;
        proposal.PositionWorld = light.PositionWorld;
        proposal.ErrorWorld = GetPositionErrorWorld(emitter);
        proposal.NormalWorld = GetGeometricNormalWorld(emitter);
        proposal.DistanceWorld = light.DistanceWorld;
        proposal.Pdf = light.TechniqueDensity;
        proposal.CoherenceWidthWorld = 0;
        proposal.IsDelta = false;
        proposal.HasFiniteEndpoint = true;
        proposal.IsEmissiveCategory = false;
        float3 transmission;
        if (TraceProposal(inoutPath,
                          proposal,
                          triangle,
                          positionWorld,
                          pixel,
                          sample,
                          depth,
                          GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT),
                          MakeNoPendingMeasurement(),
                          transmission) == false)
        {
            MarkInvalid(inoutPath,
                        depth,
                        (inoutPath.Status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0
                            ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                            : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
            return false;
        }
        if (HasPositiveComponent(transmission) == true)
            AddTransport(inoutPath, contribution * transmission, depth, false);
    }
    return true;
}

// EvaluateReferenceResampledLightDensity: q = P-tilde(t) (p_0 + p_1) for a BSDF direction from the receiver of vertex
// `depth` that reached emitter triangle `triangle`. False for a nonfinite evaluation.
bool TryEvaluateResampledLightDensity(uint pixel,
                                      uint sample,
                                      uint depth,
                                      ReferenceReceiverFrame frame,
                                      float emissiveCategoryProbability,
                                      uint triangle,
                                      float3 directionWorld,
                                      inout TargetTotal inoutTotal,
                                      out float outDensity)
{
    outDensity = 0;
    if ((EvaluateEmissiveTriangleSelectionPmf(triangle) > 0) == false)
        return true;
    EmitterTarget target;
    float surrogateProbability;
    if (TryEvaluateEmitterTarget(frame, triangle, target) == false ||
        TryEvaluateSurrogate(pixel,
                             sample,
                             depth,
                             frame,
                             emissiveCategoryProbability,
                             triangle,
                             target,
                             inoutTotal,
                             surrogateProbability) == false)
        return false;
    float2 densities = EvaluateReferenceLightTechniqueDensities(frame, target.Light, directionWorld);
    float density = surrogateProbability * (densities.x + densities.y);
    if (IsFiniteBits(density) == false || density < 0)
        return false;
    outDensity = density;
    return true;
}

// PrepareReferenceSurface (reference_path.cpp): the shading normal, mirrored to a viewer behind the oriented geometric
// normal when isBackFace, and the BSDF at (u, v) of `triangle`. False marks the path invalid.
bool TryPrepareSurface(inout PathSample inoutPath,
                       uint depth,
                       uint triangle,
                       float u,
                       float v,
                       float3 geometricNormalWorld,
                       bool isBackFace,
                       out float3 outNormalWorld,
                       out Bsdf outBsdf)
{
    outNormalWorld = 0;
    outBsdf = (Bsdf)0;
    uint instance = GetInstance(triangle);
    float2 uv = GetTexcoordUv(triangle, u, v);
    // Corner normals on both sides of the face can cancel; pbrt-v4 then shades with the geometric normal.
    float3 normalWorld = NormalizeOrZero(InterpolateTriangle(triangle, 3, u, v).xyz);
    if (all(normalWorld == float3(0)) == true)
        normalWorld = geometricNormalWorld;
    float4 texel = SampleImage(instance, COLOR_IMAGE, uv);
    if (asuint(SurfaceValue(instance, 7).z) != 0)
        texel *= InterpolateTriangleColor(triangle, u, v);
    float4 baseAndMetallic = SurfaceValue(instance, 0);
    Bsdf bsdf;
    bsdf.BaseColor = texel.xyz * baseAndMetallic.xyz;
    bsdf.Metallic = baseAndMetallic.w;
    bsdf.Roughness = SurfaceValue(instance, 1).x;
    float4 etaAndModel = SurfaceValue(instance, LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD);
    float4 extinctionAndAlpha = SurfaceValue(instance, LUDUS_GPU_PREVIEW_SCATTERING_K_WORD);
    bsdf.Model = MaterialModel(asuint(etaAndModel.w));
    bsdf.Eta = etaAndModel.xyz;
    bsdf.K = extinctionAndAlpha.xyz;
    bsdf.Alpha = extinctionAndAlpha.w;
    float4 coatingParameters = SurfaceValue(instance, LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD);
    bsdf.AlphaV = coatingParameters.x;
    bsdf.CoatingEta = coatingParameters.y;
    bsdf.CoatingThickness = coatingParameters.z;
    bsdf.ProgramOffset = asuint(coatingParameters.w);
    bsdf.IndexSpectrum = ConductorSpectrum(asuint(SurfaceValue(instance, LUDUS_GPU_PREVIEW_SURFACE_OPTIONS_WORD).w));
    float4 surfaceMap = SurfaceValue(instance, 6);
    if (asuint(surfaceMap.w) != 0)
    {
        float4 parametersTexel = SampleImage(instance, SURFACE_IMAGE, uv);
        if (all(isfinite(parametersTexel)) == false || any(parametersTexel < 0) || any(parametersTexel > 1))
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SURFACE_PARAMETERS);
            return false;
        }
        SurfaceParameters parameters =
            DecodeSurfaceParameters(parametersTexel, bsdf.Metallic, bsdf.Roughness, surfaceMap.x);
        bsdf.Metallic = parameters.Metallic;
        bsdf.Roughness = parameters.Roughness;
        normalWorld = ApplySurfaceNormal(triangle, instance, normalWorld, parameters.NormalTangent, u, v);
    }
    if (isBackFace == true)
        normalWorld = -normalWorld;
    // A dielectric's medium lies behind its oriented front side; viewed from the back, the ray is inside.
    bsdf.IsViewerInside = isBackFace;
    bsdf.TangentWorld = HasDirectionalGgx(bsdf) == true ? InterpolateTriangle(triangle, 10, u, v) : 0;
    bsdf.SubsurfaceViewWorld = 0;
    outNormalWorld = normalWorld;
    outBsdf = bsdf;
    return true;
}
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
// --- Light-vertex connections (ReferenceOpticalPathSampling::Bidirectional) -------------------------------------
// reference_path.cpp owns the strategy, its declared integral and the attribution of Veach, Pharr et al. and Steinberg
// and Pharr (Section 6.1); each function below mirrors its CPU oracle counterpart operation for operation.
static const float LIGHT_SPHERE_SOLID_ANGLE_FACTOR = 4;
bool IsBidirectional()
{
    return HasOpticalConnections() == true && (Sampling.z & BIDIRECTIONAL_FLAG) != 0;
}
uint GetLightVertexDimension(uint depth, uint slot)
{
    return LUDUS_REFERENCE_LIGHT_VERTEX_FIRST_DIMENSION + LUDUS_REFERENCE_LIGHT_VERTEX_DIMENSIONS * depth + slot;
}
// Depth of a distant light's disk beyond the scene sphere's centre, in sphere radii (LIGHT_DISK_DEPTH_RADII).
static const float LIGHT_DISK_DEPTH_RADII = 2;
// ReferenceLightEndpoint: the start y0 of a light subpath.
struct LightEndpoint
{
    float3 PositionWorld;
    float3 NormalWorld; // Oriented geometric normal of an emissive triangle; unused for an analytic or distant light.
    float3 DirectionWorld; // A distant light's light-ray direction, away from the light.
    float DiskArea;        // Area of a distant light's disk.
    uint Triangle;         // Emissive triangle, or NO_TRIANGLE for an analytic or distant light.
    bool IsTwoSided;
    bool IsDistant;
};
LightEndpoint MakeProposalEndpoint(LightProposal proposal)
{
    LightEndpoint result = (LightEndpoint)0;
    result.PositionWorld = proposal.PositionWorld;
    result.NormalWorld = proposal.NormalWorld;
    result.Triangle = proposal.EndpointTriangle;
    result.IsTwoSided =
        proposal.EndpointTriangle != NO_TRIANGLE && IsEmissionTwoSided(GetInstance(proposal.EndpointTriangle)) == true;
    return result;
}
// TryPlaceDistantLightEndpoint: the light disk across towardLightWorld, of the radius of the sphere bounding the BVH
// root, LIGHT_DISK_DEPTH_RADII radii beyond its centre. With isProjected the origin is receiverWorld's projection onto
// the disk; otherwise the uniform disk point of diskSample. False without hierarchy or for a degenerate sphere.
bool TryPlaceDistantLightEndpoint(float3 towardLightWorld,
                                  float2 diskSample,
                                  bool isProjected,
                                  float3 receiverWorld,
                                  inout LightEndpoint inoutEndpoint)
{
    if (Counts.y == 0)
        return false;
    float3 lowerWorld = SceneValue(Offsets.x).xyz;
    float3 upperWorld = SceneValue(Offsets.x + 1).xyz;
    float3 centreWorld = (lowerWorld + upperWorld) * 0.5;
    float radius = length(upperWorld - centreWorld);
    if (IsFiniteVector(centreWorld) == false || isfinite(radius) == false || radius <= 0)
        return false;
    float3 diskCentreWorld = centreWorld + towardLightWorld * (LIGHT_DISK_DEPTH_RADII * radius);
    LightEndpoint endpoint = (LightEndpoint)0;
    endpoint.Triangle = NO_TRIANGLE;
    if (isProjected == true)
        endpoint.PositionWorld =
            receiverWorld + towardLightWorld * dot(diskCentreWorld - receiverWorld, towardLightWorld);
    else
    {
        float3 tangentWorld = NormalizeOrZero(
            cross(abs(towardLightWorld.z) < BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), towardLightWorld));
        float3 bitangentWorld = cross(towardLightWorld, tangentWorld);
        float diskRadius = radius * sqrt(diskSample.x);
        float angle = 2 * PI * diskSample.y;
        endpoint.PositionWorld =
            diskCentreWorld + tangentWorld * (diskRadius * cos(angle)) + bitangentWorld * (diskRadius * sin(angle));
    }
    endpoint.DirectionWorld = -towardLightWorld;
    endpoint.DiskArea = PI * radius * radius;
    endpoint.IsDistant = true;
    if (IsFiniteVector(endpoint.PositionWorld) == false)
        return false;
    inoutEndpoint = endpoint;
    return true;
}
float EvaluateLightDirectionPdf(LightEndpoint endpoint, float3 directionWorld)
{
    if (endpoint.Triangle == NO_TRIANGLE)
        return 1 / (LIGHT_SPHERE_SOLID_ANGLE_FACTOR * PI);
    float cosine = dot(endpoint.NormalWorld, directionWorld);
    if (endpoint.IsTwoSided == true)
        return abs(cosine) / (2 * PI);
    return cosine > 0 ? cosine / PI : 0;
}
// ReferenceLightVertexDensities: the area densities of y1 under the camera's BSDF draw and the light ray.
struct LightVertexDensities
{
    float Camera;
    float Light;
};
LightVertexDensities EvaluateLightVertexDensities(LightEndpoint endpoint,
                                                  float3 vertexWorld,
                                                  float3 vertexNormalWorld,
                                                  float3 cameraVertexWorld,
                                                  float bsdfPdf)
{
    LightVertexDensities result;
    result.Camera = 0;
    result.Light = 0;
    float3 lightDeltaWorld = vertexWorld - endpoint.PositionWorld;
    float3 cameraDeltaWorld = vertexWorld - cameraVertexWorld;
    float lightDistanceSquared = dot(lightDeltaWorld, lightDeltaWorld);
    float cameraDistanceSquared = dot(cameraDeltaWorld, cameraDeltaWorld);
    if ((endpoint.IsDistant == false && (lightDistanceSquared <= 0 || isfinite(lightDistanceSquared) == false)) ||
        cameraDistanceSquared <= 0 || isfinite(cameraDistanceSquared) == false)
        return result;
    float3 cameraDirectionWorld = cameraDeltaWorld / sqrt(cameraDistanceSquared);
    if (endpoint.IsDistant == true)
        result.Light = abs(dot(vertexNormalWorld, endpoint.DirectionWorld)) / endpoint.DiskArea;
    else
    {
        float3 lightDirectionWorld = lightDeltaWorld / sqrt(lightDistanceSquared);
        result.Light = EvaluateLightDirectionPdf(endpoint, lightDirectionWorld) *
                       abs(dot(vertexNormalWorld, lightDirectionWorld)) / lightDistanceSquared;
    }
    result.Camera = max(bsdfPdf, 0) * abs(dot(vertexNormalWorld, cameraDirectionWorld)) / cameraDistanceSquared;
    return result;
}
// TraceSubpathRay: the ray of a light subpath from originWorld along directionWorld to its first surface. False marks
// the path invalid.
bool TraceSubpathRay(inout PathSample inoutPath, uint depth, float3 originWorld, float3 directionWorld, out Hit outHit)
{
    outHit = (Hit)0;
    outHit.Triangle = NO_TRIANGLE;
    Ray ray;
    ray.OriginWorld = originWorld;
    ray.DirectionWorld = directionWorld;
    ray.MinimumDistanceWorld = 0;
    ray.MaximumDistanceWorld = Options.x;
    if (IsFiniteVector(ray.OriginWorld) == false || IsWithinWorld(ray.OriginWorld) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_RAY_ORIGIN);
        return false;
    }
    CountQuery(inoutPath, false);
    outHit = TraceScene(ray, false);
    if (outHit.HasExceededStack == true)
    {
        inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
        return false;
    }
    return true;
}
// OffsetLightEndpoint: the ray origin of `endpoint` along directionWorld; an analytic or distant light's own position.
float3 OffsetLightEndpoint(LightEndpoint endpoint, float3 directionWorld)
{
    return endpoint.Triangle == NO_TRIANGLE ? endpoint.PositionWorld
                                            : OffsetOrigin(endpoint.PositionWorld, endpoint.Triangle, directionWorld);
}
// TraceLightRay: the light ray from `endpoint` along directionWorld to its first surface. False marks the path invalid.
bool TraceLightRay(inout PathSample inoutPath,
                   uint depth,
                   LightEndpoint endpoint,
                   float3 directionWorld,
                   out Hit outHit)
{
    return TraceSubpathRay(inoutPath, depth, OffsetLightEndpoint(endpoint, directionWorld), directionWorld, outHit);
}
// ComputeNextEventWeight: the next-event weight at the rough vertex on `triangle` against the light-vertex strategy of
// the rough camera vertex before it, which reaches this path only when the light ray towards the vertex lands on it. A
// distant light's light ray starts at the vertex's projection onto its disk.
bool ComputeNextEventWeight(inout PathSample inoutPath,
                            uint depth,
                            LightProposal proposal,
                            uint triangle,
                            float3 positionWorld,
                            float3 scatteringNormalWorld,
                            float3 previousPositionWorld,
                            float previousPdf,
                            bool isPreviousSpecular,
                            out float outWeight)
{
    outWeight = 1;
    if (depth == 0 || isPreviousSpecular == true ||
        (proposal.HasLightEndpoint == false && proposal.HasFiniteEndpoint == true))
        return true;
    LightEndpoint endpoint = MakeProposalEndpoint(proposal);
    if (proposal.HasFiniteEndpoint == false &&
        TryPlaceDistantLightEndpoint(proposal.DirectionWorld, float2(0), true, positionWorld, endpoint) == false)
        return true;
    LightVertexDensities densities = EvaluateLightVertexDensities(endpoint,
                                                                  positionWorld,
                                                                  scatteringNormalWorld,
                                                                  previousPositionWorld,
                                                                  previousPdf);
    if (densities.Light <= 0)
        return true;
    Hit hit;
    if (TraceLightRay(inoutPath,
                      depth,
                      endpoint,
                      endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                 : NormalizeOrZero(positionWorld - endpoint.PositionWorld),
                      hit) == false)
        return false;
    if (hit.Triangle == triangle)
        outWeight = PowerWeight(densities.Camera, densities.Light);
    return true;
}
// ReferenceLightSubpathStart: the light that a light subpath leaves, its endpoint y0 and the light ray's direction.
struct LightSubpathStart
{
    LightEndpoint Endpoint;
    ReferenceIncidentLight Distant; // A distant light's incident proposal, the same at every receiver.
    ReferenceLightChoice Choice;
    float3 DirectionWorld;
    float2 Barycentric; // The endpoint's barycentric coordinates on an emissive triangle.
    bool HasStart;
};
// SampleLightSubpathStart: the start of the light subpath of the camera vertex at `depth`, drawn from its light vertex
// dimensions; HasStart stays false when the light emits nothing along the drawn ray. False marks the path invalid.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool SampleLightSubpathStart(inout PathSample inoutPath,
                                                                  uint pixel,
                                                                  uint sample,
                                                                  uint depth,
                                                                  uint lightCount,
                                                                  out LightSubpathStart outStart)
{
    outStart = (LightSubpathStart)0;
    ReferenceLightChoice choice =
        SelectReferenceLightAt(pixel,
                               sample,
                               lightCount,
                               GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_SELECTION_SLOT),
                               GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_EMITTER_SLOT),
                               true);
    if (choice.Kind == ReferenceLightChoiceKind::Invalid)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    float first =
        RandomValue(pixel, sample, GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_FIRST_SLOT));
    float second =
        RandomValue(pixel, sample, GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_SECOND_SLOT));
    float2 positionSample = float2(
        RandomValue(pixel, sample, GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_FIRST_SLOT)),
        RandomValue(pixel, sample, GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_SECOND_SLOT)));
    LightEndpoint endpoint = (LightEndpoint)0;
    endpoint.Triangle = NO_TRIANGLE;
    float2 barycentric = 0;
    // A distant light's incident proposal, the same at every receiver.
    ReferenceIncidentLight distant = (ReferenceIncidentLight)0;
    uint analyticLight = SurfaceLayout.y + choice.Index * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
    // Optical captures admit only UniformArea light sampling, whose draw includes the directional lights.
    bool isDirectional =
        choice.Kind == ReferenceLightChoiceKind::Analytic && uint(SceneValue(analyticLight).w) == DIRECTIONAL_LIGHT;
    if (choice.Kind == ReferenceLightChoiceKind::Triangle)
    {
        endpoint.Triangle = GetEmitterTriangle(choice.Index);
        barycentric = SampleTriangleBarycentric(positionSample.x, positionSample.y);
        endpoint.PositionWorld = GetPositionWorld(endpoint.Triangle, barycentric.x, barycentric.y);
        endpoint.NormalWorld = GetOrientedGeometricNormalWorld(endpoint.Triangle, barycentric.x, barycentric.y);
        endpoint.IsTwoSided = IsEmissionTwoSided(GetInstance(endpoint.Triangle));
    }
    else if (choice.Kind == ReferenceLightChoiceKind::Analytic && isDirectional == false)
        endpoint.PositionWorld = SceneValue(analyticLight + 1).xyz;
    else if (choice.Kind == ReferenceLightChoiceKind::Environment || isDirectional == true)
    {
        distant = isDirectional == true
                      ? EvaluateAnalyticIncidentLightAt(
                            pixel,
                            sample,
                            GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_FIRST_SLOT),
                            choice.Index,
                            float3(0))
                      : SampleEnvironmentIncidentLightAt(first, second);
        if (IsValidContribution(distant.Radiance) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
            return false;
        }
        if (HasPositiveComponent(distant.Radiance) == false ||
            TryPlaceDistantLightEndpoint(distant.DirectionWorld, positionSample, false, float3(0), endpoint) == false)
            return true;
    }
    else
        return true;
    // Cosine-weighted about the emitting side of a triangle, uniform over the sphere for an analytic light.
    float3 axisWorld = float3(0, 0, 1);
    float axial = 1 - 2 * first;
    if (endpoint.Triangle != NO_TRIANGLE)
    {
        bool isBackSide =
            endpoint.IsTwoSided == true &&
            RandomValue(pixel, sample, GetLightVertexDimension(depth, LUDUS_REFERENCE_LIGHT_VERTEX_SIDE_SLOT)) < 0.5;
        axisWorld = isBackSide == true ? -endpoint.NormalWorld : endpoint.NormalWorld;
        axial = sqrt(max(0, 1 - first));
    }
    float radial = sqrt(max(0, 1 - axial * axial));
    float angle = 2 * PI * second;
    float3 tangentWorld =
        NormalizeOrZero(cross(abs(axisWorld.z) < BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), axisWorld));
    float3 bitangentWorld = cross(axisWorld, tangentWorld);
    outStart.Choice = choice;
    outStart.Endpoint = endpoint;
    outStart.Barycentric = barycentric;
    outStart.Distant = distant;
    outStart.DirectionWorld = endpoint.IsDistant == true
                                  ? endpoint.DirectionWorld
                                  : NormalizeOrZero(tangentWorld * (radial * cos(angle)) +
                                                    bitangentWorld * (radial * sin(angle)) + axisWorld * axial);
    outStart.HasStart = true;
    return true;
}
// ConnectLightVertex: the light-vertex strategy at the rough camera vertex on `triangle`. A light subpath y0 -> y1,
// drawn from the light vertex dimensions of `depth`, connects its rough vertex y1 to the camera vertex by a binary
// visibility segment; the light segment keeps next-event estimation's optical connection at y1. False marks the path
// invalid.
bool ConnectLightVertex(inout PathSample inoutPath,
                        uint pixel,
                        uint sample,
                        uint depth,
                        uint triangle,
                        float3 positionWorld,
                        float3 scatteringNormalWorld,
                        float3 normalWorld,
                        float3 viewWorld,
                        Bsdf bsdf,
                        float3 throughput)
{
    uint lightCount = GetLightCount();
    LightSubpathStart start;
    if (SampleLightSubpathStart(inoutPath, pixel, sample, depth, lightCount, start) == false)
        return false;
    if (start.HasStart == false)
        return true;
    ReferenceLightChoice choice = start.Choice;
    LightEndpoint endpoint = start.Endpoint;
    float2 barycentric = start.Barycentric;
    ReferenceIncidentLight distant = start.Distant;
    float3 lightDirectionWorld = start.DirectionWorld;
    Hit hit;
    if (TraceLightRay(inoutPath, depth, endpoint, lightDirectionWorld, hit) == false)
        return false;
    if (hit.Triangle == NO_TRIANGLE)
        return true;
    // The light vertex y1, viewed from the camera vertex that it connects to.
    uint vertexTriangle = hit.Triangle;
    float3 vertexWorld = GetPositionWorld(vertexTriangle, hit.U, hit.V);
    float3 connectionDeltaWorld = vertexWorld - positionWorld;
    float connectionDistance = length(connectionDeltaWorld);
    if (connectionDistance <= 0 || isfinite(connectionDistance) == false)
        return true;
    float3 connectionWorld = connectionDeltaWorld / connectionDistance;
    float receiverCosine = dot(normalWorld, connectionWorld);
    if (receiverCosine <= 0 || dot(scatteringNormalWorld, connectionWorld) <= 0)
        return true;
    float3 vertexViewWorld = -connectionWorld;
    float3 geometricNormalWorld = GetOrientedGeometricNormalWorld(vertexTriangle, hit.U, hit.V);
    bool isBackFace = dot(geometricNormalWorld, vertexViewWorld) < 0;
    float3 vertexScatteringNormalWorld = isBackFace == true ? -geometricNormalWorld : geometricNormalWorld;
    if (dot(vertexScatteringNormalWorld, vertexViewWorld) <= 0)
        return true;
    float3 vertexNormalWorld;
    Bsdf vertexBsdf;
    if (TryPrepareSurface(inoutPath,
                          depth,
                          vertexTriangle,
                          hit.U,
                          hit.V,
                          geometricNormalWorld,
                          isBackFace,
                          vertexNormalWorld,
                          vertexBsdf) == false)
        return false;
    // Coherent relays through glass and smooth conductors stay with the camera strategies.
    if (IsDielectricModel(vertexBsdf.Model) == true || IsOpticalSmoothConductor(vertexBsdf) == true)
        return true;
    // Next-event estimation's proposal at y1 for the same endpoint or direction.
    ReferenceIncidentLight incident =
        endpoint.Triangle != NO_TRIANGLE
            ? EvaluateTriangleIncidentLight(choice.Index, barycentric, vertexWorld)
            : (endpoint.IsDistant == true
                   ? distant
                   : EvaluateAnalyticIncidentLight(pixel, sample, depth, choice.Index, vertexWorld));
    LightProposal proposal = MakeLightProposal(choice, incident, vertexWorld, lightCount);
    if (isfinite(proposal.Pdf) == false || proposal.Pdf < 0 || IsValidContribution(proposal.Radiance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    float vertexCosine = dot(vertexNormalWorld, proposal.DirectionWorld);
    if ((proposal.Pdf > 0 && HasPositiveComponent(proposal.Radiance) == true && vertexCosine > 0 &&
         dot(vertexScatteringNormalWorld, proposal.DirectionWorld) > 0) == false)
        return true;
    if (IsValidBsdf(bsdf) == false || IsValidBsdf(vertexBsdf) == false || IsUnit(normalWorld) == false ||
        IsUnit(viewWorld) == false || IsUnit(vertexNormalWorld) == false || IsUnit(proposal.DirectionWorld) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
        return false;
    }
    float3 receiverSpecularValue;
    float3 vertexSpecularValue;
    float4 receiverEvaluation = EvaluateBsdfAndSpecularLobe(bsdf,
                                                            normalWorld,
                                                            viewWorld,
                                                            connectionWorld,
                                                            MakeMaterialRandomContext(pixel, sample, depth),
                                                            receiverSpecularValue);
    float4 vertexEvaluation = EvaluateBsdfAndSpecularLobe(vertexBsdf,
                                                          vertexNormalWorld,
                                                          vertexViewWorld,
                                                          proposal.DirectionWorld,
                                                          MakeMaterialRandomContext(pixel, sample, depth + 1),
                                                          vertexSpecularValue);
    if (IsFiniteVector(receiverEvaluation.xyz) == false || isfinite(receiverEvaluation.w) == false ||
        receiverEvaluation.w < 0 || IsFiniteVector(vertexEvaluation.xyz) == false ||
        isfinite(vertexEvaluation.w) == false || vertexEvaluation.w < 0)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
        return false;
    }
    LightVertexDensities densities = EvaluateLightVertexDensities(endpoint,
                                                                  vertexWorld,
                                                                  vertexScatteringNormalWorld,
                                                                  positionWorld,
                                                                  receiverEvaluation.w);
    if (densities.Light <= 0)
        return true;
    // Next-event estimate at y1 times the camera's area-measure factor x -> y1, over the light ray's density at y1.
    float scale = receiverCosine * abs(dot(vertexScatteringNormalWorld, connectionWorld)) /
                  (connectionDistance * connectionDistance) * vertexCosine / proposal.Pdf / densities.Light *
                  PowerWeight(densities.Light, densities.Camera);
    ReferencePendingMeasurement lightVertexPending = MakeNoPendingMeasurement();
    if (IsPolarimetric() == true)
    {
        // The light reaches y1 along the proposal direction's reverse and the receiver along the connection's.
        WavePolarization lit = inoutPath.Polarization;
        ScatterReferenceBsdfPolarization(lit,
                                         bsdf,
                                         viewWorld,
                                         connectionWorld,
                                         receiverEvaluation.xyz,
                                         receiverSpecularValue,
                                         inoutPath.WavelengthNanometers);
        ScatterReferenceBsdfPolarization(lit,
                                         vertexBsdf,
                                         vertexViewWorld,
                                         proposal.DirectionWorld,
                                         vertexEvaluation.xyz,
                                         vertexSpecularValue,
                                         inoutPath.WavelengthNanometers);
        // The light segment's connection may polarize: measure after it (TraceProposal).
        if (IsConductingEdge() == true)
            lightVertexPending = MakePendingMeasurement(lit);
        else
            scale *= MeasureReferenceEmission(lit);
    }
    float3 contribution =
        throughput * ProjectSpectrum(inoutPath, receiverEvaluation.xyz) *
        (ProjectSpectrum(inoutPath, vertexEvaluation.xyz) * ProjectSpectrum(inoutPath, proposal.Radiance)) * scale;
    if (IsValidContribution(contribution) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
        return false;
    }
    if (HasPositiveComponent(contribution) == false)
        return true;
    // Binary visibility of the connection between the two rough vertices.
    float3 startWorld = OffsetOrigin(positionWorld, triangle, connectionWorld);
    float3 endWorld = OffsetOrigin(vertexWorld, vertexTriangle, vertexViewWorld);
    float3 segmentWorld = endWorld - startWorld;
    float segmentDistance = length(segmentWorld);
    if (isfinite(segmentDistance) == false || segmentDistance <= 0 || IsWithinWorld(startWorld) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
        return false;
    }
    Ray shadow;
    shadow.OriginWorld = startWorld;
    shadow.DirectionWorld = segmentWorld / segmentDistance;
    shadow.MinimumDistanceWorld = 0;
    shadow.MaximumDistanceWorld = ComputeSurfaceEndpointLimit(segmentDistance);
    CountQuery(inoutPath, true);
    Hit blocker = TraceScene(shadow, true);
    if (blocker.HasExceededStack == true)
    {
        inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
        return false;
    }
    if (blocker.Triangle != NO_TRIANGLE)
        return true;
    // The light segment's optical connection, evaluated as next-event estimation at y1 evaluates it.
    float3 transmission;
    if (TraceProposal(inoutPath,
                      proposal,
                      vertexTriangle,
                      vertexWorld,
                      pixel,
                      sample,
                      depth,
                      GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_LIGHT_VERTEX_SLOT),
                      lightVertexPending,
                      transmission) == false)
    {
        MarkInvalid(inoutPath,
                    depth,
                    (inoutPath.Status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0
                        ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                        : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
        return false;
    }
    if (HasPositiveComponent(transmission) == true)
        AddTransport(inoutPath, contribution * transmission, depth + 1, false);
    return true;
}
// --- Light subpaths (ReferenceOpticalPathSampling::BidirectionalLightSubpaths) -----------------------------------
// reference_path.cpp owns the strategies, their declared integral, the multiple-importance recursions and the
// attribution of Veach, Pharr et al. and Steinberg and Pharr; each function below mirrors its CPU oracle counterpart.
static const uint LIGHT_GLASS_SOLID_BIT = 1;
static const uint LIGHT_GLASS_INSIDE_BIT = 2;
static const uint LIGHT_GLASS_REFLECTED_BIT = 4;
// Flag bits per glass event of a light segment, which ConnectLightSubpath packs into one word.
static const uint LIGHT_GLASS_FLAG_BITS = 3;
bool HasLightSubpaths()
{
    return HasOpticalConnections() == true && (Sampling.z & LIGHT_SUBPATHS_FLAG) != 0;
}
uint GetLightSubpathDimension(uint depth, uint vertex, uint slot)
{
    return LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_DIMENSION +
           (depth * LUDUS_REFERENCE_MAX_DEPTH + vertex) * LUDUS_REFERENCE_LIGHT_SUBPATH_DIMENSIONS + slot;
}
// ReferenceSubpathWeights (reference_data.h): the multiple-importance state that a camera subpath carries between its
// rough vertices.
struct SubpathWeights
{
    float3 LastRoughWorld;
    float Sum;
    float LastForwardDensity;
    float LastLeaveCosine;
    float LinkPdf;
    bool HasLastRough;
    bool IsLinkDirect;
    bool HasEarlierDirectLink;
};
bool HasCompetingLightSubpaths(SubpathWeights weights)
{
    return weights.HasEarlierDirectLink == true || (weights.HasLastRough == true && weights.IsLinkDirect == true);
}
float ComputeSquaredRatio(float numerator, float denominator)
{
    if ((numerator > 0) == false || (denominator > 0) == false)
        return 0;
    float ratio = numerator / denominator;
    return ratio * ratio;
}
float ComputeCameraForwardDensity(SubpathWeights weights, float3 vertexWorld, float arrivalCosine)
{
    if (weights.HasLastRough == false)
        return 0;
    float density = weights.LinkPdf * arrivalCosine;
    if (weights.IsLinkDirect == true)
    {
        float3 deltaWorld = vertexWorld - weights.LastRoughWorld;
        float distanceSquared = dot(deltaWorld, deltaWorld);
        density = distanceSquared > 0 ? density / distanceSquared : 0;
    }
    return isfinite(density) == true ? density : 0;
}
// EvaluateReferenceBsdf (reference_bsdf.cpp): the value and density of lightWorld seen from viewWorld. False marks the
// path invalid.
bool TryEvaluateScattering(inout PathSample inoutPath,
                           uint depth,
                           Bsdf bsdf,
                           float3 normalWorld,
                           float3 viewWorld,
                           float3 lightWorld,
                           CoatingRandomContext random,
                           out float4 outEvaluation)
{
    outEvaluation = 0;
    if (IsValidBsdf(bsdf) == true && IsUnit(normalWorld) == true && IsUnit(viewWorld) == true &&
        IsUnit(lightWorld) == true)
    {
        float4 evaluation = EvaluateBsdf(bsdf, normalWorld, viewWorld, lightWorld, random);
        if (IsFiniteVector(evaluation.xyz) == true && isfinite(evaluation.w) == true && evaluation.w >= 0)
        {
            outEvaluation = evaluation;
            return true;
        }
    }
    MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_EVALUATION);
    return false;
}
// ReferenceBsdfSample (SampleReferenceBsdf in reference_bsdf.cpp), drawn as TracePath draws a camera vertex's
// continuation: Value and Pdf hold a rough lobe's evaluation, Weight a dielectric's or a coating's sample weight.
struct ScatteringSample
{
    float3 DirectionWorld;
    float3 Weight;
    float3 Value;
    float Pdf;
    float MisPdf;
    bool IsAccepted;
    bool IsSpecular;
};
bool TrySampleScattering(inout PathSample inoutPath,
                         uint depth,
                         Bsdf bsdf,
                         float3 normalWorld,
                         float3 viewWorld,
                         float3 samples,
                         CoatingRandomContext random,
                         out ScatteringSample outSample)
{
    outSample = (ScatteringSample)0;
    if (IsValidBsdf(bsdf) == false || IsUnit(normalWorld) == false || IsUnit(viewWorld) == false || any(samples < 0) ||
        any(samples >= 1))
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
        return false;
    }
    ScatteringSample result = (ScatteringSample)0;
    result.IsSpecular = IsDielectricModel(bsdf.Model);
    bool hasCoating = IsCoatedModel(bsdf.Model);
    CoatingSample coating = (CoatingSample)0;
    DielectricSample specular = (DielectricSample)0;
    float3 outgoingWorld;
    if (result.IsSpecular == true)
    {
        specular = SampleGlassInterface(bsdf.Model,
                                        ComputeDielectricIndex(bsdf.Eta.x, bsdf.K.x, inoutPath.WavelengthNanometers),
                                        bsdf.IsViewerInside,
                                        normalWorld,
                                        viewWorld,
                                        bsdf.Alpha,
                                        samples);
        outgoingWorld = specular.HasSample == true ? specular.DirectionWorld : float3(0);
    }
    else if (hasCoating == true)
    {
        coating = SampleCoating(MakeCoatingMaterial(bsdf), normalWorld, viewWorld, samples, random);
        outgoingWorld = coating.Accepted == true ? coating.DirectionWorld : float3(0);
    }
    else
        outgoingWorld = SampleBsdfDirection(bsdf, normalWorld, viewWorld, samples);
    result.IsAccepted = all(outgoingWorld == 0) == false;
    if (result.IsAccepted == true && result.IsSpecular == true)
    {
        if (IsUnit(outgoingWorld) == false || IsFiniteVector(specular.Weight) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
            return false;
        }
        result.Weight = specular.Weight;
    }
    else if (result.IsAccepted == true)
    {
        float4 evaluation = hasCoating == true ? float4(coating.Weight, coating.MisPdf)
                                               : EvaluateBsdf(bsdf, normalWorld, viewWorld, outgoingWorld, random);
        if (IsFiniteVector(evaluation.xyz) == false || isfinite(evaluation.w) == false || evaluation.w <= 0)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
            return false;
        }
        result.Weight = hasCoating == true ? coating.Weight : float3(0);
        result.Value = evaluation.xyz;
        result.Pdf = evaluation.w;
        result.MisPdf = evaluation.w;
    }
    result.DirectionWorld = outgoingWorld;
    outSample = result;
    return true;
}
// ComputeCameraSubpathSum: the sum G of the squared density ratios of the light strategies that split the path before
// the current rough vertex, for the light side's direction lightSideWorld there.
bool ComputeCameraSubpathSum(inout PathSample inoutPath,
                             uint pixel,
                             uint sample,
                             uint depth,
                             SubpathWeights weights,
                             Bsdf bsdf,
                             float3 normalWorld,
                             float3 vertexWorld,
                             float3 viewWorld,
                             float3 lightSideWorld,
                             out float outSum)
{
    outSum = 0;
    if (weights.HasLastRough == false)
        return true;
    float sum = weights.IsLinkDirect == true ? 1 : 0;
    if (weights.Sum > 0)
    {
        float4 reverse;
        if (TryEvaluateScattering(inoutPath,
                                  depth,
                                  bsdf,
                                  normalWorld,
                                  lightSideWorld,
                                  viewWorld,
                                  MakeMaterialRandomContext(pixel, sample, depth),
                                  reverse) == false)
            return false;
        float reverseDensity = reverse.w * weights.LastLeaveCosine;
        if (weights.IsLinkDirect == true)
        {
            float3 deltaWorld = vertexWorld - weights.LastRoughWorld;
            float distanceSquared = dot(deltaWorld, deltaWorld);
            reverseDensity = distanceSquared > 0 ? reverseDensity / distanceSquared : 0;
        }
        sum += ComputeSquaredRatio(reverseDensity, weights.LastForwardDensity) * weights.Sum;
    }
    outSum = sum;
    return true;
}
// ComputeSubpathNextEventWeight: next-event estimation's weight at the rough camera vertex on `triangle` against every
// light strategy that splits the same path, which reaches it only when the light ray from the endpoint lands on it.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool ComputeSubpathNextEventWeight(inout PathSample inoutPath,
                                                                        uint pixel,
                                                                        uint sample,
                                                                        uint depth,
                                                                        SubpathWeights weights,
                                                                        LightProposal proposal,
                                                                        Bsdf bsdf,
                                                                        uint triangle,
                                                                        float3 positionWorld,
                                                                        float3 scatteringNormalWorld,
                                                                        float3 normalWorld,
                                                                        float3 viewWorld,
                                                                        float3 previousPositionWorld,
                                                                        float cameraForwardDensity,
                                                                        out float outWeight)
{
    outWeight = 1;
    float sum;
    if (ComputeCameraSubpathSum(inoutPath,
                                pixel,
                                sample,
                                depth,
                                weights,
                                bsdf,
                                normalWorld,
                                positionWorld,
                                viewWorld,
                                proposal.DirectionWorld,
                                sum) == false)
        return false;
    if (sum <= 0 || (proposal.HasLightEndpoint == false && proposal.HasFiniteEndpoint == true))
        return true;
    LightEndpoint endpoint = MakeProposalEndpoint(proposal);
    if (proposal.HasFiniteEndpoint == false &&
        TryPlaceDistantLightEndpoint(proposal.DirectionWorld, float2(0), true, positionWorld, endpoint) == false)
        return true;
    LightVertexDensities densities =
        EvaluateLightVertexDensities(endpoint, positionWorld, scatteringNormalWorld, previousPositionWorld, 0);
    if (densities.Light <= 0)
        return true;
    if (cameraForwardDensity <= 0)
    {
        outWeight = 0;
        return true;
    }
    Hit hit;
    if (TraceLightRay(inoutPath,
                      depth,
                      endpoint,
                      endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                 : NormalizeOrZero(positionWorld - endpoint.PositionWorld),
                      hit) == false)
        return false;
    if (hit.Triangle == triangle)
        outWeight = 1 / (1 + ComputeSquaredRatio(densities.Light, cameraForwardDensity) * sum);
    return true;
}
// ReferenceLightSubpathVertex: the rough light vertex that a light subpath connects to the camera vertex, with the
// multiple-importance state of the light subpath before it.
struct LightSubpathVertex
{
    float3 PositionWorld;
    float3 ScatteringNormalWorld;
    float3 NormalWorld;
    float3 ArrivalWorld; // Towards the light side, along which the light subpath arrived.
    float3 Throughput;   // Estimate of the light arriving along ArrivalWorld.
    float3 LastWorld;    // The rough light vertex before it, or the endpoint for the first rough vertex.
    Bsdf Material;
    uint Triangle;
    float ReverseDensity;
    float LastLeaveCosine;
    float LastReverseDensity;
    float LastSum;
    bool IsFirst;
    bool IsRelayed;
    bool IsLinkDirect;
};
// ComputeLightSubpathSum: the light subpath's ratio sum at `vertex` for the camera's BSDF density cameraPdf there.
float ComputeLightSubpathSum(LightSubpathVertex vertex, float cameraPdf)
{
    if (vertex.IsFirst == true)
        return vertex.IsRelayed == true
                   ? ComputeSquaredRatio(cameraPdf * vertex.LastLeaveCosine, vertex.LastReverseDensity)
                   : 1;
    float forward = cameraPdf * vertex.LastLeaveCosine;
    if (vertex.IsLinkDirect == true)
    {
        float3 deltaWorld = vertex.PositionWorld - vertex.LastWorld;
        float distanceSquared = dot(deltaWorld, deltaWorld);
        forward = distanceSquared > 0 ? forward / distanceSquared : 0;
    }
    return (vertex.IsLinkDirect == true ? 1 : 0) +
           ComputeSquaredRatio(forward, vertex.LastReverseDensity) * vertex.LastSum;
}
// ConnectLightSubpathVertex: the weighted contribution of rough light vertex `vertex` connected to the rough camera
// vertex on `triangle` by a binary visibility segment, without the light segment's optical transmission.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool ConnectLightSubpathVertex(inout PathSample inoutPath,
                                                                    uint pixel,
                                                                    uint sample,
                                                                    uint depth,
                                                                    SubpathWeights weights,
                                                                    uint triangle,
                                                                    float3 positionWorld,
                                                                    float3 scatteringNormalWorld,
                                                                    float3 normalWorld,
                                                                    float3 viewWorld,
                                                                    Bsdf bsdf,
                                                                    float3 throughput,
                                                                    float cameraForwardDensity,
                                                                    LightSubpathVertex vertex,
                                                                    CoatingRandomContext vertexRandom,
                                                                    out float3 outContribution)
{
    outContribution = 0;
    float3 connectionDeltaWorld = vertex.PositionWorld - positionWorld;
    float distanceSquared = dot(connectionDeltaWorld, connectionDeltaWorld);
    float connectionDistance = sqrt(distanceSquared);
    if (connectionDistance <= 0 || isfinite(connectionDistance) == false)
        return true;
    float3 connectionWorld = connectionDeltaWorld / connectionDistance;
    float3 vertexViewWorld = -connectionWorld;
    float receiverCosine = dot(normalWorld, connectionWorld);
    float receiverGeometricCosine = dot(scatteringNormalWorld, connectionWorld);
    float vertexGeometricCosine = dot(vertex.ScatteringNormalWorld, vertexViewWorld);
    float vertexCosine = dot(vertex.NormalWorld, vertex.ArrivalWorld);
    float arrivalGeometricCosine = dot(vertex.ScatteringNormalWorld, vertex.ArrivalWorld);
    if (receiverCosine <= 0 || receiverGeometricCosine <= 0 || vertexGeometricCosine <= 0 || vertexCosine <= 0 ||
        arrivalGeometricCosine <= 0)
        return true;
    float4 receiverEvaluation;
    float4 vertexEvaluation;
    float4 vertexReverse;
    if (TryEvaluateScattering(inoutPath,
                              depth,
                              bsdf,
                              normalWorld,
                              viewWorld,
                              connectionWorld,
                              MakeMaterialRandomContext(pixel, sample, depth),
                              receiverEvaluation) == false ||
        TryEvaluateScattering(inoutPath,
                              depth,
                              vertex.Material,
                              vertex.NormalWorld,
                              vertexViewWorld,
                              vertex.ArrivalWorld,
                              vertexRandom,
                              vertexEvaluation) == false ||
        TryEvaluateScattering(inoutPath,
                              depth,
                              vertex.Material,
                              vertex.NormalWorld,
                              vertex.ArrivalWorld,
                              vertexViewWorld,
                              vertexRandom,
                              vertexReverse) == false)
        return false;
    float cameraSum;
    if (ComputeCameraSubpathSum(inoutPath,
                                pixel,
                                sample,
                                depth,
                                weights,
                                bsdf,
                                normalWorld,
                                positionWorld,
                                viewWorld,
                                connectionWorld,
                                cameraSum) == false)
        return false;
    // A strategy that the receiver's own density cannot sample takes no weight.
    if (vertex.ReverseDensity <= 0 || (cameraSum > 0 && cameraForwardDensity <= 0))
        return true;
    float vertexForward = receiverEvaluation.w * vertexGeometricCosine / distanceSquared;
    float receiverReverse = vertexReverse.w * receiverGeometricCosine / distanceSquared;
    float lightSum =
        ComputeSquaredRatio(vertexForward, vertex.ReverseDensity) * ComputeLightSubpathSum(vertex, vertexEvaluation.w);
    float cameraTerm = cameraSum > 0 ? ComputeSquaredRatio(receiverReverse, cameraForwardDensity) * cameraSum : 0;
    float weight = 1 / (1 + lightSum + cameraTerm);
    float scale =
        receiverCosine * vertexGeometricCosine / distanceSquared * vertexCosine / arrivalGeometricCosine * weight;
    float3 contribution = throughput * ProjectSpectrum(inoutPath, receiverEvaluation.xyz) *
                          (ProjectSpectrum(inoutPath, vertexEvaluation.xyz) * vertex.Throughput) * scale;
    if (IsValidContribution(contribution) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
        return false;
    }
    if (HasPositiveComponent(contribution) == false)
        return true;
    // Binary visibility of the connection between the two rough vertices.
    float3 startWorld = OffsetOrigin(positionWorld, triangle, connectionWorld);
    float3 endWorld = OffsetOrigin(vertex.PositionWorld, vertex.Triangle, vertexViewWorld);
    float3 segmentWorld = endWorld - startWorld;
    float segmentDistance = length(segmentWorld);
    if (isfinite(segmentDistance) == false || segmentDistance <= 0 || IsWithinWorld(startWorld) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
        return false;
    }
    Ray shadow;
    shadow.OriginWorld = startWorld;
    shadow.DirectionWorld = segmentWorld / segmentDistance;
    shadow.MinimumDistanceWorld = 0;
    shadow.MaximumDistanceWorld = ComputeSurfaceEndpointLimit(segmentDistance);
    CountQuery(inoutPath, true);
    Hit blocker = TraceScene(shadow, true);
    if (blocker.HasExceededStack == true)
    {
        inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
        return false;
    }
    if (blocker.Triangle == NO_TRIANGLE)
        outContribution = contribution;
    return true;
}
// ConnectLightSubpath: ReferenceOpticalPathSampling::BidirectionalLightSubpaths at the rough camera vertex on
// `triangle`. The light subpath scatters from rough vertex to rough vertex, through glass between them, until the path
// has the capture's surface vertices, and connects each rough vertex to the camera vertex; an emissive triangle's light
// ray may reach its first rough vertex through glass, whose relayed optical connection the light segment then keeps.
// False marks the path invalid. This stage, its vertex connection and next-event weight, the light subpath's start and
// TraceMediumLight stay out of TracePath: inlined, they quadrupled the optical Metal pipeline compile and took the
// compiler service past its 500 MB jetsam limit (see "Metal compute compile memory" in
// docs/architecture/renderer-systems.md).
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool ConnectLightSubpath(inout PathSample inoutPath,
                                                              uint pixel,
                                                              uint sample,
                                                              uint depth,
                                                              SubpathWeights weights,
                                                              uint triangle,
                                                              float3 positionWorld,
                                                              float3 scatteringNormalWorld,
                                                              float3 normalWorld,
                                                              float3 viewWorld,
                                                              Bsdf bsdf,
                                                              float3 throughput,
                                                              float cameraForwardDensity)
{
    uint lightCount = GetLightCount();
    LightSubpathStart start;
    if (SampleLightSubpathStart(inoutPath, pixel, sample, depth, lightCount, start) == false)
        return false;
    if (start.HasStart == false)
        return true;
    LightEndpoint endpoint = start.Endpoint;
    bool isEmissiveTriangle = endpoint.Triangle != NO_TRIANGLE;
    uint vertexBudget = Dimensions.z - (depth + 1);
    // The light segment's glass events in the light's order: position and index, and LIGHT_GLASS_* flags.
    float4 glassEvents[LUDUS_WAVE_CONNECTION_LEGS - 1];
    uint glassFlags = 0;
    uint glassCount = 0;
    bool hasGlassOverflow = false;
    // The camera's throughput of the light segment's glass events.
    float3 glassThroughput = 1;
    float3 directionWorld = start.DirectionWorld;
    float3 originWorld = OffsetLightEndpoint(endpoint, directionWorld);
    // The light subpath's BSDF density per steradian of the direction that left its last vertex.
    float linkPdf = endpoint.IsDistant == true ? 0 : EvaluateLightDirectionPdf(endpoint, directionWorld);
    LightSubpathVertex vertex = (LightSubpathVertex)0;
    vertex.LastSum = 1;
    vertex.IsFirst = true;
    vertex.IsLinkDirect = true;
    vertex.LastWorld = endpoint.PositionWorld;
    vertex.LastLeaveCosine = isEmissiveTriangle == true ? abs(dot(endpoint.NormalWorld, directionWorld)) : 0;
    uint firstTriangle = NO_TRIANGLE;
    float3 firstWorld = 0;
    float3 firstArrivalWorld = 0;
    LightProposal firstProposal = (LightProposal)0;
    uint roughCount = 0;
    float3 sum = 0;
    for (uint index = 0; index < vertexBudget; ++index)
    {
        Hit hit;
        if (TraceSubpathRay(inoutPath, depth, originWorld, directionWorld, hit) == false)
            return false;
        if (hit.Triangle == NO_TRIANGLE)
            break;
        uint hitTriangle = hit.Triangle;
        float3 pointWorld = GetPositionWorld(hitTriangle, hit.U, hit.V);
        float3 arrivalWorld = -directionWorld;
        float3 geometricNormalWorld = GetOrientedGeometricNormalWorld(hitTriangle, hit.U, hit.V);
        bool isBackFace = dot(geometricNormalWorld, arrivalWorld) < 0;
        float3 vertexScatteringNormalWorld = isBackFace == true ? -geometricNormalWorld : geometricNormalWorld;
        float arrivalCosine = dot(vertexScatteringNormalWorld, arrivalWorld);
        if (arrivalCosine <= 0)
            break;
        float3 vertexNormalWorld;
        Bsdf vertexBsdf;
        if (TryPrepareSurface(inoutPath,
                              depth,
                              hitTriangle,
                              hit.U,
                              hit.V,
                              geometricNormalWorld,
                              isBackFace,
                              vertexNormalWorld,
                              vertexBsdf) == false)
            return false;
        CoatingRandomContext random = MakeMaterialRandomContext(pixel, sample, depth + 1 + index);
        // A smooth conductor is a mirror, as on the camera subpath: like glass, it relays and is never a rough vertex.
        bool isSmoothConductor = IsOpticalSmoothConductor(vertexBsdf);
        ScatteringSample scattering = (ScatteringSample)0;
        if (isSmoothConductor == true)
        {
            SmoothConductorSample mirror =
                SampleSmoothConductor(vertexBsdf.Eta, vertexBsdf.K, vertexNormalWorld, arrivalWorld);
            scattering.DirectionWorld = mirror.DirectionWorld;
            scattering.Weight = mirror.Weight;
            scattering.IsAccepted = mirror.HasSample;
            scattering.IsSpecular = true;
        }
        else if (TrySampleScattering(
                     inoutPath,
                     depth,
                     vertexBsdf,
                     vertexNormalWorld,
                     arrivalWorld,
                     float3(
                         RandomValue(pixel,
                                     sample,
                                     GetLightSubpathDimension(depth, index, LUDUS_REFERENCE_LIGHT_SUBPATH_LOBE_SLOT)),
                         RandomValue(pixel,
                                     sample,
                                     GetLightSubpathDimension(depth, index, LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_SLOT)),
                         RandomValue(
                             pixel,
                             sample,
                             GetLightSubpathDimension(depth, index, LUDUS_REFERENCE_LIGHT_SUBPATH_SECOND_SLOT))),
                     random,
                     scattering) == false)
            return false;
        bool isTransmitted = scattering.IsSpecular == true && dot(vertexNormalWorld, scattering.DirectionWorld) < 0;
        float side = dot(vertexScatteringNormalWorld, scattering.DirectionWorld);
        bool isSampleOnSide = scattering.IsAccepted == true &&
                              ((isTransmitted == true && side < 0) || (isTransmitted == false && side > 0));
        if (IsDielectricModel(vertexBsdf.Model) == true || isSmoothConductor == true)
        {
            // Glass on the light segment relays only an emissive triangle's light; later glass joins rough vertices.
            if (isSampleOnSide == false || (roughCount == 0 && isEmissiveTriangle == false))
                break;
            // The camera's weight of the event: a mirror's reflectance is reciprocal, and glass's light-side weight
            // inverts the camera's.
            float3 cameraWeight = isSmoothConductor == true ? scattering.Weight : 1 / scattering.Weight;
            if (roughCount == 0)
            {
                glassThroughput *= ProjectSpectrum(inoutPath, cameraWeight);
                if (glassCount < LUDUS_WAVE_CONNECTION_LEGS - 1)
                {
                    glassEvents[glassCount] = float4(
                        pointWorld,
                        isSmoothConductor == true
                            ? 1.0
                            : ComputeDielectricIndex(vertexBsdf.Eta.x, vertexBsdf.K.x, inoutPath.WavelengthNanometers));
                    uint flags = (vertexBsdf.Model == MaterialModel::Dielectric ? LIGHT_GLASS_SOLID_BIT : 0u) |
                                 (vertexBsdf.IsViewerInside == true ? LIGHT_GLASS_INSIDE_BIT : 0u) |
                                 (isTransmitted == false ? LIGHT_GLASS_REFLECTED_BIT : 0u);
                    glassFlags |= flags << (LIGHT_GLASS_FLAG_BITS * glassCount);
                    ++glassCount;
                }
                else
                    hasGlassOverflow = true;
            }
            else
            {
                vertex.Throughput *= ProjectSpectrum(inoutPath, cameraWeight);
                vertex.IsLinkDirect = false;
            }
            if (IsValidContribution(glassThroughput) == false || IsValidContribution(vertex.Throughput) == false)
            {
                MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
                return false;
            }
            directionWorld = scattering.DirectionWorld;
            originWorld = OffsetOrigin(pointWorld, hitTriangle, directionWorld);
            continue;
        }
        // The rough light vertex u_m.
        ++roughCount;
        vertex.Triangle = hitTriangle;
        vertex.PositionWorld = pointWorld;
        vertex.ScatteringNormalWorld = vertexScatteringNormalWorld;
        vertex.NormalWorld = vertexNormalWorld;
        vertex.ArrivalWorld = arrivalWorld;
        vertex.Material = vertexBsdf;
        if (roughCount == 1)
        {
            vertex.IsFirst = true;
            vertex.IsRelayed = glassCount != 0 || hasGlassOverflow == true;
            firstTriangle = hitTriangle;
            firstWorld = pointWorld;
            firstArrivalWorld = arrivalWorld;
            if (vertex.IsRelayed == false)
            {
                // The light segment without glass: next-event estimation's proposal at u_1 for the same endpoint.
                vertex.ReverseDensity =
                    EvaluateLightVertexDensities(endpoint, pointWorld, vertexScatteringNormalWorld, positionWorld, 0)
                        .Light;
                ReferenceIncidentLight incident =
                    isEmissiveTriangle == true
                        ? EvaluateTriangleIncidentLight(start.Choice.Index, start.Barycentric, pointWorld)
                        : (endpoint.IsDistant == true
                               ? start.Distant
                               : EvaluateAnalyticIncidentLight(pixel, sample, depth, start.Choice.Index, pointWorld));
                firstProposal = MakeLightProposal(start.Choice, incident, pointWorld, lightCount);
                if (isfinite(firstProposal.Pdf) == false || firstProposal.Pdf < 0 ||
                    IsValidContribution(firstProposal.Radiance) == false)
                {
                    MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
                    return false;
                }
                if (firstProposal.Pdf <= 0 || vertex.ReverseDensity <= 0 ||
                    HasPositiveComponent(firstProposal.Radiance) == false)
                    break;
                vertex.Throughput = ProjectSpectrum(inoutPath, firstProposal.Radiance) *
                                    (arrivalCosine / (firstProposal.Pdf * vertex.ReverseDensity));
            }
            else
            {
                // Through glass: the emitter's radiance over the light subpath's densities of y0 and its direction.
                uint emitterInstance = GetInstance(endpoint.Triangle);
                float2 emitterUv = GetTexcoordUv(endpoint.Triangle, start.Barycentric.x, start.Barycentric.y);
                float emitterArea = GetArea(endpoint.Triangle);
                float emitterDensity =
                    emitterArea > 0 ? GetEmitterSelection(start.Choice.Index, lightCount) / emitterArea : 0;
                vertex.ReverseDensity = linkPdf * arrivalCosine;
                vertex.LastReverseDensity = emitterDensity;
                if (emitterDensity <= 0 || vertex.ReverseDensity <= 0 ||
                    IsOpaque(emitterInstance,
                             emitterUv,
                             GetVertexAlpha(endpoint.Triangle, start.Barycentric.x, start.Barycentric.y)) == false)
                    break;
                vertex.Throughput = ProjectSpectrum(inoutPath, SampleEmission(emitterInstance, emitterUv)) *
                                    glassThroughput * (vertex.LastLeaveCosine / (emitterDensity * linkPdf));
            }
        }
        else
        {
            vertex.IsFirst = false;
            float reverse = linkPdf * arrivalCosine;
            if (vertex.IsLinkDirect == true)
            {
                float3 deltaWorld = pointWorld - vertex.LastWorld;
                float distanceSquared = dot(deltaWorld, deltaWorld);
                reverse = distanceSquared > 0 ? reverse / distanceSquared : 0;
            }
            vertex.ReverseDensity = reverse;
        }
        if (IsValidContribution(vertex.Throughput) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
            return false;
        }
        if (HasPositiveComponent(vertex.Throughput) == false)
            break;
        float3 contribution;
        if (ConnectLightSubpathVertex(inoutPath,
                                      pixel,
                                      sample,
                                      depth,
                                      weights,
                                      triangle,
                                      positionWorld,
                                      scatteringNormalWorld,
                                      normalWorld,
                                      viewWorld,
                                      bsdf,
                                      throughput,
                                      cameraForwardDensity,
                                      vertex,
                                      random,
                                      contribution) == false)
            return false;
        sum += contribution;
        // Continue from u_m with the light's direction convention: the light arrived along arrivalWorld.
        if (index + 1 >= vertexBudget || isSampleOnSide == false || scattering.IsSpecular == true)
            break;
        float4 cameraEvaluation;
        if (TryEvaluateScattering(inoutPath,
                                  depth,
                                  vertexBsdf,
                                  vertexNormalWorld,
                                  scattering.DirectionWorld,
                                  arrivalWorld,
                                  random,
                                  cameraEvaluation) == false)
            return false;
        float shadingArrival = dot(vertexNormalWorld, arrivalWorld);
        float leaveCosine = abs(dot(vertexScatteringNormalWorld, scattering.DirectionWorld));
        float3 factor = 0;
        if (IsCoatedModel(vertexBsdf.Model) == true)
        {
            // The layered sample's weight in the light's convention, turned into the camera's by reciprocity.
            float shadingLeave = dot(vertexNormalWorld, scattering.DirectionWorld);
            factor = shadingLeave > 0 ? ProjectSpectrum(inoutPath, scattering.Weight) *
                                            (shadingArrival * leaveCosine / (shadingLeave * arrivalCosine))
                                      : float3(0);
        }
        else if (scattering.Pdf > 0)
            factor = ProjectSpectrum(inoutPath, cameraEvaluation.xyz) *
                     (shadingArrival * leaveCosine / (arrivalCosine * scattering.Pdf));
        float3 nextThroughput = vertex.Throughput * factor;
        if (IsValidContribution(nextThroughput) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
            return false;
        }
        if (HasPositiveComponent(nextThroughput) == false || (scattering.MisPdf > 0) == false)
            break;
        vertex.LastSum = ComputeLightSubpathSum(vertex, cameraEvaluation.w);
        vertex.LastReverseDensity = vertex.ReverseDensity;
        vertex.LastWorld = pointWorld;
        vertex.LastLeaveCosine = leaveCosine;
        vertex.IsLinkDirect = true;
        vertex.Throughput = nextThroughput;
        linkPdf = scattering.MisPdf;
        directionWorld = scattering.DirectionWorld;
        originWorld = OffsetOrigin(pointWorld, hitTriangle, directionWorld);
    }
    if (HasPositiveComponent(sum) == false)
        return true;
    // The light segment's optical connection, shared by every vertex of the subpath.
    float3 transmission;
    if (glassCount == 0 && hasGlassOverflow == false)
    {
        if (TraceProposal(inoutPath,
                          firstProposal,
                          firstTriangle,
                          firstWorld,
                          pixel,
                          sample,
                          depth,
                          GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_LIGHT_VERTEX_SLOT),
                          MakeNoPendingMeasurement(),
                          transmission) == false)
        {
            MarkInvalid(inoutPath,
                        depth,
                        (inoutPath.Status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0
                            ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                            : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
            return false;
        }
    }
    else
    {
        // Replay the light segment's glass events in the camera's order, as the camera's relay records them.
        WaveRelay relay = BeginWaveRelay(OffsetOrigin(firstWorld, firstTriangle, firstArrivalWorld));
        for (uint glassEvent = glassCount; glassEvent > 0; --glassEvent)
        {
            float4 glass = glassEvents[glassEvent - 1];
            uint flags = glassFlags >> (LIGHT_GLASS_FLAG_BITS * (glassEvent - 1));
            bool isLightInside = (flags & LIGHT_GLASS_INSIDE_BIT) != 0;
            bool isReflected = (flags & LIGHT_GLASS_REFLECTED_BIT) != 0;
            AppendWaveRelayEvent(relay,
                                 (flags & LIGHT_GLASS_SOLID_BIT) != 0,
                                 glass.w,
                                 isReflected == true ? isLightInside : isLightInside == false,
                                 isReflected,
                                 glass.xyz);
        }
        // A light segment with more glass events than a relay holds: one more event marks the relay conflicting.
        if (hasGlassOverflow == true)
        {
            float4 glass = glassEvents[0];
            AppendWaveRelayEvent(relay, false, glass.w, false, false, glass.xyz);
        }
        CountQuery(inoutPath, true);
        float2 field = float2(0);
        bool isAdmitted;
        WaveQuery status = EvaluateWaveRelay((SceneContext)0,
                                             relay,
                                             OffsetLightEndpoint(endpoint, start.DirectionWorld),
                                             GetOpticalWavelengthWorld(inoutPath),
                                             GetWaveConnectionOperator(),
                                             isAdmitted,
                                             field);
        float relayed;
        WaveJonesAnisotropy noAnisotropy = (WaveJonesAnisotropy)0;
        if (TryResolveRelayTransmission(inoutPath,
                                        depth,
                                        status,
                                        isAdmitted,
                                        MakeReferenceOpticalJones(field, noAnisotropy, float3(0)),
                                        relayed) == false)
            return false;
        transmission = relayed;
    }
    AddTransport(inoutPath, sum * transmission, depth + 1, false);
    return true;
}
// ComputeRelayedEmissionWeight: the weight of emission that the camera found through glass after its last rough vertex
// against the light strategies whose light segment reaches that vertex through the same glass.
float ComputeRelayedEmissionWeight(SubpathWeights weights,
                                   uint lightCount,
                                   uint triangle,
                                   float3 geometricNormalWorld,
                                   float3 viewWorld)
{
    uint emitter;
    float area = GetArea(triangle);
    if (weights.HasLastRough == false || weights.Sum <= 0 || FindEmitter(triangle, emitter) == false || area <= 0)
        return 1;
    LightEndpoint endpoint = (LightEndpoint)0;
    endpoint.Triangle = triangle;
    endpoint.NormalWorld = geometricNormalWorld;
    endpoint.IsTwoSided = IsEmissionTwoSided(GetInstance(triangle));
    float emitterDensity = GetEmitterSelection(emitter, lightCount) / area;
    float cameraEndpointDensity = weights.LinkPdf * abs(dot(geometricNormalWorld, viewWorld));
    float lightVertexDensity = EvaluateLightDirectionPdf(endpoint, viewWorld) * weights.LastLeaveCosine;
    if (weights.LastForwardDensity <= 0 || cameraEndpointDensity <= 0)
        return 0;
    return 1 / (1 + ComputeSquaredRatio(emitterDensity, cameraEndpointDensity) *
                        ComputeSquaredRatio(lightVertexDensity, weights.LastForwardDensity) * weights.Sum);
}
#endif
// --- Single scattering in a homogeneous medium -----------------------------------------------------------------
// QueueMediumScattering in reference_path.cpp owns the declared estimator, its attribution and the same operation
// order: one event per traced segment through the medium, uniform in distance over the span between its first and last
// boundary crossing, the medium's phase function (and, in a polarimetric capture, its Mueller matrix) and one light
// sample per light technique, never continued.

// Dimension `slot` of the medium scattering event on the segment that ends at the vertex of `depth`.
uint GetMediumDimension(uint depth, uint slot)
{
    return LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION + LUDUS_REFERENCE_MEDIUM_DIMENSIONS * depth + slot;
}
// Trace one light sample scattered at positionWorld inside the medium (QueueMediumLight and QueueMediumShadow in
// reference_path.cpp); false reports a failure, already marked.
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool TraceMediumLight(inout PathSample inoutPath,
                                                           float3 positionWorld,
                                                           float3 pathDirectionWorld,
                                                           uint pixel,
                                                           uint sample,
                                                           float3 weight,
                                                           ReferenceIncidentLight incident,
                                                           float lightProbability,
                                                           uint depth)
{
    if (incident.HasFailed == true || IsFiniteBits(lightProbability) == false || lightProbability < 0 ||
        IsValidContribution(incident.Radiance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    if (lightProbability <= 0 || HasPositiveComponent(incident.Radiance) == false)
        return true;
    // The light propagates along -DirectionWorld and leaves toward the camera along -pathDirectionWorld.
    WavePhaseModel phaseModel = GetMediumPhaseModel();
    float phase = EvaluateWavePhase(phaseModel, clamp(dot(incident.DirectionWorld, pathDirectionWorld), -1.0, 1.0));
    float3 contribution = weight * incident.Radiance * (phase / lightProbability);
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (IsPolarimetric() == true)
    {
        WavePolarization lit = inoutPath.Polarization;
        ScatterWavePhasePolarization(lit, -incident.DirectionWorld, phaseModel);
        contribution *= MeasureReferenceEmission(lit);
    }
#endif
    if (IsValidContribution(contribution) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
        return false;
    }
    Ray shadow;
    shadow.OriginWorld = positionWorld;
    shadow.DirectionWorld = incident.DirectionWorld;
    shadow.MinimumDistanceWorld = 0;
    shadow.MaximumDistanceWorld = incident.DistanceWorld;
    if (incident.HasFiniteEndpoint == true)
    {
        float3 endWorld = incident.PositionWorld;
        if (incident.IsDelta == false && TryOffsetOrigin(incident.PositionWorld,
                                                         incident.ErrorWorld,
                                                         incident.NormalWorld,
                                                         -shadow.DirectionWorld,
                                                         endWorld) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
            return false;
        }
        float3 deltaWorld = endWorld - positionWorld;
        float distanceWorld = length(deltaWorld);
        if (distanceWorld <= 0 || IsFiniteBits(distanceWorld) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
            return false;
        }
        shadow.DirectionWorld = deltaWorld / distanceWorld;
        shadow.MaximumDistanceWorld = NextFloatDown(distanceWorld);
    }
    // The event's inside count follows from every crossing of the light ray.
    uint inside = 0;
    float3 mediumTransmittance;
    if (AttenuateMediumSegment(shadow.OriginWorld,
                               shadow.DirectionWorld,
                               shadow.MaximumDistanceWorld,
                               true,
                               inside,
                               mediumTransmittance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
        return false;
    }
    CountQuery(inoutPath, true);
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    if (HasOpticalConnections() == true)
    {
        // A volume event ends coherence as a rough vertex does: the light connects to the event optically, and the
        // medium attenuates the connection along its straight segment (QueueMediumShadow).
        float3 towardLightWorld = shadow.DirectionWorld;
        if (incident.HasFiniteEndpoint == false)
            towardLightWorld = SampleReferenceCoherenceDirection(
                pixel,
                sample,
                towardLightWorld,
                incident.CoherenceWidthWorld,
                GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT));
        float2 field;
        WaveQuery status =
            EvaluateReferenceWaveConnection(incident.HasFiniteEndpoint,
                                            shadow.OriginWorld + shadow.DirectionWorld * shadow.MaximumDistanceWorld,
                                            shadow.OriginWorld,
                                            towardLightWorld,
                                            shadow.MaximumDistanceWorld,
                                            GetOpticalWavelengthWorld(inoutPath),
                                            GetWaveConnectionOperator(),
                                            field);
        if (status != WaveQuery::Ready)
        {
            if (status == WaveQuery::Invalid)
                MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
            else
            {
                inoutPath.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
                MarkInvalid(inoutPath,
                            depth,
                            status == WaveQuery::Capacity ? LUDUS_REFERENCE_FAILURE_OPTICAL_REGION_CAPACITY
                                                          : LUDUS_REFERENCE_FAILURE_OPTICAL_PROPAGATION_CAPACITY);
            }
            return false;
        }
        float waveTransmission = dot(field, field);
        if (IsFiniteBits(waveTransmission) == false || waveTransmission < 0)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_DIRECT_CONTRIBUTION);
            return false;
        }
        AddTransport(inoutPath, contribution * mediumTransmittance * waveTransmission, depth, false);
        return true;
    }
#endif
    // Light geometry must not occlude its own sampled emission. A delta light has no geometry.
    if (incident.HasFiniteEndpoint == true && incident.IsDelta == false)
    {
        shadow.MaximumDistanceWorld = ComputeSurfaceEndpointLimit(shadow.MaximumDistanceWorld);
    }
    float transmittance;
    uint status;
    bool isValidSegment = TryTraceShadow(shadow,
                                         NO_TRIANGLE,
                                         incident.PositionWorld,
                                         incident.IsDelta,
                                         incident.HasFiniteEndpoint,
                                         transmittance,
                                         status);
    inoutPath.Status |= status;
    if (isValidSegment == false)
    {
        MarkInvalid(inoutPath,
                    depth,
                    (status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0 ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                                                                  : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
        return false;
    }
    if (transmittance > 0)
    {
        AddTransport(inoutPath, contribution * mediumTransmittance * transmittance, depth, false);
    }
    return true;
}
// Draw the single-scattering event of the traced segment `ray` over [0, lengthWorld] and trace its light samples
// (QueueMediumScattering in reference_path.cpp), before the segment's transmittance multiplies `throughput`. False
// reports a failure, already marked. Kept out of TracePath: inlined, its light samples' second traversal and light
// evaluations quadrupled the Metal pipeline compile and took the compiler service near its 500 MB jetsam limit (see
// "Metal compute compile memory" in docs/architecture/renderer-systems.md).
LUDUS_SHADER_NOINLINE_WHEN_SUPPORTED bool TraceMediumScattering(inout PathSample inoutPath,
                                                                Ray ray,
                                                                float lengthWorld,
                                                                float3 throughput,
                                                                uint pixel,
                                                                uint sample,
                                                                uint depth)
{
    float spanStartWorld = 0;
    float spanEndWorld = 0;
    uint startInside = 0;
    if (FindMediumSpan(ray.OriginWorld,
                       ray.DirectionWorld,
                       lengthWorld,
                       depth == 0,
                       inoutPath.MediumInside,
                       spanStartWorld,
                       spanEndWorld,
                       startInside) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
        return false;
    }
    float spanWorld = spanEndWorld - spanStartWorld;
    if (spanWorld <= 0)
        return true;
    float eventWorld =
        spanStartWorld +
        RandomValue(pixel, sample, GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_DISTANCE_SLOT)) * spanWorld;
    uint inside = startInside;
    float3 transmittance;
    if (AttenuateMediumSegment(ray.OriginWorld, ray.DirectionWorld, eventWorld, false, inside, transmittance) == false)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
        return false;
    }
    if (inside == 0)
        return true; // The event fell between two pieces of the medium.
    float3 positionWorld = ray.OriginWorld + ray.DirectionWorld * eventWorld;
    // The uniform distance density is 1 / spanWorld.
    float3 weight = throughput * transmittance * GetMediumScatteringPerWorld() * spanWorld;
    if (Tile.x != 0)
    {
        uint selected = 0;
        if (Tile.x > 1 &&
            TrySampleRandomBounded(
                Sampling.xy,
                PixelRandomAddress(pixel, sample, GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_DIRECTIONAL_SLOT)),
                Tile.x,
                selected) == false)
        {
            MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
            return false;
        }
        ReferenceIncidentLight directional =
            EvaluateAnalyticIncidentLightAt(pixel,
                                            sample,
                                            GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT),
                                            selected,
                                            positionWorld);
        if (TraceMediumLight(inoutPath,
                             positionWorld,
                             ray.DirectionWorld,
                             pixel,
                             sample,
                             weight,
                             directional,
                             1 / float(Tile.x),
                             depth) == false)
            return false;
    }
    uint lightCount = GetLightCount();
    ReferenceLightChoice choice =
        SelectReferenceLightAt(pixel,
                               sample,
                               lightCount,
                               GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_SELECTION_SLOT),
                               GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_EMITTER_SLOT),
                               false);
    if (choice.Kind == ReferenceLightChoiceKind::Invalid)
    {
        MarkInvalid(inoutPath, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
        return false;
    }
    if (choice.Kind == ReferenceLightChoiceKind::None)
        return true;
    float first = RandomValue(pixel, sample, GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_INCIDENT_FIRST_SLOT));
    float second = RandomValue(pixel, sample, GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_INCIDENT_SECOND_SLOT));
    ReferenceIncidentLight incident = (ReferenceIncidentLight)0;
    if (choice.Kind == ReferenceLightChoiceKind::Analytic)
        incident = EvaluateAnalyticIncidentLightAt(pixel,
                                                   sample,
                                                   GetMediumDimension(depth, LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT),
                                                   choice.Index,
                                                   positionWorld);
    else if (choice.Kind == ReferenceLightChoiceKind::Triangle)
        incident = EvaluateTriangleIncidentLight(choice.Index, SampleTriangleBarycentric(first, second), positionWorld);
    else
        incident = SampleEnvironmentIncidentLightAt(first, second);
    return TraceMediumLight(inoutPath,
                            positionWorld,
                            ray.DirectionWorld,
                            pixel,
                            sample,
                            weight,
                            incident,
                            EvaluateSampledLightProbability(choice, incident, positionWorld, lightCount),
                            depth);
}
PathSample TracePath(uint pixel, uint sample)
{
    PathSample path;
    path.Emission = 0;
    path.Direct = 0;
    path.Indirect = 0;
    path.Status = 0;
    path.Failure = LUDUS_REFERENCE_FAILURE_NONE;
    path.MediumInside = 0;
    path.WavelengthNanometers = 0;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    path.Polarization = (WavePolarization)0;
#endif
    if (SurfaceLayout.x != LUDUS_GPU_PREVIEW_SURFACE_WORDS || SurfaceLayout.z != LUDUS_GPU_PREVIEW_KERNEL_VERSION)
    {
        MarkInvalid(path, 0, LUDUS_REFERENCE_FAILURE_INVALID_SCENE_LAYOUT);
        return path;
    }
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS == 0
    // A geometric kernel never estimates an optical capture's integral; the renderer dispatches the optical kernel.
    if (Options.y != 0)
    {
        MarkInvalid(path, 0, LUDUS_REFERENCE_FAILURE_INVALID_SCENE_LAYOUT);
        return path;
    }
#endif
    Ray ray;
    if (GenerateCameraRay(pixel, sample, ray) == false)
    {
        MarkInvalid(path, 0, LUDUS_REFERENCE_FAILURE_INVALID_CAMERA_RAY);
        return path;
    }
    float3 throughput = 1;
    float3 previousPositionWorld = 0;
    float previousPdf = 0;
    bool isPreviousSpecular = false;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
    // Glass events since the last rough vertex, for relayed optical connections (reference_path.cpp).
    WaveRelay relay = BeginWaveRelay(ray.OriginWorld);
    // ReferenceOpticalPathSampling::BidirectionalLightSubpaths: the camera subpath's multiple-importance state.
    SubpathWeights weights = (SubpathWeights)0;
    if (HasOpticalConnections() == true && (Sampling.z & VISIBLE_SPECTRUM_FLAG) != 0)
        path.WavelengthNanometers =
            SampleWavelengthNanometers(RandomValue(pixel, sample, LUDUS_REFERENCE_WAVELENGTH_DIMENSION), 0);
    if (IsPolarimetric() == true)
    {
        float4 analyzer = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_ANALYZER_WORD);
        if (analyzer.w > 0)
            path.Polarization =
                MakeWaveEllipticalSensorPolarization(-ray.DirectionWorld,
                                                     analyzer.xyz,
                                                     GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_ELLIPTICITY_WORD).x);
        else
            path.Polarization = MakeWaveSensorPolarization(-ray.DirectionWorld, analyzer.xyz, false);
        // The birefringent plate between the scene and the analyzer (reference_path.cpp).
        float4 plateNormal = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_PLATE_NORMAL_WORD);
        if (plateNormal.w > 0)
        {
            float4 plateAxis = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_PLATE_AXIS_WORD);
            float4 plateIndices = GetPolarizerWord(LUDUS_REFERENCE_POLARIZATION_PLATE_INDEX_WORD);
            ApplyWaveBirefringentPlate(path.Polarization,
                                       plateNormal.xyz,
                                       plateAxis.xyz,
                                       plateIndices.xy,
                                       2 * PI * plateAxis.w / GetOpticalWavelengthWorld(path));
        }
    }
#endif
    uint lights = GetLightCount();
    // The resampled modes keep the previous vertex's receiver and Z-hat for the BSDF-hit density.
    bool isResampled = IsResampled();
    float emissiveCategoryProbability = GetEmissiveCategoryProbability(lights);
    ReferenceReceiverFrame previousFrame = (ReferenceReceiverFrame)0;
    TargetTotal previousTotal = MakeTargetTotal();
    uint sourceTriangle = NO_TRIANGLE;
    for (uint depth = 0;;)
    {
        CountQuery(path, false);
        Hit hit = TraceSceneExcluding(ray, false, uint2(sourceTriangle, NO_TRIANGLE));
        if (hit.HasExceededStack == true)
        {
            path.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
            return path;
        }
        // Draw the segment's single-scattering event before its transmittance reaches the throughput.
        float segmentLengthWorld = hit.Triangle == NO_TRIANGLE ? ray.MaximumDistanceWorld : hit.DistanceWorld;
        if (IsMediumScattering() == true &&
            TraceMediumScattering(path, ray, segmentLengthWorld, throughput, pixel, sample, depth) == false)
            return path;
        // Attenuate the traced segment to its hit or range end; the primary first derives the camera's medium.
        float3 segmentTransmittance;
        if (AttenuateMediumSegment(ray.OriginWorld,
                                   ray.DirectionWorld,
                                   hit.Triangle == NO_TRIANGLE ? ray.MaximumDistanceWorld : hit.DistanceWorld,
                                   depth == 0,
                                   path.MediumInside,
                                   segmentTransmittance) == false)
        {
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_MEDIUM_CROSSING);
            return path;
        }
        throughput *= segmentTransmittance;
        if (hit.Triangle == NO_TRIANGLE)
        {
            bool hasSky = depth == 0 && Tile.w != 0;
            bool shouldFilterEnvironment =
                hasSky == true && SceneValue(Tile.w - 1 + LUDUS_REFERENCE_SKY_FILTER_ENVIRONMENT).w > 0;
            float4 environment = EvaluateEnvironmentWorld(ray.DirectionWorld, shouldFilterEnvironment);
            if (hasSky == true)
            {
                environment.xyz += EvaluateReferenceSky(Tile.w - 1, ray.DirectionWorld);
            }
            float lightPdf = ComputeEnvironmentLightPdf(environment.w, lights);
            float weight = depth == 0 || isPreviousSpecular == true
                               ? 1
                               : (HasOpticalConnections() == true ? 0 : PowerWeight(previousPdf, lightPdf));
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
            ReferenceOpticalJones relayJones = (ReferenceOpticalJones)0;
            if (depth > 0 && isPreviousSpecular == true && HasOpticalConnections() == true &&
                HasPositiveComponent(environment.xyz) == true)
            {
                // The environment seen through glass: its distant connection along the escaped direction, relayed
                // back through the glass events to the vertex that ended coherence, as an emitter's is. A black
                // environment adds nothing and needs no connection.
                CountQuery(path, true);
                float2 field = float2(0);
                WaveJonesAnisotropy anisotropy = (WaveJonesAnisotropy)0;
                float3 axisXWorld;
                bool isAdmitted;
                WaveQuery status = EvaluateDistantWaveBoundaryRelay(
                    (SceneContext)0,
                    relay,
                    SampleReferenceCoherenceDirection(
                        pixel,
                        sample,
                        ray.DirectionWorld,
                        SceneValue(SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS).y,
                        GetCoherenceDimension(depth - 1, LUDUS_REFERENCE_COHERENCE_RELAY_SLOT)),
                    GetOpticalWavelengthWorld(path),
                    GetWaveConnectionOperator(),
                    IsConductingEdge(),
                    isAdmitted,
                    anisotropy,
                    axisXWorld,
                    field);
                relayJones = MakeReferenceOpticalJones(field, anisotropy, axisXWorld);
                float transmission;
                if (TryResolveRelayTransmission(path, depth, status, isAdmitted, relayJones, transmission) == false)
                    return path;
                weight *= transmission;
            }
            weight *= MeasureReferenceConnectedEmission(path.Polarization, relayJones);
#endif
            AddTransport(path, throughput * ProjectSpectrum(path, environment.xyz) * weight, depth, true);
            if (HasValidTransport(path) == false)
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE);
            return path;
        }
        uint triangle = hit.Triangle;
        uint instance = GetInstance(triangle);
        float u = hit.U;
        float v = hit.V;
        float2 uv = GetTexcoordUv(triangle, u, v);
        float3 positionWorld = GetPositionWorld(triangle, u, v);
        float3 viewWorld = -ray.DirectionWorld;
        float3 geometricNormalWorld = GetOrientedGeometricNormalWorld(triangle, u, v);
        if (HasPositiveComponent(SurfaceValue(instance, 4).xyz) == true &&
            (IsEmissionTwoSided(instance) == true || dot(geometricNormalWorld, viewWorld) > 0))
        {
            float pdf = 0;
            // No light sample reaches a delta lobe's direction; the emission keeps full weight.
            if (isPreviousSpecular == true)
                pdf = 0;
            else if (isResampled == false)
            {
                uint emitter;
                float selection = FindEmitter(triangle, emitter) == true ? GetEmitterSelection(emitter, lights) : 0;
                pdf = EvaluateTriangleLightPdf(triangle, previousPositionWorld, positionWorld, selection);
            }
            else if (depth > 0 && TryEvaluateResampledLightDensity(pixel,
                                                                   sample,
                                                                   depth - 1,
                                                                   previousFrame,
                                                                   emissiveCategoryProbability,
                                                                   triangle,
                                                                   ray.DirectionWorld,
                                                                   previousTotal,
                                                                   pdf) == false)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_EMITTER_PDF);
                return path;
            }
            if (isfinite(pdf) == false || pdf < 0)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_EMITTER_PDF);
                return path;
            }
            float weight = depth == 0 || isPreviousSpecular == true
                               ? 1
                               : (HasOpticalConnections() == true ? 0 : PowerWeight(previousPdf, pdf));
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
            ReferenceOpticalJones relayJones = (ReferenceOpticalJones)0;
            if (depth > 0 && isPreviousSpecular == true && HasOpticalConnections() == true)
            {
                // Relay the emitter's connection back through the glass events to the vertex that ended coherence.
                CountQuery(path, true);
                float2 field = float2(0);
                WaveJonesAnisotropy anisotropy = (WaveJonesAnisotropy)0;
                float3 axisXWorld;
                bool isAdmitted;
                WaveQuery status = EvaluateWaveBoundaryRelay((SceneContext)0,
                                                             relay,
                                                             OffsetOrigin(positionWorld, triangle, viewWorld),
                                                             GetOpticalWavelengthWorld(path),
                                                             GetWaveConnectionOperator(),
                                                             IsConductingEdge(),
                                                             isAdmitted,
                                                             anisotropy,
                                                             axisXWorld,
                                                             field);
                relayJones = MakeReferenceOpticalJones(field, anisotropy, axisXWorld);
                float transmission;
                if (TryResolveRelayTransmission(path, depth, status, isAdmitted, relayJones, transmission) == false)
                    return path;
                weight *= transmission;
                if (HasLightSubpaths() == true)
                    weight *= ComputeRelayedEmissionWeight(weights, lights, triangle, geometricNormalWorld, viewWorld);
            }
            weight *= MeasureReferenceConnectedEmission(path.Polarization, relayJones);
#endif
            AddTransport(path, throughput * ProjectSpectrum(path, SampleEmission(instance, uv)) * weight, depth, true);
        }
        // pbrt-v4's reflection models scatter on the viewer's side of the surface (reference_path.cpp cites the
        // source); emission above stays one-sided.
        bool isBackFace = dot(geometricNormalWorld, viewWorld) < 0;
        float3 scatteringNormalWorld = isBackFace == true ? -geometricNormalWorld : geometricNormalWorld;
        if (depth >= Dimensions.z || dot(scatteringNormalWorld, viewWorld) <= 0)
        {
            if (HasValidTransport(path) == false)
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE);
            return path;
        }
        float3 normalWorld;
        Bsdf bsdf;
        if (TryPrepareSurface(path, depth, triangle, u, v, geometricNormalWorld, isBackFace, normalWorld, bsdf) ==
            false)
            return path;
        // ScatterReferenceSubsurface (reference_path.cpp): a front-facing positive-distance skin hit scatters below its
        // surface to an exit point of its region with probability SUBSURFACE_EVENT_PROBABILITY, which then lights and
        // continues the path at this depth; otherwise its surface lobes keep only the zero-distance channels' diffuse.
        float3 subsurfaceDistanceWorld = GetSubsurfaceDistanceWorld(instance);
        if (isBackFace == false && any(subsurfaceDistanceWorld > 0) == true)
        {
            uint subsurfaceDimension =
                LUDUS_REFERENCE_SUBSURFACE_FIRST_DIMENSION + LUDUS_REFERENCE_SUBSURFACE_DIMENSIONS * depth;
            if (RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_EVENT_SLOT) >=
                SUBSURFACE_EVENT_PROBABILITY)
            {
                throughput /= 1 - SUBSURFACE_EVENT_PROBABILITY;
                bsdf.BaseColor = float3(subsurfaceDistanceWorld.x > 0 ? 0 : bsdf.BaseColor.x,
                                        subsurfaceDistanceWorld.y > 0 ? 0 : bsdf.BaseColor.y,
                                        subsurfaceDistanceWorld.z > 0 ? 0 : bsdf.BaseColor.z);
            }
            else
            {
                throughput /= SUBSURFACE_EVENT_PROBABILITY;
                float4 drawsA =
                    float4(RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_AXIS_SLOT),
                           RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_CHANNEL_SLOT),
                           RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_COMPONENT_SLOT),
                           RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_RADIUS_SLOT));
                float2 drawsB =
                    float2(RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_ANGLE_SLOT),
                           RandomValue(pixel, sample, subsurfaceDimension + LUDUS_REFERENCE_SUBSURFACE_HIT_SLOT));
                SubsurfaceExit subsurfaceExit = SampleSubsurfaceExit(triangle,
                                                                     positionWorld,
                                                                     scatteringNormalWorld,
                                                                     subsurfaceDistanceWorld,
                                                                     bsdf.BaseColor,
                                                                     drawsA,
                                                                     drawsB);
                if (subsurfaceExit.Outcome == SUBSURFACE_CAPACITY_EXCEEDED)
                {
                    path.Status |= LUDUS_REFERENCE_CAPACITY_FLAG;
                    MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED);
                    return path;
                }
                if (subsurfaceExit.Outcome == SUBSURFACE_INVALID)
                {
                    MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
                    return path;
                }
                if (subsurfaceExit.Outcome == SUBSURFACE_NULL)
                {
                    path.Status |= LUDUS_REFERENCE_NULL_FLAG;
                    if (HasValidTransport(path) == false)
                        MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE);
                    return path;
                }
                throughput *= subsurfaceExit.Weight;
                if (IsValidContribution(throughput) == false)
                {
                    MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
                    return path;
                }
                float3 entryViewWorld = viewWorld;
                float3 entryNormalWorld = scatteringNormalWorld;
                triangle = subsurfaceExit.Triangle;
                positionWorld = subsurfaceExit.PositionWorld;
                geometricNormalWorld = GetOrientedGeometricNormalWorld(triangle,
                                                                       subsurfaceExit.Barycentric.x,
                                                                       subsurfaceExit.Barycentric.y);
                scatteringNormalWorld = geometricNormalWorld;
                if (TryPrepareSurface(path,
                                      depth,
                                      triangle,
                                      subsurfaceExit.Barycentric.x,
                                      subsurfaceExit.Barycentric.y,
                                      geometricNormalWorld,
                                      false,
                                      normalWorld,
                                      bsdf) == false)
                    return path;
                // The white Lambertian lobe ignores the view; its own normal keeps the lobe's view test satisfied.
                viewWorld = normalWorld;
                bsdf.Model = MaterialModel::Diffuse;
                bsdf.BaseColor = 1;
                bsdf.Metallic = 0;
                bsdf.SubsurfaceViewWorld =
                    TransportSubsurfaceView(entryViewWorld, entryNormalWorld, geometricNormalWorld);
            }
        }
        bool isSmoothConductor = IsOpticalSmoothConductor(bsdf);
        bool isSpecular = IsDielectricModel(bsdf.Model) == true || isSmoothConductor == true;
        ReferenceReceiverFrame frame = previousFrame;
        TargetTotal targetTotal = MakeTargetTotal();
        if (isResampled == true && isSpecular == false)
            frame = MakeReferenceReceiverFrame(positionWorld,
                                               normalWorld,
                                               viewWorld,
                                               bsdf.BaseColor,
                                               bsdf.Metallic,
                                               bsdf.Roughness);
        // A delta lobe is zero in every light proposal's direction, so specular vertices skip next-event estimation.
        LightProposal proposal = (LightProposal)0;
        bool hasCompetingLightSubpaths = false;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
        hasCompetingLightSubpaths = HasCompetingLightSubpaths(weights);
#endif
        if (isSpecular == false)
            proposal = SampleLight(
                pixel,
                sample,
                depth,
                positionWorld,
                GetWaveLightSamplingWavelengthWorld(path, depth, isPreviousSpecular, hasCompetingLightSubpaths));
        // The shadow segment is traced after the continuation advances depth.
        uint proposalCoherenceDimension = GetCoherenceDimension(depth, LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT);
        if (isfinite(proposal.Pdf) == false || proposal.Pdf < 0 || IsValidContribution(proposal.Radiance) == false)
        {
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_LIGHT_SAMPLE);
            return path;
        }
        if (proposal.IsEmissiveCategory == true && SampleResampledEmitter(path,
                                                                          pixel,
                                                                          sample,
                                                                          depth,
                                                                          triangle,
                                                                          positionWorld,
                                                                          scatteringNormalWorld,
                                                                          normalWorld,
                                                                          viewWorld,
                                                                          bsdf,
                                                                          throughput,
                                                                          frame,
                                                                          emissiveCategoryProbability,
                                                                          targetTotal) == false)
            return path;
        float3 pendingDirect;
        ReferencePendingMeasurement pendingMeasurement;
        uint directDepth = depth;
        if (EvaluateDirectProposal(path,
                                   proposal,
                                   bsdf,
                                   throughput,
                                   scatteringNormalWorld,
                                   normalWorld,
                                   viewWorld,
                                   pixel,
                                   sample,
                                   depth,
                                   pendingMeasurement,
                                   pendingDirect) == false)
            return path;
        bool hasShadow = HasPositiveComponent(pendingDirect);
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
        if (hasShadow == true && IsBidirectional() == true)
        {
            float nextEventWeight;
            if (ComputeNextEventWeight(path,
                                       depth,
                                       proposal,
                                       triangle,
                                       positionWorld,
                                       scatteringNormalWorld,
                                       previousPositionWorld,
                                       previousPdf,
                                       isPreviousSpecular,
                                       nextEventWeight) == false)
                return path;
            pendingDirect *= nextEventWeight;
            hasShadow = HasPositiveComponent(pendingDirect);
        }
        // The camera's density of this rough vertex given the rough vertex before it (ComputeCameraForwardDensity).
        float cameraForwardDensity =
            isSpecular == false && HasLightSubpaths() == true
                ? ComputeCameraForwardDensity(weights, positionWorld, abs(dot(scatteringNormalWorld, viewWorld)))
                : 0;
        if (hasShadow == true && HasLightSubpaths() == true)
        {
            float nextEventWeight;
            if (ComputeSubpathNextEventWeight(path,
                                              pixel,
                                              sample,
                                              depth,
                                              weights,
                                              proposal,
                                              bsdf,
                                              triangle,
                                              positionWorld,
                                              scatteringNormalWorld,
                                              normalWorld,
                                              viewWorld,
                                              previousPositionWorld,
                                              cameraForwardDensity,
                                              nextEventWeight) == false)
                return path;
            pendingDirect *= nextEventWeight;
            hasShadow = HasPositiveComponent(pendingDirect);
        }
#endif
        if (isSpecular == false && Tile.x != 0 &&
            TraceDirectionalLight(path,
                                  pixel,
                                  sample,
                                  depth,
                                  triangle,
                                  positionWorld,
                                  bsdf,
                                  throughput,
                                  scatteringNormalWorld,
                                  normalWorld,
                                  viewWorld) == false)
            return path;
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
        if (isSpecular == false && IsBidirectional() == true && depth + 1 < Dimensions.z &&
            ConnectLightVertex(path,
                               pixel,
                               sample,
                               depth,
                               triangle,
                               positionWorld,
                               scatteringNormalWorld,
                               normalWorld,
                               viewWorld,
                               bsdf,
                               throughput) == false)
            return path;
        if (isSpecular == false && HasLightSubpaths() == true && depth + 1 < Dimensions.z &&
            ConnectLightSubpath(path,
                                pixel,
                                sample,
                                depth,
                                weights,
                                triangle,
                                positionWorld,
                                scatteringNormalWorld,
                                normalWorld,
                                viewWorld,
                                bsdf,
                                throughput,
                                cameraForwardDensity) == false)
            return path;
#endif
        float3 samples = float3(RandomValue(pixel, sample, GetBounceDimension(depth, BSDF_LOBE_SLOT)),
                                RandomValue(pixel, sample, GetBounceDimension(depth, BSDF_FIRST_SLOT)),
                                RandomValue(pixel, sample, GetBounceDimension(depth, BSDF_SECOND_SLOT)));
        if (IsValidBsdf(bsdf) == false || IsUnit(normalWorld) == false || IsUnit(viewWorld) == false ||
            any(samples < 0) || any(samples >= 1))
        {
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
            return path;
        }
        bool hasCoating = IsCoatedModel(bsdf.Model);
        CoatingSample coating = (CoatingSample)0;
        DielectricSample specular = (DielectricSample)0;
        float3 outgoingWorld;
        if (isSmoothConductor == true)
        {
            SmoothConductorSample mirror = SampleSmoothConductor(bsdf.Eta, bsdf.K, normalWorld, viewWorld);
            specular.DirectionWorld = mirror.DirectionWorld;
            specular.Weight = mirror.Weight;
            specular.HasSample = mirror.HasSample;
            outgoingWorld = specular.HasSample == true ? specular.DirectionWorld : float3(0);
        }
        else if (isSpecular == true)
        {
            specular = SampleGlassInterface(bsdf.Model,
                                            ComputeDielectricIndex(bsdf.Eta.x, bsdf.K.x, path.WavelengthNanometers),
                                            bsdf.IsViewerInside,
                                            normalWorld,
                                            viewWorld,
                                            bsdf.Alpha,
                                            samples);
            outgoingWorld = specular.HasSample == true ? specular.DirectionWorld : float3(0);
        }
        else if (hasCoating == true)
        {
            coating = SampleCoating(MakeCoatingMaterial(bsdf),
                                    normalWorld,
                                    viewWorld,
                                    samples,
                                    MakeMaterialRandomContext(pixel, sample, depth));
            outgoingWorld = coating.Accepted == true ? coating.DirectionWorld : float3(0);
        }
        else
            outgoingWorld = SampleBsdfDirection(bsdf, normalWorld, viewWorld, samples);
        bool isAccepted = all(outgoingWorld == 0) == false;
        float4 evaluation = 0;
        float3 specularValue = 0;
        if (isAccepted == true && isSpecular == true)
        {
            if (IsUnit(outgoingWorld) == false || IsFiniteVector(specular.Weight) == false)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
                return path;
            }
        }
        else if (isAccepted == true)
        {
            evaluation = hasCoating == true
                             ? float4(coating.Weight, coating.MisPdf)
                             : EvaluateBsdfAndSpecularLobe(bsdf,
                                                           normalWorld,
                                                           viewWorld,
                                                           outgoingWorld,
                                                           MakeMaterialRandomContext(pixel, sample, depth),
                                                           specularValue);
            if (IsFiniteVector(evaluation.xyz) == false || isfinite(evaluation.w) == false || evaluation.w <= 0)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_BSDF_SAMPLE);
                return path;
            }
        }
        bool hasNext = false;
        // Transmission continues on the far side of the geometric surface; every other lobe stays on the viewer's.
        float side = dot(scatteringNormalWorld, outgoingWorld);
        bool isTransmitted = isSpecular == true && dot(normalWorld, outgoingWorld) < 0;
        if (isAccepted == false || (isTransmitted == true ? side >= 0 : side <= 0))
            path.Status |= LUDUS_REFERENCE_NULL_FLAG;
        else
        {
            if (isSpecular == true)
                throughput *= ProjectSpectrum(path, specular.Weight);
            else
                throughput *= hasCoating == true ? ProjectSpectrum(path, coating.Weight)
                                                 : ProjectSpectrum(path, evaluation.xyz) *
                                                       (dot(normalWorld, outgoingWorld) / evaluation.w);
            if (IsValidContribution(throughput) == false)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_THROUGHPUT);
                return path;
            }
            if (HasPositiveComponent(throughput) == true)
            {
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
                if (IsPolarimetric() == true)
                {
                    // The shading normal faces the viewer, as SampleDielectric and SampleSmoothConductor require. A
                    // smooth conductor reflects with the Fresnel matrix of its index. Coated samples carry a path
                    // representation, whose zero specular value depolarizes.
                    if (isSpecular == true)
                    {
                        float cosine = dot(normalWorld, viewWorld);
                        ScatterWavePolarization(
                            path.Polarization,
                            -outgoingWorld,
                            normalWorld,
                            isSmoothConductor == true
                                ? MakeWaveConductorMueller(cosine,
                                                           GetReferenceWaveIndex(bsdf, path.WavelengthNanometers))
                                : MakeWaveDielectricMueller(
                                      cosine,
                                      ComputeDielectricIndex(bsdf.Eta.x, bsdf.K.x, path.WavelengthNanometers),
                                      bsdf.Model == MaterialModel::ThinDielectric,
                                      bsdf.IsViewerInside,
                                      isTransmitted == false),
                            1);
                    }
                    else
                        ScatterReferenceBsdfPolarization(path.Polarization,
                                                         bsdf,
                                                         viewWorld,
                                                         outgoingWorld,
                                                         evaluation.xyz,
                                                         specularValue,
                                                         path.WavelengthNanometers);
                }
                if (HasLightSubpaths() == true)
                {
                    if (isSpecular == true)
                        weights.IsLinkDirect = false;
                    else
                    {
                        float subpathSum;
                        if (ComputeCameraSubpathSum(path,
                                                    pixel,
                                                    sample,
                                                    depth,
                                                    weights,
                                                    bsdf,
                                                    normalWorld,
                                                    positionWorld,
                                                    viewWorld,
                                                    outgoingWorld,
                                                    subpathSum) == false)
                            return path;
                        weights.HasEarlierDirectLink = weights.HasEarlierDirectLink == true ||
                                                       (weights.HasLastRough == true && weights.IsLinkDirect == true);
                        weights.Sum = subpathSum;
                        weights.LastRoughWorld = positionWorld;
                        weights.LastForwardDensity = cameraForwardDensity;
                        weights.LastLeaveCosine = abs(dot(scatteringNormalWorld, outgoingWorld));
                        weights.LinkPdf = evaluation.w;
                        weights.HasLastRough = true;
                        weights.IsLinkDirect = true;
                    }
                }
#endif
                previousPositionWorld = positionWorld;
                previousPdf = isSpecular == true ? 0 : evaluation.w;
                isPreviousSpecular = isSpecular;
                previousFrame = frame;
                previousTotal = targetTotal;
                ++depth;
                hasNext = true;
                if (depth >= Dimensions.w)
                {
                    float survival = clamp(max(max(throughput.x, throughput.y), throughput.z),
                                           ROULETTE_MINIMUM_SURVIVAL,
                                           ROULETTE_MAXIMUM_SURVIVAL);
                    // Post-scatter roulette starts at one. The final bounce owns the unused zero slot.
                    uint rouletteDepth = depth == LUDUS_REFERENCE_MAX_DEPTH ? 0 : depth;
                    if (RandomValue(pixel, sample, GetBounceDimension(rouletteDepth, ROULETTE_SLOT)) >= survival)
                    {
                        path.Status |= LUDUS_REFERENCE_ROULETTE_FLAG;
                        hasNext = false;
                    }
                    else
                        throughput /= survival;
                }
            }
        }
        Ray next;
        if (hasNext == true)
        {
            next.OriginWorld = OffsetOrigin(positionWorld, triangle, outgoingWorld);
            next.DirectionWorld = outgoingWorld;
            next.MinimumDistanceWorld = 0;
            next.MaximumDistanceWorld = Options.x;
            if (IsFiniteVector(next.OriginWorld) == false)
            {
                MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RAY_ORIGIN);
                return path;
            }
#if LUDUS_REFERENCE_OPTICAL_CONNECTIONS != 0
            if (HasOpticalConnections() == true)
            {
                // A smooth conductor is a reflecting surface event, like a thin pane's reflection: both legs lie
                // outside.
                if (isSpecular == true)
                    AppendWaveRelayEvent(relay,
                                         bsdf.Model == MaterialModel::Dielectric,
                                         isSmoothConductor == true
                                             ? 1.0
                                             : ComputeDielectricIndex(bsdf.Eta.x, bsdf.K.x, path.WavelengthNanometers),
                                         bsdf.IsViewerInside,
                                         isTransmitted == false,
                                         positionWorld);
                else
                    relay = BeginWaveRelay(next.OriginWorld);
            }
#endif
        }
        if (HasValidTransport(path) == false)
        {
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RADIANCE);
            return path;
        }
        if (hasShadow == true)
        {
            float3 transmission;
            if (TraceProposal(path,
                              proposal,
                              triangle,
                              positionWorld,
                              pixel,
                              sample,
                              depth,
                              proposalCoherenceDimension,
                              pendingMeasurement,
                              transmission) == false)
            {
                MarkInvalid(path,
                            depth,
                            (path.Status & LUDUS_REFERENCE_CAPACITY_FLAG) != 0
                                ? LUDUS_REFERENCE_FAILURE_TRAVERSAL_CAPACITY_EXCEEDED
                                : LUDUS_REFERENCE_FAILURE_INVALID_SHADOW_SEGMENT);
                return path;
            }
            if (HasPositiveComponent(transmission) == true)
                AddTransport(path, pendingDirect * transmission, directDepth, false);
        }
        if (hasNext == false)
            return path;
        if (IsWithinWorld(next.OriginWorld) == false)
        {
            MarkInvalid(path, depth, LUDUS_REFERENCE_FAILURE_INVALID_RAY_ORIGIN);
            return path;
        }
        sourceTriangle = triangle;
        ray = next;
    }
    return path;
}

// Kahan-compensated committed sum, matching ReferenceSum::Add.
void AddCompensated(inout float3 inoutSum, inout float3 inoutCompensation, float3 value)
{
    float3 adjusted = value - inoutCompensation;
    float3 combined = inoutSum + adjusted;
    inoutCompensation = (combined - inoutSum) - adjusted;
    inoutSum = combined;
}
bool IsValidSum(float3 sum, float3 compensation)
{
    return IsFiniteVector(sum) && IsFiniteVector(compensation) && all(sum >= 0);
}

#if LUDUS_REFERENCE_PERMUTED_PIXELS != 0
// Odd multipliers and a half-width xorshift are bijections modulo a power of two (constants from Chris
// Wellons's "Prospecting for Hash Functions", 2018, https://nullprogram.com/blog/2018/07/31/). Cycle walking
// restricts the bijection to [0, count): every orbit through an index below count returns to the range.
static const uint PERMUTATION_FIRST_MULTIPLIER = 0x7feb352d;
static const uint PERMUTATION_SECOND_MULTIPLIER = 0x846ca68b;
static const uint WORD_BITS = 32;
uint PermutePixel(uint index, uint count)
{
    uint bits = firstbithigh(max(count - 1, 1u)) + 1;
    uint mask = bits >= WORD_BITS ? 0xffffffff : (1u << bits) - 1;
    uint shift = (bits + 1) / 2;
    uint value = index;
    do
    {
        value = (value * PERMUTATION_FIRST_MULTIPLIER) & mask;
        value ^= value >> shift;
        value = (value * PERMUTATION_SECOND_MULTIPLIER) & mask;
    } while (value >= count);
    return value;
}
#endif

// One sample per band pixel still at the image's minimum committed count. A pixel
// commits its own sample only when every AOV sum stays finite; a failed pixel keeps
// its previous sums and retries the same addressed sample on a later dispatch.
LUDUS_REFERENCE_TRACE_ENTRY void TraceMain(uint3 positionPixel : SV_DispatchThreadID)
{
    uint row = Band.x + positionPixel.y;
    if (positionPixel.x >= Dimensions.x || row >= Band.y)
        return;
    uint pixel = row * Dimensions.x + positionPixel.x;
    uint pixels = Dimensions.x * Dimensions.y;
#if LUDUS_REFERENCE_PERMUTED_PIXELS != 0
    pixel = PermutePixel(pixel, pixels);
#endif
    uint sumIndex = pixel * LUDUS_REFERENCE_SUM_WORDS;
    uint compensationIndex = pixels * LUDUS_REFERENCE_SUM_WORDS + sumIndex;
    float4 emission = accumulation[sumIndex];
    float4 direct = accumulation[sumIndex + 1];
    float4 indirect = accumulation[sumIndex + 2];
    uint samples = asuint(emission.w);
    uint word = 0;
    uint failure = LUDUS_REFERENCE_FAILURE_NONE;
    if (samples == status[0].x)
    {
        PathSample path = TracePath(pixel, samples);
        word = path.Status;
        failure = path.Failure;
        if ((word & LUDUS_REFERENCE_INVALID_FLAG) == 0)
        {
            float3 emissionCompensation = accumulation[compensationIndex].xyz;
            float3 directCompensation = accumulation[compensationIndex + 1].xyz;
            float3 indirectCompensation = accumulation[compensationIndex + 2].xyz;
            float3 emissionSum = emission.xyz;
            float3 directSum = direct.xyz;
            float3 indirectSum = indirect.xyz;
            AddCompensated(emissionSum, emissionCompensation, path.Emission);
            AddCompensated(directSum, directCompensation, path.Direct);
            AddCompensated(indirectSum, indirectCompensation, path.Indirect);
            if (IsValidSum(emissionSum, emissionCompensation) == false ||
                IsValidSum(directSum, directCompensation) == false ||
                IsValidSum(indirectSum, indirectCompensation) == false ||
                IsFiniteVector(emissionSum + directSum + indirectSum) == false)
            {
                word |= LUDUS_REFERENCE_INVALID_FLAG;
                failure = LUDUS_REFERENCE_FAILURE_INVALID_ACCUMULATION;
            }
            else
            {
                word |= LUDUS_REFERENCE_COMMITTED_FLAG;
                emission = float4(emissionSum, asfloat(samples + 1));
                direct.xyz = directSum;
                indirect.xyz = indirectSum;
                accumulation[sumIndex] = emission;
                accumulation[compensationIndex] = float4(emissionCompensation, 0);
                accumulation[compensationIndex + 1] = float4(directCompensation, 0);
                accumulation[compensationIndex + 2] = float4(indirectCompensation, 0);
            }
        }
    }
    indirect.w = asfloat(failure);
    accumulation[sumIndex + 2] = indirect;
    direct.w = asfloat(word);
    accumulation[sumIndex + 1] = direct;
}

// Single-group reduction of the per-pixel dispatch status into the status words.
// Each lane scans a strided pixel subset; lane zero combines the partial results.
groupshared uint4 sharedSamples[LUDUS_REFERENCE_GROUP_WIDTH];
groupshared uint4 sharedQueries[LUDUS_REFERENCE_GROUP_WIDTH];
groupshared uint4 sharedFailures[LUDUS_REFERENCE_GROUP_WIDTH];
groupshared uint4 sharedLights[LUDUS_REFERENCE_GROUP_WIDTH];
LUDUS_REFERENCE_COMPUTE_ENTRY void ReduceMain(uint3 lane : SV_GroupThreadID)
{
    uint pixels = Dimensions.x * Dimensions.y;
    // (minimum samples, maximum samples, committed, invalid)
    uint4 samples = uint4(0xffffffff, 0, 0, 0);
    // (closest, visibility, null BSDF, roulette)
    uint4 queries = 0;
    // (samples with a light behind solid glass, reserved)
    uint4 lights = 0;
    // (lowest failing pixel, its depth, capacity failures, validation failure code)
    uint4 failures = uint4(LUDUS_REFERENCE_INVALID_PIXEL, 0, 0, 0);
    for (uint pixel = lane.x; pixel < pixels; pixel += LUDUS_REFERENCE_GROUP_WIDTH)
    {
        uint sumIndex = pixel * LUDUS_REFERENCE_SUM_WORDS;
        uint count = asuint(accumulation[sumIndex].w);
        uint word = asuint(accumulation[sumIndex + 1].w);
        samples.x = min(samples.x, count);
        samples.y = max(samples.y, count);
        samples.z += (word & LUDUS_REFERENCE_COMMITTED_FLAG) != 0 ? 1u : 0u;
        queries.x += word & LUDUS_REFERENCE_QUERY_MASK;
        queries.y += (word >> LUDUS_REFERENCE_VISIBILITY_SHIFT) & LUDUS_REFERENCE_QUERY_MASK;
        queries.z += (word & LUDUS_REFERENCE_NULL_FLAG) != 0 ? 1u : 0u;
        queries.w += (word & LUDUS_REFERENCE_ROULETTE_FLAG) != 0 ? 1u : 0u;
        failures.z += (word & LUDUS_REFERENCE_CAPACITY_FLAG) != 0 ? 1u : 0u;
        lights.x += (word & LUDUS_REFERENCE_GLASS_BLOCKED_FLAG) != 0 ? 1u : 0u;
        if ((word & LUDUS_REFERENCE_INVALID_FLAG) != 0)
        {
            samples.w += 1;
            if (failures.x == LUDUS_REFERENCE_INVALID_PIXEL)
            {
                failures.xy = uint2(pixel, word >> LUDUS_REFERENCE_DEPTH_SHIFT);
                failures.w = asuint(accumulation[sumIndex + 2].w);
            }
        }
    }
    sharedSamples[lane.x] = samples;
    sharedQueries[lane.x] = queries;
    sharedFailures[lane.x] = failures;
    sharedLights[lane.x] = lights;
    GroupMemoryBarrierWithGroupSync();
    if (lane.x != 0)
        return;
    for (uint other = 1; other < LUDUS_REFERENCE_GROUP_WIDTH; ++other)
    {
        uint4 otherSamples = sharedSamples[other];
        uint4 otherFailures = sharedFailures[other];
        samples.x = min(samples.x, otherSamples.x);
        samples.y = max(samples.y, otherSamples.y);
        samples.zw += otherSamples.zw;
        queries += sharedQueries[other];
        lights += sharedLights[other];
        failures.z += otherFailures.z;
        if (otherFailures.x < failures.x)
        {
            failures.xy = otherFailures.xy;
            failures.w = otherFailures.w;
        }
    }
    status[0] = samples;
    status[1] = queries;
    status[2] = failures;
    status[3] = lights;
}
