// Generated from scene_shader.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Public logical scene shader interface v1. Packed buffers and traversal remain Renderer-owned.
// Thanks to Pharr, Jakob and Humphreys, PBRT 4e (2023), sections 12.1/12.6/13.4:
// https://pbr-book.org/4ed/Light_Sources/Light_Interface
// separate discrete source choice from incident-light proposals and solid-angle PDFs.
// No integrator, MIS weighting or bounce decision is performed in this module.
// Thanks to Red Queen Graphics, “Metal Shaders: Luminance”, section “Luminance Shader”,
// https://web.archive.org/web/20180730041031/http://redqueengraphics.com/2018/07/26/metal-shaders-luminance/
// for sharing the RGB dot product. Keep the scene templates' Rec. 709 coefficients.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th ed., sections 12.1 and
// 12.6 (https://pbr-book.org/4ed/Light_Sources/Light_Interface), for separating source selection from incident
// sampling and distinguishing delta mass from solid-angle density. Ludus uses packed scene indices and addressed
// draws. See docs/architecture/renderer-systems.md#unified-light-discovery-and-incident-sampling.
// World features (graphics::renderer::WorldFeature; docs/development/render-graph-authoring.md#world-features). A
// renderer-owned table backs each feature's function. The scene ray wrapper defines a table's slot only for kernels
// that can bind it, and reflection keeps the table exactly when the kernel calls the function, which is how the
// builder records the graph's support. Without the slot each function keeps its plain behaviour. The tables come
// from the CPU clear-sky model (render_graph_world_features.cpp); thanks to Sebastien Hillaire, "A Scalable and
// Production Ready Sky and Atmosphere Rendering Technique", Computer Graphics Forum 39(4), 2020, sections 4-5,
// https://doi.org/10.1111/cgf.14050.
// Internal stream advancement shared by uniform draws and bounded source selection.
// The scene's power CDF over emissive triangles, which RT1 also reads. Every triangle
// with positive area and emitted luminance keeps a nonzero probability.
// Whether a visibility query may run: no earlier failure, a triangle-only view, a sample to aim at and budget for one
// more query, in that order. Latches the first reason that it may not.
// The fields of a legacy light sample that a visibility query reads, as an incident sample.
// Raw geometry access for authors implementing a different light proposal.
// Construct a surface endpoint without issuing a ray. IncomingRay/Distance are zero.
// Per-pixel primary hit records that later scene compute passes reload.
// Scene query interface v2: primitive references, interactions and hit records over a query view.
// Chords of emissive triangles for line sampling.
// The spectral camera of the spectral templates and the wave-tracing template's spectral profile.
// Scalar optical connections share this immutable scene and its fixed-mip material coverage.
// Checked diffraction points on mesh edges, built on the UTD edge helpers above.
// The virtual detector: the measured field of one coherent source behind the scene's analytic half-planes.
// Polarimetric wave tracing (wave_polarization.slang; render-graph-authoring.md, "Polarimetric wave tracing") of the
// standard BSDF's events.
// Wave-aware light sampling (wave_sampling.slang; render-graph-authoring.md, "Wave-aware light sampling"): a graph
// records a mesh light triangle's single-edge UTD terms through its own solver call on this connection, then builds the
// triangle's model from them.
#include "material.h"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "coated_diffuse.slang"
#include "dielectric.slang"
#include "gaussian.slang"
#include "geometry_sampling_layout.h"
#include "metropolis.slang"
#include "metropolis_layout.h"
#include "multiple_importance.slang"
#include "orthonormal_basis.slang"
#include "photon_layout.h"
#include "prepared_categorical.slang"
#include "ray_triangle.slang"
#include "stochastic_pairwise_mis.slang"
#include "scene_data.h"
#include "conductor_spectrum.h"
#include "scene_query_layout.h"
#include "scene_shader_layout.h"
void RecordPathDecision(uint bounce,
                        RayPathTerm term,
                        RayPathDecision decision,
                        float3 throughput,
                        float3 contribution,
                        RayPathLobe lobe,
                        RayPathMeasure measure,
                        float probability,
                        float competitor,
                        float weight,
                        uint dimension,
                        float randomValue)
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    uint base = ReserveRayPathEvent(LUDUS_RAY_PATH_KIND_ESTIMATOR,
                                    decision == RayPathDecision::Failure ? LUDUS_RAY_PATH_OUTCOME_FAILURE
                                                                         : LUDUS_RAY_PATH_OUTCOME_MISS);
    if (base == 0)
        return;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_BOUNCE_WORD] = bounce;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_TERM_WORD] = uint(term);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_MEASURE_WORD] = uint(measure);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_LOBE_WORD] = uint(lobe);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_DECISION_WORD] = uint(decision);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_PROBABILITY_WORD] = asuint(probability);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_COMPETITOR_WORD] = asuint(competitor);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_WEIGHT_WORD] = asuint(weight);
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_DIMENSION_WORD] = dimension;
    rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_RANDOM_WORD] = asuint(randomValue);
    for (uint axis = 0; axis < 3; ++axis)
    {
        rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_THROUGHPUT_WORD + axis] = asuint(throughput[axis]);
        rayPathCapture[base + LUDUS_RAY_PATH_ESTIMATOR_CONTRIBUTION_WORD + axis] = asuint(contribution[axis]);
    }
#endif
}
/// Publish an already resolved persistent estimator. With Accumulate, its current
/// ratio replaces the previous ratio and the node's limit counts invocations.
/// Ordinary ray samples must return radiance without calling this function.
#if defined(LUDUS_RENDER_GRAPH_RAY_PIPELINE)
float3 ResolveGraphRadiance(float3 radiance)
{
    graphRadianceIsResolved = true;
    return radiance;
}
#endif

#ifdef LUDUS_ATMOSPHERE_SKY_BINDING
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_SKY_BINDING)
StructuredBuffer<float4> LudusAtmosphereSky LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_SKY_BINDING);
#endif

#ifdef LUDUS_AERIAL_PERSPECTIVE_BINDING
LUDUS_SHADER_BINDING(LUDUS_AERIAL_PERSPECTIVE_BINDING)
StructuredBuffer<float4> LudusAerialPerspective LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_AERIAL_PERSPECTIVE_BINDING);
#endif
#include "ray_line_visibility.slang"
uint SampleSceneWeightedIndex<let WeightCount : int>(inout RayQueryContext queries, in float weights[WeightCount])
{
    const float randomValue = SampleUniformFloat01(queries);
    if (queries.HasFailed == true)
        return SCENE_INVALID_INDEX;

    uint index;
    if (TrySampleWeightedIndex(weights, randomValue, index) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SCENE_INVALID_INDEX;
    }
    return index;
}
/// Draw a weighted index from two vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float2 weights)
{
    return SampleSceneWeightedIndex(queries, float[2](weights.x, weights.y));
}
/// Draw a weighted index from three vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float3 weights)
{
    return SampleSceneWeightedIndex(queries, float[3](weights.x, weights.y, weights.z));
}
/// Draw a weighted index from four vector components using the array overload's stream and failure contract.
uint SampleSceneWeightedIndex(inout RayQueryContext queries, in float4 weights)
{
    return SampleSceneWeightedIndex(queries, float[4](weights.x, weights.y, weights.z, weights.w));
}
#include "stochastic_reuse.slang"
#include "primary_hit_record.slang"
#include "scene_query.slang"
#include "emitter_chord.slang"
#include "spectral_sensor.slang"
#include "wave_connection.slang"
#include "scene_edge_hit.slang"
#include "scene_edge_visibility.slang"
#include "scene_detector.slang"
/// Atomically update a component of a writable graph word and return its prior value.
/// The caller checks the word index and supplies a component in [0, 4).
void CompareExchangeGraphWord(RWStructuredBuffer<uint4> words,
                              uint index,
                              uint component,
                              uint expected,
                              uint value,
                              out uint outPrevious)
{
    InterlockedCompareExchange(words[index][component], expected, value, outPrevious);
}

