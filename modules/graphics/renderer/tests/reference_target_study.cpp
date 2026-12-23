#include "reference_target_study.h"

#include "../src/internal/reference_dielectric.h"

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/orthonormal_basis.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/threading/thread.hpp>

// Thanks to Eric Veach, "Robust Monte Carlo Methods for Light Transport Simulation", PhD thesis, Stanford University,
// 1997, sections 5.2 (Non-symmetry due to refraction) and 5.3 (Non-symmetry due to shading normals),
// https://graphics.stanford.edu/papers/veach_thesis/ , and to Matt Pharr, Wenzel Jakob and Greg Humphreys,
// "Physically Based Rendering", 4th edition (2023), section 9.5.2 (Non-Symmetric Scattering and Refraction),
// https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF . TraceLightBatch samples RT1's radiance-mode BSDFs from
// the light side and applies both corrections, so it measures particle flux and the adjoint of RT1's camera integral.
// The formulas are restated; no code is copied.
namespace ludus::graphics::renderer::testing
{
namespace
{
namespace format = content::scene_format;
using Status = rhi::RasterStatus;

constexpr usize TRIANGLE_CORNERS = 3;
/// Clip distances of ludus_reference_benchmark, so both tools launch the same primary rays.
constexpr float32 NEAR_DISTANCE = .05F;
constexpr float32 FAR_DISTANCE = 100;
/// RT1's traversal allowance per triangle extent (BuildReferenceJob).
constexpr float32 TRAVERSAL_ERROR_SCALE = 2e-6F;
/// Light paths use their own addressed stream, `RTLT`.
constexpr uint32 LIGHT_RANDOM_DOMAIN = 0x52544C54;
/// A camera connection stops this fraction short of the pinhole.
constexpr float32 CONNECTION_SHORTENING = 1e-5F;
constexpr uint32 MAX_STUDY_THREADS = 64;
constexpr uint32 NO_TEXTURE = ~uint32{0};
constexpr math::Vector3d LUMINANCE_WEIGHTS{.2126, .7152, .0722};

/// Random dimensions of a light path's emission event (event zero).
enum class EmissionDimension : uint16
{
    Triangle,
    BarycentricFirst,
    BarycentricSecond,
    DirectionFirst,
    DirectionSecond,
    Side,
};
/// Random dimensions of every scattering event (event one onwards).
enum class ScatteringDimension : uint16
{
    Lobe,
    First,
    Second,
};

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
bool IsEmissive(const resources::SceneMaterial& material) noexcept
{
    return material.Emission.X > 0 || material.Emission.Y > 0 || material.Emission.Z > 0;
}
bool IsObjectKept(const resources::SceneMaterial& material, StudyObjects objects) noexcept
{
    const bool isDielectric = internal::IsReferenceDielectric(material.Scattering.Model);
    switch (objects)
    {
        case StudyObjects::All:
            return true;
        case StudyObjects::WithoutDielectrics:
            return isDielectric == false;
        case StudyObjects::EmittersAndReceivers:
            return IsEmissive(material) == true || material.Scattering.Model == format::MaterialModel::Diffuse;
        case StudyObjects::EmittersOnly:
            return IsEmissive(material);
    }
    return false;
}
bool IsMaterialSupported(const resources::SceneMaterial& material) noexcept
{
    const format::MaterialModel model = material.Scattering.Model;
    const bool isModelSupported =
        model == format::MaterialModel::Diffuse || model == format::MaterialModel::Conductor ||
        model == format::MaterialModel::Dielectric || model == format::MaterialModel::ThinDielectric ||
        model == format::MaterialModel::MetallicRoughness || model == format::MaterialModel::DiffuseConductorMix;
    return isModelSupported == true && material.IsAlphaMasked == false && material.SurfaceTexture == NO_TEXTURE &&
           material.EmissionTexture == NO_TEXTURE && material.HasEmissionPower == false &&
           material.IsEmissionDisplayOnly == false;
}
void PrepareSurface(const resources::SceneMaterial& material, internal::ReferenceSurfaceData& outSurface) noexcept
{
    math::Vector3 tint{1, 1, 1};
    if (material.HasSourceMaterial == true)
    {
        tint = material.Reflectance;
    }
    else if (material.Texture == NO_TEXTURE)
    {
        tint = {};
    }
    outSurface.Bsdf = {tint, material.Metallic, material.Roughness};
    outSurface.Bsdf.Scattering = format::GetSurfaceReflectionScattering(material.Scattering);
    outSurface.Program = material.Program;
    outSurface.Tint = {tint.X, tint.Y, tint.Z, 1};
    outSurface.Emission = material.Emission;
    outSurface.IsEmissionTwoSided = material.IsEmissionTwoSided;
    outSurface.HasTexture = material.Texture != NO_TEXTURE;
    outSurface.AreAuthoredInputsEnabled = true;
    if (outSurface.HasTexture == true)
    {
        outSurface.Sampler.Filter = rhi::RasterFilter::Linear;
        outSurface.Sampler.U = outSurface.Sampler.V =
            material.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
    }
}
/// The world triangle that BuildReferenceJob prepares for one mesh primitive; false for a nonfinite result.
bool PrepareTriangle(const resources::SceneMesh& mesh,
                     const resources::SceneObject& object,
                     const math::Matrix3& normalMatrix,
                     usize primitive,
                     internal::ReferenceTriangle& outTriangle) noexcept
{
    StaticArray<math::Vector3, TRIANGLE_CORNERS> positionsMesh{};
    for (usize corner = 0; corner < TRIANGLE_CORNERS; ++corner)
    {
        const uint32 vertex = mesh.Indices[primitive * TRIANGLE_CORNERS + corner];
        positionsMesh[corner] = mesh.Positions[vertex];
        outTriangle.Positions[corner] = math::TransformPoint(object.Transform, mesh.Positions[vertex]);
        outTriangle.Normals[corner] = internal::ReferenceNormalize(normalMatrix * mesh.Normals[vertex]);
        outTriangle.Uvs[corner] = mesh.Texcoords[vertex];
        outTriangle.Colors[corner] = {1, 1, 1, 1};
        if (math::IsFinite(outTriangle.Positions[corner]) == false)
        {
            return false;
        }
        const math::Vector3 error = internal::ComputeReferencePositionError(object.Transform, mesh.Positions[vertex]);
        outTriangle.Error = {math::Max(outTriangle.Error.X, error.X),
                             math::Max(outTriangle.Error.Y, error.Y),
                             math::Max(outTriangle.Error.Z, error.Z)};
    }
    float32 extent = 0;
    for (usize corner = 1; corner < TRIANGLE_CORNERS; ++corner)
    {
        const math::Vector3 edge = outTriangle.Positions[corner] - outTriangle.Positions[0];
        extent = math::Max(extent, math::Max(math::Abs(edge.X), math::Max(math::Abs(edge.Y), math::Abs(edge.Z))));
    }
    const float32 traversalError = extent * TRAVERSAL_ERROR_SCALE;
    outTriangle.Error = outTriangle.Error + math::Vector3{traversalError, traversalError, traversalError};
    const math::Vector3 areaVector = math::Cross(outTriangle.Positions[1] - outTriangle.Positions[0],
                                                 outTriangle.Positions[2] - outTriangle.Positions[0]);
    outTriangle.Area = math::Length(areaVector) * 0.5F;
    outTriangle.GeometricNormal = internal::ReferenceNormalize(
        normalMatrix * math::Cross(positionsMesh[1] - positionsMesh[0], positionsMesh[2] - positionsMesh[0]));
    if (math::Length(outTriangle.GeometricNormal) == 0)
    {
        outTriangle.GeometricNormal = internal::ReferenceNormalize(areaVector);
    }
    return math::IsFinite(outTriangle.Area);
}
/// Material and orientation of a hit, seen from viewWorld, as reference_path.cpp's PrepareReferenceSurface builds it.
struct StudyVertex final
{
    const internal::ReferenceTriangle* TriangleOrNull = nullptr;
    math::Vector3 PositionWorld{};
    /// Geometric and interpolated normals turned to the viewer's side.
    math::Vector3 GeometricNormalWorld{};
    math::Vector3 ShadingNormalWorld{};
    ReferenceBsdf Bsdf;
};
void PrepareStudyVertex(const internal::ReferenceJob& job,
                        const internal::ReferenceTriangle& triangle,
                        math::Vector2 barycentric,
                        math::Vector3 viewWorld,
                        StudyVertex& outVertex) noexcept
{
    const internal::ReferenceInstance& instance = job.Scene.Instances[triangle.Instance];
    const internal::ReferenceSurfaceData& surface = *instance.Surface;
    const float32 u = barycentric.X;
    const float32 v = barycentric.Y;
    math::Vector3 geometricNormal = internal::OrientReferenceGeometricNormal(triangle, u, v);
    math::Vector3 normal = geometricNormal;
    static_cast<void>(math::TryNormalize(internal::InterpolateReferenceShadingNormal(triangle, u, v), normal));
    const bool isBackFace = math::Dot(geometricNormal, viewWorld) < 0;
    if (isBackFace == true)
    {
        geometricNormal = -geometricNormal;
        normal = -normal;
    }
    const math::Vector4 texel =
        internal::SampleReferenceTexture(instance, internal::InterpolateReferenceUv(triangle, u, v));
    outVertex.TriangleOrNull = &triangle;
    outVertex.PositionWorld = internal::InterpolateReferencePosition(triangle, u, v);
    outVertex.GeometricNormalWorld = geometricNormal;
    outVertex.ShadingNormalWorld = normal;
    outVertex.Bsdf = surface.Bsdf;
    outVertex.Bsdf.BaseColor = math::Hadamard({texel.X, texel.Y, texel.Z}, outVertex.Bsdf.BaseColor);
    outVertex.Bsdf.IsViewerInside = isBackFace;
    outVertex.Bsdf.Profile = job.Description.MaterialProfile;
}
/// A ray leaving a triangle, excluding it as RT1's continuation and shadow rays do; false for an invalid offset.
bool MakeLeavingRay(const internal::ReferenceTriangle& triangle,
                    math::Vector3 positionWorld,
                    math::Vector3 directionWorld,
                    float32 distance,
                    rhi::RayInput& outRay) noexcept
{
    math::Vector3 originWorld;
    if (math::TryOffsetRayOrigin({positionWorld, triangle.Error, triangle.GeometricNormal, directionWorld},
                                 originWorld) != math::MathStatus::Success)
    {
        return false;
    }
    outRay = internal::ReferenceRay(originWorld, directionWorld, distance);
    outRay.ExcludedInstancePlusOne = triangle.Instance + 1;
    outRay.ExcludedPrimitive = triangle.Primitive;
    return true;
}
void AddStatistics(StudyPixelStatistics& inoutStatistics, float64 luminance) noexcept
{
    if (luminance <= 0)
    {
        return;
    }
    inoutStatistics.NonzeroCount += 1;
    inoutStatistics.Sum += luminance;
    inoutStatistics.SquareSum += luminance * luminance;
    inoutStatistics.Maximum = math::Max(inoutStatistics.Maximum, luminance);
}

/// One RT1 CPU path, the loop of TraceReferencePathFromJob without its recorder.
Status TraceCameraPath(const internal::ReferenceJob& job,
                       uint32 pixel,
                       uint32 sample,
                       ReferenceCaptureInfo& inoutInfo,
                       math::Vector3& outRadiance) noexcept
{
    internal::ReferencePath path{};
    path.Pixel = pixel;
    path.Sample = sample;
    Status status = internal::GenerateReferencePrimary(job, path, path.Ray);
    while (status == Status::Ready)
    {
        rhi::RayResult hit{};
        ++inoutInfo.ClosestQueries;
        status = internal::TraceReferenceOracle(job.Scene, path.Ray, hit);
        if (status == Status::Ready)
        {
            status = internal::PrepareReferenceVertex(job, inoutInfo, path, hit);
        }
        for (uint32 shadow = 0; status == Status::Ready && shadow < path.ShadowCount; ++shadow)
        {
            rhi::RayResult visibility{};
            ++inoutInfo.VisibilityQueries;
            status = internal::TraceReferenceOracle(job.Scene, path.Shadows[shadow], visibility);
            if (status == Status::Ready && visibility.Hit == 0)
            {
                math::Vector3& radiance = path.DirectDepth == 0 ? path.Direct : path.Indirect;
                radiance = radiance + path.PendingDirects[shadow];
            }
        }
        path.ShadowCount = 0;
        if (path.HasNext == false)
        {
            break;
        }
        path.HasNext = false;
        path.Ray = path.Next;
    }
    outRadiance = path.Emission + path.Direct + path.Indirect;
    return status;
}

struct CameraWorker final
{
    const StudyScene* SceneOrNull = nullptr;
    StudyBatchImage* ImageOrNull = nullptr;
    BorrowedView<StudyPixelStatistics> Statistics{nullptr, 0};
    ReferenceCaptureInfo Info;
    StudyCameraCounts Counts;
    uint32 SamplesPerPixel = 0;
    uint32 Index = 0;
    uint32 Stride = 1;

