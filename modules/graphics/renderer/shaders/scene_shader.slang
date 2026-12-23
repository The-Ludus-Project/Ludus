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
// Public logical scene shader interface v1. Packed buffers and traversal remain Renderer-owned.
// Thanks to Pharr, Jakob and Humphreys, PBRT 4e (2023), sections 12.1/12.6/13.4:
// https://pbr-book.org/4ed/Light_Sources/Light_Interface
// separate discrete source choice from incident-light proposals and solid-angle PDFs.
// No integrator, MIS weighting or bounce decision is performed in this module.
#include "scene_data.h"
#include "scene_query_layout.h"
#include "scene_shader_layout.h"
static const uint SCENE_INTERFACE_VERSION = LUDUS_SCENE_SHADER_INTERFACE_VERSION;
/// SceneContext.Representations bit of the renderer's triangle meshes (scene_query_layout.h).
static const uint SCENE_REPRESENTATION_TRIANGLES = LUDUS_SCENE_REPRESENTATION_TRIANGLES;
static const uint SCENE_INVALID_INDEX = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
enum RayPathTerm : uint
{
    Emission = LUDUS_RAY_PATH_TERM_EMISSION,
    NextEvent = LUDUS_RAY_PATH_TERM_NEXT_EVENT,
    Continuation = LUDUS_RAY_PATH_TERM_CONTINUATION,
    EmitterHit = LUDUS_RAY_PATH_TERM_EMITTER_HIT,
    Environment = LUDUS_RAY_PATH_TERM_ENVIRONMENT,
    Termination = LUDUS_RAY_PATH_TERM_TERMINATION,
};
enum RayPathMeasure : uint
{
    Unavailable = LUDUS_RAY_PATH_MEASURE_UNAVAILABLE,
    SolidAngle = LUDUS_RAY_PATH_MEASURE_SOLID_ANGLE,
    Discrete = LUDUS_RAY_PATH_MEASURE_DISCRETE,
    Area = LUDUS_RAY_PATH_MEASURE_AREA,
};
enum RayPathLobe : uint
{
    Unavailable = LUDUS_RAY_PATH_LOBE_UNAVAILABLE,
    Diffuse = LUDUS_RAY_PATH_LOBE_DIFFUSE,
    Glossy = LUDUS_RAY_PATH_LOBE_GLOSSY,
    Reflection = LUDUS_RAY_PATH_LOBE_REFLECTION,
    Transmission = LUDUS_RAY_PATH_LOBE_TRANSMISSION,
    Mixture = LUDUS_RAY_PATH_LOBE_MIXTURE,
};
enum RayPathDecision : uint
{
    Unavailable = LUDUS_RAY_PATH_DECISION_UNAVAILABLE,
    Accepted = LUDUS_RAY_PATH_DECISION_ACCEPTED,
    Occluded = LUDUS_RAY_PATH_DECISION_OCCLUDED,
    ZeroDensity = LUDUS_RAY_PATH_DECISION_ZERO_DENSITY,
    Rejected = LUDUS_RAY_PATH_DECISION_REJECTED,
    DepthLimit = LUDUS_RAY_PATH_DECISION_DEPTH_LIMIT,
    Miss = LUDUS_RAY_PATH_DECISION_MISS,
    Failure = LUDUS_RAY_PATH_DECISION_FAILURE,
    Roulette = LUDUS_RAY_PATH_DECISION_ROULETTE,
    Complete = LUDUS_RAY_PATH_DECISION_COMPLETE,
};
/// Report already evaluated terms. No random draws, queries or ordinary-kernel writes.
/// Use -1 for absent values, SCENE_INVALID_INDEX for an absent dimension.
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
/// Outcome of TraceClosest, TestVisibility, FindVisibleLineIntervals and TraceAndShade. Scoped Slang enums
/// keep a plain number or another enumeration from standing in for a result; values are 32-bit and stable.
enum SceneQuery : uint
{
    Miss = 0,    ///< Nothing was hit, or a visibility test found no occluder.
    Surface = 1, ///< A surface was hit, or an occluder removed visibility.
    Failure = 2, ///< queries.HasFailed is latched; outputs are zero and the sample shows the error colour.
};
/// LightInfo.Kind. Directional, Point and Spot match the LUSCN light kinds; Mesh and Environment are
/// shader-interface sources without an authored light record.
enum SceneLightKind : uint
{
    Directional = 0, ///< Analytic directional light along DirectionWorld.
    Point = 1,       ///< Analytic point light at PositionWorld.
    Spot = 2,        ///< Analytic spot light with InnerCos/OuterCos cone falloff.
    Mesh = 3,        ///< Emissive triangles; EmitterIndex names the emitter.
    Environment = 4, ///< The aggregate scene environment source.
};
/// SurfaceHit.MaterialKind: how the hit's material was resolved.
enum SceneMaterialKind : uint
{
    Assigned = LUDUS_SCENE_MATERIAL_KIND_ASSIGNED, ///< The triangle's own material slot.
    Default = LUDUS_SCENE_MATERIAL_KIND_DEFAULT,   ///< No material was assigned; the default material stands in.
    Error = LUDUS_SCENE_MATERIAL_KIND_ERROR,       ///< The assignment was invalid; the error material stands in.
};
/// Interface v1 spellings of SceneQuery and SceneLightKind, retained for existing graphs. New code names
/// the enumerators (SceneQuery::Surface) instead.
static const SceneQuery SCENE_QUERY_MISS = SceneQuery::Miss;
static const SceneQuery SCENE_QUERY_SURFACE = SceneQuery::Surface;
static const SceneQuery SCENE_QUERY_FAILURE = SceneQuery::Failure;
static const SceneLightKind SCENE_LIGHT_DIRECTIONAL = SceneLightKind::Directional;
static const SceneLightKind SCENE_LIGHT_POINT = SceneLightKind::Point;
static const SceneLightKind SCENE_LIGHT_SPOT = SceneLightKind::Spot;
static const SceneLightKind SCENE_LIGHT_MESH = SceneLightKind::Mesh;
static const SceneLightKind SCENE_LIGHT_ENVIRONMENT = SceneLightKind::Environment;
static const float SCENE_UNIT_TOLERANCE = 0.00001;
/// Maximum visible intervals in one FindVisibleLineIntervals result (scene_shader_layout.h).
static const uint SCENE_LINE_INTERVAL_CAPACITY = LUDUS_SCENE_LINE_INTERVAL_CAPACITY;
/// Line interval merge and drop tolerance, a unitless fraction of the segment (scene_shader_layout.h).
static const float SCENE_LINE_INTERVAL_MERGE_TOLERANCE = LUDUS_SCENE_LINE_INTERVAL_MERGE_TOLERANCE;
struct Ray
{
    float3 OriginWorld;
    float MinDistanceWorld;
    float3 DirectionWorld;
    float MaxDistanceWorld;
};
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
struct RayLaunch
{
    uint2 PositionPixel;
    uint2 ExtentPixel;
    Ray CameraRay;
    float4x4 CameraClipToWorld;
    /// Clip to eye-relative world: world axes with the origin at CameraPositionWorld. Build camera rays from it and
    /// add the eye last, as MakeCameraRay does; CameraClipToWorld loses pixel-scale directions to its eye * w terms
    /// when the camera is far from the world origin with a centimetre near plane.
    float4x4 CameraClipToEye;
    float3 CameraPositionWorld;
    bool IsOrthographic;
    /// True when this invocation belongs to an entire-image dispatch rather than a capture row band.
    bool IsFullImageDispatch;
    uint SampleIndex;
    uint2 Seed;
    /// Linear item index and exact count for buffer-only dispatches. Both are zero for image dispatches.
    uint WorkItemIndex;
    uint WorkItemCount;
};
struct SceneContext
{
    uint Version;
    uint2 Generation;
    /// Representations the pass's query view admits, a mask of SCENE_REPRESENTATION_* bits (scene_query_layout.h).
    /// Triangle-only (interface v1) queries fail with LUDUS_SCENE_FAILURE_INTERFACE_VERSION when another bit is set.
    uint Representations;
};
/// Renderer-initialized invocation state; forward the same value through all callbacks.
/// Query budgets and automatic sampling advance together; do not reset or copy this state.
struct RayQueryContext
{
    uint SurfaceQueries;
    uint VisibilityQueries;
    uint LineQueries; ///< FindVisibleLineIntervals calls made by this invocation.
    uint MaximumSurfaceQueries;
    uint MaximumVisibilityQueries;
    uint MaximumLineQueries; ///< The scene interface's line_queries budget; zero when absent.
    bool HasFailed;
    uint2 RandomSeed;         ///< Renderer-initialized sampling key; forward unchanged between callbacks.
    uint RandomPixel;         ///< Renderer-initialized linear pixel identity.
    uint RandomSampleIndex;   ///< Renderer-initialized progressive sample identity.
    uint NextRandomDimension; ///< Next automatic draw; shared across callbacks for this invocation.
    /// Why HasFailed was set, a LUDUS_SCENE_FAILURE_* reason; the first FailSceneQuery wins. Zero when a shader set
    /// HasFailed directly.
    uint FailureReason;
};
/// Fail the invocation with a reason, a LUDUS_SCENE_FAILURE_* value or an authored reason in
/// [LUDUS_SCENE_FAILURE_AUTHORED_FIRST, LUDUS_SCENE_FAILURE_REASON_COUNT). The renderer counts the pixels that latch
/// each reason, so the editor names the failing check instead of only drawing the failure colour. The first reason
/// of an invocation is kept.
void FailSceneQuery(inout RayQueryContext queries, uint reason)
{
    if (queries.HasFailed == false)
        queries.FailureReason = reason < LUDUS_SCENE_FAILURE_REASON_COUNT ? reason : LUDUS_SCENE_FAILURE_UNSPECIFIED;
    queries.HasFailed = true;
}

static const uint SCENE_FLOAT_EXPONENT_MASK = 0x7f800000u;
/// Return radiance when every component is finite and nonnegative; otherwise latch
/// LUDUS_SCENE_FAILURE_INVALID_RADIANCE on inoutQueries and return 0. Finiteness is read from the bits,
/// which Metal fast math keeps.
float3 ValidateSceneRadiance(float3 radiance, inout RayQueryContext inoutQueries)
{
    const uint3 exponent = asuint(radiance) & SCENE_FLOAT_EXPONENT_MASK;
    if (any(exponent == SCENE_FLOAT_EXPONENT_MASK) == true || any(radiance < 0) == true)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_INVALID_RADIANCE);
        return float3(0);
    }
    return radiance;
}

// Thanks to Red Queen Graphics, “Metal Shaders: Luminance”, section “Luminance Shader”,
// https://web.archive.org/web/20180730041031/http://redqueengraphics.com/2018/07/26/metal-shaders-luminance/
// for sharing the RGB dot product. Keep the scene templates' Rec. 709 coefficients.
static const float3 SCENE_LINEAR_LUMINANCE_WEIGHTS = float3(0.2126, 0.7152, 0.0722);
/// Return relative luminance for linear RGB with Rec. 709 primaries. Preserve signed and HDR
/// values so each sampling technique can apply its own support floor.
float ComputeSceneLinearLuminance(in float3 linearRgb)
{
    return dot(linearRgb, SCENE_LINEAR_LUMINANCE_WEIGHTS);
}

/// Row-major index of the launch pixel, for graph storage that holds one entry per pixel.
uint GetRayLaunchPixelIndex(RayLaunch launch)
{
    return launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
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
    /// Packed closure program of a Program material, read by the standard BSDF calls; zero otherwise.
    uint ProgramOffset;
    float3 Eta;
    float3 K;
    float AlphaU;
    float AlphaV;
    float CoatingEta;
    float CoatingThickness;
    /// A rough conductor's measured index, or None.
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
    /// GetEmitter/GetEmitterTriangle index for mesh sources; SCENE_INVALID_INDEX otherwise.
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
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th ed., sections 12.1 and
// 12.6 (https://pbr-book.org/4ed/Light_Sources/Light_Interface), for separating source selection from incident
// sampling and distinguishing delta mass from solid-angle density. Ludus uses packed scene indices and addressed
// draws. See docs/architecture/renderer-systems.md#unified-light-discovery-and-incident-sampling.
/// Probability measure of a sample conditioned on the selected light.
enum IncidentLightMeasure : uint
{
    SolidAngle, ///< Probability density per steradian at the receiver.
    Discrete,   ///< Probability mass of the deterministic incident event.
};
/// Incident proposal and shadow endpoint for one already chosen source in the current snapshot.
struct IncidentLightSample
{
    uint TriangleIndex;           ///< Sampled mesh primitive, or SCENE_INVALID_INDEX for non-mesh sources.
    float2 Barycentric;           ///< Coordinates on TriangleIndex when sampling a mesh light.
    float3 DirectionWorld;        ///< Unit direction from the receiver towards the light.
    float3 IncidentCoefficient;   ///< Scene-linear contribution before the BSDF, receiver cosine and visibility.
    float ConditionalProbability; ///< Density or mass according to Measure, excluding the source PMF.
    float3 PositionWorld;         ///< Endpoint in world metres when HasFiniteEndpoint is true.
    float DistanceWorld;          ///< Distance to a finite endpoint in metres.
    IncidentLightMeasure Measure; ///< Interpretation of ConditionalProbability.
    bool HasFiniteEndpoint;       ///< False for a connection towards an infinite source.
    bool HasSample;               ///< Other fields describe a proposal only when true.
};
/// Distribution over scene catalog sources. The incident proposal remains the same.
enum LightSelectionPolicy : uint
{
    Uniform,   ///< Equal mass for every source.
    MeshPower, ///< Redistribute the mesh portion of the uniform PMF by power.
    NonMesh,   ///< Uniform over the remaining sources when an integrator supplies its own mesh proposal.
};
/// A selected source and its conditional incident sample. Keep the two probabilities separate for MIS.
struct SceneLightSample
{
    SelectedLight Selection;      ///< Catalog source and its selection probability.
    IncidentLightSample Incident; ///< Conditional proposal and its probability given the selected source.
};
/// Emitted radiance and the matching continuous light proposal for a traced ray.
struct RayLightEvaluation
{
    float3 Radiance;                ///< Emission towards the receiver, including visible background.
    float SelectionPmf;             ///< Source probability under the selected policy.
    float ConditionalPdfSolidAngle; ///< Incident density per steradian, excluding the source PMF.
};
/// Legacy sample with the default uniform selection PMF and a discrete flag.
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
    return scene.Version == SCENE_INTERFACE_VERSION && (asuint(Options.w) & SCENE_DATA_ALL & groups) == groups;
}
/// Material operations used by a scene pass. The restricted sampler consumes three uniform values
/// and a continuous directional density. The full interface also handles delta and layered events.
enum SceneBsdfRequirement : uint
{
    Transport,
    FixedDimensionReflection,
};
bool RequireSceneBsdf(SceneContext scene, SceneBsdfRequirement requirement, inout RayQueryContext queries)
{
    if (HasSceneData(scene, SCENE_DATA_MATERIALS) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SCENE_DATA);
        return false;
    }
    if (requirement == SceneBsdfRequirement::FixedDimensionReflection &&
        (asuint(Options.w) & LUDUS_GRAPH_REQUIRES_EXTENDED_BSDF) != 0)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_FIXED_DIMENSION_MATERIAL);
        return false;
    }
    return true;
}

