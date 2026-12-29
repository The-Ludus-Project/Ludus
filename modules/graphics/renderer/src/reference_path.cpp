#include "internal/reference_conductor.h"
#include "internal/reference_data.h"
#include "internal/reference_dielectric.h"
#include "internal/reference_pane_shadow.h"
#include "internal/reference_polarization.h"
#include "internal/reference_subsurface.h"
#include "internal/spectral_sensor.h"
#include "internal/wave_connection.h"
#include "internal/wave_edge_diffraction.h"
#include "internal/wave_field.h"
#include "internal/wave_fraunhofer_diffraction.h"
#include "internal/wave_polarization.h"
#include "internal/wave_sampling.h"

#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/time/time.hpp>

// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
// Rendering: From Theory to Implementation", 4th edition (2023), section 13.4,
// https://pbr-book.org/4ed/Light_Transport_I_Surface_Reflection/A_Better_Path_Tracer:
// retain one light proposal/continuation, same-measure power MIS for both
// emitter/environment hits and next-event estimation, and compensated roulette.
// This RGB, fixed-mip, finite-range reference uses CPU transport with explicit
// asynchronous native query batches; it has no denoising, wavefront scheduler,
// path regularization, rough-transmission model or hidden frame readback. Only the optical profile's
// ReferenceOpticalSpectrum::Visible renders spectrally (spectral_sensor.cpp).
// Smooth dielectrics follow pbrt-v4's specular bounces (section 13.4): they skip light
// sampling, and emission found through them takes full weight. Emitters and the environment
// therefore light a surface behind glass by BSDF sampling alone. Lights that no sampled path can
// hit cross thin panes on their straight shadow segment (reference_pane_shadow.cpp), unlike pbrt-v4.
// An optional bounded absorbing medium (reference_medium.cpp) attenuates every camera,
// continuation and visibility segment by its Beer-Lambert transmittance.
namespace ludus::graphics::renderer::internal
{
/// Per-vertex scratch captured only during TraceReferencePathFromJob (never in ordinary captures).
struct ReferencePathTraceRecorder final
{
    ReferencePathSegment CurrentSegment{};
    StaticArray<ReferencePathSegment, REFERENCE_MAX_SHADOWS_PER_VERTEX> PendingShadows{};
    uint32 PendingShadowCount = 0;
    ReferencePathInteractionKind VertexInteraction = ReferencePathInteractionKind::None;
    uint64 VertexSourceId = 0;
    uint32 VertexInstance = REFERENCE_PATH_NO_INDEX;
    uint32 VertexPrimitive = REFERENCE_PATH_NO_INDEX;
    uint32 VertexDepth = 0;
    bool IsVertexDepthLimited = false;
    bool IsEmissiveHit = false;
};

namespace
{
/// Matches ReferenceCaptureDescription::TargetSamples upper bound ((1 << 24) - 1).
constexpr uint32 MAX_REFERENCE_TRACE_SAMPLE = (uint32{1} << 24) - 1;

struct ReferenceShadowTraceMeta final
{
    ReferencePathLightKind LightKind = ReferencePathLightKind::None;
    uint64 EmitterSourceId = 0;
    uint32 EmitterIndex = REFERENCE_PATH_NO_INDEX;
    math::Vector3 PendingRadiance{};
};

ReferencePathInteractionKind
ClassifyReferenceInteraction(const ReferenceBsdf& bsdf, bool isSmoothConductor, bool isTransmitted) noexcept
{
    const content::scene_format::MaterialModel model = bsdf.Scattering.Model;
    if (model == content::scene_format::MaterialModel::Dielectric ||
        model == content::scene_format::MaterialModel::ThinDielectric)
    {
        return isTransmitted == true ? ReferencePathInteractionKind::SpecularTransmission
                                     : ReferencePathInteractionKind::SpecularReflection;
    }
    if (model == content::scene_format::MaterialModel::Conductor)
    {
        return isSmoothConductor == true ? ReferencePathInteractionKind::SpecularReflection
                                         : ReferencePathInteractionKind::Glossy;
    }
    if (model == content::scene_format::MaterialModel::CoatedDiffuse ||
        model == content::scene_format::MaterialModel::DiffuseConductorMix)
    {
        return ReferencePathInteractionKind::Glossy;
    }
    if (model == content::scene_format::MaterialModel::MetallicRoughness)
    {
        return (bsdf.Metallic > 0 || bsdf.Roughness < 1.0F) ? ReferencePathInteractionKind::Glossy
                                                            : ReferencePathInteractionKind::Diffuse;
    }
    return ReferencePathInteractionKind::Diffuse;
}

bool ShouldCancelTrace(const ReferencePathTraceRequest& request) noexcept
{
    return request.ShouldCancelOrNull != nullptr && request.ShouldCancelOrNull(request.CancelContextOrNull) == true;
}

void AppendRecordedSegment(const ReferencePathTraceRequest& request,
                           const ReferencePathSegment& segment,
                           ReferencePathTraceResult& inoutResult,
                           bool& outWasRecorded) noexcept
{
    const usize index = inoutResult.TotalSegments;
    ++inoutResult.TotalSegments;
    if (index < request.Output.GetSize() && request.Output.GetDataOrNull() != nullptr)
    {
        request.Output.GetDataOrNull()[index] = segment;
        ++inoutResult.RecordedSegments;
        outWasRecorded = true;
    }
    else
    {
        ++inoutResult.DroppedSegments;
        inoutResult.IsTruncated = true;
        outWasRecorded = false;
    }
}

bool Positive(math::Vector3 value) noexcept
{
    return value.X > 0 || value.Y > 0 || value.Z > 0;
}
bool ValidContribution(math::Vector3 value) noexcept
{
    return math::IsFinite(value) && value.X >= 0 && value.Y >= 0 && value.Z >= 0;
}
rhi::RasterStatus
FailReferencePath(ReferenceCaptureInfo& inoutInfo, const ReferencePath& path, ReferenceFailure failure) noexcept
{
    ++inoutInfo.InvalidContributions;
    inoutInfo.FailurePixel = path.Pixel;
    inoutInfo.FailureDepth = path.Depth;
    inoutInfo.Failure = failure;
    inoutInfo.FailureSample = path.Sample;
    return rhi::RasterStatus::Failed;
}
// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF 45(2),
// e70322 (2026), Section 3, https://doi.org/10.1111/cgf.70322 : wave optics is wavelength dependent, so a
// ReferenceOpticalSpectrum::Visible path carries one sampled wavelength. Its emission, reflection and transmission
// factors are spectra at that wavelength, its connections diffract at it, and the camera's colour-matching sensor
// integrates the result. Every factor is an authored linear RGB colour uplifted to a spectrum (spectral_sensor.cpp).
// Spectral value of an authored linear RGB factor at the path's wavelength, in every channel; RGB paths keep it.
math::Vector3 ProjectReferenceSpectrum(const ReferencePath& path, math::Vector3 linearRgb) noexcept
{
    if (path.WavelengthNanometers > 0)
    {
        const float32 value = EvaluateUpliftedSpectrum(linearRgb, path.WavelengthNanometers);
        return {value, value, value};
    }
    return linearRgb;
}
// Linear RGB estimate of a contribution: a spectral path's spectral radiance, which every channel holds, is read by
// the camera's sensor at its uniformly sampled wavelength.
math::Vector3 ResolveReferenceSpectrum(const ReferencePath& path, math::Vector3 contribution) noexcept
{
    return path.WavelengthNanometers > 0 ? ConvertSpectralRadiance(contribution.X, path.WavelengthNanometers)
                                         : contribution;
}
// Vacuum wavelength of the path's optical connections, in metres: the declared one, scaled by a spectral path's
// sampled wavelength relative to the light that the declared wavelength belongs to.
float64 GetOpticalWavelengthWorld(const ReferenceJob& job, const ReferencePath& path) noexcept
{
    const float64 declared = static_cast<float64>(job.Description.OpticalWavelengthWorld);
    return path.WavelengthNanometers > 0 ? declared * static_cast<float64>(path.WavelengthNanometers) /
                                               LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS
                                         : declared;
}
void AddTransport(ReferencePath& inoutPath, math::Vector3 spectralContribution, uint32 depth, bool isEmission) noexcept
{
    const math::Vector3 contribution = ResolveReferenceSpectrum(inoutPath, spectralContribution);
    if (isEmission == true && depth == 0)
    {
        inoutPath.Emission = inoutPath.Emission + contribution;
    }
    else if ((isEmission == true && depth == 1) || (isEmission == false && depth == 0))
    {
        inoutPath.Direct = inoutPath.Direct + contribution;
    }
    else
    {
        inoutPath.Indirect = inoutPath.Indirect + contribution;
    }
}
/// ReferenceOpticalPolarization::Polarimetric of an optical capture (wave_polarization.cpp).
bool IsPolarimetric(const ReferenceJob& job) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 &&
           job.Description.OpticalPolarization == ReferenceOpticalPolarization::Polarimetric;
}
/// A smooth conductor (IsReferenceSmoothConductor) in an optical capture, which reflects it as a mirror: the
/// wave-tracing transport cannot connect a light through its near-delta GGX lobe, because emission that a rough
/// vertex's continuation finds takes zero weight there. Every other capture keeps the GGX lobe.
bool IsOpticalSmoothConductor(const ReferenceJob& job, const ReferenceBsdf& bsdf) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 && IsReferenceSmoothConductor(bsdf.Scattering) == true;
}
/// The measured fraction of a light's emission arriving along the measurement's propagation: one for scalar
/// captures, a (linear, elliptical or circular) polarizer's transmission with HasOpticalLightPolarizer.
float32 MeasureReferenceEmission(const ReferenceJob& job, const WavePolarization& polarization) noexcept
{
    if (IsPolarimetric(job) == false)
    {
        return 1;
    }
    return job.Description.HasOpticalLightPolarizer == true
               ? MeasureWaveEllipticalPolarizer(polarization,
                                                ReferenceNormalize(job.Description.OpticalLightPolarizerAxisWorld),
                                                job.Description.OpticalLightPolarizerEllipticity)
               : MeasureWaveUnpolarized(polarization);
}
/// ReferenceOpticalEdgeBoundary::Conducting of an optical capture (wave_edge_diffraction.cpp, "Conducting edges").
bool IsConductingEdge(const ReferenceJob& job) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 &&
           job.Description.OpticalEdgeBoundary == ReferenceOpticalEdgeBoundary::Conducting;
}
/// A resolved optical connection: its unpolarized power and, when conducting edges polarize it, its Jones matrix in
/// the transverse frame about its first leg, whose source end is the light's.
struct ReferenceOpticalTransmission final
{
    float32 Power = 0;
    bool IsPolarizing = false;
    WaveJonesMatrix Jones{};
    math::Vector3 AxisXWorld{};
};
/// MeasureReferenceEmission of the measurement carried back through `transmission` to the light: the state itself
/// unless the connection polarizes a polarimetric capture. The scalar throughput keeps transmission.Power.
float32 MeasureReferenceConnectedEmission(const ReferenceJob& job,
                                          const WavePolarization& polarization,
                                          const ReferenceOpticalTransmission& transmission) noexcept
{
    if (transmission.IsPolarizing == false || IsPolarimetric(job) == false)
    {
        return MeasureReferenceEmission(job, polarization);
    }
    WavePolarization connected = polarization;
    if (ScatterWaveJonesPolarization(connected, transmission.Jones, transmission.AxisXWorld) <= 0)
    {
        return 0;
    }
    return MeasureReferenceEmission(job, connected);
}
/// Scatter the measurement through a rough event of `bsdf` with value `value` for unit view and light directions: the
/// single-scattering GGX lobe's fraction of the value has the half vector's Fresnel Mueller matrix, and the rest
/// depolarizes.
void ScatterReferenceBsdfPolarization(WavePolarization& inoutState,
                                      const ReferenceBsdf& bsdf,
                                      math::Vector3 normal,
                                      math::Vector3 view,
                                      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): BSDF argument order.
                                      math::Vector3 light,
                                      math::Vector3 value) noexcept
{
    const math::Vector3 halfWorld = ReferenceNormalize(view + light);
    math::Vector4 mueller{1, 0, 1, 0};
    float32 weight = 0;
    const float32 total = value.X + value.Y + value.Z;
    if (total > 0)
    {
        const math::Vector3 lobe = EvaluateReferenceSpecularLobe(bsdf, normal, view, light);
        weight = (lobe.X + lobe.Y + lobe.Z) / total;
        mueller = MakeWaveConductorMueller(math::Dot(view, halfWorld), GetReferenceWaveIndex(bsdf));
    }
    ScatterWavePolarization(inoutState, -light, halfWorld, mueller, weight);
}
usize GetReferenceLightCount(const ReferenceJob& job) noexcept
{
    return job.Description.LightCount - job.DirectionalLightCount + job.Scene.Emitters.GetSize() +
           ((job.EnvironmentOrNull != nullptr || Positive(job.Description.Environment)) ? 1U : 0U);
}
math::Vector3 Position(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return InterpolateReferencePosition(triangle, u, v);
}
math::Vector2 Uv(const ReferenceTriangle& triangle, float32 u, float32 v) noexcept
{
    return InterpolateReferenceUv(triangle, u, v);
}
// Bounce slots of LUDUS_PATH_RANDOM_* shared by both sampler versions (renderer_reference.slang names the same slots).
constexpr uint32 BSDF_LOBE_SLOT = 3;
constexpr uint32 BSDF_FIRST_SLOT = 4;
constexpr uint32 BSDF_SECOND_SLOT = 5;
constexpr uint32 ROULETTE_SLOT = LUDUS_PATH_RANDOM_ROULETTE_SLOT;
ReferenceBsdfRandomContext MakeMaterialRandomContext(const ReferenceJob& job, const ReferencePath& path) noexcept
{
    return {job.Key, {path.Pixel, path.Sample, static_cast<uint16>(path.Depth)}};
}
bool IsResampled(const ReferenceJob& job) noexcept
{
    return IsReferenceResampled(job.Description.LightSampling);
}
// Dimension `slot` of the path's current scattering event under the job's sampler version.
uint16 Dimension(const ReferenceJob& job, const ReferencePath& path, uint32 slot) noexcept
{
    return ReferenceBounceDimension(job.Description.LightSampling, path.Depth, slot);
}
// Combine the source PMF with the area-to-solid-angle conversion in the frozen operation order.
float32 EvaluateTriangleLightPdf(const ReferenceTriangle& triangle,
                                 math::Vector3 receiverWorld,
                                 math::Vector3 endpointWorld,
                                 float32 selectionPmf) noexcept
{
    const math::Vector3 deltaWorld = endpointWorld - receiverWorld;
    const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
    const math::Vector3 directionWorld = ReferenceNormalize(deltaWorld);
    const float32 cosine = math::Abs(math::Dot(triangle.GeometricNormal, -directionWorld));
    if (selectionPmf <= 0 || triangle.Area <= 0 || cosine <= 0)
    {
        return 0;
    }
    return selectionPmf * distanceSquared / (triangle.Area * cosine);
}
// The uniform proposal picks the emitter category with probability emitters / lights;
// the power-weighted CDF then picks one emitter triangle. The GPU kernels use this order.
// ResampledProjectedSolidAngle keeps the category share P_E and replaces the CDF draw.
float32 ComputeEmissiveCategoryProbability(const ReferenceJob& job, usize lights) noexcept
{
    return lights == 0 ? 0 : float32(job.Scene.Emitters.GetSize()) / float32(lights);
}
float32 ComputeEmitterSelection(const ReferenceJob& job, usize emitter, usize lights) noexcept
{
    if (lights == 0)
    {
        return 0;
    }
    return GetReferenceEmitterProbability(job.Scene, emitter) * ComputeEmissiveCategoryProbability(job, lights);
}
math::Vector3 Offset(math::Vector3 point, const ReferenceTriangle& triangle, math::Vector3 direction) noexcept
{
    math::Vector3 result = point;
    if (math::TryOffsetRayOrigin({point, triangle.Error, triangle.GeometricNormal, direction}, result) !=
        math::MathStatus::Success)
    {
        return {__builtin_nanf(""), 0, 0};
    }
    return result;
}
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering", 4th edition (2023),
// sections 6.8.6 and 6.8.7, https://pbr-book.org/4ed/Shapes/Managing_Rounding_Error , which end a shadow ray a fixed
// fraction (1e-4) before an area light and bound the rounding error of a hit distance. Ludus uses that bound's size as
// the fraction, so occluders near the light keep their shadows. The CPU oracle's hit distances are float64, but it uses
// the same fraction as the GPU, so both paths estimate one integral.
/// End of a visibility ray whose far endpoint, at `distanceWorld`, lies on a surface.
float32 ComputeSurfaceEndpointLimit(float32 distanceWorld) noexcept
{
    return distanceWorld * LUDUS_REFERENCE_SURFACE_ENDPOINT_FRACTION;
}
// The reference selector keeps its historical category draw, including the
// triangle count as the weight of the emissive category.
enum class ReferenceLightChoiceKind : uint8
{
    None,
    Analytic,
    Triangle,
    ResampledTriangles,
    Environment,
    Invalid,
};
struct ReferenceLightChoice final
{
    ReferenceLightChoiceKind Kind = ReferenceLightChoiceKind::None;
    usize Index = 0;
    float32 SelectionPmf = 0;
};

ReferenceShadowTraceMeta
MakeLightChoiceTraceMeta(const ReferenceJob& job, const ReferenceLightChoice& choice, math::Vector3 radiance) noexcept
{
    ReferenceShadowTraceMeta meta;
    meta.PendingRadiance = radiance;
    if (choice.Kind == ReferenceLightChoiceKind::Analytic && choice.Index < job.Description.LightCount)
    {
        meta.LightKind = ReferencePathLightKind::Analytic;
        meta.EmitterSourceId = GetOrderedReferenceLight(job, choice.Index).SourceId;
        meta.EmitterIndex = static_cast<uint32>(choice.Index);
    }
    else if (choice.Kind == ReferenceLightChoiceKind::Triangle && choice.Index < job.Scene.Emitters.GetSize())
    {
        const uint32 triangleIndex = job.Scene.Emitters[choice.Index];
        meta.LightKind = ReferencePathLightKind::EmissiveTriangle;
        meta.EmitterIndex = triangleIndex;
        if (triangleIndex < job.Scene.Triangles.GetSize())
        {
            const uint32 instanceIndex = job.Scene.Triangles[triangleIndex].Instance;
            if (instanceIndex < job.Scene.InstanceCount)
            {
                meta.EmitterSourceId = job.Scene.Instances[instanceIndex].SourceId;
            }
        }
    }
    else if (choice.Kind == ReferenceLightChoiceKind::Environment)
    {
        meta.LightKind = ReferencePathLightKind::Environment;
    }
    return meta;
}

// The random dimensions of one light choice: the light draw, then the emissive triangle's power-CDF draw.
struct ReferenceLightChoiceDimensions final
{
    uint16 Selection = 0;
    uint16 Emitter = 0;
    /// False draws the emissive triangle from the power CDF even under a resampled ReferenceLightSampling mode, whose
    /// resampling needs a surface receiver.
    bool CanResample = true;
};
// Draw a light and, for the emissive category, an emissive triangle at `dimensions`.
ReferenceLightChoice SelectReferenceLightAt(const ReferenceJob& job,
                                            const ReferencePath& path,
                                            usize lightCount,
                                            ReferenceLightChoiceDimensions dimensions) noexcept
{
    if (lightCount == 0)
    {
        return {};
    }
    uint32 selected = 0;
    if (math::TrySampleBounded(job.Key,
                               {path.Pixel, path.Sample, dimensions.Selection},
                               static_cast<uint32>(lightCount),
                               selected) != math::MathStatus::Success)
    {
        return {ReferenceLightChoiceKind::Invalid};
    }
    const float32 uniformPmf = 1 / static_cast<float32>(lightCount);
    const usize remainingAnalyticLights = job.Description.LightCount - job.DirectionalLightCount;
    if (selected < remainingAnalyticLights)
    {
        return {ReferenceLightChoiceKind::Analytic, selected + job.DirectionalLightCount, uniformPmf};
    }
    if (usize(selected) - remainingAnalyticLights >= job.Scene.Emitters.GetSize())
    {
        return {ReferenceLightChoiceKind::Environment, 0, uniformPmf};
    }
    if (IsResampled(job) == true && dimensions.CanResample == true)
    {
        return {ReferenceLightChoiceKind::ResampledTriangles, 0, ComputeEmissiveCategoryProbability(job, lightCount)};
    }
    if (job.Scene.EmitterCdf.GetSize() != job.Scene.Emitters.GetSize())
    {
        return {ReferenceLightChoiceKind::Invalid};
    }
    const uint32 total = job.Scene.EmitterCdf[job.Scene.EmitterCdf.GetSize() - 1];
    if (total == 0)
    {
        return {}; // No emitter carries power.
    }
    uint32 value = 0;
    if (math::TrySampleBounded(job.Key, {path.Pixel, path.Sample, dimensions.Emitter}, total, value) !=
        math::MathStatus::Success)
    {
        return {ReferenceLightChoiceKind::Invalid};
    }
    const usize emitter = SelectReferenceEmitter(job.Scene, value);
    return {ReferenceLightChoiceKind::Triangle, emitter, ComputeEmitterSelection(job, emitter, lightCount)};
}
ReferenceLightChoice SelectReferenceLight(const ReferenceJob& job, const ReferencePath& path, usize lightCount) noexcept
{
    return SelectReferenceLightAt(job,
                                  path,
                                  lightCount,
                                  {
                                      .Selection = Dimension(job, path, LUDUS_PATH_RANDOM_LIGHT_SELECTION_SLOT),
                                      .Emitter = Dimension(job, path, LUDUS_PATH_RANDOM_EMITTER_SLOT),
                                  });
}

struct ReferenceIncidentLight final
{
    math::Vector3 DirectionWorld{};
    math::Vector3 Radiance{};
    math::Vector3 PositionWorld{};
    math::Vector3 ErrorWorld{};
    math::Vector3 NormalWorld{};
    float32 Distance = 0;
    float32 EnvironmentPdfSolidAngle = 0;
    /// A directional light's or the environment's declared coherence width in metres; zero for every other source.
    float32 CoherenceWidthWorld = 0;
    bool IsDelta = false;
    bool HasFiniteEndpoint = false;
    bool HasFailed = false;
};

constexpr float32 NEAR_LIGHT_SQUARED_DISTANCE_FLOOR = 1e-4F;
constexpr float32 SPHERE_SOLID_ANGLE_FACTOR = 4;

// Below this absolute axis component, the disk frame starts from the world Z axis; otherwise from Y.
constexpr float32 DISK_FRAME_POLE_COSINE = 0.999F;

// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th ed., §A.5.4,
// https://pbr-book.org/4ed/Sampling_Algorithms/Sampling_Multidimensional_Functions, for uniform cone sampling.
// A directional light of angular radius r is a uniformly bright disk whose radiance L gives its illuminance E at
// normal incidence: E = L * pi * sin(r)^2. Sampling the cone of solid angle 2 pi (1 - cos r) uniformly, each sample
// carries L / pdf = E * 2 / (1 + cos r), so the estimate keeps E as r changes and reduces to the delta light at r = 0.
// 1 - cos theta is drawn directly so sin theta keeps its precision for the sun's 0.0047 radian disk.
// renderer_reference.slang SampleDirectionalDisk evaluates the same operations.
// The disk direction draws dimensions `first` and `first + 1`: next-event estimation's directional disk dimensions of
// the path's depth, or a light vertex's direction dimensions.
void SampleDirectionalDisk(const ReferenceJob& job,
                           const ReferencePath& path,
                           const DirectLight& light,
                           uint32 first,
                           ReferenceIncidentLight& inoutResult) noexcept
{
    const math::Vector3 axisWorld = -light.Direction;
    const float32 firstSample = ReferenceRandom(job, path, static_cast<uint16>(first));
    const float32 secondSample = ReferenceRandom(job, path, static_cast<uint16>(first + 1));
    const float32 halfSine = math::Sin(0.5F * light.AngularRadiusRadians);
    const float32 oneMinusCosMaximum = 2 * halfSine * halfSine;
    const float32 oneMinusCos = firstSample * oneMinusCosMaximum;
    const float32 sine = math::Sqrt(math::Max(0.0F, oneMinusCos * (2 - oneMinusCos)));
    const float32 angle = math::kTauF * secondSample;
    math::Vector3 axisXWorld;
    static_cast<void>(math::TryNormalize(
        math::Cross(math::Abs(axisWorld.Z) < DISK_FRAME_POLE_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0},
                    axisWorld),
        axisXWorld));
    const math::Vector3 axisYWorld = math::Cross(axisWorld, axisXWorld);
    inoutResult.DirectionWorld =
        axisXWorld * (sine * math::Cos(angle)) + axisYWorld * (sine * math::Sin(angle)) + axisWorld * (1 - oneMinusCos);
    inoutResult.Radiance = inoutResult.Radiance * (2 / (2 - oneMinusCosMaximum));
}
// The incident proposal of directional light `light`, whose disk direction draws dimensions diskFirstDimension and the
// next. It does not depend on the receiver.
ReferenceIncidentLight EvaluateDirectionalIncidentLight(const ReferenceJob& job,
                                                        const ReferencePath& path,
                                                        const DirectLight& light,
                                                        uint32 diskFirstDimension) noexcept
{
    ReferenceIncidentLight result;
    // A disk is still estimated only by light sampling: no BSDF-sampled path reaches it, so it takes no MIS weight.
    result.IsDelta = true;
    result.Radiance = light.Color * light.Intensity;
    result.DirectionWorld = -light.Direction;
    result.Distance = job.Description.SecondaryDistance;
    result.CoherenceWidthWorld = light.CoherenceWidthMeters;
    if (light.AngularRadiusRadians > 0)
    {
        SampleDirectionalDisk(job, path, light, diskFirstDimension, result);
    }
    return result;
}
// The random dimensions of one incident proposal: an emissive triangle's or the environment's two draws, and the first
// of a directional disk's two.
struct ReferenceIncidentDimensions final
{
    uint16 First = 0;
    uint16 Second = 0;
    uint32 DiskFirst = 0;
};
// The incident dimensions of next-event estimation at the path's current vertex.
ReferenceIncidentDimensions GetVertexIncidentDimensions(const ReferenceJob& job, const ReferencePath& path) noexcept
{
    return
    {
        .First = Dimension(job, path, LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT),
        .Second = Dimension(job, path, LUDUS_PATH_RANDOM_INCIDENT_SECOND_SLOT),
        .DiskFirst = LUDUS_REFERENCE_DIRECTIONAL_DISK_FIRST_DIMENSION +
                     LUDUS_REFERENCE_DIRECTIONAL_DISK_DIMENSIONS * static_cast<uint32>(path.Depth),
    };
}
ReferenceIncidentLight EvaluateAnalyticIncidentLightAt(const ReferenceJob& job,
                                                       const ReferencePath& path,
                                                       const DirectLight& light,
                                                       math::Vector3 receiverWorld,
                                                       uint32 diskFirstDimension) noexcept
{
    ReferenceIncidentLight result;
    // A disk is still estimated only by light sampling: no BSDF-sampled path reaches it, so it takes no MIS weight.
    result.IsDelta = true;
    result.Radiance = light.Color * light.Intensity;
    if (light.Kind == LightKind::Directional)
    {
        result = EvaluateDirectionalIncidentLight(job, path, light, diskFirstDimension);
    }
    else
    {
        const math::Vector3 deltaWorld = light.Position - receiverWorld;
        const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
        if (distanceSquared <= 0)
        {
            result.HasFailed = true;
            return result;
        }
        result.Distance = math::Sqrt(distanceSquared);
        result.DirectionWorld = deltaWorld / result.Distance;
        result.PositionWorld = light.Position;
        result.HasFiniteEndpoint = true;
        if (result.Distance >= light.Range || result.Distance > job.Description.SecondaryDistance)
        {
            result.Radiance = {};
            return result;
        }
        const float32 ratio = result.Distance / light.Range;
        const float32 window = math::Max(0.0F, 1 - ratio * ratio * ratio * ratio);
        float32 angular = 1;
        if (light.Kind == LightKind::Spot)
        {
            const float32 cosine = math::Dot(light.Direction, -result.DirectionWorld);
            const float32 t = math::Clamp((cosine - light.OuterCos) / (light.InnerCos - light.OuterCos), 0.0F, 1.0F);
            angular = t * t;
        }
        if (light.Kind == LightKind::AreaOneSided || light.Kind == LightKind::AreaTwoSided)
        {
            const float32 emitterCosine = math::Dot(light.Direction, -result.DirectionWorld);
            angular = light.Kind == LightKind::AreaTwoSided ? math::Abs(emitterCosine) : math::Max(emitterCosine, 0.F);
        }
        result.Radiance = result.Radiance *
                          (window * window * angular / math::Max(distanceSquared, NEAR_LIGHT_SQUARED_DISTANCE_FLOOR));
    }
    return result;
}
ReferenceIncidentLight EvaluateAnalyticIncidentLight(const ReferenceJob& job,
                                                     const ReferencePath& path,
                                                     const DirectLight& light,
                                                     math::Vector3 receiverWorld) noexcept
{
    return EvaluateAnalyticIncidentLightAt(job,
                                           path,
                                           light,
                                           receiverWorld,
                                           GetVertexIncidentDimensions(job, path).DiskFirst);
}
// Barycentric (u, v) of the area-uniform point that the two unit draws select on a triangle.
math::Vector2 SampleTriangleBarycentric(float32 first, float32 second) noexcept
{
    const float32 root = math::Sqrt(first);
    const float32 u = root * (1 - second);
    return {u, root - u};
}
// The incident proposal of emitter triangle `emitter` at barycentric (u, v), seen from receiverWorld.
ReferenceIncidentLight EvaluateTriangleIncidentLight(const ReferenceJob& job,
                                                     usize emitter,
                                                     math::Vector2 barycentric,
                                                     math::Vector3 receiverWorld) noexcept
{
    ReferenceIncidentLight result;
    const ReferenceTriangle& triangle = job.Scene.Triangles[job.Scene.Emitters[emitter]];
    const float32 u = barycentric.X;
    const float32 v = barycentric.Y;
    result.PositionWorld = Position(triangle, u, v);
    const math::Vector3 deltaWorld = result.PositionWorld - receiverWorld;
    result.Distance = math::Length(deltaWorld);
    if (result.Distance <= 0)
    {
        result.HasFailed = true;
        return result;
    }
    result.DirectionWorld = deltaWorld / result.Distance;
    result.ErrorWorld = triangle.Error;
    result.NormalWorld = OrientReferenceGeometricNormal(triangle, u, v);
    result.HasFiniteEndpoint = true;
    const ReferenceInstance& instance = job.Scene.Instances[triangle.Instance];
    if ((instance.Surface->IsEmissionTwoSided == true || math::Dot(result.NormalWorld, -result.DirectionWorld) > 0) &&
        result.Distance <= job.Description.SecondaryDistance &&
        ReferenceOpacity(instance, Uv(triangle, u, v), InterpolateReferenceColor(triangle, u, v).W) == true)
    {
        result.Radiance = SampleReferenceEmission(instance, Uv(triangle, u, v));
    }
    return result;
}
ReferenceIncidentLight SampleTriangleIncidentLight(const ReferenceJob& job,
                                                   const ReferencePath& path,
                                                   usize emitter,
                                                   math::Vector3 receiverWorld,
                                                   ReferenceIncidentDimensions dimensions) noexcept
{
    return EvaluateTriangleIncidentLight(job,
                                         emitter,
                                         SampleTriangleBarycentric(ReferenceRandom(job, path, dimensions.First),
                                                                   ReferenceRandom(job, path, dimensions.Second)),
                                         receiverWorld);
}
// The environment's incident proposal for the unit draws `first` and `second`. It does not depend on the receiver.
ReferenceIncidentLight SampleEnvironmentIncidentLightAt(const ReferenceJob& job, float32 first, float32 second) noexcept
{
    ReferenceIncidentLight result;
    result.Distance = job.Description.SecondaryDistance;
    result.CoherenceWidthWorld = job.Description.EnvironmentCoherenceWidthMeters;
    if (job.EnvironmentOrNull != nullptr)
    {
        const EnvironmentSample sample = SampleEnvironment(*job.EnvironmentOrNull, first, second);
        result.DirectionWorld = sample.DirectionWorld;
        result.Radiance = sample.Radiance;
        result.EnvironmentPdfSolidAngle = sample.Pdf;
        return result;
    }
    const float32 cosine = 1 - 2 * first;
    const float32 radius = math::Sqrt(math::Max(0.0F, 1 - cosine * cosine));
    const float32 azimuth = math::kTauF * second;
    const math::Vector2 direction{math::Cos(azimuth), math::Sin(azimuth)};
    const math::Vector2 radial = direction * (radius / math::Length(direction));
    result.DirectionWorld = {radial.X, radial.Y, cosine};
    result.Radiance = job.Description.Environment;
    result.EnvironmentPdfSolidAngle = 1 / (SPHERE_SOLID_ANGLE_FACTOR * math::kPiF);
    return result;
}
ReferenceIncidentLight SampleEnvironmentIncidentLight(const ReferenceJob& job,
                                                      const ReferencePath& path,
                                                      ReferenceIncidentDimensions dimensions) noexcept
{
    return SampleEnvironmentIncidentLightAt(job,
                                            ReferenceRandom(job, path, dimensions.First),
                                            ReferenceRandom(job, path, dimensions.Second));
}
ReferenceIncidentLight SampleReferenceIncidentLightAt(const ReferenceJob& job,
                                                      const ReferencePath& path,
                                                      const ReferenceLightChoice& choice,
                                                      math::Vector3 receiverWorld,
                                                      ReferenceIncidentDimensions dimensions) noexcept
{
    switch (choice.Kind)
    {
        case ReferenceLightChoiceKind::Analytic:
            return EvaluateAnalyticIncidentLightAt(job,
                                                   path,
                                                   GetOrderedReferenceLight(job, choice.Index),
                                                   receiverWorld,
                                                   dimensions.DiskFirst);
        case ReferenceLightChoiceKind::Triangle:
            return SampleTriangleIncidentLight(job, path, choice.Index, receiverWorld, dimensions);
        case ReferenceLightChoiceKind::Environment:
            return SampleEnvironmentIncidentLight(job, path, dimensions);
        default:
            return {};
    }
}
ReferenceIncidentLight SampleReferenceIncidentLight(const ReferenceJob& job,
                                                    const ReferencePath& path,
                                                    const ReferenceLightChoice& choice,
                                                    math::Vector3 receiverWorld) noexcept
{
    return SampleReferenceIncidentLightAt(job, path, choice, receiverWorld, GetVertexIncidentDimensions(job, path));
}
float32 ComputeEnvironmentLightPdf(float32 conditionalPdf, usize lightCount) noexcept
{
    return lightCount == 0 ? 0 : conditionalPdf / static_cast<float32>(lightCount);
}
float32 EvaluateSampledLightProbability(const ReferenceJob& job,
                                        const ReferenceLightChoice& choice,
                                        const ReferenceIncidentLight& incident,
                                        math::Vector3 receiverWorld,
                                        usize lightCount) noexcept
{
    if (choice.Kind == ReferenceLightChoiceKind::Invalid || incident.HasFailed == true)
    {
        return -1;
    }
    switch (choice.Kind)
    {
        case ReferenceLightChoiceKind::Analytic:
            return choice.SelectionPmf; // Unit conditional mass for a deterministic incident event.
        case ReferenceLightChoiceKind::Triangle:
            return EvaluateTriangleLightPdf(job.Scene.Triangles[job.Scene.Emitters[choice.Index]],
                                            receiverWorld,
                                            incident.PositionWorld,
                                            choice.SelectionPmf);
        case ReferenceLightChoiceKind::Environment:
            // Preserve the frozen CPU constant-sky evaluation order for sampled directions.
            return job.EnvironmentOrNull == nullptr
                       ? 1 / (static_cast<float32>(lightCount) * SPHERE_SOLID_ANGLE_FACTOR * math::kPiF)
                       : ComputeEnvironmentLightPdf(incident.EnvironmentPdfSolidAngle, lightCount);
        default:
            return 0;
    }
}
// The visibility segment of a light proposal at `point` on `triangle`: from the receiver's offset origin to the
// light's offset endpoint, or along the proposal's direction for an infinite light.
struct ReferenceLightSegment final
{
    math::Vector3 StartWorld{};
    math::Vector3 EndWorld{};
    math::Vector3 DirectionWorld{};
    /// Length of the optical connection and of the medium's attenuation, one representable step short of the endpoint.
    float32 Distance = 0;
    /// End of the binary visibility ray, which a surface endpoint shortens further (ComputeSurfaceEndpointLimit).
    float32 VisibilityDistance = 0;
    /// The distant source's declared coherence width in metres (ReferenceIncidentLight::CoherenceWidthWorld).
    float32 CoherenceWidthWorld = 0;
};
// The power of a connection's `field` once its operator returned `status`, with its Jones matrix when it polarizes; a
// failed operator records its cause.
rhi::RasterStatus ResolveOpticalTransmission(ReferenceCaptureInfo& inoutInfo,
                                             const ReferencePath& path,
                                             rhi::RasterStatus status,
                                             const WavePolarizedField& polarized,
                                             ReferenceOpticalTransmission& outTransmission) noexcept
{
    const WaveField field = polarized.Field;
    if (status != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo,
                                 path,
                                 status == rhi::RasterStatus::Unsupported
                                     ? ReferenceFailure::OpticalPropagationCapacity
                                     : (status == rhi::RasterStatus::CapacityExceeded
                                            ? ReferenceFailure::OpticalRegionCapacity
                                            : ReferenceFailure::InvalidShadowSegment));
    }
    const bool isPolarizing = IsWaveJonesIsotropic(polarized.Anisotropy) == false;
    const float32 transmission = isPolarizing == true
                                     ? static_cast<float32>(GetWaveJonesPower(field, polarized.Anisotropy))
                                     : static_cast<float32>(GetFieldPower(field));
    if (math::IsFinite(transmission) == false || transmission < 0)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidDirectContribution);
    }
    ReferenceOpticalTransmission result{ .Power = transmission };
    if (isPolarizing == true)
    {
        const auto narrow = [](WaveField value) noexcept {
            return math::Vector2{static_cast<float32>(value.Real), static_cast<float32>(value.Imaginary)};
        };
        result.IsPolarizing = true;
        result.Jones =
        {
            .Isotropic = narrow(field),
            .Linear = narrow(polarized.Anisotropy.Linear),
            .Diagonal = narrow(polarized.Anisotropy.Diagonal),
            .Rotation = narrow(polarized.Anisotropy.Rotation),
        };
        result.AxisXWorld = {static_cast<float32>(polarized.AxisXWorld.X),
                             static_cast<float32>(polarized.AxisXWorld.Y),
                             static_cast<float32>(polarized.AxisXWorld.Z)};
    }
    outTransmission = result;
    return rhi::RasterStatus::Ready;
}
// Power of the finite light's optical connection over `segment`, from the light's offset endpoint to the receiver's
// offset origin. Failure records the cause.
rhi::RasterStatus EvaluateOpticalLightConnection(const ReferenceJob& job,
                                                 ReferenceCaptureInfo& inoutInfo,
                                                 const ReferencePath& path,
                                                 const ReferenceLightSegment& segment,
                                                 ReferenceOpticalTransmission& outTransmission) noexcept
{
    const math::Vector3 start = segment.StartWorld;
    const math::Vector3 endWorld = segment.EndWorld;
    const math::Vector3 direction = segment.DirectionWorld;
    const float32 distance = segment.Distance;
    // Retain the robustly offset light endpoint; reconstructing it from a rounded direction can land on the emitter.
    const math::Vector3 sourceWorld = endWorld;
    WaveField field;
    const math::Vector3d opticalSourceWorld{static_cast<float64>(sourceWorld.X),
                                            static_cast<float64>(sourceWorld.Y),
                                            static_cast<float64>(sourceWorld.Z)};
    const math::Vector3d opticalReceiverWorld{static_cast<float64>(start.X),
                                              static_cast<float64>(start.Y),
                                              static_cast<float64>(start.Z)};
    const math::Vector3d opticalDirectionWorld{-static_cast<float64>(direction.X),
                                               -static_cast<float64>(direction.Y),
                                               -static_cast<float64>(direction.Z)};
    const ReferenceOpticalConnection connection = job.Description.OpticalConnection;
    const float64 opticalWavelengthWorld = GetOpticalWavelengthWorld(job, path);
    rhi::RasterStatus opticalStatus = rhi::RasterStatus::Ready;
    WavePolarizedField polarized;
    if (IsConductingEdge(job) == true)
    {
        // Validation admits the conducting model with the UTD operators only.
        opticalStatus =
            EvaluateUtdConductingChainConnection(job.Scene,
                                                 MakeStraightWaveConnectionChain(opticalSourceWorld,
                                                                                 opticalReceiverWorld,
                                                                                 opticalDirectionWorld,
                                                                                 static_cast<float64>(distance)),
                                                 opticalWavelengthWorld,
                                                 connection == ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
                                                 polarized);
        return ResolveOpticalTransmission(inoutInfo, path, opticalStatus, polarized, outTransmission);
    }
    if (connection == ReferenceOpticalConnection::UtdEdgeDiffraction)
    {
        opticalStatus = EvaluateUtdConnectionToReceiver(job.Scene,
                                                        opticalSourceWorld,
                                                        opticalReceiverWorld,
                                                        opticalDirectionWorld,
                                                        static_cast<float64>(distance),
                                                        opticalWavelengthWorld,
                                                        field);
    }
    else if (connection == ReferenceOpticalConnection::UtdMultipleEdgeDiffraction)
    {
        opticalStatus = EvaluateUtdMultipleEdgeConnectionToReceiver(job.Scene,
                                                                    opticalSourceWorld,
                                                                    opticalReceiverWorld,
                                                                    opticalDirectionWorld,
                                                                    static_cast<float64>(distance),
                                                                    opticalWavelengthWorld,
                                                                    field);
    }
    else if (connection == ReferenceOpticalConnection::FraunhoferEdgeDiffraction)
    {
        opticalStatus = EvaluateFraunhoferConnectionToReceiver(job.Scene,
                                                               opticalSourceWorld,
                                                               opticalReceiverWorld,
                                                               opticalDirectionWorld,
                                                               static_cast<float64>(distance),
                                                               opticalWavelengthWorld,
                                                               field);
    }
    else
    {
        opticalStatus = EvaluateWaveConnectionToReceiver(job.Scene,
                                                         opticalSourceWorld,
                                                         opticalReceiverWorld,
                                                         opticalDirectionWorld,
                                                         static_cast<float64>(distance),
                                                         opticalWavelengthWorld,
                                                         field);
    }
    polarized.Field = field;
    return ResolveOpticalTransmission(inoutInfo, path, opticalStatus, polarized, outTransmission);
}
// The connection of the job's operator along `chain`.
rhi::RasterStatus EvaluateScalarOpticalChain(const ReferenceJob& job,
                                             const ReferencePath& path,
                                             const WaveConnectionChain& chain,
                                             WaveField& outField) noexcept
{
    const float64 wavelengthWorld = GetOpticalWavelengthWorld(job, path);
    switch (job.Description.OpticalConnection)
    {
        case ReferenceOpticalConnection::UtdEdgeDiffraction:
            return EvaluateUtdChainConnection(job.Scene, chain, wavelengthWorld, outField);
        case ReferenceOpticalConnection::FraunhoferEdgeDiffraction:
            return EvaluateFraunhoferChainConnection(job.Scene, chain, wavelengthWorld, outField);
        case ReferenceOpticalConnection::UtdMultipleEdgeDiffraction:
            return EvaluateUtdMultipleEdgeChainConnection(job.Scene, chain, wavelengthWorld, outField);
        case ReferenceOpticalConnection::AngularSpectrum:
            break;
    }
    return EvaluateWaveChainConnection(job.Scene, chain, wavelengthWorld, outField);
}
// The connection of the job's operator along `chain`, with its Jones matrix under the conducting edge model.
rhi::RasterStatus EvaluateOpticalChain(const ReferenceJob& job,
                                       const ReferencePath& path,
                                       const WaveConnectionChain& chain,
                                       WavePolarizedField& outField) noexcept
{
    if (IsConductingEdge(job) == true)
    {
        return EvaluateUtdConductingChainConnection(job.Scene,
                                                    chain,
                                                    GetOpticalWavelengthWorld(job, path),
                                                    job.Description.OpticalConnection ==
                                                        ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
                                                    outField);
    }
    WaveField field;
    const rhi::RasterStatus status = EvaluateScalarOpticalChain(job, path, chain, field);
    if (status == rhi::RasterStatus::Ready)
    {
        outField = { .Field = field };
    }
    return status;
}
math::Vector3d WidenReferenceVector(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF 45(2),
// e70322 (2026), Sections 4.2 and 5, https://doi.org/10.1111/cgf.70322 : emission sources a distribution from a bounded
// initial region (Eqs. 7-8), written as an incoherent superposition of Gaussian beams (Eq. 11). A distant light, which
// has no bounded region inside the scene, is sourced here on a virtual plane beyond the scene's bounding sphere, one
// spatially coherent beam per direction: the narrowest Gaussian beam that reaches the receiver from that plane, with
// its waist at the receiver. It tends to the plane wave for obstacles near the receiver; the UTD operator takes the
// plane wave itself. This construction is original (render-graph-authoring.md, "Distant and environment emission").
// The distant connections that draw a coherence tilt, by their slot in each depth's coherence dimensions.
enum class ReferenceCoherenceSlot : uint8
{
    NextEvent = LUDUS_REFERENCE_COHERENCE_NEXT_EVENT_SLOT,
    LightVertex = LUDUS_REFERENCE_COHERENCE_LIGHT_VERTEX_SLOT,
    Relay = LUDUS_REFERENCE_COHERENCE_RELAY_SLOT,
};
// First coherence dimension of `slot` at the vertex of `depth`.
uint32 GetReferenceCoherenceDimension(uint32 depth, ReferenceCoherenceSlot slot) noexcept
{
    return LUDUS_REFERENCE_COHERENCE_FIRST_DIMENSION + LUDUS_REFERENCE_COHERENCE_DIMENSIONS * depth +
           static_cast<uint32>(slot);
}
// A source with a declared coherence width is a Gaussian Schell-model field (SampleDistantCoherenceDirection in
// wave_connection.cpp): each connection evaluates one plane wave of its ensemble, tilted by the two dimensions from
// `first`, so the estimate averages their coherent powers.
math::Vector3d SampleReferenceCoherenceDirection(const ReferenceJob& job,
                                                 const ReferencePath& path,
                                                 float32 coherenceWidthWorld,
                                                 math::Vector3d towardLightWorld,
                                                 uint32 first) noexcept
{
    if (coherenceWidthWorld <= 0)
    {
        return towardLightWorld;
    }
    return SampleDistantCoherenceDirection(
        towardLightWorld,
        ComputeDistantCoherenceDeviation(static_cast<float64>(coherenceWidthWorld),
                                         static_cast<float64>(job.Description.OpticalWavelengthWorld)),
        {
            .First = static_cast<float64>(ReferenceRandom(job, path, static_cast<uint16>(first))),
            .Second = static_cast<float64>(ReferenceRandom(job, path, static_cast<uint16>(first + 1))),
        });
}
// Power of a directional or environment light's optical connection over `segment`, from its virtual source plane to
// the receiver's offset origin; a declared coherence width tilts the direction by `coherenceSlot` at the path's
// depth. Failure records the cause.
rhi::RasterStatus EvaluateOpticalDistantConnection(const ReferenceJob& job,
                                                   ReferenceCaptureInfo& inoutInfo,
                                                   const ReferencePath& path,
                                                   const ReferenceLightSegment& segment,
                                                   ReferenceCoherenceSlot coherenceSlot,
                                                   ReferenceOpticalTransmission& outTransmission) noexcept
{
    const math::Vector3d towardWorld = WidenReferenceVector(segment.DirectionWorld);
    const float64 lengthWorld = math::Sqrt(math::Dot(towardWorld, towardWorld));
    WaveConnectionChain chain;
    if (lengthWorld <= 0 || math::IsFinite(lengthWorld) == false ||
        TryMakeDistantWaveConnectionChain(
            job.Scene,
            WidenReferenceVector(segment.StartWorld),
            SampleReferenceCoherenceDirection(job,
                                              path,
                                              segment.CoherenceWidthWorld,
                                              towardWorld * (1 / lengthWorld),
                                              GetReferenceCoherenceDimension(path.Depth, coherenceSlot)),
            GetOpticalWavelengthWorld(job, path),
            chain) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
    }
    WavePolarizedField field;
    const rhi::RasterStatus status = EvaluateOpticalChain(job, path, chain, field);
    return ResolveOpticalTransmission(inoutInfo, path, status, field, outTransmission);
}
// Let shadow segment `shadow` cross clear panes when its light is a delta light, which no BSDF-sampled path reaches.
void PreparePaneWalk(const ReferenceJob& job,
                     const ReferenceIncidentLight& proposal,
                     uint32 shadow,
                     ReferencePath& inoutPath) noexcept
{
    const bool canCrossPanes = job.Scene.HasDielectric == true && proposal.IsDelta == true;
    inoutPath.CanCrossPanes[shadow] = canCrossPanes;
    if (canCrossPanes == true)
    {
        inoutPath.PaneWalks[shadow] =
            BeginReferencePaneWalk(inoutPath.Shadows[shadow], proposal.PositionWorld, proposal.HasFiniteEndpoint);
    }
}
rhi::RasterStatus ResolveLightSegment(ReferenceCaptureInfo& inoutInfo,
                                      const ReferencePath& path,
                                      const ReferenceTriangle& triangle,
                                      math::Vector3 point,
                                      const ReferenceIncidentLight& proposal,
                                      ReferenceLightSegment& outSegment) noexcept
{
    ReferenceLightSegment segment;
    segment.StartWorld = Offset(point, triangle, proposal.DirectionWorld);
    segment.DirectionWorld = proposal.DirectionWorld;
    segment.EndWorld = proposal.PositionWorld;
    segment.Distance = proposal.Distance;
    segment.CoherenceWidthWorld = proposal.CoherenceWidthWorld;
    if (proposal.HasFiniteEndpoint == true)
    {
        if (proposal.IsDelta == false &&
            math::TryOffsetRayOrigin(
                {proposal.PositionWorld, proposal.ErrorWorld, proposal.NormalWorld, -segment.DirectionWorld},
                segment.EndWorld) != math::MathStatus::Success)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
        }
        const math::Vector3 delta = segment.EndWorld - segment.StartWorld;
        segment.Distance = math::Length(delta);
        if (segment.Distance <= 0 || math::IsFinite(segment.Distance) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
        }
        segment.DirectionWorld = delta / segment.Distance;
        segment.Distance = math::NextFloatDown(segment.Distance);
    }
    // Light geometry must not occlude its own sampled emission. A delta light has no geometry.
    segment.VisibilityDistance = proposal.HasFiniteEndpoint == true && proposal.IsDelta == false
                                     ? ComputeSurfaceEndpointLimit(segment.Distance)
                                     : segment.Distance;
    outSegment = segment;
    return rhi::RasterStatus::Ready;
}
// Queue the visibility segment of one light contribution from `point` on `triangle`. With litOrNull, the contribution
// is not yet measured: the measurement `lit` carries back through the optical connection to the light first.
rhi::RasterStatus QueueShadow(const ReferenceJob& job,
                              ReferenceCaptureInfo& inoutInfo,
                              ReferencePath& inoutPath,
                              const ReferenceTriangle& triangle,
                              math::Vector3 point,
                              const ReferenceIncidentLight& proposal,
                              math::Vector3 contribution,
                              const WavePolarization* litOrNull = nullptr,
                              ReferencePathTraceRecorder* recorderOrNull = nullptr,
                              const ReferenceShadowTraceMeta* traceMetaOrNull = nullptr) noexcept
{
    ReferencePath& path = inoutPath;
    ReferenceLightSegment segment;
    if (ResolveLightSegment(inoutInfo, path, triangle, point, proposal, segment) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    const math::Vector3 start = segment.StartWorld;
    const math::Vector3 direction = segment.DirectionWorld;
    const float32 distance = segment.Distance;
    if (job.Description.OpticalWavelengthWorld > 0)
    {
        ReferenceOpticalTransmission transmission;
        const rhi::RasterStatus status =
            proposal.HasFiniteEndpoint == true
                ? EvaluateOpticalLightConnection(job, inoutInfo, path, segment, transmission)
                : EvaluateOpticalDistantConnection(job,
                                                   inoutInfo,
                                                   path,
                                                   segment,
                                                   ReferenceCoherenceSlot::NextEvent,
                                                   transmission);
        if (status != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        if (litOrNull != nullptr)
        {
            contribution = contribution * MeasureReferenceConnectedEmission(job, *litOrNull, transmission);
        }
        // A medium attenuates the connection along its straight segment.
        uint32 inside = path.MediumInside;
        math::Vector3 transmittance{1, 1, 1};
        if (HasReferenceMedium(job.Medium) == true &&
            AttenuateReferenceMediumSegment(job.Medium, {start, direction}, distance, false, inside, transmittance) ==
                false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidMediumCrossing);
        }
        AddTransport(path, math::Hadamard(contribution, transmittance) * transmission.Power, path.Depth, false);
        ++inoutInfo.VisibilityQueries;
        return rhi::RasterStatus::Ready;
    }
    math::Vector3 transmitted = contribution;
    if (HasReferenceMedium(job.Medium) == true)
    {
        // The light endpoint's medium follows from the receiver's and the crossings between them.
        uint32 inside = path.MediumInside;
        math::Vector3 transmittance{1, 1, 1};
        if (AttenuateReferenceMediumSegment(job.Medium, {start, direction}, distance, false, inside, transmittance) ==
            false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidMediumCrossing);
        }
        transmitted = math::Hadamard(contribution, transmittance);
    }
    LUDUS_ASSERT(path.ShadowCount < REFERENCE_MAX_SHADOWS_PER_VERTEX);
    rhi::RayInput& shadow = path.Shadows[path.ShadowCount];
    shadow = ReferenceRay(start, direction, segment.VisibilityDistance);
    shadow.ExcludedInstancePlusOne = triangle.Instance + 1;
    shadow.ExcludedPrimitive = triangle.Primitive;
    shadow.VisibilityOnly = 1;
    PreparePaneWalk(job, proposal, path.ShadowCount, path);
    const math::Vector3 resolved = ResolveReferenceSpectrum(path, transmitted);
    path.PendingDirects[path.ShadowCount] = resolved;
    if (recorderOrNull != nullptr && recorderOrNull->PendingShadowCount < REFERENCE_MAX_SHADOWS_PER_VERTEX)
    {
        ReferencePathSegment& record = recorderOrNull->PendingShadows[recorderOrNull->PendingShadowCount];
        record = {};
        record.Depth = recorderOrNull->VertexDepth;
        record.Kind = ReferencePathSegmentKind::Shadow;
        record.ParentInteraction = recorderOrNull->VertexInteraction;
        record.ParentSourceId = recorderOrNull->VertexSourceId;
        record.ParentInstance = recorderOrNull->VertexInstance;
        record.ParentPrimitive = recorderOrNull->VertexPrimitive;
        if (traceMetaOrNull != nullptr)
        {
            record.LightKind = traceMetaOrNull->LightKind;
            record.EmitterSourceId = traceMetaOrNull->EmitterSourceId;
            record.EmitterIndex = traceMetaOrNull->EmitterIndex;
        }
        record.OriginWorld = start;
        record.DirectionWorld = direction;
        record.MinDistanceWorld = shadow.MinDistance;
        record.MaxDistanceWorld = shadow.MaxDistance;
        record.HitDistanceWorld = shadow.MaxDistance;
        record.EndWorld = start + direction * shadow.MaxDistance;
        record.PendingRadiance = resolved;
        ++recorderOrNull->PendingShadowCount;
    }
    ++path.ShadowCount;
    path.DirectDepth = path.Depth;
    return rhi::RasterStatus::Ready;
}
// Thanks to Eric Veach, "Robust Monte Carlo Methods for Light Transport Simulation", PhD thesis, Stanford University
// (1997), Chapters 9 and 10, and to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 3rd ed.,
// section 16.3, https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/Bidirectional_Path_Tracing :
// bidirectional strategies over one path space, combined by the power heuristic in a common area measure. Thanks to
// Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF 45(2), e70322
// (2026), Section 6.1, https://doi.org/10.1111/cgf.70322 , which traces source subpaths for wave tracing and notes that
// optical occlusion can differ between connection strategies. Here the light segment (from the emitter to the first
// rough vertex) keeps its optical connection in every strategy and later segments keep binary visibility, so both
// strategies estimate one declared integral and the classical weights stay exact. The light-vertex strategy samples
// the light segment with a light ray; next-event estimation at its rough vertex samples the same segment from the
// receiver. This implementation is original (render-graph-authoring.md, "Bidirectional optical connections").
bool IsBidirectional(const ReferenceJob& job) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 &&
           job.Description.OpticalPathSampling == ReferenceOpticalPathSampling::Bidirectional;
}
// Thanks to Eric Veach, "Robust Monte Carlo Methods for Light Transport Simulation", PhD thesis, Stanford University
// (1997), Chapter 10 ("Bidirectional Path Tracing"), https://graphics.stanford.edu/papers/veach_thesis/ , and to Matt
// Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 3rd ed., section 16.3 ("Bidirectional Path
// Tracing"), https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/Bidirectional_Path_Tracing : a
// path is sampled by every split between a camera subpath and a light subpath, and the power heuristic weighs each
// split by ratios of the per-vertex densities with which either side samples it. Specular vertices take no connection.
// ReferenceOpticalPathSampling::BidirectionalLightSubpaths applies that to Steinberg and Pharr's wave-tracing integral
// ("Wave Tracing", CGF 45(2) e70322 (2026), Section 6.1, https://doi.org/10.1111/cgf.70322): only the light segment,
// from the emitter to the first rough vertex, keeps its optical connection, so every split estimates one declared
// integral. The camera subpath carries its sum of density ratios forward (ReferenceSubpathWeights) and each light
// subpath carries its own, so every strategy computes a path's weight from the same densities. A link through glass
// takes pseudo-densities without the squared distance and Fresnel choices that every strategy sampling it shares. This
// implementation is original (render-graph-authoring.md, "Bidirectional optical connections").
bool HasLightSubpaths(const ReferenceJob& job) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 &&
           job.Description.OpticalPathSampling == ReferenceOpticalPathSampling::BidirectionalLightSubpaths;
}
// Whether a light subpath can split a path that next-event estimation at the current camera vertex samples: a link
// without glass joins two rough vertices of the camera subpath.
bool HasCompetingLightSubpaths(const ReferencePath& path) noexcept
{
    const ReferenceSubpathWeights& weights = path.SubpathWeights;
    return weights.HasEarlierDirectLink == true || (weights.HasLastRough == true && weights.IsLinkDirect == true);
}
// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF 45(2),
// e70322 (2026), Section 5.2.1, https://doi.org/10.1111/cgf.70322 : sample a scattered direction by rejection from the
// interference of an interaction's terms (wave_sampling.cpp). ReferenceOpticalLightSampling::WaveTerms applies it to
// the light segment's free-space diffraction, whose direction at the receiver is next-event estimation's light point.
// It replaces the classical point only where no light-vertex connection competes for the same path, so the
// bidirectional weights keep the classical densities (render-graph-authoring.md, "Wave-aware light sampling").
bool ShouldSampleWaveLight(const ReferenceJob& job,
                           const ReferencePath& path,
                           const ReferenceLightChoice& choice) noexcept
{
    return job.Description.OpticalWavelengthWorld > 0 &&
           job.Description.OpticalLightSampling == ReferenceOpticalLightSampling::WaveTerms &&
           choice.Kind == ReferenceLightChoiceKind::Triangle &&
           (IsBidirectional(job) == false || path.Depth == 0 || path.IsPreviousSpecular == true) &&
           (HasLightSubpaths(job) == false || HasCompetingLightSubpaths(path) == false);
}
// Dimension `slot` of the light subpath that the camera vertex at the path's depth draws.
uint16 LightVertexDimension(const ReferencePath& path, uint32 slot) noexcept
{
    return static_cast<uint16>(LUDUS_REFERENCE_LIGHT_VERTEX_FIRST_DIMENSION +
                               LUDUS_REFERENCE_LIGHT_VERTEX_DIMENSIONS * path.Depth + slot);
}
// Whether `choice` selects a directional light. Optical captures admit only ReferenceLightSampling::UniformArea, whose
// light draw includes the directional lights, so next-event estimation and light subpaths select them alike.
bool IsDirectionalChoice(const ReferenceJob& job, const ReferenceLightChoice& choice) noexcept
{
    return choice.Kind == ReferenceLightChoiceKind::Analytic &&
           GetOrderedReferenceLight(job, choice.Index).Kind == LightKind::Directional;
}
constexpr usize NO_REFERENCE_TRIANGLE = ~usize{0};
// Depth of a distant light's subpath disk beyond the scene sphere's centre, in sphere radii: one radius clear of the
// sphere, so that no triangle lies on the disk's plane.
constexpr float32 LIGHT_DISK_DEPTH_RADII = 2;
// The start y0 of a light subpath: a point on an emissive triangle, the position of a finite analytic light, or a point
// on a distant light's disk.
struct ReferenceLightEndpoint final
{
    math::Vector3 PositionWorld{};
    /// Oriented geometric normal of an emissive triangle; unused for an analytic or distant light.
    math::Vector3 NormalWorld{};
    /// A distant light's light-ray direction, away from the light; unused for a finite light.
    math::Vector3 DirectionWorld{};
    /// Area of a distant light's disk; unused for a finite light.
    float32 DiskArea = 0;
    /// Emissive triangle in job.Scene.Triangles, or NO_REFERENCE_TRIANGLE for an analytic or distant light.
    usize TriangleIndex = NO_REFERENCE_TRIANGLE;
    bool IsTwoSided = false;
    bool IsDistant = false;
    bool HasEndpoint = false;
};
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 3rd ed., section 16.1.2
// ("Sampling Light Rays": distant and infinite area lights),
// https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/The_Path-Space_Measurement_Equation#SamplingLightRays
// : a distant light emits along its sampled direction from a disk of the scene's bounding-sphere radius R across that
// direction, with positional density 1 / (pi R^2), so the light ray's first surface y1 has the area density
// |cos| / (pi R^2). Here the direction keeps next-event estimation's distribution, so its density cancels between the
// strategies; the disk's placement and the landing test are original.
// The light disk across the direction `towardLightWorld` of a distant light: radius R of the sphere bounding the scene
// hierarchy's root (TryMakeDistantWaveSourceDistance bounds the optical source plane by the same sphere), centred on
// the sphere's centre moved LIGHT_DISK_DEPTH_RADII radii towards the light. Its light rays travel against
// towardLightWorld. False, leaving outEndpoint unchanged, without hierarchy or for a degenerate or non-finite sphere.
// The receiver's projection onto the disk, receiverWorld + towardLightWorld * t, is the origin that lands on it.
bool TryPlaceDistantLightEndpoint(const ReferenceJob& job,
                                  math::Vector3 towardLightWorld,
                                  math::Vector2 diskSample,
                                  const math::Vector3* receiverWorldOrNull,
                                  ReferenceLightEndpoint& outEndpoint) noexcept
{
    if (job.Scene.Nodes.IsEmpty() == true)
    {
        return false;
    }
    const math::Vector3 lowerWorld = job.Scene.Nodes[0].Bounds.Min;
    const math::Vector3 upperWorld = job.Scene.Nodes[0].Bounds.Max;
    const math::Vector3 centreWorld = (lowerWorld + upperWorld) * 0.5F;
    const float32 radius = math::Length(upperWorld - centreWorld);
    if (math::IsFinite(centreWorld) == false || math::IsFinite(radius) == false || radius <= 0)
    {
        return false;
    }
    const math::Vector3 diskCentreWorld = centreWorld + towardLightWorld * (LIGHT_DISK_DEPTH_RADII * radius);
    ReferenceLightEndpoint endpoint;
    if (receiverWorldOrNull != nullptr)
    {
        const math::Vector3 receiverWorld = *receiverWorldOrNull;
        endpoint.PositionWorld =
            receiverWorld + towardLightWorld * math::Dot(diskCentreWorld - receiverWorld, towardLightWorld);
    }
    else
    {
        // Uniform over the disk: radius R sqrt(u), angle 2 pi v, in the disk frame of SampleDirectionalDisk.
        const math::Vector3 tangentWorld = ReferenceNormalize(math::Cross(
            math::Abs(towardLightWorld.Z) < DISK_FRAME_POLE_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0},
            towardLightWorld));
        const math::Vector3 bitangentWorld = math::Cross(towardLightWorld, tangentWorld);
        const float32 diskRadius = radius * math::Sqrt(diskSample.X);
        const float32 angle = math::kTauF * diskSample.Y;
        endpoint.PositionWorld = diskCentreWorld + tangentWorld * (diskRadius * math::Cos(angle)) +
                                 bitangentWorld * (diskRadius * math::Sin(angle));
    }
    endpoint.DirectionWorld = -towardLightWorld;
    endpoint.DiskArea = math::kPiF * radius * radius;
    endpoint.IsDistant = true;
    endpoint.HasEndpoint = math::IsFinite(endpoint.PositionWorld);
    outEndpoint = endpoint;
    return endpoint.HasEndpoint;
}
// The endpoint of a next-event proposal at receiverWorld that a light subpath could also start from: a finite light's
// position, or for a directional light or the environment the receiver's projection onto its light disk.
ReferenceLightEndpoint MakeLightEndpoint(const ReferenceJob& job,
                                         const ReferenceLightChoice& choice,
                                         const ReferenceIncidentLight& proposal,
                                         math::Vector3 receiverWorld) noexcept
{
    ReferenceLightEndpoint result;
    if (proposal.HasFiniteEndpoint == false)
    {
        if (choice.Kind == ReferenceLightChoiceKind::Environment || IsDirectionalChoice(job, choice) == true)
        {
            static_cast<void>(TryPlaceDistantLightEndpoint(job, proposal.DirectionWorld, {}, &receiverWorld, result));
        }
        return result;
    }
    if (choice.Kind == ReferenceLightChoiceKind::Triangle)
    {
        result.TriangleIndex = job.Scene.Emitters[choice.Index];
        const ReferenceTriangle& triangle = job.Scene.Triangles[result.TriangleIndex];
        result.IsTwoSided = job.Scene.Instances[triangle.Instance].Surface->IsEmissionTwoSided;
        result.NormalWorld = proposal.NormalWorld;
    }
    else if (choice.Kind != ReferenceLightChoiceKind::Analytic)
    {
        return result;
    }
    result.PositionWorld = proposal.PositionWorld;
    result.HasEndpoint = true;
    return result;
}
// Density per steradian of the light subpath's direction from a finite `endpoint`: cosine-weighted about an emissive
// triangle's normal, on its emitting side (each side of a two-sided emitter with probability one half), and uniform
// over the sphere for an analytic light.
float32 EvaluateLightDirectionPdf(const ReferenceLightEndpoint& endpoint, math::Vector3 directionWorld) noexcept
{
    if (endpoint.TriangleIndex == NO_REFERENCE_TRIANGLE)
    {
        return 1 / (SPHERE_SOLID_ANGLE_FACTOR * math::kPiF);
    }
    const float32 cosine = math::Dot(endpoint.NormalWorld, directionWorld);
    if (endpoint.IsTwoSided == true)
    {
        return math::Abs(cosine) / (2 * math::kPiF);
    }
    return cosine > 0 ? cosine / math::kPiF : 0;
}
// Area densities of the light segment's rough vertex y1 under the two strategies, the factors in which their path
// densities differ: the camera's BSDF draw at x (density `bsdfPdf` per steradian), and the light ray from y0. A distant
// light's direction has the same density under both strategies, so only its disk's area density remains.
struct ReferenceLightVertexDensities final
{
    float32 Camera = 0;
    float32 Light = 0;
};
// The light segment's rough vertex y1 with its geometric normal, and the camera vertex x before it with the BSDF
// density per steradian of the direction x -> y1.
struct ReferenceLightVertexGeometry final
{
    math::Vector3 VertexWorld{};
    math::Vector3 VertexNormalWorld{};
    math::Vector3 CameraVertexWorld{};
    float32 BsdfPdf = 0;
};
ReferenceLightVertexDensities EvaluateLightVertexDensities(const ReferenceLightEndpoint& endpoint,
                                                           const ReferenceLightVertexGeometry& geometry) noexcept
{
    const math::Vector3 vertexWorld = geometry.VertexWorld;
    const math::Vector3 vertexNormalWorld = geometry.VertexNormalWorld;
    const math::Vector3 cameraVertexWorld = geometry.CameraVertexWorld;
    const float32 bsdfPdf = geometry.BsdfPdf;
    ReferenceLightVertexDensities result;
    const math::Vector3 lightDeltaWorld = vertexWorld - endpoint.PositionWorld;
    const math::Vector3 cameraDeltaWorld = vertexWorld - cameraVertexWorld;
    const float32 lightDistanceSquared = math::Dot(lightDeltaWorld, lightDeltaWorld);
    const float32 cameraDistanceSquared = math::Dot(cameraDeltaWorld, cameraDeltaWorld);
    if ((endpoint.IsDistant == false && (lightDistanceSquared <= 0 || math::IsFinite(lightDistanceSquared) == false)) ||
        cameraDistanceSquared <= 0 || math::IsFinite(cameraDistanceSquared) == false)
    {
        return result;
    }
    const math::Vector3 cameraDirectionWorld = cameraDeltaWorld / math::Sqrt(cameraDistanceSquared);
    if (endpoint.IsDistant == true)
    {
        result.Light = math::Abs(math::Dot(vertexNormalWorld, endpoint.DirectionWorld)) / endpoint.DiskArea;
    }
    else
    {
        const math::Vector3 lightDirectionWorld = lightDeltaWorld / math::Sqrt(lightDistanceSquared);
        result.Light = EvaluateLightDirectionPdf(endpoint, lightDirectionWorld) *
                       math::Abs(math::Dot(vertexNormalWorld, lightDirectionWorld)) / lightDistanceSquared;
    }
    result.Camera =
        math::Max(bsdfPdf, 0.F) * math::Abs(math::Dot(vertexNormalWorld, cameraDirectionWorld)) / cameraDistanceSquared;
    return result;
}
// Origin of the light ray from `endpoint` along `directionWorld`, past an emissive triangle's rounding error.
math::Vector3 OffsetLightEndpoint(const ReferenceJob& job,
                                  const ReferenceLightEndpoint& endpoint,
                                  math::Vector3 directionWorld) noexcept
{
    return endpoint.TriangleIndex == NO_REFERENCE_TRIANGLE
               ? endpoint.PositionWorld
               : Offset(endpoint.PositionWorld, job.Scene.Triangles[endpoint.TriangleIndex], directionWorld);
}
// Trace the light ray from `endpoint` along `directionWorld` to its first surface.
rhi::RasterStatus TraceLightRay(const ReferenceJob& job,
                                ReferenceCaptureInfo& inoutInfo,
                                const ReferencePath& path,
                                const ReferenceLightEndpoint& endpoint,
                                math::Vector3 directionWorld,
                                rhi::RayResult& outHit) noexcept
{
    const math::Vector3 originWorld = OffsetLightEndpoint(job, endpoint, directionWorld);
    if (math::IsFinite(originWorld) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRayOrigin);
    }
    ++inoutInfo.ClosestQueries;
    if (TraceReferenceOracle(job.Scene,
                             ReferenceRay(originWorld, directionWorld, job.Description.SecondaryDistance),
                             outHit) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
    }
    return rhi::RasterStatus::Ready;
}
// The scene triangle of a closest hit, or NO_REFERENCE_TRIANGLE for a miss or an invalid hit.
usize GetHitTriangle(const ReferenceJob& job, const rhi::RayResult& hit) noexcept
{
    if (hit.Hit != 1 || hit.Instance >= job.Scene.InstanceCount ||
        hit.Primitive >= job.Scene.Instances[hit.Instance].TriangleCount)
    {
        return NO_REFERENCE_TRIANGLE;
    }
    return job.Scene.Instances[hit.Instance].FirstTriangle + hit.Primitive;
}
// ReferenceOpticalLightSampling::WaveTerms: redraw the classical proposal `inoutProposal` of emitter triangle `choice`,
// with density `inoutProbability`, by wave-aware rejection. The model's terms are the single-edge UTD terms of the
// straight connection from the emitter's centroid to `receiverWorld`; when they cannot be collected, or fewer than two
// remain, the classical point stays. The returned density is the classical one times the point's density ratio.
void SampleWaveLightPoint(const ReferenceJob& job,
                          const ReferencePath& path,
                          const ReferenceLightChoice& choice,
                          math::Vector3 receiverWorld,
                          usize lightCount,
                          ReferenceIncidentLight& inoutProposal,
                          float32& inoutProbability) noexcept
{
    if (inoutProposal.HasFailed == true || (inoutProbability > 0) == false)
    {
        return;
    }
    const ReferenceTriangle& emitter = job.Scene.Triangles[job.Scene.Emitters[choice.Index]];
    const math::Vector3d corner0World = WidenReferenceVector(emitter.Positions[0]);
    const math::Vector3d corner1World = WidenReferenceVector(emitter.Positions[1]);
    const math::Vector3d corner2World = WidenReferenceVector(emitter.Positions[2]);
    constexpr float64 CENTROID_WEIGHT = 1.0 / 3;
    const math::Vector3d centroidWorld = (corner0World + corner1World + corner2World) * CENTROID_WEIGHT;
    const math::Vector3d receiverOffsetWorld = WidenReferenceVector(receiverWorld) - centroidWorld;
    const float64 distanceWorld = math::Sqrt(math::Dot(receiverOffsetWorld, receiverOffsetWorld));
    if ((distanceWorld > 0) == false || math::IsFinite(distanceWorld) == false)
    {
        return;
    }
    const float64 wavelengthWorld = GetOpticalWavelengthWorld(job, path);
    WaveSamplingTerms terms;
    if (CollectWaveSamplingTerms(job.Scene,
                                 centroidWorld,
                                 WidenReferenceVector(receiverWorld),
                                 receiverOffsetWorld * (1 / distanceWorld),
                                 distanceWorld,
                                 wavelengthWorld,
                                 terms) != rhi::RasterStatus::Ready)
    {
        return;
    }
    const WaveSamplingModel model =
        MakeWaveSamplingModel(terms, corner0World, corner1World, corner2World, wavelengthWorld);
    if (model.IsRejecting == false)
    {
        return;
    }
    WaveSamplingDraws draws;
    const uint32 firstDimension = LUDUS_REFERENCE_WAVE_SAMPLING_FIRST_DIMENSION + WAVE_SAMPLING_DIMENSIONS * path.Depth;
    for (uint32 index = 0; index < WAVE_SAMPLING_DIMENSIONS; ++index)
    {
        draws.Draws[index] =
            static_cast<float64>(ReferenceRandom(job, path, static_cast<uint16>(firstDimension + index)));
    }
    const math::Vector2 classical = SampleTriangleBarycentric(
        ReferenceRandom(job, path, Dimension(job, path, LUDUS_PATH_RANDOM_INCIDENT_FIRST_SLOT)),
        ReferenceRandom(job, path, Dimension(job, path, LUDUS_PATH_RANDOM_INCIDENT_SECOND_SLOT)));
    const WaveSamplingPoint point =
        SampleWaveSamplingPoint(model,
                                { .B1 = static_cast<float64>(classical.X), .B2 = static_cast<float64>(classical.Y) },
                                draws);
    // The point is used, and its density evaluated, at binary32 like every other light point.
    const math::Vector2 barycentric{static_cast<float32>(point.B1), static_cast<float32>(point.B2)};
    const float64 ratio = EvaluateWaveSamplingDensityRatio(model,
                                                           static_cast<float64>(barycentric.X),
                                                           static_cast<float64>(barycentric.Y));
    inoutProposal = EvaluateTriangleIncidentLight(job, choice.Index, barycentric, receiverWorld);
    inoutProbability = EvaluateSampledLightProbability(job, choice, inoutProposal, receiverWorld, lightCount) *
                       static_cast<float32>(ratio);
}
// Next-event weight at rough vertex `receiverWorld` on triangle `receiverTriangle` against the light-vertex strategy,
// which the camera vertex before it (the path's previous point, sampled by its rough BSDF) could have connected
// through. That strategy reaches this path only when the light ray from the endpoint towards the receiver lands on
// its triangle first, which one closest-hit query decides. A distant light's light ray starts at the receiver's
// projection onto its disk.
rhi::RasterStatus ComputeNextEventWeight(const ReferenceJob& job,
                                         ReferenceCaptureInfo& inoutInfo,
                                         const ReferencePath& path,
                                         const ReferenceLightChoice& choice,
                                         const ReferenceIncidentLight& proposal,
                                         usize receiverTriangle,
                                         math::Vector3 receiverWorld,
                                         math::Vector3 receiverNormalWorld,
                                         float32& outWeight) noexcept
{
    outWeight = 1;
    if (IsBidirectional(job) == false || path.Depth == 0 || path.IsPreviousSpecular == true)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightEndpoint endpoint = MakeLightEndpoint(job, choice, proposal, receiverWorld);
    if (endpoint.HasEndpoint == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightVertexDensities densities =
        EvaluateLightVertexDensities(endpoint,
                                     {
                                         .VertexWorld = receiverWorld,
                                         .VertexNormalWorld = receiverNormalWorld,
                                         .CameraVertexWorld = path.PreviousPoint,
                                         .BsdfPdf = path.PreviousPdf,
                                     });
    if (densities.Light <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    rhi::RayResult hit;
    if (TraceLightRay(job,
                      inoutInfo,
                      path,
                      endpoint,
                      endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                 : ReferenceNormalize(receiverWorld - endpoint.PositionWorld),
                      hit) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (GetHitTriangle(job, hit) == receiverTriangle)
    {
        outWeight = ReferencePowerWeight(densities.Camera, densities.Light);
    }
    return rhi::RasterStatus::Ready;
}
struct ReferenceDirectReceiver final
{
    usize TriangleIndex;
    math::Vector3 PositionWorld;
    math::Vector3 ScatteringNormalWorld;
    math::Vector3 ShadingNormalWorld;
    math::Vector3 ViewDirectionWorld;
    /// A skin exit point: its entry point's view direction rotated into its frame (TransportReferenceSubsurfaceView),
    /// whose Fresnel transmission with each light direction scales the exit's white Lambertian lobe
    /// (ComputeReferenceSubsurfaceTransmission). Zero at every other vertex.
    math::Vector3 SubsurfaceViewWorld{};
    /// ReferenceOpticalPathSampling::BidirectionalLightSubpaths: the camera's density of this vertex given the rough
    /// vertex before it (ComputeCameraForwardDensity).
    float32 CameraForwardDensity = 0;
};
// (numerator / denominator)^2 of two densities, zero when either is not positive.
float32 ComputeSquaredRatio(float32 numerator, float32 denominator) noexcept
{
    if ((numerator > 0) == false || (denominator > 0) == false)
    {
        return 0;
    }
    const float32 ratio = numerator / denominator;
    return ratio * ratio;
}
// The camera's density of the current rough vertex at vertexWorld given the last rough vertex: the BSDF density of the
// direction that left it times the vertex's |cos| with the arriving direction (arrivalCosine), over the squared
// distance for a link without glass. Zero at the first rough vertex.
float32 ComputeCameraForwardDensity(const ReferenceSubpathWeights& weights,
                                    math::Vector3 vertexWorld,
                                    float32 arrivalCosine) noexcept
{
    if (weights.HasLastRough == false)
    {
        return 0;
    }
    float32 density = weights.LinkPdf * arrivalCosine;
    if (weights.IsLinkDirect == true)
    {
        const math::Vector3 deltaWorld = vertexWorld - weights.LastRoughWorld;
        const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
        density = distanceSquared > 0 ? density / distanceSquared : 0;
    }
    return math::IsFinite(density) == true ? density : 0;
}
// The sum G of the squared density ratios of the light strategies that split the path before the current rough vertex,
// for the light side's direction lightSideWorld there: a light subpath through this vertex leaves it along the camera's
// arriving direction (`view`) towards the last rough vertex.
rhi::RasterStatus ComputeCameraSubpathSum(const ReferenceJob& job,
                                          ReferenceCaptureInfo& inoutInfo,
                                          const ReferencePath& path,
                                          const ReferenceBsdf& bsdf,
                                          const ReferenceDirectReceiver& receiver,
                                          math::Vector3 lightSideWorld,
                                          float32& outSum) noexcept
{
    const math::Vector3 shadingNormalWorld = receiver.ShadingNormalWorld;
    const math::Vector3 vertexWorld = receiver.PositionWorld;
    const math::Vector3 viewWorld = receiver.ViewDirectionWorld;
    const ReferenceSubpathWeights& weights = path.SubpathWeights;
    outSum = 0;
    if (weights.HasLastRough == false)
    {
        return rhi::RasterStatus::Ready;
    }
    float32 sum = weights.IsLinkDirect == true ? 1.F : 0.F;
    if (weights.Sum > 0)
    {
        ReferenceBsdfEvaluation reverse;
        if (EvaluateReferenceBsdf(bsdf,
                                  shadingNormalWorld,
                                  lightSideWorld,
                                  viewWorld,
                                  reverse,
                                  MakeMaterialRandomContext(job, path)) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfEvaluation);
        }
        float32 reverseDensity = reverse.Pdf * weights.LastLeaveCosine;
        if (weights.IsLinkDirect == true)
        {
            const math::Vector3 deltaWorld = vertexWorld - weights.LastRoughWorld;
            const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
            reverseDensity = distanceSquared > 0 ? reverseDensity / distanceSquared : 0;
        }
        sum += ComputeSquaredRatio(reverseDensity, weights.LastForwardDensity) * weights.Sum;
    }
    outSum = sum;
    return rhi::RasterStatus::Ready;
}
// Next-event weight at rough camera vertex `receiver` against every light strategy that splits the same path: one
// over one plus the camera sum times the squared ratio of the light ray's density at the receiver to the camera's.
// The light strategies reach this path only when the light ray from the endpoint lands on the receiver's triangle.
rhi::RasterStatus ComputeSubpathNextEventWeight(const ReferenceJob& job,
                                                ReferenceCaptureInfo& inoutInfo,
                                                const ReferencePath& path,
                                                const ReferenceLightChoice& choice,
                                                const ReferenceIncidentLight& proposal,
                                                const ReferenceBsdf& bsdf,
                                                const ReferenceDirectReceiver& receiver,
                                                float32& outWeight) noexcept
{
    outWeight = 1;
    float32 sum = 0;
    if (ComputeCameraSubpathSum(job, inoutInfo, path, bsdf, receiver, proposal.DirectionWorld, sum) !=
        rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (sum <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightEndpoint endpoint = MakeLightEndpoint(job, choice, proposal, receiver.PositionWorld);
    if (endpoint.HasEndpoint == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightVertexDensities densities =
        EvaluateLightVertexDensities(endpoint,
                                     {
                                         .VertexWorld = receiver.PositionWorld,
                                         .VertexNormalWorld = receiver.ScatteringNormalWorld,
                                         .CameraVertexWorld = path.PreviousPoint,
                                         .BsdfPdf = 0,
                                     });
    if (densities.Light <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    if (receiver.CameraForwardDensity <= 0)
    {
        outWeight = 0;
        return rhi::RasterStatus::Ready;
    }
    rhi::RayResult hit;
    if (TraceLightRay(job,
                      inoutInfo,
                      path,
                      endpoint,
                      endpoint.IsDistant == true ? endpoint.DirectionWorld
                                                 : ReferenceNormalize(receiver.PositionWorld - endpoint.PositionWorld),
                      hit) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (GetHitTriangle(job, hit) == receiver.TriangleIndex)
    {
        outWeight = 1 / (1 + ComputeSquaredRatio(densities.Light, receiver.CameraForwardDensity) * sum);
    }
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus QueueDirectContribution(const ReferenceJob& job,
                                          ReferenceCaptureInfo& inoutInfo,
                                          ReferencePath& inoutPath,
                                          const ReferenceTriangle& triangle,
                                          const ReferenceBsdf& bsdf,
                                          const ReferenceDirectReceiver& receiver,
                                          const ReferenceLightChoice& choice,
                                          const ReferenceIncidentLight& proposal,
                                          float32 lightProbability,
                                          ReferencePathTraceRecorder* recorderOrNull = nullptr) noexcept
{
    const float32 cosine = math::Dot(receiver.ShadingNormalWorld, proposal.DirectionWorld);
    if ((lightProbability > 0 && Positive(proposal.Radiance) == true && cosine > 0 &&
         math::Dot(receiver.ScatteringNormalWorld, proposal.DirectionWorld) > 0) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    ReferenceBsdfEvaluation evaluation;
    if (EvaluateReferenceBsdf(bsdf,
                              receiver.ShadingNormalWorld,
                              receiver.ViewDirectionWorld,
                              proposal.DirectionWorld,
                              evaluation,
                              MakeMaterialRandomContext(job, inoutPath)) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidBsdfEvaluation);
    }
    if (receiver.SubsurfaceViewWorld != math::Vector3{})
    {
        evaluation.Value = evaluation.Value * ComputeReferenceSubsurfaceTransmission(receiver.SubsurfaceViewWorld,
                                                                                     proposal.DirectionWorld);
    }
    const float32 weight = proposal.IsDelta == true || job.Description.OpticalWavelengthWorld > 0
                               ? 1
                               : ReferencePowerWeight(lightProbability, evaluation.Pdf);
    math::Vector3 contribution =
        math::Hadamard(inoutPath.Throughput,
                       math::Hadamard(ProjectReferenceSpectrum(inoutPath, evaluation.Value),
                                      ProjectReferenceSpectrum(inoutPath, proposal.Radiance))) *
        (cosine * weight / lightProbability);
    // The conducting edge model's connection may polarize: its measurement waits for the connection (QueueShadow).
    WavePolarization lit = inoutPath.Polarization;
    const bool isMeasuredAfterConnection = IsPolarimetric(job) == true && IsConductingEdge(job) == true;
    if (IsPolarimetric(job) == true)
    {
        ScatterReferenceBsdfPolarization(lit,
                                         bsdf,
                                         receiver.ShadingNormalWorld,
                                         receiver.ViewDirectionWorld,
                                         proposal.DirectionWorld,
                                         evaluation.Value);
        if (isMeasuredAfterConnection == false)
        {
            contribution = contribution * MeasureReferenceEmission(job, lit);
        }
    }
    if (ValidContribution(contribution) == false)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidDirectContribution);
    }
    if (Positive(contribution) == true && IsBidirectional(job) == true)
    {
        float32 nextEventWeight = 1;
        if (ComputeNextEventWeight(job,
                                   inoutInfo,
                                   inoutPath,
                                   choice,
                                   proposal,
                                   receiver.TriangleIndex,
                                   receiver.PositionWorld,
                                   receiver.ScatteringNormalWorld,
                                   nextEventWeight) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        contribution = contribution * nextEventWeight;
    }
    if (Positive(contribution) == true && HasLightSubpaths(job) == true)
    {
        float32 nextEventWeight = 1;
        if (ComputeSubpathNextEventWeight(job,
                                          inoutInfo,
                                          inoutPath,
                                          choice,
                                          proposal,
                                          bsdf,
                                          receiver,
                                          nextEventWeight) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        contribution = contribution * nextEventWeight;
    }
    if (Positive(contribution) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    ReferenceShadowTraceMeta traceMeta;
    const ReferenceShadowTraceMeta* traceMetaOrNull = nullptr;
    if (recorderOrNull != nullptr)
    {
        traceMeta = MakeLightChoiceTraceMeta(job, choice, contribution);
        traceMetaOrNull = &traceMeta;
    }
    return QueueShadow(job,
                       inoutInfo,
                       inoutPath,
                       triangle,
                       receiver.PositionWorld,
                       proposal,
                       contribution,
                       isMeasuredAfterConnection == true ? &lit : nullptr,
                       recorderOrNull,
                       traceMetaOrNull);
}
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th ed.,
// §§12.3 and 12.6, https://pbr-book.org/4ed/Light_Sources/Distant_Lights and
// https://pbr-book.org/4ed/Light_Sources/Light_Sampling. Connect to a distant light along its
// fixed incident direction. Estimate directional and remaining sources as disjoint sums.
// Draw one of the directional lights that ReferenceLightSampling::SeparateDirectional samples apart, at `dimension`.
ReferenceLightChoice
SelectDirectionalLightAt(const ReferenceJob& job, const ReferencePath& path, uint16 dimension) noexcept
{
    uint32 selected = 0;
    if (job.DirectionalLightCount > 1 &&
        math::TrySampleBounded(job.Key, {path.Pixel, path.Sample, dimension}, job.DirectionalLightCount, selected) !=
            math::MathStatus::Success)
    {
        return {ReferenceLightChoiceKind::Invalid};
    }
    return {ReferenceLightChoiceKind::Analytic, selected, 1 / static_cast<float32>(job.DirectionalLightCount)};
}
ReferenceLightChoice SelectDirectionalLight(const ReferenceJob& job, const ReferencePath& path) noexcept
{
    return SelectDirectionalLightAt(job,
                                    path,
                                    static_cast<uint16>(LUDUS_REFERENCE_DIRECTIONAL_FIRST_DIMENSION + path.Depth));
}
// ResampledProjectedSolidAngle: the emissive branch of the light draw at `point`. Each technique's sample that the
// BSDF and the receiver's geometric side admit queues one shadow ray.
rhi::RasterStatus SampleResampledEmitter(const ReferenceJob& job,
                                         ReferenceCaptureInfo& inoutInfo,
                                         ReferencePath& inoutPath,
                                         const ReferenceTriangle& triangle,
                                         math::Vector3 geometricNormalWorld,
                                         const ReferenceBsdf& bsdf,
                                         math::Vector3 normalWorld,
                                         math::Vector3 viewWorld,
                                         const ReferenceReceiverFrame& frame,
                                         float32 emissiveCategoryProbability,
                                         ReferenceTargetTotal& inoutTargetTotal,
                                         ReferencePathTraceRecorder* recorderOrNull = nullptr) noexcept
{
    ReferencePath& path = inoutPath;
    ReferenceResampledLight light;
    if (SampleReferenceResampledLight(job,
                                      path.Pixel,
                                      path.Sample,
                                      path.Depth,
                                      frame,
                                      emissiveCategoryProbability,
                                      inoutTargetTotal,
                                      light) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
    }
    if (light.HasSelection == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceTriangle& emitter = job.Scene.Triangles[light.TriangleIndex];
    // A receiver lies on its own triangle, which subtends no projected solid angle there and gets no light from it, as
    // UniformArea's geometry term gives. Rounding can leave the hit point just in front of an emissive receiver, where
    // the triangle would fill the hemisphere; shadow rays skip their source triangle, so drop that selection here.
    if (&emitter == &triangle)
    {
        return rhi::RasterStatus::Ready;
    }
    for (const ReferenceResampledLightSample& sample : light.Samples)
    {
        if (ValidContribution(sample.Radiance) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
        }
        const float32 cosine = math::Dot(normalWorld, sample.DirectionWorld);
        if (sample.HasSample == false || Positive(sample.Radiance) == false || cosine <= 0 ||
            math::Dot(geometricNormalWorld, sample.DirectionWorld) <= 0)
        {
            continue;
        }
        ReferenceBsdfEvaluation evaluation;
        if (EvaluateReferenceBsdf(bsdf,
                                  normalWorld,
                                  viewWorld,
                                  sample.DirectionWorld,
                                  evaluation,
                                  MakeMaterialRandomContext(job, path)) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfEvaluation);
        }
        const float32 weight = sample.TechniqueWeight * ReferencePowerWeight(sample.LightDensity, evaluation.Pdf);
        const math::Vector3 contribution =
            math::Hadamard(path.Throughput, math::Hadamard(evaluation.Value, sample.Radiance)) *
            (cosine * weight / sample.TechniqueDensity * light.ContributionScale);
        if (ValidContribution(contribution) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidDirectContribution);
        }
        if (Positive(contribution) == false)
        {
            continue;
        }
        ReferenceIncidentLight proposal;
        proposal.DirectionWorld = sample.DirectionWorld;
        proposal.Radiance = sample.Radiance;
        proposal.PositionWorld = sample.PointWorld;
        proposal.ErrorWorld = emitter.Error;
        proposal.NormalWorld = emitter.GeometricNormal;
        proposal.Distance = sample.DistanceWorld;
        proposal.HasFiniteEndpoint = true;
        ReferenceShadowTraceMeta traceMeta;
        const ReferenceShadowTraceMeta* traceMetaOrNull = nullptr;
        if (recorderOrNull != nullptr)
        {
            traceMeta.LightKind = ReferencePathLightKind::EmissiveTriangle;
            traceMeta.EmitterIndex = light.TriangleIndex;
            if (emitter.Instance < job.Scene.InstanceCount)
            {
                traceMeta.EmitterSourceId = job.Scene.Instances[emitter.Instance].SourceId;
            }
            traceMeta.PendingRadiance = contribution;
            traceMetaOrNull = &traceMeta;
        }
        const rhi::RasterStatus queued = QueueShadow(job,
                                                     inoutInfo,
                                                     path,
                                                     triangle,
                                                     frame.PositionWorld,
                                                     proposal,
                                                     contribution,
                                                     nullptr,
                                                     recorderOrNull,
                                                     traceMetaOrNull);
        if (queued != rhi::RasterStatus::Ready)
        {
            return queued;
        }
    }
    return rhi::RasterStatus::Ready;
}
// Attenuate the segment the path just traced, from its ray origin to the hit or the end of its range. The
// primary segment first derives the camera's medium from all crossings along its ray.
// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF
// 45(2), e70322 (2026), Sections 3, 4.2 and 5.2, https://doi.org/10.1111/cgf.70322 : a smooth Fresnel interface is a
// region-to-region interaction that carries the incident field on (their Eqs. 9 and 13), while a rough statistical
// surface scatters in expectation, which the classical BSDF evaluates. Glass events therefore relay a light's coherent
// connection instead of ending it; the next rough vertex squares it. This relay is an original implementation.
// Field of the light's connection from sourceWorld, relayed through the chain's glass events to its receiver, divided
// by the unobstructed field of the same chain. Ready with outIsAdmitted false rejects the chain's media.
rhi::RasterStatus EvaluateOpticalRelay(const ReferenceJob& job,
                                       const ReferencePath& path,
                                       const ReferenceOpticalRelay& relay,
                                       math::Vector3 sourceWorld,
                                       bool& outIsAdmitted,
                                       WavePolarizedField& outField) noexcept
{
    outIsAdmitted = false;
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
    {
        return rhi::RasterStatus::Ready;
    }
    WaveConnectionChain chain;
    if (TryMakeWaveRelayChain(relay, sourceWorld, chain) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    outIsAdmitted = true;
    return EvaluateOpticalChain(job, path, chain, outField);
}
// Field of the environment's connection in the unit direction towardLightWorld, along which the relay's last camera
// segment escaped, relayed back through the glass events (EvaluateOpticalDistantConnection declares its source). Its
// declared coherence width tilts the direction by the relay coherence slot of the glass vertex the segment left.
rhi::RasterStatus EvaluateDistantOpticalRelay(const ReferenceJob& job,
                                              const ReferencePath& path,
                                              const ReferenceOpticalRelay& relay,
                                              math::Vector3 towardLightWorld,
                                              bool& outIsAdmitted,
                                              WavePolarizedField& outField) noexcept
{
    outIsAdmitted = false;
    if (relay.HasConflict == true || relay.SegmentCount < 2 || relay.SegmentCount > LUDUS_WAVE_CONNECTION_LEGS)
    {
        return rhi::RasterStatus::Ready;
    }
    const math::Vector3d towardWorld = WidenReferenceVector(towardLightWorld);
    const float64 lengthWorld = math::Sqrt(math::Dot(towardWorld, towardWorld));
    WaveConnectionChain chain;
    if (lengthWorld <= 0 || math::IsFinite(lengthWorld) == false || path.Depth == 0 ||
        TryMakeDistantWaveRelayChain(job.Scene,
                                     relay,
                                     SampleReferenceCoherenceDirection(
                                         job,
                                         path,
                                         job.Description.EnvironmentCoherenceWidthMeters,
                                         towardWorld * (1 / lengthWorld),
                                         GetReferenceCoherenceDimension(path.Depth - 1, ReferenceCoherenceSlot::Relay)),
                                     GetOpticalWavelengthWorld(job, path),
                                     chain) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    outIsAdmitted = true;
    return EvaluateOpticalChain(job, path, chain, outField);
}
// The power of a relayed connection, or its recorded failure: an operator failure records its cause and a relay whose
// media disagree records OpticalInterface.
rhi::RasterStatus ResolveOpticalRelayTransmission(ReferenceCaptureInfo& inoutInfo,
                                                  const ReferencePath& path,
                                                  rhi::RasterStatus status,
                                                  bool isAdmitted,
                                                  const WavePolarizedField& field,
                                                  ReferenceOpticalTransmission& outTransmission) noexcept
{
    if (status == rhi::RasterStatus::Ready && isAdmitted == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::OpticalInterface);
    }
    return ResolveOpticalTransmission(inoutInfo, path, status, field, outTransmission);
}
// --- Single scattering in a homogeneous medium -------------------------------------------------------------------
// Thanks to Julian Fong, Magnus Wrenninge, Christopher Kulla and Ralf Habel, "Production Volume Rendering", SIGGRAPH
// 2017 course, section 3.6, https://doi.org/10.1145/3084873.3084907, for the single-scattering estimator: one
// distance-sampled scattering event on a camera segment, attenuated toward the camera and toward the light, with
// next-event estimation of the in-scattered light and the phase function. Here every camera and continuation segment
// through the medium draws one event, uniformly in distance over the span between its first and last boundary crossing,
// and paths never continue from it: the estimate is the declared single-scattering integral of renderer-systems.md
// ("Homogeneous single-scattering medium reference"). renderer_reference.slang and renderer_reference_transport.luslh
// repeat it. The phase function is the medium's WavePhaseModel (wave_polarization.cpp owns its attribution); a
// polarimetric capture scatters the measurement through its Mueller matrix, in the frames of the scattering plane that
// holds the light's propagation and the path's (ScatterWavePhasePolarization).
// Dimension `slot` of the medium scattering event on the segment that ends at the path's current vertex.
uint16 MediumDimension(const ReferencePath& path, uint32 slot) noexcept
{
    return static_cast<uint16>(LUDUS_REFERENCE_MEDIUM_FIRST_DIMENSION +
                               LUDUS_REFERENCE_MEDIUM_DIMENSIONS * static_cast<uint32>(path.Depth) + slot);
}
// Queue the visibility segment of one light contribution scattered at pointWorld inside the medium. The segment starts
// at the event itself, which lies on no surface, and is attenuated by the medium up to the light.
rhi::RasterStatus QueueMediumShadow(const ReferenceJob& job,
                                    ReferenceCaptureInfo& inoutInfo,
                                    ReferencePath& inoutPath,
                                    math::Vector3 pointWorld,
                                    const ReferenceIncidentLight& proposal,
                                    math::Vector3 contribution) noexcept
{
    ReferencePath& path = inoutPath;
    math::Vector3 direction = proposal.DirectionWorld;
    float32 distance = proposal.Distance;
    if (proposal.HasFiniteEndpoint == true)
    {
        math::Vector3 endWorld = proposal.PositionWorld;
        if (proposal.IsDelta == false &&
            math::TryOffsetRayOrigin({proposal.PositionWorld, proposal.ErrorWorld, proposal.NormalWorld, -direction},
                                     endWorld) != math::MathStatus::Success)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
        }
        const math::Vector3 delta = endWorld - pointWorld;
        distance = math::Length(delta);
        if (distance <= 0 || math::IsFinite(distance) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
        }
        direction = delta / distance;
        distance = math::NextFloatDown(distance);
    }
    // The event's inside count follows from every crossing of the light ray, so rounding of the event point near the
    // boundary cannot leave the count outside {0, 1}.
    uint32 inside = 0;
    math::Vector3 transmittance{1, 1, 1};
    if (AttenuateReferenceMediumSegment(job.Medium, {pointWorld, direction}, distance, true, inside, transmittance) ==
        false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidMediumCrossing);
    }
    if (job.Description.OpticalWavelengthWorld > 0)
    {
        // A volume event ends coherence as a rough vertex does: the light connects to the event optically, and the
        // medium attenuates the connection along its straight segment.
        const ReferenceLightSegment segment
        {
            .StartWorld = pointWorld,
            .EndWorld = pointWorld + direction * distance,
            .DirectionWorld = direction,
            .Distance = distance,
            .CoherenceWidthWorld = proposal.CoherenceWidthWorld,
        };
        ReferenceOpticalTransmission transmission;
        const rhi::RasterStatus status =
            proposal.HasFiniteEndpoint == true
                ? EvaluateOpticalLightConnection(job, inoutInfo, path, segment, transmission)
                : EvaluateOpticalDistantConnection(job,
                                                   inoutInfo,
                                                   path,
                                                   segment,
                                                   ReferenceCoherenceSlot::NextEvent,
                                                   transmission);
        if (status != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        AddTransport(path, math::Hadamard(contribution, transmittance) * transmission.Power, path.Depth, false);
        ++inoutInfo.VisibilityQueries;
        return rhi::RasterStatus::Ready;
    }
    LUDUS_ASSERT(path.ShadowCount < REFERENCE_MAX_SHADOWS_PER_VERTEX);
    rhi::RayInput& shadow = path.Shadows[path.ShadowCount];
    shadow = ReferenceRay(pointWorld,
                          direction,
                          proposal.HasFiniteEndpoint == true && proposal.IsDelta == false
                              ? ComputeSurfaceEndpointLimit(distance)
                              : distance);
    shadow.VisibilityOnly = 1;
    PreparePaneWalk(job, proposal, path.ShadowCount, path);
    path.PendingDirects[path.ShadowCount] = ResolveReferenceSpectrum(path, math::Hadamard(contribution, transmittance));
    ++path.ShadowCount;
    path.DirectDepth = path.Depth;
    return rhi::RasterStatus::Ready;
}
// One medium scattering event: its position, the direction of the path segment that holds it, and the weight of its
// light samples, which holds the path's throughput, the transmittance to the event, the scattering coefficient and the
// inverse distance density.
struct ReferenceMediumEvent final
{
    math::Vector3 PointWorld;
    math::Vector3 PathDirectionWorld;
    math::Vector3 Weight;
};
// Estimate the light that one light proposal scatters at the event toward the path; the phase function and a
// polarimetric capture's measurement follow from the light's direction and the path's. A proposal without radiance
// or probability queues nothing.
rhi::RasterStatus QueueMediumLight(const ReferenceJob& job,
                                   ReferenceCaptureInfo& inoutInfo,
                                   ReferencePath& inoutPath,
                                   const ReferenceMediumEvent& event,
                                   const ReferenceIncidentLight& proposal,
                                   float32 lightProbability) noexcept
{
    if (proposal.HasFailed == true || math::IsFinite(lightProbability) == false || lightProbability < 0 ||
        ValidContribution(proposal.Radiance) == false)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidLightSample);
    }
    if (lightProbability <= 0 || Positive(proposal.Radiance) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // The light propagates along -DirectionWorld and leaves toward the camera along -pathDirectionWorld, so the
    // cosine of the scattering angle is their dot product.
    const float32 phase =
        EvaluateWavePhase(job.Medium.Phase,
                          math::Clamp(math::Dot(proposal.DirectionWorld, event.PathDirectionWorld), -1.F, 1.F));
    math::Vector3 contribution = math::Hadamard(event.Weight, proposal.Radiance) * (phase / lightProbability);
    if (IsPolarimetric(job) == true)
    {
        WavePolarization lit = inoutPath.Polarization;
        ScatterWavePhasePolarization(lit, -proposal.DirectionWorld, job.Medium.Phase);
        contribution = contribution * MeasureReferenceEmission(job, lit);
    }
    if (ValidContribution(contribution) == false)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidDirectContribution);
    }
    return QueueMediumShadow(job, inoutInfo, inoutPath, event.PointWorld, proposal, contribution);
}
// Draw the single-scattering event of the path's traced segment over [0, lengthWorld] and queue its light samples.
// Runs before the segment's transmittance multiplies the throughput.
rhi::RasterStatus QueueMediumScattering(const ReferenceJob& job,
                                        ReferenceCaptureInfo& inoutInfo,
                                        ReferencePath& inoutPath,
                                        float32 lengthWorld) noexcept
{
    ReferencePath& path = inoutPath;
    const ReferenceMediumRay ray{ReferenceOrigin(path.Ray), ReferenceDirection(path.Ray)};
    ReferenceMediumSpan span;
    if (FindReferenceMediumSpan(job.Medium, ray, lengthWorld, path.Depth == 0, path.MediumInside, span) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidMediumCrossing);
    }
    const float32 spanWorld = span.EndWorld - span.StartWorld;
    if (spanWorld <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    const float32 eventWorld =
        span.StartWorld +
        ReferenceRandom(job, path, MediumDimension(path, LUDUS_REFERENCE_MEDIUM_DISTANCE_SLOT)) * spanWorld;
    uint32 inside = span.StartInside;
    math::Vector3 transmittance{1, 1, 1};
    if (AttenuateReferenceMediumSegment(job.Medium, ray, eventWorld, false, inside, transmittance) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidMediumCrossing);
    }
    if (inside == 0)
    {
        return rhi::RasterStatus::Ready; // The event fell between two pieces of the medium.
    }
    const math::Vector3 pointWorld = ray.OriginWorld + ray.DirectionWorld * eventWorld;
    // The uniform distance density is 1 / spanWorld.
    const ReferenceMediumEvent event
    {
        .PointWorld = pointWorld,
        .PathDirectionWorld = ray.DirectionWorld,
        .Weight =
            math::Hadamard(math::Hadamard(path.Throughput, transmittance), job.Medium.ScatteringPerWorld) * spanWorld,
    };
    if (job.DirectionalLightCount != 0)
    {
        const ReferenceLightChoice directionalChoice =
            SelectDirectionalLightAt(job, path, MediumDimension(path, LUDUS_REFERENCE_MEDIUM_DIRECTIONAL_SLOT));
        if (directionalChoice.Kind == ReferenceLightChoiceKind::Invalid)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
        }
        const ReferenceIncidentLight directional =
            EvaluateAnalyticIncidentLightAt(job,
                                            path,
                                            GetOrderedReferenceLight(job, directionalChoice.Index),
                                            pointWorld,
                                            MediumDimension(path, LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT));
        const rhi::RasterStatus queued =
            QueueMediumLight(job, inoutInfo, path, event, directional, directionalChoice.SelectionPmf);
        if (queued != rhi::RasterStatus::Ready)
        {
            return queued;
        }
    }
    const usize lights = GetReferenceLightCount(job);
    const ReferenceLightChoice choice =
        SelectReferenceLightAt(job,
                               path,
                               lights,
                               {
                                   .Selection = MediumDimension(path, LUDUS_REFERENCE_MEDIUM_SELECTION_SLOT),
                                   .Emitter = MediumDimension(path, LUDUS_REFERENCE_MEDIUM_EMITTER_SLOT),
                                   .CanResample = false,
                               });
    if (choice.Kind == ReferenceLightChoiceKind::Invalid)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
    }
    if (choice.Kind == ReferenceLightChoiceKind::None)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceIncidentLight proposal =
        SampleReferenceIncidentLightAt(job,
                                       path,
                                       choice,
                                       pointWorld,
                                       {
                                           .First = MediumDimension(path, LUDUS_REFERENCE_MEDIUM_INCIDENT_FIRST_SLOT),
                                           .Second = MediumDimension(path, LUDUS_REFERENCE_MEDIUM_INCIDENT_SECOND_SLOT),
                                           .DiskFirst = MediumDimension(path, LUDUS_REFERENCE_MEDIUM_DISK_FIRST_SLOT),
                                       });
    return QueueMediumLight(job,
                            inoutInfo,
                            path,
                            event,
                            proposal,
                            EvaluateSampledLightProbability(job, choice, proposal, pointWorld, lights));
}
rhi::RasterStatus AttenuateTracedSegment(const ReferenceJob& job,
                                         ReferenceCaptureInfo& inoutInfo,
                                         ReferencePath& inoutPath,
                                         float32 lengthWorld) noexcept
{
    if (HasReferenceMedium(job.Medium) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    if (IsReferenceMediumScattering(job.Medium) == true &&
        QueueMediumScattering(job, inoutInfo, inoutPath, lengthWorld) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    math::Vector3 transmittance{1, 1, 1};
    if (AttenuateReferenceMediumSegment(job.Medium,
                                        {ReferenceOrigin(inoutPath.Ray), ReferenceDirection(inoutPath.Ray)},
                                        lengthWorld,
                                        inoutPath.Depth == 0,
                                        inoutPath.MediumInside,
                                        transmittance) == false)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidMediumCrossing);
    }
    inoutPath.Throughput = math::Hadamard(inoutPath.Throughput, transmittance);
    return rhi::RasterStatus::Ready;
}
// Material inputs of a surface point: the shading normal, mirrored to the viewer's side, and the BSDF of
// PrepareReferenceVertex.
struct ReferenceSurfacePoint final
{
    math::Vector3 ShadingNormalWorld{};
    ReferenceBsdf Bsdf{};
};
// Prepare the shading normal and BSDF at `barycentric` on `triangle`, whose oriented geometric normal is
// `geometricNormal`, for a viewer behind that normal when isBackFace. Failure records InvalidSurfaceParameters.
rhi::RasterStatus PrepareReferenceSurface(const ReferenceJob& job,
                                          ReferenceCaptureInfo& inoutInfo,
                                          const ReferencePath& path,
                                          const ReferenceInstance& instance,
                                          const ReferenceTriangle& triangle,
                                          math::Vector2 barycentric,
                                          math::Vector3 geometricNormal,
                                          bool isBackFace,
                                          ReferenceSurfacePoint& outSurface) noexcept
{
    const ReferenceSurfaceData& surface = *instance.Surface;
    const float32 u = barycentric.X;
    const float32 v = barycentric.Y;
    // Corner normals on both sides of the face can cancel; pbrt-v4 then shades with the geometric normal.
    math::Vector3 normal = geometricNormal;
    static_cast<void>(math::TryNormalize(InterpolateReferenceShadingNormal(triangle, u, v), normal));
    math::Vector4 texel = SampleReferenceTexture(instance, Uv(triangle, u, v));
    if (surface.AreAuthoredInputsEnabled == true)
    {
        const math::Vector4 color = InterpolateReferenceColor(triangle, u, v);
        texel = math::Hadamard(texel, color);
    }
    ReferenceBsdf bsdf = surface.Bsdf;
    bsdf.ProgramOrNull = &surface.Program;
    bsdf.BaseColor = math::Hadamard({texel.X, texel.Y, texel.Z}, bsdf.BaseColor);
    if (surface.HasSurfaceMap)
    {
        SurfaceParameters parameters;
        if (DecodeSurfaceParameters(SampleReferenceSurfaceMap(instance, Uv(triangle, u, v)),
                                    bsdf.Metallic,
                                    bsdf.Roughness,
                                    surface.NormalScale,
                                    parameters) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidSurfaceParameters);
        }
        bsdf.Metallic = parameters.Metallic;
        bsdf.Roughness = parameters.Roughness;
        normal = ApplyReferenceNormal(triangle, surface, normal, parameters.NormalTangent, u, v);
    }
    if (isBackFace == true)
    {
        normal = -normal;
    }
    // A dielectric's medium lies behind its oriented front side; viewed from the back, the ray is inside.
    bsdf.IsViewerInside = isBackFace;
    // A spectral path refracts at its own wavelength's index; RGB transport (zero) uses n_d.
    bsdf.WavelengthNanometers = path.WavelengthNanometers;
    bsdf.Profile = job.Description.MaterialProfile;
    bsdf.VisibleNormalProposal = job.Description.VisibleNormalProposal;
    if (content::scene_format::UsesDirectionalGgx(bsdf.Scattering) == true)
    {
        bsdf.TangentWorld = InterpolateReferenceTangent(triangle, barycentric);
    }
    outSurface.ShadingNormalWorld = normal;
    outSurface.Bsdf = bsdf;
    return rhi::RasterStatus::Ready;
}
// The vertex at which a surface hit scatters light: the hit itself, or the exit point of a skin subsurface event.
struct ReferenceScatteringVertex final
{
    usize TriangleIndex = 0;
    math::Vector3 PositionWorld{};
    math::Vector3 ScatteringNormalWorld{};
    math::Vector3 ViewDirectionWorld{};
    ReferenceSurfacePoint Material{};
    /// The transported entry view at a skin exit point (ReferenceDirectReceiver::SubsurfaceViewWorld); zero otherwise.
    math::Vector3 SubsurfaceViewWorld{};
};
// Dimension `slot` of the subsurface event at the path's depth (renderer_reference_layout.h).
uint16 SubsurfaceDimension(const ReferencePath& path, uint32 slot) noexcept
{
    return static_cast<uint16>(LUDUS_REFERENCE_SUBSURFACE_FIRST_DIMENSION +
                               LUDUS_REFERENCE_SUBSURFACE_DIMENSIONS * path.Depth + slot);
}
// The subsurface event of a front-facing hit on a positive-distance skin material (reference_subsurface.h). With
// probability LUDUS_REFERENCE_SUBSURFACE_EVENT_PROBABILITY the light enters, travels through the material to an exit
// point of the same connected region and leaves it through a white Lambertian lobe scaled by the Fresnel transmission
// of the entry view, rotated into the exit's frame; the vertex then lights and continues from the exit point at the
// same depth. Otherwise the hit
// scatters by its surface lobes, whose diffuse term keeps only the channels without a scattering distance. A
// zero-distance channel therefore keeps the metallic/roughness diffuse lobe, and a zero distance is that material.
// Ready with outIsNull true ends the path without a contribution.
rhi::RasterStatus ScatterReferenceSubsurface(const ReferenceJob& job,
                                             ReferenceCaptureInfo& inoutInfo,
                                             ReferencePath& inoutPath,
                                             const ReferenceInstance& instance,
                                             ReferenceScatteringVertex& inoutVertex,
                                             bool& outIsNull) noexcept
{
    constexpr float32 EVENT_PROBABILITY = static_cast<float32>(LUDUS_REFERENCE_SUBSURFACE_EVENT_PROBABILITY);
    outIsNull = false;
    const math::Vector3 distanceWorld = instance.Surface->SubsurfaceDistanceWorld;
    ReferenceBsdf& entryBsdf = inoutVertex.Material.Bsdf;
    if (ReferenceRandom(job, inoutPath, SubsurfaceDimension(inoutPath, LUDUS_REFERENCE_SUBSURFACE_EVENT_SLOT)) >=
        EVENT_PROBABILITY)
    {
        inoutPath.Throughput = inoutPath.Throughput / (1 - EVENT_PROBABILITY);
        entryBsdf.BaseColor = {distanceWorld.X > 0 ? 0 : entryBsdf.BaseColor.X,
                               distanceWorld.Y > 0 ? 0 : entryBsdf.BaseColor.Y,
                               distanceWorld.Z > 0 ? 0 : entryBsdf.BaseColor.Z};
        return rhi::RasterStatus::Ready;
    }
    inoutPath.Throughput = inoutPath.Throughput / EVENT_PROBABILITY;
    const ReferenceSubsurfaceEntry entry
    {
        .Triangle = static_cast<uint32>(inoutVertex.TriangleIndex),
        .PositionWorld = inoutVertex.PositionWorld,
        .NormalWorld = inoutVertex.ScatteringNormalWorld,
        .DistanceWorld = distanceWorld,
        .Albedo = entryBsdf.BaseColor,
    };
    const auto random = [&job, &inoutPath](uint32 slot) noexcept {
        return ReferenceRandom(job, inoutPath, SubsurfaceDimension(inoutPath, slot));
    };
    const ReferenceSubsurfaceRandom draws
    {
        .Axis = random(LUDUS_REFERENCE_SUBSURFACE_AXIS_SLOT),
        .Channel = random(LUDUS_REFERENCE_SUBSURFACE_CHANNEL_SLOT),
        .Component = random(LUDUS_REFERENCE_SUBSURFACE_COMPONENT_SLOT),
        .Radius = random(LUDUS_REFERENCE_SUBSURFACE_RADIUS_SLOT),
        .Angle = random(LUDUS_REFERENCE_SUBSURFACE_ANGLE_SLOT),
        .Hit = random(LUDUS_REFERENCE_SUBSURFACE_HIT_SLOT),
    };
    const ReferenceSubsurfaceExit subsurfaceExit = SampleReferenceSubsurfaceExit(job.Scene, entry, draws);
    switch (subsurfaceExit.Outcome)
    {
        case ReferenceSubsurfaceOutcome::Exit:
            break;
        case ReferenceSubsurfaceOutcome::Null:
            ++inoutInfo.NullBsdfSamples;
            outIsNull = true;
            return rhi::RasterStatus::Ready;
        case ReferenceSubsurfaceOutcome::CapacityExceeded:
            return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::TraversalCapacityExceeded);
        case ReferenceSubsurfaceOutcome::Invalid:
            return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidBsdfSample);
    }
    inoutPath.Throughput = math::Hadamard(inoutPath.Throughput, subsurfaceExit.Weight);
    if (ValidContribution(inoutPath.Throughput) == false)
    {
        return FailReferencePath(inoutInfo, inoutPath, ReferenceFailure::InvalidThroughput);
    }
    const ReferenceTriangle& exitTriangle = job.Scene.Triangles[subsurfaceExit.Hit.Triangle];
    const math::Vector3 geometricNormal =
        OrientReferenceGeometricNormal(exitTriangle, subsurfaceExit.Hit.U, subsurfaceExit.Hit.V);
    ReferenceSurfacePoint exitMaterial;
    if (PrepareReferenceSurface(job,
                                inoutInfo,
                                inoutPath,
                                job.Scene.Instances[exitTriangle.Instance],
                                exitTriangle,
                                {subsurfaceExit.Hit.U, subsurfaceExit.Hit.V},
                                geometricNormal,
                                false,
                                exitMaterial) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    inoutVertex.SubsurfaceViewWorld = TransportReferenceSubsurfaceView(inoutVertex.ViewDirectionWorld,
                                                                       inoutVertex.ScatteringNormalWorld,
                                                                       geometricNormal);
    inoutVertex.TriangleIndex = subsurfaceExit.Hit.Triangle;
    inoutVertex.PositionWorld = subsurfaceExit.PositionWorld;
    inoutVertex.ScatteringNormalWorld = geometricNormal;
    // The white Lambertian lobe ignores the view; its own normal keeps the lobe's view test satisfied.
    inoutVertex.ViewDirectionWorld = exitMaterial.ShadingNormalWorld;
    inoutVertex.Material.ShadingNormalWorld = exitMaterial.ShadingNormalWorld;
    inoutVertex.Material.Bsdf = exitMaterial.Bsdf;
    inoutVertex.Material.Bsdf.Scattering = { .Model = content::scene_format::MaterialModel::Diffuse };
    inoutVertex.Material.Bsdf.BaseColor = {1, 1, 1};
    inoutVertex.Material.Bsdf.Metallic = 0;
    return rhi::RasterStatus::Ready;
}
// The start of a light subpath: the light that it leaves, its endpoint y0 and the light ray's direction. A distant
// light's incident proposal is the same at every receiver.
struct ReferenceLightSubpathStart final
{
    ReferenceLightChoice Choice{};
    ReferenceLightEndpoint Endpoint{};
    /// The endpoint's barycentric coordinates on an emissive triangle.
    math::Vector2 Barycentric{};
    ReferenceIncidentLight Distant{};
    math::Vector3 DirectionWorld{};
    bool HasStart = false;
};
// Draw the start of the light subpath of the camera vertex at the path's depth from its light vertex dimensions. Ready
// with HasStart false when the light emits nothing along the drawn ray.
rhi::RasterStatus SampleLightSubpathStart(const ReferenceJob& job,
                                          ReferenceCaptureInfo& inoutInfo,
                                          const ReferencePath& path,
                                          usize lights,
                                          ReferenceLightSubpathStart& outStart) noexcept
{
    outStart = {};
    const ReferenceLightChoice choice =
        SelectReferenceLightAt(job,
                               path,
                               lights,
                               {
                                   .Selection = LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_SELECTION_SLOT),
                                   .Emitter = LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_EMITTER_SLOT),
                               });
    if (choice.Kind == ReferenceLightChoiceKind::Invalid)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
    }
    const bool isDirectional = IsDirectionalChoice(job, choice);
    const float32 first =
        ReferenceRandom(job, path, LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_FIRST_SLOT));
    const float32 second =
        ReferenceRandom(job, path, LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_SECOND_SLOT));
    const math::Vector2 positionSample{
        ReferenceRandom(job, path, LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_FIRST_SLOT)),
        ReferenceRandom(job, path, LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_POSITION_SECOND_SLOT))};
    ReferenceLightSubpathStart start;
    start.Choice = choice;
    ReferenceLightEndpoint& endpoint = start.Endpoint;
    if (choice.Kind == ReferenceLightChoiceKind::Triangle)
    {
        endpoint.TriangleIndex = job.Scene.Emitters[choice.Index];
        const ReferenceTriangle& emitter = job.Scene.Triangles[endpoint.TriangleIndex];
        start.Barycentric = SampleTriangleBarycentric(positionSample.X, positionSample.Y);
        endpoint.PositionWorld = Position(emitter, start.Barycentric.X, start.Barycentric.Y);
        endpoint.NormalWorld = OrientReferenceGeometricNormal(emitter, start.Barycentric.X, start.Barycentric.Y);
        endpoint.IsTwoSided = job.Scene.Instances[emitter.Instance].Surface->IsEmissionTwoSided;
    }
    else if (choice.Kind == ReferenceLightChoiceKind::Analytic && isDirectional == false)
    {
        endpoint.PositionWorld = GetOrderedReferenceLight(job, choice.Index).Position;
    }
    else if (choice.Kind == ReferenceLightChoiceKind::Environment || isDirectional == true)
    {
        start.Distant = isDirectional == true
                            ? EvaluateDirectionalIncidentLight(
                                  job,
                                  path,
                                  GetOrderedReferenceLight(job, choice.Index),
                                  LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_DIRECTION_FIRST_SLOT))
                            : SampleEnvironmentIncidentLightAt(job, first, second);
        if (ValidContribution(start.Distant.Radiance) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
        }
        if (Positive(start.Distant.Radiance) == false ||
            TryPlaceDistantLightEndpoint(job, start.Distant.DirectionWorld, positionSample, nullptr, endpoint) == false)
        {
            return rhi::RasterStatus::Ready;
        }
    }
    else
    {
        return rhi::RasterStatus::Ready;
    }
    // Cosine-weighted about the emitting side of a triangle, uniform over the sphere for an analytic light.
    math::Vector3 axisWorld{0, 0, 1};
    float32 axial = 1 - 2 * first;
    if (endpoint.TriangleIndex != NO_REFERENCE_TRIANGLE)
    {
        const bool isBackSide =
            endpoint.IsTwoSided == true &&
            ReferenceRandom(job, path, LightVertexDimension(path, LUDUS_REFERENCE_LIGHT_VERTEX_SIDE_SLOT)) < 0.5F;
        axisWorld = isBackSide == true ? -endpoint.NormalWorld : endpoint.NormalWorld;
        axial = math::Sqrt(math::Max(0.F, 1 - first));
    }
    const float32 radial = math::Sqrt(math::Max(0.F, 1 - axial * axial));
    const float32 angle = math::kTauF * second;
    // The directional disk's frame: from the world Z axis unless the axis is nearly parallel to it.
    const math::Vector3 tangentWorld = ReferenceNormalize(
        math::Cross(math::Abs(axisWorld.Z) < DISK_FRAME_POLE_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0},
                    axisWorld));
    const math::Vector3 bitangentWorld = math::Cross(axisWorld, tangentWorld);
    start.DirectionWorld = endpoint.IsDistant == true
                               ? endpoint.DirectionWorld
                               : ReferenceNormalize(tangentWorld * (radial * math::Cos(angle)) +
                                                    bitangentWorld * (radial * math::Sin(angle)) + axisWorld * axial);
    start.HasStart = true;
    outStart = start;
    return rhi::RasterStatus::Ready;
}
// The light-vertex strategy at rough camera vertex `receiver`: a light subpath y0 -> y1 drawn from the light vertex
// dimensions, its rough vertex y1 connected to the receiver by a binary visibility segment. The integrand is next-event
// estimation's at y1, optical light connection included, so the contribution is that estimate's value divided by the
// light ray's area density at y1 instead of the camera's, weighted against it by the power heuristic. A directional
// light or the environment starts its subpath on its light disk (TryPlaceDistantLightEndpoint), along a direction that
// next-event estimation's distribution draws from the light vertex's direction dimensions.
rhi::RasterStatus ConnectLightVertex(const ReferenceJob& job,
                                     ReferenceCaptureInfo& inoutInfo,
                                     ReferencePath& inoutPath,
                                     const ReferenceDirectReceiver& receiver,
                                     const ReferenceBsdf& bsdf) noexcept
{
    ReferencePath& path = inoutPath;
    const usize lights = GetReferenceLightCount(job);
    ReferenceLightSubpathStart start;
    if (SampleLightSubpathStart(job, inoutInfo, path, lights, start) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (start.HasStart == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightChoice choice = start.Choice;
    const ReferenceLightEndpoint endpoint = start.Endpoint;
    const math::Vector2 barycentric = start.Barycentric;
    const ReferenceIncidentLight distant = start.Distant;
    const math::Vector3 lightDirectionWorld = start.DirectionWorld;
    rhi::RayResult hit;
    if (TraceLightRay(job, inoutInfo, path, endpoint, lightDirectionWorld, hit) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (hit.Hit == 0)
    {
        return rhi::RasterStatus::Ready;
    }
    const usize vertexTriangle = GetHitTriangle(job, hit);
    if (vertexTriangle == NO_REFERENCE_TRIANGLE || math::IsFinite(hit.U) == false || math::IsFinite(hit.V) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
    }
    // The light vertex y1, viewed from the camera vertex that it connects to.
    const ReferenceInstance& instance = job.Scene.Instances[hit.Instance];
    const ReferenceTriangle& triangle = job.Scene.Triangles[vertexTriangle];
    const math::Vector3 vertexWorld = Position(triangle, hit.U, hit.V);
    const math::Vector3 connectionDeltaWorld = vertexWorld - receiver.PositionWorld;
    const float32 connectionDistance = math::Length(connectionDeltaWorld);
    if (connectionDistance <= 0 || math::IsFinite(connectionDistance) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const math::Vector3 connectionWorld = connectionDeltaWorld / connectionDistance;
    const float32 receiverCosine = math::Dot(receiver.ShadingNormalWorld, connectionWorld);
    if (receiverCosine <= 0 || math::Dot(receiver.ScatteringNormalWorld, connectionWorld) <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    const math::Vector3 vertexViewWorld = -connectionWorld;
    const math::Vector3 geometricNormal = OrientReferenceGeometricNormal(triangle, hit.U, hit.V);
    const bool isBackFace = math::Dot(geometricNormal, vertexViewWorld) < 0;
    const math::Vector3 scatteringNormal = isBackFace == true ? -geometricNormal : geometricNormal;
    if (math::Dot(scatteringNormal, vertexViewWorld) <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    ReferenceSurfacePoint material;
    if (PrepareReferenceSurface(job,
                                inoutInfo,
                                path,
                                instance,
                                triangle,
                                {hit.U, hit.V},
                                geometricNormal,
                                isBackFace,
                                material) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (IsReferenceDielectric(material.Bsdf.Scattering.Model) == true ||
        IsOpticalSmoothConductor(job, material.Bsdf) == true)
    {
        // Coherent relays through glass and smooth conductors stay with the camera strategies.
        return rhi::RasterStatus::Ready;
    }
    // Next-event estimation's proposal at y1 for the same endpoint or direction.
    const ReferenceIncidentLight incident =
        endpoint.TriangleIndex != NO_REFERENCE_TRIANGLE
            ? EvaluateTriangleIncidentLight(job, choice.Index, barycentric, vertexWorld)
            : (endpoint.IsDistant == true ? distant
                                          : EvaluateAnalyticIncidentLight(job,
                                                                          path,
                                                                          GetOrderedReferenceLight(job, choice.Index),
                                                                          vertexWorld));
    const float32 lightProbability = EvaluateSampledLightProbability(job, choice, incident, vertexWorld, lights);
    if (math::IsFinite(lightProbability) == false || lightProbability < 0 ||
        ValidContribution(incident.Radiance) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
    }
    const float32 vertexCosine = math::Dot(material.ShadingNormalWorld, incident.DirectionWorld);
    if ((lightProbability > 0 && Positive(incident.Radiance) == true && vertexCosine > 0 &&
         math::Dot(scatteringNormal, incident.DirectionWorld) > 0) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    ReferenceBsdfEvaluation receiverEvaluation;
    ReferenceBsdfEvaluation vertexEvaluation;
    if (EvaluateReferenceBsdf(bsdf,
                              receiver.ShadingNormalWorld,
                              receiver.ViewDirectionWorld,
                              connectionWorld,
                              receiverEvaluation,
                              MakeMaterialRandomContext(job, path)) != rhi::RasterStatus::Ready ||
        EvaluateReferenceBsdf(material.Bsdf,
                              material.ShadingNormalWorld,
                              vertexViewWorld,
                              incident.DirectionWorld,
                              vertexEvaluation,
                              {job.Key, {path.Pixel, path.Sample, static_cast<uint16>(path.Depth + 1)}}) !=
            rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfEvaluation);
    }
    const ReferenceLightVertexDensities densities =
        EvaluateLightVertexDensities(endpoint,
                                     {
                                         .VertexWorld = vertexWorld,
                                         .VertexNormalWorld = scatteringNormal,
                                         .CameraVertexWorld = receiver.PositionWorld,
                                         .BsdfPdf = receiverEvaluation.Pdf,
                                     });
    if (densities.Light <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    // Next-event estimate at y1 times the camera's area-measure factor x -> y1, over the light ray's density at y1.
    float32 scale = receiverCosine * math::Abs(math::Dot(scatteringNormal, connectionWorld)) /
                    (connectionDistance * connectionDistance) * vertexCosine / lightProbability / densities.Light *
                    ReferencePowerWeight(densities.Light, densities.Camera);
    WavePolarization lightVertexLit;
    if (IsPolarimetric(job) == true)
    {
        // The light reaches y1 along the light direction's reverse and the receiver along the connection's.
        WavePolarization lit = path.Polarization;
        ScatterReferenceBsdfPolarization(lit,
                                         bsdf,
                                         receiver.ShadingNormalWorld,
                                         receiver.ViewDirectionWorld,
                                         connectionWorld,
                                         receiverEvaluation.Value);
        ScatterReferenceBsdfPolarization(lit,
                                         material.Bsdf,
                                         material.ShadingNormalWorld,
                                         vertexViewWorld,
                                         incident.DirectionWorld,
                                         vertexEvaluation.Value);
        if (IsConductingEdge(job) == true)
        {
            // The light segment's connection may polarize: measure after it (below).
            lightVertexLit = lit;
        }
        else
        {
            scale *= MeasureReferenceEmission(job, lit);
        }
    }
    const math::Vector3 contribution =
        math::Hadamard(math::Hadamard(path.Throughput, ProjectReferenceSpectrum(path, receiverEvaluation.Value)),
                       math::Hadamard(ProjectReferenceSpectrum(path, vertexEvaluation.Value),
                                      ProjectReferenceSpectrum(path, incident.Radiance))) *
        scale;
    if (ValidContribution(contribution) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidDirectContribution);
    }
    if (Positive(contribution) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // Binary visibility of the connection between the two rough vertices.
    const math::Vector3 startWorld =
        Offset(receiver.PositionWorld, job.Scene.Triangles[receiver.TriangleIndex], connectionWorld);
    const math::Vector3 endWorld = Offset(vertexWorld, triangle, vertexViewWorld);
    const math::Vector3 segmentWorld = endWorld - startWorld;
    const float32 segmentDistance = math::Length(segmentWorld);
    if (math::IsFinite(segmentDistance) == false || segmentDistance <= 0)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
    }
    rhi::RayInput shadow =
        ReferenceRay(startWorld, segmentWorld / segmentDistance, ComputeSurfaceEndpointLimit(segmentDistance));
    shadow.VisibilityOnly = 1;
    rhi::RayResult visibility;
    ++inoutInfo.VisibilityQueries;
    if (TraceReferenceOracle(job.Scene, shadow, visibility) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
    }
    if (visibility.Hit != 0)
    {
        return rhi::RasterStatus::Ready;
    }
    // The light segment's optical connection, evaluated as next-event estimation at y1 evaluates it.
    ReferenceLightSegment segment;
    ReferenceOpticalTransmission transmission;
    if (ResolveLightSegment(inoutInfo, path, triangle, vertexWorld, incident, segment) != rhi::RasterStatus::Ready ||
        (incident.HasFiniteEndpoint == true
             ? EvaluateOpticalLightConnection(job, inoutInfo, path, segment, transmission)
             : EvaluateOpticalDistantConnection(job,
                                                inoutInfo,
                                                path,
                                                segment,
                                                ReferenceCoherenceSlot::LightVertex,
                                                transmission)) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    ++inoutInfo.VisibilityQueries;
    if (IsPolarimetric(job) == true && IsConductingEdge(job) == true)
    {
        AddTransport(path,
                     contribution *
                         (MeasureReferenceConnectedEmission(job, lightVertexLit, transmission) * transmission.Power),
                     path.Depth + 1,
                     false);
        return rhi::RasterStatus::Ready;
    }
    AddTransport(path, contribution * transmission.Power, path.Depth + 1, false);
    return rhi::RasterStatus::Ready;
}
// Dimension `slot` of the scattering at surface vertex `vertex` of the light subpath that the camera vertex at the
// path's depth draws.
uint16 LightSubpathDimension(const ReferencePath& path, uint32 vertex, uint32 slot) noexcept
{
    return static_cast<uint16>(
        LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_DIMENSION +
        (path.Depth * LUDUS_REFERENCE_MAX_DEPTH + vertex) * LUDUS_REFERENCE_LIGHT_SUBPATH_DIMENSIONS + slot);
}
// A glass event of a light segment, in the light's order, with the side the light arrived from.
struct ReferenceLightGlassEvent final
{
    math::Vector3 PositionWorld{};
    float32 RefractiveIndex = 1;
    bool IsSolid = false;
    bool IsLightInside = false;
    bool IsReflected = false;
};
// The rough light vertex u_m that a light subpath connects to the camera vertex, with the multiple-importance state of
// the light subpath before it (ConnectLightSubpath).
struct ReferenceLightSubpathVertex final
{
    usize TriangleIndex = 0;
    math::Vector3 PositionWorld{};
    math::Vector3 ScatteringNormalWorld{};
    /// Unit direction from the vertex towards the light side, along which the light subpath arrived.
    math::Vector3 ArrivalWorld{};
    ReferenceSurfacePoint Material{};
    /// Estimate of the light arriving along ArrivalWorld (ConnectLightSubpath's beta).
    math::Vector3 Throughput{};
    /// The light subpath's density of this vertex.
    float32 ReverseDensity = 0;
    /// The vertex u_{m-1} before it: a rough light vertex, or the endpoint y0 for the first rough vertex.
    math::Vector3 LastWorld{};
    /// |cos| between u_{m-1}'s geometric normal and the direction that left it towards this vertex.
    float32 LastLeaveCosine = 0;
    /// The light subpath's density of u_{m-1}; the endpoint's area density for the first rough vertex.
    float32 LastReverseDensity = 0;
    /// The light subpath's ratio sum A_{m-1} before u_{m-1}.
    float32 LastSum = 1;
    /// The first rough vertex: u_{m-1} is the endpoint.
    bool IsFirst = true;
    /// The first rough vertex's light segment crossed glass.
    bool IsRelayed = false;
    /// The link from u_{m-1} crossed no glass.
    bool IsLinkDirect = true;
};
// The light subpath's ratio sum A_m at `vertex` once the camera's direction there (towards cameraSideWorld) is known:
// the strategies that sample the light-side vertices from the camera, relative to the light subpath's. cameraPdf is the
// camera's BSDF density per steradian at the vertex from cameraSideWorld towards the light side.
float32 ComputeLightSubpathSum(const ReferenceLightSubpathVertex& vertex, float32 cameraPdf) noexcept
{
    if (vertex.IsFirst == true)
    {
        // Next-event estimation draws the endpoint as the light subpath does; through glass the camera's emission
        // strategy draws it from its BSDF.
        return vertex.IsRelayed == true
                   ? ComputeSquaredRatio(cameraPdf * vertex.LastLeaveCosine, vertex.LastReverseDensity)
                   : 1.F;
    }
    float32 forward = cameraPdf * vertex.LastLeaveCosine;
    if (vertex.IsLinkDirect == true)
    {
        const math::Vector3 deltaWorld = vertex.PositionWorld - vertex.LastWorld;
        const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
        forward = distanceSquared > 0 ? forward / distanceSquared : 0;
    }
    return (vertex.IsLinkDirect == true ? 1.F : 0.F) +
           ComputeSquaredRatio(forward, vertex.LastReverseDensity) * vertex.LastSum;
}
// Connect rough light vertex `vertex` to rough camera vertex `receiver` by a binary visibility segment and return the
// weighted contribution without the light segment's optical transmission, which ConnectLightSubpath applies to every
// vertex of the subpath at once.
rhi::RasterStatus ConnectLightSubpathVertex(const ReferenceJob& job,
                                            ReferenceCaptureInfo& inoutInfo,
                                            const ReferencePath& path,
                                            const ReferenceDirectReceiver& receiver,
                                            const ReferenceBsdf& bsdf,
                                            const ReferenceLightSubpathVertex& vertex,
                                            ReferenceBsdfRandomContext vertexRandom,
                                            math::Vector3& outContribution) noexcept
{
    outContribution = {};
    const math::Vector3 connectionDeltaWorld = vertex.PositionWorld - receiver.PositionWorld;
    const float32 distanceSquared = math::Dot(connectionDeltaWorld, connectionDeltaWorld);
    const float32 connectionDistance = math::Sqrt(distanceSquared);
    if (connectionDistance <= 0 || math::IsFinite(connectionDistance) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const math::Vector3 connectionWorld = connectionDeltaWorld / connectionDistance;
    const math::Vector3 vertexViewWorld = -connectionWorld;
    const float32 receiverCosine = math::Dot(receiver.ShadingNormalWorld, connectionWorld);
    const float32 receiverGeometricCosine = math::Dot(receiver.ScatteringNormalWorld, connectionWorld);
    const float32 vertexGeometricCosine = math::Dot(vertex.ScatteringNormalWorld, vertexViewWorld);
    const float32 vertexCosine = math::Dot(vertex.Material.ShadingNormalWorld, vertex.ArrivalWorld);
    const float32 arrivalGeometricCosine = math::Dot(vertex.ScatteringNormalWorld, vertex.ArrivalWorld);
    if (receiverCosine <= 0 || receiverGeometricCosine <= 0 || vertexGeometricCosine <= 0 || vertexCosine <= 0 ||
        arrivalGeometricCosine <= 0)
    {
        return rhi::RasterStatus::Ready;
    }
    ReferenceBsdfEvaluation receiverEvaluation;
    ReferenceBsdfEvaluation vertexEvaluation;
    ReferenceBsdfEvaluation vertexReverse;
    if (EvaluateReferenceBsdf(bsdf,
                              receiver.ShadingNormalWorld,
                              receiver.ViewDirectionWorld,
                              connectionWorld,
                              receiverEvaluation,
                              MakeMaterialRandomContext(job, path)) != rhi::RasterStatus::Ready ||
        EvaluateReferenceBsdf(vertex.Material.Bsdf,
                              vertex.Material.ShadingNormalWorld,
                              vertexViewWorld,
                              vertex.ArrivalWorld,
                              vertexEvaluation,
                              vertexRandom) != rhi::RasterStatus::Ready ||
        EvaluateReferenceBsdf(vertex.Material.Bsdf,
                              vertex.Material.ShadingNormalWorld,
                              vertex.ArrivalWorld,
                              vertexViewWorld,
                              vertexReverse,
                              vertexRandom) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfEvaluation);
    }
    float32 cameraSum = 0;
    if (ComputeCameraSubpathSum(job, inoutInfo, path, bsdf, receiver, connectionWorld, cameraSum) !=
        rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    // A strategy that the receiver's own density cannot sample takes no weight.
    if (vertex.ReverseDensity <= 0 || (cameraSum > 0 && receiver.CameraForwardDensity <= 0))
    {
        return rhi::RasterStatus::Ready;
    }
    const float32 vertexForward = receiverEvaluation.Pdf * vertexGeometricCosine / distanceSquared;
    const float32 receiverReverse = vertexReverse.Pdf * receiverGeometricCosine / distanceSquared;
    const float32 lightSum = ComputeSquaredRatio(vertexForward, vertex.ReverseDensity) *
                             ComputeLightSubpathSum(vertex, vertexEvaluation.Pdf);
    const float32 cameraTerm =
        cameraSum > 0 ? ComputeSquaredRatio(receiverReverse, receiver.CameraForwardDensity) * cameraSum : 0.F;
    const float32 weight = 1 / (1 + lightSum + cameraTerm);
    const float32 scale =
        receiverCosine * vertexGeometricCosine / distanceSquared * vertexCosine / arrivalGeometricCosine * weight;
    const math::Vector3 contribution =
        math::Hadamard(math::Hadamard(path.Throughput, ProjectReferenceSpectrum(path, receiverEvaluation.Value)),
                       math::Hadamard(ProjectReferenceSpectrum(path, vertexEvaluation.Value), vertex.Throughput)) *
        scale;
    if (ValidContribution(contribution) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidDirectContribution);
    }
    if (Positive(contribution) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // Binary visibility of the connection between the two rough vertices.
    const math::Vector3 startWorld =
        Offset(receiver.PositionWorld, job.Scene.Triangles[receiver.TriangleIndex], connectionWorld);
    const math::Vector3 endWorld =
        Offset(vertex.PositionWorld, job.Scene.Triangles[vertex.TriangleIndex], vertexViewWorld);
    const math::Vector3 segmentWorld = endWorld - startWorld;
    const float32 segmentDistance = math::Length(segmentWorld);
    if (math::IsFinite(segmentDistance) == false || segmentDistance <= 0)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
    }
    rhi::RayInput shadow =
        ReferenceRay(startWorld, segmentWorld / segmentDistance, ComputeSurfaceEndpointLimit(segmentDistance));
    shadow.VisibilityOnly = 1;
    rhi::RayResult visibility;
    ++inoutInfo.VisibilityQueries;
    if (TraceReferenceOracle(job.Scene, shadow, visibility) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidShadowSegment);
    }
    if (visibility.Hit == 0)
    {
        outContribution = contribution;
    }
    return rhi::RasterStatus::Ready;
}
// ReferenceOpticalPathSampling::BidirectionalLightSubpaths at rough camera vertex `receiver`: a light subpath from the
// light vertex dimensions scatters from rough vertex to rough vertex, through glass between them, until the path has
// MaxDepth surface vertices, and connects each of its rough vertices to the receiver. A light ray from an emissive
// triangle may reach its first rough vertex through glass, which the camera's emission strategy also samples; the
// light segment then keeps its relayed optical connection. Light-side glass takes the camera's throughput, the inverse
// of its light-side weight, and the light subpath evaluates every BSDF in the camera's direction convention, with
// pbrt's shading-normal correction for light transport (pbrt-v3, section 16.1.3,
// https://pbr-book.org/3ed-2018/Light_Transport_III_Bidirectional_Methods/The_Path-Space_Measurement_Equation ).
rhi::RasterStatus ConnectLightSubpath(const ReferenceJob& job,
                                      ReferenceCaptureInfo& inoutInfo,
                                      ReferencePath& inoutPath,
                                      const ReferenceDirectReceiver& receiver,
                                      const ReferenceBsdf& bsdf) noexcept
{
    ReferencePath& path = inoutPath;
    const usize lights = GetReferenceLightCount(job);
    ReferenceLightSubpathStart start;
    if (SampleLightSubpathStart(job, inoutInfo, path, lights, start) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (start.HasStart == false)
    {
        return rhi::RasterStatus::Ready;
    }
    const ReferenceLightEndpoint& endpoint = start.Endpoint;
    const bool isEmissiveTriangle = endpoint.TriangleIndex != NO_REFERENCE_TRIANGLE;
    const uint32 vertexBudget = job.Description.MaxDepth - (path.Depth + 1);
    StaticArray<ReferenceLightGlassEvent, LUDUS_WAVE_CONNECTION_LEGS - 1> glassEvents{};
    uint32 glassCount = 0;
    bool hasGlassOverflow = false;
    // The camera's throughput of the light segment's glass events.
    math::Vector3 glassThroughput{1, 1, 1};
    math::Vector3 directionWorld = start.DirectionWorld;
    math::Vector3 originWorld = OffsetLightEndpoint(job, endpoint, directionWorld);
    // The light subpath's BSDF density per steradian of the direction that left its last vertex; the endpoint's
    // direction density for the light ray.
    float32 linkPdf = endpoint.IsDistant == true ? 0.F : EvaluateLightDirectionPdf(endpoint, directionWorld);
    ReferenceLightSubpathVertex vertex;
    vertex.LastWorld = endpoint.PositionWorld;
    vertex.LastLeaveCosine =
        isEmissiveTriangle == true ? math::Abs(math::Dot(endpoint.NormalWorld, directionWorld)) : 0.F;
    // The first rough vertex: its triangle, position and next-event proposal, for the light segment's connection.
    usize firstTriangle = NO_REFERENCE_TRIANGLE;
    math::Vector3 firstWorld{};
    math::Vector3 firstArrivalWorld{};
    ReferenceIncidentLight firstIncident;
    uint32 roughCount = 0;
    math::Vector3 sum{};
    for (uint32 index = 0; index < vertexBudget; ++index)
    {
        if (math::IsFinite(originWorld) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRayOrigin);
        }
        rhi::RayResult hit;
        ++inoutInfo.ClosestQueries;
        if (TraceReferenceOracle(job.Scene,
                                 ReferenceRay(originWorld, directionWorld, job.Description.SecondaryDistance),
                                 hit) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
        }
        if (hit.Hit == 0)
        {
            break;
        }
        const usize triangleIndex = GetHitTriangle(job, hit);
        if (triangleIndex == NO_REFERENCE_TRIANGLE || math::IsFinite(hit.U) == false || math::IsFinite(hit.V) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
        }
        const ReferenceInstance& instance = job.Scene.Instances[hit.Instance];
        const ReferenceTriangle& triangle = job.Scene.Triangles[triangleIndex];
        const math::Vector3 pointWorld = Position(triangle, hit.U, hit.V);
        const math::Vector3 arrivalWorld = -directionWorld;
        const math::Vector3 geometricNormal = OrientReferenceGeometricNormal(triangle, hit.U, hit.V);
        const bool isBackFace = math::Dot(geometricNormal, arrivalWorld) < 0;
        const math::Vector3 scatteringNormal = isBackFace == true ? -geometricNormal : geometricNormal;
        const float32 arrivalCosine = math::Dot(scatteringNormal, arrivalWorld);
        if (arrivalCosine <= 0)
        {
            break;
        }
        ReferenceSurfacePoint material;
        if (PrepareReferenceSurface(job,
                                    inoutInfo,
                                    path,
                                    instance,
                                    triangle,
                                    {hit.U, hit.V},
                                    geometricNormal,
                                    isBackFace,
                                    material) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        const ReferenceBsdfRandomContext random{job.Key,
                                                {path.Pixel, path.Sample, static_cast<uint16>(path.Depth + 1 + index)}};
        // A smooth conductor is a mirror, as on the camera subpath: like glass, it relays and is never a rough vertex.
        const bool isSmoothConductor = IsOpticalSmoothConductor(job, material.Bsdf);
        ReferenceBsdfSample sample;
        if (isSmoothConductor == true)
        {
            sample = SampleReferenceSmoothConductor(material.Bsdf, material.ShadingNormalWorld, arrivalWorld);
        }
        else if (SampleReferenceBsdf(
                     material.Bsdf,
                     material.ShadingNormalWorld,
                     arrivalWorld,
                     {ReferenceRandom(job,
                                      path,
                                      LightSubpathDimension(path, index, LUDUS_REFERENCE_LIGHT_SUBPATH_LOBE_SLOT)),
                      ReferenceRandom(job,
                                      path,
                                      LightSubpathDimension(path, index, LUDUS_REFERENCE_LIGHT_SUBPATH_FIRST_SLOT)),
                      ReferenceRandom(job,
                                      path,
                                      LightSubpathDimension(path, index, LUDUS_REFERENCE_LIGHT_SUBPATH_SECOND_SLOT))},
                     sample,
                     random) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfSample);
        }
        const bool isTransmitted =
            sample.IsSpecular == true && math::Dot(material.ShadingNormalWorld, sample.Direction) < 0;
        const float32 side = math::Dot(scatteringNormal, sample.Direction);
        const bool isSampleOnSide = sample.Accepted == true && (isTransmitted == true ? side < 0 : side > 0);
        if (IsReferenceDielectric(material.Bsdf.Scattering.Model) == true || isSmoothConductor == true)
        {
            // Glass on the light segment relays only an emissive triangle's light, which the camera also reaches
            // through glass; later glass joins two rough vertices.
            if (isSampleOnSide == false || (roughCount == 0 && isEmissiveTriangle == false))
            {
                break;
            }
            // The camera's weight of the event: a mirror's reflectance is reciprocal, and glass's light-side weight
            // inverts the camera's.
            const math::Vector3 cameraWeight =
                isSmoothConductor == true
                    ? sample.Weight
                    : math::Vector3{1 / sample.Weight.X, 1 / sample.Weight.Y, 1 / sample.Weight.Z};
            if (roughCount == 0)
            {
                glassThroughput = math::Hadamard(glassThroughput, ProjectReferenceSpectrum(path, cameraWeight));
                if (glassCount < glassEvents.GetSize())
                {
                    glassEvents[glassCount] =
                    {
                        .PositionWorld = pointWorld,
                        // A mirror is a reflecting event with air on both legs, as the camera's relay records it.
                        .RefractiveIndex =
                            isSmoothConductor == true ? 1.0F : GetReferenceDielectricIndex(material.Bsdf),
                        .IsSolid = material.Bsdf.Scattering.Model == content::scene_format::MaterialModel::Dielectric,
                        .IsLightInside = material.Bsdf.IsViewerInside,
                        .IsReflected = isTransmitted == false,
                    };
                    ++glassCount;
                }
                else
                {
                    hasGlassOverflow = true;
                }
            }
            else
            {
                vertex.Throughput = math::Hadamard(vertex.Throughput, ProjectReferenceSpectrum(path, cameraWeight));
                vertex.IsLinkDirect = false;
            }
            if (ValidContribution(glassThroughput) == false || ValidContribution(vertex.Throughput) == false)
            {
                return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidThroughput);
            }
            directionWorld = sample.Direction;
            originWorld = Offset(pointWorld, triangle, directionWorld);
            continue;
        }
        // The rough light vertex u_m.
        ++roughCount;
        vertex.TriangleIndex = triangleIndex;
        vertex.PositionWorld = pointWorld;
        vertex.ScatteringNormalWorld = scatteringNormal;
        vertex.ArrivalWorld = arrivalWorld;
        vertex.Material = material;
        if (roughCount == 1)
        {
            vertex.IsFirst = true;
            vertex.IsRelayed = glassCount != 0 || hasGlassOverflow == true;
            firstTriangle = triangleIndex;
            firstWorld = pointWorld;
            firstArrivalWorld = arrivalWorld;
            if (vertex.IsRelayed == false)
            {
                // The light segment without glass: next-event estimation's proposal at u_1 for the same endpoint.
                vertex.ReverseDensity = EvaluateLightVertexDensities(endpoint,
                                                                     {
                                                                         .VertexWorld = pointWorld,
                                                                         .VertexNormalWorld = scatteringNormal,
                                                                         .CameraVertexWorld = receiver.PositionWorld,
                                                                         .BsdfPdf = 0,
                                                                     })
                                            .Light;
                firstIncident =
                    isEmissiveTriangle == true
                        ? EvaluateTriangleIncidentLight(job, start.Choice.Index, start.Barycentric, pointWorld)
                        : (endpoint.IsDistant == true
                               ? start.Distant
                               : EvaluateAnalyticIncidentLight(job,
                                                               path,
                                                               GetOrderedReferenceLight(job, start.Choice.Index),
                                                               pointWorld));
                const float32 lightProbability =
                    EvaluateSampledLightProbability(job, start.Choice, firstIncident, pointWorld, lights);
                if (math::IsFinite(lightProbability) == false || lightProbability < 0 ||
                    ValidContribution(firstIncident.Radiance) == false)
                {
                    return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
                }
                if (lightProbability <= 0 || vertex.ReverseDensity <= 0 || Positive(firstIncident.Radiance) == false)
                {
                    break;
                }
                vertex.Throughput = ProjectReferenceSpectrum(path, firstIncident.Radiance) *
                                    (arrivalCosine / (lightProbability * vertex.ReverseDensity));
            }
            else
            {
                // Through glass: the emitter's radiance over the light subpath's densities of y0 and its direction.
                const ReferenceTriangle& emitter = job.Scene.Triangles[endpoint.TriangleIndex];
                const ReferenceInstance& emitterInstance = job.Scene.Instances[emitter.Instance];
                const math::Vector2 emitterUv = Uv(emitter, start.Barycentric.X, start.Barycentric.Y);
                const float32 emitterDensity =
                    emitter.Area > 0 ? ComputeEmitterSelection(job, start.Choice.Index, lights) / emitter.Area : 0.F;
                vertex.ReverseDensity = linkPdf * arrivalCosine;
                vertex.LastReverseDensity = emitterDensity;
                if (emitterDensity <= 0 || vertex.ReverseDensity <= 0 ||
                    ReferenceOpacity(emitterInstance,
                                     emitterUv,
                                     InterpolateReferenceColor(emitter, start.Barycentric.X, start.Barycentric.Y).W) ==
                        false)
                {
                    break;
                }
                vertex.Throughput =
                    math::Hadamard(ProjectReferenceSpectrum(path, SampleReferenceEmission(emitterInstance, emitterUv)),
                                   glassThroughput) *
                    (vertex.LastLeaveCosine / (emitterDensity * linkPdf));
            }
        }
        else
        {
            vertex.IsFirst = false;
            float32 reverse = linkPdf * arrivalCosine;
            if (vertex.IsLinkDirect == true)
            {
                const math::Vector3 deltaWorld = pointWorld - vertex.LastWorld;
                const float32 distanceSquared = math::Dot(deltaWorld, deltaWorld);
                reverse = distanceSquared > 0 ? reverse / distanceSquared : 0;
            }
            vertex.ReverseDensity = reverse;
        }
        if (ValidContribution(vertex.Throughput) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidThroughput);
        }
        if (Positive(vertex.Throughput) == false)
        {
            break;
        }
        math::Vector3 contribution;
        if (ConnectLightSubpathVertex(job, inoutInfo, path, receiver, bsdf, vertex, random, contribution) !=
            rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        sum = sum + contribution;
        // Continue from u_m with the light's direction convention: the light arrived along arrivalWorld.
        if (index + 1 >= vertexBudget || isSampleOnSide == false || sample.IsSpecular == true)
        {
            break;
        }
        ReferenceBsdfEvaluation cameraEvaluation;
        if (EvaluateReferenceBsdf(material.Bsdf,
                                  material.ShadingNormalWorld,
                                  sample.Direction,
                                  arrivalWorld,
                                  cameraEvaluation,
                                  random) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfEvaluation);
        }
        const float32 shadingArrival = math::Dot(material.ShadingNormalWorld, arrivalWorld);
        const float32 leaveCosine = math::Abs(math::Dot(scatteringNormal, sample.Direction));
        math::Vector3 factor{};
        if (content::scene_format::IsCoatedModel(material.Bsdf.Scattering.Model) == true)
        {
            // The layered sample's weight in the light's convention, turned into the camera's by reciprocity.
            const float32 shadingLeave = math::Dot(material.ShadingNormalWorld, sample.Direction);
            factor = shadingLeave > 0 ? ProjectReferenceSpectrum(path, sample.Weight) *
                                            (shadingArrival * leaveCosine / (shadingLeave * arrivalCosine))
                                      : math::Vector3{};
        }
        else if (sample.Evaluation.Pdf > 0)
        {
            factor = ProjectReferenceSpectrum(path, cameraEvaluation.Value) *
                     (shadingArrival * leaveCosine / (arrivalCosine * sample.Evaluation.Pdf));
        }
        const math::Vector3 nextThroughput = math::Hadamard(vertex.Throughput, factor);
        if (ValidContribution(nextThroughput) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidThroughput);
        }
        if (Positive(nextThroughput) == false || (sample.MisPdf > 0) == false)
        {
            break;
        }
        const float32 nextSum = ComputeLightSubpathSum(vertex, cameraEvaluation.Pdf);
        vertex.LastSum = nextSum;
        vertex.LastReverseDensity = vertex.ReverseDensity;
        vertex.LastWorld = pointWorld;
        vertex.LastLeaveCosine = leaveCosine;
        vertex.IsLinkDirect = true;
        vertex.Throughput = nextThroughput;
        linkPdf = sample.MisPdf;
        directionWorld = sample.Direction;
        originWorld = Offset(pointWorld, triangle, directionWorld);
    }
    if (Positive(sum) == false)
    {
        return rhi::RasterStatus::Ready;
    }
    // The light segment's optical connection, shared by every vertex of the subpath. Light subpaths keep scalar
    // transport with absorbing edges, so only the connection's power applies.
    ReferenceOpticalTransmission transmission;
    const ReferenceTriangle& first = job.Scene.Triangles[firstTriangle];
    if (glassCount == 0 && hasGlassOverflow == false)
    {
        ReferenceLightSegment segment;
        if (ResolveLightSegment(inoutInfo, path, first, firstWorld, firstIncident, segment) !=
                rhi::RasterStatus::Ready ||
            (firstIncident.HasFiniteEndpoint == true
                 ? EvaluateOpticalLightConnection(job, inoutInfo, path, segment, transmission)
                 : EvaluateOpticalDistantConnection(job,
                                                    inoutInfo,
                                                    path,
                                                    segment,
                                                    ReferenceCoherenceSlot::LightVertex,
                                                    transmission)) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
    }
    else
    {
        // Replay the light segment's glass events in the camera's order, as the camera's relay records them.
        ReferenceOpticalRelay relay;
        BeginWaveRelay(relay, Offset(firstWorld, first, firstArrivalWorld));
        for (uint32 event = glassCount; event > 0; --event)
        {
            const ReferenceLightGlassEvent& glass = glassEvents[event - 1];
            AppendWaveRelayEvent(relay,
                                 glass.IsSolid,
                                 glass.RefractiveIndex,
                                 glass.IsReflected == true ? glass.IsLightInside : glass.IsLightInside == false,
                                 glass.IsReflected,
                                 glass.PositionWorld);
        }
        relay.HasConflict = relay.HasConflict == true || hasGlassOverflow == true;
        bool isAdmitted = false;
        WavePolarizedField field;
        const rhi::RasterStatus status = EvaluateOpticalRelay(job,
                                                              path,
                                                              relay,
                                                              OffsetLightEndpoint(job, endpoint, start.DirectionWorld),
                                                              isAdmitted,
                                                              field);
        if (ResolveOpticalRelayTransmission(inoutInfo, path, status, isAdmitted, field, transmission) !=
            rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
    }
    ++inoutInfo.VisibilityQueries;
    AddTransport(path, sum * transmission.Power, path.Depth + 1, false);
    return rhi::RasterStatus::Ready;
}
// Weight of emission that the camera found through glass after rough vertex r_n against the light strategies whose
// light segment reaches r_n through the same glass: one over one plus the camera sum G_n times the squared ratios of
// the light subpath's densities of r_n and y0 to the camera's. A glass link's densities drop its squared distance.
float32 ComputeRelayedEmissionWeight(const ReferenceJob& job,
                                     const ReferencePath& path,
                                     uint32 triangleIndex,
                                     math::Vector3 geometricNormal,
                                     math::Vector3 viewWorld,
                                     usize lights) noexcept
{
    const ReferenceSubpathWeights& weights = path.SubpathWeights;
    const ReferenceTriangle& triangle = job.Scene.Triangles[triangleIndex];
    usize emitter = 0;
    if (weights.HasLastRough == false || weights.Sum <= 0 ||
        FindReferenceEmitter(job.Scene, triangleIndex, emitter) == false || triangle.Area <= 0)
    {
        return 1;
    }
    ReferenceLightEndpoint endpoint;
    endpoint.TriangleIndex = triangleIndex;
    endpoint.NormalWorld = geometricNormal;
    endpoint.IsTwoSided = job.Scene.Instances[triangle.Instance].Surface->IsEmissionTwoSided;
    const float32 emitterDensity = ComputeEmitterSelection(job, emitter, lights) / triangle.Area;
    const float32 cameraEndpointDensity = weights.LinkPdf * math::Abs(math::Dot(geometricNormal, viewWorld));
    const float32 lightVertexDensity = EvaluateLightDirectionPdf(endpoint, viewWorld) * weights.LastLeaveCosine;
    if (weights.LastForwardDensity <= 0 || cameraEndpointDensity <= 0)
    {
        return 0;
    }
    return 1 / (1 + ComputeSquaredRatio(emitterDensity, cameraEndpointDensity) *
                        ComputeSquaredRatio(lightVertexDensity, weights.LastForwardDensity) * weights.Sum);
}
} // namespace
rhi::RasterStatus PrepareReferenceVertex(const ReferenceJob& job,
                                         ReferenceCaptureInfo& inoutInfo,
                                         ReferencePath& inoutPath,
                                         const rhi::RayResult& result,
                                         ReferencePathTraceRecorder* recorderOrNull) noexcept
{
    rhi::RayResult hit = result;
    ReferencePath& path = inoutPath;
    path.ShadowCount = 0;
    path.HasNext = false;
    path.IsActive = false;
    if (recorderOrNull != nullptr)
    {
        recorderOrNull->PendingShadowCount = 0;
        recorderOrNull->VertexInteraction = ReferencePathInteractionKind::None;
        recorderOrNull->VertexSourceId = 0;
        recorderOrNull->VertexInstance = REFERENCE_PATH_NO_INDEX;
        recorderOrNull->VertexPrimitive = REFERENCE_PATH_NO_INDEX;
        recorderOrNull->VertexDepth = path.Depth;
        recorderOrNull->IsVertexDepthLimited = false;
        recorderOrNull->IsEmissiveHit = false;
        ReferencePathSegment& segment = recorderOrNull->CurrentSegment;
        segment.Depth = path.Depth;
        segment.OriginWorld = ReferenceOrigin(path.Ray);
        segment.DirectionWorld = ReferenceDirection(path.Ray);
        segment.MinDistanceWorld = path.Ray.MinDistance;
        segment.MaxDistanceWorld = path.Ray.MaxDistance;
        segment.HitDistanceWorld = path.Ray.MaxDistance;
        segment.EndWorld = segment.OriginWorld + segment.DirectionWorld * segment.MaxDistanceWorld;
        segment.HasHit = false;
        segment.IsDecisionResolved = false;
        segment.HasUnrecordedDescendant = false;
        segment.IsDepthLimited = false;
    }
    if (path.Depth == 0 && job.Description.OpticalWavelengthWorld > 0)
    {
        BeginWaveRelay(path.OpticalRelay, ReferenceOrigin(path.Ray));
        const math::Vector3 analyzerAxisWorld = ReferenceNormalize(job.Description.OpticalAnalyzerAxisWorld);
        path.Polarization = job.Description.HasOpticalAnalyzer == true
                                ? MakeWaveEllipticalSensorPolarization(-ReferenceDirection(path.Ray),
                                                                       analyzerAxisWorld,
                                                                       job.Description.OpticalAnalyzerEllipticity)
                                : MakeWaveSensorPolarization(-ReferenceDirection(path.Ray), analyzerAxisWorld, false);
        path.WavelengthNanometers =
            job.Description.OpticalSpectrum == ReferenceOpticalSpectrum::Visible
                ? SampleWavelengthNanometers(ReferenceRandom(job, path, LUDUS_REFERENCE_WAVELENGTH_DIMENSION))
                : 0;
        if (job.Description.HasOpticalPlate == true)
        {
            // The plate between the scene and the analyzer retards the light before the analyzer measures it.
            ApplyWaveBirefringentPlate(
                path.Polarization,
                ReferenceNormalize(job.Description.OpticalPlateNormalWorld),
                ReferenceNormalize(job.Description.OpticalPlateAxisWorld),
                {job.Description.OpticalPlateOrdinaryIndex, job.Description.OpticalPlateExtraordinaryIndex},
                static_cast<float32>(math::kTau * static_cast<float64>(job.Description.OpticalPlateThicknessWorld) /
                                     GetOpticalWavelengthWorld(job, path)));
        }
    }
    const usize lights = GetReferenceLightCount(job);
    if (hit.Hit == 0)
    {
        if (AttenuateTracedSegment(job, inoutInfo, path, path.Ray.MaxDistance) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        const float32 environmentPdf =
            job.EnvironmentOrNull != nullptr
                ? EvaluateEnvironmentPdf(*job.EnvironmentOrNull, ReferenceDirection(path.Ray))
                : 1 / (SPHERE_SOLID_ANGLE_FACTOR * math::kPiF);
        const float32 lightPdf = ComputeEnvironmentLightPdf(environmentPdf, lights);
        float32 weight =
            path.Depth == 0 || path.IsPreviousSpecular == true
                ? 1
                : (job.Description.OpticalWavelengthWorld > 0 ? 0 : ReferencePowerWeight(path.PreviousPdf, lightPdf));
        const math::Vector3 directionWorld = ReferenceDirection(path.Ray);
        math::Vector3 radiance = job.Description.Environment;
        if (job.EnvironmentOrNull != nullptr)
        {
            radiance = path.Depth == 0 && job.Sky.ShouldFilterEnvironment() == true
                           ? EvaluateFilteredEnvironment(*job.EnvironmentOrNull, directionWorld)
                           : EvaluateEnvironment(*job.EnvironmentOrNull, directionWorld);
        }
        if (path.Depth == 0 && job.Sky.IsEnabled() == true)
        {
            radiance = radiance + EvaluateReferenceSky(job.Sky, directionWorld);
        }
        ReferenceOpticalTransmission relayTransmission;
        if (path.Depth > 0 && path.IsPreviousSpecular == true && job.Description.OpticalWavelengthWorld > 0 &&
            Positive(radiance) == true)
        {
            // The environment seen through glass: its distant connection along the escaped direction, relayed back
            // through the glass events to the vertex that ended coherence, as an emitter's is. A black environment
            // adds nothing and needs no connection.
            ++inoutInfo.VisibilityQueries;
            bool isAdmitted = false;
            WavePolarizedField field;
            const rhi::RasterStatus status =
                EvaluateDistantOpticalRelay(job, path, path.OpticalRelay, directionWorld, isAdmitted, field);
            if (ResolveOpticalRelayTransmission(inoutInfo, path, status, isAdmitted, field, relayTransmission) !=
                rhi::RasterStatus::Ready)
            {
                return rhi::RasterStatus::Failed;
            }
            weight *= relayTransmission.Power;
        }
        weight *= MeasureReferenceConnectedEmission(job, path.Polarization, relayTransmission);
        const math::Vector3 addedRadiance =
            math::Hadamard(path.Throughput, ProjectReferenceSpectrum(path, radiance)) * weight;
        AddTransport(path, addedRadiance, path.Depth, true);
        if (recorderOrNull != nullptr)
        {
            ReferencePathSegment& segment = recorderOrNull->CurrentSegment;
            segment.Termination = ReferencePathTermination::MissEnvironment;
            segment.LightKind = ReferencePathLightKind::Environment;
            segment.PendingRadiance = ResolveReferenceSpectrum(path, addedRadiance);
            segment.IsDecisionResolved = true;
        }
        return ValidContribution(path.Emission) && ValidContribution(path.Direct) && ValidContribution(path.Indirect)
                   ? rhi::RasterStatus::Ready
                   : FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRadiance);
    }
    if (hit.Hit != 1 || hit.Instance >= job.Scene.InstanceCount || math::IsFinite(hit.Distance) == false ||
        math::IsFinite(hit.U) == false || math::IsFinite(hit.V) == false || hit.Distance < path.Ray.MinDistance ||
        hit.Distance > path.Ray.MaxDistance || hit.U < -1e-5F || hit.V < -1e-5F || hit.U + hit.V > 1.00001F)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
    }
    if (hit.Primitive >= job.Scene.Instances[hit.Instance].TriangleCount)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidHit);
    }
    if (inoutInfo.Traversal == ReferenceTraversal::NativeQueries)
    {
        ResolveReferenceNativeTie(job.Scene, path.Ray, hit);
    }
    const ReferenceInstance& instance = job.Scene.Instances[hit.Instance];
    if (AttenuateTracedSegment(job, inoutInfo, path, hit.Distance) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    const auto& triangle = job.Scene.Triangles[instance.FirstTriangle + hit.Primitive];
    const auto point = Position(triangle, hit.U, hit.V);
    const auto view = -ReferenceDirection(path.Ray);
    const auto& surface = *instance.Surface;
    const math::Vector3 geometricNormal = OrientReferenceGeometricNormal(triangle, hit.U, hit.V);
    if (recorderOrNull != nullptr)
    {
        recorderOrNull->VertexSourceId = instance.SourceId;
        recorderOrNull->VertexInstance = hit.Instance;
        recorderOrNull->VertexPrimitive = hit.Primitive;
        ReferencePathSegment& segment = recorderOrNull->CurrentSegment;
        segment.HasHit = true;
        segment.HitSourceId = instance.SourceId;
        segment.HitInstance = hit.Instance;
        segment.HitPrimitive = hit.Primitive;
        segment.HitDistanceWorld = hit.Distance;
        segment.HitBarycentric = {hit.U, hit.V};
        segment.EndWorld = segment.OriginWorld + segment.DirectionWorld * hit.Distance;
        segment.Termination = ReferencePathTermination::HitSurface;
        segment.IsDecisionResolved = true;
    }
    if (Positive(surface.Emission) == true &&
        (surface.IsEmissionTwoSided == true || math::Dot(geometricNormal, view) > 0))
    {
        // An emitter missing from the proposal list cannot be light-sampled; BSDF sampling then owns it.
        const uint32 triangleIndex = static_cast<uint32>(instance.FirstTriangle + hit.Primitive);
        float32 pdf = 0;
        if (path.IsPreviousSpecular == true)
        {
            // No light sample reaches a delta lobe's direction; the emission keeps full weight.
        }
        else if (IsResampled(job) == false)
        {
            usize emitter = 0;
            const float32 selection = FindReferenceEmitter(job.Scene, triangleIndex, emitter) == true
                                          ? ComputeEmitterSelection(job, emitter, lights)
                                          : 0;
            pdf = EvaluateTriangleLightPdf(triangle, path.PreviousPoint, point, selection);
        }
        else if (path.Depth > 0 &&
                 EvaluateReferenceResampledLightDensity(job,
                                                        path.Pixel,
                                                        path.Sample,
                                                        path.Depth - 1,
                                                        path.PreviousReceiver,
                                                        ComputeEmissiveCategoryProbability(job, lights),
                                                        triangleIndex,
                                                        ReferenceDirection(path.Ray),
                                                        path.PreviousTargetTotal,
                                                        pdf) != rhi::RasterStatus::Ready)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidEmitterPdf);
        }
        if (math::IsFinite(pdf) == false || pdf < 0)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidEmitterPdf);
        }
        float32 weight =
            path.Depth == 0 || path.IsPreviousSpecular == true
                ? 1
                : (job.Description.OpticalWavelengthWorld > 0 ? 0 : ReferencePowerWeight(path.PreviousPdf, pdf));
        ReferenceOpticalTransmission relayTransmission;
        if (path.Depth > 0 && path.IsPreviousSpecular == true && job.Description.OpticalWavelengthWorld > 0)
        {
            // Relay the emitter's connection back through the glass events to the vertex that ended coherence.
            ++inoutInfo.VisibilityQueries;
            bool isAdmitted = false;
            WavePolarizedField field;
            const rhi::RasterStatus status =
                EvaluateOpticalRelay(job, path, path.OpticalRelay, Offset(point, triangle, view), isAdmitted, field);
            if (ResolveOpticalRelayTransmission(inoutInfo, path, status, isAdmitted, field, relayTransmission) !=
                rhi::RasterStatus::Ready)
            {
                return rhi::RasterStatus::Failed;
            }
            weight *= relayTransmission.Power;
            if (HasLightSubpaths(job) == true)
            {
                weight *= ComputeRelayedEmissionWeight(job, path, triangleIndex, geometricNormal, view, lights);
            }
        }
        weight *= MeasureReferenceConnectedEmission(job, path.Polarization, relayTransmission);
        const math::Vector3 addedEmission =
            math::Hadamard(
                path.Throughput,
                ProjectReferenceSpectrum(path, SampleReferenceEmission(instance, Uv(triangle, hit.U, hit.V)))) *
            weight;
        AddTransport(path, addedEmission, path.Depth, true);
        if (recorderOrNull != nullptr)
        {
            recorderOrNull->IsEmissiveHit = true;
            ReferencePathSegment& segment = recorderOrNull->CurrentSegment;
            segment.LightKind = ReferencePathLightKind::EmissiveTriangle;
            segment.EmitterSourceId = instance.SourceId;
            segment.EmitterIndex = triangleIndex;
            segment.HitInteraction = ReferencePathInteractionKind::Emission;
            segment.PendingRadiance = ResolveReferenceSpectrum(path, addedEmission);
        }
    }
    // Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering", 4th edition (2023),
    // sections 9.2 (Diffuse Reflection) and 14.3 (Scattering from Layered Materials): pbrt-v4's reflection models
    // scatter on whichever side of the surface the viewer is (SameHemisphere, LayeredBxDF twoSided), so a back face
    // reflects as its front does while emission above stays one-sided. Mirroring the geometric and shading normals
    // towards the viewer evaluates these models the same way.
    // https://pbr-book.org/4ed/Reflection_Models/Diffuse_Reflection
    const bool isBackFace = math::Dot(geometricNormal, view) < 0;
    const math::Vector3 scatteringNormal = isBackFace == true ? -geometricNormal : geometricNormal;
    if (path.Depth >= job.Description.MaxDepth || math::Dot(scatteringNormal, view) <= 0)
    {
        if (recorderOrNull != nullptr)
        {
            const bool isDepthLimit = path.Depth >= job.Description.MaxDepth;
            recorderOrNull->IsVertexDepthLimited = isDepthLimit;
            ReferencePathSegment& segment = recorderOrNull->CurrentSegment;
            segment.Termination =
                isDepthLimit == true ? ReferencePathTermination::DepthLimit : ReferencePathTermination::BackFaceCull;
            segment.IsDepthLimited = isDepthLimit;
            segment.IsDecisionResolved = true;
        }
        return ValidContribution(path.Emission) && ValidContribution(path.Direct) && ValidContribution(path.Indirect)
                   ? rhi::RasterStatus::Ready
                   : FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRadiance);
    }
    ReferenceSurfacePoint material;
    if (PrepareReferenceSurface(job,
                                inoutInfo,
                                path,
                                instance,
                                triangle,
                                {hit.U, hit.V},
                                geometricNormal,
                                isBackFace,
                                material) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    ReferenceScatteringVertex vertex
    {
        .TriangleIndex = instance.FirstTriangle + hit.Primitive,
        .PositionWorld = point,
        .ScatteringNormalWorld = scatteringNormal,
        .ViewDirectionWorld = view,
        .Material = material,
    };
    if (isBackFace == false && HasReferenceSubsurface(surface) == true)
    {
        bool isNull = false;
        if (ScatterReferenceSubsurface(job, inoutInfo, path, instance, vertex, isNull) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        if (isNull == true)
        {
            return ValidContribution(path.Emission) == true && ValidContribution(path.Direct) == true &&
                           ValidContribution(path.Indirect) == true
                       ? rhi::RasterStatus::Ready
                       : FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRadiance);
        }
    }
    const ReferenceTriangle& vertexTriangle = job.Scene.Triangles[vertex.TriangleIndex];
    const math::Vector3 vertexPoint = vertex.PositionWorld;
    const math::Vector3 vertexView = vertex.ViewDirectionWorld;
    const math::Vector3 vertexScatteringNormal = vertex.ScatteringNormalWorld;
    const math::Vector3 normal = vertex.Material.ShadingNormalWorld;
    const ReferenceBsdf& bsdf = vertex.Material.Bsdf;
    const bool isSmoothConductor = IsOpticalSmoothConductor(job, bsdf);
    const bool isSpecular = IsReferenceDielectric(bsdf.Scattering.Model) == true || isSmoothConductor == true;
    if (recorderOrNull != nullptr)
    {
        recorderOrNull->VertexInteraction = ClassifyReferenceInteraction(bsdf, isSmoothConductor, false);
        recorderOrNull->CurrentSegment.HitInteraction = recorderOrNull->VertexInteraction;
    }
    // ResampledProjectedSolidAngle keeps the receiver for this vertex's light sample and its continuation's BSDF-hit
    // density; Z-hat is computed once, on first use.
    ReferenceReceiverFrame frame;
    ReferenceTargetTotal targetTotal;
    if (IsResampled(job) == true && isSpecular == false)
    {
        frame = MakeReferenceReceiverFrame(vertexPoint, normal, vertexView, bsdf);
    }
    // Dielectric continuations (including rough glass) and delta mirrors have no competing light proposal.
    const ReferenceLightChoice lightChoice =
        isSpecular == true ? ReferenceLightChoice{} : SelectReferenceLight(job, path, lights);
    ReferenceIncidentLight proposal = SampleReferenceIncidentLight(job, path, lightChoice, vertexPoint);
    float32 lightProbability = EvaluateSampledLightProbability(job, lightChoice, proposal, vertexPoint, lights);
    if (ShouldSampleWaveLight(job, path, lightChoice) == true)
    {
        SampleWaveLightPoint(job, path, lightChoice, vertexPoint, lights, proposal, lightProbability);
    }
    if (math::IsFinite(lightProbability) == false || lightProbability < 0 ||
        ValidContribution(proposal.Radiance) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
    }
    if (lightChoice.Kind == ReferenceLightChoiceKind::ResampledTriangles)
    {
        const rhi::RasterStatus sampled = SampleResampledEmitter(job,
                                                                 inoutInfo,
                                                                 path,
                                                                 vertexTriangle,
                                                                 vertexScatteringNormal,
                                                                 bsdf,
                                                                 normal,
                                                                 vertexView,
                                                                 frame,
                                                                 lightChoice.SelectionPmf,
                                                                 targetTotal,
                                                                 recorderOrNull);
        if (sampled != rhi::RasterStatus::Ready)
        {
            return sampled;
        }
    }
    const ReferenceDirectReceiver receiver
    {
        .TriangleIndex = vertex.TriangleIndex,
        .PositionWorld = vertexPoint,
        .ScatteringNormalWorld = vertexScatteringNormal,
        .ShadingNormalWorld = normal,
        .ViewDirectionWorld = vertexView,
        .SubsurfaceViewWorld = vertex.SubsurfaceViewWorld,
        .CameraForwardDensity =
            isSpecular == false && HasLightSubpaths(job) == true
                ? ComputeCameraForwardDensity(path.SubpathWeights,
                                              vertexPoint,
                                              math::Abs(math::Dot(vertexScatteringNormal, vertexView)))
                : 0.F,
    };
    if (isSpecular == false && job.DirectionalLightCount != 0)
    {
        const ReferenceLightChoice directionalChoice = SelectDirectionalLight(job, path);
        const ReferenceIncidentLight directional =
            SampleReferenceIncidentLight(job, path, directionalChoice, vertexPoint);
        if (directionalChoice.Kind == ReferenceLightChoiceKind::Invalid ||
            ValidContribution(directional.Radiance) == false)
        {
            return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidLightSample);
        }
        const rhi::RasterStatus queued = QueueDirectContribution(job,
                                                                 inoutInfo,
                                                                 path,
                                                                 vertexTriangle,
                                                                 bsdf,
                                                                 receiver,
                                                                 directionalChoice,
                                                                 directional,
                                                                 directionalChoice.SelectionPmf,
                                                                 recorderOrNull);
        if (queued != rhi::RasterStatus::Ready)
        {
            return queued;
        }
    }
    const rhi::RasterStatus queued = QueueDirectContribution(job,
                                                             inoutInfo,
                                                             path,
                                                             vertexTriangle,
                                                             bsdf,
                                                             receiver,
                                                             lightChoice,
                                                             proposal,
                                                             lightProbability,
                                                             recorderOrNull);
    if (queued != rhi::RasterStatus::Ready)
    {
        return queued;
    }
    if (isSpecular == false && IsBidirectional(job) == true && path.Depth + 1 < job.Description.MaxDepth &&
        ConnectLightVertex(job, inoutInfo, path, receiver, bsdf) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    if (isSpecular == false && HasLightSubpaths(job) == true && path.Depth + 1 < job.Description.MaxDepth &&
        ConnectLightSubpath(job, inoutInfo, path, receiver, bsdf) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    ReferenceBsdfSample sample;
    if (isSmoothConductor == true)
    {
        sample = SampleReferenceSmoothConductor(bsdf, normal, vertexView);
    }
    else if (SampleReferenceBsdf(bsdf,
                                 normal,
                                 vertexView,
                                 {ReferenceRandom(job, path, Dimension(job, path, BSDF_LOBE_SLOT)),
                                  ReferenceRandom(job, path, Dimension(job, path, BSDF_FIRST_SLOT)),
                                  ReferenceRandom(job, path, Dimension(job, path, BSDF_SECOND_SLOT))},
                                 sample,
                                 MakeMaterialRandomContext(job, path)) != rhi::RasterStatus::Ready)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidBsdfSample);
    }
    // Transmission continues on the far side of the geometric surface; every other lobe stays on the viewer's.
    const float32 side = math::Dot(vertexScatteringNormal, sample.Direction);
    const bool isTransmitted = sample.IsSpecular == true && math::Dot(normal, sample.Direction) < 0;
    if (recorderOrNull != nullptr)
    {
        recorderOrNull->VertexInteraction = ClassifyReferenceInteraction(bsdf, isSmoothConductor, isTransmitted);
        recorderOrNull->CurrentSegment.HitInteraction = recorderOrNull->VertexInteraction;
    }
    if (sample.Accepted == false || (isTransmitted == true ? side >= 0 : side <= 0))
    {
        if (recorderOrNull != nullptr)
        {
            recorderOrNull->CurrentSegment.Termination = ReferencePathTermination::NullBsdf;
        }
        ++inoutInfo.NullBsdfSamples;
        return rhi::RasterStatus::Ready;
    }
    if (sample.IsSpecular == true || content::scene_format::IsCoatedModel(bsdf.Scattering.Model) == true)
    {
        path.Throughput = math::Hadamard(path.Throughput, ProjectReferenceSpectrum(path, sample.Weight));
    }
    else
    {
        math::Vector3 value = sample.Evaluation.Value;
        if (vertex.SubsurfaceViewWorld != math::Vector3{})
        {
            value = value * ComputeReferenceSubsurfaceTransmission(vertex.SubsurfaceViewWorld, sample.Direction);
        }
        path.Throughput = math::Hadamard(path.Throughput, ProjectReferenceSpectrum(path, value)) *
                          (math::Dot(normal, sample.Direction) / sample.Evaluation.Pdf);
    }
    if (ValidContribution(path.Throughput) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidThroughput);
    }
    if (Positive(path.Throughput) == false)
    {
        if (recorderOrNull != nullptr)
        {
            recorderOrNull->CurrentSegment.Termination = ReferencePathTermination::ZeroThroughput;
        }
        return rhi::RasterStatus::Ready;
    }
    if (IsPolarimetric(job) == true)
    {
        if (sample.IsSpecular == true)
        {
            // The shading normal faces the viewer, as SampleDielectric (reference_dielectric.cpp) and
            // SampleReferenceSmoothConductor require. A smooth conductor reflects with the Fresnel matrix of its index.
            const float32 cosine = math::Dot(normal, vertexView);
            ScatterWavePolarization(
                path.Polarization,
                -sample.Direction,
                normal,
                isSmoothConductor == true
                    ? MakeWaveConductorMueller(cosine, GetReferenceWaveIndex(bsdf))
                    : MakeWaveDielectricMueller(cosine,
                                                GetReferenceDielectricIndex(bsdf),
                                                bsdf.Scattering.Model ==
                                                    content::scene_format::MaterialModel::ThinDielectric,
                                                bsdf.IsViewerInside,
                                                isTransmitted == false),
                1);
        }
        else
        {
            // Coated samples carry a path representation rather than the BSDF value; they depolarize whatever it is.
            ScatterReferenceBsdfPolarization(path.Polarization,
                                             bsdf,
                                             normal,
                                             vertexView,
                                             sample.Direction,
                                             sample.Evaluation.Value);
        }
    }
    if (HasLightSubpaths(job) == true)
    {
        ReferenceSubpathWeights& weights = path.SubpathWeights;
        if (isSpecular == true)
        {
            weights.IsLinkDirect = false;
        }
        else
        {
            float32 sum = 0;
            if (ComputeCameraSubpathSum(job, inoutInfo, path, bsdf, receiver, sample.Direction, sum) !=
                rhi::RasterStatus::Ready)
            {
                return rhi::RasterStatus::Failed;
            }
            weights.HasEarlierDirectLink =
                weights.HasEarlierDirectLink == true || (weights.HasLastRough == true && weights.IsLinkDirect == true);
            weights.Sum = sum;
            weights.LastRoughWorld = vertexPoint;
            weights.LastForwardDensity = receiver.CameraForwardDensity;
            weights.LastLeaveCosine = math::Abs(math::Dot(vertexScatteringNormal, sample.Direction));
            weights.LinkPdf = sample.MisPdf;
            weights.HasLastRough = true;
            weights.IsLinkDirect = true;
        }
    }
    path.PreviousPoint = vertexPoint;
    path.PreviousPdf = sample.MisPdf;
    path.IsPreviousSpecular = sample.IsSpecular;
    path.PreviousReceiver = frame;
    path.PreviousTargetTotal = targetTotal;
    ++path.Depth;
    if (path.Depth >= job.Description.RouletteDepth)
    {
        const auto survival =
            math::Clamp(math::Max(math::Max(path.Throughput.X, path.Throughput.Y), path.Throughput.Z), 0.05F, 0.95F);
        // Roulette uses the post-scatter depth. Preserve existing addresses and use the otherwise
        // unused depth-zero roulette slot for the last legal bounce.
        const uint32 rouletteDepth = path.Depth == LUDUS_REFERENCE_MAX_DEPTH ? 0 : path.Depth;
        const uint16 rouletteDimension =
            ReferenceBounceDimension(job.Description.LightSampling, rouletteDepth, ROULETTE_SLOT);
        if (ReferenceRandom(job, path, rouletteDimension) >= survival)
        {
            if (recorderOrNull != nullptr)
            {
                recorderOrNull->CurrentSegment.Termination = ReferencePathTermination::RussianRoulette;
            }
            ++inoutInfo.RouletteTerminations;
            return rhi::RasterStatus::Ready;
        }
        path.Throughput = path.Throughput / survival;
    }
    const math::Vector3 origin = Offset(vertexPoint, vertexTriangle, sample.Direction);
    if (math::IsFinite(origin) == false)
    {
        return FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRayOrigin);
    }
    if (job.Description.OpticalWavelengthWorld > 0)
    {
        if (sample.IsSpecular == true)
        {
            // A smooth conductor is a reflecting surface event, like a thin pane's reflection: both legs lie outside.
            AppendWaveRelayEvent(path.OpticalRelay,
                                 bsdf.Scattering.Model == content::scene_format::MaterialModel::Dielectric,
                                 isSmoothConductor == true ? 1.0F : GetReferenceDielectricIndex(bsdf),
                                 bsdf.IsViewerInside,
                                 isTransmitted == false,
                                 vertexPoint);
        }
        else
        {
            BeginWaveRelay(path.OpticalRelay, origin);
        }
    }
    path.Next = ReferenceRay(origin, sample.Direction, job.Description.SecondaryDistance);
    path.Next.ExcludedInstancePlusOne = vertexTriangle.Instance + 1;
    path.Next.ExcludedPrimitive = vertexTriangle.Primitive;
    path.HasNext = true;
    path.IsActive = true;
    return ValidContribution(path.Emission) && ValidContribution(path.Direct) && ValidContribution(path.Indirect)
               ? rhi::RasterStatus::Ready
               : FailReferencePath(inoutInfo, path, ReferenceFailure::InvalidRadiance);
}
namespace
{
rhi::RasterStatus
TraceReferenceProbePath(const ReferenceJob& job, ReferenceCaptureInfo& inoutInfo, ReferencePath& inoutPath) noexcept
{
    ReferencePath& path = inoutPath;
    while (path.IsActive == true)
    {
        rhi::RayResult hit;
        if (TraceReferenceOracle(job.Scene, path.Ray, hit) != rhi::RasterStatus::Ready ||
            PrepareReferenceVertex(job, inoutInfo, path, hit) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
        {
            rhi::RayResult visibility;
            if (TraceReferenceShadow(job.Scene, shadow, inoutInfo, path, visibility) != rhi::RasterStatus::Ready)
            {
                return rhi::RasterStatus::Failed;
            }
            if (path.ShadowTransmittances[shadow] > 0)
            {
                path.Indirect = path.Indirect + path.PendingDirects[shadow] * path.ShadowTransmittances[shadow];
            }
        }
        if (path.HasNext == false)
        {
            break;
        }
        path.Ray = path.Next;
    }
    return rhi::RasterStatus::Ready;
}
} // namespace

rhi::RasterStatus EvaluateReferenceDiffuseProbe(const ReferenceJob& job,
                                                ReferenceCaptureInfo& inoutInfo,
                                                const ReferenceProbeAddress& address,
                                                math::Vector3& outIrradiance) noexcept
{
    // The probe's first event is a virtual receiver without a stored frame for the resampled BSDF-hit density.
    if (IsResampled(job) == true)
    {
        return rhi::RasterStatus::Unsupported;
    }
    const ReferenceTriangle& triangle = job.Scene.Triangles[address.TriangleIndex];
    const math::Vector2 barycentric = address.Barycentric;
    const math::Vector3 pointWorld = Position(triangle, barycentric.X, barycentric.Y);
    const math::Vector3 normalWorld = OrientReferenceGeometricNormal(triangle, barycentric.X, barycentric.Y);
    ReferencePath path;
    path.Pixel = address.Stream;
    path.Sample = address.SampleIndex;
    // At a virtual white diffuse receiver, cosine sampling turns the irradiance
    // integral into PI times incoming radiance. Reuse the reference MIS/BSDF
    // transport after this first event. A bounce-only bake skips the analytic
    // light connection at the receiver. Analytic sources remain in later events.
    const usize lights = GetReferenceLightCount(job);
    const ReferenceLightChoice lightChoice = SelectReferenceLight(job, path, lights);
    const bool shouldSampleDirect =
        lightChoice.Kind != ReferenceLightChoiceKind::Analytic || address.ShouldIncludeAnalyticDirect == true;
    const ReferenceIncidentLight proposal = shouldSampleDirect == true
                                                ? SampleReferenceIncidentLight(job, path, lightChoice, pointWorld)
                                                : ReferenceIncidentLight{};
    if (address.ShouldIncludeAnalyticDirect == true && proposal.HasFailed == true)
    {
        return rhi::RasterStatus::Failed;
    }
    const float32 lightProbability = EvaluateSampledLightProbability(job, lightChoice, proposal, pointWorld, lights);
    math::Vector3 directIrradiance;
    const float32 cosine = math::Max(math::Dot(normalWorld, proposal.DirectionWorld), 0.F);
    if (shouldSampleDirect == true && lightProbability > 0 && cosine > 0)
    {
        math::Vector3 originWorld = Offset(pointWorld, triangle, proposal.DirectionWorld);
        math::Vector3 directionWorld = proposal.DirectionWorld;
        float32 distance = proposal.Distance;
        if (proposal.HasFiniteEndpoint == true)
        {
            math::Vector3 endpointWorld = proposal.PositionWorld;
            if (proposal.IsDelta == false &&
                math::TryOffsetRayOrigin(
                    {proposal.PositionWorld, proposal.ErrorWorld, proposal.NormalWorld, -directionWorld},
                    endpointWorld) != math::MathStatus::Success)
            {
                return rhi::RasterStatus::Failed;
            }
            const math::Vector3 deltaWorld = endpointWorld - originWorld;
            distance = math::Length(deltaWorld);
            if (distance <= 0)
            {
                return rhi::RasterStatus::Failed;
            }
            directionWorld = deltaWorld / distance;
            distance = proposal.IsDelta == true ? math::NextFloatDown(distance) : ComputeSurfaceEndpointLimit(distance);
        }
        path.Shadows[0] = ReferenceRay(originWorld, directionWorld, distance);
        path.Shadows[0].VisibilityOnly = 1;
        PreparePaneWalk(job, proposal, 0, path);
        rhi::RayResult visibility;
        if (TraceReferenceShadow(job.Scene, 0, inoutInfo, path, visibility) != rhi::RasterStatus::Ready)
        {
            return rhi::RasterStatus::Failed;
        }
        if (path.ShadowTransmittances[0] > 0)
        {
            const float32 weight =
                proposal.IsDelta == true ? 1 : ReferencePowerWeight(lightProbability, cosine / math::kPiF);
            directIrradiance = proposal.Radiance * (cosine / lightProbability * weight * path.ShadowTransmittances[0]);
        }
    }
    const float32 radius = math::Sqrt(ReferenceRandom(job, path, 0));
    const float32 angle = math::kTauF * ReferenceRandom(job, path, 1);
    const float32 cosineSample = math::Sqrt(math::Max(0.F, 1 - radius * radius));
    const math::Vector3 upWorld = math::Abs(normalWorld.Y) > .9F ? math::Vector3{1, 0, 0} : math::Vector3{0, 1, 0};
    const math::Vector3 tangentWorld = ReferenceNormalize(math::Cross(upWorld, normalWorld));
    const math::Vector3 bitangentWorld = math::Cross(normalWorld, tangentWorld);
    const math::Vector3 directionWorld =
        ReferenceNormalize(tangentWorld * (radius * math::Cos(angle)) + bitangentWorld * (radius * math::Sin(angle)) +
                           normalWorld * cosineSample);
    path.Depth = 1;
    path.Throughput = {math::kPiF, math::kPiF, math::kPiF};
    path.PreviousPoint = pointWorld;
    path.PreviousPdf = cosineSample / math::kPiF;
    path.Ray =
        ReferenceRay(Offset(pointWorld, triangle, directionWorld), directionWorld, job.Description.SecondaryDistance);
    if (TraceReferenceProbePath(job, inoutInfo, path) != rhi::RasterStatus::Ready)
    {
        return rhi::RasterStatus::Failed;
    }
    const math::Vector3 irradiance = directIrradiance + path.Direct + path.Indirect;
    if (ValidContribution(irradiance) == false)
    {
        return rhi::RasterStatus::Failed;
    }
    outIrradiance = irradiance;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus TraceReferenceGiProbe(const ReferenceJob& job,
                                        ReferenceCaptureInfo& inoutInfo,
                                        const ReferenceProbeAddress& address,
                                        math::Vector3 positionWorld,
                                        math::Vector3 directionWorld,
                                        math::Vector3& outRadiance) noexcept
{
    ReferencePath path;
    path.Pixel = address.TriangleIndex;
    path.Sample = address.SampleIndex;
    // The probe is a virtual receiver. At least one material vertex must scatter the
    // selected analytic sources before their energy can reach it.
    path.Depth = 1;
    path.PreviousPoint = positionWorld;
    path.Ray = ReferenceRay(positionWorld, directionWorld, job.Description.SecondaryDistance);
    const rhi::RasterStatus status = TraceReferenceProbePath(job, inoutInfo, path);
    const math::Vector3 radiance = path.Indirect;
    if (status != rhi::RasterStatus::Ready || ValidContribution(radiance) == false)
    {
        return rhi::RasterStatus::Failed;
    }
    outRadiance = radiance;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus TraceReferencePathFromJob(const ReferenceJob& job,
                                            const ReferencePathTraceRequest& request,
                                            ReferencePathTraceResult& outResult) noexcept
{
    if (job.Info.Traversal != ReferenceTraversal::CpuOracle || job.Description.OpticalWavelengthWorld > 0 ||
        job.StrandScene.Spans.IsEmpty() == false)
    {
        return rhi::RasterStatus::Unsupported;
    }
    if (request.PixelX >= job.Description.Width || request.PixelY >= job.Description.Height ||
        request.Sample >= MAX_REFERENCE_TRACE_SAMPLE)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    if (request.ExpectedRevision != 0 && job.Info.Revision != request.ExpectedRevision)
    {
        return rhi::RasterStatus::InvalidState;
    }
    if (request.ShouldCheckSeed == true && job.Description.Seed != request.ExpectedSeed)
    {
        return rhi::RasterStatus::InvalidState;
    }
    const uint64 startedTicks = time::NowTicks();
    ReferencePathTraceResult result{};
    result.CaptureRevision = job.Info.Revision;
    result.Seed = job.Description.Seed;
    result.Width = job.Description.Width;
    result.Height = job.Description.Height;
    result.PixelX = request.PixelX;
    result.PixelY = request.PixelY;
    result.PixelIndex = request.PixelY * job.Description.Width + request.PixelX;
    result.Sample = request.Sample;
    result.MaxDepth = job.Description.MaxDepth;
    result.RouletteDepth = job.Description.RouletteDepth;
    result.SamplerVersion = job.Info.SamplerVersion;
    result.LightSampling = job.Description.LightSampling;
    result.IsCenterRays = job.Description.CenterRays;
    result.WorldToClip = job.Description.WorldToClip;
    result.CameraPositionWorld = job.Description.CameraPosition;
    result.RecordStrideBytes = sizeof(ReferencePathSegment);
    result.IsScopeSingleSample = true;

    ReferenceCaptureInfo scratchInfo = job.Info;
    ReferencePath path{};
    path.Pixel = result.PixelIndex;
    path.Sample = request.Sample;
    const rhi::RasterStatus primaryStatus = GenerateReferencePrimary(job, path, path.Ray);
    if (primaryStatus != rhi::RasterStatus::Ready)
    {
        result.PathTermination = ReferencePathTermination::Invalid;
        result.Failure = scratchInfo.Failure;
        result.ElapsedNanoseconds = time::NowTicks() - startedTicks;
        outResult = result;
        return primaryStatus;
    }

    ReferencePathTraceRecorder recorder{};
    uint32 parentSequence = REFERENCE_PATH_NO_INDEX;
    uint32 parentInstance = REFERENCE_PATH_NO_INDEX;
    uint32 parentPrimitive = REFERENCE_PATH_NO_INDEX;
    uint64 parentSourceId = 0;
    ReferencePathInteractionKind parentInteraction = ReferencePathInteractionKind::None;
    ReferencePathSegmentKind currentKind = ReferencePathSegmentKind::Primary;

    while (true)
    {
        if (ShouldCancelTrace(request) == true)
        {
            result.IsCancelled = true;
            result.PathTermination = ReferencePathTermination::Truncated;
            if (parentSequence != REFERENCE_PATH_NO_INDEX && parentSequence < result.RecordedSegments &&
                request.Output.GetDataOrNull() != nullptr)
            {
                request.Output.GetDataOrNull()[parentSequence].HasUnrecordedDescendant = true;
            }
            break;
        }
        recorder.CurrentSegment = {};
        recorder.CurrentSegment.Sequence = static_cast<uint32>(result.TotalSegments);
        recorder.CurrentSegment.ParentSequence = parentSequence;
        recorder.CurrentSegment.ParentInstance = parentInstance;
        recorder.CurrentSegment.ParentPrimitive = parentPrimitive;
        recorder.CurrentSegment.ParentSourceId = parentSourceId;
        recorder.CurrentSegment.ParentInteraction = parentInteraction;
        recorder.CurrentSegment.Kind = currentKind;
        recorder.CurrentSegment.Depth = path.Depth;
        recorder.CurrentSegment.OriginWorld = ReferenceOrigin(path.Ray);
        recorder.CurrentSegment.DirectionWorld = ReferenceDirection(path.Ray);
        recorder.CurrentSegment.MinDistanceWorld = path.Ray.MinDistance;
        recorder.CurrentSegment.MaxDistanceWorld = path.Ray.MaxDistance;
        recorder.CurrentSegment.HitDistanceWorld = path.Ray.MaxDistance;
        recorder.CurrentSegment.EndWorld =
            recorder.CurrentSegment.OriginWorld + recorder.CurrentSegment.DirectionWorld * path.Ray.MaxDistance;

        rhi::RayResult hit{};
        const rhi::RasterStatus traceStatus = TraceReferenceOracle(job.Scene, path.Ray, hit);
        if (traceStatus != rhi::RasterStatus::Ready)
        {
            recorder.CurrentSegment.Termination = ReferencePathTermination::Invalid;
            bool wasRecorded = false;
            AppendRecordedSegment(request, recorder.CurrentSegment, result, wasRecorded);
            static_cast<void>(wasRecorded);
            result.PathTermination = ReferencePathTermination::Invalid;
            result.Failure = scratchInfo.Failure;
            result.ElapsedNanoseconds = time::NowTicks() - startedTicks;
            outResult = result;
            return traceStatus;
        }
        const rhi::RasterStatus vertexStatus = PrepareReferenceVertex(job, scratchInfo, path, hit, &recorder);
        if (vertexStatus != rhi::RasterStatus::Ready)
        {
            recorder.CurrentSegment.Termination = ReferencePathTermination::Invalid;
            bool wasRecorded = false;
            AppendRecordedSegment(request, recorder.CurrentSegment, result, wasRecorded);
            static_cast<void>(wasRecorded);
            result.PathTermination = ReferencePathTermination::Invalid;
            result.Failure = scratchInfo.Failure;
            result.ElapsedNanoseconds = time::NowTicks() - startedTicks;
            outResult = result;
            return vertexStatus;
        }
        const usize currentIndex = result.TotalSegments;
        bool wasCurrentRecorded = false;
        AppendRecordedSegment(request, recorder.CurrentSegment, result, wasCurrentRecorded);
        if (wasCurrentRecorded == false && parentSequence != REFERENCE_PATH_NO_INDEX &&
            parentSequence < result.RecordedSegments && request.Output.GetDataOrNull() != nullptr)
        {
            request.Output.GetDataOrNull()[parentSequence].HasUnrecordedDescendant = true;
        }

        for (uint32 shadowIndex = 0; shadowIndex < path.ShadowCount; ++shadowIndex)
        {
            if (ShouldCancelTrace(request) == true)
            {
                result.IsCancelled = true;
                result.PathTermination = ReferencePathTermination::Truncated;
                if (wasCurrentRecorded == true && currentIndex < result.RecordedSegments &&
                    request.Output.GetDataOrNull() != nullptr)
                {
                    request.Output.GetDataOrNull()[currentIndex].HasUnrecordedDescendant = true;
                }
                break;
            }
            rhi::RayResult visibility{};
            const rhi::RasterStatus shadowStatus =
                TraceReferenceShadow(job.Scene, shadowIndex, scratchInfo, path, visibility);
            if (shadowStatus != rhi::RasterStatus::Ready || visibility.Hit > 1)
            {
                result.PathTermination = ReferencePathTermination::Invalid;
                result.Failure = scratchInfo.Failure;
                result.ElapsedNanoseconds = time::NowTicks() - startedTicks;
                outResult = result;
                return rhi::RasterStatus::Failed;
            }
            const float32 transmittance = path.ShadowTransmittances[shadowIndex];
            if (shadowIndex < recorder.PendingShadowCount)
            {
                ReferencePathSegment& shadowSegment = recorder.PendingShadows[shadowIndex];
                shadowSegment.Sequence = static_cast<uint32>(result.TotalSegments);
                shadowSegment.ParentSequence = static_cast<uint32>(currentIndex);
                if (transmittance <= 0)
                {
                    shadowSegment.HasHit = true;
                    shadowSegment.Termination = ReferencePathTermination::Occluded;
                    shadowSegment.HitDistanceWorld = visibility.Distance;
                    shadowSegment.HitBarycentric = {visibility.U, visibility.V};
                    shadowSegment.HitInstance = visibility.Instance;
                    shadowSegment.HitPrimitive = visibility.Primitive;
                    if (visibility.Instance < job.Scene.InstanceCount)
                    {
                        shadowSegment.HitSourceId = job.Scene.Instances[visibility.Instance].SourceId;
                    }
                    shadowSegment.EndWorld =
                        shadowSegment.OriginWorld + shadowSegment.DirectionWorld * visibility.Distance;
                }
                else
                {
                    shadowSegment.HasHit = false;
                    shadowSegment.Termination = ReferencePathTermination::Visible;
                    shadowSegment.PendingRadiance = shadowSegment.PendingRadiance * transmittance;
                    shadowSegment.HitDistanceWorld = shadowSegment.MaxDistanceWorld;
                    shadowSegment.EndWorld =
                        shadowSegment.OriginWorld + shadowSegment.DirectionWorld * shadowSegment.MaxDistanceWorld;
                }
                shadowSegment.IsDecisionResolved = true;
                bool wasShadowRecorded = false;
                AppendRecordedSegment(request, shadowSegment, result, wasShadowRecorded);
                if (wasShadowRecorded == false && wasCurrentRecorded == true &&
                    currentIndex < result.RecordedSegments && request.Output.GetDataOrNull() != nullptr)
                {
                    request.Output.GetDataOrNull()[currentIndex].HasUnrecordedDescendant = true;
                }
            }
            if (transmittance > 0)
            {
                const math::Vector3 transmitted = path.PendingDirects[shadowIndex] * transmittance;
                if (path.DirectDepth == 0)
                {
                    path.Direct = path.Direct + transmitted;
                }
                else
                {
                    path.Indirect = path.Indirect + transmitted;
                }
            }
        }
        path.ShadowCount = 0;
        if (result.IsCancelled == true)
        {
            break;
        }
        if (path.HasNext == false)
        {
            result.PathTermination = recorder.CurrentSegment.Termination;
            break;
        }
        if (result.TotalSegments >= request.Output.GetSize() && wasCurrentRecorded == true &&
            currentIndex < result.RecordedSegments && request.Output.GetDataOrNull() != nullptr)
        {
            request.Output.GetDataOrNull()[currentIndex].HasUnrecordedDescendant = true;
        }
        parentSequence = static_cast<uint32>(currentIndex);
        parentInstance = recorder.VertexInstance;
        parentPrimitive = recorder.VertexPrimitive;
        parentSourceId = recorder.VertexSourceId;
        parentInteraction = recorder.VertexInteraction;
        currentKind = ReferencePathSegmentKind::Continuation;
        path.Ray = path.Next;
    }

    result.Emission = path.Emission;
    result.Direct = path.Direct;
    result.Indirect = path.Indirect;
    result.RetainedBytes = result.RecordedSegments * sizeof(ReferencePathSegment);
    result.ElapsedNanoseconds = time::NowTicks() - startedTicks;
    outResult = result;
    return rhi::RasterStatus::Ready;
}
} // namespace ludus::graphics::renderer::internal