    void operator()() noexcept
    {
        const internal::ReferenceJob& job = SceneOrNull->GetJob();
        const uint32 pixelCount = job.Description.Width * job.Description.Height;
        for (uint32 pixel = Index; pixel < pixelCount; pixel += Stride)
        {
            math::Vector3d sum{};
            for (uint32 sample = 0; sample < SamplesPerPixel; ++sample)
            {
                math::Vector3 radiance;
                ++Counts.Paths;
                if (TraceCameraPath(job, pixel, sample, Info, radiance) != Status::Ready)
                {
                    ++Counts.InvalidPaths;
                    continue;
                }
                const math::Vector3d wideRadiance = Widen(radiance);
                const float64 luminance = ComputeStudyLuminance(wideRadiance);
                Counts.NonzeroPaths += luminance > 0 ? 1 : 0;
                AddStatistics(Statistics.GetDataOrNull()[pixel], luminance);
                sum = sum + wideRadiance;
            }
            ImageOrNull->Pixels[pixel] = sum * (1 / static_cast<float64>(SamplesPerPixel));
        }
        Counts.RouletteTerminations = Info.RouletteTerminations;
        Counts.ClosestQueries = Info.ClosestQueries;
        Counts.VisibilityQueries = Info.VisibilityQueries;
    }
};

struct LightWorker final
{
    const StudyScene* SceneOrNull = nullptr;
    Array<math::Vector3d> Pixels;
    Array<StudyPixelStatistics> Statistics;
    StudyFlux Flux;
    float64 LargestEscape = 0;
    uint64 ParticleCount = 0;
    uint64 Index = 0;
    uint64 Stride = 1;