uint GetEmitterCount(SceneContext scene)
{
    return scene.Version == SCENE_INTERFACE_VERSION && (asuint(Options.w) & SCENE_DATA_LIGHTS) != 0
               ? asuint(Environment.w)
               : 0;
}
uint GetMaterialCount(SceneContext scene)
{
    return scene.Version == SCENE_INTERFACE_VERSION &&
                   (asuint(Options.w) & (SCENE_DATA_MATERIALS | SCENE_DATA_LIGHTS)) != 0
               ? asuint(Options.z)
               : 0;
}
uint GetLightCount(SceneContext scene)
{
    return (asuint(Options.w) & SCENE_DATA_LIGHTS) != 0
               ? Counts.w + GetEmitterCount(scene) +
                     ((SurfaceLayout.w != 0 || HasPositiveComponent(Environment.xyz)) ? 1u : 0u)
               : 0;
}
float4 GetEmitter(SceneContext scene, uint emitterIndex)
{
    return emitterIndex < GetEmitterCount(scene) ? SceneValue(Offsets.z + Counts.z + emitterIndex) : float4(0);
}
/// World bounds of one mesh emitter's positive-area triangles, precomputed with the scene.
/// One importance weight per emitter can use them instead of iterating GetEmitterTriangle.
struct EmitterBounds
{
    /// Centred on the vertices' bounding box; encloses every vertex up to float32 rounding.
    float3 CenterWorld;
    float RadiusWorld;
    /// Unit area-weighted mean geometric normal; +Z when the normals cancel.
    float3 NormalAxisWorld;
    /// Every geometric normal lies within acos(CosConeHalfAngle) of the axis; -1 covers all directions.
    float CosConeHalfAngle;
    /// The emitter's material emits from both faces, as MaterialData.IsEmissionTwoSided.
    bool IsEmissionTwoSided;
    /// False when emitterIndex is not below GetEmitterCount; every field is then zero.
    bool IsValid;
};
/// Read the bounds of mesh emitter emitterIndex (the GetEmitter index).
/// Constant for one scene source generation; an index outside GetEmitterCount returns IsValid=false.
EmitterBounds GetEmitterBounds(SceneContext scene, uint emitterIndex)
{
    EmitterBounds result = (EmitterBounds)0;
    const uint emitterCount = GetEmitterCount(scene);
    if (emitterIndex >= emitterCount)
        return result;
    const uint offset = Offsets.z + Counts.z + emitterCount + emitterIndex * LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_WORDS;
    const float4 sphereWorld = SceneValue(offset);
    const float4 normalConeWorld = SceneValue(offset + 1);
    result.CenterWorld = sphereWorld.xyz;
    result.RadiusWorld = sphereWorld.w;
    result.NormalAxisWorld = normalConeWorld.xyz;
    result.CosConeHalfAngle = normalConeWorld.w;
    result.IsEmissionTwoSided = (asuint(SceneValue(offset + LUDUS_GPU_PREVIEW_EMITTER_METADATA_WORD).x) &
                                 LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_TWO_SIDED) != 0;
    result.IsValid = true;
    return result;
}
/// True for the directional, point and spot kinds. The light catalog lists them before mesh emitters
/// and the environment, so a loop over analytic lights may stop at the first light this rejects.
bool IsSceneAnalyticLight(LightInfo light)
{
    return light.Kind == SceneLightKind::Directional || light.Kind == SceneLightKind::Point ||
           light.Kind == SceneLightKind::Spot;
}
LightInfo GetLightInfo(SceneContext scene, uint lightIndex)
{
    LightInfo result = (LightInfo)0;
    result.Index = lightIndex;
    result.EmitterIndex = SCENE_INVALID_INDEX;
    result.IsValid = lightIndex < GetLightCount(scene);
    if (result.IsValid == false)
        return result;
    if (lightIndex < Counts.w)
    {
        uint offset = SurfaceLayout.y + lightIndex * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
        float4 intensityAndKind = SceneValue(offset);
        float4 positionAndRangeWorld = SceneValue(offset + 1);
        float4 directionAndConeWorld = SceneValue(offset + 2);
        result.Kind = SceneLightKind(uint(intensityAndKind.w));
        result.Intensity = intensityAndKind.xyz;
        result.PositionWorld = positionAndRangeWorld.xyz;
        result.RangeWorld = positionAndRangeWorld.w;
        result.DirectionWorld = directionAndConeWorld.xyz;
        result.InnerCos = SceneValue(offset + 3).x;
        result.OuterCos = directionAndConeWorld.w;
        result.SourceId = asuint(SceneValue(offset + 3).yz);
    }
    else if (lightIndex - Counts.w < GetEmitterCount(scene))
    {
        result.Kind = SceneLightKind::Mesh;
        result.EmitterIndex = lightIndex - Counts.w;
        float4 emitter = GetEmitter(scene, lightIndex - Counts.w);
        uint triangle = asuint(SceneValue(Offsets.z + uint(emitter.x)).x);
        result.SourceId = asuint(SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 7).zw);
        result.MaterialSlot = asuint(SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 8).w);
    }
    else
    {
        result.Kind = SceneLightKind::Environment;
        result.Intensity = Environment.xyz;
    }
    return result;
}
/// One panel luminaire (graphics::renderer::PanelLuminaire): a square exit surface centred at CenterWorld with side
/// 2 HalfExtentWorld along the orthonormal TangentWorld and BitangentWorld, emitting along NormalWorld =
/// cross(TangentWorld, BitangentWorld), and the scalars of its beam profile. It is not geometry: no query hits it.
/// The shader that reads it defines its emission; see the slice-sampling-luminaire template.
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
    /// False when luminaireIndex is not below GetLuminaireCount; every other field is then zero.
    bool IsValid;
};
/// Panel luminaires of the scene, in source-identity order; zero without the lights scene data.
uint GetLuminaireCount(SceneContext scene)
{
    return HasSceneData(scene, SCENE_DATA_LIGHTS) == true
               ? asuint(SceneValue(SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS).x)
               : 0;
}
/// Read panel luminaire luminaireIndex; constant for one scene source generation.
LuminaireInfo GetLuminaireInfo(SceneContext scene, uint luminaireIndex)
{
    LuminaireInfo result = (LuminaireInfo)0;
    if (luminaireIndex >= GetLuminaireCount(scene))
        return result;
    uint offset = SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS +
                  LUDUS_GPU_PREVIEW_LUMINAIRE_HEADER_WORDS + luminaireIndex * LUDUS_GPU_PREVIEW_LUMINAIRE_WORDS;
    float4 centerAndHalfExtentWorld = SceneValue(offset);
    float4 tangentAndRadianceScale = SceneValue(offset + 1);
    float4 bitangentAndBeamWidth = SceneValue(offset + 2);
    float4 beamSlopes = SceneValue(offset + LUDUS_GPU_PREVIEW_LUMINAIRE_BEAM_WORD);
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
    MaterialSample result = (MaterialSample)0;
    result.IsValid = materialIndex < GetMaterialCount(scene);
    if (result.IsValid == false)
        return result;
    uint base = Offsets.w + materialIndex * SurfaceLayout.x;
    float4 etaAndModel = SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_ETA_WORD);
    float4 extinctionAndAlpha = SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_K_WORD);
    result.Model = MaterialModel(asuint(etaAndModel.w));
    result.ProgramOffset = asuint(SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD).w);
    result.Eta = etaAndModel.xyz;
    result.K = extinctionAndAlpha.xyz;
    result.AlphaU = extinctionAndAlpha.w;
    result.AlphaV = SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD).x;
    result.CoatingEta = SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD).y;
    result.CoatingThickness = SceneValue(base + LUDUS_GPU_PREVIEW_SCATTERING_ALPHA_WORD).z;
    result.IndexSpectrum = ConductorSpectrum(asuint(SceneValue(base + LUDUS_GPU_PREVIEW_SURFACE_OPTIONS_WORD).w));
    result.BaseColor = SceneValue(base).xyz;
    result.Metallic = SceneValue(base).w;
    result.Roughness = SceneValue(base + 1).x;
    result.Emission = SceneValue(base + 4).xyz;
    result.IsEmissionTwoSided = asuint(SceneValue(base + 5).w) != 0;
    result.TexcoordTransformUv = SceneValue(base + 3);
    result.NormalScaleTangent = SceneValue(base + 6).x;
    result.HasColorMap = asuint(SceneValue(base + 4).w) != 0;
    result.HasSurfaceMap = asuint(SceneValue(base + 6).w) != 0;
    result.HasEmissionMap = asuint(SceneValue(base + 8).z) != 0;
    return result;
}
MaterialSample EvaluateMaterial(SceneContext scene, SurfaceHit hit)
{
    MaterialSample result = GetMaterial(scene, hit.MaterialIndex);
    if (hit.IsValid == false || hit.TriangleIndex >= Counts.x || result.IsValid == false)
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
    result.BaseColor *= Texture(triangle, hit.TexcoordUv).xyz * InterpolateTriangle(triangle, 13, hit.Barycentric).xyz;
    result.Emission *= Texture(triangle, hit.TexcoordUv, 2).xyz;
    result.ShadingNormalWorld = hit.ShadingNormalWorld;
    result.TangentWorld = hit.TangentWorld;
    if (asuint(Surface(triangle, 6).w) != 0)
    {
        SurfaceParameters parameters = DecodeSurfaceParameters(Texture(triangle, hit.TexcoordUv, 1),
                                                               result.Metallic,
                                                               result.Roughness,
                                                               Surface(triangle, 6).x);
        result.Metallic = parameters.Metallic;
        result.Roughness = parameters.Roughness;
        uint base = triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
        float2 scale = Surface(triangle, 3).xy;
        if (abs(hit.TangentWorld.w) > 0.5)
        {
            float3 tangentWorld = NormalizeOrZero(
                hit.TangentWorld.xyz - hit.ShadingNormalWorld * dot(hit.ShadingNormalWorld, hit.TangentWorld.xyz));
            result.ShadingNormalWorld =
                NormalizeOrZero(tangentWorld * parameters.NormalTangent.x +
                                cross(hit.ShadingNormalWorld, tangentWorld) * (hit.TangentWorld.w < 0 ? -1 : 1) *
                                    parameters.NormalTangent.y +
                                hit.ShadingNormalWorld * parameters.NormalTangent.z);
        }
        else
        {
            result.ShadingNormalWorld = ApplyNormalWorld(hit.ShadingNormalWorld,
                                                         parameters.NormalTangent,
                                                         SceneValue(base + 1).xyz - SceneValue(base).xyz,
                                                         SceneValue(base + 2).xyz - SceneValue(base).xyz,
                                                         (SceneValue(base + 6).zw - SceneValue(base + 6).xy) * scale,
                                                         (SceneValue(base + 7).xy - SceneValue(base + 6).xy) * scale);
        }
    }
    return result;
}
/// Test the sampled endpoint's fixed-mip alpha mask, including vertex/tint alpha, without tracing.
/// Invalid scene/hit indices return false. An opaque endpoint always returns true.
/// Area/geometry proposals must retain uncovered samples as zero-contribution events, without retrying.
/// This uses the same inclusive coverage cutoff as TraceClosest; it issues no visibility query.
bool IsSurfaceCovered(SceneContext scene, SurfaceHit hit)
{
    if (scene.Version != SCENE_INTERFACE_VERSION || hit.IsValid == false || hit.TriangleIndex >= Counts.x)
        return false;
    uint triangle = hit.TriangleIndex;
    if (asuint(Surface(triangle, LUDUS_GPU_PREVIEW_TEXTURE_OPTIONS_WORD).z) == 0)
        return true;
    float alpha = Texture(triangle, hit.TexcoordUv).w * Surface(triangle, 2).w *
                  InterpolateTriangleColor(triangle, hit.Barycentric).w;
    return isfinite(alpha) == true && alpha >= Surface(triangle, 1).y;
}
float3 EvaluateEmission(SceneContext scene, SurfaceHit hit, float3 directionAwayWorld)
{
    MaterialSample material = EvaluateMaterial(scene, hit);
    if (material.IsValid == false ||
        (material.IsEmissionTwoSided == false && dot(hit.GeometricNormalWorld, directionAwayWorld) <= 0))
        return float3(0);
    return material.Emission;
}
// World features (graphics::renderer::WorldFeature; docs/development/render-graph-authoring.md#world-features). A
// renderer-owned table backs each feature's function. The scene ray wrapper defines a table's slot only for kernels
// that can bind it, and reflection keeps the table exactly when the kernel calls the function, which is how the
// builder records the graph's support. Without the slot each function keeps its plain behaviour. The tables come
// from the CPU clear-sky model (render_graph_world_features.cpp); thanks to Sebastien Hillaire, "A Scalable and
// Production Ready Sky and Atmosphere Rendering Technique", Computer Graphics Forum 39(4), 2020, sections 4-5,
// https://doi.org/10.1111/cgf.14050.
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_SKY_BINDING)
StructuredBuffer<float4> LudusAtmosphereSky LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_ATMOSPHERE_SKY_BINDING);
/// Bilinear Atmosphere sky radiance toward a unit world direction. False when the scene keeps the World environment,
/// as for a World without an Atmosphere or a camera outside its shell.
bool TryEvaluateAtmosphereSky(float3 directionWorld, out float3 outRadiance)
{
    outRadiance = float3(0);
    const float4 header = LudusAtmosphereSky[0];
    const uint width = uint(header.x);
    const uint height = uint(header.y);
    if (width == 0 || height == 0)
        return false;
    // Texel centres sit at half-texel offsets; longitude wraps, latitude clamps at the poles.
    const float2 positionTexel =
        ComputeEnvironmentCoordinates(directionWorld) * float2(float(width), float(height)) - float2(0.5);
    const float2 lowTexel = floor(positionTexel);
    const float2 fraction = positionTexel - lowTexel;
    const uint column0 = uint(int(lowTexel.x) + int(width)) % width;
    const uint column1 = (column0 + 1) % width;
    const uint row0 = uint(clamp(lowTexel.y, 0.0, float(height - 1)));
    const uint row1 = uint(clamp(lowTexel.y + 1, 0.0, float(height - 1)));
    const uint first = LUDUS_ATMOSPHERE_SKY_HEADER_WORDS;
    const float3 top = lerp(LudusAtmosphereSky[first + row0 * width + column0].xyz,
                            LudusAtmosphereSky[first + row0 * width + column1].xyz,
                            fraction.x);
    const float3 bottom = lerp(LudusAtmosphereSky[first + row1 * width + column0].xyz,
                               LudusAtmosphereSky[first + row1 * width + column1].xyz,
                               fraction.x);
    outRadiance = lerp(top, bottom, fraction.y);
    return true;
}
#endif
#if defined(LUDUS_AERIAL_PERSPECTIVE_BINDING)
LUDUS_SHADER_BINDING(LUDUS_AERIAL_PERSPECTIVE_BINDING)
StructuredBuffer<float4> LudusAerialPerspective LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_AERIAL_PERSPECTIVE_BINDING);
/// Horizontal lengths below this treat a direction as vertical, as the sky table lookup does.
static const float AERIAL_PERSPECTIVE_DIRECTION_EPSILON = 0.000001;
/// Corners of the table cell a trilinear lookup blends.
static const uint AERIAL_PERSPECTIVE_CELL_CORNERS = 8;
#endif
/// Background radiance toward a unit world direction for a ray that leaves the scene. With an Atmosphere that lights
/// the scene, kernels see its distant sky at the camera altitude (World feature AtmosphereSky); otherwise the World
/// environment. Light sampling of the environment source evaluates the same radiance.
float3 EvaluateEnvironment(SceneContext scene, float3 directionWorld)
{
#if defined(LUDUS_ATMOSPHERE_SKY_BINDING)
    float3 sky;
    if (TryEvaluateAtmosphereSky(directionWorld, sky) == true)
        return sky;
#endif
    return EvaluateEnvironmentWorld(directionWorld).xyz;
}
/// Haze between originWorld and a visible surface point hitWorld (World feature AerialPerspective): returns
/// radiance * T + L, the surface radiance attenuated by the air's RGB transmittance T plus the sky light L it scatters
/// toward the origin. Call it on the radiance a camera ray brings back from a surface. Positions are in world metres;
/// segments use the haze seen from the camera's altitude and stop growing beyond 32 km. Returns radiance unchanged
/// without an Atmosphere that lights the scene, for a degenerate segment, or in a kernel that cannot bind the table.
float3 ApplyAerialPerspective(SceneContext scene, float3 originWorld, float3 hitWorld, float3 radiance)
{
#if defined(LUDUS_AERIAL_PERSPECTIVE_BINDING)
    if (LudusAerialPerspective[0].x <= 0)
        return radiance;
    const float3 offsetWorld = hitWorld - originWorld;
    const float distanceWorld = length(offsetWorld);
    if (isfinite(distanceWorld) == false || distanceWorld <= 0)
        return radiance;
    const float3 upWorld = LudusAerialPerspective[1].xyz;
    const float3 sunWorld = LudusAerialPerspective[2].xyz;
    const float3 directionWorld = offsetWorld / distanceWorld;
    const float zenithCosine = clamp(dot(directionWorld, upWorld), -1.0, 1.0);
    const float3 horizontalWorld = directionWorld - upWorld * zenithCosine;
    const float3 sunHorizontalWorld = sunWorld - upWorld * dot(sunWorld, upWorld);
    const float product = length(horizontalWorld) * length(sunHorizontalWorld);
    const float azimuth = product > AERIAL_PERSPECTIVE_DIRECTION_EPSILON
                              ? acos(clamp(dot(horizontalWorld, sunHorizontalWorld) / product, -1.0, 1.0)) / PI
                              : 0;
    const float slice = sqrt(saturate(distanceWorld / float(LUDUS_AERIAL_PERSPECTIVE_MAX_METRES)));
    const uint3 lastEntry = uint3(LUDUS_AERIAL_PERSPECTIVE_AZIMUTH_COUNT - 1,
                                  LUDUS_AERIAL_PERSPECTIVE_ZENITH_COUNT - 1,
                                  LUDUS_AERIAL_PERSPECTIVE_SLICE_COUNT - 1);
    const float3 positionEntry = float3(azimuth, acos(zenithCosine) / PI, slice) * float3(lastEntry);
    const uint3 low = min(uint3(positionEntry), lastEntry);
    const uint3 high = min(low + uint3(1), lastEntry);
    const float3 fraction = positionEntry - float3(low);
    float3 scattered = float3(0);
    float3 transmittance = float3(0);
    for (uint corner = 0; corner < AERIAL_PERSPECTIVE_CELL_CORNERS; ++corner)
    {
        const uint3 isHigh = uint3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
        const uint3 entry = select(isHigh != uint3(0), high, low);
        const float3 weights = select(isHigh != uint3(0), fraction, float3(1) - fraction);
        const float weight = weights.x * weights.y * weights.z;
        const uint index =
            (entry.z * LUDUS_AERIAL_PERSPECTIVE_ZENITH_COUNT + entry.y) * LUDUS_AERIAL_PERSPECTIVE_AZIMUTH_COUNT +
            entry.x;
        const uint word = LUDUS_AERIAL_PERSPECTIVE_HEADER_WORDS + index * LUDUS_AERIAL_PERSPECTIVE_ENTRY_WORDS;
        scattered += weight * LudusAerialPerspective[word].xyz;
        transmittance += weight * LudusAerialPerspective[word + 1].xyz;
    }
    return radiance * transmittance + scattered;
#else
    return radiance;
#endif
}
bool IsSceneRayValid(Ray ray)
{
    return all(isfinite(ray.OriginWorld)) && all(isfinite(ray.DirectionWorld)) && isfinite(ray.MinDistanceWorld) &&
           isfinite(ray.MaxDistanceWorld) && ray.MinDistanceWorld >= 0 &&
           ray.MaxDistanceWorld >= ray.MinDistanceWorld &&
           abs(dot(ray.DirectionWorld, ray.DirectionWorld) - 1) <= SCENE_UNIT_TOLERANCE;
}
/// True when the pass's query view admits only triangles, the domain of the interface v1 queries. A zero mask, as a
/// value-initialized SceneContext carries, admits triangles only.
bool IsSceneViewTriangleOnly(SceneContext scene)
{
    return (scene.Representations & ~SCENE_REPRESENTATION_TRIANGLES) == 0;
}
static bool AreSceneTriangleExclusionsValid(in uint2 excludedTriangles)
{
    return all((excludedTriangles < uint2(Counts.x)) | (excludedTriangles == uint2(SCENE_INVALID_INDEX)));
}
/// Trace a surface ray while skipping up to two packed triangle indices from GetTriangle.
/// Use SCENE_INVALID_INDEX for an unused slot. A valid ray consumes one surface query.
/// An out-of-range index fails the invocation and clears the hit.
SceneQuery TraceClosestExcludingTriangles(in SceneContext scene,
                                          inout RayQueryContext queries,
                                          in Ray ray,
                                          in uint2 excludedTriangles,
                                          out SurfaceHit outHit)
{
    outHit = (SurfaceHit)0;
    if (queries.HasFailed == true)
        return SceneQuery::Failure;
    if (scene.Version != SCENE_INTERFACE_VERSION || IsSceneViewTriangleOnly(scene) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return SceneQuery::Failure;
    }
    if (queries.SurfaceQueries >= queries.MaximumSurfaceQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_SURFACE_BUDGET);
        return SceneQuery::Failure;
    }
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    if (AreSceneTriangleExclusionsValid(excludedTriangles) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    queries.SurfaceQueries += 1;
    Hit hit = Trace(ray.OriginWorld,
                    ray.DirectionWorld,
                    ray.MinDistanceWorld,
                    ray.MaxDistanceWorld,
                    false,
                    excludedTriangles);
    if (hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    if (hit.Triangle == SCENE_INVALID_INDEX)
        return SceneQuery::Miss;
    uint base = hit.Triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    outHit.IncomingRay = ray;
    outHit.TriangleIndex = hit.Triangle;
    outHit.Primitive = asuint(SceneValue(base + 2).w);
    outHit.InstanceIndex = asuint(SceneValue(base + 3).w);
    outHit.MaterialIndex = asuint(SceneValue(base).w);
    outHit.MaterialSlot = asuint(SceneValue(base + 8).w);
    outHit.SourceMaterialIndex = asuint(SceneValue(base + 4).w);
    outHit.MaterialKind = SceneMaterialKind(asuint(SceneValue(base + 5).w));
    outHit.SourceId = asuint(SceneValue(base + 7).zw);
    outHit.EmitterIndex = asuint(SceneValue(base + 9).w);
    outHit.PositionWorld = PositionWorld(hit.Triangle, hit.Barycentric);
    outHit.DistanceWorld = hit.DistanceWorld;
    outHit.PositionErrorWorld = SceneValue(base + 9).xyz;
    outHit.GeometricNormalWorld = SceneValue(base + 8).xyz;
    outHit.ShadingNormalWorld =
        NormalizeOrZero(SceneValue(base + 3).xyz * (1 - hit.Barycentric.x - hit.Barycentric.y) +
                        SceneValue(base + 4).xyz * hit.Barycentric.x + SceneValue(base + 5).xyz * hit.Barycentric.y);
    outHit.TangentWorld = InterpolateTriangle(hit.Triangle, 10, hit.Barycentric);
    outHit.Barycentric = hit.Barycentric;
    outHit.TexcoordUv = TexcoordUv(hit.Triangle, hit.Barycentric);
    outHit.IsFrontFace = dot(outHit.GeometricNormalWorld, -ray.DirectionWorld) > 0;
    outHit.IsValid = true;
    return SceneQuery::Surface;
}
SceneQuery TraceClosest(SceneContext scene, inout RayQueryContext queries, Ray ray, out SurfaceHit outHit)
{
    return TraceClosestExcludingTriangles(scene, queries, ray, uint2(SCENE_INVALID_INDEX), outHit);
}
Ray SpawnSurfaceRay(SurfaceHit hit, float3 directionWorld, float maximumDistanceWorld)
{
    Ray ray;
    ray.OriginWorld = hit.TriangleIndex < Counts.x
                          ? OffsetPositionWorld(hit.PositionWorld, hit.TriangleIndex, directionWorld)
                          : hit.PositionWorld;
    ray.MinDistanceWorld = 0;
    ray.DirectionWorld = directionWorld;
    ray.MaxDistanceWorld = maximumDistanceWorld;
    return ray;
}
float EvaluateLightSelectionPmf(SceneContext scene, uint lightIndex)
{
    uint count = GetLightCount(scene);
    return lightIndex < count ? 1.0 / float(count) : 0;
}
// Internal stream advancement shared by uniform draws and bounded source selection.
static bool TryAdvanceSceneRandomDimension(inout RayQueryContext queries, out uint outDimension)
{
    outDimension = 0;
    if (queries.HasFailed == true)
        return false;
    if (queries.NextRandomDimension > RANDOM_MAX_DIMENSION)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED);
        return false;
    }
    outDimension = queries.NextRandomDimension++;
    return true;
}
/// Select a uniform scene source using the renderer-initialized invocation stream.
/// Consumes one dimension for a nonempty source set. Empty sets return HasSample=false.
/// Stream exhaustion or bounded-mapping failure latches queries.HasFailed.
SelectedLight SelectLight(SceneContext scene, inout RayQueryContext queries)
{
    SelectedLight result = (SelectedLight)0;
    uint count = GetLightCount(scene);
    if (count == 0)
        return result;
    uint dimension;
    if (TryAdvanceSceneRandomDimension(queries, dimension) == false)
        return result;
    result.HasSample =
        TrySampleRandomBounded(queries.RandomSeed,
                               PixelRandomAddress(queries.RandomPixel, queries.RandomSampleIndex, dimension),
                               count,
                               result.LightIndex);
    if (result.HasSample == false)
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
    result.SelectionPmf = result.HasSample == true ? 1.0 / float(count) : 0;
    return result;
}
static SelectedLight SelectLightAtAddress(SceneContext scene, uint2 seed, RandomAddress address)
{
    SelectedLight result = (SelectedLight)0;
    uint count = GetLightCount(scene);
    if (count == 0)
        return result;
    result.HasSample = TrySampleRandomBounded(seed, address, count, result.LightIndex);
    result.SelectionPmf = result.HasSample == true ? 1.0 / float(count) : 0;
    return result;
}
/// Select a uniform scene source at an explicit random address, without advancing queries.
/// Empty sets or invalid/exhausted bounded addresses return HasSample=false.
SelectedLight SelectLight(SceneContext scene, RayLaunch launch, uint dimension)
{
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    return SelectLightAtAddress(scene, launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
static uint ReadMeshPowerCumulative(uint meshCount, uint meshIndex)
{
    const uint offset = Offsets.z + Counts.z + meshCount + meshIndex * LUDUS_GPU_PREVIEW_EMITTER_BOUNDS_WORDS;
    return asuint(SceneValue(offset + LUDUS_GPU_PREVIEW_EMITTER_METADATA_WORD).y);
}
/// Evaluate the catalog PMF for SelectLightByMeshPower, including its uniform fallback.
float EvaluateMeshPowerLightSelectionPmf(SceneContext scene, uint lightIndex)
{
    const uint lightCount = GetLightCount(scene);
    if (lightIndex >= lightCount)
        return 0;
    const uint meshCount = GetEmitterCount(scene);
    if (lightIndex < Counts.w || lightIndex >= Counts.w + meshCount)
        return 1.0 / float(lightCount);
    const uint meshIndex = lightIndex - Counts.w;
    const uint meshTotal = ReadMeshPowerCumulative(meshCount, meshCount - 1);
    if (meshTotal == 0)
        return 1.0 / float(lightCount);
    const uint previous = meshIndex == 0 ? 0 : ReadMeshPowerCumulative(meshCount, meshIndex - 1);
    const uint weight = ReadMeshPowerCumulative(meshCount, meshIndex) - previous;
    return float(weight) / float((meshTotal / meshCount) * lightCount);
}
static SelectedLight SelectLightByMeshPowerAtAddress(SceneContext scene, uint2 seed, RandomAddress address)
{
    const uint meshCount = GetEmitterCount(scene);
    const uint meshTotal = meshCount == 0 ? 0 : ReadMeshPowerCumulative(meshCount, meshCount - 1);
    if (meshTotal == 0)
        return SelectLightAtAddress(scene, seed, address);
    const uint ticketsPerSource = meshTotal / meshCount;
    const uint total = ticketsPerSource * GetLightCount(scene);
    SelectedLight result = (SelectedLight)0;
    uint ticket;
    if (TrySampleRandomBounded(seed, address, total, ticket) == false)
        return result;
    if (ticket < meshTotal)
    {
        uint low = 0;
        uint high = meshCount - 1;
        while (low < high)
        {
            const uint middle = low + (high - low) / 2;
            if (ReadMeshPowerCumulative(meshCount, middle) <= ticket)
                low = middle + 1;
            else
                high = middle;
        }
        result.LightIndex = Counts.w + low;
    }
    else
    {
        const uint otherIndex = (ticket - meshTotal) / ticketsPerSource;
        result.LightIndex = otherIndex < Counts.w ? otherIndex : otherIndex + meshCount;
    }
    result.SelectionPmf = EvaluateMeshPowerLightSelectionPmf(scene, result.LightIndex);
    result.HasSample = true;
    return result;
}
/// Select one catalog source at the given dimension. Mesh lights split their original total
/// probability by area times emitted luminance, with nonzero support for each light.
/// Analytic and environment source probabilities match SelectLight. With no mesh table,
/// selection is uniform. Empty catalogs or exhausted random addresses return no sample.
SelectedLight SelectLightByMeshPower(SceneContext scene, RayLaunch launch, uint dimension)
{
    const uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    return SelectLightByMeshPowerAtAddress(scene,
                                           launch.Seed,
                                           PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
/// One emissive triangle drawn from the renderer's power-weighted triangle CDF.
struct EmissiveTriangleSelection
{
    uint TriangleIndex; ///< Scene triangle index; SCENE_INVALID_INDEX without a sample.
    float SelectionPmf; ///< Discrete probability of TriangleIndex among emissive triangles.
    bool HasSample;
};
// The scene's power CDF over emissive triangles, which RT1 also reads. Every triangle
// with positive area and emitted luminance keeps a nonzero probability.
static bool HasEmissiveTriangleCdf(SceneContext scene)
{
    return scene.Version == SCENE_INTERFACE_VERSION && (asuint(Options.w) & SCENE_DATA_LIGHTS) != 0 && Counts.z != 0 &&
           EmitterCumulative(Counts.z - 1) != 0;
}
/// Select an emissive triangle in proportion to emitted luminance times area, at an explicit
/// random address and without advancing queries. Consumes one bounded draw over the CDF's integer
/// total, as RT1 does. Scenes without lights or emitted power, and invalid/exhausted bounded
/// addresses, return HasSample=false. SelectionPmf equals EvaluateEmissiveTriangleSelectionPmf.
EmissiveTriangleSelection SelectEmissiveTriangle(SceneContext scene, RayLaunch launch, uint dimension)
{
    EmissiveTriangleSelection result = (EmissiveTriangleSelection)0;
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (HasEmissiveTriangleCdf(scene) == false)
        return result;
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    uint value;
    if (TrySampleRandomBounded(launch.Seed,
                               PixelRandomAddress(pixel, launch.SampleIndex, dimension),
                               EmitterCumulative(Counts.z - 1),
                               value) == false)
        return result;
    uint emitter = SelectEmitter(value);
    result.TriangleIndex = sceneWords[Offsets.z + emitter].x;
    result.SelectionPmf = EmitterProbability(emitter);
    result.HasSample = true;
    return result;
}
/// Probability that SelectEmissiveTriangle returns triangleIndex: zero for triangles without
/// emitted power, out-of-range indices and scenes without lights.
float EvaluateEmissiveTriangleSelectionPmf(SceneContext scene, uint triangleIndex)
{
    uint emitter;
    if (HasEmissiveTriangleCdf(scene) == false || FindEmitter(triangleIndex, emitter) == false)
        return 0;
    return EmitterProbability(emitter);
}
/// Resolve an emissive hit's source index in this snapshot, or SCENE_INVALID_INDEX.
uint GetSurfaceLightIndex(SceneContext scene, SurfaceHit endpoint)
{
    return endpoint.IsValid == true && endpoint.EmitterIndex < GetEmitterCount(scene) ? Counts.w + endpoint.EmitterIndex
                                                                                      : SCENE_INVALID_INDEX;
}
/// Resolve the aggregate environment source index in this snapshot, or SCENE_INVALID_INDEX.
uint GetEnvironmentLightIndex(SceneContext scene)
{
    uint index = Counts.w + GetEmitterCount(scene);
    return HasSceneData(scene, SCENE_DATA_LIGHTS) == true && index < GetLightCount(scene) ? index : SCENE_INVALID_INDEX;
}
/// Declared spatial coherence width in metres of a distant source's field across each of its directions: the
/// directional light lightIndex (DirectLight::CoherenceWidthMeters) or, for GetEnvironmentLightIndex, the environment
/// (SceneShaderInputs::EnvironmentCoherenceWidthMeters). Zero for every other source, for a source that declares no
/// width, and without the lights scene data. A positive width declares a Gaussian Schell-model field; see
/// render-graph-authoring.md, "Distant and environment emission".
float GetDistantCoherenceWidth(SceneContext scene, uint lightIndex)
{
    if (HasSceneData(scene, SCENE_DATA_LIGHTS) == false)
        return 0;
    // The environment's width sits in the luminaire header after the light records; a directional light's in its
    // source word.
    if (lightIndex == GetEnvironmentLightIndex(scene))
        return SceneValue(SurfaceLayout.y + Counts.w * LUDUS_GPU_PREVIEW_LIGHT_WORDS).y;
    if (lightIndex >= Counts.w)
        return 0;
    uint offset = SurfaceLayout.y + lightIndex * LUDUS_GPU_PREVIEW_LIGHT_WORDS;
    return SceneLightKind(uint(SceneValue(offset).w)) == SceneLightKind::Directional
               ? SceneValue(offset + LUDUS_GRAPH_LIGHT_SOURCE_WORD).x
               : 0;
}
static float ComputeMeshIncidentPdfSolidAngle(float distanceSquaredWorld, float areaWorld, float cosine)
{
    return cosine > 0 && areaWorld > 0 ? distanceSquaredWorld / (areaWorld * cosine) : 0;
}
/// Evaluate the area-uniform mesh proposal at an emitter hit, per steradian at the receiver.
/// The source PMF is separate. Non-emitter hits have zero density.
float EvaluateIncidentLightPdfSolidAngle(SceneContext scene, float3 receiverPositionWorld, SurfaceHit endpoint)
{
    if (GetSurfaceLightIndex(scene, endpoint) == SCENE_INVALID_INDEX)
        return 0;
    float4 emitter = GetEmitter(scene, endpoint.EmitterIndex);
    float3 offsetWorld = endpoint.PositionWorld - receiverPositionWorld;
    float cosine = abs(dot(endpoint.GeometricNormalWorld, -NormalizeOrZero(offsetWorld)));
    return ComputeMeshIncidentPdfSolidAngle(dot(offsetWorld, offsetWorld), emitter.z, cosine);
}
/// Joint mesh-hit density for the legacy uniform source selection and area proposal.
float EvaluateLightPdfSolidAngle(SceneContext scene, float3 receiverPositionWorld, SurfaceHit endpoint)
{
    return EvaluateLightSelectionPmf(scene, GetSurfaceLightIndex(scene, endpoint)) *
           EvaluateIncidentLightPdfSolidAngle(scene, receiverPositionWorld, endpoint);
}
static const float UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE = 1 / (4 * PI);
/// Slots to reserve for an addressed default incident proposal, regardless of which kind is selected.
static const uint SCENE_INCIDENT_LIGHT_DIMENSION_COUNT = 3;
static const uint INCIDENT_LIGHT_SECOND_DIMENSION_OFFSET = 1;
static const uint INCIDENT_LIGHT_LAST_DIMENSION_OFFSET = SCENE_INCIDENT_LIGHT_DIMENSION_COUNT - 1;

/// The mesh emitter `emitter`'s area proposal at the point `barycentric` of its triangle `triangle`, seen from
/// positionWorld. No sample at a zero distance or a grazing direction.
static IncidentLightSample
EvaluateEmitterTriangleIncidentLight(float4 emitter, uint triangle, float2 barycentric, float3 positionWorld)
{
    IncidentLightSample result = (IncidentLightSample)0;
    result.Measure = IncidentLightMeasure::SolidAngle;
    result.ConditionalProbability = 1;
    result.Barycentric = barycentric;
    result.TriangleIndex = triangle;
    result.PositionWorld = PositionWorld(triangle, result.Barycentric);
    float3 offsetWorld = result.PositionWorld - positionWorld;
    result.DistanceWorld = length(offsetWorld);
    if (result.DistanceWorld <= 0)
        return result;
    result.DirectionWorld = offsetWorld / result.DistanceWorld;
    float3 normalWorld = SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 8).xyz;
    float cosine = abs(dot(normalWorld, -result.DirectionWorld));
    if (cosine <= 0)
        return result;
    result.ConditionalProbability = ComputeMeshIncidentPdfSolidAngle(dot(offsetWorld, offsetWorld), emitter.z, cosine);
    result.IncidentCoefficient =
        Surface(triangle, 4).xyz * Texture(triangle, TexcoordUv(triangle, result.Barycentric), 2).xyz;
    if (asuint(Surface(triangle, 5).w) == 0 && dot(normalWorld, -result.DirectionWorld) <= 0)
        result.IncidentCoefficient = 0;
    result.HasFiniteEndpoint = true;
    result.HasSample = true;
    return result;
}
static IncidentLightSample
SampleIncidentLightAtCoordinates(SceneContext scene, LightInfo light, float3 positionWorld, float3 shapeSample)
{
    IncidentLightSample result = (IncidentLightSample)0;
    result.TriangleIndex = SCENE_INVALID_INDEX;
    result.Measure = IncidentLightMeasure::SolidAngle;
    result.ConditionalProbability = 1;
    if (light.Kind == SceneLightKind::Mesh)
    {
        float4 emitter = GetEmitter(scene, light.EmitterIndex);
        float targetArea = shapeSample.x * emitter.z;
        uint triangle = SCENE_INVALID_INDEX;
        for (uint i = 0; i < uint(emitter.y); ++i)
        {
            triangle = asuint(SceneValue(Offsets.z + uint(emitter.x) + i).x);
            targetArea -= SceneValue(triangle * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS + 1).w;
            if (targetArea <= 0)
                break;
        }
        if (triangle == SCENE_INVALID_INDEX)
            return result;
        float root = sqrt(shapeSample.y);
        return EvaluateEmitterTriangleIncidentLight(emitter,
                                                    triangle,
                                                    float2(root * (1 - shapeSample.z), root * shapeSample.z),
                                                    positionWorld);
    }
    else if (light.Kind == SceneLightKind::Environment)
    {
        float cosine = 1 - 2 * shapeSample.y;
        float radius = sqrt(max(0, 1 - cosine * cosine));
        float longitude = 2 * PI * shapeSample.z;
        // Native trigonometric approximations need not preserve unit length; scene queries require that contract.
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
            if (distanceSquared <= 0)
                return result;
            result.DistanceWorld = sqrt(distanceSquared);
            result.DirectionWorld = offsetWorld / result.DistanceWorld;
            result.HasFiniteEndpoint = true;
            float ratio = result.DistanceWorld / light.RangeWorld;
            float window = max(1 - ratio * ratio * ratio * ratio, 0);
            result.IncidentCoefficient *= window * window / max(distanceSquared, 0.0001);
            if (light.Kind == SceneLightKind::Spot)
            {
                float cone = saturate((dot(-result.DirectionWorld, light.DirectionWorld) - light.OuterCos) /
                                      (light.InnerCos - light.OuterCos));
                result.IncidentCoefficient *= cone * cone;
            }
        }
    }
    result.HasSample = true;
    return result;
}
/// Legacy explicit-coordinate proposal with the default uniform selection PMF.
LightSample SampleIncidentLight(SceneContext scene, SelectedLight selected, SurfaceHit receiver, float3 shapeSample)
{
    LightSample result = (LightSample)0;
    result.TriangleIndex = SCENE_INVALID_INDEX;
    if (selected.HasSample == false || selected.LightIndex >= GetLightCount(scene) || any(shapeSample < 0) ||
        any(shapeSample >= 1) || any(isfinite(shapeSample) == false))
        return result;
    IncidentLightSample incident = SampleIncidentLightAtCoordinates(scene,
                                                                    GetLightInfo(scene, selected.LightIndex),
                                                                    receiver.PositionWorld,
                                                                    shapeSample);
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
/// Corners of the scene's axis-aligned bounds that bound an infinite light's shadow range.
static const uint SCENE_BOUNDS_CORNER_COUNT = 8;
/// Relative margin, unitless, past the farthest bounds corner of an infinite light's shadow range; one more metre
/// follows it.
static const float SCENE_SHADOW_RANGE_MARGIN = 1.000001;
/// The shadow segment from originWorld to a sampled light: toward a finite endpoint, offset against the sample's
/// direction when a triangle carries it and shortened by one ulp; or, for an infinite light, along its direction past
/// the scene bounds. Its interval starts at zero. The caller validates it with IsSceneRayValid.
Ray MakeSceneShadowRay(in float3 originWorld, in IncidentLightSample light)
{
    Ray shadow;
    shadow.OriginWorld = originWorld;
    shadow.MinDistanceWorld = 0;
    shadow.DirectionWorld = light.DirectionWorld;
    shadow.MaxDistanceWorld = 0;
    if (light.HasFiniteEndpoint == true)
    {
        float3 endpointWorld = light.PositionWorld;
        if (light.TriangleIndex != SCENE_INVALID_INDEX)
        {
            // Offset against the sample's direction, toward the position it was sampled from. Offsetting
            // toward the already offset origin moves both points to the same side when the endpoint lies
            // on the origin's own surface, which leaves no unit shadow direction (an InvalidRay failure).
            endpointWorld = OffsetPositionWorld(endpointWorld, light.TriangleIndex, -light.DirectionWorld);
        }
        float3 offsetWorld = endpointWorld - shadow.OriginWorld;
        shadow.DirectionWorld = NormalizeOrZero(offsetWorld);
        shadow.MaxDistanceWorld = length(offsetWorld);
        if (shadow.MaxDistanceWorld > 0)
            shadow.MaxDistanceWorld = asfloat(asuint(shadow.MaxDistanceWorld) - 1);
    }
    else
    {
        for (uint corner = 0; corner < SCENE_BOUNDS_CORNER_COUNT; ++corner)
        {
            float3 cornerWorld = float3((corner & 1) != 0 ? BoundsMaximumWorld.x : BoundsMinimumWorld.x,
                                        (corner & 2) != 0 ? BoundsMaximumWorld.y : BoundsMinimumWorld.y,
                                        (corner & 4) != 0 ? BoundsMaximumWorld.z : BoundsMinimumWorld.z);
            shadow.MaxDistanceWorld = max(shadow.MaxDistanceWorld, length(cornerWorld - shadow.OriginWorld));
        }
        shadow.MaxDistanceWorld = shadow.MaxDistanceWorld * SCENE_SHADOW_RANGE_MARGIN + 1;
    }
    return shadow;
}
// Whether a visibility query may run: no earlier failure, a triangle-only view, a sample to aim at and budget for one
// more query, in that order. Latches the first reason that it may not.
static bool TryAdmitVisibilityQuery(SceneContext scene, inout RayQueryContext queries, bool hasSample)
{
    if (queries.HasFailed == true)
        return false;
    if (IsSceneViewTriangleOnly(scene) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return false;
    }
    if (hasSample == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
        return false;
    }
    if (queries.VisibilityQueries >= queries.MaximumVisibilityQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET);
        return false;
    }
    return true;
}
/// Trace visibility from the supplied world-space ray origin in metres to an incident light sample.
/// The ray starts at originWorld. For a finite light, aim at the sampled endpoint and offset a mesh
/// endpoint against the sample's direction, toward the position it was sampled from. For an infinite
/// light, use the sampled direction and the scene's shadow range. Uses the invocation's visibility query
/// budget. Returns Miss for a clear connection, Surface for an occluder, or Failure with queries.HasFailed latched.
/// Skip up to two packed triangle indices from GetTriangle. Use SCENE_INVALID_INDEX for an unused slot.
SceneQuery TestVisibilityExcludingTriangles(in SceneContext scene,
                                            inout RayQueryContext queries,
                                            in float3 originWorld,
                                            in IncidentLightSample light,
                                            in uint2 excludedTriangles)
{
    if (TryAdmitVisibilityQuery(scene, queries, light.HasSample) == false)
        return SceneQuery::Failure;
    if (AreSceneTriangleExclusionsValid(excludedTriangles) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    queries.VisibilityQueries += 1;
    Ray shadow = MakeSceneShadowRay(originWorld, light);
    if (IsSceneRayValid(shadow) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_RAY);
        return SceneQuery::Failure;
    }
    Hit hit = Trace(shadow.OriginWorld, shadow.DirectionWorld, 0, shadow.MaxDistanceWorld, true, excludedTriangles);
    if (hit.Triangle == LUDUS_GPU_PREVIEW_FAILED_TRIANGLE)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    return hit.Triangle == SCENE_INVALID_INDEX ? SceneQuery::Miss : SceneQuery::Surface;
}
/// Trace visibility from an explicit origin to an incident light sample.
SceneQuery
TestVisibility(SceneContext scene, inout RayQueryContext queries, float3 originWorld, IncidentLightSample light)
{
    return TestVisibilityExcludingTriangles(scene, queries, originWorld, light, uint2(SCENE_INVALID_INDEX));
}
/// Trace visibility from a surface hit, offsetting the ray origin using the hit's triangle.
SceneQuery
TestVisibility(SceneContext scene, inout RayQueryContext queries, SurfaceHit receiver, IncidentLightSample light)
{
    return TestVisibility(scene, queries, SpawnSurfaceRay(receiver, light.DirectionWorld, 0).OriginWorld, light);
}
// The fields of a legacy light sample that a visibility query reads, as an incident sample.
static IncidentLightSample MakeVisibilityLightSample(LightSample light)
{
    IncidentLightSample incident = (IncidentLightSample)0;
    incident.TriangleIndex = light.TriangleIndex;
    incident.DirectionWorld = light.DirectionWorld;
    incident.PositionWorld = light.PositionWorld;
    incident.HasFiniteEndpoint = light.HasFiniteEndpoint;
    incident.HasSample = light.HasSample;
    return incident;
}
/// Trace visibility from a world-space ray origin in metres to a legacy explicit-coordinate light sample.
/// Uses the same endpoint handling, query budget and result codes as the incident sample overload.
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext queries, float3 originWorld, LightSample light)
{
    return TestVisibility(scene, queries, originWorld, MakeVisibilityLightSample(light));
}
/// Trace visibility to a legacy explicit-coordinate sample, offsetting the origin using the hit's triangle.
SceneQuery TestVisibility(SceneContext scene, inout RayQueryContext queries, SurfaceHit receiver, LightSample light)
{
    return TestVisibility(scene, queries, SpawnSurfaceRay(receiver, light.DirectionWorld, 0).OriginWorld, light);
}
/// A world-space segment whose visibility from a receiver is queried, usually a chord of an emitter
/// triangle. TriangleIndex is the packed index of the triangle that carries the segment, which is
/// excluded from the occluders, or SCENE_INVALID_INDEX for a segment that no scene triangle carries.
struct LineSegment
{
    float3 StartWorld;
    float3 EndWorld;
    uint TriangleIndex;
};
/// Visible parts of a LineSegment. Intervals[0, IntervalCount) are sorted, disjoint and nonempty
/// [start, end) segment parameters in [0, 1], from StartWorld (0) to EndWorld (1); later entries are
/// zero. VisibleLengthWorld is their total length in metres. HasMaskedOccluders reports an
/// alpha-tested triangle across the path: such triangles are never clipped, so a point drawn from
/// these intervals must be confirmed with TestVisibility. It is always false in an opaque scene.
struct LineVisibility
{
    float2 Intervals[SCENE_LINE_INTERVAL_CAPACITY];
    uint IntervalCount;
    float VisibleLengthWorld;
    bool HasMaskedOccluders;
};
/// Zero a LineVisibility field by field, as FindVisibleLineIntervals does with its output.
/// Prefer it to assigning (LineVisibility)0: on Metal (Apple M5, macOS 26.6) that whole-struct zero
/// assignment followed by indexed interval stores lost the stores in large merged kernels.
void ClearLineVisibility(out LineVisibility outVisibility)
{
    for (uint i = 0; i < SCENE_LINE_INTERVAL_CAPACITY; ++i)
        outVisibility.Intervals[i] = float2(0, 0);
    outVisibility.IntervalCount = 0;
    outVisibility.VisibleLengthWorld = 0;
    outVisibility.HasMaskedOccluders = false;
}
#include "ray_line_visibility.slang"
/// Find which parts of a segment the receiver sees past opaque scene triangles, consuming one line
/// query. The apex is the receiver offset as SpawnSurfaceRay offsets it toward the segment midpoint,
/// and the endpoints are offset toward the receiver on segment.TriangleIndex as TestVisibility offsets
/// a light endpoint. The receiver and carrying triangles are excluded; coplanar occluders, occluders
/// behind the receiver and occluders beyond the segment do not occlude. Occluded intervals within
/// SCENE_LINE_INTERVAL_MERGE_TOLERANCE merge, and shorter visible intervals are dropped. Every pass
/// walks the packed BVH in software, whatever its traversal strategy, or scans every packed triangle
/// when scene_interface.line_traversal is "TriangleLoop"; both give the same intervals. The query
/// draws no random dimensions. HasMaskedOccluders is false when no length is visible.
/// Returns SceneQuery::Miss when no opaque occluder removes any length, SceneQuery::Surface when one
/// does (a fully occluded segment has zero intervals), and SceneQuery::Failure for an exhausted line
/// budget, an earlier failure, an invalid receiver or segment triangle, nonfinite positions, a segment
/// shorter than SCENE_UNIT_TOLERANCE, a receiver in the segment's line, a nonfinite interval, more
/// than SCENE_LINE_INTERVAL_CAPACITY - 1 running occluded intervals or an exhausted BVH stack.
/// Failure latches queries.HasFailed and zeroes outVisibility.
SceneQuery FindVisibleLineIntervals(SceneContext scene,
                                    inout RayQueryContext queries,
                                    SurfaceHit receiver,
                                    LineSegment segment,
                                    out LineVisibility outVisibility)
{
    ClearLineVisibility(outVisibility);
    if (queries.HasFailed == true)
        return SceneQuery::Failure;
    if (scene.Version != SCENE_INTERFACE_VERSION || IsSceneViewTriangleOnly(scene) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INTERFACE_VERSION);
        return SceneQuery::Failure;
    }
    if (queries.LineQueries >= queries.MaximumLineQueries)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_LINE_BUDGET);
        return SceneQuery::Failure;
    }
    if (receiver.IsValid == false ||
        (segment.TriangleIndex != SCENE_INVALID_INDEX && segment.TriangleIndex >= Counts.x))
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    queries.LineQueries += 1;
    float3 segmentWorld = segment.EndWorld - segment.StartWorld;
    float segmentLengthWorld = length(segmentWorld);
    if (all(isfinite(receiver.PositionWorld)) == false || all(isfinite(segment.StartWorld)) == false ||
        all(isfinite(segment.EndWorld)) == false || isfinite(segmentLengthWorld) == false ||
        segmentLengthWorld < SCENE_UNIT_TOLERANCE)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    float3 middleWorld = (segment.StartWorld + segment.EndWorld) * 0.5;
    float3 apexWorld = SpawnSurfaceRay(receiver, NormalizeOrZero(middleWorld - receiver.PositionWorld), 0).OriginWorld;
    float3 startWorld = segment.StartWorld;
    float3 endWorld = segment.EndWorld;
    if (segment.TriangleIndex != SCENE_INVALID_INDEX)
    {
        startWorld = OffsetPositionWorld(startWorld,
                                         segment.TriangleIndex,
                                         NormalizeOrZero(receiver.PositionWorld - segment.StartWorld));
        endWorld = OffsetPositionWorld(endWorld,
                                       segment.TriangleIndex,
                                       NormalizeOrZero(receiver.PositionWorld - segment.EndWorld));
    }
    // A receiver in the segment's line spans no shadow triangle; the sine of the apex angle is tested
    // against the triangle loop's parallel tolerance.
    float3 edgeAWorld = startWorld - apexWorld;
    float3 edgeBWorld = endWorld - apexWorld;
    float normalLength = length(cross(edgeAWorld, edgeBWorld));
    if (isfinite(normalLength) == false ||
        normalLength <= TRIANGLE_PARALLEL_COSINE_TOLERANCE * length(edgeAWorld) * length(edgeBWorld))
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return SceneQuery::Failure;
    }
    uint receiverTriangle = receiver.TriangleIndex < Counts.x ? receiver.TriangleIndex : SCENE_INVALID_INDEX;
    bool isOccluded;
    if (TraceLineVisibility(apexWorld,
                            startWorld,
                            endWorld,
                            receiverTriangle,
                            segment.TriangleIndex,
                            outVisibility,
                            isOccluded) == false)
    {
        ClearLineVisibility(outVisibility);
        // The traversal's interval set or stack could not hold the segment's occluders.
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_TRAVERSAL);
        return SceneQuery::Failure;
    }
    float visibleParameter = 0;
    for (uint i = 0; i < outVisibility.IntervalCount; ++i)
        visibleParameter += outVisibility.Intervals[i].y - outVisibility.Intervals[i].x;
    // Parameters address the caller's unoffset segment, so its length scales them.
    outVisibility.VisibleLengthWorld = visibleParameter * segmentLengthWorld;
    return isOccluded == true ? SceneQuery::Surface : SceneQuery::Miss;
}
// Raw geometry access for authors implementing a different light proposal.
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
    TriangleData result = (TriangleData)0;
    result.IsValid = scene.Version == SCENE_INTERFACE_VERSION && triangleIndex < Counts.x;
    if (result.IsValid == false)
        return result;
    result.TriangleIndex = triangleIndex;
    uint base = triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    result.Position0World = SceneValue(base).xyz;
    result.Position1World = SceneValue(base + 1).xyz;
    result.Position2World = SceneValue(base + 2).xyz;
    result.GeometricNormalWorld = SceneValue(base + 8).xyz;
    result.AreaWorld = SceneValue(base + 1).w;
    result.Texcoord0Uv = SceneValue(base + 6).xy;
    result.Texcoord1Uv = SceneValue(base + 6).zw;
    result.Texcoord2Uv = SceneValue(base + 7).xy;
    result.MaterialIndex = asuint(SceneValue(base).w);
    result.Primitive = asuint(SceneValue(base + 2).w);
    return result;
}
/// Logical immutable geometry hierarchy node. Root is index zero; nodes are depth-first preorder, with the complete
/// Left subtree before Right. Leaf ranges address GetGeometryHierarchyTriangle, not triangle or native-opacity order
/// directly. Invalid indices return IsValid=false with zero fields. Borrowed values last for scene.Generation.
struct GeometryHierarchyNode
{
    float3 MinimumWorld; ///< Bounds in world units, including every descendant primitive.
    float3 MaximumWorld;
    uint Left;          ///< First child for inner nodes (TriangleCount == 0).
    uint Right;         ///< Second child for inner nodes.
    uint FirstTriangle; ///< First leaf-order slot for leaves.
    uint TriangleCount; ///< Positive for leaves, zero for inner nodes.
    bool IsValid;
};
/// Number of immutable hierarchy nodes; zero for empty/invalid scenes. Requires scene geometry.
uint GetGeometryHierarchyNodeCount(SceneContext scene)
{
    return HasSceneData(scene, SCENE_DATA_GEOMETRY) == true ? Counts.y : 0;
}
/// Read a logical BVH node without issuing a ray query. Child ordering is independent of native opacity sorting.
GeometryHierarchyNode GetGeometryHierarchyNode(SceneContext scene, uint nodeIndex)
{
    GeometryHierarchyNode result = (GeometryHierarchyNode)0;
    if (nodeIndex >= GetGeometryHierarchyNodeCount(scene))
        return result;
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
/// Resolve one leaf-order slot to a scene triangle index; invalid slots return SCENE_INVALID_INDEX.
uint GetGeometryHierarchyTriangle(SceneContext scene, uint slot)
{
    return HasSceneData(scene, SCENE_DATA_GEOMETRY) == true && slot < Counts.x ? GetBvhLeafTriangle(slot)
                                                                               : SCENE_INVALID_INDEX;
}
TriangleData GetEmitterTriangle(SceneContext scene, uint emitterIndex, uint primitiveInEmitter)
{
    float4 emitter = GetEmitter(scene, emitterIndex);
    if (emitterIndex >= GetEmitterCount(scene) || primitiveInEmitter >= uint(emitter.y))
        return (TriangleData)0;
    uint triangle = asuint(SceneValue(Offsets.z + uint(emitter.x) + primitiveInEmitter).x);
    return GetTriangle(scene, triangle);
}
/// Uniform environment density per steradian, excluding the source PMF. Zero when the source is absent.
float EvaluateIncidentEnvironmentPdfSolidAngle(SceneContext scene)
{
    return GetEnvironmentLightIndex(scene) != SCENE_INVALID_INDEX ? UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE : 0;
}
/// Joint environment density for the legacy uniform source selection and sphere proposal.
float EvaluateEnvironmentPdfSolidAngle(SceneContext scene, float3 directionWorld)
{
    return EvaluateLightSelectionPmf(scene, GetEnvironmentLightIndex(scene)) * UNIFORM_ENVIRONMENT_PDF_SOLID_ANGLE;
}
/// Evaluate selection mass for a catalog index under the requested policy.
float EvaluateLightSelectionPmf(SceneContext scene, uint lightIndex, LightSelectionPolicy policy)
{
    if (policy == LightSelectionPolicy::MeshPower)
        return EvaluateMeshPowerLightSelectionPmf(scene, lightIndex);
    if (policy == LightSelectionPolicy::NonMesh)
    {
        const uint count = GetLightCount(scene);
        const uint meshCount = GetEmitterCount(scene);
        if (lightIndex >= count || (lightIndex >= Counts.w && lightIndex < Counts.w + meshCount))
            return 0;
        return 1.0 / float(count - meshCount);
    }
    return EvaluateLightSelectionPmf(scene, lightIndex);
}
/// Evaluate the emitted light reached by a closest query and the matching default light proposal.
/// A miss evaluates background emission. A failed query produces zero. Delta lights have no continuous density.
RayLightEvaluation EvaluateLightAlongRay(SceneContext scene,
                                         float3 receiverPositionWorld,
                                         float3 directionWorld,
                                         SceneQuery status,
                                         SurfaceHit endpoint,
                                         LightSelectionPolicy policy)
{
    RayLightEvaluation result = (RayLightEvaluation)0;
    if (status == SceneQuery::Surface)
    {
        result.Radiance = EvaluateEmission(scene, endpoint, -directionWorld);
        result.SelectionPmf = EvaluateLightSelectionPmf(scene, GetSurfaceLightIndex(scene, endpoint), policy);
        result.ConditionalPdfSolidAngle = EvaluateIncidentLightPdfSolidAngle(scene, receiverPositionWorld, endpoint);
    }
    else if (status == SceneQuery::Miss)
    {
        result.Radiance = EvaluateEnvironment(scene, directionWorld);
        result.SelectionPmf = EvaluateLightSelectionPmf(scene, GetEnvironmentLightIndex(scene), policy);
        result.ConditionalPdfSolidAngle = EvaluateIncidentEnvironmentPdfSolidAngle(scene);
    }
    return result;
}
/// Draw a uniform pseudorandom float in [0,1) for an explicit pixel sample dimension.
/// The draw uses the launch seed, linear pixel index and progressive sample index.
/// The automatic invocation stream is unaffected.
/// @pre dimension is no greater than FoundationMath's RANDOM_MAX_DIMENSION.
float SampleUniformFloat01(RayLaunch launch, uint dimension)
{
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    return SampleRandomFloat01(launch.Seed, PixelRandomAddress(pixel, launch.SampleIndex, dimension));
}
static IncidentLightSample SampleIncidentLightAtAddress(SceneContext scene,
                                                        uint lightIndex,
                                                        float3 positionWorld,
                                                        uint2 seed,
                                                        RandomAddress firstAddress,
                                                        inout RayQueryContext inoutQueries)
{
    IncidentLightSample empty = (IncidentLightSample)0;
    empty.TriangleIndex = SCENE_INVALID_INDEX;
    if (inoutQueries.HasFailed == true)
        return empty;
    LightInfo light = GetLightInfo(scene, lightIndex);
    if (light.IsValid == false)
        return empty;
    float3 shapeSample = float3(0);
    if (light.Kind == SceneLightKind::Mesh || light.Kind == SceneLightKind::Environment)
    {
        if (firstAddress.Dimension > RANDOM_MAX_DIMENSION - INCIDENT_LIGHT_LAST_DIMENSION_OFFSET)
        {
            FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED);
            return empty;
        }
        RandomAddress address = firstAddress;
        if (light.Kind == SceneLightKind::Mesh)
            shapeSample.x = SampleRandomFloat01(seed, address);
        address.Dimension = firstAddress.Dimension + INCIDENT_LIGHT_SECOND_DIMENSION_OFFSET;
        shapeSample.y = SampleRandomFloat01(seed, address);
        address.Dimension = firstAddress.Dimension + INCIDENT_LIGHT_LAST_DIMENSION_OFFSET;
        shapeSample.z = SampleRandomFloat01(seed, address);
    }
    return SampleIncidentLightAtCoordinates(scene, light, positionWorld, shapeSample);
}
/// Sample one catalog source using the kind's addressed incident proposal, without advancing the automatic stream.
/// Mesh reads three dimensions starting at the address, environment reads only the last two, and analytic sources
/// read no dimensions. An out-of-range source returns no sample. Exhausting a needed address fails the invocation.
IncidentLightSample SampleIncidentLight(SceneContext scene,
                                        uint lightIndex,
                                        SurfaceHit receiver,
                                        uint2 seed,
                                        RandomAddress firstAddress,
                                        inout RayQueryContext inoutQueries)
{
    return SampleIncidentLightAtAddress(scene, lightIndex, receiver.PositionWorld, seed, firstAddress, inoutQueries);
}
/// Sample one source using the launch's pixel/sample address and the first reserved incident dimension.
IncidentLightSample SampleIncidentLight(SceneContext scene,
                                        uint lightIndex,
                                        SurfaceHit receiver,
                                        RayLaunch launch,
                                        uint firstDimension,
                                        inout RayQueryContext inoutQueries)
{
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    return SampleIncidentLight(scene,
                               lightIndex,
                               receiver,
                               launch.Seed,
                               PixelRandomAddress(pixel, launch.SampleIndex, firstDimension),
                               inoutQueries);
}
/// The incident proposal that SampleIncidentLight returns for mesh light lightIndex when its shape draws land on the
/// point `barycentric` (the weights of the second and third corners) of its triangle triangleIndex, seen from
/// positionWorld in world metres: the direction, endpoint, emission and the area proposal's density per steradian,
/// excluding the source PMF. An integrator that redraws the point within the triangle, such as wave-aware light
/// sampling (wave_sampling.slang), multiplies ConditionalProbability by the redrawn point's density relative to the
/// area-uniform one. No sample for a light that is not a mesh light, at a zero distance or a grazing direction.
/// @pre triangleIndex is one of the light's triangles, as SampleIncidentLight's TriangleIndex is.
IncidentLightSample EvaluateMeshIncidentLight(SceneContext scene,
                                              uint lightIndex,
                                              uint triangleIndex,
                                              float2 barycentric,
                                              float3 positionWorld)
{
    IncidentLightSample empty = (IncidentLightSample)0;
    empty.TriangleIndex = SCENE_INVALID_INDEX;
    LightInfo light = GetLightInfo(scene, lightIndex);
    if (light.IsValid == false || light.Kind != SceneLightKind::Mesh || triangleIndex == SCENE_INVALID_INDEX)
        return empty;
    return EvaluateEmitterTriangleIncidentLight(GetEmitter(scene, light.EmitterIndex),
                                                triangleIndex,
                                                barycentric,
                                                positionWorld);
}
static SceneLightSample SampleLightAtAddresses(SceneContext scene,
                                               float3 positionWorld,
                                               uint2 seed,
                                               RandomAddress selectionAddress,
                                               RandomAddress incidentAddress,
                                               LightSelectionPolicy policy,
                                               inout RayQueryContext inoutQueries)
{
    SceneLightSample result = (SceneLightSample)0;
    if (inoutQueries.HasFailed == true)
        return result;
    if (policy == LightSelectionPolicy::MeshPower)
        result.Selection = SelectLightByMeshPowerAtAddress(scene, seed, selectionAddress);
    else if (policy == LightSelectionPolicy::NonMesh)
    {
        const uint meshCount = GetEmitterCount(scene);
        const uint count = GetLightCount(scene) - meshCount;
        if (count == 0)
            return result;
        uint ordinal;
        if (TrySampleRandomBounded(seed, selectionAddress, count, ordinal) == false)
            return result;
        result.Selection.LightIndex = ordinal < Counts.w ? ordinal : ordinal + meshCount;
        result.Selection.SelectionPmf = 1.0 / float(count);
        result.Selection.HasSample = true;
    }
    else
        result.Selection = SelectLightAtAddress(scene, seed, selectionAddress);
    if (result.Selection.HasSample == true)
        result.Incident = SampleIncidentLightAtAddress(scene,
                                                       result.Selection.LightIndex,
                                                       positionWorld,
                                                       seed,
                                                       incidentAddress,
                                                       inoutQueries);
    return result;
}
/// Select and sample one scene light at a finite position in world metres. No scene hit is required.
/// Use independent addresses for source selection and the conditional incident proposal. Reserve
/// SCENE_INCIDENT_LIGHT_DIMENSION_COUNT dimensions starting at incidentDimension.
/// Returns selection and incident probabilities separately. Check Incident.HasSample before use.
/// An exhausted incident address latches failure when the selected proposal needs it.
/// Leaves the invocation random stream and ray query budgets untouched.
SceneLightSample SampleLight(SceneContext scene,
                             float3 positionWorld,
                             RayLaunch launch,
                             uint selectionDimension,
                             uint incidentDimension,
                             LightSelectionPolicy policy,
                             inout RayQueryContext inoutQueries)
{
    const uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    return SampleLightAtAddresses(scene,
                                  positionWorld,
                                  launch.Seed,
                                  PixelRandomAddress(pixel, launch.SampleIndex, selectionDimension),
                                  PixelRandomAddress(pixel, launch.SampleIndex, incidentDimension),
                                  policy,
                                  inoutQueries);
}
/// Select and sample one scene light at shadingHit.PositionWorld, with the same addressed sampling
/// and query-state contract as the world-position overload.
SceneLightSample SampleLight(SceneContext scene,
                             SurfaceHit shadingHit,
                             RayLaunch launch,
                             uint selectionDimension,
                             uint incidentDimension,
                             LightSelectionPolicy policy,
                             inout RayQueryContext inoutQueries)
{
    return SampleLight(scene,
                       shadingHit.PositionWorld,
                       launch,
                       selectionDimension,
                       incidentDimension,
                       policy,
                       inoutQueries);
}
/// Select and sample a light at a finite position in world metres using the invocation random stream.
/// With eligible lights, reserves one selection slot and SCENE_INCIDENT_LIGHT_DIMENSION_COUNT incident slots.
/// An empty eligible light set consumes no slots. Exhaustion or bounded-mapping failure latches HasFailed.
/// Check Incident.HasSample before use. Leaves ray query budgets untouched.
SceneLightSample
SampleLight(SceneContext scene, float3 positionWorld, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
    SceneLightSample empty = (SceneLightSample)0;
    if (inoutQueries.HasFailed == true)
        return empty;
    const uint lightCount = GetLightCount(scene);
    if (lightCount == 0 || (policy == LightSelectionPolicy::NonMesh && lightCount == GetEmitterCount(scene)))
        return empty;

    const uint selectionDimension = inoutQueries.NextRandomDimension;
    if (selectionDimension > RANDOM_MAX_DIMENSION - SCENE_INCIDENT_LIGHT_DIMENSION_COUNT)
    {
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED);
        return empty;
    }
    inoutQueries.NextRandomDimension += 1 + SCENE_INCIDENT_LIGHT_DIMENSION_COUNT;
    RandomAddress selectionAddress =
        PixelRandomAddress(inoutQueries.RandomPixel, inoutQueries.RandomSampleIndex, selectionDimension);
    RandomAddress incidentAddress = selectionAddress;
    incidentAddress.Dimension += 1;
    SceneLightSample result = SampleLightAtAddresses(scene,
                                                     positionWorld,
                                                     inoutQueries.RandomSeed,
                                                     selectionAddress,
                                                     incidentAddress,
                                                     policy,
                                                     inoutQueries);
    if (result.Selection.HasSample == false)
        FailSceneQuery(inoutQueries, LUDUS_SCENE_FAILURE_LIGHT_SAMPLE);
    return result;
}
/// Select and sample a light at shadingHit.PositionWorld using the invocation random stream.
/// Has the same draw, failure, and probability contract as the world-position overload.
SceneLightSample
SampleLight(SceneContext scene, SurfaceHit shadingHit, LightSelectionPolicy policy, inout RayQueryContext inoutQueries)
{
    return SampleLight(scene, shadingHit.PositionWorld, policy, inoutQueries);
}
/// Draw a uniform pseudorandom float in [0,1) from the current invocation dimension, then advance the stream.
/// Available in ray generation, closest-hit and miss with no ScenePayload fields.
/// Forward the same queries through callbacks; do not reset or copy its state.
/// Exhaustion latches HasFailed and returns zero, preventing sample publication.
/// A previously failed context returns zero and leaves the dimension and failure reason in place.
float SampleUniformFloat01(inout RayQueryContext queries)
{
    uint dimension;
    if (TryAdvanceSceneRandomDimension(queries, dimension) == false)
        return 0;
    return SampleRandomFloat01(queries.RandomSeed,
                               PixelRandomAddress(queries.RandomPixel, queries.RandomSampleIndex, dimension));
}
/// Draw an unbiased uint in [minimumInclusive, maximumExclusive), consuming one stream dimension.
/// Uses FoundationMath's bounded integer mapper, without float conversion or modulo bias.
/// Empty/reversed ranges latch HasFailed without consuming a dimension and return zero.
/// Stream or bounded-mapping exhaustion also latches HasFailed and returns zero.
/// Zero on failure is not a valid sample; the renderer rejects the invocation's result.
uint SampleUniformUInt(inout RayQueryContext queries, uint minimumInclusive, uint maximumExclusive)
{
    if (minimumInclusive >= maximumExclusive)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
        return 0;
    }
    uint dimension;
    if (TryAdvanceSceneRandomDimension(queries, dimension) == false)
        return 0;
    uint offset;
    if (TrySampleRandomBounded(queries.RandomSeed,
                               PixelRandomAddress(queries.RandomPixel, queries.RandomSampleIndex, dimension),
                               maximumExclusive - minimumInclusive,
                               offset) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED);
        return 0;
    }
    return minimumInclusive + offset;
}
/// Draw a zero-based index with probability proportional to its finite, nonnegative weight.
/// Weights can be normalized or unnormalized. Zero weights have no interval.
/// The helper draws once from the invocation stream, then validates the weights.
/// Invalid weights or a zero total latch an invalid-argument failure. Any failure
/// returns SCENE_INVALID_INDEX. Stream exhaustion preserves the random failure reason.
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
/// True for dielectric (glass) materials, solid or thin. Both can scatter on either side
/// of their surface. SampleStandardBsdfTransport returns IsSpecular samples for them and ComputeStandardBsdfCosine
/// returns zero, so no light sample reaches them; EvaluateStandardBsdf and the direction-only SampleStandardBsdf keep
/// the record's legacy opaque fields for graphs without transmission.
bool IsDielectricMaterial(MaterialSample material)
{
    return IsDielectricModel(material.Model);
}
/// The one-dimensional specular chain must stop before a rough boundary needs two more random dimensions.
bool IsSpecularMaterial(MaterialSample material)
{
    return IsDielectricMaterial(material) == true && material.AlphaU < LUDUS_SMOOTH_INTERFACE_ALPHA;
}
/// Shading normal on the viewer's side. Without a hit, the shading normal also decides whether the viewer is inside
/// a solid dielectric; FollowSpecularChain decides it from the geometric back face, as the reference tracers do.
float3 OrientDielectricNormal(MaterialSample material, float3 viewDirectionWorld)
{
    return dot(material.ShadingNormalWorld, viewDirectionWorld) < 0 ? -material.ShadingNormalWorld
                                                                    : material.ShadingNormalWorld;
}
/// Directional cosine factor of a light direction: the clamped cosine on the shading normal's side, or zero for
/// glass, whose delta lobes no sampled light reaches.
float ComputeStandardBsdfCosine(MaterialSample material, float3 viewDirectionWorld, float3 directionWorld)
{
    if (IsDielectricMaterial(material) == true)
        return 0;
    return max(0, dot(material.ShadingNormalWorld, directionWorld));
}
bool HasStandardDirectionalGgx(MaterialSample material)
{
    return material.Model == MaterialModel::AnisotropicMetal ||
           (material.Model == MaterialModel::Conductor && material.AlphaU != material.AlphaV);
}

