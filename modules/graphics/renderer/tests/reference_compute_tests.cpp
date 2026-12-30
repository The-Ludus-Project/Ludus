#include "../shaders/renderer_reference_layout.h"
#include "../shaders/wave_connection_layout.h"
#include "../src/internal/spectral_sensor.h"
#include "anisotropic_ggx_oracle.h"
#include "anisotropic_ltc_trial.h"
#include "baseline_renderer_reference.h"
#include "baseline_renderer_reference_optical.h"
#include "baseline_renderer_reference_permuted.h"
#include "baseline_renderer_reference_reduce.h"
#include "baseline_renderer_reference_repeat_closest.h"
#include "baseline_renderer_reference_repeat_visibility.h"
#include "birefringent_plate_reference.h"
#include "dispersive_prism_fixture.h"
#include "fresnel_reference.h"
#include "l6_scene.h"
#include "material_program_fixtures.h"
#include "microfacet_random_walk.h"
#include "reference_hdr_check.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_lit.h"
#include "renderer_lit_shadow.h"
#include "renderer_output.h"
#include "renderer_reference.h"
#include "renderer_reference_optical.h"
#include "renderer_reference_permuted.h"
#include "renderer_reference_reduce.h"
#include "renderer_reference_repeat_closest.h"
#include "renderer_reference_repeat_visibility.h"
#include "renderer_shadow.h"
#include "thin_emitter_scene.h"
#if defined(LUDUS_TEST_RAY)
#    include "ray_query.h"
#endif
#include <catch2/generators/catch_generators.hpp>

#include <ludus/content/scene_format/conductor_spectrum.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/environment.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/rhi.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_capture.hpp>

#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>

// CPU oracle / GPU-compute parity for the RT1 reference integral. Both paths read
// the same addressed Philox dimensions, so matching samples follow matching paths;
// differences come from float32 traversal/arithmetic on the device.
namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;
using S = rhi::RasterStatus;
constexpr usize CPU_BUDGET = usize{64} * 1024 * 1024;
constexpr usize GPU_BUDGET = usize{64} * 1024 * 1024;
constexpr uint32 CPU_TILE_PIXELS = 256;
constexpr uint64 TIMEOUT = 60 * time::NANOSECONDS_PER_SECOND;
constexpr uint64 COLD_CAPTURE_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration COMPLETION_POLL_INTERVAL = time::Milliseconds(1);
constexpr uint64 NANOSECONDS_PER_MILLISECOND = time::NANOSECONDS_PER_SECOND / 1000;

struct Session final
{
    rr::Renderer Renderer;
    rr::MaterialProgram Program;
    rr::Snapshot Snapshot;
};
/// The program a GPU-compute Prepare traces with: the LUSL recipes or their Slang original (renderer_reference.slang),
/// which LUSL L5d wave 2 keeps as their differential oracle.
enum class KernelSource : uint8
{
    Lusl,
    SlangOriginal,
};
/// The trace kernel of a raw-AOV case: the production kernel or a wavefront hit-shading diagnostic
/// (renderer-systems.md, "Qualify wavefront hit shading"), whose transport and committed samples are unchanged.
enum class ReferenceDiagnostic : uint8
{
    None,
    RepeatedClosestTraversals,
    RepeatedVisibilityTraversals,
    PermutedPixels,
};
/// Trace, optical trace and reduce kernels of one program.
struct ReferenceKernels final
{
    rhi::RasterShaderDescription Trace{};
    rhi::RasterShaderDescription OpticalTrace{};
    rhi::RasterShaderDescription Reduce{};
};
ReferenceKernels GetReferenceKernels(KernelSource source, ReferenceDiagnostic diagnostic) noexcept
{
    const bool isLusl = source == KernelSource::Lusl;
    ReferenceKernels kernels
    {
        .Trace =
            isLusl == true ? shaders::renderer_reference::Compute() : shaders::baseline_renderer_reference::Compute(),
        .OpticalTrace = isLusl == true ? shaders::renderer_reference_optical::Compute()
                                       : shaders::baseline_renderer_reference_optical::Compute(),
        .Reduce = isLusl == true ? shaders::renderer_reference_reduce::Compute()
                                 : shaders::baseline_renderer_reference_reduce::Compute(),
    };
    switch (diagnostic)
    {
        case ReferenceDiagnostic::None:
            break;
        case ReferenceDiagnostic::RepeatedClosestTraversals:
            kernels.Trace = isLusl == true ? shaders::renderer_reference_repeat_closest::Compute()
                                           : shaders::baseline_renderer_reference_repeat_closest::Compute();
            break;
        case ReferenceDiagnostic::RepeatedVisibilityTraversals:
            kernels.Trace = isLusl == true ? shaders::renderer_reference_repeat_visibility::Compute()
                                           : shaders::baseline_renderer_reference_repeat_visibility::Compute();
            break;
        case ReferenceDiagnostic::PermutedPixels:
            kernels.Trace = isLusl == true ? shaders::renderer_reference_permuted::Compute()
                                           : shaders::baseline_renderer_reference_permuted::Compute();
            break;
    }
    return kernels;
}
/// Trace kernels a GPU-compute Prepare enables.
enum class TraceKernels : uint8
{
    /// renderer_reference alone: optical captures report Unsupported.
    Geometric,
    /// renderer_reference and renderer_reference_optical, for captures with a positive optical wavelength.
    WithOptical,
};
/// @brief SKIPs an optical-kernel case on lavapipe (Vulkan on a software adapter) under ASan or the Vulkan validation
/// layer.
///
/// Since #2460 and #2534 the Slang-original optical kernel's SPIR-V grew from 3.1 to 5.9 MB (TraceMain from 1.3 to
/// 3.4 MB: EvaluateWaveChainConnection and EvaluateWaveEdgeChain take an inout field, so Slang ignores their
/// [noinline]), and each case compiles it and its LUSL recipe. Hosted Linux runners died while lavapipe compiled them:
/// batches 46193749500, 46221709158 and 46226476811 lost ASan shards inside optical cases and the Development job's
/// validation run after the visibility cases, with "The runner has received a shutdown signal". At 3.1 MB the ASan
/// cases already took 535-600 s. The macOS GPU reference oracle job keeps the optical CPU/GPU parity on a GPU, and
/// every other backend, adapter and uninstrumented run still prepares the kernel.
void SkipOpticalKernelsOnInstrumentedLavapipe(rhi::DeviceHandle device)
{
#if !defined(LUDUS_IS_SANITIZED_BUILD)
    const char* layersOrNull = std::getenv("VK_INSTANCE_LAYERS");
    const bool hasValidationLayer =
        layersOrNull != nullptr && std::strstr(layersOrNull, "VK_LAYER_KHRONOS_validation") != nullptr;
    if (hasValidationLayer == false)
    {
        return;
    }
#endif
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return;
    }
    if (info.Startup.SelectedBackend == rhi::Backend::Vulkan && info.Adapter.Kind == rhi::AdapterKind::Software)
    {
        SKIP("lavapipe exhausts a hosted runner compiling the optical kernels under ASan or Vulkan validation; the "
             "macOS GPU reference oracle job covers optical parity");
    }
}
S Prepare(rhi::DeviceHandle device,
          rr::ReferenceTraversal traversal,
          Session& outSession,
          bool shouldIncludeDegenerateTriangles = false,
          TraceKernels kernels = TraceKernels::Geometric,
          const ReferenceKernels& program = GetReferenceKernels(KernelSource::Lusl, ReferenceDiagnostic::None),
          uint32 cpuTilePixels = CPU_TILE_PIXELS,
          uint32 gpuBandCount = 0)
{
    rr::Renderer& renderer = outSession.Renderer;
    REQUIRE(renderer.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            S::Ready);
    rr::ReferenceRenderingOptions options{traversal, CPU_BUDGET, 0, cpuTilePixels, GPU_BUDGET};
    options.GpuBandCount = gpuBandCount;
    S enabled = S::Ready;
    if (traversal != rr::ReferenceTraversal::GpuCompute)
    {
        rhi::ShaderDescription shader{};
#if defined(LUDUS_TEST_RAY)
        if (traversal == rr::ReferenceTraversal::NativeQueries)
        {
            constexpr usize RAY_BYTE_BUDGET = usize{64} * 1024 * 1024;
            options.RayByteBudget = RAY_BYTE_BUDGET;
            shader = shaders::ray_query::Query();
        }
#endif
        enabled = renderer.EnableReferenceRendering(shader, options);
    }
    else if (kernels == TraceKernels::WithOptical)
    {
        SkipOpticalKernelsOnInstrumentedLavapipe(device);
        enabled = renderer.EnableReferenceRendering(program.Trace, program.OpticalTrace, program.Reduce, options);
    }
    else
    {
        enabled = renderer.EnableReferenceRendering(program.Trace, program.Reduce, options);
    }
    if (enabled != S::Ready)
    {
        return enabled;
    }
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            S::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == S::Ready);
    S status = renderer.PrewarmLitProgram(shaders::renderer_lit::Vertex(),
                                          shaders::renderer_lit::Fragment(),
                                          shaders::renderer_lit_shadow::Fragment(),
                                          outSession.Program);
    const uint64 start = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
    {
        status = renderer.GetStatus(outSession.Program);
    }
    REQUIRE(status == S::Ready);
    return ludus::qa::BuildL6Snapshot(renderer,
                                      outSession.Program,
                                      outSession.Snapshot,
                                      -.7F,
                                      shouldIncludeDegenerateTriangles);
}
/// How BuildSphereSnapshot's authored normals relate to its triangle winding.
enum class NormalLayout : uint8
{
    /// Every corner normal lies on the winding's side of its face.
    Matched,
    /// The sphere's winding is reversed against its outward normals.
    ReversedWinding,
    /// ReversedWinding, an inward band of sphere normals, and quad corner normals on both sides of every face, so the
    /// wall and the emitters straddle as smoothed normals across a crease do.
    Mixed,
};
/// Typed scattering that replaces BuildSphereSnapshot's opaque materials.
enum class SphereSurfaces : uint8
{
    /// The legacy or typed opaque reflectors only.
    Opaque,
    /// Weighted diffuse and rough conductor with matched proposals.
    Mix,
    /// Project-authored three-lobe continuous reflection.
    ProjectBrdf,
    /// Coated diffuse on the sphere, the wall and the masked quad.
    Coated,
    /// Coated diffuse with a black substrate on the sphere and reflective substrates on the wall and quad.
    CoatedBlack,
    /// A smooth glass sphere (index 1.5) and a thin masked pane (index 1.33) in front of the wall.
    Glass,
    /// Glass with a smooth copper mirror sphere (index 0.27 + 3.41i, GGX alpha below the smooth-interface threshold)
    /// in place of the solid glass sphere.
    GlassMirror,
    /// A closure program of diffuse, conductor and cosine-power lobes whose weights read the textured
    /// base colour and metallic inputs, on every reflector including the checker-textured quad.
    Program,
    /// A rough complex-IOR conductor sphere (alpha 0.6) before a rough legacy metal wall (roughness 0.8), where
    /// scattering between microfacets is significant.
    RoughMetal,
    /// Metallic paint: a coated gold sphere (coat alpha 0.05 over conductor alpha 0.3), a coated silver wall (coat
    /// 0.2 over 0.6) and the masked quad's coat of index 1.33 and thickness 0.03 over a smooth gold conductor.
    CoatedConductor,
};

/// Every SPHERE_INWARD_ROW_PERIOD-th sphere ring of a Mixed layout points its normals inwards.
constexpr uint32 SPHERE_INWARD_ROW_PERIOD = 8;
constexpr float32 REFERENCE_SPHERE_RADIUS_WORLD = 0.45F;

enum class SpherePoles : uint8
{
    Open,
    Closed,
};

S CreateSphereMesh(rr::Renderer& inoutRenderer, NormalLayout normalLayout, SpherePoles poles, rr::Mesh& outMesh)
{
    constexpr uint32 LONGITUDES = 96;
    constexpr uint32 LATITUDES = 48;
    Array<math::Vector3> positions;
    Array<math::Vector3> normals;
    Array<uint32> indices;
    for (uint32 row = 0; row <= LATITUDES; ++row)
    {
        const float32 polar = math::kPiF * float32(row) / float32(LATITUDES);
        const bool isPole = poles == SpherePoles::Closed && (row == 0 || row == LATITUDES);
        const float32 sine = isPole == true ? 0 : math::Sin(polar);
        for (uint32 column = 0; column <= LONGITUDES; ++column)
        {
            const float32 azimuth = poles == SpherePoles::Closed && column == LONGITUDES
                                        ? 0
                                        : math::kTauF * float32(column) / float32(LONGITUDES);
            const math::Vector3 normalWorld{sine * math::Cos(azimuth), math::Cos(polar), sine * math::Sin(azimuth)};
            REQUIRE(positions.TryAdd(normalWorld * REFERENCE_SPHERE_RADIUS_WORLD) == true);
            const bool isInward =
                normalLayout == NormalLayout::Mixed && row % SPHERE_INWARD_ROW_PERIOD == SPHERE_INWARD_ROW_PERIOD / 2;
            REQUIRE(normals.TryAdd(isInward == true ? -normalWorld : normalWorld) == true);
        }
    }
    const bool isOutward = normalLayout == NormalLayout::Matched;
    const uint32 firstRow = poles == SpherePoles::Closed ? 0 : 1;
    const uint32 endRow = poles == SpherePoles::Closed ? LATITUDES : LATITUDES - 1;
    for (uint32 row = firstRow; row < endRow; ++row)
    {
        for (uint32 column = 0; column < LONGITUDES; ++column)
        {
            const uint32 upper = row * (LONGITUDES + 1) + column;
            const uint32 lower = upper + LONGITUDES + 1;
            if (row > 0)
            {
                REQUIRE(indices.TryAdd(upper) == true);
                REQUIRE(indices.TryAdd(isOutward == true ? upper + 1 : lower) == true);
                REQUIRE(indices.TryAdd(isOutward == true ? lower : upper + 1) == true);
            }
            if (row + 1 < LATITUDES)
            {
                REQUIRE(indices.TryAdd(upper + 1) == true);
                REQUIRE(indices.TryAdd(isOutward == true ? lower + 1 : lower) == true);
                REQUIRE(indices.TryAdd(isOutward == true ? lower : lower + 1) == true);
            }
        }
    }
    rr::MeshDescription description{positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    description.Normals = normals.GetData();
    S status = inoutRenderer.CreateMesh(description, outMesh);
    const uint64 startedTicks = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - startedTicks < TIMEOUT)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = inoutRenderer.GetStatus(outMesh);
    }
    return status;
}

// A tessellated glossy metal sphere in front of a diffuse wall and two emitters of
// unequal area: thousands of triangles exercise deep BVH traversal and visible-GGX
// sampling, and the unequal emitters exercise the power-weighted emitter CDF.
S BuildSphereSnapshot(rhi::DeviceHandle device,
                      rr::Renderer& inoutRenderer,
                      rr::MaterialProgram program,
                      rr::Snapshot& outSnapshot,
                      bool shouldUseTypedMaterials = false,
                      SphereSurfaces surfaces = SphereSurfaces::Opaque,
                      NormalLayout normalLayout = NormalLayout::Matched)
{
    const math::Vector3 quadPositions[]{{-2, -2, 0}, {2, -2, 0}, {2, 2, 0}, {-2, 2, 0}};
    const math::Vector3 quadNormals[]{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}};
    const math::Vector3 straddlingQuadNormals[]{{0, 0, -1}, {0, 0, -1}, {0, 0, 1}, {0, 0, 1}};
    const uint32 quadIndices[]{0, 2, 1, 0, 3, 2};
    const math::Vector2 quadUvs[]{{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    rr::MeshDescription quadDescription{quadPositions, 4, quadIndices, 6};
    quadDescription.Normals = normalLayout == NormalLayout::Mixed ? straddlingQuadNormals : quadNormals;
    quadDescription.Texcoords = quadUvs;
    rr::Mesh meshes[2];
    REQUIRE(CreateSphereMesh(inoutRenderer, normalLayout, SpherePoles::Open, meshes[0]) == S::Ready);
    S quadStatus = inoutRenderer.CreateMesh(quadDescription, meshes[1]);
    const uint64 quadStartedTicks = time::NowTicks();
    while (quadStatus == S::Pending && time::NowTicks() - quadStartedTicks < TIMEOUT)
    {
        quadStatus = inoutRenderer.GetStatus(meshes[1]);
    }
    REQUIRE(quadStatus == S::Ready);
    // sRGB checker whose alpha cuts every other cell: masked, linearly filtered and repeated.
    constexpr usize CHECKER_EXTENT = 4;
    constexpr usize CHECKER_TEXEL_BYTES = 4;
    uint8 checker[CHECKER_EXTENT * CHECKER_EXTENT * CHECKER_TEXEL_BYTES]{};
    for (usize y = 0; y < CHECKER_EXTENT; ++y)
    {
        for (usize x = 0; x < CHECKER_EXTENT; ++x)
        {
            uint8* texel = checker + (y * CHECKER_EXTENT + x) * CHECKER_TEXEL_BYTES;
            const bool isSolid = (x + y) % 2 == 0;
            texel[0] = isSolid == true ? 230 : 40;
            texel[1] = 120;
            texel[2] = isSolid == true ? 60 : 200;
            texel[3] = isSolid == true ? 255 : 30;
        }
    }
    rhi::TextureHandle texture;
    rhi::TextureDescription textureDescription{static_cast<uint32>(CHECKER_EXTENT),
                                               static_cast<uint32>(CHECKER_EXTENT),
                                               rhi::RasterFormat::Rgba8Srgb};
    textureDescription.RetainCpuContent = true;
    REQUIRE(rhi::CreateTexture(device,
                               textureDescription,
                               {{checker, sizeof(checker)}, CHECKER_EXTENT * CHECKER_TEXEL_BYTES},
                               texture) == S::Ready);
    constexpr usize MATERIAL_COUNT = 4;
    rr::MaterialVersion materials[MATERIAL_COUNT];
    for (usize i = 0; i < MATERIAL_COUNT; ++i)
    {
        rr::LitMaterialDescription material;
        material.Surface.Tint = i == 0 ? math::Vector4{.9F, .7F, .3F, 1} : math::Vector4{.6F, .6F, .6F, 1};
        material.Metallic = i == 0 ? 1.F : 0.F;
        material.Roughness = i == 0 ? .3F : 1.F;
        if (shouldUseTypedMaterials == true)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering.Model = i == 0 ? format::MaterialModel::Conductor : format::MaterialModel::Diffuse;
            material.Scattering.AlphaU = 0.1F;
            material.Scattering.AlphaV = 0.1F;
            material.Scattering.Eta[0] = 1.65746F;
            material.Scattering.Eta[1] = 0.880369F;
            material.Scattering.Eta[2] = 0.521229F;
            material.Scattering.K[0] = 9.223869F;
            material.Scattering.K[1] = 6.269523F;
            material.Scattering.K[2] = 4.837001F;
        }
        if (surfaces == SphereSurfaces::RoughMetal && i < 2)
        {
            namespace format = ludus::content::scene_format;
            material.Metallic = 1;
            material.Roughness = .8F;
            if (i == 0)
            {
                material.Scattering.Model = format::MaterialModel::Conductor;
                material.Scattering.AlphaU = 0.6F;
                material.Scattering.AlphaV = 0.6F;
                material.Scattering.Eta = {{0.143F, 0.374F, 1.442F}};
                material.Scattering.K = {{3.983F, 2.385F, 1.603F}};
            }
            else
            {
                material.Surface.Tint = {.9F, .9F, .9F, 1};
            }
        }
        if (surfaces == SphereSurfaces::Mix)
        {
            material.Scattering.Model = ludus::content::scene_format::MaterialModel::DiffuseConductorMix;
            material.Metallic = i == 0 ? 0.25F : 0.65F;
        }
        if (surfaces == SphereSurfaces::ProjectBrdf)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering = {};
            material.Scattering.Model = format::MaterialModel::ProjectBrdf;
            material.Scattering.Eta = {{0.25F, 0.5F, 0.25F}};
            material.Scattering.K = {{0, 4, 12}};
            material.Scattering.CoatingThickness = 1;
            material.Metallic = 0;
            material.Roughness = i == 0 ? 0.35F : 0.7F;
        }
        if (surfaces == SphereSurfaces::Program && i != 2)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering = {};
            material.Scattering.Model = format::MaterialModel::Program;
            material.Program = ludus::renderer_tests::MakeParityProgram();
            material.Metallic = i == 0 ? 0.8F : 0.2F;
            material.Roughness = i == 0 ? 0.35F : 0.7F;
        }
        if ((surfaces == SphereSurfaces::Glass && (i == 0 || i == 3)) ||
            (surfaces == SphereSurfaces::GlassMirror && i == 3))
        {
            namespace format = ludus::content::scene_format;
            material.Scattering = {};
            material.Scattering.Model =
                i == 0 ? format::MaterialModel::Dielectric : format::MaterialModel::ThinDielectric;
            const float32 eta = i == 0 ? format::DEFAULT_DIELECTRIC_ETA : 1.33F;
            material.Scattering.Eta = {{eta, eta, eta}};
            material.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
            material.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
        }
        if (surfaces == SphereSurfaces::GlassMirror && i == 0)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering = {};
            material.Scattering.Model = format::MaterialModel::Conductor;
            namespace tests = ludus::renderer_tests;
            material.Scattering.Eta = {{tests::COPPER_INDEX_REAL, tests::COPPER_INDEX_REAL, tests::COPPER_INDEX_REAL}};
            material.Scattering.K = {
                {tests::COPPER_INDEX_IMAGINARY, tests::COPPER_INDEX_IMAGINARY, tests::COPPER_INDEX_IMAGINARY}};
            material.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
            material.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
        }
        if ((surfaces == SphereSurfaces::Coated || surfaces == SphereSurfaces::CoatedBlack) && i != 2)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering.Model = format::MaterialModel::CoatedDiffuse;
            material.Scattering.AlphaU = i == 1 ? 0.01F : 0.1F;
            material.Scattering.AlphaV = material.Scattering.AlphaU;
            if (surfaces == SphereSurfaces::CoatedBlack && i == 0)
            {
                material.Surface.Tint = {0, 0, 0, 1};
            }
            if (i == 3)
            {
                material.Scattering.CoatingEta = 1.33F;
                material.Scattering.CoatingThickness = 0.03F;
            }
        }
        if (surfaces == SphereSurfaces::CoatedConductor && i != 2)
        {
            namespace format = ludus::content::scene_format;
            material.Scattering = {};
            material.Scattering.Model = format::MaterialModel::CoatedConductor;
            material.Scattering.AlphaU = i == 0 ? 0.05F : (i == 1 ? 0.2F : 0.1F);
            material.Scattering.AlphaV = i == 0 ? 0.3F : (i == 1 ? 0.6F : 0.05F);
            using OpticalConstants = StaticArray<float32, format::MATERIAL_RGB_CHANNELS>;
            const OpticalConstants goldEta{{0.143F, 0.374F, 1.442F}};
            const OpticalConstants goldK{{3.983F, 2.385F, 1.603F}};
            const OpticalConstants silverEta{{1.65746F, 0.880369F, 0.521229F}};
            const OpticalConstants silverK{{9.223869F, 6.269523F, 4.837001F}};
            const bool isGold = i != 1;
            material.Scattering.Eta = isGold == true ? goldEta : silverEta;
            material.Scattering.K = isGold == true ? goldK : silverK;
            if (i == 3)
            {
                material.Scattering.CoatingEta = 1.33F;
                material.Scattering.CoatingThickness = 0.03F;
            }
        }
        if (i == 2)
        {
            material.Emission = {6, 5, 4};
        }
        if (i == 3)
        {
            material.Surface.Texture = texture;
            material.Surface.Alpha = rr::MaterialAlpha::Masked;
            material.Surface.UvTransform = {3, 3, .1F, 0};
            material.Surface.Sampler.Filter = rhi::RasterFilter::Linear;
            material.Surface.Sampler.U = rhi::RasterAddress::Repeat;
            material.Surface.Sampler.V = rhi::RasterAddress::Repeat;
        }
        rr::LightSelection selection;
        S status = inoutRenderer.CreateLitMaterial(program, material, materials[i], selection);
        const uint64 start = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
        {
            status = inoutRenderer.GetStatus(materials[i]);
        }
        REQUIRE(status == S::Ready);
    }
    constexpr usize ITEM_COUNT = MATERIAL_COUNT + 1;
    rr::SceneItem items[ITEM_COUNT];
    items[0].Geometry = meshes[0];
    items[0].Surface = materials[0];
    items[0].SourceId = 1;
    items[1].Geometry = meshes[1];
    items[1].Surface = materials[1];
    items[1].SourceId = 2;
    items[1].Transform.Translation.Z = .6F;
    items[2].Geometry = meshes[1];
    items[2].Surface = materials[2];
    items[2].SourceId = 3;
    items[2].Transform.Columns[0].X = .15F;
    items[2].Transform.Columns[1].Y = .15F;
    items[2].Transform.Translation = {-.7F, .7F, -.3F};
    items[3].Geometry = meshes[1];
    items[3].Surface = materials[3];
    items[3].SourceId = 4;
    items[3].Transform.Columns[0].X = .2F;
    items[3].Transform.Columns[1].Y = .2F;
    items[3].Transform.Translation = {.25F, -.2F, -.7F};
    items[4].Geometry = meshes[1];
    items[4].Surface = materials[2];
    items[4].SourceId = 5;
    items[4].Transform.Columns[0].X = .04F;
    items[4].Transform.Columns[1].Y = .04F;
    items[4].Transform.Translation = {.7F, .6F, -.4F};
    const S created = inoutRenderer.CreateSnapshot(items, ITEM_COUNT, outSnapshot);
    static_cast<void>(rhi::Destroy(device, texture));
    for (rr::MaterialVersion& material : materials)
    {
        static_cast<void>(inoutRenderer.Release(material));
    }
    for (rr::Mesh& mesh : meshes)
    {
        static_cast<void>(inoutRenderer.Release(mesh));
    }
    return created;
}
S Run(rr::Renderer& inoutRenderer, rr::ReferenceCapture capture, rhi::SurfaceHandle surface)
{
    S status = S::Pending;
    uint64 windowStartedTicks = time::NowTicks();
    uint64 timeoutNanoseconds = COLD_CAPTURE_TIMEOUT_NANOSECONDS;
    bool hasCompletedColdWork = false;
    rr::ReferenceCaptureInfo progress;
    REQUIRE(inoutRenderer.GetReferenceCaptureInfo(capture, progress) == S::Ready);
    // The CPU oracle traces inside each advance and never waits for the device, so only device traversals pause between
    // polls. SleepFor may sleep well past its interval: on hosted macOS runners a CPU capture paid about 10 ms for each
    // of a sample's stages, and batch 45934093190's 1024-sample CPU slit and prism captures missed TIMEOUT.
    const bool shouldPause = progress.Traversal != rr::ReferenceTraversal::CpuOracle;
    while (status == S::Pending && time::NowTicks() - windowStartedTicks < timeoutNanoseconds)
    {
        if (shouldPause == true)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
        }
        status = inoutRenderer.AdvanceReferenceCapture(capture, surface);
        REQUIRE(inoutRenderer.GetReferenceCaptureInfo(capture, progress) == S::Ready);
        if (hasCompletedColdWork == false && progress.CommittedSamples > 0)
        {
            hasCompletedColdWork = true;
            windowStartedTicks = time::NowTicks();
            timeoutNanoseconds = TIMEOUT;
        }
    }
    return status;
}
void Capture(Session& inoutSession,
             const rr::ReferenceCaptureDescription& description,
             rhi::SurfaceHandle surface,
             Array<rr::ReferencePixel>& outPixels,
             rr::ReferenceCaptureInfo& outInfo)
{
    const uint64 startedTicks = time::NowTicks();
    rr::ReferenceCapture capture;
    const S begun = inoutSession.Renderer.BeginReferenceCapture(inoutSession.Snapshot, description, capture);
    CAPTURE(static_cast<int32>(begun));
    REQUIRE((begun == S::Ready || begun == S::Pending));
    const S completed = Run(inoutSession.Renderer, capture, surface);
    REQUIRE(inoutSession.Renderer.GetReferenceCaptureInfo(capture, outInfo) == S::Ready);
    const uint64 elapsedNanoseconds = time::NowTicks() - startedTicks;
    CAPTURE(outInfo.MinimumSamples,
            outInfo.MaximumSamples,
            outInfo.TargetSamples,
            outInfo.CommittedSamples,
            elapsedNanoseconds,
            COLD_CAPTURE_TIMEOUT_NANOSECONDS,
            outInfo.FailurePixel,
            outInfo.FailureDepth,
            outInfo.FailureSample,
            static_cast<uint32>(outInfo.Failure),
            outInfo.InvalidContributions);
    REQUIRE(completed == S::Ready);
    REQUIRE(inoutSession.Renderer.GetStatus(capture) == S::Ready);
    REQUIRE(outPixels.TryResize(usize(description.Width) * description.Height) == true);
    REQUIRE(inoutSession.Renderer.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) == S::Ready);
    REQUIRE(inoutSession.Renderer.GetReferenceCaptureInfo(capture, outInfo) == S::Ready);
    // check_reference_hdr.py pairs the two traversals of one request by name and selects cases by the test's name.
    const std::string name =
        rr::test::MakeRequestName(Catch::getResultCapture().getCurrentTestName(), description, outInfo);
    const std::string traversal = std::string(".") + rr::test::GetSettingName(outInfo.Traversal);
    rr::test::CheckReferenceHdr(inoutSession.Renderer, capture, description, name + traversal);
    rr::test::CheckExtendedReferenceHdr(inoutSession.Renderer,
                                        inoutSession.Snapshot,
                                        capture,
                                        description,
                                        name + ".partial" + traversal);
    REQUIRE(inoutSession.Renderer.Release(capture) == S::Ready);
}
struct Comparison final
{
    float32 MaximumRadiance = 0;
    float32 MaximumEmission = 0;
    float32 MaximumDirect = 0;
    float32 MaximumIndirect = 0;
    float32 MeanAbsoluteRadianceError = 0;
    float32 SquaredRadiance = 0;
    math::Vector3 CpuMean{};
    math::Vector3 GpuMean{};
};
Comparison Compare(const Array<rr::ReferencePixel>& cpu, const Array<rr::ReferencePixel>& gpu, uint32 samples)
{
    REQUIRE(cpu.GetSize() == gpu.GetSize());
    Comparison result;
    for (usize i = 0; i < cpu.GetSize(); ++i)
    {
        CAPTURE(i);
        REQUIRE(cpu[i].Samples == samples);
        REQUIRE(gpu[i].Samples == samples);
        const float32 radiance = math::Distance(cpu[i].Radiance, gpu[i].Radiance);
        result.MaximumRadiance = math::Max(result.MaximumRadiance, radiance);
        result.MaximumEmission = math::Max(result.MaximumEmission, math::Distance(cpu[i].Emission, gpu[i].Emission));
        result.MaximumDirect = math::Max(result.MaximumDirect, math::Distance(cpu[i].Direct, gpu[i].Direct));
        result.MaximumIndirect = math::Max(result.MaximumIndirect, math::Distance(cpu[i].Indirect, gpu[i].Indirect));
        result.MeanAbsoluteRadianceError += radiance;
        result.SquaredRadiance += radiance * radiance;
        result.CpuMean = result.CpuMean + cpu[i].Radiance;
        result.GpuMean = result.GpuMean + gpu[i].Radiance;
    }
    const float32 pixelCount = static_cast<float32>(cpu.GetSize());
    result.MeanAbsoluteRadianceError /= pixelCount;
    result.SquaredRadiance /= pixelCount;
    return result;
}
} // namespace

namespace
{
struct ReferenceRawAovCase final
{
    const char* Name = "";
    bool IsPerspective = false;
    uint32 MaxDepth = 4;
    uint32 RouletteDepth = 3;
    uint64 Seed = 871;
    usize LightCount = 1;
    bool HasEnvironmentMap = false;
    float32 OpticalWavelengthWorld = 0;
    rr::ReferenceOpticalConnection OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    rr::ReferenceOpticalSpectrum OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
    rr::ReferenceOpticalPathSampling OpticalPathSampling = rr::ReferenceOpticalPathSampling::CameraSubpaths;
    rr::ReferenceOpticalLightSampling OpticalLightSampling = rr::ReferenceOpticalLightSampling::Classical;
    rr::ReferenceOpticalPolarization OpticalPolarization = rr::ReferenceOpticalPolarization::Scalar;
    /// Polarimetric captures only: ideal polarizers in front of the camera and every light, along fixed unnormalized
    /// world axes, linear unless their ellipticity angles (radians) are nonzero.
    bool HasOpticalAnalyzer = false;
    bool HasOpticalLightPolarizer = false;
    /// Conducting: the UTD operators diffract each polarization at edges between conductor faces (issue #2956).
    rr::ReferenceOpticalEdgeBoundary OpticalEdgeBoundary = rr::ReferenceOpticalEdgeBoundary::Absorbing;
    float32 OpticalAnalyzerEllipticity = 0;
    float32 OpticalLightPolarizerEllipticity = 0;
    bool IsFarConventional = false;
    rr::ReferenceLightSampling LightSampling = rr::ReferenceLightSampling::UniformArea;
    bool HasSecondDirectionalLight = false;
    /// Replace the environment map with a World Atmosphere's sky and attenuate the first light as its Sun,
    /// as the editor's reference capture does.
    bool HasAtmosphereSky = false;
    /// Trace with a wavefront hit-shading diagnostic kernel instead of the production one.
    ReferenceDiagnostic Diagnostic = ReferenceDiagnostic::None;
    /// One pixel may exceed the per-pixel bounds, by up to one sample's radiance (OUTLIER_RADIANCE_TOLERANCE), while
    /// the others keep them, and that path may trace one closest query more or fewer: a discrete operator decision
    /// that binary32 and float64 resolve differently on one path.
    bool HasBoundaryOutlier = false;
    /// Perspective cases only: the thin lens, a pinhole by default.
    rr::ReferenceThinLens Lens{};
};

bool AreBitsEqual(math::Vector3 left, math::Vector3 right) noexcept
{
    return std::bit_cast<uint32>(left.X) == std::bit_cast<uint32>(right.X) &&
           std::bit_cast<uint32>(left.Y) == std::bit_cast<uint32>(right.Y) &&
           std::bit_cast<uint32>(left.Z) == std::bit_cast<uint32>(right.Z);
}

/// Pixels whose committed samples or AOV bits differ between two captures of one size.
usize CountDifferingPixels(const Array<rr::ReferencePixel>& left, const Array<rr::ReferencePixel>& right) noexcept
{
    usize differing = 0;
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        const bool isEqual = left[i].Samples == right[i].Samples && AreBitsEqual(left[i].Radiance, right[i].Radiance) &&
                             AreBitsEqual(left[i].Emission, right[i].Emission) &&
                             AreBitsEqual(left[i].Direct, right[i].Direct) &&
                             AreBitsEqual(left[i].Indirect, right[i].Indirect);
        differing += isEqual == true ? 0 : 1;
    }
    return differing;
}

// One isolated WARP process runs the production raw cases in declaration order. Its three
// renderers keep the same L6 snapshot and pipelines. Each capture still starts at sample zero,
// and its pixels, environment, settings and counters are owned by that case.
struct RawAovSessions final
{
    struct DeviceLifetime final
    {
        bool HasDevice = false;
        ~DeviceLifetime()
        {
            if (HasDevice == true)
            {
                rhi::Shutdown();
            }
        }
    } Lifetime;
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    TraceKernels Kernels = TraceKernels::Geometric;
    Session Cpu;
    Session Gpu;
    Session Slang;
    bool IsPrepared = false;
    bool IsSlangPrepared = false;
};

void PrepareRawAovSessions(RawAovSessions& inoutSessions, ReferenceDiagnostic diagnostic)
{
    rhi::Shutdown();
    rhi::DeviceHandle& device = inoutSessions.Device;
    rhi::SurfaceHandle& surface = inoutSessions.Surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && (rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable ||
                                                rhi::GetStartup().Error == rhi::StartupError::RequirementsUnsatisfied))
    {
        SKIP("[capability-unavailable:compute-storage] Portable raster and compute storage are required");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    inoutSessions.Lifetime.HasDevice = true;
    {
        rr::Renderer rejected;
        REQUIRE(rejected.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
                S::Ready);
        const rr::ReferenceRenderingOptions options{rr::ReferenceTraversal::GpuCompute,
                                                    CPU_BUDGET,
                                                    0,
                                                    CPU_TILE_PIXELS,
                                                    GPU_BUDGET};
        // The trace kernel must bind the whole ABI; another traversal needs its own overload.
        CHECK(rejected.EnableReferenceRendering(shaders::renderer_reference_reduce::Compute(),
                                                shaders::renderer_reference_reduce::Compute(),
                                                options) == S::InvalidDescription);
        CHECK(rejected.EnableReferenceRendering({}, options) == S::InvalidDescription);
        // The optical kernel binds the same whole ABI.
        CHECK(rejected.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                shaders::renderer_reference_reduce::Compute(),
                                                shaders::renderer_reference_reduce::Compute(),
                                                options) == S::InvalidDescription);
        rr::ReferenceRenderingOptions oracle = options;
        oracle.Traversal = rr::ReferenceTraversal::CpuOracle;
        CHECK(rejected.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                shaders::renderer_reference_reduce::Compute(),
                                                oracle) == S::InvalidDescription);
        rr::ReferenceRenderingOptions unbudgeted = options;
        unbudgeted.GpuByteBudget = 0;
        CHECK(rejected.EnableReferenceRendering(shaders::renderer_reference::Compute(),
                                                shaders::renderer_reference_reduce::Compute(),
                                                unbudgeted) == S::InvalidDescription);
    }
    const TraceKernels traceKernels = inoutSessions.Kernels;
    const S enabled = Prepare(device,
                              rr::ReferenceTraversal::GpuCompute,
                              inoutSessions.Gpu,
                              true,
                              traceKernels,
                              GetReferenceKernels(KernelSource::Lusl, diagnostic));
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, inoutSessions.Cpu, true) == S::Ready);

    inoutSessions.IsPrepared = true;
}

void CheckReferenceRawAovs(const ReferenceRawAovCase& test)
{
    constexpr uint32 CAPTURE_WIDTH_PIXELS = 16;
    constexpr uint32 CAPTURE_HEIGHT_PIXELS = 12;
    constexpr uint32 CAPTURE_SAMPLE_COUNT = 64;
    CAPTURE(test.Name);

    RawAovSessions individual;
    individual.Kernels = test.OpticalWavelengthWorld > 0 ? TraceKernels::WithOptical : TraceKernels::Geometric;
#if defined(LUDUS_TEST_DXIL)
    // Other invocations (including each diagnostic kernel) retain per-case device isolation.
    static RawAovSessions shared;
    const bool shouldReuse = std::getenv("LUDUS_TEST_REUSE_RT1") != nullptr;
    RawAovSessions& sessions = shouldReuse == true ? shared : individual;
    if (shouldReuse == true)
    {
        REQUIRE(test.Diagnostic == ReferenceDiagnostic::None);
        sessions.Kernels = TraceKernels::WithOptical;
    }
#else
    RawAovSessions& sessions = individual;
#endif
    if (sessions.IsPrepared == false)
    {
        PrepareRawAovSessions(sessions, test.Diagnostic);
    }
    const rhi::DeviceHandle device = sessions.Device;
    const rhi::SurfaceHandle surface = sessions.Surface;
    Session& cpu = sessions.Cpu;
    Session& gpu = sessions.Gpu;

    constexpr usize ENVIRONMENT_PIXEL_COUNT = 4;
    // Reconstruct a factored import's radiance before either reference implementation
    // sees it. A nonuniform map exercises its raw lookup and solid-angle CDF.
    StaticArray<math::Vector4, ENVIRONMENT_PIXEL_COUNT> environmentPixels{
        {{.125F, .25F, .0625F, 0}, {.0625F, .125F, .25F, 0}, {.25F, .0625F, .125F, 0}, {.03125F, .0625F, .125F, 0}}};
    for (math::Vector4& pixel : environmentPixels)
    {
        pixel = pixel * 16;
    }
    // A clear sky above an anchor below the scene, with a Sun forty degrees up.
    constexpr uint32 ATMOSPHERE_WIDTH = 32;
    constexpr uint32 ATMOSPHERE_HEIGHT = ATMOSPHERE_WIDTH / 2;
    constexpr float32 ATMOSPHERE_ANCHOR_DEPTH = 5;
    constexpr float32 SOLAR_ILLUMINANCE = 6;
    StaticArray<math::Vector4, static_cast<usize>(ATMOSPHERE_WIDTH) * ATMOSPHERE_HEIGHT> atmospherePixels{};
    rr::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.ShouldLightScene = true;
    atmosphere.SurfaceAnchorWorld = {0, -ATMOSPHERE_ANCHOR_DEPTH, 0};
    atmosphere.DirectionToSunWorld = math::Vector3{.4F, .64F, .3F} / math::Length(math::Vector3{.4F, .64F, .3F});
    atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    math::Vector3 sunIlluminance{};
    rr::EnvironmentMap environment;
    rr::EnvironmentDescription environmentDescription;
    environmentDescription.PixelsOrNull = environmentPixels.GetData();
    environmentDescription.Width = 2;
    environmentDescription.Height = 2;
    if (test.HasAtmosphereSky == true)
    {
        REQUIRE(rr::ResolveAtmosphereEnvironment(atmosphere,
                                                 {0, 0, 0},
                                                 ATMOSPHERE_WIDTH,
                                                 ATMOSPHERE_HEIGHT,
                                                 {atmospherePixels.GetData(), atmospherePixels.GetSize()},
                                                 sunIlluminance) == rr::AtmosphereEnvironmentStatus::Ready);
        environmentDescription.PixelsOrNull = atmospherePixels.GetData();
        environmentDescription.Width = ATMOSPHERE_WIDTH;
        environmentDescription.Height = ATMOSPHERE_HEIGHT;
    }
    environmentDescription.FilterWidth = 16;
    environmentDescription.FilterSamples = 16;
    environmentDescription.CpuByteBudget = CPU_BUDGET;
    S environmentStatus = environment.Initialize(device, environmentDescription);
    const uint64 environmentStarted = time::NowTicks();
    while (environmentStatus == S::Pending && time::NowTicks() - environmentStarted < TIMEOUT)
    {
        environmentStatus = environment.GetStatus();
    }
    REQUIRE(environmentStatus == S::Ready);

    constexpr usize DIRECT_LIGHT_COUNT = 4;
    StaticArray<rr::DirectLight, DIRECT_LIGHT_COUNT> lights;
    lights[0].SourceId = 41;
    lights[0].Direction = math::Vector3{.2F, -.3F, 1} / math::Length(math::Vector3{.2F, -.3F, 1});
    lights[0].Intensity = .2F;
    lights[1].SourceId = 42;
    lights[1].Kind = rr::LightKind::Point;
    lights[1].Position = {.5F, -.5F, -.4F};
    lights[1].Range = 4;
    lights[1].Intensity = .3F;
    lights[1].Color = {1, .8F, .6F};
    lights[2].SourceId = 43;
    lights[2].Kind = rr::LightKind::Spot;
    lights[2].Position = {-.5F, .5F, -.5F};
    lights[2].Direction = {0, 0, 1};
    lights[2].Range = 3;
    lights[2].InnerCos = .95F;
    lights[2].OuterCos = .7F;
    lights[2].Intensity = .5F;
    lights[3].SourceId = 44;
    lights[3].Kind = rr::LightKind::AreaTwoSided;
    lights[3].Position = {0, -.8F, -.3F};
    lights[3].Direction = {0, 1, 0};
    lights[3].Range = 4;
    lights[3].Intensity = .2F;
    if (test.HasSecondDirectionalLight == true)
    {
        lights[3].Kind = rr::LightKind::Directional;
        lights[3].Direction = {0, 0, 1};
    }
    if (test.HasAtmosphereSky == true)
    {
        lights[0].Direction = -atmosphere.DirectionToSunWorld;
        lights[0].Intensity = math::Max(sunIlluminance.X, math::Max(sunIlluminance.Y, sunIlluminance.Z));
        REQUIRE(lights[0].Intensity > 0);
        lights[0].Color = sunIlluminance / lights[0].Intensity;
    }

    rr::ReferenceCaptureDescription capture;
    capture.Width = CAPTURE_WIDTH_PIXELS;
    capture.Height = CAPTURE_HEIGHT_PIXELS;
    capture.TargetSamples = CAPTURE_SAMPLE_COUNT;
    capture.MaxDepth = test.MaxDepth;
    capture.OpticalWavelengthWorld = test.OpticalWavelengthWorld;
    capture.OpticalConnection = test.OpticalConnection;
    capture.OpticalSpectrum = test.OpticalSpectrum;
    capture.OpticalPathSampling = test.OpticalPathSampling;
    capture.OpticalLightSampling = test.OpticalLightSampling;
    capture.OpticalPolarization = test.OpticalPolarization;
    capture.HasOpticalAnalyzer = test.HasOpticalAnalyzer;
    capture.HasOpticalLightPolarizer = test.HasOpticalLightPolarizer;
    capture.OpticalEdgeBoundary = test.OpticalEdgeBoundary;
    capture.OpticalAnalyzerAxisWorld = {1, 2, 0};
    capture.OpticalLightPolarizerAxisWorld = {0, 1, 1};
    capture.OpticalAnalyzerEllipticity = test.OpticalAnalyzerEllipticity;
    capture.OpticalLightPolarizerEllipticity = test.OpticalLightPolarizerEllipticity;
    capture.RouletteDepth = test.RouletteDepth;
    capture.Seed = test.Seed;
    capture.LightSampling = test.LightSampling;
    capture.Environment = test.HasAtmosphereSky == true ? math::Vector3{} : math::Vector3{.3F, .4F, .5F};
    capture.Lens = test.Lens;
    capture.EnvironmentTextureOrNull =
        test.HasEnvironmentMap == true || test.HasAtmosphereSky == true ? &environment : nullptr;
    capture.Lights = lights.GetData();
    capture.LightCount = test.LightCount;
    if (test.IsPerspective == true)
    {
        math::Matrix4 view;
        math::Matrix4 projection;
        capture.CameraPosition =
            test.IsFarConventional == true ? math::Vector3{300, -.2F, -2.5F} : math::Vector3{.1F, -.2F, -2.5F};
        REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
        REQUIRE(
            math::TryPerspectiveReverseZ(1, float32(capture.Width) / float32(capture.Height), .1F, 20, projection) ==
            math::MathStatus::Success);
        capture.WorldToClip = projection * view;
        if (test.IsFarConventional == true)
        {
            for (math::Vector4& column : capture.WorldToClip.Columns)
            {
                column.Z = column.W - column.Z;
            }
        }
        capture.ReverseZ = test.IsFarConventional == false;
    }
    else
    {
        capture.OrthographicCamera = true;
        capture.WorldToClip.Columns[3].Z = .7F;
        capture.CameraPosition.Z -= .7F;
    }
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    CHECK(computeInfo.Traversal == rr::ReferenceTraversal::GpuCompute);
    CHECK(computeInfo.LightSampling == test.LightSampling);
    CHECK(computeInfo.SamplerVersion == oracleInfo.SamplerVersion);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.SkippedTriangles > 0);
    CHECK(computeInfo.SkippedTriangles == oracleInfo.SkippedTriangles);
    CHECK(computeInfo.Complete == true);
    CHECK(computeInfo.MinimumSamples == capture.TargetSamples);
    CHECK(computeInfo.MaximumSamples == capture.TargetSamples);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    CHECK(computeInfo.SceneFingerprintLow == oracleInfo.SceneFingerprintLow);
    CHECK(computeInfo.SceneFingerprintHigh == oracleInfo.SceneFingerprintHigh);
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance,
            comparison.MaximumEmission,
            comparison.MaximumDirect,
            comparison.MaximumIndirect,
            math::Sqrt(comparison.SquaredRadiance),
            comparison.CpuMean.X,
            comparison.GpuMean.X,
            oracleInfo.ClosestQueries,
            computeInfo.ClosestQueries,
            oracleInfo.VisibilityQueries,
            computeInfo.VisibilityQueries,
            oracleInfo.NullBsdfSamples,
            computeInfo.NullBsdfSamples,
            oracleInfo.RouletteTerminations,
            computeInfo.RouletteTerminations);
    // Matching addresses: float32 device arithmetic keeps each mean within a
    // small absolute RGB distance of the float64-intersection oracle.
    constexpr float32 PIXEL_TOLERANCE = 2e-3F;
    constexpr float32 RMSE_TOLERANCE = 2e-4F;
    if (test.HasBoundaryOutlier == true)
    {
        // The largest pixel is bounded on its own; every other pixel keeps the ordinary bounds. Its excess is one of
        // the CAPTURE_SAMPLE_COUNT samples, whose connection one implementation resolves and the other does not, so
        // the bound is one sample's radiance over the sample count. On the hosted macOS runner's Metal device, sample
        // 44 of pixel 4 in the Fraunhofer case connected a light worth (0.41, 0.55, 0.69) on the GPU and nothing on
        // the CPU, with the same query counts across the image: a distance of 0.97 in that sample and 0.0152 in the
        // pixel's mean. One sample's radiance is bounded at that connection's distance with a quarter's margin.
        constexpr float32 OUTLIER_SAMPLE_RADIANCE = 1.25F;
        constexpr float32 OUTLIER_RADIANCE_TOLERANCE =
            OUTLIER_SAMPLE_RADIANCE / static_cast<float32>(CAPTURE_SAMPLE_COUNT);
        usize largest = 0;
        for (usize pixel = 1; pixel < oracle.GetSize(); ++pixel)
        {
            if (math::Distance(oracle[pixel].Radiance, compute[pixel].Radiance) >
                math::Distance(oracle[largest].Radiance, compute[largest].Radiance))
            {
                largest = pixel;
            }
        }
        float32 remainingSquared = 0;
        for (usize pixel = 0; pixel < oracle.GetSize(); ++pixel)
        {
            const float32 radiance = math::Distance(oracle[pixel].Radiance, compute[pixel].Radiance);
            CAPTURE(pixel, largest, radiance);
            CHECK(radiance <= (pixel == largest ? OUTLIER_RADIANCE_TOLERANCE : PIXEL_TOLERANCE));
            if (pixel != largest)
            {
                CHECK(math::Distance(oracle[pixel].Direct, compute[pixel].Direct) <= PIXEL_TOLERANCE);
                CHECK(math::Distance(oracle[pixel].Indirect, compute[pixel].Indirect) <= PIXEL_TOLERANCE);
                remainingSquared += radiance * radiance;
            }
        }
        CHECK(comparison.MaximumEmission <= PIXEL_TOLERANCE);
        CHECK(math::Sqrt(remainingSquared / static_cast<float32>(oracle.GetSize() - 1)) <= RMSE_TOLERANCE);
    }
    else
    {
        CHECK(comparison.MaximumRadiance <= PIXEL_TOLERANCE);
        CHECK(comparison.MaximumEmission <= PIXEL_TOLERANCE);
        CHECK(comparison.MaximumDirect <= PIXEL_TOLERANCE);
        CHECK(comparison.MaximumIndirect <= PIXEL_TOLERANCE);
        CHECK(math::Sqrt(comparison.SquaredRadiance) <= RMSE_TOLERANCE);
    }
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
    // Path events agree; a shadow ray whose proposal rounds to zero contribution in one
    // precision but not the other may be skipped, so visibility counts stay within 0.1%.
    constexpr uint64 VISIBILITY_COUNT_DIVISOR = 1000;
    // A boundary outlier's path may end one surface query earlier or later in the other precision.
    constexpr uint64 BOUNDARY_OUTLIER_CLOSEST_DIFFERENCE = 1;
    const uint64 closestDifference = computeInfo.ClosestQueries > oracleInfo.ClosestQueries
                                         ? computeInfo.ClosestQueries - oracleInfo.ClosestQueries
                                         : oracleInfo.ClosestQueries - computeInfo.ClosestQueries;
    // A light subpath whose continuation test (a throughput or density at zero) resolves differently in the two
    // precisions traces up to its remaining vertices in one of them; the multiple-edge UTD case traced two more on
    // the CPU, whose five connections all carried zero, with bit-identical radiance.
    const uint64 lightSubpathClosestDifference =
        test.OpticalPathSampling == rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths ? test.MaxDepth - 1
                                                                                                 : 0;
    CHECK(closestDifference <=
          (test.HasBoundaryOutlier == true ? BOUNDARY_OUTLIER_CLOSEST_DIFFERENCE : 0) + lightSubpathClosestDifference);
    CHECK(computeInfo.NullBsdfSamples == oracleInfo.NullBsdfSamples);
    CHECK(computeInfo.RouletteTerminations == oracleInfo.RouletteTerminations);
    const uint64 visibilityDifference = computeInfo.VisibilityQueries > oracleInfo.VisibilityQueries
                                            ? computeInfo.VisibilityQueries - oracleInfo.VisibilityQueries
                                            : oracleInfo.VisibilityQueries - computeInfo.VisibilityQueries;
    CHECK(visibilityDifference <= oracleInfo.VisibilityQueries / VISIBILITY_COUNT_DIVISOR + 1);

    // LUSL L5d wave 2: the kernels' Slang original (shaders/renderer_reference.slang) commits the same bytes and
    // counts the same path events on this device.
    Session& slang = sessions.Slang;
    if (sessions.IsSlangPrepared == false)
    {
        REQUIRE(Prepare(device,
                        rr::ReferenceTraversal::GpuCompute,
                        slang,
                        true,
                        sessions.Kernels,
                        GetReferenceKernels(KernelSource::SlangOriginal, test.Diagnostic)) == S::Ready);
        sessions.IsSlangPrepared = true;
    }
    Array<rr::ReferencePixel> original;
    rr::ReferenceCaptureInfo originalInfo;
    Capture(slang, capture, surface, original, originalInfo);
    REQUIRE(original.GetSize() == compute.GetSize());
    CHECK(CountDifferingPixels(compute, original) == 0);
    CHECK(originalInfo.CommittedSamples == computeInfo.CommittedSamples);
    CHECK(originalInfo.ClosestQueries == computeInfo.ClosestQueries);
    CHECK(originalInfo.VisibilityQueries == computeInfo.VisibilityQueries);
    CHECK(originalInfo.NullBsdfSamples == computeInfo.NullBsdfSamples);
    CHECK(originalInfo.RouletteTerminations == computeInfo.RouletteTerminations);
    CHECK(originalInfo.InvalidContributions == computeInfo.InvalidContributions);
}
} // namespace

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: orthographic emitter and environment",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "orthographic emitter and environment",
        .IsPerspective = false,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 871,
        .LightCount = 1,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
    });
}

// Issue #2939: the thin lens draws the same aperture points and bends the same rays in both implementations.
TEST_CASE("GPU-compute raw AOVs match the CPU oracle: thin lens focused in front of the scene",
          "[renderer][gpu][reference-compute][thin-lens]")
{
    CheckReferenceRawAovs(
    {
        .Name = "thin lens focused in front of the scene",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2939,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
        .Lens = { .ApertureDiameterWorld = 0.3F, .IsFocusedAtInfinity = false, .FocusDistanceWorld = 1.25F },
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: rotated five-blade lens focused at infinity",
          "[renderer][gpu][reference-compute][thin-lens]")
{
    CheckReferenceRawAovs(
    {
        .Name = "rotated five-blade lens focused at infinity",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2940,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
        .Lens = { .ApertureDiameterWorld = 0.2F, .BladeCount = 5, .BladeRotationRadians = 0.4F },
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: perspective analytic lights and roulette",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "perspective analytic lights and roulette",
        .IsPerspective = true,
        .MaxDepth = 8,
        .RouletteDepth = 2,
        .Seed = 1729,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: repeated closest traversals diagnostic",
          "[renderer][gpu][reference-compute][lusl][rt1-diagnostic]")
{
    // The wavefront hit-shading diagnostic keeps the production transport, so it matches the oracle and its original.
    CheckReferenceRawAovs(
    {
        .Name = "perspective analytic lights and roulette, repeated closest traversals",
        .IsPerspective = true,
        .MaxDepth = 8,
        .RouletteDepth = 2,
        .Seed = 1729,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
        .Diagnostic = ReferenceDiagnostic::RepeatedClosestTraversals,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: repeated visibility traversals diagnostic",
          "[renderer][gpu][reference-compute][lusl][rt1-diagnostic]")
{
    // The wavefront hit-shading diagnostic keeps the production transport, so it matches the oracle and its original.
    CheckReferenceRawAovs(
    {
        .Name = "perspective analytic lights and roulette, repeated visibility traversals",
        .IsPerspective = true,
        .MaxDepth = 8,
        .RouletteDepth = 2,
        .Seed = 1729,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
        .Diagnostic = ReferenceDiagnostic::RepeatedVisibilityTraversals,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: permuted pixels diagnostic",
          "[renderer][gpu][reference-compute][lusl][rt1-diagnostic]")
{
    // The wavefront hit-shading diagnostic keeps the production transport, so it matches the oracle and its original.
    CheckReferenceRawAovs(
    {
        .Name = "perspective analytic lights and roulette, permuted pixels",
        .IsPerspective = true,
        .MaxDepth = 8,
        .RouletteDepth = 2,
        .Seed = 1729,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
        .Diagnostic = ReferenceDiagnostic::PermutedPixels,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: single bounce", "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "single bounce",
        .IsPerspective = true,
        .MaxDepth = 1,
        .RouletteDepth = 1,
        .Seed = 5,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: independent directional proposals",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "two directional lights, finite lights, emitter and environment",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 2,
        .Seed = 31,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .LightSampling = rr::ReferenceLightSampling::SeparateDirectional,
        .HasSecondDirectionalLight = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: World Atmosphere sky and attenuated Sun",
          "[renderer][gpu][reference-compute][atmosphere]")
{
    CheckReferenceRawAovs(
    {
        .Name = "World Atmosphere sky and attenuated Sun",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2718,
        .LightCount = 1,
        .HasEnvironmentMap = false,
        .LightSampling = rr::ReferenceLightSampling::SeparateDirectional,
        .HasAtmosphereSky = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: scalar optical scene connections",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "scalar optical scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 871,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: polarimetric scene connections through polarizers",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    // Issue #2282: the camera path's Stokes covector scatters at the glass, conductor, metallic and coated vertices of
    // the raw AOV scene, between an analyzer and a polarizer on every light.
    CheckReferenceRawAovs(
    {
        .Name = "polarimetric scene connections through polarizers",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2282,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric,
        .HasOpticalAnalyzer = true,
        .HasOpticalLightPolarizer = true,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: polarimetric scene connections through elliptical polarizers",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    // Issue #2957: the same scene between an elliptical analyzer (a quarter-wave retarder and a linear polarizer at
    // 0.6 rad) and left-handed elliptical light polarizers, so S3 reaches every Mueller matrix's retardance terms.
    constexpr float32 ANALYZER_ELLIPTICITY = 0.6F;
    constexpr float32 LIGHT_ELLIPTICITY = -0.3F;
    CheckReferenceRawAovs(
    {
        .Name = "polarimetric scene connections through elliptical polarizers",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2957,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric,
        .HasOpticalAnalyzer = true,
        .HasOpticalLightPolarizer = true,
        .OpticalAnalyzerEllipticity = ANALYZER_ELLIPTICITY,
        .OpticalLightPolarizerEllipticity = LIGHT_ELLIPTICITY,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: polarimetric bidirectional wave-aware multiple-edge UTD",
          "[renderer][gpu][reference-compute][wave-polarization][wave-sampling][wave-bidirectional]")
{
    // Light-vertex connections scatter the covector at the receiver and at the light vertex; wave-aware light points
    // and relays through glass carry it unchanged across the connection.
    CheckReferenceRawAovs(
    {
        .Name = "polarimetric bidirectional wave-aware multiple-edge UTD",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2283,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms,
        .OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric,
        .HasOpticalAnalyzer = true,
        .HasOpticalLightPolarizer = true,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: polarimetric conducting UTD edges through polarizers",
          "[renderer][gpu][reference-compute][wave-polarization][wave-utd][wave-conducting]")
{
    // Issue #2956: edges between the scene's conductor faces diffract each polarization by Kouyoumjian and Pathak's
    // soft and hard coefficients, so next-event estimation measures each light after the connection's Jones matrix.
    CheckReferenceRawAovs(
    {
        .Name = "polarimetric conducting UTD edges through polarizers",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2956,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
        .OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric,
        .HasOpticalAnalyzer = true,
        .HasOpticalLightPolarizer = true,
        .OpticalEdgeBoundary = rr::ReferenceOpticalEdgeBoundary::Conducting,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: polarimetric conducting multiple-edge UTD, bidirectional",
          "[renderer][gpu][reference-compute][wave-polarization][wave-utd][wave-conducting][wave-bidirectional]")
{
    // Conducting edge chains, light-vertex connections measured after their light segment and relays through glass
    // whose anisotropy applies at the light end.
    CheckReferenceRawAovs(
    {
        .Name = "polarimetric conducting multiple-edge UTD, bidirectional",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2957,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric,
        .HasOpticalAnalyzer = true,
        .HasOpticalLightPolarizer = true,
        .OpticalEdgeBoundary = rr::ReferenceOpticalEdgeBoundary::Conducting,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: UTD edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-utd]")
{
    CheckReferenceRawAovs(
    {
        .Name = "UTD edge diffraction scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 871,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: multiple-edge UTD scene connections",
          "[renderer][gpu][reference-compute][wave-utd-multiple]")
{
    // The UTD scene with chains of edges in successive regions (issue #2579): the single-edge terms plus the chains'.
    CheckReferenceRawAovs(
    {
        .Name = "multiple-edge UTD scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 871,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: Fraunhofer edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-fraunhofer]")
{
    // Since the directional light connects through the wave operators (#2534), the hosted macOS runner's
    // paravirtual GPU resolves one path's edge decision differently from the float64 oracle: 0.0038 in one of 192
    // pixels (batch 46221709158). An Apple M-series GPU matches.
    CheckReferenceRawAovs(
    {
        .Name = "Fraunhofer edge diffraction scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 877,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: wave-aware light sampling with angular-spectrum connections",
          "[renderer][gpu][reference-compute][wave-sampling]")
{
    // ReferenceOpticalLightSampling::WaveTerms draws the emissive triangle's light points from the single-edge UTD
    // terms of each receiver's light segment; the angular-spectrum lattice evaluates the connection.
    CheckReferenceRawAovs(
    {
        .Name = "wave-aware light sampling with angular-spectrum connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2280,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: wave-aware light sampling with Fraunhofer connections",
          "[renderer][gpu][reference-compute][wave-sampling][wave-fraunhofer]")
{
    CheckReferenceRawAovs(
    {
        .Name = "wave-aware light sampling with Fraunhofer connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2281,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
        .OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: bidirectional wave-aware light sampling with multiple-edge UTD",
          "[renderer][gpu][reference-compute][wave-sampling][wave-bidirectional][wave-utd-multiple]")
{
    // Next-event estimation after the camera or glass draws wave-aware light points; after a rough vertex it keeps the
    // classical point that the light-vertex weights expect.
    CheckReferenceRawAovs(
    {
        .Name = "bidirectional wave-aware light sampling with multiple-edge UTD",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2282,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: bidirectional angular-spectrum scene connections",
          "[renderer][gpu][reference-compute][wave-bidirectional]")
{
    // Light-vertex connections from the emissive triangle, the point, spot and area lights, and from the light disks
    // of the directional light and the constant environment, which this light sampling draws with the other lights.
    // On the hosted macOS runner's paravirtual GPU one path traces one closest and one visibility query fewer than the
    // float64 oracle with identical radiance (batch 46221709158); an Apple M-series GPU matches.
    CheckReferenceRawAovs(
    {
        .Name = "bidirectional angular-spectrum scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2283,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: bidirectional directional lights and environment map",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-distant]")
{
    // Light subpaths from the light disks of two directional lights and of an importance-sampled environment map,
    // beside the finite lights' and the emissive triangle's.
    CheckReferenceRawAovs(
    {
        .Name = "bidirectional directional lights and environment map",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2283,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .IsFarConventional = false,
        .HasSecondDirectionalLight = true,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: bidirectional spectral UTD edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-utd]")
{
    CheckReferenceRawAovs(
    {
        .Name = "bidirectional spectral UTD edge diffraction scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2287,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
        .OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: bidirectional Fraunhofer edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-fraunhofer]")
{
    // The hosted macOS runner's paravirtual GPU resolves one path's edge decision differently from the float64
    // oracle: 0.00244 in one of 192 pixels (batch 46221709158). An Apple M-series GPU matches.
    CheckReferenceRawAovs(
    {
        .Name = "bidirectional Fraunhofer edge diffraction scene connections",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2293,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional,
        .IsFarConventional = false,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: light subpaths with directional lights and environment map",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-light-subpaths][wave-distant]")
{
    // Light subpaths of several rough vertices from every light kind: the finite lights, the emissive triangle, two
    // directional lights and the importance-sampled environment map.
    CheckReferenceRawAovs(
    {
        .Name = "light subpaths with directional lights and environment map",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2959,
        .LightCount = 4,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths,
        .IsFarConventional = false,
        .HasSecondDirectionalLight = true,
        .HasBoundaryOutlier = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: light subpaths with wave-aware multiple-edge UTD",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-light-subpaths][wave-sampling]")
{
    // Wave-aware light points take next-event estimation only where no light subpath competes.
    CheckReferenceRawAovs(
    {
        .Name = "light subpaths with wave-aware multiple-edge UTD",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 2961,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = rr::ReferenceOpticalConnection::UtdMultipleEdgeDiffraction,
        .OpticalPathSampling = rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths,
        .OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms,
        .IsFarConventional = false,
    });
}

namespace
{
/// The spectral raw-AOV case for one connection. Each connection is its own test case, so CTest gives each its own
/// deadline: one starts a device and compiles both reference kernels, which under ASan on lavapipe took 140-330 s.
void CheckSpectralRawAovs(rr::ReferenceOpticalConnection connection, const char* name)
{
    // Every path samples its own wavelength; matching addresses give both traversals the same one. The environment's
    // distant Fraunhofer connections, whose beams cover the whole scene, flip one path's discrete edge decision between
    // binary32 and float64 on an Apple M5: a 0.0044 difference in one of 192 pixels, which vanishes without the
    // environment. The UTD and lattice captures, and the operator sweeps of wave_tracing_parity_tests.cpp, match.
    CheckReferenceRawAovs(
    {
        .Name = name,
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 883,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .OpticalConnection = connection,
        .OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible,
        .IsFarConventional = false,
        .HasBoundaryOutlier = connection == rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
    });
}
} // namespace

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: spectral angular-spectrum scene connections",
          "[renderer][gpu][reference-compute][wave-spectral]")
{
    CheckSpectralRawAovs(rr::ReferenceOpticalConnection::AngularSpectrum,
                         "spectral angular-spectrum scene connections");
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: spectral UTD edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-spectral]")
{
    CheckSpectralRawAovs(rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
                         "spectral UTD edge diffraction scene connections");
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: spectral Fraunhofer edge diffraction scene connections",
          "[renderer][gpu][reference-compute][wave-spectral]")
{
    CheckSpectralRawAovs(rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
                         "spectral Fraunhofer edge diffraction scene connections");
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: perspective textured environment",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "perspective textured environment",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 314159,
        .LightCount = 1,
        .HasEnvironmentMap = true,
        .OpticalWavelengthWorld = 0,
        .IsFarConventional = false,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: far conventional optical camera",
          "[renderer][gpu][reference-compute]")
{
    CheckReferenceRawAovs(
    {
        .Name = "far conventional optical camera",
        .IsPerspective = true,
        .MaxDepth = 4,
        .RouletteDepth = 3,
        .Seed = 871,
        .LightCount = 4,
        .HasEnvironmentMap = false,
        .OpticalWavelengthWorld = 0.001F,
        .IsFarConventional = true,
    });
}

TEST_CASE("GPU-compute raw AOVs match the CPU oracle: resampled mixed lights and textured environment",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    for (const rr::ReferenceLightSampling mode :
         {rr::ReferenceLightSampling::ResampledProjectedSolidAngle, rr::ReferenceLightSampling::ResampledFormFactor})
    {
        CAPTURE(static_cast<uint32>(mode));
        CheckReferenceRawAovs(
        {
            .Name = "resampled mixed lights and textured environment",
            .IsPerspective = true,
            .MaxDepth = 4,
            .RouletteDepth = 2,
            .Seed = 314159,
            .LightCount = 4,
            .HasEnvironmentMap = true,
            .LightSampling = mode,
        });
    }
}

TEST_CASE("GPU-compute reference matches the CPU oracle on a dense glossy sphere", "[renderer][gpu][reference-compute]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::Snapshot spheres[2];
    REQUIRE(BuildSphereSnapshot(device, cpu.Renderer, cpu.Program, spheres[0]) == S::Ready);
    REQUIRE(BuildSphereSnapshot(device, gpu.Renderer, gpu.Program, spheres[1]) == S::Ready);
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    cpu.Snapshot = spheres[0];
    gpu.Snapshot = spheres[1];
    rr::DirectLight sun;
    sun.SourceId = 7;
    sun.Direction = math::Vector3{-.3F, -.4F, 1} / math::Length(math::Vector3{-.3F, -.4F, 1});
    sun.Intensity = .8F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = 32;
    capture.Height = 24;
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    capture.Lights = &sun;
    capture.LightCount = 1;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = {.3F, .2F, -2};
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(.9F, float32(capture.Width) / float32(capture.Height), .1F, 20, projection) ==
            math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    const uint64 cpuStart = time::NowTicks();
    Capture(cpu, capture, surface, oracle, oracleInfo);
    const uint64 gpuStart = time::NowTicks();
    Capture(gpu, capture, surface, compute, computeInfo);
    const uint64 gpuEnd = time::NowTicks();
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance,
            math::Sqrt(comparison.SquaredRadiance),
            oracleInfo.ClosestQueries,
            computeInfo.ClosestQueries,
            oracleInfo.VisibilityQueries,
            computeInfo.VisibilityQueries,
            (gpuStart - cpuStart) / NANOSECONDS_PER_MILLISECOND,
            (gpuEnd - gpuStart) / NANOSECONDS_PER_MILLISECOND);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    // A rare near-edge hit can send one path elsewhere; the image mean stays matched.
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
}

TEST_CASE("GPU-compute reference continues targets and exports its traversal", "[renderer][gpu][reference-compute]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    rr::ReferenceCaptureDescription capture;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = .7F;
    capture.CameraPosition.Z -= .7F;
    capture.Width = 9;
    capture.Height = 7;
    capture.TargetSamples = 5;
    capture.Seed = 3;
    capture.Environment = {.3F, .4F, .5F};
    rr::ReferenceCapture handle;
    // The geometric kernel compiles no optical connections: an optical capture needs renderer_reference_optical.
    rr::ReferenceCaptureDescription optical = capture;
    optical.OpticalWavelengthWorld = 5e-7F;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, optical, handle) == S::Unsupported);
    const S begun = gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, capture, handle);
    REQUIRE((begun == S::Ready || begun == S::Pending));
    // Setup polls without a surface; a dispatch needs one and the capture stays retryable.
    S status = S::Pending;
    const uint64 start = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
    {
        status = gpu.Renderer.AdvanceReferenceCapture(handle);
    }
    CHECK(status == S::InvalidDescription);
    CHECK(gpu.Renderer.GetStatus(handle) == S::Pending);
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    Array<rr::ReferencePixel> first;
    REQUIRE(first.TryResize(usize(capture.Width) * capture.Height) == true);
    REQUIRE(gpu.Renderer.CopyReferencePixels(handle, first.GetData(), first.GetSize()) == S::Ready);
    for (const rr::ReferencePixel& pixel : first)
    {
        CHECK(pixel.Samples == 5);
    }
    // Raising only the target continues the same accumulation.
    rr::ReferenceCaptureDescription extended = capture;
    extended.TargetSamples = 9;
    CHECK(gpu.Renderer.UpdateReferenceCapture(handle, gpu.Snapshot, extended) == S::Pending);
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    rr::ReferenceCaptureInfo info;
    REQUIRE(gpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 1);
    CHECK(info.MinimumSamples == 9);
    CHECK(info.CommittedSamples == uint64{9} * first.GetSize());
    // A fresh capture of nine samples equals the continued one exactly.
    rr::ReferenceCapture fresh;
    const S freshBegun = gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, extended, fresh);
    REQUIRE((freshBegun == S::Ready || freshBegun == S::Pending));
    REQUIRE(Run(gpu.Renderer, fresh, surface) == S::Ready);
    Array<rr::ReferencePixel> continued;
    Array<rr::ReferencePixel> restarted;
    REQUIRE(continued.TryResize(first.GetSize()) == true);
    REQUIRE(restarted.TryResize(first.GetSize()) == true);
    REQUIRE(gpu.Renderer.CopyReferencePixels(handle, continued.GetData(), continued.GetSize()) == S::Ready);
    REQUIRE(gpu.Renderer.CopyReferencePixels(fresh, restarted.GetData(), restarted.GetSize()) == S::Ready);
    for (usize i = 0; i < continued.GetSize(); ++i)
    {
        CAPTURE(i);
        CHECK(continued[i].Samples == 9);
        CHECK(continued[i].Radiance == restarted[i].Radiance);
    }
    REQUIRE(gpu.Renderer.Release(fresh) == S::Ready);
    // A seed change rebuilds the integral transactionally with a new revision.
    rr::ReferenceCaptureDescription reseeded = extended;
    reseeded.Seed = 4;
    const S replaced = gpu.Renderer.UpdateReferenceCapture(handle, gpu.Snapshot, reseeded);
    REQUIRE((replaced == S::Ready || replaced == S::Pending));
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    REQUIRE(gpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 2);
    CHECK(info.Seed == 4);
    constexpr usize HEADER_BYTES = 256;
    constexpr usize PIXEL_BYTES = 16;
    constexpr usize FLAGS_OFFSET = 44;
    constexpr usize SCENE_FINGERPRINT_OFFSET = 64;
    constexpr uint32 GPU_COMPUTE_FLAG = 64;
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(HEADER_BYTES + first.GetSize() * PIXEL_BYTES) == true);
    usize written = 0;
    REQUIRE(gpu.Renderer.EncodeReferenceHdr(handle, bytes.GetData(), bytes.GetSize(), written) == S::Ready);
    CHECK(written == bytes.GetSize());
    uint64 fingerprintLow = 0;
    uint64 fingerprintHigh = 0;
    const uint8* fingerprint = bytes.GetData() + SCENE_FINGERPRINT_OFFSET;
    REQUIRE(TryReadLittleEndian({fingerprint, sizeof(uint64)}, fingerprintLow) == true);
    REQUIRE(TryReadLittleEndian({fingerprint + sizeof(uint64), sizeof(uint64)}, fingerprintHigh) == true);
    CHECK(fingerprintLow == info.SceneFingerprintLow);
    CHECK(fingerprintHigh == info.SceneFingerprintHigh);
    const uint32 flags = uint32(bytes[FLAGS_OFFSET]) | (uint32(bytes[FLAGS_OFFSET + 1]) << 8);
    CHECK((flags & GPU_COMPUTE_FLAG) != 0);
    CHECK((flags & 1) == 0);
    REQUIRE(gpu.Renderer.Release(handle) == S::Ready);
}

TEST_CASE("RT1 directional shadow rays respect occlusion alongside emissive and sky samples",
          "[renderer][gpu][reference-compute]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, deviceDescription, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No offscreen compute adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);

    rr::ReferenceCaptureDescription capture;
    capture.Width = 4;
    capture.Height = 1;
    capture.TargetSamples = 4;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.CenterRays = true;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 0.5F;
    capture.WorldToClip.Columns[3].Z = 0.7F;
    capture.CameraPosition.Z = -0.7F;
    capture.Environment = {0, 0, 0.2F};
    capture.LightSampling = rr::ReferenceLightSampling::SeparateDirectional;
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = {-0.70710677F, 0, 0.70710677F};
    light.Color = {1, 0, 0};
    capture.Lights = &light;
    capture.LightCount = 1;
    for (const rr::ReferenceTraversal traversal :
         {rr::ReferenceTraversal::CpuOracle, rr::ReferenceTraversal::GpuCompute})
    {
        CAPTURE(static_cast<uint32>(traversal));
        Session session;
        REQUIRE(Prepare(device, traversal, session) == S::Ready);
        Array<rr::ReferencePixel> dark;
        Array<rr::ReferencePixel> lit;
        rr::ReferenceCaptureInfo info;
        light.Intensity = 0;
        Capture(session, capture, surface, dark, info);
        light.Intensity = 1;
        Capture(session, capture, surface, lit, info);
        CHECK(info.SamplerVersion == 4);
        CHECK(info.LightSampling == rr::ReferenceLightSampling::SeparateDirectional);
        // The -1.5 receiver clears the end of the L6 wall; the +0.5 receiver is behind it.
        constexpr usize UNBLOCKED_PIXEL = 0;
        constexpr usize BLOCKED_PIXEL = 2;
        CHECK(lit[UNBLOCKED_PIXEL].Direct.X - dark[UNBLOCKED_PIXEL].Direct.X > 0.1F);
        CHECK(math::Distance(lit[BLOCKED_PIXEL].Direct, dark[BLOCKED_PIXEL].Direct) < 1e-5F);
        CHECK(lit[UNBLOCKED_PIXEL].Direct.Z == dark[UNBLOCKED_PIXEL].Direct.Z);
    }
}

// The directional estimate at each pixel, isolated from the emitter's by subtracting a capture with the light off:
// the directional draws use their own dimensions, so the remaining estimates match sample for sample.
Array<float32> CaptureDirectionalSignal(Session& inoutSession,
                                        rr::ReferenceCaptureDescription capture,
                                        rr::DirectLight light,
                                        rhi::SurfaceHandle surface)
{
    capture.Lights = &light;
    capture.LightCount = 1;
    Array<rr::ReferencePixel> dark;
    Array<rr::ReferencePixel> lit;
    rr::ReferenceCaptureInfo info;
    const float32 intensity = light.Intensity;
    light.Intensity = 0;
    Capture(inoutSession, capture, surface, dark, info);
    light.Intensity = intensity;
    Capture(inoutSession, capture, surface, lit, info);
    CHECK(info.InvalidContributions == 0);
    Array<float32> signal;
    REQUIRE(signal.TryResize(lit.GetSize()) == true);
    for (usize i = 0; i < lit.GetSize(); ++i)
    {
        signal[i] = lit[i].Direct.X - dark[i].Direct.X;
    }
    return signal;
}

TEST_CASE("Reference directional disks soften shadows and keep their illuminance on CPU and GPU",
          "[renderer][gpu][reference-compute]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, deviceDescription, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No offscreen compute adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    const rr::ReferenceLightSampling sampling =
        GENERATE(rr::ReferenceLightSampling::UniformArea, rr::ReferenceLightSampling::SeparateDirectional);
    CAPTURE(static_cast<uint32>(sampling));

    // A row of floor receivers from x = -2 to 2 across the end of the L6 wall's shadow. A disk of radius r about the
    // 45 degree light leaves receivers whose edge elevation atan(2.3 / (1.2 - x)) lies within r of 45 degrees in
    // penumbra: x in [-1.61, -0.68] for r = 0.1, about seven pixels. Pixels 0 and 1 see the whole disk.
    constexpr uint32 RECEIVER_COUNT = 32;
    constexpr uint32 SAMPLE_COUNT = 256;
    constexpr float32 DISK_RADIUS_RADIANS = 0.1F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = RECEIVER_COUNT;
    capture.Height = 1;
    capture.TargetSamples = SAMPLE_COUNT;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.CenterRays = true;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 0.5F;
    capture.WorldToClip.Columns[3].Z = 0.7F;
    capture.CameraPosition.Z = -0.7F;
    capture.LightSampling = sampling;
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = {-0.70710677F, 0, 0.70710677F};
    light.Color = {1, 0, 0};

    StaticArray<Array<float32>, 2> disks;
    usize traversalIndex = 0;
    for (const rr::ReferenceTraversal traversal :
         {rr::ReferenceTraversal::CpuOracle, rr::ReferenceTraversal::GpuCompute})
    {
        CAPTURE(static_cast<uint32>(traversal));
        Session session;
        REQUIRE(Prepare(device, traversal, session) == S::Ready);
        light.AngularRadiusRadians = 0;
        const Array<float32> delta = CaptureDirectionalSignal(session, capture, light, surface);
        light.AngularRadiusRadians = DISK_RADIUS_RADIANS;
        Array<float32> disk = CaptureDirectionalSignal(session, capture, light, surface);
        const float32 unblocked = delta[0];
        REQUIRE(unblocked > 0.1F);
        // UniformArea picks the directional light at a random half of each pixel's vertices, so its per-pixel
        // estimates differ by that selection. The delta and disk captures share the selection draws, so their ratio at
        // a pixel the delta light reaches is the disk's visible fraction without it.
        constexpr float32 HARD_EDGE_FRACTION = 1e-3F;
        constexpr float32 SELECTION_NOISE_FRACTION = 0.5F;
        constexpr float32 PENUMBRA_LOWER_FRACTION = 0.1F;
        constexpr float32 PENUMBRA_UPPER_FRACTION = 0.95F;
        constexpr float32 UMBRA_FRACTION = 0.05F;
        uint32 litPenumbraPixels = 0;
        uint32 blockedPenumbraPixels = 0;
        for (usize i = 0; i < delta.GetSize(); ++i)
        {
            CAPTURE(i, delta[i], disk[i]);
            // A zero radius keeps the delta light's hard edge: every receiver is wholly lit or wholly blocked.
            const bool isBlocked = delta[i] <= HARD_EDGE_FRACTION * unblocked;
            CHECK((isBlocked == true || delta[i] >= SELECTION_NOISE_FRACTION * unblocked));
            if (sampling == rr::ReferenceLightSampling::SeparateDirectional && isBlocked == false)
            {
                CHECK(math::Abs(delta[i] - unblocked) <= HARD_EDGE_FRACTION * unblocked);
            }
            if (isBlocked == true)
            {
                blockedPenumbraPixels += disk[i] > UMBRA_FRACTION * unblocked ? 1U : 0U;
                continue;
            }
            const float32 visible = disk[i] / delta[i];
            litPenumbraPixels += visible > PENUMBRA_LOWER_FRACTION && visible < PENUMBRA_UPPER_FRACTION ? 1U : 0U;
        }
        // The disk spreads the edge over its predicted width on both sides of the delta light's edge: x in
        // [-1.61, -0.68] holds four lit and three blocked pixel centres, and the outermost lit one sees almost all of
        // the disk.
        CAPTURE(litPenumbraPixels, blockedPenumbraPixels);
        constexpr uint32 MINIMUM_LIT_PENUMBRA_PIXELS = 3;
        constexpr uint32 MINIMUM_BLOCKED_PENUMBRA_PIXELS = 2;
        CHECK(litPenumbraPixels >= MINIMUM_LIT_PENUMBRA_PIXELS);
        CHECK(blockedPenumbraPixels >= MINIMUM_BLOCKED_PENUMBRA_PIXELS);
        // Where the whole disk is visible it delivers the delta light's illuminance: the projected solid angle of a
        // cap above the horizon is pi sin(r)^2 times its centre cosine. The residual is Monte Carlo error over the
        // disk and the rough GGX lobe's variation across it.
        constexpr float32 FLUX_TOLERANCE = 0.01F;
        CHECK(math::Abs(disk[0] / delta[0] - 1) <= FLUX_TOLERANCE);
        CHECK(math::Abs(disk[1] / delta[1] - 1) <= FLUX_TOLERANCE);
        disks[traversalIndex++] = Move(disk);
    }
    // Matched samples draw matched disk directions. Float32 traversal near the occluder edge may still flip a
    // sample's visibility, each worth 1 / SAMPLE_COUNT of the unblocked estimate.
    constexpr float32 PARITY_TOLERANCE = 2e-3F;
    constexpr float32 FLIPPED_SAMPLES = 2;
    const float32 unblocked = disks[0][0];
    for (usize i = 0; i < disks[0].GetSize(); ++i)
    {
        CAPTURE(i, disks[0][i], disks[1][i]);
        CHECK(math::Abs(disks[0][i] - disks[1][i]) <=
              (PARITY_TOLERANCE + FLIPPED_SAMPLES / static_cast<float32>(SAMPLE_COUNT)) * unblocked);
    }
}

TEST_CASE("GPU-compute reference preserves bounded white sRGB textures and vertex colors",
          "[renderer][gpu][reference-compute][reference-color]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription deviceDescription;
    deviceDescription.Required.PortableRaster = true;
    deviceDescription.Required.Compute = true;
    REQUIRE(rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, deviceDescription, device, surface) ==
            rhi::DeviceStatus::Ready);
    Session cpu;
    Session gpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    constexpr usize TEXEL_BYTES = 4;
    const StaticArray<uint8, TEXEL_BYTES> texel{{255, 255, 255, 255}};
    rhi::TextureDescription textureDescription{1, 1, rhi::RasterFormat::Rgba8Srgb};
    textureDescription.RetainCpuContent = true;
    rhi::TextureHandle texture;
    REQUIRE(
        rhi::CreateTexture(device, textureDescription, {{texel.GetData(), texel.GetSize()}, TEXEL_BYTES}, texture) ==
        S::Ready);
    constexpr usize VERTEX_COUNT = 3;
    const StaticArray<math::Vector3, VERTEX_COUNT> positions{
        {{-1.73F, -2.31F, 0}, {2.17F, -1.89F, 0}, {.13F, 2.27F, 0}}};
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}}};
    const StaticArray<math::Vector4, VERTEX_COUNT> colors{{{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}};
    const StaticArray<uint32, VERTEX_COUNT> indices{{0, 2, 1}};
    constexpr usize SESSION_COUNT = 2;
    const StaticArray<Session*, SESSION_COUNT> sessions{{&cpu, &gpu}};
    for (Session* session : sessions)
    {
        rr::MeshDescription meshDescription{positions.GetData(),
                                            positions.GetSize(),
                                            indices.GetData(),
                                            indices.GetSize()};
        meshDescription.Normals = normals.GetData();
        meshDescription.Colors = {colors.GetData(), colors.GetSize()};
        rr::Mesh mesh;
        S status = session->Renderer.CreateMesh(meshDescription, mesh);
        const uint64 meshStart = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - meshStart < TIMEOUT)
        {
            status = session->Renderer.GetStatus(mesh);
        }
        REQUIRE(status == S::Ready);
        rr::LitMaterialDescription materialDescription;
        materialDescription.Surface.Tint = {1, 1, 1, 1};
        materialDescription.Surface.Texture = texture;
        materialDescription.Roughness = 1;
        rr::MaterialVersion material;
        rr::LightSelection selection;
        status = session->Renderer.CreateLitMaterial(session->Program, materialDescription, material, selection);
        const uint64 materialStart = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - materialStart < TIMEOUT)
        {
            status = session->Renderer.GetStatus(material);
        }
        REQUIRE(status == S::Ready);
        rr::SceneItem item;
        item.Geometry = mesh;
        item.Surface = material;
        item.SourceId = 1;
        rr::Snapshot snapshot;
        REQUIRE(session->Renderer.CreateSnapshot(&item, 1, snapshot) == S::Ready);
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        session->Snapshot = snapshot;
        REQUIRE(session->Renderer.Release(mesh) == S::Ready);
        REQUIRE(session->Renderer.Release(material) == S::Ready);
    }
    REQUIRE(rhi::Destroy(device, texture) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    capture.Width = 64;
    capture.Height = 32;
    capture.TargetSamples = 8;
    capture.MaxDepth = 2;
    capture.Seed = 1;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = .7F;
    capture.CameraPosition.Z = -.7F;
    capture.Environment = {.3F, .4F, .5F};
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.Failure == rr::ReferenceFailure::None);
    CHECK(computeInfo.Complete == true);
    CHECK(comparison.MaximumRadiance <= 2e-3F);
    CHECK(comparison.MaximumEmission <= 2e-3F);
    CHECK(comparison.MaximumDirect <= 2e-3F);
    CHECK(comparison.MaximumIndirect <= 2e-3F);
}

// --- ResampledProjectedSolidAngle -------------------------------------------------
// RT1's second light-sampling mode, sampler version 2 (reference_light_sampling.h). Both modes estimate the same
// integral, so agreement with UniformArea is statistical: image means over independent seeds. CPU and GPU-compute
// share addressed randomness, but a reservoir decision can flip between FP32 roundings of the same target, so their
// agreement is also judged on means rather than per pixel.
namespace
{
constexpr usize REFERENCE_SEED_COUNT = 6;
using SeedRadiances = StaticArray<math::Vector3, REFERENCE_SEED_COUNT>;
// Seed-mean differences below this many combined standard errors, plus an absolute floor for AOVs that are zero or
// nearly constant across seeds.
constexpr float32 RESAMPLED_STANDARD_ERRORS = 5;
constexpr float32 RESAMPLED_ABSOLUTE_FLOOR = 2e-4F;

/// One AOV's image mean per seed.
struct SeedMeans final
{
    SeedRadiances Emission{};
    SeedRadiances Direct{};
    SeedRadiances Indirect{};
    SeedRadiances Radiance{};
};
struct ImageMeans final
{
    math::Vector3 Emission{};
    math::Vector3 Direct{};
    math::Vector3 Indirect{};
    math::Vector3 Radiance{};
};
ImageMeans MeasureImage(const Array<rr::ReferencePixel>& pixels)
{
    ImageMeans result;
    for (const rr::ReferencePixel& pixel : pixels)
    {
        result.Emission = result.Emission + pixel.Emission;
        result.Direct = result.Direct + pixel.Direct;
        result.Indirect = result.Indirect + pixel.Indirect;
        result.Radiance = result.Radiance + pixel.Radiance;
    }
    const float32 scale = 1 / float32(pixels.GetSize());
    result.Emission = result.Emission * scale;
    result.Direct = result.Direct * scale;
    result.Indirect = result.Indirect * scale;
    result.Radiance = result.Radiance * scale;
    return result;
}
/// The largest per-channel z-score |mean_a - mean_b| / (combined standard error + floor) of two seed sets; symmetric
/// in its arguments.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
float32 MeasureSeparation(const SeedRadiances& a, const SeedRadiances& b)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    float32 largest = 0;
    for (usize channel = 0; channel < 3; ++channel)
    {
        const auto component = [channel](math::Vector3 value) noexcept {
            return channel == 0 ? value.X : channel == 1 ? value.Y : value.Z;
        };
        float32 meanA = 0;
        float32 meanB = 0;
        for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
        {
            meanA += component(a[seed]) / REFERENCE_SEED_COUNT;
            meanB += component(b[seed]) / REFERENCE_SEED_COUNT;
        }
        float32 varianceA = 0;
        float32 varianceB = 0;
        for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
        {
            varianceA += (component(a[seed]) - meanA) * (component(a[seed]) - meanA) / (REFERENCE_SEED_COUNT - 1);
            varianceB += (component(b[seed]) - meanB) * (component(b[seed]) - meanB) / (REFERENCE_SEED_COUNT - 1);
        }
        const float32 error = math::Sqrt((varianceA + varianceB) / REFERENCE_SEED_COUNT);
        largest = math::Max(largest, math::Abs(meanA - meanB) / (error + RESAMPLED_ABSOLUTE_FLOOR));
    }
    return largest;
}
void RecordSeed(const Array<rr::ReferencePixel>& pixels, usize seed, SeedMeans& inoutMeans)
{
    const ImageMeans means = MeasureImage(pixels);
    inoutMeans.Emission[seed] = means.Emission;
    inoutMeans.Direct[seed] = means.Direct;
    inoutMeans.Indirect[seed] = means.Indirect;
    inoutMeans.Radiance[seed] = means.Radiance;
}
rr::ReferenceCaptureDescription MakePerspectiveCapture(math::Vector3 cameraPosition, uint32 width, uint32 height)
{
    rr::ReferenceCaptureDescription capture;
    capture.Width = width;
    capture.Height = height;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = cameraPosition;
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(1, float32(width) / float32(height), .1F, 20, projection) ==
            math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    return capture;
}
bool StartComputeDevice(rhi::DeviceHandle& outDevice,
                        rhi::SurfaceHandle& outSurface,
                        bool shouldPreferRayQueries = false)
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = shouldPreferRayQueries;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, outDevice, outSurface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        return false;
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    return true;
}

constexpr usize BOX_FACE_COUNT = 6;
constexpr usize QUAD_CORNER_COUNT = 4;
using QuadCorners = StaticArray<math::Vector3, QUAD_CORNER_COUNT>;

/// One quad of a test room: its corners, material and emission sidedness.
struct QuadItem final
{
    QuadCorners CornersWorld;
    math::Vector3 Emission{};
    bool IsEmissionTwoSided = true;
    /// Linear base color.
    math::Vector3 BaseColor{.7F, .6F, .5F};
    /// Typed Diffuse with a black BaseColor reflects nothing, as pbrt scene lights author their surfaces.
    ludus::content::scene_format::MaterialModel Model = ludus::content::scene_format::MaterialModel::MetallicRoughness;
    float32 Metallic = 0;
    float32 Roughness = 1;
    float32 DielectricAlpha = ludus::content::scene_format::MIN_MATERIAL_ALPHA;
    /// Real index n_d of a Dielectric or ThinDielectric model.
    float32 Eta = ludus::content::scene_format::DEFAULT_DIELECTRIC_ETA;
    /// Abbe number of a dispersive Dielectric or ThinDielectric model; zero for a nondispersive index.
    float32 AbbeNumber = 0;
    /// Conductor model only: RGB complex index and isotropic GGX alpha.
    StaticArray<float32, 3> ConductorEta{{1, 1, 1}};
    StaticArray<float32, 3> ConductorK{};
    float32 ConductorAlpha = 1;
    /// Conductor model only: a measured complex index spectrum for paths with a physical wavelength.
    ludus::content::scene_format::ConductorSpectrum IndexSpectrum =
        ludus::content::scene_format::ConductorSpectrum::None;
    /// A positive override supplies the conductor's bitangent width; zero uses ConductorAlpha.
    float32 BitangentAlpha = 0;
    math::Vector4 TangentWorld{};
    /// AnisotropicMetal only, counterclockwise from the tangent toward the signed bitangent.
    float32 AnisotropyRotationRadians = 0;
    /// Optional base texture multiplying BaseColor. Corners c0..c3 map to UVs (0, 1), (0, 0), (1, 0) and (1, 1), so u
    /// runs along c1 to c2.
    rhi::TextureHandle Texture{};
    /// Texture only: nearest and clamped by default, and the UV scale XY and offset ZW.
    rhi::SamplerDescription Sampler{};
    math::Vector4 UvTransform{1, 1, 0, 0};
    rr::MaterialAlpha Alpha = rr::MaterialAlpha::Opaque;
    /// Closure program of a Program model, borrowed until BuildQuadSnapshot returns.
    const ludus::content::scene_format::MaterialProgram* ProgramOrNull = nullptr;
    /// Skin model only: the RGB scattering distance in world metres.
    math::Vector3 ScatteringDistanceWorld{};
    /// A test may supply one shading normal for all corners. Zero uses the geometric face normal.
    math::Vector3 ShadingNormalWorld{};
};
/// Create the lit material of `quad` and wait until it is ready.
void CreateQuadMaterial(rr::Renderer& inoutRenderer,
                        rr::MaterialProgram program,
                        const QuadItem& quad,
                        rr::MaterialVersion& outMaterial)
{
    rr::LitMaterialDescription material;
    material.Surface.Tint = {quad.BaseColor.X, quad.BaseColor.Y, quad.BaseColor.Z, 1};
    material.Metallic = quad.Metallic;
    material.Roughness = quad.Roughness;
    material.Scattering.Model = quad.Model;
    if (quad.Model == ludus::content::scene_format::MaterialModel::Dielectric ||
        quad.Model == ludus::content::scene_format::MaterialModel::ThinDielectric)
    {
        material.Scattering = ludus::content::scene_format::MakeDielectricScattering(quad.Model,
                                                                                     {
                                                                                         .IndexD = quad.Eta,
                                                                                         .AbbeNumber = quad.AbbeNumber,
                                                                                     });
        material.Scattering.AlphaU = quad.DielectricAlpha;
        material.Scattering.AlphaV = quad.DielectricAlpha;
    }
    if (quad.Model == ludus::content::scene_format::MaterialModel::Conductor)
    {
        material.Scattering.Eta = quad.ConductorEta;
        material.Scattering.K = quad.ConductorK;
        material.Scattering.AlphaU = quad.ConductorAlpha;
        material.Scattering.AlphaV = quad.BitangentAlpha > 0 ? quad.BitangentAlpha : quad.ConductorAlpha;
        material.Scattering.IndexSpectrum = quad.IndexSpectrum;
    }
    if (quad.Model == ludus::content::scene_format::MaterialModel::AnisotropicMetal)
    {
        material.Scattering.AlphaU = quad.ConductorAlpha;
        material.Scattering.AlphaV = quad.BitangentAlpha;
        material.Scattering.CoatingThickness = quad.AnisotropyRotationRadians / math::kTauF;
    }
    if (quad.Model == ludus::content::scene_format::MaterialModel::Skin)
    {
        material.Scattering.K = {
            {quad.ScatteringDistanceWorld.X, quad.ScatteringDistanceWorld.Y, quad.ScatteringDistanceWorld.Z}};
    }
    material.Emission = quad.Emission;
    material.IsEmissionTwoSided = quad.IsEmissionTwoSided;
    if (quad.Texture != rhi::TextureHandle{})
    {
        material.Surface.Texture = quad.Texture;
        material.Surface.Sampler = quad.Sampler;
        material.Surface.UvTransform = quad.UvTransform;
        material.Surface.Alpha = quad.Alpha;
    }
    if (quad.ProgramOrNull != nullptr)
    {
        material.Program = *quad.ProgramOrNull;
    }
    rr::LightSelection selection;
    S status = inoutRenderer.CreateLitMaterial(program, material, outMaterial, selection);
    const uint64 start = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
    {
        status = inoutRenderer.GetStatus(outMaterial);
    }
    REQUIRE(status == S::Ready);
}
/// A snapshot of planar quads, wound so that each quad's geometric normal is cross(c1 - c0, c3 - c0).
S BuildQuadSnapshot(rr::Renderer& inoutRenderer,
                    rr::MaterialProgram program,
                    const QuadItem* quads,
                    usize count,
                    rr::Snapshot& outSnapshot)
{
    REQUIRE(count <= BOX_FACE_COUNT);
    StaticArray<rr::Mesh, BOX_FACE_COUNT> meshes{};
    StaticArray<rr::MaterialVersion, BOX_FACE_COUNT> materials{};
    StaticArray<rr::SceneItem, BOX_FACE_COUNT> items{};
    for (usize i = 0; i < count; ++i)
    {
        const QuadItem& quad = quads[i];
        const math::Vector3 normal =
            math::Cross(quad.CornersWorld[1] - quad.CornersWorld[0], quad.CornersWorld[3] - quad.CornersWorld[0]);
        const math::Vector3 unitNormal = normal * (1 / math::Length(normal));
        const math::Vector3 shadingNormalWorld =
            quad.ShadingNormalWorld == math::Vector3{} ? unitNormal : quad.ShadingNormalWorld;
        const math::Vector3 normals[]{shadingNormalWorld, shadingNormalWorld, shadingNormalWorld, shadingNormalWorld};
        // Counterclockwise about the normal: (0, 1, 2) and (0, 2, 3).
        const uint32 indices[]{0, 1, 2, 0, 2, 3};
        rr::MeshDescription mesh{quad.CornersWorld.GetData(), 4, indices, 6};
        mesh.Normals = normals;
        const StaticArray<math::Vector4, QUAD_CORNER_COUNT> tangents{
            {quad.TangentWorld, quad.TangentWorld, quad.TangentWorld, quad.TangentWorld}};
        if (quad.TangentWorld.W != 0)
        {
            mesh.Tangents = {tangents.GetData(), tangents.GetSize()};
        }
        const math::Vector2 texcoords[]{{0, 1}, {0, 0}, {1, 0}, {1, 1}};
        const bool isTextured = quad.Texture != rhi::TextureHandle{};
        if (isTextured == true)
        {
            mesh.Texcoords = texcoords;
        }
        S status = inoutRenderer.CreateMesh(mesh, meshes[i]);
        uint64 start = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
        {
            status = inoutRenderer.GetStatus(meshes[i]);
        }
        REQUIRE(status == S::Ready);
        CreateQuadMaterial(inoutRenderer, program, quad, materials[i]);
        items[i].Geometry = meshes[i];
        items[i].Surface = materials[i];
        items[i].SourceId = 100 + i;
    }
    const S created = inoutRenderer.CreateSnapshot(items.GetData(), count, outSnapshot);
    for (usize i = 0; i < count; ++i)
    {
        static_cast<void>(inoutRenderer.Release(materials[i]));
        static_cast<void>(inoutRenderer.Release(meshes[i]));
    }
    return created;
}
constexpr usize ROOM_QUAD_COUNT = 4;

/// A glossy floor, a diffuse back wall and two emitters. The bright one-sided ceiling panel faces away from the
/// room, so its power dominates the CDF while every receiver sees it from behind: most vertices then
/// estimate Z-hat = 0, and with `isDimEmitterPresent` false no emitter lights any receiver at all.
usize MakeRoomQuads(bool isDimEmitterPresent, StaticArray<QuadItem, ROOM_QUAD_COUNT>& outQuads)
{
    QuadItem& floor = outQuads[0];
    floor.CornersWorld = {{{-1, -1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, -1, -1}}};
    floor.Metallic = 1;
    floor.Roughness = .25F;
    QuadItem& wall = outQuads[1];
    // Below the panel, so no receiver sees the panel's front.
    wall.CornersWorld = {{{-1, -1, 1}, {-1, .8F, 1}, {1, .8F, 1}, {1, -1, 1}}};
    QuadItem& bright = outQuads[2];
    // Facing +y, away from the room below it.
    bright.CornersWorld = {{{-.6F, .9F, -.6F}, {-.6F, .9F, .6F}, {.6F, .9F, .6F}, {.6F, .9F, -.6F}}};
    bright.Emission = {400, 400, 400};
    bright.IsEmissionTwoSided = false;
    // Reflection is two-sided, so a reflective panel would scatter light reaching its underside, and a receiver on its
    // own plane would weigh it by a side that only rounding decides. Like pbrt scene lights, the panels reflect
    // nothing.
    bright.BaseColor = {};
    bright.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    if (isDimEmitterPresent == false)
    {
        return 3;
    }
    QuadItem& dim = outQuads[3];
    dim.CornersWorld = {{{-.9F, .2F, .1F}, {-.9F, .6F, .1F}, {-.9F, .6F, .5F}, {-.9F, .2F, .5F}}};
    dim.Emission = {3, 2.5F, 2};
    dim.BaseColor = {};
    dim.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    return ROOM_QUAD_COUNT;
}

enum class ResampledLightScene : uint8
{
    L6,
    Sphere,
    Room,
};
constexpr uint32 L6_MULTIPLE_BOUNCE_DEPTH = 4;
constexpr uint32 SPHERE_SHALLOW_DEPTH = 3;
constexpr uint32 SPHERE_DEEP_DEPTH = 6;
constexpr uint32 ROOM_PATH_DEPTH = 4;

// Discover each scene/depth separately so its independent seed sweep has its own CTest deadline.
void CheckResampledLightSampling(ResampledLightScene scene, uint32 maximumDepth)
{
    constexpr uint32 CAPTURE_WIDTH_PIXELS = 16;
    constexpr uint32 CAPTURE_HEIGHT_PIXELS = 12;
    constexpr uint32 TARGET_SAMPLE_COUNT = 64;
    constexpr uint64 FIRST_SEED = 40;
    constexpr uint32 EXPECTED_FORM_FACTOR_SAMPLER_VERSION = 3;
    constexpr math::Vector3 SPHERE_CAMERA_POSITION_WORLD{.3F, .2F, -2};
    constexpr math::Vector3 ROOM_CAMERA_POSITION_WORLD{0, .1F, -2.4F};
    constexpr math::Vector3 L6_CAMERA_POSITION_WORLD{.1F, -.2F, -2.5F};
    constexpr math::Vector3 DEFAULT_ENVIRONMENT_RADIANCE{.05F, .06F, .08F};
    CAPTURE(scene, maximumDepth);
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::ReferenceCaptureDescription capture =
        scene == ResampledLightScene::Sphere
            ? MakePerspectiveCapture(SPHERE_CAMERA_POSITION_WORLD, CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS)
        : scene == ResampledLightScene::Room
            ? MakePerspectiveCapture(ROOM_CAMERA_POSITION_WORLD, CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS)
            : MakePerspectiveCapture(L6_CAMERA_POSITION_WORLD, CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS);
    capture.TargetSamples = TARGET_SAMPLE_COUNT;
    capture.MaxDepth = maximumDepth;
    capture.RouletteDepth = 2;
    capture.Environment = scene == ResampledLightScene::Room ? math::Vector3{} : DEFAULT_ENVIRONMENT_RADIANCE;
    if (scene != ResampledLightScene::L6)
    {
        StaticArray<QuadItem, ROOM_QUAD_COUNT> quads{};
        const usize quadCount = MakeRoomQuads(true, quads);
        REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
        const S built = scene == ResampledLightScene::Sphere
                            ? BuildSphereSnapshot(device, cpu.Renderer, cpu.Program, cpu.Snapshot)
                            : BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), quadCount, cpu.Snapshot);
        REQUIRE(built == S::Ready);
    }
    const rr::Snapshot snapshot = cpu.Snapshot;
    // UniformArea, then both resampled modes, which differ only in their RIS target.
    constexpr usize MODE_COUNT = 3;
    constexpr StaticArray<rr::ReferenceLightSampling, MODE_COUNT> MODES{
        {rr::ReferenceLightSampling::UniformArea,
         rr::ReferenceLightSampling::ResampledProjectedSolidAngle,
         rr::ReferenceLightSampling::ResampledFormFactor}};
    constexpr StaticArray<uint32, MODE_COUNT> SAMPLER_VERSIONS{{1, 2, EXPECTED_FORM_FACTOR_SAMPLER_VERSION}};
    StaticArray<SeedMeans, MODE_COUNT> means{};
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        capture.Seed = FIRST_SEED + seed;
        for (usize modeIndex = 0; modeIndex < MODE_COUNT; ++modeIndex)
        {
            const rr::ReferenceLightSampling mode = MODES[modeIndex];
            capture.LightSampling = mode;
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            rr::ReferenceCapture handle;
            const S begun = cpu.Renderer.BeginReferenceCapture(snapshot, capture, handle);
            REQUIRE((begun == S::Ready || begun == S::Pending));
            REQUIRE(Run(cpu.Renderer, handle, surface) == S::Ready);
            REQUIRE(cpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
            CHECK(info.InvalidContributions == 0);
            CHECK(info.LightSampling == mode);
            CHECK(info.SamplerVersion == SAMPLER_VERSIONS[modeIndex]);
            REQUIRE(pixels.TryResize(usize(capture.Width) * capture.Height) == true);
            REQUIRE(cpu.Renderer.CopyReferencePixels(handle, pixels.GetData(), pixels.GetSize()) == S::Ready);
            REQUIRE(cpu.Renderer.Release(handle) == S::Ready);
            RecordSeed(pixels, seed, means[modeIndex]);
        }
        // Primary rays and primary emission use the unchanged dimensions 0 and 1.
        CHECK(means[0].Emission[seed] == means[1].Emission[seed]);
        CHECK(means[0].Emission[seed] == means[2].Emission[seed]);
    }
    for (usize modeIndex = 1; modeIndex < MODE_COUNT; ++modeIndex)
    {
        const SeedMeans& uniform = means[0];
        const SeedMeans& resampled = means[modeIndex];
        const float32 direct = MeasureSeparation(uniform.Direct, resampled.Direct);
        const float32 indirect = MeasureSeparation(uniform.Indirect, resampled.Indirect);
        const float32 radiance = MeasureSeparation(uniform.Radiance, resampled.Radiance);
        CAPTURE(modeIndex, direct, indirect, radiance, uniform.Radiance[0], resampled.Radiance[0]);
        CHECK(direct <= RESAMPLED_STANDARD_ERRORS);
        CHECK(indirect <= RESAMPLED_STANDARD_ERRORS);
        CHECK(radiance <= RESAMPLED_STANDARD_ERRORS);
    }
}
} // namespace

TEST_CASE("RT1 GPU row bands preserve raw AOV bits and publish only whole samples",
          "[renderer][gpu][reference-compute][reference-bands]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No compute adapter");
    }
    constexpr uint32 WIDTH = 37;
    constexpr uint32 HEIGHT = 11;
    constexpr uint32 PARTIAL_BANDS = 3;
    constexpr uint32 SAMPLES = 5;
    constexpr usize PIXELS = WIDTH * HEIGHT;
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.1F, -.2F, -2.5F}, WIDTH, HEIGHT);
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = L6_MULTIPLE_BOUNCE_DEPTH;
    capture.Environment = {.3F, .4F, .5F};
    capture.Seed = 1977;
    Array<rr::ReferencePixel> control;
    rr::ReferenceCaptureInfo controlInfo;
    for (const uint32 bands : {1U, PARTIAL_BANDS, HEIGHT})
    {
        CAPTURE(bands);
        Session session;
        const S enabled = Prepare(device,
                                  rr::ReferenceTraversal::GpuCompute,
                                  session,
                                  false,
                                  TraceKernels::Geometric,
                                  GetReferenceKernels(KernelSource::Lusl, ReferenceDiagnostic::None),
                                  CPU_TILE_PIXELS,
                                  bands);
        if (enabled == S::Unsupported)
        {
            SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable");
        }
        REQUIRE(enabled == S::Ready);
        Array<rr::ReferencePixel> pixels;
        rr::ReferenceCaptureInfo info;
        Capture(session, capture, surface, pixels, info);
        CHECK(info.GpuBandCount == bands);
        CHECK(info.GpuTransportDispatches == SAMPLES * bands);
        CHECK(info.MinimumSamples == SAMPLES);
        CHECK(info.MaximumSamples == SAMPLES);
        CHECK(info.CommittedSamples == PIXELS * SAMPLES);
        CHECK(info.InvalidContributions == 0);
        if (bands == 1)
        {
            control = Move(pixels);
            controlInfo = info;
            continue;
        }
        CHECK(CountDifferingPixels(control, pixels) == 0);
        CHECK(info.ClosestQueries == controlInfo.ClosestQueries);
        CHECK(info.VisibilityQueries == controlInfo.VisibilityQueries);
        CHECK(info.RouletteTerminations == controlInfo.RouletteTerminations);
        CHECK(info.NullBsdfSamples == controlInfo.NullBsdfSamples);

        // Submit just the first band of sample two. Stop must leave the first readback intact.
        rr::Renderer& renderer = session.Renderer;
        rr::ReferenceCapture handle;
        const S begun = renderer.BeginReferenceCapture(session.Snapshot, capture, handle);
        REQUIRE((begun == S::Ready || begun == S::Pending));
        const uint64 start = time::NowTicks();
        do
        {
            REQUIRE(renderer.AdvanceReferenceCapture(handle, surface) == S::Pending);
            REQUIRE(renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
        } while (info.GpuTransportDispatches <= bands && time::NowTicks() - start < COLD_CAPTURE_TIMEOUT_NANOSECONDS);
        REQUIRE(info.GpuTransportDispatches == bands + 1);
        CHECK(info.MinimumSamples == 1);
        CHECK(info.MaximumSamples == 1);
        CHECK(info.CommittedSamples == PIXELS);
        REQUIRE(renderer.CopyReferencePixels(handle, pixels.GetData(), pixels.GetSize()) == S::Ready);
        for (const rr::ReferencePixel& pixel : pixels)
        {
            CHECK(pixel.Samples == 1);
        }
        REQUIRE(renderer.Release(handle) == S::Ready);
    }
}

// A progressive estimate must not depend on how its work is split. Thanks to Aras Pranckevičius, whose small path
// tracer shows both ways to break that: one random state shared by worker threads, replaced for its cache contention
// ("Daily Pathtracer Part 2: Fix Stupid", 2018), ties each sample to scheduling; an sRGB conversion inside
// accumulation changed the converged image with the samples taken per frame ("Daily Pathtracer Part 4: Fixes &
// Mitsuba", 2018). https://aras-p.info/blog/2018/03/31/Daily-Pathtracer-Part-4-Fixes-Mitsuba/
// The CPU oracle addresses each sample by pixel and sample index and accumulates raw linear sums, so every tile size
// must commit the same bits. The tile sizes cover one pixel, a partial last tile, one tile per image and a tile larger
// than the image, under one- and two-shadow-ray light sampling.
TEST_CASE("RT1 CPU oracle raw AOVs are bitwise independent of tile size", "[renderer][rt1]")
{
    constexpr uint32 CAPTURE_WIDTH_PIXELS = 13;
    constexpr uint32 CAPTURE_HEIGHT_PIXELS = 9;
    constexpr uint32 CAPTURE_PIXEL_COUNT = CAPTURE_WIDTH_PIXELS * CAPTURE_HEIGHT_PIXELS;
    constexpr uint32 CAPTURE_SAMPLE_COUNT = 8;
    constexpr uint32 PARTIAL_TILE_PIXELS = 7;
    static_assert(CAPTURE_PIXEL_COUNT % PARTIAL_TILE_PIXELS != 0);
    static_assert(CPU_TILE_PIXELS > CAPTURE_PIXEL_COUNT);
    constexpr usize TILE_SIZE_COUNT = 4;
    constexpr StaticArray<uint32, TILE_SIZE_COUNT> TILE_PIXELS{
        {1, PARTIAL_TILE_PIXELS, CAPTURE_PIXEL_COUNT, CPU_TILE_PIXELS}};
    const rr::ReferenceLightSampling mode =
        GENERATE(rr::ReferenceLightSampling::UniformArea, rr::ReferenceLightSampling::ResampledProjectedSolidAngle);
    CAPTURE(static_cast<uint32>(mode));

    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }

    constexpr usize DIRECT_LIGHT_COUNT = 3;
    StaticArray<rr::DirectLight, DIRECT_LIGHT_COUNT> lights;
    lights[0].SourceId = 41;
    lights[0].Direction = math::Vector3{.2F, -.3F, 1} / math::Length(math::Vector3{.2F, -.3F, 1});
    lights[0].Intensity = .2F;
    lights[1].SourceId = 42;
    lights[1].Kind = rr::LightKind::Point;
    lights[1].Position = {.5F, -.5F, -.4F};
    lights[1].Range = 4;
    lights[1].Intensity = .3F;
    lights[2].SourceId = 43;
    lights[2].Kind = rr::LightKind::AreaTwoSided;
    lights[2].Position = {0, -.8F, -.3F};
    lights[2].Direction = {0, 1, 0};
    lights[2].Range = 4;
    lights[2].Intensity = .2F;

    rr::ReferenceCaptureDescription capture =
        MakePerspectiveCapture({.1F, -.2F, -2.5F}, CAPTURE_WIDTH_PIXELS, CAPTURE_HEIGHT_PIXELS);
    capture.TargetSamples = CAPTURE_SAMPLE_COUNT;
    capture.MaxDepth = L6_MULTIPLE_BOUNCE_DEPTH;
    capture.RouletteDepth = 2;
    capture.Seed = 1977;
    capture.LightSampling = mode;
    capture.Environment = {.3F, .4F, .5F};
    capture.Lights = lights.GetData();
    capture.LightCount = DIRECT_LIGHT_COUNT;

    Array<rr::ReferencePixel> baseline;
    rr::ReferenceCaptureInfo baselineInfo;
    for (usize i = 0; i < TILE_SIZE_COUNT; ++i)
    {
        CAPTURE(TILE_PIXELS[i]);
        Session session;
        REQUIRE(Prepare(device,
                        rr::ReferenceTraversal::CpuOracle,
                        session,
                        false,
                        TraceKernels::Geometric,
                        GetReferenceKernels(KernelSource::Lusl, ReferenceDiagnostic::None),
                        TILE_PIXELS[i]) == S::Ready);
        Array<rr::ReferencePixel> pixels;
        rr::ReferenceCaptureInfo info;
        Capture(session, capture, surface, pixels, info);
        CHECK(info.InvalidContributions == 0);
        CHECK(info.Complete == true);
        CHECK(info.MinimumSamples == CAPTURE_SAMPLE_COUNT);
        CHECK(info.MaximumSamples == CAPTURE_SAMPLE_COUNT);
        if (i == 0)
        {
            // The fixture must exercise direct and indirect transport and roulette, not only the environment.
            math::Vector3 direct{};
            math::Vector3 indirect{};
            for (const rr::ReferencePixel& pixel : pixels)
            {
                direct = direct + pixel.Direct;
                indirect = indirect + pixel.Indirect;
            }
            CHECK(direct.X + direct.Y + direct.Z > 0);
            CHECK(indirect.X + indirect.Y + indirect.Z > 0);
            CHECK(info.RouletteTerminations > 0);
            baseline = Move(pixels);
            baselineInfo = info;
            continue;
        }
        CHECK(CountDifferingPixels(baseline, pixels) == 0);
        CHECK(info.CommittedSamples == baselineInfo.CommittedSamples);
        CHECK(info.ClosestQueries == baselineInfo.ClosestQueries);
        CHECK(info.VisibilityQueries == baselineInfo.VisibilityQueries);
        CHECK(info.RouletteTerminations == baselineInfo.RouletteTerminations);
        CHECK(info.NullBsdfSamples == baselineInfo.NullBsdfSamples);
    }
}

TEST_CASE("Resampled light sampling agrees with UniformArea: L6 single bounce",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::L6, 1);
}

TEST_CASE("Resampled light sampling agrees with UniformArea: L6 depth 4",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::L6, L6_MULTIPLE_BOUNCE_DEPTH);
}

TEST_CASE("Resampled light sampling agrees with UniformArea: glossy sphere single bounce",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::Sphere, 1);
}

TEST_CASE("Resampled light sampling agrees with UniformArea: glossy sphere depth 3",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::Sphere, SPHERE_SHALLOW_DEPTH);
}

TEST_CASE("Resampled light sampling agrees with UniformArea: glossy sphere depth 6",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::Sphere, SPHERE_DEEP_DEPTH);
}

TEST_CASE("Resampled light sampling agrees with UniformArea: room with mostly zero Z-hat at depth 4",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    CheckResampledLightSampling(ResampledLightScene::Room, ROOM_PATH_DEPTH);
}

TEST_CASE("GPU-compute resampled reference matches the CPU oracle",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::DirectLight sun;
    sun.SourceId = 7;
    sun.Direction = math::Vector3{-.3F, -.4F, 1} / math::Length(math::Vector3{-.3F, -.4F, 1});
    sun.Intensity = .4F;
    enum class Scene : uint8
    {
        L6,
        Sphere,
        Room,
    };
    struct Case final
    {
        const char* Name = "";
        Scene Fixture = Scene::L6;
        uint32 MaxDepth = 4;
        uint64 Seed = 1;
    };
    const Case cases[]{
        {"L6 depth 4 with a sun", Scene::L6, 4, 871},
        {"glossy sphere depth 6", Scene::Sphere, 6, 99},
        {"room where most vertices estimate Z-hat = 0", Scene::Room, 4, 5},
    };
    for (const Case& test : cases)
    {
        SECTION(test.Name)
        {
            rr::ReferenceCaptureDescription capture =
                test.Fixture == Scene::Sphere ? MakePerspectiveCapture({.3F, .2F, -2}, 16, 12)
                : test.Fixture == Scene::Room ? MakePerspectiveCapture({0, .1F, -2.4F}, 16, 12)
                                              : MakePerspectiveCapture({.1F, -.2F, -2.5F}, 16, 12);
            capture.TargetSamples = 64;
            capture.MaxDepth = test.MaxDepth;
            capture.RouletteDepth = 2;
            capture.Seed = test.Seed;
            capture.Environment = test.Fixture == Scene::Room ? math::Vector3{} : math::Vector3{.2F, .25F, .3F};
            capture.Lights = &sun;
            capture.LightCount = test.Fixture == Scene::L6 ? 1 : 0;
            // Each session holds one fixture at a time within the renderer's material capacity.
            if (test.Fixture != Scene::L6)
            {
                StaticArray<QuadItem, ROOM_QUAD_COUNT> quads{};
                const usize quadCount = MakeRoomQuads(true, quads);
                for (Session* session : {&cpu, &gpu})
                {
                    REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
                    const S built =
                        test.Fixture == Scene::Sphere
                            ? BuildSphereSnapshot(device, session->Renderer, session->Program, session->Snapshot)
                            : BuildQuadSnapshot(session->Renderer,
                                                session->Program,
                                                quads.GetData(),
                                                quadCount,
                                                session->Snapshot);
                    REQUIRE(built == S::Ready);
                }
            }
            for (const rr::ReferenceLightSampling mode : {rr::ReferenceLightSampling::ResampledProjectedSolidAngle,
                                                          rr::ReferenceLightSampling::ResampledFormFactor})
            {
                capture.LightSampling = mode;
                CAPTURE(static_cast<uint32>(mode));
                Array<rr::ReferencePixel> oracle;
                Array<rr::ReferencePixel> compute;
                rr::ReferenceCaptureInfo oracleInfo;
                rr::ReferenceCaptureInfo computeInfo;
                Capture(cpu, capture, surface, oracle, oracleInfo);
                Capture(gpu, capture, surface, compute, computeInfo);
                const uint32 samplerVersion =
                    capture.LightSampling == rr::ReferenceLightSampling::ResampledFormFactor ? 3 : 2;
                CHECK(oracleInfo.SamplerVersion == samplerVersion);
                CHECK(computeInfo.SamplerVersion == samplerVersion);
                CHECK(computeInfo.LightSampling == capture.LightSampling);
                CHECK(oracleInfo.InvalidContributions == 0);
                CHECK(computeInfo.InvalidContributions == 0);
                CHECK(computeInfo.Complete == true);
                CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
                const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
                const float32 radianceMean =
                    math::Distance(MeasureImage(oracle).Radiance, MeasureImage(compute).Radiance);
                CAPTURE(comparison.MaximumRadiance,
                        comparison.MaximumEmission,
                        comparison.MaximumDirect,
                        comparison.MaximumIndirect,
                        math::Sqrt(comparison.SquaredRadiance),
                        radianceMean,
                        oracleInfo.ClosestQueries,
                        computeInfo.ClosestQueries,
                        oracleInfo.VisibilityQueries,
                        computeInfo.VisibilityQueries);
                // The same addressed candidates and tickets select the same emitters in both precisions for almost
                // every sample, so the UniformArea parity tolerance holds per pixel. A sample whose contribution
                // rounds differently can still select another emitter (the visibility count below admits these);
                // it moves its pixel by about one sample's share, the pixel's radiance / TargetSamples. The glossy
                // sphere's worst such pixel differed by 2.0e-3 at radiance 0.26 on an Apple M5 and by 2.01e-3 on the
                // GitHub macOS runner.
                constexpr float32 PIXEL_TOLERANCE = 2e-3F;
                usize radianceOutlierCount = 0;
                usize directOutlierCount = 0;
                for (usize i = 0; i < oracle.GetSize(); ++i)
                {
                    const float32 sampleShare =
                        math::Length(oracle[i].Radiance) / static_cast<float32>(capture.TargetSamples);
                    radianceOutlierCount +=
                        math::Distance(oracle[i].Radiance, compute[i].Radiance) <= PIXEL_TOLERANCE + sampleShare ? 0U
                                                                                                                 : 1U;
                    directOutlierCount +=
                        math::Distance(oracle[i].Direct, compute[i].Direct) <= PIXEL_TOLERANCE + sampleShare ? 0U : 1U;
                }
                CHECK(radianceOutlierCount == 0);
                CHECK(directOutlierCount == 0);
                CHECK(comparison.MaximumEmission <= PIXEL_TOLERANCE);
                CHECK(comparison.MaximumIndirect <= PIXEL_TOLERANCE);
                CHECK(math::Sqrt(comparison.SquaredRadiance) <= 2e-4F);
                CHECK(radianceMean <= 1e-4F);
                CHECK(computeInfo.ClosestQueries == oracleInfo.ClosestQueries);
                CHECK(computeInfo.NullBsdfSamples == oracleInfo.NullBsdfSamples);
                CHECK(computeInfo.RouletteTerminations == oracleInfo.RouletteTerminations);
                // A light sample whose contribution rounds to zero in one precision skips its shadow ray; with two
                // techniques per vertex a few such samples remain where emitters are rarely selected.
                constexpr uint64 VISIBILITY_COUNT_DIVISOR = 100;
                const uint64 visibilityDifference = computeInfo.VisibilityQueries > oracleInfo.VisibilityQueries
                                                        ? computeInfo.VisibilityQueries - oracleInfo.VisibilityQueries
                                                        : oracleInfo.VisibilityQueries - computeInfo.VisibilityQueries;
                CHECK(visibilityDifference <= oracleInfo.VisibilityQueries / VISIBILITY_COUNT_DIVISOR + 3);
            }
        }
    }
}

TEST_CASE("Reference transport orients geometric normals by authored normals as pbrt-v4 does",
          "[renderer][gpu][reference-compute]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.3F, .2F, -2}, 32, 24);
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    // Reversing the winding against authored normals leaves the side that reflects and emits unchanged.
    StaticArray<Array<rr::ReferencePixel>, 2> images;
    const NormalLayout layouts[]{NormalLayout::Matched, NormalLayout::ReversedWinding};
    for (usize i = 0; i < images.GetSize(); ++i)
    {
        CAPTURE(i);
        REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
        REQUIRE(BuildSphereSnapshot(device,
                                    cpu.Renderer,
                                    cpu.Program,
                                    cpu.Snapshot,
                                    false,
                                    SphereSurfaces::Opaque,
                                    layouts[i]) == S::Ready);
        rr::ReferenceCaptureInfo information;
        Capture(cpu, capture, surface, images[i], information);
        CHECK(information.InvalidContributions == 0);
    }
    const Comparison comparison = Compare(images[0], images[1], capture.TargetSamples);
    const float32 radianceMean = math::Distance(MeasureImage(images[0]).Radiance, MeasureImage(images[1]).Radiance);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance), radianceMean);
    // Swapped corners only reorder barycentric arithmetic; a rare near-edge hit can send one path elsewhere.
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    CHECK(radianceMean <= 1e-4F);
    CHECK(MeasureImage(images[1]).Radiance.X > 0);
}

TEST_CASE("GPU-compute reference matches the CPU oracle where shading normals straddle their faces",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildSphereSnapshot(device,
                                    session->Renderer,
                                    session->Program,
                                    session->Snapshot,
                                    false,
                                    SphereSurfaces::Opaque,
                                    NormalLayout::Mixed) == S::Ready);
    }
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.3F, .2F, -2}, 32, 24);
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    for (const rr::ReferenceLightSampling mode :
         {rr::ReferenceLightSampling::UniformArea, rr::ReferenceLightSampling::ResampledProjectedSolidAngle})
    {
        capture.LightSampling = mode;
        CAPTURE(static_cast<uint32>(mode));
        Array<rr::ReferencePixel> oracle;
        Array<rr::ReferencePixel> compute;
        rr::ReferenceCaptureInfo oracleInfo;
        rr::ReferenceCaptureInfo computeInfo;
        Capture(cpu, capture, surface, oracle, oracleInfo);
        Capture(gpu, capture, surface, compute, computeInfo);
        const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
        const float32 radianceMean = math::Distance(MeasureImage(oracle).Radiance, MeasureImage(compute).Radiance);
        CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance), radianceMean);
        CHECK(oracleInfo.InvalidContributions == 0);
        CHECK(computeInfo.InvalidContributions == 0);
        CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
        CHECK(MeasureImage(oracle).Emission.X > 0);
        // A rare near-edge hit or a near-tangent orientation can send one path elsewhere; the image stays matched.
        CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
        CHECK(radianceMean <= 1e-4F);
    }
}

TEST_CASE("RT1 diffuse uses the shading cosine inside the geometric hemisphere",
          "[renderer][gpu][reference-compute][adjoint-scattering]")
{
    // Thanks to Eric Veach, Robust Monte Carlo Methods for Light Transport Simulation (1997),
    // §5.3, https://graphics.stanford.edu/papers/veach_thesis/. A delta directional source
    // makes the projected camera coefficient deterministic.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No offscreen compute adapter");
    }
    constexpr math::Vector3 GEOMETRIC_WORLD{0, 0, -1};
    constexpr math::Vector3 TILTED_WORLD{0.6F, 0, -0.8F};
    constexpr math::Vector3 OUTSIDE_WORLD{0.8F, 0, 0.6F};
    constexpr float32 GRAZING_COSINE = 1e-4F;
    constexpr float32 KNOWN_ALBEDO = 0.5F;
    constexpr float32 CAPTURE_TOLERANCE = 2e-6F;
    const math::Vector3 nearHorizonWorld{math::Sqrt(1 - GRAZING_COSINE * GRAZING_COSINE), 0, -GRAZING_COSINE};
    rr::ReferenceCaptureDescription capture;
    capture.Width = 1;
    capture.Height = 1;
    capture.TargetSamples = 1;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.CenterRays = true;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = 0.5F;
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Intensity = 1;
    light.Color = {1, 1, 1};
    capture.Lights = &light;
    capture.LightCount = 1;
    QuadItem patch;
    patch.CornersWorld = {{{-1, -1, 0}, {-1, 1, 0}, {1, 1, 0}, {1, -1, 0}}};
    patch.BaseColor = {KNOWN_ALBEDO, KNOWN_ALBEDO, KNOWN_ALBEDO};
    patch.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    for (const rr::ReferenceTraversal traversal :
         {rr::ReferenceTraversal::CpuOracle, rr::ReferenceTraversal::GpuCompute})
    {
        CAPTURE(static_cast<uint32>(traversal));
        Session session;
        const S status = Prepare(device, traversal, session);
        if (status == S::Unsupported && traversal == rr::ReferenceTraversal::GpuCompute)
        {
            SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
        }
        REQUIRE(status == S::Ready);
        for (const math::Vector3 normalWorld : {GEOMETRIC_WORLD, TILTED_WORLD})
        {
            REQUIRE(session.Renderer.Release(session.Snapshot) == S::Ready);
            patch.ShadingNormalWorld = normalWorld;
            REQUIRE(BuildQuadSnapshot(session.Renderer, session.Program, &patch, 1, session.Snapshot) == S::Ready);
            for (const math::Vector3 incidentWorld : {TILTED_WORLD, OUTSIDE_WORLD, nearHorizonWorld})
            {
                CAPTURE(normalWorld.X, incidentWorld.X, incidentWorld.Z);
                light.Direction = -incidentWorld;
                Array<rr::ReferencePixel> pixels;
                rr::ReferenceCaptureInfo info;
                Capture(session, capture, surface, pixels, info);
                REQUIRE(pixels.GetSize() == 1);
                CHECK(info.InvalidContributions == 0);
                const float32 expected =
                    incidentWorld.Z < 0 ? KNOWN_ALBEDO * math::Dot(normalWorld, incidentWorld) / math::kPiF : 0;
                CHECK(math::Abs(pixels[0].Radiance.X - expected) <= CAPTURE_TOLERANCE);
            }
        }
    }
}

namespace
{
/// The quads of a thin-emitter scene with the materials of their roles.
usize MakeThinEmitterItems(ludus::graphics::renderer::testing::ThinEmitterVariant variant,
                           StaticArray<QuadItem, ludus::graphics::renderer::testing::THIN_EMITTER_QUAD_COUNT>& outItems)
{
    namespace thin = ludus::graphics::renderer::testing;
    const thin::ThinEmitterQuads quads = thin::MakeThinEmitterQuads(variant);
    for (usize index = 0; index < thin::THIN_EMITTER_QUAD_COUNT; ++index)
    {
        QuadItem& item = outItems[index];
        item.CornersWorld = quads[index];
        item.BaseColor = index == thin::THIN_RECEIVER_QUAD ? thin::THIN_RECEIVER_ALBEDO : math::Vector3{};
        item.Model = ludus::content::scene_format::MaterialModel::Diffuse;
        if (index >= thin::THIN_FIRST_WIRE_QUAD && index < thin::THIN_BLOCKER_QUAD)
        {
            item.Emission = {thin::WIRE_RADIANCE, thin::WIRE_RADIANCE, thin::WIRE_RADIANCE};
            item.IsEmissionTwoSided = false;
        }
    }
    return thin::GetThinEmitterQuadCount(variant);
}
} // namespace

TEST_CASE("A micrometre-scale emitter lights a receiver metres away unless a nearby blocker shadows it on CPU and GPU",
          "[renderer][gpu][reference-compute][thin-emitter]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No Metal adapter");
    }
    using ludus::graphics::renderer::testing::ThinEmitterVariant;
    constexpr uint32 IMAGE_EXTENT = 16;
    constexpr uint32 SAMPLE_COUNT = 1024;
    // Ending one representable step before the endpoint loses 0.7% of this light on the CPU and 5% on llvmpipe.
    constexpr float64 RELATIVE_TOLERANCE = 2e-3;
    // Parallel rays along +z over [-1, 1] squared start one metre past the wire, so they see only the receiver.
    rr::ReferenceCaptureDescription capture;
    capture.Width = IMAGE_EXTENT;
    capture.Height = IMAGE_EXTENT;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[2].Z = .25F;
    capture.WorldToClip.Columns[3].Z = -.25F;
    capture.CenterRays = true;
    capture.TargetSamples = SAMPLE_COUNT;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 4069;
    struct TracedPath final
    {
        rr::ReferenceTraversal Traversal;
        KernelSource Kernels;
    };
    const TracedPath tracedPaths[]{{rr::ReferenceTraversal::CpuOracle, KernelSource::Lusl},
                                   {rr::ReferenceTraversal::GpuCompute, KernelSource::Lusl},
                                   {rr::ReferenceTraversal::GpuCompute, KernelSource::SlangOriginal}};
    float64 cpuThinMean = 0;
    for (const TracedPath& path : tracedPaths)
    {
        const rr::ReferenceTraversal traversal = path.Traversal;
        CAPTURE(static_cast<uint32>(traversal), static_cast<uint32>(path.Kernels));
        Session session;
        const S status = Prepare(device,
                                 traversal,
                                 session,
                                 false,
                                 TraceKernels::Geometric,
                                 GetReferenceKernels(path.Kernels, ReferenceDiagnostic::None));
        if (status == S::Unsupported && traversal == rr::ReferenceTraversal::GpuCompute)
        {
            SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
        }
        REQUIRE(status == S::Ready);
        float64 controlMean = 0;
        for (const ThinEmitterVariant scene :
             {ThinEmitterVariant::Control, ThinEmitterVariant::Thin, ThinEmitterVariant::Blocked})
        {
            CAPTURE(static_cast<uint32>(scene));
            StaticArray<QuadItem, ludus::graphics::renderer::testing::THIN_EMITTER_QUAD_COUNT> quads{};
            const usize quadCount = MakeThinEmitterItems(scene, quads);
            REQUIRE(session.Renderer.Release(session.Snapshot) == S::Ready);
            REQUIRE(
                BuildQuadSnapshot(session.Renderer, session.Program, quads.GetData(), quadCount, session.Snapshot) ==
                S::Ready);
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(session, capture, surface, pixels, info);
            CHECK(info.InvalidContributions == 0);
            const float64 mean = static_cast<float64>(MeasureImage(pixels).Direct.X);
            if (scene == ThinEmitterVariant::Control)
            {
                controlMean = mean;
                REQUIRE(controlMean > 0);
            }
            else if (scene == ThinEmitterVariant::Thin)
            {
                const float64 keptShare =
                    mean * ludus::graphics::renderer::testing::WIRE_CONTROL_AREA_SCALE / controlMean;
                CAPTURE(mean, controlMean, keptShare);
                CHECK(math::Abs(keptShare - 1) <= RELATIVE_TOLERANCE);
                if (traversal == rr::ReferenceTraversal::CpuOracle)
                {
                    cpuThinMean = mean;
                }
                CHECK(math::Abs(mean / cpuThinMean - 1) <= RELATIVE_TOLERANCE);
            }
            else
            {
                CHECK(mean == 0);
            }
        }
    }
}

TEST_CASE("Resampled light sampling ignores emitters behind every receiver in both implementations",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    StaticArray<QuadItem, ROOM_QUAD_COUNT> quads{};
    const usize quadCount = MakeRoomQuads(false, quads);
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, quads.GetData(), quadCount, session->Snapshot) ==
                S::Ready);
    }
    // The only emitter faces away from the room and there is no environment or analytic light, so both estimators
    // see zero emission; the resampled one never selects an emitter and traces no shadow ray.
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({0, .1F, -2.4F}, 12, 9);
    capture.TargetSamples = 16;
    capture.MaxDepth = 4;
    capture.Seed = 17;
    for (const rr::ReferenceLightSampling mode : {rr::ReferenceLightSampling::UniformArea,
                                                  rr::ReferenceLightSampling::ResampledProjectedSolidAngle,
                                                  rr::ReferenceLightSampling::ResampledFormFactor})
    {
        capture.LightSampling = mode;
        for (Session* session : {&cpu, &gpu})
        {
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(*session, capture, surface, pixels, info);
            CAPTURE(static_cast<uint32>(mode), static_cast<uint32>(info.Traversal));
            CHECK(info.InvalidContributions == 0);
            CHECK(info.VisibilityQueries == 0);
            for (const rr::ReferencePixel& pixel : pixels)
            {
                CHECK(pixel.Radiance == math::Vector3{});
            }
        }
    }
}

namespace
{
constexpr uint32 LENS_IMAGE_PIXELS = 33;
constexpr float32 LENS_EMITTER_DEPTH_WORLD = 4;

// One small emissive square facing a camera at the origin's -Z side, on its axis, in an otherwise black scene.
S BuildLensEmitterSnapshot(Session& inoutSession)
{
    constexpr float32 HALF_EXTENT_WORLD = 0.1F;
    constexpr float32 EMITTED_RADIANCE = 10;
    const math::Vector3 positions[]{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, 0},
                                    {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, 0},
                                    {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, 0},
                                    {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, 0}};
    const math::Vector3 normals[]{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}};
    const math::Vector2 texcoords[]{{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const uint32 indices[]{0, 2, 1, 0, 3, 2};
    rr::MeshDescription description;
    description.Positions = positions;
    description.VertexCount = std::size(positions);
    description.Indices = indices;
    description.IndexCount = std::size(indices);
    description.Normals = normals;
    description.Texcoords = texcoords;
    rr::Renderer& renderer = inoutSession.Renderer;
    rr::Mesh mesh;
    S status = renderer.CreateMesh(description, mesh);
    uint64 startedTicks = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - startedTicks < TIMEOUT)
    {
        status = renderer.GetStatus(mesh);
    }
    REQUIRE(status == S::Ready);
    rr::LitMaterialDescription material;
    material.Surface.Tint = {0, 0, 0, 1};
    material.Emission = {EMITTED_RADIANCE, EMITTED_RADIANCE, EMITTED_RADIANCE};
    rr::MaterialVersion surface;
    rr::LightSelection selection;
    status = renderer.CreateLitMaterial(inoutSession.Program, material, surface, selection);
    startedTicks = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - startedTicks < TIMEOUT)
    {
        status = renderer.GetStatus(surface);
    }
    REQUIRE(status == S::Ready);
    rr::SceneItem item;
    item.Geometry = mesh;
    item.Surface = surface;
    item.SourceId = 1;
    static_cast<void>(renderer.Release(inoutSession.Snapshot));
    const S created = renderer.CreateSnapshot(&item, 1, inoutSession.Snapshot);
    static_cast<void>(renderer.Release(surface));
    static_cast<void>(renderer.Release(mesh));
    return created;
}
/// A pair along image right and up.
struct SpotVector final
{
    float64 X = 0;
    float64 Y = 0;
};
struct SpotMoments final
{
    float64 Energy = 0;
    /// Second central moments and third central moments of the spot along image right and up, in clip units.
    SpotVector Variance{};
    SpotVector Skewness{};
};
SpotMoments ComputeSpotMoments(const Array<rr::ReferencePixel>& pixels)
{
    SpotMoments result;
    SpotVector mean;
    const auto getPosition = [](usize pixel) -> SpotVector {
        const float64 column = static_cast<float64>(pixel % LENS_IMAGE_PIXELS) + 0.5;
        const float64 row = static_cast<float64>(pixel / LENS_IMAGE_PIXELS) + 0.5;
        return {2 * column / LENS_IMAGE_PIXELS - 1, 1 - 2 * row / LENS_IMAGE_PIXELS};
    };
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const float64 radiance = float64{pixels[pixel].Radiance.X};
        const SpotVector position = getPosition(pixel);
        result.Energy += radiance;
        mean.X += radiance * position.X;
        mean.Y += radiance * position.Y;
    }
    REQUIRE(result.Energy > 0);
    mean.X /= result.Energy;
    mean.Y /= result.Energy;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const float64 weight = float64{pixels[pixel].Radiance.X} / result.Energy;
        const SpotVector position = getPosition(pixel);
        const float64 x = position.X - mean.X;
        const float64 y = position.Y - mean.Y;
        result.Variance.X += weight * x * x;
        result.Variance.Y += weight * y * y;
        result.Skewness.X += weight * x * x * x;
        result.Skewness.Y += weight * y * y * y;
    }
    return result;
}
} // namespace

// Issue #2939. A point at depth d images through an aperture point L displaced by L (1 / F - 1 / d) in slope from its
// pinhole position, so the defocused spot's variance is the pinhole spot's plus the aperture's second moment scaled by
// that factor and the projection. The spot keeps its energy, because the lens averages radiance over the aperture.
TEST_CASE("Reference thin lens spreads a defocused emitter over the predicted circle of confusion on CPU and GPU",
          "[renderer][gpu][reference-compute][thin-lens]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    constexpr float32 APERTURE_DIAMETER_WORLD = 1;
    constexpr float32 APERTURE_RADIUS_WORLD = 0.5F * APERTURE_DIAMETER_WORLD;
    constexpr float32 NEAR_FOCUS_WORLD = 2;
    constexpr uint32 SAMPLE_COUNT = 1024;
    // About 2,300 of an image's 1.1 million camera rays reach the emitter, whose sample variance then has a relative
    // standard deviation near two percent.
    constexpr float64 VARIANCE_TOLERANCE = 0.1;
    constexpr float64 ENERGY_TOLERANCE = 0.1;
    rr::ReferenceCaptureDescription capture =
        MakePerspectiveCapture({0, 0, -LENS_EMITTER_DEPTH_WORLD}, LENS_IMAGE_PIXELS, LENS_IMAGE_PIXELS);
    capture.TargetSamples = SAMPLE_COUNT;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 2939;
    const float64 projectionScale = 1 / std::tan(0.5); // MakePerspectiveCapture's one-radian vertical field of view.
    for (const rr::ReferenceTraversal traversal :
         {rr::ReferenceTraversal::CpuOracle, rr::ReferenceTraversal::GpuCompute})
    {
        CAPTURE(static_cast<uint32>(traversal));
        Session session;
        const S enabled = Prepare(device, traversal, session);
        if (enabled == S::Unsupported)
        {
            SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
        }
        REQUIRE(enabled == S::Ready);
        REQUIRE(BuildLensEmitterSnapshot(session) == S::Ready);
        const auto captureSpot = [&](const rr::ReferenceThinLens& lens) {
            capture.Lens = lens;
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(session, capture, surface, pixels, info);
            CHECK(info.InvalidContributions == 0);
            return ComputeSpotMoments(pixels);
        };
        const SpotMoments pinhole = captureSpot({});
        const auto checkSpot = [&](const rr::ReferenceThinLens& lens, float64 apertureMoment) {
            CAPTURE(lens.IsFocusedAtInfinity, lens.FocusDistanceWorld, lens.BladeCount);
            const SpotMoments spot = captureSpot(lens);
            const float64 inverseFocus = lens.IsFocusedAtInfinity == true ? 0 : 1 / float64{lens.FocusDistanceWorld};
            const float64 radius = projectionScale * float64{APERTURE_RADIUS_WORLD} *
                                   (inverseFocus - 1.0 / float64{LENS_EMITTER_DEPTH_WORLD});
            const float64 expected = radius * radius * apertureMoment;
            CAPTURE(expected, pinhole.Variance.X, spot.Variance.X, spot.Variance.Y);
            const float64 tolerance = VARIANCE_TOLERANCE * (expected + pinhole.Variance.X);
            CHECK(math::Abs(spot.Variance.X - pinhole.Variance.X - expected) <= tolerance);
            CHECK(math::Abs(spot.Variance.Y - pinhole.Variance.Y - expected) <= tolerance);
            CHECK(math::Abs(spot.Energy - pinhole.Energy) <= ENERGY_TOLERANCE * pinhole.Energy);
            return spot;
        };
        constexpr float64 DISK_MOMENT = 0.25;
        constexpr float64 TRIANGLE_MOMENT = 0.125;
        constexpr uint32 TRIANGLE_BLADES = 3;
        // In focus, only the emitter's own extent remains.
        static_cast<void>(checkSpot(
            {
                .ApertureDiameterWorld = APERTURE_DIAMETER_WORLD,
                .IsFocusedAtInfinity = false,
                .FocusDistanceWorld = LENS_EMITTER_DEPTH_WORLD,
            },
            DISK_MOMENT));
        static_cast<void>(checkSpot(
            {
                .ApertureDiameterWorld = APERTURE_DIAMETER_WORLD,
                .IsFocusedAtInfinity = false,
                .FocusDistanceWorld = NEAR_FOCUS_WORLD,
            },
            DISK_MOMENT));
        static_cast<void>(checkSpot({ .ApertureDiameterWorld = APERTURE_DIAMETER_WORLD }, DISK_MOMENT));
        // Behind the plane of focus the spot has the aperture's orientation, in front of it the opposite one. A
        // triangle's third moment points at its first vertex, which the rotation turns from right to up.
        rr::ReferenceThinLens triangle
        {
            .ApertureDiameterWorld = APERTURE_DIAMETER_WORLD,
            .IsFocusedAtInfinity = false,
            .FocusDistanceWorld = NEAR_FOCUS_WORLD,
            .BladeCount = TRIANGLE_BLADES,
        };
        const SpotMoments right = checkSpot(triangle, TRIANGLE_MOMENT);
        CHECK(right.Skewness.X > 0);
        CHECK(math::Abs(right.Skewness.Y) < 0.25 * right.Skewness.X);
        triangle.BladeRotationRadians = 0.5F * math::kPiF;
        const SpotMoments up = checkSpot(triangle, TRIANGLE_MOMENT);
        CHECK(up.Skewness.Y > 0);
        CHECK(math::Abs(up.Skewness.X) < 0.25 * up.Skewness.Y);
        triangle.IsFocusedAtInfinity = true;
        CHECK(checkSpot(triangle, TRIANGLE_MOMENT).Skewness.Y < 0);
    }
}

TEST_CASE("Reference thin lens settings are validated and recorded in the raw capture",
          "[renderer][gpu][reference-compute][thin-lens]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session session;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, session) == S::Ready);
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.1F, -.2F, -2.5F}, 5, 3);
    capture.TargetSamples = 2;
    capture.Lens =
    {
        .ApertureDiameterWorld = 0.25F,
        .IsFocusedAtInfinity = false,
        .FocusDistanceWorld = 1.5F,
        .BladeCount = 7,
        .BladeRotationRadians = 0.125F,
    };
    const auto requireRejected = [&](const rr::ReferenceCaptureDescription& description) {
        rr::ReferenceCapture rejected;
        CHECK(session.Renderer.BeginReferenceCapture(session.Snapshot, description, rejected) == S::InvalidDescription);
    };
    rr::ReferenceCaptureDescription invalid = capture;
    invalid.Lens.ApertureDiameterWorld = -1;
    requireRejected(invalid);
    invalid.Lens.ApertureDiameterWorld = std::numeric_limits<float32>::infinity();
    requireRejected(invalid);
    invalid = capture;
    invalid.Lens.FocusDistanceWorld = 0;
    requireRejected(invalid);
    invalid.Lens.FocusDistanceWorld = std::numeric_limits<float32>::quiet_NaN();
    requireRejected(invalid);
    invalid = capture;
    invalid.Lens.BladeCount = rr::MIN_REFERENCE_APERTURE_BLADES - 1;
    requireRejected(invalid);
    invalid.Lens.BladeCount = rr::MAX_REFERENCE_APERTURE_BLADES + 1;
    requireRejected(invalid);
    invalid = capture;
    invalid.Lens.BladeRotationRadians = std::numeric_limits<float32>::quiet_NaN();
    requireRejected(invalid);
    // A parallel projection has no pupil.
    invalid = capture;
    invalid.OrthographicCamera = true;
    invalid.WorldToClip = math::Matrix4::Identity();
    requireRejected(invalid);

    rr::ReferenceCapture handle;
    const S begun = session.Renderer.BeginReferenceCapture(session.Snapshot, capture, handle);
    REQUIRE((begun == S::Ready || begun == S::Pending));
    REQUIRE(Run(session.Renderer, handle, surface) == S::Ready);
    constexpr usize HEADER_BYTES = 256;
    constexpr usize PIXEL_BYTES = 16;
    constexpr usize FLAGS_OFFSET = 44;
    constexpr usize LENS_OFFSET = 216;
    constexpr uint32 THIN_LENS_FLAG = 1048576;
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(HEADER_BYTES + usize(capture.Width) * capture.Height * PIXEL_BYTES) == true);
    usize written = 0;
    REQUIRE(session.Renderer.EncodeReferenceHdr(handle, bytes.GetData(), bytes.GetSize(), written) == S::Ready);
    struct LensHeader final
    {
        float32 ApertureDiameterWorld = 0;
        float32 FocusDistanceWorld = 0;
        uint32 BladeCount = 0;
        float32 BladeRotationRadians = 0;
    } header;
    uint32 flags = 0;
    std::memcpy(&flags, bytes.GetData() + FLAGS_OFFSET, sizeof(flags));
    std::memcpy(&header, bytes.GetData() + LENS_OFFSET, sizeof(header));
    CHECK((flags & THIN_LENS_FLAG) != 0);
    CHECK(header.ApertureDiameterWorld == capture.Lens.ApertureDiameterWorld);
    CHECK(header.FocusDistanceWorld == capture.Lens.FocusDistanceWorld);
    CHECK(header.BladeCount == capture.Lens.BladeCount);
    CHECK(header.BladeRotationRadians == capture.Lens.BladeRotationRadians);
    // Refocusing declares another integral: accumulation restarts under a new revision.
    capture.Lens.FocusDistanceWorld = 2;
    const S updated = session.Renderer.UpdateReferenceCapture(handle, session.Snapshot, capture);
    REQUIRE((updated == S::Ready || updated == S::Pending));
    rr::ReferenceCaptureInfo info;
    REQUIRE(session.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 2);
    CHECK(info.CommittedSamples == 0);
    REQUIRE(session.Renderer.Release(handle) == S::Ready);
}

TEST_CASE("GPU-compute light-sampling mode is part of the integral and the raw capture",
          "[renderer][gpu][reference-compute][resampled-light]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.1F, -.2F, -2.5F}, 9, 7);
    capture.TargetSamples = 4;
    capture.Seed = 3;
    capture.Environment = {.3F, .4F, .5F};
    rr::ReferenceCaptureDescription invalid = capture;
    constexpr uint8 INVALID_LIGHT_SAMPLING = 255;
    invalid.LightSampling = static_cast<rr::ReferenceLightSampling>(INVALID_LIGHT_SAMPLING);
    rr::ReferenceCapture rejected;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    // Issue #2956: conducting edges need a UTD operator, which needs an optical wavelength; values outside the
    // enumeration are rejected too.
    invalid = capture;
    invalid.OpticalEdgeBoundary = rr::ReferenceOpticalEdgeBoundary::Conducting;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    invalid.OpticalWavelengthWorld = 0.001F;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    invalid.OpticalConnection = rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    // Light subpaths keep absorbing edges.
    invalid.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    invalid.OpticalPathSampling = rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths;
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    invalid.OpticalPathSampling = rr::ReferenceOpticalPathSampling::CameraSubpaths;
    constexpr uint8 INVALID_EDGE_BOUNDARY = 2;
    invalid.OpticalEdgeBoundary = static_cast<rr::ReferenceOpticalEdgeBoundary>(INVALID_EDGE_BOUNDARY);
    CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, invalid, rejected) == S::InvalidDescription);
    rr::ReferenceCapture handle;
    const S begun = gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, capture, handle);
    REQUIRE((begun == S::Ready || begun == S::Pending));
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    rr::ReferenceCaptureInfo info;
    REQUIRE(gpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 1);
    CHECK(info.SamplerVersion == 1);
    CHECK(info.LightSampling == rr::ReferenceLightSampling::UniformArea);
    // Changing only the light-sampling mode replaces the integral and restarts accumulation.
    rr::ReferenceCaptureDescription resampled = capture;
    resampled.LightSampling = rr::ReferenceLightSampling::ResampledProjectedSolidAngle;
    const S replaced = gpu.Renderer.UpdateReferenceCapture(handle, gpu.Snapshot, resampled);
    REQUIRE((replaced == S::Ready || replaced == S::Pending));
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    REQUIRE(gpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 2);
    CHECK(info.SamplerVersion == 2);
    CHECK(info.LightSampling == rr::ReferenceLightSampling::ResampledProjectedSolidAngle);
    CHECK(info.CommittedSamples == uint64{4} * capture.Width * capture.Height);
    constexpr usize HEADER_BYTES = 256;
    constexpr usize PIXEL_BYTES = 16;
    constexpr usize SAMPLER_OFFSET = 16;
    constexpr usize FLAGS_OFFSET = 44;
    constexpr uint32 GPU_COMPUTE_FLAG = 64;
    constexpr uint32 RESAMPLED_LIGHT_FLAG = 128;
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(HEADER_BYTES + usize(capture.Width) * capture.Height * PIXEL_BYTES) == true);
    usize written = 0;
    REQUIRE(gpu.Renderer.EncodeReferenceHdr(handle, bytes.GetData(), bytes.GetSize(), written) == S::Ready);
    CHECK(bytes[SAMPLER_OFFSET] == 2);
    const uint32 flags = uint32(bytes[FLAGS_OFFSET]) | (uint32(bytes[FLAGS_OFFSET + 1]) << 8);
    CHECK((flags & GPU_COMPUTE_FLAG) != 0);
    CHECK((flags & RESAMPLED_LIGHT_FLAG) != 0);
    // The approximate target is another sampler version and another integral key.
    resampled.LightSampling = rr::ReferenceLightSampling::ResampledFormFactor;
    const S approximated = gpu.Renderer.UpdateReferenceCapture(handle, gpu.Snapshot, resampled);
    REQUIRE((approximated == S::Ready || approximated == S::Pending));
    REQUIRE(Run(gpu.Renderer, handle, surface) == S::Ready);
    REQUIRE(gpu.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 3);
    CHECK(info.SamplerVersion == 3);
    CHECK(info.LightSampling == rr::ReferenceLightSampling::ResampledFormFactor);
    CHECK(info.CommittedSamples == uint64{4} * capture.Width * capture.Height);
    REQUIRE(gpu.Renderer.EncodeReferenceHdr(handle, bytes.GetData(), bytes.GetSize(), written) == S::Ready);
    CHECK(bytes[SAMPLER_OFFSET] == 3);
    const uint32 approximatedFlags = uint32(bytes[FLAGS_OFFSET]) | (uint32(bytes[FLAGS_OFFSET + 1]) << 8);
    CHECK((approximatedFlags & RESAMPLED_LIGHT_FLAG) != 0);
    REQUIRE(gpu.Renderer.Release(handle) == S::Ready);
}

TEST_CASE("Typed reflection and transmission match between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute]")
{
    const SphereSurfaces surfaces = GENERATE(SphereSurfaces::Opaque,
                                             SphereSurfaces::Mix,
                                             SphereSurfaces::ProjectBrdf,
                                             SphereSurfaces::Coated,
                                             SphereSurfaces::CoatedBlack,
                                             SphereSurfaces::Glass,
                                             SphereSurfaces::Program,
                                             SphereSurfaces::CoatedConductor);
    CAPTURE(surfaces);
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::Snapshot spheres[2];
    REQUIRE(BuildSphereSnapshot(device, cpu.Renderer, cpu.Program, spheres[0], true, surfaces) == S::Ready);
    REQUIRE(BuildSphereSnapshot(device, gpu.Renderer, gpu.Program, spheres[1], true, surfaces) == S::Ready);
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    cpu.Snapshot = spheres[0];
    gpu.Snapshot = spheres[1];
    rr::DirectLight sun;
    sun.SourceId = 7;
    sun.Direction = math::Vector3{-.3F, -.4F, 1} / math::Length(math::Vector3{-.3F, -.4F, 1});
    sun.Intensity = .8F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = 32;
    capture.Height = 24;
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    capture.Lights = &sun;
    capture.LightCount = 1;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = {.3F, .2F, -2};
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(.9F, float32(capture.Width) / float32(capture.Height), .1F, 20, projection) ==
            math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    const uint64 cpuStart = time::NowTicks();
    Capture(cpu, capture, surface, oracle, oracleInfo);
    const uint64 gpuStart = time::NowTicks();
    Capture(gpu, capture, surface, compute, computeInfo);
    const uint64 gpuEnd = time::NowTicks();
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance,
            math::Sqrt(comparison.SquaredRadiance),
            oracleInfo.ClosestQueries,
            computeInfo.ClosestQueries,
            oracleInfo.VisibilityQueries,
            computeInfo.VisibilityQueries,
            (gpuStart - cpuStart) / NANOSECONDS_PER_MILLISECOND,
            (gpuEnd - gpuStart) / NANOSECONDS_PER_MILLISECOND);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    // A rare near-edge hit can send one path elsewhere; the image mean stays matched.
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
}

namespace
{
/// Relays one operator's connection through glass at one spectrum. Each operator is its own test case, so CTest gives
/// each its own deadline: one spectrum starts a device and compiles both reference kernels, which under ASan on
/// lavapipe took 140-190 s.
void CheckGlassRelayedConnection(
    rr::ReferenceOpticalConnection connection,
    rr::ReferenceOpticalSpectrum spectrum,
    rr::ReferenceOpticalPathSampling pathSampling = rr::ReferenceOpticalPathSampling::CameraSubpaths,
    SphereSurfaces surfaces = SphereSurfaces::Glass)
{
    // The glass spheres (a solid dielectric and a thin one) relay the emissive sphere's connection: camera paths and
    // rough vertices reach it through reflections and refractions, and every operator evaluates the relayed chain.
    CAPTURE(connection, spectrum, pathSampling, surfaces);
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    rr::Snapshot spheres[2];
    REQUIRE(BuildSphereSnapshot(device, cpu.Renderer, cpu.Program, spheres[0], true, surfaces) == S::Ready);
    REQUIRE(BuildSphereSnapshot(device, gpu.Renderer, gpu.Program, spheres[1], true, surfaces) == S::Ready);
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    cpu.Snapshot = spheres[0];
    gpu.Snapshot = spheres[1];
    rr::ReferenceCaptureDescription capture;
    capture.Width = 32;
    capture.Height = 24;
    // Light subpaths trace up to five vertices at every rough camera vertex: the debug CPU oracle drew ten samples of
    // them a minute on a loaded host. The comparison follows the same samples whatever their count.
    constexpr uint32 SAMPLES = 16;
    constexpr uint32 LIGHT_SUBPATH_SAMPLES = 4;
    capture.TargetSamples =
        pathSampling == rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths ? LIGHT_SUBPATH_SAMPLES : SAMPLES;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    // The template's visible default. At the raw-AOV cases' millimetre, the envelope would gather more than the
    // region capacity of the tessellated spheres.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 550e-9F;
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = connection;
    capture.OpticalSpectrum = spectrum;
    capture.OpticalPathSampling = pathSampling;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = {.3F, .2F, -2};
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(.9F, float32(capture.Width) / float32(capture.Height), .1F, 20, projection) ==
            math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance,
            comparison.MaximumEmission,
            math::Sqrt(comparison.SquaredRadiance),
            oracleInfo.ClosestQueries,
            computeInfo.ClosestQueries,
            oracleInfo.VisibilityQueries,
            computeInfo.VisibilityQueries);
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    constexpr float32 RADIANCE_TOLERANCE = 1e-3F;
    const float32 pixelCount = static_cast<float32>(oracle.GetSize());
    if (connection == rr::ReferenceOpticalConnection::AngularSpectrum &&
        spectrum == rr::ReferenceOpticalSpectrum::Visible)
    {
        // The stepped angular-spectrum mask is sensitive to near-edge ray rounding. One visible-spectrum path can
        // dominate a pixel's RGB estimate at 16 samples. On lavapipe the LUSL and original Slang captures agreed
        // bitwise, with one CPU/GPU outlier (0.141 scene-linear RGB distance in a 768-pixel image).
        const float32 largestSquaredError = comparison.MaximumRadiance * comparison.MaximumRadiance;
        const float32 remainingSquaredError =
            math::Max(0.0F, comparison.SquaredRadiance * pixelCount - largestSquaredError);
        CHECK(math::Sqrt(remainingSquaredError / (pixelCount - 1)) <= RADIANCE_TOLERANCE);
        CHECK(comparison.MeanAbsoluteRadianceError <= RADIANCE_TOLERANCE);
    }
    else
    {
        CHECK(math::Sqrt(comparison.SquaredRadiance) <= RADIANCE_TOLERANCE);
    }
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= RADIANCE_TOLERANCE * pixelCount);
    // Each relayed emitter hit counts one visibility query beyond the geometric profile's next-event estimates, so
    // the capture exercised relays.
    rr::ReferenceCaptureDescription geometric = capture;
    geometric.OpticalWavelengthWorld = 0;
    geometric.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    geometric.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
    geometric.OpticalPathSampling = rr::ReferenceOpticalPathSampling::CameraSubpaths;
    Array<rr::ReferencePixel> classical;
    rr::ReferenceCaptureInfo classicalInfo;
    Capture(cpu, geometric, surface, classical, classicalInfo);
    CHECK(oracleInfo.VisibilityQueries > classicalInfo.VisibilityQueries);
}
} // namespace

TEST_CASE("Angular-spectrum connections relayed through glass match between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][wave-relay]")
{
    // A spectral capture relays each path at its own wavelength, through glass whose index is evaluated there.
    const rr::ReferenceOpticalSpectrum spectrum =
        GENERATE(rr::ReferenceOpticalSpectrum::Monochromatic, rr::ReferenceOpticalSpectrum::Visible);
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::AngularSpectrum, spectrum);
}

TEST_CASE(
    "Bidirectional angular-spectrum connections beside glass relays match between CPU and GPU reference transport",
    "[renderer][gpu][reference-compute][wave-relay][wave-bidirectional]")
{
    // Light rays that meet glass first source no light vertex, so relays through glass stay with the camera strategies.
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::AngularSpectrum,
                                rr::ReferenceOpticalSpectrum::Monochromatic,
                                rr::ReferenceOpticalPathSampling::Bidirectional);
}

TEST_CASE("Light subpaths through glass relays match between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][wave-relay][wave-bidirectional][wave-light-subpaths]")
{
    // Light rays that meet glass first relay the emissive triangle's light segment to their first rough vertex.
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::AngularSpectrum,
                                rr::ReferenceOpticalSpectrum::Monochromatic,
                                rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths);
}

TEST_CASE("Light subpaths through smooth-conductor mirrors match between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][wave-relay][wave-bidirectional][wave-light-subpaths]")
{
    // Issue #2959 with #2953's mirrors: light rays that meet the smooth copper sphere first relay the emissive
    // triangle's light segment through its reflection, weighted by its Fresnel reflectance, as camera paths do.
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::AngularSpectrum,
                                rr::ReferenceOpticalSpectrum::Monochromatic,
                                rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths,
                                SphereSurfaces::GlassMirror);
}

TEST_CASE("UTD edge diffraction connections relayed through glass match between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][wave-relay]")
{
    const rr::ReferenceOpticalSpectrum spectrum =
        GENERATE(rr::ReferenceOpticalSpectrum::Monochromatic, rr::ReferenceOpticalSpectrum::Visible);
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::UtdEdgeDiffraction, spectrum);
}

TEST_CASE("Fraunhofer edge diffraction connections relayed through glass match between CPU and GPU reference "
          "transport",
          "[renderer][gpu][reference-compute][wave-relay]")
{
    const rr::ReferenceOpticalSpectrum spectrum =
        GENERATE(rr::ReferenceOpticalSpectrum::Monochromatic, rr::ReferenceOpticalSpectrum::Visible);
    CheckGlassRelayedConnection(rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction, spectrum);
}

namespace
{
/// A complex Fresnel integral.
struct FresnelIntegral final
{
    float64 Real = 0;
    float64 Imaginary = 0;
};
/// Integral of exp(-i pi t^2 / 2) from 0 to v, by composite Simpson quadrature; it shares no code with the operators.
FresnelIntegral IntegrateFresnelFromZero(float64 v)
{
    constexpr usize INTERVALS = 2000;
    const float64 step = v / static_cast<float64>(INTERVALS);
    float64 real = 0;
    float64 imaginary = 0;
    for (usize index = 0; index <= INTERVALS; ++index)
    {
        const float64 t = static_cast<float64>(index) * step;
        const float64 weight = index == 0 || index == INTERVALS ? 1 : (index % 2 == 1 ? 4 : 2);
        const float64 phase = math::kPi * t * t / 2;
        real += weight * math::Cos(phase);
        imaginary -= weight * math::Sin(phase);
    }
    return {real * step / 3, imaginary * step / 3};
}
/// A point source (z < 0), a receiver (z > 0) and the x positions of a slit's edges, which run along y at z = 0, at one
/// wavelength.
struct SlitConnection final
{
    math::Vector3d SourceWorld{};
    math::Vector3d ReceiverWorld{};
    float64 LowerEdgeWorld = 0;
    float64 UpperEdgeWorld = 0;
    float64 WavelengthWorld = 1;
};
/// Fresnel-Kirchhoff power, relative to the unobstructed field, behind an absorbing screen with the connection's
/// straight slit. Each edge's signed Fresnel number is 2 sqrt(excess / lambda), from the excess length of the shortest
/// path that touches it (Keller's law), and the slit field is (1 + i)/2 times the integral of exp(-i pi t^2 / 2)
/// between them.
float64 EvaluateFresnelKirchhoffSlitPower(const SlitConnection& connection)
{
    const math::Vector3d sourceWorld = connection.SourceWorld;
    const math::Vector3d receiverWorld = connection.ReceiverWorld;
    const float64 wavelengthWorld = connection.WavelengthWorld;
    const math::Vector3d deltaWorld = receiverWorld - sourceWorld;
    const float64 distanceWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    // The straight path crosses the screen at x = crossingWorld.
    const float64 crossingWorld = sourceWorld.X - sourceWorld.Z * deltaWorld.X / deltaWorld.Z;
    const auto computeFresnelNumber = [&](float64 edgeWorld) {
        const float64 sourceEdgeWorld =
            math::Sqrt((edgeWorld - sourceWorld.X) * (edgeWorld - sourceWorld.X) + sourceWorld.Z * sourceWorld.Z);
        const float64 edgeReceiverWorld = math::Sqrt((receiverWorld.X - edgeWorld) * (receiverWorld.X - edgeWorld) +
                                                     receiverWorld.Z * receiverWorld.Z);
        const float64 unfoldedWorld = sourceEdgeWorld + edgeReceiverWorld;
        const float64 heightWorld = receiverWorld.Y - sourceWorld.Y;
        const float64 excessWorld =
            math::Max(math::Sqrt(unfoldedWorld * unfoldedWorld + heightWorld * heightWorld) - distanceWorld, 0.0);
        const float64 magnitude = 2 * math::Sqrt(excessWorld / wavelengthWorld);
        return edgeWorld < crossingWorld ? -magnitude : magnitude;
    };
    const FresnelIntegral lower = IntegrateFresnelFromZero(computeFresnelNumber(connection.LowerEdgeWorld));
    const FresnelIntegral upper = IntegrateFresnelFromZero(computeFresnelNumber(connection.UpperEdgeWorld));
    const float64 real = upper.Real - lower.Real;
    const float64 imaginary = upper.Imaginary - lower.Imaginary;
    // |(1 + i)/2|^2 = 1/2.
    return (real * real + imaginary * imaginary) / 2;
}
} // namespace

TEST_CASE("A white-light slit's colour fringes match the analytic spectral integral",
          "[renderer][gpu][reference-compute][wave-spectral][wave-utd]")
{
    // Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF
    // 45(2), e70322 (2026), Section 3: diffraction is wavelength dependent, so a slit under white light separates
    // colours. A point light shines through a 10 cm slit onto a white diffuse wall; an orthographic camera between the
    // screen and the wall sees the fringes. The spectral UTD capture, divided by an unobstructed geometric capture,
    // estimates each pixel's sensor-weighted spectral integral of the Fresnel-Kirchhoff slit power.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    const math::Vector3 sourceWorld{0, 0, -0.5F};
    // Design-scale light: 5 mm at 550 nm keeps the fringes' phases exact in binary32 (render-graph-authoring.md, "UTD
    // edge diffraction connections"); the spectrum scales it from 3.45 mm to 7.09 mm.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    constexpr usize SLIT_QUAD_COUNT = 3;
    StaticArray<QuadItem, SLIT_QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[0].Model = format::MaterialModel::Diffuse;
    quads[0].BaseColor = {0.8F, 0.8F, 0.8F};
    for (usize side = 1; side < SLIT_QUAD_COUNT; ++side)
    {
        const float32 innerWorld = side == 1 ? -SLIT_HALF_WIDTH_WORLD : SLIT_HALF_WIDTH_WORLD;
        const float32 outerWorld = side == 1 ? -HALF_EXTENT_WORLD : HALF_EXTENT_WORLD;
        const float32 leftWorld = math::Min(innerWorld, outerWorld);
        const float32 rightWorld = math::Max(innerWorld, outerWorld);
        quads[side].CornersWorld = {{{leftWorld, -HALF_EXTENT_WORLD, 0},
                                     {leftWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, -HALF_EXTENT_WORLD, 0}}};
        quads[side].Model = format::MaterialModel::Diffuse;
        quads[side].BaseColor = {};
    }
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), SLIT_QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), SLIT_QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Point;
    light.Position = sourceWorld;
    light.Range = 20;
    light.Intensity = 9;
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 16;
    // Captures progress one sample of every pixel at a time, so rows add samples to a column cheaply on the GPU. The
    // CPU oracle and the GPU match sample for sample on the short capture; the tall GPU capture tightens the analytic
    // comparison.
    constexpr uint32 PARITY_ROWS = 4;
    constexpr uint32 ANALYTIC_ROWS = 64;
    constexpr uint32 SAMPLES = 1024;
    capture.Width = COLUMNS;
    capture.Height = PARITY_ROWS;
    capture.TargetSamples = SAMPLES;
    // One wall vertex: light reaches it only through the slit, and its continuation finds black screens and sky.
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 2281;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.Lights = &light;
    capture.LightCount = 1;
    // Clip x and y span +-0.18 m and +-0.0625 m of the wall; rays start at z = 0.3, past the screen, and run along +z.
    // The columns cross the slit's image into the geometric shadow beyond x = 0.15 m. Their connections cross the
    // screen within 0.056 m of the axis, so at 380 nm both edges lie inside the 0.121 m Gaussian envelope that admits
    // UTD diffraction points.
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.18F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;
    rr::ReferenceCaptureDescription tall = capture;
    tall.Height = ANALYTIC_ROWS;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    Array<rr::ReferencePixel> converged;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureInfo convergedInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    Capture(gpu, tall, surface, converged, convergedInfo);
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(convergedInfo.InvalidContributions == 0);
    // CPU and GPU follow the same wavelengths and paths; binary32 device arithmetic keeps their means close.
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(comparison.MaximumRadiance <= 2e-3F);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    // The unobstructed wall under geometric transport: the spectral integral of a white light on a white wall is the
    // same flat RGB, without wavelength noise.
    StaticArray<QuadItem, 1> wall{{quads[0]}};
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, wall.GetData(), 1, cpu.Snapshot) == S::Ready);
    // Analytic reference per column, averaged over its rows: midpoint quadrature over the spectrum of the sensor
    // times the Fresnel-Kirchhoff slit power at the scaled wavelength. The same quadrature gives the deviation of the
    // capture's one-wavelength estimates, so the bound is four standard errors plus the UTD operator's agreement with
    // Fresnel-Kirchhoff diffraction (render-graph-authoring.md, "UTD edge diffraction connections").
    constexpr usize SPECTRUM_STEPS = 200;
    constexpr float64 STANDARD_ERRORS = 4;
    constexpr float64 OPERATOR_TOLERANCE = 0.02;
    constexpr float64 MINIMUM_TINT = 0.1;
    const float64 range = static_cast<float64>(rr::internal::SPECTRUM_WAVELENGTH_RANGE_NANOMETERS);
    const float64 step = range / static_cast<float64>(SPECTRUM_STEPS);
    const auto checkAgainstAnalytic = [&](const rr::ReferenceCaptureDescription& description,
                                          const Array<rr::ReferencePixel>& pixels,
                                          const char* name) {
        const uint32 rows = description.Height;
        CAPTURE(name, rows);
        rr::ReferenceCaptureDescription open = description;
        open.TargetSamples = 1;
        open.OpticalWavelengthWorld = 0;
        open.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
        open.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
        Array<rr::ReferencePixel> unobstructed;
        rr::ReferenceCaptureInfo unobstructedInfo;
        Capture(cpu, open, surface, unobstructed, unobstructedInfo);
        float64 largestTint = 0;
        float64 estimatedTintAtLargest = 0;
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            math::Vector3d expected{};
            math::Vector3d actual{};
            math::Vector3d meanSquares{};
            for (uint32 row = 0; row < rows; ++row)
            {
                const usize pixel = usize{row} * COLUMNS + column;
                const math::Vector3d receiverWorld{
                    (2 * (static_cast<float64>(column) + 0.5) / COLUMNS - 1) * static_cast<float64>(HALF_WIDTH_WORLD),
                    (1 - 2 * (static_cast<float64>(row) + 0.5) / rows) * static_cast<float64>(HALF_HEIGHT_WORLD),
                    static_cast<float64>(WALL_DEPTH_WORLD)};
                for (usize index = 0; index < SPECTRUM_STEPS; ++index)
                {
                    const float64 nanometers =
                        static_cast<float64>(rr::internal::SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS) +
                        (static_cast<float64>(index) + 0.5) * step;
                    const float64 power = EvaluateFresnelKirchhoffSlitPower(
                    {
                        .SourceWorld = {0, 0, static_cast<float64>(sourceWorld.Z)},
                        .ReceiverWorld = receiverWorld,
                        .LowerEdgeWorld = -static_cast<float64>(SLIT_HALF_WIDTH_WORLD),
                        .UpperEdgeWorld = static_cast<float64>(SLIT_HALF_WIDTH_WORLD),
                        .WavelengthWorld = static_cast<float64>(OPTICAL_WAVELENGTH_WORLD) * nanometers /
                                           LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS,
                    });
                    const math::Vector3 sensitivity =
                        rr::internal::EvaluateSensorSensitivity(static_cast<float32>(nanometers));
                    const math::Vector3d weight{static_cast<float64>(sensitivity.X),
                                                static_cast<float64>(sensitivity.Y),
                                                static_cast<float64>(sensitivity.Z)};
                    expected = expected + weight * (power * step / rows);
                    // The capture's one-sample estimate is range * sensitivity * power at a uniform wavelength.
                    meanSquares =
                        meanSquares + math::Vector3d{weight.X * weight.X, weight.Y * weight.Y, weight.Z * weight.Z} *
                                          (range * power * power * step / rows);
                }
                const math::Vector3 normalization = unobstructed[pixel].Radiance;
                REQUIRE(normalization.X > 0);
                REQUIRE(normalization.Y > 0);
                REQUIRE(normalization.Z > 0);
                REQUIRE(pixels[pixel].Samples == description.TargetSamples);
                actual = actual + math::Vector3d{static_cast<float64>(pixels[pixel].Radiance.X / normalization.X),
                                                 static_cast<float64>(pixels[pixel].Radiance.Y / normalization.Y),
                                                 static_cast<float64>(pixels[pixel].Radiance.Z / normalization.Z)} *
                                      (1.0 / rows);
            }
            // The rows' spread about the column mean only enlarges this deviation, keeping the bound conservative.
            const float64 standardErrorScale =
                STANDARD_ERRORS / math::Sqrt(static_cast<float64>(description.TargetSamples) * rows);
            const math::Vector3d bound =
                math::Vector3d{math::Sqrt(math::Max(meanSquares.X - expected.X * expected.X, 0.0)),
                               math::Sqrt(math::Max(meanSquares.Y - expected.Y * expected.Y, 0.0)),
                               math::Sqrt(math::Max(meanSquares.Z - expected.Z * expected.Z, 0.0))} *
                    standardErrorScale +
                math::Vector3d{OPERATOR_TOLERANCE, OPERATOR_TOLERANCE, OPERATOR_TOLERANCE};
            INFO("column " << column << " analytic " << expected.X << "," << expected.Y << "," << expected.Z
                           << " estimated " << actual.X << "," << actual.Y << "," << actual.Z << " bound " << bound.X
                           << "," << bound.Y << "," << bound.Z);
            CHECK(math::Abs(actual.X - expected.X) <= bound.X);
            CHECK(math::Abs(actual.Y - expected.Y) <= bound.Y);
            CHECK(math::Abs(actual.Z - expected.Z) <= bound.Z);
            if (math::Abs(expected.X - expected.Z) > math::Abs(largestTint))
            {
                largestTint = expected.X - expected.Z;
                estimatedTintAtLargest = actual.X - actual.Z;
            }
        }
        // The fixture separates colours: red and blue differ by more than a tenth of the unobstructed power at some
        // column, and the capture reproduces the sign of that fringe's tint.
        CAPTURE(largestTint, estimatedTintAtLargest);
        CHECK(math::Abs(largestTint) > MINIMUM_TINT);
        CHECK(largestTint * estimatedTintAtLargest > 0);
    };
    checkAgainstAnalytic(capture, oracle, "CPU oracle");
    checkAgainstAnalytic(tall, converged, "GPU compute");
}

TEST_CASE("A directional light's slit fringes match plane-wave Fresnel diffraction on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-distant]")
{
    // A directional light shines along +z through a 10 cm slit at z = 0 onto a white diffuse wall 1 m behind it; an
    // orthographic camera between the screen and the wall sees the fringes. The light connects from its virtual source
    // plane beyond the scene (render-graph-authoring.md, "Distant and environment emission"). The UTD operator takes
    // the plane wave itself, so each pixel divided by an unobstructed geometric capture is the Fresnel-Kirchhoff
    // plane-wave slit power, with edge Fresnel numbers (x_edge - x) sqrt(2 / (lambda d)). Every operator's CPU oracle
    // and GPU compute captures match.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    constexpr usize SLIT_QUAD_COUNT = 3;
    StaticArray<QuadItem, SLIT_QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[0].Model = format::MaterialModel::Diffuse;
    quads[0].BaseColor = {0.8F, 0.8F, 0.8F};
    for (usize side = 1; side < SLIT_QUAD_COUNT; ++side)
    {
        const float32 innerWorld = side == 1 ? -SLIT_HALF_WIDTH_WORLD : SLIT_HALF_WIDTH_WORLD;
        const float32 outerWorld = side == 1 ? -HALF_EXTENT_WORLD : HALF_EXTENT_WORLD;
        const float32 leftWorld = math::Min(innerWorld, outerWorld);
        const float32 rightWorld = math::Max(innerWorld, outerWorld);
        quads[side].CornersWorld = {{{leftWorld, -HALF_EXTENT_WORLD, 0},
                                     {leftWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, -HALF_EXTENT_WORLD, 0}}};
        quads[side].Model = format::MaterialModel::Diffuse;
        quads[side].BaseColor = {};
    }
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), SLIT_QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), SLIT_QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = {0, 0, 1};
    light.Intensity = 3;
    rr::ReferenceCaptureDescription capture;
    // An odd column count keeps every receiver off the slit edges' shadow boundaries at x = +-0.05 m, where the
    // half-turn of an edge through the axis depends on binary32 rounding.
    constexpr uint32 COLUMNS = 25;
    constexpr uint32 ROWS = 2;
    // Centred rays and one wall vertex lit by one delta light: every sample of a pixel is the same path.
    constexpr uint32 SAMPLES = 2;
    capture.Width = COLUMNS;
    capture.Height = ROWS;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 2283;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.Lights = &light;
    capture.LightCount = 1;
    // Clip x spans +-0.24 m of the wall: the slit's image and its first fringes into the geometric shadow.
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.24F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    rr::ReferenceCaptureDescription open = capture;
    open.OpticalWavelengthWorld = 0;
    StaticArray<QuadItem, 1> wall{{quads[0]}};
    Session classical;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, classical) == S::Ready);
    REQUIRE(classical.Renderer.Release(classical.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(classical.Renderer, classical.Program, wall.GetData(), 1, classical.Snapshot) ==
            S::Ready);
    Array<rr::ReferencePixel> unobstructed;
    rr::ReferenceCaptureInfo unobstructedInfo;
    Capture(classical, open, surface, unobstructed, unobstructedInfo);
    REQUIRE(unobstructedInfo.InvalidContributions == 0);
    // UTD's incident-term coefficient against Fresnel-Kirchhoff on a slit, as for the operator's own slit check
    // (wave_distant_source_tests.cpp), and float32 GPU geometry against the float64 oracle.
    constexpr float64 ANALYTIC_POWER_TOLERANCE = 0.02;
    constexpr float32 PARITY_TOLERANCE = 1e-3F;
    constexpr float64 MINIMUM_FRINGE_CONTRAST = 0.3;
    const float64 fresnelScale =
        math::Sqrt(2 / (static_cast<float64>(OPTICAL_WAVELENGTH_WORLD) * static_cast<float64>(WALL_DEPTH_WORLD)));
    for (const rr::ReferenceOpticalConnection connection :
         StaticArray<rr::ReferenceOpticalConnection, 3>{{rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
                                                         rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
                                                         rr::ReferenceOpticalConnection::AngularSpectrum}})
    {
        CAPTURE(static_cast<uint32>(connection));
        capture.OpticalConnection = connection;
        Array<rr::ReferencePixel> oracle;
        Array<rr::ReferencePixel> compute;
        rr::ReferenceCaptureInfo oracleInfo;
        rr::ReferenceCaptureInfo computeInfo;
        Capture(cpu, capture, surface, oracle, oracleInfo);
        Capture(gpu, capture, surface, compute, computeInfo);
        CHECK(oracleInfo.InvalidContributions == 0);
        CHECK(computeInfo.InvalidContributions == 0);
        CHECK(computeInfo.VisibilityQueries == oracleInfo.VisibilityQueries);
        const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
        CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
        CHECK(comparison.MaximumRadiance <= PARITY_TOLERANCE);
        if (connection != rr::ReferenceOpticalConnection::UtdEdgeDiffraction)
        {
            continue;
        }
        float64 brightest = 0;
        float64 darkest = 1;
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            const float64 receiverX =
                (2 * (static_cast<float64>(column) + 0.5) / COLUMNS - 1) * static_cast<float64>(HALF_WIDTH_WORLD);
            const FresnelIntegral lower =
                IntegrateFresnelFromZero((-static_cast<float64>(SLIT_HALF_WIDTH_WORLD) - receiverX) * fresnelScale);
            const FresnelIntegral upper =
                IntegrateFresnelFromZero((static_cast<float64>(SLIT_HALF_WIDTH_WORLD) - receiverX) * fresnelScale);
            const float64 real = upper.Real - lower.Real;
            const float64 imaginary = upper.Imaginary - lower.Imaginary;
            const float64 expected = (real * real + imaginary * imaginary) / 2;
            for (uint32 row = 0; row < ROWS; ++row)
            {
                const usize pixel = usize{row} * COLUMNS + column;
                const float32 normalization = unobstructed[pixel].Radiance.X;
                REQUIRE(normalization > 0);
                const float64 actual = static_cast<float64>(oracle[pixel].Radiance.X / normalization);
                INFO("column " << column << " x " << receiverX << " analytic " << expected << " estimated " << actual);
                CHECK(math::Abs(actual - expected) <= ANALYTIC_POWER_TOLERANCE);
                if (row == 0 && math::Abs(receiverX) < static_cast<float64>(SLIT_HALF_WIDTH_WORLD))
                {
                    brightest = math::Max(brightest, actual);
                    darkest = math::Min(darkest, actual);
                }
            }
        }
        // Inside the slit's image the plane wave forms Fresnel fringes; binary visibility would be flat.
        CHECK(brightest - darkest > MINIMUM_FRINGE_CONTRAST);
    }
}

namespace
{
/// A receiver at ReceiverX, DistanceWorld behind a slit of half width HalfWidthWorld, under a Gaussian Schell-model
/// field of coherence width WidthWorld.
struct GaussianSchellSlit final
{
    float64 ReceiverX = 0;
    float64 HalfWidthWorld = 0;
    float64 DistanceWorld = 0;
    float64 WidthWorld = 0;
    float64 WavelengthWorld = 0;
};
/// Plane-wave power behind `slit`: (1 / (lambda d)) times the double integral over the slit
/// of the degree of coherence exp(-(s - t)^2 / (2 l^2)) and cos(k ((x - s)^2 - (x - t)^2) / (2 d)), by Simpson
/// quadrature. It propagates the field's mutual intensity directly, not the plane waves that the operators average.
float64 EvaluateGaussianSchellSlitPower(const GaussianSchellSlit& slit)
{
    const float64 receiverX = slit.ReceiverX;
    const float64 halfWidthWorld = slit.HalfWidthWorld;
    const float64 distanceWorld = slit.DistanceWorld;
    const float64 widthWorld = slit.WidthWorld;
    const float64 wavelengthWorld = slit.WavelengthWorld;
    constexpr usize INTERVALS = 256;
    const float64 step = 2 * halfWidthWorld / static_cast<float64>(INTERVALS);
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    const auto weightOf = [](usize index) {
        return index == 0 || index == INTERVALS ? 1.0 : (index % 2 == 1 ? 4.0 : 2.0);
    };
    float64 sum = 0;
    for (usize first = 0; first <= INTERVALS; ++first)
    {
        const float64 s = -halfWidthWorld + static_cast<float64>(first) * step;
        for (usize second = 0; second <= INTERVALS; ++second)
        {
            const float64 t = -halfWidthWorld + static_cast<float64>(second) * step;
            const float64 coherence = math::Exp(-(s - t) * (s - t) / (2 * widthWorld * widthWorld));
            const float64 phase = wavenumber * ((receiverX - s) * (receiverX - s) - (receiverX - t) * (receiverX - t)) /
                                  (2 * distanceWorld);
            sum += weightOf(first) * weightOf(second) * coherence * math::Cos(phase);
        }
    }
    return sum * step * step / 9 / (wavelengthWorld * distanceWorld);
}
} // namespace

TEST_CASE("Distant lights with a declared coherence width blur slit fringes as the Gaussian Schell-model predicts on "
          "CPU and GPU",
          "[renderer][gpu][reference-compute][wave-distant]")
{
    // The slit scene of the coherent case above: a 10 cm slit at z = 0, a white wall 1 m behind it and a 5 mm design
    // wavelength. A directional light that declares a 4 cm coherence width is a Gaussian Schell-model field; each
    // connection evaluates one plane wave of its ensemble (render-graph-authoring.md, "Distant and environment
    // emission"). CPU oracle and GPU compute draw the same tilts. The UTD capture matches the slit power that the
    // field's mutual intensity predicts, and its fringes keep less contrast than the coherent light's. The environment
    // with a declared width runs the same draws through next-event estimation.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    constexpr float32 COHERENCE_WIDTH_WORLD = 0.04F;
    constexpr usize SLIT_QUAD_COUNT = 3;
    StaticArray<QuadItem, SLIT_QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[0].Model = format::MaterialModel::Diffuse;
    quads[0].BaseColor = {0.8F, 0.8F, 0.8F};
    for (usize side = 1; side < SLIT_QUAD_COUNT; ++side)
    {
        const float32 innerWorld = side == 1 ? -SLIT_HALF_WIDTH_WORLD : SLIT_HALF_WIDTH_WORLD;
        const float32 outerWorld = side == 1 ? -HALF_EXTENT_WORLD : HALF_EXTENT_WORLD;
        const float32 leftWorld = math::Min(innerWorld, outerWorld);
        const float32 rightWorld = math::Max(innerWorld, outerWorld);
        quads[side].CornersWorld = {{{leftWorld, -HALF_EXTENT_WORLD, 0},
                                     {leftWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, HALF_EXTENT_WORLD, 0},
                                     {rightWorld, -HALF_EXTENT_WORLD, 0}}};
        quads[side].Model = format::MaterialModel::Diffuse;
        quads[side].BaseColor = {};
    }
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), SLIT_QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), SLIT_QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = {0, 0, 1};
    light.Intensity = 3;
    light.CoherenceWidthMeters = COHERENCE_WIDTH_WORLD;
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 25;
    // Rows see the same wall points, so each row is an independent estimate of its column's power.
    constexpr uint32 ROWS = 8;
    constexpr uint32 SAMPLES = 64;
    capture.Width = COLUMNS;
    capture.Height = ROWS;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 2283;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.Lights = &light;
    capture.LightCount = 1;
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.24F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    // The paraxial model rejects widths below the wavelength, for a light and for the environment.
    {
        rr::DirectLight narrow = light;
        narrow.CoherenceWidthMeters = OPTICAL_WAVELENGTH_WORLD * 0.5F;
        rr::ReferenceCaptureDescription rejected = capture;
        rejected.Lights = &narrow;
        rr::ReferenceCapture attempt;
        CHECK(cpu.Renderer.BeginReferenceCapture(cpu.Snapshot, rejected, attempt) == S::InvalidDescription);
        rejected.Lights = &light;
        rejected.EnvironmentCoherenceWidthMeters = OPTICAL_WAVELENGTH_WORLD * 0.5F;
        CHECK(cpu.Renderer.BeginReferenceCapture(cpu.Snapshot, rejected, attempt) == S::InvalidDescription);
    }
    rr::ReferenceCaptureDescription open = capture;
    open.OpticalWavelengthWorld = 0;
    open.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    open.TargetSamples = 1;
    StaticArray<QuadItem, 1> wall{{quads[0]}};
    Session classical;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, classical) == S::Ready);
    REQUIRE(classical.Renderer.Release(classical.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(classical.Renderer, classical.Program, wall.GetData(), 1, classical.Snapshot) ==
            S::Ready);
    Array<rr::ReferencePixel> unobstructed;
    rr::ReferenceCaptureInfo unobstructedInfo;
    Capture(classical, open, surface, unobstructed, unobstructedInfo);
    REQUIRE(unobstructedInfo.InvalidContributions == 0);
    // CPU and GPU draw the same tilts, so only binary32 against float64 arithmetic separates them. Measured on an Apple
    // M5: at most 2.5e-6 (UTD), 1.8e-6 (Fraunhofer), 1.0e-6 (lattice) and 7.2e-7 (environment).
    constexpr float32 PARITY_TOLERANCE = 1e-4F;
    // UTD against Fresnel-Kirchhoff on a slit, as for the coherent capture, plus four standard errors of the rows.
    constexpr float64 ANALYTIC_POWER_TOLERANCE = 0.02;
    constexpr float64 STANDARD_ERRORS = 4;
    for (const rr::ReferenceOpticalConnection connection :
         StaticArray<rr::ReferenceOpticalConnection, 3>{{rr::ReferenceOpticalConnection::UtdEdgeDiffraction,
                                                         rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction,
                                                         rr::ReferenceOpticalConnection::AngularSpectrum}})
    {
        CAPTURE(static_cast<uint32>(connection));
        capture.OpticalConnection = connection;
        Array<rr::ReferencePixel> oracle;
        Array<rr::ReferencePixel> compute;
        rr::ReferenceCaptureInfo oracleInfo;
        rr::ReferenceCaptureInfo computeInfo;
        Capture(cpu, capture, surface, oracle, oracleInfo);
        Capture(gpu, capture, surface, compute, computeInfo);
        CHECK(oracleInfo.InvalidContributions == 0);
        CHECK(computeInfo.InvalidContributions == 0);
        CHECK(computeInfo.VisibilityQueries == oracleInfo.VisibilityQueries);
        const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
        UNSCOPED_INFO("coherence-width parity, operator " << static_cast<uint32>(connection) << ": maximum "
                                                          << comparison.MaximumRadiance << " mean "
                                                          << comparison.MeanAbsoluteRadianceError);
        CAPTURE(comparison.MaximumRadiance, comparison.MeanAbsoluteRadianceError);
        CHECK(comparison.MaximumRadiance <= PARITY_TOLERANCE);
        if (connection != rr::ReferenceOpticalConnection::UtdEdgeDiffraction)
        {
            continue;
        }
        // The coherent light's fringes, for the contrast comparison.
        rr::DirectLight coherentLight = light;
        coherentLight.CoherenceWidthMeters = 0;
        rr::ReferenceCaptureDescription coherentCapture = capture;
        coherentCapture.Lights = &coherentLight;
        coherentCapture.TargetSamples = 1;
        Array<rr::ReferencePixel> coherent;
        rr::ReferenceCaptureInfo coherentInfo;
        Capture(cpu, coherentCapture, surface, coherent, coherentInfo);
        float64 brightest = 0;
        float64 darkest = 2;
        float64 coherentBrightest = 0;
        float64 coherentDarkest = 2;
        float64 largestDifference = 0;
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            const float64 receiverX =
                (2 * (static_cast<float64>(column) + 0.5) / COLUMNS - 1) * static_cast<float64>(HALF_WIDTH_WORLD);
            const float64 expected = EvaluateGaussianSchellSlitPower(
            {
                .ReceiverX = receiverX,
                .HalfWidthWorld = static_cast<float64>(SLIT_HALF_WIDTH_WORLD),
                .DistanceWorld = static_cast<float64>(WALL_DEPTH_WORLD),
                .WidthWorld = static_cast<float64>(COHERENCE_WIDTH_WORLD),
                .WavelengthWorld = static_cast<float64>(OPTICAL_WAVELENGTH_WORLD),
            });
            float64 sum = 0;
            float64 squares = 0;
            for (uint32 row = 0; row < ROWS; ++row)
            {
                const usize pixel = usize{row} * COLUMNS + column;
                const float32 normalization = unobstructed[pixel].Radiance.X;
                REQUIRE(normalization > 0);
                const float64 value = static_cast<float64>(oracle[pixel].Radiance.X / normalization);
                sum += value;
                squares += value * value;
            }
            const float64 mean = sum / ROWS;
            const float64 standardError = math::Sqrt(math::Max(squares / ROWS - mean * mean, 0.0) / (ROWS - 1));
            const float64 coherentValue =
                static_cast<float64>(coherent[column].Radiance.X / unobstructed[column].Radiance.X);
            INFO("column " << column << " x " << receiverX << " analytic " << expected << " estimated " << mean
                           << " +- " << standardError << " coherent " << coherentValue);
            CHECK(math::Abs(mean - expected) <= ANALYTIC_POWER_TOLERANCE + STANDARD_ERRORS * standardError);
            largestDifference = math::Max(largestDifference, math::Abs(mean - expected));
            if (math::Abs(receiverX) < static_cast<float64>(SLIT_HALF_WIDTH_WORLD))
            {
                brightest = math::Max(brightest, mean);
                darkest = math::Min(darkest, mean);
                coherentBrightest = math::Max(coherentBrightest, coherentValue);
                coherentDarkest = math::Min(coherentDarkest, coherentValue);
            }
        }
        // The partially coherent fringes keep less than half the coherent contrast inside the slit's image.
        constexpr float64 CONTRAST_FRACTION = 0.5;
        CAPTURE(brightest - darkest, coherentBrightest - coherentDarkest);
        UNSCOPED_INFO("coherence-width slit: largest analytic difference "
                      << largestDifference << ", contrast " << brightest - darkest << " against coherent "
                      << coherentBrightest - coherentDarkest);
        CHECK(brightest - darkest < CONTRAST_FRACTION * (coherentBrightest - coherentDarkest));
    }
    // The environment with a declared width: next-event estimation draws each direction's tilt from the same
    // dimensions on both traversals.
    constexpr float32 ENVIRONMENT_RADIANCE = 0.5F;
    constexpr float32 ENVIRONMENT_PARITY_TOLERANCE = 1e-4F;
    rr::ReferenceCaptureDescription environment = capture;
    environment.Lights = nullptr;
    environment.LightCount = 0;
    environment.Environment = {ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE};
    environment.EnvironmentCoherenceWidthMeters = COHERENCE_WIDTH_WORLD;
    environment.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, environment, surface, oracle, oracleInfo);
    Capture(gpu, environment, surface, compute, computeInfo);
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    const Comparison comparison = Compare(oracle, compute, environment.TargetSamples);
    UNSCOPED_INFO("environment coherence-width parity: maximum " << comparison.MaximumRadiance << " mean "
                                                                 << comparison.MeanAbsoluteRadianceError);
    CAPTURE(comparison.MaximumRadiance, comparison.MeanAbsoluteRadianceError);
    CHECK(comparison.MaximumRadiance <= ENVIRONMENT_PARITY_TOLERANCE);
    CHECK(comparison.CpuMean.X > 0);
}

namespace
{
/// Paired comparison of two captures' indirect AOVs whose camera subpaths share their random addresses: the mean
/// difference of each column and of the image, with standard errors from the spread of the per-pixel differences.
/// Pixels are independent samples, so each error is that of the difference's mean; an unbiased pair of estimators of
/// one integral has zero expected difference everywhere.
struct PairedStatistics final
{
    Array<float64> ColumnDifferences;
    Array<float64> ColumnStandardErrors;
    float64 ImageDifference = 0;
    float64 ImageStandardError = 0;
    float64 ImageMean = 0;
};
/// Running sums of samples, for their mean and its standard error.
struct SampleSums final
{
    float64 Sum = 0;
    float64 Squares = 0;
    float64 Count = 0;
    void Add(float64 sample) noexcept
    {
        Sum += sample;
        Squares += sample * sample;
        Count += 1;
    }
    [[nodiscard]] float64 GetMean() const noexcept
    {
        return Sum / Count;
    }
    [[nodiscard]] float64 GetStandardError() const noexcept
    {
        const float64 mean = GetMean();
        return math::Sqrt(math::Max(Squares / Count - mean * mean, 0.0) / (Count - 1));
    }
};
/// Pixel columns and rows of a capture.
struct CaptureExtent final
{
    uint32 Columns = 0;
    uint32 Rows = 0;
};
/// The AOV that a paired comparison reads.
enum class PairedAov : uint8
{
    Direct,
    Indirect,
};
PairedStatistics ComputePairedIndirectStatistics(const Array<rr::ReferencePixel>& reference,
                                                 const Array<rr::ReferencePixel>& candidate,
                                                 CaptureExtent extent,
                                                 PairedAov aov = PairedAov::Indirect)
{
    const uint32 columns = extent.Columns;
    const uint32 rows = extent.Rows;
    // The channel sum: a white scene's channels follow one path, and the sum keeps every channel's bias visible.
    const auto getIndirect = [aov](const rr::ReferencePixel& pixel) {
        const math::Vector3 value = aov == PairedAov::Direct ? pixel.Direct : pixel.Indirect;
        return static_cast<float64>(value.X) + static_cast<float64>(value.Y) + static_cast<float64>(value.Z);
    };
    PairedStatistics result;
    SampleSums image;
    SampleSums referenceImage;
    for (uint32 column = 0; column < columns; ++column)
    {
        SampleSums differences;
        for (uint32 row = 0; row < rows; ++row)
        {
            const usize pixel = usize{row} * columns + column;
            const float64 difference = getIndirect(candidate[pixel]) - getIndirect(reference[pixel]);
            differences.Add(difference);
            image.Add(difference);
            referenceImage.Add(getIndirect(reference[pixel]));
        }
        REQUIRE(result.ColumnDifferences.TryAdd(differences.GetMean()) == true);
        REQUIRE(result.ColumnStandardErrors.TryAdd(differences.GetStandardError()) == true);
    }
    result.ImageDifference = image.GetMean();
    result.ImageStandardError = image.GetStandardError();
    result.ImageMean = referenceImage.GetMean();
    return result;
}
} // namespace

TEST_CASE("Bidirectional light-vertex connections estimate the camera-only integral through a diffracting slit",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-utd]")
{
    // The integral of render-graph-authoring.md, "Bidirectional optical connections": a small two-sided area light
    // shines through a 10 cm slit onto a white floor, which lights a white wall seen by an orthographic camera. Every
    // wall pixel's indirect light crosses the slit on its light segment, light -> floor, whose UTD connection
    // diffracts. Camera subpaths reach the floor by BSDF sampling and connect it to the light by next-event
    // estimation; the bidirectional capture also traces light rays through the slit to the floor and connects them to
    // the wall. Both estimate one declared integral: the paired differences of their indirect light have zero mean,
    // within four standard errors in every column and over the image, on the CPU oracle and on the GPU.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 FLOOR_HEIGHT_WORLD = -0.3F;
    constexpr float32 WHITE_ALBEDO = 0.8F;
    constexpr float32 LIGHT_DEPTH_WORLD = -0.2F;
    constexpr float32 LIGHT_HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 LIGHT_RADIANCE = 200;
    constexpr usize QUAD_COUNT = 5;
    StaticArray<QuadItem, QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[1].CornersWorld = {{{-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0},
                              {-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0}}};
    for (usize index = 0; index < 2; ++index)
    {
        quads[index].Model = format::MaterialModel::Diffuse;
        quads[index].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
    }
    // A black screen with a vertical slit at z = 0.
    for (usize side = 0; side < 2; ++side)
    {
        const float32 innerWorld = side == 0 ? -SLIT_HALF_WIDTH_WORLD : SLIT_HALF_WIDTH_WORLD;
        const float32 outerWorld = side == 0 ? -HALF_EXTENT_WORLD : HALF_EXTENT_WORLD;
        const float32 leftWorld = math::Min(innerWorld, outerWorld);
        const float32 rightWorld = math::Max(innerWorld, outerWorld);
        QuadItem& screen = quads[2 + side];
        screen.CornersWorld = {{{leftWorld, -HALF_EXTENT_WORLD, 0},
                                {leftWorld, HALF_EXTENT_WORLD, 0},
                                {rightWorld, HALF_EXTENT_WORLD, 0},
                                {rightWorld, -HALF_EXTENT_WORLD, 0}}};
        screen.Model = format::MaterialModel::Diffuse;
        screen.BaseColor = {};
    }
    // The emitter faces the slit; it is two-sided, so light vertices also draw its far side.
    quads[4].CornersWorld = {{{-LIGHT_HALF_EXTENT_WORLD, -LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                              {-LIGHT_HALF_EXTENT_WORLD, LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                              {LIGHT_HALF_EXTENT_WORLD, LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                              {LIGHT_HALF_EXTENT_WORLD, -LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD}}};
    quads[4].Model = format::MaterialModel::Diffuse;
    quads[4].BaseColor = {};
    quads[4].Emission = {LIGHT_RADIANCE, LIGHT_RADIANCE, LIGHT_RADIANCE};
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 CPU_ROWS = 8;
    constexpr uint32 GPU_ROWS = 64;
    constexpr uint32 SAMPLES = 256;
    capture.Width = COLUMNS;
    capture.Height = CPU_ROWS;
    capture.TargetSamples = SAMPLES;
    // Two rough vertices: the wall, then the floor that the light segment ends on.
    capture.MaxDepth = 2;
    capture.RouletteDepth = 2;
    capture.Seed = 2283;
    capture.Environment = {};
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.18F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // Design scale, as in the white-light slit: the 5 mm wavelength keeps UTD fringe phases exact in binary32.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    rr::ReferenceCaptureDescription bidirectional = capture;
    bidirectional.OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional;
    constexpr float64 STANDARD_ERRORS = 4;
    const auto checkAgreement = [&](Session& inoutSession, uint32 rows, const char* name) {
        CAPTURE(name, rows);
        rr::ReferenceCaptureDescription cameraDescription = capture;
        rr::ReferenceCaptureDescription bidirectionalDescription = bidirectional;
        cameraDescription.Height = rows;
        bidirectionalDescription.Height = rows;
        Array<rr::ReferencePixel> cameraPixels;
        Array<rr::ReferencePixel> bidirectionalPixels;
        rr::ReferenceCaptureInfo cameraInfo;
        rr::ReferenceCaptureInfo bidirectionalInfo;
        Capture(inoutSession, cameraDescription, surface, cameraPixels, cameraInfo);
        Capture(inoutSession, bidirectionalDescription, surface, bidirectionalPixels, bidirectionalInfo);
        CHECK(cameraInfo.InvalidContributions == 0);
        CHECK(bidirectionalInfo.InvalidContributions == 0);
        // The light vertices traced light rays; next-event estimation at the wall, the first vertex, is unchanged.
        CAPTURE(cameraInfo.ClosestQueries, bidirectionalInfo.ClosestQueries);
        CHECK(bidirectionalInfo.ClosestQueries > cameraInfo.ClosestQueries);
        usize differingDirect = 0;
        for (usize pixel = 0; pixel < cameraPixels.GetSize(); ++pixel)
        {
            differingDirect +=
                AreBitsEqual(cameraPixels[pixel].Direct, bidirectionalPixels[pixel].Direct) == true ? 0 : 1;
        }
        CHECK(differingDirect == 0);
        const PairedStatistics statistics =
            ComputePairedIndirectStatistics(cameraPixels, bidirectionalPixels, { .Columns = COLUMNS, .Rows = rows });
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            INFO("column " << column << " difference " << statistics.ColumnDifferences[column] << " +- "
                           << statistics.ColumnStandardErrors[column]);
            CHECK(math::Abs(statistics.ColumnDifferences[column]) <=
                  STANDARD_ERRORS * statistics.ColumnStandardErrors[column]);
        }
        INFO("image indirect " << statistics.ImageMean << " difference " << statistics.ImageDifference << " +- "
                               << statistics.ImageStandardError);
        CHECK(statistics.ImageMean > 0);
        CHECK(math::Abs(statistics.ImageDifference) <= STANDARD_ERRORS * statistics.ImageStandardError);
        return bidirectionalPixels;
    };
    const Array<rr::ReferencePixel> oracle = checkAgreement(cpu, CPU_ROWS, "CPU oracle");
    // The GPU follows the CPU oracle's samples and paths on the short capture.
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureDescription parity = bidirectional;
    parity.Height = CPU_ROWS;
    Capture(gpu, parity, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, parity.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(comparison.MaximumRadiance <= 2e-3F);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    static_cast<void>(checkAgreement(gpu, GPU_ROWS, "GPU compute"));
}

TEST_CASE("Light subpaths estimate the camera-only integral beside and through glass",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-light-subpaths][wave-relay][wave-utd]")
{
    // Issue #2959, render-graph-authoring.md, "Bidirectional optical connections": a small two-sided area light hangs
    // between a white ceiling and a thin glass sheet above a white floor, in front of a white wall that an orthographic
    // camera sees. The floor under the sheet receives the light only through the glass: the camera reaches the light
    // there by BSDF sampling through the sheet and relays its UTD connection back, and a light subpath reaches the
    // floor through the same sheet. Light also reaches the wall over several rough bounces, which light subpaths with
    // more than one rough vertex sample. Camera subpaths, one-vertex light subpaths and light subpaths of every length
    // estimate one declared integral: the paired differences of their indirect light have zero mean, within four
    // standard errors in every column and over the image, on the CPU oracle and on the GPU, and the GPU follows the
    // oracle's samples. Repeated captures then report each estimator's per-pixel variance.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 FLOOR_HEIGHT_WORLD = -0.4F;
    constexpr float32 CEILING_HEIGHT_WORLD = 0.5F;
    constexpr float32 SHEET_HEIGHT_WORLD = 0;
    constexpr float32 SHEET_HALF_WIDTH_WORLD = 0.4F;
    constexpr float32 SHEET_NEAR_WORLD = 0.2F;
    constexpr float32 SHEET_FAR_WORLD = 0.8F;
    // Every light connection spans at least 20 cm, beyond the 32 design wavelengths an optical connection needs.
    constexpr float32 WHITE_ALBEDO = 0.8F;
    constexpr float32 LIGHT_HEIGHT_WORLD = 0.2F;
    constexpr float32 LIGHT_CENTRE_DEPTH_WORLD = 0.5F;
    constexpr float32 LIGHT_HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 LIGHT_RADIANCE = 200;
    constexpr usize QUAD_COUNT = 5;
    StaticArray<QuadItem, QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[1].CornersWorld = {{{-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0},
                              {-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0}}};
    quads[2].CornersWorld = {{{-HALF_EXTENT_WORLD, CEILING_HEIGHT_WORLD, 0},
                              {HALF_EXTENT_WORLD, CEILING_HEIGHT_WORLD, 0},
                              {HALF_EXTENT_WORLD, CEILING_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, CEILING_HEIGHT_WORLD, WALL_DEPTH_WORLD}}};
    for (usize index = 0; index < 3; ++index)
    {
        quads[index].Model = format::MaterialModel::Diffuse;
        quads[index].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
    }
    quads[3].CornersWorld = {{{-SHEET_HALF_WIDTH_WORLD, SHEET_HEIGHT_WORLD, SHEET_NEAR_WORLD},
                              {-SHEET_HALF_WIDTH_WORLD, SHEET_HEIGHT_WORLD, SHEET_FAR_WORLD},
                              {SHEET_HALF_WIDTH_WORLD, SHEET_HEIGHT_WORLD, SHEET_FAR_WORLD},
                              {SHEET_HALF_WIDTH_WORLD, SHEET_HEIGHT_WORLD, SHEET_NEAR_WORLD}}};
    quads[3].Model = format::MaterialModel::ThinDielectric;
    // The emitter faces the sheet; it is two-sided, so it also lights the ceiling.
    quads[4].CornersWorld = {
        {{-LIGHT_HALF_EXTENT_WORLD, LIGHT_HEIGHT_WORLD, LIGHT_CENTRE_DEPTH_WORLD - LIGHT_HALF_EXTENT_WORLD},
         {-LIGHT_HALF_EXTENT_WORLD, LIGHT_HEIGHT_WORLD, LIGHT_CENTRE_DEPTH_WORLD + LIGHT_HALF_EXTENT_WORLD},
         {LIGHT_HALF_EXTENT_WORLD, LIGHT_HEIGHT_WORLD, LIGHT_CENTRE_DEPTH_WORLD + LIGHT_HALF_EXTENT_WORLD},
         {LIGHT_HALF_EXTENT_WORLD, LIGHT_HEIGHT_WORLD, LIGHT_CENTRE_DEPTH_WORLD - LIGHT_HALF_EXTENT_WORLD}}};
    quads[4].Model = format::MaterialModel::Diffuse;
    quads[4].BaseColor = {};
    quads[4].Emission = {LIGHT_RADIANCE, LIGHT_RADIANCE, LIGHT_RADIANCE};
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 CPU_ROWS = 8;
    constexpr uint32 GPU_ROWS = 64;
    constexpr uint32 SAMPLES = 256;
    // The CPU oracle's captures stay within the capture deadline on a loaded host: 128 samples of the light subpaths
    // took the whole minute at a load average of 270. The agreement bounds are in standard errors of these samples.
    constexpr uint32 CPU_SAMPLES = 64;
    capture.Width = COLUMNS;
    capture.Height = CPU_ROWS;
    capture.TargetSamples = SAMPLES;
    // Up to four surface vertices: the wall, then up to three rough or glass vertices before the light.
    capture.MaxDepth = 4;
    capture.RouletteDepth = 4;
    capture.Seed = 2959;
    capture.Environment = {};
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.18F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // Design scale, as in the bidirectional slit: the 5 mm wavelength keeps UTD fringe phases exact in binary32.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    rr::ReferenceCaptureDescription lightVertex = capture;
    lightVertex.OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional;
    rr::ReferenceCaptureDescription subpaths = capture;
    subpaths.OpticalPathSampling = rr::ReferenceOpticalPathSampling::BidirectionalLightSubpaths;
    constexpr float64 STANDARD_ERRORS = 4;
    const auto checkPair = [&](const Array<rr::ReferencePixel>& reference,
                               const Array<rr::ReferencePixel>& candidate,
                               uint32 rows,
                               const char* name) {
        CAPTURE(name);
        usize differingDirect = 0;
        for (usize pixel = 0; pixel < reference.GetSize(); ++pixel)
        {
            differingDirect += AreBitsEqual(reference[pixel].Direct, candidate[pixel].Direct) == true ? 0 : 1;
        }
        // Next-event estimation at the wall, the first vertex, has no light strategy to share its paths with.
        CHECK(differingDirect == 0);
        const PairedStatistics statistics =
            ComputePairedIndirectStatistics(reference, candidate, { .Columns = COLUMNS, .Rows = rows });
        // The camera strategies find the caustic through the sheet only rarely (their indirect variance is a hundred
        // times the light subpaths'), so a column's standard error is meaningful only on the long GPU capture: the
        // short CPU capture underestimated it in most columns of eight pixels. Its image bound and its parity with
        // the GPU stand for it.
        const bool shouldCheckColumns = rows != CPU_ROWS;
        for (uint32 column = 0; column < COLUMNS && shouldCheckColumns == true; ++column)
        {
            INFO("column " << column << " difference " << statistics.ColumnDifferences[column] << " +- "
                           << statistics.ColumnStandardErrors[column]);
            CHECK(math::Abs(statistics.ColumnDifferences[column]) <=
                  STANDARD_ERRORS * statistics.ColumnStandardErrors[column]);
        }
        WARN(name << ": image indirect " << statistics.ImageMean << " difference " << statistics.ImageDifference
                  << " +- " << statistics.ImageStandardError);
        CHECK(statistics.ImageMean > 0);
        CHECK(math::Abs(statistics.ImageDifference) <= STANDARD_ERRORS * statistics.ImageStandardError);
    };
    const auto checkAgreement = [&](Session& inoutSession, uint32 rows, const char* name) {
        CAPTURE(name, rows);
        rr::ReferenceCaptureDescription cameraDescription = capture;
        rr::ReferenceCaptureDescription lightVertexDescription = lightVertex;
        rr::ReferenceCaptureDescription subpathDescription = subpaths;
        const uint32 samples = rows == CPU_ROWS ? CPU_SAMPLES : SAMPLES;
        cameraDescription.Height = rows;
        lightVertexDescription.Height = rows;
        subpathDescription.Height = rows;
        cameraDescription.TargetSamples = samples;
        lightVertexDescription.TargetSamples = samples;
        subpathDescription.TargetSamples = samples;
        Array<rr::ReferencePixel> cameraPixels;
        Array<rr::ReferencePixel> lightVertexPixels;
        Array<rr::ReferencePixel> subpathPixels;
        rr::ReferenceCaptureInfo cameraInfo;
        rr::ReferenceCaptureInfo lightVertexInfo;
        rr::ReferenceCaptureInfo subpathInfo;
        {
            INFO("camera subpaths");
            Capture(inoutSession, cameraDescription, surface, cameraPixels, cameraInfo);
        }
        {
            INFO("light vertices");
            Capture(inoutSession, lightVertexDescription, surface, lightVertexPixels, lightVertexInfo);
        }
        {
            INFO("light subpaths");
            Capture(inoutSession, subpathDescription, surface, subpathPixels, subpathInfo);
        }
        CHECK(cameraInfo.InvalidContributions == 0);
        CHECK(lightVertexInfo.InvalidContributions == 0);
        CHECK(subpathInfo.InvalidContributions == 0);
        // Light subpaths continue past their first rough vertex and through the glass.
        CAPTURE(cameraInfo.ClosestQueries, lightVertexInfo.ClosestQueries, subpathInfo.ClosestQueries);
        CHECK(subpathInfo.ClosestQueries > lightVertexInfo.ClosestQueries);
        checkPair(cameraPixels, subpathPixels, rows, "camera subpaths against light subpaths");
        checkPair(lightVertexPixels, subpathPixels, rows, "light vertices against light subpaths");
        return subpathPixels;
    };
    // Light subpaths need an optical wavelength and estimate scalar transport only.
    {
        rr::ReferenceCapture attempt;
        rr::ReferenceCaptureDescription classical = subpaths;
        classical.OpticalWavelengthWorld = 0;
        CHECK(cpu.Renderer.BeginReferenceCapture(cpu.Snapshot, classical, attempt) == S::InvalidDescription);
        rr::ReferenceCaptureDescription polarimetric = subpaths;
        polarimetric.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        CHECK(cpu.Renderer.BeginReferenceCapture(cpu.Snapshot, polarimetric, attempt) == S::InvalidDescription);
        CHECK(gpu.Renderer.BeginReferenceCapture(gpu.Snapshot, polarimetric, attempt) == S::InvalidDescription);
    }
    const Array<rr::ReferencePixel> oracle = checkAgreement(cpu, CPU_ROWS, "CPU oracle");
    // The GPU follows the CPU oracle's samples and paths on the short capture.
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureDescription parity = subpaths;
    parity.Height = CPU_ROWS;
    parity.TargetSamples = CPU_SAMPLES;
    Capture(gpu, parity, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, parity.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(comparison.MaximumRadiance <= 2e-3F);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    static_cast<void>(checkAgreement(gpu, GPU_ROWS, "GPU compute"));
    // Variance: the per-pixel variance of the indirect light over independent seeds, averaged over the image.
    constexpr uint32 REPETITIONS = 8;
    constexpr uint32 REPETITION_SAMPLES = 32;
    const auto measure = [&](Session& inoutSession, uint32 rows, const rr::ReferenceCaptureDescription& description) {
        rr::ReferenceCaptureDescription repeated = description;
        repeated.Height = rows;
        repeated.TargetSamples = REPETITION_SAMPLES;
        const usize pixels = usize{COLUMNS} * rows;
        Array<float64> sums;
        Array<float64> squares;
        REQUIRE(sums.TryResize(pixels) == true);
        REQUIRE(squares.TryResize(pixels) == true);
        for (uint32 repetition = 0; repetition < REPETITIONS; ++repetition)
        {
            repeated.Seed = description.Seed + 1 + repetition;
            Array<rr::ReferencePixel> repeatedPixels;
            rr::ReferenceCaptureInfo info;
            Capture(inoutSession, repeated, surface, repeatedPixels, info);
            for (usize pixel = 0; pixel < pixels; ++pixel)
            {
                const math::Vector3 indirect = repeatedPixels[pixel].Indirect;
                const float64 value = static_cast<float64>(indirect.X) + static_cast<float64>(indirect.Y) +
                                      static_cast<float64>(indirect.Z);
                sums[pixel] += value;
                squares[pixel] += value * value;
            }
        }
        float64 variance = 0;
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            const float64 mean = sums[pixel] / REPETITIONS;
            variance += (squares[pixel] / REPETITIONS - mean * mean) * REPETITIONS / (REPETITIONS - 1);
        }
        return variance / static_cast<float64>(pixels);
    };
    const auto report = [&](Session& inoutSession, uint32 rows, const char* name) {
        const float64 cameraVariance = measure(inoutSession, rows, capture);
        const float64 lightVertexVariance = measure(inoutSession, rows, lightVertex);
        const float64 subpathVariance = measure(inoutSession, rows, subpaths);
        WARN(name << ", glass sheet, " << REPETITION_SAMPLES << " samples per pixel: indirect variance "
                  << cameraVariance << " with camera subpaths, " << lightVertexVariance << " with light vertices, "
                  << subpathVariance << " with light subpaths");
        CHECK(subpathVariance < cameraVariance);
    };
    report(cpu, CPU_ROWS, "CPU oracle");
    report(gpu, GPU_ROWS, "GPU compute");
}

TEST_CASE("Wave-aware light sampling estimates the classical integral through a double slit",
          "[renderer][gpu][reference-compute][wave-sampling][wave-utd]")
{
    // The integral of render-graph-authoring.md, "Wave-aware light sampling": a 4 cm two-sided area light shines
    // through two 4 cm slits 20 cm apart (tests/scenes/diffraction/double-slit.luscene.json at the same design
    // wavelength) onto a white wall seen by an orthographic camera. Every wall pixel's direct light is next-event
    // estimation's UTD connection through the slits, whose single-edge terms interfere across the extended light.
    // Classical and wave-aware light points estimate one declared integral: the paired differences of their direct
    // light have zero mean, within four standard errors in every column and over the image, on the CPU oracle and on
    // the GPU, and the GPU follows the oracle's wave-aware samples. Repeated captures with independent seeds then
    // report the variance of each estimator's pixels and the time it took.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 2;
    constexpr float32 SLIT_CENTRE_WORLD = 0.1F;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.02F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 WHITE_ALBEDO = 0.8F;
    constexpr float32 LIGHT_DEPTH_WORLD = -0.2F;
    constexpr float32 LIGHT_HALF_EXTENT_WORLD = 0.02F;
    constexpr float32 LIGHT_RADIANCE = 2000;
    constexpr usize SCREEN_QUADS = 3;
    constexpr usize QUAD_COUNT = SCREEN_QUADS + 2;
    StaticArray<QuadItem, QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[0].Model = format::MaterialModel::Diffuse;
    quads[0].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
    // A black screen at z = 0 with vertical slits at x = +-SLIT_CENTRE_WORLD: the two outer parts and the bar between.
    constexpr StaticArray<float32, SCREEN_QUADS> SCREEN_LEFT_WORLD{
        -HALF_EXTENT_WORLD,
        -SLIT_CENTRE_WORLD + SLIT_HALF_WIDTH_WORLD,
        SLIT_CENTRE_WORLD + SLIT_HALF_WIDTH_WORLD,
    };
    constexpr StaticArray<float32, SCREEN_QUADS> SCREEN_RIGHT_WORLD{
        -SLIT_CENTRE_WORLD - SLIT_HALF_WIDTH_WORLD,
        SLIT_CENTRE_WORLD - SLIT_HALF_WIDTH_WORLD,
        HALF_EXTENT_WORLD,
    };
    for (usize part = 0; part < SCREEN_QUADS; ++part)
    {
        QuadItem& screen = quads[1 + part];
        screen.CornersWorld = {{{SCREEN_LEFT_WORLD[part], -HALF_EXTENT_WORLD, 0},
                                {SCREEN_LEFT_WORLD[part], HALF_EXTENT_WORLD, 0},
                                {SCREEN_RIGHT_WORLD[part], HALF_EXTENT_WORLD, 0},
                                {SCREEN_RIGHT_WORLD[part], -HALF_EXTENT_WORLD, 0}}};
        screen.Model = format::MaterialModel::Diffuse;
        screen.BaseColor = {};
    }
    QuadItem& light = quads[QUAD_COUNT - 1];
    light.CornersWorld = {{{-LIGHT_HALF_EXTENT_WORLD, -LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                           {-LIGHT_HALF_EXTENT_WORLD, LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                           {LIGHT_HALF_EXTENT_WORLD, LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD},
                           {LIGHT_HALF_EXTENT_WORLD, -LIGHT_HALF_EXTENT_WORLD, LIGHT_DEPTH_WORLD}}};
    light.Model = format::MaterialModel::Diffuse;
    light.BaseColor = {};
    light.Emission = {LIGHT_RADIANCE, LIGHT_RADIANCE, LIGHT_RADIANCE};
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), QUAD_COUNT, gpu.Snapshot) == S::Ready);
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 CPU_ROWS = 8;
    constexpr uint32 GPU_ROWS = 64;
    constexpr uint32 SAMPLES = 256;
    capture.Width = COLUMNS;
    capture.Height = CPU_ROWS;
    capture.TargetSamples = SAMPLES;
    // One rough vertex, the wall: its direct light is the whole estimate.
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.Seed = 2280;
    capture.Environment = {};
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    // The wall across both slits' images and the first diffracted fringes beyond them.
    constexpr float32 HALF_WIDTH_WORLD = 0.8F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // The double slit's design wavelength, as in tests/scenes/diffraction.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    rr::ReferenceCaptureDescription wave = capture;
    wave.OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms;
    constexpr float64 STANDARD_ERRORS = 4;
    const auto checkAgreement = [&](Session& inoutSession, uint32 rows, const char* name) {
        CAPTURE(name, rows);
        rr::ReferenceCaptureDescription classicalDescription = capture;
        rr::ReferenceCaptureDescription waveDescription = wave;
        classicalDescription.Height = rows;
        waveDescription.Height = rows;
        Array<rr::ReferencePixel> classicalPixels;
        Array<rr::ReferencePixel> wavePixels;
        rr::ReferenceCaptureInfo classicalInfo;
        rr::ReferenceCaptureInfo waveInfo;
        Capture(inoutSession, classicalDescription, surface, classicalPixels, classicalInfo);
        Capture(inoutSession, waveDescription, surface, wavePixels, waveInfo);
        CHECK(classicalInfo.InvalidContributions == 0);
        CHECK(waveInfo.InvalidContributions == 0);
        usize differingDirect = 0;
        for (usize pixel = 0; pixel < classicalPixels.GetSize(); ++pixel)
        {
            differingDirect += AreBitsEqual(classicalPixels[pixel].Direct, wavePixels[pixel].Direct) == true ? 0 : 1;
        }
        // The wave-aware proposal moved light points.
        CHECK(differingDirect > 0);
        const PairedStatistics statistics = ComputePairedIndirectStatistics(classicalPixels,
                                                                            wavePixels,
                                                                            { .Columns = COLUMNS, .Rows = rows },
                                                                            PairedAov::Direct);
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            INFO("column " << column << " difference " << statistics.ColumnDifferences[column] << " +- "
                           << statistics.ColumnStandardErrors[column]);
            CHECK(math::Abs(statistics.ColumnDifferences[column]) <=
                  STANDARD_ERRORS * statistics.ColumnStandardErrors[column]);
        }
        INFO("image direct " << statistics.ImageMean << " difference " << statistics.ImageDifference << " +- "
                             << statistics.ImageStandardError);
        UNSCOPED_INFO(name << " wave-aware light sampling: image direct " << statistics.ImageMean << ", difference "
                           << statistics.ImageDifference << " +- " << statistics.ImageStandardError);
        CHECK(statistics.ImageMean > 0);
        CHECK(math::Abs(statistics.ImageDifference) <= STANDARD_ERRORS * statistics.ImageStandardError);
        return wavePixels;
    };
    const Array<rr::ReferencePixel> oracle = checkAgreement(cpu, CPU_ROWS, "CPU oracle");
    // The GPU follows the CPU oracle's wave-aware samples and paths on the short capture.
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureDescription parity = wave;
    parity.Height = CPU_ROWS;
    Capture(gpu, parity, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, parity.TargetSamples);
    UNSCOPED_INFO("wave-aware light sampling parity: maximum " << comparison.MaximumRadiance << " root mean square "
                                                               << math::Sqrt(comparison.SquaredRadiance));
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(computeInfo.InvalidContributions == 0);
    // The bidirectional slit's parity bounds, for an image of similar brightness.
    constexpr float32 PARITY_MAXIMUM = 2e-3F;
    constexpr float32 PARITY_ROOT_MEAN_SQUARE = 1e-3F;
    CHECK(comparison.MaximumRadiance <= PARITY_MAXIMUM);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= PARITY_ROOT_MEAN_SQUARE);
    static_cast<void>(checkAgreement(gpu, GPU_ROWS, "GPU compute"));
    // Variance and efficiency: the per-pixel variance of the direct light over independent seeds, averaged
    // over the image, and the time per capture.
    constexpr uint32 REPETITIONS = 8;
    constexpr uint32 REPETITION_SAMPLES = 32;
    const auto measure = [&](Session& inoutSession,
                             uint32 rows,
                             const rr::ReferenceCaptureDescription& description,
                             float64& outVariance,
                             float64& outSeconds) {
        rr::ReferenceCaptureDescription repeated = description;
        repeated.Height = rows;
        repeated.TargetSamples = REPETITION_SAMPLES;
        const usize pixels = usize{COLUMNS} * rows;
        Array<float64> sums;
        Array<float64> squares;
        REQUIRE(sums.TryResize(pixels) == true);
        REQUIRE(squares.TryResize(pixels) == true);
        uint64 elapsedTicks = 0;
        for (uint32 repetition = 0; repetition < REPETITIONS; ++repetition)
        {
            repeated.Seed = description.Seed + 1 + repetition;
            Array<rr::ReferencePixel> repeatedPixels;
            rr::ReferenceCaptureInfo info;
            const uint64 startedTicks = time::NowTicks();
            Capture(inoutSession, repeated, surface, repeatedPixels, info);
            elapsedTicks += time::NowTicks() - startedTicks;
            for (usize pixel = 0; pixel < pixels; ++pixel)
            {
                const math::Vector3 direct = repeatedPixels[pixel].Direct;
                const float64 value =
                    static_cast<float64>(direct.X) + static_cast<float64>(direct.Y) + static_cast<float64>(direct.Z);
                sums[pixel] += value;
                squares[pixel] += value * value;
            }
        }
        float64 variance = 0;
        for (usize pixel = 0; pixel < pixels; ++pixel)
        {
            const float64 mean = sums[pixel] / REPETITIONS;
            variance += (squares[pixel] / REPETITIONS - mean * mean) * REPETITIONS / (REPETITIONS - 1);
        }
        outVariance = variance / static_cast<float64>(pixels);
        outSeconds =
            static_cast<float64>(elapsedTicks) / static_cast<float64>(time::NANOSECONDS_PER_SECOND) / REPETITIONS;
    };
    const auto report = [&](Session& inoutSession, uint32 rows, const char* name) {
        float64 classicalVariance = 0;
        float64 classicalSeconds = 0;
        float64 waveVariance = 0;
        float64 waveSeconds = 0;
        measure(inoutSession, rows, capture, classicalVariance, classicalSeconds);
        measure(inoutSession, rows, wave, waveVariance, waveSeconds);
        UNSCOPED_INFO(name << ", double slit, " << REPETITION_SAMPLES << " samples per pixel: classical variance "
                           << classicalVariance << " in " << classicalSeconds << " s, wave-aware variance "
                           << waveVariance << " in " << waveSeconds << " s; variance ratio "
                           << classicalVariance / waveVariance << ", efficiency ratio "
                           << classicalVariance * classicalSeconds / (waveVariance * waveSeconds));
        CHECK(waveVariance < classicalVariance);
    };
    report(cpu, CPU_ROWS, "CPU oracle");
    report(gpu, GPU_ROWS, "GPU compute");

    // Issue #2282: polarization keeps the estimate unbiased. A glossy metal wall seen between a polarizer on the
    // light and a diagonal analyzer makes each light point's measured fraction depend on its half vector; it
    // multiplies the integrand, and both proposals still divide by their own densities.
    quads[0].Model = format::MaterialModel::MetallicRoughness;
    quads[0].Metallic = 1;
    quads[0].Roughness = 0.5F;
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(
            BuildQuadSnapshot(session->Renderer, session->Program, quads.GetData(), QUAD_COUNT, session->Snapshot) ==
            S::Ready);
    }
    capture.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
    capture.HasOpticalLightPolarizer = true;
    capture.OpticalLightPolarizerAxisWorld = {1, 0, 0};
    capture.HasOpticalAnalyzer = true;
    capture.OpticalAnalyzerAxisWorld = {1, 1, 0};
    wave = capture;
    wave.OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms;
    static_cast<void>(checkAgreement(cpu, CPU_ROWS, "CPU oracle, polarimetric glossy wall"));
    static_cast<void>(checkAgreement(gpu, GPU_ROWS, "GPU compute, polarimetric glossy wall"));
}

TEST_CASE("Distant light subpaths estimate the camera-only integral through a diffracting slit",
          "[renderer][gpu][reference-compute][wave-bidirectional][wave-distant][wave-utd]")
{
    // The integral of render-graph-authoring.md, "Distant and environment emission": a directional light with a small
    // disk, or a constant environment, shines through a 10 cm slit onto a white floor, which lights a white wall seen
    // by an orthographic camera. Camera subpaths reach the floor by BSDF sampling and connect it to the light by
    // next-event estimation from its virtual source plane; the bidirectional capture also starts light rays on the
    // light disk across each sampled direction, lands them on the floor and connects them to the wall. The scene is
    // small, so the disk's area density on the floor is comparable with the wall's BSDF density there and both
    // strategies carry weight. The paired differences of the indirect light have zero mean, within four standard
    // errors in every column and over the image, on the CPU oracle and on the GPU.
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    const bool isEnvironment = GENERATE(false, true);
    CAPTURE(isEnvironment);
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    namespace format = ludus::content::scene_format;
    constexpr float32 HALF_EXTENT_WORLD = 0.5F;
    constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
    constexpr float32 WALL_DEPTH_WORLD = 1;
    constexpr float32 FLOOR_HEIGHT_WORLD = -0.3F;
    constexpr float32 WHITE_ALBEDO = 0.8F;
    constexpr usize QUAD_COUNT = 4;
    StaticArray<QuadItem, QUAD_COUNT> quads{};
    quads[0].CornersWorld = {{{-HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {-HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, HALF_EXTENT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, -HALF_EXTENT_WORLD, WALL_DEPTH_WORLD}}};
    quads[1].CornersWorld = {{{-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0},
                              {-HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, WALL_DEPTH_WORLD},
                              {HALF_EXTENT_WORLD, FLOOR_HEIGHT_WORLD, 0}}};
    for (usize index = 0; index < 2; ++index)
    {
        quads[index].Model = format::MaterialModel::Diffuse;
        quads[index].BaseColor = {WHITE_ALBEDO, WHITE_ALBEDO, WHITE_ALBEDO};
    }
    // A black screen with a vertical slit at z = 0.
    for (usize side = 0; side < 2; ++side)
    {
        const float32 innerWorld = side == 0 ? -SLIT_HALF_WIDTH_WORLD : SLIT_HALF_WIDTH_WORLD;
        const float32 outerWorld = side == 0 ? -HALF_EXTENT_WORLD : HALF_EXTENT_WORLD;
        const float32 leftWorld = math::Min(innerWorld, outerWorld);
        const float32 rightWorld = math::Max(innerWorld, outerWorld);
        QuadItem& screen = quads[2 + side];
        screen.CornersWorld = {{{leftWorld, -HALF_EXTENT_WORLD, 0},
                                {leftWorld, HALF_EXTENT_WORLD, 0},
                                {rightWorld, HALF_EXTENT_WORLD, 0},
                                {rightWorld, -HALF_EXTENT_WORLD, 0}}};
        screen.Model = format::MaterialModel::Diffuse;
        screen.BaseColor = {};
    }
    REQUIRE(cpu.Renderer.Release(cpu.Snapshot) == S::Ready);
    REQUIRE(gpu.Renderer.Release(gpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(cpu.Renderer, cpu.Program, quads.GetData(), QUAD_COUNT, cpu.Snapshot) == S::Ready);
    REQUIRE(BuildQuadSnapshot(gpu.Renderer, gpu.Program, quads.GetData(), QUAD_COUNT, gpu.Snapshot) == S::Ready);
    // The light travels along +z and down through the slit onto the floor, which it reaches for z in [0, 1].
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = {0, -0.6F, 0.8F};
    light.Intensity = 3;
    constexpr float32 SUN_DISK_RADIUS_RADIANS = 0.05F;
    light.AngularRadiusRadians = SUN_DISK_RADIUS_RADIANS;
    constexpr float32 ENVIRONMENT_RADIANCE = 0.5F;
    rr::ReferenceCaptureDescription capture;
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 CPU_ROWS = 8;
    constexpr uint32 GPU_ROWS = 64;
    constexpr uint32 SAMPLES = 256;
    capture.Width = COLUMNS;
    capture.Height = CPU_ROWS;
    capture.TargetSamples = SAMPLES;
    // Two rough vertices: the wall, then the floor that the light segment ends on.
    capture.MaxDepth = 2;
    capture.RouletteDepth = 2;
    capture.Seed = 2283;
    capture.Environment = isEnvironment == true
                              ? math::Vector3{ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE}
                              : math::Vector3{};
    capture.Lights = isEnvironment == true ? nullptr : &light;
    capture.LightCount = isEnvironment == true ? 0 : 1;
    constexpr float32 CAMERA_DEPTH_WORLD = 0.3F;
    constexpr float32 HALF_WIDTH_WORLD = 0.18F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.0625F;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // Design scale, as in the finite-light slit: the 5 mm wavelength keeps UTD fringe phases exact in binary32.
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 0.005F;
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    rr::ReferenceCaptureDescription bidirectional = capture;
    bidirectional.OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional;
    constexpr float64 STANDARD_ERRORS = 4;
    const auto checkAgreement = [&](Session& inoutSession, uint32 rows, const char* name) {
        CAPTURE(name, rows);
        rr::ReferenceCaptureDescription cameraDescription = capture;
        rr::ReferenceCaptureDescription bidirectionalDescription = bidirectional;
        cameraDescription.Height = rows;
        bidirectionalDescription.Height = rows;
        Array<rr::ReferencePixel> cameraPixels;
        Array<rr::ReferencePixel> bidirectionalPixels;
        rr::ReferenceCaptureInfo cameraInfo;
        rr::ReferenceCaptureInfo bidirectionalInfo;
        Capture(inoutSession, cameraDescription, surface, cameraPixels, cameraInfo);
        Capture(inoutSession, bidirectionalDescription, surface, bidirectionalPixels, bidirectionalInfo);
        CHECK(cameraInfo.InvalidContributions == 0);
        CHECK(bidirectionalInfo.InvalidContributions == 0);
        // The light vertices traced light rays; next-event estimation at the wall, the first vertex, is unchanged.
        CAPTURE(cameraInfo.ClosestQueries, bidirectionalInfo.ClosestQueries);
        CHECK(bidirectionalInfo.ClosestQueries > cameraInfo.ClosestQueries);
        usize differingDirect = 0;
        for (usize pixel = 0; pixel < cameraPixels.GetSize(); ++pixel)
        {
            differingDirect +=
                AreBitsEqual(cameraPixels[pixel].Direct, bidirectionalPixels[pixel].Direct) == true ? 0 : 1;
        }
        CHECK(differingDirect == 0);
        const PairedStatistics statistics =
            ComputePairedIndirectStatistics(cameraPixels, bidirectionalPixels, { .Columns = COLUMNS, .Rows = rows });
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            INFO("column " << column << " difference " << statistics.ColumnDifferences[column] << " +- "
                           << statistics.ColumnStandardErrors[column]);
            CHECK(math::Abs(statistics.ColumnDifferences[column]) <=
                  STANDARD_ERRORS * statistics.ColumnStandardErrors[column]);
        }
        INFO("image indirect " << statistics.ImageMean << " difference " << statistics.ImageDifference << " +- "
                               << statistics.ImageStandardError);
        CHECK(statistics.ImageMean > 0);
        CHECK(math::Abs(statistics.ImageDifference) <= STANDARD_ERRORS * statistics.ImageStandardError);
        return bidirectionalPixels;
    };
    const Array<rr::ReferencePixel> oracle = checkAgreement(cpu, CPU_ROWS, "CPU oracle");
    // The GPU follows the CPU oracle's samples and paths on the short capture.
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureDescription parity = bidirectional;
    parity.Height = CPU_ROWS;
    Capture(gpu, parity, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, parity.TargetSamples);
    CAPTURE(comparison.MaximumDirect, comparison.MaximumIndirect, math::Sqrt(comparison.SquaredRadiance));
    CHECK(computeInfo.InvalidContributions == 0);
    // The light subpaths add only indirect light. The environment's direct light on the wall, which the camera-subpath
    // capture computes bit for bit alike, differs between binary32 and float64 UTD connections past the slit edges in
    // about a quarter of the pixels, not in one outlier. The largest pixel and the RMS differ by 3.4e-3 and 8.5e-4 on
    // an Apple M5, and by just over 4.0e-3 and 9.4e-4 on the hosted macOS runner (batch 46571495813); the bounds sit
    // about 25% and 33% above the runner's.
    constexpr float32 INDIRECT_PARITY_TOLERANCE = 2e-3F;
    constexpr float32 DIRECT_PARITY_TOLERANCE = 5e-3F;
    constexpr float32 RMS_PARITY_TOLERANCE = 1.25e-3F;
    CHECK(comparison.MaximumIndirect <= INDIRECT_PARITY_TOLERANCE);
    CHECK(comparison.MaximumDirect <= DIRECT_PARITY_TOLERANCE);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= RMS_PARITY_TOLERANCE);
    static_cast<void>(checkAgreement(gpu, GPU_ROWS, "GPU compute"));
}

TEST_CASE("A dispersive prism separates white light by each wavelength's refraction angle",
          "[renderer][gpu][reference-compute][wave-spectral][dispersion]")
{
    // Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", CGF
    // 45(2), e70322 (2026), Section 3 ("Dispersion and color"): a spectral path refracts at its wavelength's index.
    // A white strip seen through a flint prism (pbrt-v4's glass-F11, as the importers declare it) appears as a
    // spectrum across the columns; the nondispersive control at the same n_d shows only white or nothing.
    namespace format = ludus::content::scene_format;
    namespace fixtures = ludus::renderer_tests;
    const bool isDispersive = GENERATE(true, false);
    CAPTURE(isDispersive);
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    // Spectral captures relay through renderer_reference_optical; the geometric kernel reports them Unsupported.
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    // Three metres past the exit face, the columns' landing points sweep the 7 cm strip from violet to red.
    fixtures::PrismFixture prism;
    if (isDispersive == false)
    {
        prism.Glass.AbbeNumber = 0;
    }
    constexpr float32 FACE_HALF_EXTENT_WORLD = 1;
    constexpr usize PRISM_QUAD_COUNT = 3;
    StaticArray<QuadItem, PRISM_QUAD_COUNT> quads{};
    // The entry face faces the camera (-z); the exit face's outward normal is (-sin(apex), 0, cos(apex)).
    quads[0].CornersWorld = {{{-FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, 0},
                              {-FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, 0},
                              {FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, 0},
                              {FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, 0}}};
    const auto exitDepth = [&](float32 xWorld) {
        return static_cast<float32>(fixtures::GetPrismExitDepthWorld(prism, static_cast<float64>(xWorld)));
    };
    quads[1].CornersWorld = {{{-FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, exitDepth(-FACE_HALF_EXTENT_WORLD)},
                              {FACE_HALF_EXTENT_WORLD, -FACE_HALF_EXTENT_WORLD, exitDepth(FACE_HALF_EXTENT_WORLD)},
                              {FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, exitDepth(FACE_HALF_EXTENT_WORLD)},
                              {-FACE_HALF_EXTENT_WORLD, FACE_HALF_EXTENT_WORLD, exitDepth(-FACE_HALF_EXTENT_WORLD)}}};
    for (usize face = 0; face < 2; ++face)
    {
        quads[face].Model = format::MaterialModel::Dielectric;
        quads[face].Eta = prism.Glass.IndexD;
        quads[face].AbbeNumber = prism.Glass.AbbeNumber;
    }
    // A one-sided white emitter facing the prism, black so its own scattering adds nothing.
    const float32 stripLower = static_cast<float32>(prism.StripLowerWorld);
    const float32 stripUpper = static_cast<float32>(prism.StripUpperWorld);
    const float32 stripDepth = static_cast<float32>(prism.StripDepthWorld);
    quads[2].CornersWorld = {{{stripLower, -FACE_HALF_EXTENT_WORLD, stripDepth},
                              {stripLower, FACE_HALF_EXTENT_WORLD, stripDepth},
                              {stripUpper, FACE_HALF_EXTENT_WORLD, stripDepth},
                              {stripUpper, -FACE_HALF_EXTENT_WORLD, stripDepth}}};
    const math::Vector3 emission{1, 1, 1};
    quads[2].Emission = emission;
    quads[2].IsEmissionTwoSided = false;
    quads[2].BaseColor = {};
    quads[2].Model = format::MaterialModel::Diffuse;
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer,
                                  session->Program,
                                  quads.GetData(),
                                  PRISM_QUAD_COUNT,
                                  session->Snapshot) == S::Ready);
    }
    constexpr uint32 COLUMNS = 16;
    constexpr uint32 PARITY_ROWS = 4;
    constexpr uint32 ANALYTIC_ROWS = 64;
    constexpr uint32 SAMPLES = 1024;
    constexpr float32 HALF_WIDTH_WORLD = 0.25F;
    constexpr float32 HALF_HEIGHT_WORLD = 0.05F;
    constexpr float32 CAMERA_DEPTH_WORLD = -0.5F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = COLUMNS;
    capture.Height = PARITY_ROWS;
    capture.TargetSamples = SAMPLES;
    // Entry and exit vertices; an internally reflected path needs more glass events than three vertices allow before
    // it could reach the strip, so only the twice-refracted path contributes.
    capture.MaxDepth = 3;
    capture.RouletteDepth = 64;
    capture.Seed = 2281;
    capture.CenterRays = true;
    capture.Environment = {};
    // Orthographic rays along +z from z = -0.5; each column is one x and every row repeats it.
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_WIDTH_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_HEIGHT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // Spectral paths need an optical wavelength; 550 nm light at metre scale leaves the unobstructed relayed chain's
    // power at one.
    capture.OpticalWavelengthWorld = 550e-9F;
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;
    rr::ReferenceCaptureDescription tall = capture;
    tall.Height = ANALYTIC_ROWS;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    Array<rr::ReferencePixel> converged;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    rr::ReferenceCaptureInfo convergedInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    Capture(gpu, tall, surface, converged, convergedInfo);
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(convergedInfo.InvalidContributions == 0);
    // CPU and GPU follow the same wavelengths and Fresnel choices; their indices and directions differ by binary32
    // rounding only. A sample whose landing point meets a strip edge can fall on either side of it, so a pixel may
    // differ by one sample's range * sensor * emission / SAMPLES (2.4e-3 was seen on an Apple M5).
    constexpr float32 ONE_SAMPLE_RADIANCE = 4e-3F;
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(comparison.MaximumRadiance <= ONE_SAMPLE_RADIANCE);
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    // Analytic reference per column: midpoint quadrature over the spectrum of the sensor times the uplifted white
    // emission and the column's throughput at that wavelength. The bound is four standard errors of the one-wavelength
    // estimates plus a quadrature and binary32 tolerance for the wavelengths whose landing points meet a strip edge.
    constexpr usize SPECTRUM_STEPS = 2000;
    constexpr float64 STANDARD_ERRORS = 4;
    constexpr float64 EDGE_TOLERANCE = 0.01;
    constexpr float64 MINIMUM_TINT = 0.1;
    const auto checkAgainstAnalytic = [&](const rr::ReferenceCaptureDescription& description,
                                          const Array<rr::ReferencePixel>& pixels,
                                          const char* name) {
        const uint32 rows = description.Height;
        CAPTURE(name, rows);
        float64 reddest = 0;
        float64 bluest = 0;
        float64 estimatedReddest = 0;
        float64 estimatedBluest = 0;
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            const float64 columnWorld =
                (2 * (static_cast<float64>(column) + 0.5) / COLUMNS - 1) * static_cast<float64>(HALF_WIDTH_WORLD);
            // Centred rays: one position per column.
            const fixtures::PrismPixelMoments moments =
                fixtures::IntegratePrismPixel(prism, columnWorld, columnWorld, 1, SPECTRUM_STEPS, emission);
            const math::Vector3d expected = moments.Mean;
            const math::Vector3d meanSquares = moments.MeanSquares;
            math::Vector3d actual{};
            for (uint32 row = 0; row < rows; ++row)
            {
                const rr::ReferencePixel& pixel = pixels[usize{row} * COLUMNS + column];
                REQUIRE(pixel.Samples == description.TargetSamples);
                actual = actual + math::Vector3d{static_cast<float64>(pixel.Radiance.X),
                                                 static_cast<float64>(pixel.Radiance.Y),
                                                 static_cast<float64>(pixel.Radiance.Z)} *
                                      (1.0 / rows);
            }
            const float64 standardErrorScale =
                STANDARD_ERRORS / math::Sqrt(static_cast<float64>(description.TargetSamples) * rows);
            const math::Vector3d bound =
                math::Vector3d{math::Sqrt(math::Max(meanSquares.X - expected.X * expected.X, 0.0)),
                               math::Sqrt(math::Max(meanSquares.Y - expected.Y * expected.Y, 0.0)),
                               math::Sqrt(math::Max(meanSquares.Z - expected.Z * expected.Z, 0.0))} *
                    standardErrorScale +
                math::Vector3d{EDGE_TOLERANCE, EDGE_TOLERANCE, EDGE_TOLERANCE};
            INFO("column " << column << " analytic " << expected.X << "," << expected.Y << "," << expected.Z
                           << " estimated " << actual.X << "," << actual.Y << "," << actual.Z << " bound " << bound.X
                           << "," << bound.Y << "," << bound.Z);
            CHECK(math::Abs(actual.X - expected.X) <= bound.X);
            CHECK(math::Abs(actual.Y - expected.Y) <= bound.Y);
            CHECK(math::Abs(actual.Z - expected.Z) <= bound.Z);
            if (expected.X - expected.Z > reddest)
            {
                reddest = expected.X - expected.Z;
                estimatedReddest = actual.X - actual.Z;
            }
            if (expected.Z - expected.X > bluest)
            {
                bluest = expected.Z - expected.X;
                estimatedBluest = actual.Z - actual.X;
            }
        }
        CAPTURE(reddest, bluest, estimatedReddest, estimatedBluest);
        if (isDispersive == true)
        {
            // The prism separates colours: some columns are distinctly red and others blue, and the capture agrees.
            CHECK(reddest > MINIMUM_TINT);
            CHECK(bluest > MINIMUM_TINT);
            CHECK(estimatedReddest > MINIMUM_TINT / 2);
            CHECK(estimatedBluest > MINIMUM_TINT / 2);
        }
        else
        {
            // Every wavelength lands together: a column sees white or nothing.
            CHECK(reddest < MINIMUM_TINT / 10);
            CHECK(bluest < MINIMUM_TINT / 10);
        }
    };
    checkAgainstAnalytic(capture, oracle, "CPU oracle");
    checkAgainstAnalytic(tall, converged, "GPU compute");
    if (isDispersive == false)
    {
        return;
    }
    // RGB transport carries no wavelength and explicitly refracts at n_d: the dispersive prism's geometric capture
    // equals the nondispersive prism's on both traversals, bit for bit.
    rr::ReferenceCaptureDescription rgb = capture;
    rgb.OpticalWavelengthWorld = 0;
    rgb.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
    for (Session* session : {&cpu, &gpu})
    {
        Array<rr::ReferencePixel> dispersive;
        Array<rr::ReferencePixel> plain;
        rr::ReferenceCaptureInfo info;
        Capture(*session, rgb, surface, dispersive, info);
        CHECK(info.InvalidContributions == 0);
        StaticArray<QuadItem, PRISM_QUAD_COUNT> nondispersive = quads;
        nondispersive[0].AbbeNumber = 0;
        nondispersive[1].AbbeNumber = 0;
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer,
                                  session->Program,
                                  nondispersive.GetData(),
                                  PRISM_QUAD_COUNT,
                                  session->Snapshot) == S::Ready);
        Capture(*session, rgb, surface, plain, info);
        REQUIRE(dispersive.GetSize() == plain.GetSize());
        float32 lit = 0;
        for (usize pixel = 0; pixel < plain.GetSize(); ++pixel)
        {
            CAPTURE(pixel);
            CHECK(dispersive[pixel].Radiance == plain[pixel].Radiance);
            lit += plain[pixel].Radiance.Y;
        }
        // At n_d the strip is visible through the prism in some columns.
        CHECK(lit > 0);
    }
}

namespace
{
// Issue #2282's analytic controls (render-graph-authoring.md, "Polarimetric wave tracing"), with issue #2954's and
// #2957's additions. An orthographic camera looks along +z. Malus: a white panel faces it through a polarizer along
// world x and an analyzer at theta, so the emission is (1/2) cos^2(theta) of the scalar capture's. Brewster: the camera
// instead sees the panel reflected by solid glass of index 1.5 tilted by the incidence angle; an analyzer in the plane
// of incidence passes R_p / (R_p + R_s) of the unpolarized reflection and one across it R_s / (R_p + R_s), so the
// in-plane analyzer extinguishes the reflection at Brewster's angle. Polarization draws no random numbers: the captures
// follow the same paths, so every pixel keeps its ratio to the scalar capture. Without polarizers each capture's single
// event reproduces the scalar capture. The groups below are separate test cases, so each has its own CTest deadline:
// in one case their 74 ratio checks, four captures each, took the whole 300 s on a hosted macOS runner.
constexpr float64 POLARIMETRIC_GLASS_INDEX = 1.5;
constexpr float32 POLARIMETRIC_GLASS_ETA = static_cast<float32>(POLARIMETRIC_GLASS_INDEX);
constexpr float32 POLARIMETRIC_PANEL_HALF_EXTENT_WORLD = 2;
/// Paired CPU-oracle and GPU-compute sessions with the optical kernels, on one compute device.
struct PolarimetricControls final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    Session Cpu;
    Session Gpu;
};
/// Starts both sessions; returns the skip reason on a device that cannot run them, otherwise null.
const char* StartPolarimetricControls(PolarimetricControls& outControls)
{
    if (StartComputeDevice(outControls.Device, outControls.Surface) == false)
    {
        return "No Metal adapter";
    }
    const S enabled = Prepare(outControls.Device,
                              rr::ReferenceTraversal::GpuCompute,
                              outControls.Gpu,
                              false,
                              TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        return "[capability-unavailable:compute-storage] Compute storage is unavailable on this device";
    }
    REQUIRE(enabled == S::Ready);
    REQUIRE(Prepare(outControls.Device, rr::ReferenceTraversal::CpuOracle, outControls.Cpu) == S::Ready);
    return nullptr;
}
/// The orthographic 550 nm capture every polarimetric control starts from.
rr::ReferenceCaptureDescription MakePolarimetricCapture()
{
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    constexpr uint32 SAMPLES = 64;
    constexpr float32 HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 CAMERA_DEPTH_WORLD = -0.5F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = WIDTH;
    capture.Height = HEIGHT;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 2;
    capture.RouletteDepth = 64;
    capture.Seed = 2282;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    // 550 nm light at metre scale leaves the unobstructed relayed chain's power at one.
    capture.OpticalWavelengthWorld = 550e-9F;
    return capture;
}
/// Replaces both sessions' scene with @p count quads.
void SetPolarimetricScene(PolarimetricControls& inoutControls, const QuadItem* quads, usize count)
{
    for (Session* session : {&inoutControls.Cpu, &inoutControls.Gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, quads, count, session->Snapshot) == S::Ready);
    }
}
/// Checks on both implementations that every pixel of @p polarimetric is @p expectedRatio of its scalar capture.
void CheckPolarimetricRatio(PolarimetricControls& inoutControls,
                            const rr::ReferenceCaptureDescription& polarimetric,
                            float64 expectedRatio,
                            const char* name)
{
    // Binary32 Fresnel evaluation and the analyzer's projection on either implementation.
    constexpr float64 RATIO_TOLERANCE = 2e-5;
    CAPTURE(name, expectedRatio);
    rr::ReferenceCaptureDescription scalar = polarimetric;
    scalar.OpticalPolarization = rr::ReferenceOpticalPolarization::Scalar;
    scalar.HasOpticalAnalyzer = false;
    scalar.HasOpticalLightPolarizer = false;
    for (Session* session : {&inoutControls.Cpu, &inoutControls.Gpu})
    {
        CAPTURE(session == &inoutControls.Gpu);
        Array<rr::ReferencePixel> reference;
        Array<rr::ReferencePixel> measured;
        rr::ReferenceCaptureInfo referenceInfo;
        rr::ReferenceCaptureInfo measuredInfo;
        Capture(*session, scalar, inoutControls.Surface, reference, referenceInfo);
        Capture(*session, polarimetric, inoutControls.Surface, measured, measuredInfo);
        CHECK(referenceInfo.InvalidContributions == 0);
        CHECK(measuredInfo.InvalidContributions == 0);
        REQUIRE(reference.GetSize() == measured.GetSize());
        float64 referenceSum = 0;
        float64 measuredSum = 0;
        for (usize pixel = 0; pixel < reference.GetSize(); ++pixel)
        {
            const float64 referenceRadiance = static_cast<float64>(reference[pixel].Radiance.X);
            const float64 measuredRadiance = static_cast<float64>(measured[pixel].Radiance.X);
            CAPTURE(pixel, referenceRadiance, measuredRadiance);
            CHECK(math::Abs(measuredRadiance - referenceRadiance * expectedRatio) <=
                  RATIO_TOLERANCE * math::Max(referenceRadiance, 1.0));
            referenceSum += referenceRadiance;
            measuredSum += measuredRadiance;
        }
        CAPTURE(referenceSum, measuredSum);
        // The camera sees the panel, directly or by reflection.
        CHECK(referenceSum > 0.01 * static_cast<float64>(reference.GetSize()));
    }
}
} // namespace

TEST_CASE("Polarimetric captures obey Malus's law and pass circular and elliptical states on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PolarimetricControls controls;
    if (const char* skipReasonOrNull = StartPolarimetricControls(controls); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    // The panel at z = 0 faces the camera.
    {
        StaticArray<QuadItem, 1> panel{};
        panel[0].CornersWorld = {{{-POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, -POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, 0},
                                  {POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, -POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, 0},
                                  {POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, 0},
                                  {-POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, POLARIMETRIC_PANEL_HALF_EXTENT_WORLD, 0}}};
        panel[0].Emission = {1, 1, 1};
        panel[0].IsEmissionTwoSided = true;
        panel[0].BaseColor = {};
        panel[0].Model = format::MaterialModel::Diffuse;
        SetPolarimetricScene(controls, panel.GetData(), panel.GetSize());
        rr::ReferenceCaptureDescription malus = MakePolarimetricCapture();
        malus.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        CheckPolarimetricRatio(controls, malus, 1, "Malus: no polarizers");
        malus.HasOpticalLightPolarizer = true;
        malus.OpticalLightPolarizerAxisWorld = {1, 0, 0};
        CheckPolarimetricRatio(controls, malus, 0.5, "Malus: light polarizer only");
        malus.HasOpticalAnalyzer = true;
        constexpr int32 ANALYZER_DEGREES[]{0, 30, 60, 90};
        for (const int32 degrees : ANALYZER_DEGREES)
        {
            const float64 theta = math::DegreesToRadians(static_cast<float64>(degrees));
            malus.OpticalAnalyzerAxisWorld = {static_cast<float32>(math::Cos(theta)),
                                              static_cast<float32>(math::Sin(theta)),
                                              0};
            CheckPolarimetricRatio(controls,
                                   malus,
                                   0.5 * math::Cos(theta) * math::Cos(theta),
                                   "Malus: analyzer at theta");
        }
        // Ellipticity angles beyond a quarter turn, or not finite, are rejected.
        {
            constexpr float32 BEYOND_CIRCULAR = 0.79F;
            rr::ReferenceCaptureDescription rejected = malus;
            rr::ReferenceCapture attempt;
            rejected.OpticalAnalyzerEllipticity = BEYOND_CIRCULAR;
            CHECK(controls.Cpu.Renderer.BeginReferenceCapture(controls.Cpu.Snapshot, rejected, attempt) ==
                  S::InvalidDescription);
            rejected.OpticalAnalyzerEllipticity = 0;
            rejected.OpticalLightPolarizerEllipticity = __builtin_nanf("");
            CHECK(controls.Cpu.Renderer.BeginReferenceCapture(controls.Cpu.Snapshot, rejected, attempt) ==
                  S::InvalidDescription);
        }
        // Issue #2957 (render-graph-authoring.md, "Circular and elliptical polarization"). Elliptical polarizers
        // (psi_s, chi_s) and analyzers (psi_a, chi_a) measure (1/4) (1 + u_a . u_s) of their Stokes directions.
        const auto ellipticalRatio =
            [](float64 analyzerAngle, float64 analyzerEllipticity, float64 lightAngle, float64 lightEllipticity) {
                return 0.25 * (1 +
                               math::Cos(2 * analyzerEllipticity) * math::Cos(2 * lightEllipticity) *
                                   math::Cos(2 * (analyzerAngle - lightAngle)) +
                               math::Sin(2 * analyzerEllipticity) * math::Sin(2 * lightEllipticity));
            };
        const float64 quarterTurn = math::kPi / 4;
        const auto setEllipticities = [&](float64 analyzerEllipticity, float64 lightEllipticity) {
            malus.OpticalAnalyzerEllipticity = static_cast<float32>(analyzerEllipticity);
            malus.OpticalLightPolarizerEllipticity = static_cast<float32>(lightEllipticity);
        };
        // A circular analyzer extinguishes circular light of the opposite handedness and passes all of its own.
        malus.OpticalAnalyzerAxisWorld = {1, 0, 0};
        setEllipticities(quarterTurn, quarterTurn);
        CheckPolarimetricRatio(controls, malus, 0.5, "Circular: same handedness");
        setEllipticities(-quarterTurn, quarterTurn);
        CheckPolarimetricRatio(controls, malus, 0, "Circular: right light, left analyzer");
        setEllipticities(quarterTurn, -quarterTurn);
        CheckPolarimetricRatio(controls, malus, 0, "Circular: left light, right analyzer");
        setEllipticities(0, quarterTurn);
        CheckPolarimetricRatio(controls, malus, 0.25, "Circular: linear analyzer");
        // The analyzer's quarter-wave retarder turns linear light at 45 degrees from its fast axis into circular
        // light, which its linear polarizer passes by half at every ellipticity; light along the fast axis stays
        // linear, so the polarizer follows Malus's law at the ellipticity angle.
        constexpr int32 ELLIPTICITY_DEGREES[]{-45, -20, 0, 20, 45};
        for (const int32 degrees : ELLIPTICITY_DEGREES)
        {
            const float64 chi = math::DegreesToRadians(static_cast<float64>(degrees));
            setEllipticities(chi, 0);
            malus.OpticalLightPolarizerAxisWorld = {1, 1, 0};
            CheckPolarimetricRatio(controls, malus, 0.25, "Quarter-wave: linear light at 45 degrees");
            malus.OpticalLightPolarizerAxisWorld = {1, 0, 0};
            CheckPolarimetricRatio(controls,
                                   malus,
                                   0.5 * math::Cos(chi) * math::Cos(chi),
                                   "Quarter-wave: light along the fast axis");
        }
        // General elliptical states.
        const float64 lightAngle = math::DegreesToRadians(30.0);
        const float64 lightEllipticity = math::DegreesToRadians(20.0);
        malus.OpticalLightPolarizerAxisWorld = {static_cast<float32>(math::Cos(lightAngle)),
                                                static_cast<float32>(math::Sin(lightAngle)),
                                                0};
        constexpr int32 ELLIPTICAL_ANALYZER_DEGREES[]{0, 50, 110};
        for (const int32 degrees : ELLIPTICAL_ANALYZER_DEGREES)
        {
            const float64 analyzerAngle = math::DegreesToRadians(static_cast<float64>(degrees));
            const float64 analyzerEllipticity = math::DegreesToRadians(static_cast<float64>(degrees - 60) / 4);
            malus.OpticalAnalyzerAxisWorld = {static_cast<float32>(math::Cos(analyzerAngle)),
                                              static_cast<float32>(math::Sin(analyzerAngle)),
                                              0};
            setEllipticities(analyzerEllipticity, lightEllipticity);
            CheckPolarimetricRatio(controls,
                                   malus,
                                   ellipticalRatio(analyzerAngle, analyzerEllipticity, lightAngle, lightEllipticity),
                                   "Elliptical polarizers");
        }
    }
}

TEST_CASE("Polarimetric captures obey Brewster's angle and reflect circular light on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PolarimetricControls controls;
    if (const char* skipReasonOrNull = StartPolarimetricControls(controls); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    constexpr float32 PANEL_DISTANCE_WORLD = 1;
    // Brewster: glass through the origin, tilted about y so that the camera's rays meet it at `incident`, reflects
    // them towards a panel that faces the glass one metre away; transmitted rays leave towards +x into black.
    const auto checkReflection = [&](float64 incident, const char* name) {
        CAPTURE(name, incident);
        const float32 sine = static_cast<float32>(math::Sin(incident));
        const float32 cosine = static_cast<float32>(math::Cos(incident));
        // The glass's normal faces the camera: (-sin, 0, -cos).
        StaticArray<QuadItem, 2> quads{};
        const math::Vector3 tangentWorld{cosine, 0, -sine};
        const math::Vector3 bitangentWorld{0, 1, 0};
        const auto corner = [&](math::Vector3 centerWorld, math::Vector3 u, math::Vector3 v, float32 a, float32 b) {
            return centerWorld + u * (a * POLARIMETRIC_PANEL_HALF_EXTENT_WORLD) +
                   v * (b * POLARIMETRIC_PANEL_HALF_EXTENT_WORLD);
        };
        // Wound so that cross(c1 - c0, c3 - c0) = cross(v, u) points along the normal.
        quads[0].CornersWorld = {{corner({}, tangentWorld, bitangentWorld, -1, -1),
                                  corner({}, tangentWorld, bitangentWorld, -1, 1),
                                  corner({}, tangentWorld, bitangentWorld, 1, 1),
                                  corner({}, tangentWorld, bitangentWorld, 1, -1)}};
        quads[0].Model = format::MaterialModel::Dielectric;
        quads[0].Eta = POLARIMETRIC_GLASS_ETA;
        // The mirror image of +z about the glass: (-sin 2i, 0, -cos 2i).
        const float32 doubleSine = static_cast<float32>(math::Sin(2 * incident));
        const float32 doubleCosine = static_cast<float32>(math::Cos(2 * incident));
        const math::Vector3 reflectedWorld{-doubleSine, 0, -doubleCosine};
        const math::Vector3 panelCenterWorld = reflectedWorld * PANEL_DISTANCE_WORLD;
        const math::Vector3 panelUWorld{doubleCosine, 0, -doubleSine};
        quads[1].CornersWorld = {{corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, -1),
                                  corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, -1),
                                  corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, 1),
                                  corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, 1)}};
        quads[1].Emission = {1, 1, 1};
        quads[1].IsEmissionTwoSided = true;
        quads[1].BaseColor = {};
        quads[1].Model = format::MaterialModel::Diffuse;
        SetPolarimetricScene(controls, quads.GetData(), quads.GetSize());
        // Binary64 Fresnel reflectances of the glass at `incident`.
        const float64 transmittedCosine = math::Sqrt(1 - math::Sin(incident) * math::Sin(incident) /
                                                             (POLARIMETRIC_GLASS_INDEX * POLARIMETRIC_GLASS_INDEX));
        const float64 amplitudeS = (math::Cos(incident) - POLARIMETRIC_GLASS_INDEX * transmittedCosine) /
                                   (math::Cos(incident) + POLARIMETRIC_GLASS_INDEX * transmittedCosine);
        const float64 amplitudeP = (POLARIMETRIC_GLASS_INDEX * math::Cos(incident) - transmittedCosine) /
                                   (POLARIMETRIC_GLASS_INDEX * math::Cos(incident) + transmittedCosine);
        const float64 reflectanceS = amplitudeS * amplitudeS;
        const float64 reflectanceP = amplitudeP * amplitudeP;
        rr::ReferenceCaptureDescription brewster = MakePolarimetricCapture();
        brewster.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        CheckPolarimetricRatio(controls, brewster, 1, "Brewster: no polarizers");
        brewster.HasOpticalAnalyzer = true;
        // The reflected light travels along -z; the plane of incidence is xz.
        brewster.OpticalAnalyzerAxisWorld = {1, 0, 0};
        CheckPolarimetricRatio(controls,
                               brewster,
                               reflectanceP / (reflectanceP + reflectanceS),
                               "Brewster: analyzer in the plane");
        brewster.OpticalAnalyzerAxisWorld = {0, 1, 0};
        CheckPolarimetricRatio(controls,
                               brewster,
                               reflectanceS / (reflectanceP + reflectanceS),
                               "Brewster: analyzer across the plane");
        // Issue #2957: right-circular light reflects with the normalized retardance term c = 2 r_s r_p / (R_s + R_p)
        // into the state (1, b, 0, c), so a right-circular analyzer reads (1 + c) / 4 and a left-circular one
        // (1 - c) / 4. At normal incidence c = -1: the reflection flips the handedness.
        const float64 quarterTurn = math::kPi / 4;
        const float64 retardance = 2 * amplitudeS * amplitudeP / (reflectanceS + reflectanceP);
        brewster.HasOpticalLightPolarizer = true;
        brewster.OpticalLightPolarizerAxisWorld = {1, 0, 0};
        brewster.OpticalLightPolarizerEllipticity = static_cast<float32>(quarterTurn);
        brewster.OpticalAnalyzerEllipticity = static_cast<float32>(quarterTurn);
        CheckPolarimetricRatio(controls, brewster, 0.25 * (1 + retardance), "Circular: right light, right analyzer");
        brewster.OpticalAnalyzerEllipticity = static_cast<float32>(-quarterTurn);
        CheckPolarimetricRatio(controls, brewster, 0.25 * (1 - retardance), "Circular: right light, left analyzer");
    };
    checkReflection(math::Atan2(POLARIMETRIC_GLASS_INDEX, 1.0), "Brewster's angle");
    checkReflection(math::DegreesToRadians(30.0), "thirty degrees");
    checkReflection(0, "normal incidence");
}

namespace
{
// Issue #2954: Malus's law through glass at and near normal incidence, where the plane of incidence is undefined and
// ScatterWavePolarization falls back from i x n to i x P and then to the frame's y axis. Glass tilted about y by `tilt`
// either relays the camera's rays through a slab to a panel behind it (@p isRelay), or reflects them to a panel behind
// the camera. Near normal incidence both keep linear polarization (to second order in the tilt), so every pixel reads
// (1/2) cos^2(theta) of the scalar capture between a light polarizer along x and an analyzer at theta. The tilts
// straddle the switches at sine 5e-6 (i x P of a reflection) and 1e-5 (i x n).
void CheckPolarimetricNormalIncidence(bool isRelay)
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PolarimetricControls controls;
    if (const char* skipReasonOrNull = StartPolarimetricControls(controls); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    const auto checkNormalIncidence = [&](float64 tilt, bool isRelay) {
        CAPTURE(tilt, isRelay);
        const float32 sine = static_cast<float32>(math::Sin(tilt));
        const float32 cosine = static_cast<float32>(math::Cos(tilt));
        const math::Vector3 tangentWorld{cosine, 0, -sine};
        const math::Vector3 bitangentWorld{0, 1, 0};
        const math::Vector3 normalWorld{-sine, 0, -cosine};
        const auto corner = [&](math::Vector3 centerWorld, math::Vector3 u, math::Vector3 v, float32 a, float32 b) {
            return centerWorld + u * (a * POLARIMETRIC_PANEL_HALF_EXTENT_WORLD) +
                   v * (b * POLARIMETRIC_PANEL_HALF_EXTENT_WORLD);
        };
        constexpr float32 SLAB_THICKNESS_WORLD = 0.1F;
        constexpr float32 RELAY_PANEL_DEPTH_WORLD = 1;
        constexpr float32 REFLECTED_PANEL_DEPTH_WORLD = -1;
        StaticArray<QuadItem, 3> quads{};
        usize quadCount = 0;
        // The front face looks at the camera: cross(c1 - c0, c3 - c0) = cross(v, u) = normalWorld.
        quads[quadCount].CornersWorld = {{corner({}, tangentWorld, bitangentWorld, -1, -1),
                                          corner({}, tangentWorld, bitangentWorld, -1, 1),
                                          corner({}, tangentWorld, bitangentWorld, 1, 1),
                                          corner({}, tangentWorld, bitangentWorld, 1, -1)}};
        quads[quadCount].Model = format::MaterialModel::Dielectric;
        quads[quadCount].Eta = POLARIMETRIC_GLASS_ETA;
        ++quadCount;
        if (isRelay == true)
        {
            // The back face, wound the other way, faces away from the camera.
            const math::Vector3 backWorld = normalWorld * -SLAB_THICKNESS_WORLD;
            quads[quadCount].CornersWorld = {{corner(backWorld, tangentWorld, bitangentWorld, -1, -1),
                                              corner(backWorld, tangentWorld, bitangentWorld, 1, -1),
                                              corner(backWorld, tangentWorld, bitangentWorld, 1, 1),
                                              corner(backWorld, tangentWorld, bitangentWorld, -1, 1)}};
            quads[quadCount].Model = format::MaterialModel::Dielectric;
            quads[quadCount].Eta = POLARIMETRIC_GLASS_ETA;
            ++quadCount;
        }
        const float32 panelDepthWorld = isRelay == true ? RELAY_PANEL_DEPTH_WORLD : REFLECTED_PANEL_DEPTH_WORLD;
        const math::Vector3 panelCenterWorld{0, 0, panelDepthWorld};
        quads[quadCount].CornersWorld = {{corner(panelCenterWorld, {1, 0, 0}, bitangentWorld, -1, -1),
                                          corner(panelCenterWorld, {1, 0, 0}, bitangentWorld, 1, -1),
                                          corner(panelCenterWorld, {1, 0, 0}, bitangentWorld, 1, 1),
                                          corner(panelCenterWorld, {1, 0, 0}, bitangentWorld, -1, 1)}};
        quads[quadCount].Emission = {1, 1, 1};
        quads[quadCount].IsEmissionTwoSided = true;
        quads[quadCount].BaseColor = {};
        quads[quadCount].Model = format::MaterialModel::Diffuse;
        ++quadCount;
        SetPolarimetricScene(controls, quads.GetData(), quadCount);
        rr::ReferenceCaptureDescription normal = MakePolarimetricCapture();
        // Relayed paths may also reflect inside the slab before they leave it.
        constexpr uint32 RELAY_MAX_DEPTH = 6;
        normal.MaxDepth = isRelay == true ? RELAY_MAX_DEPTH : 2;
        normal.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        normal.HasOpticalLightPolarizer = true;
        normal.OpticalLightPolarizerAxisWorld = {1, 0, 0};
        normal.HasOpticalAnalyzer = true;
        constexpr int32 NORMAL_ANALYZER_DEGREES[]{0, 60, 90};
        for (const int32 degrees : NORMAL_ANALYZER_DEGREES)
        {
            const float64 theta = math::DegreesToRadians(static_cast<float64>(degrees));
            normal.OpticalAnalyzerAxisWorld = {static_cast<float32>(math::Cos(theta)),
                                               static_cast<float32>(math::Sin(theta)),
                                               0};
            CheckPolarimetricRatio(controls,
                                   normal,
                                   0.5 * math::Cos(theta) * math::Cos(theta),
                                   "Malus through glass near normal");
        }
    };
    constexpr float64 NORMAL_TILTS_RADIANS[]{0, 4.9e-6, 5.1e-6, 9.9e-6, 1.01e-5, 1e-3};
    for (const float64 tilt : NORMAL_TILTS_RADIANS)
    {
        checkNormalIncidence(tilt, isRelay);
    }
}
} // namespace

TEST_CASE("Polarimetric captures keep Malus's law relayed through glass at and near normal incidence on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    CheckPolarimetricNormalIncidence(true);
}

TEST_CASE("Polarimetric captures keep Malus's law reflected by glass at and near normal incidence on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    CheckPolarimetricNormalIncidence(false);
}

TEST_CASE("A smooth copper mirror reflects the amplitude ratio and relative phase of r_p / r_s on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization]")
{
    // Issue #2953's copper ellipsometry control after Berger, Weidlich, Wilkie and Magnor, "Verifying and Modeling the
    // Polarizing Reflectance of Real-World Metallic Surfaces", IEEE CG&A 32(2), 2012, Section 3.2, Eq. (1):
    // r_p / r_s = tan(psi) exp(i delta) (render-graph-authoring.md, "Smooth conductors").
    //
    // Setup, as the Brewster control's: an orthographic camera looks along +z at a smooth Conductor of index
    // 0.27 + 3.41i (GGX alpha 1e-4, below LUDUS_SMOOTH_INTERFACE_ALPHA) tilted about y by the incidence angle, which
    // reflects its rays towards a white panel two metres away. The capture is monochromatic, 633 nm at metre scale.
    // Conventions: the plane of incidence is xz and s = +y for both waves; p = s x k for the incident wave
    // k_in = (sin 2i, 0, cos 2i) and the reflected wave k_out = -z, so p_in = (cos 2i, 0, -sin 2i) and p_out = -x. With
    // these right-handed (p, s, k) frames, Born and Wolf's r_p (fresnel_reference.h) maps the incident field
    // (E_p, E_s) to (r_p E_p, r_s E_s).
    //
    // The light polarizer lies at 45 degrees between p_in and s, and analyzers at theta from p_out towards s measure
    // I(theta) = |cos(theta) r_p + sin(theta) r_s|^2 / 4 of the unpolarized panel (half through the polarizer), an
    // independent binary64 Jones calculation. Polarization draws no random numbers, so every pixel's ratio to the
    // scalar capture, whose mirror carries R = (|r_s|^2 + |r_p|^2) / 2, is I(theta) / R. Four analyzers give
    // tan(psi) = sqrt(I(0) / I(90)) and cos(delta) = (I(45) - I(135)) / (2 sqrt(I(0) I(90))). Linear analyzers see
    // only cos(delta), so the check compares |delta| in [0, pi] with |arg(r_p / r_s)|; the handedness (the sign of
    // delta) needs a circular analyzer. A reflected-basis sign error flips cos(delta) and fails it while total power
    // stays unchanged. The analyzers are repeated in a frame rotated by 30 degrees, whose Stokes parameters rotate
    // back to the same observables, and an unpolarized-intensity control compares the polarimetric capture without
    // polarizers, and the scalar capture's R, with the analytic reflectance.
    namespace format = ludus::content::scene_format;
    namespace tests = ludus::renderer_tests;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    constexpr float32 MIRROR_HALF_EXTENT_WORLD = 2;
    constexpr float32 PANEL_HALF_EXTENT_WORLD = 0.5F;
    constexpr float32 PANEL_DISTANCE_WORLD = 2;
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    constexpr uint32 SAMPLES = 16;
    constexpr float32 HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 CAMERA_DEPTH_WORLD = -0.5F;
    constexpr float32 COPPER_WAVELENGTH_WORLD = 633e-9F;
    constexpr float64 ROTATED_FRAME_DEGREES = 30;
    constexpr float64 EIGHTH_TURN_DEGREES = 45;
    // Per-pixel analyzer ratios: binary32 Fresnel coefficients, Mueller products and the analyzer's projection.
    constexpr float64 RATIO_TOLERANCE = 2e-5;
    // CPU-oracle and GPU raw radiance of the same pixel: binary32 arithmetic in different operation orders.
    constexpr float64 PARITY_TOLERANCE = 2e-5;
    // tan(psi) relative and |delta| in radians from the summed analyzer ratios, whose per-pixel errors average out:
    // both implementations measure below 2e-7 on Apple M5 Metal.
    constexpr float64 TANGENT_TOLERANCE = 1e-5;
    constexpr float64 PHASE_TOLERANCE_RADIANS = 2e-5;
    // The scalar capture's mean over R: the unobstructed relayed chain's power and binary32 Fresnel (2e-7 measured).
    constexpr float64 REFLECTANCE_TOLERANCE = 1e-5;
    rr::ReferenceCaptureDescription capture;
    capture.Width = WIDTH;
    capture.Height = HEIGHT;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 2;
    capture.RouletteDepth = 64;
    capture.Seed = 2953;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = COPPER_WAVELENGTH_WORLD;
    const tests::Complex64 copperIndex{static_cast<float64>(tests::COPPER_INDEX_REAL),
                                       static_cast<float64>(tests::COPPER_INDEX_IMAGINARY)};
    // Each implementation's raw linear radiance (red channel; the scene is grey) of one capture.
    struct Radiance final
    {
        Array<float64> Cpu;
        Array<float64> Gpu;
    };
    const auto captureBoth = [&](const rr::ReferenceCaptureDescription& description, Radiance& outRadiance) {
        for (Session* session : {&cpu, &gpu})
        {
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(*session, description, surface, pixels, info);
            CHECK(info.InvalidContributions == 0);
            Array<float64>& values = session == &cpu ? outRadiance.Cpu : outRadiance.Gpu;
            values.Clear();
            for (const rr::ReferencePixel& pixel : pixels)
            {
                REQUIRE(values.TryAdd(static_cast<float64>(pixel.Radiance.X)) == true);
            }
        }
        REQUIRE(outRadiance.Cpu.GetSize() == outRadiance.Gpu.GetSize());
        for (usize pixel = 0; pixel < outRadiance.Cpu.GetSize(); ++pixel)
        {
            CAPTURE(pixel, outRadiance.Cpu[pixel], outRadiance.Gpu[pixel]);
            CHECK(math::Abs(outRadiance.Cpu[pixel] - outRadiance.Gpu[pixel]) <=
                  PARITY_TOLERANCE * math::Max(outRadiance.Cpu[pixel], 1.0));
        }
    };
    // The summed ratio of a capture to the scalar one, for each implementation, after checking every pixel's ratio.
    const auto measureRatio = [&](const Radiance& scalar, const Radiance& measured, float64 expectedRatio) {
        StaticArray<float64, 2> sums{};
        for (usize implementation = 0; implementation < sums.GetSize(); ++implementation)
        {
            const Array<float64>& reference = implementation == 0 ? scalar.Cpu : scalar.Gpu;
            const Array<float64>& values = implementation == 0 ? measured.Cpu : measured.Gpu;
            REQUIRE(reference.GetSize() == values.GetSize());
            float64 referenceSum = 0;
            float64 valueSum = 0;
            for (usize pixel = 0; pixel < reference.GetSize(); ++pixel)
            {
                CAPTURE(implementation, pixel, reference[pixel], values[pixel], expectedRatio);
                CHECK(math::Abs(values[pixel] - reference[pixel] * expectedRatio) <=
                      RATIO_TOLERANCE * math::Max(reference[pixel], 1.0));
                referenceSum += reference[pixel];
                valueSum += values[pixel];
            }
            REQUIRE(referenceSum > 0);
            sums[implementation] = valueSum / referenceSum;
        }
        return sums;
    };
    const auto checkReflection = [&](float64 incidentDegrees) {
        CAPTURE(incidentDegrees);
        const float64 incident = math::DegreesToRadians(incidentDegrees);
        const float32 sine = static_cast<float32>(math::Sin(incident));
        const float32 cosine = static_cast<float32>(math::Cos(incident));
        // The mirror's normal faces the camera: (-sin i, 0, -cos i).
        StaticArray<QuadItem, 2> quads{};
        const math::Vector3 tangentWorld{cosine, 0, -sine};
        const math::Vector3 bitangentWorld{0, 1, 0};
        const auto corner =
            [](math::Vector3 centerWorld, math::Vector3 u, math::Vector3 v, float32 a, float32 b, float32 extent) {
                return centerWorld + u * (a * extent) + v * (b * extent);
            };
        // Wound so that cross(c1 - c0, c3 - c0) = cross(v, u) points along the normal.
        quads[0].CornersWorld = {{corner({}, tangentWorld, bitangentWorld, -1, -1, MIRROR_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, -1, 1, MIRROR_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, 1, 1, MIRROR_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, 1, -1, MIRROR_HALF_EXTENT_WORLD)}};
        quads[0].Model = format::MaterialModel::Conductor;
        quads[0].ConductorEta = {{tests::COPPER_INDEX_REAL, tests::COPPER_INDEX_REAL, tests::COPPER_INDEX_REAL}};
        quads[0].ConductorK = {
            {tests::COPPER_INDEX_IMAGINARY, tests::COPPER_INDEX_IMAGINARY, tests::COPPER_INDEX_IMAGINARY}};
        quads[0].ConductorAlpha = format::MIN_MATERIAL_ALPHA;
        // The mirror image of +z about the mirror: (-sin 2i, 0, -cos 2i).
        const float64 doubleSine = math::Sin(2 * incident);
        const float64 doubleCosine = math::Cos(2 * incident);
        const math::Vector3 reflectedWorld{static_cast<float32>(-doubleSine), 0, static_cast<float32>(-doubleCosine)};
        const math::Vector3 panelCenterWorld = reflectedWorld * PANEL_DISTANCE_WORLD;
        const math::Vector3 panelUWorld{static_cast<float32>(doubleCosine), 0, static_cast<float32>(-doubleSine)};
        quads[1].CornersWorld = {
            {corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, -1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, -1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, 1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, 1, PANEL_HALF_EXTENT_WORLD)}};
        quads[1].Emission = {1, 1, 1};
        quads[1].IsEmissionTwoSided = true;
        quads[1].BaseColor = {};
        quads[1].Model = format::MaterialModel::Diffuse;
        for (Session* session : {&cpu, &gpu})
        {
            REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
            REQUIRE(BuildQuadSnapshot(session->Renderer,
                                      session->Program,
                                      quads.GetData(),
                                      quads.GetSize(),
                                      session->Snapshot) == S::Ready);
        }
        // The binary64 references.
        tests::Complex64 perpendicular;
        tests::Complex64 parallel;
        tests::ComputeReferenceFresnel(incident, copperIndex, perpendicular, parallel);
        const float64 reflectance =
            (tests::GetSquaredMagnitude(perpendicular) + tests::GetSquaredMagnitude(parallel)) / 2;
        const tests::Complex64 ratio = tests::Divide(parallel, perpendicular);
        const float64 expectedTangent = math::Sqrt(tests::GetSquaredMagnitude(ratio));
        const float64 expectedPhase = math::Abs(tests::WrapPhase(math::Atan2(ratio.Imaginary, ratio.Real)));
        // I(theta) / R for an analyzer at theta from p_out towards s.
        const auto computeAnalyzerRatio = [&](float64 theta) {
            const tests::Complex64 field{math::Cos(theta) * parallel.Real + math::Sin(theta) * perpendicular.Real,
                                         math::Cos(theta) * parallel.Imaginary +
                                             math::Sin(theta) * perpendicular.Imaginary};
            return tests::GetSquaredMagnitude(field) / 4 / reflectance;
        };
        const math::Vector3 incidentPWorld{static_cast<float32>(doubleCosine), 0, static_cast<float32>(-doubleSine)};
        const math::Vector3 reflectedPWorld{-1, 0, 0};

        rr::ReferenceCaptureDescription scalarDescription = capture;
        scalarDescription.OpticalPolarization = rr::ReferenceOpticalPolarization::Scalar;
        Radiance scalar;
        captureBoth(scalarDescription, scalar);
        // Unpolarized-intensity control: the scalar capture's mirror reflects R of the panel's unit radiance, and the
        // polarimetric capture without polarizers reproduces it.
        for (usize implementation = 0; implementation < 2; ++implementation)
        {
            const Array<float64>& values = implementation == 0 ? scalar.Cpu : scalar.Gpu;
            float64 sum = 0;
            for (const float64 value : values)
            {
                sum += value;
            }
            const float64 mean = sum / static_cast<float64>(values.GetSize());
            CAPTURE(implementation, mean, reflectance);
            CHECK(math::Abs(mean / reflectance - 1) <= REFLECTANCE_TOLERANCE);
        }
        rr::ReferenceCaptureDescription polarimetric = capture;
        polarimetric.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        Radiance unpolarized;
        captureBoth(polarimetric, unpolarized);
        static_cast<void>(measureRatio(scalar, unpolarized, 1));

        // The light polarizer at 45 degrees to the plane of incidence, so both s and p are present.
        polarimetric.HasOpticalLightPolarizer = true;
        REQUIRE(math::TryNormalize(incidentPWorld + bitangentWorld, polarimetric.OpticalLightPolarizerAxisWorld) ==
                math::MathStatus::Success);
        polarimetric.HasOpticalAnalyzer = true;
        // Analyzer ratios at frameDegrees + {0, 45, 90, 135}, per implementation.
        const auto measureAnalyzers = [&](float64 frameDegrees, StaticArray<StaticArray<float64, 4>, 2>& outRatios) {
            for (usize analyzer = 0; analyzer < 4; ++analyzer)
            {
                const float64 theta =
                    math::DegreesToRadians(frameDegrees + EIGHTH_TURN_DEGREES * static_cast<float64>(analyzer));
                CAPTURE(frameDegrees, analyzer);
                polarimetric.OpticalAnalyzerAxisWorld = reflectedPWorld * static_cast<float32>(math::Cos(theta)) +
                                                        bitangentWorld * static_cast<float32>(math::Sin(theta));
                Radiance measured;
                captureBoth(polarimetric, measured);
                const StaticArray<float64, 2> sums = measureRatio(scalar, measured, computeAnalyzerRatio(theta));
                outRatios[0][analyzer] = sums[0];
                outRatios[1][analyzer] = sums[1];
            }
        };
        StaticArray<StaticArray<float64, 4>, 2> aligned{};
        StaticArray<StaticArray<float64, 4>, 2> rotated{};
        measureAnalyzers(0, aligned);
        measureAnalyzers(ROTATED_FRAME_DEGREES, rotated);
        const float64 frameAngle = math::DegreesToRadians(2 * ROTATED_FRAME_DEGREES);
        for (usize implementation = 0; implementation < 2; ++implementation)
        {
            // Stokes parameters of the reflected light in the p_out/s frame, from each analyzer frame.
            const StaticArray<float64, 4>& a = aligned[implementation];
            const StaticArray<float64, 4>& r = rotated[implementation];
            const float64 rotatedS1 = r[0] - r[2];
            const float64 rotatedS2 = r[1] - r[3];
            StaticArray<StaticArray<float64, 3>, 2> stokes{};
            stokes[0][0] = a[0] + a[2];
            stokes[0][1] = a[0] - a[2];
            stokes[0][2] = a[1] - a[3];
            stokes[1][0] = r[0] + r[2];
            stokes[1][1] = rotatedS1 * math::Cos(frameAngle) - rotatedS2 * math::Sin(frameAngle);
            stokes[1][2] = rotatedS1 * math::Sin(frameAngle) + rotatedS2 * math::Cos(frameAngle);
            for (usize frame = 0; frame < stokes.GetSize(); ++frame)
            {
                const float64 parallelPower = (stokes[frame][0] + stokes[frame][1]) / 2;
                const float64 perpendicularPower = (stokes[frame][0] - stokes[frame][1]) / 2;
                REQUIRE(parallelPower > 0);
                REQUIRE(perpendicularPower > 0);
                const float64 tangent = math::Sqrt(parallelPower / perpendicularPower);
                const float64 phaseCosine =
                    math::Clamp(stokes[frame][2] / (2 * math::Sqrt(parallelPower * perpendicularPower)), -1.0, 1.0);
                // |delta| in [0, pi] from its cosine alone.
                const float64 phase = math::Atan2(math::Sqrt(1 - phaseCosine * phaseCosine), phaseCosine);
                CAPTURE(implementation, frame, tangent, expectedTangent, phase, expectedPhase);
                CHECK(math::Abs(tangent / expectedTangent - 1) <= TANGENT_TOLERANCE);
                CHECK(math::Abs(tests::WrapPhase(phase - expectedPhase)) <= PHASE_TOLERANCE_RADIANS);
            }
        }
    };
    checkReflection(45);
    checkReflection(70);
}

TEST_CASE("A measured copper spectrum polarizes visible-spectrum captures alike on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization][conductor-spectrum]")
{
    // Issue #2955 (render-graph-authoring.md, "Spectral conductor indices"): a Conductor that names the measured copper
    // spectrum reflects each visible-spectrum path with Johnson and Christy's index at that path's wavelength. The
    // copper control's geometry above: an orthographic camera looks along +z at a copper plate tilted about y by 70
    // degrees, which reflects its rays towards a white panel, with a light polarizer at 45 degrees between p and s and
    // an analyzer at 45 degrees on the reflected side. Both the smooth mirror (alpha 1e-4) and a rough GGX lobe are
    // captured. The CPU oracle and GPU kernel trace the same paths, so their raw radiance must agree pixel by pixel;
    // the same plate with the spectrum's RGB index and no spectrum must differ from it, which shows that both read the
    // table; and the polarimetric capture without polarizers reproduces the scalar one, whose throughput stays RGB.
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    constexpr float32 PLATE_HALF_EXTENT_WORLD = 2;
    constexpr float32 PANEL_HALF_EXTENT_WORLD = 0.5F;
    constexpr float32 PANEL_DISTANCE_WORLD = 2;
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    constexpr uint32 SAMPLES = 32;
    constexpr float32 HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 CAMERA_DEPTH_WORLD = -0.5F;
    constexpr float32 OPTICAL_WAVELENGTH_WORLD = 550e-9F;
    constexpr float64 INCIDENT_DEGREES = 70;
    constexpr float32 ROUGH_ALPHA = 0.2F;
    // CPU-oracle and GPU raw radiance of the same pixel, relative to max(radiance, 1): binary32 arithmetic in
    // different operation orders, as the copper control's parity.
    constexpr float64 PARITY_TOLERANCE = 2e-5;
    // The rough lobe samples and evaluates GGX in binary32 on both sides.
    constexpr float64 ROUGH_PARITY_TOLERANCE = 1e-4;
    // The measured and RGB index give analyzer readings that differ by far more than the parity tolerance.
    constexpr float64 SPECTRUM_DIFFERENCE = 1e-3;
    rr::ReferenceCaptureDescription capture;
    capture.Width = WIDTH;
    capture.Height = HEIGHT;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 2;
    capture.RouletteDepth = 64;
    capture.Seed = 2955;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;

    const float64 incident = math::DegreesToRadians(INCIDENT_DEGREES);
    const float32 sine = static_cast<float32>(math::Sin(incident));
    const float32 cosine = static_cast<float32>(math::Cos(incident));
    const math::Vector3 tangentWorld{cosine, 0, -sine};
    const math::Vector3 bitangentWorld{0, 1, 0};
    const float64 doubleSine = math::Sin(2 * incident);
    const float64 doubleCosine = math::Cos(2 * incident);
    const math::Vector3 reflectedWorld{static_cast<float32>(-doubleSine), 0, static_cast<float32>(-doubleCosine)};
    const math::Vector3 panelCenterWorld = reflectedWorld * PANEL_DISTANCE_WORLD;
    const math::Vector3 panelUWorld{static_cast<float32>(doubleCosine), 0, static_cast<float32>(-doubleSine)};
    const math::Vector3 incidentPWorld{static_cast<float32>(doubleCosine), 0, static_cast<float32>(-doubleSine)};
    const math::Vector3 reflectedPWorld{-1, 0, 0};
    const auto corner =
        [](math::Vector3 centerWorld, math::Vector3 u, math::Vector3 v, float32 a, float32 b, float32 extent) {
            return centerWorld + u * (a * extent) + v * (b * extent);
        };
    format::MaterialScattering measuredCopper;
    measuredCopper.Model = format::MaterialModel::Conductor;
    format::SetConductorSpectrumRgbIndex(format::ConductorSpectrum::Copper, measuredCopper);
    const auto setPlate = [&](format::ConductorSpectrum spectrum, float32 alpha) {
        StaticArray<QuadItem, 2> quads{};
        // Wound so that cross(c1 - c0, c3 - c0) = cross(v, u) points along the normal, which faces the camera.
        quads[0].CornersWorld = {{corner({}, tangentWorld, bitangentWorld, -1, -1, PLATE_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, -1, 1, PLATE_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, 1, 1, PLATE_HALF_EXTENT_WORLD),
                                  corner({}, tangentWorld, bitangentWorld, 1, -1, PLATE_HALF_EXTENT_WORLD)}};
        quads[0].Model = format::MaterialModel::Conductor;
        quads[0].ConductorEta = measuredCopper.Eta;
        quads[0].ConductorK = measuredCopper.K;
        quads[0].ConductorAlpha = alpha;
        quads[0].IndexSpectrum = spectrum;
        quads[1].CornersWorld = {
            {corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, -1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, -1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, 1, 1, PANEL_HALF_EXTENT_WORLD),
             corner(panelCenterWorld, panelUWorld, bitangentWorld, -1, 1, PANEL_HALF_EXTENT_WORLD)}};
        quads[1].Emission = {1, 1, 1};
        quads[1].IsEmissionTwoSided = true;
        quads[1].BaseColor = {};
        quads[1].Model = format::MaterialModel::Diffuse;
        for (Session* session : {&cpu, &gpu})
        {
            REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
            REQUIRE(BuildQuadSnapshot(session->Renderer,
                                      session->Program,
                                      quads.GetData(),
                                      quads.GetSize(),
                                      session->Snapshot) == S::Ready);
        }
    };
    // Each implementation's raw linear radiance (all three channels) of one capture, after checking their parity.
    struct Radiance final
    {
        Array<math::Vector3> Cpu;
        Array<math::Vector3> Gpu;
    };
    const auto captureBoth =
        [&](const rr::ReferenceCaptureDescription& description, float64 tolerance, Radiance& outRadiance) {
            for (Session* session : {&cpu, &gpu})
            {
                Array<rr::ReferencePixel> pixels;
                rr::ReferenceCaptureInfo info;
                Capture(*session, description, surface, pixels, info);
                CHECK(info.InvalidContributions == 0);
                Array<math::Vector3>& values = session == &cpu ? outRadiance.Cpu : outRadiance.Gpu;
                values.Clear();
                for (const rr::ReferencePixel& pixel : pixels)
                {
                    REQUIRE(values.TryAdd(pixel.Radiance) == true);
                }
            }
            REQUIRE(outRadiance.Cpu.GetSize() == outRadiance.Gpu.GetSize());
            float64 sum = 0;
            for (usize pixel = 0; pixel < outRadiance.Cpu.GetSize(); ++pixel)
            {
                const float64 distance =
                    static_cast<float64>(math::Distance(outRadiance.Cpu[pixel], outRadiance.Gpu[pixel]));
                const float64 magnitude = static_cast<float64>(math::Length(outRadiance.Cpu[pixel]));
                CAPTURE(pixel, magnitude, distance);
                CHECK(distance <= tolerance * math::Max(magnitude, 1.0));
                sum += magnitude;
            }
            // The camera sees the panel through the plate.
            CHECK(sum > 0);
        };
    // The largest per-pixel radiance distance between two captures of one implementation.
    const auto measureDifference = [](const Array<math::Vector3>& left, const Array<math::Vector3>& right) {
        float64 largest = 0;
        for (usize pixel = 0; pixel < left.GetSize(); ++pixel)
        {
            largest = math::Max(largest, static_cast<float64>(math::Distance(left[pixel], right[pixel])));
        }
        return largest;
    };
    for (const float32 alpha : {format::MIN_MATERIAL_ALPHA, ROUGH_ALPHA})
    {
        CAPTURE(alpha);
        const float64 tolerance = alpha < ROUGH_ALPHA ? PARITY_TOLERANCE : ROUGH_PARITY_TOLERANCE;
        rr::ReferenceCaptureDescription scalarDescription = capture;
        scalarDescription.OpticalPolarization = rr::ReferenceOpticalPolarization::Scalar;
        rr::ReferenceCaptureDescription unpolarizedDescription = capture;
        unpolarizedDescription.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
        rr::ReferenceCaptureDescription analyzedDescription = unpolarizedDescription;
        analyzedDescription.HasOpticalLightPolarizer = true;
        REQUIRE(math::TryNormalize(incidentPWorld + bitangentWorld,
                                   analyzedDescription.OpticalLightPolarizerAxisWorld) == math::MathStatus::Success);
        analyzedDescription.HasOpticalAnalyzer = true;
        REQUIRE(math::TryNormalize(reflectedPWorld + bitangentWorld, analyzedDescription.OpticalAnalyzerAxisWorld) ==
                math::MathStatus::Success);

        setPlate(format::ConductorSpectrum::Copper, alpha);
        Radiance scalar;
        Radiance unpolarized;
        Radiance measured;
        captureBoth(scalarDescription, tolerance, scalar);
        captureBoth(unpolarizedDescription, tolerance, unpolarized);
        captureBoth(analyzedDescription, tolerance, measured);
        // Without polarizers the normalized Mueller matrices leave the scalar throughput unchanged.
        CHECK(measureDifference(scalar.Cpu, unpolarized.Cpu) <= PARITY_TOLERANCE);
        CHECK(measureDifference(scalar.Gpu, unpolarized.Gpu) <= PARITY_TOLERANCE);

        // The declared fallback: the same RGB index without the spectrum.
        setPlate(format::ConductorSpectrum::None, alpha);
        Radiance fallback;
        captureBoth(analyzedDescription, tolerance, fallback);
        const float64 cpuDifference = measureDifference(measured.Cpu, fallback.Cpu);
        const float64 gpuDifference = measureDifference(measured.Gpu, fallback.Gpu);
        CAPTURE(cpuDifference, gpuDifference);
        CHECK(cpuDifference > SPECTRUM_DIFFERENCE);
        CHECK(gpuDifference > SPECTRUM_DIFFERENCE);
    }
}

TEST_CASE("A birefringent plate between polarizers matches the Jones polariscope on CPU and GPU",
          "[renderer][gpu][reference-compute][wave-polarization][birefringent-plate]")
{
    // Issue #2960's controls (render-graph-authoring.md, "Birefringent plate"). An orthographic camera looks along +z
    // at a white panel through a light polarizer along world x, a birefringent plate and an analyzer. Monochromatic:
    // every pixel keeps the Jones polariscope's fraction (birefringent_plate_reference.h, with the bisected normal
    // modes) of the scalar capture, for plates tilted against the rays, tilted optic axes, equal indices and a rotated
    // analyzer. Visible: CPU and GPU follow the same wavelengths, and the image converges to the sensor-weighted
    // spectral integral of the polariscope's interference colour.
    namespace format = ludus::content::scene_format;
    namespace plate = birefringent_plate_test;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu, false, TraceKernels::WithOptical);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    constexpr float32 PANEL_HALF_EXTENT_WORLD = 2;
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    constexpr uint32 SAMPLES = 64;
    constexpr float32 HALF_EXTENT_WORLD = 0.05F;
    constexpr float32 CAMERA_DEPTH_WORLD = -0.5F;
    constexpr float64 WAVELENGTH_WORLD = 550e-9;
    // Binary32 retardance at up to about 400 radians of wavenumber thickness, and the analyzer's projection.
    constexpr float64 RATIO_TOLERANCE = 5e-5;
    // Calcite and quartz at 589 nm.
    constexpr float32 CALCITE_ORDINARY = 1.658F;
    constexpr float32 CALCITE_EXTRAORDINARY = 1.486F;
    constexpr float32 QUARTZ_ORDINARY = 1.544F;
    constexpr float32 QUARTZ_EXTRAORDINARY = 1.553F;
    StaticArray<QuadItem, 1> panel{};
    panel[0].CornersWorld = {{{-PANEL_HALF_EXTENT_WORLD, -PANEL_HALF_EXTENT_WORLD, 0},
                              {PANEL_HALF_EXTENT_WORLD, -PANEL_HALF_EXTENT_WORLD, 0},
                              {PANEL_HALF_EXTENT_WORLD, PANEL_HALF_EXTENT_WORLD, 0},
                              {-PANEL_HALF_EXTENT_WORLD, PANEL_HALF_EXTENT_WORLD, 0}}};
    panel[0].Emission = {1, 1, 1};
    panel[0].IsEmissionTwoSided = true;
    panel[0].BaseColor = {};
    panel[0].Model = format::MaterialModel::Diffuse;
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer,
                                  session->Program,
                                  panel.GetData(),
                                  panel.GetSize(),
                                  session->Snapshot) == S::Ready);
    }
    rr::ReferenceCaptureDescription capture;
    capture.Width = WIDTH;
    capture.Height = HEIGHT;
    capture.TargetSamples = SAMPLES;
    capture.MaxDepth = 2;
    capture.RouletteDepth = 64;
    capture.Seed = 2960;
    capture.CenterRays = true;
    capture.Environment = {};
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[0].X = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[1].Y = 1 / HALF_EXTENT_WORLD;
    capture.WorldToClip.Columns[3].Z = -CAMERA_DEPTH_WORLD;
    capture.CameraPosition = {0, 0, CAMERA_DEPTH_WORLD};
    capture.OpticalWavelengthWorld = static_cast<float32>(WAVELENGTH_WORLD);
    capture.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
    capture.HasOpticalLightPolarizer = true;
    capture.OpticalLightPolarizerAxisWorld = {1, 0, 0};
    capture.HasOpticalPlate = true;
    const auto toDouble = [](math::Vector3 value) {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    const auto normalize = [](math::Vector3d value) { return value * (1 / math::Length(value)); };
    // The Jones fraction of unpolarized light through the polarizer, the plate and the analyzer (or none).
    const auto computeExpectedRatio = [&](const rr::ReferenceCaptureDescription& description, float64 wavelengthWorld) {
        // Light reaching the camera travels along -z.
        const math::Vector3d propagation{0, 0, -1};
        const math::Vector3d normal = normalize(toDouble(description.OpticalPlateNormalWorld));
        const math::Vector3d axis = normalize(toDouble(description.OpticalPlateAxisWorld));
        const plate::NormalModes modes =
            plate::ComputeReferenceNormalModes(propagation,
                                               normal,
                                               axis,
                                               static_cast<float64>(description.OpticalPlateOrdinaryIndex),
                                               static_cast<float64>(description.OpticalPlateExtraordinaryIndex));
        const float64 retardance = math::kTau * static_cast<float64>(description.OpticalPlateThicknessWorld) /
                                   wavelengthWorld * (modes.Extraordinary - modes.Ordinary);
        if (description.HasOpticalAnalyzer == false)
        {
            // The plate does not change intensity: the polarizer alone halves the light.
            return 0.5;
        }
        // Unpolarized unit light behind the polarizer and analyzer, relative to the scalar capture.
        return plate::MeasureReferencePolariscope(propagation,
                                                  toDouble(description.OpticalLightPolarizerAxisWorld),
                                                  toDouble(description.OpticalAnalyzerAxisWorld),
                                                  axis,
                                                  retardance);
    };
    const auto captureRatio = [&](const rr::ReferenceCaptureDescription& polarimetric, const char* name) {
        const float64 expectedRatio = computeExpectedRatio(polarimetric, WAVELENGTH_WORLD);
        CAPTURE(name, expectedRatio);
        rr::ReferenceCaptureDescription scalar = polarimetric;
        scalar.OpticalPolarization = rr::ReferenceOpticalPolarization::Scalar;
        scalar.HasOpticalAnalyzer = false;
        scalar.HasOpticalLightPolarizer = false;
        scalar.HasOpticalPlate = false;
        for (Session* session : {&cpu, &gpu})
        {
            CAPTURE(session == &gpu);
            Array<rr::ReferencePixel> reference;
            Array<rr::ReferencePixel> measured;
            rr::ReferenceCaptureInfo referenceInfo;
            rr::ReferenceCaptureInfo measuredInfo;
            Capture(*session, scalar, surface, reference, referenceInfo);
            Capture(*session, polarimetric, surface, measured, measuredInfo);
            CHECK(referenceInfo.InvalidContributions == 0);
            CHECK(measuredInfo.InvalidContributions == 0);
            REQUIRE(reference.GetSize() == measured.GetSize());
            for (usize pixel = 0; pixel < reference.GetSize(); ++pixel)
            {
                const float64 referenceRadiance = static_cast<float64>(reference[pixel].Radiance.X);
                const float64 measuredRadiance = static_cast<float64>(measured[pixel].Radiance.X);
                CAPTURE(pixel, referenceRadiance, measuredRadiance);
                CHECK(referenceRadiance > 0.01);
                CHECK(math::Abs(measuredRadiance - referenceRadiance * expectedRatio) <=
                      RATIO_TOLERANCE * math::Max(referenceRadiance, 1.0));
            }
        }
    };

    // A calcite half-wave plate at 45 degrees between crossed polarizers passes all of the polarizer's light.
    rr::ReferenceCaptureDescription crossed = capture;
    crossed.HasOpticalAnalyzer = true;
    crossed.OpticalAnalyzerAxisWorld = {0, 1, 0};
    crossed.OpticalPlateNormalWorld = {0, 0, 1};
    crossed.OpticalPlateAxisWorld = {1, 1, 0};
    crossed.OpticalPlateOrdinaryIndex = CALCITE_ORDINARY;
    crossed.OpticalPlateExtraordinaryIndex = CALCITE_EXTRAORDINARY;
    crossed.OpticalPlateThicknessWorld =
        static_cast<float32>(WAVELENGTH_WORLD / (2 * static_cast<float64>(CALCITE_ORDINARY - CALCITE_EXTRAORDINARY)));
    REQUIRE(math::Abs(computeExpectedRatio(crossed, WAVELENGTH_WORLD) - 0.5) <= 1e-6);
    captureRatio(crossed, "half-wave plate between crossed polarizers");
    // The same plate without an analyzer leaves the polarizer's half.
    rr::ReferenceCaptureDescription unanalyzed = crossed;
    unanalyzed.HasOpticalAnalyzer = false;
    captureRatio(unanalyzed, "plate without an analyzer");
    // Equal indices: crossed polarizers extinguish the light.
    rr::ReferenceCaptureDescription isotropic = crossed;
    isotropic.OpticalPlateExtraordinaryIndex = CALCITE_ORDINARY;
    captureRatio(isotropic, "equal indices between crossed polarizers");
    // Oblique incidence through a tilted quartz plate with a tilted axis, crossed and rotated analyzers.
    rr::ReferenceCaptureDescription oblique = crossed;
    oblique.OpticalPlateNormalWorld = {0.4F, -0.3F, 1};
    oblique.OpticalPlateAxisWorld = {0.8F, 0.45F, 0.3F};
    oblique.OpticalPlateOrdinaryIndex = QUARTZ_ORDINARY;
    oblique.OpticalPlateExtraordinaryIndex = QUARTZ_EXTRAORDINARY;
    oblique.OpticalPlateThicknessWorld = 30e-6F;
    captureRatio(oblique, "oblique quartz plate, crossed analyzer");
    oblique.OpticalAnalyzerAxisWorld = {0.5F, 0.8660254F, 0};
    captureRatio(oblique, "oblique quartz plate, analyzer at 60 degrees");
    oblique.OpticalPlateNormalWorld = {-0.2F, 0.6F, -1};
    oblique.OpticalPlateAxisWorld = {0.2F, -0.9F, 0.1F};
    captureRatio(oblique, "plate facing the camera, axis across the image");

    // Visible: a 20 um quartz plate at 45 degrees between crossed polarizers shows its interference colour.
    rr::ReferenceCaptureDescription visible = crossed;
    visible.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;
    visible.OpticalPlateOrdinaryIndex = QUARTZ_ORDINARY;
    visible.OpticalPlateExtraordinaryIndex = QUARTZ_EXTRAORDINARY;
    visible.OpticalPlateThicknessWorld = 20e-6F;
    constexpr uint32 VISIBLE_SAMPLES = 1024;
    visible.TargetSamples = VISIBLE_SAMPLES;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, visible, surface, oracle, oracleInfo);
    Capture(gpu, visible, surface, compute, computeInfo);
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    // CPU and GPU draw the same wavelengths; the retardance differs by binary32 rounding only.
    constexpr float32 PARITY_TOLERANCE = 1e-4F;
    const Comparison comparison = Compare(oracle, compute, visible.TargetSamples);
    CAPTURE(comparison.MaximumRadiance);
    CHECK(comparison.MaximumRadiance <= PARITY_TOLERANCE);
    // Analytic image mean: midpoint quadrature of the sensor times the uplifted white emission and the polariscope's
    // fraction at each wavelength. Every pixel estimates it; the bound is four standard errors of the one-wavelength
    // estimates.
    constexpr usize SPECTRUM_STEPS = 4000;
    constexpr float64 STANDARD_ERRORS = 4;
    const float64 range = static_cast<float64>(rr::internal::SPECTRUM_WAVELENGTH_RANGE_NANOMETERS);
    const float64 step = range / static_cast<float64>(SPECTRUM_STEPS);
    math::Vector3d expected{};
    math::Vector3d meanSquares{};
    for (usize index = 0; index < SPECTRUM_STEPS; ++index)
    {
        const float64 nanometers = static_cast<float64>(rr::internal::SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS) +
                                   (static_cast<float64>(index) + 0.5) * step;
        const float32 wavelength = static_cast<float32>(nanometers);
        const math::Vector3 sensitivity = rr::internal::EvaluateSensorSensitivity(wavelength);
        const float64 radiance =
            static_cast<float64>(rr::internal::EvaluateUpliftedSpectrum(panel[0].Emission, wavelength)) *
            computeExpectedRatio(visible,
                                 WAVELENGTH_WORLD * nanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS);
        const math::Vector3d weight = toDouble(sensitivity) * radiance;
        expected = expected + weight * step;
        meanSquares = meanSquares +
                      math::Vector3d{weight.X * weight.X, weight.Y * weight.Y, weight.Z * weight.Z} * (range * step);
    }
    for (const Array<rr::ReferencePixel>* pixels : {&oracle, &compute})
    {
        math::Vector3d actual{};
        for (const rr::ReferencePixel& pixel : *pixels)
        {
            actual = actual + toDouble(pixel.Radiance) * (1.0 / static_cast<float64>(pixels->GetSize()));
        }
        const float64 scale = STANDARD_ERRORS / math::Sqrt(static_cast<float64>(VISIBLE_SAMPLES) *
                                                           static_cast<float64>(pixels->GetSize()));
        const math::Vector3d bound{math::Sqrt(math::Max(meanSquares.X - expected.X * expected.X, 0.0)) * scale,
                                   math::Sqrt(math::Max(meanSquares.Y - expected.Y * expected.Y, 0.0)) * scale,
                                   math::Sqrt(math::Max(meanSquares.Z - expected.Z * expected.Z, 0.0)) * scale};
        INFO((pixels == &compute ? "GPU" : "CPU")
             << " analytic " << expected.X << "," << expected.Y << "," << expected.Z << " estimated " << actual.X << ","
             << actual.Y << "," << actual.Z << " bound " << bound.X << "," << bound.Y << "," << bound.Z);
        CHECK(math::Abs(actual.X - expected.X) <= bound.X);
        CHECK(math::Abs(actual.Y - expected.Y) <= bound.Y);
        CHECK(math::Abs(actual.Z - expected.Z) <= bound.Z);
    }
}

TEST_CASE("A grain-masked closure program matches between CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][program]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);

    // A linear grain mask in vertical stripes of zero, one and an interior value, read through the base colour
    // input: the board's white Lambertian lobe takes 1 - m and its glossy gold takes m.
    constexpr usize GRAIN_TEXELS = 6;
    constexpr usize GRAIN_TEXEL_BYTES = 4;
    constexpr uint8 INTERIOR_MASK_BYTE = 89;
    constexpr usize MASK_VALUES = 3;
    constexpr StaticArray<uint8, MASK_VALUES> MASK_BYTES{{0, 255, INTERIOR_MASK_BYTE}};
    StaticArray<uint8, GRAIN_TEXELS * GRAIN_TEXEL_BYTES> grainTexels{};
    for (usize texel = 0; texel < GRAIN_TEXELS; ++texel)
    {
        const uint8 mask = MASK_BYTES[texel % MASK_VALUES];
        grainTexels[texel * GRAIN_TEXEL_BYTES] = mask;
        grainTexels[texel * GRAIN_TEXEL_BYTES + 1] = mask;
        grainTexels[texel * GRAIN_TEXEL_BYTES + 2] = mask;
        grainTexels[texel * GRAIN_TEXEL_BYTES + 3] = 255;
    }
    rhi::TextureDescription grainDescription{static_cast<uint32>(GRAIN_TEXELS), 1, rhi::RasterFormat::Rgba8Unorm};
    grainDescription.RetainCpuContent = true;
    rhi::TextureHandle grain;
    REQUIRE(rhi::CreateTexture(device,
                               grainDescription,
                               {{grainTexels.GetData(), grainTexels.GetSize()}, GRAIN_TEXELS * GRAIN_TEXEL_BYTES},
                               grain) == S::Ready);
    const ludus::content::scene_format::MaterialProgram program = ludus::renderer_tests::MakeGrainMixProgram();
    StaticArray<QuadItem, 2> quads{};
    QuadItem& board = quads[0];
    board.CornersWorld = {{{-1, -1, 0}, {-1, 1, 0}, {1, 1, 0}, {1, -1, 0}}};
    board.BaseColor = {1, 1, 1};
    board.Model = ludus::content::scene_format::MaterialModel::Program;
    board.Roughness = ludus::renderer_tests::GRAIN_MIX_ROUGHNESS;
    board.Texture = grain;
    board.ProgramOrNull = &program;
    // A diffuse floor below the board returns light between the two surfaces.
    QuadItem& floor = quads[1];
    floor.CornersWorld = {{{-2, -1, -2}, {-2, -1, 2}, {2, -1, 2}, {2, -1, -2}}};
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer,
                                  session->Program,
                                  quads.GetData(),
                                  quads.GetSize(),
                                  session->Snapshot) == S::Ready);
    }
    // The sun lights the board from off the camera's mirror direction.
    rr::DirectLight sun;
    sun.SourceId = 7;
    sun.Direction = math::Vector3{-.3F, -.4F, 1} / math::Length(math::Vector3{-.3F, -.4F, 1});
    sun.Intensity = .8F;
    rr::ReferenceCaptureDescription capture;
    capture.Width = 32;
    capture.Height = 24;
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Seed = 99;
    capture.Environment = {.2F, .25F, .3F};
    capture.Lights = &sun;
    capture.LightCount = 1;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = {.3F, .2F, -2};
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(.9F, float32(capture.Width) / float32(capture.Height), .1F, 20, projection) ==
            math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    const uint64 cpuStart = time::NowTicks();
    Capture(cpu, capture, surface, oracle, oracleInfo);
    const uint64 gpuStart = time::NowTicks();
    Capture(gpu, capture, surface, compute, computeInfo);
    const uint64 gpuEnd = time::NowTicks();
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance,
            math::Sqrt(comparison.SquaredRadiance),
            (gpuStart - cpuStart) / NANOSECONDS_PER_MILLISECOND,
            (gpuEnd - gpuStart) / NANOSECONDS_PER_MILLISECOND);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    // The tolerances of the typed-material parity case: matched raw linear radiance, not a converged mean.
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
    // Each stripe reaches the image: the board's centre row crosses all three mask values, so its pixels differ.
    float32 darkest = oracle[0].Radiance.X;
    float32 brightest = darkest;
    const usize centreRow = usize{capture.Height / 2} * capture.Width;
    for (usize column = 0; column < capture.Width; ++column)
    {
        darkest = math::Min(darkest, oracle[centreRow + column].Radiance.X);
        brightest = math::Max(brightest, oracle[centreRow + column].Radiance.X);
    }
    CHECK(brightest > darkest);
}

namespace
{
/// Shading geometry of one pixel of the two-light Oren–Nayar fixture.
struct BoardPixel final
{
    math::Vector3 PositionWorld{};
    bool IsShadowedFromFirstLight = false;
    bool IsNearShadowEdge = false;
};
/// Mean radiance of the pixels whose shadow state matches, and how many there were.
struct RegionMean final
{
    math::Vector3 Radiance{};
    usize Count = 0;
};
RegionMean MeasureRegion(const Array<rr::ReferencePixel>& pixels, const Array<BoardPixel>& board, bool isShadowed)
{
    RegionMean result;
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        if (board[index].IsNearShadowEdge == false && board[index].IsShadowedFromFirstLight == isShadowed)
        {
            result.Radiance = result.Radiance + pixels[index].Radiance;
            ++result.Count;
        }
    }
    if (result.Count != 0)
    {
        result.Radiance = result.Radiance * (1 / static_cast<float32>(result.Count));
    }
    return result;
}
bool IsNearRelative(math::Vector3 actual, math::Vector3 expected, float32 tolerance)
{
    return math::Distance(actual, expected) <= tolerance * math::Length(expected);
}
} // namespace

TEST_CASE("A project Oren-Nayar lobe sums two directional lights and one shadow on CPU and GPU reference transport",
          "[renderer][gpu][reference-compute][program][oren-nayar]")
{
    namespace fixtures = ludus::renderer_tests;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);

    // Pat Hanrahan and Jim Lawson, "A Language for Shading and Lighting Calculations", SIGGRAPH '90, pp. 289–298, give
    // surface and light shaders distinct roles: the surface integrates whatever incident light the renderer supplies.
    // Here the project lobe is cooked once, and only the renderer-owned lights and a blocker change between captures.
    const ludus::content::scene_format::MaterialProgram program =
        fixtures::MakeOrenNayarProgram(fixtures::OREN_NAYAR_SIGMA_RADIANS);
    const math::Vector3 albedo{0.9F, 0.6F, 0.3F};
    StaticArray<QuadItem, 2> quads{};
    QuadItem& board = quads[0];
    // Wound so the board's normal is +Z.
    board.CornersWorld = {{{-4, -4, 0}, {4, -4, 0}, {4, 4, 0}, {-4, 4, 0}}};
    board.BaseColor = albedo;
    board.Model = ludus::content::scene_format::MaterialModel::Program;
    board.ProgramOrNull = &program;
    // A strip one metre above the board, beyond the camera's view in +X, shadows the first light from the board's
    // pixels with x above FIRST_SHADOW_EDGE. The second light arrives from -X, so the strip never masks it.
    constexpr float32 BLOCKER_HEIGHT = 1;
    constexpr float32 BLOCKER_NEAR_X = 1.2F;
    constexpr float32 BLOCKER_FAR_X = 8;
    constexpr float32 BLOCKER_HALF_Y = 8;
    QuadItem& blocker = quads[1];
    // Wound so the strip faces the board.
    blocker.CornersWorld = {{{BLOCKER_NEAR_X, -BLOCKER_HALF_Y, BLOCKER_HEIGHT},
                             {BLOCKER_NEAR_X, BLOCKER_HALF_Y, BLOCKER_HEIGHT},
                             {BLOCKER_FAR_X, BLOCKER_HALF_Y, BLOCKER_HEIGHT},
                             {BLOCKER_FAR_X, -BLOCKER_HALF_Y, BLOCKER_HEIGHT}}};
    // Two independently switchable directional lights with distinct colours and directions. Each light's azimuth is
    // 60 degrees from the camera's, so both responses include the Oren–Nayar retroreflection term.
    const math::Vector3 firstUnnormalized{0.6F, 0.35F, 0.72F};
    const math::Vector3 secondUnnormalized{-0.55F, 0.32F, 0.77F};
    const math::Vector3 firstTowardWorld = firstUnnormalized / math::Length(firstUnnormalized);
    const math::Vector3 secondTowardWorld = secondUnnormalized / math::Length(secondUnnormalized);
    StaticArray<rr::DirectLight, 2> lights{};
    lights[0].SourceId = 1;
    lights[0].Color = {1, 0.55F, 0.2F};
    lights[0].Intensity = 2;
    lights[0].Direction = -firstTowardWorld;
    lights[1].SourceId = 2;
    lights[1].Color = {0.25F, 0.5F, 1};
    lights[1].Intensity = 3;
    lights[1].Direction = -secondTowardWorld;
    const float32 firstShadowEdge = BLOCKER_NEAR_X - BLOCKER_HEIGHT * firstTowardWorld.X / firstTowardWorld.Z;

    // An orthographic camera in the Y-Z plane, so every primary ray sees the board from the same direction and the
    // camera's horizontal axis is world X.
    const math::Vector3 cameraUnnormalized{0, 0.5F, 0.866F};
    const math::Vector3 cameraTowardWorld = cameraUnnormalized / math::Length(cameraUnnormalized);
    constexpr uint32 EXTENT = 16;
    constexpr float32 CAMERA_DISTANCE = 5;
    rr::ReferenceCaptureDescription capture;
    capture.Width = EXTENT;
    capture.Height = EXTENT;
    capture.TargetSamples = 64;
    capture.MaxDepth = 1;
    capture.Seed = 1310;
    capture.OrthographicCamera = true;
    capture.CenterRays = true;
    capture.ReverseZ = true;
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt(cameraTowardWorld * CAMERA_DISTANCE, {0, 0, 0}, {0, 0, 1}, view) ==
            math::MathStatus::Success);
    REQUIRE(math::TryOrthographicReverseZ(-1, 1, -1, 1, .1F, 20, projection) == math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(capture.WorldToClip, clipToWorld) == math::MathStatus::Success);
    // Each pixel's centre ray meets the board where the ray from its near-plane point along -cameraTowardWorld
    // crosses z = 0. Pixels within EDGE_MARGIN of the first light's shadow edge are left out of region checks.
    constexpr float32 EDGE_MARGIN = 0.05F;
    Array<BoardPixel> boardPixels;
    REQUIRE(boardPixels.TryResize(usize{EXTENT} * EXTENT) == true);
    usize shadowedCount = 0;
    usize litCount = 0;
    for (uint32 row = 0; row < EXTENT; ++row)
    {
        for (uint32 column = 0; column < EXTENT; ++column)
        {
            const float32 clipX = 2 * (static_cast<float32>(column) + 0.5F) / EXTENT - 1;
            const float32 clipY = 1 - 2 * (static_cast<float32>(row) + 0.5F) / EXTENT;
            const math::Vector4 nearWorld = clipToWorld * math::Vector4{clipX, clipY, 1, 1};
            const math::Vector3 originWorld = math::Vector3{nearWorld.X, nearWorld.Y, nearWorld.Z} * (1 / nearWorld.W);
            BoardPixel& pixel = boardPixels[usize{row} * EXTENT + column];
            pixel.PositionWorld = originWorld - cameraTowardWorld * (originWorld.Z / cameraTowardWorld.Z);
            pixel.IsShadowedFromFirstLight = pixel.PositionWorld.X > firstShadowEdge;
            pixel.IsNearShadowEdge = math::Abs(pixel.PositionWorld.X - firstShadowEdge) < EDGE_MARGIN;
            if (pixel.IsNearShadowEdge == false)
            {
                (pixel.IsShadowedFromFirstLight == true ? shadowedCount : litCount) += 1;
            }
        }
    }
    // Both regions hold a substantial share of the image.
    REQUIRE(shadowedCount >= usize{EXTENT} * EXTENT / 5);
    REQUIRE(litCount >= usize{EXTENT} * EXTENT / 5);

    // The analytic single-bounce response: albedo times illuminance times the published BRDF times the cosine,
    // evaluated at the same world-space directions the renderer uses.
    const auto respond = [&](const rr::DirectLight& light, math::Vector3 towardWorld) {
        const float64 brdf =
            fixtures::EvaluatePublishedOrenNayar(static_cast<float64>(fixtures::OREN_NAYAR_SIGMA_RADIANS),
                                                 cameraTowardWorld,
                                                 towardWorld);
        const float32 scale = static_cast<float32>(brdf * static_cast<float64>(towardWorld.Z)) * light.Intensity;
        return math::Hadamard(albedo, light.Color) * scale;
    };
    const math::Vector3 firstExpected = respond(lights[0], firstTowardWorld);
    const math::Vector3 secondExpected = respond(lights[1], secondTowardWorld);
    // The two responses are distinct in every channel.
    CHECK(math::Abs(firstExpected.X - secondExpected.X) > 0.1F * firstExpected.X);
    CHECK(math::Abs(firstExpected.Z - secondExpected.Z) > 0.1F * secondExpected.Z);
    // The lobe's directional response differs from the Lambertian control at both lights.
    for (const math::Vector3& towardWorld : {firstTowardWorld, secondTowardWorld})
    {
        const float64 roughBrdf =
            fixtures::EvaluatePublishedOrenNayar(static_cast<float64>(fixtures::OREN_NAYAR_SIGMA_RADIANS),
                                                 cameraTowardWorld,
                                                 towardWorld);
        const float64 lambertBrdf = fixtures::EvaluatePublishedOrenNayar(0, cameraTowardWorld, towardWorld);
        CHECK(math::Abs(roughBrdf - lambertBrdf) > 0.05 * lambertBrdf);
    }

    // A one-light pixel has a single deterministic estimate; float32 transport stays within this relative bound.
    constexpr float32 EXACT_TOLERANCE = 1e-4F;
    // Two lights share one uniform light draw per vertex, so each sample is twice one light's response. Each region
    // holds at least 51 pixels of 64 samples; Hoeffding's bound for a region mean off by more than 5% of the sample
    // range is about 2e-7.
    constexpr float32 MEAN_TOLERANCE = 0.05F;
    const auto checkMean = [](math::Vector3 actual, math::Vector3 expected, math::Vector3 range) {
        CAPTURE(actual.X, actual.Y, actual.Z, expected.X, expected.Y, expected.Z);
        CHECK(math::Abs(actual.X - expected.X) <= MEAN_TOLERANCE * range.X);
        CHECK(math::Abs(actual.Y - expected.Y) <= MEAN_TOLERANCE * range.Y);
        CHECK(math::Abs(actual.Z - expected.Z) <= MEAN_TOLERANCE * range.Z);
    };
    const math::Vector3 twoLightRange{2 * math::Max(firstExpected.X, secondExpected.X),
                                      2 * math::Max(firstExpected.Y, secondExpected.Y),
                                      2 * math::Max(firstExpected.Z, secondExpected.Z)};
    struct LightCase final
    {
        const char* Name = "";
        usize First = 0;
        usize Count = 0;
    };
    constexpr usize LIGHT_CASE_COUNT = 3;
    constexpr StaticArray<LightCase, LIGHT_CASE_COUNT> LIGHT_CASES{{
        { .Name = "first light alone", .First = 0, .Count = 1 },
        { .Name = "second light alone", .First = 1, .Count = 1 },
        { .Name = "both lights", .First = 0, .Count = 2 },
    }};
    for (const bool hasBlocker : {false, true})
    {
        for (Session* session : {&cpu, &gpu})
        {
            REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
            REQUIRE(BuildQuadSnapshot(session->Renderer,
                                      session->Program,
                                      quads.GetData(),
                                      hasBlocker == true ? 2 : 1,
                                      session->Snapshot) == S::Ready);
        }
        for (const LightCase& lightCase : LIGHT_CASES)
        {
            CAPTURE(hasBlocker, lightCase.Name);
            capture.Lights = &lights[lightCase.First];
            capture.LightCount = lightCase.Count;
            Array<rr::ReferencePixel> oracle;
            Array<rr::ReferencePixel> compute;
            rr::ReferenceCaptureInfo oracleInfo;
            rr::ReferenceCaptureInfo computeInfo;
            Capture(cpu, capture, surface, oracle, oracleInfo);
            Capture(gpu, capture, surface, compute, computeInfo);
            CHECK(oracleInfo.InvalidContributions == 0);
            CHECK(computeInfo.InvalidContributions == 0);
            CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
            // Matched raw linear radiance: both traversals read the same addressed random values.
            const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
            CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
            CHECK(comparison.MaximumRadiance <= EXACT_TOLERANCE * 2 * math::Length(twoLightRange));
            for (const Array<rr::ReferencePixel>* pixels : {&oracle, &compute})
            {
                INFO((pixels == &oracle ? "CPU oracle" : "GPU compute"));
                const ImageMeans means = MeasureImage(*pixels);
                CHECK(means.Emission == math::Vector3{});
                CHECK(means.Indirect == math::Vector3{});
                if (lightCase.Count == 1)
                {
                    const math::Vector3 expected = lightCase.First == 0 ? firstExpected : secondExpected;
                    for (usize index = 0; index < pixels->GetSize(); ++index)
                    {
                        const BoardPixel& pixel = boardPixels[index];
                        if (pixel.IsNearShadowEdge == true)
                        {
                            continue;
                        }
                        CAPTURE(index, pixel.PositionWorld.X, (*pixels)[index].Radiance.X, expected.X);
                        // The blocker masks only the first light, and only where it lies between light and board.
                        if (hasBlocker == true && lightCase.First == 0 && pixel.IsShadowedFromFirstLight == true)
                        {
                            CHECK((*pixels)[index].Radiance == math::Vector3{});
                        }
                        else
                        {
                            CHECK(IsNearRelative((*pixels)[index].Radiance, expected, EXACT_TOLERANCE) == true);
                        }
                    }
                    continue;
                }
                // Both lights: the linear sum where the blocker does not intervene, the second light alone where it
                // shadows the first.
                const RegionMean lit = MeasureRegion(*pixels, boardPixels, false);
                const RegionMean shadowed = MeasureRegion(*pixels, boardPixels, true);
                checkMean(lit.Radiance, firstExpected + secondExpected, twoLightRange);
                checkMean(shadowed.Radiance,
                          hasBlocker == true ? secondExpected : firstExpected + secondExpected,
                          twoLightRange);
            }
        }
    }

    // Continuation samples the declared cosine density and weighs it against both lights and a sky: deeper paths
    // bounce between the board and the blocker's underside, and the two traversals still match pixel by pixel.
    capture.Lights = lights.GetData();
    capture.LightCount = lights.GetSize();
    capture.MaxDepth = 4;
    capture.CenterRays = false;
    capture.Environment = {.1F, .12F, .15F};
    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(cpu, capture, surface, oracle, oracleInfo);
    Capture(gpu, capture, surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
    CHECK(oracleInfo.InvalidContributions == 0);
    CHECK(computeInfo.InvalidContributions == 0);
    CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
    // The tolerances of the typed-material parity case: matched raw linear radiance, not a converged mean.
    CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
    CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
    const ImageMeans means = MeasureImage(oracle);
    CHECK(means.Indirect.X > 0);
}

TEST_CASE("RT1 rough-metal white furnace matches the single-scattering integral on CPU and GPU",
          "[renderer][gpu][reference-compute][materials]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);

    QuadItem metal;
    metal.CornersWorld = {{{-2, -2, 0}, {-2, 2, 0}, {2, 2, 0}, {2, -2, 0}}};
    metal.BaseColor = {1, 1, 1};
    metal.Model = ludus::content::scene_format::MaterialModel::MetallicRoughness;
    metal.Metallic = 1;
    metal.Roughness = 1;
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, &metal, 1, session->Snapshot) == S::Ready);
    }

    // Thanks to Sébastien Lagarde, "Physically-Based Materials: Where Are We?", SIGGRAPH 2017,
    // slides 36–37, https://openproblems.realtimerendering.com/s2017/02-PhysicallyBasedMaterialWhereAreWe.pdf.
    // The furnace isolates missing microfacet bounces. At normal incidence, alpha = F = 1 gives
    // f(z) = 1 / (2*pi*(1+z)); integrating 2*pi*z*f(z) from 0 to 1 gives 1 - ln(2).
    const float64 expectedRadiance = 1 - math::Log(2.0);
    constexpr uint32 IMAGE_EXTENT = 16;
    constexpr uint32 SAMPLES_PER_PIXEL = 64;
    constexpr uint32 DEEP_PATH_LIMIT = 4;
    constexpr uint64 FIRST_SEED = 23;
    constexpr uint64 SECOND_SEED = 59;
    // Both proposals have density 1/(4*pi) for valid directions. The two MIS-weighted terms sum to at most one
    // per trial. At 16,384 trials, Hoeffding's two-sided bound for an error above 0.02 is about 4.1e-6.
    constexpr float64 MEAN_RADIANCE_TOLERANCE = 0.02;
    constexpr float32 MATCHED_PIXEL_TOLERANCE = 1e-3F;
    // Thanks to Eric Heitz, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs",
    // JCGT 3(2), 2014, section 3.4, https://jcgt.org/published/0003/02/03/paper.pdf#page=18.
    // The weak white furnace includes both hemispheres. With alpha = 1 and a normal view, the masking-only
    // reflected density is uniform on the sphere. Half its proposals fall below the plane and stay null.
    constexpr float64 EXPECTED_NULL_FRACTION = 0.5;
    constexpr float64 NULL_FRACTION_TOLERANCE = 0.02;
    constexpr float64 PROPOSALS_PER_CAPTURE = static_cast<float64>(IMAGE_EXTENT * IMAGE_EXTENT * SAMPLES_PER_PIXEL);
    rr::ReferenceCaptureDescription capture;
    capture.Width = IMAGE_EXTENT;
    capture.Height = IMAGE_EXTENT;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = 0.5F;
    capture.CenterRays = true;
    capture.Environment = {1, 1, 1};
    capture.TargetSamples = SAMPLES_PER_PIXEL;
    capture.RouletteDepth = DEEP_PATH_LIMIT;
    for (const uint64 seed : {FIRST_SEED, SECOND_SEED})
    {
        capture.Seed = seed;
        for (const uint32 pathLimit : {uint32{1}, DEEP_PATH_LIMIT})
        {
            capture.MaxDepth = pathLimit;
            CAPTURE(seed, pathLimit);
            Array<rr::ReferencePixel> oracle;
            Array<rr::ReferencePixel> compute;
            rr::ReferenceCaptureInfo oracleInfo;
            rr::ReferenceCaptureInfo computeInfo;
            Capture(cpu, capture, surface, oracle, oracleInfo);
            Capture(gpu, capture, surface, compute, computeInfo);
            CHECK(oracleInfo.Traversal == rr::ReferenceTraversal::CpuOracle);
            CHECK(computeInfo.Traversal == rr::ReferenceTraversal::GpuCompute);
            CHECK(oracleInfo.InvalidContributions == 0);
            CHECK(computeInfo.InvalidContributions == 0);
            const float64 cpuNullFraction = static_cast<float64>(oracleInfo.NullBsdfSamples) / PROPOSALS_PER_CAPTURE;
            const float64 gpuNullFraction = static_cast<float64>(computeInfo.NullBsdfSamples) / PROPOSALS_PER_CAPTURE;
            CAPTURE(cpuNullFraction, gpuNullFraction);
            CHECK(math::Abs(cpuNullFraction - EXPECTED_NULL_FRACTION) <= NULL_FRACTION_TOLERANCE);
            CHECK(math::Abs(gpuNullFraction - EXPECTED_NULL_FRACTION) <= NULL_FRACTION_TOLERANCE);
            const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
            CAPTURE(comparison.MaximumRadiance, comparison.MaximumDirect);
            CHECK(comparison.MaximumRadiance <= MATCHED_PIXEL_TOLERANCE);
            CHECK(comparison.MaximumDirect <= MATCHED_PIXEL_TOLERANCE);
            for (const Array<rr::ReferencePixel>* pixels : {&oracle, &compute})
            {
                INFO((pixels == &oracle ? "CPU oracle" : "GPU compute"));
                const ImageMeans means = MeasureImage(*pixels);
                CAPTURE(means.Radiance.X, expectedRadiance);
                CHECK(means.Emission == math::Vector3{});
                CHECK(means.Indirect == math::Vector3{});
                CHECK(means.Radiance == means.Direct);
                CHECK(means.Radiance.X == means.Radiance.Y);
                CHECK(means.Radiance.X == means.Radiance.Z);
                CHECK(math::Abs(static_cast<float64>(means.Radiance.X) - expectedRadiance) <= MEAN_RADIANCE_TOLERANCE);
            }
        }
    }
}

namespace
{
using ludus::renderer_tests::Double3;
using ludus::renderer_tests::MicrofacetRandomWalk;
using ludus::renderer_tests::OracleRandom;
constexpr rr::ReferenceMaterialProfile SINGLE_SCATTERING = rr::ReferenceMaterialProfile::SingleScattering;
constexpr rr::ReferenceMaterialProfile MULTIPLE_SCATTERING = rr::ReferenceMaterialProfile::MultipleScatteringGgx;
/// Gold-like RGB optical constants whose Fresnel reflectance differs strongly by channel.
constexpr StaticArray<float32, 3> GOLD_ETA{{0.143F, 0.374F, 1.442F}};
constexpr StaticArray<float32, 3> GOLD_K{{3.983F, 2.385F, 1.603F}};
/// The achromatic control repeats gold's green channel in every channel.
constexpr StaticArray<float32, 3> ACHROMATIC_ETA{{0.374F, 0.374F, 0.374F}};
constexpr StaticArray<float32, 3> ACHROMATIC_K{{2.385F, 2.385F, 2.385F}};

float64 Widen(float32 value)
{
    return static_cast<float64>(value);
}
Double3 Widen(math::Vector3 value)
{
    return {Widen(value.X), Widen(value.Y), Widen(value.Z)};
}
Double3 Widen(const StaticArray<float32, 3>& value)
{
    return {Widen(value[0]), Widen(value[1]), Widen(value[2])};
}
float64 SumChannels(Double3 value)
{
    return value.X + value.Y + value.Z;
}
/// Direction at a signed angle from the normal in the plane x = 0 of the tangent frame (+z the normal).
math::Vector3 MakeTangentDirection(float64 degrees)
{
    const float64 radians = degrees * math::kPi / 180;
    return {0, static_cast<float32>(std::sin(radians)), static_cast<float32>(std::cos(radians))};
}
/// The z = 0 quad of these tests faces -z: world (x, y, z) is tangent (x, -y, -z).
math::Vector3 ToWorld(math::Vector3 tangent)
{
    return {tangent.X, -tangent.Y, -tangent.Z};
}
/// A 4 x 4 m quad at z = 0 facing -z with one material.
QuadItem MakeTestPlane()
{
    QuadItem plane;
    plane.CornersWorld = {{{-2, -2, 0}, {-2, 2, 0}, {2, 2, 0}, {2, -2, 0}}};
    return plane;
}
QuadItem MakeWhiteMetalPlane(float32 roughness)
{
    QuadItem plane = MakeTestPlane();
    plane.BaseColor = {1, 1, 1};
    plane.Metallic = 1;
    plane.Roughness = roughness;
    return plane;
}
QuadItem
MakeConductorPlane(float32 alpha, const StaticArray<float32, 3>& eta, const StaticArray<float32, 3>& extinction)
{
    QuadItem plane = MakeTestPlane();
    plane.Model = ludus::content::scene_format::MaterialModel::Conductor;
    plane.ConductorAlpha = alpha;
    plane.ConductorEta = eta;
    plane.ConductorK = extinction;
    return plane;
}
rr::ReferenceBsdf MakeConductorBsdf(float32 alpha,
                                    const StaticArray<float32, 3>& eta,
                                    const StaticArray<float32, 3>& extinction,
                                    rr::ReferenceMaterialProfile profile)
{
    rr::ReferenceBsdf bsdf;
    bsdf.Scattering.Model = ludus::content::scene_format::MaterialModel::Conductor;
    bsdf.Scattering.AlphaU = alpha;
    bsdf.Scattering.AlphaV = alpha;
    bsdf.Scattering.Eta = eta;
    bsdf.Scattering.K = extinction;
    bsdf.Profile = profile;
    return bsdf;
}
/// Orthographic view of the test plane at `viewTangent`, a direction in the x = 0 plane of its tangent frame. The clip
/// window spans +-halfExtentWorld across the view and +-2 m along it, centred on the origin.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the window's half extent in metres, then its pixel count.
rr::ReferenceCaptureDescription MakeTiltedCapture(math::Vector3 viewTangent, float32 halfExtentWorld, uint32 extent)
{
    constexpr float32 DEPTH_SCALE = 0.25F;
    // Rays travel along -view in world space; the image y axis is the view rotated a quarter turn about x.
    const math::Vector3 rayWorld = -ToWorld(viewTangent);
    const math::Vector3 upWorld{0, rayWorld.Z, -rayWorld.Y};
    const float32 scale = 1 / halfExtentWorld;
    rr::ReferenceCaptureDescription capture;
    capture.Width = extent;
    capture.Height = extent;
    capture.OrthographicCamera = true;
    capture.CenterRays = true;
    capture.WorldToClip.Columns[0] = {scale, 0, 0, 0};
    capture.WorldToClip.Columns[1] = {0, upWorld.Y * scale, DEPTH_SCALE * rayWorld.Y, 0};
    capture.WorldToClip.Columns[2] = {0, upWorld.Z * scale, DEPTH_SCALE * rayWorld.Z, 0};
    capture.WorldToClip.Columns[3] = {0, 0, 0.5F, 1};
    return capture;
}
/// Paired sessions on one compute device; CpuOracle first, then GpuCompute.
struct PairedSessions final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    Session Cpu;
    Session Gpu;
};
/// Start both traversals; on a device that cannot run the GPU-compute reference, return the skip reason, otherwise
/// null.
const char* StartPairedSessions(PairedSessions& outSessions)
{
    if (StartComputeDevice(outSessions.Device, outSessions.Surface) == false)
    {
        return "[capability-unavailable:compute-storage] No Metal adapter";
    }
    const S enabled = Prepare(outSessions.Device, rr::ReferenceTraversal::GpuCompute, outSessions.Gpu);
    if (enabled == S::Unsupported)
    {
        return "[capability-unavailable:compute-storage] Compute storage is unavailable on this device";
    }
    REQUIRE(enabled == S::Ready);
    REQUIRE(Prepare(outSessions.Device, rr::ReferenceTraversal::CpuOracle, outSessions.Cpu) == S::Ready);
    return nullptr;
}
void UsePlane(PairedSessions& inoutSessions, const QuadItem& plane)
{
    for (Session* session : {&inoutSessions.Cpu, &inoutSessions.Gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, &plane, 1, session->Snapshot) == S::Ready);
    }
}
/// The direct radiance of a 1 x 1, one-sample capture of the plane under one unit white directional light, which is
/// f(view, light) cos(light) exactly: the continuation finds a black environment.
struct DirectionalResponse final
{
    math::Vector3 Cpu{};
    math::Vector3 Gpu{};
};
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the view then the light, as EvaluateReferenceBsdf orders them.
DirectionalResponse CaptureDirectionalResponse(PairedSessions& inoutSessions,
                                               math::Vector3 viewTangent,
                                               math::Vector3 lightTangent,
                                               rr::ReferenceMaterialProfile profile)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    rr::ReferenceCaptureDescription capture = MakeTiltedCapture(viewTangent, 0.01F, 1);
    capture.MaxDepth = 1;
    capture.RouletteDepth = 1;
    capture.TargetSamples = 1;
    capture.LightSampling = rr::ReferenceLightSampling::SeparateDirectional;
    capture.MaterialProfile = profile;
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = -ToWorld(lightTangent);
    light.Color = {1, 1, 1};
    light.Intensity = 1;
    capture.Lights = &light;
    capture.LightCount = 1;
    DirectionalResponse response;
    for (const bool isGpu : {false, true})
    {
        Session& session = isGpu == true ? inoutSessions.Gpu : inoutSessions.Cpu;
        Array<rr::ReferencePixel> pixels;
        rr::ReferenceCaptureInfo info;
        Capture(session, capture, inoutSessions.Surface, pixels, info);
        CHECK(info.MaterialProfile == profile);
        CHECK(info.InvalidContributions == 0);
        REQUIRE(pixels.GetSize() == 1);
        CHECK(pixels[0].Indirect == math::Vector3{});
        (isGpu == true ? response.Gpu : response.Cpu) = pixels[0].Direct;
    }
    return response;
}
/// Peak angle and full width at half maximum of a sampled lobe, with linear interpolation between samples.
struct LobeShape final
{
    float64 PeakDegrees = 0;
    float64 WidthDegrees = 0;
};
template <usize COUNT>
LobeShape MeasureLobe(const StaticArray<float64, COUNT>& degrees, const StaticArray<float64, COUNT>& values)
{
    usize peak = 0;
    for (usize i = 1; i < COUNT; ++i)
    {
        peak = values[i] > values[peak] ? i : peak;
    }
    const float64 half = 0.5 * values[peak];
    float64 left = degrees[0];
    for (usize i = peak; i > 0; --i)
    {
        if (values[i - 1] < half)
        {
            left =
                degrees[i - 1] + (degrees[i] - degrees[i - 1]) * (half - values[i - 1]) / (values[i] - values[i - 1]);
            break;
        }
    }
    float64 right = degrees[COUNT - 1];
    for (usize i = peak; i + 1 < COUNT; ++i)
    {
        if (values[i + 1] < half)
        {
            right = degrees[i] + (degrees[i + 1] - degrees[i]) * (values[i] - half) / (values[i] - values[i + 1]);
            break;
        }
    }
    return {degrees[peak], right - left};
}
} // namespace

// Thanks to Eric Mellino, "Writing a Portable CPU/GPU Ray Tracer in C#" (2018), Results and Limitations,
// https://mellinoe.github.io/graphics/2018/05/19/writing-a-portable-cpu-gpu-ray-tracer-in-c.html
// The demo's two Color loops motivated checking each tracer against known pixels, including rejected reflections
// and the environment reached after the last allowed scatter.
TEST_CASE("RT1 addressed rough-metal samples preserve direct light and the final environment miss",
          "[renderer][gpu][reference-compute][materials]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    UsePlane(sessions, MakeWhiteMetalPlane(1));

    constexpr uint32 EXTENT = 2;
    constexpr uint32 PIXEL_COUNT = EXTENT * EXTENT;
    constexpr uint64 SEED = 53;
    rr::ReferenceCaptureDescription capture = MakeTiltedCapture({0, 0, 1}, 1, EXTENT);
    capture.Seed = SEED;
    capture.TargetSamples = 1;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 2;
    capture.Environment = {1, 1, 1};

    // Sampler v1, row-major pixel scopes 0..3, event 0. At normal incidence on white metal with alpha = 1,
    // both proposal densities are 1/(4*pi). Each contributes z/(1+z) for positive cosine z, zero otherwise.
    // For the -Z plane use z = 2*u[3]-1 for the environment draw and 1-2*u[6] for the disk-warp reflection.
    // Freeze the results independently of either tracer: neither, reflection only, light only, then both.
    constexpr StaticArray<float32, PIXEL_COUNT> EXPECTED_DIRECT{{0, 0.34664641F, 0.24581610F, 0.95375797F}};
    constexpr uint32 REFLECTED_RAYS = 2;
    constexpr float32 RADIANCE_TOLERANCE = 1e-5F;
    for (const bool isGpu : {false, true})
    {
        CAPTURE(isGpu);
        Session& session = isGpu == true ? sessions.Gpu : sessions.Cpu;
        Array<rr::ReferencePixel> pixels;
        rr::ReferenceCaptureInfo info;
        Capture(session, capture, sessions.Surface, pixels, info);
        CHECK(info.Traversal ==
              (isGpu == true ? rr::ReferenceTraversal::GpuCompute : rr::ReferenceTraversal::CpuOracle));
        CHECK(info.SamplerVersion == 1);
        CHECK(info.InvalidContributions == 0);
        CHECK(info.NullBsdfSamples == PIXEL_COUNT - REFLECTED_RAYS);
        CHECK(info.ClosestQueries == PIXEL_COUNT + REFLECTED_RAYS);
        REQUIRE(pixels.GetSize() == PIXEL_COUNT);
        for (usize i = 0; i < PIXEL_COUNT; ++i)
        {
            CAPTURE(i);
            const rr::ReferencePixel& pixel = pixels[i];
            const float32 expected = EXPECTED_DIRECT[i];
            CHECK(pixel.Samples == 1);
            CHECK(pixel.Emission == math::Vector3{});
            CHECK(pixel.Indirect == math::Vector3{});
            CHECK(pixel.Radiance == pixel.Direct);
            CHECK(math::Distance(pixel.Direct, {expected, expected, expected}) <= RADIANCE_TOLERANCE);
        }
    }
}

TEST_CASE("RT1 directional GGX matches brush rotation and null events in paired captures",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    constexpr float32 WIDTH_U = 0.25F;
    constexpr float32 WIDTH_V = 0.7F;
    QuadItem plane = MakeConductorPlane(WIDTH_U, GOLD_ETA, GOLD_K);
    plane.BitangentAlpha = WIDTH_V;
    plane.TangentWorld = {1, 0, 0, 1};
    const math::Vector3 viewTangent = MakeTangentDirection(63);
    const math::Vector3 lightTangent = MakeTangentDirection(-54);
    const auto measure = [&]() {
        UsePlane(sessions, plane);
        const DirectionalResponse response =
            CaptureDirectionalResponse(sessions, viewTangent, lightTangent, SINGLE_SCATTERING);
        CHECK(math::Distance(response.Cpu, response.Gpu) < 0.0001F);
        return response;
    };

    const DirectionalResponse brush = measure();
    CHECK(brush.Cpu.X > 0);
    plane.TangentWorld.W = -1;
    const DirectionalResponse mirrored = measure();
    CHECK(math::Distance(brush.Gpu, mirrored.Gpu) < 0.0001F);
    plane.TangentWorld = {0, -1, 0, 1};
    const DirectionalResponse turned = measure();
    CHECK(math::Distance(brush.Gpu, turned.Gpu) > 0.01F);
    plane.ConductorAlpha = WIDTH_V;
    plane.BitangentAlpha = WIDTH_U;
    const DirectionalResponse equivalent = measure();
    CHECK(math::Distance(brush.Gpu, equivalent.Gpu) < 0.0001F);
    plane.BitangentAlpha = WIDTH_V;
    const DirectionalResponse isotropic = measure();
    plane.TangentWorld = {1, 0, 0, 1};
    CHECK(math::Distance(isotropic.Gpu, measure().Gpu) < 0.0001F);

    namespace oracle = ludus::renderer_tests;
    // An independent binary64 full-sphere integral predicts the acceptance rate, including mass below the plane.
    // 16,384 samples per seed bound binomial standard error by 0.004; allow 0.018 for stratification and quadrature.
    constexpr float64 RATE_TOLERANCE = 0.018;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    for (const float32 widthU : {WIDTH_U, WIDTH_V})
    {
        plane.ConductorAlpha = widthU;
        for (const bool isTurned : {false, true})
        {
            plane.TangentWorld = isTurned == true ? math::Vector4{0, -1, 0, 1} : math::Vector4{1, 0, 0, 1};
            UsePlane(sessions, plane);
            for (const float64 angle : {63.0, 88.0})
            {
                const math::Vector3 view = MakeTangentDirection(angle);
                const math::Vector3d viewBrush =
                    isTurned == true ? math::Vector3d{float64(view.Y), -float64(view.X), float64(view.Z)}
                                     : math::Vector3d{float64(view.X), float64(view.Y), float64(view.Z)};
                const oracle::ReflectionHemisphereMass mass =
                    oracle::IntegrateReflectionMass({float64(widthU), float64(WIDTH_V)},
                                                    oracle::NormalizeAnisotropyProbe(viewBrush));
                CAPTURE(widthU, isTurned, angle, mass.Upper, mass.Lower);
                CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
                rr::ReferenceCaptureDescription capture = MakeTiltedCapture(view, 0.01F, 16);
                capture.MaxDepth = 2;
                capture.RouletteDepth = 2;
                capture.TargetSamples = 64;
                capture.Environment = {1, 1, 1};
                for (const uint64 seed : {23, 59})
                {
                    capture.Seed = seed;
                    Array<rr::ReferencePixel> cpuPixels;
                    Array<rr::ReferencePixel> gpuPixels;
                    rr::ReferenceCaptureInfo cpuInfo;
                    rr::ReferenceCaptureInfo gpuInfo;
                    Capture(sessions.Cpu, capture, sessions.Surface, cpuPixels, cpuInfo);
                    Capture(sessions.Gpu, capture, sessions.Surface, gpuPixels, gpuInfo);
                    CHECK(cpuInfo.InvalidContributions == 0);
                    CHECK(gpuInfo.InvalidContributions == 0);
                    const float64 proposals = float64(capture.Width * capture.Height * capture.TargetSamples);
                    const float64 cpuAccepted = 1 - float64(cpuInfo.NullBsdfSamples) / proposals;
                    const float64 gpuAccepted = 1 - float64(gpuInfo.NullBsdfSamples) / proposals;
                    CAPTURE(seed, cpuAccepted, gpuAccepted);
                    CHECK(math::Abs(cpuAccepted - mass.Upper) <= RATE_TOLERANCE);
                    CHECK(math::Abs(gpuAccepted - mass.Upper) <= RATE_TOLERANCE);
                    const Comparison comparison = Compare(cpuPixels, gpuPixels, capture.TargetSamples);
                    CHECK(comparison.MaximumRadiance <= 0.001F);
                    CHECK(comparison.MaximumDirect <= 0.001F);
                    CHECK(comparison.MaximumIndirect <= 0.001F);
                }
            }
        }
    }
}

TEST_CASE("RT1 disk-warp and spherical-cap proposals match normal-view control and paired grazing means",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    namespace oracle = ludus::renderer_tests;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    // 16 x 16 px * 64 spp = 16,384 proposals per seed; binomial SE <= 0.0039.
    constexpr float64 RATE_TOLERANCE = 0.018;
    constexpr float32 MATCHED_PIXEL_TOLERANCE = 0.001F;
    // Both proposals estimate the same white-furnace integral over independent stratified coordinates.
    constexpr float64 PROPOSAL_MEAN_TOLERANCE = 0.015;
    constexpr uint32 INVALID_PROPOSAL_VALUE = 99;
    const StaticArray<rr::ReferenceVisibleNormalProposal, 2> proposals{{
        rr::ReferenceVisibleNormalProposal::DiskWarp,
        rr::ReferenceVisibleNormalProposal::SphericalCap,
    }};

    // Reject invalid proposal enum explicitly.
    {
        rr::ReferenceCaptureDescription invalid = MakeTiltedCapture({0, 0, 1}, 0.01F, 1);
        invalid.VisibleNormalProposal = static_cast<rr::ReferenceVisibleNormalProposal>(INVALID_PROPOSAL_VALUE);
        rr::ReferenceCapture handle;
        CHECK(sessions.Cpu.Renderer.BeginReferenceCapture(sessions.Cpu.Snapshot, invalid, handle) ==
              S::InvalidDescription);
        CHECK(sessions.Gpu.Renderer.BeginReferenceCapture(sessions.Gpu.Snapshot, invalid, handle) ==
              S::InvalidDescription);
    }

    // Analytic normal-view control across width pairs, including swap invariance, nearly equal, elongated and
    // isotropic.
    const StaticArray<oracle::DistributionWidths, 6> widthPairs{{
        {0.25, 0.7},
        {0.7, 0.25},
        {0.49, 0.51},
        {0.05, 0.95},
        {0.7, 0.7},
        {1.0, 1.0},
    }};
    for (const oracle::DistributionWidths widths : widthPairs)
    {
        QuadItem plane = MakeConductorPlane(static_cast<float32>(widths.X), GOLD_ETA, GOLD_K);
        plane.BitangentAlpha = static_cast<float32>(widths.Y);
        plane.TangentWorld = {1, 0, 0, 1};
        UsePlane(sessions, plane);
        const float64 analyticAccepted = oracle::EvaluateAnalyticNormalViewAcceptance(widths);
        const float64 analyticNull = 1 - analyticAccepted;
        const oracle::ReflectionHemisphereMass mass = oracle::IntegrateReflectionMassStretched(widths, {0, 0, 1});
        CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
        CHECK(math::Abs(mass.Upper - analyticAccepted) < QUADRATURE_TOLERANCE);
        rr::ReferenceCaptureDescription capture = MakeTiltedCapture({0, 0, 1}, 0.01F, 16);
        capture.MaxDepth = 2;
        capture.RouletteDepth = 2;
        capture.TargetSamples = 64;
        capture.Environment = {1, 1, 1};
        StaticArray<math::Vector3, 2> cpuMeans{};
        StaticArray<math::Vector3, 2> gpuMeans{};
        for (usize proposalIndex = 0; proposalIndex < proposals.GetSize(); ++proposalIndex)
        {
            capture.VisibleNormalProposal = proposals[proposalIndex];
            for (const uint64 seed : {uint64{23}, uint64{59}, uint64{97}})
            {
                capture.Seed = seed;
                Array<rr::ReferencePixel> cpuPixels;
                Array<rr::ReferencePixel> gpuPixels;
                rr::ReferenceCaptureInfo cpuInfo;
                rr::ReferenceCaptureInfo gpuInfo;
                Capture(sessions.Cpu, capture, sessions.Surface, cpuPixels, cpuInfo);
                Capture(sessions.Gpu, capture, sessions.Surface, gpuPixels, gpuInfo);
                CHECK(cpuInfo.InvalidContributions == 0);
                CHECK(gpuInfo.InvalidContributions == 0);
                CHECK(cpuInfo.VisibleNormalProposal == proposals[proposalIndex]);
                CHECK(gpuInfo.VisibleNormalProposal == proposals[proposalIndex]);
                const float64 totalProposals =
                    static_cast<float64>(capture.Width * capture.Height * capture.TargetSamples);
                const float64 cpuNull = static_cast<float64>(cpuInfo.NullBsdfSamples) / totalProposals;
                const float64 gpuNull = static_cast<float64>(gpuInfo.NullBsdfSamples) / totalProposals;
                const float64 cpuAccepted = 1 - cpuNull;
                const float64 gpuAccepted = 1 - gpuNull;
                CAPTURE(widths.X,
                        widths.Y,
                        proposalIndex,
                        seed,
                        cpuAccepted,
                        gpuAccepted,
                        cpuNull,
                        gpuNull,
                        analyticAccepted,
                        analyticNull);
                CHECK(math::Abs(cpuAccepted - analyticAccepted) <= RATE_TOLERANCE);
                CHECK(math::Abs(gpuAccepted - analyticAccepted) <= RATE_TOLERANCE);
                CHECK(math::Abs(cpuNull - analyticNull) <= RATE_TOLERANCE);
                CHECK(math::Abs(gpuNull - analyticNull) <= RATE_TOLERANCE);
                const Comparison comparison = Compare(cpuPixels, gpuPixels, capture.TargetSamples);
                CHECK(comparison.MaximumRadiance <= MATCHED_PIXEL_TOLERANCE);
                CHECK(comparison.MaximumDirect <= MATCHED_PIXEL_TOLERANCE);
                CHECK(comparison.MaximumIndirect <= MATCHED_PIXEL_TOLERANCE);
                cpuMeans[proposalIndex] = cpuMeans[proposalIndex] + MeasureImage(cpuPixels).Radiance * (1.0F / 3.0F);
                gpuMeans[proposalIndex] = gpuMeans[proposalIndex] + MeasureImage(gpuPixels).Radiance * (1.0F / 3.0F);
            }
        }
        CHECK(math::Distance(cpuMeans[0], cpuMeans[1]) <= static_cast<float32>(PROPOSAL_MEAN_TOLERANCE));
        CHECK(math::Distance(gpuMeans[0], gpuMeans[1]) <= static_cast<float32>(PROPOSAL_MEAN_TOLERANCE));
    }

    // Grazing views along and across the brush for (0.25, 0.7), elongated (0.05, 0.95), nearly equal (0.49, 0.51) and
    // isotropic (0.7, 0.7).
    const StaticArray<oracle::DistributionWidths, 4> grazingWidths{{
        {0.25, 0.7},
        {0.05, 0.95},
        {0.49, 0.51},
        {0.7, 0.7},
    }};
    for (const oracle::DistributionWidths widths : grazingWidths)
    {
        QuadItem plane = MakeConductorPlane(static_cast<float32>(widths.X), GOLD_ETA, GOLD_K);
        plane.BitangentAlpha = static_cast<float32>(widths.Y);
        for (const bool isTurned : {false, true})
        {
            plane.TangentWorld = isTurned == true ? math::Vector4{0, -1, 0, 1} : math::Vector4{1, 0, 0, 1};
            UsePlane(sessions, plane);
            const math::Vector3 view = MakeTangentDirection(88.0);
            const math::Vector3d viewBrush = isTurned == true
                                                 ? math::Vector3d{float64(view.Y), -float64(view.X), float64(view.Z)}
                                                 : math::Vector3d{float64(view.X), float64(view.Y), float64(view.Z)};
            const oracle::ReflectionHemisphereMass mass =
                oracle::IntegrateReflectionMassStretched(widths, oracle::NormalizeAnisotropyProbe(viewBrush));
            CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
            rr::ReferenceCaptureDescription capture = MakeTiltedCapture(view, 0.01F, 16);
            capture.MaxDepth = 2;
            capture.RouletteDepth = 2;
            capture.TargetSamples = 64;
            capture.Environment = {1, 1, 1};
            StaticArray<math::Vector3, 2> cpuMeans{};
            StaticArray<math::Vector3, 2> gpuMeans{};
            for (usize proposalIndex = 0; proposalIndex < proposals.GetSize(); ++proposalIndex)
            {
                capture.VisibleNormalProposal = proposals[proposalIndex];
                for (const uint64 seed : {uint64{23}, uint64{59}, uint64{97}})
                {
                    capture.Seed = seed;
                    Array<rr::ReferencePixel> cpuPixels;
                    Array<rr::ReferencePixel> gpuPixels;
                    rr::ReferenceCaptureInfo cpuInfo;
                    rr::ReferenceCaptureInfo gpuInfo;
                    Capture(sessions.Cpu, capture, sessions.Surface, cpuPixels, cpuInfo);
                    Capture(sessions.Gpu, capture, sessions.Surface, gpuPixels, gpuInfo);
                    CHECK(cpuInfo.InvalidContributions == 0);
                    CHECK(gpuInfo.InvalidContributions == 0);
                    CHECK(cpuInfo.VisibleNormalProposal == proposals[proposalIndex]);
                    CHECK(gpuInfo.VisibleNormalProposal == proposals[proposalIndex]);
                    const float64 totalProposals =
                        static_cast<float64>(capture.Width * capture.Height * capture.TargetSamples);
                    const float64 cpuNull = static_cast<float64>(cpuInfo.NullBsdfSamples) / totalProposals;
                    const float64 gpuNull = static_cast<float64>(gpuInfo.NullBsdfSamples) / totalProposals;
                    const float64 cpuAccepted = 1 - cpuNull;
                    const float64 gpuAccepted = 1 - gpuNull;
                    CAPTURE(widths.X,
                            widths.Y,
                            isTurned,
                            proposalIndex,
                            seed,
                            cpuAccepted,
                            gpuAccepted,
                            cpuNull,
                            gpuNull,
                            mass.Upper,
                            mass.Lower);
                    CHECK(math::Abs(cpuAccepted - mass.Upper) <= RATE_TOLERANCE);
                    CHECK(math::Abs(gpuAccepted - mass.Upper) <= RATE_TOLERANCE);
                    CHECK(math::Abs(cpuNull - mass.Lower) <= RATE_TOLERANCE);
                    CHECK(math::Abs(gpuNull - mass.Lower) <= RATE_TOLERANCE);
                    const Comparison comparison = Compare(cpuPixels, gpuPixels, capture.TargetSamples);
                    CHECK(comparison.MaximumRadiance <= MATCHED_PIXEL_TOLERANCE);
                    CHECK(comparison.MaximumDirect <= MATCHED_PIXEL_TOLERANCE);
                    CHECK(comparison.MaximumIndirect <= MATCHED_PIXEL_TOLERANCE);
                    cpuMeans[proposalIndex] =
                        cpuMeans[proposalIndex] + MeasureImage(cpuPixels).Radiance * (1.0F / 3.0F);
                    gpuMeans[proposalIndex] =
                        gpuMeans[proposalIndex] + MeasureImage(gpuPixels).Radiance * (1.0F / 3.0F);
                }
            }
            CHECK(math::Distance(cpuMeans[0], cpuMeans[1]) <= static_cast<float32>(PROPOSAL_MEAN_TOLERANCE));
            CHECK(math::Distance(gpuMeans[0], gpuMeans[1]) <= static_cast<float32>(PROPOSAL_MEAN_TOLERANCE));
        }
    }
}

TEST_CASE("RT1 scalar glTF metal rotates toward the signed bitangent",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    namespace format = ludus::content::scene_format;
    QuadItem plane = MakeWhiteMetalPlane(0.5F);
    plane.Model = format::MaterialModel::AnisotropicMetal;
    plane.ConductorAlpha = 0.7F;
    plane.BitangentAlpha = 0.25F;
    plane.TangentWorld = {1, 0, 0, 1};
    constexpr float32 ROTATION_RADIANS = 0.6F;
    constexpr float32 RESPONSE_TOLERANCE = 0.0001F;
    const math::Vector3 viewTangent = MakeTangentDirection(45);
    math::Vector3 lightTangent;
    REQUIRE(math::TryNormalize(math::Vector3{0.18F, -0.35F, 1}, lightTangent) == math::MathStatus::Success);
    rr::ReferenceBsdf point;
    point.Scattering.Model = plane.Model;
    point.Scattering.AlphaU = plane.ConductorAlpha;
    point.Scattering.AlphaV = plane.BitangentAlpha;
    for (const float32 handedness : {1.0F, -1.0F})
    {
        plane.TangentWorld.W = handedness;
        plane.AnisotropyRotationRadians = ROTATION_RADIANS;
        UsePlane(sessions, plane);
        const DirectionalResponse response =
            CaptureDirectionalResponse(sessions, viewTangent, lightTangent, SINGLE_SCATTERING);
        // Expand the angle in the known planar frame independently of the runtime's rotation code.
        point.Scattering.CoatingThickness = 0;
        point.TangentWorld = {math::Cos(ROTATION_RADIANS), -handedness * math::Sin(ROTATION_RADIANS), 0, handedness};
        rr::ReferenceBsdfEvaluation expected;
        REQUIRE(rr::EvaluateReferenceBsdf(point, {0, 0, -1}, ToWorld(viewTangent), ToWorld(lightTangent), expected) ==
                S::Ready);
        CHECK(math::Distance(response.Cpu, expected.Value * lightTangent.Z) < RESPONSE_TOLERANCE);
        CHECK(math::Distance(response.Gpu, expected.Value * lightTangent.Z) < RESPONSE_TOLERANCE);
    }
}

TEST_CASE("RT1 scalar anisotropy under a rectangular emitter matches directional quadrature",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    namespace format = ludus::content::scene_format;
    namespace trial = ludus::renderer_tests::brush;
    constexpr usize QUADRATURE_SIDE = 96;
    constexpr uint32 CAPTURE_EXTENT = 16;
    constexpr uint32 SAMPLES_PER_PIXEL = 32;
    constexpr float32 CAPTURE_HALF_EXTENT_METERS = 0.0001F;
    constexpr usize QUAD_COUNT = 2;
    StaticArray<QuadItem, QUAD_COUNT> quads;
    QuadItem& plane = quads[0];
    plane = MakeWhiteMetalPlane(trial::ROUGHNESS);
    plane.Model = format::MaterialModel::AnisotropicMetal;
    plane.BitangentAlpha = trial::NARROW_ALPHA;
    QuadItem& emitter = quads[1];
    emitter.CornersWorld = {{
        {trial::LEFT, -trial::HALF_HEIGHT, -1},
        {trial::RIGHT, -trial::HALF_HEIGHT, -1},
        {trial::RIGHT, trial::HALF_HEIGHT, -1},
        {trial::LEFT, trial::HALF_HEIGHT, -1},
    }};
    emitter.Model = format::MaterialModel::Diffuse;
    emitter.BaseColor = {};
    emitter.Emission = {1, 1, 1};
    emitter.IsEmissionTwoSided = false;
    StaticArray<trial::Sweep, trial::VIEW_COUNT> cpu{};
    StaticArray<trial::Sweep, trial::VIEW_COUNT> gpu{};
    StaticArray<trial::Sweep, trial::VIEW_COUNT> quadrature{};
    for (usize index = 0; index < trial::BRUSH_COUNT; ++index)
    {
        const trial::Brush brush = trial::BRUSHES[index];
        plane.ConductorAlpha = brush.IsEqual == true ? trial::NARROW_ALPHA : trial::WIDE_ALPHA;
        plane.TangentWorld = {1, 0, 0, brush.IsMirrored == true ? -1.0F : 1.0F};
        plane.AnisotropyRotationRadians = float32(math::DegreesToRadians(brush.Degrees));
        for (Session* session : {&sessions.Cpu, &sessions.Gpu})
        {
            REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
            REQUIRE(BuildQuadSnapshot(session->Renderer,
                                      session->Program,
                                      quads.GetData(),
                                      quads.GetSize(),
                                      session->Snapshot) == S::Ready);
        }
        for (usize row = 0; row < trial::VIEW_COUNT; ++row)
        {
            const float64 angle = trial::VIEWS[row];
            const math::Vector3 view = MakeTangentDirection(angle);
            const float64 expected = trial::IntegrateRectangle(angle, brush, QUADRATURE_SIDE);
            quadrature[row][index] = expected;
            // A tiny window keeps the rays near the quadrature point and lets the GPU trace 8192 paths
            // across pixels instead of waiting for 8192 sequential sample submissions.
            rr::ReferenceCaptureDescription capture =
                MakeTiltedCapture(view, CAPTURE_HALF_EXTENT_METERS, CAPTURE_EXTENT);
            capture.MaxDepth = 2;
            capture.RouletteDepth = 2;
            capture.TargetSamples = SAMPLES_PER_PIXEL;
            capture.Seed = 1397;
            for (Session* session : {&sessions.Cpu, &sessions.Gpu})
            {
                Array<rr::ReferencePixel> pixels;
                rr::ReferenceCaptureInfo info;
                Capture(*session, capture, sessions.Surface, pixels, info);
                CHECK(info.InvalidContributions == 0);
                REQUIRE(pixels.GetSize() == CAPTURE_EXTENT * CAPTURE_EXTENT);
                float64 sum = 0;
                for (const rr::ReferencePixel& pixel : pixels)
                {
                    sum += float64(pixel.Radiance.X);
                }
                const float64 radiance = sum / float64(pixels.GetSize());
                (session == &sessions.Cpu ? cpu : gpu)[row][index] = radiance;
                CAPTURE(brush.Degrees, brush.IsMirrored, brush.IsEqual, angle, expected, radiance, info.Traversal);
                SUCCEED("RT1 " << angle << " " << brush.Degrees << " " << brush.IsMirrored << " " << brush.IsEqual
                               << " " << (session == &sessions.Cpu ? "cpu" : "gpu") << " " << radiance << " "
                               << expected);
                CHECK(math::Abs(radiance - expected) <= 0.035 * expected);
            }
        }
    }
    for (usize row = 0; row < trial::VIEW_COUNT; ++row)
    {
        const float64 axis = trial::MeasureAxis(quadrature[row]);
        const float64 cpuAxis = trial::MeasureAxis(cpu[row]);
        const float64 gpuAxis = trial::MeasureAxis(gpu[row]);
        CAPTURE(row, axis, cpuAxis, gpuAxis);
        CHECK(math::Abs(cpuAxis - axis) < 2);
        CHECK(math::Abs(gpuAxis - axis) < 2);
        SUCCEED("RT1 axis " << trial::VIEWS[row] << " " << axis << " " << cpuAxis << " " << gpuAxis);
    }
}

TEST_CASE("RT1 smooths the camera-visible atmosphere on CPU and GPU", "[renderer][gpu][reference-compute]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    QuadItem plane = MakeTestPlane();
    for (math::Vector3& cornerWorld : plane.CornersWorld)
    {
        cornerWorld.X += 10;
        cornerWorld.Z += 10;
    }
    UsePlane(sessions, plane);

    // A coarse map with distinct rows and columns makes the interpolation weights observable in linear RGB.
    constexpr uint32 SIDE = 2;
    const StaticArray<math::Vector4, SIDE * SIDE> texels{{{1, 2, 3, 1}, {5, 6, 7, 1}, {3, 4, 5, 1}, {7, 8, 9, 1}}};
    rr::EnvironmentDescription source;
    source.PixelsOrNull = texels.GetData();
    source.Width = SIDE;
    source.Height = SIDE;
    source.FilterWidth = 16;
    source.FilterSamples = 16;
    source.CpuByteBudget = CPU_BUDGET;
    rr::EnvironmentMap environment;
    S status = environment.Initialize(sessions.Device, source);
    const uint64 started = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - started < TIMEOUT)
    {
        threading::YieldThread();
        status = environment.GetStatus();
    }
    REQUIRE(status == S::Ready);

    rr::AtmosphereDescription atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.SolarIlluminance = {};
    rr::ReferenceCaptureDescription capture = MakeTiltedCapture({0, 0, 1}, 0.01F, 1);
    capture.TargetSamples = 1;
    capture.MaxDepth = 1;
    capture.EnvironmentTextureOrNull = &environment;
    capture.AtmosphereBackgroundOrNull = &atmosphere;

    const auto checkSky = [&](math::Vector3 expected) {
        for (Session* session : {&sessions.Cpu, &sessions.Gpu})
        {
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(*session, capture, sessions.Surface, pixels, info);
            REQUIRE(pixels.GetSize() == 1);
            CHECK(info.InvalidContributions == 0);
            CHECK(pixels[0].Radiance == pixels[0].Emission);
            CHECK(pixels[0].Direct == math::Vector3{});
            CHECK(pixels[0].Indirect == math::Vector3{});
            constexpr float32 RGB_TOLERANCE = 2e-5F;
            CHECK(math::Length(pixels[0].Emission - expected) <= RGB_TOLERANCE);
        }
    };

    {
        INFO("Imported environment, nearest texel at the equator");
        atmosphere.ShouldLightScene = false;
        checkSky({3, 4, 5});
    }
    atmosphere.ShouldLightScene = true;
    {
        INFO("Atmosphere at the equator, halfway between rows");
        checkSky({2, 3, 4});
    }
    {
        INFO("Atmosphere at the longitude seam, halfway between all four texels");
        const math::Vector4 horizontal = capture.WorldToClip.Columns[0];
        capture.WorldToClip.Columns[0] = capture.WorldToClip.Columns[2];
        capture.WorldToClip.Columns[2] = -horizontal;
        checkSky({4, 5, 6});
    }
    {
        INFO("Atmosphere above the northmost texel center");
        capture.WorldToClip = MakeTiltedCapture({0, 0.8F, 0.6F}, 0.01F, 1).WorldToClip;
        checkSky({1, 2, 3});
    }
}

TEST_CASE("RT1 draws celestial disks and planet points on CPU and GPU", "[renderer][gpu][reference-compute]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    const char* skipReasonOrNull = StartPairedSessions(sessions);
    if (skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    QuadItem plane = MakeTestPlane();
    for (math::Vector3& cornerWorld : plane.CornersWorld)
    {
        cornerWorld.X += 10;
    }
    UsePlane(sessions, plane);

    const math::Vector3 directionWorld{0, 0, 1};
    rr::ReferenceCaptureDescription capture = MakeTiltedCapture(directionWorld, 0.01F, 1);
    capture.MaxDepth = 1;
    capture.WorldToClip.Columns[3].Z = 0;
    rr::AtmosphereDescription sky;
    sky.IsEnabled = true;
    sky.SurfaceAnchorWorld = capture.CameraPosition;
    sky.SurfaceUpWorld = directionWorld;
    sky.DirectionToSunWorld = directionWorld;
    sky.SolarIlluminance = {0.02F, 0, 0};
    capture.AtmosphereBackgroundOrNull = &sky;

    const auto checkSky = [&](math::Vector3 minimum, math::Vector3 maximum) {
        Array<rr::ReferencePixel> oracle;
        Array<rr::ReferencePixel> compute;
        rr::ReferenceCaptureInfo oracleInfo;
        rr::ReferenceCaptureInfo computeInfo;
        Capture(sessions.Cpu, capture, sessions.Surface, oracle, oracleInfo);
        Capture(sessions.Gpu, capture, sessions.Surface, compute, computeInfo);
        const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
        constexpr float32 PARITY_TOLERANCE = 2e-3F;
        CHECK(comparison.MaximumRadiance <= PARITY_TOLERANCE);
        CHECK(comparison.MaximumEmission <= PARITY_TOLERANCE);
        CHECK(comparison.MaximumDirect == 0);
        CHECK(comparison.MaximumIndirect == 0);
        const rr::ReferencePixel pixel = oracle[0];
        CHECK(pixel.Radiance == pixel.Emission);
        CHECK(pixel.Direct == math::Vector3{});
        CHECK(pixel.Indirect == math::Vector3{});
        CHECK(pixel.Emission.X >= minimum.X);
        CHECK(pixel.Emission.Y >= minimum.Y);
        CHECK(pixel.Emission.Z >= minimum.Z);
        CHECK(pixel.Emission.X <= maximum.X);
        CHECK(pixel.Emission.Y <= maximum.Y);
        CHECK(pixel.Emission.Z <= maximum.Z);
    };
    INFO("Sun disk at zenith");
    checkSky({100, 0, 0}, {400, 0, 0});

    sky.Celestial.IsEnabled = true;
    sky.Celestial.DirectionToMoonWorld = directionWorld;
    sky.Celestial.DirectionToSunAtMoonWorld = -directionWorld;
    sky.Celestial.LunarAngularRadiusRadians = rr::CelestialBackgroundDescription::DEFAULT_LUNAR_RADIUS_RADIANS;
    sky.Celestial.LunarPeakRadiance = {0, 4, 0};
    INFO("Full Moon occludes the Sun");
    checkSky({0, 3, 0}, {0, 4, 0});

    sky.Celestial.DirectionToSunAtMoonWorld = directionWorld;
    INFO("Unlit lunar disk still occludes the Sun");
    checkSky({}, {});

    sky.Celestial.LunarAngularRadiusRadians = 0;
    sky.SolarIlluminance = {};
    sky.Celestial.Planets[0] = { .DirectionWorld = directionWorld, .Illuminance = {0, 0, 1e-5F} };
    INFO("Unresolved planet disappears behind the ground");
    checkSky({0, 0, 8}, {0, 0, 14});
    for (Session* session : {&sessions.Cpu, &sessions.Gpu})
    {
        rr::ReferenceCapture handle;
        const S begun = session->Renderer.BeginReferenceCapture(session->Snapshot, capture, handle);
        REQUIRE((begun == S::Ready || begun == S::Pending));
        REQUIRE(Run(session->Renderer, handle, sessions.Surface) == S::Ready);
        rr::ReferenceCaptureInfo before;
        REQUIRE(session->Renderer.GetReferenceCaptureInfo(handle, before) == S::Ready);

        // Update reads the new fields even though the caller reused the description and its address.
        sky.Celestial.LunarAngularRadiusRadians = -1;
        CHECK(session->Renderer.UpdateReferenceCapture(handle, session->Snapshot, capture) == S::InvalidDescription);
        CHECK(session->Renderer.GetStatus(handle) == S::Ready);
        sky.Celestial.LunarAngularRadiusRadians = 0;
        sky.SurfaceUpWorld = -directionWorld;
        const S replaced = session->Renderer.UpdateReferenceCapture(handle, session->Snapshot, capture);
        REQUIRE((replaced == S::Ready || replaced == S::Pending));
        REQUIRE(Run(session->Renderer, handle, sessions.Surface) == S::Ready);
        rr::ReferenceCaptureInfo after;
        REQUIRE(session->Renderer.GetReferenceCaptureInfo(handle, after) == S::Ready);
        CHECK(after.Revision > before.Revision);
        rr::ReferencePixel pixel;
        REQUIRE(session->Renderer.CopyReferencePixels(handle, &pixel, 1) == S::Ready);
        CHECK(pixel.Radiance == math::Vector3{});
        CHECK(pixel.Samples == capture.TargetSamples);
        REQUIRE(session->Renderer.Release(handle) == S::Ready);
        sky.SurfaceUpWorld = directionWorld;
    }

    sky.SurfaceUpWorld = directionWorld;
    plane = MakeTestPlane();
    for (math::Vector3& cornerWorld : plane.CornersWorld)
    {
        cornerWorld.Z = 1;
    }
    UsePlane(sessions, plane);
    INFO("Geometry occludes the celestial background");
    checkSky({}, {});
}

TEST_CASE("RT1 draws the same procedural star field on CPU and GPU", "[renderer][gpu][reference-compute]")
{
    struct Shutdown final
    {
        ~Shutdown()
        {
            rhi::Shutdown();
        }
    } shutdown;
    PairedSessions sessions;
    const char* skipReasonOrNull = StartPairedSessions(sessions);
    if (skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    QuadItem plane = MakeTestPlane();
    for (math::Vector3& cornerWorld : plane.CornersWorld)
    {
        cornerWorld.X += 10;
    }
    UsePlane(sessions, plane);

    constexpr uint32 EXTENT = 32;
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({0, 0, -2}, EXTENT, EXTENT);
    capture.TargetSamples = 2;
    capture.MaxDepth = 1;
    rr::AtmosphereDescription sky;
    sky.IsEnabled = true;
    sky.SurfaceAnchorWorld = capture.CameraPosition;
    sky.SurfaceUpWorld = {0, 0, 1};
    sky.Celestial.IsEnabled = true;
    sky.Celestial.StarRadiance = 4;
    capture.AtmosphereBackgroundOrNull = &sky;

    Array<rr::ReferencePixel> oracle;
    Array<rr::ReferencePixel> compute;
    rr::ReferenceCaptureInfo oracleInfo;
    rr::ReferenceCaptureInfo computeInfo;
    Capture(sessions.Cpu, capture, sessions.Surface, oracle, oracleInfo);
    Capture(sessions.Gpu, capture, sessions.Surface, compute, computeInfo);
    const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
    constexpr float32 PARITY_TOLERANCE = 2e-3F;
    CHECK(comparison.MaximumRadiance <= PARITY_TOLERANCE);
    CHECK(comparison.MaximumEmission <= PARITY_TOLERANCE);
    CHECK(comparison.MaximumDirect == 0);
    CHECK(comparison.MaximumIndirect == 0);
    CHECK(comparison.CpuMean.X > 0.01F);
}

TEST_CASE("RT1 multiple-scattering GGX white furnace approaches unit radiance on CPU and GPU",
          "[renderer][gpu][reference-compute][materials][multiple-scattering]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    // The single-scattering baseline is the rough-metal furnace above. The compensated profile restores the energy
    // lost between microfacets at one scattering event, so its furnace target is one at every depth. The grazing case
    // (roughness 0.06, 89.75 degrees) and the fully rough normal-incidence baseline come from the Imageworks review.
    struct FurnaceCase final
    {
        float32 Roughness = 0;
        float64 Degrees = 0;
    };
    const FurnaceCase cases[]{{1, 0}, {1, 60}, {1, 85}, {0.5F, 0}, {0.5F, 75}, {0.25F, 45}, {0.06F, 0}, {0.06F, 89.75}};
    constexpr uint32 IMAGE_EXTENT = 16;
    constexpr uint32 SAMPLES_PER_PIXEL = 64;
    constexpr uint32 DEEP_PATH_LIMIT = 4;
    constexpr uint64 SEEDS[]{23, 59};
    // As in the single-scattering furnace, each MIS-weighted trial is bounded and 16,384 trials per seed bound the
    // mean error by 0.02 except with probability about 4e-6; the BSDF-level sweep checks 0.01 deterministically.
    constexpr float64 MEAN_RADIANCE_TOLERANCE = 0.02;
    constexpr float32 MATCHED_PIXEL_TOLERANCE = 1e-3F;
    float64 largestError = 0;
    for (const FurnaceCase& furnace : cases)
    {
        UsePlane(sessions, MakeWhiteMetalPlane(furnace.Roughness));
        rr::ReferenceCaptureDescription capture =
            MakeTiltedCapture(MakeTangentDirection(furnace.Degrees), 0.005F, IMAGE_EXTENT);
        capture.Environment = {1, 1, 1};
        capture.TargetSamples = SAMPLES_PER_PIXEL;
        capture.RouletteDepth = DEEP_PATH_LIMIT;
        capture.MaterialProfile = MULTIPLE_SCATTERING;
        for (const uint64 seed : SEEDS)
        {
            capture.Seed = seed;
            for (const uint32 pathLimit : {uint32{1}, DEEP_PATH_LIMIT})
            {
                capture.MaxDepth = pathLimit;
                CAPTURE(furnace.Roughness, furnace.Degrees, seed, pathLimit);
                Array<rr::ReferencePixel> oracle;
                Array<rr::ReferencePixel> compute;
                rr::ReferenceCaptureInfo oracleInfo;
                rr::ReferenceCaptureInfo computeInfo;
                Capture(sessions.Cpu, capture, sessions.Surface, oracle, oracleInfo);
                Capture(sessions.Gpu, capture, sessions.Surface, compute, computeInfo);
                CHECK(oracleInfo.MaterialProfile == MULTIPLE_SCATTERING);
                CHECK(computeInfo.MaterialProfile == MULTIPLE_SCATTERING);
                CHECK(oracleInfo.InvalidContributions == 0);
                CHECK(computeInfo.InvalidContributions == 0);
                const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
                CAPTURE(comparison.MaximumRadiance, comparison.MaximumDirect);
                CHECK(comparison.MaximumRadiance <= MATCHED_PIXEL_TOLERANCE);
                for (const Array<rr::ReferencePixel>* pixels : {&oracle, &compute})
                {
                    INFO((pixels == &oracle ? "CPU oracle" : "GPU compute"));
                    const ImageMeans means = MeasureImage(*pixels);
                    CAPTURE(means.Radiance.X);
                    CHECK(means.Indirect == math::Vector3{});
                    CHECK(means.Radiance.X == means.Radiance.Y);
                    CHECK(means.Radiance.X == means.Radiance.Z);
                    const float64 error = std::fabs(Widen(means.Radiance.X) - 1);
                    largestError = std::fmax(largestError, error);
                    CHECK(error <= MEAN_RADIANCE_TOLERANCE);
                }
            }
        }
    }
    WARN("Largest multiple-scattering furnace capture error: " << largestError);
}

namespace
{
// Thanks to Juan Diego Fdez-Agüera, "A Multiple-scattering Microfacet Model for Real-time Image-based Lighting",
// JCGT 8(1), 2019, §1.2, https://jcgt.org/published/0008/01/03/. Uniform illumination turns the sphere's
// raw radiance into a measurement of directional albedo across its visible normals.
constexpr math::Vector3 FURNACE_ENVIRONMENT{1, 1, 1};
constexpr float32 FURNACE_HALF_EXTENT_WORLD = 1.25F * REFERENCE_SPHERE_RADIUS_WORLD;
constexpr uint32 FURNACE_EXTENT = 48;
constexpr usize FURNACE_BAND_COUNT = 4;
constexpr StaticArray<float32, FURNACE_BAND_COUNT> FURNACE_BAND_RADII{{0.35F, 0.70F, 0.89F, 0.96F}};
constexpr float32 FURNACE_BACKGROUND_RADIUS = 1.05F;
constexpr float32 FURNACE_CONTROL_ALBEDO = 0.5F;

void UseWhiteFurnaceSphere(PairedSessions& inoutSessions, float32 roughness, bool isDiffuseControl)
{
    for (Session* session : {&inoutSessions.Cpu, &inoutSessions.Gpu})
    {
        rr::Renderer& renderer = session->Renderer;
        rr::Mesh mesh;
        REQUIRE(CreateSphereMesh(renderer, NormalLayout::Matched, SpherePoles::Closed, mesh) == S::Ready);
        rr::LitMaterialDescription material;
        material.Surface.Tint = {1, 1, 1, 1};
        material.Metallic = 1;
        material.Roughness = roughness;
        if (isDiffuseControl == true)
        {
            material.Surface.Tint = {FURNACE_CONTROL_ALBEDO, FURNACE_CONTROL_ALBEDO, FURNACE_CONTROL_ALBEDO, 1};
            material.Metallic = 0;
            material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
        }
        rr::MaterialVersion version;
        rr::LightSelection selection;
        S status = renderer.CreateLitMaterial(session->Program, material, version, selection);
        const uint64 startedTicks = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - startedTicks < TIMEOUT)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = renderer.GetStatus(version);
        }
        REQUIRE(status == S::Ready);
        rr::SceneItem item;
        item.SourceId = 1;
        item.Geometry = mesh;
        item.Surface = version;
        REQUIRE(renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(renderer.CreateSnapshot(&item, 1, session->Snapshot) == S::Ready);
        REQUIRE(renderer.Release(version) == S::Ready);
        REQUIRE(renderer.Release(mesh) == S::Ready);
    }
}

float32 MeasureWhiteFurnaceError(const Array<rr::ReferencePixel>& pixels, float32 expectedRadiance)
{
    struct Band final
    {
        math::Vector3d Sum{};
        usize Count = 0;
    };
    StaticArray<Band, FURNACE_BAND_COUNT> bands{};
    usize backgroundCount = 0;
    float32 largestBackgroundError = 0;
    float32 largestSphereEmission = 0;
    float32 largestSphereIndirect = 0;
    float32 largestSphereAovError = 0;
    constexpr float32 SPHERE_RADIUS_PIXELS =
        0.5F * float32(FURNACE_EXTENT) * REFERENCE_SPHERE_RADIUS_WORLD / FURNACE_HALF_EXTENT_WORLD;
    for (uint32 y = 0; y < FURNACE_EXTENT; ++y)
    {
        for (uint32 x = 0; x < FURNACE_EXTENT; ++x)
        {
            const float32 xPixels = float32(x) + 0.5F - 0.5F * float32(FURNACE_EXTENT);
            const float32 yPixels = float32(y) + 0.5F - 0.5F * float32(FURNACE_EXTENT);
            const float32 radius = math::Sqrt(xPixels * xPixels + yPixels * yPixels) / SPHERE_RADIUS_PIXELS;
            const rr::ReferencePixel& pixel = pixels[usize(y) * FURNACE_EXTENT + x];
            if (radius >= FURNACE_BACKGROUND_RADIUS)
            {
                ++backgroundCount;
                largestBackgroundError =
                    math::Max(largestBackgroundError, math::Distance(pixel.Radiance, FURNACE_ENVIRONMENT));
                largestBackgroundError =
                    math::Max(largestBackgroundError, math::Distance(pixel.Emission, FURNACE_ENVIRONMENT));
                largestBackgroundError = math::Max(largestBackgroundError, math::Length(pixel.Direct));
                largestBackgroundError = math::Max(largestBackgroundError, math::Length(pixel.Indirect));
                continue;
            }
            for (usize band = 0; band < FURNACE_BAND_COUNT; ++band)
            {
                if (radius < FURNACE_BAND_RADII[band])
                {
                    bands[band].Sum =
                        bands[band].Sum +
                        math::Vector3d{Widen(pixel.Radiance.X), Widen(pixel.Radiance.Y), Widen(pixel.Radiance.Z)};
                    ++bands[band].Count;
                    largestSphereEmission = math::Max(largestSphereEmission, math::Length(pixel.Emission));
                    largestSphereIndirect = math::Max(largestSphereIndirect, math::Length(pixel.Indirect));
                    largestSphereAovError =
                        math::Max(largestSphereAovError, math::Distance(pixel.Direct, pixel.Radiance));
                    break;
                }
            }
        }
    }
    REQUIRE(backgroundCount > 0);
    CHECK(largestBackgroundError == 0);
    CHECK(largestSphereEmission == 0);
    CHECK(largestSphereIndirect == 0);
    CHECK(largestSphereAovError == 0);

    float64 largestError = 0;
    for (const Band& band : bands)
    {
        REQUIRE(band.Count > 0);
        const math::Vector3d mean = band.Sum * (1 / static_cast<float64>(band.Count));
        REQUIRE(math::IsFinite(mean) == true);
        largestError = math::Max(largestError, math::Abs(mean.X - Widen(expectedRadiance)));
        largestError = math::Max(largestError, math::Abs(mean.Y - Widen(expectedRadiance)));
        largestError = math::Max(largestError, math::Abs(mean.Z - Widen(expectedRadiance)));
    }
    return static_cast<float32>(largestError);
}

/// CPU/GPU parity of one white-furnace capture: every pixel within matchedTolerance, except that the pixel with the
/// largest radiance distance may differ by one path's contribution, at most the environment radiance over `samples`.
/// One path through that pixel may resolve a discrete decision differently in binary32 on the device than in the
/// float64-intersection oracle. From batch 46340216577 on, lavapipe's largest distance was 0.00258 at roughness 0.25
/// and seed 59, a third of one path, while Metal kept every pixel within 0.001. A warning names the pixel.
/// @return The largest paired radiance distance.
float32 CheckWhiteFurnaceParity(const Array<rr::ReferencePixel>& oracle,
                                const Array<rr::ReferencePixel>& compute,
                                uint32 samples,
                                float32 matchedTolerance)
{
    REQUIRE(oracle.GetSize() == compute.GetSize());
    REQUIRE(oracle.GetSize() == usize(FURNACE_EXTENT) * FURNACE_EXTENT);
    usize largest = 0;
    for (usize pixel = 1; pixel < oracle.GetSize(); ++pixel)
    {
        if (math::Distance(oracle[pixel].Radiance, compute[pixel].Radiance) >
            math::Distance(oracle[largest].Radiance, compute[largest].Radiance))
        {
            largest = pixel;
        }
    }
    const float32 onePathTolerance = math::Length(FURNACE_ENVIRONMENT) / static_cast<float32>(samples);
    for (usize pixel = 0; pixel < oracle.GetSize(); ++pixel)
    {
        const float32 tolerance = pixel == largest ? onePathTolerance : matchedTolerance;
        CAPTURE(pixel, largest, tolerance);
        CHECK(math::Distance(oracle[pixel].Radiance, compute[pixel].Radiance) <= tolerance);
        CHECK(math::Distance(oracle[pixel].Emission, compute[pixel].Emission) <= matchedTolerance);
        CHECK(math::Distance(oracle[pixel].Direct, compute[pixel].Direct) <= tolerance);
        CHECK(math::Distance(oracle[pixel].Indirect, compute[pixel].Indirect) <= tolerance);
    }
    const float32 largestDistance = math::Distance(oracle[largest].Radiance, compute[largest].Radiance);
    if (largestDistance > matchedTolerance)
    {
        WARN("White furnace parity outlier at pixel (" << largest % FURNACE_EXTENT << ", " << largest / FURNACE_EXTENT
                                                       << "): RGB distance " << largestDistance);
    }
    return largestDistance;
}
} // namespace

TEST_CASE("RT1 white furnace sphere preserves energy on CPU and GPU",
          "[renderer][gpu][reference-compute][materials][white-furnace]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }

    constexpr uint32 SAMPLES_PER_PIXEL = 128;
    constexpr uint32 DEEP_PATH_LIMIT = 4;
    constexpr uint64 SEEDS[]{23, 59};
    constexpr float32 BAND_RADIANCE_TOLERANCE = 0.02F;
    constexpr float32 MATCHED_PIXEL_TOLERANCE = 1e-3F;
    struct FurnaceMaterial final
    {
        float32 Roughness;
        bool IsDiffuseControl;
        float32 ExpectedRadiance;
    };
    constexpr FurnaceMaterial MATERIALS[]{
        {0.25F, false, FURNACE_ENVIRONMENT.X},
        {0.5F, false, FURNACE_ENVIRONMENT.X},
        {1, false, FURNACE_ENVIRONMENT.X},
        {1, true, FURNACE_ENVIRONMENT.X * FURNACE_CONTROL_ALBEDO},
    };
    rr::ReferenceCaptureDescription capture = MakeTiltedCapture({0, 0, 1}, FURNACE_HALF_EXTENT_WORLD, FURNACE_EXTENT);
    capture.Environment = FURNACE_ENVIRONMENT;
    capture.TargetSamples = SAMPLES_PER_PIXEL;
    capture.RouletteDepth = DEEP_PATH_LIMIT;
    capture.MaterialProfile = MULTIPLE_SCATTERING;

    float32 largestCpuError = 0;
    float32 largestGpuError = 0;
    float32 largestParityError = 0;
    for (const FurnaceMaterial& material : MATERIALS)
    {
        UseWhiteFurnaceSphere(sessions, material.Roughness, material.IsDiffuseControl);
        for (const uint64 seed : SEEDS)
        {
            capture.Seed = seed;
            for (const uint32 depth : {uint32{1}, DEEP_PATH_LIMIT})
            {
                capture.MaxDepth = depth;
                CAPTURE(material.Roughness, material.IsDiffuseControl, seed, depth);
                Array<rr::ReferencePixel> oracle;
                Array<rr::ReferencePixel> compute;
                rr::ReferenceCaptureInfo oracleInfo;
                rr::ReferenceCaptureInfo computeInfo;
                Capture(sessions.Cpu, capture, sessions.Surface, oracle, oracleInfo);
                Capture(sessions.Gpu, capture, sessions.Surface, compute, computeInfo);
                CHECK(oracleInfo.MaterialProfile == MULTIPLE_SCATTERING);
                CHECK(computeInfo.MaterialProfile == MULTIPLE_SCATTERING);
                CHECK(oracleInfo.InvalidContributions == 0);
                CHECK(computeInfo.InvalidContributions == 0);
                const Comparison comparison = Compare(oracle, compute, SAMPLES_PER_PIXEL);
                CAPTURE(comparison.MaximumRadiance,
                        comparison.MaximumEmission,
                        comparison.MaximumDirect,
                        comparison.MaximumIndirect);
                largestParityError =
                    math::Max(largestParityError,
                              CheckWhiteFurnaceParity(oracle, compute, SAMPLES_PER_PIXEL, MATCHED_PIXEL_TOLERANCE));

                const float32 cpuError = MeasureWhiteFurnaceError(oracle, material.ExpectedRadiance);
                const float32 gpuError = MeasureWhiteFurnaceError(compute, material.ExpectedRadiance);
                CHECK(cpuError <= BAND_RADIANCE_TOLERANCE);
                CHECK(gpuError <= BAND_RADIANCE_TOLERANCE);
                largestCpuError = math::Max(largestCpuError, cpuError);
                largestGpuError = math::Max(largestGpuError, gpuError);
            }
        }
    }
    WARN("White furnace sphere maximum channel error by viewing band: CPU "
         << largestCpuError << ", GPU " << largestGpuError << ". Maximum paired pixel RGB distance "
         << largestParityError);
}

TEST_CASE("RT1 multiple-scattering GGX resolves the directional lobe of absorbing metals on CPU and GPU",
          "[renderer][gpu][reference-compute][materials][multiple-scattering][oracle]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    // Thanks to James F. Blinn, "Models of Light Reflection for Computer Synthesized Pictures", SIGGRAPH '77,
    // pp. 192-198, Fig. 5: hold the incident direction fixed and plot the reflected intensity against the view on both
    // sides of the mirror direction. Each capture measures f(view, light) cos(light) under a unit white directional
    // light; the lobe compares the intensity f cos(light) cos(view), which peaks inside the hemisphere.
    constexpr float32 ALPHA = 0.64F;
    constexpr usize VIEW_COUNT = 12;
    const StaticArray<float64, VIEW_COUNT> views{{-60, -30, 0, 20, 35, 45, 55, 65, 75, 82, 86, 89}};
    constexpr uint32 WALKS = 1U << 15;
    constexpr float64 PAIRED_TOLERANCE = 1e-4;
    // Measured on Metal: relative intensity error up to 0.049 and width error up to 4.8 degrees (single scattering:
    // 0.46 and 17 degrees). Normalized RGB stays within 0.0096 of the reference over the slice and 0.0026 at the mirror
    // view, where an equal-energy gray compensation is 0.0104 away.
    constexpr float64 RELATIVE_TOLERANCE = 0.07;
    constexpr float64 WIDTH_TOLERANCE_DEGREES = 6;
    constexpr float64 COLOR_TOLERANCE = 0.015;
    constexpr float64 MIRROR_COLOR_TOLERANCE = 0.005;
    OracleRandom random(0x51ab);
    float64 largestOffPeakError = 0;
    float64 largestWidthError = 0;
    float64 largestColorError = 0;
    float64 largestMirrorColorError = 0;
    float64 smallestGrayColorError = 1;
    for (const bool isGold : {true, false})
    {
        const StaticArray<float32, 3>& eta = isGold == true ? GOLD_ETA : ACHROMATIC_ETA;
        const StaticArray<float32, 3>& extinction = isGold == true ? GOLD_K : ACHROMATIC_K;
        UsePlane(sessions, MakeConductorPlane(ALPHA, eta, extinction));
        const MicrofacetRandomWalk walk(Widen(ALPHA), Widen(eta), Widen(extinction), false);
        for (const float64 incidentDegrees : {45.0, 75.0})
        {
            const math::Vector3 lightTangent = MakeTangentDirection(-incidentDegrees);
            StaticArray<float64, VIEW_COUNT> compensatedEnergy{};
            StaticArray<float64, VIEW_COUNT> singleEnergy{};
            StaticArray<float64, VIEW_COUNT> referenceEnergy{};
            for (usize view = 0; view < VIEW_COUNT; ++view)
            {
                const math::Vector3 viewTangent = MakeTangentDirection(views[view]);
                CAPTURE(isGold, incidentDegrees, views[view]);
                const DirectionalResponse compensated =
                    CaptureDirectionalResponse(sessions, viewTangent, lightTangent, MULTIPLE_SCATTERING);
                const DirectionalResponse single =
                    CaptureDirectionalResponse(sessions, viewTangent, lightTangent, SINGLE_SCATTERING);
                rr::ReferenceBsdfEvaluation evaluated;
                REQUIRE(rr::EvaluateReferenceBsdf(MakeConductorBsdf(ALPHA, eta, extinction, MULTIPLE_SCATTERING),
                                                  {0, 0, 1},
                                                  viewTangent,
                                                  lightTangent,
                                                  evaluated) == rhi::RasterStatus::Ready);
                const Double3 expected = Widen(evaluated.Value) * Widen(lightTangent.Z);
                const Double3 reference = walk.Evaluate(Widen(viewTangent), Widen(lightTangent), WALKS, random);
                CAPTURE(compensated.Cpu.X, compensated.Cpu.Y, compensated.Cpu.Z);
                CAPTURE(compensated.Gpu.X, compensated.Gpu.Y, compensated.Gpu.Z);
                CAPTURE(reference.X, reference.Y, reference.Z, single.Cpu.X, single.Cpu.Y, single.Cpu.Z);
                // The CPU capture shades with the same evaluation; the GPU capture repeats it in binary32.
                CHECK(std::fabs(SumChannels(Widen(compensated.Cpu)) - SumChannels(expected)) <=
                      PAIRED_TOLERANCE * (1 + SumChannels(expected)));
                for (const DirectionalResponse* response : {&compensated, &single})
                {
                    CHECK(std::fabs(Widen(response->Gpu.X) - Widen(response->Cpu.X)) <=
                          PAIRED_TOLERANCE * (1 + Widen(response->Cpu.X)));
                    CHECK(std::fabs(Widen(response->Gpu.Z) - Widen(response->Cpu.Z)) <=
                          PAIRED_TOLERANCE * (1 + Widen(response->Cpu.Z)));
                }
                const float64 viewCosine = Widen(viewTangent.Z);
                // Normalized RGB against the reference, and for an equal-energy achromatic compensation that adds the
                // mean of the compensated lobe's channels: the separate color tolerance detects the latter.
                const Double3 compensatedRgb = Widen(compensated.Gpu);
                const Double3 singleRgb = Widen(single.Gpu);
                const float64 addedMean = (SumChannels(compensatedRgb) - SumChannels(singleRgb)) / 3;
                const Double3 grayRgb = singleRgb + Double3{addedMean, addedMean, addedMean};
                const auto colorDistance = [&reference](Double3 rgb) noexcept {
                    const Double3 normalized = rgb * (1 / SumChannels(rgb));
                    const Double3 target = reference * (1 / SumChannels(reference));
                    return std::fmax(std::fabs(normalized.X - target.X),
                                     std::fmax(std::fabs(normalized.Y - target.Y), std::fabs(normalized.Z - target.Z)));
                };
                largestColorError = std::fmax(largestColorError, colorDistance(compensatedRgb));
                CHECK(colorDistance(compensatedRgb) <= COLOR_TOLERANCE);
                if (isGold == true && views[view] == incidentDegrees)
                {
                    smallestGrayColorError = std::fmin(smallestGrayColorError, colorDistance(grayRgb));
                    largestMirrorColorError = std::fmax(largestMirrorColorError, colorDistance(compensatedRgb));
                    CHECK(colorDistance(compensatedRgb) <= MIRROR_COLOR_TOLERANCE);
                    CHECK(colorDistance(grayRgb) > MIRROR_COLOR_TOLERANCE);
                }
                compensatedEnergy[view] = SumChannels(Widen(compensated.Gpu)) * viewCosine;
                singleEnergy[view] = SumChannels(Widen(single.Gpu)) * viewCosine;
                referenceEnergy[view] = SumChannels(reference) * viewCosine;
            }
            const LobeShape compensatedShape = MeasureLobe(views, compensatedEnergy);
            const LobeShape singleShape = MeasureLobe(views, singleEnergy);
            const LobeShape referenceShape = MeasureLobe(views, referenceEnergy);
            CAPTURE(compensatedShape.PeakDegrees, compensatedShape.WidthDegrees);
            CAPTURE(singleShape.PeakDegrees, singleShape.WidthDegrees);
            CAPTURE(referenceShape.PeakDegrees, referenceShape.WidthDegrees);
            CHECK(compensatedShape.PeakDegrees == referenceShape.PeakDegrees);
            const float64 widthError = std::fabs(compensatedShape.WidthDegrees - referenceShape.WidthDegrees);
            largestWidthError = std::fmax(largestWidthError, widthError);
            CHECK(widthError <= WIDTH_TOLERANCE_DEGREES);
            for (usize view = 0; view < VIEW_COUNT; ++view)
            {
                const float64 relative =
                    std::fabs(compensatedEnergy[view] - referenceEnergy[view]) / referenceEnergy[view];
                const float64 singleRelative =
                    std::fabs(singleEnergy[view] - referenceEnergy[view]) / referenceEnergy[view];
                CAPTURE(views[view], compensatedEnergy[view], singleEnergy[view], referenceEnergy[view]);
                largestOffPeakError = std::fmax(largestOffPeakError, relative);
                CHECK(relative <= RELATIVE_TOLERANCE);
                CHECK(relative <= singleRelative + 0.01);
            }
        }
    }
    WARN("Directional lobe: largest relative error "
         << largestOffPeakError << ", largest width error " << largestWidthError << " degrees, largest color error "
         << largestColorError << " (mirror " << largestMirrorColorError << "), gray compensation color error "
         << smallestGrayColorError);
}

TEST_CASE("RT1 multiple-scattering GGX keeps the grazing Fresnel color of a colored conductor on CPU and GPU",
          "[renderer][gpu][reference-compute][materials][multiple-scattering][oracle]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    // Thanks to Robert L. Cook and Kenneth E. Torrance, "A Reflectance Model for Computer Graphics", SIGGRAPH '81,
    // pp. 307-316: a colored metal's highlight under white light shifts toward the light's color at grazing angles,
    // as its Fresnel reflectance approaches one. Illumination and observation move together along the mirror
    // direction. Energy and normalized RGB have separate tolerances, so a compensation that matches total energy while
    // shifting the highlight's color fails.
    constexpr float32 ALPHA = 0.09F;
    constexpr uint32 WALKS = 1U << 15;
    // Measured on Metal: energy error up to 0.059 at 85 degrees, where the reference gains higher-order energy that the
    // tabulated lobe underestimates, and normalized RGB error up to 2.3e-4.
    constexpr float64 ENERGY_TOLERANCE = 0.08;
    constexpr float64 COLOR_TOLERANCE = 0.002;
    constexpr float64 PAIRED_TOLERANCE = 1e-4;
    OracleRandom random(0xc0101);
    float64 largestEnergyError = 0;
    float64 largestColorError = 0;
    for (const bool isGold : {true, false})
    {
        const StaticArray<float32, 3>& eta = isGold == true ? GOLD_ETA : ACHROMATIC_ETA;
        const StaticArray<float32, 3>& extinction = isGold == true ? GOLD_K : ACHROMATIC_K;
        UsePlane(sessions, MakeConductorPlane(ALPHA, eta, extinction));
        const MicrofacetRandomWalk walk(Widen(ALPHA), Widen(eta), Widen(extinction), false);
        float64 previousSpread = 1;
        for (const float64 degrees : {0.0, 30.0, 60.0, 75.0, 85.0, 89.0})
        {
            const math::Vector3 viewTangent = MakeTangentDirection(degrees);
            const math::Vector3 lightTangent = MakeTangentDirection(-degrees);
            CAPTURE(isGold, degrees);
            const DirectionalResponse compensated =
                CaptureDirectionalResponse(sessions, viewTangent, lightTangent, MULTIPLE_SCATTERING);
            const Double3 reference = walk.Evaluate(Widen(viewTangent), Widen(lightTangent), WALKS, random);
            // At the mirror configuration the half vector is the normal: the declared Fresnel model at cos(theta).
            const float64 cosine = std::cos(degrees * math::kPi / 180);
            const Double3 fresnel{
                ludus::renderer_tests::ComputeComplexFresnel(cosine, Widen(eta[0]), Widen(extinction[0])),
                ludus::renderer_tests::ComputeComplexFresnel(cosine, Widen(eta[1]), Widen(extinction[1])),
                ludus::renderer_tests::ComputeComplexFresnel(cosine, Widen(eta[2]), Widen(extinction[2]))};
            for (const math::Vector3 pixel : {compensated.Cpu, compensated.Gpu})
            {
                const Double3 raw = Widen(pixel);
                const Double3 normalized = raw * (1 / SumChannels(raw));
                const Double3 referenceNormalized = reference * (1 / SumChannels(reference));
                const Double3 fresnelNormalized = fresnel * (1 / SumChannels(fresnel));
                CAPTURE(raw.X, raw.Y, raw.Z, normalized.X, normalized.Y, normalized.Z);
                CAPTURE(reference.X,
                        reference.Y,
                        reference.Z,
                        referenceNormalized.X,
                        referenceNormalized.Y,
                        referenceNormalized.Z);
                CAPTURE(fresnelNormalized.X, fresnelNormalized.Y, fresnelNormalized.Z);
                const float64 energyError =
                    std::fabs(SumChannels(raw) - SumChannels(reference)) / SumChannels(reference);
                const float64 colorError = std::fmax(std::fabs(normalized.X - referenceNormalized.X),
                                                     std::fmax(std::fabs(normalized.Y - referenceNormalized.Y),
                                                               std::fabs(normalized.Z - referenceNormalized.Z)));
                const float64 fresnelColorError = std::fmax(std::fabs(normalized.X - fresnelNormalized.X),
                                                            std::fmax(std::fabs(normalized.Y - fresnelNormalized.Y),
                                                                      std::fabs(normalized.Z - fresnelNormalized.Z)));
                largestEnergyError = std::fmax(largestEnergyError, energyError);
                largestColorError = std::fmax(largestColorError, colorError);
                CHECK(energyError <= ENERGY_TOLERANCE);
                CHECK(colorError <= COLOR_TOLERANCE);
                CHECK(fresnelColorError <= COLOR_TOLERANCE);
                if (isGold == false)
                {
                    CHECK(std::fabs(normalized.X - 1.0 / 3) <= 1e-6);
                    CHECK(std::fabs(normalized.Z - 1.0 / 3) <= 1e-6);
                }
            }
            CHECK(std::fabs(Widen(compensated.Gpu.X) - Widen(compensated.Cpu.X)) <=
                  PAIRED_TOLERANCE * (1 + Widen(compensated.Cpu.X)));
            CHECK(std::fabs(Widen(compensated.Gpu.Z) - Widen(compensated.Cpu.Z)) <=
                  PAIRED_TOLERANCE * (1 + Widen(compensated.Cpu.Z)));
            // Gold's highlight whitens toward grazing: the spread of its normalized channels shrinks.
            const Double3 normalized = Widen(compensated.Gpu) * (1 / SumChannels(Widen(compensated.Gpu)));
            const float64 spread = std::fmax(normalized.X, std::fmax(normalized.Y, normalized.Z)) -
                                   std::fmin(normalized.X, std::fmin(normalized.Y, normalized.Z));
            if (isGold == true && degrees >= 60)
            {
                CHECK(spread < previousSpread);
            }
            previousSpread = spread;
        }
    }
    WARN("Grazing color: largest energy error " << largestEnergyError << ", largest normalized RGB error "
                                                << largestColorError);
}

TEST_CASE("RT1 multiple-scattering GGX matches between CPU and GPU on a rough-metal scene and records its cost",
          "[renderer][gpu][reference-compute][materials][multiple-scattering]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    rr::Snapshot spheres[2];
    REQUIRE(BuildSphereSnapshot(sessions.Device,
                                sessions.Cpu.Renderer,
                                sessions.Cpu.Program,
                                spheres[0],
                                true,
                                SphereSurfaces::RoughMetal) == S::Ready);
    REQUIRE(BuildSphereSnapshot(sessions.Device,
                                sessions.Gpu.Renderer,
                                sessions.Gpu.Program,
                                spheres[1],
                                true,
                                SphereSurfaces::RoughMetal) == S::Ready);
    REQUIRE(sessions.Cpu.Renderer.Release(sessions.Cpu.Snapshot) == S::Ready);
    REQUIRE(sessions.Gpu.Renderer.Release(sessions.Gpu.Snapshot) == S::Ready);
    sessions.Cpu.Snapshot = spheres[0];
    sessions.Gpu.Snapshot = spheres[1];
    rr::DirectLight sun;
    sun.SourceId = 7;
    sun.Direction = math::Vector3{-.3F, -.4F, 1} / math::Length(math::Vector3{-.3F, -.4F, 1});
    sun.Intensity = .8F;
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({.3F, .2F, -2}, 32, 24);
    capture.TargetSamples = 16;
    capture.MaxDepth = 6;
    capture.Environment = {.2F, .25F, .3F};
    capture.Lights = &sun;
    capture.LightCount = 1;
    StaticArray<math::Vector3, 2> profileMeans{};
    for (const rr::ReferenceMaterialProfile profile : {SINGLE_SCATTERING, MULTIPLE_SCATTERING})
    {
        capture.MaterialProfile = profile;
        for (const uint64 seed : {uint64{99}, uint64{131}})
        {
            capture.Seed = seed;
            CAPTURE(static_cast<uint32>(profile), seed);
            Array<rr::ReferencePixel> oracle;
            Array<rr::ReferencePixel> compute;
            rr::ReferenceCaptureInfo oracleInfo;
            rr::ReferenceCaptureInfo computeInfo;
            const uint64 cpuStart = time::NowTicks();
            Capture(sessions.Cpu, capture, sessions.Surface, oracle, oracleInfo);
            const uint64 gpuStart = time::NowTicks();
            Capture(sessions.Gpu, capture, sessions.Surface, compute, computeInfo);
            const uint64 gpuEnd = time::NowTicks();
            const Comparison comparison = Compare(oracle, compute, capture.TargetSamples);
            CAPTURE(comparison.MaximumRadiance, math::Sqrt(comparison.SquaredRadiance));
            CHECK(oracleInfo.MaterialProfile == profile);
            CHECK(computeInfo.MaterialProfile == profile);
            CHECK(computeInfo.InvalidContributions == 0);
            CHECK(computeInfo.CommittedSamples == oracleInfo.CommittedSamples);
            CHECK(computeInfo.NullBsdfSamples == oracleInfo.NullBsdfSamples);
            CHECK(math::Sqrt(comparison.SquaredRadiance) <= 1e-3F);
            CHECK(math::Distance(comparison.CpuMean, comparison.GpuMean) <= 1e-3F * float32(oracle.GetSize()));
            profileMeans[profile == MULTIPLE_SCATTERING ? 1 : 0] =
                profileMeans[profile == MULTIPLE_SCATTERING ? 1 : 0] + comparison.CpuMean;
            WARN("Rough-metal scene, profile " << static_cast<uint32>(profile) << ", seed " << seed << ": CPU oracle "
                                               << (gpuStart - cpuStart) / NANOSECONDS_PER_MILLISECOND
                                               << " ms, GPU compute "
                                               << (gpuEnd - gpuStart) / NANOSECONDS_PER_MILLISECOND << " ms");
        }
    }
    // The compensated profile only adds reflected energy.
    CHECK(profileMeans[1].X > profileMeans[0].X);
    CHECK(profileMeans[1].Y > profileMeans[0].Y);
}

TEST_CASE("Glass transmission agrees with Fresnel for smooth slabs and the CPU oracle for rough slabs",
          "[renderer][gpu][reference-compute][dielectric]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface) == false)
    {
        SKIP("No Metal adapter");
    }
    Session gpu;
    const S enabled = Prepare(device, rr::ReferenceTraversal::GpuCompute, gpu);
    if (enabled == S::Unsupported)
    {
        SKIP("[capability-unavailable:compute-storage] Compute storage is unavailable on this device");
    }
    REQUIRE(enabled == S::Ready);
    Session cpu;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::CpuOracle, cpu) == S::Ready);
    // A one-sided white emitter behind glass, seen along the glass normal by orthographic camera rays, with a black
    // environment: every path either reaches the emitter (contributing exactly one) or leaves the scene.
    QuadItem emitter;
    emitter.CornersWorld = {{{-2, -2, 1}, {-2, 2, 1}, {2, 2, 1}, {2, -2, 1}}};
    emitter.Emission = {1, 1, 1};
    emitter.IsEmissionTwoSided = false;
    emitter.BaseColor = {};
    emitter.Model = format::MaterialModel::Diffuse;
    QuadItem front;
    front.CornersWorld = {{{-1, -1, -.1F}, {-1, 1, -.1F}, {1, 1, -.1F}, {1, -1, -.1F}}};
    front.Model = format::MaterialModel::Dielectric;
    QuadItem back;
    back.CornersWorld = {{{-1, -1, .1F}, {1, -1, .1F}, {1, 1, .1F}, {-1, 1, .1F}}};
    back.Model = format::MaterialModel::Dielectric;
    QuadItem pane = front;
    pane.Model = format::MaterialModel::ThinDielectric;
    // Normal-incidence Fresnel reflectance ((eta - 1) / (eta + 1))^2 = 0.04 of index 1.5.
    const float64 reflectance = 0.04;
    const float64 transmittance = 1 - reflectance;
    constexpr uint32 MAX_DEPTH = 6;
    // The slab passes paths with 2, 4 and 6 events: two refractions around k internal reflection pairs. Radiance
    // scales by eta^-2 entering and eta^2 leaving, so each reaching path carries exactly one.
    const float64 slab = transmittance * transmittance *
                         (1 + reflectance * reflectance + reflectance * reflectance * reflectance * reflectance);
    // A thin slab sums all its interreflections: T' = 1 - (R + T^2 R / (1 - R^2)) = (1 - R) / (1 + R).
    const float64 thin = transmittance / (1 + reflectance);
    // Orthographic rays along +z start on the near plane z = -0.7; every pixel is an independent normal-incidence
    // trial.
    constexpr uint32 IMAGE_EXTENT = 16;
    rr::ReferenceCaptureDescription capture;
    capture.Width = IMAGE_EXTENT;
    capture.Height = IMAGE_EXTENT;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[3].Z = .7F;
    capture.CenterRays = true;
    capture.TargetSamples = 64;
    capture.MaxDepth = MAX_DEPTH;
    capture.RouletteDepth = 64;
    capture.Seed = 23;
    for (const bool isThin : {false, true})
    {
        const QuadItem slabQuads[]{emitter, front, back};
        const QuadItem thinQuads[]{emitter, pane};
        const float64 expected = isThin == true ? thin : slab;
        // Each sample is a Bernoulli trial; allow five standard errors of the image mean.
        const float64 trials = static_cast<float64>(capture.TargetSamples) * IMAGE_EXTENT * IMAGE_EXTENT;
        const float64 tolerance = 5 * math::Sqrt(expected * (1 - expected) / trials);
        for (Session* session : {&cpu, &gpu})
        {
            REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
            REQUIRE(BuildQuadSnapshot(session->Renderer,
                                      session->Program,
                                      isThin == true ? thinQuads : slabQuads,
                                      isThin == true ? 2 : 3,
                                      session->Snapshot) == S::Ready);
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(*session, capture, surface, pixels, info);
            float64 mean = 0;
            for (const rr::ReferencePixel& pixel : pixels)
            {
                mean += static_cast<float64>(pixel.Radiance.X) / static_cast<float64>(pixels.GetSize());
                CHECK(pixel.Radiance.X == pixel.Radiance.Z);
            }
            CAPTURE(isThin, static_cast<uint32>(info.Traversal), mean, expected, tolerance);
            CHECK(info.InvalidContributions == 0);
            // Specular vertices skip next-event estimation; the emitter is reached only through the glass.
            CHECK(info.VisibilityQueries == 0);
            CHECK(math::Abs(mean - expected) <= tolerance);
        }
    }
    // The same emitter now loses energy to masking, total internal reflection and escapes.
    // Compare matched raw pixels to catch a smooth fallback on either path.
    front.DielectricAlpha = 0.3F;
    back.DielectricAlpha = 0.6F;
    const QuadItem roughQuads[]{emitter, front, back};
    Array<rr::ReferencePixel> oracle;
    for (Session* session : {&cpu, &gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, roughQuads, 3, session->Snapshot) == S::Ready);
        Array<rr::ReferencePixel> pixels;
        rr::ReferenceCaptureInfo info;
        Capture(*session, capture, surface, pixels, info);
        REQUIRE(info.InvalidContributions == 0);
        REQUIRE(pixels.GetSize() == IMAGE_EXTENT * IMAGE_EXTENT);
        float64 mean = 0;
        float64 error = 0;
        for (usize i = 0; i < pixels.GetSize(); ++i)
        {
            mean += static_cast<float64>(pixels[i].Radiance.X);
            if (session == &gpu)
            {
                error += static_cast<float64>(math::Abs(pixels[i].Radiance.X - oracle[i].Radiance.X));
            }
        }
        mean /= static_cast<float64>(pixels.GetSize());
        error /= static_cast<float64>(pixels.GetSize());
        CAPTURE(mean, error);
        CHECK(mean > 0);
        CHECK(mean < slab - 0.05);
        // Allow rare branch differences near critical angles, below one path per pixel on average.
        CHECK(error < 0.01);
        if (session == &cpu)
        {
            oracle = Move(pixels);
        }
    }
}

namespace
{
using BoxFaces = StaticArray<QuadCorners, BOX_FACE_COUNT>;

/// Counterclockwise about each outward normal.
BoxFaces MakeBoxFaces(math::Vector3 minimum, math::Vector3 maximum)
{
    const float32 x0 = minimum.X;
    const float32 y0 = minimum.Y;
    const float32 z0 = minimum.Z;
    const float32 x1 = maximum.X;
    const float32 y1 = maximum.Y;
    const float32 z1 = maximum.Z;
    return {{
        {{{x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}}},
        {{{x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}}},
        {{{x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}}},
        {{{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}}},
        {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}},
        {{{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}}},
    }};
}
/// Append the twelve outward-wound triangles of the axis-aligned box [minimum, maximum]. Each face is a quad
/// c0..c3 with outward normal cross(c1 - c0, c3 - c0), split along its c0-c2 diagonal like BuildQuadSnapshot.
void AppendMediumBox(math::Vector3 minimum, math::Vector3 maximum, Array<math::Vector3>& inoutCorners)
{
    for (const QuadCorners& face : MakeBoxFaces(minimum, maximum))
    {
        for (const usize corner : {0, 1, 2, 0, 2, 3})
        {
            inoutCorners.Add(face[corner]);
        }
    }
}
rr::ReferenceMediumDescription MakeMedium(const Array<math::Vector3>& corners, math::Vector3 absorptionPerWorld)
{
    rr::ReferenceMediumDescription medium;
    medium.BoundaryCornersWorld = {corners.GetData(), corners.GetSize()};
    medium.AbsorptionPerWorld = absorptionPerWorld;
    return medium;
}
/// Orthographic center rays along +z from the near plane z = -3 to the far plane z = 3, one per pixel of a
/// 16 x 16 image covering x, y in [-1, 1]. No pixel centre lies on x or y = +/-0.05, 0.5 or 0.75.
constexpr uint32 MEDIUM_IMAGE_EXTENT = 16;
constexpr float32 MEDIUM_NEAR_WORLD = -3;
rr::ReferenceCaptureDescription MakeMediumCapture()
{
    rr::ReferenceCaptureDescription capture;
    capture.Width = MEDIUM_IMAGE_EXTENT;
    capture.Height = MEDIUM_IMAGE_EXTENT;
    capture.OrthographicCamera = true;
    capture.WorldToClip.Columns[2].Z = 1.F / 6;
    capture.WorldToClip.Columns[3].Z = .5F;
    capture.CenterRays = true;
    capture.TargetSamples = 2;
    capture.MaxDepth = 1;
    capture.RouletteDepth = 64;
    capture.Seed = 1369;
    return capture;
}
/// World x and y of a pixel centre of MakeMediumCapture.
math::Vector2 GetMediumPixelCenter(usize pixel)
{
    const float64 column = static_cast<float64>(pixel % MEDIUM_IMAGE_EXTENT) + .5;
    const usize rowIndex = pixel / MEDIUM_IMAGE_EXTENT;
    const float64 row = static_cast<float64>(rowIndex) + .5;
    return {static_cast<float32>(2 * column / MEDIUM_IMAGE_EXTENT - 1),
            static_cast<float32>(1 - 2 * row / MEDIUM_IMAGE_EXTENT)};
}
float64 GetBeerLambert(float32 absorptionPerWorld, float64 insideWorld)
{
    return math::Exp(-static_cast<float64>(absorptionPerWorld) * insideWorld);
}
/// Check one channel against an analytic value within a relative float32 rounding allowance.
void CheckAnalytic(float32 actual, float64 expected)
{
    constexpr float64 RELATIVE_TOLERANCE = 1e-4;
    constexpr float64 ABSOLUTE_TOLERANCE = 1e-7;
    CAPTURE(actual, expected);
    CHECK(math::Abs(static_cast<float64>(actual) - expected) <= RELATIVE_TOLERANCE * expected + ABSOLUTE_TOLERANCE);
}
struct MediumDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    Session Cpu;
    Session Gpu;
    bool HasGpu = false;
};
/// Start one device with a CPU-oracle session and, where compute storage exists, a GPU-compute session with `kernels`.
bool StartMediumDevice(MediumDevice& outDevice, TraceKernels kernels = TraceKernels::Geometric, uint32 bands = 0)
{
    if (StartComputeDevice(outDevice.Device, outDevice.Surface) == false)
    {
        return false;
    }
    const S enabled = Prepare(outDevice.Device,
                              rr::ReferenceTraversal::GpuCompute,
                              outDevice.Gpu,
                              false,
                              kernels,
                              GetReferenceKernels(KernelSource::Lusl, ReferenceDiagnostic::None),
                              CPU_TILE_PIXELS,
                              bands);
    REQUIRE((enabled == S::Ready || enabled == S::Unsupported));
    outDevice.HasGpu = enabled == S::Ready;
    if (outDevice.HasGpu == false)
    {
        WARN("GPU compute storage is unavailable; checking the CPU oracle only");
    }
    REQUIRE(Prepare(outDevice.Device, rr::ReferenceTraversal::CpuOracle, outDevice.Cpu) == S::Ready);
    return true;
}
/// Rebuild every session's snapshot from the same quads.
void BuildMediumScene(MediumDevice& inoutDevice, const QuadItem* quads, usize count)
{
    for (Session* session : {&inoutDevice.Cpu, &inoutDevice.Gpu})
    {
        if (session == &inoutDevice.Gpu && inoutDevice.HasGpu == false)
        {
            continue;
        }
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer, session->Program, quads, count, session->Snapshot) == S::Ready);
    }
}
/// Capture with both implementations, check matched counts and per-pixel parity, and return both images.
// Float32 crossing distances and exp differ by rounding only; matched samples follow matched paths.
constexpr float32 MEDIUM_PARITY_TOLERANCE = 1e-5F;
void CaptureMediumPair(MediumDevice& inoutDevice,
                       const rr::ReferenceCaptureDescription& capture,
                       Array<rr::ReferencePixel>& outCpu,
                       Array<rr::ReferencePixel>& outGpu,
                       float32 parityTolerance = MEDIUM_PARITY_TOLERANCE,
                       uint64 queryTolerance = 0)
{
    rr::ReferenceCaptureInfo cpuInfo;
    Capture(inoutDevice.Cpu, capture, inoutDevice.Surface, outCpu, cpuInfo);
    CHECK(cpuInfo.InvalidContributions == 0);
    if (inoutDevice.HasGpu == false)
    {
        return;
    }
    rr::ReferenceCaptureInfo gpuInfo;
    Capture(inoutDevice.Gpu, capture, inoutDevice.Surface, outGpu, gpuInfo);
    CHECK(gpuInfo.InvalidContributions == 0);
    const auto countDifference = [](uint64 left, uint64 right) { return left > right ? left - right : right - left; };
    CAPTURE(gpuInfo.ClosestQueries, cpuInfo.ClosestQueries, gpuInfo.VisibilityQueries, cpuInfo.VisibilityQueries);
    CHECK(countDifference(gpuInfo.ClosestQueries, cpuInfo.ClosestQueries) <= queryTolerance);
    CHECK(countDifference(gpuInfo.VisibilityQueries, cpuInfo.VisibilityQueries) <= queryTolerance);
    CHECK(gpuInfo.SceneFingerprintLow == cpuInfo.SceneFingerprintLow);
    const Comparison comparison = Compare(outCpu, outGpu, capture.TargetSamples);
    CAPTURE(comparison.MaximumRadiance, comparison.MaximumEmission, comparison.MaximumDirect);
    CHECK(comparison.MaximumRadiance <= parityTolerance);
}
QuadItem MakeMediumEmitter()
{
    // One-sided toward the camera, reflecting nothing.
    QuadItem emitter;
    emitter.CornersWorld = {{{-2, -2, 2.5F}, {-2, 2, 2.5F}, {2, 2, 2.5F}, {2, -2, 2.5F}}};
    emitter.Emission = {2, 3, 4};
    emitter.IsEmissionTwoSided = false;
    emitter.BaseColor = {};
    emitter.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    return emitter;
}
} // namespace

TEST_CASE("A bounded absorbing medium attenuates camera rays by Beer-Lambert transmittance on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem emitter = MakeMediumEmitter();
    BuildMediumScene(devices, &emitter, 1);
    const math::Vector3 absorption{.5F, 1, 2};
    // Thanks to Jakub Kolesik, "Advances & Volumetric Media in Enshrouded's Dynamic Global Illumination",
    // GPC 2026, slides 88 and 129–143 (https://graphicsprogrammingconference.com/archive/2026/). Check occupied
    // length deterministically here. The upper right rays must match the solid left slab despite the vacuum gap.
    constexpr float32 THICK_WORLD = 1;
    constexpr float32 THIN_WORLD = .25F;
    constexpr float32 GAP_WORLD = .5F;
    constexpr float32 OUTER_X_WORLD = .75F;
    constexpr float32 INNER_X_WORLD = .05F;
    constexpr float32 HALF_HEIGHT_WORLD = .5F;
    Array<math::Vector3> corners;
    AppendMediumBox({-OUTER_X_WORLD, -HALF_HEIGHT_WORLD, -THICK_WORLD / 2},
                    {-INNER_X_WORLD, HALF_HEIGHT_WORLD, THICK_WORLD / 2},
                    corners);
    // Submit the far piece first so the test also exercises crossings out of ray order.
    AppendMediumBox({INNER_X_WORLD, 0, THIN_WORLD + GAP_WORLD},
                    {OUTER_X_WORLD, HALF_HEIGHT_WORLD, THICK_WORLD + GAP_WORLD},
                    corners);
    AppendMediumBox({INNER_X_WORLD, -HALF_HEIGHT_WORLD, 0}, {OUTER_X_WORLD, HALF_HEIGHT_WORLD, THIN_WORLD}, corners);
    const rr::ReferenceMediumDescription medium = MakeMedium(corners, absorption);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    Array<rr::ReferencePixel> cpu;
    Array<rr::ReferencePixel> gpu;
    CaptureMediumPair(devices, capture, cpu, gpu);
    for (const Array<rr::ReferencePixel>* pixels : {&cpu, &gpu})
    {
        if (pixels->GetSize() == 0)
        {
            continue;
        }
        for (usize pixel = 0; pixel < pixels->GetSize(); ++pixel)
        {
            const math::Vector2 center = GetMediumPixelCenter(pixel);
            const float32 absoluteXWorld = math::Abs(center.X);
            float64 inside = 0;
            if (absoluteXWorld > INNER_X_WORLD && absoluteXWorld < OUTER_X_WORLD &&
                math::Abs(center.Y) < HALF_HEIGHT_WORLD)
            {
                inside = Widen(center.X > 0 && center.Y < 0 ? THIN_WORLD : THICK_WORLD);
            }
            CAPTURE(pixel, center.X, center.Y, inside);
            const rr::ReferencePixel& value = (*pixels)[pixel];
            CheckAnalytic(value.Emission.X, Widen(emitter.Emission.X) * GetBeerLambert(absorption.X, inside));
            CheckAnalytic(value.Emission.Y, Widen(emitter.Emission.Y) * GetBeerLambert(absorption.Y, inside));
            CheckAnalytic(value.Emission.Z, Widen(emitter.Emission.Z) * GetBeerLambert(absorption.Z, inside));
            CHECK(value.Direct == math::Vector3{});
        }
    }
    // A vacuum medium (zero absorption) and no medium at all keep the unattenuated pixels bit for bit. Without a
    // medium the GPU kernel must also ignore the preview tile words that share the medium's parameters.
    Array<rr::ReferencePixel> vacuumCpu;
    Array<rr::ReferencePixel> vacuumGpu;
    const rr::ReferenceMediumDescription clear = MakeMedium(corners, {});
    capture.MediumOrNull = &clear;
    CaptureMediumPair(devices, capture, vacuumCpu, vacuumGpu);
    Array<rr::ReferencePixel> noneCpu;
    Array<rr::ReferencePixel> noneGpu;
    capture.MediumOrNull = nullptr;
    CaptureMediumPair(devices, capture, noneCpu, noneGpu);
    for (usize pixel = 0; pixel < noneCpu.GetSize(); ++pixel)
    {
        CHECK(vacuumCpu[pixel].Radiance == noneCpu[pixel].Radiance);
        CHECK(noneCpu[pixel].Emission == emitter.Emission);
    }
    for (usize pixel = 0; pixel < noneGpu.GetSize(); ++pixel)
    {
        CHECK(vacuumGpu[pixel].Radiance == noneGpu[pixel].Radiance);
        CHECK(noneGpu[pixel].Emission == emitter.Emission);
    }
}

TEST_CASE("Camera origins inside an absorbing medium follow its boundary crossings on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem emitter = MakeMediumEmitter();
    BuildMediumScene(devices, &emitter, 1);
    const math::Vector3 absorption{.1F, .2F, .4F};
    // The near plane z = -3 lies inside; every ray leaves through z = 0 after three metres.
    Array<math::Vector3> corners;
    AppendMediumBox({-2, -2, -4}, {2, 2, 0}, corners);
    const rr::ReferenceMediumDescription medium = MakeMedium(corners, absorption);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    Array<rr::ReferencePixel> cpu;
    Array<rr::ReferencePixel> gpu;
    CaptureMediumPair(devices, capture, cpu, gpu);
    const float64 inside = -Widen(MEDIUM_NEAR_WORLD);
    for (const Array<rr::ReferencePixel>* pixels : {&cpu, &gpu})
    {
        for (const rr::ReferencePixel& value : *pixels)
        {
            CheckAnalytic(value.Emission.X, Widen(emitter.Emission.X) * GetBeerLambert(absorption.X, inside));
            CheckAnalytic(value.Emission.Z, Widen(emitter.Emission.Z) * GetBeerLambert(absorption.Z, inside));
        }
    }
    // A jittered pinhole inside the medium: each ray stays inside for 3 / cos(theta) metres before z = 0.
    capture.OrthographicCamera = false;
    capture.CenterRays = false;
    capture.TargetSamples = 16;
    math::Matrix4 view;
    math::Matrix4 projection;
    capture.CameraPosition = {0, 0, MEDIUM_NEAR_WORLD};
    REQUIRE(math::TryLookAt(capture.CameraPosition, {0, 0, 0}, {0, 1, 0}, view) == math::MathStatus::Success);
    constexpr float32 VERTICAL_FIELD_RADIANS = .5F;
    REQUIRE(math::TryPerspectiveReverseZ(VERTICAL_FIELD_RADIANS, 1, .1F, 20, projection) == math::MathStatus::Success);
    capture.WorldToClip = projection * view;
    capture.ReverseZ = true;
    CaptureMediumPair(devices, capture, cpu, gpu);
    // The image corners subtend at most this cosine with the optical axis.
    const float64 halfAngle = Widen(VERTICAL_FIELD_RADIANS) / 2;
    const float64 halfTangent = math::Sin(halfAngle) / math::Cos(halfAngle);
    const float64 minimumCosine = 1 / math::Sqrt(1 + 2 * halfTangent * halfTangent);
    for (const rr::ReferencePixel& value : cpu)
    {
        CHECK(Widen(value.Emission.X) <= Widen(emitter.Emission.X) * GetBeerLambert(absorption.X, inside) * (1 + 1e-5));
        CHECK(Widen(value.Emission.X) >=
              Widen(emitter.Emission.X) * GetBeerLambert(absorption.X, inside / minimumCosine));
    }
}

TEST_CASE("Light paths through an absorbing medium attenuate next-event estimation unless an opaque blocker occludes",
          "[renderer][gpu][reference-compute][medium]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    // A white Lambertian wall at z = 1 faces the camera; a point light at z = -1 lights it through a slab
    // medium at z in [0, 0.5], which the camera rays also cross.
    QuadItem wall;
    wall.CornersWorld = {{{-2, -2, 1}, {-2, 2, 1}, {2, 2, 1}, {2, -2, 1}}};
    wall.BaseColor = {.8F, .6F, .4F};
    wall.Model = format::MaterialModel::Diffuse;
    // A black square at z = -0.5 of half size 0.1 shadows the wall within half size 0.4.
    QuadItem blocker;
    blocker.CornersWorld = {{{-.1F, -.1F, -.5F}, {-.1F, .1F, -.5F}, {.1F, .1F, -.5F}, {.1F, -.1F, -.5F}}};
    blocker.BaseColor = {};
    blocker.Model = format::MaterialModel::Diffuse;
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Point;
    light.Intensity = 2;
    light.Position = {0, 0, -1};
    light.Range = 1000000;
    const math::Vector3 absorption{.5F, 1, 2};
    constexpr float32 SLAB_WORLD = .5F;
    Array<math::Vector3> corners;
    AppendMediumBox({-2, -2, 0}, {2, 2, SLAB_WORLD}, corners);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.Lights = &light;
    capture.LightCount = 1;
    for (const bool hasBlocker : {false, true})
    {
        const QuadItem quads[]{wall, blocker};
        BuildMediumScene(devices, quads, hasBlocker == true ? 2 : 1);
        for (const bool hasAbsorption : {false, true})
        {
            CAPTURE(hasBlocker, hasAbsorption);
            const math::Vector3 sigma = hasAbsorption == true ? absorption : math::Vector3{};
            const rr::ReferenceMediumDescription medium = MakeMedium(corners, sigma);
            capture.MediumOrNull = &medium;
            Array<rr::ReferencePixel> cpu;
            Array<rr::ReferencePixel> gpu;
            CaptureMediumPair(devices, capture, cpu, gpu);
            for (const Array<rr::ReferencePixel>* pixels : {&cpu, &gpu})
            {
                for (usize pixel = 0; pixel < pixels->GetSize(); ++pixel)
                {
                    const math::Vector2 center = GetMediumPixelCenter(pixel);
                    const float32 extent = math::Max(math::Abs(center.X), math::Abs(center.Y));
                    if (hasBlocker == true && extent < .1F)
                    {
                        continue; // The camera sees the black blocker.
                    }
                    const rr::ReferencePixel& value = (*pixels)[pixel];
                    CAPTURE(pixel, center.X, center.Y);
                    if (hasBlocker == true && extent < .4F)
                    {
                        CHECK(value.Direct == math::Vector3{});
                        continue;
                    }
                    const float64 dx = Widen(center.X);
                    const float64 dy = Widen(center.Y);
                    const float64 distance = math::Sqrt(dx * dx + dy * dy + 4);
                    const float64 cosine = 2 / distance;
                    // The camera crosses the slab normally, the light ray obliquely.
                    const float64 lightInside = Widen(SLAB_WORLD) * distance / 2;
                    const float64 irradiance = Widen(light.Intensity) * cosine / (distance * distance) / math::kPi;
                    const StaticArray<float32, 3> albedo{{wall.BaseColor.X, wall.BaseColor.Y, wall.BaseColor.Z}};
                    const StaticArray<float32, 3> sigmas{{sigma.X, sigma.Y, sigma.Z}};
                    const StaticArray<float32, 3> actual{{value.Direct.X, value.Direct.Y, value.Direct.Z}};
                    for (usize channel = 0; channel < 3; ++channel)
                    {
                        CheckAnalytic(actual[channel],
                                      Widen(albedo[channel]) * irradiance *
                                          GetBeerLambert(sigmas[channel], Widen(SLAB_WORLD)) *
                                          GetBeerLambert(sigmas[channel], lightInside));
                    }
                }
            }
        }
    }
}

TEST_CASE("Reference captures admit only closed bounded media on the supported traversals",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    constexpr uint32 BANDS = 3;
    if (StartMediumDevice(devices, TraceKernels::Geometric, BANDS) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No Metal adapter");
    }
    const QuadItem emitter = MakeMediumEmitter();
    BuildMediumScene(devices, &emitter, 1);
    Session& session = devices.Cpu;
    Array<math::Vector3> box;
    AppendMediumBox({-.5F, -.5F, -.5F}, {.5F, .5F, .5F}, box);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    const auto begin = [&](const rr::ReferenceMediumDescription& medium) {
        capture.MediumOrNull = &medium;
        rr::ReferenceCapture handle;
        const S status = session.Renderer.BeginReferenceCapture(session.Snapshot, capture, handle);
        if (status == S::Ready || status == S::Pending)
        {
            REQUIRE(session.Renderer.Release(handle) == S::Ready);
        }
        return status;
    };
    const S admitted = begin(MakeMedium(box, {1, 1, 1}));
    CHECK((admitted == S::Ready || admitted == S::Pending));
    // Open: one missing triangle leaves an unmatched edge.
    Array<math::Vector3> open;
    for (usize corner = 3; corner < box.GetSize(); ++corner)
    {
        open.Add(box[corner]);
    }
    CHECK(begin(MakeMedium(open, {1, 1, 1})) == S::InvalidDescription);
    // Inconsistent orientation: one triangle wound against its neighbours.
    Array<math::Vector3> flipped;
    for (const math::Vector3 corner : box)
    {
        flipped.Add(corner);
    }
    const math::Vector3 swapped = flipped[1];
    flipped[1] = flipped[2];
    flipped[2] = swapped;
    CHECK(begin(MakeMedium(flipped, {1, 1, 1})) == S::InvalidDescription);
    // Absorption must be finite, nonnegative and bounded.
    CHECK(begin(MakeMedium(box, {-1, 0, 0})) == S::InvalidDescription);
    CHECK(begin(MakeMedium(box, {__builtin_nanf(""), 0, 0})) == S::InvalidDescription);
    CHECK(begin(MakeMedium(box, {ludus::content::scene_format::MAX_MEDIUM_ABSORPTION_PER_WORLD * 2, 0, 0})) ==
          S::InvalidDescription);
    // So must the scattering coefficient.
    rr::ReferenceMediumDescription scattering = MakeMedium(box, {1, 1, 1});
    scattering.ScatteringPerWorld = {1, 2, 3};
    const S scatteringAdmitted = begin(scattering);
    CHECK((scatteringAdmitted == S::Ready || scatteringAdmitted == S::Pending));
    scattering.ScatteringPerWorld = {0, -1, 0};
    CHECK(begin(scattering) == S::InvalidDescription);
    scattering.ScatteringPerWorld = {0, 0, __builtin_nanf("")};
    CHECK(begin(scattering) == S::InvalidDescription);
    scattering.ScatteringPerWorld = {rr::MAX_REFERENCE_MEDIUM_SCATTERING_PER_WORLD * 2, 0, 0};
    CHECK(begin(scattering) == S::InvalidDescription);
    rr::ReferenceMediumDescription empty = MakeMedium(box, {1, 1, 1});
    empty.BoundaryCornersWorld = {};
    CHECK(begin(empty) == S::InvalidDescription);
    empty.BoundaryCornersWorld = {nullptr, box.GetSize()};
    CHECK(begin(empty) == S::InvalidDescription);
    // A partial triangle and too many triangles.
    empty.BoundaryCornersWorld = {box.GetData(), box.GetSize() - 1};
    CHECK(begin(empty) == S::InvalidDescription);
    Array<math::Vector3> many;
    while (many.GetSize() / rr::REFERENCE_MEDIUM_TRIANGLE_CORNERS <= rr::MAX_REFERENCE_MEDIUM_TRIANGLES)
    {
        AppendMediumBox({-.5F, -.5F, -.5F}, {.5F, .5F, .5F}, many);
    }
    CHECK(begin(MakeMedium(many, {1, 1, 1})) == S::InvalidDescription);
    // Optical captures carry a medium for monochromatic camera subpaths with classical light sampling through the
    // angular-spectrum operator; every other optical combination reports Unsupported rather than ignoring the medium.
    capture.OpticalWavelengthWorld = 5e-7F;
    const S optical = begin(MakeMedium(box, {1, 1, 1}));
    CHECK((optical == S::Ready || optical == S::Pending));
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::Unsupported);
    capture.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::Unsupported);
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
    capture.OpticalPathSampling = rr::ReferenceOpticalPathSampling::Bidirectional;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::Unsupported);
    capture.OpticalPathSampling = rr::ReferenceOpticalPathSampling::CameraSubpaths;
    capture.OpticalLightSampling = rr::ReferenceOpticalLightSampling::WaveTerms;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::Unsupported);
    capture.OpticalLightSampling = rr::ReferenceOpticalLightSampling::Classical;
    capture.OpticalWavelengthWorld = 0;
    // A phase outside ReferenceMediumPhase is rejected.
    rr::ReferenceMediumDescription unknownPhase = MakeMedium(box, {1, 1, 1});
    unknownPhase.Phase = static_cast<rr::ReferenceMediumPhase>(2);
    CHECK(begin(unknownPhase) == S::InvalidDescription);
    // Edge diffraction operators are optical connection operators: without a wavelength they are rejected, not
    // ignored.
    capture.OpticalConnection = rr::ReferenceOpticalConnection::UtdEdgeDiffraction;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::InvalidDescription);
    capture.OpticalConnection = rr::ReferenceOpticalConnection::FraunhoferEdgeDiffraction;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::InvalidDescription);
    capture.OpticalConnection = rr::ReferenceOpticalConnection::AngularSpectrum;
    // The visible spectrum scales a declared optical wavelength: without one it is rejected, not ignored.
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Visible;
    CHECK(begin(MakeMedium(box, {1, 1, 1})) == S::InvalidDescription);
    capture.OpticalSpectrum = rr::ReferenceOpticalSpectrum::Monochromatic;
    // Changing the medium replaces the integral.
    const rr::ReferenceMediumDescription first = MakeMedium(box, {1, 1, 1});
    const rr::ReferenceMediumDescription second = MakeMedium(box, {2, 1, 1});
    capture.MediumOrNull = &first;
    rr::ReferenceCapture handle;
    const S begun = session.Renderer.BeginReferenceCapture(session.Snapshot, capture, handle);
    REQUIRE((begun == S::Ready || begun == S::Pending));
    rr::ReferenceCaptureInfo info;
    const S same = session.Renderer.UpdateReferenceCapture(handle, session.Snapshot, capture);
    CHECK((same == S::Ready || same == S::Pending));
    REQUIRE(session.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 1);
    capture.MediumOrNull = &second;
    const S updated = session.Renderer.UpdateReferenceCapture(handle, session.Snapshot, capture);
    CHECK((updated == S::Ready || updated == S::Pending));
    REQUIRE(session.Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
    CHECK(info.Revision == 2);
    REQUIRE(session.Renderer.Release(handle) == S::Ready);
    // Two nested closed boxes overlap: the camera inside both counts two and fails explicitly.
    Array<math::Vector3> nested;
    AppendMediumBox({-2, -2, -4}, {2, 2, 0}, nested);
    AppendMediumBox({-1, -1, -3.5F}, {1, 1, -.5F}, nested);
    const rr::ReferenceMediumDescription overlapping = MakeMedium(nested, {1, 1, 1});
    capture.MediumOrNull = &overlapping;
    for (Session* traversal : {&devices.Cpu, &devices.Gpu})
    {
        if (traversal == &devices.Gpu && devices.HasGpu == false)
        {
            continue;
        }
        const S started = traversal->Renderer.BeginReferenceCapture(traversal->Snapshot, capture, handle);
        REQUIRE((started == S::Ready || started == S::Pending));
        CHECK(Run(traversal->Renderer, handle, devices.Surface) == S::Failed);
        REQUIRE(traversal->Renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
        CHECK(info.Failure == rr::ReferenceFailure::InvalidMediumCrossing);
        CHECK(info.CommittedSamples == 0);
        REQUIRE(traversal->Renderer.Release(handle) == S::Ready);
    }

    // Only the bottom-right camera origin lies inside both boxes. Earlier rows must still commit.
    Array<math::Vector3> partial;
    AppendMediumBox({.8F, -2, -4}, {2, -.8F, 0}, partial);
    AppendMediumBox({.9F, -1, -3.5F}, {1, -.9F, -.5F}, partial);
    const rr::ReferenceMediumDescription lastPixelOverlap = MakeMedium(partial, {1, 1, 1});
    capture.MediumOrNull = &lastPixelOverlap;
    if (devices.HasGpu == true)
    {
        rr::Renderer& renderer = devices.Gpu.Renderer;
        const S started = renderer.BeginReferenceCapture(devices.Gpu.Snapshot, capture, handle);
        REQUIRE((started == S::Ready || started == S::Pending));
        const uint32 lastPixel = capture.Width * capture.Height - 1;
        Array<rr::ReferencePixel> pixels;
        REQUIRE(pixels.TryResize(lastPixel + 1) == true);
        for (uint32 attempt = 0; attempt < 2; ++attempt)
        {
            if (attempt != 0)
            {
                REQUIRE(renderer.UpdateReferenceCapture(handle, devices.Gpu.Snapshot, capture) == S::Pending);
            }
            REQUIRE(Run(renderer, handle, devices.Surface) == S::Failed);
            REQUIRE(renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
            CHECK(info.Failure == rr::ReferenceFailure::InvalidMediumCrossing);
            CHECK(info.GpuTransportDispatches == (attempt + 1) * BANDS);
            CHECK(info.FailurePixel == lastPixel);
            CHECK(info.FailureSample == 0);
            CHECK(info.FailureDepth == 0);
            CHECK(info.MinimumSamples == 0);
            CHECK(info.MaximumSamples == 1);
            CHECK(info.CommittedSamples == lastPixel);
            REQUIRE(renderer.CopyReferencePixels(handle, pixels.GetData(), pixels.GetSize()) == S::Ready);
            for (uint32 pixel = 0; pixel <= lastPixel; ++pixel)
            {
                CHECK(pixels[pixel].Samples == (pixel == lastPixel ? 0U : 1U));
            }
        }
        REQUIRE(renderer.Release(handle) == S::Ready);
    }
}

namespace
{
// --- Homogeneous single scattering (renderer-systems.md, "Homogeneous single-scattering medium reference") ----------
// A slab z in [0, SCATTERING_SLAB_WORLD] wider than every camera and light segment that crosses it.
constexpr float32 SCATTERING_SLAB_WORLD = 1;
constexpr float32 SCATTERING_SLAB_HALF_EXTENT_WORLD = 6;
const math::Vector3 SCATTERING_ABSORPTION{.2F, .4F, .1F};
const math::Vector3 SCATTERING_COEFFICIENT{.5F, .3F, .8F};
constexpr float32 SCATTERING_LIGHT_INTENSITY = 2;
constexpr uint32 SCATTERING_SEED_COUNT = 12;
constexpr uint32 SCATTERING_SAMPLES = 8;
/// Standard errors of the seed mean that a pixel may differ from its expected value by.
constexpr float64 SCATTERING_STANDARD_ERRORS = 5;
constexpr usize SCATTERING_CHANNELS = 3;
using ScatteringChannels = StaticArray<float64, SCATTERING_CHANNELS>;

float64 GetChannel(math::Vector3 value, usize channel)
{
    return Widen(channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z));
}
float64 GetExtinction(usize channel)
{
    return GetChannel(SCATTERING_ABSORPTION, channel) + GetChannel(SCATTERING_COEFFICIENT, channel);
}
/// The isotropic phase function's 1 / (4 pi) per steradian times the light's irradiance and the scattering coefficient.
float64 GetScatteredSource(usize channel)
{
    return Widen(SCATTERING_LIGHT_INTENSITY) * GetChannel(SCATTERING_COEFFICIENT, channel) / (4 * math::kPi);
}
rr::DirectLight MakeScatteringLight(math::Vector3 propagationWorld)
{
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Direction = propagationWorld;
    light.Intensity = SCATTERING_LIGHT_INTENSITY;
    return light;
}
rr::ReferenceMediumDescription MakeScatteringMedium(const Array<math::Vector3>& corners, math::Vector3 scattering)
{
    rr::ReferenceMediumDescription medium = MakeMedium(corners, SCATTERING_ABSORPTION);
    medium.ScatteringPerWorld = scattering;
    return medium;
}
/// A black square far outside the slab and every segment, for scenes that need no surface.
QuadItem MakeOutOfTheWayQuad()
{
    QuadItem quad;
    quad.CornersWorld = {{{40, 40, 0}, {40, 41, 0}, {41, 41, 0}, {41, 40, 0}}};
    quad.BaseColor = {};
    quad.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    return quad;
}
/// Capture SCATTERING_SEED_COUNT independent seeds with CPU/GPU parity at each, then check every pixel's seed mean of
/// the Direct (single-scattered) estimate, on each implementation, against expected(x, y, channel) within
/// SCATTERING_STANDARD_ERRORS standard errors of that mean plus a float32 allowance.
template <typename Expected>
void CheckSingleScattering(MediumDevice& inoutDevice, rr::ReferenceCaptureDescription capture, const Expected& expected)
{
    const usize values = usize{MEDIUM_IMAGE_EXTENT} * MEDIUM_IMAGE_EXTENT * SCATTERING_CHANNELS;
    StaticArray<Array<float64>, 2> sums;
    StaticArray<Array<float64>, 2> squares;
    for (usize implementation = 0; implementation < 2; ++implementation)
    {
        REQUIRE(sums[implementation].TryResize(values) == true);
        REQUIRE(squares[implementation].TryResize(values) == true);
    }
    capture.TargetSamples = SCATTERING_SAMPLES;
    for (uint32 seed = 0; seed < SCATTERING_SEED_COUNT; ++seed)
    {
        capture.Seed = 1395 + seed;
        Array<rr::ReferencePixel> cpu;
        Array<rr::ReferencePixel> gpu;
        CaptureMediumPair(inoutDevice, capture, cpu, gpu);
        const StaticArray<const Array<rr::ReferencePixel>*, 2> images{{&cpu, &gpu}};
        for (usize implementation = 0; implementation < 2; ++implementation)
        {
            for (usize pixel = 0; pixel < images[implementation]->GetSize(); ++pixel)
            {
                for (usize channel = 0; channel < SCATTERING_CHANNELS; ++channel)
                {
                    const float64 value = GetChannel((*images[implementation])[pixel].Direct, channel);
                    sums[implementation][pixel * SCATTERING_CHANNELS + channel] += value;
                    squares[implementation][pixel * SCATTERING_CHANNELS + channel] += value * value;
                }
            }
        }
    }
    const float64 count = SCATTERING_SEED_COUNT;
    for (usize implementation = 0; implementation < 2; ++implementation)
    {
        if (implementation == 1 && inoutDevice.HasGpu == false)
        {
            continue;
        }
        for (usize pixel = 0; pixel < usize{MEDIUM_IMAGE_EXTENT} * MEDIUM_IMAGE_EXTENT; ++pixel)
        {
            const math::Vector2 center = GetMediumPixelCenter(pixel);
            for (usize channel = 0; channel < SCATTERING_CHANNELS; ++channel)
            {
                const usize index = pixel * SCATTERING_CHANNELS + channel;
                const float64 mean = sums[implementation][index] / count;
                const float64 variance =
                    math::Max(0.0, (squares[implementation][index] - count * mean * mean) / (count - 1));
                const float64 standardError = math::Sqrt(variance / count);
                const float64 reference = expected(Widen(center.X), Widen(center.Y), channel);
                constexpr float64 RELATIVE_TOLERANCE = 1e-4;
                constexpr float64 ABSOLUTE_TOLERANCE = 1e-6;
                CAPTURE(implementation, pixel, center.X, center.Y, channel, mean, reference, standardError);
                CHECK(math::Abs(mean - reference) <=
                      SCATTERING_STANDARD_ERRORS * standardError + RELATIVE_TOLERANCE * reference + ABSOLUTE_TOLERANCE);
            }
        }
    }
}
/// Composite Simpson quadrature of f over [a, b]; it shares no code with the estimator.
template <typename Function>
float64 IntegrateScattering(const Function& function, float64 a, float64 b)
{
    constexpr usize INTERVALS = 4096;
    if (b <= a)
    {
        return 0;
    }
    const float64 step = (b - a) / static_cast<float64>(INTERVALS);
    float64 sum = function(a) + function(b);
    for (usize i = 1; i < INTERVALS; ++i)
    {
        sum += function(a + step * static_cast<float64>(i)) * ((i % 2) == 1 ? 4.0 : 2.0);
    }
    return sum * step / 3;
}
} // namespace

TEST_CASE("Zero medium scattering leaves an absorbing capture's samples and queries unchanged on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem emitter = MakeMediumEmitter();
    BuildMediumScene(devices, &emitter, 1);
    Array<math::Vector3> corners;
    AppendMediumBox({-2, -2, 0}, {2, 2, SCATTERING_SLAB_WORLD}, corners);
    const rr::DirectLight light = MakeScatteringLight({0, 0, -1});
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.Lights = &light;
    capture.LightCount = 1;
    const rr::ReferenceMediumDescription absorbing = MakeMedium(corners, SCATTERING_ABSORPTION);
    capture.MediumOrNull = &absorbing;
    rr::ReferenceCaptureInfo absorbingInfo;
    Array<rr::ReferencePixel> absorbingPixels;
    Capture(devices.Cpu, capture, devices.Surface, absorbingPixels, absorbingInfo);
    // An explicit zero scattering coefficient is the same declared integral, sample for sample and bit for bit.
    rr::ReferenceMediumDescription zero = MakeScatteringMedium(corners, {});
    capture.MediumOrNull = &zero;
    Array<rr::ReferencePixel> cpu;
    Array<rr::ReferencePixel> gpu;
    CaptureMediumPair(devices, capture, cpu, gpu);
    rr::ReferenceCaptureInfo zeroInfo;
    Array<rr::ReferencePixel> zeroPixels;
    Capture(devices.Cpu, capture, devices.Surface, zeroPixels, zeroInfo);
    CHECK(zeroInfo.VisibilityQueries == absorbingInfo.VisibilityQueries);
    CHECK(zeroInfo.ClosestQueries == absorbingInfo.ClosestQueries);
    CHECK(zeroInfo.SceneFingerprintLow == absorbingInfo.SceneFingerprintLow);
    REQUIRE(zeroPixels.GetSize() == absorbingPixels.GetSize());
    for (usize pixel = 0; pixel < zeroPixels.GetSize(); ++pixel)
    {
        CAPTURE(pixel);
        CHECK(zeroPixels[pixel].Radiance == absorbingPixels[pixel].Radiance);
        CHECK(zeroPixels[pixel].Direct == math::Vector3{});
    }
    // A positive coefficient changes the declared integral and so the capture's scene fingerprint.
    const rr::ReferenceMediumDescription scattering = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    capture.MediumOrNull = &scattering;
    rr::ReferenceCaptureInfo scatteringInfo;
    Array<rr::ReferencePixel> scatteringPixels;
    Capture(devices.Cpu, capture, devices.Surface, scatteringPixels, scatteringInfo);
    CHECK(scatteringInfo.SceneFingerprintLow != absorbingInfo.SceneFingerprintLow);
    CHECK(scatteringInfo.VisibilityQueries > absorbingInfo.VisibilityQueries);
}

TEST_CASE("Back-lit and camera-side single scattering in a slab match their closed forms on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    Array<math::Vector3> corners;
    AppendMediumBox({-SCATTERING_SLAB_HALF_EXTENT_WORLD, -SCATTERING_SLAB_HALF_EXTENT_WORLD, 0},
                    {SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_WORLD},
                    corners);
    const rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    const float64 depth = Widen(SCATTERING_SLAB_WORLD);
    for (const rr::ReferenceLightSampling sampling :
         {rr::ReferenceLightSampling::UniformArea, rr::ReferenceLightSampling::SeparateDirectional})
    {
        CAPTURE(static_cast<uint32>(sampling));
        capture.LightSampling = sampling;
        // Back-lit: light enters at z = D and leaves toward the camera, so camera and light paths to every event
        // together cross the slab once: sigma_s E / (4 pi) D exp(-sigma_t D), which uniform distances estimate with
        // zero variance (Max 1986's constant-total-distance case).
        const rr::DirectLight backLight = MakeScatteringLight({0, 0, -1});
        capture.Lights = &backLight;
        capture.LightCount = 1;
        CheckSingleScattering(devices, capture, [&](float64, float64, usize channel) {
            return GetScatteredSource(channel) * depth * math::Exp(-GetExtinction(channel) * depth);
        });
        // Camera-side: the light reaches an event at z after z inside, as the event's radiance does the camera:
        // sigma_s E / (4 pi) (1 - exp(-2 sigma_t D)) / (2 sigma_t).
        const rr::DirectLight frontLight = MakeScatteringLight({0, 0, 1});
        capture.Lights = &frontLight;
        CheckSingleScattering(devices, capture, [&](float64, float64, usize channel) {
            const float64 extinction = GetExtinction(channel);
            return GetScatteredSource(channel) * (1 - math::Exp(-2 * extinction * depth)) / (2 * extinction);
        });
    }
}

TEST_CASE("A blocker's shadow limits the single-scattering illuminated length on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    // Light arrives from 60 degrees off the camera axis on the camera side; a black half plane x < xb at
    // z = BLOCKER_Z_WORLD, which no camera ray reaches, shadows the events at z > (x - xb) / tan(60) + BLOCKER_Z_WORLD.
    // Thanks to Nelson L. Max, "Atmospheric Illumination and Shadows", SIGGRAPH 1986, Computer Graphics 20(4),
    // pp. 117-124, https://doi.org/10.1145/15886.15899 , for the illuminated length along each camera ray.
    constexpr float32 BLOCKER_Z_WORLD = -.5F;
    const float64 angle = math::kPi / 3;
    const float64 sine = math::Sin(angle);
    const float64 cosine = math::Cos(angle);
    const rr::DirectLight light = MakeScatteringLight({static_cast<float32>(sine), 0, static_cast<float32>(cosine)});
    Array<math::Vector3> corners;
    AppendMediumBox({-SCATTERING_SLAB_HALF_EXTENT_WORLD, -SCATTERING_SLAB_HALF_EXTENT_WORLD, 0},
                    {SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_WORLD},
                    corners);
    const rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    capture.Lights = &light;
    capture.LightCount = 1;
    const float64 depth = Widen(SCATTERING_SLAB_WORLD);
    for (const float32 edgeWorld : {-1.5F, -1.8F})
    {
        CAPTURE(edgeWorld);
        constexpr float32 FAR_WORLD = -20;
        QuadItem blocker;
        blocker.CornersWorld = {{{FAR_WORLD, FAR_WORLD, BLOCKER_Z_WORLD},
                                 {FAR_WORLD, -FAR_WORLD, BLOCKER_Z_WORLD},
                                 {edgeWorld, -FAR_WORLD, BLOCKER_Z_WORLD},
                                 {edgeWorld, FAR_WORLD, BLOCKER_Z_WORLD}}};
        blocker.BaseColor = {};
        blocker.Model = ludus::content::scene_format::MaterialModel::Diffuse;
        // A black emitter behind the slab sets the background, whose transmission the blocker never changes.
        const QuadItem emitter = MakeMediumEmitter();
        const QuadItem quads[]{blocker, emitter};
        BuildMediumScene(devices, quads, 2);
        {
            Array<rr::ReferencePixel> cpu;
            Array<rr::ReferencePixel> gpu;
            CaptureMediumPair(devices, capture, cpu, gpu);
            for (const Array<rr::ReferencePixel>* pixels : {&cpu, &gpu})
            {
                for (const rr::ReferencePixel& value : *pixels)
                {
                    for (usize channel = 0; channel < SCATTERING_CHANNELS; ++channel)
                    {
                        CheckAnalytic(static_cast<float32>(GetChannel(value.Emission, channel)),
                                      GetChannel(emitter.Emission, channel) *
                                          math::Exp(-GetExtinction(channel) * depth));
                    }
                }
            }
        }
        // The emitter is a light that medium events sample too, so the closed form uses the blocker alone.
        BuildMediumScene(devices, &blocker, 1);
        CheckSingleScattering(devices, capture, [&](float64 x, float64, usize channel) {
            const float64 extinction = GetExtinction(channel);
            const float64 litEnd = math::Min(depth, (x - Widen(edgeWorld)) * cosine / sine + Widen(BLOCKER_Z_WORLD));
            if (litEnd <= 0)
            {
                return 0.0;
            }
            // Camera path z, light path z / cos(theta) inside.
            const float64 rate = extinction * (1 + 1 / cosine);
            return GetScatteredSource(channel) * (1 - math::Exp(-rate * litEnd)) / rate;
        });
    }
}

TEST_CASE("Single scattering along oblique rays through a finite box matches segmented quadrature on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    // Thanks to Zdravko Velinov and Kenny Mitchell, "Collimated Whole Volume Light Scattering in Homogeneous Finite
    // Media", IEEE TVCG 29(7), presented at I3D 2022, https://farpeek.com/TVCGBoxMedium.pdf , for the finite-box
    // validation scene: collimated light whose path from an event leaves the box through different faces, so its
    // transmittance is piecewise along each camera ray. Here the light arrives 60 degrees off axis in x and leaves an
    // event through the side face x = -BOX_HALF_WORLD or the face z = zMinimum, whichever is nearer; sheared
    // orthographic camera rays cross the box obliquely, and a box that holds the camera origins starts each ray inside.
    constexpr float32 BOX_HALF_WORLD = .5F;
    constexpr float32 CAMERA_SHEAR = .25F;
    const float64 angle = math::kPi / 3;
    const float64 sine = math::Sin(angle);
    const float64 cosine = math::Cos(angle);
    const rr::DirectLight light = MakeScatteringLight({static_cast<float32>(sine), 0, static_cast<float32>(cosine)});
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    // Clip x = x - shear z: each pixel's ray moves CAMERA_SHEAR in x per metre in z.
    capture.WorldToClip.Columns[2].X = -CAMERA_SHEAR;
    capture.Lights = &light;
    capture.LightCount = 1;
    const float64 half = Widen(BOX_HALF_WORLD);
    const float64 shear = Widen(CAMERA_SHEAR);
    const float64 depth = Widen(SCATTERING_SLAB_WORLD);
    const float64 nearZ = Widen(MEDIUM_NEAR_WORLD);
    const float64 farZ = -nearZ;
    for (const float32 zMinimum : {0.F, -4.F})
    {
        CAPTURE(zMinimum);
        Array<math::Vector3> corners;
        AppendMediumBox({-BOX_HALF_WORLD, -BOX_HALF_WORLD, zMinimum},
                        {BOX_HALF_WORLD, BOX_HALF_WORLD, SCATTERING_SLAB_WORLD},
                        corners);
        const rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
        capture.MediumOrNull = &medium;
        const float64 bottom = Widen(zMinimum);
        CheckSingleScattering(devices, capture, [&](float64 x, float64 y, usize channel) {
            if (math::Abs(y) >= half)
            {
                return 0.0;
            }
            // Parameterize the ray by z: x(z) = x + shear z, and dt = sqrt(1 + shear^2) dz.
            const float64 stretch = math::Sqrt(1 + shear * shear);
            const float64 lowX = (-half - x) / shear;
            const float64 highX = (half - x) / shear;
            const float64 enterZ = math::Max(math::Max(nearZ, bottom), math::Min(lowX, highX));
            const float64 exitZ = math::Min(math::Min(farZ, depth), math::Max(lowX, highX));
            if (exitZ <= enterZ)
            {
                return 0.0;
            }
            const float64 extinction = GetExtinction(channel);
            const auto integrand = [&](float64 z) {
                const float64 sideLength = (x + shear * z + half) / sine;
                const float64 faceLength = (z - bottom) / cosine;
                return stretch * math::Exp(-extinction * ((z - enterZ) * stretch + math::Min(sideLength, faceLength)));
            };
            // The light-exit face switches where both lengths agree: (x + shear z + h) cos = (z - bottom) sin.
            const float64 switchZ =
                math::Min(exitZ, math::Max(enterZ, ((x + half) * cosine + bottom * sine) / (sine - shear * cosine)));
            return GetScatteredSource(channel) *
                   (IntegrateScattering(integrand, enterZ, switchZ) + IntegrateScattering(integrand, switchZ, exitZ));
        });
    }
}

TEST_CASE("Single scattering samples emissive triangles and the environment identically on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem emitter = MakeMediumEmitter();
    BuildMediumScene(devices, &emitter, 1);
    Array<math::Vector3> corners;
    AppendMediumBox({-SCATTERING_SLAB_HALF_EXTENT_WORLD, -SCATTERING_SLAB_HALF_EXTENT_WORLD, 0},
                    {SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_WORLD},
                    corners);
    const rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    const rr::DirectLight light = MakeScatteringLight({.6F, 0, .8F});
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    capture.Lights = &light;
    capture.LightCount = 1;
    capture.Environment = {.1F, .2F, .3F};
    capture.TargetSamples = SCATTERING_SAMPLES;
    // Resampled modes draw medium events from the power CDF: resampling needs a surface receiver.
    for (const rr::ReferenceLightSampling sampling : {rr::ReferenceLightSampling::UniformArea,
                                                      rr::ReferenceLightSampling::ResampledProjectedSolidAngle,
                                                      rr::ReferenceLightSampling::SeparateDirectional})
    {
        CAPTURE(static_cast<uint32>(sampling));
        capture.LightSampling = sampling;
        Array<rr::ReferencePixel> cpu;
        Array<rr::ReferencePixel> gpu;
        CaptureMediumPair(devices, capture, cpu, gpu);
        math::Vector3 direct{};
        for (const rr::ReferencePixel& pixel : cpu)
        {
            direct = direct + pixel.Direct;
        }
        CHECK(direct.X > 0);
        CHECK(direct.Z > 0);
    }
}

namespace
{
constexpr math::Vector3 ENCLOSURE_EMISSION{1, 0.5F, 0.25F};
constexpr SeedRadiances ZERO_RADIANCE{};

void BuildDiffuseEnclosure(PairedSessions& inoutSessions, float32 reflectance)
{
    const BoxFaces faces = MakeBoxFaces({-1, -1, -1}, {1, 1, 1});
    StaticArray<QuadItem, BOX_FACE_COUNT> walls{};
    for (usize i = 0; i < walls.GetSize(); ++i)
    {
        QuadItem& wall = walls[i];
        const QuadCorners& face = faces[i];
        wall.CornersWorld = {{face[0], face[3], face[2], face[1]}};
        wall.Emission = ENCLOSURE_EMISSION;
        wall.IsEmissionTwoSided = false;
        wall.BaseColor = {reflectance, reflectance, reflectance};
        wall.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    }
    for (Session* session : {&inoutSessions.Cpu, &inoutSessions.Gpu})
    {
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(session->Renderer,
                                  session->Program,
                                  walls.GetData(),
                                  walls.GetSize(),
                                  session->Snapshot) == S::Ready);
    }
}

// Thanks to James T. Kajiya, "The Rendering Equation", SIGGRAPH '86, section 3,
// https://doi.org/10.1145/15922.15902. Every inward direction sees the same radiance
// in this enclosure. Integrating rho/pi against cosine adds exactly rho times the previous order.
float64 SumEnclosureOrders(float64 reflectance, uint32 depth)
{
    float64 sum = 1;
    float64 term = 1;
    for (uint32 order = 1; order <= depth; ++order)
    {
        term *= reflectance;
        sum += term;
    }
    return sum;
}

using RadianceChannel = decltype(&math::Vector3::X);

struct EnclosureEstimate final
{
    float64 Mean;
    float64 StandardError;
};

// Pair the observations by seed before estimating uncertainty, including for depth differences.
// Thanks to Arvo, Torrance and Smits, "A Framework for the Analysis of Error in Global Illumination
// Algorithms", SIGGRAPH '94, pp. 75-84, https://doi.org/10.1145/192161.192179, for comparing distinct errors
// to a theoretical solution.
EnclosureEstimate
MeasureEnclosureChannel(const SeedRadiances& values, const SeedRadiances& baseline, RadianceChannel channel)
{
    const float64 emission = Widen(ENCLOSURE_EMISSION.*channel);
    StaticArray<float64, REFERENCE_SEED_COUNT> observations{};
    float64 mean = 0;
    for (usize seed = 0; seed < observations.GetSize(); ++seed)
    {
        observations[seed] = (Widen(values[seed].*channel) - Widen(baseline[seed].*channel)) / emission;
        mean += observations[seed] / REFERENCE_SEED_COUNT;
    }
    float64 squaredDeviations = 0;
    for (const float64 observation : observations)
    {
        squaredDeviations += (observation - mean) * (observation - mean);
    }
    return {mean, math::Sqrt(squaredDeviations / (REFERENCE_SEED_COUNT * (REFERENCE_SEED_COUNT - 1)))};
}

void CheckEnclosureEstimate(const SeedRadiances& values,
                            const SeedRadiances& baseline,
                            const char* quantity,
                            float64 expectedInEmissionUnits)
{
    for (RadianceChannel channel : {&math::Vector3::X, &math::Vector3::Y, &math::Vector3::Z})
    {
        const EnclosureEstimate estimate = MeasureEnclosureChannel(values, baseline, channel);
        // Even the smallest fourth-order term is 0.5^4. Cap the tolerance to resolve a missing order.
        constexpr float64 MAXIMUM_ERROR = 0.03;
        constexpr float64 NUMERICAL_FLOOR = 0.0002;
        const float64 tolerance = math::Min(MAXIMUM_ERROR, NUMERICAL_FLOOR + 6 * estimate.StandardError);
        CAPTURE(quantity, ENCLOSURE_EMISSION.*channel, expectedInEmissionUnits, estimate.Mean, estimate.StandardError);
        CHECK(math::Abs(estimate.Mean - expectedInEmissionUnits) <= tolerance);
    }
}

SeedMeans CaptureEnclosureSeeds(Session& inoutSession,
                                rhi::SurfaceHandle surface,
                                rr::ReferenceCaptureDescription capture,
                                rr::ReferenceTraversal traversal)
{
    SeedMeans result;
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        capture.Seed = 40 + seed;
        CAPTURE(capture.Seed, traversal);
        rr::ReferenceCaptureInfo info;
        Array<rr::ReferencePixel> pixels;
        Capture(inoutSession, capture, surface, pixels, info);
        REQUIRE(info.Traversal == traversal);
        REQUIRE(info.InvalidContributions == 0);
        REQUIRE(info.MinimumSamples == capture.TargetSamples);
        REQUIRE(info.MaximumSamples == capture.TargetSamples);
        CHECK((info.RouletteTerminations > 0) == (capture.MaxDepth >= capture.RouletteDepth));
        RecordSeed(pixels, seed, result);
    }
    return result;
}

void CheckDiffuseEnclosure(float32 reflectance)
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PairedSessions sessions;
    if (const char* skipReasonOrNull = StartPairedSessions(sessions); skipReasonOrNull != nullptr)
    {
        SKIP(skipReasonOrNull);
    }
    const rhi::Backend backend = rhi::GetStartup().SelectedBackend;
    const char* backendName = backend == rhi::Backend::Metal    ? "Metal"
                              : backend == rhi::Backend::Vulkan ? "Vulkan"
                                                                : "other RHI backend";
    WARN("RT1 diffuse enclosure on " << backendName << " (RHI " << static_cast<uint32>(backend) << ")");
    BuildDiffuseEnclosure(sessions, reflectance);
    constexpr uint32 EXTENT = 16;
    rr::ReferenceCaptureDescription capture = MakePerspectiveCapture({0, 0, -0.25F}, EXTENT, EXTENT);
    capture.SecondaryDistance = 4; // Cube diameter is sqrt(12) metres.
    capture.RouletteDepth = 2;
    struct DepthCase final
    {
        uint32 Depth;
        uint32 Samples;
    };
    constexpr DepthCase CASES[]{{1, 32}, {2, 32}, {4, 32}, {4, 8}};
    SeedRadiances previousCpu{};
    SeedRadiances previousGpu{};
    uint32 previousDepth = 0;
    for (const DepthCase& setting : CASES)
    {
        capture.TargetSamples = setting.Samples;
        capture.MaxDepth = setting.Depth;
        const float64 rho = Widen(reflectance);
        const float64 total = SumEnclosureOrders(rho, setting.Depth);
        const float64 tail = math::Pow(rho, setting.Depth + 1) / (1 - rho);
        CAPTURE(reflectance, setting.Depth, setting.Samples, tail);
        const SeedMeans cpu =
            CaptureEnclosureSeeds(sessions.Cpu, sessions.Surface, capture, rr::ReferenceTraversal::CpuOracle);
        const SeedMeans gpu =
            CaptureEnclosureSeeds(sessions.Gpu, sessions.Surface, capture, rr::ReferenceTraversal::GpuCompute);
        for (const SeedMeans* means : {&cpu, &gpu})
        {
            const bool isCpu = means == &cpu;
            INFO((isCpu == true ? "CPU oracle" : "GPU compute"));
            CheckEnclosureEstimate(means->Emission, ZERO_RADIANCE, "emission", 1);
            CheckEnclosureEstimate(means->Direct, ZERO_RADIANCE, "direct", rho);
            CheckEnclosureEstimate(means->Indirect, ZERO_RADIANCE, "indirect", total - 1 - rho);
            CheckEnclosureEstimate(means->Radiance, ZERO_RADIANCE, "total", total);
            const EnclosureEstimate red = MeasureEnclosureChannel(means->Radiance, ZERO_RADIANCE, &math::Vector3::X);
            WARN((isCpu == true ? "CPU" : "GPU")
                 << " rho=" << rho << " depth=" << setting.Depth << " spp=" << setting.Samples << " tail/E=" << tail
                 << " red mean=" << red.Mean << " residual=" << (red.Mean - total) << " SE=" << red.StandardError);
            if (previousDepth > 0 && previousDepth < setting.Depth)
            {
                CheckEnclosureEstimate(means->Radiance,
                                       isCpu == true ? previousCpu : previousGpu,
                                       "added orders",
                                       total - SumEnclosureOrders(rho, previousDepth));
            }
        }
        CheckEnclosureEstimate(cpu.Emission, gpu.Emission, "CPU minus GPU emission", 0);
        CheckEnclosureEstimate(cpu.Direct, gpu.Direct, "CPU minus GPU direct", 0);
        CheckEnclosureEstimate(cpu.Indirect, gpu.Indirect, "CPU minus GPU indirect", 0);
        CheckEnclosureEstimate(cpu.Radiance, gpu.Radiance, "CPU minus GPU total", 0);
        previousCpu = cpu.Radiance;
        previousGpu = gpu.Radiance;
        previousDepth = setting.Depth;
    }
}
} // namespace

TEST_CASE("RT1 diffuse enclosure resolves successive bounce orders at half reflectance",
          "[renderer][gpu][reference-compute][diffuse-enclosure]")
{
    CheckDiffuseEnclosure(0.5F);
}

TEST_CASE("RT1 diffuse enclosure resolves successive bounce orders at high reflectance",
          "[renderer][gpu][reference-compute][diffuse-enclosure]")
{
    CheckDiffuseEnclosure(0.875F);
}

namespace
{
namespace format = ludus::content::scene_format;
/// One mesh of a skin test scene: Surface's material over each quad of Pieces, or over Surface.CornersWorld when
/// Pieces is empty. Pieces that share bit-identical corners form one connected subsurface region.
struct SkinSceneItem final
{
    QuadItem Surface;
    Array<QuadCorners> Pieces;
};
/// One snapshot item per scene item, each a mesh of its pieces wound so that each piece's geometric normal is
/// cross(c1 - c0, c3 - c0), as BuildQuadSnapshot winds its quads.
S BuildSkinSnapshot(rr::Renderer& inoutRenderer,
                    rr::MaterialProgram program,
                    const Array<SkinSceneItem>& sceneItems,
                    rr::Snapshot& outSnapshot)
{
    constexpr usize MAX_ITEMS = 8;
    REQUIRE(sceneItems.GetSize() <= MAX_ITEMS);
    StaticArray<rr::Mesh, MAX_ITEMS> meshes{};
    StaticArray<rr::MaterialVersion, MAX_ITEMS> materials{};
    StaticArray<rr::SceneItem, MAX_ITEMS> items{};
    for (usize i = 0; i < sceneItems.GetSize(); ++i)
    {
        const SkinSceneItem& item = sceneItems[i];
        Array<QuadCorners> single;
        if (item.Pieces.IsEmpty() == true)
        {
            single.Add(item.Surface.CornersWorld);
        }
        const Array<QuadCorners>& pieces = item.Pieces.IsEmpty() == true ? single : item.Pieces;
        Array<math::Vector3> positions;
        Array<math::Vector3> normals;
        Array<uint32> indices;
        for (const QuadCorners& piece : pieces)
        {
            const math::Vector3 normal = math::Cross(piece[1] - piece[0], piece[3] - piece[0]);
            const math::Vector3 unitNormal = normal * (1 / math::Length(normal));
            const uint32 first = static_cast<uint32>(positions.GetSize());
            for (const math::Vector3& corner : piece)
            {
                positions.Add(corner);
                normals.Add(unitNormal);
            }
            for (const uint32 corner : {0U, 1U, 2U, 0U, 2U, 3U})
            {
                indices.Add(first + corner);
            }
        }
        rr::MeshDescription mesh{positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
        mesh.Normals = normals.GetData();
        S status = inoutRenderer.CreateMesh(mesh, meshes[i]);
        const uint64 start = time::NowTicks();
        while (status == S::Pending && time::NowTicks() - start < TIMEOUT)
        {
            status = inoutRenderer.GetStatus(meshes[i]);
        }
        REQUIRE(status == S::Ready);
        CreateQuadMaterial(inoutRenderer, program, item.Surface, materials[i]);
        items[i].Geometry = meshes[i];
        items[i].Surface = materials[i];
        items[i].SourceId = 100 + i;
    }
    const S created = inoutRenderer.CreateSnapshot(items.GetData(), sceneItems.GetSize(), outSnapshot);
    for (usize i = 0; i < sceneItems.GetSize(); ++i)
    {
        static_cast<void>(inoutRenderer.Release(materials[i]));
        static_cast<void>(inoutRenderer.Release(meshes[i]));
    }
    return created;
}
/// Rebuild every session's snapshot from the same skin scene.
void BuildSkinScene(MediumDevice& inoutDevice, const Array<SkinSceneItem>& sceneItems)
{
    for (Session* session : {&inoutDevice.Cpu, &inoutDevice.Gpu})
    {
        if (session == &inoutDevice.Gpu && inoutDevice.HasGpu == false)
        {
            continue;
        }
        REQUIRE(session->Renderer.Release(session->Snapshot) == S::Ready);
        REQUIRE(BuildSkinSnapshot(session->Renderer, session->Program, sceneItems, session->Snapshot) == S::Ready);
    }
}
// The skin captures look along +z with orthographic centre rays from z = -3, over x in [-1, 1] in SKIN_COLUMNS columns
// and y in [-1, 1] in SKIN_ROWS rows. No column centre lies on the shadow edge.
constexpr uint32 SKIN_COLUMNS = 64;
constexpr uint32 SKIN_ROWS = 2;
constexpr math::Vector3 SKIN_ALBEDO{.8F, .6F, .4F};
constexpr math::Vector3 SKIN_DISTANCE_WORLD{.04F, .02F, .01F};
constexpr float32 SKIN_ROUGHNESS = .5F;
constexpr float32 SKIN_LIGHT_INTENSITY = 3;
/// A black wall at x = SKIN_WALL_X, z in [SKIN_WALL_TOP_Z, SKIN_WALL_BOTTOM_Z], shadows the receiving plane z = 0 from
/// the 45-degree directional light for x up to SKIN_SHADOW_EDGE_X; the plane is lit beyond it.
constexpr float32 SKIN_WALL_X = -1.5F;
constexpr float32 SKIN_WALL_TOP_Z = -1.6F;
constexpr float32 SKIN_WALL_BOTTOM_Z = -.01F;
constexpr float64 SKIN_SHADOW_EDGE_X = .1;
constexpr float32 SKIN_HALF_EXTENT_WORLD = 3;
rr::ReferenceCaptureDescription MakeSkinCapture(uint32 samples, uint64 seed)
{
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.Width = SKIN_COLUMNS;
    capture.Height = SKIN_ROWS;
    capture.TargetSamples = samples;
    capture.Seed = seed;
    return capture;
}
float64 GetSkinColumnX(usize pixel)
{
    return 2 * (static_cast<float64>(pixel % SKIN_COLUMNS) + .5) / SKIN_COLUMNS - 1;
}
QuadItem MakeSkinSurface(math::Vector3 distanceWorld)
{
    QuadItem surface;
    surface.BaseColor = SKIN_ALBEDO;
    surface.Roughness = SKIN_ROUGHNESS;
    surface.Model = format::MaterialModel::Skin;
    surface.ScatteringDistanceWorld = distanceWorld;
    return surface;
}
SkinSceneItem MakeShadowWall()
{
    SkinSceneItem wall;
    wall.Surface.CornersWorld = {{{SKIN_WALL_X, -SKIN_HALF_EXTENT_WORLD, SKIN_WALL_BOTTOM_Z},
                                  {SKIN_WALL_X, SKIN_HALF_EXTENT_WORLD, SKIN_WALL_BOTTOM_Z},
                                  {SKIN_WALL_X, SKIN_HALF_EXTENT_WORLD, SKIN_WALL_TOP_Z},
                                  {SKIN_WALL_X, -SKIN_HALF_EXTENT_WORLD, SKIN_WALL_TOP_Z}}};
    wall.Surface.BaseColor = {};
    wall.Surface.Model = format::MaterialModel::Diffuse;
    return wall;
}
/// The camera-facing quad x in [minimumX, maximumX], |y| <= SKIN_HALF_EXTENT_WORLD at z = 0.
QuadCorners MakeSkinFront(float32 minimumX, float32 maximumX)
{
    return {{{minimumX, -SKIN_HALF_EXTENT_WORLD, 0},
             {minimumX, SKIN_HALF_EXTENT_WORLD, 0},
             {maximumX, SKIN_HALF_EXTENT_WORLD, 0},
             {maximumX, -SKIN_HALF_EXTENT_WORLD, 0}}};
}
/// A closed skin box with its camera-facing front at z = 0 and its back at z = thicknessWorld.
SkinSceneItem MakeSkinSlab(math::Vector3 distanceWorld, float32 thicknessWorld)
{
    SkinSceneItem slab;
    slab.Surface = MakeSkinSurface(distanceWorld);
    for (const QuadCorners& face : MakeBoxFaces({-SKIN_HALF_EXTENT_WORLD, -SKIN_HALF_EXTENT_WORLD, 0},
                                                {SKIN_HALF_EXTENT_WORLD, SKIN_HALF_EXTENT_WORLD, thicknessWorld}))
    {
        slab.Pieces.Add(face);
    }
    return slab;
}
rr::DirectLight MakeSkinLight(math::Vector3 directionWorld)
{
    rr::DirectLight light;
    light.SourceId = 1;
    light.Kind = rr::LightKind::Directional;
    light.Intensity = SKIN_LIGHT_INTENSITY;
    light.Direction = directionWorld;
    return light;
}
/// The 45-degree light that the shadow wall clips: it travels towards +x and +z.
constexpr math::Vector3 SKIN_OBLIQUE_LIGHT_DIRECTION{.70710677F, 0, .70710677F};
/// Fraction of each channel's truncated profile, centred at x, that lies beyond the shadow edge, by composite Simpson
/// quadrature of the radial density times the arc fraction across the edge.
float64 IntegrateLitFraction(float64 distanceWorld, float64 x)
{
    constexpr uint32 INTERVALS = 4096;
    const float64 radius = LUDUS_REFERENCE_SUBSURFACE_RADIUS_SCALE * distanceWorld;
    const float64 captured = LUDUS_REFERENCE_SUBSURFACE_NEAR_WEIGHT * LUDUS_REFERENCE_SUBSURFACE_NEAR_CAPTURED +
                             (1 - LUDUS_REFERENCE_SUBSURFACE_NEAR_WEIGHT) * LUDUS_REFERENCE_SUBSURFACE_FAR_CAPTURED;
    const float64 depth = x - SKIN_SHADOW_EDGE_X;
    const auto integrand = [&](float64 r) {
        const float64 density =
            (math::Exp(-r / distanceWorld) + math::Exp(-r / (3 * distanceWorld))) / (4 * distanceWorld * captured);
        const float64 fraction = r <= math::Abs(depth)
                                     ? (depth > 0 ? 1.0 : 0.0)
                                     : math::Atan2(math::Sqrt(r * r - depth * depth), -depth) / math::kPi;
        return density * fraction;
    };
    const auto simpson = [&](float64 from, float64 to) {
        if (to <= from)
        {
            return 0.0;
        }
        const float64 step = (to - from) / INTERVALS;
        float64 sum = integrand(from) + integrand(to);
        for (uint32 node = 1; node < INTERVALS; ++node)
        {
            sum += integrand(from + step * node) * (node % 2 == 1 ? 4 : 2);
        }
        return sum * step / 3;
    };
    const float64 split = math::Min(math::Abs(depth), radius);
    return simpson(0, split) + simpson(split, radius);
}
// Thanks to Pat Hanrahan and Wolfgang Krueger, "Reflection from Layered Surfaces due to
// Subsurface Scattering", SIGGRAPH '93, §§5–6, pp. 169–171,
// https://www.cs.cornell.edu/courses/cs667/2004sp/readings/hanrahan-krueger.pdf.
// Use a homogeneous, index-matched slab and isotropic analog collisions. At each scattering
// event, score axial escape to both faces to estimate radiance without an angular bin.
struct SlabRadiance final
{
    SampleSums Reflected;
    SampleSums Transmitted;
};

constexpr usize SLAB_SCATTER_ORDER_COUNT = 4;
constexpr usize SLAB_TWO_EVENTS = 2;
constexpr usize SLAB_HIGHER_EVENTS = SLAB_SCATTER_ORDER_COUNT - 1;
constexpr float64 SLAB_EXTINCTION_PER_METRE = 200;
constexpr float64 SLAB_STANDARD_ERRORS = 6;
constexpr float32 SLAB_THIN_WORLD = .005F;
constexpr float32 SLAB_INTERMEDIATE_WORLD = .015F;
constexpr float32 SLAB_MIDDLE_WORLD = .025F;
constexpr float32 SLAB_THICK_WORLD = .05F;
constexpr float32 SLAB_HELD_OUT_WORLD = .1F;
constexpr float32 SLAB_DEEP_WORLD = .16F;
constexpr float32 SLAB_HALF_SPACE_WORLD = 1;
constexpr float64 SLAB_CONTROL_IRRADIANCE = static_cast<float64>(SKIN_LIGHT_INTENSITY);

/// Fresnel reflectance of the skin's dielectric at normal incidence; its diffuse exit keeps the remainder.
constexpr float64 NORMAL_INCIDENCE_FRESNEL = .04;
/// Base colours whose media have the single-scattering albedos 0.99, 0.95 and 0.9, held out of the slab calibration.
constexpr math::Vector3 SLAB_HELD_OUT_ALBEDO{.788224F, .533717F, .401117F};

// Thanks to Subrahmanyan Chandrasekhar, "Radiative Transfer", Oxford, 1950, for the H-functions of a semi-infinite
// isotropic atmosphere. Kawabata's integral (skin_narrow_spot_transport.py) evaluates them in closed form; this
// fixture iterates the reciprocal form of the nonlinear equation by the midpoint rule instead, independently of the
// renderer's rational inversion.
float64 ComputeAxialHFunction(float64 singleScatteringAlbedo)
{
    constexpr usize COSINE_NODES = 256;
    constexpr uint32 MAXIMUM_ITERATIONS = 2000;
    constexpr float64 CONVERGENCE = 1e-11;
    const float64 absorption = math::Sqrt(1 - singleScatteringAlbedo);
    StaticArray<float64, COSINE_NODES> values{};
    for (float64& value : values)
    {
        value = 1;
    }
    const auto evaluate = [&](float64 cosine) {
        float64 integral = 0;
        for (usize node = 0; node < COSINE_NODES; ++node)
        {
            const float64 other = (static_cast<float64>(node) + .5) / COSINE_NODES;
            integral += other * values[node] / (cosine + other) / COSINE_NODES;
        }
        return 1 / (absorption + singleScatteringAlbedo / 2 * integral);
    };
    for (uint32 iteration = 0; iteration < MAXIMUM_ITERATIONS; ++iteration)
    {
        float64 change = 0;
        StaticArray<float64, COSINE_NODES> updated{};
        for (usize node = 0; node < COSINE_NODES; ++node)
        {
            updated[node] = (values[node] + evaluate((static_cast<float64>(node) + .5) / COSINE_NODES)) / 2;
            change = math::Max(change, math::Abs(updated[node] - values[node]));
        }
        values = updated;
        if (change <= CONVERGENCE)
        {
            break;
        }
    }
    return evaluate(1);
}
/// The single-scattering albedo of the medium whose half-space has Ludus's axial diffuse radiance for `baseColour`:
/// alpha H(1)^2 / 8 = (1 - F0) baseColour.
float64 ComputeSlabScatteringAlbedo(float64 baseColour)
{
    constexpr uint32 BISECTIONS = 30;
    constexpr float64 AXIAL_SCALE = 8;
    float64 low = 0;
    float64 high = 1;
    for (uint32 step = 0; step < BISECTIONS; ++step)
    {
        const float64 middle = (low + high) / 2;
        const float64 axialH = ComputeAxialHFunction(middle);
        if (middle * axialH * axialH < AXIAL_SCALE * (1 - NORMAL_INCIDENCE_FRESNEL) * baseColour)
        {
            low = middle;
        }
        else
        {
            high = middle;
        }
    }
    return (low + high) / 2;
}

struct SlabTransport final
{
    SlabRadiance ScatteredRadiance;
    StaticArray<SlabRadiance, SLAB_SCATTER_ORDER_COUNT> RadianceByOrder;
    StaticArray<SlabRadiance, SLAB_SCATTER_ORDER_COUNT> EscapePowerByOrder;
    SampleSums AbsorbedPower;
};

struct PlaneParallelSlab final
{
    float64 OpticalThickness;
    float64 SingleScatteringAlbedo;
    float64 IncidentIrradiance;
    float64 IncidentCosine = 1;
};

// Thanks to Nicolas Holzschuch and Jean-Dominique Gascuel, "Double- and Multiple-Scattering Effects in Translucent
// Materials", IEEE CG&A 33(3), 2013, pp. 66–76, https://doi.org/10.1109/MCG.2013.19, for testing two-event
// scattering as a predictor of higher orders. Track each energy term per walk as well as the two axial detectors.
SlabTransport MeasurePlaneParallelSlab(const PlaneParallelSlab& slab)
{
    constexpr uint32 WALK_COUNT = 1U << 20U;
    constexpr uint64 COMPARATOR_SEED = 2541;
    constexpr float64 ISOTROPIC_PHASE_PER_STERADIAN = 1 / (4 * math::kPi);
    constexpr float64 OPEN_UNIT_SCALE = 1.0 / (static_cast<float64>(UINT32_MAX) + 1);
    const float64 scoreScale = slab.IncidentIrradiance * ISOTROPIC_PHASE_PER_STERADIAN;
    math::RandomStream random;
    REQUIRE(random.TryReseed(COMPARATOR_SEED, 0) == true);
    SlabTransport transport;
    for (uint32 walk = 0; walk < WALK_COUNT; ++walk)
    {
        float64 depth = 0;
        float64 cosine = slab.IncidentCosine;
        usize order = 0;
        StaticArray<float64, SLAB_SCATTER_ORDER_COUNT> reflected{};
        StaticArray<float64, SLAB_SCATTER_ORDER_COUNT> transmitted{};
        while (true)
        {
            const float64 unit = (static_cast<float64>(random.NextUInt32()) + 0.5) * OPEN_UNIT_SCALE;
            depth -= cosine * math::Log(unit);
            if (depth <= 0 || depth >= slab.OpticalThickness ||
                Widen(random.NextFloat01()) >= slab.SingleScatteringAlbedo)
            {
                break;
            }

            order = math::Min(order + 1, SLAB_HIGHER_EVENTS);
            // Both detectors view along the normal, so the projected area factor is one.
            reflected[order] += scoreScale * math::Exp(-depth);
            transmitted[order] += scoreScale * math::Exp(depth - slab.OpticalThickness);
            cosine = 2 * Widen(random.NextFloat01()) - 1;
        }

        float64 totalReflected = 0;
        float64 totalTransmitted = 0;
        for (usize bucket = 0; bucket < SLAB_SCATTER_ORDER_COUNT; ++bucket)
        {
            transport.RadianceByOrder[bucket].Reflected.Add(reflected[bucket]);
            transport.RadianceByOrder[bucket].Transmitted.Add(transmitted[bucket]);
            totalReflected += reflected[bucket];
            totalTransmitted += transmitted[bucket];
            transport.EscapePowerByOrder[bucket].Reflected.Add(bucket == order && depth <= 0 ? slab.IncidentIrradiance
                                                                                             : 0);
            transport.EscapePowerByOrder[bucket].Transmitted.Add(
                bucket == order && depth >= slab.OpticalThickness ? slab.IncidentIrradiance : 0);
        }
        transport.ScatteredRadiance.Reflected.Add(totalReflected);
        transport.ScatteredRadiance.Transmitted.Add(totalTransmitted);
        transport.AbsorbedPower.Add(depth > 0 && depth < slab.OpticalThickness ? slab.IncidentIrradiance : 0);
    }

    const float64 cosine = slab.IncidentCosine;
    const float64 opticalPath = slab.OpticalThickness / cosine;
    const float64 ballistic = math::Exp(-opticalPath);
    const float64 expectedFirstReflection =
        scoreScale * slab.SingleScatteringAlbedo * (1 - math::Exp(-opticalPath - slab.OpticalThickness)) / (1 + cosine);
    const float64 transmissionIntegral = cosine == 1 ? slab.OpticalThickness * ballistic
                                                     : (math::Exp(-slab.OpticalThickness) - ballistic) / (1 - cosine);
    const float64 expectedFirstTransmission = scoreScale * slab.SingleScatteringAlbedo * transmissionIntegral;
    const SlabRadiance& firstScatter = transport.RadianceByOrder[1];
    CHECK(math::Abs(firstScatter.Reflected.GetMean() - expectedFirstReflection) <=
          SLAB_STANDARD_ERRORS * firstScatter.Reflected.GetStandardError());
    const SampleSums& ballisticPower = transport.EscapePowerByOrder[0].Transmitted;
    // Beyond one expected uncollided walk, the opaque control needs an upper bound rather than a relative
    // error check of exponentially rare escape events.
    if (ballistic * WALK_COUNT >= 1)
    {
        CHECK(math::Abs(firstScatter.Transmitted.GetMean() - expectedFirstTransmission) <=
              SLAB_STANDARD_ERRORS * firstScatter.Transmitted.GetStandardError());
        CHECK(math::Abs(ballisticPower.GetMean() - slab.IncidentIrradiance * ballistic) <=
              SLAB_STANDARD_ERRORS * ballisticPower.GetStandardError());
    }
    else
    {
        CHECK(ballisticPower.GetMean() <= SLAB_STANDARD_ERRORS * slab.IncidentIrradiance / WALK_COUNT);
    }
    return transport;
}

// Fit a bounded multiplier of the exactly-two-event escape power to the higher orders at one control.
float64 FitSlabHigherOrders(const SampleSums& secondOrder, const SampleSums& higherOrders)
{
    constexpr float64 MAXIMUM_ORDER_MULTIPLIER = 8;
    const float64 second = secondOrder.GetMean();
    REQUIRE(second > 0);
    return math::Min(higherOrders.GetMean() / second, MAXIMUM_ORDER_MULTIPLIER);
}

struct SlabPower final
{
    float64 Reflected;
    float64 Transmitted;
};

SlabPower ExtrapolateSlabPower(const SlabTransport& transport, SlabPower multiplier, float64 diffuseBudget)
{
    const SlabRadiance& first = transport.EscapePowerByOrder[1];
    const SlabRadiance& second = transport.EscapePowerByOrder[SLAB_TWO_EVENTS];
    const float64 reflected = first.Reflected.GetMean() + second.Reflected.GetMean();
    const float64 transmitted = first.Transmitted.GetMean() + second.Transmitted.GetMean();
    const float64 predictedReflection = multiplier.Reflected * second.Reflected.GetMean();
    const float64 predictedTransmission = multiplier.Transmitted * second.Transmitted.GetMean();
    const float64 predicted = predictedReflection + predictedTransmission;
    const float64 remaining = math::Max(0.0, diffuseBudget - (reflected + transmitted));
    const float64 scale = predicted > remaining ? remaining / predicted : 1;
    return {reflected + scale * predictedReflection, transmitted + scale * predictedTransmission};
}

constexpr uint32 SKIN_SAMPLES = 256;
constexpr uint64 SKIN_FIRST_SEED = 1373;
/// Per-seed pixels of one traversal.
using SkinSeedImages = StaticArray<Array<rr::ReferencePixel>, REFERENCE_SEED_COUNT>;
/// Capture every seed with both traversals, checking matched-sample parity of each pair, and record the AOV means.
void CaptureSkinSeeds(MediumDevice& inoutDevice,
                      rr::ReferenceCaptureDescription capture,
                      SkinSeedImages& outCpu,
                      SkinSeedImages& outGpu)
{
    SeedMeans cpuMeans;
    SeedMeans gpuMeans;
    float32 largestDifference = 0;
    float32 largestMeanDifference = 0;
    float32 largestRadiance = 0;
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        capture.Seed = SKIN_FIRST_SEED + seed;
        rr::ReferenceCaptureInfo cpuInfo;
        Capture(inoutDevice.Cpu, capture, inoutDevice.Surface, outCpu[seed], cpuInfo);
        CHECK(cpuInfo.InvalidContributions == 0);
        RecordSeed(outCpu[seed], seed, cpuMeans);
        for (const rr::ReferencePixel& pixel : outCpu[seed])
        {
            largestRadiance =
                math::Max(largestRadiance, math::Max(math::Max(pixel.Radiance.X, pixel.Radiance.Y), pixel.Radiance.Z));
        }
        if (inoutDevice.HasGpu == false)
        {
            continue;
        }
        rr::ReferenceCaptureInfo gpuInfo;
        Capture(inoutDevice.Gpu, capture, inoutDevice.Surface, outGpu[seed], gpuInfo);
        CHECK(gpuInfo.InvalidContributions == 0);
        CHECK(gpuInfo.SceneFingerprintLow == cpuInfo.SceneFingerprintLow);
        // A few matched samples per seed diverge (see the parity tolerances below), each changing at most a path's
        // remaining queries.
        constexpr float64 QUERY_TOLERANCE = 1e-3;
        CAPTURE(gpuInfo.ClosestQueries, cpuInfo.ClosestQueries, gpuInfo.VisibilityQueries, cpuInfo.VisibilityQueries);
        CHECK(math::Abs(static_cast<float64>(gpuInfo.ClosestQueries) - static_cast<float64>(cpuInfo.ClosestQueries)) <=
              QUERY_TOLERANCE * static_cast<float64>(cpuInfo.ClosestQueries));
        CHECK(math::Abs(static_cast<float64>(gpuInfo.VisibilityQueries) -
                        static_cast<float64>(cpuInfo.VisibilityQueries)) <=
              QUERY_TOLERANCE * static_cast<float64>(cpuInfo.VisibilityQueries));
        RecordSeed(outGpu[seed], seed, gpuMeans);
        const Comparison comparison = Compare(outCpu[seed], outGpu[seed], capture.TargetSamples);
        largestDifference = math::Max(largestDifference, comparison.MaximumRadiance);
        largestMeanDifference = math::Max(largestMeanDifference, comparison.MeanAbsoluteRadianceError);
    }
    if (inoutDevice.HasGpu == false)
    {
        return;
    }
    // Matched samples follow matched paths, except where binary32 against binary64 rounding in the triangle tests,
    // exp and log decides a threshold: an exit at the profile's truncation radius, which one implementation weighs and
    // the other drops, or a probe hit at a triangle edge. Apple M5 Metal measured at most 9 diverging paths in 32768
    // per seed, a mean pixel difference of 1.7e-3 of the brightest pixel at 0.04 mm distances (1e-4 at the authored
    // ones) and a largest of 2.6e-2. The seed separations below check that both estimate the same integral.
    constexpr float32 MEAN_PARITY_TOLERANCE = 3e-3F;
    constexpr float32 PIXEL_PARITY_TOLERANCE = 5e-2F;
    CAPTURE(largestDifference, largestMeanDifference, largestRadiance);
    CHECK(largestMeanDifference <= MEAN_PARITY_TOLERANCE * largestRadiance);
    CHECK(largestDifference <= PIXEL_PARITY_TOLERANCE * largestRadiance);
    CHECK(MeasureSeparation(cpuMeans.Emission, gpuMeans.Emission) <= RESAMPLED_STANDARD_ERRORS);
    CHECK(MeasureSeparation(cpuMeans.Direct, gpuMeans.Direct) <= RESAMPLED_STANDARD_ERRORS);
    CHECK(MeasureSeparation(cpuMeans.Indirect, gpuMeans.Indirect) <= RESAMPLED_STANDARD_ERRORS);
    CHECK(MeasureSeparation(cpuMeans.Radiance, gpuMeans.Radiance) <= RESAMPLED_STANDARD_ERRORS);
}
constexpr usize SLAB_CHANNEL_COUNT = 3;
constexpr StaticArray<RadianceChannel, SLAB_CHANNEL_COUNT> SLAB_CHANNELS{
    {&math::Vector3::X, &math::Vector3::Y, &math::Vector3::Z}};
using SlabChannels = StaticArray<SlabRadiance, SLAB_CHANNEL_COUNT>;

// A seed's image mean is one observation. Subtract the deterministic surface-only
// control from the front-lit images to compare their diffuse radiance.
void RecordSlabRadiance(const SkinSeedImages& images,
                        math::Vector3 specular,
                        bool isFrontLit,
                        SlabChannels& inoutRadiance)
{
    for (const Array<rr::ReferencePixel>& pixels : images)
    {
        const math::Vector3 radiance = MeasureImage(pixels).Radiance;
        for (usize channel = 0; channel < SLAB_CHANNELS.GetSize(); ++channel)
        {
            const float64 mean = Widen(radiance.*SLAB_CHANNELS[channel]);
            if (isFrontLit == true)
            {
                inoutRadiance[channel].Reflected.Add(mean - Widen(specular.*SLAB_CHANNELS[channel]));
            }
            else
            {
                inoutRadiance[channel].Transmitted.Add(mean);
            }
        }
    }
}

void CheckSlabDifference(const char* measurement, const SampleSums& capture, const SampleSums& comparator)
{
    const float64 modelError = capture.GetMean() - comparator.GetMean();
    const float64 captureError = capture.GetStandardError();
    const float64 comparatorError = comparator.GetStandardError();
    // The capture and comparator use independent random streams.
    const float64 combinedError = math::Sqrt(captureError * captureError + comparatorError * comparatorError);
    constexpr float64 AXIAL_MODEL_ERROR = .006;
    WARN(measurement << " capture " << capture.GetMean() << " (SE " << captureError << "), comparator "
                     << comparator.GetMean() << " (SE " << comparatorError << "), signed difference " << modelError);
    CHECK(math::Abs(modelError) <= AXIAL_MODEL_ERROR + SLAB_STANDARD_ERRORS * combinedError);
}

// Columns per bin of a column profile; a bin also averages the rows.
constexpr usize SKIN_BIN_COLUMNS = 4;
constexpr usize SKIN_BINS = SKIN_COLUMNS / SKIN_BIN_COLUMNS;
// A bin's seed mean may differ from its expectation by this many standard errors of the seed means, plus a floor of
// this fraction of the largest expected channel value for bins that are exactly or nearly constant.
constexpr float64 SKIN_STANDARD_ERRORS = 6;
constexpr float64 SKIN_FLOOR_FRACTION = 2e-3;
/// Compare each bin's per-channel radiance, averaged over the seeds, with expected(pixel), per channel.
template <typename Expected>
void CheckSkinBins(const SkinSeedImages& images, const Expected& expected)
{
    if (images[0].GetSize() == 0)
    {
        return;
    }
    float64 scale = 0;
    for (usize pixel = 0; pixel < images[0].GetSize(); ++pixel)
    {
        const Double3 value = expected(pixel);
        scale = math::Max(scale, math::Max(math::Max(value.X, value.Y), value.Z));
    }
    for (usize bin = 0; bin < SKIN_BINS; ++bin)
    {
        for (usize channel = 0; channel < 3; ++channel)
        {
            const auto component = [channel](auto value) {
                return channel == 0 ? value.X : (channel == 1 ? value.Y : value.Z);
            };
            StaticArray<float64, REFERENCE_SEED_COUNT> means{};
            float64 expectation = 0;
            usize count = 0;
            for (usize row = 0; row < SKIN_ROWS; ++row)
            {
                for (usize column = bin * SKIN_BIN_COLUMNS; column < (bin + 1) * SKIN_BIN_COLUMNS; ++column)
                {
                    const usize pixel = row * SKIN_COLUMNS + column;
                    expectation += component(expected(pixel));
                    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
                    {
                        means[seed] += Widen(component(images[seed][pixel].Radiance));
                    }
                    ++count;
                }
            }
            expectation /= static_cast<float64>(count);
            float64 mean = 0;
            for (float64& value : means)
            {
                value /= static_cast<float64>(count);
                mean += value / REFERENCE_SEED_COUNT;
            }
            float64 variance = 0;
            for (const float64 value : means)
            {
                variance += (value - mean) * (value - mean) / (REFERENCE_SEED_COUNT - 1);
            }
            const float64 error = math::Sqrt(variance / REFERENCE_SEED_COUNT);
            CAPTURE(bin, channel, mean, expectation, error, scale);
            CHECK(math::Abs(mean - expectation) <= SKIN_STANDARD_ERRORS * error + SKIN_FLOOR_FRACTION * scale);
        }
    }
}
} // namespace

TEST_CASE("Reference skin at zero scattering distance is the metallic/roughness material on CPU and GPU",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const rr::DirectLight light = MakeSkinLight(SKIN_OBLIQUE_LIGHT_DIRECTION);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(4, SKIN_FIRST_SEED);
    capture.Lights = &light;
    capture.LightCount = 1;
    capture.MaxDepth = 3;
    capture.Environment = {.1F, .2F, .3F};
    StaticArray<Array<rr::ReferencePixel>, 2> cpu;
    StaticArray<Array<rr::ReferencePixel>, 2> gpu;
    StaticArray<rr::ReferenceCaptureInfo, 2> cpuInfo;
    StaticArray<rr::ReferenceCaptureInfo, 2> gpuInfo;
    for (usize variant = 0; variant < 2; ++variant)
    {
        Array<SkinSceneItem> scene;
        scene.Add(MakeSkinSlab({}, 1));
        if (variant == 0)
        {
            scene[0].Surface.Model = format::MaterialModel::MetallicRoughness;
        }
        scene.Add(MakeShadowWall());
        BuildSkinScene(devices, scene);
        Capture(devices.Cpu, capture, devices.Surface, cpu[variant], cpuInfo[variant]);
        if (devices.HasGpu == true)
        {
            Capture(devices.Gpu, capture, devices.Surface, gpu[variant], gpuInfo[variant]);
        }
    }
    // A zero distance is the metallic/roughness dielectric: the same integral, addresses and pixels.
    CHECK(cpuInfo[1].SceneFingerprintLow == cpuInfo[0].SceneFingerprintLow);
    CHECK(cpuInfo[1].NullBsdfSamples == cpuInfo[0].NullBsdfSamples);
    for (usize pixel = 0; pixel < cpu[0].GetSize(); ++pixel)
    {
        CAPTURE(pixel);
        CHECK(cpu[1][pixel].Radiance == cpu[0][pixel].Radiance);
        CHECK(cpu[1][pixel].Indirect == cpu[0][pixel].Indirect);
    }
    for (usize pixel = 0; pixel < gpu[0].GetSize(); ++pixel)
    {
        CAPTURE(pixel);
        CHECK(gpu[1][pixel].Radiance == gpu[0][pixel].Radiance);
    }
}

namespace
{
/// Print the backend and adapter of a recorded skin capture, as gpu_coverage.py reads them from a CTest log.
void ReportSkinAdapter(rhi::DeviceHandle device)
{
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
    const char* backend = "";
    switch (info.Startup.SelectedBackend)
    {
        case rhi::Backend::Vulkan:
            backend = "Vulkan";
            break;
        case rhi::Backend::WebGPU:
            backend = "WebGPU";
            break;
        case rhi::Backend::WebGL2:
            backend = "WebGL 2";
            break;
        case rhi::Backend::Metal:
            backend = "Metal";
            break;
        case rhi::Backend::Direct3D12:
            backend = "D3D12";
            break;
    }
    WARN(backend << " adapter: " << info.Adapter.Name.GetData());
}
} // namespace

TEST_CASE("Reference skin spreads light across a shadow edge by the normalized diffusion profile on CPU and GPU",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No supported reference renderer adapter");
    }
    if (devices.HasGpu == false)
    {
        WARN("[capability-unavailable:compute-storage] Only the CPU skin shadow-edge profile is available");
    }
    ReportSkinAdapter(devices.Device);
    const rr::DirectLight light = MakeSkinLight(SKIN_OBLIQUE_LIGHT_DIRECTION);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(1, SKIN_FIRST_SEED);
    capture.Lights = &light;
    capture.LightCount = 1;
    // The metallic/roughness controls are deterministic: one delta light, nothing else to reach.
    const auto captureControl = [&](math::Vector3 albedo, Array<rr::ReferencePixel>& outPixels) {
        Array<SkinSceneItem> scene;
        scene.Add(MakeSkinSlab({}, 1));
        scene[0].Surface.Model = format::MaterialModel::MetallicRoughness;
        scene[0].Surface.BaseColor = albedo;
        scene.Add(MakeShadowWall());
        BuildSkinScene(devices, scene);
        rr::ReferenceCaptureInfo info;
        Capture(devices.Cpu, capture, devices.Surface, outPixels, info);
    };
    Array<rr::ReferencePixel> specular;
    Array<rr::ReferencePixel> full;
    captureControl({}, specular);
    captureControl(SKIN_ALBEDO, full);
    // The diffuse radiance of a lit point, from the lit half of the control.
    Double3 diffuse{};
    usize litPixels = 0;
    for (usize pixel = 0; pixel < full.GetSize(); ++pixel)
    {
        if (GetSkinColumnX(pixel) > SKIN_SHADOW_EDGE_X + .1)
        {
            diffuse = diffuse + Widen(full[pixel].Radiance - specular[pixel].Radiance);
            ++litPixels;
        }
        else if (GetSkinColumnX(pixel) < SKIN_SHADOW_EDGE_X)
        {
            CHECK(full[pixel].Radiance == math::Vector3{});
        }
    }
    REQUIRE(litPixels != 0);
    diffuse = diffuse * (1 / static_cast<float64>(litPixels));
    CHECK(diffuse.X > 0);
    for (const float64 distanceScale : {1.0, 1e-3})
    {
        CAPTURE(distanceScale);
        const math::Vector3 distanceWorld = SKIN_DISTANCE_WORLD * static_cast<float32>(distanceScale);
        Array<SkinSceneItem> scene;
        scene.Add(MakeSkinSlab(distanceWorld, 1));
        scene.Add(MakeShadowWall());
        BuildSkinScene(devices, scene);
        capture.TargetSamples = SKIN_SAMPLES;
        SkinSeedImages cpu;
        SkinSeedImages gpu;
        CaptureSkinSeeds(devices, capture, cpu, gpu);
        const auto expected = [&](usize pixel) {
            const float64 x = GetSkinColumnX(pixel);
            return Widen(specular[pixel].Radiance) +
                   Double3{diffuse.X * IntegrateLitFraction(Widen(distanceWorld.X), x),
                           diffuse.Y * IntegrateLitFraction(Widen(distanceWorld.Y), x),
                           diffuse.Z * IntegrateLitFraction(Widen(distanceWorld.Z), x)};
        };
        CheckSkinBins(cpu, expected);
        CheckSkinBins(gpu, expected);
    }
}

namespace
{
constexpr float64 SKIN_SPOT_RADIUS_WORLD = .01;
constexpr uint32 SKIN_SPOT_APERTURE_SIDES = 64;
constexpr float32 SKIN_SPOT_APERTURE_Z_WORLD = -.5F;
constexpr float32 SKIN_SPOT_APERTURE_OUTER_RADIUS_WORLD = 5;
constexpr uint32 SKIN_SPOT_COLUMNS = 500;
constexpr float64 SKIN_SPOT_RADIAL_STEP_WORLD = .001;
constexpr float64 SKIN_SPOT_OUTER_RADIUS_WORLD = SKIN_SPOT_RADIAL_STEP_WORLD * SKIN_SPOT_COLUMNS;
constexpr uint32 SKIN_SPOT_SAMPLES = 512;
constexpr usize SKIN_SPOT_ANNULUS_COUNT = 7;
constexpr StaticArray<uint32, SKIN_SPOT_ANNULUS_COUNT> SKIN_SPOT_OUTER_COLUMNS{{10, 25, 50, 100, 200, 350, 500}};
static_assert(SKIN_SPOT_OUTER_COLUMNS[SKIN_SPOT_ANNULUS_COUNT - 1] == SKIN_SPOT_COLUMNS);

SkinSceneItem MakeSkinSpotAperture(float32 centerXWorld = 0)
{
    SkinSceneItem aperture;
    aperture.Surface.Model = format::MaterialModel::Diffuse;
    aperture.Surface.BaseColor = {};
    const auto makeCorner = [centerXWorld](uint32 side, float32 radiusWorld) {
        const float64 angle = 2 * math::kPi * (side % SKIN_SPOT_APERTURE_SIDES) / SKIN_SPOT_APERTURE_SIDES;
        return math::Vector3{centerXWorld + radiusWorld * static_cast<float32>(math::Cos(angle)),
                             radiusWorld * static_cast<float32>(math::Sin(angle)),
                             SKIN_SPOT_APERTURE_Z_WORLD};
    };
    for (uint32 side = 0; side < SKIN_SPOT_APERTURE_SIDES; ++side)
    {
        const float32 innerRadiusWorld = static_cast<float32>(SKIN_SPOT_RADIUS_WORLD);
        aperture.Pieces.Add({{makeCorner(side, innerRadiusWorld),
                              makeCorner(side, SKIN_SPOT_APERTURE_OUTER_RADIUS_WORLD),
                              makeCorner(side + 1, SKIN_SPOT_APERTURE_OUTER_RADIUS_WORLD),
                              makeCorner(side + 1, innerRadiusWorld)}});
    }
    return aperture;
}

float64 GetSkinSpotIncidentPower()
{
    const float64 sideAngle = 2 * math::kPi / SKIN_SPOT_APERTURE_SIDES;
    const float64 spotAreaWorld =
        .5 * SKIN_SPOT_APERTURE_SIDES * math::Sin(sideAngle) * SKIN_SPOT_RADIUS_WORLD * SKIN_SPOT_RADIUS_WORLD;
    return Widen(SKIN_LIGHT_INTENSITY) * spotAreaWorld;
}

/// Convert the normal-view diffuse radiance to exitance by integrating the common Schlick factor over the hemisphere.
/// The normalized factor is 2 * integral(mu * (1 - (1 - sqrt((1 + mu) / 2))^5), mu = 0..1).
float64 GetSkinSpotExitancePerNormalRadiance()
{
    constexpr uint32 ANGULAR_NODES = 128;
    float64 schlickLoss = 0;
    for (uint32 node = 0; node < ANGULAR_NODES; ++node)
    {
        const float64 cosine = (node + .5) / ANGULAR_NODES;
        const float64 complement = 1 - math::Sqrt((1 + cosine) / 2);
        const float64 squared = complement * complement;
        schlickLoss += 2 * cosine * squared * squared * complement / ANGULAR_NODES;
    }
    return math::kPi * (1 - schlickLoss);
}

using SkinSpotSeedEnergies = StaticArray<float64, REFERENCE_SEED_COUNT>;

EnclosureEstimate MeasureSkinSpotEnergy(const SkinSpotSeedEnergies& energies)
{
    float64 mean = 0;
    for (const float64 energy : energies)
    {
        mean += energy / REFERENCE_SEED_COUNT;
    }
    float64 squaredDeviations = 0;
    for (const float64 energy : energies)
    {
        squaredDeviations += (energy - mean) * (energy - mean);
    }
    return {mean, math::Sqrt(squaredDeviations / (REFERENCE_SEED_COUNT * (REFERENCE_SEED_COUNT - 1)))};
}

void CheckSkinSpotEnergyPair(uint32 firstColumn,
                             uint32 lastColumn,
                             RadianceChannel channel,
                             const SkinSpotSeedEnergies& cpu,
                             const SkinSpotSeedEnergies& gpu)
{
    const EnclosureEstimate cpuEnergy = MeasureSkinSpotEnergy(cpu);
    const EnclosureEstimate gpuEnergy = MeasureSkinSpotEnergy(gpu);
    SkinSpotSeedEnergies differences{};
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        differences[seed] = gpu[seed] - cpu[seed];
    }
    const EnclosureEstimate pairedDifference = MeasureSkinSpotEnergy(differences);
    constexpr float64 PARITY_FLOOR = 5e-5; // Fraction of incident power, for rare threshold disagreements.
    const char* channelName = channel == &math::Vector3::X ? "R" : (channel == &math::Vector3::Y ? "G" : "B");
    WARN("Narrow spot " << firstColumn << "-" << lastColumn << " mm, " << channelName << ": CPU " << cpuEnergy.Mean
                        << " +/- " << cpuEnergy.StandardError << ", GPU " << gpuEnergy.Mean << " +/- "
                        << gpuEnergy.StandardError << ", paired difference " << pairedDifference.Mean << " +/- "
                        << pairedDifference.StandardError << " (SE)");
    CHECK(math::Abs(pairedDifference.Mean) <= PARITY_FLOOR + SKIN_STANDARD_ERRORS * pairedDifference.StandardError);
}

void CheckSkinSpotEnergy(const SkinSeedImages& cpu,
                         const SkinSeedImages& gpu,
                         const Array<rr::ReferencePixel>& specular)
{
    const float64 incidentPower = GetSkinSpotIncidentPower();
    const float64 exitancePerRadiance = GetSkinSpotExitancePerNormalRadiance();
    for (RadianceChannel channel : {&math::Vector3::X, &math::Vector3::Y, &math::Vector3::Z})
    {
        uint32 firstColumn = 0;
        SkinSpotSeedEnergies cpuTotal{};
        SkinSpotSeedEnergies gpuTotal{};
        for (uint32 lastColumn : SKIN_SPOT_OUTER_COLUMNS)
        {
            SkinSpotSeedEnergies cpuAnnulus{};
            SkinSpotSeedEnergies gpuAnnulus{};
            for (uint32 column = firstColumn; column < lastColumn; ++column)
            {
                const float64 radiusWorld = (column + .5) * SKIN_SPOT_RADIAL_STEP_WORLD;
                const float64 areaWorld = 2 * math::kPi * radiusWorld * SKIN_SPOT_RADIAL_STEP_WORLD;
                const float64 factor = areaWorld * exitancePerRadiance / incidentPower;
                const float64 surfaceRadiance = Widen(specular[column].Radiance.*channel);
                for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
                {
                    cpuAnnulus[seed] += (Widen(cpu[seed][column].Radiance.*channel) - surfaceRadiance) * factor;
                    gpuAnnulus[seed] += (Widen(gpu[seed][column].Radiance.*channel) - surfaceRadiance) * factor;
                }
            }
            CheckSkinSpotEnergyPair(firstColumn, lastColumn, channel, cpuAnnulus, gpuAnnulus);
            for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
            {
                cpuTotal[seed] += cpuAnnulus[seed];
                gpuTotal[seed] += gpuAnnulus[seed];
            }
            firstColumn = lastColumn;
        }
        CheckSkinSpotEnergyPair(0, SKIN_SPOT_COLUMNS, channel, cpuTotal, gpuTotal);
        // The 500 mm disk captures over 98% of even the widest profile. Include seed noise: far-field probes rarely
        // land inside the aperture and each hit represents a large annular area.
        constexpr float64 NORMAL_TRANSMISSION = .96;
        constexpr float64 HALF_SPACE_ALLOWANCE = .02;
        const float64 halfSpaceEnergy = Widen(SKIN_ALBEDO.*channel) * NORMAL_TRANSMISSION;
        for (const SkinSpotSeedEnergies* energies : {&cpuTotal, &gpuTotal})
        {
            const EnclosureEstimate energy = MeasureSkinSpotEnergy(*energies);
            CHECK(math::Abs(energy.Mean - halfSpaceEnergy) <=
                  HALF_SPACE_ALLOWANCE * halfSpaceEnergy + SKIN_STANDARD_ERRORS * energy.StandardError);
        }
    }
}
} // namespace

TEST_CASE("Reference skin matches CPU and GPU reflected energy around a narrow light spot",
          "[renderer][gpu][reference-compute][skin][skin-narrow-spot]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false || devices.HasGpu == false)
    {
        SKIP("A compute adapter is required for the paired narrow-spot capture");
    }

    const rr::DirectLight light = MakeSkinLight({0, 0, 1});
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(1, SKIN_FIRST_SEED);
    capture.Width = SKIN_SPOT_COLUMNS;
    capture.Height = 1;
    capture.WorldToClip.Columns[0].X = static_cast<float32>(2 / SKIN_SPOT_OUTER_RADIUS_WORLD);
    capture.WorldToClip.Columns[3].X = -1;
    // Start camera rays at z = -0.25 m, between the aperture and the slab.
    capture.WorldToClip.Columns[2].Z = 1;
    capture.WorldToClip.Columns[3].Z = .25F;
    capture.Lights = &light;
    capture.LightCount = 1;

    Array<SkinSceneItem> scene;
    scene.Add(MakeSkinSlab({}, 1));
    scene[0].Surface.Model = format::MaterialModel::MetallicRoughness;
    scene[0].Surface.BaseColor = {};
    scene.Add(MakeSkinSpotAperture());
    BuildSkinScene(devices, scene);
    Array<rr::ReferencePixel> specular;
    Array<rr::ReferencePixel> gpuSpecular;
    CaptureMediumPair(devices, capture, specular, gpuSpecular);
    REQUIRE(specular[0].Radiance.X > 0);
    for (uint32 column = 0; column < SKIN_SPOT_COLUMNS; ++column)
    {
        const math::Vector3 expected = column < SKIN_SPOT_OUTER_COLUMNS[0] ? specular[0].Radiance : math::Vector3{};
        CAPTURE(column);
        CHECK(specular[column].Radiance == expected);
    }

    scene[0].Surface = MakeSkinSurface(SKIN_DISTANCE_WORLD);
    BuildSkinScene(devices, scene);
    capture.TargetSamples = SKIN_SPOT_SAMPLES;
    SkinSeedImages cpu;
    SkinSeedImages gpu;
    CaptureSkinSeeds(devices, capture, cpu, gpu);
    CheckSkinSpotEnergy(cpu, gpu, specular);
}

namespace
{
constexpr uint32 SKIN_SPOT_RADIAL_PROBES = 100;
constexpr uint32 SKIN_SPOT_AZIMUTH_PROBES = 16;
constexpr uint32 SKIN_SPOT_DIRECTIONAL_SAMPLES = 32;
constexpr usize SKIN_SPOT_PROBE_COUNT = SKIN_SPOT_RADIAL_PROBES * SKIN_SPOT_AZIMUTH_PROBES;
constexpr float64 SKIN_SPOT_PROBE_STEP_WORLD = SKIN_SPOT_OUTER_RADIUS_WORLD / SKIN_SPOT_RADIAL_PROBES;
constexpr float32 SKIN_SPOT_PROBE_ORIGIN_Z_WORLD = -.25F;
constexpr float64 SKIN_SPOT_CENTROID_PARITY_WORLD = .0001;
constexpr float64 SKIN_SPOT_IMBALANCE_PARITY = .0002;
constexpr float64 SKIN_SPOT_POWER_PARITY = 5e-5;

using SkinSpotProbes = StaticArray<rr::ReferenceProbeRay, SKIN_SPOT_PROBE_COUNT>;

float64 GetSkinSpotProbeRadiusWorld(usize probe)
{
    return (static_cast<float64>(probe % SKIN_SPOT_RADIAL_PROBES) + .5) * SKIN_SPOT_PROBE_STEP_WORLD;
}

SkinSpotProbes MakeSkinSpotDiskProbes()
{
    SkinSpotProbes probes;
    for (usize probe = 0; probe < probes.GetSize(); ++probe)
    {
        const usize spoke = probe / SKIN_SPOT_RADIAL_PROBES;
        const float64 angle = 2 * math::kPi * (static_cast<float64>(spoke) + .5) / SKIN_SPOT_AZIMUTH_PROBES;
        const float64 radiusWorld = GetSkinSpotProbeRadiusWorld(probe);
        probes[probe].OriginWorld = {static_cast<float32>(radiusWorld * math::Cos(angle)),
                                     static_cast<float32>(radiusWorld * math::Sin(angle)),
                                     SKIN_SPOT_PROBE_ORIGIN_Z_WORLD};
    }
    return probes;
}

// Keep the area-weighted raw radiance and the two signed numerators for each matched seed.
struct SkinSpotDirectionalMoments final
{
    SkinSpotSeedEnergies Radiance{};
    SkinSpotSeedEnergies MomentXWorld{};
    SkinSpotSeedEnergies HalfPlaneDifference{};
};

SkinSpotDirectionalMoments MeasureSkinSpotDirectionalMoments(const SkinSpotProbes& probes,
                                                             const SkinSeedImages& images,
                                                             const Array<rr::ReferencePixel>& specular,
                                                             RadianceChannel channel)
{
    SkinSpotDirectionalMoments moments;
    for (usize probe = 0; probe < probes.GetSize(); ++probe)
    {
        const float64 xWorld = Widen(probes[probe].OriginWorld.X);
        const float64 areaWorld =
            2 * math::kPi * GetSkinSpotProbeRadiusWorld(probe) * SKIN_SPOT_PROBE_STEP_WORLD / SKIN_SPOT_AZIMUTH_PROBES;
        for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
        {
            const float64 scattered =
                Widen(images[seed][probe].Radiance.*channel) - Widen(specular[probe].Radiance.*channel);
            const float64 weighted = scattered * areaWorld;
            moments.Radiance[seed] += weighted;
            moments.MomentXWorld[seed] += xWorld * weighted;
            moments.HalfPlaneDifference[seed] += xWorld > 0 ? weighted : -weighted;
        }
    }
    return moments;
}

// Normalize the mean profile once. Linearized seed residuals carry the uncertainty of this ratio of sums.
SkinSpotSeedEnergies NormalizeSkinSpotMeasurement(const SkinSpotSeedEnergies& numerator,
                                                  const SkinSpotSeedEnergies& radiance)
{
    const float64 meanRadiance = MeasureSkinSpotEnergy(radiance).Mean;
    REQUIRE(meanRadiance > 0);
    const float64 ratio = MeasureSkinSpotEnergy(numerator).Mean / meanRadiance;
    SkinSpotSeedEnergies samples{};
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        samples[seed] = ratio + (numerator[seed] - ratio * radiance[seed]) / meanRadiance;
    }
    return samples;
}

enum class SkinSpotMetric : uint8
{
    RadiancePerIncidentPower,
    CentroidXWorld,
    HalfPlaneImbalance,
};

SkinSpotSeedEnergies GetSkinSpotMeasurement(const SkinSpotDirectionalMoments& moments, SkinSpotMetric metric)
{
    switch (metric)
    {
        case SkinSpotMetric::RadiancePerIncidentPower: {
            const float64 incidentPower = GetSkinSpotIncidentPower();
            SkinSpotSeedEnergies fractions = moments.Radiance;
            for (float64& fraction : fractions)
            {
                fraction /= incidentPower;
            }
            return fractions;
        }
        case SkinSpotMetric::CentroidXWorld:
            return NormalizeSkinSpotMeasurement(moments.MomentXWorld, moments.Radiance);
        case SkinSpotMetric::HalfPlaneImbalance:
            return NormalizeSkinSpotMeasurement(moments.HalfPlaneDifference, moments.Radiance);
    }
    LUDUS_UNREACHABLE();
}

EnclosureEstimate MeasureSkinSpotDifference(const SkinSpotSeedEnergies& left, const SkinSpotSeedEnergies& right)
{
    SkinSpotSeedEnergies differences{};
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        differences[seed] = left[seed] - right[seed];
    }
    return MeasureSkinSpotEnergy(differences);
}

void CheckSkinSpotDirectionalMetric(const char* incidenceName,
                                    usize channel,
                                    const char* name,
                                    const SkinSpotSeedEnergies& cpu,
                                    const SkinSpotSeedEnergies& gpu,
                                    float64 parityFloor)
{
    const EnclosureEstimate cpuEstimate = MeasureSkinSpotEnergy(cpu);
    const EnclosureEstimate gpuEstimate = MeasureSkinSpotEnergy(gpu);
    const EnclosureEstimate difference = MeasureSkinSpotDifference(gpu, cpu);
    WARN(incidenceName << ", RGB channel " << channel << ", " << name << ": CPU " << cpuEstimate.Mean << " +/- "
                       << cpuEstimate.StandardError << ", GPU " << gpuEstimate.Mean << " +/- "
                       << gpuEstimate.StandardError << ", GPU minus CPU " << difference.Mean << " +/- "
                       << difference.StandardError << " (SE)");
    CHECK(math::Abs(difference.Mean) <= parityFloor + SKIN_STANDARD_ERRORS * difference.StandardError);
}

struct SkinSpotIncidence final
{
    const char* Name;
    math::Vector3 DirectionWorld;
};
constexpr usize SKIN_SPOT_INCIDENCE_COUNT = 3;
constexpr StaticArray<SkinSpotIncidence, SKIN_SPOT_INCIDENCE_COUNT> SKIN_SPOT_INCIDENCES{{
    {"normal", {0, 0, 1}},
    {"positive", SKIN_OBLIQUE_LIGHT_DIRECTION},
    {"negative", {-SKIN_OBLIQUE_LIGHT_DIRECTION.X, 0, SKIN_OBLIQUE_LIGHT_DIRECTION.Z}},
}};
using SkinSpotIncidenceMoments = StaticArray<SkinSpotDirectionalMoments, SKIN_SPOT_INCIDENCE_COUNT>;

void CheckSkinSpotDirectionalSymmetry(const SkinSpotIncidenceMoments& byIncidence)
{
    for (const SkinSpotMetric metric : {SkinSpotMetric::CentroidXWorld, SkinSpotMetric::HalfPlaneImbalance})
    {
        CAPTURE(static_cast<uint8>(metric));
        const SkinSpotSeedEnergies normal = GetSkinSpotMeasurement(byIncidence[0], metric);
        const SkinSpotSeedEnergies positive = GetSkinSpotMeasurement(byIncidence[1], metric);
        const SkinSpotSeedEnergies negative = GetSkinSpotMeasurement(byIncidence[2], metric);
        // The three directions share random addresses. Subtract the normal capture to retain the covariance.
        // Both tilted profiles should retain its shape, within the matched-seed error and numerical floor.
        const float64 floor =
            metric == SkinSpotMetric::CentroidXWorld ? SKIN_SPOT_CENTROID_PARITY_WORLD : SKIN_SPOT_IMBALANCE_PARITY;
        const EnclosureEstimate isotropic = MeasureSkinSpotEnergy(normal);
        CHECK(math::Abs(isotropic.Mean) <= floor + SKIN_STANDARD_ERRORS * isotropic.StandardError);
        const EnclosureEstimate mirrorDifference = MeasureSkinSpotDifference(positive, negative);
        CHECK(math::Abs(mirrorDifference.Mean) <= floor + SKIN_STANDARD_ERRORS * mirrorDifference.StandardError);
        for (const SkinSpotSeedEnergies* tilted : {&positive, &negative})
        {
            const EnclosureEstimate displacement = MeasureSkinSpotDifference(*tilted, normal);
            CHECK(math::Abs(displacement.Mean) <= floor + SKIN_STANDARD_ERRORS * displacement.StandardError);
        }
    }
    const EnclosureEstimate mirrorRadiance =
        MeasureSkinSpotDifference(byIncidence[1].Radiance, byIncidence[2].Radiance);
    const float64 floor = SKIN_SPOT_POWER_PARITY * GetSkinSpotIncidentPower() / GetSkinSpotExitancePerNormalRadiance();
    CHECK(math::Abs(mirrorRadiance.Mean) <= floor + SKIN_STANDARD_ERRORS * mirrorRadiance.StandardError);
}
} // namespace

TEST_CASE("Reference skin measures narrow-spot directionality on CPU and GPU",
          "[renderer][gpu][reference-compute][skin][skin-oblique-spot]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false || devices.HasGpu == false)
    {
        SKIP("[capability-unavailable:compute-storage] A compute adapter is required for the paired skin capture");
    }

    using ChannelMoments = StaticArray<SkinSpotIncidenceMoments, SLAB_CHANNEL_COUNT>;
    ChannelMoments cpuMoments;
    ChannelMoments gpuMoments;
    const SkinSpotProbes probes = MakeSkinSpotDiskProbes();
    for (usize incidence = 0; incidence < SKIN_SPOT_INCIDENCES.GetSize(); ++incidence)
    {
        const SkinSpotIncidence& setup = SKIN_SPOT_INCIDENCES[incidence];
        CAPTURE(setup.Name);
        rr::DirectLight light = MakeSkinLight(setup.DirectionWorld);
        // The cosine at the slab multiplies directional irradiance. Hold their product fixed.
        light.Intensity /= setup.DirectionWorld.Z;
        const float32 apertureXWorld = SKIN_SPOT_APERTURE_Z_WORLD * setup.DirectionWorld.X / setup.DirectionWorld.Z;
        rr::ReferenceCaptureDescription capture = MakeSkinCapture(1, SKIN_FIRST_SEED);
        capture.Width = SKIN_SPOT_RADIAL_PROBES;
        capture.Height = SKIN_SPOT_AZIMUTH_PROBES;
        capture.ProbeRays = {probes.GetData(), probes.GetSize()};
        capture.Lights = &light;
        capture.LightCount = 1;
        Array<SkinSceneItem> scene;
        scene.Add(MakeSkinSlab({}, 1));
        scene[0].Surface.Model = format::MaterialModel::MetallicRoughness;
        scene[0].Surface.BaseColor = {};
        scene.Add(MakeSkinSpotAperture(apertureXWorld));
        BuildSkinScene(devices, scene);
        Array<rr::ReferencePixel> cpuSpecular;
        Array<rr::ReferencePixel> gpuSpecular;
        CaptureMediumPair(devices, capture, cpuSpecular, gpuSpecular);

        REQUIRE(cpuSpecular.GetSize() == probes.GetSize());
        for (usize probe = 0; probe < probes.GetSize(); ++probe)
        {
            // No midpoint is between the polygon's inradius and circumradius.
            const bool isInSpot = GetSkinSpotProbeRadiusWorld(probe) < SKIN_SPOT_RADIUS_WORLD;
            CHECK((cpuSpecular[probe].Radiance.X > 0) == isInSpot);
        }

        scene[0].Surface = MakeSkinSurface(SKIN_DISTANCE_WORLD);
        BuildSkinScene(devices, scene);
        capture.TargetSamples = SKIN_SPOT_DIRECTIONAL_SAMPLES;
        SkinSeedImages cpu;
        SkinSeedImages gpu;
        CaptureSkinSeeds(devices, capture, cpu, gpu);
        for (usize channel = 0; channel < SLAB_CHANNEL_COUNT; ++channel)
        {
            const SkinSpotDirectionalMoments cpuMeasurement =
                MeasureSkinSpotDirectionalMoments(probes, cpu, cpuSpecular, SLAB_CHANNELS[channel]);
            const SkinSpotDirectionalMoments gpuMeasurement =
                MeasureSkinSpotDirectionalMoments(probes, gpu, gpuSpecular, SLAB_CHANNELS[channel]);
            cpuMoments[channel][incidence] = cpuMeasurement;
            gpuMoments[channel][incidence] = gpuMeasurement;
            // The narrow-spot raw parity floor is in power fractions. The normal detector uses sr^-1.
            CheckSkinSpotDirectionalMetric(setup.Name,
                                           channel,
                                           "Centroid m",
                                           GetSkinSpotMeasurement(cpuMeasurement, SkinSpotMetric::CentroidXWorld),
                                           GetSkinSpotMeasurement(gpuMeasurement, SkinSpotMetric::CentroidXWorld),
                                           SKIN_SPOT_CENTROID_PARITY_WORLD);
            CheckSkinSpotDirectionalMetric(setup.Name,
                                           channel,
                                           "Half-plane imbalance",
                                           GetSkinSpotMeasurement(cpuMeasurement, SkinSpotMetric::HalfPlaneImbalance),
                                           GetSkinSpotMeasurement(gpuMeasurement, SkinSpotMetric::HalfPlaneImbalance),
                                           SKIN_SPOT_IMBALANCE_PARITY);
            CheckSkinSpotDirectionalMetric(
                setup.Name,
                channel,
                "Integrated scene-linear radiance per incident power (sr^-1)",
                GetSkinSpotMeasurement(cpuMeasurement, SkinSpotMetric::RadiancePerIncidentPower),
                GetSkinSpotMeasurement(gpuMeasurement, SkinSpotMetric::RadiancePerIncidentPower),
                SKIN_SPOT_POWER_PARITY / GetSkinSpotExitancePerNormalRadiance());
        }
    }
    for (usize channel = 0; channel < SLAB_CHANNEL_COUNT; ++channel)
    {
        CAPTURE(channel);
        CheckSkinSpotDirectionalSymmetry(cpuMoments[channel]);
        CheckSkinSpotDirectionalSymmetry(gpuMoments[channel]);
    }
}

TEST_CASE("Reference skin scatters only within its connected region on CPU and GPU",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const rr::DirectLight light = MakeSkinLight(SKIN_OBLIQUE_LIGHT_DIRECTION);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(SKIN_SAMPLES, SKIN_FIRST_SEED);
    capture.Lights = &light;
    capture.LightCount = 1;
    // A shadowed skin quad x in [-1.2, 0] beside a lit one x in [0, 3]: as separate instances, as one mesh with a
    // millimetre gap, and as one mesh whose pieces share their edge.
    constexpr float32 SHADOWED_MINIMUM_X = -1.2F;
    constexpr float32 GAP_WORLD = .001F;
    enum class Layout : uint8
    {
        SeparateInstances,
        Gap,
        Connected,
    };
    for (const Layout layout : {Layout::SeparateInstances, Layout::Gap, Layout::Connected})
    {
        CAPTURE(static_cast<uint32>(layout));
        Array<SkinSceneItem> scene;
        SkinSceneItem skin;
        skin.Surface = MakeSkinSurface(SKIN_DISTANCE_WORLD);
        const float32 shadowedMaximumX = layout == Layout::Gap ? -GAP_WORLD : 0;
        if (layout == Layout::SeparateInstances)
        {
            skin.Surface.CornersWorld = MakeSkinFront(SHADOWED_MINIMUM_X, 0);
            scene.Add(skin);
            skin.Surface.CornersWorld = MakeSkinFront(0, SKIN_HALF_EXTENT_WORLD);
            scene.Add(skin);
        }
        else
        {
            skin.Pieces.Add(MakeSkinFront(SHADOWED_MINIMUM_X, shadowedMaximumX));
            skin.Pieces.Add(MakeSkinFront(0, SKIN_HALF_EXTENT_WORLD));
            scene.Add(skin);
        }
        scene.Add(MakeShadowWall());
        BuildSkinScene(devices, scene);
        for (Session* session : {&devices.Cpu, &devices.Gpu})
        {
            if (session == &devices.Gpu && devices.HasGpu == false)
            {
                continue;
            }
            Array<rr::ReferencePixel> pixels;
            rr::ReferenceCaptureInfo info;
            Capture(*session, capture, devices.Surface, pixels, info);
            CHECK(info.InvalidContributions == 0);
            float32 leaked = 0;
            float32 spread = 0;
            for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
            {
                const float64 x = GetSkinColumnX(pixel);
                if (x < -Widen(GAP_WORLD))
                {
                    leaked = math::Max(leaked, pixels[pixel].Radiance.X);
                }
                else if (x < SKIN_SHADOW_EDGE_X)
                {
                    spread = math::Max(spread, pixels[pixel].Radiance.X);
                }
            }
            CAPTURE(leaked, spread);
            // Light reaches the shadowed side only through a shared edge; the lit piece spreads into its own shadow.
            CHECK(spread > 0);
            if (layout == Layout::Connected)
            {
                CHECK(leaked > 0);
            }
            else
            {
                CHECK(leaked == 0);
            }
        }
    }
}

TEST_CASE("Plane-parallel skin comparator resolves escape and absorption by scattering order", "[renderer][skin]")
{
    constexpr float64 OBLIQUE_INCIDENT_COSINE = .5;
    constexpr float64 POWER_ROUNDING_TOLERANCE = 1e-10;
    constexpr float64 LOW_ORDER_POWER_TOLERANCE = .015 * SLAB_CONTROL_IRRADIANCE;
    bool hasHeldOutError = false;
    for (usize channel = 0; channel < SLAB_CHANNELS.GetSize(); ++channel)
    {
        const float64 albedo = Widen(SKIN_ALBEDO.*SLAB_CHANNELS[channel]);
        const SlabTransport calibration = MeasurePlaneParallelSlab(
            {Widen(SLAB_THIN_WORLD) * SLAB_EXTINCTION_PER_METRE, albedo, SLAB_CONTROL_IRRADIANCE});
        const float64 reflectionMultiplier =
            FitSlabHigherOrders(calibration.EscapePowerByOrder[SLAB_TWO_EVENTS].Reflected,
                                calibration.EscapePowerByOrder[SLAB_HIGHER_EVENTS].Reflected);
        const float64 transmissionMultiplier =
            FitSlabHigherOrders(calibration.EscapePowerByOrder[SLAB_TWO_EVENTS].Transmitted,
                                calibration.EscapePowerByOrder[SLAB_HIGHER_EVENTS].Transmitted);

        for (const PlaneParallelSlab slab :
             {PlaneParallelSlab{Widen(SLAB_THIN_WORLD) * SLAB_EXTINCTION_PER_METRE, albedo, SLAB_CONTROL_IRRADIANCE},
              PlaneParallelSlab{Widen(SLAB_THICK_WORLD) * SLAB_EXTINCTION_PER_METRE, albedo, SLAB_CONTROL_IRRADIANCE},
              PlaneParallelSlab{Widen(SLAB_HALF_SPACE_WORLD) * SLAB_EXTINCTION_PER_METRE,
                                albedo,
                                SLAB_CONTROL_IRRADIANCE},
              PlaneParallelSlab{Widen(SLAB_THIN_WORLD) * SLAB_EXTINCTION_PER_METRE,
                                albedo,
                                SLAB_CONTROL_IRRADIANCE,
                                OBLIQUE_INCIDENT_COSINE}})
        {
            const bool isCalibration =
                slab.OpticalThickness == Widen(SLAB_THIN_WORLD) * SLAB_EXTINCTION_PER_METRE && slab.IncidentCosine == 1;
            const SlabTransport transport = isCalibration == true ? calibration : MeasurePlaneParallelSlab(slab);
            float64 reflected = 0;
            float64 transmitted = 0;
            for (usize order = 0; order < SLAB_SCATTER_ORDER_COUNT; ++order)
            {
                const SlabRadiance& escape = transport.EscapePowerByOrder[order];
                reflected += escape.Reflected.GetMean();
                transmitted += escape.Transmitted.GetMean();
                WARN("tau " << slab.OpticalThickness << " cosine " << slab.IncidentCosine << " channel " << channel
                            << " order " << order << " reflected " << escape.Reflected.GetMean() << " (SE "
                            << escape.Reflected.GetStandardError() << ") transmitted " << escape.Transmitted.GetMean()
                            << " (SE " << escape.Transmitted.GetStandardError() << ")");
            }
            const float64 absorbed = transport.AbsorbedPower.GetMean();
            CHECK(math::Abs(reflected + transmitted + absorbed - SLAB_CONTROL_IRRADIANCE) <= POWER_ROUNDING_TOLERANCE);
            const float64 ballistic = transport.EscapePowerByOrder[0].Transmitted.GetMean();
            const float64 available = SLAB_CONTROL_IRRADIANCE - ballistic;
            const SlabPower estimate =
                ExtrapolateSlabPower(transport, {reflectionMultiplier, transmissionMultiplier}, available);
            const float64 reflectedError = estimate.Reflected - reflected;
            const float64 transmittedError = estimate.Transmitted - (transmitted - ballistic);
            CHECK(estimate.Reflected + estimate.Transmitted <= available + POWER_ROUNDING_TOLERANCE);
            WARN("tau " << slab.OpticalThickness << " cosine " << slab.IncidentCosine << " channel " << channel
                        << " absorbed " << absorbed << " (SE " << transport.AbsorbedPower.GetStandardError()
                        << ") signed extrapolation error reflected " << reflectedError << " transmitted "
                        << transmittedError);
            if (isCalibration == true)
            {
                CHECK(math::Abs(reflectedError) <= POWER_ROUNDING_TOLERANCE);
                CHECK(math::Abs(transmittedError) <= POWER_ROUNDING_TOLERANCE);
            }
            else
            {
                hasHeldOutError = hasHeldOutError || math::Abs(reflectedError) > LOW_ORDER_POWER_TOLERANCE ||
                                  math::Abs(transmittedError) > LOW_ORDER_POWER_TOLERANCE;
            }
        }
    }
    CHECK(hasHeldOutError == true);
}

namespace
{
void CheckReferenceSkinSlab(float32 thicknessWorld, math::Vector3 baseColour = SKIN_ALBEDO)
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No supported reference renderer adapter");
    }
    if (devices.HasGpu == false)
    {
        WARN("[capability-unavailable:compute-storage] Only the CPU skin slab sweep is available");
    }
    ReportSkinAdapter(devices.Device);

    // This Lambertian scale is the existing half-space profile's closed form.
    const Double3 diffuse =
        Widen(baseColour) * ((1 - NORMAL_INCIDENCE_FRESNEL) * Widen(SKIN_LIGHT_INTENSITY) / math::kPi);
    const rr::DirectLight frontLight = MakeSkinLight({0, 0, 1});
    const rr::DirectLight rearLight = MakeSkinLight({0, 0, -1});
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(SKIN_SAMPLES, SKIN_FIRST_SEED);
    capture.LightCount = 1;

    CAPTURE(thicknessWorld);
    Array<SkinSceneItem> scene;
    scene.Add(MakeSkinSlab({}, thicknessWorld));
    math::Vector3 cpuSpecular{};
    math::Vector3 gpuSpecular{};
    for (const math::Vector3 albedo : {math::Vector3{}, baseColour})
    {
        // Black metallic/roughness isolates the common dielectric lobe. Zero-distance skin
        // with the original base colour also blocks rear illumination, while reflecting diffuse.
        scene[0].Surface.Model =
            albedo == math::Vector3{} ? format::MaterialModel::MetallicRoughness : format::MaterialModel::Skin;
        scene[0].Surface.BaseColor = albedo;
        BuildSkinScene(devices, scene);
        capture.TargetSamples = 1;
        capture.Lights = &frontLight;
        Array<rr::ReferencePixel> cpuControl;
        Array<rr::ReferencePixel> gpuControl;
        CaptureMediumPair(devices, capture, cpuControl, gpuControl);
        if (albedo == math::Vector3{})
        {
            cpuSpecular = MeasureImage(cpuControl).Radiance;
            if (devices.HasGpu == true)
            {
                gpuSpecular = MeasureImage(gpuControl).Radiance;
            }
            CHECK(cpuSpecular.X > 0);
        }
        else
        {
            const math::Vector3 measured = MeasureImage(cpuControl).Radiance - cpuSpecular;
            CheckAnalytic(measured.X, diffuse.X);
            CheckAnalytic(measured.Y, diffuse.Y);
            CheckAnalytic(measured.Z, diffuse.Z);
        }
        capture.Lights = &rearLight;
        CaptureMediumPair(devices, capture, cpuControl, gpuControl);
        for (const Array<rr::ReferencePixel>* pixels : {&cpuControl, &gpuControl})
        {
            for (const rr::ReferencePixel& pixel : *pixels)
            {
                CHECK(pixel.Radiance == math::Vector3{});
            }
        }
    }

    scene[0].Surface = MakeSkinSurface(SKIN_DISTANCE_WORLD);
    scene[0].Surface.BaseColor = baseColour;
    BuildSkinScene(devices, scene);
    capture.TargetSamples = SKIN_SAMPLES;
    SlabChannels cpuDiffusion;
    SlabChannels gpuDiffusion;
    for (const rr::DirectLight* light : {&frontLight, &rearLight})
    {
        capture.Lights = light;
        SkinSeedImages cpu;
        SkinSeedImages gpu;
        CaptureSkinSeeds(devices, capture, cpu, gpu);
        const bool isFrontLit = light == &frontLight;
        if (thicknessWorld == SLAB_HALF_SPACE_WORLD)
        {
            CheckSkinBins(cpu, [&](usize) { return isFrontLit == true ? diffuse + Widen(cpuSpecular) : Double3{}; });
            CheckSkinBins(gpu, [&](usize) { return isFrontLit == true ? diffuse + Widen(gpuSpecular) : Double3{}; });
        }
        RecordSlabRadiance(cpu, cpuSpecular, isFrontLit, cpuDiffusion);
        if (devices.HasGpu == true)
        {
            RecordSlabRadiance(gpu, gpuSpecular, isFrontLit, gpuDiffusion);
        }
    }

    if (thicknessWorld == SLAB_HALF_SPACE_WORLD)
    {
        return;
    }
    const float64 opticalThickness = Widen(thicknessWorld) * SLAB_EXTINCTION_PER_METRE;
    for (usize channel = 0; channel < SLAB_CHANNELS.GetSize(); ++channel)
    {
        const float64 scatteringAlbedo = ComputeSlabScatteringAlbedo(Widen(baseColour.*SLAB_CHANNELS[channel]));
        const SlabTransport comparator =
            MeasurePlaneParallelSlab({opticalThickness, scatteringAlbedo, SLAB_CONTROL_IRRADIANCE});
        WARN("Skin slab " << thicknessWorld << " m, optical thickness " << opticalThickness << ", channel " << channel
                          << ", base colour " << baseColour.*SLAB_CHANNELS[channel] << ", single-scattering albedo "
                          << scatteringAlbedo);
        for (const SlabChannels* measured : {&cpuDiffusion, &gpuDiffusion})
        {
            if (measured == &gpuDiffusion && devices.HasGpu == false)
            {
                continue;
            }
            const bool isCpu = measured == &cpuDiffusion;
            const SlabRadiance& radiance = (*measured)[channel];
            CheckSlabDifference(isCpu == true ? "CPU reflected" : "GPU reflected",
                                radiance.Reflected,
                                comparator.ScatteredRadiance.Reflected);
            CheckSlabDifference(isCpu == true ? "CPU transmitted" : "GPU transmitted",
                                radiance.Transmitted,
                                comparator.ScatteredRadiance.Transmitted);
            // Each Lambertian exit's Fresnel factor is at most 1 - F0. Undo that maximum and
            // convert axial radiance to the corresponding angle-independent lobe power bound.
            const float64 fluxScale = math::kPi / ((1 - NORMAL_INCIDENCE_FRESNEL) * SLAB_CONTROL_IRRADIANCE);
            const float64 totalPower = (radiance.Reflected.GetMean() + radiance.Transmitted.GetMean()) * fluxScale;
            const float64 powerNoise =
                SLAB_STANDARD_ERRORS *
                (radiance.Reflected.GetStandardError() + radiance.Transmitted.GetStandardError()) * fluxScale;
            // A half-space absorbs light that a slab transmits, so the sum may exceed the base colour, never one.
            // reference_subsurface_slab_tests.cpp checks the exact bound of the fractions.
            CAPTURE(isCpu, channel, totalPower, powerNoise);
            CHECK(totalPower <= 1 + powerNoise);
        }
    }

    // A pure absorber has no scattered signal. The attenuated collimated beam is a separate term.
    const SlabRadiance zeroScatter =
        MeasurePlaneParallelSlab({opticalThickness, 0, SLAB_CONTROL_IRRADIANCE}).ScatteredRadiance;
    CHECK(zeroScatter.Reflected.GetMean() == 0);
    CHECK(zeroScatter.Transmitted.GetMean() == 0);
}
} // namespace

TEST_CASE("Reference skin slab reflection and transmission compared with plane-parallel transport at 5 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_THIN_WORLD);
}

TEST_CASE("Reference skin slab reflection and transmission compared with plane-parallel transport at 15 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_INTERMEDIATE_WORLD);
}

TEST_CASE("Reference skin slab reflection and transmission compared with plane-parallel transport at 25 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_MIDDLE_WORLD);
}

TEST_CASE("Reference skin slab reflection and transmission compared with plane-parallel transport at 50 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_THICK_WORLD);
}

TEST_CASE("Reference skin slab reflection and transmission compared with plane-parallel transport at 160 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_DEEP_WORLD);
}

TEST_CASE("Reference skin slab matches plane-parallel transport at held-out albedos and 100 mm",
          "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_HELD_OUT_WORLD, SLAB_HELD_OUT_ALBEDO);
}

TEST_CASE("Reference skin preserves the half-space slab control", "[renderer][gpu][reference-compute][skin]")
{
    CheckReferenceSkinSlab(SLAB_HALF_SPACE_WORLD);
}

namespace
{
/// Print one implementation's raw per-seed AOV means, the evidence recorded for each backend (renderer-systems.md,
/// "Metal finite-slab validation").
void ReportSkinSeedMeans(const char* implementation, const SkinSeedImages& images)
{
    for (usize seed = 0; seed < REFERENCE_SEED_COUNT; ++seed)
    {
        const ImageMeans means = MeasureImage(images[seed]);
        WARN(implementation << " seed " << SKIN_FIRST_SEED + seed << " emission " << means.Emission.X << " "
                            << means.Emission.Y << " " << means.Emission.Z << ", direct " << means.Direct.X << " "
                            << means.Direct.Y << " " << means.Direct.Z << ", indirect " << means.Indirect.X << " "
                            << means.Indirect.Y << " " << means.Indirect.Z << ", radiance " << means.Radiance.X << " "
                            << means.Radiance.Y << " " << means.Radiance.Z);
    }
}
} // namespace

TEST_CASE("Reference skin matches between CPU and GPU in a lit room at several depths",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No supported reference renderer adapter");
    }
    if (devices.HasGpu == false)
    {
        SKIP("[capability-unavailable:compute-storage] The lit-room skin comparison needs GPU compute storage");
    }
    ReportSkinAdapter(devices.Device);
    // A skin slab facing the camera, a white Lambertian wall at an angle beside it and a one-sided emitter that lights
    // both, under a coloured environment.
    Array<SkinSceneItem> scene;
    scene.Add(MakeSkinSlab(SKIN_DISTANCE_WORLD, .03F));
    SkinSceneItem wall;
    wall.Surface.CornersWorld = {{{.2F, -1, -1.5F}, {.2F, 1, -1.5F}, {1.2F, 1, -.01F}, {1.2F, -1, -.01F}}};
    wall.Surface.BaseColor = {.7F, .7F, .7F};
    wall.Surface.Model = format::MaterialModel::Diffuse;
    scene.Add(wall);
    SkinSceneItem emitter;
    emitter.Surface.CornersWorld = {{{-.8F, -.4F, -1}, {-.4F, -.4F, -1}, {-.4F, .4F, -1}, {-.8F, .4F, -1}}};
    emitter.Surface.Emission = {6, 5, 4};
    emitter.Surface.IsEmissionTwoSided = false;
    emitter.Surface.BaseColor = {};
    emitter.Surface.Model = format::MaterialModel::Diffuse;
    scene.Add(emitter);
    BuildSkinScene(devices, scene);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(SKIN_SAMPLES, SKIN_FIRST_SEED);
    capture.Environment = {.05F, .1F, .2F};
    capture.RouletteDepth = 2;
    for (const uint32 depth : {1U, 4U})
    {
        CAPTURE(depth);
        capture.MaxDepth = depth;
        for (const rr::ReferenceLightSampling sampling :
             {rr::ReferenceLightSampling::UniformArea, rr::ReferenceLightSampling::SeparateDirectional})
        {
            capture.LightSampling = sampling;
            SkinSeedImages cpu;
            SkinSeedImages gpu;
            CaptureSkinSeeds(devices, capture, cpu, gpu);
            WARN("Skin lit room, depth " << depth << ", "
                                         << (sampling == rr::ReferenceLightSampling::UniformArea
                                                 ? "UniformArea"
                                                 : "SeparateDirectional"));
            ReportSkinSeedMeans("CPU", cpu);
            ReportSkinSeedMeans("GPU", gpu);
            ImageMeans means = MeasureImage(cpu[0]);
            CAPTURE(means.Direct.X, means.Indirect.X, means.Radiance.X);
            CHECK(means.Direct.X > 0);
            if (depth > 1)
            {
                CHECK(means.Indirect.X > 0);
            }
            // The LUSL kernel's Slang original (renderer_reference.slang) commits the same bytes on this device.
            Session slang;
            REQUIRE(Prepare(devices.Device,
                            rr::ReferenceTraversal::GpuCompute,
                            slang,
                            false,
                            TraceKernels::Geometric,
                            GetReferenceKernels(KernelSource::SlangOriginal, ReferenceDiagnostic::None)) == S::Ready);
            REQUIRE(slang.Renderer.Release(slang.Snapshot) == S::Ready);
            REQUIRE(BuildSkinSnapshot(slang.Renderer, slang.Program, scene, slang.Snapshot) == S::Ready);
            capture.Seed = SKIN_FIRST_SEED;
            Array<rr::ReferencePixel> original;
            rr::ReferenceCaptureInfo originalInfo;
            Capture(slang, capture, devices.Surface, original, originalInfo);
            CHECK(CountDifferingPixels(gpu[0], original) == 0);
        }
    }
}

TEST_CASE("Reference skin rejects unsupported profiles and preserves the active capture",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const rr::DirectLight light = MakeSkinLight(SKIN_OBLIQUE_LIGHT_DIRECTION);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(8, SKIN_FIRST_SEED);
    capture.Lights = &light;
    capture.LightCount = 1;
    Array<math::Vector3> box;
    AppendMediumBox({-.5F, -.5F, -2}, {.5F, .5F, -1}, box);
    const rr::ReferenceMediumDescription medium = MakeMedium(box, {1, 1, 1});
    for (const bool hasDistance : {true, false})
    {
        CAPTURE(hasDistance);
        Array<SkinSceneItem> scene;
        scene.Add(MakeSkinSlab(hasDistance == true ? SKIN_DISTANCE_WORLD : math::Vector3{}, 1));
        BuildSkinScene(devices, scene);
        for (Session* session : {&devices.Cpu, &devices.Gpu})
        {
            if (session == &devices.Gpu && devices.HasGpu == false)
            {
                continue;
            }
            const auto begin = [&](const rr::ReferenceCaptureDescription& description) {
                rr::ReferenceCapture handle;
                const S status = session->Renderer.BeginReferenceCapture(session->Snapshot, description, handle);
                if (status == S::Ready || status == S::Pending)
                {
                    REQUIRE(session->Renderer.Release(handle) == S::Ready);
                }
                return status;
            };
            // Subsurface transport has no resampled light estimator, medium or optical connections; a zero
            // distance is the metallic/roughness material, which they all admit.
            const S rejected = hasDistance == true ? S::Unsupported : S::Ready;
            const auto isExpected = [&](S status) {
                return hasDistance == true ? status == rejected : (status == S::Ready || status == S::Pending);
            };
            rr::ReferenceCaptureDescription variant = capture;
            variant.LightSampling = rr::ReferenceLightSampling::ResampledProjectedSolidAngle;
            CHECK(isExpected(begin(variant)));
            variant.LightSampling = rr::ReferenceLightSampling::ResampledFormFactor;
            CHECK(isExpected(begin(variant)));
            variant = capture;
            variant.MediumOrNull = &medium;
            CHECK(isExpected(begin(variant)));
            constexpr float32 OPTICAL_WAVELENGTH_WORLD = .001F;
            variant = capture;
            variant.OpticalWavelengthWorld = OPTICAL_WAVELENGTH_WORLD;
            if (hasDistance == true)
            {
                CHECK(begin(variant) == S::Unsupported);
            }
            const S admitted = begin(capture);
            CHECK((admitted == S::Ready || admitted == S::Pending));
        }
    }
    // A rejected update leaves the completed capture, its integral and its pixels in place: an unsupported light
    // estimator, then a scene beyond the CPU budget.
    Array<SkinSceneItem> scene;
    scene.Add(MakeSkinSlab(SKIN_DISTANCE_WORLD, 1));
    BuildSkinScene(devices, scene);
    for (Session* session : {&devices.Cpu, &devices.Gpu})
    {
        if (session == &devices.Gpu && devices.HasGpu == false)
        {
            continue;
        }
        rr::Renderer& renderer = session->Renderer;
        rr::ReferenceCapture handle;
        const S begun = renderer.BeginReferenceCapture(session->Snapshot, capture, handle);
        REQUIRE((begun == S::Ready || begun == S::Pending));
        REQUIRE(Run(renderer, handle, devices.Surface) == S::Ready);
        Array<rr::ReferencePixel> before;
        REQUIRE(before.TryResize(usize(capture.Width) * capture.Height) == true);
        REQUIRE(renderer.CopyReferencePixels(handle, before.GetData(), before.GetSize()) == S::Ready);
        rr::ReferenceCaptureInfo info;
        REQUIRE(renderer.GetReferenceCaptureInfo(handle, info) == S::Ready);
        const uint64 revision = info.Revision;
        const auto checkPreserved = [&]() {
            rr::ReferenceCaptureInfo after;
            REQUIRE(renderer.GetReferenceCaptureInfo(handle, after) == S::Ready);
            CHECK(after.Revision == revision);
            CHECK(after.Complete == true);
            Array<rr::ReferencePixel> pixels;
            REQUIRE(pixels.TryResize(before.GetSize()) == true);
            REQUIRE(renderer.CopyReferencePixels(handle, pixels.GetData(), pixels.GetSize()) == S::Ready);
            for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
            {
                CHECK(pixels[pixel].Radiance == before[pixel].Radiance);
            }
        };
        rr::ReferenceCaptureDescription resampled = capture;
        resampled.LightSampling = rr::ReferenceLightSampling::ResampledProjectedSolidAngle;
        CHECK(renderer.UpdateReferenceCapture(handle, session->Snapshot, resampled) == S::Unsupported);
        checkPreserved();
        // A dense skin grid whose reference triangles, BVH and fingerprint exceed the 64 MiB CPU budget.
        constexpr uint32 GRID_QUADS = 256;
        SkinSceneItem dense;
        dense.Surface = MakeSkinSurface(SKIN_DISTANCE_WORLD);
        const float32 step = 2 * SKIN_HALF_EXTENT_WORLD / GRID_QUADS;
        for (uint32 row = 0; row < GRID_QUADS; ++row)
        {
            for (uint32 column = 0; column < GRID_QUADS; ++column)
            {
                const float32 x0 = -SKIN_HALF_EXTENT_WORLD + step * static_cast<float32>(column);
                const float32 y0 = -SKIN_HALF_EXTENT_WORLD + step * static_cast<float32>(row);
                dense.Pieces.Add({{{x0, y0, 0}, {x0, y0 + step, 0}, {x0 + step, y0 + step, 0}, {x0 + step, y0, 0}}});
            }
        }
        Array<SkinSceneItem> denseScene;
        denseScene.Add(dense);
        rr::Snapshot denseSnapshot;
        REQUIRE(BuildSkinSnapshot(renderer, session->Program, denseScene, denseSnapshot) == S::Ready);
        CHECK(renderer.UpdateReferenceCapture(handle, denseSnapshot, capture) == S::CapacityExceeded);
        checkPreserved();
        REQUIRE(renderer.Release(denseSnapshot) == S::Ready);
        REQUIRE(renderer.Release(handle) == S::Ready);
    }
}

#if defined(LUDUS_TEST_RAY)
TEST_CASE("Native reference queries admit zero-distance skin and reject subsurface skin",
          "[renderer][gpu][reference-compute][skin]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard() noexcept
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (StartComputeDevice(device, surface, true) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] No adapter is available");
    }
    rhi::RayCapabilities capabilities;
    const S capabilityStatus = rhi::GetRayCapabilities(device, capabilities);
    if (capabilityStatus == S::Unsupported)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The adapter does not provide inline ray queries");
    }
    REQUIRE(capabilityStatus == S::Ready);
    Session native;
    REQUIRE(Prepare(device, rr::ReferenceTraversal::NativeQueries, native) == S::Ready);
    REQUIRE(native.Renderer.Release(native.Snapshot) == S::Ready);

    const rr::DirectLight light = MakeSkinLight(SKIN_OBLIQUE_LIGHT_DIRECTION);
    rr::ReferenceCaptureDescription capture = MakeSkinCapture(1, SKIN_FIRST_SEED);
    capture.Lights = &light;
    capture.LightCount = 1;
    capture.LightSampling = rr::ReferenceLightSampling::UniformArea;

    Array<SkinSceneItem> scene;
    scene.Add(MakeSkinSlab({}, 1));
    REQUIRE(BuildSkinSnapshot(native.Renderer, native.Program, scene, native.Snapshot) == S::Ready);
    rr::ReferenceCapture handle;
    const S admitted = native.Renderer.BeginReferenceCapture(native.Snapshot, capture, handle);
    REQUIRE((admitted == S::Ready || admitted == S::Pending));
    REQUIRE(native.Renderer.Release(handle) == S::Ready);
    REQUIRE(native.Renderer.Release(native.Snapshot) == S::Ready);

    scene[0].Surface.ScatteringDistanceWorld = SKIN_DISTANCE_WORLD;
    REQUIRE(BuildSkinSnapshot(native.Renderer, native.Program, scene, native.Snapshot) == S::Ready);
    CHECK(native.Renderer.BeginReferenceCapture(native.Snapshot, capture, handle) == S::Unsupported);
}
#endif

TEST_CASE("Single-scattering error per GPU second baseline", "[.medium-baseline][renderer][gpu]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false || devices.HasGpu == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU compute adapter");
    }
    // The camera-side slab of the closed-form case: the baseline for later light-distance proposals (issue #1395).
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    Array<math::Vector3> corners;
    AppendMediumBox({-SCATTERING_SLAB_HALF_EXTENT_WORLD, -SCATTERING_SLAB_HALF_EXTENT_WORLD, 0},
                    {SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_WORLD},
                    corners);
    const rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    const rr::DirectLight light = MakeScatteringLight({0, 0, 1});
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    capture.Lights = &light;
    capture.LightCount = 1;
    const float64 depth = Widen(SCATTERING_SLAB_WORLD);
    Array<rr::ReferencePixel> pixels;
    rr::ReferenceCaptureInfo info;
    capture.TargetSamples = 1;
    Capture(devices.Gpu, capture, devices.Surface, pixels, info); // Warm the kernel before timing.
    for (const uint32 samples : {16U, 64U, 256U})
    {
        capture.TargetSamples = samples;
        const uint64 started = time::NowTicks();
        Capture(devices.Gpu, capture, devices.Surface, pixels, info);
        const float64 seconds =
            static_cast<float64>(time::NowTicks() - started) / static_cast<float64>(time::NANOSECONDS_PER_SECOND);
        float64 squared = 0;
        for (const rr::ReferencePixel& pixel : pixels)
        {
            for (usize channel = 0; channel < SCATTERING_CHANNELS; ++channel)
            {
                const float64 extinction = GetExtinction(channel);
                const float64 expected =
                    GetScatteredSource(channel) * (1 - math::Exp(-2 * extinction * depth)) / (2 * extinction);
                const float64 relative = (GetChannel(pixel.Direct, channel) - expected) / expected;
                squared += relative * relative;
            }
        }
        const float64 rmsRelative = math::Sqrt(squared / static_cast<float64>(pixels.GetSize() * SCATTERING_CHANNELS));
        // Efficiency 1 / (error^2 seconds) is independent of the sample count for an unbiased estimator.
        WARN("samples " << samples << ": RMS relative error " << rmsRelative << ", " << seconds << " s, efficiency "
                        << 1 / (rmsRelative * rmsRelative * seconds));
        CHECK(rmsRelative > 0);
    }
}

namespace
{
// --- Polarized medium scattering in optical captures (renderer-systems.md) ------------------------------------------
constexpr float32 POLARIZED_MEDIUM_WAVELENGTH_WORLD = 5e-7F;
/// 3 / (16 pi): Rayleigh's phase function per steradian is this times (1 + mu^2).
constexpr float64 RAYLEIGH_PHASE_SCALE = 3 / (16 * math::kPi);
/// Light from the camera side, `angle` from the slab normal in x, lights a slab event at depth z after z / cos(angle)
/// inside; the camera ray leaves it after z. The light's propagation (sin, 0, cos) and the camera's (0, 0, -1) span the
/// x-z scattering plane, at the cosine mu = -cos(angle) of the scattering angle.
float64 IntegrateObliqueSlab(float64 angle, usize channel)
{
    const float64 rate = GetExtinction(channel) * (1 + 1 / math::Cos(angle));
    return (1 - math::Exp(-rate * Widen(SCATTERING_SLAB_WORLD))) / rate;
}
/// The slab of the closed-form cases, with the given phase function.
rr::ReferenceMediumDescription MakePolarizedSlab(const Array<math::Vector3>& corners, rr::ReferenceMediumPhase phase)
{
    rr::ReferenceMediumDescription medium = MakeScatteringMedium(corners, SCATTERING_COEFFICIENT);
    medium.Phase = phase;
    return medium;
}
void AppendScatteringSlab(Array<math::Vector3>& outCorners)
{
    AppendMediumBox({-SCATTERING_SLAB_HALF_EXTENT_WORLD, -SCATTERING_SLAB_HALF_EXTENT_WORLD, 0},
                    {SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_HALF_EXTENT_WORLD, SCATTERING_SLAB_WORLD},
                    outCorners);
}
} // namespace

TEST_CASE("Rayleigh medium scattering matches its analytic phase function in RGB captures on CPU and GPU",
          "[renderer][gpu][reference-compute][medium]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    Array<math::Vector3> corners;
    AppendScatteringSlab(corners);
    const rr::ReferenceMediumDescription medium = MakePolarizedSlab(corners, rr::ReferenceMediumPhase::Rayleigh);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    // The captures after the loop reuse the last light, so it outlives the loop.
    rr::DirectLight light;
    capture.Lights = &light;
    capture.LightCount = 1;
    for (const float64 angle : {math::kPi / 6, math::kPi / 3})
    {
        CAPTURE(angle);
        light =
            MakeScatteringLight({static_cast<float32>(math::Sin(angle)), 0, static_cast<float32>(math::Cos(angle))});
        const float64 mu = -math::Cos(angle);
        CheckSingleScattering(devices, capture, [&](float64, float64, usize channel) {
            return Widen(SCATTERING_LIGHT_INTENSITY) * GetChannel(SCATTERING_COEFFICIENT, channel) *
                   RAYLEIGH_PHASE_SCALE * (1 + mu * mu) * IntegrateObliqueSlab(angle, channel);
        });
    }
    // The phase is part of the declared integral.
    rr::ReferenceCaptureInfo rayleighInfo;
    Array<rr::ReferencePixel> pixels;
    Capture(devices.Cpu, capture, devices.Surface, pixels, rayleighInfo);
    const rr::ReferenceMediumDescription isotropic = MakePolarizedSlab(corners, rr::ReferenceMediumPhase::Isotropic);
    capture.MediumOrNull = &isotropic;
    rr::ReferenceCaptureInfo isotropicInfo;
    Capture(devices.Cpu, capture, devices.Surface, pixels, isotropicInfo);
    CHECK(rayleighInfo.SceneFingerprintLow != isotropicInfo.SceneFingerprintLow);
}

TEST_CASE("Rayleigh medium events polarize optical captures to the analytic degree of polarization on CPU and GPU",
          "[renderer][gpu][reference-compute][medium][wave-polarization]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices, TraceKernels::WithOptical) == false)
    {
        SKIP("No Metal adapter");
    }
    // Thanks to Lord Rayleigh (J. W. Strutt), "On the light from the sky, its polarization and colour",
    // Philosophical Magazine 41 (1871), pp. 107-120 and 274-279, and to Subrahmanyan Chandrasekhar, "Radiative
    // Transfer" (1950), section 17, for the single-scattering intensities: unpolarized light scattered at angle theta
    // leaves (3 / (16 pi)) across the scattering plane and (3 / (16 pi)) cos^2 theta within it, so its degree of
    // polarization is sin^2 theta / (1 + cos^2 theta).
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    Array<math::Vector3> corners;
    AppendScatteringSlab(corners);
    const rr::ReferenceMediumDescription medium = MakePolarizedSlab(corners, rr::ReferenceMediumPhase::Rayleigh);
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    capture.OpticalWavelengthWorld = POLARIZED_MEDIUM_WAVELENGTH_WORLD;
    capture.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
    capture.HasOpticalAnalyzer = true;
    // Both light paths enter the slab through its top face: z tan(angle) + 1 stays inside its half extent.
    for (const float64 angle : {math::kPi / 6, math::kPi / 3})
    {
        CAPTURE(angle);
        const rr::DirectLight light =
            MakeScatteringLight({static_cast<float32>(math::Sin(angle)), 0, static_cast<float32>(math::Cos(angle))});
        capture.Lights = &light;
        capture.LightCount = 1;
        const float64 mu = -math::Cos(angle);
        // An analyzer across the x-z scattering plane passes the perpendicular share, one along x the parallel share.
        for (const bool isAcross : {true, false})
        {
            CAPTURE(isAcross);
            capture.OpticalAnalyzerAxisWorld = isAcross == true ? math::Vector3{0, 1, 0} : math::Vector3{1, 0, 0};
            const float64 share = isAcross == true ? 1 : mu * mu;
            CheckSingleScattering(devices, capture, [&](float64, float64, usize channel) {
                return Widen(SCATTERING_LIGHT_INTENSITY) * GetChannel(SCATTERING_COEFFICIENT, channel) *
                       RAYLEIGH_PHASE_SCALE * share * IntegrateObliqueSlab(angle, channel);
            });
        }
        // The degree of polarization of each pixel's matched captures: both analyzers use the same samples, and every
        // sample of a pixel scatters at the same angle, so the ratio is exact up to float32 rounding.
        {
            StaticArray<Array<rr::ReferencePixel>, 2> across;
            StaticArray<Array<rr::ReferencePixel>, 2> along;
            capture.TargetSamples = SCATTERING_SAMPLES;
            capture.Seed = 1395;
            capture.OpticalAnalyzerAxisWorld = {0, 1, 0};
            CaptureMediumPair(devices, capture, across[0], across[1]);
            capture.OpticalAnalyzerAxisWorld = {1, 0, 0};
            CaptureMediumPair(devices, capture, along[0], along[1]);
            const float64 expected = (1 - mu * mu) / (1 + mu * mu);
            for (usize implementation = 0; implementation < (devices.HasGpu == true ? 2 : 1); ++implementation)
            {
                for (usize pixel = 0; pixel < across[implementation].GetSize(); ++pixel)
                {
                    const float64 perpendicular = GetChannel(across[implementation][pixel].Direct, 0);
                    const float64 parallel = GetChannel(along[implementation][pixel].Direct, 0);
                    constexpr float64 DEGREE_TOLERANCE = 1e-4;
                    CAPTURE(implementation, pixel, perpendicular, parallel, expected);
                    REQUIRE(perpendicular + parallel > 0);
                    CHECK(math::Abs((perpendicular - parallel) / (perpendicular + parallel) - expected) <=
                          DEGREE_TOLERANCE);
                }
            }
        }
    }
}

TEST_CASE("Depolarizing medium events leave polarimetric captures equal to scalar optical captures on CPU and GPU",
          "[renderer][gpu][reference-compute][medium][wave-polarization]")
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices, TraceKernels::WithOptical) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem quad = MakeOutOfTheWayQuad();
    BuildMediumScene(devices, &quad, 1);
    Array<math::Vector3> corners;
    AppendScatteringSlab(corners);
    const rr::ReferenceMediumDescription medium = MakePolarizedSlab(corners, rr::ReferenceMediumPhase::Isotropic);
    const float64 angle = math::kPi / 3;
    const rr::DirectLight light =
        MakeScatteringLight({static_cast<float32>(math::Sin(angle)), 0, static_cast<float32>(math::Cos(angle))});
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.MediumOrNull = &medium;
    capture.Lights = &light;
    capture.LightCount = 1;
    capture.OpticalWavelengthWorld = POLARIZED_MEDIUM_WAVELENGTH_WORLD;
    capture.TargetSamples = SCATTERING_SAMPLES;
    // The scalar optical capture estimates the isotropic closed form.
    CheckSingleScattering(devices, capture, [&](float64, float64, usize channel) {
        return GetScatteredSource(channel) * IntegrateObliqueSlab(angle, channel);
    });
    Array<rr::ReferencePixel> scalarCpu;
    Array<rr::ReferencePixel> scalarGpu;
    CaptureMediumPair(devices, capture, scalarCpu, scalarGpu);
    // A depolarizing event leaves the unpolarized measurement, so the polarimetric capture reproduces the scalar one
    // bit for bit, and any analyzer passes exactly half of it.
    capture.OpticalPolarization = rr::ReferenceOpticalPolarization::Polarimetric;
    for (const bool hasAnalyzer : {false, true})
    {
        for (const math::Vector3 axis : {math::Vector3{1, 0, 0}, math::Vector3{0, 1, 0}})
        {
            CAPTURE(hasAnalyzer, axis.X);
            capture.HasOpticalAnalyzer = hasAnalyzer;
            capture.OpticalAnalyzerAxisWorld = axis;
            Array<rr::ReferencePixel> cpu;
            Array<rr::ReferencePixel> gpu;
            CaptureMediumPair(devices, capture, cpu, gpu);
            const float32 scale = hasAnalyzer == true ? .5F : 1;
            const StaticArray<const Array<rr::ReferencePixel>*, 2> polarimetric{{&cpu, &gpu}};
            const StaticArray<const Array<rr::ReferencePixel>*, 2> scalar{{&scalarCpu, &scalarGpu}};
            for (usize implementation = 0; implementation < (devices.HasGpu == true ? 2 : 1); ++implementation)
            {
                for (usize pixel = 0; pixel < polarimetric[implementation]->GetSize(); ++pixel)
                {
                    CAPTURE(implementation, pixel);
                    CHECK((*polarimetric[implementation])[pixel].Direct ==
                          (*scalar[implementation])[pixel].Direct * scale);
                }
            }
        }
    }
}

// --- Fixed-mip texture footprints -------------------------------------------------
// renderer-systems.md, "Fixed-mip footprint probes": whether RT1's fixed texture mip aliases or blurs a fine texture at
// near, far and grazing probes. The comparator integrates the base level over each pixel in image space with binary64
// ray-plane intersections and shares nothing with the renderer.
namespace
{
/// Linear texels 1, 0.5, 0, 0.5 at 1,024 texels per world unit, seen by the pixels of a 2,048-wide 90-degree view.
constexpr usize STRIPE_TEXELS = 4;
constexpr float64 STRIPE_TEXELS_PER_WORLD_UNIT = 1024;
constexpr float64 STRIPE_PIXELS_PER_UNIT_TANGENT = 1024;
constexpr float64 BYTE_MAXIMUM = 255;
constexpr uint8 STRIPE_HALF_BYTE = 128;
/// Places the centre of the brightest texel at the plane's origin, in repeats of the pattern.
constexpr float32 STRIPE_PEAK_OFFSET = .5F / STRIPE_TEXELS;
constexpr float64 STRIPE_REPEATS_PER_WORLD_UNIT = STRIPE_TEXELS_PER_WORLD_UNIT / STRIPE_TEXELS;

enum class StripeAxis : uint8
{
    Tilt,
    Perpendicular,
};
/// A plane through (0, 0, DistanceWorld) whose normal has NormalCosine with the central ray, tilted about y.
struct StripePlane final
{
    float64 DistanceWorld = 1;
    float64 NormalCosine = 1;
    StripeAxis Axis = StripeAxis::Tilt;
};
/// Mean and variance over one pixel of the base level.
struct PixelIntegral final
{
    float64 Mean = 0;
    float64 Variance = 0;
};
/// The linearly filtered, repeated pattern at a signed distance from the brightest texel, in texels.
float64 EvaluateStripe(float64 offsetTexels, float64 halfValue)
{
    constexpr float64 HALF_PERIOD = STRIPE_TEXELS / 2.;
    const float64 periods = math::Abs(offsetTexels) / STRIPE_TEXELS;
    const float64 phase = (periods - std::floor(periods)) * STRIPE_TEXELS;
    const float64 distance = phase > HALF_PERIOD ? STRIPE_TEXELS - phase : phase;
    return distance <= 1 ? 1 + (halfValue - 1) * distance : halfValue * (HALF_PERIOD - distance);
}
/// Integrate one pixel centred at (centreX, centreY) pixels from the central ray by the midpoint rule.
PixelIntegral IntegrateStripePixel(const StripePlane& plane, float64 centreX, float64 centreY, float64 halfValue)
{
    constexpr uint32 MIDPOINTS = 128;
    const float64 normalSine = math::Sqrt(1 - plane.NormalCosine * plane.NormalCosine);
    // At normal incidence, the texture depends on one image axis.
    const uint32 rows = plane.Axis == StripeAxis::Tilt ? 1 : MIDPOINTS;
    float64 sum = 0;
    float64 squaredSum = 0;
    for (uint32 row = 0; row < rows; ++row)
    {
        for (uint32 column = 0; column < MIDPOINTS; ++column)
        {
            const float64 x = (centreX - .5 + (column + .5) / MIDPOINTS) / STRIPE_PIXELS_PER_UNIT_TANGENT;
            const float64 y = (centreY - .5 + (row + .5) / rows) / STRIPE_PIXELS_PER_UNIT_TANGENT;
            const float64 rayScale = plane.DistanceWorld * plane.NormalCosine / (plane.NormalCosine + normalSine * x);
            const float64 position = plane.Axis == StripeAxis::Tilt ? rayScale * x / plane.NormalCosine : rayScale * y;
            const float64 value = EvaluateStripe(position * STRIPE_TEXELS_PER_WORLD_UNIT, halfValue);
            sum += value;
            squaredSum += value * value;
        }
    }
    const float64 count = static_cast<float64>(rows) * MIDPOINTS;
    const float64 mean = sum / count;
    return { .Mean = mean, .Variance = math::Max(squaredSum / count - mean * mean, 0.) };
}

/// Errors of one capture's pixels against the comparator, after division by the uniform white control.
struct StripeError final
{
    float64 Bias = 0;
    float64 RootMeanSquare = 0;
    float64 Largest = 0;
    /// Root mean square expected of independent uniform samples of each pixel, and the largest error in their
    /// standard errors.
    float64 ExpectedRootMeanSquare = 0;
    float64 LargestDeviation = 0;
};
constexpr uint32 STRIPE_VIEW_WIDTH = 64;
constexpr uint32 STRIPE_VIEW_HEIGHT = 8;
/// A rectangle of the image that sees one plane.
struct StripeProbe final
{
    const char* Name = "";
    StripePlane Plane;
    uint32 FirstColumn = 0;
    uint32 ColumnCount = STRIPE_VIEW_WIDTH;
};
StripeError MeasureStripeError(const StripeProbe& probe,
                               const Array<rr::ReferencePixel>& pixels,
                               float64 white,
                               float64 columnSign,
                               uint32 samples)
{
    // Binary32 traversal, interpolation and filtering of a value near one.
    constexpr float64 ROUNDING = 1e-4;
    StripeError error;
    for (uint32 row = 0; row < STRIPE_VIEW_HEIGHT; ++row)
    {
        for (uint32 column = 0; column < probe.ColumnCount; ++column)
        {
            const uint32 imageColumn = probe.FirstColumn + column;
            const float64 centreX = columnSign * (imageColumn + .5 - STRIPE_VIEW_WIDTH / 2.);
            const float64 centreY = row + .5 - STRIPE_VIEW_HEIGHT / 2.;
            const PixelIntegral expected =
                IntegrateStripePixel(probe.Plane, centreX, centreY, STRIPE_HALF_BYTE / BYTE_MAXIMUM);
            const float64 measured =
                static_cast<float64>(pixels[usize{row} * STRIPE_VIEW_WIDTH + imageColumn].Radiance.X) / white;
            const float64 difference = measured - expected.Mean;
            const float64 sampleVariance = expected.Variance / samples;
            error.Bias += difference;
            error.RootMeanSquare += difference * difference;
            error.ExpectedRootMeanSquare += sampleVariance;
            error.Largest = math::Max(error.Largest, math::Abs(difference));
            error.LargestDeviation =
                math::Max(error.LargestDeviation,
                          math::Max(math::Abs(difference) - ROUNDING, 0.) / math::Sqrt(sampleVariance));
        }
    }
    const float64 count = static_cast<float64>(probe.ColumnCount) * STRIPE_VIEW_HEIGHT;
    error.Bias /= count;
    error.RootMeanSquare = math::Sqrt(error.RootMeanSquare / count);
    error.ExpectedRootMeanSquare = math::Sqrt(error.ExpectedRootMeanSquare / count);
    return error;
}

rhi::TextureHandle CreateStripeTexture(rhi::DeviceHandle device, StripeAxis axis, bool isWhite)
{
    constexpr usize TEXEL_BYTES = 4;
    constexpr usize MIP_COUNT = 3;
    // Levels of four, two and one texels; each coarser texel averages two finer ones, rounded to a byte.
    constexpr usize CHAIN_TEXELS = 7;
    constexpr StaticArray<uint8, CHAIN_TEXELS> CHAIN{{255, STRIPE_HALF_BYTE, 0, STRIPE_HALF_BYTE, 192, 64, 128}};
    StaticArray<uint8, CHAIN_TEXELS * TEXEL_BYTES> bytes{};
    for (usize texel = 0; texel < CHAIN_TEXELS; ++texel)
    {
        for (usize channel = 0; channel < TEXEL_BYTES; ++channel)
        {
            const bool isAlpha = channel == TEXEL_BYTES - 1;
            bytes[texel * TEXEL_BYTES + channel] = isWhite == true || isAlpha == true ? CHAIN[0] : CHAIN[texel];
        }
    }
    const bool isRow = axis == StripeAxis::Tilt;
    StaticArray<rhi::TextureMipUpload, MIP_COUNT> mips{};
    usize offset = 0;
    for (usize mip = 0; mip < MIP_COUNT; ++mip)
    {
        const usize texels = STRIPE_TEXELS >> mip;
        mips[mip] = { .Offset = offset, .RowPitch = isRow == true ? texels * TEXEL_BYTES : TEXEL_BYTES };
        offset += texels * TEXEL_BYTES;
    }
    rhi::TextureDescription description;
    description.Width = isRow == true ? STRIPE_TEXELS : 1;
    description.Height = isRow == true ? 1 : STRIPE_TEXELS;
    description.Format = rhi::RasterFormat::Rgba8Unorm;
    description.MipLevels = MIP_COUNT;
    description.RetainCpuContent = true;
    rhi::TextureUpload upload;
    upload.Bytes = {bytes.GetData(), bytes.GetSize()};
    upload.Mips = {mips.GetData(), mips.GetSize()};
    rhi::TextureHandle texture;
    // Vulkan and Direct3D 12 copy a mip chain on the queue and return Pending until its fence completes.
    S status = rhi::CreateTexture(device, description, upload, texture);
    const uint64 startedTicks = time::NowTicks();
    while (status == S::Pending && time::NowTicks() - startedTicks < TIMEOUT)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = rhi::GetStatus(device, texture);
    }
    REQUIRE(status == S::Ready);
    return texture;
}
/// The part of `plane` between two positions along its tilt axis, facing the camera.
QuadItem MakeStripeQuad(const StripePlane& plane, float32 firstWorld, float32 lastWorld, rhi::TextureHandle texture)
{
    constexpr float32 HALF_HEIGHT_WORLD = .25F;
    const float32 cosine = static_cast<float32>(plane.NormalCosine);
    const math::Vector3 tilt{cosine, 0, -math::Sqrt(1 - cosine * cosine)};
    const math::Vector3 origin{0, 0, static_cast<float32>(plane.DistanceWorld)};
    const math::Vector3 up{0, HALF_HEIGHT_WORLD, 0};
    const math::Vector3 first = origin + tilt * firstWorld;
    const math::Vector3 last = origin + tilt * lastWorld;
    QuadItem quad;
    quad.CornersWorld = {{first - up, first + up, last + up, last - up}};
    quad.BaseColor = {1, 1, 1};
    quad.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    quad.Texture = texture;
    quad.Sampler.Filter = rhi::RasterFilter::Linear;
    quad.Sampler.U = rhi::RasterAddress::Repeat;
    quad.Sampler.V = rhi::RasterAddress::Repeat;
    const float32 repeats = static_cast<float32>(STRIPE_REPEATS_PER_WORLD_UNIT);
    quad.UvTransform = {(lastWorld - firstWorld) * repeats,
                        2 * HALF_HEIGHT_WORLD * repeats,
                        STRIPE_PEAK_OFFSET,
                        STRIPE_PEAK_OFFSET};
    return quad;
}

constexpr usize MAXIMUM_STRIPE_PROBES = 2;
struct StripeView final
{
    StaticArray<StripeProbe, MAXIMUM_STRIPE_PROBES> Probes;
    usize ProbeCount = 0;
};
struct StripeSetting final
{
    const char* Name = "";
    uint32 Samples = 1;
    uint32 Mip = 0;
    bool HasCenterRays = false;
};
constexpr uint32 STRIPE_COARSE_SAMPLES = 16;
constexpr uint32 STRIPE_CONVERGED_SAMPLES = 256;

void CheckFixedMipFootprint(const StripeView& view)
{
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No compute adapter is available");
    }
    const StripePlane& plane = view.Probes[0].Plane;
    rr::DirectLight sun;
    sun.SourceId = 7;
    // Along the shared plane normal, away from the camera, so the near half cannot shade the far one.
    sun.Direction = {static_cast<float32>(math::Sqrt(1 - plane.NormalCosine * plane.NormalCosine)),
                     0,
                     static_cast<float32>(plane.NormalCosine)};
    rr::ReferenceCaptureDescription capture;
    capture.Width = STRIPE_VIEW_WIDTH;
    capture.Height = STRIPE_VIEW_HEIGHT;
    capture.TargetSamples = 1;
    capture.MaxDepth = 2;
    capture.Seed = 1430;
    capture.CameraPosition = {};
    capture.Lights = &sun;
    capture.LightCount = 1;
    capture.LightSampling = rr::ReferenceLightSampling::SeparateDirectional;
    math::Matrix4 lookAt;
    math::Matrix4 projection;
    constexpr float32 NEAR_WORLD = .05F;
    constexpr float32 FAR_WORLD = 20;
    REQUIRE(math::TryLookAt({}, {0, 0, 1}, {0, 1, 0}, lookAt) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(
                2 * std::atan(STRIPE_VIEW_HEIGHT / 2.F / static_cast<float32>(STRIPE_PIXELS_PER_UNIT_TANGENT)),
                static_cast<float32>(STRIPE_VIEW_WIDTH) / STRIPE_VIEW_HEIGHT,
                NEAR_WORLD,
                FAR_WORLD,
                projection) == math::MathStatus::Success);
    capture.WorldToClip = projection * lookAt;
    capture.ReverseZ = true;
    const float64 columnSign = capture.WorldToClip.Columns[0].X > 0 ? 1 : -1;

    // Extents along the tilt axis in whole repeats. A grazing plane fills the image. A facing frame splits at its
    // centre, and its second, farther half continues behind the nearer one so that no ray passes between them.
    constexpr float32 FACING_EXTENT = .5F;
    constexpr float32 GRAZING_EXTENT = 1;
    constexpr float32 OVERLAP = 1.F / 64;
    const auto buildQuads = [&](bool isWhite, StaticArray<QuadItem, MAXIMUM_STRIPE_PROBES>& outQuads) {
        rhi::TextureHandle texture = CreateStripeTexture(devices.Device, plane.Axis, isWhite);
        for (usize probe = 0; probe < view.ProbeCount; ++probe)
        {
            float32 first = -GRAZING_EXTENT;
            float32 last = GRAZING_EXTENT;
            if (view.ProbeCount > 1)
            {
                const float32 inner = probe == 0 ? 0 : -OVERLAP;
                // The image's first half sees the positive side when image x runs against world x.
                const bool isPositiveSide = (probe == 0) == (columnSign < 0);
                first = isPositiveSide == true ? inner : -FACING_EXTENT;
                last = isPositiveSide == true ? FACING_EXTENT : -inner;
            }
            outQuads[probe] = MakeStripeQuad(view.Probes[probe].Plane, first, last, texture);
        }
        BuildMediumScene(devices, outQuads.GetData(), view.ProbeCount);
        REQUIRE(rhi::Destroy(devices.Device, texture) == S::Ready);
    };
    // Binary32 hit positions move the filtered value by up to a thousandth of a texel at the grazing plane, which
    // centre rays repeat in every sample.
    constexpr float32 PARITY_TOLERANCE = 2e-4F;
    // A sample on the exact centre of the black texel reflects nothing and traces no further ray. Rounding decides
    // which samples do.
    constexpr uint64 QUERY_TOLERANCE = 16;
    StaticArray<QuadItem, MAXIMUM_STRIPE_PROBES> quads{};
    buildQuads(true, quads);
    Array<rr::ReferencePixel> cpu;
    Array<rr::ReferencePixel> gpu;
    CaptureMediumPair(devices, capture, cpu, gpu, PARITY_TOLERANCE, QUERY_TOLERANCE);
    const float64 white = static_cast<float64>(cpu[0].Radiance.X);
    constexpr float64 CONTROL_TOLERANCE = 1e-5;
    REQUIRE(white > 0);
    for (const rr::ReferencePixel& pixel : cpu)
    {
        REQUIRE(math::Abs(static_cast<float64>(pixel.Radiance.X) / white - 1) <= CONTROL_TOLERANCE);
    }

    buildQuads(false, quads);
    constexpr usize SETTING_COUNT = 5;
    constexpr usize COARSE = 0;
    constexpr usize CONVERGED = 1;
    constexpr usize CENTER = 2;
    constexpr usize COARSEST_MIP = 4;
    const StaticArray<StripeSetting, SETTING_COUNT> settings{{
        { .Name = "mip 0", .Samples = STRIPE_COARSE_SAMPLES },
        { .Name = "mip 0", .Samples = STRIPE_CONVERGED_SAMPLES },
        { .Name = "mip 0, centre rays", .Samples = STRIPE_COARSE_SAMPLES, .HasCenterRays = true },
        { .Name = "mip 1", .Samples = STRIPE_CONVERGED_SAMPLES, .Mip = 1 },
        { .Name = "mip 2", .Samples = STRIPE_CONVERGED_SAMPLES, .Mip = 2 },
    }};
    // Pixels of one capture are independent; the bias bound uses their count, the deviation bound their maximum.
    constexpr float64 BIAS_STANDARD_ERRORS = 4;
    constexpr float64 LARGEST_STANDARD_ERRORS = 5.5;
    constexpr float64 EXPECTED_ERROR_SCALE = 1.25;
    constexpr float64 ROUNDING = 1e-4;
    // An error that more samples cannot remove, above every converged capture's.
    constexpr float64 POLICY_ERROR = .03;
    float64 worstCenter = 0;
    float64 worstCoarsestMip = 0;
    for (usize index = 0; index < SETTING_COUNT; ++index)
    {
        const StripeSetting& setting = settings[index];
        capture.TargetSamples = setting.Samples;
        capture.TextureMip = setting.Mip;
        capture.CenterRays = setting.HasCenterRays;
        CaptureMediumPair(devices, capture, cpu, gpu, PARITY_TOLERANCE, QUERY_TOLERANCE);
        for (usize probeIndex = 0; probeIndex < view.ProbeCount; ++probeIndex)
        {
            const StripeProbe& probe = view.Probes[probeIndex];
            for (const bool isGpu : {false, true})
            {
                if (isGpu == true && devices.HasGpu == false)
                {
                    continue;
                }
                const StripeError error =
                    MeasureStripeError(probe, isGpu == true ? gpu : cpu, white, columnSign, setting.Samples);
                WARN(probe.Name << ", " << setting.Name << ", " << setting.Samples << " samples, "
                                << (isGpu == true ? "GPU" : "CPU") << ": bias " << error.Bias << ", RMS "
                                << error.RootMeanSquare << ", expected sampling RMS " << error.ExpectedRootMeanSquare
                                << ", largest " << error.Largest);
                if (index == COARSE || index == CONVERGED)
                {
                    const float64 count = static_cast<float64>(probe.ColumnCount) * STRIPE_VIEW_HEIGHT;
                    CHECK(math::Abs(error.Bias) <=
                          BIAS_STANDARD_ERRORS * error.ExpectedRootMeanSquare / math::Sqrt(count) + ROUNDING);
                    CHECK(error.RootMeanSquare <= EXPECTED_ERROR_SCALE * error.ExpectedRootMeanSquare + ROUNDING);
                    CHECK(error.LargestDeviation <= LARGEST_STANDARD_ERRORS);
                }
                worstCenter = index == CENTER ? math::Max(worstCenter, error.RootMeanSquare) : worstCenter;
                worstCoarsestMip =
                    index == COARSEST_MIP ? math::Max(worstCoarsestMip, error.RootMeanSquare) : worstCoarsestMip;
            }
        }
    }
    // The controls fail, so the fixture can see both kinds of error that the trigger names.
    CHECK(worstCoarsestMip > POLICY_ERROR);
    CHECK(worstCenter > POLICY_ERROR);
}
} // namespace

TEST_CASE("The stripe footprint comparator matches the independent centre-pixel integrals",
          "[renderer][texture-footprint]")
{
    // Issue 1430, "A two-axis control for the oblique plane": 2,048-squared midpoint samples in image space.
    struct CentrePixel final
    {
        StripePlane Plane;
        float64 Mean;
    };
    constexpr float64 GRAZING_COSINE = .125;
    constexpr float64 MIDPOINT_ERROR = 1e-4;
    constexpr usize CASE_COUNT = 8;
    const StaticArray<CentrePixel, CASE_COUNT> cases{{
        {{1, 1, StripeAxis::Tilt}, .875},
        {{1, 1, StripeAxis::Perpendicular}, .875},
        {{2, 1, StripeAxis::Tilt}, .75},
        {{2, 1, StripeAxis::Perpendicular}, .75},
        {{1, GRAZING_COSINE, StripeAxis::Tilt}, .499993},
        {{1, GRAZING_COSINE, StripeAxis::Perpendicular}, .874999},
        {{2, GRAZING_COSINE, StripeAxis::Tilt}, .499992},
        {{2, GRAZING_COSINE, StripeAxis::Perpendicular}, .749999},
    }};
    for (const CentrePixel& centre : cases)
    {
        const float64 mean = IntegrateStripePixel(centre.Plane, 0, 0, .5).Mean;
        CAPTURE(centre.Plane.DistanceWorld, centre.Plane.NormalCosine, mean, centre.Mean);
        CHECK(math::Abs(mean - centre.Mean) <= MIDPOINT_ERROR);
    }
}

TEST_CASE("The fixed reference mip converges to the pixel footprint at near and far probes of one frame",
          "[renderer][gpu][reference-compute][texture-footprint]")
{
    // A quarter texel and five texels per pixel.
    constexpr float64 NEAR_DISTANCE_WORLD = .25;
    constexpr float64 FAR_DISTANCE_WORLD = 5;
    constexpr uint32 HALF_WIDTH = STRIPE_VIEW_WIDTH / 2;
    StripeView view;
    view.ProbeCount = 2;
    view.Probes[0] = { .Name = "Near", .Plane = { .DistanceWorld = NEAR_DISTANCE_WORLD }, .ColumnCount = HALF_WIDTH };
    view.Probes[1] =
    {
        .Name = "Far",
        .Plane = { .DistanceWorld = FAR_DISTANCE_WORLD },
        .FirstColumn = HALF_WIDTH,
        .ColumnCount = HALF_WIDTH,
    };
    CheckFixedMipFootprint(view);
}

TEST_CASE("The fixed reference mip converges to the pixel footprint of a grazing plane",
          "[renderer][gpu][reference-compute][texture-footprint]")
{
    // One texel per pixel across the tilt and eight along it.
    constexpr float64 GRAZING_COSINE = .125;
    for (const StripeAxis axis : {StripeAxis::Tilt, StripeAxis::Perpendicular})
    {
        StripeView view;
        view.ProbeCount = 1;
        view.Probes[0].Name = axis == StripeAxis::Tilt ? "Grazing, along the tilt" : "Grazing, across the tilt";
        view.Probes[0].Plane = { .DistanceWorld = 1, .NormalCosine = GRAZING_COSINE, .Axis = axis };
        CheckFixedMipFootprint(view);
    }
}

namespace
{
// A diffuse wall that faces -z, lit through quads between it and the light, and seen by a fixed probe ray from in front
// of every quad, so the camera path crosses no glass.
constexpr float32 PANE_WALL_Z_WORLD = 1;
constexpr float32 PANE_PROBE_Z_WORLD = .9F;
constexpr float32 PANE_FIRST_Z_WORLD = .5F;
constexpr float32 PANE_SECOND_Z_WORLD = 0;
constexpr float32 PANE_BLOCKER_BEHIND_Z_WORLD = -.5F;
constexpr float32 PANE_BLOCKER_BEFORE_Z_WORLD = .75F;
// Small quads keep the self-intersection offset, which grows with their corner coordinates, below the tolerances.
constexpr float32 PANE_HALF_EXTENT_WORLD = 5;
constexpr float32 PANE_LIGHT_DISTANCE_WORLD = 5;
constexpr float32 PANE_WALL_ALBEDO = .8F;
constexpr float32 PANE_SUN_RADIUS_RADIANS = .0047F;
constexpr uint32 PANE_IMAGE_EXTENT = 8;
constexpr uint32 PANE_SAMPLE_COUNT = 16;
constexpr float64 PANE_INDEX = 1.5;
constexpr usize PANE_MAX_QUADS = 4;
constexpr uint64 PANE_PATH_SAMPLES = uint64{PANE_IMAGE_EXTENT} * PANE_IMAGE_EXTENT * PANE_SAMPLE_COUNT;

enum class PaneLight : uint8
{
    Sun,
    SunDisk,
    Point,
    Spot,
};
QuadItem MakePaneQuad(float32 zWorld, ludus::content::scene_format::MaterialModel model)
{
    QuadItem quad;
    quad.CornersWorld[0] = {-PANE_HALF_EXTENT_WORLD, -PANE_HALF_EXTENT_WORLD, zWorld};
    quad.CornersWorld[1] = {-PANE_HALF_EXTENT_WORLD, PANE_HALF_EXTENT_WORLD, zWorld};
    quad.CornersWorld[2] = {PANE_HALF_EXTENT_WORLD, PANE_HALF_EXTENT_WORLD, zWorld};
    quad.CornersWorld[3] = {PANE_HALF_EXTENT_WORLD, -PANE_HALF_EXTENT_WORLD, zWorld};
    quad.BaseColor = {PANE_WALL_ALBEDO, PANE_WALL_ALBEDO, PANE_WALL_ALBEDO};
    quad.Model = model;
    return quad;
}
rr::DirectLight MakePaneLight(PaneLight kind, float64 angle)
{
    const float32 sine = static_cast<float32>(math::Sin(angle));
    const float32 cosine = static_cast<float32>(math::Cos(angle));
    rr::DirectLight light;
    light.SourceId = 1;
    light.Direction = {-sine, 0, cosine};
    if (kind == PaneLight::Sun || kind == PaneLight::SunDisk)
    {
        light.AngularRadiusRadians = kind == PaneLight::SunDisk ? PANE_SUN_RADIUS_RADIANS : 0;
        return light;
    }
    light.Kind = kind == PaneLight::Point ? rr::LightKind::Point : rr::LightKind::Spot;
    light.Intensity = PANE_LIGHT_DISTANCE_WORLD * PANE_LIGHT_DISTANCE_WORLD;
    light.Position = math::Vector3{0, 0, PANE_WALL_Z_WORLD} - light.Direction * PANE_LIGHT_DISTANCE_WORLD;
    return light;
}
/// (1 - R) / (1 + R) for the unpolarized interface reflectance R: a nonabsorbing slab's transmittance summed over its
/// interreflections, evaluated from Snell's law and the Fresnel equations independently of the renderer.
float64 ComputePaneTransmittance(float64 angle)
{
    const float64 cosine = math::Cos(angle);
    const float64 sine = math::Sin(angle) / PANE_INDEX;
    const float64 transmitted = math::Sqrt(1 - sine * sine);
    const float64 perpendicular = (cosine - PANE_INDEX * transmitted) / (cosine + PANE_INDEX * transmitted);
    const float64 parallel = (PANE_INDEX * cosine - transmitted) / (PANE_INDEX * cosine + transmitted);
    const float64 reflectance = (perpendicular * perpendicular + parallel * parallel) / 2;
    return (1 - reflectance) / (1 + reflectance);
}
struct PaneMeasurement final
{
    float64 Direct = 0;
    float64 Radiance = 0;
    uint64 GlassBlockedLightSamples = 0;
};
/// One session's image means, with the pixels for a parity comparison.
PaneMeasurement MeasurePane(Session& inoutSession,
                            const rr::ReferenceCaptureDescription& capture,
                            rhi::SurfaceHandle surface,
                            Array<rr::ReferencePixel>& outPixels)
{
    rr::ReferenceCaptureInfo info;
    Capture(inoutSession, capture, surface, outPixels, info);
    CHECK(info.InvalidContributions == 0);
    PaneMeasurement result;
    result.GlassBlockedLightSamples = info.GlassBlockedLightSamples;
    for (const rr::ReferencePixel& pixel : outPixels)
    {
        result.Direct += Widen(pixel.Direct.X) / static_cast<float64>(outPixels.GetSize());
        result.Radiance += Widen(pixel.Radiance.X) / static_cast<float64>(outPixels.GetSize());
    }
    return result;
}
/// Capture the current scene with both implementations, require parity and equal reports, and return the CPU result.
PaneMeasurement MeasurePanePair(MediumDevice& inoutDevice, const rr::ReferenceCaptureDescription& capture)
{
    Array<rr::ReferencePixel> cpu;
    const PaneMeasurement oracle = MeasurePane(inoutDevice.Cpu, capture, inoutDevice.Surface, cpu);
    if (inoutDevice.HasGpu == true)
    {
        Array<rr::ReferencePixel> gpu;
        const PaneMeasurement compute = MeasurePane(inoutDevice.Gpu, capture, inoutDevice.Surface, gpu);
        CHECK(compute.GlassBlockedLightSamples == oracle.GlassBlockedLightSamples);
        const Comparison comparison = Compare(cpu, gpu, capture.TargetSamples);
        CAPTURE(comparison.MaximumRadiance, comparison.MaximumDirect);
        CHECK(comparison.MaximumRadiance <= MEDIUM_PARITY_TOLERANCE);
        CHECK(comparison.MaximumDirect <= MEDIUM_PARITY_TOLERANCE);
    }
    return oracle;
}
struct PaneProbes final
{
    StaticArray<rr::ReferenceProbeRay, usize{PANE_IMAGE_EXTENT} * PANE_IMAGE_EXTENT> Rays{};
};
/// Every pixel repeats one probe ray towards the wall at `xWorld`; the pixels differ in their random streams.
rr::ReferenceCaptureDescription MakePaneCapture(float32 xWorld, PaneProbes& outProbes)
{
    for (rr::ReferenceProbeRay& ray : outProbes.Rays)
    {
        ray.OriginWorld = {xWorld, 0, PANE_PROBE_Z_WORLD};
        ray.DirectionWorld = {0, 0, 1};
    }
    rr::ReferenceCaptureDescription capture = MakeMediumCapture();
    capture.Width = PANE_IMAGE_EXTENT;
    capture.Height = PANE_IMAGE_EXTENT;
    capture.ProbeRays = {outProbes.Rays.GetData(), outProbes.Rays.GetSize()};
    capture.TargetSamples = PANE_SAMPLE_COUNT;
    capture.MaxDepth = 4;
    capture.Seed = 4085;
    return capture;
}
} // namespace

TEST_CASE("Delta lights cross clear panes with the analytic slab transmittance on CPU and GPU",
          "[renderer][gpu][reference-compute][dielectric][pane-shadow]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    // float32 Fresnel terms and light geometry; the Sun's disk averages the transmittance over 0.27 degrees.
    constexpr float64 RELATIVE_TOLERANCE = 1e-5;
    constexpr float64 DISK_RELATIVE_TOLERANCE = 2e-3;
    const QuadItem quads[]{MakePaneQuad(PANE_WALL_Z_WORLD, format::MaterialModel::Diffuse),
                           MakePaneQuad(PANE_FIRST_Z_WORLD, format::MaterialModel::ThinDielectric),
                           MakePaneQuad(PANE_SECOND_Z_WORLD, format::MaterialModel::ThinDielectric)};
    PaneProbes probes;
    rr::ReferenceCaptureDescription capture = MakePaneCapture(0, probes);
    capture.LightCount = 1;
    constexpr usize LIGHT_COUNT = 4;
    constexpr StaticArray<PaneLight, LIGHT_COUNT> LIGHTS{
        {PaneLight::Sun, PaneLight::SunDisk, PaneLight::Point, PaneLight::Spot}};
    constexpr StaticArray<float64, 2> ANGLES{{0, math::kPi / 3}};
    StaticArray<float64, LIGHT_COUNT * 2> unshadowed{};
    for (usize paneCount = 0; paneCount <= 2; ++paneCount)
    {
        BuildMediumScene(devices, quads, 1 + paneCount);
        for (usize lightIndex = 0; lightIndex < LIGHT_COUNT; ++lightIndex)
        {
            for (usize angleIndex = 0; angleIndex < ANGLES.GetSize(); ++angleIndex)
            {
                const rr::DirectLight light = MakePaneLight(LIGHTS[lightIndex], ANGLES[angleIndex]);
                capture.Lights = &light;
                const PaneMeasurement measured = MeasurePanePair(devices, capture);
                float64& inoutUnshadowed = unshadowed[lightIndex * 2 + angleIndex];
                if (paneCount == 0)
                {
                    inoutUnshadowed = measured.Direct;
                    CHECK(measured.Direct > 0);
                }
                float64 expected = inoutUnshadowed;
                for (usize pane = 0; pane < paneCount; ++pane)
                {
                    expected *= ComputePaneTransmittance(ANGLES[angleIndex]);
                }
                CAPTURE(paneCount, lightIndex, ANGLES[angleIndex], measured.Direct, expected);
                CHECK(math::Abs(measured.Direct - expected) <=
                      expected *
                          (LIGHTS[lightIndex] == PaneLight::SunDisk ? DISK_RELATIVE_TOLERANCE : RELATIVE_TOLERANCE));
                CHECK(measured.GlassBlockedLightSamples == 0);
            }
        }
    }
    // Issue #4085's wall: albedo / pi at unit illuminance.
    CHECK(math::Abs(unshadowed[0] - Widen(PANE_WALL_ALBEDO) / math::kPi) <= RELATIVE_TOLERANCE);
}

TEST_CASE("Blockers behind panes and mask cut-outs decide which delta light arrives on CPU and GPU",
          "[renderer][gpu][reference-compute][dielectric][pane-shadow]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    const QuadItem wall = MakePaneQuad(PANE_WALL_Z_WORLD, format::MaterialModel::Diffuse);
    const QuadItem pane = MakePaneQuad(PANE_FIRST_Z_WORLD, format::MaterialModel::ThinDielectric);
    const QuadItem blockerBehind = MakePaneQuad(PANE_BLOCKER_BEHIND_Z_WORLD, format::MaterialModel::Diffuse);
    const QuadItem blockerBefore = MakePaneQuad(PANE_BLOCKER_BEFORE_Z_WORLD, format::MaterialModel::Diffuse);
    const QuadItem solidNear = MakePaneQuad(PANE_FIRST_Z_WORLD, format::MaterialModel::Dielectric);
    const QuadItem solidFar = MakePaneQuad(PANE_SECOND_Z_WORLD, format::MaterialModel::Dielectric);
    // Texture columns cover x < 0 and x > 0: the left half is cut out.
    constexpr uint32 MASK_TEXELS = 2;
    constexpr usize MASK_TEXEL_BYTES = 4;
    constexpr uint8 OPAQUE_BYTE = 255;
    constexpr StaticArray<uint8, MASK_TEXELS * MASK_TEXEL_BYTES> MASK{
        {OPAQUE_BYTE, OPAQUE_BYTE, OPAQUE_BYTE, 0, OPAQUE_BYTE, OPAQUE_BYTE, OPAQUE_BYTE, OPAQUE_BYTE}};
    rhi::TextureDescription maskDescription{MASK_TEXELS, 1, rhi::RasterFormat::Rgba8Unorm};
    maskDescription.RetainCpuContent = true;
    rhi::TextureHandle mask;
    REQUIRE(
        rhi::CreateTexture(devices.Device, maskDescription, {{MASK.GetData(), MASK.GetSize()}, MASK.GetSize()}, mask) ==
        S::Ready);
    QuadItem maskedPane = pane;
    maskedPane.Texture = mask;
    maskedPane.Alpha = rr::MaterialAlpha::Masked;

    PaneProbes probes;
    PaneProbes cutOutProbes;
    rr::ReferenceCaptureDescription capture = MakePaneCapture(.5F, probes);
    const rr::ReferenceCaptureDescription cutOutCapture = MakePaneCapture(-.5F, cutOutProbes);
    capture.LightCount = 1;
    for (const PaneLight kind : {PaneLight::Sun, PaneLight::Point})
    {
        rr::DirectLight light = MakePaneLight(kind, 0);
        light.Position.X = .5F;
        capture.Lights = &light;
        CAPTURE(static_cast<uint32>(kind));

        BuildMediumScene(devices, &wall, 1);
        const float64 unshadowed = MeasurePanePair(devices, capture).Direct;
        const float64 transmitted = unshadowed * ComputePaneTransmittance(0);
        constexpr float64 RELATIVE_TOLERANCE = 1e-5;

        for (const QuadItem* blocker : {&blockerBehind, &blockerBefore})
        {
            const QuadItem quads[]{wall, pane, *blocker};
            BuildMediumScene(devices, quads, 3);
            const PaneMeasurement blocked = MeasurePanePair(devices, capture);
            CHECK(blocked.Radiance == 0);
            CHECK(blocked.GlassBlockedLightSamples == 0);
        }
        // Solid glass alone loses the light and says so; an opaque surface behind it leaves nothing to report.
        const QuadItem solidQuads[]{wall, solidNear, solidFar, blockerBehind};
        BuildMediumScene(devices, solidQuads, 3);
        const PaneMeasurement solid = MeasurePanePair(devices, capture);
        CHECK(solid.Radiance == 0);
        CHECK(solid.GlassBlockedLightSamples == PANE_PATH_SAMPLES);
        BuildMediumScene(devices, solidQuads, PANE_MAX_QUADS);
        CHECK(MeasurePanePair(devices, capture).GlassBlockedLightSamples == 0);

        const QuadItem maskedQuads[]{wall, maskedPane};
        BuildMediumScene(devices, maskedQuads, 2);
        CHECK(math::Abs(MeasurePanePair(devices, capture).Direct - transmitted) <= transmitted * RELATIVE_TOLERANCE);
        rr::ReferenceCaptureDescription cutOut = cutOutCapture;
        light.Position.X = -.5F;
        cutOut.Lights = &light;
        cutOut.LightCount = 1;
        CHECK(math::Abs(MeasurePanePair(devices, cutOut).Direct - unshadowed) <= unshadowed * RELATIVE_TOLERANCE);
    }

    // Emissive meshes and the environment keep their one path: the specular continuation, never the shadow ray.
    QuadItem emitter = MakePaneQuad(PANE_BLOCKER_BEHIND_Z_WORLD, format::MaterialModel::Diffuse);
    emitter.BaseColor = {};
    emitter.Emission = {1, 1, 1};
    const QuadItem emissiveQuads[]{wall, pane, emitter};
    // A black quad in the pane's place stops the same shadow rays, so Direct must not change by a bit.
    QuadItem blackPane = MakePaneQuad(PANE_FIRST_Z_WORLD, format::MaterialModel::Diffuse);
    blackPane.BaseColor = {};
    const QuadItem blackQuads[]{wall, blackPane, emitter};
    for (const usize quadCount : {usize{2}, usize{3}})
    {
        capture.LightCount = 0;
        capture.Lights = nullptr;
        capture.Environment = quadCount == 2 ? math::Vector3{1, 1, 1} : math::Vector3{};
        BuildMediumScene(devices, blackQuads, quadCount);
        const PaneMeasurement blocked = MeasurePanePair(devices, capture);
        BuildMediumScene(devices, emissiveQuads, quadCount);
        const PaneMeasurement measured = MeasurePanePair(devices, capture);
        CAPTURE(quadCount, measured.Direct, blocked.Direct, measured.Radiance);
        CHECK(measured.Direct == blocked.Direct);
        CHECK(measured.Radiance > blocked.Radiance);
        CHECK(measured.GlassBlockedLightSamples == 0);
    }
}

TEST_CASE("Delta light scattered in a medium crosses clear panes on CPU and GPU",
          "[renderer][gpu][reference-compute][dielectric][medium][pane-shadow]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false)
    {
        SKIP("No Metal adapter");
    }
    constexpr float32 MEDIUM_PANE_Z_WORLD = -.5F;
    constexpr float32 MEDIUM_PROBE_Z_WORLD = -.25F;
    constexpr float64 RELATIVE_TOLERANCE = 1e-5;
    Array<math::Vector3> corners;
    AppendScatteringSlab(corners);
    const rr::ReferenceMediumDescription medium = MakePolarizedSlab(corners, rr::ReferenceMediumPhase::Isotropic);
    const QuadItem quads[]{MakeOutOfTheWayQuad(),
                           MakePaneQuad(MEDIUM_PANE_Z_WORLD, format::MaterialModel::ThinDielectric)};
    const rr::DirectLight light = MakeScatteringLight({0, 0, 1});
    PaneProbes probes;
    rr::ReferenceCaptureDescription capture = MakePaneCapture(0, probes);
    for (rr::ReferenceProbeRay& ray : probes.Rays)
    {
        ray.OriginWorld.Z = MEDIUM_PROBE_Z_WORLD;
    }
    capture.MediumOrNull = &medium;
    capture.Lights = &light;
    capture.LightCount = 1;
    BuildMediumScene(devices, quads, 1);
    const float64 unshadowed = MeasurePanePair(devices, capture).Direct;
    CHECK(unshadowed > 0);
    BuildMediumScene(devices, quads, 2);
    const float64 transmitted = MeasurePanePair(devices, capture).Direct;
    const float64 expected = unshadowed * ComputePaneTransmittance(0);
    CAPTURE(unshadowed, transmitted, expected);
    CHECK(math::Abs(transmitted - expected) <= expected * RELATIVE_TOLERANCE);
}

TEST_CASE("The Slang original carries delta light through panes with the LUSL kernel's bytes",
          "[renderer][gpu][reference-compute][dielectric][pane-shadow]")
{
    namespace format = ludus::content::scene_format;
    rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    MediumDevice devices;
    if (StartMediumDevice(devices) == false || devices.HasGpu == false)
    {
        SKIP("[capability-unavailable:compute-storage] A compute adapter is required to compare both kernels");
    }
    Session slang;
    REQUIRE(Prepare(devices.Device,
                    rr::ReferenceTraversal::GpuCompute,
                    slang,
                    false,
                    TraceKernels::Geometric,
                    GetReferenceKernels(KernelSource::SlangOriginal, ReferenceDiagnostic::None)) == S::Ready);
    // The point light crosses the pane; the Sun meets solid glass at z = 0 beside it.
    QuadItem solid = MakePaneQuad(PANE_SECOND_Z_WORLD, format::MaterialModel::Dielectric);
    solid.CornersWorld[0].X = 1;
    solid.CornersWorld[1].X = 1;
    const QuadItem quads[]{MakePaneQuad(PANE_WALL_Z_WORLD, format::MaterialModel::Diffuse),
                           MakePaneQuad(PANE_FIRST_Z_WORLD, format::MaterialModel::ThinDielectric),
                           solid};
    StaticArray<rr::DirectLight, 2> lights{
        {MakePaneLight(PaneLight::Point, 0), MakePaneLight(PaneLight::Sun, math::kPi / 3)}};
    lights[1].SourceId = 2;
    PaneProbes probes;
    rr::ReferenceCaptureDescription capture = MakePaneCapture(0, probes);
    capture.Lights = lights.GetData();
    capture.LightCount = 2;
    StaticArray<Array<rr::ReferencePixel>, 2> pixels{};
    StaticArray<PaneMeasurement, 2> measured{};
    StaticArray<Session*, 2> sessions{{&devices.Gpu, &slang}};
    for (usize i = 0; i < sessions.GetSize(); ++i)
    {
        REQUIRE(sessions[i]->Renderer.Release(sessions[i]->Snapshot) == S::Ready);
        REQUIRE(BuildQuadSnapshot(sessions[i]->Renderer, sessions[i]->Program, quads, 3, sessions[i]->Snapshot) ==
                S::Ready);
        measured[i] = MeasurePane(*sessions[i], capture, devices.Surface, pixels[i]);
    }
    CHECK(CountDifferingPixels(pixels[0], pixels[1]) == 0);
    CHECK(measured[0].Direct > 0);
    CHECK(measured[0].GlassBlockedLightSamples > 0);
    CHECK(measured[0].GlassBlockedLightSamples == measured[1].GlassBlockedLightSamples);
}
