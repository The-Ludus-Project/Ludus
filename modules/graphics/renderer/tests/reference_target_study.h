#pragma once

// Device-free target study for difficult specular lighting (REF5, issue #3842). It measures one cooked scene with
// the shipped RT1 CPU path code in independent batches and with an independent light-tracing estimate of the same
// depth-limited integral, and keeps escaped flux, receiver flux and camera response apart. It is a measurement, not a
// renderer estimator: RT1 does not call it, and it has no GPU counterpart. benchmark-scenes.md, "Difficult lighting
// targets", declares the integral, the controls, the tolerances and the results.
#include "../src/internal/reference_data.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;

/// Objects kept from the cooked scene.
enum class StudyObjects : uint8
{
    All,
    /// The exposed-emitter control: every smooth or rough dielectric is removed.
    WithoutDielectrics,
    /// The bare-emitter control: only emissive objects and diffuse receivers remain.
    EmittersAndReceivers,
    /// Emissive objects alone, for the launched and escaped power of the emitter itself.
    EmittersOnly,
};
struct StudySettings final
{
    uint32 Width = 0;
    uint32 Height = 0;
    /// Scattering events between emission and camera, as ReferenceCaptureDescription::MaxDepth.
    uint32 MaxDepth = 0;
    /// RT1's roulette start; MaxDepth disables roulette. The light tracer never plays roulette.
    uint32 RouletteDepth = 0;
    ReferenceLightSampling LightSampling = ReferenceLightSampling::UniformArea;
    StudyObjects Objects = StudyObjects::All;
    /// Replace the emitters' cooked surface with a Lambertian one of EmitterReflectance. The importer cooks a required
    /// emitter with a white surface (best-effort-scene-import.md), whatever its authored reflectance.
    bool HasEmitterReflectance = false;
    math::Vector3 EmitterReflectance{};
    /// False keeps RT1's radiance-mode transmission weight on light paths: the rejected control that a flux
    /// measurement must fail.
    bool IsImportanceTransport = true;
};
/// Region identity of a pixel whose primary rays do not all reach one object, and of a pixel that sees nothing.
inline constexpr uint32 STUDY_MIXED_PIXEL = ~uint32{0} - 1;
inline constexpr uint32 STUDY_EMPTY_PIXEL = ~uint32{0};

/// One cooked scene prepared exactly as Renderer::State::BuildReferenceJob prepares it, without a device.
class StudyScene final
{
public:
    StudyScene() = default;
    StudyScene(const StudyScene&) = delete;
    StudyScene& operator=(const StudyScene&) = delete;
    StudyScene(StudyScene&&) = delete;
    StudyScene& operator=(StudyScene&&) = delete;
    ~StudyScene() = default;

    /// Build triangles, BVH, emitter selection and camera from a decoded scene, which must outlive this object.
    /// Analytic lights, environments, tangent maps and masked materials return Unsupported. Call once.
    [[nodiscard]] rhi::RasterStatus Build(const resources::SceneDefinition& scene,
                                          const StudySettings& settings) noexcept;
    /// Select the root seed of the next camera or light batch.
    [[nodiscard]] rhi::RasterStatus SetSeed(uint64 seed) noexcept;

    [[nodiscard]] const internal::ReferenceJob& GetJob() const noexcept
    {
        return mJob;
    }
    [[nodiscard]] const StudySettings& GetSettings() const noexcept
    {
        return mSettings;
    }
    [[nodiscard]] math::RandomKey GetLightKey() const noexcept
    {
        return mLightKey;
    }
    [[nodiscard]] math::Vector3 GetForwardWorld() const noexcept
    {
        return mForwardWorld;
    }
    /// Pixel area on the image plane at unit distance.
    [[nodiscard]] float64 GetPixelArea() const noexcept
    {
        return mPixelArea;
    }
    /// Index of a kept instance in SceneDefinition::Objects.
    [[nodiscard]] uint32 GetSourceObject(usize instance) const noexcept
    {
        return mSourceObjects[instance];
    }
    /// Analytic one-sided launch power, pi times radiance times area over every emitter, in RGB.
    [[nodiscard]] math::Vector3d GetLaunchPower() const noexcept
    {
        return mLaunchPower;
    }

private:
    internal::ReferenceJob mJob;
    Array<internal::ReferenceSurfaceData> mSurfaces;
    Array<uint32> mSourceObjects;
    StudySettings mSettings;
    math::RandomKey mLightKey;
    math::Vector3 mForwardWorld{};
    math::Vector3d mLaunchPower{};
    float64 mPixelArea = 0;
};