float GetStandardGgxRotation(MaterialSample material)
{
    return material.Model == MaterialModel::AnisotropicMetal ? material.CoatingThickness * (2 * PI) : 0;
}

void EvaluateStandardDirectionalGgx(MaterialSample material,
                                    float3 viewWorld,
                                    float3 lightWorld,
                                    out float3 outValue,
                                    out float outPdf)
{
    outValue = 0;
    outPdf = 0;
    float3 normalWorld = material.ShadingNormalWorld;
    if (dot(normalWorld, viewWorld) <= 0 || dot(normalWorld, lightWorld) <= 0)
        return;
    float3 halfWorld = NormalizeOrZero(viewWorld + lightWorld);
    float viewHalfCosine = saturate(dot(viewWorld, halfWorld));
    float3 terms = ComputeDirectionalGgxWorld(float2(material.AlphaU, material.AlphaV),
                                              normalWorld,
                                              material.TangentWorld,
                                              GetStandardGgxRotation(material),
                                              viewWorld,
                                              lightWorld,
                                              halfWorld);
    float oneMinusCosine = 1 - viewHalfCosine;
    float cosineSquared = oneMinusCosine * oneMinusCosine;
    float3 fresnel =
        material.Model == MaterialModel::Conductor
            ? ComputeConductorFresnelRgb(viewHalfCosine, material.Eta, material.K)
            : material.BaseColor + (1 - material.BaseColor) * (cosineSquared * cosineSquared * oneMinusCosine);
    outValue = fresnel * (terms.x * terms.y);
    outPdf = terms.z;
}