void AddGraphWord(RWStructuredBuffer<uint4> words, uint index, uint component, uint value, out uint outPrevious)
{
    InterlockedAdd(words[index][component], value, outPrevious);
}
typealias LudusSceneShaderArray152 = float3[9];
typealias LudusSceneShaderArray153 = float[9];
EmitterBounds LudusSceneShaderZero0()
{
    EmitterBounds value;
    value.CenterWorld = float3(0.0f);
    value.RadiusWorld = 0.0f;
    value.NormalAxisWorld = float3(0.0f);
    value.CosConeHalfAngle = 0.0f;
    value.IsEmissionTwoSided = false;
    value.IsValid = false;
    return value;
}
LightInfo LudusSceneShaderZero1()
{
    LightInfo value;
    value.EmitterIndex = 0u;
    value.Kind = SceneLightKind(0u);
    value.Index = 0u;
    value.MaterialSlot = 0u;
    value.SourceId = uint2(0u);
    value.Intensity = float3(0.0f);
    value.PositionWorld = float3(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.RangeWorld = 0.0f;
    value.InnerCos = 0.0f;
    value.OuterCos = 0.0f;
    value.IsValid = false;
    return value;
}
LuminaireInfo LudusSceneShaderZero2()
{
    LuminaireInfo value;
    value.CenterWorld = float3(0.0f);
    value.HalfExtentWorld = 0.0f;
    value.TangentWorld = float3(0.0f);
    value.BitangentWorld = float3(0.0f);
    value.NormalWorld = float3(0.0f);
    value.RadianceScale = 0.0f;
    value.BeamWidth = 0.0f;
    value.BeamSteering = 0.0f;
    value.BeamSpread = 0.0f;
    value.BeamTwist = 0.0f;
    value.IsValid = false;
    return value;
}
MaterialSample LudusSceneShaderZero3()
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
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
int LudusSceneShaderWrap4(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
Ray LudusSceneShaderZero5()
#else
Ray LudusSceneShaderZero4()
#endif
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
SurfaceHit LudusSceneShaderZero6()
#else
SurfaceHit LudusSceneShaderZero5()
#endif
{
    SurfaceHit value;
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    value.IncomingRay = LudusSceneShaderZero5();
#else
    value.IncomingRay = LudusSceneShaderZero4();
#endif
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
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
SelectedLight LudusSceneShaderZero7()
#else
SelectedLight LudusSceneShaderZero6()
#endif
{
    SelectedLight value;
    value.LightIndex = 0u;
    value.SelectionPmf = 0.0f;
    value.HasSample = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
EmissiveTriangleSelection LudusSceneShaderZero8()
#else
EmissiveTriangleSelection LudusSceneShaderZero7()
#endif
{
    EmissiveTriangleSelection value;
    value.TriangleIndex = 0u;
    value.SelectionPmf = 0.0f;
    value.HasSample = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
IncidentLightSample LudusSceneShaderZero9()
#else
IncidentLightSample LudusSceneShaderZero8()
#endif
{
    IncidentLightSample value;
    value.TriangleIndex = 0u;
    value.Barycentric = float2(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.IncidentCoefficient = float3(0.0f);
    value.ConditionalProbability = 0.0f;
    value.PositionWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.Measure = IncidentLightMeasure(0u);
    value.HasFiniteEndpoint = false;
    value.HasSample = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
LightSample LudusSceneShaderZero10()
#else
LightSample LudusSceneShaderZero9()
#endif
{
    LightSample value;
    value.LightIndex = 0u;
    value.TriangleIndex = 0u;
    value.Barycentric = float2(0.0f);
    value.DirectionWorld = float3(0.0f);
    value.IncidentCoefficient = float3(0.0f);
    value.SelectionPmf = 0.0f;
    value.ConditionalPdf = 0.0f;
    value.PositionWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.IsDiscrete = false;
    value.HasFiniteEndpoint = false;
    value.HasSample = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
TriangleData LudusSceneShaderZero11()
#else
TriangleData LudusSceneShaderZero10()
#endif
{
    TriangleData value;
    value.TriangleIndex = 0u;
    value.Position0World = float3(0.0f);
    value.Position1World = float3(0.0f);
    value.Position2World = float3(0.0f);
    value.GeometricNormalWorld = float3(0.0f);
    value.AreaWorld = 0.0f;
    value.Texcoord0Uv = float2(0.0f);
    value.Texcoord1Uv = float2(0.0f);
    value.Texcoord2Uv = float2(0.0f);
    value.MaterialIndex = 0u;
    value.Primitive = 0u;
    value.IsValid = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
GeometryHierarchyNode LudusSceneShaderZero12()
#else
GeometryHierarchyNode LudusSceneShaderZero11()
#endif
{
    GeometryHierarchyNode value;
    value.MinimumWorld = float3(0.0f);
    value.MaximumWorld = float3(0.0f);
    value.Left = 0u;
    value.Right = 0u;
    value.FirstTriangle = 0u;
    value.TriangleCount = 0u;
    value.IsValid = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
RayLightEvaluation LudusSceneShaderZero13()
#else
RayLightEvaluation LudusSceneShaderZero12()
#endif
{
    RayLightEvaluation value;
    value.Radiance = float3(0.0f);
    value.SelectionPmf = 0.0f;
    value.ConditionalPdfSolidAngle = 0.0f;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
SceneLightSample LudusSceneShaderZero14()
#else
SceneLightSample LudusSceneShaderZero13()
#endif
{
    SceneLightSample value;
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    value.Selection = LudusSceneShaderZero7();
    value.Incident = LudusSceneShaderZero9();
#else
    value.Selection = LudusSceneShaderZero6();
    value.Incident = LudusSceneShaderZero8();
#endif
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
StandardBsdfTransportSample LudusSceneShaderZero15()
#else
StandardBsdfTransportSample LudusSceneShaderZero14()
#endif
{
    StandardBsdfTransportSample value;
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.Pdf = 0.0f;
    value.HasSample = false;
    value.IsSpecular = false;
    value.IsTransmission = false;
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
LudusSceneShaderArray152 LudusSceneShaderZero16()
#else
LudusSceneShaderArray152 LudusSceneShaderZero15()
#endif
{
    LudusSceneShaderArray152 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = float3(0.0f);
    }
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
LudusSceneShaderArray153 LudusSceneShaderZero17()
#else
LudusSceneShaderArray153 LudusSceneShaderZero16()
#endif
{
    LudusSceneShaderArray153 value;
    for (uint i = 0u; i < 9u; ++i)
    {
        value[i] = 0.0f;
    }
    return value;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
WaveConnectionChain LudusSceneShaderZero18()
#else
WaveConnectionChain LudusSceneShaderZero17()
#endif
{
    WaveConnectionChain value;
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    value.BeginWorld = LudusSceneShaderZero16();
    value.EndWorld = LudusSceneShaderZero16();
    value.DirectionWorld = LudusSceneShaderZero16();
    value.LengthWorld = LudusSceneShaderZero17();
    value.RefractiveIndex = LudusSceneShaderZero17();
#else
    value.BeginWorld = LudusSceneShaderZero15();
    value.EndWorld = LudusSceneShaderZero15();
    value.DirectionWorld = LudusSceneShaderZero15();
    value.LengthWorld = LudusSceneShaderZero16();
    value.RefractiveIndex = LudusSceneShaderZero16();
#endif
    value.ReflectedEntryMask = 0u;
    value.LegCount = 0u;
    value.IsDistantSource = false;
    return value;
}
#line 10 "scene_shader.lusl"
static const uint SCENE_SHADER_WAVE_CONNECTION_LEGS = 9u;
static const uint SCENE_SHADER_WAVE_SAMPLING_TERMS = 8u;
#line 254 "scene_shader.lusl"
static const uint SCENE_INTERFACE_VERSION = 1u;
#line 256 "scene_shader.lusl"
static const uint SCENE_REPRESENTATION_TRIANGLES = 1u;
#line 258 "scene_shader.lusl"
static const uint SCENE_REPRESENTATION_ANALYTIC = 2u;
static const uint SCENE_INVALID_INDEX = 4294967295u;
enum class RayPathTerm : uint
{
    Emission = 0u,
    NextEvent = 1u,
    Continuation = 2u,
    EmitterHit = 3u,
    Environment = 4u,
    Termination = 5u,
};
enum class RayPathMeasure : uint
{
    Unavailable = 0u,
    SolidAngle = 1u,
    Discrete = 2u,
    Area = 3u,
};
enum class RayPathLobe : uint
{
    Unavailable = 0u,
    Diffuse = 1u,
    Glossy = 2u,
    Reflection = 3u,
    Transmission = 4u,
    Mixture = 5u,
};
enum class RayPathDecision : uint
{
    Unavailable = 0u,
    Accepted = 1u,
    Occluded = 2u,
    ZeroDensity = 3u,
    Rejected = 4u,
    DepthLimit = 5u,
    Miss = 6u,
    Failure = 7u,
    Roulette = 8u,
    Complete = 9u,
};
#line 306 "scene_shader.lusl"
enum class SceneQuery : uint
{
    Miss = 0u,
    Surface = 1u,
    Failure = 2u,
};
#line 314 "scene_shader.lusl"
enum class SceneLightKind : uint
{
    Directional = 0u,
    Point = 1u,
    Spot = 2u,
    Mesh = 3u,
    Environment = 4u,
};
#line 323 "scene_shader.lusl"
enum class SceneMaterialKind : uint
{
    Assigned = 0u,
    Default = 1u,
    Error = 2u,
};
#line 331 "scene_shader.lusl"
static const SceneQuery SCENE_QUERY_MISS = SceneQuery::Miss;
static const SceneQuery SCENE_QUERY_SURFACE = SceneQuery::Surface;
static const SceneQuery SCENE_QUERY_FAILURE = SceneQuery::Failure;
static const SceneLightKind SCENE_LIGHT_DIRECTIONAL = SceneLightKind::Directional;
static const SceneLightKind SCENE_LIGHT_POINT = SceneLightKind::Point;
static const SceneLightKind SCENE_LIGHT_SPOT = SceneLightKind::Spot;
static const SceneLightKind SCENE_LIGHT_MESH = SceneLightKind::Mesh;
static const SceneLightKind SCENE_LIGHT_ENVIRONMENT = SceneLightKind::Environment;
static const float SCENE_UNIT_TOLERANCE = 0.00001f;
#line 341 "scene_shader.lusl"
static const uint SCENE_LINE_INTERVAL_CAPACITY = 32u;
#line 343 "scene_shader.lusl"
static const float SCENE_LINE_INTERVAL_MERGE_TOLERANCE = 0.000001f;
struct Ray
{
    float3 OriginWorld;
    float MinDistanceWorld;
    float3 DirectionWorld;
    float MaxDistanceWorld;
};
struct RayLaunch
{
    uint2 PositionPixel;
    uint2 ExtentPixel;
    Ray CameraRay;
    float4x4 CameraClipToWorld;
#line 360 "scene_shader.lusl"
    float4x4 CameraClipToEye;
    float3 CameraPositionWorld;
    bool IsOrthographic;
#line 364 "scene_shader.lusl"
    bool IsFullImageDispatch;
    uint SampleIndex;
    uint2 Seed;
#line 368 "scene_shader.lusl"
    uint WorkItemIndex;
    uint WorkItemCount;
};
struct SceneContext
{
    uint Version;
    uint2 Generation;
#line 377 "scene_shader.lusl"
    uint Representations;
};
#line 381 "scene_shader.lusl"
struct RayQueryContext
{
    uint SurfaceQueries;
    uint VisibilityQueries;
    uint LineQueries;
    uint MaximumSurfaceQueries;
    uint MaximumVisibilityQueries;
    uint MaximumLineQueries;
    bool HasFailed;
    uint2 RandomSeed;
    uint RandomPixel;
    uint RandomSampleIndex;
    uint NextRandomDimension;
#line 396 "scene_shader.lusl"
    uint FailureReason;
};
#line 402 "scene_shader.lusl"
void FailSceneQuery(inout RayQueryContext inoutQueries, uint reason)
{
    if (inoutQueries.HasFailed == false)
    {
#line 405 "scene_shader.lusl"
        inoutQueries.FailureReason = (reason < 64u) ? reason : 0u;
    }
#line 406 "scene_shader.lusl"
    inoutQueries.HasFailed = true;
}
#line 409 "scene_shader.lusl"
static const uint SCENE_FLOAT_EXPONENT_MASK = 2139095040u;
#line 413 "scene_shader.lusl"
float3 ValidateSceneRadiance(float3 radiance, inout RayQueryContext inoutQueries)
{
    uint3 exponent = asuint(radiance) & SCENE_FLOAT_EXPONENT_MASK;
    if ((any(exponent == uint3(SCENE_FLOAT_EXPONENT_MASK)) == true) || (any(radiance < float3(0.0f)) == true))
    {
        FailSceneQuery(inoutQueries, 1u);
        return float3(0.0f);
    }
    return radiance;
}
#line 427 "scene_shader.lusl"
static const float3 SCENE_LINEAR_LUMINANCE_WEIGHTS = float3(0.2126f, 0.7152f, 0.0722f);
#line 430 "scene_shader.lusl"
float ComputeSceneLinearLuminance(float3 linearRgb)
{
    return dot(linearRgb, SCENE_LINEAR_LUMINANCE_WEIGHTS);
}
#line 436 "scene_shader.lusl"
uint GetRayLaunchPixelIndex(RayLaunch launch)
{
    return (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
}
struct SurfaceHit
{
    Ray IncomingRay;
    float3 PositionWorld;
    float DistanceWorld;
    float3 PositionErrorWorld;
    float3 GeometricNormalWorld;
    float3 ShadingNormalWorld;
    float4 TangentWorld;
    uint TriangleIndex;
    uint Primitive;
    uint InstanceIndex;
    uint MaterialIndex;
    uint SourceMaterialIndex;
    uint MaterialSlot;
    SceneMaterialKind MaterialKind;
    uint EmitterIndex;
    uint2 SourceId;
    float2 Barycentric;
    float2 TexcoordUv;
    bool IsFrontFace;
    bool IsValid;
};
struct MaterialSample
{
    MaterialModel Model;
#line 467 "scene_shader.lusl"
    uint ProgramOffset;
    float3 Eta;
    float3 K;
    float AlphaU;
    float AlphaV;
    float CoatingEta;
    float CoatingThickness;
#line 475 "scene_shader.lusl"
    ConductorSpectrum IndexSpectrum;
    float3 BaseColor;
    float Metallic;
    float Roughness;
    float3 Emission;
    float3 ShadingNormalWorld;
    float4 TangentWorld;
    bool IsEmissionTwoSided;
    float4 TexcoordTransformUv;
    float NormalScaleTangent;
    bool HasColorMap;
    bool HasSurfaceMap;
    bool HasEmissionMap;
    bool IsValid;
};
struct LightInfo
{
#line 493 "scene_shader.lusl"
    uint EmitterIndex;
    SceneLightKind Kind;
    uint Index;
    uint MaterialSlot;
    uint2 SourceId;
    float3 Intensity;
    float3 PositionWorld;
    float3 DirectionWorld;
    float RangeWorld;
    float InnerCos;
    float OuterCos;
    bool IsValid;
};
struct SelectedLight
{
    uint LightIndex;
    float SelectionPmf;
    bool HasSample;
};
#line 517 "scene_shader.lusl"
enum class IncidentLightMeasure : uint
{
    SolidAngle = 0u,
    Discrete = 1u,
};
#line 523 "scene_shader.lusl"
struct IncidentLightSample
{
    uint TriangleIndex;
    float2 Barycentric;
    float3 DirectionWorld;
    float3 IncidentCoefficient;
    float ConditionalProbability;
    float3 PositionWorld;
    float DistanceWorld;
    IncidentLightMeasure Measure;
    bool HasFiniteEndpoint;
    bool HasSample;
};
#line 537 "scene_shader.lusl"
enum class LightSelectionPolicy : uint
{
    Uniform = 0u,
    MeshPower = 1u,
    NonMesh = 2u,
};
#line 544 "scene_shader.lusl"
struct SceneLightSample
{
    SelectedLight Selection;
    IncidentLightSample Incident;
};
#line 550 "scene_shader.lusl"
struct RayLightEvaluation
{
    float3 Radiance;
    float SelectionPmf;
    float ConditionalPdfSolidAngle;
};
#line 557 "scene_shader.lusl"
struct LightSample
{
    uint LightIndex;
    uint TriangleIndex;
    float2 Barycentric;
    float3 DirectionWorld;
    float3 IncidentCoefficient;
    float SelectionPmf;
    float ConditionalPdf;
    float3 PositionWorld;
    float DistanceWorld;
    bool IsDiscrete;
    bool HasFiniteEndpoint;
    bool HasSample;
};
bool HasSceneData(SceneContext scene, uint groups)
{
    return (scene.Version == SCENE_INTERFACE_VERSION) && (((asuint(Options.w) & SCENE_DATA_ALL) & groups) == groups);
}
#line 578 "scene_shader.lusl"
enum class SceneBsdfRequirement : uint
{
    Transport = 0u,
    FixedDimensionReflection = 1u,
};
bool RequireSceneBsdf(SceneContext scene, SceneBsdfRequirement requirement, inout RayQueryContext inoutQueries)
{
    if (HasSceneData(scene, SCENE_DATA_MATERIALS) == false)
    {
        FailSceneQuery(inoutQueries, 13u);
        return false;
    }
    if ((requirement == SceneBsdfRequirement::FixedDimensionReflection) && ((asuint(Options.w) & 8u) != 0u))
    {
#line 593 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 27u);
        return false;
    }
    return true;
}
#line 599 "scene_shader.lusl"
uint GetEmitterCount(SceneContext scene)
{
    return ((scene.Version == SCENE_INTERFACE_VERSION) && ((asuint(Options.w) & SCENE_DATA_LIGHTS) != 0u)) ? asuint(Environment.w) : 0u;
}
#line 605 "scene_shader.lusl"
uint GetMaterialCount(SceneContext scene)
{
    return ((scene.Version == SCENE_INTERFACE_VERSION) && ((asuint(Options.w) & (SCENE_DATA_MATERIALS | SCENE_DATA_LIGHTS)) != 0u)) ? asuint(Options.z) : 0u;
}
#line 612 "scene_shader.lusl"
uint GetLightCount(SceneContext scene)
{
    return ((asuint(Options.w) & SCENE_DATA_LIGHTS) != 0u) ? ((Counts.w + GetEmitterCount(scene)) + (((SurfaceLayout.w != 0u) || (HasPositiveComponent(Environment.xyz) == true)) ? 1u : 0u)) : 0u;
}
#line 619 "scene_shader.lusl"
float4 GetEmitter(SceneContext scene, uint emitterIndex)
{
    return (emitterIndex < GetEmitterCount(scene)) ? SceneValue((Offsets.z + Counts.z) + emitterIndex) : float4(0.0f);
}
#line 625 "scene_shader.lusl"
struct EmitterBounds
{
#line 628 "scene_shader.lusl"
    float3 CenterWorld;
    float RadiusWorld;
#line 631 "scene_shader.lusl"
    float3 NormalAxisWorld;
#line 633 "scene_shader.lusl"
    float CosConeHalfAngle;
#line 635 "scene_shader.lusl"
    bool IsEmissionTwoSided;
#line 637 "scene_shader.lusl"
    bool IsValid;
};
#line 641 "scene_shader.lusl"
EmitterBounds GetEmitterBounds(SceneContext scene, uint emitterIndex)
{
    EmitterBounds result = LudusSceneShaderZero0();
    uint emitterCount = GetEmitterCount(scene);
    if (emitterIndex >= emitterCount)
    {
#line 646 "scene_shader.lusl"
        return result;
    }
#line 647 "scene_shader.lusl"
    uint offset = ((Offsets.z + Counts.z) + emitterCount) + (emitterIndex * 3u);
    float4 sphereWorld = SceneValue(offset);
    float4 normalConeWorld = SceneValue(offset + 1u);
    result.CenterWorld = sphereWorld.xyz;
    result.RadiusWorld = sphereWorld.w;
    result.NormalAxisWorld = normalConeWorld.xyz;
    result.CosConeHalfAngle = normalConeWorld.w;
    result.IsEmissionTwoSided = (asuint(SceneValue(offset + 2u).x) & 1u) != 0u;
#line 656 "scene_shader.lusl"
    result.IsValid = true;
    return result;
}
#line 661 "scene_shader.lusl"
bool IsSceneAnalyticLight(LightInfo light)
{
    return ((light.Kind == SceneLightKind::Directional) || (light.Kind == SceneLightKind::Point)) || (light.Kind == SceneLightKind::Spot);
}
#line 666 "scene_shader.lusl"
LightInfo GetLightInfo(SceneContext scene, uint lightIndex)
{
    LightInfo result = LudusSceneShaderZero1();
    result.Index = lightIndex;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.IsValid = lightIndex < GetLightCount(scene);
    if (result.IsValid == false)
    {
#line 673 "scene_shader.lusl"
        return result;
    }
#line 674 "scene_shader.lusl"
    if (lightIndex < Counts.w)
    {
        uint offset = SurfaceLayout.y + (lightIndex * 4u);
        float4 intensityAndKind = SceneValue(offset);
        float4 positionAndRangeWorld = SceneValue(offset + 1u);
        float4 directionAndConeWorld = SceneValue(offset + 2u);
        result.Kind = SceneLightKind(uint(intensityAndKind.w));
        result.Intensity = intensityAndKind.xyz;
        result.PositionWorld = positionAndRangeWorld.xyz;
        result.RangeWorld = positionAndRangeWorld.w;
        result.DirectionWorld = directionAndConeWorld.xyz;
        result.InnerCos = SceneValue(offset + 3u).x;
        result.OuterCos = directionAndConeWorld.w;
        result.SourceId = asuint(SceneValue(offset + 3u).yz);
    }
    else
    {
#line 689 "scene_shader.lusl"
        if ((lightIndex - Counts.w) < GetEmitterCount(scene))
        {
            result.Kind = SceneLightKind::Mesh;
            result.EmitterIndex = lightIndex - Counts.w;
            float4 emitter = GetEmitter(scene, lightIndex - Counts.w);
            uint triangle = asuint(SceneValue(Offsets.z + uint(emitter.x)).x);
            result.SourceId = asuint(SceneValue((triangle * 16u) + 7u).zw);
            result.MaterialSlot = asuint(SceneValue((triangle * 16u) + 8u).w);
        }
        else
        {
            result.Kind = SceneLightKind::Environment;
            result.Intensity = Environment.xyz;
        }
    }
#line 703 "scene_shader.lusl"
    return result;
}
#line 709 "scene_shader.lusl"
struct LuminaireInfo
{
    float3 CenterWorld;
    float HalfExtentWorld;
    float3 TangentWorld;
    float3 BitangentWorld;
    float3 NormalWorld;
    float RadianceScale;
    float BeamWidth;
    float BeamSteering;
    float BeamSpread;
    float BeamTwist;
#line 722 "scene_shader.lusl"
    bool IsValid;
};
#line 725 "scene_shader.lusl"
uint GetLuminaireCount(SceneContext scene)
{
    return (HasSceneData(scene, SCENE_DATA_LIGHTS) == true) ? asuint(SceneValue(SurfaceLayout.y + (Counts.w * 4u)).x) : 0u;
}
#line 732 "scene_shader.lusl"
LuminaireInfo GetLuminaireInfo(SceneContext scene, uint luminaireIndex)
{
    LuminaireInfo result = LudusSceneShaderZero2();
    if (luminaireIndex >= GetLuminaireCount(scene))
    {
#line 736 "scene_shader.lusl"
        return result;
    }
#line 737 "scene_shader.lusl"
    uint offset = ((SurfaceLayout.y + (Counts.w * 4u)) + 1u) + (luminaireIndex * 4u);
#line 739 "scene_shader.lusl"
    float4 centerAndHalfExtentWorld = SceneValue(offset);
    float4 tangentAndRadianceScale = SceneValue(offset + 1u);
    float4 bitangentAndBeamWidth = SceneValue(offset + 2u);
    float4 beamSlopes = SceneValue(offset + 3u);
    result.CenterWorld = centerAndHalfExtentWorld.xyz;
    result.HalfExtentWorld = centerAndHalfExtentWorld.w;
    result.TangentWorld = tangentAndRadianceScale.xyz;
    result.RadianceScale = tangentAndRadianceScale.w;
    result.BitangentWorld = bitangentAndBeamWidth.xyz;
    result.BeamWidth = bitangentAndBeamWidth.w;
    result.NormalWorld = cross(result.TangentWorld, result.BitangentWorld);
    result.BeamSteering = beamSlopes.x;
    result.BeamSpread = beamSlopes.y;
    result.BeamTwist = beamSlopes.z;
    result.IsValid = true;
    return result;
}
MaterialSample GetMaterial(SceneContext scene, uint materialIndex)
{
    MaterialSample result = LudusSceneShaderZero3();
    result.IsValid = materialIndex < GetMaterialCount(scene);
    if (result.IsValid == false)
    {
#line 761 "scene_shader.lusl"
        return result;
    }
#line 762 "scene_shader.lusl"
    uint base = Offsets.w + (materialIndex * SurfaceLayout.x);
    float4 etaAndModel = SceneValue(base + 9u);
    float4 extinctionAndAlpha = SceneValue(base + 10u);
    result.Model = MaterialModel(asuint(etaAndModel.w));
    result.ProgramOffset = asuint(SceneValue(base + 11u).w);
    result.Eta = etaAndModel.xyz;
    result.K = extinctionAndAlpha.xyz;
    result.AlphaU = extinctionAndAlpha.w;
    result.AlphaV = SceneValue(base + 11u).x;
    result.CoatingEta = SceneValue(base + 11u).y;
    result.CoatingThickness = SceneValue(base + 11u).z;
    result.IndexSpectrum = ConductorSpectrum(asuint(SceneValue(base + 7u).w));
    result.BaseColor = SceneValue(base).xyz;
    result.Metallic = SceneValue(base).w;
    result.Roughness = SceneValue(base + 1u).x;
    result.Emission = SceneValue(base + 4u).xyz;
    result.IsEmissionTwoSided = asuint(SceneValue(base + 5u).w) != 0u;
    result.TexcoordTransformUv = SceneValue(base + 3u);
    result.NormalScaleTangent = SceneValue(base + 6u).x;
    result.HasColorMap = asuint(SceneValue(base + 4u).w) != 0u;
    result.HasSurfaceMap = asuint(SceneValue(base + 6u).w) != 0u;
    result.HasEmissionMap = asuint(SceneValue(base + 8u).z) != 0u;
    return result;
}
MaterialSample EvaluateMaterial(SceneContext scene, SurfaceHit hit)
{
    MaterialSample result = GetMaterial(scene, hit.MaterialIndex);
    if (((hit.IsValid == false) || (hit.TriangleIndex >= Counts.x)) || (result.IsValid == false))
    {
        result.IsValid = false;
        return result;
    }
    if (hit.MaterialKind == SceneMaterialKind::Error)
    {
        result.ShadingNormalWorld = hit.GeometricNormalWorld;
        return result;
    }
    uint triangle = hit.TriangleIndex;
    result.BaseColor *= Texture(triangle, hit.TexcoordUv, 0u).xyz * InterpolateTriangle(triangle, 13u, hit.Barycentric).xyz;
    result.Emission *= Texture(triangle, hit.TexcoordUv, 2u).xyz;
    result.ShadingNormalWorld = hit.ShadingNormalWorld;
    result.TangentWorld = hit.TangentWorld;
    if (asuint(Surface(triangle, 6u).w) != 0u)
    {
        SurfaceParameters parameters = DecodeSurfaceParameters(Texture(triangle, hit.TexcoordUv, 1u), result.Metallic, result.Roughness, Surface(triangle, 6u).x);
#line 810 "scene_shader.lusl"
        result.Metallic = parameters.Metallic;
        result.Roughness = parameters.Roughness;
        uint base = triangle * 16u;
        float2 scale = Surface(triangle, 3u).xy;
        if (abs(hit.TangentWorld.w) > 0.5f)
        {
            float3 tangentWorld = NormalizeOrZero(hit.TangentWorld.xyz - (hit.ShadingNormalWorld * dot(hit.ShadingNormalWorld, hit.TangentWorld.xyz)));
#line 818 "scene_shader.lusl"
            result.ShadingNormalWorld = NormalizeOrZero(((tangentWorld * parameters.NormalTangent.x) + ((cross(hit.ShadingNormalWorld, tangentWorld) * ((hit.TangentWorld.w < 0.0f) ? (-1.0f) : 1.0f)) * parameters.NormalTangent.y)) + (hit.ShadingNormalWorld * parameters.NormalTangent.z));
        }
        else
        {
#line 826 "scene_shader.lusl"
            result.ShadingNormalWorld = ApplyNormalWorld(hit.ShadingNormalWorld, parameters.NormalTangent, SceneValue(base + 1u).xyz - SceneValue(base).xyz, SceneValue(base + 2u).xyz - SceneValue(base).xyz, (SceneValue(base + 6u).zw - SceneValue(base + 6u).xy) * scale, (SceneValue(base + 7u).xy - SceneValue(base + 6u).xy) * scale);
        }
    }
#line 834 "scene_shader.lusl"
    return result;
}
#line 840 "scene_shader.lusl"
bool IsSurfaceCovered(SceneContext scene, SurfaceHit hit)
{
    if (((scene.Version != SCENE_INTERFACE_VERSION) || (hit.IsValid == false)) || (hit.TriangleIndex >= Counts.x))
    {
#line 843 "scene_shader.lusl"
        return false;
    }
#line 844 "scene_shader.lusl"
    uint triangle = hit.TriangleIndex;
    if (asuint(Surface(triangle, 5u).z) == 0u)
    {
#line 846 "scene_shader.lusl"
        return true;
    }
#line 847 "scene_shader.lusl"
    float alpha = (Texture(triangle, hit.TexcoordUv, 0u).w * Surface(triangle, 2u).w) * InterpolateTriangleColor(triangle, hit.Barycentric).w;
#line 849 "scene_shader.lusl"
    return (IsFiniteBits(alpha) == true) && (alpha >= Surface(triangle, 1u).y);
}
float3 EvaluateEmission(SceneContext scene, SurfaceHit hit, float3 directionAwayWorld)
{
    MaterialSample material = EvaluateMaterial(scene, hit);
    if ((material.IsValid == false) || ((material.IsEmissionTwoSided == false) && (dot(hit.GeometricNormalWorld, directionAwayWorld) <= 0.0f)))
    {
        return float3(0.0f);
    }
#line 857 "scene_shader.lusl"
    return material.Emission;
}
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
#line 873 "scene_shader.lusl"
bool TryEvaluateAtmosphereSky(float3 directionWorld, out float3 outRadiance)
{
    outRadiance = float3(0.0f);
    float4 header = LudusAtmosphereSky[0u];
    uint width = uint(header.x);
    uint height = uint(header.y);
    if ((width == 0u) || (height == 0u))
    {
#line 880 "scene_shader.lusl"
        return false;
    }
    float2 positionTexel = (ComputeEnvironmentCoordinates(directionWorld) * float2(float(width), float(height))) - float2(0.5f);
#line 884 "scene_shader.lusl"
    float2 lowTexel = floor(positionTexel);
    float2 fraction = positionTexel - lowTexel;
    uint column0 = uint(LudusSceneShaderWrap4(int(lowTexel.x), int(width))) % width;
    uint column1 = (column0 + 1u) % width;
    uint row0 = uint(clamp(lowTexel.y, 0.0f, float(height - 1u)));
    uint row1 = uint(clamp(lowTexel.y + 1.0f, 0.0f, float(height - 1u)));
    uint first = 1u;
    float3 top = lerp(LudusAtmosphereSky[(first + (row0 * width)) + column0].xyz, LudusAtmosphereSky[(first + (row0 * width)) + column1].xyz, fraction.x);
#line 894 "scene_shader.lusl"
    float3 bottom = lerp(LudusAtmosphereSky[(first + (row1 * width)) + column0].xyz, LudusAtmosphereSky[(first + (row1 * width)) + column1].xyz, fraction.x);
#line 897 "scene_shader.lusl"
    outRadiance = lerp(top, bottom, fraction.y);
    return true;
}
#endif
#if defined(LUDUS_AERIAL_PERSPECTIVE_BINDING)
#line 907 "scene_shader.lusl"
static const float AERIAL_PERSPECTIVE_DIRECTION_EPSILON = 0.000001f;
#line 909 "scene_shader.lusl"
static const uint AERIAL_PERSPECTIVE_CELL_CORNERS = 8u;
#endif
#line 914 "scene_shader.lusl"
float3 EvaluateEnvironment(SceneContext scene, float3 directionWorld)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
#line 917 "scene_shader.lusl"
    float3 sky;
    if (TryEvaluateAtmosphereSky(directionWorld, sky) == true)
    {
#line 919 "scene_shader.lusl"
        return sky;
    }
#else
#line 921 "scene_shader.lusl"
#endif
    return EvaluateEnvironmentWorld(directionWorld).xyz;
}
#line 928 "scene_shader.lusl"
float3 ApplyAerialPerspective(SceneContext scene, float3 originWorld, float3 hitWorld, float3 radiance)
{
#if defined(LUDUS_AERIAL_PERSPECTIVE_BINDING)
#line 931 "scene_shader.lusl"
    if (LudusAerialPerspective[0u].x <= 0.0f)
    {
#line 932 "scene_shader.lusl"
        return radiance;
    }
#line 933 "scene_shader.lusl"
    float3 offsetWorld = hitWorld - originWorld;
    float distanceWorld = length(offsetWorld);
    if ((IsFiniteBits(distanceWorld) == false) || (distanceWorld <= 0.0f))
    {
#line 936 "scene_shader.lusl"
        return radiance;
    }
#line 937 "scene_shader.lusl"
    float3 upWorld = LudusAerialPerspective[1u].xyz;
    float3 sunWorld = LudusAerialPerspective[2u].xyz;
    float3 directionWorld = offsetWorld / distanceWorld;
    float zenithCosine = clamp(dot(directionWorld, upWorld), -1.0f, 1.0f);
    float3 horizontalWorld = directionWorld - (upWorld * zenithCosine);
    float3 sunHorizontalWorld = sunWorld - (upWorld * dot(sunWorld, upWorld));
    float product = length(horizontalWorld) * length(sunHorizontalWorld);
    float azimuth = (product > AERIAL_PERSPECTIVE_DIRECTION_EPSILON) ? (acos(clamp(dot(horizontalWorld, sunHorizontalWorld) / product, -1.0f, 1.0f)) / PI) : 0.0f;
#line 947 "scene_shader.lusl"
    float slice = sqrt(saturate(distanceWorld / float(32000.0f)));
    uint3 lastEntry = uint3(31u, 31u, 31u);
#line 951 "scene_shader.lusl"
    float3 positionEntry = float3(azimuth, acos(zenithCosine) / PI, slice) * float3(lastEntry);
    uint3 low = min(uint3(positionEntry), lastEntry);
    uint3 high = min(low + uint3(1u), lastEntry);
    float3 fraction = positionEntry - float3(low);
    float3 scattered = float3(0.0f);
    float3 transmittance = float3(0.0f);
    for (uint corner = 0u; corner < AERIAL_PERSPECTIVE_CELL_CORNERS; corner++)
    {
        uint3 isHigh = uint3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
        uint3 entry = select(isHigh != uint3(0u), high, low);
        float3 weights = select(isHigh != uint3(0u), fraction, float3(1.0f) - fraction);
        float weight = (weights.x * weights.y) * weights.z;
        uint index = (((entry.z * 32u) + entry.y) * 32u) + entry.x;
#line 966 "scene_shader.lusl"
        uint word = 3u + (index * 2u);
        scattered += weight * LudusAerialPerspective[word].xyz;
        transmittance += weight * LudusAerialPerspective[word + 1u].xyz;
    }
    return (radiance * transmittance) + scattered;
#else
#line 972 "scene_shader.lusl"
    return radiance;
#endif
}
#line 975 "scene_shader.lusl"
bool IsSceneRayValid(Ray ray)
{
    return ((((((IsFiniteBits(ray.OriginWorld) == true) && (IsFiniteBits(ray.DirectionWorld) == true)) && (IsFiniteBits(ray.MinDistanceWorld) == true)) && (IsFiniteBits(ray.MaxDistanceWorld) == true)) && (ray.MinDistanceWorld >= 0.0f)) && (ray.MaxDistanceWorld >= ray.MinDistanceWorld)) && (abs(dot(ray.DirectionWorld, ray.DirectionWorld) - 1.0f) <= SCENE_UNIT_TOLERANCE);
}
#line 984 "scene_shader.lusl"
bool IsSceneViewTriangleOnly(SceneContext scene)
{
    return (scene.Representations & 4294967294u) == 0u;
}
bool AreSceneTriangleExclusionsValid(uint2 excludedTriangles)
{
    return ((excludedTriangles.x < Counts.x) || (excludedTriangles.x == SCENE_INVALID_INDEX)) && ((excludedTriangles.y < Counts.x) || (excludedTriangles.y == SCENE_INVALID_INDEX));
}
#line 996 "scene_shader.lusl"
SceneQuery TraceClosestExcludingTriangles(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, uint2 excludedTriangles, out SurfaceHit outHit)
{
#line 1002 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    outHit = LudusSceneShaderZero6();
#else
    outHit = LudusSceneShaderZero5();
#endif
    if (inoutQueries.HasFailed == true)
    {
#line 1004 "scene_shader.lusl"
        return SceneQuery::Failure;
    }
#line 1005 "scene_shader.lusl"
    if ((scene.Version != SCENE_INTERFACE_VERSION) || (IsSceneViewTriangleOnly(scene) == false))
    {
        FailSceneQuery(inoutQueries, 2u);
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
    if (AreSceneTriangleExclusionsValid(excludedTriangles) == false)
    {
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    inoutQueries.SurfaceQueries += 1u;
    Hit traced = Trace(ray.OriginWorld, ray.DirectionWorld, ray.MinDistanceWorld, ray.MaxDistanceWorld, false, excludedTriangles);
#line 1032 "scene_shader.lusl"
    if (traced.Triangle == 4294967294u)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    if (traced.Triangle == SCENE_INVALID_INDEX)
    {
#line 1038 "scene_shader.lusl"
        return SceneQuery::Miss;
    }
#line 1039 "scene_shader.lusl"
    uint base = traced.Triangle * 16u;
    outHit.IncomingRay = ray;
    outHit.TriangleIndex = traced.Triangle;
    outHit.Primitive = asuint(SceneValue(base + 2u).w);
    outHit.InstanceIndex = asuint(SceneValue(base + 3u).w);
    outHit.MaterialIndex = asuint(SceneValue(base).w);
    outHit.MaterialSlot = asuint(SceneValue(base + 8u).w);
    outHit.SourceMaterialIndex = asuint(SceneValue(base + 4u).w);
    outHit.MaterialKind = SceneMaterialKind(asuint(SceneValue(base + 5u).w));
    outHit.SourceId = asuint(SceneValue(base + 7u).zw);
    outHit.EmitterIndex = asuint(SceneValue(base + 9u).w);
    outHit.PositionWorld = PositionWorld(traced.Triangle, traced.Barycentric);
    outHit.DistanceWorld = traced.DistanceWorld;
    outHit.PositionErrorWorld = SceneValue(base + 9u).xyz;
    outHit.GeometricNormalWorld = SceneValue(base + 8u).xyz;
    outHit.ShadingNormalWorld = NormalizeOrZero(((SceneValue(base + 3u).xyz * ((1.0f - traced.Barycentric.x) - traced.Barycentric.y)) + (SceneValue(base + 4u).xyz * traced.Barycentric.x)) + (SceneValue(base + 5u).xyz * traced.Barycentric.y));
#line 1057 "scene_shader.lusl"
    outHit.TangentWorld = InterpolateTriangle(traced.Triangle, 10u, traced.Barycentric);
    outHit.Barycentric = traced.Barycentric;
    outHit.TexcoordUv = TexcoordUv(traced.Triangle, traced.Barycentric);
    outHit.IsFrontFace = dot(outHit.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    outHit.IsValid = true;
    return SceneQuery::Surface;
}
SceneQuery TraceClosest(SceneContext scene, inout RayQueryContext inoutQueries, Ray ray, out SurfaceHit outHit)
{
    return TraceClosestExcludingTriangles(scene, inoutQueries, ray, uint2(SCENE_INVALID_INDEX), outHit);
}
Ray SpawnSurfaceRay(SurfaceHit hit, float3 directionWorld, float maximumDistanceWorld)
{
    Ray ray;
    ray.OriginWorld = (hit.TriangleIndex < Counts.x) ? OffsetPositionWorld(hit.PositionWorld, hit.TriangleIndex, directionWorld) : hit.PositionWorld;
#line 1074 "scene_shader.lusl"
    ray.MinDistanceWorld = 0.0f;
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
float EvaluateLightSelectionPmf(SceneContext scene, uint lightIndex)
{
    uint count = GetLightCount(scene);
    return (lightIndex < count) ? (1.0f / float(count)) : 0.0f;
}
#line 1085 "scene_shader.lusl"
bool TryAdvanceSceneRandomDimension(inout RayQueryContext inoutQueries, out uint outDimension)
{
    outDimension = 0u;
    if (inoutQueries.HasFailed == true)
    {
#line 1089 "scene_shader.lusl"
        return false;
    }
#line 1090 "scene_shader.lusl"
    if (inoutQueries.NextRandomDimension > RANDOM_MAX_DIMENSION)
    {
        FailSceneQuery(inoutQueries, 8u);
        return false;
    }
    outDimension = inoutQueries.NextRandomDimension;
    inoutQueries.NextRandomDimension++;
    return true;
}
#line 1102 "scene_shader.lusl"
SelectedLight SelectLight(SceneContext scene, inout RayQueryContext inoutQueries)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SelectedLight result = LudusSceneShaderZero7();
#else
    SelectedLight result = LudusSceneShaderZero6();
#endif
    uint count = GetLightCount(scene);
    if (count == 0u)
    {
#line 1107 "scene_shader.lusl"
        return result;
    }
#line 1108 "scene_shader.lusl"
    uint dimension;
    if (TryAdvanceSceneRandomDimension(inoutQueries, dimension) == false)
    {
#line 1110 "scene_shader.lusl"
        return result;
    }
#line 1111 "scene_shader.lusl"
    result.HasSample = TrySampleRandomBounded(inoutQueries.RandomSeed, PixelRandomAddress(inoutQueries.RandomPixel, inoutQueries.RandomSampleIndex, dimension), count, result.LightIndex);
#line 1116 "scene_shader.lusl"
    if (result.HasSample == false)
    {
#line 1117 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 10u);
    }
#line 1118 "scene_shader.lusl"
    result.SelectionPmf = (result.HasSample == true) ? (1.0f / float(count)) : 0.0f;
    return result;
}
SelectedLight SelectLightAtAddress(SceneContext scene, uint2 seed, RandomAddress address)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SelectedLight result = LudusSceneShaderZero7();
#else
    SelectedLight result = LudusSceneShaderZero6();
#endif
    uint count = GetLightCount(scene);
    if (count == 0u)
    {
#line 1126 "scene_shader.lusl"
        return result;
    }
#line 1127 "scene_shader.lusl"
    result.HasSample = TrySampleRandomBounded(seed, address, count, result.LightIndex);
    result.SelectionPmf = (result.HasSample == true) ? (1.0f / float(count)) : 0.0f;
    return result;
}
#line 1133 "scene_shader.lusl"
SelectedLight SelectLight(SceneContext scene, RayLaunch launch, uint dimension)
{
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    return SelectLightAtAddress(scene, launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
uint ReadMeshPowerCumulative(uint meshCount, uint meshIndex)
{
    uint offset = ((Offsets.z + Counts.z) + meshCount) + (meshIndex * 3u);
    return asuint(SceneValue(offset + 2u).y);
}
#line 1144 "scene_shader.lusl"
float EvaluateMeshPowerLightSelectionPmf(SceneContext scene, uint lightIndex)
{
    uint lightCount = GetLightCount(scene);
    if (lightIndex >= lightCount)
    {
#line 1148 "scene_shader.lusl"
        return 0.0f;
    }
#line 1149 "scene_shader.lusl"
    uint meshCount = GetEmitterCount(scene);
    if ((lightIndex < Counts.w) || (lightIndex >= (Counts.w + meshCount)))
    {
#line 1151 "scene_shader.lusl"
        return 1.0f / float(lightCount);
    }
#line 1152 "scene_shader.lusl"
    uint meshIndex = lightIndex - Counts.w;
    uint meshTotal = ReadMeshPowerCumulative(meshCount, meshCount - 1u);
    if (meshTotal == 0u)
    {
#line 1155 "scene_shader.lusl"
        return 1.0f / float(lightCount);
    }
#line 1156 "scene_shader.lusl"
    uint previous = (meshIndex == 0u) ? 0u : ReadMeshPowerCumulative(meshCount, meshIndex - 1u);
    uint weight = ReadMeshPowerCumulative(meshCount, meshIndex) - previous;
    return float(weight) / float((meshTotal / meshCount) * lightCount);
}
SelectedLight SelectLightByMeshPowerAtAddress(SceneContext scene, uint2 seed, RandomAddress address)
{
    uint meshCount = GetEmitterCount(scene);
    uint meshTotal = (meshCount == 0u) ? 0u : ReadMeshPowerCumulative(meshCount, meshCount - 1u);
    if (meshTotal == 0u)
    {
#line 1165 "scene_shader.lusl"
        return SelectLightAtAddress(scene, seed, address);
    }
#line 1166 "scene_shader.lusl"
    uint ticketsPerSource = meshTotal / meshCount;
    uint total = ticketsPerSource * GetLightCount(scene);
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SelectedLight result = LudusSceneShaderZero7();
#else
    SelectedLight result = LudusSceneShaderZero6();
#endif
    uint ticket;
    if (TrySampleRandomBounded(seed, address, total, ticket) == false)
    {
#line 1171 "scene_shader.lusl"
        return result;
    }
#line 1172 "scene_shader.lusl"
    if (ticket < meshTotal)
    {
        uint low = 0u;
        uint high = meshCount - 1u;
        while (low < high)
        {
            uint middle = low + ((high - low) / 2u);
            if (ReadMeshPowerCumulative(meshCount, middle) <= ticket)
            {
#line 1180 "scene_shader.lusl"
                low = middle + 1u;
            }
            else
            {
#line 1182 "scene_shader.lusl"
                high = middle;
            }
        }
#line 1184 "scene_shader.lusl"
        result.LightIndex = Counts.w + low;
    }
    else
    {
        uint otherIndex = (ticket - meshTotal) / ticketsPerSource;
        result.LightIndex = (otherIndex < Counts.w) ? otherIndex : (otherIndex + meshCount);
    }
    result.SelectionPmf = EvaluateMeshPowerLightSelectionPmf(scene, result.LightIndex);
    result.HasSample = true;
    return result;
}
#line 1199 "scene_shader.lusl"
SelectedLight SelectLightByMeshPower(SceneContext scene, RayLaunch launch, uint dimension)
{
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    return SelectLightByMeshPowerAtAddress(scene, launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
#line 1207 "scene_shader.lusl"
struct EmissiveTriangleSelection
{
    uint TriangleIndex;
    float SelectionPmf;
    bool HasSample;
};
#line 1215 "scene_shader.lusl"
bool HasEmissiveTriangleCdf(SceneContext scene)
{
    return (((scene.Version == SCENE_INTERFACE_VERSION) && ((asuint(Options.w) & SCENE_DATA_LIGHTS) != 0u)) && (Counts.z != 0u)) && (EmitterCumulative(Counts.z - 1u) != 0u);
}
#line 1224 "scene_shader.lusl"
EmissiveTriangleSelection SelectEmissiveTriangle(SceneContext scene, RayLaunch launch, uint dimension)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    EmissiveTriangleSelection result = LudusSceneShaderZero8();
#else
    EmissiveTriangleSelection result = LudusSceneShaderZero7();
#endif
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (HasEmissiveTriangleCdf(scene) == false)
    {
#line 1229 "scene_shader.lusl"
        return result;
    }
#line 1230 "scene_shader.lusl"
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    uint value;
    if (TrySampleRandomBounded(launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension), EmitterCumulative(Counts.z - 1u), value) == false)
    {
#line 1236 "scene_shader.lusl"
        return result;
    }
#line 1237 "scene_shader.lusl"
    uint emitter = SelectEmitter(value);
    result.TriangleIndex = sceneWords[Offsets.z + emitter].x;
    result.SelectionPmf = EmitterProbability(emitter);
    result.HasSample = true;
    return result;
}
#line 1245 "scene_shader.lusl"
float EvaluateEmissiveTriangleSelectionPmf(SceneContext scene, uint triangleIndex)
{
    uint emitter;
    if ((HasEmissiveTriangleCdf(scene) == false) || (FindEmitter(triangleIndex, emitter) == false))
    {
#line 1249 "scene_shader.lusl"
        return 0.0f;
    }
#line 1250 "scene_shader.lusl"
    return EmitterProbability(emitter);
}
#line 1253 "scene_shader.lusl"
uint GetSurfaceLightIndex(SceneContext scene, SurfaceHit endpoint)
{
    return ((endpoint.IsValid == true) && (endpoint.EmitterIndex < GetEmitterCount(scene))) ? (Counts.w + endpoint.EmitterIndex) : SCENE_INVALID_INDEX;
}
#line 1259 "scene_shader.lusl"
uint GetEnvironmentLightIndex(SceneContext scene)
{
    uint index = Counts.w + GetEmitterCount(scene);
    return ((HasSceneData(scene, SCENE_DATA_LIGHTS) == true) && (index < GetLightCount(scene))) ? index : SCENE_INVALID_INDEX;
}
#line 1269 "scene_shader.lusl"
float GetDistantCoherenceWidth(SceneContext scene, uint lightIndex)
{
    if (HasSceneData(scene, SCENE_DATA_LIGHTS) == false)
    {
#line 1272 "scene_shader.lusl"
        return 0.0f;
    }
#line 1275 "scene_shader.lusl"
    if (lightIndex == GetEnvironmentLightIndex(scene))
    {
#line 1276 "scene_shader.lusl"
        return SceneValue(SurfaceLayout.y + (Counts.w * 4u)).y;
    }
#line 1277 "scene_shader.lusl"
    if (lightIndex >= Counts.w)
    {
#line 1278 "scene_shader.lusl"
        return 0.0f;
    }
#line 1279 "scene_shader.lusl"
    uint offset = SurfaceLayout.y + (lightIndex * 4u);
    return (SceneLightKind(uint(SceneValue(offset).w)) == SceneLightKind::Directional) ? SceneValue(offset + 3u).x : 0.0f;
}
#line 1284 "scene_shader.lusl"
float ComputeMeshIncidentPdfSolidAngle(float distanceSquaredWorld, float areaWorld, float cosine)
{
    return ((cosine > 0.0f) && (areaWorld > 0.0f)) ? (distanceSquaredWorld / (areaWorld * cosine)) : 0.0f;
}
#line 1290 "scene_shader.lusl"
float EvaluateIncidentLightPdfSolidAngle(SceneContext scene, float3 receiverPositionWorld, SurfaceHit endpoint)
{
    if (GetSurfaceLightIndex(scene, endpoint) == SCENE_INVALID_INDEX)
    {
#line 1293 "scene_shader.lusl"
        return 0.0f;
    }
#line 1294 "scene_shader.lusl"
    float4 emitter = GetEmitter(scene, endpoint.EmitterIndex);
    float3 offsetWorld = endpoint.PositionWorld - receiverPositionWorld;
    float cosine = abs(dot(endpoint.GeometricNormalWorld, -NormalizeOrZero(offsetWorld)));
    return ComputeMeshIncidentPdfSolidAngle(dot(offsetWorld, offsetWorld), emitter.z, cosine);
}
#line 1300 "scene_shader.lusl"
float EvaluateLightPdfSolidAngle(SceneContext scene, float3 receiverPositionWorld, SurfaceHit endpoint)
{
    return EvaluateLightSelectionPmf(scene, GetSurfaceLightIndex(scene, endpoint)) * EvaluateIncidentLightPdfSolidAngle(scene, receiverPositionWorld, endpoint);
}
#line 1305 "scene_shader.lusl"
static const float UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE = 1.0f / (4.0f * PI);
#line 1307 "scene_shader.lusl"
static const uint SCENE_INCIDENT_LIGHT_DIMENSION_COUNT = 3u;
static const uint INCIDENT_LIGHT_SECOND_DIMENSION_OFFSET = 1u;
static const uint INCIDENT_LIGHT_LAST_DIMENSION_OFFSET = 2u;
#line 1313 "scene_shader.lusl"
IncidentLightSample EvaluateEmitterTriangleIncidentLight(float4 emitter, uint triangle, float2 barycentric, float3 positionWorld)
{
#line 1316 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    IncidentLightSample result = LudusSceneShaderZero9();
#else
    IncidentLightSample result = LudusSceneShaderZero8();
#endif
    result.Measure = IncidentLightMeasure::SolidAngle;
    result.ConditionalProbability = 1.0f;
    result.Barycentric = barycentric;
    result.TriangleIndex = triangle;
    result.PositionWorld = PositionWorld(triangle, result.Barycentric);
    float3 offsetWorld = result.PositionWorld - positionWorld;
    result.DistanceWorld = length(offsetWorld);
    if (result.DistanceWorld <= 0.0f)
    {
#line 1325 "scene_shader.lusl"
        return result;
    }
#line 1326 "scene_shader.lusl"
    result.DirectionWorld = offsetWorld / result.DistanceWorld;
    float3 normalWorld = SceneValue((triangle * 16u) + 8u).xyz;
    float cosine = abs(dot(normalWorld, -result.DirectionWorld));
    if (cosine <= 0.0f)
    {
#line 1330 "scene_shader.lusl"
        return result;
    }
#line 1331 "scene_shader.lusl"
    result.ConditionalProbability = ComputeMeshIncidentPdfSolidAngle(dot(offsetWorld, offsetWorld), emitter.z, cosine);
    result.IncidentCoefficient = Surface(triangle, 4u).xyz * Texture(triangle, TexcoordUv(triangle, result.Barycentric), 2u).xyz;
#line 1334 "scene_shader.lusl"
    if ((asuint(Surface(triangle, 5u).w) == 0u) && (dot(normalWorld, -result.DirectionWorld) <= 0.0f))
    {
#line 1335 "scene_shader.lusl"
        result.IncidentCoefficient = float3(0.0f);
    }
#line 1336 "scene_shader.lusl"
    result.HasFiniteEndpoint = true;
    result.HasSample = true;
    return result;
}
IncidentLightSample SampleIncidentLightAtCoordinates(SceneContext scene, LightInfo light, float3 positionWorld, float3 shapeSample)
{
#line 1343 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    IncidentLightSample result = LudusSceneShaderZero9();
#else
    IncidentLightSample result = LudusSceneShaderZero8();
#endif
    result.TriangleIndex = SCENE_INVALID_INDEX;
    result.Measure = IncidentLightMeasure::SolidAngle;
    result.ConditionalProbability = 1.0f;
    if (light.Kind == SceneLightKind::Mesh)
    {
        float4 emitter = GetEmitter(scene, light.EmitterIndex);
        float targetArea = shapeSample.x * emitter.z;
        uint triangle = SCENE_INVALID_INDEX;
        for (uint i = 0u; i < uint(emitter.y); i++)
        {
            triangle = asuint(SceneValue((Offsets.z + uint(emitter.x)) + i).x);
            targetArea -= SceneValue((triangle * 16u) + 1u).w;
            if (targetArea <= 0.0f)
            {
#line 1357 "scene_shader.lusl"
                break;
            }
        }
#line 1359 "scene_shader.lusl"
        if (triangle == SCENE_INVALID_INDEX)
        {
#line 1360 "scene_shader.lusl"
            return result;
        }
#line 1361 "scene_shader.lusl"
        float root = sqrt(shapeSample.y);
        return EvaluateEmitterTriangleIncidentLight(emitter, triangle, float2(root * (1.0f - shapeSample.z), root * shapeSample.z), positionWorld);
    }
    else
    {
#line 1367 "scene_shader.lusl"
        if (light.Kind == SceneLightKind::Environment)
        {
            float cosine = 1.0f - (2.0f * shapeSample.y);
            float radius = sqrt(max(0.0f, 1.0f - (cosine * cosine)));
            float longitude = (2.0f * PI) * shapeSample.z;
#line 1373 "scene_shader.lusl"
            result.DirectionWorld = NormalizeOrZero(float3(radius * cos(longitude), cosine, radius * sin(longitude)));
            result.IncidentCoefficient = EvaluateEnvironment(scene, result.DirectionWorld);
            result.ConditionalProbability = UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE;
        }
        else
        {
            result.Measure = IncidentLightMeasure::Discrete;
            result.DirectionWorld = -light.DirectionWorld;
            result.IncidentCoefficient = light.Intensity;
            if (light.Kind != SceneLightKind::Directional)
            {
                result.PositionWorld = light.PositionWorld;
                float3 offsetWorld = light.PositionWorld - positionWorld;
                float distanceSquared = dot(offsetWorld, offsetWorld);
                if (distanceSquared <= 0.0f)
                {
#line 1388 "scene_shader.lusl"
                    return result;
                }
#line 1389 "scene_shader.lusl"
                result.DistanceWorld = sqrt(distanceSquared);
                result.DirectionWorld = offsetWorld / result.DistanceWorld;
                result.HasFiniteEndpoint = true;
                float ratio = result.DistanceWorld / light.RangeWorld;
                float window = max(1.0f - (((ratio * ratio) * ratio) * ratio), 0.0f);
                result.IncidentCoefficient *= (window * window) / max(distanceSquared, 0.0001f);
                if (light.Kind == SceneLightKind::Spot)
                {
                    float cone = saturate((dot(-result.DirectionWorld, light.DirectionWorld) - light.OuterCos) / (light.InnerCos - light.OuterCos));
#line 1399 "scene_shader.lusl"
                    result.IncidentCoefficient *= cone * cone;
                }
            }
        }
    }
#line 1403 "scene_shader.lusl"
    result.HasSample = true;
    return result;
}
#line 1407 "scene_shader.lusl"
LightSample SampleIncidentLight(SceneContext scene, SelectedLight selected, SurfaceHit receiver, float3 shapeSample)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    LightSample result = LudusSceneShaderZero10();
#else
    LightSample result = LudusSceneShaderZero9();
#endif
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (((((selected.HasSample == false) || (selected.LightIndex >= GetLightCount(scene))) || (any(shapeSample < float3(0.0f)) == true)) || (any(shapeSample >= float3(1.0f)) == true)) || (IsFiniteBits(shapeSample) == false))
    {
        return result;
    }
#line 1414 "scene_shader.lusl"
    IncidentLightSample incident = SampleIncidentLightAtCoordinates(scene, GetLightInfo(scene, selected.LightIndex), receiver.PositionWorld, shapeSample);
#line 1418 "scene_shader.lusl"
    result.LightIndex = selected.LightIndex;
    result.TriangleIndex = incident.TriangleIndex;
    result.Barycentric = incident.Barycentric;
    result.DirectionWorld = incident.DirectionWorld;
    result.IncidentCoefficient = incident.IncidentCoefficient;
    result.SelectionPmf = EvaluateLightSelectionPmf(scene, selected.LightIndex);
    result.ConditionalPdf = incident.ConditionalProbability;
    result.PositionWorld = incident.PositionWorld;
    result.DistanceWorld = incident.DistanceWorld;
    result.IsDiscrete = incident.Measure == IncidentLightMeasure::Discrete;
    result.HasFiniteEndpoint = incident.HasFiniteEndpoint;
    result.HasSample = incident.HasSample;
    return result;
}
#line 1433 "scene_shader.lusl"
static const uint SCENE_BOUNDS_CORNER_COUNT = 8u;
#line 1436 "scene_shader.lusl"
static const float SCENE_SHADOW_RANGE_MARGIN = 1.000001f;
#line 1440 "scene_shader.lusl"
Ray MakeSceneShadowRay(float3 originWorld, IncidentLightSample light)
{
    Ray shadow;
    shadow.OriginWorld = originWorld;
    shadow.MinDistanceWorld = 0.0f;
    shadow.DirectionWorld = light.DirectionWorld;
    shadow.MaxDistanceWorld = 0.0f;
    if (light.HasFiniteEndpoint == true)
    {
        float3 endpointWorld = light.PositionWorld;
        if (light.TriangleIndex != SCENE_INVALID_INDEX)
        {
#line 1455 "scene_shader.lusl"
            endpointWorld = OffsetPositionWorld(endpointWorld, light.TriangleIndex, -light.DirectionWorld);
        }
        float3 offsetWorld = endpointWorld - shadow.OriginWorld;
        shadow.DirectionWorld = NormalizeOrZero(offsetWorld);
        shadow.MaxDistanceWorld = length(offsetWorld);
        if (shadow.MaxDistanceWorld > 0.0f)
        {
#line 1461 "scene_shader.lusl"
            shadow.MaxDistanceWorld = asfloat(asuint(shadow.MaxDistanceWorld) - 1u);
        }
    }
    else
    {
#line 1465 "scene_shader.lusl"
        for (uint corner = 0u; corner < SCENE_BOUNDS_CORNER_COUNT; corner++)
        {
            float3 cornerWorld = float3(((corner & 1u) != 0u) ? BoundsMaximumWorld.x : BoundsMinimumWorld.x, ((corner & 2u) != 0u) ? BoundsMaximumWorld.y : BoundsMinimumWorld.y, ((corner & 4u) != 0u) ? BoundsMaximumWorld.z : BoundsMinimumWorld.z);
#line 1470 "scene_shader.lusl"
            shadow.MaxDistanceWorld = max(shadow.MaxDistanceWorld, length(cornerWorld - shadow.OriginWorld));
        }
        shadow.MaxDistanceWorld = (shadow.MaxDistanceWorld * SCENE_SHADOW_RANGE_MARGIN) + 1.0f;
    }
    return shadow;
}
#line 1478 "scene_shader.lusl"
bool TryAdmitVisibilityQuery(SceneContext scene, inout RayQueryContext inoutQueries, bool hasSample)
{
    if (inoutQueries.HasFailed == true)
    {
#line 1481 "scene_shader.lusl"
        return false;
    }
#line 1482 "scene_shader.lusl"
    if (IsSceneViewTriangleOnly(scene) == false)
    {
        FailSceneQuery(inoutQueries, 2u);
        return false;
    }
    if (hasSample == false)
    {
        FailSceneQuery(inoutQueries, 10u);
        return false;
    }
    if (inoutQueries.VisibilityQueries >= inoutQueries.MaximumVisibilityQueries)
    {
        FailSceneQuery(inoutQueries, 4u);
        return false;
    }
    return true;
}
#line 1505 "scene_shader.lusl"
SceneQuery TestVisibilityExcludingTriangles(SceneContext scene, inout RayQueryContext inoutQueries, float3 originWorld, IncidentLightSample light, uint2 excludedTriangles)
{
#line 1511 "scene_shader.lusl"
    if (TryAdmitVisibilityQuery(scene, inoutQueries, light.HasSample) == false)
    {
#line 1512 "scene_shader.lusl"
        return SceneQuery::Failure;
    }
#line 1513 "scene_shader.lusl"
    if (AreSceneTriangleExclusionsValid(excludedTriangles) == false)
    {
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    inoutQueries.VisibilityQueries += 1u;
    Ray shadow = MakeSceneShadowRay(originWorld, light);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    Hit hit = Trace(shadow.OriginWorld, shadow.DirectionWorld, 0.0f, shadow.MaxDistanceWorld, true, excludedTriangles);
    if (hit.Triangle == 4294967294u)
    {
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    return (hit.Triangle == SCENE_INVALID_INDEX) ? SceneQuery::Miss : SceneQuery::Surface;
}
#line 1534 "scene_shader.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, float3 originWorld, IncidentLightSample light)
{
#line 1537 "scene_shader.lusl"
    return TestVisibilityExcludingTriangles(scene, inoutQueries, originWorld, light, uint2(SCENE_INVALID_INDEX));
}
#line 1540 "scene_shader.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SurfaceHit receiver, IncidentLightSample light)
{
#line 1543 "scene_shader.lusl"
    return TestVisibility(scene, inoutQueries, SpawnSurfaceRay(receiver, light.DirectionWorld, 0.0f).OriginWorld, light);
}
#line 1546 "scene_shader.lusl"
IncidentLightSample MakeVisibilityLightSample(LightSample light)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    IncidentLightSample incident = LudusSceneShaderZero9();
#else
    IncidentLightSample incident = LudusSceneShaderZero8();
#endif
    incident.TriangleIndex = light.TriangleIndex;
    incident.DirectionWorld = light.DirectionWorld;
    incident.PositionWorld = light.PositionWorld;
    incident.HasFiniteEndpoint = light.HasFiniteEndpoint;
    incident.HasSample = light.HasSample;
    return incident;
}
#line 1558 "scene_shader.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, float3 originWorld, LightSample light)
{
    return TestVisibility(scene, inoutQueries, originWorld, MakeVisibilityLightSample(light));
}
#line 1563 "scene_shader.lusl"
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext inoutQueries, SurfaceHit receiver, LightSample light)
{
    return TestVisibility(scene, inoutQueries, SpawnSurfaceRay(receiver, light.DirectionWorld, 0.0f).OriginWorld, light);
}
#line 1570 "scene_shader.lusl"
struct LineSegment
{
    float3 StartWorld;
    float3 EndWorld;
    uint TriangleIndex;
};
#line 1581 "scene_shader.lusl"
struct LineVisibility
{
    float2 Intervals[32];
    uint IntervalCount;
    float VisibleLengthWorld;
    bool HasMaskedOccluders;
};
#line 1591 "scene_shader.lusl"
void ClearLineVisibility(out LineVisibility outVisibility)
{
    LineVisibility cleared;
    for (uint i = 0u; i < SCENE_LINE_INTERVAL_CAPACITY; i++)
    {
#line 1595 "scene_shader.lusl"
        cleared.Intervals[i] = float2(0.0f, 0.0f);
    }
#line 1596 "scene_shader.lusl"
    cleared.IntervalCount = 0u;
    cleared.VisibleLengthWorld = 0.0f;
    cleared.HasMaskedOccluders = false;
    outVisibility = cleared;
}
#line 1620 "scene_shader.lusl"
SceneQuery FindVisibleLineIntervals(SceneContext scene, inout RayQueryContext inoutQueries, SurfaceHit receiver, LineSegment segment, out LineVisibility outVisibility)
{
#line 1626 "scene_shader.lusl"
    ClearLineVisibility(outVisibility);
    if (inoutQueries.HasFailed == true)
    {
#line 1628 "scene_shader.lusl"
        return SceneQuery::Failure;
    }
#line 1629 "scene_shader.lusl"
    if ((scene.Version != SCENE_INTERFACE_VERSION) || (IsSceneViewTriangleOnly(scene) == false))
    {
        FailSceneQuery(inoutQueries, 2u);
        return SceneQuery::Failure;
    }
    if (inoutQueries.LineQueries >= inoutQueries.MaximumLineQueries)
    {
        FailSceneQuery(inoutQueries, 5u);
        return SceneQuery::Failure;
    }
    if ((receiver.IsValid == false) || ((segment.TriangleIndex != SCENE_INVALID_INDEX) && (segment.TriangleIndex >= Counts.x)))
    {
#line 1642 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    inoutQueries.LineQueries += 1u;
    float3 segmentWorld = segment.EndWorld - segment.StartWorld;
    float segmentLengthWorld = length(segmentWorld);
    if (((((IsFiniteBits(receiver.PositionWorld) == false) || (IsFiniteBits(segment.StartWorld) == false)) || (IsFiniteBits(segment.EndWorld) == false)) || (IsFiniteBits(segmentLengthWorld) == false)) || (segmentLengthWorld < SCENE_UNIT_TOLERANCE))
    {
#line 1652 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    float3 middleWorld = (segment.StartWorld + segment.EndWorld) * 0.5f;
    float3 apexWorld = SpawnSurfaceRay(receiver, NormalizeOrZero(middleWorld - receiver.PositionWorld), 0.0f).OriginWorld;
    float3 startWorld = segment.StartWorld;
    float3 endWorld = segment.EndWorld;
    if (segment.TriangleIndex != SCENE_INVALID_INDEX)
    {
        startWorld = OffsetPositionWorld(startWorld, segment.TriangleIndex, NormalizeOrZero(receiver.PositionWorld - segment.StartWorld));
#line 1664 "scene_shader.lusl"
        endWorld = OffsetPositionWorld(endWorld, segment.TriangleIndex, NormalizeOrZero(receiver.PositionWorld - segment.EndWorld));
    }
#line 1670 "scene_shader.lusl"
    float3 edgeAWorld = startWorld - apexWorld;
    float3 edgeBWorld = endWorld - apexWorld;
    float normalLength = length(cross(edgeAWorld, edgeBWorld));
    if ((IsFiniteBits(normalLength) == false) || (normalLength <= ((TRIANGLE_PARALLEL_COSINE_TOLERANCE * length(edgeAWorld)) * length(edgeBWorld))))
    {
#line 1676 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    uint receiverTriangle = (receiver.TriangleIndex < Counts.x) ? receiver.TriangleIndex : SCENE_INVALID_INDEX;
    bool isOccluded;
    if (TraceLineVisibility(apexWorld, startWorld, endWorld, receiverTriangle, segment.TriangleIndex, outVisibility, isOccluded) == false)
    {
#line 1689 "scene_shader.lusl"
        ClearLineVisibility(outVisibility);
#line 1691 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 7u);
        return SceneQuery::Failure;
    }
    float visibleParameter = 0.0f;
    for (uint i = 0u; i < outVisibility.IntervalCount; i++)
    {
#line 1696 "scene_shader.lusl"
        visibleParameter += outVisibility.Intervals[i].y - outVisibility.Intervals[i].x;
    }
    outVisibility.VisibleLengthWorld = visibleParameter * segmentLengthWorld;
    return (isOccluded == true) ? SceneQuery::Surface : SceneQuery::Miss;
}
#line 1702 "scene_shader.lusl"
struct TriangleData
{
    uint TriangleIndex;
    float3 Position0World;
    float3 Position1World;
    float3 Position2World;
    float3 GeometricNormalWorld;
    float AreaWorld;
    float2 Texcoord0Uv;
    float2 Texcoord1Uv;
    float2 Texcoord2Uv;
    uint MaterialIndex;
    uint Primitive;
    bool IsValid;
};
TriangleData GetTriangle(SceneContext scene, uint triangleIndex)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    TriangleData result = LudusSceneShaderZero11();
#else
    TriangleData result = LudusSceneShaderZero10();
#endif
    result.IsValid = (scene.Version == SCENE_INTERFACE_VERSION) && (triangleIndex < Counts.x);
    if (result.IsValid == false)
    {
#line 1722 "scene_shader.lusl"
        return result;
    }
#line 1723 "scene_shader.lusl"
    result.TriangleIndex = triangleIndex;
    uint base = triangleIndex * 16u;
    result.Position0World = SceneValue(base).xyz;
    result.Position1World = SceneValue(base + 1u).xyz;
    result.Position2World = SceneValue(base + 2u).xyz;
    result.GeometricNormalWorld = SceneValue(base + 8u).xyz;
    result.AreaWorld = SceneValue(base + 1u).w;
    result.Texcoord0Uv = SceneValue(base + 6u).xy;
    result.Texcoord1Uv = SceneValue(base + 6u).zw;
    result.Texcoord2Uv = SceneValue(base + 7u).xy;
    result.MaterialIndex = asuint(SceneValue(base).w);
    result.Primitive = asuint(SceneValue(base + 2u).w);
    return result;
}
#line 1740 "scene_shader.lusl"
struct GeometryHierarchyNode
{
    float3 MinimumWorld;
    float3 MaximumWorld;
    uint Left;
    uint Right;
    uint FirstTriangle;
    uint TriangleCount;
    bool IsValid;
};
#line 1751 "scene_shader.lusl"
uint GetGeometryHierarchyNodeCount(SceneContext scene)
{
    return (HasSceneData(scene, SCENE_DATA_GEOMETRY) == true) ? Counts.y : 0u;
}
#line 1756 "scene_shader.lusl"
GeometryHierarchyNode GetGeometryHierarchyNode(SceneContext scene, uint nodeIndex)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    GeometryHierarchyNode result = LudusSceneShaderZero12();
#else
    GeometryHierarchyNode result = LudusSceneShaderZero11();
#endif
    if (nodeIndex >= GetGeometryHierarchyNodeCount(scene))
    {
#line 1760 "scene_shader.lusl"
        return result;
    }
#line 1761 "scene_shader.lusl"
    BvhNode node = LoadBvhNode(nodeIndex);
    result.MinimumWorld = node.MinimumWorld;
    result.MaximumWorld = node.MaximumWorld;
    result.Left = node.Left;
    result.Right = node.Right;
    result.FirstTriangle = node.First;
    result.TriangleCount = node.Count;
    result.IsValid = true;
    return result;
}
#line 1772 "scene_shader.lusl"
uint GetGeometryHierarchyTriangle(SceneContext scene, uint slot)
{
    return ((HasSceneData(scene, SCENE_DATA_GEOMETRY) == true) && (slot < Counts.x)) ? GetBvhLeafTriangle(slot) : SCENE_INVALID_INDEX;
}
#line 1777 "scene_shader.lusl"
TriangleData GetEmitterTriangle(SceneContext scene, uint emitterIndex, uint primitiveInEmitter)
{
    float4 emitter = GetEmitter(scene, emitterIndex);
    if ((emitterIndex >= GetEmitterCount(scene)) || (primitiveInEmitter >= uint(emitter.y)))
    {
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
        TriangleData empty = LudusSceneShaderZero11();
#else
        TriangleData empty = LudusSceneShaderZero10();
#endif
        return empty;
    }
    uint triangle = asuint(SceneValue((Offsets.z + uint(emitter.x)) + primitiveInEmitter).x);
    return GetTriangle(scene, triangle);
}
#line 1789 "scene_shader.lusl"
float EvaluateIncidentEnvironmentPdfSolidAngle(SceneContext scene)
{
    return (GetEnvironmentLightIndex(scene) != SCENE_INVALID_INDEX) ? UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE : 0.0f;
}
#line 1794 "scene_shader.lusl"
float EvaluateEnvironmentPdfSolidAngle(SceneContext scene, float3 directionWorld)
{
    return EvaluateLightSelectionPmf(scene, GetEnvironmentLightIndex(scene)) * UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE;
}
#line 1799 "scene_shader.lusl"
float EvaluateLightSelectionPmf(SceneContext scene, uint lightIndex, LightSelectionPolicy policy)
{
    if (policy == LightSelectionPolicy::MeshPower)
    {
#line 1802 "scene_shader.lusl"
        return EvaluateMeshPowerLightSelectionPmf(scene, lightIndex);
    }
#line 1803 "scene_shader.lusl"
    if (policy == LightSelectionPolicy::NonMesh)
    {
        uint count = GetLightCount(scene);
        uint meshCount = GetEmitterCount(scene);
        if ((lightIndex >= count) || ((lightIndex >= Counts.w) && (lightIndex < (Counts.w + meshCount))))
        {
#line 1808 "scene_shader.lusl"
            return 0.0f;
        }
#line 1809 "scene_shader.lusl"
        return 1.0f / float(count - meshCount);
    }
    return EvaluateLightSelectionPmf(scene, lightIndex);
}
#line 1815 "scene_shader.lusl"
RayLightEvaluation EvaluateLightAlongRay(SceneContext scene, float3 receiverPositionWorld, float3 directionWorld, SceneQuery status, SurfaceHit endpoint, LightSelectionPolicy policy)
{
#line 1822 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    RayLightEvaluation result = LudusSceneShaderZero13();
#else
    RayLightEvaluation result = LudusSceneShaderZero12();
#endif
    if (status == SceneQuery::Surface)
    {
        result.Radiance = EvaluateEmission(scene, endpoint, -directionWorld);
        result.SelectionPmf = EvaluateLightSelectionPmf(scene, GetSurfaceLightIndex(scene, endpoint), policy);
        result.ConditionalPdfSolidAngle = EvaluateIncidentLightPdfSolidAngle(scene, receiverPositionWorld, endpoint);
    }
    else
    {
#line 1829 "scene_shader.lusl"
        if (status == SceneQuery::Miss)
        {
            result.Radiance = EvaluateEnvironment(scene, directionWorld);
            result.SelectionPmf = EvaluateLightSelectionPmf(scene, GetEnvironmentLightIndex(scene), policy);
            result.ConditionalPdfSolidAngle = EvaluateIncidentEnvironmentPdfSolidAngle(scene);
        }
    }
#line 1835 "scene_shader.lusl"
    return result;
}
#line 1841 "scene_shader.lusl"
float SampleUniformFloat01(RayLaunch launch, uint dimension)
{
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    return SampleRandomFloat01(launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
IncidentLightSample SampleIncidentLightAtAddress(SceneContext scene, uint lightIndex, float3 positionWorld, uint2 seed, RandomAddress firstAddress, inout RayQueryContext inoutQueries)
{
#line 1853 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    IncidentLightSample empty = LudusSceneShaderZero9();
#else
    IncidentLightSample empty = LudusSceneShaderZero8();
#endif
    empty.TriangleIndex = SCENE_INVALID_INDEX;
    if (inoutQueries.HasFailed == true)
    {
#line 1856 "scene_shader.lusl"
        return empty;
    }
#line 1857 "scene_shader.lusl"
    LightInfo light = GetLightInfo(scene, lightIndex);
    if (light.IsValid == false)
    {
#line 1859 "scene_shader.lusl"
        return empty;
    }
#line 1860 "scene_shader.lusl"
    float3 shapeSample = float3(0.0f);
    if ((light.Kind == SceneLightKind::Mesh) || (light.Kind == SceneLightKind::Environment))
    {
        if (firstAddress.Dimension > (RANDOM_MAX_DIMENSION - INCIDENT_LIGHT_LAST_DIMENSION_OFFSET))
        {
            FailSceneQuery(inoutQueries, 8u);
            return empty;
        }
        RandomAddress address = firstAddress;
        if (light.Kind == SceneLightKind::Mesh)
        {
#line 1870 "scene_shader.lusl"
            shapeSample.x = SampleRandomFloat01(seed, address);
        }
#line 1871 "scene_shader.lusl"
        address.Dimension = firstAddress.Dimension + INCIDENT_LIGHT_SECOND_DIMENSION_OFFSET;
        shapeSample.y = SampleRandomFloat01(seed, address);
        address.Dimension = firstAddress.Dimension + INCIDENT_LIGHT_LAST_DIMENSION_OFFSET;
        shapeSample.z = SampleRandomFloat01(seed, address);
    }
    return SampleIncidentLightAtCoordinates(scene, light, positionWorld, shapeSample);
}
#line 1881 "scene_shader.lusl"
IncidentLightSample SampleIncidentLight(SceneContext scene, uint lightIndex, SurfaceHit receiver, uint2 seed, RandomAddress firstAddress, inout RayQueryContext inoutQueries)
{
#line 1888 "scene_shader.lusl"
    return SampleIncidentLightAtAddress(scene, lightIndex, receiver.PositionWorld, seed, firstAddress, inoutQueries);
}
#line 1891 "scene_shader.lusl"
IncidentLightSample SampleIncidentLight(SceneContext scene, uint lightIndex, SurfaceHit receiver, RayLaunch launch, uint firstDimension, inout RayQueryContext inoutQueries)
{
#line 1898 "scene_shader.lusl"
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    return SampleIncidentLight(scene, lightIndex, receiver, launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, firstDimension), inoutQueries);
}
#line 1913 "scene_shader.lusl"
IncidentLightSample EvaluateMeshIncidentLight(SceneContext scene, uint lightIndex, uint triangleIndex, float2 barycentric, float3 positionWorld)
{
#line 1919 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    IncidentLightSample empty = LudusSceneShaderZero9();
#else
    IncidentLightSample empty = LudusSceneShaderZero8();
#endif
    empty.TriangleIndex = SCENE_INVALID_INDEX;
    LightInfo light = GetLightInfo(scene, lightIndex);
    if (((light.IsValid == false) || (light.Kind != SceneLightKind::Mesh)) || (triangleIndex == SCENE_INVALID_INDEX))
    {
#line 1923 "scene_shader.lusl"
        return empty;
    }
#line 1924 "scene_shader.lusl"
    return EvaluateEmitterTriangleIncidentLight(GetEmitter(scene, light.EmitterIndex), triangleIndex, barycentric, positionWorld);
}
#line 1929 "scene_shader.lusl"
SceneLightSample SampleLightAtAddresses(SceneContext scene, float3 positionWorld, uint2 seed, RandomAddress selectionAddress, RandomAddress incidentAddress, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
#line 1937 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SceneLightSample result = LudusSceneShaderZero14();
#else
    SceneLightSample result = LudusSceneShaderZero13();
#endif
    if (inoutQueries.HasFailed == true)
    {
#line 1939 "scene_shader.lusl"
        return result;
    }
#line 1940 "scene_shader.lusl"
    if (policy == LightSelectionPolicy::MeshPower)
    {
#line 1941 "scene_shader.lusl"
        result.Selection = SelectLightByMeshPowerAtAddress(scene, seed, selectionAddress);
    }
    else
    {
#line 1942 "scene_shader.lusl"
        if (policy == LightSelectionPolicy::NonMesh)
        {
            uint meshCount = GetEmitterCount(scene);
            uint count = GetLightCount(scene) - meshCount;
            if (count == 0u)
            {
#line 1947 "scene_shader.lusl"
                return result;
            }
#line 1948 "scene_shader.lusl"
            uint ordinal;
            if (TrySampleRandomBounded(seed, selectionAddress, count, ordinal) == false)
            {
#line 1950 "scene_shader.lusl"
                return result;
            }
#line 1951 "scene_shader.lusl"
            result.Selection.LightIndex = (ordinal < Counts.w) ? ordinal : (ordinal + meshCount);
            result.Selection.SelectionPmf = 1.0f / float(count);
            result.Selection.HasSample = true;
        }
        else
        {
#line 1956 "scene_shader.lusl"
            result.Selection = SelectLightAtAddress(scene, seed, selectionAddress);
        }
    }
#line 1957 "scene_shader.lusl"
    if (result.Selection.HasSample == true)
    {
#line 1958 "scene_shader.lusl"
        result.Incident = SampleIncidentLightAtAddress(scene, result.Selection.LightIndex, positionWorld, seed, incidentAddress, inoutQueries);
    }
#line 1964 "scene_shader.lusl"
    return result;
}
#line 1972 "scene_shader.lusl"
SceneLightSample SampleLight(SceneContext scene, float3 positionWorld, RayLaunch launch, uint selectionDimension, uint incidentDimension, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
#line 1980 "scene_shader.lusl"
    uint pixel = (launch.PositionPixel.y * launch.ExtentPixel.x) + launch.PositionPixel.x;
    return SampleLightAtAddresses(scene, positionWorld, launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, selectionDimension), PixelRandomAddress(pixel, launch.SampleIndex, incidentDimension), policy, inoutQueries);
}
#line 1991 "scene_shader.lusl"
SceneLightSample SampleLight(SceneContext scene, SurfaceHit shadingHit, RayLaunch launch, uint selectionDimension, uint incidentDimension, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
#line 1999 "scene_shader.lusl"
    return SampleLight(scene, shadingHit.PositionWorld, launch, selectionDimension, incidentDimension, policy, inoutQueries);
}
#line 2011 "scene_shader.lusl"
SceneLightSample SampleLight(SceneContext scene, float3 positionWorld, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
#line 2014 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SceneLightSample empty = LudusSceneShaderZero14();
#else
    SceneLightSample empty = LudusSceneShaderZero13();
#endif
    if (inoutQueries.HasFailed == true)
    {
#line 2016 "scene_shader.lusl"
        return empty;
    }
#line 2017 "scene_shader.lusl"
    uint lightCount = GetLightCount(scene);
    if ((lightCount == 0u) || ((policy == LightSelectionPolicy::NonMesh) && (lightCount == GetEmitterCount(scene))))
    {
#line 2019 "scene_shader.lusl"
        return empty;
    }
    uint selectionDimension = inoutQueries.NextRandomDimension;
    if (selectionDimension > (RANDOM_MAX_DIMENSION - SCENE_INCIDENT_LIGHT_DIMENSION_COUNT))
    {
        FailSceneQuery(inoutQueries, 8u);
        return empty;
    }
    inoutQueries.NextRandomDimension += 4u;
    RandomAddress selectionAddress = PixelRandomAddress(inoutQueries.RandomPixel, inoutQueries.RandomSampleIndex, selectionDimension);
#line 2030 "scene_shader.lusl"
    RandomAddress incidentAddress = selectionAddress;
    incidentAddress.Dimension += 1u;
    SceneLightSample result = SampleLightAtAddresses(scene, positionWorld, inoutQueries.RandomSeed, selectionAddress, incidentAddress, policy, inoutQueries);
#line 2039 "scene_shader.lusl"
    if (result.Selection.HasSample == false)
    {
#line 2040 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 10u);
    }
#line 2041 "scene_shader.lusl"
    return result;
}
#line 2045 "scene_shader.lusl"
SceneLightSample SampleLight(SceneContext scene, SurfaceHit shadingHit, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
#line 2048 "scene_shader.lusl"
    return SampleLight(scene, shadingHit.PositionWorld, policy, inoutQueries);
}
#line 2055 "scene_shader.lusl"
float SampleUniformFloat01(inout RayQueryContext inoutQueries)
{
    uint dimension;
    if (TryAdvanceSceneRandomDimension(inoutQueries, dimension) == false)
    {
#line 2059 "scene_shader.lusl"
        return 0.0f;
    }
#line 2060 "scene_shader.lusl"
    return SampleRandomFloat01(inoutQueries.RandomSeed, PixelRandomAddress(inoutQueries.RandomPixel, inoutQueries.RandomSampleIndex, dimension));
}
#line 2068 "scene_shader.lusl"
uint SampleUniformUInt(inout RayQueryContext inoutQueries, uint minimumInclusive, uint maximumExclusive)
{
    if (minimumInclusive >= maximumExclusive)
    {
        FailSceneQuery(inoutQueries, 9u);
        return 0u;
    }
    uint dimension;
    if (TryAdvanceSceneRandomDimension(inoutQueries, dimension) == false)
    {
#line 2077 "scene_shader.lusl"
        return 0u;
    }
#line 2078 "scene_shader.lusl"
    uint offset;
    if (TrySampleRandomBounded(inoutQueries.RandomSeed, PixelRandomAddress(inoutQueries.RandomPixel, inoutQueries.RandomSampleIndex, dimension), maximumExclusive - minimumInclusive, offset) == false)
    {
#line 2084 "scene_shader.lusl"
        FailSceneQuery(inoutQueries, 8u);
        return 0u;
    }
    return minimumInclusive + offset;
}
#line 2101 "scene_shader.lusl"
bool IsDielectricMaterial(MaterialSample material)
{
    return IsDielectricModel(material.Model);
}
#line 2106 "scene_shader.lusl"
bool IsSpecularMaterial(MaterialSample material)
{
    return (IsDielectricMaterial(material) == true) && (material.AlphaU < LUDUS_SMOOTH_INTERFACE_ALPHA);
}
#line 2112 "scene_shader.lusl"
float3 OrientDielectricNormal(MaterialSample material, float3 viewDirectionWorld)
{
    return (dot(material.ShadingNormalWorld, viewDirectionWorld) < 0.0f) ? (-material.ShadingNormalWorld) : material.ShadingNormalWorld;
}
#line 2119 "scene_shader.lusl"
float ComputeStandardBsdfCosine(MaterialSample material, float3 viewDirectionWorld, float3 directionWorld)
{
    if (IsDielectricMaterial(material) == true)
    {
#line 2122 "scene_shader.lusl"
        return 0.0f;
    }
#line 2123 "scene_shader.lusl"
    return max(0.0f, dot(material.ShadingNormalWorld, directionWorld));
}
bool HasStandardDirectionalGgx(MaterialSample material)
{
    return (material.Model == MaterialModel::AnisotropicMetal) || ((material.Model == MaterialModel::Conductor) && (material.AlphaU != material.AlphaV));
}
#line 2131 "scene_shader.lusl"
float GetStandardGgxRotation(MaterialSample material)
{
    return (material.Model == MaterialModel::AnisotropicMetal) ? (material.CoatingThickness * (2.0f * PI)) : 0.0f;
}
#line 2136 "scene_shader.lusl"
void EvaluateStandardDirectionalGgx(MaterialSample material, float3 viewWorld, float3 lightWorld, out float3 outValue, out float outPdf)
{
#line 2142 "scene_shader.lusl"
    outValue = float3(0.0f);
    outPdf = 0.0f;
    float3 normalWorld = material.ShadingNormalWorld;
    if ((dot(normalWorld, viewWorld) <= 0.0f) || (dot(normalWorld, lightWorld) <= 0.0f))
    {
#line 2146 "scene_shader.lusl"
        return;
    }
#line 2147 "scene_shader.lusl"
    float3 halfWorld = NormalizeOrZero(viewWorld + lightWorld);
    float viewHalfCosine = saturate(dot(viewWorld, halfWorld));
    float3 terms = ComputeDirectionalGgxWorld(float2(material.AlphaU, material.AlphaV), normalWorld, material.TangentWorld, GetStandardGgxRotation(material), viewWorld, lightWorld, halfWorld);
#line 2156 "scene_shader.lusl"
    float oneMinusCosine = 1.0f - viewHalfCosine;
    float cosineSquared = oneMinusCosine * oneMinusCosine;
    float3 fresnel = (material.Model == MaterialModel::Conductor) ? ComputeConductorFresnelRgb(viewHalfCosine, material.Eta, material.K) : (material.BaseColor + ((1.0f - material.BaseColor) * ((cosineSquared * cosineSquared) * oneMinusCosine)));
#line 2162 "scene_shader.lusl"
    outValue = fresnel * (terms.x * terms.y);
    outPdf = terms.z;
}
#line 2166 "scene_shader.lusl"
float3 SampleStandardDirectionalGgx(MaterialSample material, float3 viewWorld, float2 samples)
{
    if (dot(material.ShadingNormalWorld, viewWorld) <= 0.0f)
    {
#line 2169 "scene_shader.lusl"
        return float3(0.0f);
    }
#line 2170 "scene_shader.lusl"
    float radius = sqrt(samples.x);
    float angle = (2.0f * PI) * samples.y;
    return SampleDirectionalGgxReflection(float2(material.AlphaU, material.AlphaV), material.ShadingNormalWorld, material.TangentWorld, GetStandardGgxRotation(material), viewWorld, radius * float2(cos(angle), sin(angle)));
}
#line 2179 "scene_shader.lusl"
void EvaluateStandardBsdf(MaterialSample material, float3 viewDirectionWorld, float3 lightDirectionWorld, out float3 outValue, out float outPdf)
{
#line 2185 "scene_shader.lusl"
    if (HasStandardDirectionalGgx(material) == true)
    {
        EvaluateStandardDirectionalGgx(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
        return;
    }
    EvaluateScattering(material.BaseColor, material.Metallic, material.Roughness, material.Model, material.Eta, material.K, material.AlphaU, material.ProgramOffset, material.ShadingNormalWorld, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
}
#line 2204 "scene_shader.lusl"
float3 SampleStandardBsdf(MaterialSample material, float3 viewDirectionWorld, float3 samples)
{
    if (HasStandardDirectionalGgx(material) == true)
    {
#line 2207 "scene_shader.lusl"
        return SampleStandardDirectionalGgx(material, viewDirectionWorld, samples.yz);
    }
#line 2208 "scene_shader.lusl"
    if (material.Model == MaterialModel::Program)
    {
        MaterialProgramInputs inputs;
        inputs.BaseColor = material.BaseColor;
        inputs.Roughness = material.Roughness;
        inputs.Metallic = material.Metallic;
        return SampleMaterialProgramDirection(material.ProgramOffset, inputs, material.ShadingNormalWorld, viewDirectionWorld, samples);
    }
#line 2220 "scene_shader.lusl"
    if (material.Model == MaterialModel::ProjectBrdf)
    {
#line 2221 "scene_shader.lusl"
        return SampleProjectBrdfDirection(material.Roughness, material.Eta, material.K, material.ShadingNormalWorld, viewDirectionWorld, samples);
    }
#line 2227 "scene_shader.lusl"
    return SampleScatteringBsdf(material.ShadingNormalWorld, viewDirectionWorld, ComputeMaterialAlpha(material.Model, material.Roughness, material.AlphaU), ComputeMaterialSpecularProbability(material.Model, material.Metallic), samples);
}
#line 2238 "scene_shader.lusl"
bool HasStandardSpecularLobe(MaterialSample material)
{
    if (((material.Model == MaterialModel::MetallicRoughness) || (material.Model == MaterialModel::Conductor)) || (material.Model == MaterialModel::AnisotropicMetal))
    {
        return true;
    }
#line 2243 "scene_shader.lusl"
    return (material.Model == MaterialModel::DiffuseConductorMix) && (material.Metallic > 0.0f);
}
#line 2249 "scene_shader.lusl"
void EvaluateStandardSpecularLobe(MaterialSample material, float3 viewDirectionWorld, float3 lightDirectionWorld, out float3 outValue, out float outPdf)
{
#line 2255 "scene_shader.lusl"
    outValue = float3(0.0f);
    outPdf = 0.0f;
    if (HasStandardSpecularLobe(material) == false)
    {
#line 2258 "scene_shader.lusl"
        return;
    }
#line 2259 "scene_shader.lusl"
    if (HasStandardDirectionalGgx(material) == true)
    {
        EvaluateStandardDirectionalGgx(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
        return;
    }
    EvaluateScatteringSpecularLobe(material.BaseColor, material.Metallic, material.Roughness, material.Model, material.Eta, material.K, material.AlphaU, material.ShadingNormalWorld, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
}
#line 2280 "scene_shader.lusl"
float3 SampleStandardSpecularLobe(MaterialSample material, float3 viewDirectionWorld, float2 samples)
{
    if (HasStandardSpecularLobe(material) == false)
    {
#line 2283 "scene_shader.lusl"
        return float3(0.0f);
    }
#line 2284 "scene_shader.lusl"
    if (HasStandardDirectionalGgx(material) == true)
    {
#line 2285 "scene_shader.lusl"
        return SampleStandardDirectionalGgx(material, viewDirectionWorld, samples);
    }
    float3 directionWorld = SampleScatteringBsdf(material.ShadingNormalWorld, viewDirectionWorld, ComputeMaterialAlpha(material.Model, material.Roughness, material.AlphaU), 1.0f, float3(0.0f, samples.x, samples.y));
#line 2293 "scene_shader.lusl"
    return (dot(material.ShadingNormalWorld, directionWorld) > 0.0f) ? directionWorld : float3(0.0f);
}
#line 2300 "scene_shader.lusl"
struct StandardBsdfTransportSample
{
    float3 DirectionWorld;
    float3 Weight;
    float Pdf;
    bool HasSample;
    bool IsSpecular;
    bool IsTransmission;
};
#line 2312 "scene_shader.lusl"
float GetDielectricIndex(MaterialSample material, float wavelengthNanometers)
{
    return ComputeDielectricIndex(material.Eta.x, material.K.x, wavelengthNanometers);
}
#line 2319 "scene_shader.lusl"
StandardBsdfTransportSample SampleDielectricTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples, bool isViewerInside, float wavelengthNanometers)
{
#line 2325 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    StandardBsdfTransportSample result = LudusSceneShaderZero15();
#else
    StandardBsdfTransportSample result = LudusSceneShaderZero14();
#endif
    float3 normalWorld = OrientDielectricNormal(material, viewDirectionWorld);
    DielectricSample sampled = SampleGlassInterface(material.Model, GetDielectricIndex(material, wavelengthNanometers), isViewerInside, normalWorld, viewDirectionWorld, material.AlphaU, samples);
#line 2334 "scene_shader.lusl"
    result.HasSample = sampled.HasSample;
    if (result.HasSample == false)
    {
#line 2336 "scene_shader.lusl"
        return result;
    }
#line 2337 "scene_shader.lusl"
    result.DirectionWorld = sampled.DirectionWorld;
    result.Weight = sampled.Weight;
    result.Pdf = 1.0f;
    result.IsSpecular = true;
    result.IsTransmission = dot(normalWorld, sampled.DirectionWorld) < 0.0f;
    return result;
}
#line 2345 "scene_shader.lusl"
StandardBsdfTransportSample SampleDielectricTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples, bool isViewerInside)
{
#line 2348 "scene_shader.lusl"
    return SampleDielectricTransport(material, viewDirectionWorld, samples, isViewerInside, 0.0f);
}
#line 2351 "scene_shader.lusl"
StandardBsdfTransportSample SampleDielectricTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples)
{
#line 2354 "scene_shader.lusl"
    return SampleDielectricTransport(material, viewDirectionWorld, samples, dot(material.ShadingNormalWorld, viewDirectionWorld) < 0.0f, 0.0f);
}
#line 2365 "scene_shader.lusl"
bool IsSmoothConductorMaterial(MaterialSample material)
{
    return IsSmoothConductorModel(material.Model, material.AlphaU, material.AlphaV);
}
#line 2372 "scene_shader.lusl"
StandardBsdfTransportSample SampleSmoothConductorTransport(MaterialSample material, float3 viewDirectionWorld)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    StandardBsdfTransportSample result = LudusSceneShaderZero15();
#else
    StandardBsdfTransportSample result = LudusSceneShaderZero14();
#endif
    SmoothConductorSample sampled = SampleSmoothConductor(material.Eta, material.K, material.ShadingNormalWorld, viewDirectionWorld);
#line 2377 "scene_shader.lusl"
    result.HasSample = sampled.HasSample;
    if (result.HasSample == false)
    {
#line 2379 "scene_shader.lusl"
        return result;
    }
#line 2380 "scene_shader.lusl"
    result.DirectionWorld = sampled.DirectionWorld;
    result.Weight = sampled.Weight;
    result.Pdf = 1.0f;
    result.IsSpecular = true;
    return result;
}
CoatingMaterial MakeCoatingMaterial(MaterialSample material)
{
    CoatingMaterial coating;
    coating.BaseColor = material.BaseColor;
    coating.Alpha = material.AlphaU;
    coating.Eta = material.CoatingEta;
    coating.Thickness = material.CoatingThickness;
    coating.IsConductor = material.Model == MaterialModel::CoatedConductor;
    coating.ConductorAlpha = material.AlphaV;
    coating.ConductorEta = material.Eta;
    coating.ConductorK = material.K;
    return coating;
}
#line 2402 "scene_shader.lusl"
void EvaluateStandardBsdf(MaterialSample material, float3 viewDirectionWorld, float3 lightDirectionWorld, CoatingRandomContext random, out float3 outValue, out float outPdf)
{
#line 2409 "scene_shader.lusl"
    if (IsCoatedModel(material.Model) == true)
    {
        CoatingEvaluation evaluated = EvaluateCoating(MakeCoatingMaterial(material), material.ShadingNormalWorld, viewDirectionWorld, lightDirectionWorld, random);
#line 2416 "scene_shader.lusl"
        outValue = evaluated.Value;
        outPdf = evaluated.Pdf;
        return;
    }
    EvaluateStandardBsdf(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
}
#line 2427 "scene_shader.lusl"
StandardBsdfTransportSample SampleStandardBsdfTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples, CoatingRandomContext random, float wavelengthNanometers)
{
#line 2433 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    StandardBsdfTransportSample result = LudusSceneShaderZero15();
#else
    StandardBsdfTransportSample result = LudusSceneShaderZero14();
#endif
    if (IsDielectricMaterial(material) == true)
    {
#line 2435 "scene_shader.lusl"
        return SampleDielectricTransport(material, viewDirectionWorld, samples, dot(material.ShadingNormalWorld, viewDirectionWorld) < 0.0f, wavelengthNanometers);
    }
#line 2440 "scene_shader.lusl"
    if (IsCoatedModel(material.Model) == true)
    {
        CoatingSample sampled = SampleCoating(MakeCoatingMaterial(material), material.ShadingNormalWorld, viewDirectionWorld, samples, random);
#line 2447 "scene_shader.lusl"
        result.DirectionWorld = sampled.DirectionWorld;
        result.Weight = sampled.Weight;
        result.Pdf = sampled.MisPdf;
        result.HasSample = sampled.Accepted;
        return result;
    }
    result.DirectionWorld = SampleStandardBsdf(material, viewDirectionWorld, samples);
    float3 value;
    float pdf;
    EvaluateStandardBsdf(material, viewDirectionWorld, result.DirectionWorld, value, pdf);
    result.HasSample = pdf > 0.0f;
    result.Pdf = pdf;
    result.Weight = (result.HasSample == true) ? (value * (dot(material.ShadingNormalWorld, result.DirectionWorld) / pdf)) : float3(0.0f);
#line 2461 "scene_shader.lusl"
    return result;
}
#line 2464 "scene_shader.lusl"
StandardBsdfTransportSample SampleStandardBsdfTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples, CoatingRandomContext random)
{
#line 2469 "scene_shader.lusl"
    return SampleStandardBsdfTransport(material, viewDirectionWorld, samples, random, 0.0f);
}
#line 2473 "scene_shader.lusl"
static const uint SCENE_SPECULAR_CHAIN_EVENTS = 8u;
#line 2475 "scene_shader.lusl"
static const uint SCENE_SPECULAR_CHAIN_DIMENSIONS = SCENE_SPECULAR_CHAIN_EVENTS;
#line 2478 "scene_shader.lusl"
static const uint SCENE_SPECULAR_CHAIN_DEFAULT_DIMENSION_FIRST = (RANDOM_MAX_DIMENSION + 1u) - SCENE_SPECULAR_CHAIN_DIMENSIONS;
#line 2481 "scene_shader.lusl"
struct SpecularChain
{
    SurfaceHit Hit;
    float3 ViewDirectionWorld;
    float3 Throughput;
    float3 Radiance;
    uint Events;
    bool IsSurface;
};
#line 2498 "scene_shader.lusl"
SpecularChain FollowSpecularChain(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, SurfaceHit hit, uint firstDimension)
{
#line 2504 "scene_shader.lusl"
    SpecularChain chain;
    chain.Hit = hit;
    chain.ViewDirectionWorld = -hit.IncomingRay.DirectionWorld;
    chain.Throughput = float3(1.0f);
    chain.Radiance = float3(0.0f);
    chain.Events = 0u;
    chain.IsSurface = hit.IsValid;
    while (chain.IsSurface == true)
    {
        MaterialSample material = EvaluateMaterial(scene, chain.Hit);
        if ((material.IsValid == false) || (IsSpecularMaterial(material) == false))
        {
#line 2515 "scene_shader.lusl"
            return chain;
        }
#line 2516 "scene_shader.lusl"
        float3 emission = chain.Throughput * EvaluateEmission(scene, chain.Hit, chain.ViewDirectionWorld);
        chain.Radiance += emission;
        RecordPathDecision(chain.Events, RayPathTerm::Emission, RayPathDecision::Accepted, chain.Throughput, emission, RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 2530 "scene_shader.lusl"
        chain.IsSurface = false;
        if (chain.Events >= SCENE_SPECULAR_CHAIN_EVENTS)
        {
            RecordPathDecision(chain.Events, RayPathTerm::Termination, RayPathDecision::DepthLimit, chain.Throughput, float3((-1.0f)), RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 2545 "scene_shader.lusl"
            return chain;
        }
#line 2549 "scene_shader.lusl"
        float3 geometricNormalWorld = chain.Hit.GeometricNormalWorld;
        bool isViewerInside = dot(geometricNormalWorld, chain.ViewDirectionWorld) < 0.0f;
        uint dimension = firstDimension + chain.Events;
        float draw = SampleUniformFloat01(launch, dimension);
        StandardBsdfTransportSample sampled = SampleDielectricTransport(material, chain.ViewDirectionWorld, float3(draw, 0.0f, 0.0f), isViewerInside);
#line 2555 "scene_shader.lusl"
        bool isOnViewerSide = (dot(geometricNormalWorld, sampled.DirectionWorld) > 0.0f) == (isViewerInside == false);
        if ((sampled.HasSample == false) || (isOnViewerSide == sampled.IsTransmission))
        {
            RecordPathDecision(chain.Events, RayPathTerm::Termination, RayPathDecision::Rejected, chain.Throughput, float3((-1.0f)), RayPathLobe::Unavailable, RayPathMeasure::Discrete, (-1.0f), (-1.0f), (-1.0f), dimension, draw);
#line 2570 "scene_shader.lusl"
            return chain;
        }
#line 2573 "scene_shader.lusl"
        RecordPathDecision(chain.Events, RayPathTerm::Continuation, RayPathDecision::Accepted, chain.Throughput, float3((-1.0f)), (sampled.IsTransmission == true) ? RayPathLobe::Transmission : RayPathLobe::Reflection, RayPathMeasure::Discrete, (-1.0f), (-1.0f), (-1.0f), dimension, draw);
#line 2585 "scene_shader.lusl"
        chain.Throughput *= sampled.Weight;
        SurfaceHit next;
        SceneQuery status = TraceClosest(scene, inoutQueries, SpawnSurfaceRay(chain.Hit, sampled.DirectionWorld, launch.CameraRay.MaxDistanceWorld), next);
#line 2592 "scene_shader.lusl"
        chain.Events += 1u;
        if (status == SceneQuery::Miss)
        {
            float3 sky = chain.Throughput * EvaluateEnvironment(scene, sampled.DirectionWorld);
            chain.Radiance += sky;
            RecordPathDecision(chain.Events, RayPathTerm::Environment, RayPathDecision::Accepted, chain.Throughput, sky, RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
        }
#line 2610 "scene_shader.lusl"
        if (status != SceneQuery::Surface)
        {
            RecordPathDecision(chain.Events, RayPathTerm::Termination, (status == SceneQuery::Miss) ? RayPathDecision::Miss : RayPathDecision::Failure, chain.Throughput, float3((-1.0f)), RayPathLobe::Unavailable, RayPathMeasure::Unavailable, (-1.0f), (-1.0f), (-1.0f), SCENE_INVALID_INDEX, (-1.0f));
#line 2624 "scene_shader.lusl"
            return chain;
        }
        chain.Hit = next;
        chain.ViewDirectionWorld = -sampled.DirectionWorld;
        chain.IsSurface = true;
    }
    return chain;
}
#line 2634 "scene_shader.lusl"
SurfaceHit GetSurfaceHit(SceneContext scene, uint triangleIndex, float2 barycentric)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    SurfaceHit result = LudusSceneShaderZero6();
#else
    SurfaceHit result = LudusSceneShaderZero5();
#endif
    if (((((scene.Version != SCENE_INTERFACE_VERSION) || (triangleIndex >= Counts.x)) || (any(IsFiniteBits(barycentric) == false) == true)) || (any(barycentric < float2(0.0f)) == true)) || ((barycentric.x + barycentric.y) > 1.0f))
    {
        return result;
    }
#line 2640 "scene_shader.lusl"
    uint base = triangleIndex * 16u;
    result.TriangleIndex = triangleIndex;
    result.Primitive = asuint(SceneValue(base + 2u).w);
    result.InstanceIndex = asuint(SceneValue(base + 3u).w);
    result.MaterialIndex = asuint(SceneValue(base).w);
    result.MaterialSlot = asuint(SceneValue(base + 8u).w);
    result.SourceMaterialIndex = asuint(SceneValue(base + 4u).w);
    result.MaterialKind = SceneMaterialKind(asuint(SceneValue(base + 5u).w));
    result.SourceId = asuint(SceneValue(base + 7u).zw);
    result.EmitterIndex = asuint(SceneValue(base + 9u).w);
    result.PositionWorld = PositionWorld(triangleIndex, barycentric);
    result.PositionErrorWorld = SceneValue(base + 9u).xyz;
    result.GeometricNormalWorld = SceneValue(base + 8u).xyz;
    result.ShadingNormalWorld = NormalizeOrZero(((SceneValue(base + 3u).xyz * ((1.0f - barycentric.x) - barycentric.y)) + (SceneValue(base + 4u).xyz * barycentric.x)) + (SceneValue(base + 5u).xyz * barycentric.y));
#line 2656 "scene_shader.lusl"
    result.TangentWorld = InterpolateTriangle(triangleIndex, 10u, barycentric);
    result.Barycentric = barycentric;
    result.TexcoordUv = TexcoordUv(triangleIndex, barycentric);
    result.IsValid = true;
    return result;
}
#line 2663 "scene_shader.lusl"
struct SceneInfo
{
    uint2 Generation;
    uint Version;
    uint TriangleCount;
    uint MaterialCount;
    uint LightCount;
    uint EmitterCount;
};
SceneInfo GetSceneInfo(SceneContext scene)
{
    SceneInfo result;
    result.Generation = scene.Generation;
    result.Version = scene.Version;
    result.TriangleCount = Counts.x;
    result.MaterialCount = GetMaterialCount(scene);
    result.LightCount = GetLightCount(scene);
    result.EmitterCount = GetEmitterCount(scene);
    return result;
}
Ray MakeCameraRayAtClipPosition(RayLaunch launch, float2 positionClip)
{
    CameraRaySegment camera = MakeCameraRaySegment(launch.CameraClipToEye, launch.CameraPositionWorld, launch.IsOrthographic, positionClip, 0.0f);
#line 2690 "scene_shader.lusl"
    Ray ray;
    ray.OriginWorld = camera.OriginWorld;
    ray.DirectionWorld = camera.DirectionWorld;
    ray.MinDistanceWorld = camera.MinDistanceWorld;
    ray.MaxDistanceWorld = camera.MaxDistanceWorld;
    return ray;
}
#line 2698 "scene_shader.lusl"
Ray MakeCameraRay(RayLaunch launch, float2 samplePixel)
{
    float2 positionUv = (float2(launch.PositionPixel) + samplePixel) / float2(launch.ExtentPixel);
    return MakeCameraRayAtClipPosition(launch, float2((positionUv.x * 2.0f) - 1.0f, 1.0f - (positionUv.y * 2.0f)));
}
#line 2708 "scene_shader.lusl"
bool TryMakeCameraRayFromWorldPosition(RayLaunch launch, float3 positionWorld, out Ray outRay, out float2 outPositionClip)
{
#line 2713 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    outRay = LudusSceneShaderZero5();
#else
    outRay = LudusSceneShaderZero4();
#endif
    outPositionClip = float2(0.0f);
    float3 positionEye = positionWorld - launch.CameraPositionWorld;
    float4x4 columnsClipToEye = transpose(launch.CameraClipToEye);
#line 2718 "scene_shader.lusl"
    float3 horizontalEye = columnsClipToEye[0u].xyz - (positionEye * columnsClipToEye[0u].w);
    float3 verticalEye = columnsClipToEye[1u].xyz - (positionEye * columnsClipToEye[1u].w);
    float3 depthEye = columnsClipToEye[2u].xyz - (positionEye * columnsClipToEye[2u].w);
    float3 offsetEye = (positionEye * columnsClipToEye[3u].w) - columnsClipToEye[3u].xyz;
    float3 horizontalNormalEye = cross(verticalEye, depthEye);
    float determinant = dot(horizontalEye, horizontalNormalEye);
    if ((determinant == 0.0f) || (IsFiniteBits(determinant) == false))
    {
#line 2725 "scene_shader.lusl"
        return false;
    }
    float2 projectedClip = float2(dot(offsetEye, horizontalNormalEye), dot(horizontalEye, cross(offsetEye, depthEye))) / determinant;
#line 2729 "scene_shader.lusl"
    if (IsFiniteBits(projectedClip) == false)
    {
#line 2730 "scene_shader.lusl"
        return false;
    }
    Ray cameraRay = MakeCameraRayAtClipPosition(launch, projectedClip);
    if ((IsSceneRayValid(cameraRay) == false) || ((launch.IsOrthographic == false) && (dot(positionEye, cameraRay.DirectionWorld) <= 0.0f)))
    {
#line 2734 "scene_shader.lusl"
        return false;
    }
#line 2735 "scene_shader.lusl"
    outRay = cameraRay;
    outPositionClip = projectedClip;
    return true;
}
#line 2743 "scene_shader.lusl"
bool TryMakeCameraRayFromWorldPosition(RayLaunch launch, float3 positionWorld, out Ray outRay)
{
    float2 positionClip;
    return TryMakeCameraRayFromWorldPosition(launch, positionWorld, outRay, positionClip);
}
#line 2749 "scene_shader.lusl"
float4 SampleMaterialTexture(SceneContext scene, SurfaceHit hit, float2 texcoordUv, uint mapIndex)
{
    if ((((scene.Version != SCENE_INTERFACE_VERSION) || (hit.IsValid == false)) || (hit.TriangleIndex >= Counts.x)) || (mapIndex > 2u))
    {
        return float4((-1.0f));
    }
#line 2754 "scene_shader.lusl"
    return Texture(hit.TriangleIndex, texcoordUv, mapIndex);
}
#line 2778 "scene_shader.lusl"
bool IsWaveTriangleCovered(SceneContext scene, uint triangleIndex, float2 barycentric)
{
    return IsSurfaceCovered(scene, GetSurfaceHit(scene, triangleIndex, barycentric));
}
bool IsWaveTriangleConducting(SceneContext scene, uint triangleIndex)
{
    if ((scene.Version != SCENE_INTERFACE_VERSION) || (triangleIndex >= Counts.x))
    {
#line 2785 "scene_shader.lusl"
        return false;
    }
#line 2786 "scene_shader.lusl"
    MaterialSample material = GetMaterial(scene, asuint(SceneValue(triangleIndex * 16u).w));
#line 2788 "scene_shader.lusl"
    return (material.IsValid == true) && ((material.Model == MaterialModel::Conductor) || (material.Model == MaterialModel::AnisotropicMetal));
}
#line 2808 "scene_shader.lusl"
static const float SCENE_DIELECTRIC_REFLECTANCE = 0.04f;
#line 2810 "scene_shader.lusl"
static const float SCENE_CHANNEL_MEAN_WEIGHT = 1.0f / 3.0f;
#line 2814 "scene_shader.lusl"
float2 GetStandardBsdfWaveIndex(MaterialSample material, float wavelengthNanometers)
{
    if (HasRoughConductorLobe(material.Model) == true)
    {
#line 2817 "scene_shader.lusl"
        return SelectConductorSpectrumIndex(material.IndexSpectrum, wavelengthNanometers, material.Eta, material.K);
    }
#line 2818 "scene_shader.lusl"
    float3 reflectance = (material.Model == MaterialModel::AnisotropicMetal) ? material.BaseColor : ((SCENE_DIELECTRIC_REFLECTANCE * (1.0f - material.Metallic)) + (material.BaseColor * material.Metallic));
#line 2822 "scene_shader.lusl"
    return ConvertWaveReflectanceToIndex(dot(reflectance, float3(SCENE_CHANNEL_MEAN_WEIGHT)));
}
#line 2828 "scene_shader.lusl"
void ScatterStandardBsdfSpectralPolarization(inout WavePolarization inoutState, MaterialSample material, float3 viewDirectionWorld, float3 lightDirectionWorld, float3 value, float wavelengthNanometers)
{
#line 2835 "scene_shader.lusl"
    float3 halfWorld = NormalizeOrZero(viewDirectionWorld + lightDirectionWorld);
    float4 mueller = float4(1.0f, 0.0f, 1.0f, 0.0f);
    float weight = 0.0f;
    float total = dot(value, float3(1.0f));
    if (((IsCoatedModel(material.Model) == false) && (HasStandardSpecularLobe(material) == true)) && (total > 0.0f))
    {
        float3 lobe;
        float pdf;
        EvaluateStandardSpecularLobe(material, viewDirectionWorld, lightDirectionWorld, lobe, pdf);
        weight = dot(lobe, float3(1.0f)) / total;
        mueller = MakeWaveConductorMueller(dot(viewDirectionWorld, halfWorld), GetStandardBsdfWaveIndex(material, wavelengthNanometers));
    }
#line 2848 "scene_shader.lusl"
    ScatterWavePolarization(inoutState, -lightDirectionWorld, halfWorld, mueller, weight);
}
#line 2851 "scene_shader.lusl"
void ScatterStandardBsdfPolarization(inout WavePolarization inoutState, MaterialSample material, float3 viewDirectionWorld, float3 lightDirectionWorld, float3 value)
{
#line 2857 "scene_shader.lusl"
    ScatterStandardBsdfSpectralPolarization(inoutState, material, viewDirectionWorld, lightDirectionWorld, value, 0.0f);
}
#line 2862 "scene_shader.lusl"
void ScatterDielectricPolarization(inout WavePolarization inoutState, MaterialSample material, float3 viewDirectionWorld, float3 sampledDirectionWorld, float wavelengthNanometers)
{
#line 2868 "scene_shader.lusl"
    float3 normalWorld = OrientDielectricNormal(material, viewDirectionWorld);
    float4 mueller = MakeWaveDielectricMueller(dot(normalWorld, viewDirectionWorld), GetDielectricIndex(material, wavelengthNanometers), material.Model == MaterialModel::ThinDielectric, dot(material.ShadingNormalWorld, viewDirectionWorld) < 0.0f, dot(normalWorld, sampledDirectionWorld) > 0.0f);
#line 2874 "scene_shader.lusl"
    ScatterWavePolarization(inoutState, -sampledDirectionWorld, normalWorld, mueller, 1.0f);
}
#line 2879 "scene_shader.lusl"
void ScatterSmoothConductorPolarization(inout WavePolarization inoutState, MaterialSample material, float3 viewDirectionWorld, float3 sampledDirectionWorld, float wavelengthNanometers)
{
#line 2885 "scene_shader.lusl"
    float4 mueller = MakeWaveConductorMueller(dot(material.ShadingNormalWorld, viewDirectionWorld), GetStandardBsdfWaveIndex(material, wavelengthNanometers));
#line 2887 "scene_shader.lusl"
    ScatterWavePolarization(inoutState, -sampledDirectionWorld, material.ShadingNormalWorld, mueller, 1.0f);
}
#line 2896 "scene_shader.lusl"
bool TryMakeWaveSamplingConnection(SceneContext scene, SurfaceHit receiver, IncidentLightSample light, out WaveConnectionChain outChain)
{
#line 2901 "scene_shader.lusl"
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    outChain = LudusSceneShaderZero18();
#else
    outChain = LudusSceneShaderZero17();
#endif
    if (((light.HasSample == false) || (light.TriangleIndex == SCENE_INVALID_INDEX)) || (light.ConditionalProbability <= 0.0f))
    {
#line 2903 "scene_shader.lusl"
        return false;
    }
#line 2904 "scene_shader.lusl"
    float3 centroidWorld = ((PositionWorld(light.TriangleIndex, float2(0.0f, 0.0f)) + PositionWorld(light.TriangleIndex, float2(1.0f, 0.0f))) + PositionWorld(light.TriangleIndex, float2(0.0f, 1.0f))) * WAVE_SAMPLING_CENTROID_WEIGHT;
#line 2908 "scene_shader.lusl"
    float3 towardWorld = NormalizeOrZero(centroidWorld - receiver.PositionWorld);
    Ray shadow = SpawnSurfaceRay(receiver, towardWorld, 0.0f);
    float3 sourceWorld = OffsetPositionWorld(centroidWorld, light.TriangleIndex, -towardWorld);
    float3 deltaWorld = shadow.OriginWorld - sourceWorld;
    float distanceWorld = length(deltaWorld);
    if ((distanceWorld <= 0.0f) || (IsFiniteBits(distanceWorld) == false))
    {
#line 2914 "scene_shader.lusl"
        return false;
    }
#line 2915 "scene_shader.lusl"
    outChain = MakeStraightWaveConnection(sourceWorld, shadow.OriginWorld, deltaWorld / distanceWorld, distanceWorld);
    return true;
}
#line 2921 "scene_shader.lusl"
WaveSamplingModel MakeWaveTriangleSamplingModel(SceneContext scene, uint triangleIndex, WaveSamplingTerms terms, float wavelengthWorld)
{
#line 2924 "scene_shader.lusl"
    if (triangleIndex == SCENE_INVALID_INDEX)
    {
#line 2925 "scene_shader.lusl"
        return MakeClassicalWaveSamplingModel();
    }
#line 2926 "scene_shader.lusl"
    return MakeWaveSamplingModel(terms, PositionWorld(triangleIndex, float2(0.0f, 0.0f)), PositionWorld(triangleIndex, float2(1.0f, 0.0f)), PositionWorld(triangleIndex, float2(0.0f, 1.0f)), wavelengthWorld);
}
// clang-format on