/// Per-pixel concentration of the luminance contributions over every batch.
struct StudyPixelStatistics final
{
    float64 NonzeroCount = 0;
    float64 Sum = 0;
    float64 SquareSum = 0;
    float64 Maximum = 0;
};
/// One batch image, the mean RGB over the batch's samples.
struct StudyBatchImage final
{
    Array<math::Vector3d> Pixels;
};
struct StudyCameraCounts final
{
    uint64 Paths = 0;
    uint64 NonzeroPaths = 0;
    uint64 InvalidPaths = 0;
    uint64 RouletteTerminations = 0;
    uint64 ClosestQueries = 0;
    uint64 VisibilityQueries = 0;
};
/// Where launched flux ends. ShadingNormal is the signed net change of the interpolated-normal correction.
enum class StudyFluxLoss : uint8
{
    Diffuse,
    Conductor,
    /// Dielectric samples without a valid microfacet event, and their weight deficit: the single-scattering loss of
    /// rough glass.
    Dielectric,
    /// Samples of any material whose direction leaves the interpolated normal's side but not the triangle's.
    GeometricSide,
    ShadingNormal,
    DepthLimit,
    Invalid,
    Count,
};
/// Equal-solid-angle escape directions: four Y-cosine bands times eight azimuth sectors.
inline constexpr usize STUDY_ESCAPE_COSINE_BANDS = 4;
inline constexpr usize STUDY_ESCAPE_AZIMUTH_SECTORS = 8;
inline constexpr usize STUDY_ESCAPE_BINS = STUDY_ESCAPE_COSINE_BANDS * STUDY_ESCAPE_AZIMUTH_SECTORS;
/// Flux totals of one light batch, already divided by its particle count, in the units of GetLaunchPower.
struct StudyFlux final
{
    math::Vector3d Launched{};
    math::Vector3d Escaped{};
    /// Part of Escaped that left with an unbalanced count of dielectric entries and exits, through an open mesh edge
    /// or overlapping solids.
    math::Vector3d UnbalancedEscape{};
    StaticArray<math::Vector3d, static_cast<usize>(StudyFluxLoss::Count)> Losses{};
    StaticArray<float64, STUDY_ESCAPE_BINS> EscapeBins{};
    /// Luminance flux that reaches each instance, first diffuse arrivals and all arrivals.
    Array<float64> FirstDiffuseArrivals;
    Array<float64> Arrivals;
    uint64 Particles = 0;
    uint64 SplatCount = 0;
    /// Largest escaped luminance flux of one particle over the batch's escaped total.
    float64 LargestEscapeShare = 0;
};

/// Trace samplesPerPixel RT1 CPU paths for every pixel with the scene's current seed. The image equals a CpuOracle
/// capture of the same description up to accumulation rounding. outImage and inoutStatistics need one entry per
/// pixel; false reports an allocation, thread or path failure.
[[nodiscard]] bool TraceCameraBatch(const StudyScene& scene,
                                    uint32 samplesPerPixel,
                                    uint32 threads,
                                    StudyBatchImage& outImage,
                                    BorrowedView<StudyPixelStatistics> inoutStatistics,
                                    StudyCameraCounts& inoutCounts) noexcept;
/// Trace particles from the emitters with importance-mode dielectric transport, connecting each non-dielectric
/// vertex and each emission point to the pinhole. The image omits only paths whose vertex next to the camera is a
/// dielectric, so it estimates RT1's integral wherever no primary ray reaches one.
[[nodiscard]] bool TraceLightBatch(const StudyScene& scene,
                                   uint64 particles,
                                   uint32 threads,
                                   StudyBatchImage& outImage,
                                   BorrowedView<StudyPixelStatistics> inoutStatistics,
                                   StudyFlux& outFlux) noexcept;
/// Object of every pixel: the SceneDefinition object that all raysPerPixel jittered primary rays reach, or
/// STUDY_MIXED_PIXEL / STUDY_EMPTY_PIXEL.
[[nodiscard]] bool ClassifyPixels(const StudyScene& scene, uint32 raysPerPixel, Array<uint32>& outObjects) noexcept;
[[nodiscard]] float64 ComputeStudyLuminance(math::Vector3d value) noexcept;
} // namespace ludus::graphics::renderer::testing