float3 SampleStandardDirectionalGgx(MaterialSample material, float3 viewWorld, float2 samples)
{
    if (dot(material.ShadingNormalWorld, viewWorld) <= 0)
        return 0;
    float radius = sqrt(samples.x);
    float angle = 2 * PI * samples.y;
    return SampleDirectionalGgxReflection(float2(material.AlphaU, material.AlphaV),
                                          material.ShadingNormalWorld,
                                          material.TangentWorld,
                                          GetStandardGgxRotation(material),
                                          viewWorld,
                                          radius * float2(cos(angle), sin(angle)));
}
void EvaluateStandardBsdf(MaterialSample material,
                          float3 viewDirectionWorld,
                          float3 lightDirectionWorld,
                          out float3 outValue,
                          out float outPdf)
{
    if (HasStandardDirectionalGgx(material) == true)
    {
        EvaluateStandardDirectionalGgx(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
        return;
    }
    EvaluateScattering(material.BaseColor,
                       material.Metallic,
                       material.Roughness,
                       material.Model,
                       material.Eta,
                       material.K,
                       material.AlphaU,
                       material.ProgramOffset,
                       material.ShadingNormalWorld,
                       viewDirectionWorld,
                       lightDirectionWorld,
                       outValue,
                       outPdf);
}
float3 SampleStandardBsdf(MaterialSample material, float3 viewDirectionWorld, float3 samples)
{
    if (HasStandardDirectionalGgx(material) == true)
        return SampleStandardDirectionalGgx(material, viewDirectionWorld, samples.yz);
    if (material.Model == MaterialModel::Program)
    {
        MaterialProgramInputs inputs;
        inputs.BaseColor = material.BaseColor;
        inputs.Roughness = material.Roughness;
        inputs.Metallic = material.Metallic;
        return SampleMaterialProgramDirection(material.ProgramOffset,
                                              inputs,
                                              material.ShadingNormalWorld,
                                              viewDirectionWorld,
                                              samples);
    }
    if (material.Model == MaterialModel::ProjectBrdf)
        return SampleProjectBrdfDirection(material.Roughness,
                                          material.Eta,
                                          material.K,
                                          material.ShadingNormalWorld,
                                          viewDirectionWorld,
                                          samples);
    return SampleScatteringBsdf(material.ShadingNormalWorld,
                                viewDirectionWorld,
                                ComputeMaterialAlpha(material.Model, material.Roughness, material.AlphaU),
                                ComputeMaterialSpecularProbability(material.Model, material.Metallic),
                                samples);
}

/// True when the standard BSDF has a separable GGX specular reflection lobe: the MetallicRoughness and Conductor
/// models, and DiffuseConductorMix with a positive conductor weight. Hybrid effects that trace the specular and
/// diffuse lobes separately use EvaluateStandardSpecularLobe and SampleStandardSpecularLobe. Glass, coatings,
/// ProjectBrdf and Program materials have no such lobe here.
bool HasStandardSpecularLobe(MaterialSample material)
{
    if (material.Model == MaterialModel::MetallicRoughness || material.Model == MaterialModel::Conductor ||
        material.Model == MaterialModel::AnisotropicMetal)
        return true;
    return material.Model == MaterialModel::DiffuseConductorMix && material.Metallic > 0;
}
/// The GGX specular lobe of EvaluateStandardBsdf alone, and the solid-angle density of lightDirectionWorld under
/// SampleStandardSpecularLobe. outValue includes DiffuseConductorMix's conductor weight; the diffuse remainder of
/// EvaluateStandardBsdf is not included. Both outputs are zero below the shading hemisphere and for materials for
/// which HasStandardSpecularLobe is false. Requires unit directions.
void EvaluateStandardSpecularLobe(MaterialSample material,
                                  float3 viewDirectionWorld,
                                  float3 lightDirectionWorld,
                                  out float3 outValue,
                                  out float outPdf)
{
    outValue = 0;
    outPdf = 0;
    if (HasStandardSpecularLobe(material) == false)
        return;
    if (HasStandardDirectionalGgx(material) == true)
    {
        EvaluateStandardDirectionalGgx(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
        return;
    }
    EvaluateScatteringSpecularLobe(material.BaseColor,
                                   material.Metallic,
                                   material.Roughness,
                                   material.Model,
                                   material.Eta,
                                   material.K,
                                   material.AlphaU,
                                   material.ShadingNormalWorld,
                                   viewDirectionWorld,
                                   lightDirectionWorld,
                                   outValue,
                                   outPdf);
}
/// Propose a direction from the GGX specular lobe's visible normals, from two uniform samples in [0,1). Returns zero,
/// the ordinary rejection, when HasStandardSpecularLobe is false, the viewer is below the shading hemisphere or the
/// reflected direction leaves it. Its density is EvaluateStandardSpecularLobe's outPdf.
float3 SampleStandardSpecularLobe(MaterialSample material, float3 viewDirectionWorld, float2 samples)
{
    if (HasStandardSpecularLobe(material) == false)
        return float3(0);
    if (HasStandardDirectionalGgx(material) == true)
        return SampleStandardDirectionalGgx(material, viewDirectionWorld, samples);
    // Probability one selects the visible-normal branch of the standard mixture sampler.
    const float3 directionWorld =
        SampleScatteringBsdf(material.ShadingNormalWorld,
                             viewDirectionWorld,
                             ComputeMaterialAlpha(material.Model, material.Roughness, material.AlphaU),
                             1,
                             float3(0, samples.x, samples.y));
    return dot(material.ShadingNormalWorld, directionWorld) > 0 ? directionWorld : float3(0);
}

/// Complete continuation proposal for the typed reference models. Weight already
/// contains f*cos/pdf; Pdf is solely the external MIS density (estimated for coatings).
/// A specular (glass) sample carries its complete weight with Pdf one: emission it finds takes the
/// full MIS weight, because light sampling cannot reach a delta direction.
struct StandardBsdfTransportSample
{
    float3 DirectionWorld;
    float3 Weight;
    float Pdf;
    bool HasSample;
    bool IsSpecular;     ///< Continuation only. Never combine Pdf with a light density.
    bool IsTransmission; ///< Refracted to the other side of the surface.
};
/// Index of refraction of a dielectric (glass) material at a vacuum wavelength in nanometres: its declared index n_d
/// (Eta.x) and Abbe number (K.x) through the Cauchy equation of dielectric.slang's ComputeDielectricIndex. A zero
/// wavelength, which RGB transport passes, explicitly selects n_d.
float GetDielectricIndex(MaterialSample material, float wavelengthNanometers)
{
    return ComputeDielectricIndex(material.Eta.x, material.K.x, wavelengthNanometers);
}
/// Glass continuation uses samples.x for Fresnel selection and samples.yz for the visible GGX normal on rough glass.
/// Weight includes masking and radiance scaling. isViewerInside selects the inverse index of a solid. A
/// spectral path passes its vacuum wavelength in nanometres and refracts at that wavelength's index; zero uses n_d.
StandardBsdfTransportSample SampleDielectricTransport(MaterialSample material,
                                                      float3 viewDirectionWorld,
                                                      float3 samples,
                                                      bool isViewerInside,
                                                      float wavelengthNanometers)
{
    StandardBsdfTransportSample result = (StandardBsdfTransportSample)0;
    float3 normalWorld = OrientDielectricNormal(material, viewDirectionWorld);
    DielectricSample sampled = SampleGlassInterface(material.Model,
                                                    GetDielectricIndex(material, wavelengthNanometers),
                                                    isViewerInside,
                                                    normalWorld,
                                                    viewDirectionWorld,
                                                    material.AlphaU,
                                                    samples);
    result.HasSample = sampled.HasSample;
    if (result.HasSample == false)
        return result;
    result.DirectionWorld = sampled.DirectionWorld;
    result.Weight = sampled.Weight;
    result.Pdf = 1;
    result.IsSpecular = true;
    result.IsTransmission = dot(normalWorld, sampled.DirectionWorld) < 0;
    return result;
}
/// RGB glass continuation: refracts at the declared index n_d.
StandardBsdfTransportSample
SampleDielectricTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples, bool isViewerInside)
{
    return SampleDielectricTransport(material, viewDirectionWorld, samples, isViewerInside, 0);
}
/// Glass continuation that decides the side from the shading normal, for callers without a hit; RGB (n_d).
StandardBsdfTransportSample
SampleDielectricTransport(MaterialSample material, float3 viewDirectionWorld, float3 samples)
{
    return SampleDielectricTransport(material,
                                     viewDirectionWorld,
                                     samples,
                                     dot(material.ShadingNormalWorld, viewDirectionWorld) < 0,
                                     0);
}
/// True for a smooth conductor: a Conductor whose GGX widths both lie below LUDUS_SMOOTH_INTERFACE_ALPHA
/// (IsSmoothConductorModel, material_scattering.slang). The standard BSDF calls keep its GGX lobe at the authored
/// alpha; a graph whose estimator cannot connect lights through that near-delta lobe opts into a mirror with
/// SampleSmoothConductorTransport, skips its light samples and continues from it as from glass. The wave-tracing
/// template does, as optical reference captures do (render-graph-authoring.md, "Smooth conductors").
bool IsSmoothConductorMaterial(MaterialSample material)
{
    return IsSmoothConductorModel(material.Model, material.AlphaU, material.AlphaV);
}
/// Mirror continuation of a smooth conductor about its shading normal, which must face viewDirectionWorld: an
/// IsSpecular sample with Pdf one whose Weight is each channel's unpolarized Fresnel reflectance at the incident
/// cosine (ComputeConductorFresnelRgb). A view on or below the shading normal's side has no sample.
StandardBsdfTransportSample SampleSmoothConductorTransport(MaterialSample material, float3 viewDirectionWorld)
{
    StandardBsdfTransportSample result = (StandardBsdfTransportSample)0;
    SmoothConductorSample sampled =
        SampleSmoothConductor(material.Eta, material.K, material.ShadingNormalWorld, viewDirectionWorld);
    result.HasSample = sampled.HasSample;
    if (result.HasSample == false)
        return result;
    result.DirectionWorld = sampled.DirectionWorld;
    result.Weight = sampled.Weight;
    result.Pdf = 1;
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
/// Layered-aware evaluation with explicitly addressed independent value/PDF estimates.
/// Pair this overload with SampleStandardBsdfTransport for matching MIS semantics.
/// Requires a valid supported material and unit directions; material event is 0..255.
void EvaluateStandardBsdf(MaterialSample material,
                          float3 viewDirectionWorld,
                          float3 lightDirectionWorld,
                          CoatingRandomContext random,
                          out float3 outValue,
                          out float outPdf)
{
    if (IsCoatedModel(material.Model) == true)
    {
        CoatingEvaluation evaluated = EvaluateCoating(MakeCoatingMaterial(material),
                                                      material.ShadingNormalWorld,
                                                      viewDirectionWorld,
                                                      lightDirectionWorld,
                                                      random);
        outValue = evaluated.Value;
        outPdf = evaluated.Pdf;
        return;
    }
    EvaluateStandardBsdf(material, viewDirectionWorld, lightDirectionWorld, outValue, outPdf);
}
/// Sample typed reference transport. Coatings use their bounded internal random
/// walk; its path ratio must not be reconstructed from a fresh EvaluateStandardBsdf call.
/// Requires a valid supported material and unit directions; material event is 0..255.
/// A spectral path passes its vacuum wavelength in nanometres: glass refracts at that wavelength's index, and every
/// other model ignores it. Zero, which the overload without a wavelength passes, is RGB transport at n_d.
StandardBsdfTransportSample SampleStandardBsdfTransport(MaterialSample material,
                                                        float3 viewDirectionWorld,
                                                        float3 samples,
                                                        CoatingRandomContext random,
                                                        float wavelengthNanometers)
{
    StandardBsdfTransportSample result = (StandardBsdfTransportSample)0;
    if (IsDielectricMaterial(material) == true)
        return SampleDielectricTransport(material,
                                         viewDirectionWorld,
                                         samples,
                                         dot(material.ShadingNormalWorld, viewDirectionWorld) < 0,
                                         wavelengthNanometers);
    if (IsCoatedModel(material.Model) == true)
    {
        CoatingSample sampled = SampleCoating(MakeCoatingMaterial(material),
                                              material.ShadingNormalWorld,
                                              viewDirectionWorld,
                                              samples,
                                              random);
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
    result.HasSample = pdf > 0;
    result.Pdf = pdf;
    result.Weight =
        result.HasSample == true ? value * (dot(material.ShadingNormalWorld, result.DirectionWorld) / pdf) : float3(0);
    return result;
}
/// RGB typed reference transport: glass refracts at its declared index n_d.
StandardBsdfTransportSample SampleStandardBsdfTransport(MaterialSample material,
                                                        float3 viewDirectionWorld,
                                                        float3 samples,
                                                        CoatingRandomContext random)
{
    return SampleStandardBsdfTransport(material, viewDirectionWorld, samples, random, 0);
}

/// Glass events FollowSpecularChain follows at most; each one costs a surface query.
static const uint SCENE_SPECULAR_CHAIN_EVENTS = 8;
/// Explicit random dimensions FollowSpecularChain draws from its base: one Fresnel choice per event.
static const uint SCENE_SPECULAR_CHAIN_DIMENSIONS = SCENE_SPECULAR_CHAIN_EVENTS;
/// Base for graphs that draw from the automatic stream, which shares the explicit addresses from zero upward: the
/// top of the address range, which that stream reaches only after RANDOM_MAX_DIMENSION draws.
static const uint SCENE_SPECULAR_CHAIN_DEFAULT_DIMENSION_FIRST =
    RANDOM_MAX_DIMENSION + 1 - SCENE_SPECULAR_CHAIN_DIMENSIONS;
/// Camera path through glass, ending at the first surface an estimator can shade.
struct SpecularChain
{
    SurfaceHit Hit;            ///< Final surface; its IncomingRay is the chain's last ray. Valid when IsSurface.
    float3 ViewDirectionWorld; ///< Unit direction from Hit back along that ray.
    float3 Throughput;         ///< Product of the delta-event weights followed before Hit.
    float3 Radiance;           ///< Throughput-weighted emission of the glass passed and a miss's environment.
    uint Events;               ///< Delta events followed.
    bool IsSurface;            ///< False after a miss, a failure, a null sample or SCENE_SPECULAR_CHAIN_EVENTS events.
};
/// Follow glass reflection and refraction from a surface reached along hit.IncomingRay, choosing each lobe by its
/// Fresnel probability so every event's weight is one, or 1/eta^2 across refraction into a solid dielectric. A path
/// tracer handles delta bounces this way: emission found after one takes the full MIS weight. Thanks to Matt Pharr,
/// Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th edition, section 13.4 (A Better Path Tracer),
/// https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer.
/// Draws event k at SampleUniformFloat01(launch, firstDimension + k); reserve SCENE_SPECULAR_CHAIN_DIMENSIONS of them
/// and SCENE_SPECULAR_CHAIN_EVENTS surface queries. Emission of the final Hit is left to the caller. A hit that is
/// not glass returns itself with unit throughput and no queries.
SpecularChain FollowSpecularChain(SceneContext scene,
                                  RayLaunch launch,
                                  inout RayQueryContext queries,
                                  SurfaceHit hit,
                                  uint firstDimension)
{
    SpecularChain chain;
    chain.Hit = hit;
    chain.ViewDirectionWorld = -hit.IncomingRay.DirectionWorld;
    chain.Throughput = float3(1);
    chain.Radiance = float3(0);
    chain.Events = 0;
    chain.IsSurface = hit.IsValid;
    while (chain.IsSurface == true)
    {
        MaterialSample material = EvaluateMaterial(scene, chain.Hit);
        if (material.IsValid == false || IsSpecularMaterial(material) == false)
            return chain;
        float3 emission = chain.Throughput * EvaluateEmission(scene, chain.Hit, chain.ViewDirectionWorld);
        chain.Radiance += emission;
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
        chain.IsSurface = false;
        if (chain.Events >= SCENE_SPECULAR_CHAIN_EVENTS)
        {
            RecordPathDecision(chain.Events,
                               RayPathTerm::Termination,
                               RayPathDecision::DepthLimit,
                               chain.Throughput,
                               float3(-1),
                               RayPathLobe::Unavailable,
                               RayPathMeasure::Unavailable,
                               -1,
                               -1,
                               -1,
                               SCENE_INVALID_INDEX,
                               -1);
            return chain;
        }
        // As in the reference tracers: a viewer behind the geometric front side is inside the glass, a reflection
        // stays on the viewer's side and a refraction leaves through the other one, or the sample is null.
        float3 geometricNormalWorld = chain.Hit.GeometricNormalWorld;
        bool isViewerInside = dot(geometricNormalWorld, chain.ViewDirectionWorld) < 0;
        uint dimension = firstDimension + chain.Events;
        float draw = SampleUniformFloat01(launch, dimension);
        StandardBsdfTransportSample sampled =
            SampleDielectricTransport(material, chain.ViewDirectionWorld, float3(draw, 0, 0), isViewerInside);
        bool isOnViewerSide = (dot(geometricNormalWorld, sampled.DirectionWorld) > 0) == (isViewerInside == false);
        if (sampled.HasSample == false || isOnViewerSide == sampled.IsTransmission)
        {
            RecordPathDecision(chain.Events,
                               RayPathTerm::Termination,
                               RayPathDecision::Rejected,
                               chain.Throughput,
                               float3(-1),
                               RayPathLobe::Unavailable,
                               RayPathMeasure::Discrete,
                               -1,
                               -1,
                               -1,
                               dimension,
                               draw);
            return chain;
        }
        // The sampler folds Fresnel selection into Weight. Its Pdf field is not the branch mass.
        RecordPathDecision(chain.Events,
                           RayPathTerm::Continuation,
                           RayPathDecision::Accepted,
                           chain.Throughput,
                           float3(-1),
                           sampled.IsTransmission == true ? RayPathLobe::Transmission : RayPathLobe::Reflection,
                           RayPathMeasure::Discrete,
                           -1,
                           -1,
                           -1,
                           dimension,
                           draw);
        chain.Throughput *= sampled.Weight;
        SurfaceHit next;
        SceneQuery status =
            TraceClosest(scene,
                         queries,
                         SpawnSurfaceRay(chain.Hit, sampled.DirectionWorld, launch.CameraRay.MaxDistanceWorld),
                         next);
        chain.Events += 1;
        if (status == SceneQuery::Miss)
        {
            float3 sky = chain.Throughput * EvaluateEnvironment(scene, sampled.DirectionWorld);
            chain.Radiance += sky;
            RecordPathDecision(chain.Events,
                               RayPathTerm::Environment,
                               RayPathDecision::Accepted,
                               chain.Throughput,
                               sky,
                               RayPathLobe::Unavailable,
                               RayPathMeasure::Unavailable,
                               -1,
                               -1,
                               -1,
                               SCENE_INVALID_INDEX,
                               -1);
        }
        if (status != SceneQuery::Surface)
        {
            RecordPathDecision(chain.Events,
                               RayPathTerm::Termination,
                               status == SceneQuery::Miss ? RayPathDecision::Miss : RayPathDecision::Failure,
                               chain.Throughput,
                               float3(-1),
                               RayPathLobe::Unavailable,
                               RayPathMeasure::Unavailable,
                               -1,
                               -1,
                               -1,
                               SCENE_INVALID_INDEX,
                               -1);
            return chain;
        }
        chain.Hit = next;
        chain.ViewDirectionWorld = -sampled.DirectionWorld;
        chain.IsSurface = true;
    }
    return chain;
}

// Construct a surface endpoint without issuing a ray. IncomingRay/Distance are zero.
SurfaceHit GetSurfaceHit(SceneContext scene, uint triangleIndex, float2 barycentric)
{
    SurfaceHit result = (SurfaceHit)0;
    if (scene.Version != SCENE_INTERFACE_VERSION || triangleIndex >= Counts.x || any(isfinite(barycentric) == false) ||
        any(barycentric < 0) || barycentric.x + barycentric.y > 1)
        return result;
    uint base = triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS;
    result.TriangleIndex = triangleIndex;
    result.Primitive = asuint(SceneValue(base + 2).w);
    result.InstanceIndex = asuint(SceneValue(base + 3).w);
    result.MaterialIndex = asuint(SceneValue(base).w);
    result.MaterialSlot = asuint(SceneValue(base + 8).w);
    result.SourceMaterialIndex = asuint(SceneValue(base + 4).w);
    result.MaterialKind = SceneMaterialKind(asuint(SceneValue(base + 5).w));
    result.SourceId = asuint(SceneValue(base + 7).zw);
    result.EmitterIndex = asuint(SceneValue(base + 9).w);
    result.PositionWorld = PositionWorld(triangleIndex, barycentric);
    result.PositionErrorWorld = SceneValue(base + 9).xyz;
    result.GeometricNormalWorld = SceneValue(base + 8).xyz;
    result.ShadingNormalWorld =
        NormalizeOrZero(SceneValue(base + 3).xyz * (1 - barycentric.x - barycentric.y) +
                        SceneValue(base + 4).xyz * barycentric.x + SceneValue(base + 5).xyz * barycentric.y);
    result.TangentWorld = InterpolateTriangle(triangleIndex, 10, barycentric);
    result.Barycentric = barycentric;
    result.TexcoordUv = TexcoordUv(triangleIndex, barycentric);
    result.IsValid = true;
    return result;
}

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
    CameraRaySegment camera = MakeCameraRaySegment(launch.CameraClipToEye,
                                                   launch.CameraPositionWorld,
                                                   launch.IsOrthographic,
                                                   positionClip,
                                                   0);
    Ray ray;
    ray.OriginWorld = camera.OriginWorld;
    ray.DirectionWorld = camera.DirectionWorld;
    ray.MinDistanceWorld = camera.MinDistanceWorld;
    ray.MaxDistanceWorld = camera.MaxDistanceWorld;
    return ray;
}

Ray MakeCameraRay(RayLaunch launch, float2 samplePixel)
{
    float2 positionUv = (float2(launch.PositionPixel) + samplePixel) / float2(launch.ExtentPixel);
    return MakeCameraRayAtClipPosition(launch, float2(positionUv.x * 2 - 1, 1 - positionUv.y * 2));
}

/// Build the camera ray through positionWorld (in metres) using the launch's camera and clip distances.
/// Returns the projected x/w and y/w in outPositionClip, with positive y pointing up.
/// Accepts positions outside the image. Returns false and clears both outputs if the projection
/// or camera ray is invalid, or if the position is at or behind a perspective camera.
bool TryMakeCameraRayFromWorldPosition(RayLaunch launch,
                                       float3 positionWorld,
                                       out Ray outRay,
                                       out float2 outPositionClip)
{
    outRay = (Ray)0;
    outPositionClip = float2(0);
    float3 positionEye = positionWorld - launch.CameraPositionWorld;
    float4x4 columnsClipToEye = transpose(launch.CameraClipToEye);
    // Eliminate the homogeneous eye-space scale using positionEye, then solve for clip x/w and y/w.
    float3 horizontalEye = columnsClipToEye[0].xyz - positionEye * columnsClipToEye[0].w;
    float3 verticalEye = columnsClipToEye[1].xyz - positionEye * columnsClipToEye[1].w;
    float3 depthEye = columnsClipToEye[2].xyz - positionEye * columnsClipToEye[2].w;
    float3 offsetEye = positionEye * columnsClipToEye[3].w - columnsClipToEye[3].xyz;
    float3 horizontalNormalEye = cross(verticalEye, depthEye);
    float determinant = dot(horizontalEye, horizontalNormalEye);
    if (determinant == 0 || isfinite(determinant) == false)
        return false;

    float2 positionClip =
        float2(dot(offsetEye, horizontalNormalEye), dot(horizontalEye, cross(offsetEye, depthEye))) / determinant;
    if (all(isfinite(positionClip)) == false)
        return false;

    Ray ray = MakeCameraRayAtClipPosition(launch, positionClip);
    if (IsSceneRayValid(ray) == false || (launch.IsOrthographic == false && dot(positionEye, ray.DirectionWorld) <= 0))
        return false;
    outRay = ray;
    outPositionClip = positionClip;
    return true;
}

/// Build the camera ray through positionWorld (in metres) using the launch's camera and clip distances.
/// Accepts positions outside the image. Returns false and clears outRay if the projection
/// or camera ray is invalid, or if the position is at or behind a perspective camera.
bool TryMakeCameraRayFromWorldPosition(RayLaunch launch, float3 positionWorld, out Ray outRay)
{
    float2 positionClip;
    return TryMakeCameraRayFromWorldPosition(launch, positionWorld, outRay, positionClip);
}

float4 SampleMaterialTexture(SceneContext scene, SurfaceHit hit, float2 texcoordUv, uint mapIndex)
{
    if (scene.Version != SCENE_INTERFACE_VERSION || hit.IsValid == false || hit.TriangleIndex >= Counts.x ||
        mapIndex > 2)
        return float4(-1);
    return Texture(hit.TriangleIndex, texcoordUv, mapIndex);
}

#include "stochastic_reuse.slang"
// Per-pixel primary hit records that later scene compute passes reload.
#include "primary_hit_record.slang"
// Scene query interface v2: primitive references, interactions and hit records over a query view.
#include "scene_query.slang"
// Chords of emissive triangles for line sampling.
#include "emitter_chord.slang"
// The spectral camera of the spectral templates and the wave-tracing template's spectral profile.
#include "spectral_sensor.slang"

// Scalar optical connections share this immutable scene and its fixed-mip material coverage.
bool IsWaveTriangleCovered(SceneContext scene, uint triangleIndex, float2 barycentric)
{
    return IsSurfaceCovered(scene, GetSurfaceHit(scene, triangleIndex, barycentric));
}
bool IsWaveTriangleConducting(SceneContext scene, uint triangleIndex)
{
    if (scene.Version != SCENE_INTERFACE_VERSION || triangleIndex >= Counts.x)
        return false;
    MaterialSample material =
        GetMaterial(scene, asuint(SceneValue(triangleIndex * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS).w));
    return material.IsValid == true &&
           (material.Model == MaterialModel::Conductor || material.Model == MaterialModel::AnisotropicMetal);
}
#include "wave_connection.slang"
// Checked diffraction points on mesh edges, built on the UTD edge helpers above.
#include "scene_edge_hit.slang"
#include "scene_edge_visibility.slang"
// Polarimetric wave tracing (wave_polarization.slang; render-graph-authoring.md, "Polarimetric wave tracing") of the
// standard BSDF's events.
/// The normal reflectance of the metallic-roughness model's dielectric specular.
static const float SCENE_DIELECTRIC_REFLECTANCE = .04;
/// The weight of each RGB channel in a channel mean.
static const float SCENE_CHANNEL_MEAN_WEIGHT = 1.0 / 3;
/// The (n, kappa) of the standard BSDF's GGX Fresnel term at a wavelength in nm (0 for RGB): a conductor lobe's
/// SelectConductorSpectrumIndex, else ConvertWaveReflectanceToIndex of the mean normal reflectance (AnisotropicMetal:
/// base color; MetallicRoughness: 0.04 (1 - Metallic) + BaseColor Metallic).
float2 GetStandardBsdfWaveIndex(MaterialSample material, float wavelengthNanometers)
{
    if (HasRoughConductorLobe(material.Model) == true)
        return SelectConductorSpectrumIndex(material.IndexSpectrum, wavelengthNanometers, material.Eta, material.K);
    float3 reflectance =
        material.Model == MaterialModel::AnisotropicMetal
            ? material.BaseColor
            : SCENE_DIELECTRIC_REFLECTANCE * (1 - material.Metallic) + material.BaseColor * material.Metallic;
    return ConvertWaveReflectanceToIndex(dot(reflectance, float3(SCENE_CHANNEL_MEAN_WEIGHT)));
}
/// Scatter a camera path's measurement through the standard BSDF event of EvaluateStandardBsdf's `value` for the unit
/// view and light directions at a wavelength in nm (0 for RGB); the state's propagation must be viewDirectionWorld.
/// The GGX lobe (EvaluateStandardSpecularLobe) has the half vector's Fresnel Mueller matrix for its channel-mean share
/// of `value`; the rest, and every coated, Program and ProjectBrdf event, is ideally depolarizing.
void ScatterStandardBsdfSpectralPolarization(inout WavePolarization inoutState,
                                             MaterialSample material,
                                             float3 viewDirectionWorld,
                                             float3 lightDirectionWorld,
                                             float3 value,
                                             float wavelengthNanometers)
{
    float3 halfWorld = NormalizeOrZero(viewDirectionWorld + lightDirectionWorld);
    float4 mueller = float4(1, 0, 1, 0);
    float weight = 0;
    float total = dot(value, float3(1));
    if (IsCoatedModel(material.Model) == false && HasStandardSpecularLobe(material) == true && total > 0)
    {
        float3 lobe;
        float pdf;
        EvaluateStandardSpecularLobe(material, viewDirectionWorld, lightDirectionWorld, lobe, pdf);
        weight = dot(lobe, float3(1)) / total;
        mueller = MakeWaveConductorMueller(dot(viewDirectionWorld, halfWorld),
                                           GetStandardBsdfWaveIndex(material, wavelengthNanometers));
    }
    ScatterWavePolarization(inoutState, -lightDirectionWorld, halfWorld, mueller, weight);
}
/// ScatterStandardBsdfSpectralPolarization for RGB transport.
void ScatterStandardBsdfPolarization(inout WavePolarization inoutState,
                                     MaterialSample material,
                                     float3 viewDirectionWorld,
                                     float3 lightDirectionWorld,
                                     float3 value)
{
    ScatterStandardBsdfSpectralPolarization(inoutState, material, viewDirectionWorld, lightDirectionWorld, value, 0);
}
/// Scatter a camera path's measurement through the glass event of SampleDielectricTransport that continued from
/// viewDirectionWorld to sampledDirectionWorld, at its wavelength in nanometres (zero for n_d); the state's propagation
/// must be viewDirectionWorld.
void ScatterDielectricPolarization(inout WavePolarization inoutState,
                                   MaterialSample material,
                                   float3 viewDirectionWorld,
                                   float3 sampledDirectionWorld,
                                   float wavelengthNanometers)
{
    float3 normalWorld = OrientDielectricNormal(material, viewDirectionWorld);
    float4 mueller = MakeWaveDielectricMueller(dot(normalWorld, viewDirectionWorld),
                                               GetDielectricIndex(material, wavelengthNanometers),
                                               material.Model == MaterialModel::ThinDielectric,
                                               dot(material.ShadingNormalWorld, viewDirectionWorld) < 0,
                                               dot(normalWorld, sampledDirectionWorld) > 0);
    ScatterWavePolarization(inoutState, -sampledDirectionWorld, normalWorld, mueller, 1);
}
/// Scatter a camera path's measurement through the mirror event of SampleSmoothConductorTransport that continued from
/// viewDirectionWorld to sampledDirectionWorld at a wavelength in nm (0 for RGB): GetStandardBsdfWaveIndex's Fresnel
/// Mueller matrix at the shading normal, which must face viewDirectionWorld, the state's propagation.
void ScatterSmoothConductorPolarization(inout WavePolarization inoutState,
                                        MaterialSample material,
                                        float3 viewDirectionWorld,
                                        float3 sampledDirectionWorld,
                                        float wavelengthNanometers)
{
    float4 mueller = MakeWaveConductorMueller(dot(material.ShadingNormalWorld, viewDirectionWorld),
                                              GetStandardBsdfWaveIndex(material, wavelengthNanometers));
    ScatterWavePolarization(inoutState, -sampledDirectionWorld, material.ShadingNormalWorld, mueller, 1);
}
// Wave-aware light sampling (wave_sampling.slang; render-graph-authoring.md, "Wave-aware light sampling"): a graph
// records a mesh light triangle's single-edge UTD terms through its own solver call on this connection, then builds the
// triangle's model from them.
/// The straight connection from the centroid of the mesh light triangle of `light` to `receiver`, whose recorded
/// single-edge UTD terms model wave-aware light sampling's acceptance (CollectWaveSamplingTerms in
/// wave_edge_diffraction.cpp). It charges no visibility query: it only records terms. Returns false, leaving outChain
/// cleared, for a light without a mesh triangle or without a finite connection.
bool TryMakeWaveSamplingConnection(SceneContext scene,
                                   SurfaceHit receiver,
                                   IncidentLightSample light,
                                   out WaveConnectionChain outChain)
{
    outChain = (WaveConnectionChain)0;
    if (light.HasSample == false || light.TriangleIndex == SCENE_INVALID_INDEX || light.ConditionalProbability <= 0)
        return false;
    float3 centroidWorld =
        (PositionWorld(light.TriangleIndex, float2(0, 0)) + PositionWorld(light.TriangleIndex, float2(1, 0)) +
         PositionWorld(light.TriangleIndex, float2(0, 1))) *
        WAVE_SAMPLING_CENTROID_WEIGHT;
    float3 towardWorld = NormalizeOrZero(centroidWorld - receiver.PositionWorld);
    Ray shadow = SpawnSurfaceRay(receiver, towardWorld, 0);
    float3 sourceWorld = OffsetPositionWorld(centroidWorld, light.TriangleIndex, -towardWorld);
    float3 deltaWorld = shadow.OriginWorld - sourceWorld;
    float distanceWorld = length(deltaWorld);
    if (distanceWorld <= 0 || isfinite(distanceWorld) == false)
        return false;
    outChain = MakeStraightWaveConnection(sourceWorld, shadow.OriginWorld, deltaWorld / distanceWorld, distanceWorld);
    return true;
}
/// The wave-aware light-sampling model (MakeWaveSamplingModel) of mesh triangle triangleIndex, with `terms` recorded on
/// TryMakeWaveSamplingConnection's connection at the vacuum wavelength wavelengthWorld in metres. Its barycentric
/// coordinates are those of IncidentLightSample.Barycentric.
WaveSamplingModel
MakeWaveTriangleSamplingModel(SceneContext scene, uint triangleIndex, WaveSamplingTerms terms, float wavelengthWorld)
{
    if (triangleIndex == SCENE_INVALID_INDEX)
        return MakeClassicalWaveSamplingModel();
    return MakeWaveSamplingModel(terms,
                                 PositionWorld(triangleIndex, float2(0, 0)),
                                 PositionWorld(triangleIndex, float2(1, 0)),
                                 PositionWorld(triangleIndex, float2(0, 1)),
                                 wavelengthWorld);
}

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