    void operator()() noexcept
    {
        for (uint64 particle = Index; particle < ParticleCount; particle += Stride)
        {
            traceParticle(particle);
        }
    }

private:
    [[nodiscard]] float32 sample(uint64 particle, uint32 event, uint16 dimension) const noexcept
    {
        return math::SampleFloat01(SceneOrNull->GetLightKey(), {particle, event, dimension});
    }
    void addLoss(StudyFluxLoss loss, math::Vector3d flux) noexcept
    {
        math::Vector3d& total = Flux.Losses[static_cast<usize>(loss)];
        total = total + flux;
    }
    /// Add flux times scattering toward the pinhole to the box-filtered pixel that sees positionWorld.
    void connectCamera(const internal::ReferenceTriangle& triangle,
                       math::Vector3 positionWorld,
                       math::Vector3 toCameraWorld,
                       float32 distance,
                       math::Vector3d intensity) noexcept
    {
        const internal::ReferenceJob& job = SceneOrNull->GetJob();
        const ReferenceCaptureDescription& description = job.Description;
        const float64 cameraCosine = -static_cast<float64>(math::Dot(toCameraWorld, SceneOrNull->GetForwardWorld()));
        if (cameraCosine <= 0)
        {
            return;
        }
        const math::Vector4 clip =
            description.WorldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
        if (clip.W <= 0)
        {
            return;
        }
        const float32 column = (clip.X / clip.W + 1) * 0.5F * static_cast<float32>(description.Width);
        const float32 row = (1 - clip.Y / clip.W) * 0.5F * static_cast<float32>(description.Height);
        if ((column >= 0 && column < static_cast<float32>(description.Width) && row >= 0 &&
             row < static_cast<float32>(description.Height)) == false)
        {
            return;
        }
        rhi::RayInput ray;
        rhi::RayResult visibility{};
        if (MakeLeavingRay(triangle, positionWorld, toCameraWorld, distance * (1 - CONNECTION_SHORTENING), ray) ==
            false)
        {
            return;
        }
        ray.VisibilityOnly = 1;
        if (internal::TraceReferenceOracle(job.Scene, ray, visibility) != Status::Ready || visibility.Hit != 0)
        {
            return;
        }
        const float64 wideDistance = static_cast<float64>(distance);
        const math::Vector3d radiance = intensity * (1 / (wideDistance * wideDistance * SceneOrNull->GetPixelArea() *
                                                          cameraCosine * cameraCosine * cameraCosine));
        const usize pixel = static_cast<usize>(row) * description.Width + static_cast<usize>(column);
        Pixels[pixel] = Pixels[pixel] + radiance;
        AddStatistics(Statistics[pixel], ComputeStudyLuminance(radiance));
        ++Flux.SplatCount;
    }
    void connectVertex(const StudyVertex& vertex, math::Vector3 lightWorld, math::Vector3d flux) noexcept
    {
        const math::Vector3 offset = SceneOrNull->GetJob().Description.CameraPosition - vertex.PositionWorld;
        const float32 distance = math::Length(offset);
        const math::Vector3 toCamera = internal::ReferenceNormalize(offset);
        const float32 geometricCosine = math::Dot(vertex.GeometricNormalWorld, toCamera);
        ReferenceBsdfEvaluation evaluation;
        if (geometricCosine <= 0 || math::Dot(vertex.ShadingNormalWorld, toCamera) <= 0 ||
            EvaluateReferenceBsdf(vertex.Bsdf, vertex.ShadingNormalWorld, toCamera, lightWorld, evaluation) !=
                Status::Ready)
        {
            return;
        }
        const float64 scale = static_cast<float64>(math::Dot(vertex.ShadingNormalWorld, lightWorld)) /
                              static_cast<float64>(math::Dot(vertex.GeometricNormalWorld, lightWorld)) *
                              static_cast<float64>(geometricCosine);
        if (scale <= 0)
        {
            return;
        }
        connectCamera(*vertex.TriangleOrNull,
                      vertex.PositionWorld,
                      toCamera,
                      distance,
                      math::Hadamard(flux, Widen(evaluation.Value)) * scale);
    }
    /// Launch one particle: its ray and its flux. False when the draw yields no particle.
    [[nodiscard]] bool launchParticle(uint64 particle, rhi::RayInput& outRay, math::Vector3d& outFlux) noexcept
    {
        const internal::ReferenceJob& job = SceneOrNull->GetJob();
        const internal::ReferenceEmissiveTriangleSelection selection =
            internal::SelectReferenceEmissiveTriangle(job.Scene,
                                                      SceneOrNull->GetLightKey(),
                                                      {particle, 0, static_cast<uint16>(EmissionDimension::Triangle)});
        if (selection.HasSample == false)
        {
            return false;
        }
        const internal::ReferenceTriangle& triangle = job.Scene.Triangles[selection.TriangleIndex];
        const internal::ReferenceInstance& instance = job.Scene.Instances[triangle.Instance];
        const float32 root = math::Sqrt(sample(particle, 0, static_cast<uint16>(EmissionDimension::BarycentricFirst)));
        const float32 u = root * (1 - sample(particle, 0, static_cast<uint16>(EmissionDimension::BarycentricSecond)));
        const float32 v = root - u;
        const math::Vector3 positionWorld = internal::InterpolateReferencePosition(triangle, u, v);
        math::Vector3 normalWorld = internal::OrientReferenceGeometricNormal(triangle, u, v);
        float64 sides = 1;
        if (instance.Surface->IsEmissionTwoSided == true)
        {
            sides = 2;
            normalWorld =
                sample(particle, 0, static_cast<uint16>(EmissionDimension::Side)) < 0.5F ? normalWorld : -normalWorld;
        }
        const math::Vector3d emission =
            Widen(internal::SampleReferenceEmission(instance, internal::InterpolateReferenceUv(triangle, u, v)));
        // Emitted radiance over the area density; the cosine direction density contributes the factor pi below.
        const math::Vector3d radiosity =
            emission * (sides * static_cast<float64>(triangle.Area) / static_cast<float64>(selection.SelectionPmf));
        const math::Vector3 offset = job.Description.CameraPosition - positionWorld;
        const math::Vector3 toCamera = internal::ReferenceNormalize(offset);
        const float32 cameraCosine = math::Dot(normalWorld, toCamera);
        if (cameraCosine > 0)
        {
            connectCamera(triangle,
                          positionWorld,
                          toCamera,
                          math::Length(offset),
                          radiosity * static_cast<float64>(cameraCosine));
        }
        const math::OrthonormalBasis basis = math::MakeOrthonormalBasis(normalWorld);
        const float32 radiusSquared = sample(particle, 0, static_cast<uint16>(EmissionDimension::DirectionFirst));
        const float32 radius = math::Sqrt(radiusSquared);
        const float32 angle =
            math::kTauF * sample(particle, 0, static_cast<uint16>(EmissionDimension::DirectionSecond));
        const math::Vector3 directionWorld = internal::ReferenceNormalize(
            basis.Tangent * (radius * math::Cos(angle)) + basis.Bitangent * (radius * math::Sin(angle)) +
            normalWorld * math::Sqrt(math::Max(0.0F, 1 - radiusSquared)));
        outFlux = radiosity * math::kPi;
        return math::Dot(normalWorld, directionWorld) > 0 &&
               MakeLeavingRay(triangle, positionWorld, directionWorld, job.Description.SecondaryDistance, outRay);
    }
    void addEscape(math::Vector3 directionWorld, math::Vector3d flux, int32 mediumDepth) noexcept
    {
        const float64 luminance = ComputeStudyLuminance(flux);
        Flux.Escaped = Flux.Escaped + flux;
        if (mediumDepth != 0)
        {
            Flux.UnbalancedEscape = Flux.UnbalancedEscape + flux;
        }
        LargestEscape = math::Max(LargestEscape, luminance);
        const float32 turn = math::Atan2(directionWorld.Z, directionWorld.X) / math::kTauF;
        const float32 band = (directionWorld.Y + 1) * 0.5F * static_cast<float32>(STUDY_ESCAPE_COSINE_BANDS);
        const float32 sector = (turn < 0 ? turn + 1 : turn) * static_cast<float32>(STUDY_ESCAPE_AZIMUTH_SECTORS);
        const usize bandIndex = math::Min(static_cast<usize>(math::Max(band, 0.0F)), STUDY_ESCAPE_COSINE_BANDS - 1);
        const usize sectorIndex = math::Min(static_cast<usize>(sector), STUDY_ESCAPE_AZIMUTH_SECTORS - 1);
        Flux.EscapeBins[bandIndex * STUDY_ESCAPE_AZIMUTH_SECTORS + sectorIndex] += luminance;
    }
    /// Scatter flux at a vertex and prepare the next ray; false ends the path with its loss already recorded.
    [[nodiscard]] bool scatter(const StudyVertex& vertex,
                               math::Vector3 viewWorld,
                               math::Vector3 samples,
                               int32& inoutMediumDepth,
                               math::Vector3d& inoutFlux,
                               rhi::RayInput& outRay) noexcept
    {
        const format::MaterialModel model = vertex.Bsdf.Scattering.Model;
        const bool isDielectric = internal::IsReferenceDielectric(model);
        const StudyFluxLoss materialLoss =
            isDielectric == true
                ? StudyFluxLoss::Dielectric
                : (model == format::MaterialModel::Diffuse ? StudyFluxLoss::Diffuse : StudyFluxLoss::Conductor);
        ReferenceBsdfSample scattered;
        if (SampleReferenceBsdf(vertex.Bsdf, vertex.ShadingNormalWorld, viewWorld, samples, scattered) != Status::Ready)
        {
            addLoss(StudyFluxLoss::Invalid, inoutFlux);
            return false;
        }
        const float32 geometricSide = math::Dot(vertex.GeometricNormalWorld, scattered.Direction);
        const float32 shadingSide = math::Dot(vertex.ShadingNormalWorld, scattered.Direction);
        const bool isTransmitted = scattered.IsSpecular == true && shadingSide < 0;
        if (scattered.Accepted == false || (isTransmitted == true ? geometricSide >= 0 : geometricSide <= 0))
        {
            addLoss(scattered.Accepted == false ? materialLoss : StudyFluxLoss::GeometricSide, inoutFlux);
            return false;
        }
        math::Vector3d weight = Widen(scattered.Weight);
        if (isTransmitted == true && model == format::MaterialModel::Dielectric)
        {
            if (SceneOrNull->GetSettings().IsImportanceTransport == true)
            {
                // The radiance-mode weight carries the solid-angle compression 1 / relativeEta^2; flux does not.
                const float64 eta = static_cast<float64>(internal::GetReferenceDielectricIndex(vertex.Bsdf));
                const float64 relativeEta = vertex.Bsdf.IsViewerInside == true ? 1 / eta : eta;
                weight = weight * (relativeEta * relativeEta);
            }
            inoutMediumDepth += vertex.Bsdf.IsViewerInside == true ? -1 : 1;
        }
        const math::Vector3d scatteredFlux = math::Hadamard(inoutFlux, weight);
        addLoss(materialLoss, inoutFlux - scatteredFlux);
        const float64 correction = static_cast<float64>(math::Abs(math::Dot(vertex.ShadingNormalWorld, viewWorld))) *
                                   static_cast<float64>(math::Abs(geometricSide)) /
                                   (static_cast<float64>(math::Abs(math::Dot(vertex.GeometricNormalWorld, viewWorld))) *
                                    static_cast<float64>(math::Abs(shadingSide)));
        inoutFlux = scatteredFlux * correction;
        addLoss(StudyFluxLoss::ShadingNormal, scatteredFlux - inoutFlux);
        if (ComputeStudyLuminance(inoutFlux) <= 0)
        {
            return false;
        }
        if (MakeLeavingRay(*vertex.TriangleOrNull,
                           vertex.PositionWorld,
                           scattered.Direction,
                           SceneOrNull->GetJob().Description.SecondaryDistance,
                           outRay) == false)
        {
            addLoss(StudyFluxLoss::Invalid, inoutFlux);
            return false;
        }
        return true;
    }
    void traceParticle(uint64 particle) noexcept
    {
        const internal::ReferenceJob& job = SceneOrNull->GetJob();
        rhi::RayInput ray;
        math::Vector3d flux{};
        if (launchParticle(particle, ray, flux) == false)
        {
            return;
        }
        Flux.Launched = Flux.Launched + flux;
        bool hasReachedDiffuse = false;
        int32 mediumDepth = 0;
        for (uint32 event = 1;; ++event)
        {
            rhi::RayResult hit{};
            const math::Vector3 directionWorld = internal::ReferenceDirection(ray);
            if (internal::TraceReferenceOracle(job.Scene, ray, hit) != Status::Ready)
            {
                addLoss(StudyFluxLoss::Invalid, flux);
                return;
            }
            if (hit.Hit == 0)
            {
                addEscape(directionWorld, flux, mediumDepth);
                return;
            }
            const internal::ReferenceTriangle& triangle =
                job.Scene.Triangles[job.Scene.Instances[hit.Instance].FirstTriangle + hit.Primitive];
            const math::Vector3 viewWorld = -directionWorld;
            StudyVertex vertex;
            PrepareStudyVertex(job, triangle, {hit.U, hit.V}, viewWorld, vertex);
            const format::MaterialModel model = vertex.Bsdf.Scattering.Model;
            Flux.Arrivals[hit.Instance] += ComputeStudyLuminance(flux);
            const bool isReceiver = model == format::MaterialModel::Diffuse &&
                                    job.Scene.Instances[hit.Instance].Surface->Emission == math::Vector3{};
            if (hasReachedDiffuse == false && isReceiver == true)
            {
                hasReachedDiffuse = true;
                Flux.FirstDiffuseArrivals[hit.Instance] += ComputeStudyLuminance(flux);
            }
            if (event > job.Description.MaxDepth)
            {
                addLoss(StudyFluxLoss::DepthLimit, flux);
                return;
            }
            if (math::Dot(vertex.GeometricNormalWorld, viewWorld) <= 0)
            {
                addLoss(StudyFluxLoss::Invalid, flux);
                return;
            }
            if (internal::IsReferenceDielectric(model) == false)
            {
                connectVertex(vertex, viewWorld, flux);
            }
            const math::Vector3 samples{sample(particle, event, static_cast<uint16>(ScatteringDimension::Lobe)),
                                        sample(particle, event, static_cast<uint16>(ScatteringDimension::First)),
                                        sample(particle, event, static_cast<uint16>(ScatteringDimension::Second))};
            if (scatter(vertex, viewWorld, samples, mediumDepth, flux, ray) == false)
            {
                return;
            }
        }
    }
};
/// Run every worker on its own thread; false when a thread cannot start. Started workers are always joined.
template <typename Worker>
[[nodiscard]] bool RunWorkers(Array<Worker>& inoutWorkers) noexcept
{
    StaticArray<threading::Thread, MAX_STUDY_THREADS> threads;
    bool isOk = true;
    for (usize index = 0; index < inoutWorkers.GetSize(); ++index)
    {
        isOk = threads[index].Start(inoutWorkers[index]) == threading::ThreadStatus::Ok && isOk == true;
    }
    for (threading::Thread& thread : threads)
    {
        if (thread.IsJoinable() == true)
        {
            isOk = thread.Join() == threading::ThreadStatus::Ok && isOk == true;
        }
    }
    return isOk;
}
void AddFlux(const StudyFlux& source, StudyFlux& inoutTotal) noexcept
{
    inoutTotal.Launched = inoutTotal.Launched + source.Launched;
    inoutTotal.Escaped = inoutTotal.Escaped + source.Escaped;
    inoutTotal.UnbalancedEscape = inoutTotal.UnbalancedEscape + source.UnbalancedEscape;
    inoutTotal.SplatCount += source.SplatCount;
    for (usize loss = 0; loss < source.Losses.GetSize(); ++loss)
    {
        inoutTotal.Losses[loss] = inoutTotal.Losses[loss] + source.Losses[loss];
    }
    for (usize bin = 0; bin < source.EscapeBins.GetSize(); ++bin)
    {
        inoutTotal.EscapeBins[bin] += source.EscapeBins[bin];
    }
    for (usize instance = 0; instance < source.Arrivals.GetSize(); ++instance)
    {
        inoutTotal.Arrivals[instance] += source.Arrivals[instance];
        inoutTotal.FirstDiffuseArrivals[instance] += source.FirstDiffuseArrivals[instance];
    }
}
void ScaleFlux(StudyFlux& inoutFlux, float64 scale) noexcept
{
    inoutFlux.Launched = inoutFlux.Launched * scale;
    inoutFlux.Escaped = inoutFlux.Escaped * scale;
    inoutFlux.UnbalancedEscape = inoutFlux.UnbalancedEscape * scale;
    for (math::Vector3d& loss : inoutFlux.Losses)
    {
        loss = loss * scale;
    }
    for (float64& bin : inoutFlux.EscapeBins)
    {
        bin *= scale;
    }
    for (usize instance = 0; instance < inoutFlux.Arrivals.GetSize(); ++instance)
    {
        inoutFlux.Arrivals[instance] *= scale;
        inoutFlux.FirstDiffuseArrivals[instance] *= scale;
    }
}
} // namespace

float64 ComputeStudyLuminance(math::Vector3d value) noexcept
{
    return math::Dot(value, LUMINANCE_WEIGHTS);
}
rhi::RasterStatus StudyScene::Build(const resources::SceneDefinition& scene, const StudySettings& settings) noexcept
{
    if (settings.Width == 0 || settings.Height == 0 || settings.MaxDepth == 0 || settings.RouletteDepth == 0 ||
        mJob.Scene.Triangles.IsEmpty() == false)
    {
        return Status::InvalidDescription;
    }
    if (scene.Lights.IsEmpty() == false || scene.Environment.Width != 0 || scene.Environment.Rgb != math::Vector3{})
    {
        return Status::Unsupported;
    }
    mSettings = settings;
    usize triangleCount = 0;
    for (usize index = 0; index < scene.Objects.GetSize(); ++index)
    {
        const resources::SceneObject& object = scene.Objects[index];
        const resources::SceneMaterial& material = scene.Materials[object.Material];
        if (IsObjectKept(material, settings.Objects) == false)
        {
            continue;
        }
        if (IsMaterialSupported(material) == false)
        {
            return Status::Unsupported;
        }
        if (mSourceObjects.TryAdd(static_cast<uint32>(index)) == false)
        {
            return Status::OutOfMemory;
        }
        triangleCount += scene.Meshes[object.Mesh].Indices.GetSize() / TRIANGLE_CORNERS;
    }
    internal::ReferenceSceneData& data = mJob.Scene;
    if (mSurfaces.TryResize(scene.Materials.GetSize()) == false ||
        data.Instances.TryResize(mSourceObjects.GetSize()) == false || data.Triangles.TryResize(triangleCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize material = 0; material < scene.Materials.GetSize(); ++material)
    {
        PrepareSurface(scene.Materials[material], mSurfaces[material]);
        if (settings.HasEmitterReflectance == true && IsEmissive(scene.Materials[material]) == true)
        {
            internal::ReferenceSurfaceData& surface = mSurfaces[material];
            surface.Bsdf = {settings.EmitterReflectance, 0, 1};
            surface.Bsdf.Scattering.Model = format::MaterialModel::Diffuse;
            surface.HasTexture = false;
        }
    }
    data.Bounds = math::EmptyAabb3();
    usize triangleAt = 0;
    for (const uint32 source : mSourceObjects)
    {
        const resources::SceneObject& object = scene.Objects[source];
        const resources::SceneMesh& mesh = scene.Meshes[object.Mesh];
        const resources::SceneMaterial& material = scene.Materials[object.Material];
        internal::ReferenceInstance& instance = data.Instances[data.InstanceCount];
        instance.Surface = &mSurfaces[object.Material];
        instance.SourceId = object.SourceId;
        instance.FirstTriangle = triangleAt;
        instance.TriangleCount = mesh.Indices.GetSize() / TRIANGLE_CORNERS;
        if (instance.Surface->HasTexture == true)
        {
            const resources::SceneTexture& texture = scene.Textures[material.Texture];
            instance.Texture = {texture.Pixels.GetData(),
                                texture.Pixels.GetSize(),
                                texture.Pixels.GetSize() / texture.Height,
                                texture.Width,
                                texture.Height,
                                texture.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm
                                                         : rhi::RasterFormat::Rgba8Srgb};
        }
        math::Matrix3 normalMatrix;
        if (math::TryNormalMatrix(object.Transform, {}, normalMatrix) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        for (usize primitive = 0; primitive < instance.TriangleCount; ++primitive, ++triangleAt)
        {
            internal::ReferenceTriangle& triangle = data.Triangles[triangleAt];
            triangle.Instance = static_cast<uint32>(data.InstanceCount);
            triangle.Primitive = static_cast<uint32>(primitive);
            if (PrepareTriangle(mesh, object, normalMatrix, primitive, triangle) == false)
            {
                return Status::Unsupported;
            }
            for (const math::Vector3& position : triangle.Positions)
            {
                data.Bounds = math::Merge(data.Bounds, {position, position});
            }
            if (triangle.Area > 0 && IsEmissive(material) == true)
            {
                const float64 sides = material.IsEmissionTwoSided == true ? 2 : 1;
                mLaunchPower =
                    mLaunchPower + Widen(material.Emission) * (math::kPi * sides * static_cast<float64>(triangle.Area));
                if (data.Emitters.TryAdd(static_cast<uint32>(triangleAt)) == false)
                {
                    return Status::OutOfMemory;
                }
            }
        }
        ++data.InstanceCount;
    }
    Status status = internal::BuildReferenceBvh(data);
    if (status == Status::Ready)
    {
        status = internal::BuildReferenceEmitterSelection(data);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const float32 aspect = static_cast<float32>(settings.Width) / static_cast<float32>(settings.Height);
    math::Matrix4 view;
    math::Matrix4 projection;
    if (math::TryLookAt(scene.Eye, scene.Target, scene.Up, view) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov, aspect, NEAR_DISTANCE, FAR_DISTANCE, projection) !=
            math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    ReferenceCaptureDescription& description = mJob.Description;
    description.WorldToClip = projection * view;
    description.CameraPosition = scene.Eye;
    description.ReverseZ = true;
    description.Width = settings.Width;
    description.Height = settings.Height;
    description.MaxDepth = settings.MaxDepth;
    description.RouletteDepth = settings.RouletteDepth;
    description.LightSampling = settings.LightSampling;
    mJob.IsCpuOnly = true;
    mJob.Info.Traversal = ReferenceTraversal::CpuOracle;
    mForwardWorld = internal::ReferenceNormalize(scene.Target - scene.Eye);
    const float64 halfFov = static_cast<float64>(scene.VerticalFov) * 0.5;
    const float64 halfHeight = math::Sin(halfFov) / math::Cos(halfFov);
    const float64 pixelHeight = 2 * halfHeight / static_cast<float64>(settings.Height);
    const float64 pixelWidth = 2 * halfHeight * static_cast<float64>(aspect) / static_cast<float64>(settings.Width);
    mPixelArea = pixelHeight * pixelWidth;
    status = internal::PrepareReferenceCamera(mJob);
    return status == Status::Ready ? SetSeed(0) : status;
}
rhi::RasterStatus StudyScene::SetSeed(uint64 seed) noexcept
{
    math::RandomKey cameraKey;
    math::RandomKey lightKey;
    if (math::TryMakeRandomKey(seed, internal::REFERENCE_RANDOM_DOMAIN, cameraKey) != math::MathStatus::Success ||
        math::TryMakeRandomKey(seed, LIGHT_RANDOM_DOMAIN, lightKey) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    mJob.Description.Seed = seed;
    mJob.Key = cameraKey;
    mLightKey = lightKey;
    return Status::Ready;
}
bool TraceCameraBatch(const StudyScene& scene,
                      uint32 samplesPerPixel,
                      uint32 threads,
                      StudyBatchImage& outImage,
                      BorrowedView<StudyPixelStatistics> inoutStatistics,
                      StudyCameraCounts& inoutCounts) noexcept
{
    const usize pixels = usize(scene.GetSettings().Width) * scene.GetSettings().Height;
    Array<CameraWorker> workers;
    if (samplesPerPixel == 0 || threads == 0 || threads > MAX_STUDY_THREADS || inoutStatistics.GetSize() != pixels ||
        outImage.Pixels.TryResize(pixels) == false || workers.TryResize(threads) == false)
    {
        return false;
    }
    for (uint32 index = 0; index < threads; ++index)
    {
        CameraWorker& worker = workers[index];
        worker.SceneOrNull = &scene;
        worker.ImageOrNull = &outImage;
        worker.Statistics = inoutStatistics;
        worker.SamplesPerPixel = samplesPerPixel;
        worker.Index = index;
        worker.Stride = threads;
    }
    const bool isOk = RunWorkers(workers);
    uint64 invalidPaths = 0;
    for (const CameraWorker& worker : workers)
    {
        inoutCounts.Paths += worker.Counts.Paths;
        inoutCounts.NonzeroPaths += worker.Counts.NonzeroPaths;
        inoutCounts.InvalidPaths += worker.Counts.InvalidPaths;
        inoutCounts.RouletteTerminations += worker.Counts.RouletteTerminations;
        inoutCounts.ClosestQueries += worker.Counts.ClosestQueries;
        inoutCounts.VisibilityQueries += worker.Counts.VisibilityQueries;
        invalidPaths += worker.Counts.InvalidPaths;
    }
    return isOk == true && invalidPaths == 0;
}
bool TraceLightBatch(const StudyScene& scene,
                     uint64 particles,
                     uint32 threads,
                     StudyBatchImage& outImage,
                     BorrowedView<StudyPixelStatistics> inoutStatistics,
                     StudyFlux& outFlux) noexcept
{
    const usize pixels = usize(scene.GetSettings().Width) * scene.GetSettings().Height;
    const usize instances = scene.GetJob().Scene.InstanceCount;
    Array<LightWorker> workers;
    StudyFlux total;
    if (particles == 0 || threads == 0 || threads > MAX_STUDY_THREADS || inoutStatistics.GetSize() != pixels ||
        outImage.Pixels.TryResize(pixels) == false || workers.TryResize(threads) == false ||
        total.Arrivals.TryResize(instances) == false || total.FirstDiffuseArrivals.TryResize(instances) == false)
    {
        return false;
    }
    for (uint32 index = 0; index < threads; ++index)
    {
        LightWorker& worker = workers[index];
        worker.SceneOrNull = &scene;
        worker.ParticleCount = particles;
        worker.Index = index;
        worker.Stride = threads;
        if (worker.Pixels.TryResize(pixels) == false || worker.Statistics.TryResize(pixels) == false ||
            worker.Flux.Arrivals.TryResize(instances) == false ||
            worker.Flux.FirstDiffuseArrivals.TryResize(instances) == false)
        {
            return false;
        }
    }
    if (RunWorkers(workers) == false)
    {
        return false;
    }
    const float64 scale = 1 / static_cast<float64>(particles);
    float64 largestEscape = 0;
    for (const LightWorker& worker : workers)
    {
        AddFlux(worker.Flux, total);
        largestEscape = math::Max(largestEscape, worker.LargestEscape);
    }
    const float64 escaped = ComputeStudyLuminance(total.Escaped);
    total.LargestEscapeShare = escaped > 0 ? largestEscape / escaped : 0;
    total.Particles = particles;
    ScaleFlux(total, scale);
    for (usize pixel = 0; pixel < pixels; ++pixel)
    {
        math::Vector3d sum{};
        StudyPixelStatistics& statistics = inoutStatistics.GetDataOrNull()[pixel];
        for (const LightWorker& worker : workers)
        {
            const StudyPixelStatistics& source = worker.Statistics[pixel];
            sum = sum + worker.Pixels[pixel];
            statistics.NonzeroCount += source.NonzeroCount;
            statistics.Sum += source.Sum;
            statistics.SquareSum += source.SquareSum;
            statistics.Maximum = math::Max(statistics.Maximum, source.Maximum);
        }
        outImage.Pixels[pixel] = sum * scale;
    }
    outFlux = core::Move(total);
    return true;
}
bool ClassifyPixels(const StudyScene& scene, uint32 raysPerPixel, Array<uint32>& outObjects) noexcept
{
    const internal::ReferenceJob& job = scene.GetJob();
    const uint32 pixels = job.Description.Width * job.Description.Height;
    if (raysPerPixel == 0 || outObjects.TryResize(pixels) == false)
    {
        return false;
    }
    for (uint32 pixel = 0; pixel < pixels; ++pixel)
    {
        for (uint32 sample = 0; sample < raysPerPixel; ++sample)
        {
            internal::ReferencePath path{};
            path.Pixel = pixel;
            path.Sample = sample;
            rhi::RayResult hit{};
            if (internal::GenerateReferencePrimary(job, path, path.Ray) != Status::Ready ||
                internal::TraceReferenceOracle(job.Scene, path.Ray, hit) != Status::Ready)
            {
                return false;
            }
            const uint32 object = hit.Hit == 0 ? STUDY_EMPTY_PIXEL : scene.GetSourceObject(hit.Instance);
            if (sample == 0)
            {
                outObjects[pixel] = object;
            }
            else if (outObjects[pixel] != object)
            {
                outObjects[pixel] = STUDY_MIXED_PIXEL;
                break;
            }
        }
    }
    return true;
}
} // namespace ludus::graphics::renderer::testing
