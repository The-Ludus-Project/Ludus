#include "../shaders/renderer_gpu_preview_layout.h"
#include "../src/internal/gpu_denoiser.h"
#include "../src/internal/ltc_table.h"
#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_capture_tiles.h"
#include "../src/internal/render_graph_ray.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "guided_fg_image_fixture.h"
#include "hair_card_coverage_fixture.h"

#include "ltc_lookup_cases.h"
#include "material_program_fixtures.h"
#include "one_more_vertex_oracle.h"
#include "recipe_ab_timing.h"
#include "reference_path_replay.h"
#include "render_graph_native_edge_table_check.h"
#include "renderer_composite.h"
#include "rg2_compute_mixed.h"
#include "rg2_compute_ray_tracing_template.h"
#include "rg2_compute_split.h"
#include "rg2_direct_lighting_reference.h"
#include "rg2_line_sampling_template.h"
#include "rg2_line_visibility_loop.h"
#include "rg2_ltc_table.h"
#include "rg2_ordered_ray.h"
#include "rg2_ordered_ray_per_program.h"
#include "rg2_polygonal_light_sampling_template.h"
#include "rg2_raytracing.h"
#include "rg2_restir_di.h"
#include "rg2_ris_projected_solid_angle_template.h"
#include "rg2_salesin_jarosz_lines_template.h"
#include "rg2_scene_color_input.h"
#include "rg2_scene_compute.h"
#include "rg2_scene_named_color_inputs.h"
#include "rg2_scene_ray.h"
#include "rg2_scene_work_items.h"
#include "rg2_shared_ray_computebvh.h"
#include "ris_projected_solid_angle_benchmark_variants.h"
#if defined(__APPLE__)
#    include "rg2_mixed_invocation.h"
#    include "rg2_native_ray.h"
#    include "rg2_native_visibility.h"
#endif
#include "../../../../tests/sdk_consumer/rg2/restir_di_proposal/rooms.h"
#include "rg2_shared_ray_default.h"
#include "rg2_simple_compute_ray_tracing_template.h"
#include "rg2_slice_sampling_luminaire_template.h"
#include "rg2_storage_ray.h"
#include "rg2_tiled_vbuffer_nee_template.h"
#include "rg2_veach_guibas_mis_template.h"
#include "rg2_visibility.h"
#include "rg2_visibility_buffer_template.h"
#include "rg2_visibility_ordinary.h"
#include "rg2_visibility_secondary_rays_template.h"
#include "rg2_visibility_sequence.h"
#include "shadow_occlusion_oracle.h"
#include "thin_emitter_scene.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/content/scene_source/scene_source.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/random_domains.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
namespace shaders = ludus::shaders;
namespace format = ludus::content::render_graph_format;
namespace testing = ludus::graphics::renderer::testing;
namespace threading = ludus::foundation::threading;
namespace
{
constexpr uint32 WIDTH = testing::rooms::ROOM_WIDTH;
constexpr uint32 HEIGHT = testing::rooms::ROOM_HEIGHT;
constexpr usize PIXEL_BYTES = static_cast<usize>(WIDTH) * HEIGHT * 4;
constexpr usize VERTEX_COUNT = 3;
constexpr usize INDEX_COUNT = 3;
constexpr usize TABLE_COUNT = 1;
/// First-use software shader work belongs to the cold ray sample, with headroom for sanitizer instrumentation.
constexpr uint64 FIRST_SAMPLE_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
/// Subsequent samples retain the ordinary frame completion bound.
constexpr uint64 FRAME_TIMEOUT_NANOSECONDS = 10 * time::NANOSECONDS_PER_SECOND;
/// Test-only completion polling must leave CPU time for software shader compilation.
constexpr time::Duration COMPLETION_POLL_INTERVAL = time::Milliseconds(1);
struct RhiGuard final
{
    LUDUS_INLINE RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
};
struct GraphGpuFixture final
{
    RhiGuard Session;
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraph Graph;
    StaticArray<math::Vector3, VERTEX_COUNT> Positions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    StaticArray<uint32, INDEX_COUNT> Indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, TABLE_COUNT> Meshes{};
    StaticArray<renderer::RenderGraphItem, TABLE_COUNT> Items{};
    StaticArray<renderer::ViewDescription, TABLE_COUNT> Cameras{};
    StaticArray<uint8, PIXEL_BYTES> Pixels{};
    /// @param resourceBytes Device-wide logical RHI resource budget; zero keeps rhi::StorageLimits' default.
    explicit GraphGpuFixture(bool shouldEnableGpuTiming = false,
                             bool shouldRequireNativeRays = true,
                             uint64 resourceBytes = 0)
    {
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
        if (resourceBytes != 0)
        {
            description.Storage.ResourceBytes = resourceBytes;
        }
        description.EnableGpuTiming = shouldEnableGpuTiming;
        description.Preferred.RayQueries = shouldRequireNativeRays;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface, &failure);
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            FAIL("Ray pipeline acceptance requires a GPU adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
        rhi::RayCapabilities capabilities;
        if (shouldRequireNativeRays == true &&
            rhi::GetRayCapabilities(Device, capabilities) == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; no software "
                 "traversal is selected");
        }
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Items[0].SourceId = 1;
        Items[0].Material.Color = {1, 0, 0, 1};
    }
};
/// Build-tree location of one runtime generation cooked by ludus_compile_render_graph(... RUNTIME_PACKAGE).
struct PackageLocation final
{
    std::string_view Directory; ///< Absolute output directory of the graph.
    std::string_view File;      ///< `<NAME>.lurgrt` inside Directory.
};
/// Read a cooked package file whole.
Array<uint8> ReadPackageBytes(const PackageLocation& location)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(location.Directory).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(location.File, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    return bytes;
}
core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const PackageLocation& location)
{
    const Array<uint8> bytes = ReadPackageBytes(location);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}
/// Compare one runtime stage description with the compiled header's, target by target.
void CheckSameStage(const rhi::RasterShaderDescription& runtime, const rhi::RasterShaderDescription& compiled)
{
    CHECK(runtime.Artifact.Stage == compiled.Artifact.Stage);
    REQUIRE(runtime.Artifact.Spirv.GetSize() == compiled.Artifact.Spirv.GetSize());
    for (usize word = 0; word < compiled.Artifact.Spirv.GetSize(); ++word)
    {
        REQUIRE(runtime.Artifact.Spirv[word] == compiled.Artifact.Spirv[word]);
    }
    CHECK(runtime.Artifact.SpirvEntry == compiled.Artifact.SpirvEntry);
    CHECK(runtime.Artifact.Msl == compiled.Artifact.Msl);
    CHECK(runtime.Artifact.MslEntry == compiled.Artifact.MslEntry);
    CHECK(runtime.Artifact.Wgsl == compiled.Artifact.Wgsl);
    CHECK(runtime.Artifact.WgslEntry == compiled.Artifact.WgslEntry);
    CHECK(runtime.Artifact.GlslEs == compiled.Artifact.GlslEs);
    CHECK(runtime.Artifact.GlslEsEntry == compiled.Artifact.GlslEsEntry);
    REQUIRE(runtime.Inputs.GetSize() == compiled.Inputs.GetSize());
    for (usize input = 0; input < compiled.Inputs.GetSize(); ++input)
    {
        CHECK(runtime.Inputs[input].Location == compiled.Inputs[input].Location);
        CHECK(runtime.Inputs[input].Format == compiled.Inputs[input].Format);
    }
    REQUIRE(runtime.Bindings.GetSize() == compiled.Bindings.GetSize());
    for (usize binding = 0; binding < compiled.Bindings.GetSize(); ++binding)
    {
        CHECK(runtime.Bindings[binding].Binding == compiled.Bindings[binding].Binding);
        CHECK(runtime.Bindings[binding].Kind == compiled.Bindings[binding].Kind);
        CHECK(runtime.Bindings[binding].Visibility == compiled.Bindings[binding].Visibility);
        CHECK(runtime.Bindings[binding].MinSize == compiled.Bindings[binding].MinSize);
    }
    for (usize slot = 0; slot < format::UNIFORM_SLOT_COUNT; ++slot)
    {
        CHECK(runtime.UniformBlocks[slot] == compiled.UniformBlocks[slot]);
    }
}
constexpr usize GetPixel(usize column, usize row) noexcept
{
    return (row * WIDTH + column) * 4;
}
void ReadGraphFrame(GraphGpuFixture& inoutFixture, uint32 exportResource = 0)
{
    rhi::SubmissionToken completion;
    REQUIRE(inoutFixture.Graph.Render(inoutFixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus result = rhi::GetStatus(inoutFixture.Device, completion);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
    {
        result = rhi::GetStatus(inoutFixture.Device, completion);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(inoutFixture.Graph.GetExport(exportResource, texture, aspect) == rhi::RasterStatus::Ready);
    rhi::ReadbackTicket ticket;
    result = rhi::RequestTextureReadback(inoutFixture.Device,
                                         texture,
                                         {0, 0, 0, WIDTH, HEIGHT},
                                         static_cast<usize>(WIDTH) * 4,
                                         ticket);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
    {
        result = rhi::GetStatus(inoutFixture.Device, ticket);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    REQUIRE(
        rhi::CopyReadback(inoutFixture.Device, ticket, inoutFixture.Pixels.GetData(), inoutFixture.Pixels.GetSize()) ==
        rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(inoutFixture.Device, ticket) == rhi::RasterStatus::Ready);
}
} // namespace

TEST_CASE("Authored ray graph shades World triangles and preserves the drawable scene on rejection",
          "[render-graph][gpu][ray-pipeline]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_raytracing::MakePrograms(shaders::renderer_composite::Vertex(),
                                               shaders::renderer_composite::Fragment());
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_RAYTRACING_DIRECTORY, "rg2_raytracing.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(package->GetPlan().Passes[0].Program == format::Technique::RayTracing);
    CheckSameStage(decoded.RayCompute, programs.RayCompute);
    CheckSameStage(decoded.RayImageVertex, programs.RayImageVertex);
    CheckSameStage(decoded.RayImageFragment, programs.RayImageFragment);
    renderer::RenderGraphPlan plan = package->GetPlan();
    format::Pass operation = plan.Passes[0];
    SECTION("clamped linear output") {}
    SECTION("explicit ToneMap")
    {
        operation.ToneMappingExposure = 1;
    }
    const uint8 expected = operation.ToneMappingExposure == 0 ? 255 : 188;
    plan.Passes = {&operation, 1};
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    // Ray passes rebuild positions from conventional depth, so a reverse-Z camera is converted for this graph.
    CHECK(fixture.Graph.CanUseReverseDepth() == false);
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture](uint64 revision, bool hasItems = true) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result =
            fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                 {fixture.Items.GetData(), hasItems == true ? fixture.Items.GetSize() : 0},
                                 {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                 revision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        return result;
    };
    const auto read = [&fixture]() { ReadGraphFrame(fixture); };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Covered == 1);
    read();
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] == expected);
    CHECK(fixture.Pixels[center + 2] == 0);
    CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == expected);
    fixture.Items[0].MeshToWorld.Translation.X = 2;
    REQUIRE(update(2) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == expected);
    fixture.Cameras[0].WorldToClip.Columns[3].X = -2;
    REQUIRE(update(3) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == expected);
    fixture.Items[0].Material.Color = {0, 1, 0, 1};
    REQUIRE(update(4) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == expected);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Transparent;
    CHECK(update(5) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 4);
    read();
    CHECK(fixture.Pixels[center + 1] == expected);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 4);
    REQUIRE(fixture.Graph.PrepareEncoding() == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
    REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
    const uint64 beginning = time::NowTicks();
    while (rhi::GetStatus(fixture.Device, completion) == rhi::RasterStatus::Pending &&
           time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
    {
    }
    REQUIRE(update(6, false) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == expected);
}

namespace
{
/// Frames RenderRayFrames reads: the red triangle, the triangle moved off center, and back in green.
constexpr usize COMPARED_RAY_FRAMES = 3;
/// How far the second frame moves the triangle; the center pixel then sees the miss color.
constexpr float32 COMPARED_RAY_TRANSLATION = 0.75F;

renderer::RenderGraphRayFailures ReadRayFailures(renderer::RenderGraph& inoutGraph, uint32 pass);

/// Render COMPARED_RAY_FRAMES frames of the first ray test's scene with one cooked package and
/// append their readbacks to outPixels. Each call owns its device and graph, so packages never
/// share prepared state.
void RenderRayFrames(const PackageLocation& location,
                     Array<uint8>& outPixels,
                     renderer::RenderGraphRayFailures* failuresOrNull = nullptr)
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan plan = package->GetPlan();
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    for (usize frame = 0; frame < COMPARED_RAY_FRAMES; ++frame)
    {
        if (frame == 1)
        {
            fixture.Items[0].MeshToWorld.Translation.X = COMPARED_RAY_TRANSLATION;
        }
        if (frame == 2)
        {
            fixture.Items[0].MeshToWorld.Translation.X = 0;
            fixture.Items[0].Material.Color = {0, 1, 0, 1};
        }
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                        {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        frame + 1,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
        ReadGraphFrame(fixture);
        for (const uint8 value : fixture.Pixels)
        {
            REQUIRE(outPixels.TryAdd(value) == true);
        }
    }
    if (failuresOrNull != nullptr)
    {
        *failuresOrNull = ReadRayFailures(fixture.Graph, 0);
    }
}
} // namespace

TEST_CASE("LUSL ray callbacks render the same pixels as their Slang originals", "[render-graph][gpu][ray-pipeline]")
{
    // rg2_raytracing_lusl is rg2_raytracing with its generation, miss and closest-hit callbacks
    // ported to LUSL (docs/architecture/shading-language.md#testing, differential evidence).
    Array<uint8> slang;
    Array<uint8> lusl;
    RenderRayFrames({LUDUS_RG3_RAYTRACING_DIRECTORY, "rg2_raytracing.lurgrt"}, slang);
    RenderRayFrames({LUDUS_RG3_RAYTRACING_LUSL_DIRECTORY, "rg2_raytracing_lusl.lurgrt"}, lusl);
    REQUIRE(slang.GetSize() == COMPARED_RAY_FRAMES * PIXEL_BYTES);
    REQUIRE(lusl.GetSize() == slang.GetSize());
    usize differing = 0;
    for (usize i = 0; i < slang.GetSize(); ++i)
    {
        differing += slang[i] != lusl[i] ? 1 : 0;
    }
    CHECK(differing == 0);
    // The frames show the hit color, the miss color and the recolored hit, so equality is not vacuous.
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(lusl[center] == 255);
    CHECK(lusl[PIXEL_BYTES + center + 2] == 255);
    CHECK(lusl[2 * PIXEL_BYTES + center + 1] == 255);
}

TEST_CASE("A LUSL material permutation renders the same pixels as its Slang-interface version",
          "[render-graph][gpu][ray-pipeline]")
{
    // The closest-hit callbacks shade Plastic, CarPaint and Velvet bands of each triangle: LUSL
    // with concepts, overload ordering and if constexpr, Slang with interfaces and generics
    // (docs/architecture/shading-language.md#delivery-plan, L2 acceptance).
    Array<uint8> slang;
    Array<uint8> lusl;
    RenderRayFrames({LUDUS_RG3_MATERIAL_PERMUTATION_DIRECTORY, "rg2_material_permutation.lurgrt"}, slang);
    RenderRayFrames({LUDUS_RG3_MATERIAL_PERMUTATION_LUSL_DIRECTORY, "rg2_material_permutation_lusl.lurgrt"}, lusl);
    REQUIRE(slang.GetSize() == COMPARED_RAY_FRAMES * PIXEL_BYTES);
    REQUIRE(lusl.GetSize() == slang.GetSize());
    usize differing = 0;
    for (usize i = 0; i < slang.GetSize(); ++i)
    {
        differing += slang[i] != lusl[i] ? 1 : 0;
    }
    CHECK(differing == 0);
    // Equality is not vacuous: the first frame shades the red triangle with every material, and
    // the channels tell them apart. Plastic is fogged toward blue (B > G > 0); CarPaint and Velvet
    // leave G == B, CarPaint with red well above green, Velvet with red near green (near-normal
    // view); the miss color is pure blue.
    constexpr int32 LAYERED_RED_MARGIN = 64;
    usize plastic = 0;
    usize paint = 0;
    usize velvet = 0;
    usize miss = 0;
    for (usize i = 0; i < PIXEL_BYTES; i += 4)
    {
        const int32 red = lusl[i];
        const int32 green = lusl[i + 1];
        const int32 blue = lusl[i + 2];
        if (red == 0 && green == 0 && blue == 255)
        {
            ++miss;
        }
        else if (blue > green && green > 0)
        {
            ++plastic;
        }
        else if (blue == green && green > 0)
        {
            ++(red - green > LAYERED_RED_MARGIN ? paint : velvet);
        }
    }
    CHECK(plastic > 0);
    CHECK(paint > 0);
    CHECK(velvet > 0);
    CHECK(miss > 0);
}

TEST_CASE("LUSL's defined behavior holds on the GPU", "[render-graph][gpu][ray-pipeline]")
{
    // The miss callback of rg2_lusl_semantics colors each channel by one rule: red for signed
    // wrapping of +, -, *, negation and ++, green for the zero rule, blue for masked shift counts.
    // On Metal the wrapping goes through unsigned arithmetic (docs/architecture/shading-language.md).
    Array<uint8> pixels;
    RenderRayFrames({LUDUS_RG3_LUSL_SEMANTICS_DIRECTORY, "rg2_lusl_semantics.lurgrt"}, pixels);
    const usize corner = GetPixel(0, 0);
    CHECK(pixels[corner] == 255);
    CHECK(pixels[corner + 1] == 255);
    CHECK(pixels[corner + 2] == 255);
}

#if defined(LUDUS_RG3_LUSL_BOUNDS_DIRECTORY)
TEST_CASE("Development LUSL ray bounds failures name the authored line", "[render-graph][gpu][ray-pipeline]")
{
    Array<uint8> pixels;
    renderer::RenderGraphRayFailures failures;
    RenderRayFrames({LUDUS_RG3_LUSL_BOUNDS_DIRECTORY, "rg2_lusl_bounds.lurgrt"}, pixels, &failures);
    constexpr uint32 BOUNDS_REASON = static_cast<uint32>(renderer::RenderGraphFailureReason::LuslBounds);
    constexpr uint32 EXPECTED_LINE = 12;
    CHECK(failures.TotalPixels > 0);
    CHECK(failures.Pixels[BOUNDS_REASON] == failures.TotalPixels);
    CHECK(failures.LuslBoundsLine == EXPECTED_LINE);
}
#endif

TEST_CASE("Shared alpha masks agree between CPU queries and GPU graph traversal", "[render-graph][gpu][scene-mask]")
{
    bool shouldUseNativeQueries = false;
    SECTION("compute BVH") {}
    SECTION("native queries")
    {
        shouldUseNativeQueries = true;
    }
    GraphGpuFixture fixture(false, shouldUseNativeQueries);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        shouldUseNativeQueries == true
            ? PackageLocation{LUDUS_RG3_SCENE_RAY_DIRECTORY, "rg2_scene_ray.lurgrt"}
            : PackageLocation{LUDUS_RG3_SHARED_RAY_COMPUTEBVH_DIRECTORY, "rg2_shared_ray_computebvh.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto settle = [&fixture](rhi::RasterStatus status) {
        const uint64 start = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < 10 * time::NANOSECONDS_PER_SECOND)
        {
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(settle(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs)) == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    constexpr usize TEXEL_BYTES = 4;
    constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
    StaticArray<uint8, TEXEL_BYTES> texel{{255, 255, 255, 0}};
    StaticArray<math::Vector4, VERTEX_COUNT> colors{{{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}};
    fixture.Meshes[0].Geometry.Colors = {colors.GetData(), colors.GetSize()};
    const uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 0, 0};
    material.IsAlphaMasked = true;
    material.AlphaCutoff = .5F;
    material.ColorTexture = {texel.GetData(), texel.GetSize(), texel.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Srgb};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Environment = {0, 0, 1};
    uint64 revision = 0;
    for (const uint8 alpha : {uint8{0}, uint8{64}, uint8{128}, uint8{255}})
    {
        for (const float32 vertexAlpha : {1.0F, .25F})
        {
            texel[3] = alpha;
            for (math::Vector4& color : colors)
            {
                color.W = vertexAlpha;
            }
            const bool hasCoverage = static_cast<float32>(alpha) / 255 * vertexAlpha >= material.AlphaCutoff;
            renderer::RenderGraphSceneDescription scene;
            scene.Meshes = {fixture.Meshes.GetData(), fixture.Meshes.GetSize()};
            scene.Items = {fixture.Items.GetData(), fixture.Items.GetSize()};
            scene.Inputs = inputs;
            scene.HasMaterialInterface = true;
            renderer::ReferenceCaptureDescription camera;
            camera.OrthographicCamera = true;
            core::UniquePtr<renderer::internal::ReferenceJob> oracle;
            REQUIRE(renderer::internal::BuildMaterialGraphRayScene(scene, camera, CPU_SCENE_BYTES, oracle) ==
                    rhi::RasterStatus::Ready);
            rhi::RayInput ray;
            ray.Origin[2] = 1;
            ray.MaxDistance = 1;
            for (const uint32 visibility : {uint32{0}, uint32{1}})
            {
                ray.VisibilityOnly = visibility;
                rhi::RayResult hit;
                REQUIRE(renderer::internal::TraceReferenceOracle(oracle->Scene, ray, hit) == rhi::RasterStatus::Ready);
                CHECK((hit.Hit != 0) == hasCoverage);
            }
            renderer::RenderGraphReport report;
            REQUIRE(settle(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                ++revision,
                                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                report,
                                                &inputs)) == rhi::RasterStatus::Ready);
            ReadGraphFrame(fixture);
            const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
            CAPTURE(alpha, vertexAlpha, shouldUseNativeQueries);
            CHECK(fixture.Pixels[center] == (hasCoverage == true ? 188 : 0));
            CHECK(fixture.Pixels[center + 1] == 0);
            CHECK(fixture.Pixels[center + 2] == (hasCoverage == true ? 0 : 188));
        }
    }
}

TEST_CASE("Textured graph ray scenes upload their frozen texels without a second CPU copy",
          "[render-graph][gpu][ray][capacity][texels]")
{
    // The frozen scene holds its material texels in the packed GPU layout and uploads them in place. A CPU ceiling
    // with room for the frozen scene but not for a second copy of its texture admits the scene. Packing used to copy
    // every texel beside the frozen scene, which refused the full Intel Sponza World on its CPU scratch.
    bool shouldUseNativeQueries = false;
    SECTION("compute BVH") {}
    SECTION("native queries")
    {
        shouldUseNativeQueries = true;
    }
    GraphGpuFixture fixture(false, shouldUseNativeQueries);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        shouldUseNativeQueries == true
            ? PackageLocation{LUDUS_RG3_SCENE_RAY_DIRECTORY, "rg2_scene_ray.lurgrt"}
            : PackageLocation{LUDUS_RG3_SHARED_RAY_COMPUTEBVH_DIRECTORY, "rg2_shared_ray_computebvh.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    // Large beside the scene words, which include about 2 MiB of World atmosphere tables.
    constexpr uint32 TEXTURE_SIZE = 2048;
    constexpr usize CHANNELS = 4;
    constexpr usize TEXTURE_BYTES = usize{TEXTURE_SIZE} * TEXTURE_SIZE * CHANNELS;
    constexpr uint8 FULL = 255;
    Array<uint8> texels;
    REQUIRE(texels.TryResize(TEXTURE_BYTES) == true);
    for (usize texel = 0; texel < TEXTURE_BYTES; texel += CHANNELS)
    {
        texels[texel] = 0;
        texels[texel + 1] = FULL;
        texels[texel + 2] = 0;
        texels[texel + 3] = FULL;
    }
    const uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    material.ColorTexture = {texels.GetData(),
                             TEXTURE_BYTES,
                             TEXTURE_SIZE * CHANNELS,
                             TEXTURE_SIZE,
                             TEXTURE_SIZE,
                             rhi::RasterFormat::Rgba8Srgb};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Environment = {0, 0, 1};
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    const auto initialize = [&](renderer::RenderGraph& inoutGraph, usize cpuBytes) {
        renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(cpuBytes);
        rhi::RasterStatus status = inoutGraph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
        renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(0);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FRAME_TIMEOUT_NANOSECONDS)
        {
            status = inoutGraph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    const auto update = [&](renderer::RenderGraph& inoutGraph) {
        report = {};
        rhi::RasterStatus status = inoutGraph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                                     {fixture.Items.GetData(), fixture.Items.GetSize()},
                                                     {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                     1,
                                                     renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                     report,
                                                     &inputs);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = inoutGraph.Poll();
        }
        return status;
    };
    // A ceiling below the texture alone refuses the freeze, which reports the frozen scene's peak bytes.
    constexpr usize TINY_RAY_CPU_BYTES = usize{1024} * 1024;
    usize frozenBytes = 0;
    {
        renderer::RenderGraph measuring;
        initialize(measuring, TINY_RAY_CPU_BYTES);
        REQUIRE(update(measuring) == rhi::RasterStatus::CapacityExceeded);
        const renderer::SceneShaderDiagnostics& diagnostics = report.SceneDiagnostics;
        REQUIRE(diagnostics.ExceededBudget == renderer::SceneMemoryBudget::CpuScene);
        CHECK(diagnostics.RequiredBytes > TEXTURE_BYTES);
        frozenBytes = static_cast<usize>(diagnostics.RequiredBytes + (TINY_RAY_CPU_BYTES - diagnostics.AvailableBytes));
    }
    // Room for packing, fingerprint and accumulation scratch, but not for the texture a second time.
    initialize(fixture.Graph, frozenBytes + TEXTURE_BYTES / 2);
    const rhi::RasterStatus status = update(fixture.Graph);
    INFO("ceiling " << frozenBytes + TEXTURE_BYTES / 2 << ", budget "
                    << static_cast<uint32>(report.SceneDiagnostics.ExceededBudget) << " required "
                    << report.SceneDiagnostics.RequiredBytes << " available "
                    << report.SceneDiagnostics.AvailableBytes);
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.GetReport().IsReady == true);
    // The in-place texels are the ones the kernels sample: the green texture tints the white surface.
    constexpr uint8 SHADED = 188;
    ReadGraphFrame(fixture);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CAPTURE(shouldUseNativeQueries);
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == SHADED);
    CHECK(fixture.Pixels[center + 2] == 0);
}

TEST_CASE("Hair card masks agree in GPU closest and visibility queries", "[render-graph][gpu][scene-mask][hair-card]")
{
    using namespace ludus::graphics::renderer::testing;
    PackageLocation location{LUDUS_HAIR_CARD_RAY_DEFAULT_DIRECTORY, "rg2_hair_card_ray_default.lurgrt"};
    bool shouldUseNativeQueries = false;
    SECTION("triangle loop") {}
    SECTION("compute BVH")
    {
        location = {LUDUS_HAIR_CARD_RAY_COMPUTEBVH_DIRECTORY, "rg2_hair_card_ray_computebvh.lurgrt"};
    }
    SECTION("native queries")
    {
        location = {LUDUS_HAIR_CARD_RAY_NATIVE_DIRECTORY, "rg2_hair_card_ray_native.lurgrt"};
        shouldUseNativeQueries = true;
    }
    GraphGpuFixture fixture(false, shouldUseNativeQueries);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto waitReady = [&fixture](rhi::RasterStatus status) {
        time::Deadline deadline;
        REQUIRE(deadline.Arm(time::Now(), time::Seconds(LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS)) ==
                time::TimeStatus::Ok);
        while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
        {
            threading::SleepFor(time::Milliseconds(1));
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    waitReady(fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs));
    fixture.Cameras[0].OrthographicCamera = true;
    const uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderMaterial material;
    HairCardCoverageFixture coverage;
    coverage.SetMask(material);
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    uint64 revision = 0;
    const auto measureQueries = [&](uint8 alpha, float32 cutoff, bool hasExpectedCoverage) {
        coverage.Texture[HairCardCoverageFixture::TEXEL_BYTES - 1] = alpha;
        material.AlphaCutoff = cutoff;
        ++revision;
        renderer::RenderGraphReport report;
        waitReady(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                       {fixture.Items.GetData(), fixture.Items.GetSize()},
                                       {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                       revision,
                                       renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                       report,
                                       &inputs,
                                       revision));
        ReadGraphFrame(fixture);
        const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
        const bool hasClosestHit = fixture.Pixels[center] != 0;
        const bool hasShadowHit = fixture.Pixels[center + 1] != 0;
        CAPTURE(alpha, cutoff);
        CHECK(fixture.Pixels[center + 2] == 0);
        CHECK(hasClosestHit == hasShadowHit);
        CHECK(hasClosestHit == hasExpectedCoverage);
        return hasClosestHit;
    };
    CHECK(measureQueries(0, HAIR_MASK_CUTOFF, false) == false);
    CHECK(measureQueries(HAIR_MASK_SOLID_ALPHA, HAIR_MASK_CUTOFF, true) == true);
    const bool hasMatchedHit = measureQueries(HAIR_MASK_MID_ALPHA, HAIR_MASK_CUTOFF, true);
    const bool hasMismatchedHit = measureQueries(HAIR_MASK_MID_ALPHA, HAIR_MASK_MISMATCHED_CUTOFF, false);
    CHECK(hasMatchedHit != hasMismatchedHit);
}

TEST_CASE("Scene callbacks preserve material and scene generation through native GPU rendering",
          "[render-graph][gpu][scene-shader]")
{
    format::RayTraversal traversal = format::RayTraversal::NativeQuery;
    bool shouldUseNativeStages = false;
    SECTION("native traversal") {}
#if defined(__APPLE__)
    SECTION("native ray stage function tables")
    {
        shouldUseNativeStages = true;
    }
#endif
    SECTION("triangle-loop traversal without requested ray features")
    {
        traversal = format::RayTraversal::TriangleLoop;
    }
    SECTION("compute BVH traversal without requested ray features")
    {
        traversal = format::RayTraversal::ComputeBvh;
    }
    const bool shouldUseSoftwareTraversal = traversal != format::RayTraversal::NativeQuery;
    GraphGpuFixture fixture(false, shouldUseSoftwareTraversal == false);
    const renderer::RenderGraphPrograms programs =
#if defined(__APPLE__)
        shouldUseNativeStages == true ? packages::rg2_native_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                               shaders::renderer_composite::Fragment())
        :
#endif
        traversal == format::RayTraversal::ComputeBvh
            ? packages::rg2_shared_ray_computebvh::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                shaders::renderer_composite::Fragment())
        : traversal == format::RayTraversal::TriangleLoop
            ? packages::rg2_shared_ray_default::MakePrograms(shaders::renderer_composite::Vertex(),
                                                             shaders::renderer_composite::Fragment())
            : packages::rg2_scene_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                    shaders::renderer_composite::Fragment());
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
#if defined(__APPLE__)
        shouldUseNativeStages == true ? PackageLocation{LUDUS_RG3_NATIVE_RAY_DIRECTORY, "rg2_native_ray.lurgrt"} :
#endif
        traversal == format::RayTraversal::ComputeBvh
            ? PackageLocation{LUDUS_RG3_SHARED_RAY_COMPUTEBVH_DIRECTORY, "rg2_shared_ray_computebvh.lurgrt"}
        : traversal == format::RayTraversal::TriangleLoop
            ? PackageLocation{LUDUS_RG3_SHARED_RAY_DEFAULT_DIRECTORY, "rg2_shared_ray_default.lurgrt"}
            : PackageLocation{LUDUS_RG3_SCENE_RAY_DIRECTORY, "rg2_scene_ray.lurgrt"});
    CHECK((shouldUseNativeStages == true || package->GetPlan().Passes[0].Traversal == traversal));
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    CHECK(renderer::RequiresHardwareRayTracing(package->GetPlan()) == (shouldUseSoftwareTraversal == false));
    for (const rhi::RasterBinding& binding : decoded.RayCompute.Bindings)
    {
        if (shouldUseSoftwareTraversal == true)
        {
            CHECK(binding.Kind != rhi::RasterBindingKind::RayScene);
        }
    }
    CHECK(programs.HasSceneShaderInterface == true);
    CHECK(decoded.HasSceneShaderInterface == true);
    REQUIRE(package->GetPlan().Passes[0].Program == format::Technique::RayTracing);
    CheckSameStage(decoded.RayCompute, programs.RayCompute);
    CheckSameStage(decoded.RayImageVertex, programs.RayImageVertex);
    CheckSameStage(decoded.RayImageFragment, programs.RayImageFragment);
    CHECK(decoded.NativeRayStages.Artifact.HasNativeRayStages == shouldUseNativeStages);
    if (shouldUseNativeStages == true)
    {
        CheckSameStage(decoded.NativeRayStages, programs.NativeRayStages);
        for (const usize axis : {usize{0}, usize{1}, usize{2}})
        {
            CHECK(decoded.NativeRayStages.WorkgroupSize[axis] == programs.NativeRayStages.WorkgroupSize[axis]);
            CHECK(decoded.NativeRayStages.WorkgroupSize[axis] > 0);
        }
        CHECK(package->GetPlan().Passes[0].Traversal == format::RayTraversal::HardwarePipeline);
    }
    uint32 selection = format::SCENE_DATA_ALL;
    SECTION("full Scene") {}
    SECTION("Geometry only")
    {
        selection = format::SCENE_DATA_GEOMETRY;
    }
    SECTION("Geometry and Materials")
    {
        selection = format::SCENE_DATA_GEOMETRY | format::SCENE_DATA_MATERIALS;
    }
    SECTION("Geometry and Lights")
    {
        selection = format::SCENE_DATA_GEOMETRY | format::SCENE_DATA_LIGHTS;
    }
    format::Pass operation = package->GetPlan().Passes[0];
    operation.SceneData = selection;
    renderer::RenderGraphPlan plan = package->GetPlan();
    plan.Passes = {&operation, 1};
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    StaticArray<renderer::SceneShaderMaterial, 2> materials{};
    renderer::SceneShaderMaterial& material = materials[0];
    materials[1].Emission = {2, 1, 0};
    materials[1].IsEmissionTwoSided = true;
    StaticArray<renderer::RenderGraphMesh, 2> meshes{};
    StaticArray<renderer::RenderGraphItem, 2> items{};
    uint32 emitterBinding = 1;
    meshes[1] = fixture.Meshes[0];
    meshes[1].MaterialBindings = {&emitterBinding, 1};
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    items[1].MeshToWorld.Translation.X = 5;
    StaticArray<renderer::DirectLight, 3> lights{};
    lights[0].SourceId = 1;
    lights[0].Kind = renderer::LightKind::Point;
    lights[0].Position = {0, 0, 1};
    lights[1].SourceId = 2;
    lights[1].Kind = renderer::LightKind::Directional;
    lights[2].SourceId = 3;
    lights[2].Kind = renderer::LightKind::Spot;
    lights[2].Position = {0, 0, 1};
    uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    inputs.Environment = {0, 0, 1};
    const auto update = [&fixture, &inputs, &material, &meshes, &items](uint64 revision,
                                                                        bool hasItems = true,
                                                                        bool shouldUseDiagnosticColor = false) {
        renderer::RenderGraphReport report;
        meshes[0] = fixture.Meshes[0];
        items[0] = fixture.Items[0];
        material.BaseColor = {fixture.Items[0].Material.Color.X,
                              fixture.Items[0].Material.Color.Y,
                              fixture.Items[0].Material.Color.Z};
        rhi::RasterStatus result = fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                        {items.GetData(), hasItems == true ? items.GetSize() : 0},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        shouldUseDiagnosticColor == true
                                                            ? renderer::RenderGraphCoveragePolicy::DiagnosticColor
                                                            : renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        return result;
    };
    const auto read = [&fixture]() { ReadGraphFrame(fixture); };
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Covered == 2);
    read();
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    if (selection != format::SCENE_DATA_ALL)
    {
        CHECK(fixture.Pixels[center] == ((selection & format::SCENE_DATA_MATERIALS) != 0 ? 188 : 0));
        CHECK(fixture.Pixels[center + 1] == 0);
        CHECK(fixture.Pixels[center + 2] == 0);
        CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == ((selection & format::SCENE_DATA_LIGHTS) != 0 ? 188 : 0));
        return;
    }
    CHECK(fixture.Pixels[center] == 188);
    CHECK(fixture.Pixels[center + 2] == 0);
    CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == 188);
    fixture.Items[0].MeshToWorld.Translation.X = 2;
    REQUIRE(update(2) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == 188);
    fixture.Cameras[0].WorldToClip.Columns[3].X = -2;
    REQUIRE(update(3) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 188);
    fixture.Items[0].Material.Color = {0, 1, 0, 1};
    REQUIRE(update(4) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 188);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Transparent;
    CHECK(update(5) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 4);
    read();
    CHECK(fixture.Pixels[center + 1] == 188);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 4);
    REQUIRE(fixture.Graph.PrepareEncoding() == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
    REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
    const uint64 beginning = time::NowTicks();
    while (rhi::GetStatus(fixture.Device, completion) == rhi::RasterStatus::Pending &&
           time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
    {
    }
    REQUIRE(update(6, false) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == 188);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Opaque;
    binding = renderer::DEFAULT_SCENE_MATERIAL;
    REQUIRE(update(7) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Graph.GetReport().SceneDiagnostics.DefaultBindings == 1);
    CHECK(fixture.Pixels[center] == 156);
    CHECK(fixture.Pixels[center + 1] == 156);
    binding = 37;
    CHECK(update(8) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 7);
    REQUIRE(update(9, true, true) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().SceneDiagnostics.ErrorBindings == 1);
    read();
    CHECK(fixture.Pixels[center] == 188);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 188);
}

#if defined(__APPLE__)
TEST_CASE("Native Metal intersection callbacks read bound scene data and reject opaque candidates",
          "[render-graph][gpu][native-ray]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_NATIVE_RAY_DIRECTORY, "rg2_native_ray.lurgrt"});
    renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    // Replace only the intersection callback's final predicate. Reading the first
    // packed World position proves its private buffer binding reaches the callback;
    // rejecting an opaque triangle proves the intersector invokes the function table.
    std::string source(programs.NativeRayStages.Artifact.Msl);
    const usize predicate = source.rfind("return LudusNativeAcceptTriangle_");
    REQUIRE(predicate != std::string::npos);
    const usize end = source.find(';', predicate);
    REQUIRE(end != std::string::npos);
    source.replace(predicate, end - predicate + 1, "return as_type<float>(sceneWords_1[0].x) != -0.5f;");
    programs.NativeRayStages.Artifact.Msl = source;
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs);
    const uint64 beginning = time::NowTicks();
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::SceneShaderInputs inputs;
    inputs.Environment = {0, 0, 1};
    renderer::RenderGraphReport report;
    status = fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                  {fixture.Items.GetData(), fixture.Items.GetSize()},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  1,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    ReadGraphFrame(fixture);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] == 0);
    constexpr uint8 EXPECTED_BLUE = 188;
    CHECK(fixture.Pixels[center + 2] == EXPECTED_BLUE);
}
#endif

TEST_CASE("Legacy software ray packages require recooking", "[render-graph][ray-pipeline][activation]")
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(LUDUS_RG3_RAYTRACING_DIRECTORY).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead("rg2_raytracing.lurgrt", file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    constexpr usize WORD_BYTES = sizeof(uint32);
    const auto readWord = [&bytes](usize offset) {
        REQUIRE(offset <= bytes.GetSize());
        REQUIRE(bytes.GetSize() - offset >= WORD_BYTES);
        uint32 value = 0;
        REQUIRE(TryReadLittleEndian({bytes.GetData() + offset, WORD_BYTES}, value) == true);
        return value;
    };
    const auto padWord = [](uint32 byteCount) { return ((byteCount + WORD_BYTES - 1) / WORD_BYTES) * WORD_BYTES; };
    constexpr usize RESOURCE_COUNT_OFFSET = 2 * WORD_BYTES;
    constexpr usize PASS_COUNT_OFFSET = 3 * WORD_BYTES;
    constexpr usize CAMERA_COUNT_OFFSET = 4 * WORD_BYTES;
    constexpr usize UNIFORM_BINDING_COUNT_OFFSET = 6 * WORD_BYTES;
    constexpr usize UNIFORM_BLOCK_COUNT_OFFSET = 7 * WORD_BYTES;
    constexpr usize UNIFORM_FIELD_COUNT_OFFSET = 8 * WORD_BYTES;
    constexpr usize STAGE_COUNT_OFFSET = 9 * WORD_BYTES;
    const uint32 sourceVersion = readWord(WORD_BYTES);
    bytes.RemoveRange(format::HEADER_BYTES, format::GetPackageHeaderBytes(sourceVersion));
    const uint32 resourceCount = readWord(RESOURCE_COUNT_OFFSET);
    const uint32 cameraCount = readWord(CAMERA_COUNT_OFFSET);
    REQUIRE(readWord(PASS_COUNT_OFFSET) == 1);
    // Version 21 inserts workgroup words into each ray compute stage and version 20 admits a
    // native ray-stage record. Stages follow every fixed-width record; strip them first.
    const uint32 stageCount = readWord(STAGE_COUNT_OFFSET);
    usize stage = format::HEADER_BYTES + resourceCount * format::RESOURCE_RECORD_BYTES +
                  cameraCount * format::CAMERA_RECORD_BYTES + readWord(PASS_COUNT_OFFSET) * format::PASS_RECORD_BYTES +
                  readWord(UNIFORM_BINDING_COUNT_OFFSET) * format::UNIFORM_BINDING_RECORD_BYTES +
                  readWord(UNIFORM_BLOCK_COUNT_OFFSET) * format::UNIFORM_BLOCK_RECORD_BYTES +
                  readWord(UNIFORM_FIELD_COUNT_OFFSET) * format::UNIFORM_FIELD_RECORD_BYTES;
    uint32 legacyStageCount = 0;
    for (uint32 i = 0; i < stageCount; ++i)
    {
        const uint32 role = readWord(stage);
        const uint32 inputCount = readWord(stage + 2 * WORD_BYTES);
        const uint32 entryBytes = readWord(stage + 3 * WORD_BYTES);
        const uint32 artifactBytes = readWord(stage + 4 * WORD_BYTES);
        const uint32 blockCount = readWord(stage + 5 * WORD_BYTES);
        // Forward stages carry a texture-name table this walk does not skip; none are expected here.
        REQUIRE((role < format::FORWARD_STAGE_ROLE_FIRST || role == format::NATIVE_RAY_STAGE_ROLE) == true);
        usize end = stage + format::STAGE_FIELD_COUNT * WORD_BYTES;
        if (sourceVersion >= format::PROGRAM_NAME_PACKAGE_VERSION)
        {
            const uint32 programNameBytes = readWord(end);
            bytes.RemoveRange(end, end + WORD_BYTES + padWord(programNameBytes));
        }
        if (role == static_cast<uint32>(format::StageRole::RayCompute) ||
            role == static_cast<uint32>(format::StageRole::SceneRayCompute) ||
            role == static_cast<uint32>(format::StageRole::PersistentRayCompute) ||
            role == format::NATIVE_RAY_STAGE_ROLE)
        {
            bytes.RemoveRange(end, end + format::RAY_WORKGROUP_DIMENSIONS * WORD_BYTES);
        }
        end += inputCount * format::INPUT_RECORD_BYTES;
        for (uint32 block = 0; block < blockCount; ++block)
        {
            end += 2 * WORD_BYTES + padWord(readWord(end + WORD_BYTES));
        }
        end += padWord(entryBytes) + padWord(artifactBytes);
        if (role == format::NATIVE_RAY_STAGE_ROLE)
        {
            bytes.RemoveRange(stage, end);
        }
        else
        {
            stage = end;
            ++legacyStageCount;
        }
    }
    REQUIRE(TryWriteLittleEndian(legacyStageCount, {bytes.GetData() + STAGE_COUNT_OFFSET, WORD_BYTES}) == true);
    // Legacy packages have no native graph record or per-program reader mask.
    if (sourceVersion >= format::RECORD_READER_PACKAGE_VERSION)
    {
        REQUIRE(readWord(stage + WORD_BYTES) == 0);
        bytes.RemoveRange(stage + WORD_BYTES, stage + 2 * WORD_BYTES);
    }
    if (sourceVersion >= format::NATIVE_GRAPH_RECORD_PACKAGE_VERSION)
    {
        REQUIRE(readWord(stage) == 0);
        bytes.RemoveRange(stage, stage + WORD_BYTES);
    }
    // This fixture has no storage records. Keep the count for the version 8 decode.
    REQUIRE(readWord(stage) == 0);
    const usize sceneResourceOffset = stage + WORD_BYTES;
    const usize warmupOffset = sceneResourceOffset + WORD_BYTES;
    for (usize program = 0; program < format::MAX_RAY_PROGRAMS; ++program)
    {
        REQUIRE(readWord(warmupOffset + program * WORD_BYTES) == 0);
    }
    // Each recipe key holds a technique word, a shader target word and a digest.
    constexpr usize RECIPE_KEY_RECORD_BYTES = 2 * WORD_BYTES + format::IDENTITY_BYTES;
    const usize recipeCountOffset = warmupOffset + format::MAX_RAY_PROGRAMS * WORD_BYTES;
    const uint32 recipeCount = readWord(recipeCountOffset);
    REQUIRE(recipeCount <= format::MAX_RECIPE_KEYS);
    const usize passNameOffset = recipeCountOffset + WORD_BYTES + recipeCount * RECIPE_KEY_RECORD_BYTES;
    const uint32 nameBytes = readWord(passNameOffset);
    REQUIRE(nameBytes == package.GetPlan().PassNames[0].GetSize());
    const usize nameRecordBytes = WORD_BYTES + padWord(nameBytes);
    REQUIRE(passNameOffset + nameRecordBytes <= bytes.GetSize());
    // The source decoded successfully, so its optional tables can be discarded as a unit.
    bytes.RemoveRange(passNameOffset + nameRecordBytes, bytes.GetSize());
    bytes.RemoveRange(sceneResourceOffset, passNameOffset);
    // Versions 6 through 8 lack the three per-pass words added in version 9.
    constexpr usize LEGACY_PASS_FIELDS = 10;
    const usize extension = format::HEADER_BYTES + resourceCount * format::RESOURCE_RECORD_BYTES +
                            cameraCount * format::CAMERA_RECORD_BYTES + LEGACY_PASS_FIELDS * sizeof(uint32);
    bytes.RemoveRange(extension, extension + (format::PASS_FIELD_COUNT - LEGACY_PASS_FIELDS) * sizeof(uint32));
    // Version 11 appends one per-pixel stride word to every resource. Remove in reverse order.
    for (usize i = resourceCount; i > 0; --i)
    {
        const usize word = format::HEADER_BYTES + i * format::RESOURCE_RECORD_BYTES - sizeof(uint32);
        bytes.RemoveRange(word, word + sizeof(uint32));
    }
    REQUIRE(TryWriteLittleEndian(format::STORAGE_PACKAGE_VERSION, {bytes.GetData() + sizeof(uint32), sizeof(uint32)}) ==
            true);
    renderer::RenderGraphPackage storageGeneration;
    REQUIRE(storageGeneration.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    const usize storageCountOffset = bytes.GetSize() - nameRecordBytes - WORD_BYTES;
    bytes.RemoveRange(storageCountOffset, storageCountOffset + WORD_BYTES);
    REQUIRE(TryWriteLittleEndian(format::NATIVE_RAY_PACKAGE_VERSION,
                                 {bytes.GetData() + sizeof(uint32), sizeof(uint32)}) == true);
    renderer::RenderGraphPackage hardware;
    REQUIRE(hardware.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(hardware.GetPlan().Passes[0].RayProgram == 0);
    CHECK(hardware.GetPlan().Passes[0].Buffer0 == format::ABSENT);
    CHECK(hardware.GetPlan().Passes[0].Buffer1 == format::ABSENT);
    REQUIRE(TryWriteLittleEndian(format::SCENE_PACKAGE_VERSION, {bytes.GetData() + sizeof(uint32), sizeof(uint32)}) ==
            true);
    renderer::RenderGraphPackage legacy;
    CHECK(legacy.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::UnsupportedVersion);
    CHECK(package.GetPlan().Passes[0].Program == format::Technique::RayTracing);
}

TEST_CASE("Camera revisions reuse ray scene resources and reset history transactionally",
          "[render-graph][gpu][ray-pipeline][camera-reuse]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_RAYTRACING_DIRECTORY, "rg2_raytracing.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs);
    const auto finish = [&fixture](rhi::RasterStatus pending) {
        const uint64 beginning = time::NowTicks();
        while (pending == rhi::RasterStatus::Pending &&
               time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            pending = fixture.Graph.Poll();
        }
        REQUIRE(pending == rhi::RasterStatus::Ready);
    };
    finish(status);
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    const auto read = [&fixture]() {
        rhi::SubmissionToken completion;
        REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        const uint64 beginning = time::NowTicks();
        rhi::RasterStatus completed = rhi::GetStatus(fixture.Device, completion);
        while (completed == rhi::RasterStatus::Pending &&
               time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            completed = rhi::GetStatus(fixture.Device, completion);
        }
        REQUIRE(completed == rhi::RasterStatus::Ready);
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::Ready);
        rhi::ReadbackTicket ticket;
        completed =
            rhi::RequestTextureReadback(fixture.Device, texture, {0, 0, 0, WIDTH, HEIGHT}, usize{WIDTH} * 4, ticket);
        while (completed == rhi::RasterStatus::Pending &&
               time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            completed = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(completed == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(fixture.Device, ticket, fixture.Pixels.GetData(), fixture.Pixels.GetSize()) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
    };
    read();
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] == 255);
    CHECK(fixture.Pixels[center + 2] == 0);
    // Geometry bytes are not borrowed or read again for an unchanged content identity.
    // This also makes a hidden full-scene rebuild fail instead of passing accidentally.
    fixture.Cameras[0].WorldToClip.Columns[3].X = 2;
    status = fixture.Graph.Update({},
                                  {},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  2,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  nullptr,
                                  1);
    REQUIRE(status == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    finish(status);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == 255);
    fixture.Cameras[0].WorldToClip = {};
    fixture.Cameras[0].WorldToClip.Columns[0] = {};
    CHECK(fixture.Graph.Update({},
                               {},
                               {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                               3,
                               renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                               report,
                               nullptr,
                               1) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    read();
    CHECK(fixture.Pixels[center] == 0);
    fixture.Cameras[0].WorldToClip = math::Matrix4::Identity();
    finish(fixture.Graph.Update({},
                                {},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                4,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    read();
    CHECK(fixture.Pixels[center] == 255);
    CHECK(fixture.Pixels[center + 2] == 0);
    fixture.Items[0].Material.Color = {0, 1, 0, 1};
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                5,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                2));
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 255);
    REQUIRE(fixture.Graph.Update({},
                                 {},
                                 {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                 6,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report,
                                 nullptr,
                                 2) == rhi::RasterStatus::Pending);
    fixture.Graph.Reset(); // Cancels staged camera bindings before releasing their scene.
}

TEST_CASE("Measure engine-only ray navigation and image output at 640 by 480", "[.viewport-performance]")
{
    constexpr uint32 IMAGE_WIDTH = 640;
    constexpr uint32 IMAGE_HEIGHT = 480;
    constexpr uint32 GPU_ITERATIONS = 40;
    constexpr uint32 CAMERA_ITERATIONS = 12;
    constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000;
    GraphGpuFixture fixture(true);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_RAYTRACING_DIRECTORY, "rg2_raytracing.lurgrt"});
    renderer::RenderGraphPlan plan = package->GetPlan();
    StaticArray<format::Resource, format::MAX_RESOURCES> resources{};
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        resources[i] = plan.Resources[i];
        resources[i].Width = IMAGE_WIDTH;
        resources[i].Height = IMAGE_HEIGHT;
    }
    plan.Resources = {resources.GetData(), plan.Resources.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus pending) {
        const uint64 beginning = time::NowTicks();
        while (pending == rhi::RasterStatus::Pending &&
               time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            pending = fixture.Graph.Poll();
        }
        REQUIRE(pending == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(
        fixture.Device,
        plan,
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment())));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    uint64 revision = 1;
    uint64 contentRevision = 1;
    const auto update = [&fixture, &report, &revision, &contentRevision](bool shouldReuseScene) {
        return fixture.Graph.Update(
            shouldReuseScene == true
                ? BorrowedView<const renderer::RenderGraphMesh>{}
                : BorrowedView<const renderer::RenderGraphMesh>{fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
            shouldReuseScene == true
                ? BorrowedView<const renderer::RenderGraphItem>{}
                : BorrowedView<const renderer::RenderGraphItem>{fixture.Items.GetData(), fixture.Items.GetSize()},
            {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
            ++revision,
            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
            report,
            nullptr,
            contentRevision);
    };
    finish(update(false));
    float64 rayNanoseconds = 0;
    float64 imageNanoseconds = 0;
    for (uint32 i = 0; i < GPU_ITERATIONS; ++i)
    {
        REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        const uint64 beginning = time::NowTicks();
        while (rhi::GetStatus(fixture.Device, completion) == rhi::RasterStatus::Pending &&
               time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
        }
        REQUIRE(rhi::GetStatus(fixture.Device, completion) == rhi::RasterStatus::Ready);
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
        REQUIRE(timings.Count == 2);
        REQUIRE(timings.Passes[0].Timing.State == rhi::GpuTimingState::Available);
        REQUIRE(timings.Passes[1].Timing.State == rhi::GpuTimingState::Available);
        rayNanoseconds += timings.Passes[0].Timing.DurationNanoseconds;
        imageNanoseconds += timings.Passes[1].Timing.DurationNanoseconds;
    }
    float64 fullUpdateNanoseconds = 0;
    float64 cameraUpdateNanoseconds = 0;
    for (uint32 i = 0; i < CAMERA_ITERATIONS; ++i)
    {
        ++contentRevision;
        uint64 beginning = time::NowTicks();
        rhi::RasterStatus status = update(false);
        fullUpdateNanoseconds += static_cast<float64>(time::NowTicks() - beginning);
        finish(status);
        fixture.Cameras[0].WorldToClip.Columns[3].X = float32(i) / float32(CAMERA_ITERATIONS);
        beginning = time::NowTicks();
        status = update(true);
        cameraUpdateNanoseconds += static_cast<float64>(time::NowTicks() - beginning);
        finish(status);
    }
    WARN("640x480 engine fixture: ray GPU ms="
         << rayNanoseconds / GPU_ITERATIONS / NANOSECONDS_PER_MILLISECOND
         << ", fullscreen image GPU ms=" << imageNanoseconds / GPU_ITERATIONS / NANOSECONDS_PER_MILLISECOND
         << ", full Update call ms=" << fullUpdateNanoseconds / CAMERA_ITERATIONS / NANOSECONDS_PER_MILLISECOND
         << ", retained camera Update call ms="
         << cameraUpdateNanoseconds / CAMERA_ITERATIONS / NANOSECONDS_PER_MILLISECOND);
}

TEST_CASE("Per-program ray kernels decode only with a mask that names exactly their programs",
          "[render-graph][activation][ray-history]")
{
    const Array<uint8> valid =
        ReadPackageBytes({LUDUS_RG3_ORDERED_RAY_PER_PROGRAM_DIRECTORY, "rg2_ordered_ray_per_program.lurgrt"});
    constexpr usize WORD_BYTES = sizeof(uint32);
    constexpr usize VERSION_OFFSET = WORD_BYTES;
    constexpr usize RESOURCE_COUNT_OFFSET = 2 * WORD_BYTES;
    REQUIRE(valid.GetSize() >= RESOURCE_COUNT_OFFSET + WORD_BYTES);
    uint32 version = 0;
    REQUIRE(TryReadLittleEndian({valid.GetData() + VERSION_OFFSET, WORD_BYTES}, version) == true);
    REQUIRE(version >= format::PROGRAM_COMPUTE_PACKAGE_VERSION);
    uint32 resourceCount = 0;
    REQUIRE(TryReadLittleEndian({valid.GetData() + RESOURCE_COUNT_OFFSET, WORD_BYTES}, resourceCount) == true);
    const usize encodingBytes =
        version >= format::COLOR_ENCODING_PACKAGE_VERSION ? usize{resourceCount} * WORD_BYTES : 0;
    REQUIRE(valid.GetSize() >= encodingBytes + WORD_BYTES);
    const usize maskOffset = valid.GetSize() - encodingBytes - WORD_BYTES;
    const auto decode = [&valid, maskOffset](uint32 mask, uint32 packageVersion) {
        Array<uint8> bytes = Array<uint8>::FromRange(valid.AsView());
        REQUIRE(TryWriteLittleEndian(mask, {bytes.GetData() + maskOffset, sizeof(uint32)}) == true);
        REQUIRE(TryWriteLittleEndian(packageVersion, {bytes.GetData() + VERSION_OFFSET, sizeof(uint32)}) == true);
        renderer::RenderGraphPackage package;
        return package.Decode({bytes.GetData(), bytes.GetSize()});
    };
    constexpr uint32 PROGRAM_KERNEL_MASK = 0b110;
    CHECK(decode(PROGRAM_KERNEL_MASK, version) == renderer::RenderGraphPackageStatus::Ready);
    // Every set bit needs a kernel and every kernel needs its bit.
    CHECK(decode(0, version) == renderer::RenderGraphPackageStatus::Malformed);
    CHECK(decode(0b010, version) == renderer::RenderGraphPackageStatus::Malformed);
    CHECK(decode(0b111, version) == renderer::RenderGraphPackageStatus::Malformed);
    CHECK(decode(0b1110, version) == renderer::RenderGraphPackageStatus::Malformed);
    // A package cannot claim a format predating its per-program data.
    CHECK(decode(PROGRAM_KERNEL_MASK, format::NAMED_UNIFORM_PACKAGE_VERSION) ==
          renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("Ordered ray callbacks share zeroed storage across passes and frames", "[render-graph][gpu][ray-history]")
{
    bool hasMixedInvocations = false;
    bool hasProgramKernels = false;
    SECTION("compute invocations") {}
    // scene_interface.kernel_linking "PerProgram" must render the merged kernel's pixels.
    SECTION("one compute kernel per ray program")
    {
        hasProgramKernels = true;
    }
#if defined(__APPLE__)
    SECTION("native stages, inline query compute and software compute")
    {
        hasMixedInvocations = true;
    }
#endif
    GraphGpuFixture fixture(hasMixedInvocations);
    PackageLocation location{LUDUS_RG3_ORDERED_RAY_DIRECTORY, "rg2_ordered_ray.lurgrt"};
    if (hasProgramKernels == true)
    {
        location = {LUDUS_RG3_ORDERED_RAY_PER_PROGRAM_DIRECTORY, "rg2_ordered_ray_per_program.lurgrt"};
    }
#if defined(__APPLE__)
    if (hasMixedInvocations == true)
    {
        location = {LUDUS_RG3_MIXED_INVOCATION_DIRECTORY, "rg2_mixed_invocation.lurgrt"};
    }
#endif
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
#if defined(__APPLE__)
        hasMixedInvocations == true
            ? packages::rg2_mixed_invocation::MakePrograms(shaders::renderer_composite::Vertex(),
                                                           shaders::renderer_composite::Fragment())
        :
#endif
        hasProgramKernels == true
            ? packages::rg2_ordered_ray_per_program::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                  shaders::renderer_composite::Fragment())
            : packages::rg2_ordered_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                      shaders::renderer_composite::Fragment());
    CHECK(decoded.NativeRayStages.Artifact.HasNativeRayStages == hasMixedInvocations);
    REQUIRE(decoded.HasPersistentRayBuffers == true);
    REQUIRE(decoded.HasSceneShaderInterface == true);
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    // Programs 1 and 2 of the three ordered passes get their own kernels; program 0 stays in RayCompute.
    constexpr uint32 PROGRAM_KERNEL_MASK = 0b110;
    REQUIRE(decoded.ProgramComputeMask == (hasProgramKernels == true ? PROGRAM_KERNEL_MASK : 0));
    REQUIRE(compiled.ProgramComputeMask == decoded.ProgramComputeMask);
    for (usize program = 0; program < decoded.ProgramComputeArtifacts.GetSize(); ++program)
    {
        const rhi::ShaderDescription& runtime = decoded.ProgramComputeArtifacts[program];
        const rhi::ShaderDescription& header = compiled.ProgramComputeArtifacts[program];
        const bool hasKernel = ((decoded.ProgramComputeMask >> program) & 1U) != 0;
        CHECK((runtime.Msl.empty() == false || runtime.Spirv.IsEmpty() == false) == hasKernel);
        CHECK(runtime.Msl == header.Msl);
        CHECK(runtime.MslEntry == header.MslEntry);
        REQUIRE(runtime.Spirv.GetSize() == header.Spirv.GetSize());
        for (usize word = 0; word < header.Spirv.GetSize(); ++word)
        {
            REQUIRE(runtime.Spirv[word] == header.Spirv[word]);
        }
    }
    constexpr usize GENERATION_COUNT = 2;
    for (usize generation = 0; generation < GENERATION_COUNT; ++generation)
    {
        fixture.Graph.Reset();
        rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, package->GetPlan(), decoded);
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        fixture.Cameras[0].OrthographicCamera = true;
        renderer::RenderGraphReport report;
        status = fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                      {fixture.Items.GetData(), fixture.Items.GetSize()},
                                      {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      nullptr,
                                      1);
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        constexpr usize FRAME_COUNT = 4;
        constexpr usize CAMERA_FRAME_INDEX = 3;
        constexpr StaticArray<uint8, FRAME_COUNT> EXPECTED_RED{{188, 213, 225, 0}};
        uint8 previousRed = 0;
        for (usize frame = 0; frame < FRAME_COUNT; ++frame)
        {
            if (frame == CAMERA_FRAME_INDEX)
            {
                status = fixture.Graph.Update({},
                                              {},
                                              {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                              2,
                                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                              report,
                                              nullptr,
                                              1);
                while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
                {
                    status = fixture.Graph.Poll();
                }
                REQUIRE(status == rhi::RasterStatus::Ready);
            }
            if (hasMixedInvocations == true)
            {
                REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
            }
            rhi::SubmissionToken completion;
            REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
            status = rhi::GetStatus(fixture.Device, completion);
            while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
            {
                status = rhi::GetStatus(fixture.Device, completion);
            }
            REQUIRE(status == rhi::RasterStatus::Ready);
            if (hasMixedInvocations == true)
            {
                rhi::GpuPassTimings timings;
                REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
                bool hasNativeTiming = false;
                bool hasComputeTiming = false;
                bool hasRasterTiming = false;
                for (usize index = 0; index < timings.Count; ++index)
                {
                    hasNativeTiming =
                        hasNativeTiming == true || timings.Passes[index].Kind == rhi::GpuPassKind::RayTracing;
                    hasComputeTiming =
                        hasComputeTiming == true || timings.Passes[index].Kind == rhi::GpuPassKind::Compute;
                    hasRasterTiming = hasRasterTiming == true || timings.Passes[index].Kind == rhi::GpuPassKind::Raster;
                }
                CHECK(hasNativeTiming == true);
                CHECK(hasComputeTiming == true);
                CHECK(hasRasterTiming == true);
            }
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect;
            uint32 resource = 0;
            for (uint32 index = 0; index < package->GetPlan().Resources.GetSize(); ++index)
            {
                if (package->GetPlan().Resources[index].IsExported == 1)
                {
                    resource = index;
                }
            }
            status = fixture.Graph.GetExport(resource, texture, aspect);
            while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
            {
                status = fixture.Graph.GetExport(resource, texture, aspect);
            }
            REQUIRE(status == rhi::RasterStatus::Ready);
            rhi::ReadbackTicket ticket;
            status = rhi::RequestTextureReadback(fixture.Device,
                                                 texture,
                                                 {0, 0, 0, WIDTH, HEIGHT},
                                                 usize{WIDTH} * 4,
                                                 ticket);
            REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending));
            while (rhi::GetStatus(fixture.Device, ticket) == rhi::RasterStatus::Pending &&
                   time::NowTicks() - beginning < TIMEOUT)
            {
            }
            REQUIRE(rhi::CopyReadback(fixture.Device, ticket, fixture.Pixels.GetData(), fixture.Pixels.GetSize()) ==
                    rhi::RasterStatus::Ready);
            const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
            if (frame < CAMERA_FRAME_INDEX)
            {
                CHECK(fixture.Pixels[center] > previousRed);
            }
            CHECK(fixture.Pixels[center] == EXPECTED_RED[frame]);
            CHECK(fixture.Graph.HasPendingSamples() == true);
            // This fixture diagnoses a retained frame counter with a restarted sample index as green.
            // It also proves camera epochs preserve the ordered invocation index.
            CHECK(fixture.Pixels[center + 1] == (frame == CAMERA_FRAME_INDEX ? 188 : 0));
            CHECK(fixture.Pixels[center + 2] == 0);
            previousRed = fixture.Pixels[center];
            REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
        }
    }
}

namespace
{
/// Render a two-pass hit-record package (compute_split, compute_mixed) and require that every
/// packed triangle index recorded by pass 0 resolves to the same hit in pass 1. See their shade.slang.
void CheckRecordedHitsResolveInLaterPass(const PackageLocation& location, const renderer::RenderGraphPrograms& compiled)
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(decoded.HasPersistentRayBuffers == true);
    REQUIRE(decoded.HasSceneShaderInterface == true);
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    usize rayPassCount = 0;
    uint32 exportResource = 0;
    for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        rayPassCount += plan.Passes[pass].Program == format::Technique::RayTracing ? 1 : 0;
    }
    for (uint32 index = 0; index < plan.Resources.GetSize(); ++index)
    {
        exportResource = plan.Resources[index].IsExported == 1 ? index : exportResource;
    }
    REQUIRE(rayPassCount == 2);
    // More triangles than one BVH leaf holds, in two instances, so the native order differs from
    // the packed triangle order that the record stores.
    constexpr usize GRID_COLUMNS = 3;
    constexpr usize GRID_ROWS = 2;
    constexpr usize GRID_VERTEX_COUNT = (GRID_COLUMNS + 1) * (GRID_ROWS + 1);
    constexpr usize QUAD_INDEX_COUNT = 6;
    constexpr usize GRID_INDEX_COUNT = GRID_COLUMNS * GRID_ROWS * QUAD_INDEX_COUNT;
    constexpr usize GRID_ITEM_COUNT = 2;
    constexpr float32 CELL_WIDTH = .2F;
    constexpr float32 CELL_HEIGHT = .6F;
    StaticArray<math::Vector3, GRID_VERTEX_COUNT> positions{};
    StaticArray<uint32, GRID_INDEX_COUNT> indices{};
    for (usize row = 0; row <= GRID_ROWS; ++row)
    {
        for (usize column = 0; column <= GRID_COLUMNS; ++column)
        {
            positions[row * (GRID_COLUMNS + 1) + column] = {float32(column) * CELL_WIDTH,
                                                            float32(row) * CELL_HEIGHT - CELL_HEIGHT,
                                                            .5F};
        }
    }
    usize index = 0;
    for (usize row = 0; row < GRID_ROWS; ++row)
    {
        for (usize column = 0; column < GRID_COLUMNS; ++column)
        {
            const uint32 corner = static_cast<uint32>(row * (GRID_COLUMNS + 1) + column);
            const uint32 above = corner + static_cast<uint32>(GRID_COLUMNS + 1);
            const StaticArray<uint32, QUAD_INDEX_COUNT> quad{{corner, corner + 1, above + 1, corner, above + 1, above}};
            for (const uint32 vertex : quad)
            {
                indices[index] = vertex;
                ++index;
            }
        }
    }
    StaticArray<renderer::RenderGraphMesh, 1> meshes{};
    meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    StaticArray<renderer::RenderGraphItem, GRID_ITEM_COUNT> items{};
    items[0].SourceId = 1;
    items[0].MeshToWorld.Translation.X = .05F;
    items[1].SourceId = 2;
    items[1].MeshToWorld.Translation.X = -.7F;
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    const auto update = [&fixture, &meshes, &items, &report, beginning](uint64 revision, bool shouldReuseScene) {
        rhi::RasterStatus result = fixture.Graph.Update(
            shouldReuseScene == true
                ? BorrowedView<const renderer::RenderGraphMesh>{}
                : BorrowedView<const renderer::RenderGraphMesh>{meshes.GetData(), meshes.GetSize()},
            shouldReuseScene == true ? BorrowedView<const renderer::RenderGraphItem>{}
                                     : BorrowedView<const renderer::RenderGraphItem>{items.GetData(), items.GetSize()},
            {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
            revision,
            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
            report,
            nullptr,
            1);
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            result = fixture.Graph.Poll();
        }
        return result;
    };
    REQUIRE(update(1, false) == rhi::RasterStatus::Ready);
    constexpr usize FRAME_COUNT = 4;
    constexpr usize CAMERA_FRAME_INDEX = 2;
    // ToneMap exposure 1 encodes a linear 1 as Reinhard 0.5, which is sRGB byte 188.
    constexpr uint8 TONE_MAPPED_ONE = 188;
    constexpr usize BYTE_VALUE_COUNT = 256;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        if (frame == CAMERA_FRAME_INDEX)
        {
            fixture.Cameras[0].WorldToClip.Columns[3].Y = .1F;
            REQUIRE(update(2, true) == rhi::RasterStatus::Ready);
        }
        ReadGraphFrame(fixture, exportResource);
        usize hitCount = 0;
        usize mismatchCount = 0;
        usize uncorrelatedCount = 0;
        StaticArray<bool, BYTE_VALUE_COUNT> hasTriangleShade{};
        for (usize pixel = 0; pixel < static_cast<usize>(WIDTH) * HEIGHT; ++pixel)
        {
            const uint8 identity = fixture.Pixels[pixel * 4];
            const uint8 triangle = fixture.Pixels[pixel * 4 + 1];
            const uint8 correlation = fixture.Pixels[pixel * 4 + 2];
            mismatchCount += identity == TONE_MAPPED_ONE ? 0 : 1;
            uncorrelatedCount += correlation == TONE_MAPPED_ONE ? 0 : 1;
            hitCount += triangle != 0 ? 1 : 0;
            hasTriangleShade[triangle] = true;
        }
        usize distinctTriangleShades = 0;
        for (usize shade = 1; shade < hasTriangleShade.GetSize(); ++shade)
        {
            distinctTriangleShades += hasTriangleShade[shade] == true ? 1 : 0;
        }
        CAPTURE(frame, hitCount, distinctTriangleShades);
        // Every pass-0 triangle index and miss resolves to the same hit in pass 1.
        CHECK(mismatchCount == 0);
        // Every pass draws its first automatic dimension from the same address; explicit offsets do not.
        CHECK(uncorrelatedCount == 0);
        CHECK(hitCount > 0);
        CHECK(hitCount < static_cast<usize>(WIDTH) * HEIGHT);
        CHECK(distinctTriangleShades > 2);
    }
}
} // namespace

TEST_CASE("A raygen-only pass hands packed triangle hits to a later pass",
          "[render-graph][gpu][ray-history][compute-split]")
{
    // Compute ray-tracing phase C0: pass 0 traces and records a packed triangle index; pass 1
    // resolves it in its own separately built scene and BLAS/TLAS.
    CheckRecordedHitsResolveInLaterPass(
        {LUDUS_RG3_COMPUTE_SPLIT_DIRECTORY, "rg2_compute_split.lurgrt"},
        packages::rg2_compute_split::MakePrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment()));
}

TEST_CASE("A scene compute pass hands packed triangle hits to a later ray pass",
          "[render-graph][gpu][compute-ray-tracing][compute-mixed]")
{
    // Compute ray-tracing C2: pass 0 is a ComputePipeline kernel and pass 1 a RayTracingPipeline in one
    // persistent wrapper. The ray pass's TraceAndShade must still dispatch its own hit and miss callbacks.
    CheckRecordedHitsResolveInLaterPass(
        {LUDUS_RG3_COMPUTE_MIXED_DIRECTORY, "rg2_compute_mixed.lurgrt"},
        packages::rg2_compute_mixed::MakePrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment()));
}

TEST_CASE("Ordered scene compute passes share one oversized native graph record",
          "[render-graph][gpu][compute-ray-tracing][native-edge-table]")
{
    // The Metal and Vulkan counterpart of the Direct3D 12 byte-address case (issue 2222): the same 9,232-byte record
    // in native structured storage, checked against the same CPU byte oracle.
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_NATIVE_EDGE_TABLE_DIRECTORY, "rg2_native_edge_table.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::testing::CheckNativeEdgeTable<GraphGpuFixture>(package->GetPlan(), programs, WIDTH, HEIGHT, false, false);
}

namespace
{
/// Display byte of linear radiance 1 after the fused ToneMap: exposure 0 bypasses it, 1 and 2 apply Reinhard + sRGB.
constexpr uint8 GetDisplayedOne(float32 exposure) noexcept
{
    return exposure == 0 ? 255 : exposure == 1 ? 188 : 213;
}
/// Display byte of the accumulated mean of the linear samples 1 and 2, encoded like GetDisplayedOne.
constexpr uint8 GetDisplayedMean(float32 exposure) noexcept
{
    return exposure == 0 ? 255 : exposure == 1 ? 203 : 225;
}
} // namespace

TEST_CASE("A buffer-only scene dispatch can trace more rays than there are pixels",
          "[render-graph][gpu][compute-ray-tracing][scene-dispatch]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_WORK_ITEMS_DIRECTORY, "rg2_scene_work_items.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPlan compiled = packages::rg2_scene_work_items::MakePlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[0].Camera == format::ABSENT);
    REQUIRE(plan.Passes[0].Color == format::ABSENT);
    REQUIRE(plan.Passes[0].WorkItemCount == compiled.Passes[0].WorkItemCount);
    REQUIRE(plan.Passes[0].WorkItemCount > WIDTH * HEIGHT);
    REQUIRE(plan.Passes[1].Buffer0 == plan.Passes[0].Buffer0);
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);

    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = fixture.Graph.Poll();
        }
        CAPTURE(fixture.Graph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    ReadGraphFrame(fixture, plan.Passes[1].Color);
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint8 GREEN = 255;
    for (usize pixel = 0; pixel < fixture.Pixels.GetSize(); pixel += CHANNEL_COUNT)
    {
        REQUIRE(fixture.Pixels[pixel] == 0);
        REQUIRE(fixture.Pixels[pixel + 1] == GREEN);
        REQUIRE(fixture.Pixels[pixel + 2] == 0);
    }
}

TEST_CASE("Scene compute clears one named shader texture per dispatch and preserves Load on the others",
          "[render-graph][gpu][compute-ray-tracing][sampled-color]")
{
    GraphGpuFixture fixture{false, false};
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_NAMED_COLOR_INPUTS_DIRECTORY, "rg2_scene_named_color_inputs.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_scene_named_color_inputs::MakePrograms(shaders::renderer_composite::Vertex(),
                                                             shaders::renderer_composite::Fragment());
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPlan compiledPlan = packages::rg2_scene_named_color_inputs::MakePlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[0].ShaderTextureClearMask == 1);
    CHECK(compiledPlan.Passes[0].ShaderTextureClearMask == plan.Passes[0].ShaderTextureClearMask);
    CHECK(plan.Passes[1].ShaderTextureClearMask == 0);
    REQUIRE(format::GetSampledTextureCount(plan.Passes[1]) == format::MAX_SAMPLED_TEXTURES);
    for (uint32 slot = 0; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
    {
        CHECK(format::GetSampledTexture(plan.Passes[1], slot) ==
              format::GetSampledTexture(compiledPlan.Passes[1], slot));
    }

    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = fixture.Graph.Poll();
        }
        CAPTURE(fixture.Graph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, decoded, nullptr, WIDTH, HEIGHT));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint8 FULL_CHANNEL = 255;
    for (uint32 frame = 0; frame < 2; ++frame)
    {
        ReadGraphFrame(fixture, plan.Passes[1].Color);
        REQUIRE(fixture.Pixels.GetSize() == static_cast<usize>(WIDTH) * HEIGHT * CHANNEL_COUNT);
        for (usize y = 0; y < HEIGHT; ++y)
        {
            for (usize x = 0; x < WIDTH; ++x)
            {
                const bool isInLaunch = x < plan.Passes[0].ImageLaunchWidth && y < plan.Passes[0].ImageLaunchHeight;
                const bool isFirstScatter = frame == 0 && x == WIDTH - 1 && y == HEIGHT - 1;
                const usize pixel = (y * WIDTH + x) * CHANNEL_COUNT;
                REQUIRE(fixture.Pixels[pixel] == (isInLaunch == true || isFirstScatter == true ? FULL_CHANNEL : 0));
                REQUIRE(fixture.Pixels[pixel + 1] == (isInLaunch == true ? FULL_CHANNEL : 0));
                REQUIRE(fixture.Pixels[pixel + 2] == (isInLaunch == true ? FULL_CHANNEL : 0));
            }
        }
    }
}

TEST_CASE("Both ray launch modes read and write a view-sized texture before scene compute samples it",
          "[render-graph][gpu][compute-ray-tracing][sampled-color]")
{
    GraphGpuFixture fixture{false, false};
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_COLOR_INPUT_DIRECTORY, "rg2_scene_color_input.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_scene_color_input::MakePrograms(shaders::renderer_composite::Vertex(),
                                                      shaders::renderer_composite::Fragment());
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[0].Color == plan.Passes[1].SourceColor);
    REQUIRE(plan.Passes[1].SourceColor != plan.Passes[1].Color);
    REQUIRE(plan.Passes[1].VisibilityDepth == format::ABSENT);
    constexpr uint32 DISPATCH_SIDE = 8;
    REQUIRE(plan.Passes[0].HasStorageTexture == true);
    REQUIRE(plan.Passes[0].StorageLaunchWidth == DISPATCH_SIDE);
    REQUIRE(plan.Passes[0].StorageLaunchHeight == DISPATCH_SIDE);

    constexpr usize PASS_COUNT = 2;
    StaticArray<format::Pass, PASS_COUNT> passes{{plan.Passes[0], plan.Passes[1]}};
    SECTION("explicit launch size") {}
    SECTION("match the color target")
    {
        passes[0].StorageLaunchWidth = 0;
        passes[0].StorageLaunchHeight = 0;
    }
    plan.Passes = {passes.GetData(), passes.GetSize()};

    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = fixture.Graph.Poll();
        }
        CAPTURE(fixture.Graph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, decoded, nullptr, WIDTH, HEIGHT));
    REQUIRE(fixture.Graph.SetRayTileCount(2) == rhi::RasterStatus::Unsupported);
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));

    ReadGraphFrame(fixture, plan.Passes[1].Color);
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint8 FULL_CHANNEL = 255;
    REQUIRE(fixture.Pixels.GetSize() == static_cast<usize>(WIDTH) * HEIGHT * CHANNEL_COUNT);
    for (usize pixel = 0; pixel < static_cast<usize>(WIDTH) * HEIGHT; ++pixel)
    {
        const bool isEvenColumn = pixel % WIDTH % 2 == 0;
        const usize offset = pixel * CHANNEL_COUNT;
        REQUIRE(fixture.Pixels[offset] == 0);
        REQUIRE(fixture.Pixels[offset + 1] == (isEvenColumn == true ? 0 : FULL_CHANNEL));
        REQUIRE(fixture.Pixels[offset + 2] == (isEvenColumn == true ? FULL_CHANNEL : 0));
    }
    constexpr uint32 RESIZED_TEXTURE_WIDTH = WIDTH + 5;
    constexpr uint32 RESIZED_TEXTURE_HEIGHT = HEIGHT + 3;
    REQUIRE(fixture.Graph.Resize(RESIZED_TEXTURE_WIDTH, RESIZED_TEXTURE_HEIGHT) == rhi::RasterStatus::Pending);
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                2,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                2));
    format::Resource texture;
    REQUIRE(fixture.Graph.GetResourceDescription(plan.Passes[0].Color, texture) == true);
    CHECK(texture.Width == RESIZED_TEXTURE_WIDTH);
    CHECK(texture.Height == RESIZED_TEXTURE_HEIGHT);
    ReadGraphFrame(fixture, plan.Passes[1].Color);
    CHECK(fixture.Pixels[(WIDTH * HEIGHT - 1) * CHANNEL_COUNT + 1] == FULL_CHANNEL);
}

TEST_CASE("A scene compute pass traces the World and feeds Accumulate and ToneMap",
          "[render-graph][gpu][compute-ray-tracing][accumulation][tone-mapping]")
{
    // scene_info.slang: red = sample number, green = camera-ray hit, blue = GetSceneInfo triangle count.
    // Its leftmost column calls TraceAndShade, which a compute pass must turn into the error color.
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_DIRECTORY, "rg2_scene_compute.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_scene_compute::MakePrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment());
    // One compute pass still uses the persistent wrapper, which owns GraphBuffer0/1 and the pass index.
    REQUIRE(decoded.HasPersistentRayBuffers == true);
    REQUIRE(decoded.HasSceneShaderInterface == true);
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == true);
    constexpr usize PASS_COUNT = 1;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    REQUIRE(plan.Passes[0].Program == format::Technique::RayTracing);
    constexpr uint32 SAMPLE_LIMIT = 2;
    REQUIRE(plan.Passes[0].AccumulationSamples == SAMPLE_LIMIT);
    REQUIRE(plan.Passes[0].ToneMappingExposure == 1);
    StaticArray<format::Pass, PASS_COUNT> passes{{plan.Passes[0]}};
    float32 exposure = 1;
    SECTION("authored unit exposure") {}
    SECTION("bypass")
    {
        exposure = 0;
    }
    SECTION("double exposure")
    {
        exposure = 2;
    }
    passes[0].ToneMappingExposure = exposure;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, decoded));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize corner = GetPixel(WIDTH - 1, 0);
    const usize failure = GetPixel(0, HEIGHT / 2);
    const uint8 one = GetDisplayedOne(exposure);
    const uint8 mean = GetDisplayedMean(exposure);
    REQUIRE(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == one);     // Sample 1.
    CHECK(fixture.Pixels[center + 1] == one); // The camera ray hits the triangle.
    CHECK(fixture.Pixels[center + 2] == one); // GetSceneInfo reports the one World triangle.
    CHECK(fixture.Pixels[corner] == one);
    CHECK(fixture.Pixels[corner + 1] == 0); // Miss.
    CHECK(fixture.Pixels[corner + 2] == one);
    // TraceAndShade has no hit or miss callback in a compute pass: the error color, not the payload.
    CHECK(fixture.Pixels[failure] == 255);
    CHECK(fixture.Pixels[failure + 1] == 0);
    CHECK(fixture.Pixels[failure + 2] == 255);
    CHECK(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == mean); // Accumulate averages samples 1 and 2 before ToneMap.
    CHECK(fixture.Pixels[center + 1] == one);
    CHECK(fixture.Pixels[corner + 1] == 0);
    CHECK(fixture.Pixels[failure + 1] == 0);
    CHECK(fixture.Graph.HasPendingSamples() == false);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == mean); // The sample limit stops the compute pass.
    finish(fixture.Graph.Update({},
                                {},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                2,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    CHECK(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == one); // A camera revision restarts at sample 1.

    // A live control replaces the exposure and sample limit through the camera path, without another ray scene.
    constexpr float32 LIVE_EXPOSURE = 4;
    constexpr uint8 LIVE_DISPLAYED_ONE = 231; // sRGB of Reinhard 4 / 5.
    const uint64 sceneBuilds = renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(fixture.Graph);
    const auto update = [&fixture, &report, &finish](uint64 revision) {
        finish(fixture.Graph.Update({},
                                    {},
                                    {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    nullptr,
                                    1));
    };
    if (exposure == 0)
    {
        CHECK(fixture.Graph.SetPassInputs(0,
                                          {
                                              .ToneMappingExposure = LIVE_EXPOSURE,
                                          }) == rhi::RasterStatus::Unsupported);
    }
    const renderer::RenderGraphPassInputs live
    {
        .ToneMappingExposure = exposure == 0 ? 0 : LIVE_EXPOSURE,
        .AccumulationSamples = 1,
    };
    REQUIRE(fixture.Graph.SetPassInputs(0, live) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.HasPendingSamples() == true); // The drawable scene keeps its limit until the next Update.
    uint64 revision = 2;
    update(++revision);
    CHECK(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == (exposure == 0 ? one : LIVE_DISPLAYED_ONE));
    CHECK(fixture.Graph.HasPendingSamples() == false);
    REQUIRE(fixture.Graph.SetPassInputs(0, {}) == rhi::RasterStatus::Ready);
    update(++revision);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == one); // Clearing the replacements restores the authored values.
    CHECK(fixture.Graph.HasPendingSamples() == true);
    CHECK(renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(fixture.Graph) == sceneBuilds);
}

TEST_CASE("Emitter bounds read on the GPU match their packed emitter triangles",
          "[render-graph][gpu][compute-ray-tracing][scene-shader]")
{
    // emitter_bounds.slang recomputes every emitter's bounds from GetEmitterTriangle and GetMaterial:
    // green columns agree with GetEmitterBounds, red columns do not, and the column past the last
    // emitter is blue when that out-of-range read reports IsValid=false.
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_EMITTER_BOUNDS_DIRECTORY, "rg2_emitter_bounds.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(decoded.HasSceneShaderInterface == true);
    renderer::RenderGraphPlan plan = package->GetPlan();
    constexpr usize PASS_COUNT = 1;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    StaticArray<format::Pass, PASS_COUNT> passes{{plan.Passes[0]}};
    passes[0].ToneMappingExposure = 0; // Bypass ToneMap: linear 1 reads back as 255.
    plan.Passes = {passes.GetData(), passes.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, decoded));
    fixture.Cameras[0].OrthographicCamera = true;
    // A one-sided triangle emitter, a folded two-sided quad emitter under a mirrored transform,
    // and a non-emissive copy of the triangle that must not become an emitter.
    constexpr usize MATERIAL_COUNT = 3;
    constexpr uint32 SURFACE_MATERIAL = 0;
    constexpr uint32 ONE_SIDED_MATERIAL = 1;
    constexpr uint32 TWO_SIDED_MATERIAL = 2;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    materials[ONE_SIDED_MATERIAL].Emission = {1, 1, 1};
    materials[TWO_SIDED_MATERIAL].Emission = {1, 1, 1};
    materials[TWO_SIDED_MATERIAL].IsEmissionTwoSided = true;
    constexpr usize QUAD_VERTEX_COUNT = 4;
    constexpr usize QUAD_INDEX_COUNT = 6;
    const StaticArray<math::Vector3, QUAD_VERTEX_COUNT> quadPositions{{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, .5F}}};
    const StaticArray<uint32, QUAD_INDEX_COUNT> quadIndices{{0, 1, 2, 1, 3, 2}};
    constexpr usize MESH_COUNT = 3;
    StaticArray<uint32, MESH_COUNT> bindings{{ONE_SIDED_MATERIAL, TWO_SIDED_MATERIAL, SURFACE_MATERIAL}};
    StaticArray<renderer::RenderGraphMesh, MESH_COUNT> meshes{};
    StaticArray<renderer::RenderGraphItem, MESH_COUNT> items{};
    for (usize i = 0; i < MESH_COUNT; ++i)
    {
        meshes[i] = fixture.Meshes[0];
        meshes[i].MaterialBindings = {&bindings[i], 1};
        items[i].SourceId = i + 1;
        items[i].MeshIndex = static_cast<uint32>(i);
    }
    meshes[1].Geometry = {quadPositions.GetData(),
                          quadPositions.GetSize(),
                          quadIndices.GetData(),
                          quadIndices.GetSize()};
    items[0].MeshToWorld.Translation = {3, 0, 0};
    items[0].MeshToWorld.Columns[1].Y = 2;
    items[1].MeshToWorld.Columns[0].X = -2;
    items[2].MeshToWorld.Translation = {-3, 0, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                {items.GetData(), items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                &inputs));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    ReadGraphFrame(fixture, output);
    constexpr usize EMITTER_COUNT = 2;
    const usize row = HEIGHT / 2;
    for (usize column = 0; column < EMITTER_COUNT; ++column)
    {
        CAPTURE(column);
        CHECK(fixture.Pixels[GetPixel(column, row)] == 0);
        CHECK(fixture.Pixels[GetPixel(column, row) + 1] == 255);
    }
    CHECK(fixture.Pixels[GetPixel(EMITTER_COUNT, row) + 1] == 0);
    CHECK(fixture.Pixels[GetPixel(EMITTER_COUNT, row) + 2] == 255);
}

TEST_CASE("Scene compute packages are ray packages for renderer selection",
          "[render-graph][gpu][compute-ray-tracing][selection]")
{
    bool shouldRequestRay = false;
    SECTION("default device features") {}
    SECTION("native ray features preferred")
    {
        shouldRequestRay = true;
    }
    RhiGuard session;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    description.Preferred.RayQueries = shouldRequestRay;
    rhi::DeviceHandle device{};
    rhi::SurfaceHandle surface{};
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        FAIL("Renderer selection acceptance requires a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    core::UniquePtr<renderer::RenderGraphPackage> compute =
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_DIRECTORY, "rg2_scene_compute.lurgrt"});
    core::UniquePtr<renderer::RenderGraphPackage> raster =
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_RASTER_DIRECTORY, "rg2_scene_compute_raster.lurgrt"});
    REQUIRE(renderer::RequiresHardwareRayTracing(compute->GetPlan()) == true);
    REQUIRE(renderer::RequiresHardwareRayTracing(raster->GetPlan()) == false);
    // Metal enables native rays on every capable device; a Vulkan device without the preference may
    // not, which exercises the raster fallback with this real compute package.
    rhi::RayCapabilities capabilities;
    const bool hasNativeRays = rhi::GetRayCapabilities(device, capabilities) != rhi::RasterStatus::Unsupported;
    CAPTURE(shouldRequestRay, hasNativeRays);
    renderer::RenderGraphRenderer automatic = renderer::RenderGraphRenderer::Raster;
    REQUIRE(renderer::SelectRenderGraphRenderer(device, renderer::RenderGraphPreference::Automatic, automatic) ==
            rhi::RasterStatus::Ready);
    CHECK(automatic == (hasNativeRays == true ? renderer::RenderGraphRenderer::HardwareRayTracing
                                              : renderer::RenderGraphRenderer::Raster));
    renderer::RenderGraphActivation activation;
    REQUIRE(activation.Initialize(device,
                                  {packages::rg2_scene_compute::INTERFACE_IDENTITY.GetData(),
                                   packages::rg2_scene_compute::INTERFACE_IDENTITY.GetSize()},
                                  shaders::renderer_composite::Vertex(),
                                  shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    REQUIRE(activation.Resize(WIDTH, HEIGHT) == rhi::RasterStatus::Ready);
    // Automatic stages the compute package as the ray graph; without native rays it is released
    // before preparation and the raster package is staged instead.
    rhi::RasterStatus staged = activation.StageSelected(Move(raster), Move(compute));
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    CHECK(activation.GetReport().CandidateRenderer == automatic);
    staged = activation.StageSelected(
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_RASTER_DIRECTORY, "rg2_scene_compute_raster.lurgrt"}),
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_DIRECTORY, "rg2_scene_compute.lurgrt"}),
        renderer::RenderGraphPreference::ForceRaster);
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    CHECK(activation.GetReport().CandidateRenderer == renderer::RenderGraphRenderer::Raster);
    activation.Reset();
}

TEST_CASE("Two graph reservoirs retain alternating shader writes and reset on replacement",
          "[render-graph][gpu][ray-pipeline][storage]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_STORAGE_RAY_DIRECTORY, "rg2_storage_ray.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.StorageBuffers.GetSize() == 2);
    CHECK(plan.StorageBuffers[0].Count == 0);
    CHECK(plan.StorageBuffers[0].Stride == 32);
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_storage_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture](uint64 revision, bool shouldReuseScene = false) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update(
            shouldReuseScene == true
                ? BorrowedView<const renderer::RenderGraphMesh>{}
                : BorrowedView<const renderer::RenderGraphMesh>{fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
            shouldReuseScene == true
                ? BorrowedView<const renderer::RenderGraphItem>{}
                : BorrowedView<const renderer::RenderGraphItem>{fixture.Items.GetData(), fixture.Items.GetSize()},
            {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
            revision,
            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
            report,
            nullptr,
            shouldReuseScene == true ? 1 : revision);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
    };
    const auto render = [&fixture]() {
        rhi::SubmissionToken completion;
        REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        const uint64 beginning = time::NowTicks();
        rhi::RasterStatus result = rhi::GetStatus(fixture.Device, completion);
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            result = rhi::GetStatus(fixture.Device, completion);
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::Ready);
        rhi::ReadbackTicket ticket;
        result =
            rhi::RequestTextureReadback(fixture.Device, texture, {0, 0, 0, WIDTH, HEIGHT}, usize{WIDTH} * 4, ticket);
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(fixture.Device, ticket, fixture.Pixels.GetData(), fixture.Pixels.GetSize()) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
        return fixture.Pixels[GetPixel(WIDTH / 2, HEIGHT / 2)];
    };
    update(1);
    const uint8 first = render();
    const uint8 second = render();
    const uint8 third = render();
    CHECK(first > 0);
    CHECK(second > first);
    CHECK(third > second);
    update(2, true);
    CHECK(render() == 225); // Sample zero resumes from retained storage; camera history and its sample index reset.
    update(3);
    CHECK(render() == first);
}

TEST_CASE("Visibility raster IDs reconstruct instance materials and launch secondary rays",
          "[render-graph][gpu][ray-pipeline][visibility]")
{
    GraphGpuFixture fixture;
    bool hasVisibility = true;
    bool hasNativeStages = false;
#if defined(__APPLE__)
    SECTION("native stages reconstruct visibility and launch secondary rays")
    {
        hasNativeStages = true;
    }
#endif
    SECTION("visibility configuration") {}
    SECTION("visibility configuration with editor grid")
    {
        fixture.Cameras[0].WorldGrid = { .IsVisible = true, .FocusDistance = 1, .Width = WIDTH, .Height = HEIGHT };
    }
    SECTION("ordinary configuration in the same package")
    {
        hasVisibility = false;
    }
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
#if defined(__APPLE__)
        hasNativeStages == true ? PackageLocation{LUDUS_RG3_NATIVE_VISIBILITY_DIRECTORY, "rg2_native_visibility.lurgrt"}
        :
#endif
        hasVisibility == true
            ? PackageLocation{LUDUS_RG3_VISIBILITY_DIRECTORY, "rg2_visibility.lurgrt"}
            : PackageLocation{LUDUS_RG3_VISIBILITY_ORDINARY_DIRECTORY, "rg2_visibility_ordinary.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
#if defined(__APPLE__)
        hasNativeStages == true ? packages::rg2_native_visibility::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                                shaders::renderer_composite::Fragment())
        :
#endif
        hasVisibility == true
            ? packages::rg2_visibility::MakePrograms(shaders::renderer_composite::Vertex(),
                                                     shaders::renderer_composite::Fragment())
            : packages::rg2_visibility_ordinary::MakePrograms(shaders::renderer_composite::Vertex(),
                                                              shaders::renderer_composite::Fragment());
    CHECK(decoded.NativeRayStages.Artifact.HasNativeRayStages == hasNativeStages);
    CheckSameStage(decoded.ColorVertex, compiled.ColorVertex);
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    REQUIRE(decoded.HasVisibilityBuffer == hasVisibility);
    REQUIRE(compiled.HasVisibilityBuffer == hasVisibility);
    REQUIRE(decoded.HasSceneShaderInterface == true);
    REQUIRE(package->GetPlan().Passes.GetSize() == (hasVisibility == true ? 2 : 1));
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, package->GetPlan(), decoded);
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    constexpr usize QUAD_VERTICES = 4;
    constexpr usize QUAD_INDICES = 6;
    StaticArray<math::Vector3, QUAD_VERTICES> positions{
        {{-.8F, -.6F, .3F}, {0, -.6F, .7F}, {-.8F, .6F, .3F}, {0, .6F, .7F}}};
    StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 2, 1, 3}};
    // Slot order deliberately differs from primitive order; instance 1 overrides only slot 1.
    StaticArray<uint32, 2> slots{{1, 0}};
    StaticArray<uint32, 2> bindings{{0, 1}};
    StaticArray<uint32, 2> overrides{{renderer::INHERIT_SCENE_MATERIAL, 2}};
    constexpr usize MESH_COUNT = 3;
    StaticArray<renderer::RenderGraphMesh, MESH_COUNT> meshes{};
    meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[0].MaterialSlots = {slots.GetData(), slots.GetSize()};
    meshes[0].MaterialBindings = {bindings.GetData(), bindings.GetSize()};
    meshes[1] = meshes[0];
    meshes[2] = meshes[0];
    constexpr usize ITEM_COUNT = 4;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{};
    items[0].SourceId = 11;
    items[1].SourceId = 22;
    items[1].MeshIndex = 0;
    items[2].SourceId = 33;
    items[2].MeshIndex = 1;
    items[3].SourceId = 44;
    items[3].MeshIndex = 2;
    items[3].MeshToWorld.Translation = {.55F, 1.5F, 0};
    items[2].MeshToWorld.Translation = {.45F, 1.4F, 0};
    items[1].MeshToWorld.Translation.X = .9F;
    items[1].MaterialOverrides = {overrides.GetData(), overrides.GetSize()};
    constexpr usize MATERIAL_COUNT = 3;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    materials[0].BaseColor = {1, 0, 0};
    materials[1].BaseColor = {0, 1, 0};
    materials[2].BaseColor = {1, 1, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture, &meshes, &items, &inputs](uint64 revision) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                        {items.GetData(), items.GetSize()},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        revision);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        return result;
    };
    const auto read = [&fixture]() { ReadGraphFrame(fixture); };

    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    read();
    const usize leftBottom = GetPixel(17, 43);
    const usize leftTop = GetPixel(36, 20);
    const usize rightBottom = GetPixel(62, 43);
    CHECK(fixture.Pixels[leftBottom] == 0);
    CHECK(fixture.Pixels[leftBottom + 1] == 188);
    CHECK(fixture.Pixels[leftTop] == 188);
    CHECK(fixture.Pixels[leftTop + 1] == 0);
    CHECK(fixture.Pixels[rightBottom] == 188);
    CHECK(fixture.Pixels[rightBottom + 1] == 188);
    CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == 188);
    if (hasVisibility == false)
    {
        return;
    }
    // A second frame must rebuild imports after the first accepted producer revision.
    read();
    CHECK(fixture.Pixels[rightBottom + 1] == 188);
    // Camera-only updates retain geometry but replace both raster transforms and ray unprojection.
    const auto updateCamera = [&fixture](uint64 revision) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update({},
                                                        {},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        nullptr,
                                                        1);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
    };
    fixture.Cameras[0].WorldToClip.Columns[3].X = 2;
    updateCamera(2);
    read();
    CHECK(fixture.Pixels[leftBottom + 2] == 188);
    CHECK(fixture.Pixels[rightBottom + 2] == 188);
    fixture.Cameras[0].WorldToClip.Columns[3].X = 0;
    updateCamera(3);
    read();
    CHECK(fixture.Pixels[rightBottom] == 188);
    CHECK(fixture.Pixels[rightBottom + 1] == 188);
    // Exclusion preserves original extraction instance identities rather than compacting them.
    items[0].IsIntentionallyExcluded = true;
    REQUIRE(update(4) == rhi::RasterStatus::Ready);
    read();
    CHECK(fixture.Pixels[leftBottom + 2] == 188);
    CHECK(fixture.Pixels[rightBottom] == 188);
    CHECK(fixture.Pixels[rightBottom + 1] == 188);
    items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
    CHECK(update(5) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 4);
    read();
    CHECK(fixture.Pixels[rightBottom + 1] == 188);
}

TEST_CASE("A masked visibility producer adds its covered fragments to an opaque one",
          "[render-graph][gpu][visibility][masked]")
{
    // Software traversal: the resolve issues no ray queries.
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_MASKED_VISIBILITY_DIRECTORY, "rg2_masked_visibility.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasVisibilityBuffer == true);
    const renderer::RenderGraphPlan& plan = package->GetPlan();
    constexpr usize PASS_COUNT = 3;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    CHECK(plan.Passes[0].Program == format::Technique::ColorAndDepth);
    CHECK(plan.Passes[0].ColorLoad == format::Load::Clear);
    CHECK(plan.Passes[1].Program == format::Technique::MaskedColorAndDepth);
    CHECK(plan.Passes[1].ColorLoad == format::Load::Load);
    CHECK(plan.Passes[2].Visibility == plan.Passes[1].Color);
    StaticArray<format::Pass, PASS_COUNT> passes{};
    for (usize i = 0; i < PASS_COUNT; ++i)
    {
        passes[i] = plan.Passes[i];
    }
    renderer::RenderGraphPlan edited = plan;
    edited.Passes = {passes.GetData(), passes.GetSize()};
    bool isRejected = false;
    SECTION("an opaque Clear producer and a masked Load producer") {}
    SECTION("two producers of one coverage family are rejected")
    {
        isRejected = true;
        passes[0].Program = passes[1].Program;
    }
    SECTION("a Load producer without an earlier Clear producer is rejected")
    {
        isRejected = true;
        passes[0].ColorLoad = format::Load::Load;
        passes[0].DepthLoad = format::Load::Load;
    }
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, edited, programs);
    if (isRejected == true)
    {
        CHECK((status == rhi::RasterStatus::Unsupported || status == rhi::RasterStatus::InvalidDescription));
        return;
    }
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    // Two equal quads over the middle of the view: the far one opaque, the near one masked.
    constexpr usize QUAD_VERTICES = 4;
    constexpr usize QUAD_INDICES = 6;
    constexpr float32 FAR_DEPTH = .7F;
    constexpr float32 NEAR_DEPTH = .3F;
    const StaticArray<math::Vector3, QUAD_VERTICES> farPositions{
        {{-.8F, -.6F, FAR_DEPTH}, {.8F, -.6F, FAR_DEPTH}, {-.8F, .6F, FAR_DEPTH}, {.8F, .6F, FAR_DEPTH}}};
    const StaticArray<math::Vector3, QUAD_VERTICES> nearPositions{
        {{-.8F, -.6F, NEAR_DEPTH}, {.8F, -.6F, NEAR_DEPTH}, {-.8F, .6F, NEAR_DEPTH}, {.8F, .6F, NEAR_DEPTH}}};
    const StaticArray<uint32, QUAD_INDICES> indices{{0, 1, 2, 2, 1, 3}};
    const StaticArray<uint32, 2> slots{{0, 0}};
    const StaticArray<uint32, 1> farMaterial{{0}};
    const StaticArray<uint32, 1> nearMaterial{{1}};
    StaticArray<renderer::RenderGraphMesh, 2> meshes{};
    meshes[0].Geometry = {farPositions.GetData(), farPositions.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[0].MaterialSlots = {slots.GetData(), slots.GetSize()};
    meshes[0].MaterialBindings = {farMaterial.GetData(), farMaterial.GetSize()};
    meshes[1].Geometry = {nearPositions.GetData(), nearPositions.GetSize(), indices.GetData(), indices.GetSize()};
    meshes[1].MaterialSlots = {slots.GetData(), slots.GetSize()};
    meshes[1].MaterialBindings = {nearMaterial.GetData(), nearMaterial.GetSize()};
    // The plan's one uniform value is the mesh-space coverage threshold; the opaque program ignores it.
    StaticArray<float32, 1> farThreshold{{0}};
    StaticArray<float32, 1> nearThreshold{{0}};
    StaticArray<renderer::RenderGraphItem, 2> items{};
    items[0].SourceId = 1;
    items[0].Uniforms = {farThreshold.GetData(), farThreshold.GetSize()};
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    items[1].Coverage = renderer::RenderGraphMaterial::Masked;
    items[1].Uniforms = {nearThreshold.GetData(), nearThreshold.GetSize()};
    StaticArray<renderer::SceneShaderMaterial, 2> materials{};
    materials[0].BaseColor = {1, 0, 0};
    materials[1].BaseColor = {0, 1, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&](uint64 revision) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                        {items.GetData(), items.GetSize()},
                                                        {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                        revision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report,
                                                        &inputs,
                                                        revision);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FRAME_TIMEOUT_NANOSECONDS)
        {
            result = fixture.Graph.Poll();
        }
        CHECK(report.Conflicting == 0);
        CHECK(report.Unsupported == 0);
        return result;
    };
    constexpr uint8 FULL = 255;
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): pixel column and row, then the expected RGB
    const auto checkColor = [&fixture](usize column, usize row, uint8 red, uint8 green, uint8 blue) {
        INFO("pixel (" << column << ", " << row << ")");
        const usize pixel = GetPixel(column, row);
        CHECK(fixture.Pixels[pixel] == red);
        CHECK(fixture.Pixels[pixel + 1] == green);
        CHECK(fixture.Pixels[pixel + 2] == blue);
    };
    // Columns 24 and 72 lie left and right of the near quad's mesh-space threshold x = 0; column 2 misses both.
    constexpr usize LEFT = 24;
    constexpr usize RIGHT = 72;
    constexpr usize OUTSIDE = 2;
    constexpr usize MIDDLE = 32;
    REQUIRE(update(1) == rhi::RasterStatus::Ready);
    ReadGraphFrame(fixture);
    checkColor(LEFT, MIDDLE, FULL, 0, 0);  // The near quad's discarded half shows the far quad.
    checkColor(RIGHT, MIDDLE, 0, FULL, 0); // Its covered half is nearer.
    checkColor(OUTSIDE, MIDDLE, 0, 0, FULL);
    // Each draw's own uniform set drives coverage: a threshold past the quad uncovers the far quad everywhere.
    nearThreshold[0] = 1;
    REQUIRE(update(2) == rhi::RasterStatus::Ready);
    ReadGraphFrame(fixture);
    checkColor(LEFT, MIDDLE, FULL, 0, 0);
    checkColor(RIGHT, MIDDLE, FULL, 0, 0);
}

TEST_CASE("One visibility raster feeds every pass of an ordered ray sequence",
          "[render-graph][gpu][ray-history][visibility]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_VISIBILITY_SEQUENCE_DIRECTORY, "rg2_visibility_sequence.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_visibility_sequence::MakePrograms(shaders::renderer_composite::Vertex(),
                                                        shaders::renderer_composite::Fragment());
    CheckSameStage(decoded.ColorVertex, compiled.ColorVertex);
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    REQUIRE(decoded.HasVisibilityBuffer == true);
    REQUIRE(decoded.HasPersistentRayBuffers == true);
    // One raster producer, then three ray passes that all read its visibility/depth image.
    constexpr usize PASS_COUNT = 4;
    const renderer::RenderGraphPlan& source = package->GetPlan();
    REQUIRE(source.Passes.GetSize() == PASS_COUNT);
    StaticArray<format::Pass, PASS_COUNT> passes{};
    for (usize i = 0; i < PASS_COUNT; ++i)
    {
        passes[i] = source.Passes[i];
    }
    for (usize i = 1; i < PASS_COUNT; ++i)
    {
        REQUIRE(passes[i].Program == format::Technique::RayTracing);
        REQUIRE(passes[i].Visibility == passes[0].Color);
        REQUIRE(passes[i].VisibilityDepth == passes[0].Depth);
    }
    renderer::RenderGraphPlan plan = source;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    bool isMixed = false;
    SECTION("every pass reads the shared image") {}
    SECTION("an ordinary pass inside the sequence is rejected")
    {
        isMixed = true;
        passes[2].Visibility = format::ABSENT;
        passes[2].VisibilityDepth = format::ABSENT;
    }
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, decoded);
    if (isMixed == true)
    {
        CHECK(status == rhi::RasterStatus::Unsupported);
        return;
    }
    const uint64 started = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - started < 10 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    StaticArray<uint32, 1> slots{{0}};
    StaticArray<uint32, 1> bindings{{0}};
    fixture.Meshes[0].MaterialSlots = {slots.GetData(), slots.GetSize()};
    fixture.Meshes[0].MaterialBindings = {bindings.GetData(), bindings.GetSize()};
    StaticArray<renderer::SceneShaderMaterial, 1> materials{};
    materials[0].BaseColor = {0, 1, 0};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture, &inputs](uint64 revision, bool isCameraOnly) {
        renderer::RenderGraphReport report;
        rhi::RasterStatus result = fixture.Graph.Update(
            isCameraOnly == true
                ? BorrowedView<const renderer::RenderGraphMesh>{}
                : BorrowedView<const renderer::RenderGraphMesh>{fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
            isCameraOnly == true
                ? BorrowedView<const renderer::RenderGraphItem>{}
                : BorrowedView<const renderer::RenderGraphItem>{fixture.Items.GetData(), fixture.Items.GetSize()},
            {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
            revision,
            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
            report,
            isCameraOnly == true ? nullptr : &inputs,
            1);
        const uint64 beginning = time::NowTicks();
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < 10 * time::NANOSECONDS_PER_SECOND)
        {
            result = fixture.Graph.Poll();
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
    };
    // Tone-mapped unit radiance; magenta would mean a pass reconstructed a different surface.
    constexpr uint8 UNIT = 188;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize corner = GetPixel(0, 0);
    const auto checkFrame = [&fixture](usize surface) {
        ReadGraphFrame(fixture);
        CHECK(fixture.Pixels[surface] == 0);
        CHECK(fixture.Pixels[surface + 1] == UNIT);
        CHECK(fixture.Pixels[surface + 2] == 0);
        CHECK(fixture.Pixels[corner] == 0);
        CHECK(fixture.Pixels[corner + 1] == 0);
        CHECK(fixture.Pixels[corner + 2] == UNIT);
    };
    update(1, false);
    checkFrame(center);
    // A second frame rebuilds the sequence from the retained producer.
    checkFrame(center);
    // Camera-only updates move the shared raster image and every pass's unprojection together.
    constexpr usize SHIFTED_COLUMN = WIDTH / 2 + WIDTH / 4;
    fixture.Cameras[0].WorldToClip.Columns[3].X = .5F;
    update(2, true);
    checkFrame(GetPixel(SHIFTED_COLUMN, HEIGHT / 2));
}

TEST_CASE("ReSTIR DI configurations shade mesh emitters and invalidate stale history", "[render-graph][gpu][restir]")
{
    const uint32 configuration = GENERATE(0U, 1U, 2U);
    const bool isProduction = configuration == 1;
    INFO("configuration " << configuration);
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        configuration == 2 ? PackageLocation{LUDUS_RG3_RESTIR_PAIRWISE_DIRECTORY, "rg2_restir_pairwise.lurgrt"}
        : isProduction == true
            ? PackageLocation{LUDUS_RG3_RESTIR_DI_PRODUCTION_DIRECTORY, "rg2_restir_di_production.lurgrt"}
            : PackageLocation{LUDUS_RG3_RESTIR_DIRECTORY, "rg2_restir_di.lurgrt"});
    REQUIRE(package->GetPlan().Passes.GetSize() == (isProduction == true ? 2 : 3));
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_restir_di::MakePrograms(shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    CheckSameStage(programs.RayCompute, compiled.RayCompute);
    bool hasFullCapacity = true;
    uint32 limitedBuffer = format::ABSENT;
    SECTION("complete reservoirs") {}
    SECTION("undersized reservoirs fail before indexing")
    {
        hasFullCapacity = false;
    }
    SECTION("undersized first buffer fails independently")
    {
        hasFullCapacity = false;
        limitedBuffer = package->GetPlan().Passes[isProduction == true ? 1 : 0].Buffer0;
    }
    SECTION("undersized second buffer fails independently")
    {
        hasFullCapacity = false;
        limitedBuffer = package->GetPlan().Passes[isProduction == true ? 1 : 0].Buffer1;
    }
    renderer::RenderGraphPlan plan = package->GetPlan();
    StaticArray<format::Resource, format::MAX_RESOURCES> resources{};
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        resources[i] = plan.Resources[i];
        if (hasFullCapacity == false && resources[i].Kind == format::Aspect::Buffer &&
            (limitedBuffer == format::ABSENT || i == limitedBuffer))
        {
            resources[i].Width = sizeof(uint32) * 4;
            resources[i].BytesPerPixel = 0;
            resources[i].ViewNumerator = 0;
        }
    }
    plan.Resources = {resources.GetData(), plan.Resources.GetSize()};
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
    const uint64 started = time::NowTicks();
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [&fixture, started](rhi::RasterStatus initial) {
        rhi::RasterStatus result = initial;
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - started < TIMEOUT)
        {
            result = fixture.Graph.Poll();
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
    };
    wait(status);
    fixture.Indices = {{0, 2, 1}};
    fixture.Cameras[0].OrthographicCamera = true;
    constexpr usize MATERIAL_COUNT = 2;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    materials[0].BaseColor = {1, 0, 0};
    materials[1].Emission = {8, 8, 8};
    materials[1].IsEmissionTwoSided = true;
    uint32 receiverBinding = 0;
    uint32 emitterBinding = 1;
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
    meshes[0] = fixture.Meshes[0];
    meshes[0].MaterialBindings = {&receiverBinding, 1};
    meshes[1] = fixture.Meshes[0];
    meshes[1].MaterialBindings = {&emitterBinding, 1};
    constexpr usize ITEM_COUNT = 3;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{};
    items[0] = fixture.Items[0];
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    items[1].MeshToWorld.Translation = {1, 0, -.4F};
    items[2].SourceId = 3;
    items[2].MeshToWorld.Translation.X = 5;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    const auto update = [&fixture, &meshes, &items, &inputs, &wait](uint64 revision) {
        renderer::RenderGraphReport report;
        wait(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                  {items.GetData(), items.GetSize()},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs,
                                  revision));
    };
    const auto read = [&fixture, &package, started, hasFullCapacity]() {
        rhi::SubmissionToken completion;
        REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        rhi::RasterStatus result = rhi::GetStatus(fixture.Device, completion);
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - started < TIMEOUT)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            result = rhi::GetStatus(fixture.Device, completion);
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
        uint32 resource = 0;
        for (uint32 index = 0; index < package->GetPlan().Resources.GetSize(); ++index)
        {
            if (package->GetPlan().Resources[index].IsExported == 1)
            {
                resource = index;
            }
        }
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExport(resource, texture, aspect) == rhi::RasterStatus::Ready);
        rhi::ReadbackTicket ticket;
        result =
            rhi::RequestTextureReadback(fixture.Device, texture, {0, 0, 0, WIDTH, HEIGHT}, usize{WIDTH} * 4, ticket);
        while (result == rhi::RasterStatus::Pending && time::NowTicks() - started < TIMEOUT)
        {
            result = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(result == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(fixture.Device, ticket, fixture.Pixels.GetData(), fixture.Pixels.GetSize()) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
        // Shader failure is magenta. Check the whole image, including miss/boundary invocations.
        for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
        {
            constexpr usize CHANNEL_COUNT = 4;
            const usize address = pixel * CHANNEL_COUNT;
            const bool isFailureColor = fixture.Pixels[address] == 255 && fixture.Pixels[address + 1] == 0 &&
                                        fixture.Pixels[address + 2] == 255;
            CHECK(isFailureColor == (hasFullCapacity == false));
        }
    };
    update(1);
    if (hasFullCapacity == false)
    {
        read();
        return;
    }
    // Independent deterministic area quadrature of the CPU reference BSDF.
    renderer::ReferenceBsdf reference;
    reference.BaseColor = materials[0].BaseColor;
    reference.Roughness = materials[0].Roughness;
    constexpr uint32 QUADRATURE_SIDE = 32;
    float32 expectedRed = 0;
    const math::Vector3 receiverPositionWorld{1.0F / static_cast<float32>(WIDTH),
                                              -1.0F / static_cast<float32>(HEIGHT),
                                              .5F};
    for (uint32 row = 0; row < QUADRATURE_SIDE; ++row)
    {
        for (uint32 column = 0; column < QUADRATURE_SIDE; ++column)
        {
            const float32 root = math::Sqrt((static_cast<float32>(row) + .5F) / static_cast<float32>(QUADRATURE_SIDE));
            const float32 v = (static_cast<float32>(column) + .5F) / static_cast<float32>(QUADRATURE_SIDE);
            const float32 first = root * (1 - v);
            const float32 second = root * v;
            const math::Vector3 endpointWorld{.5F + .5F * first + second, -.5F + first, .1F};
            const math::Vector3 differenceWorld = endpointWorld - receiverPositionWorld;
            const float32 distanceSquaredWorld = math::Dot(differenceWorld, differenceWorld);
            const float32 distanceWorld = math::Sqrt(distanceSquaredWorld);
            const math::Vector3 directionWorld = differenceWorld / distanceWorld;
            renderer::ReferenceBsdfEvaluation evaluation;
            REQUIRE(renderer::EvaluateReferenceBsdf(reference, {0, 0, -1}, {0, 0, -1}, directionWorld, evaluation) ==
                    rhi::RasterStatus::Ready);
            const float32 cosine = -directionWorld.Z;
            expectedRed += materials[1].Emission.X * evaluation.Value.X * cosine * cosine / distanceSquaredWorld;
        }
    }
    expectedRed *= .5F / static_cast<float32>(QUADRATURE_SIDE * QUADRATURE_SIDE);
    constexpr usize FRAME_COUNT = 16;
    float32 measuredRed = 0;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        read();
        CHECK(fixture.Pixels[center] > 0);
        CHECK(fixture.Pixels[center] > fixture.Pixels[center + 1]);
        CHECK(fixture.Pixels[GetPixel(0, 0)] == 0);
        constexpr float32 MAXIMUM_CHANNEL = 255;
        const float32 mapped = math::DecodeSrgb(static_cast<float32>(fixture.Pixels[center]) / MAXIMUM_CHANNEL);
        measuredRed += mapped / (1 - mapped);
    }
    measuredRed /= static_cast<float32>(FRAME_COUNT);
    INFO("area quadrature=" << expectedRed << ", decoded GPU mean=" << measuredRed);
    constexpr float32 RELATIVE_ENERGY_TOLERANCE = .2F;
    CHECK(math::Abs(measuredRed - expectedRed) < RELATIVE_ENERGY_TOLERANCE * expectedRed);
    // Resize both reservoirs with the output, and retain published dimensions while pending.
    REQUIRE(fixture.Graph.Resize(WIDTH * 2, HEIGHT * 2) == rhi::RasterStatus::Pending);
    for (uint32 i = 0; i < plan.Resources.GetSize(); ++i)
    {
        if (plan.Resources[i].Kind == format::Aspect::Buffer)
        {
            format::Resource description{};
            REQUIRE(fixture.Graph.GetResourceDescription(i, description) == true);
            CHECK(description.Width == (plan.Resources[i].BytesPerPixel == 0
                                            ? plan.Resources[i].Width
                                            : WIDTH * HEIGHT * plan.Resources[i].BytesPerPixel));
        }
    }
    update(1);
    for (uint32 i = 0; i < plan.Resources.GetSize(); ++i)
    {
        if (plan.Resources[i].Kind == format::Aspect::Buffer)
        {
            format::Resource description{};
            REQUIRE(fixture.Graph.GetResourceDescription(i, description) == true);
            CHECK(description.Width == (plan.Resources[i].BytesPerPixel == 0
                                            ? plan.Resources[i].Width
                                            : WIDTH * HEIGHT * plan.Resources[i].BytesPerPixel * 4));
        }
    }
    read();
    CHECK(fixture.Graph.Resize(3840, 2160) == rhi::RasterStatus::CapacityExceeded);
    read(); // A rejected oversized replacement keeps the last drawable generation.
    REQUIRE(fixture.Graph.Resize(WIDTH, HEIGHT) == rhi::RasterStatus::Pending);
    update(1);
    read();
    // A displaced opaque copy blocks every receiver-to-light ray but not the camera ray.
    items[2].MeshToWorld.Translation = {.5F, 0, -.2F};
    update(2);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 0);
    // Buffers survive replacement: stale emitter samples must not relight this frame.
    materials[1].Emission = {0, 0, 0};
    update(3);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 0);
    materials[0].Emission = {2, 1, 0};
    materials[0].IsEmissionTwoSided = true;
    update(4);
    read();
    CHECK(fixture.Pixels[center] == 213);
    CHECK(fixture.Pixels[center + 1] == 188);
    CHECK(fixture.Pixels[center + 2] == 0);
    // Exercise the actual camera-only publication path, including the high callback selector used by Production.
    // A packed selector lost to the camera epoch would dispatch an earlier pass and lose the emissive result.
    fixture.Cameras[0].WorldToClip.Columns[3].X = .125F;
    renderer::RenderGraphReport cameraReport;
    const auto updateCamera = [&fixture, &wait, &cameraReport](uint64 revision) {
        constexpr uint64 UNCHANGED_CONTENT = 4;
        wait(fixture.Graph.Update({},
                                  {},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  cameraReport,
                                  nullptr,
                                  UNCHANGED_CONTENT));
    };
    updateCamera(5);
    read();
    CHECK(fixture.Pixels[center] == 213);
    CHECK(fixture.Pixels[center + 1] == 188);
    CHECK(fixture.Pixels[center + 2] == 0);
    fixture.Cameras[0].WorldToClip.Columns[3].X = -2;
    updateCamera(6);
    read();
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 0);
}

TEST_CASE("Built-in visibility templates preserve IDs and reconstruct reflected emitter hits",
          "[render-graph][gpu][visibility-template]")
{
    GraphGpuFixture fixture;
    bool hasSecondaryRays = false;
    SECTION("visibility and depth exports") {}
    SECTION("reconstructed surface and secondary rays")
    {
        hasSecondaryRays = true;
    }
    const PackageLocation location =
        hasSecondaryRays == true
            ? PackageLocation{LUDUS_RG3_VISIBILITY_SECONDARY_RAYS_TEMPLATE_DIRECTORY,
                              "rg2_visibility_secondary_rays_template.lurgrt"}
            : PackageLocation{LUDUS_RG3_VISIBILITY_BUFFER_TEMPLATE_DIRECTORY, "rg2_visibility_buffer_template.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        hasSecondaryRays == true
            ? packages::rg2_visibility_secondary_rays_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                             shaders::renderer_composite::Fragment())
            : packages::rg2_visibility_buffer_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                     shaders::renderer_composite::Fragment());
    CheckSameStage(programs.ColorVertex, compiled.ColorVertex);
    if (hasSecondaryRays == true)
    {
        CheckSameStage(programs.RayCompute, compiled.RayCompute);
    }
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [&fixture](rhi::RasterStatus initial, const char* operation) {
        INFO(operation);
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT), "initialize");
    fixture.Cameras[0].OrthographicCamera = true;
    // Navigation overlays cannot alter either exported visibility IDs or the ray producer's inputs.
    fixture.Cameras[0].WorldGrid = { .IsVisible = true, .FocusDistance = 1, .Width = WIDTH, .Height = HEIGHT };
    constexpr usize MATERIAL_COUNT = 2;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    materials[0].BaseColor = {1, 1, 1};
    materials[1].Emission = {2, 1, 0};
    materials[1].IsEmissionTwoSided = true;
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
    StaticArray<renderer::RenderGraphItem, MATERIAL_COUNT> items{};
    uint32 receiverBinding = 0;
    uint32 emitterBinding = 1;
    meshes[0] = fixture.Meshes[0];
    meshes[0].MaterialBindings = {&receiverBinding, 1};
    meshes[1] = fixture.Meshes[0];
    meshes[1].MaterialBindings = {&emitterBinding, 1};
    items[0].SourceId = 1;
    items[1].SourceId = 2;
    items[1].MeshIndex = 1;
    // Behind the near clip plane: absent from raster visibility, reachable by reflection.
    items[1].MeshToWorld.Translation.Z = -.75F;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    inputs.Environment = {0, 0, 1};
    const auto update = [&fixture, &wait, &meshes, &items, &inputs](uint64 revision) {
        renderer::RenderGraphReport report;
        wait(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                  {items.GetData(), items.GetSize()},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs,
                                  revision),
             "update");
    };
    const uint32 colorResource = hasSecondaryRays == true ? plan.Passes[1].Color : plan.Passes[0].Color;
    update(1);
    ReadGraphFrame(fixture, colorResource);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    if (hasSecondaryRays == false)
    {
        CHECK(fixture.Pixels[center] == 0);
        CHECK(fixture.Pixels[center + 1] == 0);
        CHECK(fixture.Pixels[center + 2] == 0);
        CHECK(fixture.Pixels[center + 3] == 1);
        CHECK(fixture.Pixels[GetPixel(0, 0) + 3] == 0);
        rhi::TextureHandle depth;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetExport(plan.Passes[0].Depth, depth, aspect) == rhi::RasterStatus::Ready);
        CHECK(aspect == rhi::TextureAspect::Depth);
        return;
    }
    // A reconstructed first hit leaves the one permitted surface query for the hidden emitter.
    CHECK(fixture.Pixels[center] == 213);
    CHECK(fixture.Pixels[center + 1] == 188);
    CHECK(fixture.Pixels[center + 2] == 0);
    CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == 188);
    materials[1].Emission = {0, 0, 0};
    update(2);
    ReadGraphFrame(fixture, colorResource);
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 0);
    items[1].MeshToWorld.Translation.X = 2;
    update(3);
    ReadGraphFrame(fixture, colorResource);
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 2] == 188);
}

TEST_CASE("Tiled visibility-buffer NEE matches an area quadrature of two mesh emitters",
          "[render-graph][gpu][tiled-nee]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_TILED_VBUFFER_NEE_TEMPLATE_DIRECTORY, "rg2_tiled_vbuffer_nee_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    // One raster producer, then the tiles, prefix and shade ray passes.
    constexpr usize PASS_COUNT = 4;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_tiled_vbuffer_nee_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                               shaders::renderer_composite::Fragment());
    CheckSameStage(programs.ColorVertex, compiled.ColorVertex);
    CheckSameStage(programs.RayCompute, compiled.RayCompute);
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [&fixture](rhi::RasterStatus initial) {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    fixture.Indices = {{0, 2, 1}};
    fixture.Cameras[0].OrthographicCamera = true;
    constexpr usize MATERIAL_COUNT = 2;
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    materials[0].BaseColor = {1, 0, 0};
    materials[1].Emission = {8, 8, 8};
    materials[1].IsEmissionTwoSided = true;
    uint32 receiverBinding = 0;
    uint32 emitterBinding = 1;
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
    meshes[0] = fixture.Meshes[0];
    meshes[0].MaterialBindings = {&receiverBinding, 1};
    meshes[1] = fixture.Meshes[0];
    meshes[1].MaterialBindings = {&emitterBinding, 1};
    // Two emitters at different distances, so the tile table's PMF is not uniform.
    constexpr usize ITEM_COUNT = 3;
    constexpr StaticArray<float32, ITEM_COUNT - 1> EMITTER_OFFSETS_WORLD{{1, -2}};
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{};
    items[0] = fixture.Items[0];
    for (usize emitter = 0; emitter < EMITTER_OFFSETS_WORLD.GetSize(); ++emitter)
    {
        items[emitter + 1].SourceId = static_cast<uint32>(emitter + 2);
        items[emitter + 1].MeshIndex = 1;
        items[emitter + 1].MeshToWorld.Translation = {EMITTER_OFFSETS_WORLD[emitter], 0, -.4F};
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    const auto update = [&fixture, &meshes, &items, &inputs, &wait](uint64 revision) {
        renderer::RenderGraphReport report;
        wait(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                  {items.GetData(), items.GetSize()},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs,
                                  revision));
    };
    // Independent deterministic area quadrature of the CPU reference BSDF over both emitters.
    renderer::ReferenceBsdf reference;
    reference.BaseColor = materials[0].BaseColor;
    reference.Roughness = materials[0].Roughness;
    constexpr uint32 QUADRATURE_SIDE = 32;
    float32 expectedRed = 0;
    const math::Vector3 receiverPositionWorld{1.0F / static_cast<float32>(WIDTH),
                                              -1.0F / static_cast<float32>(HEIGHT),
                                              .5F};
    for (const float32 offsetWorld : EMITTER_OFFSETS_WORLD)
    {
        for (uint32 row = 0; row < QUADRATURE_SIDE; ++row)
        {
            for (uint32 column = 0; column < QUADRATURE_SIDE; ++column)
            {
                const float32 root =
                    math::Sqrt((static_cast<float32>(row) + .5F) / static_cast<float32>(QUADRATURE_SIDE));
                const float32 v = (static_cast<float32>(column) + .5F) / static_cast<float32>(QUADRATURE_SIDE);
                const float32 first = root * (1 - v);
                const float32 second = root * v;
                const math::Vector3 endpointWorld{offsetWorld - .5F + .5F * first + second, -.5F + first, .1F};
                const math::Vector3 differenceWorld = endpointWorld - receiverPositionWorld;
                const float32 distanceSquaredWorld = math::Dot(differenceWorld, differenceWorld);
                const math::Vector3 directionWorld = differenceWorld / math::Sqrt(distanceSquaredWorld);
                renderer::ReferenceBsdfEvaluation evaluation;
                REQUIRE(
                    renderer::EvaluateReferenceBsdf(reference, {0, 0, -1}, {0, 0, -1}, directionWorld, evaluation) ==
                    rhi::RasterStatus::Ready);
                const float32 cosine = -directionWorld.Z;
                expectedRed += materials[1].Emission.X * evaluation.Value.X * cosine * cosine / distanceSquaredWorld;
            }
        }
    }
    // Each emitter triangle has area one half.
    expectedRed *= .5F / static_cast<float32>(QUADRATURE_SIDE * QUADRATURE_SIDE);
    update(1);
    const uint32 colorResource = plan.Passes[PASS_COUNT - 1].Color;
    // The final Accumulate node averages every frame; read its running mean.
    constexpr usize FRAME_COUNT = 64;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        ReadGraphFrame(fixture, colorResource);
    }
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    for (usize pixel = 0; pixel < static_cast<usize>(WIDTH) * HEIGHT; ++pixel)
    {
        constexpr usize CHANNEL_COUNT = 4;
        const usize address = pixel * CHANNEL_COUNT;
        const bool isFailureColor =
            fixture.Pixels[address] == 255 && fixture.Pixels[address + 1] == 0 && fixture.Pixels[address + 2] == 255;
        CHECK(isFailureColor == false);
    }
    CHECK(fixture.Pixels[center] > fixture.Pixels[center + 1]);
    constexpr float32 MAXIMUM_CHANNEL = 255;
    const float32 mapped = math::DecodeSrgb(static_cast<float32>(fixture.Pixels[center]) / MAXIMUM_CHANNEL);
    const float32 measuredRed = mapped / (1 - mapped);
    INFO("area quadrature=" << expectedRed << ", decoded GPU mean=" << measuredRed);
    // Light-only, BSDF-only and MIS variants of this shader converge to the same 8-bit value,
    // 4.5% below this quadrature; the tolerance covers that GPU/reference BSDF difference.
    constexpr float32 RELATIVE_ENERGY_TOLERANCE = .1F;
    CHECK(math::Abs(measuredRed - expectedRed) < RELATIVE_ENERGY_TOLERANCE * expectedRed);
    // The table is rebuilt each frame: removing the emission must not relight the receiver.
    materials[1].Emission = {0, 0, 0};
    update(2);
    ReadGraphFrame(fixture, colorResource);
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Pixels[center + 2] == 0);
}

namespace
{
using namespace testing::rooms;

/// Pixel dimensions of an exported color resource.
struct ExportExtent final
{
    uint32 Width = WIDTH;
    uint32 Height = HEIGHT;
};

/// Render one frame and wait for its completion.
void RenderFrame(renderer::RenderGraph& inoutGraph, const GraphGpuFixture& fixture, ExportExtent extent = {})
{
    // First-use shader work is included in a submitted sample on software adapters.
    // Preserve the ordinary completion bound after that cold sample, including after a scene/camera reset.
    const uint32 submittedSamples = inoutGraph.GetSubmittedRaySamples();
    const uint64 timeoutNanoseconds =
        submittedSamples == 0 ? FIRST_SAMPLE_TIMEOUT_NANOSECONDS : FRAME_TIMEOUT_NANOSECONDS;
    rhi::SubmissionToken completion;
    REQUIRE(inoutGraph.Render(fixture.Surface, extent.Width, extent.Height, completion) == rhi::RasterStatus::Ready);
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus result = rhi::GetStatus(fixture.Device, completion);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < timeoutNanoseconds)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        result = rhi::GetStatus(fixture.Device, completion);
    }
    CAPTURE(submittedSamples, timeoutNanoseconds);
    REQUIRE(result == rhi::RasterStatus::Ready);
}

/// Copy an RGBA8 export of the given extent, as the last rendered frame left it, into outPixels.
void ReadExport(renderer::RenderGraph& inoutGraph,
                const GraphGpuFixture& fixture,
                uint32 exportResource,
                ExportExtent extent,
                Array<uint8>& outPixels)
{
    const uint32 width = extent.Width;
    const uint32 height = extent.Height;
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 beginning = time::NowTicks();
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(inoutGraph.GetExport(exportResource, texture, aspect) == rhi::RasterStatus::Ready);
    const usize rowBytes = static_cast<usize>(width) * 4;
    REQUIRE(outPixels.TryResize(rowBytes * height) == true);
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus result =
        rhi::RequestTextureReadback(fixture.Device, texture, {0, 0, 0, width, height}, rowBytes, ticket);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
    {
        result = rhi::GetStatus(fixture.Device, ticket);
    }
    REQUIRE(result == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(fixture.Device, ticket, outPixels.GetData(), outPixels.GetSize()) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
}

/// Render one frame and copy an RGBA8 export of the given extent into outPixels.
void RenderExport(renderer::RenderGraph& inoutGraph,
                  const GraphGpuFixture& fixture,
                  uint32 exportResource,
                  ExportExtent extent,
                  Array<uint8>& outPixels)
{
    RenderFrame(inoutGraph, fixture);
    ReadExport(inoutGraph, fixture, exportResource, extent, outPixels);
}

/// Number of RGBA8 pixels showing the renderer's magenta shader-failure color.
usize CountFailurePixels(const Array<uint8>& pixels)
{
    usize count = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        count += pixels[address] == 255 && pixels[address + 1] == 0 && pixels[address + 2] == 255 ? 1 : 0;
    }
    return count;
}

/// Linear radiance of one ToneMap channel at exposure 1 (Reinhard x / (1 + x), then sRGB).
float32 DecodeToneMapped(uint8 value)
{
    constexpr float32 MAXIMUM_CHANNEL = 255;
    // The brightest byte is clamped below one, so the inverse stays finite.
    constexpr float32 MAXIMUM_MAPPED = .999F;
    const float32 mapped = math::Min(math::DecodeSrgb(static_cast<float32>(value) / MAXIMUM_CHANNEL), MAXIMUM_MAPPED);
    return mapped / (1 - mapped);
}

/// Mean linear RGB radiance of a tone-mapped RGBA8 image.
math::Vector3 ComputeMeanRadiance(const Array<uint8>& pixels)
{
    math::Vector3 sum{};
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        sum = sum + math::Vector3{DecodeToneMapped(pixels[address]),
                                  DecodeToneMapped(pixels[address + 1]),
                                  DecodeToneMapped(pixels[address + 2])};
    }
    const usize pixelCount = pixels.GetSize() / 4;
    return sum / static_cast<float32>(pixelCount);
}
} // namespace

TEST_CASE("An explicit image launch writes only the overlap with a resized target",
          "[render-graph][gpu][compute-ray-tracing][explicit-launch]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_COMPUTE_DIRECTORY, "rg2_scene_compute.lurgrt"});
    renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(plan.Passes.GetSize() == 1);
    REQUIRE(plan.Resources.GetSize() == 1);
    REQUIRE(plan.Passes[0].Color == 0);
    constexpr uint32 LAUNCH_SIDE = 8;
    StaticArray<format::Pass, 1> passes{{plan.Passes[0]}};
    passes[0].ImageLaunchWidth = LAUNCH_SIDE;
    passes[0].ImageLaunchHeight = LAUNCH_SIDE;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    StaticArray<format::Resource, 1> resources{{plan.Resources[0]}};
    resources[0].ViewNumerator = 1;
    resources[0].ViewDenominator = 1;
    plan.Resources = {resources.GetData(), resources.GetSize()};

    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = fixture.Graph.Poll();
        }
        CAPTURE(fixture.Graph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture, &finish](uint64 revision) {
        renderer::RenderGraphReport report;
        finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                    {fixture.Items.GetData(), fixture.Items.GetSize()},
                                    {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    nullptr,
                                    revision));
        renderer::RenderGraphRayWorkload workload;
        REQUIRE(fixture.Graph.GetRayWorkload(workload) == rhi::RasterStatus::Ready);
        CHECK(workload.Pixels == static_cast<uint64>(LAUNCH_SIDE) * LAUNCH_SIDE);
    };

    Array<uint8> pixels;
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint32 SMALL_TARGET_SIDE = LAUNCH_SIDE / 2;
    update(1);
    RenderExport(fixture.Graph, fixture, 0, {WIDTH, HEIGHT}, pixels);
    const uint8 sampleOne = GetDisplayedOne(passes[0].ToneMappingExposure);
    CHECK(pixels[GetPixel(LAUNCH_SIDE - 1, LAUNCH_SIDE - 1)] == sampleOne);
    CHECK(pixels[GetPixel(LAUNCH_SIDE, LAUNCH_SIDE - 1)] == 0);
    CHECK(pixels[GetPixel(LAUNCH_SIDE - 1, LAUNCH_SIDE)] == 0);

    REQUIRE(fixture.Graph.Resize(SMALL_TARGET_SIDE, SMALL_TARGET_SIDE) == rhi::RasterStatus::Pending);
    update(2);
    RenderExport(fixture.Graph, fixture, 0, {SMALL_TARGET_SIDE, SMALL_TARGET_SIDE}, pixels);
    constexpr usize LAST_SMALL_PIXEL = SMALL_TARGET_SIDE * SMALL_TARGET_SIDE - 1;
    CHECK(pixels[LAST_SMALL_PIXEL * CHANNEL_COUNT] == sampleOne);
}

TEST_CASE("The simple triangle-loop template keeps the nearest instance in either input order",
          "[render-graph][gpu][simple-compute-template]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        {LUDUS_RG3_SIMPLE_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY, "rg2_simple_compute_ray_tracing_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    CheckSameStage(
        programs.RayCompute,
        packages::rg2_simple_compute_ray_tracing_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                        shaders::renderer_composite::Fragment())
            .RayCompute);
    REQUIRE(plan.Passes.GetSize() == 1);
    CHECK(plan.Passes[0].AccumulationSamples == 0);
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        CHECK(plan.Resources[resource].Kind != format::Aspect::Buffer);
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [&fixture](rhi::RasterStatus initial) {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    constexpr usize INSTANCE_COUNT = 2;
    StaticArray<renderer::RenderGraphItem, INSTANCE_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 2;
    items[1].MeshToWorld.Translation.Z = .25F;
    items[1].MeshIndex = 1;
    StaticArray<renderer::RenderGraphMesh, INSTANCE_COUNT> meshes{{fixture.Meshes[0], fixture.Meshes[0]}};
    StaticArray<uint32, INSTANCE_COUNT> bindings{{0, 1}};
    StaticArray<renderer::SceneShaderMaterial, INSTANCE_COUNT> materials{};
    materials[0].BaseColor = {1, 0, 0};
    materials[1].BaseColor = {0, 1, 0};
    for (usize index = 0; index < INSTANCE_COUNT; ++index)
    {
        meshes[index].MaterialBindings = {&bindings[index], 1};
    }
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    fixture.Cameras[0].OrthographicCamera = true;
    const auto update = [&fixture, &items, &meshes, &inputs, &wait](uint64 revision, usize count) {
        renderer::RenderGraphReport report;
        wait(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                  {items.GetData(), count},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs));
    };
    Array<uint8> pixels;
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr uint8 TONEMAPPED_UNIT_COLOR = 188;
    update(1, INSTANCE_COUNT);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(pixels[center] == TONEMAPPED_UNIT_COLOR);
    CHECK(pixels[center + 1] == 0);
    CHECK(CountFailurePixels(pixels) == 0);
    const renderer::RenderGraphItem first = items[0];
    items[0] = items[1];
    items[1] = first;
    update(2, INSTANCE_COUNT);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(pixels[center] == TONEMAPPED_UNIT_COLOR);
    CHECK(pixels[center + 1] == 0);
    // Reverse winding: the intersection remains two-sided.
    fixture.Indices[1] = 2;
    fixture.Indices[2] = 1;
    update(3, INSTANCE_COUNT);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(pixels[center] == TONEMAPPED_UNIT_COLOR);
    // A miss and an empty scene use the authored environment (black by default).
    CHECK(pixels[GetPixel(0, 0)] == 0);
    CHECK(pixels[GetPixel(0, 0) + 1] == 0);
    // Put one triangle behind the near plane and the other beyond the far plane.
    items[0].MeshToWorld.Translation.Z = -1;
    items[1].MeshToWorld.Translation.Z = 1;
    update(4, INSTANCE_COUNT);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(pixels[center] == 0);
    CHECK(pixels[center + 1] == 0);
    CHECK(CountFailurePixels(pixels) == 0);
    update(5, 0);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(pixels[center] == 0);
    CHECK(pixels[center + 1] == 0);
    CHECK(pixels[center + 2] == 0);
    CHECK(CountFailurePixels(pixels) == 0);
}

namespace
{
/// Bilinear radiance of a latitude/longitude sky image toward a unit world direction, with the texel addressing of
/// TryEvaluateAtmosphereSky in scene_shader.slang (longitude wraps, latitude clamps). The image is width texels wide.
math::Vector3 SampleSkyImage(const Array<math::Vector4>& pixels, uint32 width, math::Vector3 directionWorld)
{
    const uint32 height = static_cast<uint32>(pixels.GetSize() / width);
    constexpr float32 TWO_PI = 2 * math::kPiF;
    float32 longitude = std::atan2(directionWorld.Z, directionWorld.X) / TWO_PI;
    longitude -= std::floor(longitude);
    const float32 polar =
        std::atan2(std::sqrt(directionWorld.X * directionWorld.X + directionWorld.Z * directionWorld.Z),
                   directionWorld.Y) /
        math::kPiF;
    const float32 x = longitude * static_cast<float32>(width) - .5F;
    const float32 y = polar * static_cast<float32>(height) - .5F;
    const float32 lowX = std::floor(x);
    const float32 lowY = std::floor(y);
    const uint32 column0 = static_cast<uint32>(static_cast<int32>(lowX) + static_cast<int32>(width)) % width;
    const uint32 column1 = (column0 + 1) % width;
    const uint32 row0 = static_cast<uint32>(math::Clamp(lowY, 0.0F, static_cast<float32>(height - 1)));
    const uint32 row1 = static_cast<uint32>(math::Clamp(lowY + 1, 0.0F, static_cast<float32>(height - 1)));
    const auto load = [&pixels, width](uint32 column, uint32 row) {
        const math::Vector4 value = pixels[static_cast<usize>(row) * width + column];
        return math::Vector3{value.X, value.Y, value.Z};
    };
    const float32 fractionX = x - lowX;
    const float32 fractionY = y - lowY;
    const math::Vector3 top = load(column0, row0) * (1 - fractionX) + load(column1, row0) * fractionX;
    const math::Vector3 bottom = load(column0, row1) * (1 - fractionX) + load(column1, row1) * fractionX;
    return top * (1 - fractionY) + bottom * fractionY;
}
} // namespace

TEST_CASE("A ray template draws a World's Atmosphere sky through EvaluateEnvironment",
          "[render-graph][gpu][simple-compute-template][world-features]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        {LUDUS_RG3_SIMPLE_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY, "rg2_simple_compute_ray_tracing_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    // The template's miss path returns EvaluateEnvironment and nothing calls ApplyAerialPerspective, so reflection
    // kept the sky table only: the build derived the support from the kernel's calls.
    CHECK(programs.HasAtmosphereSky == true);
    CHECK(programs.HasAerialPerspective == false);
    CHECK(packages::rg2_simple_compute_ray_tracing_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                          shaders::renderer_composite::Fragment())
              .HasAtmosphereSky == true);
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [&fixture](rhi::RasterStatus initial) {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    CHECK(fixture.Graph.GetWorldFeatureSupport(renderer::WorldFeature::AtmosphereSky) ==
          renderer::WorldFeatureSupport::Approximated);
    CHECK(fixture.Graph.GetWorldFeatureSupport(renderer::WorldFeature::AerialPerspective) ==
          renderer::WorldFeatureSupport::NotRendered);

    // An empty World under a low Sun: every orthographic camera ray misses and sees the same sky direction.
    renderer::ViewDescription& camera = fixture.Cameras[0];
    camera.OrthographicCamera = true;
    renderer::AtmosphereDescription& atmosphere = camera.Atmosphere;
    atmosphere.IsEnabled = true;
    atmosphere.ShouldLightScene = true;
    constexpr float32 SUN_HORIZONTAL = .8F;
    constexpr float32 SUN_ELEVATION_SINE = .6F;
    constexpr float32 SOLAR_ILLUMINANCE = 3;
    atmosphere.DirectionToSunWorld = {SUN_HORIZONTAL, SUN_ELEVATION_SINE, 0};
    atmosphere.SolarIlluminance = {SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE, SOLAR_ILLUMINANCE};
    renderer::SceneShaderInputs inputs;
    renderer::RenderGraphReport report;
    const auto update = [&fixture, &inputs, &report, &wait](uint64 revision) {
        wait(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                  {},
                                  {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                  revision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report,
                                  &inputs));
    };
    update(1);
    // The sky is drawn; the haze is the one feature this graph leaves out.
    CHECK(report.UnrenderedWorldFeatures == renderer::GetWorldFeatureBit(renderer::WorldFeature::AerialPerspective));
    Array<uint8> pixels;
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    CHECK(CountFailurePixels(pixels) == 0);

    // The CPU sky the renderer resolved for this camera, toward the kernel's camera-ray direction.
    Array<math::Vector4> sky;
    REQUIRE(sky.TryResize(usize{LUDUS_ATMOSPHERE_SKY_TABLE_WIDTH} * LUDUS_ATMOSPHERE_SKY_TABLE_HEIGHT) == true);
    math::Vector3 sunIlluminance;
    REQUIRE(renderer::ResolveAtmosphereEnvironment(atmosphere,
                                                   camera.CameraPosition,
                                                   LUDUS_ATMOSPHERE_SKY_TABLE_WIDTH,
                                                   LUDUS_ATMOSPHERE_SKY_TABLE_HEIGHT,
                                                   {sky.GetData(), sky.GetSize()},
                                                   sunIlluminance) == renderer::AtmosphereEnvironmentStatus::Ready);
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(camera.WorldToClip, clipToWorld) == math::MathStatus::Success);
    const math::Vector4 nearWorld = clipToWorld * math::Vector4{0, 0, 0, 1};
    const math::Vector4 farWorld = clipToWorld * math::Vector4{0, 0, 1, 1};
    math::Vector3 directionWorld;
    REQUIRE(math::TryNormalize(math::Vector3{farWorld.X, farWorld.Y, farWorld.Z} / farWorld.W -
                                   math::Vector3{nearWorld.X, nearWorld.Y, nearWorld.Z} / nearWorld.W,
                               directionWorld) == math::MathStatus::Success);
    const math::Vector3 expected = SampleSkyImage(sky, LUDUS_ATMOSPHERE_SKY_TABLE_WIDTH, directionWorld);
    REQUIRE(expected.Z > 0);
    for (const usize pixel : {GetPixel(0, 0), GetPixel(WIDTH / 2, HEIGHT / 2), GetPixel(WIDTH - 1, HEIGHT - 1)})
    {
        const math::Vector3 drawn{DecodeToneMapped(pixels[pixel]),
                                  DecodeToneMapped(pixels[pixel + 1]),
                                  DecodeToneMapped(pixels[pixel + 2])};
        // RGBA8 quantization of the tone-mapped value, and float32 lookups on the GPU.
        constexpr float32 RELATIVE_TOLERANCE = .04F;
        constexpr float32 ABSOLUTE_TOLERANCE = .004F;
        INFO("pixel " << pixel << " drawn " << drawn.X << ", " << drawn.Y << ", " << drawn.Z << " expected "
                      << expected.X << ", " << expected.Y << ", " << expected.Z);
        CHECK(std::abs(drawn.X - expected.X) <= ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.X);
        CHECK(std::abs(drawn.Y - expected.Y) <= ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.Y);
        CHECK(std::abs(drawn.Z - expected.Z) <= ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.Z);
    }
    // Clouds are a raster-only feature. They leave this ray graph drawable and its sky intact.
    const Array<uint8> clearPixels = Move(pixels);
    atmosphere.Clouds.IsEnabled = true;
    update(2);
    CHECK(fixture.Graph.GetReport().IsReady == true);
    CHECK(report.UnrenderedWorldFeatures == (renderer::GetWorldFeatureBit(renderer::WorldFeature::AerialPerspective) |
                                             renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer)));
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    REQUIRE(pixels.GetSize() == clearPixels.GetSize());
    for (const usize pixel : {GetPixel(0, 0), GetPixel(WIDTH / 2, HEIGHT / 2), GetPixel(WIDTH - 1, HEIGHT - 1)})
    {
        CHECK(pixels[pixel] == clearPixels[pixel]);
        CHECK(pixels[pixel + 1] == clearPixels[pixel + 1]);
        CHECK(pixels[pixel + 2] == clearPixels[pixel + 2]);
    }
    // Disabling the Atmosphere prepares the scene again with the World environment, black by default.
    atmosphere.IsEnabled = false;
    update(3);
    CHECK(report.UnrenderedWorldFeatures == 0);
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(pixels[center] == 0);
    CHECK(pixels[center + 2] == 0);
}

TEST_CASE("The compute ray-tracing template matches a single-pass direct-lighting reference",
          "[render-graph][gpu][compute-ray-tracing][template]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY, "rg2_compute_ray_tracing_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    CheckSameStage(programs.RayCompute,
                   packages::rg2_compute_ray_tracing_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                            shaders::renderer_composite::Fragment())
                       .RayCompute);
    REQUIRE(programs.HasPersistentRayBuffers == true);
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == true);
    // The primary-hits and shade scene compute passes; Accumulate and ToneMap fuse into shade.
    constexpr usize PASS_COUNT = 2;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    REQUIRE(plan.Passes[0].Program == format::Technique::RayTracing);
    REQUIRE(plan.Passes[1].Program == format::Technique::RayTracing);
    CHECK(plan.Passes[0].AccumulationSamples == 0);
    CHECK(plan.Passes[1].AccumulationSamples > 0);
    CHECK(plan.Passes[1].ToneMappingExposure == 1);
    uint32 hits = 0;
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        hits = plan.Resources[resource].Kind == format::Aspect::Buffer ? resource : hits;
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    constexpr uint32 HIT_RECORD_BYTES = 32;
    REQUIRE(plan.Resources[hits].BytesPerPixel == HIT_RECORD_BYTES);

    const core::UniquePtr<renderer::RenderGraphPackage> referencePackage =
        LoadPackage({LUDUS_RG3_DIRECT_LIGHTING_REFERENCE_DIRECTORY, "rg2_direct_lighting_reference.lurgrt"});
    const renderer::RenderGraphPlan referencePlan = referencePackage->GetPlan();
    const renderer::RenderGraphPrograms referencePrograms =
        referencePackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(referencePlan.Passes.GetSize() == 1);
    uint32 referenceOutput = 0;
    for (uint32 resource = 0; resource < referencePlan.Resources.GetSize(); ++resource)
    {
        referenceOutput = referencePlan.Resources[resource].IsExported == 1 ? resource : referenceOutput;
    }

    renderer::RenderGraph reference;
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const auto wait = [](renderer::RenderGraph& inoutGraph, rhi::RasterStatus initial) {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = inoutGraph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(fixture.Graph, fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    wait(reference, reference.Initialize(fixture.Device, referencePlan, referencePrograms, nullptr, WIDTH, HEIGHT));
    const CornellBox room;
    const auto update = [&room, &wait](renderer::RenderGraph& inoutGraph, uint64 revision) {
        renderer::RenderGraphReport report;
        wait(inoutGraph,
             inoutGraph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                               {room.Items.GetData(), room.Items.GetSize()},
                               {room.Cameras.GetData(), room.Cameras.GetSize()},
                               revision,
                               renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                               report,
                               &room.Inputs,
                               revision));
    };
    update(fixture.Graph, 1);
    update(reference, 1);

    // Both graphs accumulate a running mean; compare after the same number of samples.
    constexpr usize FRAME_COUNT = 64;
    Array<uint8> pixels;
    Array<uint8> referencePixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, output, {}, pixels);
        RenderExport(reference, fixture, referenceOutput, {}, referencePixels);
        // Invalid hit records, exhausted budgets and failed queries would show magenta.
        REQUIRE(CountFailurePixels(pixels) == 0);
        REQUIRE(CountFailurePixels(referencePixels) == 0);
    }
    const math::Vector3 mean = ComputeMeanRadiance(pixels);
    const math::Vector3 referenceMean = ComputeMeanRadiance(referencePixels);
    INFO("template mean=" << mean.X << ',' << mean.Y << ',' << mean.Z << ", reference mean=" << referenceMean.X << ','
                          << referenceMean.Y << ',' << referenceMean.Z);
    // The room is lit: the back wall at the center is white, the left wall red and the right wall green.
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const usize left = GetPixel(WIDTH / 2 - WIDTH * 3 / 10, HEIGHT / 2);
    const usize right = GetPixel(WIDTH / 2 + WIDTH * 3 / 10, HEIGHT / 2);
    CHECK(pixels[center] > 0);
    CHECK(pixels[left] > pixels[left + 1]);
    CHECK(pixels[right + 1] > pixels[right]);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    CHECK(mean.X > MINIMUM_MEAN_RADIANCE);
    // Both estimate emission plus one shadowed light sample per pixel and frame. The reference draws
    // jitter, light selection and light shape from its automatic stream in the order of the
    // template's explicit ranges ([0, 2), then [2, 6)), so each sample sees the same random values:
    // on Metal the two images are byte-identical. The tolerances allow other backends to contract
    // floating-point operations differently in the two kernels. A 2% mean difference also exceeds
    // the Monte Carlo error of 64 samples per pixel over this image.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CHECK(math::Abs(mean.X - referenceMean.X) < RELATIVE_MEAN_TOLERANCE * referenceMean.X);
    CHECK(math::Abs(mean.Y - referenceMean.Y) < RELATIVE_MEAN_TOLERANCE * referenceMean.Y);
    CHECK(math::Abs(mean.Z - referenceMean.Z) < RELATIVE_MEAN_TOLERANCE * referenceMean.Z);
    constexpr uint8 CHANNEL_TOLERANCE = 2;
    usize differingPixels = 0;
    for (usize address = 0; address < pixels.GetSize(); address += 4)
    {
        bool isDifferent = false;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const uint8 high = math::Max(pixels[address + channel], referencePixels[address + channel]);
            const uint8 low = math::Min(pixels[address + channel], referencePixels[address + channel]);
            isDifferent = isDifferent == true || high - low > CHANNEL_TOLERANCE;
        }
        differingPixels += isDifferent == true ? 1 : 0;
    }
    // At most one pixel in a thousand, for shadow rays that graze an edge differently.
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    CHECK(differingPixels <= static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);

    // A resize replaces the hits buffer with a zeroed one sized for the new extent. The first
    // samples after it must not read a stale or unwritten record.
    constexpr uint32 RESIZED_WIDTH = WIDTH * 2;
    constexpr uint32 RESIZED_HEIGHT = HEIGHT * 2;
    REQUIRE(fixture.Graph.Resize(RESIZED_WIDTH, RESIZED_HEIGHT) == rhi::RasterStatus::Pending);
    update(fixture.Graph, 1);
    format::Resource description{};
    REQUIRE(fixture.Graph.GetResourceDescription(hits, description) == true);
    CHECK(description.Width == RESIZED_WIDTH * RESIZED_HEIGHT * HIT_RECORD_BYTES);
    constexpr usize RESIZED_FRAME_COUNT = 4;
    for (usize frame = 0; frame < RESIZED_FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, output, {RESIZED_WIDTH, RESIZED_HEIGHT}, pixels);
        INFO("frame " << frame << " after resize");
        CHECK(CountFailurePixels(pixels) == 0);
        CHECK(ComputeMeanRadiance(pixels).X > MINIMUM_MEAN_RADIANCE);
    }
}

namespace
{
constexpr uint64 TRAVERSAL_TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
/// The room plus smaller copies of it inside, which add occluders and deepen the BVH.
constexpr usize TRAVERSAL_ITEM_COUNT = 3;
/// Uniform scale and World translations of the nested copies.
constexpr float32 TRAVERSAL_BLOCK_SCALE = .3F;
constexpr StaticArray<math::Vector3, TRAVERSAL_ITEM_COUNT - 1> TRAVERSAL_BLOCK_OFFSETS_WORLD{{
    {-.45F, -.65F, -.2F},
    {.4F, -.55F, .25F},
}};

/// Poll one graph operation until it is ready.
void WaitForGraph(renderer::RenderGraph& inoutGraph, rhi::RasterStatus initial)
{
    rhi::RasterStatus status = initial;
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TRAVERSAL_TIMEOUT)
    {
        status = inoutGraph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

TEST_CASE("Secondary ray starter displays the rasterized geometric normal without lighting",
          "[render-graph][gpu][secondary-ray-starter]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SECONDARY_RAY_STARTER_DIRECTORY, "rg2_secondary_ray_starter.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[1].Visibility == plan.Passes[0].Color);
    REQUIRE(plan.Passes[1].VisibilityDepth == plan.Passes[0].Depth);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    WaitForGraph(fixture.Graph, fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::SceneShaderInputs inputs;
    inputs.Environment = {1, 1, 1};
    renderer::RenderGraphReport report;
    WaitForGraph(fixture.Graph,
                 fixture.Graph.Update({fixture.Meshes.GetData(), 1},
                                      {fixture.Items.GetData(), 1},
                                      {fixture.Cameras.GetData(), 1},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report,
                                      &inputs,
                                      1));
    ReadGraphFrame(fixture, plan.Passes[1].Color);
    // Triangle zero has black RGB in the raw visibility attachment. Its +Z normal must be visible.
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] == 128);
    CHECK(fixture.Pixels[center + 1] == 128);
    CHECK(fixture.Pixels[center + 2] == 255);
    CHECK(fixture.Pixels[0] == 0);
    CHECK(fixture.Pixels[1] == 0);
    CHECK(fixture.Pixels[2] == 0);
}

TEST_CASE("Opaque material resolve shades the raster surface without ray features",
          "[render-graph][gpu][opaque-material-resolve]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_DIRECTORY, "rg2_opaque_material_resolve.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[1].Visibility == plan.Passes[0].Color);
    REQUIRE(plan.Passes[1].VisibilityDepth == plan.Passes[0].Depth);
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    WaitForGraph(fixture.Graph, fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    // Face the orthographic camera at the near plane and the light travelling along +Z.
    fixture.Indices[1] = 2;
    fixture.Indices[2] = 1;
    fixture.Cameras[0].OrthographicCamera = true;
    uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    material.Emission = {0, .5F, 0};
    material.IsEmissionTwoSided = true;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    inputs.Environment = {0, 0, 1};
    const auto render = [&](uint64 revision) {
        renderer::RenderGraphReport report;
        WaitForGraph(fixture.Graph,
                     fixture.Graph.Update({fixture.Meshes.GetData(), 1},
                                          {fixture.Items.GetData(), 1},
                                          {fixture.Cameras.GetData(), 1},
                                          revision,
                                          renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                          report,
                                          &inputs,
                                          revision));
        ReadGraphFrame(fixture, plan.Passes[1].Color);
    };
    render(1);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK(fixture.Pixels[center] == 0);
    CHECK(fixture.Pixels[center + 1] == 128);
    CHECK(fixture.Pixels[center + 2] == 0);
    CHECK(fixture.Pixels[GetPixel(0, 0) + 2] == 255);
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Color = {1, 0, 0};
    light.Direction = {0, 0, 1};
    inputs.Lights = {&light, 1};
    render(2);
    CHECK(fixture.Pixels[center] > 0);
    CHECK(fixture.Pixels[center + 1] == 128);
    CHECK(fixture.Pixels[center + 2] == 0);
}

/// Initialize a graph from a decoded package, submit the World and return its exported resource.
uint32 PrepareRoomGraph(renderer::RenderGraph& inoutGraph,
                        const GraphGpuFixture& fixture,
                        const renderer::RenderGraphPackage& package,
                        const CornellBox& room,
                        const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT>& items,
                        usize itemCount)
{
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs =
        package.GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    WaitForGraph(inoutGraph, inoutGraph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    renderer::RenderGraphReport report;
    constexpr uint64 REVISION = 1;
    WaitForGraph(inoutGraph,
                 inoutGraph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                   {items.GetData(), itemCount},
                                   {room.Cameras.GetData(), room.Cameras.GetSize()},
                                   REVISION,
                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                   report,
                                   &room.Inputs,
                                   REVISION));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    return output;
}

/// The room's item followed by its nested copies.
StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> MakeTraversalItems(const CornellBox& room)
{
    StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items{};
    items[0] = room.Items[0];
    for (usize block = 1; block < TRAVERSAL_ITEM_COUNT; ++block)
    {
        items[block] = room.Items[0];
        items[block].SourceId = block + 1;
        items[block].MeshToWorld.Columns[0] = {TRAVERSAL_BLOCK_SCALE, 0, 0};
        items[block].MeshToWorld.Columns[1] = {0, TRAVERSAL_BLOCK_SCALE, 0};
        items[block].MeshToWorld.Columns[2] = {0, 0, TRAVERSAL_BLOCK_SCALE};
        items[block].MeshToWorld.Translation = TRAVERSAL_BLOCK_OFFSETS_WORLD[block - 1];
    }
    return items;
}

/// Pixels of two equally sized RGBA8 images with an RGB byte difference above channelTolerance.
usize CountDifferentPixels(const Array<uint8>& left, const Array<uint8>& right, uint8 channelTolerance)
{
    usize count = 0;
    for (usize address = 0; address + 3 < left.GetSize(); address += 4)
    {
        bool isDifferent = false;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const uint8 high = math::Max(left[address + channel], right[address + channel]);
            const uint8 low = math::Min(left[address + channel], right[address + channel]);
            isDifferent = isDifferent == true || high - low > channelTolerance;
        }
        count += isDifferent == true ? 1 : 0;
    }
    return count;
}
} // namespace

TEST_CASE("Compute BVH traversal reports the same hits and visibility as the other strategies",
          "[render-graph][gpu][ray-traversal]")
{
    bool shouldCompareNative = false;
    SECTION("triangle loop without requested ray features") {}
    SECTION("native ray queries")
    {
        shouldCompareNative = true;
    }
    GraphGpuFixture fixture(false, shouldCompareNative);
    const core::UniquePtr<renderer::RenderGraphPackage> bvhPackage =
        LoadPackage({LUDUS_RG3_TRAVERSAL_PARITY_COMPUTEBVH_DIRECTORY, "rg2_traversal_parity_computebvh.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> baselinePackage =
        LoadPackage(shouldCompareNative == true ? PackageLocation{LUDUS_RG3_TRAVERSAL_PARITY_NATIVE_DIRECTORY,
                                                                  "rg2_traversal_parity_native.lurgrt"}
                                                : PackageLocation{LUDUS_RG3_TRAVERSAL_PARITY_TRIANGLELOOP_DIRECTORY,
                                                                  "rg2_traversal_parity_triangleloop.lurgrt"});
    REQUIRE(bvhPackage->GetPlan().Passes[0].Traversal == format::RayTraversal::ComputeBvh);
    CHECK(baselinePackage->GetPlan().Passes[0].Traversal ==
          (shouldCompareNative == true ? format::RayTraversal::NativeQuery : format::RayTraversal::TriangleLoop));
    CHECK(renderer::RequiresHardwareRayTracing(bvhPackage->GetPlan()) == false);
    const renderer::RenderGraphPrograms bvhPrograms =
        bvhPackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    for (const rhi::RasterBinding& binding : bvhPrograms.RayCompute.Bindings)
    {
        CHECK(binding.Kind != rhi::RasterBindingKind::RayScene);
    }

    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    usize itemCount = TRAVERSAL_ITEM_COUNT;
    SECTION("room with nested blocks") {}
    SECTION("empty World")
    {
        itemCount = 0;
    }
    renderer::RenderGraph baseline;
    const uint32 bvhOutput = PrepareRoomGraph(fixture.Graph, fixture, *bvhPackage, room, items, itemCount);
    const uint32 baselineOutput = PrepareRoomGraph(baseline, fixture, *baselinePackage, room, items, itemCount);
    Array<uint8> pixels;
    Array<uint8> baselinePixels;
    RenderExport(fixture.Graph, fixture, bvhOutput, {}, pixels);
    RenderExport(baseline, fixture, baselineOutput, {}, baselinePixels);
    REQUIRE(pixels.GetSize() == baselinePixels.GetSize());
    // Failed queries, exhausted budgets and traversal stack overflow show magenta.
    REQUIRE(CountFailurePixels(pixels) == 0);
    REQUIRE(CountFailurePixels(baselinePixels) == 0);
    constexpr uint8 VISIBLE_LEVEL = 255;
    constexpr uint8 OCCLUDED_LEVEL = 128;
    usize primaryHits = 0;
    usize secondaryHits = 0;
    usize visible = 0;
    usize occluded = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        primaryHits += pixels[address] != 0 ? 1 : 0;
        secondaryHits += pixels[address + 1] != 0 ? 1 : 0;
        visible += pixels[address] != 0 && pixels[address + 2] == VISIBLE_LEVEL ? 1 : 0;
        occluded += pixels[address] != 0 && pixels[address + 2] == OCCLUDED_LEVEL ? 1 : 0;
    }
    // Query outcomes are encoded exactly, so any byte difference is a different hit or visibility.
    const usize differences = CountDifferentPixels(pixels, baselinePixels, 0);
    INFO("primary hits=" << primaryHits << ", secondary hits=" << secondaryHits << ", visible=" << visible
                         << ", occluded=" << occluded << ", different pixels=" << differences);
    if (itemCount == 0)
    {
        CHECK(primaryHits == 0);
        CHECK(differences == 0);
        return;
    }
    // The fixture exercises surface hits, occluded and unoccluded shadow rays.
    const usize pixelCount = pixels.GetSize() / 4;
    CHECK(primaryHits > pixelCount / 2);
    CHECK(secondaryHits > 0);
    CHECK(visible > 0);
    CHECK(occluded > 0);
    // Watertight, Moller-Trumbore and hardware intersection can differ only where a query grazes an
    // edge or ties two triangles; allow one pixel in a thousand for those.
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    CHECK(differences <= static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);
}

TEST_CASE("LUSL scene-interface callbacks report the same query outcomes as their Slang originals",
          "[render-graph][gpu][ray-traversal]")
{
    // rg2_traversal_parity_lusl ports the traversal parity callbacks to LUSL against the scene
    // public imports checked against Slang reflection (scene_shader.luslh, scene_payload.luslh). Both
    // packages use the triangle loop, so every encoded hit and visibility outcome must agree.
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage =
        LoadPackage({LUDUS_RG3_TRAVERSAL_PARITY_TRIANGLELOOP_DIRECTORY, "rg2_traversal_parity_triangleloop.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        LoadPackage({LUDUS_RG3_TRAVERSAL_PARITY_LUSL_DIRECTORY, "rg2_traversal_parity_lusl.lurgrt"});
    REQUIRE(luslPackage->GetPlan().Passes[0].Traversal == format::RayTraversal::TriangleLoop);
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph slangGraph;
    const uint32 luslOutput = PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT);
    const uint32 slangOutput = PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT);
    Array<uint8> lusl;
    Array<uint8> slang;
    RenderExport(fixture.Graph, fixture, luslOutput, {}, lusl);
    RenderExport(slangGraph, fixture, slangOutput, {}, slang);
    REQUIRE(lusl.GetSize() == slang.GetSize());
    REQUIRE(CountFailurePixels(lusl) == 0);
    CHECK(CountDifferentPixels(lusl, slang, 0) == 0);
    usize primaryHits = 0;
    usize secondaryHits = 0;
    for (usize address = 0; address + 3 < lusl.GetSize(); address += 4)
    {
        primaryHits += lusl[address] != 0 ? 1 : 0;
        secondaryHits += lusl[address + 1] != 0 ? 1 : 0;
    }
    // Hits, secondary hits and both visibility outcomes appear, so equality covers each query.
    CHECK(primaryHits > lusl.GetSize() / 8);
    CHECK(secondaryHits > 0);
}

TEST_CASE("Query providers bound at build time report the same outcomes as the traversals they wrap",
          "[render-graph][gpu][ray-traversal]")
{
    // rg2_query_providers binds two TriangleQueries providers to one SceneTraversal query slot. The
    // offline build lowers each choice into a generated LUSL entry, which the pass runs as its Custom
    // traversal. Each provider calls one engine traversal, so its encoded hits and visibility must
    // equal that traversal's package over the same rays.
    PackageLocation provider{LUDUS_RG3_QUERY_PROVIDERS_PROVIDERDEFAULT_DIRECTORY,
                             "rg2_query_providers_providerdefault.lurgrt"};
    PackageLocation control{LUDUS_RG3_QUERY_PROVIDERS_TRIANGLELOOP_DIRECTORY,
                            "rg2_query_providers_triangleloop.lurgrt"};
    format::RayTraversal controlTraversal = format::RayTraversal::TriangleLoop;
    SECTION("slot default: the triangle loop provider") {}
    SECTION("explicit choice: the BVH provider")
    {
        provider = {LUDUS_RG3_QUERY_PROVIDERS_PROVIDERBVH_DIRECTORY, "rg2_query_providers_providerbvh.lurgrt"};
        control = {LUDUS_RG3_QUERY_PROVIDERS_COMPUTEBVH_DIRECTORY, "rg2_query_providers_computebvh.lurgrt"};
        controlTraversal = format::RayTraversal::ComputeBvh;
    }
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> providerPackage = LoadPackage(provider);
    const core::UniquePtr<renderer::RenderGraphPackage> controlPackage = LoadPackage(control);
    REQUIRE(providerPackage->GetPlan().Passes[0].Traversal == format::RayTraversal::Custom);
    REQUIRE(controlPackage->GetPlan().Passes[0].Traversal == controlTraversal);
    CHECK(renderer::RequiresHardwareRayTracing(providerPackage->GetPlan()) == false);

    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph controlGraph;
    const uint32 providerOutput =
        PrepareRoomGraph(fixture.Graph, fixture, *providerPackage, room, items, TRAVERSAL_ITEM_COUNT);
    const uint32 controlOutput =
        PrepareRoomGraph(controlGraph, fixture, *controlPackage, room, items, TRAVERSAL_ITEM_COUNT);
    Array<uint8> providerPixels;
    Array<uint8> controlPixels;
    RenderExport(fixture.Graph, fixture, providerOutput, {}, providerPixels);
    RenderExport(controlGraph, fixture, controlOutput, {}, controlPixels);
    REQUIRE(providerPixels.GetSize() == controlPixels.GetSize());
    // Custom traversal validation shows a rejected provider hit as magenta.
    REQUIRE(CountFailurePixels(providerPixels) == 0);
    REQUIRE(CountFailurePixels(controlPixels) == 0);
    constexpr uint8 VISIBLE_LEVEL = 255;
    constexpr uint8 OCCLUDED_LEVEL = 128;
    usize primaryHits = 0;
    usize secondaryHits = 0;
    usize visible = 0;
    usize occluded = 0;
    for (usize address = 0; address + 3 < providerPixels.GetSize(); address += 4)
    {
        primaryHits += providerPixels[address] != 0 ? 1 : 0;
        secondaryHits += providerPixels[address + 1] != 0 ? 1 : 0;
        visible += providerPixels[address] != 0 && providerPixels[address + 2] == VISIBLE_LEVEL ? 1 : 0;
        occluded += providerPixels[address] != 0 && providerPixels[address + 2] == OCCLUDED_LEVEL ? 1 : 0;
    }
    const usize differences = CountDifferentPixels(providerPixels, controlPixels, 0);
    INFO("primary hits=" << primaryHits << ", secondary hits=" << secondaryHits << ", visible=" << visible
                         << ", occluded=" << occluded << ", different pixels=" << differences);
    // Both closest and opaque queries run: surface hits, secondary hits and both visibility outcomes.
    CHECK(primaryHits > providerPixels.GetSize() / 8);
    CHECK(secondaryHits > 0);
    CHECK(visible > 0);
    CHECK(occluded > 0);
    // A provider calls the same engine query as its control, so every encoded outcome is identical.
    CHECK(differences == 0);
}

#if defined(LUDUS_RG3_TRAVERSAL_PARITY_LUSL_NATIVE_DIRECTORY)
TEST_CASE("LUSL keeps a native Metal ray-query helper out of line", "[render-graph][gpu][ray-traversal]")
{
    GraphGpuFixture fixture(false, true);
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        LoadPackage({LUDUS_RG3_TRAVERSAL_PARITY_LUSL_NATIVE_DIRECTORY, "rg2_traversal_parity_lusl_native.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage =
        LoadPackage({LUDUS_RG3_TRAVERSAL_PARITY_NATIVE_DIRECTORY, "rg2_traversal_parity_native.lurgrt"});
    REQUIRE(luslPackage->GetPlan().Passes[0].Traversal == format::RayTraversal::NativeQuery);
    const renderer::RenderGraphPrograms programs =
        luslPackage->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const std::string_view msl = programs.RayCompute.Artifact.Msl;
    const usize helper = msl.find("TraceSecondary");
    REQUIRE(helper != std::string_view::npos);
    const usize signature = msl.rfind('\n', helper);
    REQUIRE(signature != std::string_view::npos);
    CHECK(msl.substr(0, signature).ends_with("__attribute__((noinline))"));
    REQUIRE(msl.find("raytracing::intersection_query<") != std::string_view::npos);

    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph slangGraph;
    const uint32 luslOutput = PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT);
    const uint32 slangOutput = PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT);
    Array<uint8> lusl;
    Array<uint8> slang;
    RenderExport(fixture.Graph, fixture, luslOutput, {}, lusl);
    RenderExport(slangGraph, fixture, slangOutput, {}, slang);
    REQUIRE(lusl.GetSize() == slang.GetSize());
    CHECK(CountFailurePixels(lusl) == 0);
    CHECK(CountDifferentPixels(lusl, slang, 0) == 0);
}
#endif

TEST_CASE("Compute BVH hits on the edge opposite a triangle's first corner reload as valid surface points",
          "[render-graph][gpu][ray-traversal]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_BVH_EDGE_BARYCENTRICS_DIRECTORY, "rg2_bvh_edge_barycentrics.lurgrt"});
    REQUIRE(package->GetPlan().Passes[0].Traversal == format::RayTraversal::ComputeBvh);
    // Both triangles name the diagonal (1, 0, 0)-(0, 1, 0) as their second and third corners, so its hits have a zero
    // first barycentric and the other two must sum to one. Irregular first corners keep the watertight test's
    // determinant off powers of two; correctly rounded float32 quotients then exceed one for about 0.7% of the rays.
    constexpr usize EDGE_QUAD_CORNER_COUNT = 4;
    constexpr usize EDGE_QUAD_INDEX_COUNT = 6;
    constexpr usize EDGE_QUAD_TRIANGLE_COUNT = 2;
    StaticArray<math::Vector3, EDGE_QUAD_CORNER_COUNT> positions{
        {{-.15F, -.4F, 0}, {1, 0, 0}, {1.3F, .9F, 0}, {0, 1, 0}}};
    StaticArray<uint32, EDGE_QUAD_INDEX_COUNT> indices{{0, 1, 3, 2, 3, 1}};
    CornellBox room;
    room.Meshes[0].Geometry = {positions.GetData(), positions.GetSize(), indices.GetData(), indices.GetSize()};
    room.Meshes[0].MaterialSlots = {room.Slots.GetData(), EDGE_QUAD_TRIANGLE_COUNT};
    const uint32 output = PrepareRoomGraph(fixture.Graph, fixture, *package, room, MakeTraversalItems(room), 1);
    Array<uint8> pixels;
    RenderExport(fixture.Graph, fixture, output, {}, pixels);
    REQUIRE(CountFailurePixels(pixels) == 0);
    usize misses = 0;
    usize rejectedHits = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        misses += pixels[address] == 0 ? 1 : 0;
        rejectedHits += pixels[address] != 0 && pixels[address + 1] == 0 ? 1 : 0;
    }
    CHECK(misses == 0);
    CHECK(rejectedHits == 0);
}

TEST_CASE("The compute ray-tracing template runs its ComputeBvh configuration without native rays",
          "[render-graph][gpu][compute-ray-tracing][template][ray-traversal]")
{
    bool shouldCompareNative = false;
    SECTION("without requested ray features") {}
    SECTION("against the native default configuration")
    {
        shouldCompareNative = true;
    }
    GraphGpuFixture fixture(false, shouldCompareNative);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        {LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_TEMPLATE_DIRECTORY, "rg2_compute_ray_tracing_bvh_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);
    constexpr usize PASS_COUNT = 2;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        CHECK(plan.Passes[index].Traversal == format::RayTraversal::ComputeBvh);
    }
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    for (const rhi::RasterBinding& binding : programs.RayCompute.Bindings)
    {
        CHECK(binding.Kind != rhi::RasterBindingKind::RayScene);
    }
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    const uint32 output = PrepareRoomGraph(fixture.Graph, fixture, *package, room, items, 1);
    constexpr usize FRAME_COUNT = 64;
    Array<uint8> pixels;
    if (shouldCompareNative == false)
    {
        for (usize frame = 0; frame < FRAME_COUNT; ++frame)
        {
            RenderExport(fixture.Graph, fixture, output, {}, pixels);
            REQUIRE(CountFailurePixels(pixels) == 0);
        }
        // The room is lit: the back wall at the center is white, the left wall red and the right wall green.
        const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
        const usize left = GetPixel(WIDTH / 2 - WIDTH * 3 / 10, HEIGHT / 2);
        const usize right = GetPixel(WIDTH / 2 + WIDTH * 3 / 10, HEIGHT / 2);
        CHECK(pixels[center] > 0);
        CHECK(pixels[left] > pixels[left + 1]);
        CHECK(pixels[right + 1] > pixels[right]);
        return;
    }
    const core::UniquePtr<renderer::RenderGraphPackage> nativePackage =
        LoadPackage({LUDUS_RG3_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY, "rg2_compute_ray_tracing_template.lurgrt"});
    REQUIRE(renderer::RequiresHardwareRayTracing(nativePackage->GetPlan()) == true);
    renderer::RenderGraph native;
    const uint32 nativeOutput = PrepareRoomGraph(native, fixture, *nativePackage, room, items, 1);
    Array<uint8> nativePixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, output, {}, pixels);
        RenderExport(native, fixture, nativeOutput, {}, nativePixels);
        REQUIRE(CountFailurePixels(pixels) == 0);
        REQUIRE(CountFailurePixels(nativePixels) == 0);
    }
    // Both configurations draw the same random values; only the traversal differs, so the
    // accumulated images agree except where a shadow ray grazes an edge differently.
    const math::Vector3 mean = ComputeMeanRadiance(pixels);
    const math::Vector3 nativeMean = ComputeMeanRadiance(nativePixels);
    INFO("ComputeBvh mean=" << mean.X << ',' << mean.Y << ',' << mean.Z << ", native mean=" << nativeMean.X << ','
                            << nativeMean.Y << ',' << nativeMean.Z);
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CHECK(math::Abs(mean.X - nativeMean.X) < RELATIVE_MEAN_TOLERANCE * nativeMean.X);
    CHECK(math::Abs(mean.Y - nativeMean.Y) < RELATIVE_MEAN_TOLERANCE * nativeMean.Y);
    CHECK(math::Abs(mean.Z - nativeMean.Z) < RELATIVE_MEAN_TOLERANCE * nativeMean.Z);
    // Hardware and watertight barycentrics differ in their last bits, so shading may differ by a byte.
    constexpr uint8 CHANNEL_TOLERANCE = 2;
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    CHECK(CountDifferentPixels(pixels, nativePixels, CHANNEL_TOLERANCE) <=
          static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);
}

namespace
{
/// FNV-1a 64-bit hash of a rendered pixel buffer for differential parity reporting.
uint64 HashRenderedPixels(const Array<uint8>& pixels) noexcept
{
    constexpr uint64 FNV_OFFSET_BASIS = 14695981039346656037ULL;
    constexpr uint64 FNV_PRIME = 1099511628211ULL;
    uint64 hash = FNV_OFFSET_BASIS;
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        hash ^= static_cast<uint64>(pixels[index]);
        hash *= FNV_PRIME;
    }
    return hash;
}
} // namespace

TEST_CASE("LUSL compute ray-tracing template matches its Slang original",
          "[render-graph][gpu][compute-ray-tracing][template][lusl-parity]")
{
    bool isNativeTraversal = false;
    SECTION("ComputeBvh") {}
    SECTION("NativeQuery")
    {
        isNativeTraversal = true;
    }
    const bool isBenchmark = testing::IsRecipeBenchmark();
    constexpr uint64 BENCHMARK_RESOURCE_BYTES = uint64{512} * 1024 * 1024;
    GraphGpuFixture fixture(isBenchmark, isNativeTraversal, isBenchmark == true ? BENCHMARK_RESOURCE_BYTES : 0);
    const PackageLocation luslLocation = isNativeTraversal == true
                                             ? PackageLocation{LUDUS_RG3_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY,
                                                               "rg2_compute_ray_tracing_template.lurgrt"}
                                             : PackageLocation{LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_TEMPLATE_DIRECTORY,
                                                               "rg2_compute_ray_tracing_bvh_template.lurgrt"};
    const PackageLocation slangLocation =
        isNativeTraversal == true ? PackageLocation{LUDUS_RG3_COMPUTE_RAY_TRACING_SLANG_ORACLE_DIRECTORY,
                                                    "rg2_compute_ray_tracing_slang_oracle.lurgrt"}
                                  : PackageLocation{LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_SLANG_ORACLE_DIRECTORY,
                                                    "rg2_compute_ray_tracing_bvh_slang_oracle.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage = LoadPackage(slangLocation);
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        testing::IsRecipeAbControl() == true ? LoadPackage(slangLocation) : LoadPackage(luslLocation);
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph slangGraph;
    const uint32 luslOutput = PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT);
    const uint32 slangOutput = PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT);
    constexpr usize FRAME_COUNT = 64;
    Array<uint8> luslPixels;
    Array<uint8> slangPixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, luslOutput, {}, luslPixels);
        RenderExport(slangGraph, fixture, slangOutput, {}, slangPixels);
        REQUIRE(CountFailurePixels(luslPixels) == 0);
        REQUIRE(CountFailurePixels(slangPixels) == 0);
    }
    const uint64 luslHash = HashRenderedPixels(luslPixels);
    const uint64 slangHash = HashRenderedPixels(slangPixels);
    INFO("compute_ray_tracing " << (isNativeTraversal == true ? "NativeQuery" : "ComputeBvh") << " lusl_hash=0x"
                                << std::hex << luslHash << " slang_hash=0x" << slangHash << std::dec);
    REQUIRE(luslPixels.GetSize() == slangPixels.GetSize());
    CHECK(CountDifferentPixels(luslPixels, slangPixels, 0) == 0);
    CHECK(luslHash == slangHash);
    if (isBenchmark == true)
    {
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        WaitForGraph(fixture.Graph, fixture.Graph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        WaitForGraph(slangGraph, slangGraph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        const char* label = isNativeTraversal == true ? "compute_ray_tracing_native" : "compute_ray_tracing_bvh";
        testing::RunRecipeAbTiming(fixture.Device,
                                   label,
                                   BENCHMARK_WIDTH,
                                   BENCHMARK_HEIGHT,
                                   [&fixture, &slangGraph](usize variant) {
                                       renderer::RenderGraph& graph =
                                           variant == testing::RECIPE_AB_SLANG ? slangGraph : fixture.Graph;
                                       RenderFrame(graph, fixture, {BENCHMARK_WIDTH, BENCHMARK_HEIGHT});
                                   });
    }
}

TEST_CASE("LUSL simple compute ray-tracing template matches its Slang original",
          "[render-graph][gpu][simple-compute-template][template][lusl-parity]")
{
    const bool isBenchmark = testing::IsRecipeBenchmark();
    constexpr uint64 BENCHMARK_RESOURCE_BYTES = uint64{512} * 1024 * 1024;
    // The template names no traversal, so its pass takes the NativeQuery default: like the other simple-template
    // cases, the fixture requires ray queries and skips where the adapter has none.
    constexpr bool SHOULD_REQUIRE_NATIVE_RAYS = true;
    GraphGpuFixture fixture(isBenchmark,
                            SHOULD_REQUIRE_NATIVE_RAYS,
                            isBenchmark == true ? BENCHMARK_RESOURCE_BYTES : 0);
    const PackageLocation luslLocation{LUDUS_RG3_SIMPLE_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY,
                                       "rg2_simple_compute_ray_tracing_template.lurgrt"};
    const PackageLocation slangLocation{LUDUS_RG3_SIMPLE_COMPUTE_RAY_TRACING_SLANG_ORACLE_DIRECTORY,
                                        "rg2_simple_compute_ray_tracing_slang_oracle.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage = LoadPackage(slangLocation);
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        testing::IsRecipeAbControl() == true ? LoadPackage(slangLocation) : LoadPackage(luslLocation);
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph slangGraph;
    const uint32 luslOutput = PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT);
    const uint32 slangOutput = PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT);
    // The kernel is deterministic (pixel centers, no random draws), so a few frames suffice.
    constexpr usize FRAME_COUNT = 4;
    Array<uint8> luslPixels;
    Array<uint8> slangPixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, luslOutput, {}, luslPixels);
        RenderExport(slangGraph, fixture, slangOutput, {}, slangPixels);
        REQUIRE(CountFailurePixels(luslPixels) == 0);
        REQUIRE(CountFailurePixels(slangPixels) == 0);
    }
    const uint64 luslHash = HashRenderedPixels(luslPixels);
    const uint64 slangHash = HashRenderedPixels(slangPixels);
    INFO("simple_compute_ray_tracing lusl_hash=0x" << std::hex << luslHash << " slang_hash=0x" << slangHash
                                                   << std::dec);
    REQUIRE(luslPixels.GetSize() == slangPixels.GetSize());
    // The room is drawn: the back wall at the center is not the black environment.
    CHECK(slangPixels[GetPixel(WIDTH / 2, HEIGHT / 2)] > 0);
    CHECK(CountDifferentPixels(luslPixels, slangPixels, 0) == 0);
    CHECK(luslHash == slangHash);
    if (isBenchmark == true)
    {
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        WaitForGraph(fixture.Graph, fixture.Graph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        WaitForGraph(slangGraph, slangGraph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        testing::RunRecipeAbTiming(fixture.Device,
                                   "simple_compute_ray_tracing",
                                   BENCHMARK_WIDTH,
                                   BENCHMARK_HEIGHT,
                                   [&fixture, &slangGraph](usize variant) {
                                       renderer::RenderGraph& graph =
                                           variant == testing::RECIPE_AB_SLANG ? slangGraph : fixture.Graph;
                                       RenderFrame(graph, fixture, {BENCHMARK_WIDTH, BENCHMARK_HEIGHT});
                                   });
    }
}

TEST_CASE("LUSL visibility-buffer and opaque material resolve templates match their Slang originals",
          "[render-graph][gpu][visibility-buffer][opaque-material-resolve][template][lusl-parity]")
{
    bool isOpaqueResolve = false;
    SECTION("visibility_buffer") {}
    SECTION("opaque_material_resolve")
    {
        isOpaqueResolve = true;
    }
    const bool isBenchmark = isOpaqueResolve == true && testing::IsRecipeBenchmark() == true;
    constexpr uint64 BENCHMARK_RESOURCE_BYTES = uint64{512} * 1024 * 1024;
    GraphGpuFixture fixture(isBenchmark, false, isBenchmark == true ? BENCHMARK_RESOURCE_BYTES : 0);
    const PackageLocation luslLocation =
        isOpaqueResolve == true
            ? PackageLocation{LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_DIRECTORY, "rg2_opaque_material_resolve.lurgrt"}
            : PackageLocation{LUDUS_RG3_VISIBILITY_BUFFER_TEMPLATE_DIRECTORY, "rg2_visibility_buffer_template.lurgrt"};
    const PackageLocation slangLocation =
        isOpaqueResolve == true ? PackageLocation{LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_SLANG_ORACLE_DIRECTORY,
                                                  "rg2_opaque_material_resolve_slang_oracle.lurgrt"}
                                : PackageLocation{LUDUS_RG3_VISIBILITY_BUFFER_SLANG_ORACLE_DIRECTORY,
                                                  "rg2_visibility_buffer_slang_oracle.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage = LoadPackage(slangLocation);
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        testing::IsRecipeAbControl() == true ? LoadPackage(slangLocation) : LoadPackage(luslLocation);
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    renderer::RenderGraph slangGraph;
    static_cast<void>(PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT));
    static_cast<void>(PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT));
    const renderer::RenderGraphPlan luslPlan = luslPackage->GetPlan();
    const renderer::RenderGraphPlan slangPlan = slangPackage->GetPlan();
    const usize passIndex = isOpaqueResolve == true ? 1 : 0;
    REQUIRE(luslPlan.Passes.GetSize() > passIndex);
    REQUIRE(slangPlan.Passes.GetSize() > passIndex);
    const uint32 luslOutput = luslPlan.Passes[passIndex].Color;
    const uint32 slangOutput = slangPlan.Passes[passIndex].Color;
    constexpr usize FRAME_COUNT = 2;
    Array<uint8> luslPixels;
    Array<uint8> slangPixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, luslOutput, {}, luslPixels);
        RenderExport(slangGraph, fixture, slangOutput, {}, slangPixels);
        if (isOpaqueResolve == true)
        {
            REQUIRE(CountFailurePixels(luslPixels) == 0);
            REQUIRE(CountFailurePixels(slangPixels) == 0);
        }
    }
    const uint64 luslHash = HashRenderedPixels(luslPixels);
    const uint64 slangHash = HashRenderedPixels(slangPixels);
    INFO((isOpaqueResolve == true ? "opaque_material_resolve" : "visibility_buffer")
         << " lusl_hash=0x" << std::hex << luslHash << " slang_hash=0x" << slangHash << std::dec);
    REQUIRE(luslPixels.GetSize() == slangPixels.GetSize());
    // Verify non-empty output at the center pixel (encoded visibility ID or resolved radiance).
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    CHECK((slangPixels[center] != 0 || slangPixels[center + 1] != 0 || slangPixels[center + 2] != 0 ||
           slangPixels[center + 3] != 0));
    CHECK(CountDifferentPixels(luslPixels, slangPixels, 0) == 0);
    CHECK(luslHash == slangHash);
    if (isBenchmark == true)
    {
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        WaitForGraph(fixture.Graph, fixture.Graph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        WaitForGraph(slangGraph, slangGraph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        testing::RunRecipeAbTiming(fixture.Device,
                                   "opaque_material_resolve",
                                   BENCHMARK_WIDTH,
                                   BENCHMARK_HEIGHT,
                                   [&fixture, &slangGraph](usize variant) {
                                       renderer::RenderGraph& graph =
                                           variant == testing::RECIPE_AB_SLANG ? slangGraph : fixture.Graph;
                                       RenderFrame(graph, fixture, {BENCHMARK_WIDTH, BENCHMARK_HEIGHT});
                                   });
    }
}

namespace
{
/// Off-screen triangles ahead of the identity quad, so its primitive numbers need the G byte as well as R.
constexpr uint32 IDENTITY_PREFIX_TRIANGLE_COUNT = 258;
/// Primitive numbers of the identity quad's lower-right and upper-left triangles.
constexpr uint32 IDENTITY_LOWER_RIGHT_PRIMITIVE = IDENTITY_PREFIX_TRIANGLE_COUNT;
constexpr uint32 IDENTITY_UPPER_LEFT_PRIMITIVE = IDENTITY_PREFIX_TRIANGLE_COUNT + 1;
constexpr usize IDENTITY_TRIANGLE_COUNT = IDENTITY_PREFIX_TRIANGLE_COUNT + 2;
constexpr usize IDENTITY_VERTEX_COUNT = 7;
constexpr usize IDENTITY_ITEM_COUNT = 2;
/// Mesh-space corners of the quad (z = 0.5, inside the identity WorldToClip depth range).
constexpr float32 IDENTITY_QUAD_HALF_WIDTH = .3F;
constexpr float32 IDENTITY_QUAD_HALF_HEIGHT = .5F;
constexpr float32 IDENTITY_DEPTH = .5F;
/// World x offsets of the two instances: extraction item 0 on the right, item 1 on the left, so an instance
/// number that follows screen order instead of extraction order is detected.
constexpr StaticArray<float32, IDENTITY_ITEM_COUNT> IDENTITY_OFFSETS_WORLD{{.45F, -.45F}};
/// Horizontal distance of each foreground sample from its quad's centre. On the y = 0 row this keeps the sample
/// 0.25 world units (one eighth of the image) from the quad's diagonal and 0.15 from its vertical edges.
constexpr float32 IDENTITY_SAMPLE_OFFSET = .15F;
/// RGBA8 alpha reserved for an invalid visibility record.
constexpr uint8 VISIBILITY_INVALID_ALPHA = 255;
constexpr uint32 BITS_PER_BYTE = 8;

/// One identity record of an RGBA8 visibility target, decoded by the documented encoding: the primitive's low,
/// middle and high bytes in RGB, the extraction instance index plus one in A, and all-zero background.
struct VisibilityIdentity final
{
    bool IsBackground = false;
    bool IsInvalid = false;
    uint32 Instance = 0;
    uint32 Primitive = 0;
};

/// Decode the record at a pixel's byte address, independently of the shader's packing function.
VisibilityIdentity DecodeVisibilityIdentity(const Array<uint8>& pixels, usize address)
{
    VisibilityIdentity identity;
    const uint8 alpha = pixels[address + 3];
    identity.IsBackground = pixels[address] == 0 && pixels[address + 1] == 0 && pixels[address + 2] == 0 && alpha == 0;
    identity.IsInvalid = identity.IsBackground == false && (alpha == 0 || alpha == VISIBILITY_INVALID_ALPHA);
    identity.Instance = alpha == 0 ? 0 : static_cast<uint32>(alpha) - 1;
    identity.Primitive = static_cast<uint32>(pixels[address]) |
                         (static_cast<uint32>(pixels[address + 1]) << BITS_PER_BYTE) |
                         (static_cast<uint32>(pixels[address + 2]) << (2 * BITS_PER_BYTE));
    return identity;
}

/// Pixels of two equally sized RGBA8 images whose four bytes differ; alpha carries the visibility instance.
usize CountDifferentRecords(const Array<uint8>& left, const Array<uint8>& right)
{
    usize count = 0;
    for (usize address = 0; address + 3 < left.GetSize(); address += 4)
    {
        bool isDifferent = false;
        for (usize channel = 0; channel < 4; ++channel)
        {
            isDifferent = isDifferent == true || left[address + channel] != right[address + channel];
        }
        count += isDifferent == true ? 1 : 0;
    }
    return count;
}

/// One sampled pixel and the identity the fixture's geometry places there.
struct IdentitySample final
{
    const char* NameOrNull = nullptr;
    float32 XWorld = 0;
    VisibilityIdentity Expected{};
};
constexpr usize IDENTITY_SAMPLE_COUNT = 5;
/// Indices of the two upper-left samples: the same triangle of the same mesh and material on two instances, so they
/// shade to one colour and a swap of their identity records is invisible in the final image.
constexpr usize IDENTITY_SWAP_FIRST = 0;
constexpr usize IDENTITY_SWAP_SECOND = 2;

/// Expected identities derived from the fixture: interior points of each instance's two triangles, and the gap.
StaticArray<IdentitySample, IDENTITY_SAMPLE_COUNT> MakeIdentitySamples()
{
    StaticArray<IdentitySample, IDENTITY_SAMPLE_COUNT> samples{};
    for (uint32 item = 0; item < IDENTITY_ITEM_COUNT; ++item)
    {
        const float32 centerWorld = IDENTITY_OFFSETS_WORLD[item];
        samples[static_cast<usize>(item) * 2] = {"upper-left",
                                                 centerWorld - IDENTITY_SAMPLE_OFFSET,
                                                 {false, false, item, IDENTITY_UPPER_LEFT_PRIMITIVE}};
        samples[(static_cast<usize>(item) * 2) + 1] = {"lower-right",
                                                       centerWorld + IDENTITY_SAMPLE_OFFSET,
                                                       {false, false, item, IDENTITY_LOWER_RIGHT_PRIMITIVE}};
    }
    samples[IDENTITY_SAMPLE_COUNT - 1] = {"background", 0, {true, false, 0, 0}};
    return samples;
}

/// Byte address of the pixel containing world point (xWorld, 0) under the identity WorldToClip. The y = 0 row is
/// the same pixel row whichever way a backend orients the image vertically.
usize GetIdentitySamplePixel(float32 xWorld)
{
    const float32 column = (xWorld + 1) * .5F * static_cast<float32>(WIDTH);
    return GetPixel(static_cast<usize>(column), HEIGHT / 2);
}

/// Mark the samples whose decoded identity differs from the fixture; return how many differ.
usize CheckIdentitySamples(const Array<uint8>& pixels,
                           const StaticArray<IdentitySample, IDENTITY_SAMPLE_COUNT>& samples,
                           StaticArray<bool, IDENTITY_SAMPLE_COUNT>& outIsMismatched)
{
    usize mismatches = 0;
    for (usize sample = 0; sample < IDENTITY_SAMPLE_COUNT; ++sample)
    {
        const VisibilityIdentity actual =
            DecodeVisibilityIdentity(pixels, GetIdentitySamplePixel(samples[sample].XWorld));
        const VisibilityIdentity& expected = samples[sample].Expected;
        const bool isMatch = actual.IsInvalid == false && actual.IsBackground == expected.IsBackground &&
                             (expected.IsBackground == true ||
                              (actual.Instance == expected.Instance && actual.Primitive == expected.Primitive));
        outIsMismatched[sample] = isMatch == false;
        mismatches += isMatch == true ? 0 : 1;
    }
    return mismatches;
}

/// Two instances of one quad mesh behind off-screen prefix triangles, one emissive material and an orthographic view.
struct IdentityScene final
{
    StaticArray<math::Vector3, IDENTITY_VERTEX_COUNT> Positions{{
        {1.5F, -.1F, IDENTITY_DEPTH},
        {1.9F, -.1F, IDENTITY_DEPTH},
        {1.7F, .1F, IDENTITY_DEPTH},
        {-IDENTITY_QUAD_HALF_WIDTH, -IDENTITY_QUAD_HALF_HEIGHT, IDENTITY_DEPTH},
        {IDENTITY_QUAD_HALF_WIDTH, -IDENTITY_QUAD_HALF_HEIGHT, IDENTITY_DEPTH},
        {IDENTITY_QUAD_HALF_WIDTH, IDENTITY_QUAD_HALF_HEIGHT, IDENTITY_DEPTH},
        {-IDENTITY_QUAD_HALF_WIDTH, IDENTITY_QUAD_HALF_HEIGHT, IDENTITY_DEPTH},
    }};
    StaticArray<uint32, IDENTITY_TRIANGLE_COUNT * 3> Indices{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, IDENTITY_ITEM_COUNT> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    uint32 MaterialIndex = 0;
    renderer::SceneShaderMaterial Material;
    renderer::SceneShaderInputs Inputs;

    IdentityScene()
    {
        // Clockwise as seen from the camera, like the opaque resolve fixture's triangle.
        constexpr StaticArray<uint32, 3> PREFIX{{0, 2, 1}};
        constexpr StaticArray<uint32, 3> LOWER_RIGHT{{3, 5, 4}};
        constexpr StaticArray<uint32, 3> UPPER_LEFT{{3, 6, 5}};
        for (usize triangle = 0; triangle < IDENTITY_PREFIX_TRIANGLE_COUNT; ++triangle)
        {
            for (usize corner = 0; corner < 3; ++corner)
            {
                Indices[triangle * 3 + corner] = PREFIX[corner];
            }
        }
        for (usize corner = 0; corner < 3; ++corner)
        {
            Indices[(static_cast<usize>(IDENTITY_LOWER_RIGHT_PRIMITIVE) * 3) + corner] = LOWER_RIGHT[corner];
            Indices[(static_cast<usize>(IDENTITY_UPPER_LEFT_PRIMITIVE) * 3) + corner] = UPPER_LEFT[corner];
        }
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialBindings = {&MaterialIndex, 1};
        for (usize item = 0; item < IDENTITY_ITEM_COUNT; ++item)
        {
            Items[item].SourceId = item + 1;
            Items[item].Material.Color = {1, 1, 1, 1};
            Items[item].MeshToWorld.Translation = {IDENTITY_OFFSETS_WORLD[item], 0, 0};
        }
        Cameras[0].OrthographicCamera = true;
        Material.BaseColor = {1, 1, 1};
        Material.Emission = {0, .5F, 0};
        Material.IsEmissionTwoSided = true;
        Inputs.Materials = {&Material, 1};
        Inputs.Environment = {0, 0, 1};
    }
};

/// Which RGBA8 target of an identity render to read back.
enum class IdentityTarget : uint8
{
    Exported,      ///< The graph's exported resource (the visibility target).
    LastPassColor, ///< The colour output of the graph's final pass (the resolve's shaded image).
};

/// Initialize a graph from a package, submit the identity scene, render one frame and read one RGBA8 target.
void RenderIdentityExport(renderer::RenderGraph& inoutGraph,
                          const GraphGpuFixture& fixture,
                          const renderer::RenderGraphPackage& package,
                          const IdentityScene& scene,
                          IdentityTarget target,
                          Array<uint8>& outPixels)
{
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs =
        package.GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    WaitForGraph(inoutGraph, inoutGraph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    renderer::RenderGraphReport report;
    constexpr uint64 REVISION = 1;
    WaitForGraph(inoutGraph,
                 inoutGraph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                                   {scene.Items.GetData(), scene.Items.GetSize()},
                                   {scene.Cameras.GetData(), scene.Cameras.GetSize()},
                                   REVISION,
                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                   report,
                                   &scene.Inputs,
                                   REVISION));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    if (target == IdentityTarget::LastPassColor)
    {
        REQUIRE(plan.Passes.GetSize() > 0);
        output = plan.Passes[plan.Passes.GetSize() - 1].Color;
    }
    RenderExport(inoutGraph, fixture, output, {}, outPixels);
}

/// Report each sample's decoded record, for the evidence log and for failures.
std::string DescribeIdentitySamples(const Array<uint8>& pixels,
                                    const StaticArray<IdentitySample, IDENTITY_SAMPLE_COUNT>& samples)
{
    std::string text;
    for (usize sample = 0; sample < IDENTITY_SAMPLE_COUNT; ++sample)
    {
        const usize address = GetIdentitySamplePixel(samples[sample].XWorld);
        const VisibilityIdentity actual = DecodeVisibilityIdentity(pixels, address);
        text += std::string(samples[sample].NameOrNull) + "@x=" + std::to_string(samples[sample].XWorld) +
                " rgba=" + std::to_string(pixels[address]) + "," + std::to_string(pixels[address + 1]) + "," +
                std::to_string(pixels[address + 2]) + "," + std::to_string(pixels[address + 3]) +
                (actual.IsBackground == true ? " background"
                                             : " instance=" + std::to_string(actual.Instance) +
                                                   " primitive=" + std::to_string(actual.Primitive)) +
                "; ";
    }
    return text;
}
} // namespace

TEST_CASE("RGBA8 visibility admits the last instance and rejects overflow before scene upload",
          "[render-graph][gpu][visibility-buffer][visibility-capacity][template]")
{
    GraphGpuFixture fixture(false, false);
    bool shouldResolve = false;
    SECTION("raster identity export") {}
    SECTION("opaque material resolve")
    {
        shouldResolve = true;
    }
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(
        shouldResolve == true
            ? PackageLocation{LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_DIRECTORY, "rg2_opaque_material_resolve.lurgrt"}
            : PackageLocation{LUDUS_RG3_VISIBILITY_BUFFER_TEMPLATE_DIRECTORY, "rg2_visibility_buffer_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    WaitForGraph(fixture.Graph, fixture.Graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));

    // All earlier triangles are off screen. Only the final extraction index can supply the centre pixel.
    constexpr usize LIMIT = renderer::VISIBILITY_MAX_INSTANCE_COUNT;
    StaticArray<renderer::RenderGraphItem, LIMIT + 1> items{};
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        items[i].SourceId = i + 1;
        items[i].MeshToWorld.Translation.X = i == LIMIT - 1 ? 0 : 2;
    }
    fixture.Cameras[0].OrthographicCamera = true;
    uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderMaterial material;
    material.Emission = {0, .5F, 0};
    material.IsEmissionTwoSided = true;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](usize count, uint64 revision) {
        return fixture.Graph.Update({fixture.Meshes.GetData(), 1},
                                    {items.GetData(), count},
                                    {fixture.Cameras.GetData(), 1},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    &inputs,
                                    revision);
    };
    WaitForGraph(fixture.Graph, update(LIMIT, 1));
    const uint32 output = plan.Passes[shouldResolve == true ? 1 : 0].Color;
    Array<uint8> first;
    RenderExport(fixture.Graph, fixture, output, {}, first);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    if (shouldResolve == true)
    {
        CHECK(first[center] == 0);
        CHECK(first[center + 1] > 0);
        CHECK(first[center + 2] == 0);
        CHECK(CountFailurePixels(first) == 0);
    }
    else
    {
        const VisibilityIdentity identity = DecodeVisibilityIdentity(first, center);
        CHECK(identity.IsInvalid == false);
        CHECK(identity.Instance == LIMIT - 1);
    }

    rhi::StorageUsage before;
    REQUIRE(rhi::GetStorageUsage(fixture.Device, before) == rhi::RasterStatus::Ready);
    items[LIMIT - 1].MeshToWorld.Translation.X = 2;
    items[LIMIT].MeshToWorld.Translation.X = 0;
    REQUIRE(update(items.GetSize(), 2) == rhi::RasterStatus::CapacityExceeded);
    CHECK(fixture.Graph.GetLastRejection() == renderer::RenderGraphSceneRejection::VisibilityCapacity);
    CHECK(report.VisibilityItemCount == items.GetSize());
    CHECK(report.SceneRevision == 2);
    CHECK(report.IsAccepted == false);
    CHECK(report.IsReady == false);
    rhi::StorageUsage after;
    REQUIRE(rhi::GetStorageUsage(fixture.Device, after) == rhi::RasterStatus::Ready);
    CHECK(after.PublishedRecords == before.PublishedRecords);
    CHECK(after.PeakResourceBytes == before.PeakResourceBytes);
    Array<uint8> retained;
    RenderExport(fixture.Graph, fixture, output, {}, retained);
    REQUIRE(retained.GetSize() == first.GetSize());
    CHECK(CountDifferentRecords(first, retained) == 0);
}

// IEEE Software 28(6) differential check for #1737: Barnes and Jones, "Clear Climate Code: Rewriting Legacy Science
// Software for Clarity" (doi:10.1109/MS.2011.113) compared a rewrite stage by stage, and McKeeman, "Differential
// Testing for Software", Digital Technical Journal 10(1), pp. 100-107, compares implementations on one input. Here
// the LUSL port and its retained Slang original export the same visibility target, whose identities are also checked
// against expectations derived from the fixture, so a shared encoding error cannot pass by agreement alone.
TEST_CASE("Visibility-buffer identities survive the LUSL port and are checked against the fixture",
          "[render-graph][gpu][visibility-buffer][opaque-material-resolve][template][lusl-parity]")
{
    GraphGpuFixture fixture(false, false);
    const IdentityScene scene;
    const StaticArray<IdentitySample, IDENTITY_SAMPLE_COUNT> samples = MakeIdentitySamples();
    const core::UniquePtr<renderer::RenderGraphPackage> luslVisibility =
        LoadPackage({LUDUS_RG3_VISIBILITY_BUFFER_TEMPLATE_DIRECTORY, "rg2_visibility_buffer_template.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> slangVisibility =
        LoadPackage({LUDUS_RG3_VISIBILITY_BUFFER_SLANG_ORACLE_DIRECTORY, "rg2_visibility_buffer_slang_oracle.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> luslResolve =
        LoadPackage({LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_DIRECTORY, "rg2_opaque_material_resolve.lurgrt"});
    const core::UniquePtr<renderer::RenderGraphPackage> slangResolve = LoadPackage(
        {LUDUS_RG3_OPAQUE_MATERIAL_RESOLVE_SLANG_ORACLE_DIRECTORY, "rg2_opaque_material_resolve_slang_oracle.lurgrt"});
    Array<uint8> luslIdentities;
    Array<uint8> slangIdentities;
    Array<uint8> luslShaded;
    Array<uint8> slangShaded;
    {
        renderer::RenderGraph slangGraph;
        RenderIdentityExport(fixture.Graph, fixture, *luslVisibility, scene, IdentityTarget::Exported, luslIdentities);
        RenderIdentityExport(slangGraph, fixture, *slangVisibility, scene, IdentityTarget::Exported, slangIdentities);
    }
    {
        renderer::RenderGraph luslGraph;
        renderer::RenderGraph slangGraph;
        RenderIdentityExport(luslGraph, fixture, *luslResolve, scene, IdentityTarget::LastPassColor, luslShaded);
        RenderIdentityExport(slangGraph, fixture, *slangResolve, scene, IdentityTarget::LastPassColor, slangShaded);
    }
    REQUIRE(luslIdentities.GetSize() == slangIdentities.GetSize());
    const usize visibilityDifferences = CountDifferentRecords(luslIdentities, slangIdentities);
    REQUIRE(luslShaded.GetSize() == slangShaded.GetSize());
    const usize shadedDifferences = CountDifferentRecords(luslShaded, slangShaded);
    const char* firstMismatchStage = visibilityDifferences != 0 ? "visibility export"
                                     : shadedDifferences != 0   ? "opaque material resolve"
                                                                : "none";
    StaticArray<bool, IDENTITY_SAMPLE_COUNT> isLuslMismatched{};
    StaticArray<bool, IDENTITY_SAMPLE_COUNT> isSlangMismatched{};
    const usize luslMismatches = CheckIdentitySamples(luslIdentities, samples, isLuslMismatched);
    const usize slangMismatches = CheckIdentitySamples(slangIdentities, samples, isSlangMismatched);
    const std::string luslRecords = DescribeIdentitySamples(luslIdentities, samples);
    UNSCOPED_INFO("lusl visibility: " << luslRecords << "hash=0x" << std::hex << HashRenderedPixels(luslIdentities)
                                      << " slang hash=0x" << HashRenderedPixels(slangIdentities)
                                      << " lusl resolve hash=0x" << HashRenderedPixels(luslShaded)
                                      << " slang resolve hash=0x" << HashRenderedPixels(slangShaded) << std::dec
                                      << " visibility_differences=" << visibilityDifferences << " resolve_differences="
                                      << shadedDifferences << " first_mismatch=" << firstMismatchStage);
    CHECK(luslMismatches == 0);
    CHECK(slangMismatches == 0);
    CHECK(visibilityDifferences == 0);
    CHECK(shadedDifferences == 0);
    CHECK(CountFailurePixels(luslShaded) == 0);

    // The two upper-left samples shade to one colour, so the final image cannot tell their instances apart.
    const usize firstAddress = GetIdentitySamplePixel(samples[IDENTITY_SWAP_FIRST].XWorld);
    const usize secondAddress = GetIdentitySamplePixel(samples[IDENTITY_SWAP_SECOND].XWorld);
    for (usize channel = 0; channel < 4; ++channel)
    {
        CHECK(luslShaded[firstAddress + channel] == luslShaded[secondAddress + channel]);
    }
    // Sensitivity: swap their identity records in a copy of the capture. The identity check flags both positions.
    Array<uint8> swapped;
    REQUIRE(swapped.TryResize(luslIdentities.GetSize()) == true);
    for (usize address = 0; address < luslIdentities.GetSize(); ++address)
    {
        swapped[address] = luslIdentities[address];
    }
    for (usize channel = 0; channel < 4; ++channel)
    {
        swapped[firstAddress + channel] = luslIdentities[secondAddress + channel];
        swapped[secondAddress + channel] = luslIdentities[firstAddress + channel];
    }
    StaticArray<bool, IDENTITY_SAMPLE_COUNT> isSwapMismatched{};
    CHECK(CheckIdentitySamples(swapped, samples, isSwapMismatched) == 2);
    CHECK(isSwapMismatched[IDENTITY_SWAP_FIRST] == true);
    CHECK(isSwapMismatched[IDENTITY_SWAP_SECOND] == true);

    // A package cooked elsewhere, such as the Sample project's visibility_buffer instance built with an installed
    // SDK, gets the same fixture checks and must match the in-tree LUSL capture byte for byte.
    const char* externalPackageOrNull = std::getenv("LUDUS_VISIBILITY_IDENTITY_PACKAGE");
    if (externalPackageOrNull != nullptr)
    {
        const std::string_view path = externalPackageOrNull;
        const usize separator = path.rfind('/');
        REQUIRE(separator != std::string_view::npos);
        const core::UniquePtr<renderer::RenderGraphPackage> external =
            LoadPackage({path.substr(0, separator), path.substr(separator + 1)});
        Array<uint8> externalIdentities;
        {
            renderer::RenderGraph externalGraph;
            RenderIdentityExport(externalGraph,
                                 fixture,
                                 *external,
                                 scene,
                                 IdentityTarget::Exported,
                                 externalIdentities);
        }
        StaticArray<bool, IDENTITY_SAMPLE_COUNT> isExternalMismatched{};
        const usize externalMismatches = CheckIdentitySamples(externalIdentities, samples, isExternalMismatched);
        UNSCOPED_INFO("external visibility " << path << ": " << DescribeIdentitySamples(externalIdentities, samples)
                                             << "hash=0x" << std::hex << HashRenderedPixels(externalIdentities)
                                             << std::dec);
        CHECK(externalMismatches == 0);
        REQUIRE(externalIdentities.GetSize() == luslIdentities.GetSize());
        CHECK(CountDifferentRecords(externalIdentities, luslIdentities) == 0);
    }
}

namespace
{
/// One LUSL template and the package cooked from its retained Slang original.
struct LuslTemplateParity final
{
    const char* NameOrNull = nullptr;
    PackageLocation Lusl;
    PackageLocation Slang;
    bool IsHotBenchmark = false;
    bool IsDeterministicHash = true;
};

// A later pass can hide a traversal failure. In particular, the RIS comparison exports
// the MIS image while the light-only pass can independently exhaust its traversal stack.
void CheckTemplateRayPasses(renderer::RenderGraph& inoutGraph, const renderer::RenderGraphPlan& plan)
{
    for (uint32 pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        if (plan.Passes[pass].Program == format::Technique::RayTracing)
        {
            const renderer::RenderGraphRayFailures failures = ReadRayFailures(inoutGraph, pass);
            CAPTURE(pass, failures.MainReason);
            REQUIRE(failures.TotalPixels == 0);
        }
    }
}

/// Draw the LUSL template and its Slang original from one room, and require the same exported image: byte for byte,
/// or per-channel means for a template whose photon lists depend on dispatch order.
void CheckLuslTemplateParity(const LuslTemplateParity& entry)
{
    constexpr usize FRAME_COUNT = 4;
    REQUIRE(entry.NameOrNull != nullptr);
    const core::UniquePtr<renderer::RenderGraphPackage> slangPackage = LoadPackage(entry.Slang);
    const core::UniquePtr<renderer::RenderGraphPackage> luslPackage =
        testing::IsRecipeAbControl() == true ? LoadPackage(entry.Slang) : LoadPackage(entry.Lusl);
    const renderer::RenderGraphPlan luslPlan = luslPackage->GetPlan();
    const renderer::RenderGraphPlan slangPlan = slangPackage->GetPlan();
    const bool isBenchmark = entry.IsHotBenchmark == true && testing::IsRecipeBenchmark() == true;
    const bool shouldRequireNativeRays = renderer::RequiresHardwareRayTracing(luslPlan);
    constexpr uint64 LARGE_RESOURCE_BYTES = uint64{512} * 1024 * 1024;
    constexpr uint64 BENCHMARK_RESOURCE_BYTES = uint64{1536} * 1024 * 1024;
    GraphGpuFixture fixture(isBenchmark,
                            shouldRequireNativeRays,
                            isBenchmark == true ? BENCHMARK_RESOURCE_BYTES : LARGE_RESOURCE_BYTES);
    const CornellBox room;
    const StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> items = MakeTraversalItems(room);
    uint32 luslOutput = format::ABSENT;
    for (uint32 resource = 0; resource < luslPlan.Resources.GetSize(); ++resource)
    {
        if (luslPlan.Resources[resource].IsExported == 1 && luslPlan.Resources[resource].Kind == format::Aspect::Color)
        {
            luslOutput = resource;
            break;
        }
    }
    uint32 slangOutput = format::ABSENT;
    for (uint32 resource = 0; resource < slangPlan.Resources.GetSize(); ++resource)
    {
        if (slangPlan.Resources[resource].IsExported == 1 &&
            slangPlan.Resources[resource].Kind == format::Aspect::Color)
        {
            slangOutput = resource;
            break;
        }
    }
    REQUIRE(luslOutput != format::ABSENT);
    REQUIRE(slangOutput != format::ABSENT);
    const format::Resource& exportDescription = luslPlan.Resources[luslOutput];
    const uint32 exportWidth = exportDescription.ViewDenominator > 0
                                   ? (WIDTH * exportDescription.ViewNumerator) / exportDescription.ViewDenominator
                                   : WIDTH;
    const uint32 exportHeight = exportDescription.ViewDenominator > 0
                                    ? (HEIGHT * exportDescription.ViewNumerator) / exportDescription.ViewDenominator
                                    : HEIGHT;
    REQUIRE(exportWidth > 0);
    REQUIRE(exportHeight > 0);
    const ExportExtent exportExtent{exportWidth, exportHeight};
    renderer::RenderGraph slangGraph;
    static_cast<void>(PrepareRoomGraph(fixture.Graph, fixture, *luslPackage, room, items, TRAVERSAL_ITEM_COUNT));
    static_cast<void>(PrepareRoomGraph(slangGraph, fixture, *slangPackage, room, items, TRAVERSAL_ITEM_COUNT));
    Array<uint8> luslPixels;
    Array<uint8> slangPixels;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderExport(fixture.Graph, fixture, luslOutput, exportExtent, luslPixels);
        RenderExport(slangGraph, fixture, slangOutput, exportExtent, slangPixels);
        REQUIRE(CountFailurePixels(luslPixels) == 0);
        REQUIRE(CountFailurePixels(slangPixels) == 0);
    }
    CheckTemplateRayPasses(fixture.Graph, luslPlan);
    CheckTemplateRayPasses(slangGraph, slangPlan);
    const uint64 luslHash = HashRenderedPixels(luslPixels);
    const uint64 slangHash = HashRenderedPixels(slangPixels);
    INFO(entry.NameOrNull << " lusl_hash=0x" << std::hex << luslHash << " slang_hash=0x" << slangHash << std::dec);
    REQUIRE(luslPixels.GetSize() == slangPixels.GetSize());
    if (entry.IsDeterministicHash == true)
    {
        CHECK(CountDifferentPixels(luslPixels, slangPixels, 0) == 0);
        CHECK(luslHash == slangHash);
    }
    else
    {
        constexpr usize CHANNELS_PER_PIXEL = 4;
        const usize pixelCount = luslPixels.GetSize() / CHANNELS_PER_PIXEL;
        REQUIRE(pixelCount > 0);
        float64 luslMeanRed = 0;
        float64 luslMeanGreen = 0;
        float64 luslMeanBlue = 0;
        float64 slangMeanRed = 0;
        float64 slangMeanGreen = 0;
        float64 slangMeanBlue = 0;
        for (usize pixel = 0; pixel < pixelCount; ++pixel)
        {
            const usize offset = pixel * CHANNELS_PER_PIXEL;
            luslMeanRed += static_cast<float64>(luslPixels[offset]);
            luslMeanGreen += static_cast<float64>(luslPixels[offset + 1]);
            luslMeanBlue += static_cast<float64>(luslPixels[offset + 2]);
            slangMeanRed += static_cast<float64>(slangPixels[offset]);
            slangMeanGreen += static_cast<float64>(slangPixels[offset + 1]);
            slangMeanBlue += static_cast<float64>(slangPixels[offset + 2]);
        }
        constexpr float64 MAX_CHANNEL_VALUE = 255.0;
        const float64 scale = 1.0 / (static_cast<float64>(pixelCount) * MAX_CHANNEL_VALUE);
        luslMeanRed *= scale;
        luslMeanGreen *= scale;
        luslMeanBlue *= scale;
        slangMeanRed *= scale;
        slangMeanGreen *= scale;
        slangMeanBlue *= scale;
        INFO(entry.NameOrNull << " mean_rgb lusl=(" << luslMeanRed << ',' << luslMeanGreen << ',' << luslMeanBlue
                              << ") slang=(" << slangMeanRed << ',' << slangMeanGreen << ',' << slangMeanBlue << ')');
        constexpr float64 MEAN_CHANNEL_TOLERANCE = 0.02;
        CHECK(luslMeanRed > 0.0);
        CHECK(math::Abs(luslMeanRed - slangMeanRed) <= MEAN_CHANNEL_TOLERANCE);
        CHECK(math::Abs(luslMeanGreen - slangMeanGreen) <= MEAN_CHANNEL_TOLERANCE);
        CHECK(math::Abs(luslMeanBlue - slangMeanBlue) <= MEAN_CHANNEL_TOLERANCE);
    }
    if (isBenchmark == true)
    {
        constexpr uint32 BENCHMARK_WIDTH = 1920;
        constexpr uint32 BENCHMARK_HEIGHT = 1080;
        WaitForGraph(fixture.Graph, fixture.Graph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        WaitForGraph(slangGraph, slangGraph.Resize(BENCHMARK_WIDTH, BENCHMARK_HEIGHT));
        testing::RunRecipeAbTiming(fixture.Device,
                                   entry.NameOrNull,
                                   BENCHMARK_WIDTH,
                                   BENCHMARK_HEIGHT,
                                   [&fixture, &slangGraph](usize variant) {
                                       renderer::RenderGraph& graph =
                                           variant == testing::RECIPE_AB_SLANG ? slangGraph : fixture.Graph;
                                       RenderFrame(graph, fixture, {BENCHMARK_WIDTH, BENCHMARK_HEIGHT});
                                   });
    }
}
} // namespace

// Each template is its own case, so each has its own CTest deadline and result. As sections of one case, the 21 pairs
// of lavapipe pipeline compilations took 354 s, 525 s and then the whole 600 s limit under the Linux sanitizers
// (batches 50939666369 and 50995707165, run 51065375373), and one template without ray queries reported all of them as
// skipped.
TEST_CASE("LUSL visibility_secondary_rays template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "visibility_secondary_rays",
        .Lusl = {LUDUS_RG3_VISIBILITY_SECONDARY_RAYS_TEMPLATE_DIRECTORY,
                 "rg2_visibility_secondary_rays_template.lurgrt"},
        .Slang = {LUDUS_RG3_VISIBILITY_SECONDARY_RAYS_SLANG_ORACLE_DIRECTORY,
                  "rg2_visibility_secondary_rays_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL hybrid_shadows template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "hybrid_shadows",
        .Lusl = {LUDUS_RG3_HYBRID_SHADOWS_TEMPLATE_DIRECTORY, "rg2_hybrid_shadows_template.lurgrt"},
        .Slang = {LUDUS_RG3_HYBRID_SHADOWS_SLANG_ORACLE_DIRECTORY, "rg2_hybrid_shadows_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL hybrid_reflections template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "hybrid_reflections",
        .Lusl = {LUDUS_RG3_HYBRID_REFLECTIONS_TEMPLATE_DIRECTORY, "rg2_hybrid_reflections_template.lurgrt"},
        .Slang = {LUDUS_RG3_HYBRID_REFLECTIONS_SLANG_ORACLE_DIRECTORY, "rg2_hybrid_reflections_slang_oracle.lurgrt"},
        .IsHotBenchmark = true,
    });
}

TEST_CASE("LUSL hybrid_indirect_diffuse template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "hybrid_indirect_diffuse",
        .Lusl = {LUDUS_RG3_HYBRID_INDIRECT_DIFFUSE_TEMPLATE_DIRECTORY, "rg2_hybrid_indirect_diffuse_template.lurgrt"},
        .Slang = {LUDUS_RG3_HYBRID_INDIRECT_DIFFUSE_SLANG_ORACLE_DIRECTORY,
                  "rg2_hybrid_indirect_diffuse_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL tiled_vbuffer_nee template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "tiled_vbuffer_nee",
        .Lusl = {LUDUS_RG3_TILED_VBUFFER_NEE_TEMPLATE_DIRECTORY, "rg2_tiled_vbuffer_nee_template.lurgrt"},
        .Slang = {LUDUS_RG3_TILED_VBUFFER_NEE_SLANG_ORACLE_DIRECTORY, "rg2_tiled_vbuffer_nee_slang_oracle.lurgrt"},
        .IsHotBenchmark = true,
    });
}

TEST_CASE("LUSL veach_guibas_mis template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "veach_guibas_mis",
        .Lusl = {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"},
        .Slang = {LUDUS_RG3_VEACH_GUIBAS_MIS_SLANG_ORACLE_DIRECTORY, "rg2_veach_guibas_mis_slang_oracle.lurgrt"},
        .IsHotBenchmark = true,
    });
}

TEST_CASE("LUSL line_sampling template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "line_sampling",
        .Lusl = {LUDUS_RG3_LINE_SAMPLING_TEMPLATE_DIRECTORY, "rg2_line_sampling_template.lurgrt"},
        .Slang = {LUDUS_RG3_LINE_SAMPLING_SLANG_ORACLE_DIRECTORY, "rg2_line_sampling_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL salesin_jarosz_lines template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "salesin_jarosz_lines",
        .Lusl = {LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY, "rg2_salesin_jarosz_lines_template.lurgrt"},
        .Slang = {LUDUS_RG3_SALESIN_JAROSZ_LINES_SLANG_ORACLE_DIRECTORY,
                  "rg2_salesin_jarosz_lines_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL polygonal_light_sampling template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "polygonal_light_sampling",
        .Lusl = {LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_TEMPLATE_DIRECTORY, "rg2_polygonal_light_sampling_template.lurgrt"},
        .Slang = {LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_SLANG_ORACLE_DIRECTORY,
                  "rg2_polygonal_light_sampling_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL slice_sampling_luminaire template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "slice_sampling_luminaire",
        .Lusl = {LUDUS_RG3_SLICE_SAMPLING_LUMINAIRE_TEMPLATE_DIRECTORY, "rg2_slice_sampling_luminaire_template.lurgrt"},
        .Slang = {LUDUS_RG3_SLICE_SAMPLING_LUMINAIRE_SLANG_ORACLE_DIRECTORY,
                  "rg2_slice_sampling_luminaire_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL one_more_vertex_nee template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "one_more_vertex_nee",
        .Lusl = {LUDUS_RG3_ONE_MORE_VERTEX_NEE_TEMPLATE_DIRECTORY, "rg2_one_more_vertex_nee_template.lurgrt"},
        .Slang = {LUDUS_RG3_ONE_MORE_VERTEX_NEE_SLANG_ORACLE_DIRECTORY, "rg2_one_more_vertex_nee_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL ris_projected_solid_angle template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "ris_projected_solid_angle",
        .Lusl = {LUDUS_RG3_RIS_PROJECTED_SOLID_ANGLE_TEMPLATE_DIRECTORY,
                 "rg2_ris_projected_solid_angle_template.lurgrt"},
        .Slang = {LUDUS_RG3_RIS_PROJECTED_SOLID_ANGLE_SLANG_ORACLE_DIRECTORY,
                  "rg2_ris_projected_solid_angle_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL rao_blackwell_mh template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "rao_blackwell_mh",
        .Lusl = {LUDUS_RG3_RAO_BLACKWELL_MH_TEMPLATE_DIRECTORY, "rg2_rao_blackwell_mh_template.lurgrt"},
        .Slang = {LUDUS_RG3_RAO_BLACKWELL_MH_SLANG_ORACLE_DIRECTORY, "rg2_rao_blackwell_mh_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL rough_pair_slice template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "rough_pair_slice",
        .Lusl = {LUDUS_RG3_ROUGH_PAIR_SLICE_TEMPLATE_DIRECTORY, "rg2_rough_pair_slice_template.lurgrt"},
        .Slang = {LUDUS_RG3_ROUGH_PAIR_SLICE_SLANG_ORACLE_DIRECTORY, "rg2_rough_pair_slice_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL wave_tracing template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "wave_tracing",
        .Lusl = {LUDUS_RG3_WAVE_TRACING_TEMPLATE_DIRECTORY, "rg2_wave_tracing_template.lurgrt"},
        .Slang = {LUDUS_RG3_WAVE_TRACING_SLANG_ORACLE_DIRECTORY, "rg2_wave_tracing_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL steinberg_plt template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "steinberg_plt",
        .Lusl = {LUDUS_RG3_STEINBERG_PLT_TEMPLATE_DIRECTORY, "rg2_steinberg_plt_template.lurgrt"},
        .Slang = {LUDUS_RG3_STEINBERG_PLT_SLANG_ORACLE_DIRECTORY, "rg2_steinberg_plt_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL steinberg_physical_optics template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "steinberg_physical_optics",
        .Lusl = {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_TEMPLATE_DIRECTORY,
                 "rg2_steinberg_physical_optics_template.lurgrt"},
        .Slang = {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_SLANG_ORACLE_DIRECTORY,
                  "rg2_steinberg_physical_optics_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL conditional_restir template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "conditional_restir",
        .Lusl = {LUDUS_RG3_CONDITIONAL_RESTIR_TEMPLATE_DIRECTORY, "rg2_conditional_restir_template.lurgrt"},
        .Slang = {LUDUS_RG3_CONDITIONAL_RESTIR_SLANG_ORACLE_DIRECTORY, "rg2_conditional_restir_slang_oracle.lurgrt"},
    });
}

TEST_CASE("LUSL restir_gi template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    // restir_gi uses scene_interface.kernel_linking "PerProgram" so all three configurations and
    // max-setting variants stay well under the 2 MiB SPIR-V artifact limit; per-configuration
    // RayProgram indices ({0, 1, 2, 3}) differ from the merged Slang oracle's indices ({0, 2, 3, 4}),
    // which decorrelates GetGraphPassIndex() random streams while preserving unbiased mean-RGB parity.
    CheckLuslTemplateParity(
    {
        .NameOrNull = "restir_gi",
        .Lusl = {LUDUS_RG3_RESTIR_GI_TEMPLATE_DIRECTORY, "rg2_restir_gi_template.lurgrt"},
        .Slang = {LUDUS_RG3_RESTIR_GI_SLANG_ORACLE_DIRECTORY, "rg2_restir_gi_slang_oracle.lurgrt"},
        .IsHotBenchmark = true,
        .IsDeterministicHash = false,
    });
}

TEST_CASE("LUSL guided_restir_fg_plus template matches its Slang original",
          "[render-graph][gpu][template][lusl-parity]")
{
    // Concurrent InterlockedCompareExchange photon linked-list prepending in photons.lusl varies
    // bucket traversal order across dispatches (even on Slang-vs-Slang control), so verify
    // zero failures and per-channel mean parity rather than bit-exact pixel hashes.
    CheckLuslTemplateParity(
    {
        .NameOrNull = "guided_restir_fg_plus",
        .Lusl = {LUDUS_RG3_GUIDED_RESTIR_FG_PLUS_TEMPLATE_DIRECTORY, "rg2_guided_restir_fg_plus_template.lurgrt"},
        .Slang = {LUDUS_RG3_GUIDED_RESTIR_FG_PLUS_SLANG_ORACLE_DIRECTORY,
                  "rg2_guided_restir_fg_plus_slang_oracle.lurgrt"},
        .IsDeterministicHash = false,
    });
}

TEST_CASE("LUSL restir_di template matches its Slang original", "[render-graph][gpu][template][lusl-parity]")
{
    CheckLuslTemplateParity(
    {
        .NameOrNull = "restir_di",
        .Lusl = {LUDUS_RG3_RESTIR_DIRECTORY, "rg2_restir_di.lurgrt"},
        .Slang = {LUDUS_RG3_RESTIR_DI_SLANG_ORACLE_DIRECTORY, "rg2_restir_di_slang_oracle.lurgrt"},
        .IsHotBenchmark = true,
    });
}

namespace
{
// Veach and Guibas MIS template tests. Thanks to Eric Veach and Leonidas J. Guibas, "Optimally
// Combining Sampling Techniques for Monte Carlo Rendering", SIGGRAPH 1995, pp. 419-428,
// https://doi.org/10.1145/218380.218498 : the template combines their light and BSDF strategies and
// exports each strategy alone, so these tests check the estimator's unbiasedness and its lower noise.

/// Shade passes of the template, in its output order: MIS (the graph's color output), then each strategy alone.
constexpr usize VEACH_GUIBAS_OUTPUT_COUNT = 3;
/// Index of the first shade pass; pass 0 records the primary hits.
constexpr usize VEACH_GUIBAS_FIRST_SHADE_PASS = 1;
constexpr usize VEACH_GUIBAS_MIS = 0;
constexpr usize VEACH_GUIBAS_LIGHT_SAMPLING = 1;
constexpr usize VEACH_GUIBAS_BSDF_SAMPLING = 2;
constexpr uint64 VEACH_GUIBAS_TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;

/// Glossy metal on the white surfaces and a grey sky through the open front. For highlights of the
/// ceiling light and for the sky, BSDF sampling has the higher density, while light sampling suits
/// the diffuse red and green walls: as in Veach and Guibas's glossy-plate scene, neither strategy is
/// good everywhere.
void MakeRoomGlossy(CornellBox& inoutRoom)
{
    constexpr float32 GLOSSY_ROUGHNESS = .3F;
    constexpr float32 SKY_RADIANCE = .5F;
    inoutRoom.Materials[CORNELL_WHITE].Metallic = 1;
    inoutRoom.Materials[CORNELL_WHITE].Roughness = GLOSSY_ROUGHNESS;
    inoutRoom.Inputs.Environment = {SKY_RADIANCE, SKY_RADIANCE, SKY_RADIANCE};
}

/// A runtime graph initialized for one room, with the package storage its programs borrow.
struct PreparedGraph final
{
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    renderer::RenderGraphPlan Plan;
    renderer::RenderGraphPrograms Programs;
    renderer::RenderGraph Graph;
    ExportExtent Extent;

    /// @param room A scene fixture exposing Meshes, Items, Cameras and Inputs, such as CornellBox.
    /// @param revision Scene and camera revision; a different revision reseeds sampling.
    /// @param extent The render size of the graph's view-relative resources; the surface keeps the fixture's size.
    template <typename Room>
    PreparedGraph(const GraphGpuFixture& fixture,
                  const PackageLocation& location,
                  const Room& room,
                  uint64 revision,
                  ExportExtent extent = {})
        : Package(LoadPackage(location)), Plan(Package->GetPlan()),
          Programs(
              Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment())),
          Extent(extent)
    {
        wait(Graph.Initialize(fixture.Device, Plan, Programs, nullptr, Extent.Width, Extent.Height));
        Update(room, revision);
    }
    PreparedGraph(const PreparedGraph&) = delete;
    PreparedGraph& operator=(const PreparedGraph&) = delete;

    /// Publish the room under a scene and camera revision, which restarts accumulation; a different revision reseeds
    /// sampling.
    template <typename Room>
    void Update(const Room& room, uint64 revision)
    {
        renderer::RenderGraphReport report;
        const rhi::RasterStatus updated = Graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                       {room.Items.GetData(), room.Items.GetSize()},
                                                       {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                       revision,
                                                       renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                       report,
                                                       &room.Inputs,
                                                       revision);
        // A rejected scene names the byte ceiling it exceeded (renderer::SceneMemoryBudget).
        INFO("scene budget " << static_cast<uint32>(report.SceneDiagnostics.ExceededBudget) << " required "
                             << report.SceneDiagnostics.RequiredBytes << " available "
                             << report.SceneDiagnostics.AvailableBytes);
        wait(updated);
    }

    /// The single exported color resource of a reference graph.
    [[nodiscard]] uint32 GetOnlyExport() const
    {
        uint32 output = 0;
        usize exportCount = 0;
        for (uint32 resource = 0; resource < Plan.Resources.GetSize(); ++resource)
        {
            output = Plan.Resources[resource].IsExported == 1 ? resource : output;
            exportCount += Plan.Resources[resource].IsExported == 1 ? 1 : 0;
        }
        REQUIRE(exportCount == 1);
        return output;
    }

    /// The template's exports, identified by the shade pass that writes each one.
    [[nodiscard]] StaticArray<uint32, VEACH_GUIBAS_OUTPUT_COUNT> GetVeachGuibasExports() const
    {
        REQUIRE(Plan.Passes.GetSize() == VEACH_GUIBAS_FIRST_SHADE_PASS + VEACH_GUIBAS_OUTPUT_COUNT);
        StaticArray<uint32, VEACH_GUIBAS_OUTPUT_COUNT> exports{};
        for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
        {
            exports[output] = Plan.Passes[VEACH_GUIBAS_FIRST_SHADE_PASS + output].Color;
            REQUIRE(exports[output] < Plan.Resources.GetSize());
            REQUIRE(Plan.Resources[exports[output]].IsExported == 1);
        }
        REQUIRE(exports[VEACH_GUIBAS_MIS] != exports[VEACH_GUIBAS_LIGHT_SAMPLING]);
        REQUIRE(exports[VEACH_GUIBAS_MIS] != exports[VEACH_GUIBAS_BSDF_SAMPLING]);
        REQUIRE(exports[VEACH_GUIBAS_LIGHT_SAMPLING] != exports[VEACH_GUIBAS_BSDF_SAMPLING]);
        return exports;
    }

private:
    void wait(rhi::RasterStatus initial)
    {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
        {
            status = Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
};

// The diagnostic decodes the template's private tile_table.slang record. A mismatch fails
// the benchmark instead of silently reporting stale work counts for a different layout.
constexpr uint32 TILED_PROFILE_TILE_PIXELS = 16;
constexpr usize TILED_PROFILE_RECORD_WORDS = 256;
constexpr usize TILED_PROFILE_HEADER_WORDS = 2;
constexpr usize TILED_PROFILE_BINS_PER_WORD = 4;
constexpr usize TILED_PROFILE_BIN_CAPACITY =
    (TILED_PROFILE_RECORD_WORDS - TILED_PROFILE_HEADER_WORDS) * TILED_PROFILE_BINS_PER_WORD;
constexpr usize TILED_PROFILE_RECORD_UINTS = TILED_PROFILE_RECORD_WORDS * TILED_PROFILE_BINS_PER_WORD;
constexpr usize TILED_PROFILE_RECORD_BYTES = TILED_PROFILE_RECORD_UINTS * sizeof(uint32);
constexpr usize TILED_PROFILE_PREFIX_PASS = 2;
constexpr usize TILED_PROFILE_KERNEL_COUNT = 3;
constexpr uint32 TILED_PROFILE_WARMUP = 12;
constexpr uint32 TILED_PROFILE_SAMPLES = 44;

struct TiledEmitterProfileScene final
{
    static constexpr usize MATERIAL_COUNT = 2;
    StaticArray<math::Vector3, VERTEX_COUNT> ReceiverPositionsMesh{{{-4, -4, .5F}, {4, -4, .5F}, {0, 4, .5F}}};
    StaticArray<uint32, INDEX_COUNT> Indices{{0, 2, 1}};
    StaticArray<uint32, MATERIAL_COUNT> Bindings{{0, 1}};
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> Meshes{};
    Array<renderer::RenderGraphItem> Items;
    StaticArray<renderer::ViewDescription, TABLE_COUNT> Cameras{};
    renderer::SceneShaderInputs Inputs;

    TiledEmitterProfileScene(const GraphGpuFixture& fixture, usize emitterCount)
    {
        Materials[1].Emission = {8, 8, 8};
        Materials[1].IsEmissionTwoSided = true;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Meshes[0].Geometry = {ReceiverPositionsMesh.GetData(),
                              ReceiverPositionsMesh.GetSize(),
                              Indices.GetData(),
                              Indices.GetSize()};
        Meshes[0].MaterialBindings = {&Bindings[0], 1};
        Meshes[1] = fixture.Meshes[0];
        Meshes[1].Geometry.Indices = Indices.GetData();
        Meshes[1].MaterialBindings = {&Bindings[1], 1};
        REQUIRE(Items.TryResize(emitterCount + 1) == true);
        Items[0] = fixture.Items[0];
        Cameras[0].OrthographicCamera = true;
        constexpr usize EMITTER_COLUMNS = 32;
        for (usize emitter = 0; emitter < emitterCount; ++emitter)
        {
            renderer::RenderGraphItem& item = Items[emitter + 1];
            item.SourceId = emitter + 2;
            item.MeshIndex = 1;
            item.MeshToWorld.Translation = {2 + static_cast<float32>(emitter % EMITTER_COLUMNS),
                                            // NOLINTNEXTLINE(bugprone-integer-division): the emitter grid row index
                                            static_cast<float32>(emitter / EMITTER_COLUMNS),
                                            -.4F};
        }
    }
};

struct TiledEmitterGap final
{
    bool IsAvailable = false;
    int64 SeparationNanoseconds = 0;
    uint64 UncoveredNanoseconds = 0;
};

struct TiledEmitterFrameTiming final
{
    float64 FrameNanoseconds = 0;
    StaticArray<float64, TILED_PROFILE_KERNEL_COUNT> KernelNanoseconds{};
    StaticArray<uint32, TILED_PROFILE_KERNEL_COUNT> Ordinals{};
    StaticArray<TiledEmitterGap, TILED_PROFILE_KERNEL_COUNT - 1> Gaps{};
    uint64 ClockUncertaintyNanoseconds = 0;
};

TiledEmitterGap MeasureTiledEmitterGap(const rhi::GpuPassTimings& timings, usize first, usize last)
{
    const rhi::GpuPassTiming& before = timings.Passes[first];
    const rhi::GpuPassTiming& after = timings.Passes[last];
    TiledEmitterGap result;
    uint64 coveredUntil = before.EndTicks;
    uint64 previousStart = before.StartTicks;
    for (usize operation = first; operation <= last; ++operation)
    {
        const rhi::GpuPassTiming& pass = timings.Passes[operation];
        if (pass.HasCpuInterval == false || pass.StartTicks < previousStart)
        {
            return {};
        }
        previousStart = pass.StartTicks;
        // Subtract the stage intervals of any recorded operations inside the span.
        const uint64 start = math::Min(pass.StartTicks, after.StartTicks);
        if (operation > first && start > coveredUntil)
        {
            result.UncoveredNanoseconds += start - coveredUntil;
        }
        coveredUntil = math::Max(coveredUntil, pass.EndTicks);
    }
    result.IsAvailable = true;
    result.SeparationNanoseconds = static_cast<int64>(after.StartTicks) - static_cast<int64>(before.EndTicks);
    return result;
}

TiledEmitterFrameTiming ReadTiledEmitterTiming(const PreparedGraph& graph, rhi::DeviceHandle device)
{
    TiledEmitterFrameTiming result;
    rhi::GpuTiming frame;
    REQUIRE(rhi::GetGpuTiming(device, frame) == rhi::RasterStatus::Ready);
    REQUIRE(frame.State == rhi::GpuTimingState::Available);
    REQUIRE(frame.DurationNanoseconds > 0);
    result.FrameNanoseconds = frame.DurationNanoseconds;
    rhi::GpuPassTimings timings;
    REQUIRE(rhi::GetGpuPassTimings(device, timings) == rhi::RasterStatus::Ready);
    REQUIRE(timings.State == rhi::GpuTimingState::Available);
    REQUIRE(timings.DroppedPasses == 0);
    result.ClockUncertaintyNanoseconds = timings.ClockUncertaintyNanoseconds;
    const BorrowedView<const char> sequence = graph.Plan.PassNames[1];
    const std::string_view scope{sequence.GetDataOrNull(), sequence.GetSize()};
    usize previous = 0;
    usize kernel = 0;
    for (usize operation = 0; operation < timings.Count; ++operation)
    {
        const rhi::GpuPassTiming& pass = timings.Passes[operation];
        if (pass.Kind != rhi::GpuPassKind::Compute)
        {
            continue;
        }
        REQUIRE(kernel < result.KernelNanoseconds.GetSize());
        const std::string_view outer{pass.Scope.Name.GetData()};
        const std::string_view inner{pass.InnerScope.Name.GetData()};
        CAPTURE(kernel, operation, scope, outer, inner, pass.ScopePassIndex);
        // Ordered ray-sequence compute callbacks appear in cooked pass order inside the tiles scope.
        REQUIRE(outer == scope);
        REQUIRE(inner == "GPU preview transport");
        REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
        result.KernelNanoseconds[kernel] = pass.Timing.DurationNanoseconds;
        result.Ordinals[kernel] = pass.ScopePassIndex;
        if (kernel > 0)
        {
            REQUIRE(result.Ordinals[kernel] > result.Ordinals[kernel - 1]);
            result.Gaps[kernel - 1] = MeasureTiledEmitterGap(timings, previous, operation);
        }
        previous = operation;
        ++kernel;
    }
    REQUIRE(kernel == result.KernelNanoseconds.GetSize());
    return result;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the tile, then its expected emitter count
void CheckTiledEmitterRecord(rhi::DeviceHandle device, rhi::BufferHandle table, usize tileIndex, usize emitterCount)
{
    StaticArray<uint32, TILED_PROFILE_RECORD_UINTS> words{};
    const usize offset = tileIndex * TILED_PROFILE_RECORD_BYTES;
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus status = rhi::RequestBufferReadback(device, table, offset, TILED_PROFILE_RECORD_BYTES, ticket);
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FRAME_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(words.GetData()), TILED_PROFILE_RECORD_BYTES) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    const usize bins = math::Min(emitterCount, TILED_PROFILE_BIN_CAPACITY);
    CHECK(words[0] == bins);
    CHECK(words[1] == emitterCount);
    CHECK((words[3] == 0) == (bins == 0));
    if (bins > 0)
    {
        // Finite nonnegative binary32 values preserve numerical order in their uint32 encoding.
        constexpr uint32 POSITIVE_INFINITY_BITS = 0x7f800000U;
        REQUIRE(words[2] > 0);
        REQUIRE(words[2] < POSITIVE_INFINITY_BITS);
        uint32 previous = 0;
        for (usize bin = 0; bin < bins; ++bin)
        {
            const uint32 cumulative = words[TILED_PROFILE_HEADER_WORDS * TILED_PROFILE_BINS_PER_WORD + bin];
            REQUIRE(cumulative > previous);
            previous = cumulative;
        }
        CHECK(previous == words[2]);
    }
}

void ProfileTiledEmitters(const GraphGpuFixture& fixture, ExportExtent extent, usize emitterCount)
{
    const PackageLocation location{LUDUS_RG3_TILED_VBUFFER_NEE_TEMPLATE_DIRECTORY,
                                   "rg2_tiled_vbuffer_nee_template.lurgrt"};
    const TiledEmitterProfileScene scene(fixture, emitterCount);
    PreparedGraph graph(fixture, location, scene, 1, extent);
    REQUIRE(graph.Plan.Passes.GetSize() == TILED_PROFILE_KERNEL_COUNT + 1);
    REQUIRE(graph.Plan.PassNames.GetSize() == graph.Plan.Passes.GetSize());
    const uint64 pixels = uint64{extent.Width} * extent.Height;
    renderer::RenderGraphRayWorkload workload;
    REQUIRE(graph.Graph.GetRayWorkload(workload) == rhi::RasterStatus::Ready);
    REQUIRE(workload.Lights == emitterCount);
    REQUIRE(workload.Pixels == pixels * TILED_PROFILE_KERNEL_COUNT);
    StaticArray<TiledEmitterFrameTiming, TILED_PROFILE_SAMPLES - TILED_PROFILE_WARMUP> frames{};
    for (uint32 frame = 0; frame < TILED_PROFILE_SAMPLES; ++frame)
    {
        REQUIRE(rhi::ArmGpuTiming(fixture.Device) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        RenderFrame(graph.Graph, fixture);
        const TiledEmitterFrameTiming timing = ReadTiledEmitterTiming(graph, fixture.Device);
        if (frame >= TILED_PROFILE_WARMUP)
        {
            frames[frame - TILED_PROFILE_WARMUP] = timing;
        }
    }
    REQUIRE(graph.Graph.GetSubmittedRaySamples() == TILED_PROFILE_SAMPLES);
    const usize tileColumns = (extent.Width + TILED_PROFILE_TILE_PIXELS - 1) / TILED_PROFILE_TILE_PIXELS;
    const usize tileRows = (extent.Height + TILED_PROFILE_TILE_PIXELS - 1) / TILED_PROFILE_TILE_PIXELS;
    const usize tiles = tileColumns * tileRows;
    const bool hasOverflow = emitterCount > TILED_PROFILE_BIN_CAPACITY;
    const usize bins = math::Min(emitterCount, TILED_PROFILE_BIN_CAPACITY);
    const usize scoredBins = hasOverflow == true ? bins - 1 : bins;
    const usize packedWords = (bins + TILED_PROFILE_BINS_PER_WORD - 1) / TILED_PROFILE_BINS_PER_WORD;
    rhi::BufferHandle table;
    usize bufferBytes = 0;
    const uint32 resource = graph.Plan.Passes[TILED_PROFILE_PREFIX_PASS].Buffer0;
    REQUIRE(graph.Graph.GetPersistentBuffer(resource, table, bufferBytes) == rhi::RasterStatus::Ready);
    const usize eligibleTiles = math::Min(tiles, bufferBytes / TILED_PROFILE_RECORD_BYTES);
    REQUIRE(eligibleTiles > 0);
    // Read a full tile and the last admitted tile after timing, with no shader instrumentation.
    CheckTiledEmitterRecord(fixture.Device, table, 0, emitterCount);
    CheckTiledEmitterRecord(fixture.Device, table, eligibleTiles - 1, emitterCount);
    const usize uniformTiles = emitterCount > 0 ? tiles - eligibleTiles : 0;
    const uint32 groupWidth = graph.Programs.RayCompute.WorkgroupSize[0];
    const uint32 groupHeight = graph.Programs.RayCompute.WorkgroupSize[1];
    REQUIRE(groupWidth > 0);
    REQUIRE(groupHeight > 0);
    const uint64 lanes = (uint64{(extent.Width + groupWidth - 1) / groupWidth} * groupWidth) *
                         (uint64{(extent.Height + groupHeight - 1) / groupHeight} * groupHeight);
    const BorrowedView<const char> sequence = graph.Plan.PassNames[1];
    const std::string_view scope{sequence.GetDataOrNull(), sequence.GetSize()};
    const StaticArray<uint32, TILED_PROFILE_KERNEL_COUNT>& ordinals = frames[0].Ordinals;
    WARN("tiled-profile " << extent.Width << 'x' << extent.Height << " emitters=" << workload.Lights
                          << " pixels=" << pixels << " lanes=" << lanes << " tiles=" << tiles
                          << " eligible_tiles=" << eligibleTiles << " uniform_tiles=" << uniformTiles
                          << " scored_bins=" << scoredBins << " packed_words=" << packedWords
                          << " path=" << (hasOverflow == true ? "overflow" : (bins == 0 ? "no-emitters" : "cdf"))
                          << " scope=" << scope << " ordinals=" << ordinals[0] << ',' << ordinals[1] << ','
                          << ordinals[2]);
    std::string rows;
    for (const TiledEmitterFrameTiming& timing : frames)
    {
        for (usize kernel = 0; kernel < ordinals.GetSize(); ++kernel)
        {
            REQUIRE(timing.Ordinals[kernel] == ordinals[kernel]);
        }
        rows += "\ntiled-sample " + std::to_string(timing.FrameNanoseconds);
        for (const float64 duration : timing.KernelNanoseconds)
        {
            rows += ' ' + std::to_string(duration);
        }
        for (const TiledEmitterGap& gap : timing.Gaps)
        {
            if (gap.IsAvailable == true)
            {
                rows += ' ' + std::to_string(gap.SeparationNanoseconds);
                rows += ' ' + std::to_string(gap.UncoveredNanoseconds);
            }
            else
            {
                rows += " unavailable unavailable";
            }
        }
        rows += ' ' + std::to_string(timing.ClockUncertaintyNanoseconds);
    }
    rows += '\n';
    REQUIRE(std::fputs(rows.c_str(), stdout) >= 0);
}

TEST_CASE("Profile the cooked tiled visibility-buffer emitter passes", "[.tiled-emitter-profile]")
{
    const GraphGpuFixture fixture(true);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == rhi::RasterStatus::Ready);
    WARN("tiled-adapter " << adapter.Name << " driver=" << adapter.DriverVersion);
    constexpr ExportExtent UNDERSIZED{17, 17};
    constexpr ExportExtent SMALL{257, 145};
    constexpr ExportExtent LARGE{513, 289};
    constexpr usize HALF_CAPACITY = TILED_PROFILE_BIN_CAPACITY / 2;
    ProfileTiledEmitters(fixture, UNDERSIZED, 2);
    ProfileTiledEmitters(fixture, SMALL, 0);
    ProfileTiledEmitters(fixture, SMALL, 2);
    ProfileTiledEmitters(fixture, SMALL, HALF_CAPACITY);
    ProfileTiledEmitters(fixture, SMALL, TILED_PROFILE_BIN_CAPACITY - 1);
    ProfileTiledEmitters(fixture, SMALL, TILED_PROFILE_BIN_CAPACITY);
    ProfileTiledEmitters(fixture, SMALL, TILED_PROFILE_BIN_CAPACITY + 1);
    ProfileTiledEmitters(fixture, LARGE, 2);
    ProfileTiledEmitters(fixture, LARGE, TILED_PROFILE_BIN_CAPACITY + 1);
}

/// Render frameCount frames of the template and read each output's running mean after the last one.
void RenderVeachGuibasOutputs(PreparedGraph& inoutTemplate,
                              const GraphGpuFixture& fixture,
                              usize frameCount,
                              StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT>& outPixels)
{
    const StaticArray<uint32, VEACH_GUIBAS_OUTPUT_COUNT> exports = inoutTemplate.GetVeachGuibasExports();
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutTemplate.Graph, fixture);
    }
    for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
    {
        ReadExport(inoutTemplate.Graph, fixture, exports[output], inoutTemplate.Extent, outPixels[output]);
        // Invalid hit records, exhausted budgets and failed queries would show magenta.
        REQUIRE(CountFailurePixels(outPixels[output]) == 0);
    }
}

/// Number of pixels whose RGB channels differ by more than channelTolerance.
usize CountDifferingPixels(const Array<uint8>& first, const Array<uint8>& second, uint8 channelTolerance)
{
    REQUIRE(first.GetSize() == second.GetSize());
    usize differingPixels = 0;
    for (usize address = 0; address + 3 < first.GetSize(); address += 4)
    {
        bool isDifferent = false;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const uint8 high = math::Max(first[address + channel], second[address + channel]);
            const uint8 low = math::Min(first[address + channel], second[address + channel]);
            isDifferent = isDifferent == true || high - low > channelTolerance;
        }
        differingPixels += isDifferent == true ? 1 : 0;
    }
    return differingPixels;
}

/// Mean squared error of decoded linear radiance against a converged image, over pixels and RGB channels.
float64 ComputeMeanSquaredError(const Array<uint8>& pixels, const Array<uint8>& converged)
{
    REQUIRE(pixels.GetSize() == converged.GetSize());
    float64 sum = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 difference = static_cast<float64>(DecodeToneMapped(pixels[address + channel])) -
                                       static_cast<float64>(DecodeToneMapped(converged[address + channel]));
            sum += difference * difference;
        }
    }
    constexpr float64 CHANNEL_COUNT = 3;
    const usize pixelCount = pixels.GetSize() / 4;
    return sum / (static_cast<float64>(pixelCount) * CHANNEL_COUNT);
}

/// Mean squared error of the tone-mapped RGB values in [0, 1] against a converged image. Unlike
/// ComputeMeanSquaredError it stays bounded where a pixel sees a bright emitter directly: there, inverting the tone map
/// turns one byte of antialiasing difference into a large radiance error that would dominate any comparison.
float64 ComputeDisplayMeanSquaredError(const Array<uint8>& pixels, const Array<uint8>& converged)
{
    REQUIRE(pixels.GetSize() == converged.GetSize());
    constexpr float64 MAXIMUM_CHANNEL = 255;
    float64 sum = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 difference =
                (static_cast<float64>(pixels[address + channel]) - static_cast<float64>(converged[address + channel])) /
                MAXIMUM_CHANNEL;
            sum += difference * difference;
        }
    }
    constexpr float64 CHANNEL_COUNT = 3;
    const usize pixelCount = pixels.GetSize() / 4;
    return sum / (static_cast<float64>(pixelCount) * CHANNEL_COUNT);
}

/// Image means agree within a relative tolerance in every channel.
void CheckMeansAgree(const math::Vector3& mean, const math::Vector3& expected, float32 relativeTolerance)
{
    CHECK(math::Abs(mean.X - expected.X) < relativeTolerance * expected.X);
    CHECK(math::Abs(mean.Y - expected.Y) < relativeTolerance * expected.Y);
    CHECK(math::Abs(mean.Z - expected.Z) < relativeTolerance * expected.Z);
}
} // namespace

TEST_CASE("The Veach and Guibas MIS template matches single-pass references for each of its three outputs",
          "[render-graph][gpu][veach-guibas][template]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    MakeRoomGlossy(room);
    PreparedGraph mis(fixture,
                      {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"},
                      room,
                      1);
    CheckSameStage(mis.Programs.RayCompute,
                   packages::rg2_veach_guibas_mis_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                         shaders::renderer_composite::Fragment())
                       .RayCompute);
    REQUIRE(mis.Programs.HasPersistentRayBuffers == true);
    REQUIRE(renderer::RequiresHardwareRayTracing(mis.Plan) == true);
    // The primary-hits pass, then one shade pass per output with its own Accumulate and ToneMap.
    for (usize pass = 0; pass < mis.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(mis.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK((mis.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= VEACH_GUIBAS_FIRST_SHADE_PASS));
        CHECK((mis.Plan.Passes[pass].ToneMappingExposure == 1) == (pass >= VEACH_GUIBAS_FIRST_SHADE_PASS));
    }
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
    // Both graphs accumulate a running mean; compare after the same number of samples.
    constexpr usize FRAME_COUNT = 64;
    RenderVeachGuibasOutputs(mis, fixture, FRAME_COUNT, pixels);

    const StaticArray<PackageLocation, VEACH_GUIBAS_OUTPUT_COUNT> references{{
        {LUDUS_RG3_VEACH_GUIBAS_REFERENCE_MIS_DIRECTORY, "rg2_veach_guibas_reference_mis.lurgrt"},
        {LUDUS_RG3_VEACH_GUIBAS_REFERENCE_LIGHT_SAMPLING_DIRECTORY, "rg2_veach_guibas_reference_light_sampling.lurgrt"},
        {LUDUS_RG3_VEACH_GUIBAS_REFERENCE_BSDF_SAMPLING_DIRECTORY, "rg2_veach_guibas_reference_bsdf_sampling.lurgrt"},
    }};
    for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
    {
        PreparedGraph reference(fixture, references[output], room, 1);
        REQUIRE(reference.Plan.Passes.GetSize() == 1);
        const uint32 referenceOutput = reference.GetOnlyExport();
        Array<uint8> referencePixels;
        for (usize frame = 0; frame < FRAME_COUNT; ++frame)
        {
            RenderExport(reference.Graph, fixture, referenceOutput, {}, referencePixels);
        }
        REQUIRE(CountFailurePixels(referencePixels) == 0);
        const math::Vector3 mean = ComputeMeanRadiance(pixels[output]);
        const math::Vector3 referenceMean = ComputeMeanRadiance(referencePixels);
        INFO("output " << output << ": template mean=" << mean.X << ',' << mean.Y << ',' << mean.Z
                       << ", reference mean=" << referenceMean.X << ',' << referenceMean.Y << ',' << referenceMean.Z);
        constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
        CHECK(mean.X > MINIMUM_MEAN_RADIANCE);
        // Each reference draws jitter, light selection, light shape and BSDF direction from its
        // automatic stream in the order of the template's explicit ranges ([0, 2), then [2, 9)), so
        // each sample sees the same random values: on Metal the images are byte-identical. The
        // tolerances allow other backends to contract floating-point operations differently in the
        // two kernels. A 2% mean difference also exceeds the Monte Carlo error of 64 samples per pixel.
        constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
        CheckMeansAgree(mean, referenceMean, RELATIVE_MEAN_TOLERANCE);
        // At most one pixel in a thousand, for shadow or BSDF rays that graze an edge differently.
        constexpr uint8 CHANNEL_TOLERANCE = 2;
        constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
        CHECK(CountDifferingPixels(pixels[output], referencePixels, CHANNEL_TOLERANCE) <=
              static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);
    }
}

namespace
{
constexpr usize EDGE_LIT_WALL_VERTEX_COUNT = 8;
constexpr usize EDGE_LIT_WALL_TRIANGLE_COUNT = 4;
constexpr usize EDGE_LIT_WALL_MATERIAL_COUNT = 2;
constexpr uint32 EDGE_LIT_WALL = 0;
constexpr uint32 EDGE_LIT_WALL_EMITTER = 1;

/// A Lambertian wall at z = -1 up to the plane y = 1.1 of a downward-facing ceiling emitter, both as two-triangle fans,
/// seen by the Cornell room's camera. The wall's top edge is the edge opposite the first corner of its second triangle,
/// where a hardware intersector's two separately rounded barycentrics can sum above one. The mesh borrows this object's
/// arrays, so it is neither copied nor moved.
struct EdgeLitWall final
{
    StaticArray<math::Vector3, EDGE_LIT_WALL_VERTEX_COUNT> PositionsWorld{{
        {-3.2F, -2.2F, -1.F},
        {3.2F, -2.2F, -1.F},
        {3.2F, 1.1F, -1.F},
        {-3.2F, 1.1F, -1.F},
        // Counterclockwise seen from below, so the emitter's geometric normal faces -y.
        {-.8F, 1.1F, -.8F},
        {.8F, 1.1F, -.8F},
        {.8F, 1.1F, .2F},
        {-.8F, 1.1F, .2F},
    }};
    StaticArray<uint32, EDGE_LIT_WALL_TRIANGLE_COUNT * 3> Indices{{0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7}};
    StaticArray<uint32, EDGE_LIT_WALL_TRIANGLE_COUNT> Slots{
        {EDGE_LIT_WALL, EDGE_LIT_WALL, EDGE_LIT_WALL_EMITTER, EDGE_LIT_WALL_EMITTER}};
    StaticArray<uint32, EDGE_LIT_WALL_MATERIAL_COUNT> Bindings{{EDGE_LIT_WALL, EDGE_LIT_WALL_EMITTER}};
    StaticArray<renderer::SceneShaderMaterial, EDGE_LIT_WALL_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;

    EdgeLitWall()
    {
        for (renderer::SceneShaderMaterial& material : Materials)
        {
            material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
            material.BaseColor = {};
        }
        Materials[EDGE_LIT_WALL].BaseColor = {.8F, .5F, .25F};
        Materials[EDGE_LIT_WALL_EMITTER].Emission = {6, 6, 6};
        Meshes[0].Geometry = {PositionsWorld.GetData(), PositionsWorld.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    EdgeLitWall(const EdgeLitWall&) = delete;
    EdgeLitWall& operator=(const EdgeLitWall&) = delete;
};
} // namespace

TEST_CASE("Native primary hits on a triangle's edge rebuild their surface in the Veach and Guibas shade passes",
          "[render-graph][gpu][veach-guibas][template][native-barycentrics]")
{
    // Metal's intersector returned barycentrics summing just above one for one jittered camera ray on the wall's top
    // edge in each of these revisions. The primary pass recorded the hit, and every shade pass then failed to rebuild
    // its surface (GetSurfaceHit accepts only the closed triangle) and latched the pixel magenta, under SceneData.
    GraphGpuFixture fixture;
    const EdgeLitWall room;
    constexpr usize FAILING_REVISION_COUNT = 2;
    constexpr StaticArray<uint64, FAILING_REVISION_COUNT> FAILING_REVISIONS{{1017, 1041}};
    constexpr usize FRAME_COUNT = 64;
    for (const uint64 revision : FAILING_REVISIONS)
    {
        INFO("revision " << revision);
        PreparedGraph graph(fixture,
                            {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"},
                            room,
                            revision);
        StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
        RenderVeachGuibasOutputs(graph, fixture, FRAME_COUNT, pixels);
    }
}

TEST_CASE("Veach and Guibas MIS gives a directional light full weight",
          "[render-graph][gpu][veach-guibas][template][mis]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    room.Materials[CORNELL_LIGHT].Emission = {};
    room.Inputs.Environment = {};
    renderer::DirectLight sun;
    sun.SourceId = 1;
    sun.Kind = renderer::LightKind::Directional;
    sun.Direction = {0, 0, -1};
    room.Inputs.Lights = {&sun, 1};

    PreparedGraph graph(fixture,
                        {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"},
                        room,
                        1);
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
    RenderVeachGuibasOutputs(graph, fixture, 1, pixels);
    CHECK(ComputeMeanRadiance(pixels[VEACH_GUIBAS_MIS]).X > 0);
    CHECK(ComputeMeanRadiance(pixels[VEACH_GUIBAS_BSDF_SAMPLING]).X == 0);
    CHECK(CountDifferingPixels(pixels[VEACH_GUIBAS_MIS], pixels[VEACH_GUIBAS_LIGHT_SAMPLING], 0) == 0);
}

TEST_CASE("Every MIS heuristic of the Veach and Guibas template estimates the same integral as each strategy alone",
          "[render-graph][gpu][veach-guibas][template][mis]")
{
    // Veach and Guibas's multi-sample estimator is unbiased whenever the strategy weights sum to one.
    // Each heuristic variant (the same sources with another MIS_HEURISTIC setting) must therefore
    // converge to what light sampling alone estimates; so must BSDF sampling alone, since the room has
    // no delta light that BSDF sampling could miss.
    GraphGpuFixture fixture;
    CornellBox room;
    MakeRoomGlossy(room);
    PackageLocation heuristic{LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"};
    SECTION("power (default)") {}
    SECTION("balance")
    {
        heuristic = {LUDUS_RG3_VEACH_GUIBAS_MIS_BALANCE_DIRECTORY, "rg2_veach_guibas_mis_balance.lurgrt"};
    }
    SECTION("cutoff")
    {
        heuristic = {LUDUS_RG3_VEACH_GUIBAS_MIS_CUTOFF_DIRECTORY, "rg2_veach_guibas_mis_cutoff.lurgrt"};
    }
    SECTION("maximum")
    {
        heuristic = {LUDUS_RG3_VEACH_GUIBAS_MIS_MAXIMUM_DIRECTORY, "rg2_veach_guibas_mis_maximum.lurgrt"};
    }
    PreparedGraph graph(fixture, heuristic, room, 1);
    constexpr usize FRAME_COUNT = 256;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
    RenderVeachGuibasOutputs(graph, fixture, FRAME_COUNT, pixels);
    const math::Vector3 mis = ComputeMeanRadiance(pixels[VEACH_GUIBAS_MIS]);
    const math::Vector3 lightSampling = ComputeMeanRadiance(pixels[VEACH_GUIBAS_LIGHT_SAMPLING]);
    const math::Vector3 bsdfSampling = ComputeMeanRadiance(pixels[VEACH_GUIBAS_BSDF_SAMPLING]);
    // MIS and light sampling share the light strategy's random values, so the images differ only through
    // the weights and the BSDF strategy. A difference in many pixels shows that the BSDF strategy contributes.
    constexpr uint8 CHANNEL_TOLERANCE = 2;
    const usize differingPixels =
        CountDifferingPixels(pixels[VEACH_GUIBAS_MIS], pixels[VEACH_GUIBAS_LIGHT_SAMPLING], CHANNEL_TOLERANCE);
    INFO("MIS mean=" << mis.X << ',' << mis.Y << ',' << mis.Z << ", light sampling mean=" << lightSampling.X << ','
                     << lightSampling.Y << ',' << lightSampling.Z << ", BSDF sampling mean=" << bsdfSampling.X << ','
                     << bsdfSampling.Y << ',' << bsdfSampling.Z << ", differing pixels=" << differingPixels);
    constexpr usize DIFFERING_PIXEL_DIVISOR = 10;
    CHECK(differingPixels > static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(lightSampling.X > MINIMUM_MEAN_RADIANCE);
    // Estimates of one integral, compared after decoding the tone-mapped running means. With 256
    // samples per pixel the image-mean Monte Carlo difference stays well below 2%.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CheckMeansAgree(mis, lightSampling, RELATIVE_MEAN_TOLERANCE);
    CheckMeansAgree(bsdfSampling, lightSampling, RELATIVE_MEAN_TOLERANCE);
}

TEST_CASE("A graph refuses a ray scene over its CPU ceiling again without rebuilding it",
          "[render-graph][gpu][ray][capacity]")
{
    // Building a large World's ray scene and BVH takes seconds on the caller's thread. The editor offers the World
    // again for every camera revision, and its waiting candidate asks for it on every tick, so a scene that cannot
    // fit used to be rebuilt over and over (issue 2735). Each refusal is measured once per extent.
    GraphGpuFixture fixture;
    CornellBox room;
    core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    // Too small for any scene, while large enough to create the ray context.
    constexpr usize TINY_RAY_CPU_BYTES = usize{256} * 1024;
    renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(TINY_RAY_CPU_BYTES);
    renderer::RenderGraph graph;
    rhi::RasterStatus status = graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
    renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(0);
    const uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
    {
        status = graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 sceneRevision, uint64 contentRevision) {
        report = {};
        return graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                            {room.Items.GetData(), room.Items.GetSize()},
                            {room.Cameras.GetData(), room.Cameras.GetSize()},
                            sceneRevision,
                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                            report,
                            &room.Inputs,
                            contentRevision);
    };
    const auto getBuilds = [&graph]() {
        return renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(graph);
    };
    REQUIRE(update(1, 1) == rhi::RasterStatus::CapacityExceeded);
    const renderer::SceneShaderDiagnostics refused = report.SceneDiagnostics;
    INFO("scene budget " << static_cast<uint32>(refused.ExceededBudget) << " required " << refused.RequiredBytes
                         << " available " << refused.AvailableBytes);
    CHECK((refused.ExceededBudget == renderer::SceneMemoryBudget::CpuScene ||
           refused.ExceededBudget == renderer::SceneMemoryBudget::CpuScratch) == true);
    CHECK(getBuilds() == 1);

    // A camera revision of the same content: the same refusal and diagnosis at once.
    CHECK(update(2, 1) == rhi::RasterStatus::CapacityExceeded);
    CHECK(report.SceneDiagnostics.ExceededBudget == refused.ExceededBudget);
    CHECK(report.SceneDiagnostics.RequiredBytes == refused.RequiredBytes);
    CHECK(report.SceneRevision == 2);
    CHECK(graph.GetLastFailureStage() == renderer::RenderGraphFailureStage::RayScene);
    CHECK(getBuilds() == 1);

    // Another size is measured once; then both sizes are remembered.
    REQUIRE(graph.Resize(WIDTH / 2, HEIGHT / 2) == rhi::RasterStatus::Pending);
    CHECK(update(3, 1) == rhi::RasterStatus::CapacityExceeded);
    CHECK(getBuilds() == 2);
    static_cast<void>(graph.Resize(WIDTH, HEIGHT));
    CHECK(update(4, 1) == rhi::RasterStatus::CapacityExceeded);
    static_cast<void>(graph.Resize(WIDTH / 2, HEIGHT / 2));
    CHECK(update(5, 1) == rhi::RasterStatus::CapacityExceeded);
    CHECK(getBuilds() == 2);

    // Changed content is built again.
    CHECK(update(6, 2) == rhi::RasterStatus::CapacityExceeded);
    CHECK(getBuilds() == 3);
}

namespace
{
/// Restores the default worker preparation threshold and releases a held worker when a case ends, so a failed
/// requirement neither leaves later cases preparing on the worker nor leaves a held preparation behind.
struct ScenePreparationOverride final
{
    LUDUS_INLINE ScenePreparationOverride(usize workerTriangles, bool isHeld) noexcept
    {
        renderer::internal::RenderGraphRayPass::SetScenePreparationForTesting(workerTriangles, isHeld);
    }
    LUDUS_INLINE ~ScenePreparationOverride() noexcept
    {
        renderer::internal::RenderGraphRayPass::SetScenePreparationForTesting(0, false);
    }
    ScenePreparationOverride(const ScenePreparationOverride&) = delete;
    ScenePreparationOverride& operator=(const ScenePreparationOverride&) = delete;
};
/// Polls a graph whose scene is held on the worker, which must all stay Pending.
constexpr usize HELD_POLL_COUNT = 16;
/// Counts a graph's RenderGraphInputRetention calls; the token is the counter itself.
struct InputRetentionCounter final
{
    usize Retained = 0;
    usize Released = 0;
};
void* RetainCountedInputs(void* contextOrNull) noexcept
{
    InputRetentionCounter& counter = *static_cast<InputRetentionCounter*>(contextOrNull);
    ++counter.Retained;
    return &counter;
}
void ReleaseCountedInputs(void* tokenOrNull) noexcept
{
    ++static_cast<InputRetentionCounter*>(tokenOrNull)->Released;
}
} // namespace

TEST_CASE("Update returns Pending while a large ray scene prepares and keeps it through camera revisions",
          "[render-graph][gpu][ray][scene-preparation]")
{
    // A large World's ray scene and BVH take seconds to build. The renderer builds them on its worker lane, so
    // Update returns Pending at once instead of stalling the editor's GUI thread, and the camera revisions the
    // editor sends meanwhile join the preparing scene instead of starting it over.
    GraphGpuFixture fixture;
    CornellBox room;
    core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraph graph;
    rhi::RasterStatus status = graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
    uint64 beginning = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
    {
        status = graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    // Every scene counts as large here, and the worker waits until the case lets it go. The room's inputs outlive
    // the graph, so the graph may retain them and copy them on the worker too.
    ScenePreparationOverride preparation(1, true);
    InputRetentionCounter retention;
    graph.SetInputRetention(
    {
        .ContextOrNull = &retention,
        .RetainOrNull = &RetainCountedInputs,
        .ReleaseOrNull = &ReleaseCountedInputs,
    });
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 sceneRevision) {
        report = {};
        return graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                            {room.Items.GetData(), room.Items.GetSize()},
                            {room.Cameras.GetData(), room.Cameras.GetSize()},
                            sceneRevision,
                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                            report,
                            &room.Inputs,
                            1);
    };
    const auto getBuilds = [&graph]() {
        return renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(graph);
    };
    REQUIRE(update(1) == rhi::RasterStatus::Pending);
    CHECK(report.IsAccepted == true);
    CHECK(report.IsReady == false);
    CHECK(getBuilds() == 1);
    // The preparing scene holds the inputs; a pass that reuses another's packed scene retains nothing.
    const usize retained = retention.Retained;
    CHECK(retained >= 1);
    CHECK(retention.Released == 0);
    for (usize poll = 0; poll < HELD_POLL_COUNT; ++poll)
    {
        REQUIRE(graph.Poll() == rhi::RasterStatus::Pending);
    }
    CHECK(graph.GetDrawableSceneRevision() == 0);

    // Navigation while the scene prepares: the same content joins it.
    CHECK(update(2) == rhi::RasterStatus::Pending);
    CHECK(update(3) == rhi::RasterStatus::Pending);
    CHECK(report.SceneRevision == 3);
    CHECK(getBuilds() == 1);

    renderer::internal::RenderGraphRayPass::SetScenePreparationForTesting(1, false);
    beginning = time::NowTicks();
    status = graph.Poll();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    // The scene published, then the newest queued camera was prepared on it.
    CHECK(graph.GetDrawableSceneRevision() == 3);
    CHECK(graph.GetReport().IsReady == true);
    CHECK(getBuilds() == 1);
    // Each preparation returned the inputs once it no longer read them; camera revisions retained nothing more.
    CHECK(retention.Retained == retained);
    CHECK(retention.Released == retained);
}

TEST_CASE("A ray scene refused while it prepares is refused again by Update without preparing it",
          "[render-graph][gpu][ray][scene-preparation][capacity]")
{
    // The CPU ceiling admits the frozen scene but leaves nothing for its fingerprint and packing, which run on the
    // worker after Update returned: Poll reports the refusal, and the next Update of the same inputs repeats it.
    GraphGpuFixture fixture;
    CornellBox room;
    core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraphReport report;
    const auto initialize = [&](renderer::RenderGraph& inoutGraph, usize cpuBytes) {
        renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(cpuBytes);
        rhi::RasterStatus status = inoutGraph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT);
        renderer::internal::RenderGraphRayPass::SetNextGraphRayCpuBytesForTesting(0);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
        {
            status = inoutGraph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    const auto update = [&](renderer::RenderGraph& inoutGraph, uint64 sceneRevision) {
        report = {};
        return inoutGraph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                 {room.Items.GetData(), room.Items.GetSize()},
                                 {room.Cameras.GetData(), room.Cameras.GetSize()},
                                 sceneRevision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report,
                                 &room.Inputs,
                                 1);
    };
    // A ceiling too small for any scene, while large enough to create the ray context. The small room prepares on
    // this thread here, so the refusal names the stage that refused it: the freeze, which reports the frozen
    // scene's peak bytes, or a later one, which the frozen scene fit.
    constexpr usize TINY_RAY_CPU_BYTES = usize{256} * 1024;
    usize frozenBytes = TINY_RAY_CPU_BYTES;
    {
        renderer::RenderGraph measuring;
        initialize(measuring, TINY_RAY_CPU_BYTES);
        REQUIRE(update(measuring, 1) == rhi::RasterStatus::CapacityExceeded);
        const renderer::SceneShaderDiagnostics& diagnostics = report.SceneDiagnostics;
        INFO("measured budget " << static_cast<uint32>(diagnostics.ExceededBudget) << " required "
                                << diagnostics.RequiredBytes << " available " << diagnostics.AvailableBytes);
        if (diagnostics.ExceededBudget == renderer::SceneMemoryBudget::CpuScene)
        {
            // The ceiling less what the context already holds was available to the frozen scene.
            frozenBytes =
                static_cast<usize>(diagnostics.RequiredBytes + (TINY_RAY_CPU_BYTES - diagnostics.AvailableBytes));
        }
    }
    // The worker waits until Update returned, as a large scene's preparation would.
    ScenePreparationOverride preparation(1, true);
    renderer::RenderGraph graph;
    initialize(graph, frozenBytes);
    const rhi::RasterStatus updated = update(graph, 1);
    INFO("ceiling " << frozenBytes << ", budget " << static_cast<uint32>(report.SceneDiagnostics.ExceededBudget)
                    << " required " << report.SceneDiagnostics.RequiredBytes << " available "
                    << report.SceneDiagnostics.AvailableBytes);
    REQUIRE(updated == rhi::RasterStatus::Pending);
    CHECK(renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(graph) == 1);
    renderer::internal::RenderGraphRayPass::SetScenePreparationForTesting(1, false);
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus refused = graph.Poll();
    while (refused == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        refused = graph.Poll();
    }
    INFO("refusal " << static_cast<uint32>(refused));
    REQUIRE((refused == rhi::RasterStatus::CapacityExceeded || refused == rhi::RasterStatus::OutOfMemory) == true);
    CHECK(graph.GetLastFailureStage() == renderer::RenderGraphFailureStage::RayScene);
    CHECK(graph.GetReport().IsAccepted == false);
    CHECK(graph.GetDrawableSceneRevision() == 0);

    // The editor offers the scene again for its camera; Update answers at once from the refusal.
    CHECK(update(graph, 2) == refused);
    CHECK(report.SceneRevision == 2);
    CHECK(graph.GetLastFailureStage() == renderer::RenderGraphFailureStage::RayScene);
    CHECK(renderer::internal::RenderGraphRayPass::GetGraphRaySceneBuildsForTesting(graph) == 1);
}

TEST_CASE("Ray passes that share a scene but launch different views pack it once",
          "[render-graph][gpu][compute-ray-tracing][scene-preparation]")
{
    // Sponza with the Sample's graphs/Main ran PackGpuScene once per ray pass, about 30 s each, before the later
    // passes found the first pass's upload and discarded their own: their captures differed in extent and camera,
    // which reach only each job's uniform. Here pass 0 is a 1x1 buffer dispatch with the neutral orthographic camera
    // and pass 1 a 96x64 image launch through the graph camera, over the same scene data. Pass 1 must reuse pass 0's
    // packed scene with its own view: a wrong extent leaves pixels unwritten, which fails the green check.
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_SCENE_WORK_ITEMS_DIRECTORY, "rg2_scene_work_items.lurgrt"});
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    REQUIRE(plan.Passes[0].WorkItemCount != 0);
    REQUIRE(plan.Passes[1].WorkItemCount == 0);
    REQUIRE(plan.Passes[0].SceneData == plan.Passes[1].SceneData);
    // Small scenes prepare on the calling thread; one triangle sends this one to the worker, where the image pass
    // joins the scene record while the buffer pass's preparation still runs.
    const bool isOnWorker = GENERATE(false, true);
    CAPTURE(isOnWorker);
    const ScenePreparationOverride preparation(isOnWorker == true ? 1 : 0, false);
    GraphGpuFixture fixture(false, false);
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
            status = fixture.Graph.Poll();
        }
        CAPTURE(fixture.Graph.GetLastFailureStage());
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs));
    // The image pass's camera differs from the buffer dispatch's neutral one in its translation as well.
    constexpr float32 CAMERA_OFFSET_CLIP = .1F;
    fixture.Cameras[0].OrthographicCamera = true;
    fixture.Cameras[0].WorldToClip.Columns[3].Y = CAMERA_OFFSET_CLIP;
    const uint64 packsBefore = renderer::internal::RenderGraphRayPass::GetScenePacksForTesting();
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    CHECK(renderer::internal::RenderGraphRayPass::GetScenePacksForTesting() - packsBefore == 1);
    ReadGraphFrame(fixture, plan.Passes[1].Color);
    constexpr usize CHANNEL_COUNT = 4;
    constexpr uint8 GREEN = 255;
    usize wrongPixels = 0;
    for (usize pixel = 0; pixel < fixture.Pixels.GetSize(); pixel += CHANNEL_COUNT)
    {
        wrongPixels +=
            fixture.Pixels[pixel] == 0 && fixture.Pixels[pixel + 1] == GREEN && fixture.Pixels[pixel + 2] == 0 ? 0 : 1;
    }
    CHECK(wrongPixels == 0);
}

TEST_CASE("The Veach and Guibas MIS output has less error than either sampling strategy alone",
          "[render-graph][gpu][veach-guibas][template][mis]")
{
    // The paper's central result: in a scene where each strategy fails somewhere (glossy highlights
    // for light sampling, the small light on diffuse walls for BSDF sampling), MIS keeps the error of
    // whichever strategy is better at each sample. Compare low-sample images of all three outputs
    // with an independent converged image: another graph instance whose scene revision reseeds sampling.
    GraphGpuFixture fixture;
    CornellBox room;
    MakeRoomGlossy(room);
    const PackageLocation location{LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY,
                                   "rg2_veach_guibas_mis_template.lurgrt"};
    PreparedGraph graph(fixture, location, room, 1);
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
    RenderVeachGuibasOutputs(graph, fixture, LOW_FRAME_COUNT, pixels);
    constexpr uint64 CONVERGED_REVISION = 2;
    PreparedGraph convergedGraph(fixture, location, room, CONVERGED_REVISION);
    constexpr usize CONVERGED_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> converged;
    RenderVeachGuibasOutputs(convergedGraph, fixture, CONVERGED_FRAME_COUNT, converged);
    StaticArray<float64, VEACH_GUIBAS_OUTPUT_COUNT> errors{};
    for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
    {
        errors[output] = ComputeMeanSquaredError(pixels[output], converged[VEACH_GUIBAS_MIS]);
    }
    INFO("mean squared error at " << LOW_FRAME_COUNT << " samples: MIS=" << errors[VEACH_GUIBAS_MIS]
                                  << ", light sampling=" << errors[VEACH_GUIBAS_LIGHT_SAMPLING]
                                  << ", BSDF sampling=" << errors[VEACH_GUIBAS_BSDF_SAMPLING]);
    CHECK(errors[VEACH_GUIBAS_MIS] < errors[VEACH_GUIBAS_LIGHT_SAMPLING]);
    CHECK(errors[VEACH_GUIBAS_MIS] < errors[VEACH_GUIBAS_BSDF_SAMPLING]);
}

namespace
{
// steinberg-plt template tests. Thanks to Shlomi Steinberg and Ling-Qi Yan, "A Generic Framework for Physical
// Light Transport", ACM Transactions on Graphics 40(4), article 139, SIGGRAPH 2021,
// https://doi.org/10.1145/3450626.3459791 : the template renders section 8.1's diffraction of natural light
// (Definition 5.1) by a surface. These tests check that a small source's light is dispersed into a spectrum that
// geometric optics does not show, that a larger and so less coherent source blurs it (as in the paper's Fig. 8),
// that a flat surface looks the same in wave and geometric optics, and the coherence radius of sunlight
// (section 5.1).

/// Shade passes of the template in output order: wave optics (the color output), geometric optics, coherence.
constexpr usize STEINBERG_PLT_OUTPUT_COUNT = 3;
/// Index of the first shade pass; pass 0 records the primary hits.
constexpr usize STEINBERG_PLT_FIRST_SHADE_PASS = 1;
constexpr usize STEINBERG_PLT_WAVE = 0;
constexpr usize STEINBERG_PLT_GEOMETRIC = 1;
constexpr usize STEINBERG_PLT_COHERENCE = 2;
constexpr usize GRATING_ROOM_MATERIAL_COUNT = CORNELL_MATERIAL_COUNT + 1;
/// White metal, whose Fresnel reflectance is one at every angle, at the smallest admitted roughness.
constexpr uint32 GRATING_ROOM_GRATING = CORNELL_MATERIAL_COUNT;
constexpr float32 GRATING_ROOM_ROUGHNESS = .045F;
/// The back wall's quad in CORNELL_CORNERS_WORLD. It faces the camera at z = -1.
constexpr usize GRATING_ROOM_BACK_WALL_QUAD = 2;
/// PLT_POINT_SOURCE_RADIUS_MILLIMETERS of the template's small_source (also flat) and large_source variants. At 96 x 64
/// pixels the default 5 mm source's mirror image covers about one percent of a pixel, which few jittered samples hit.
constexpr float32 GRATING_ROOM_SMALL_SOURCE_MILLIMETERS = 20;
constexpr float32 GRATING_ROOM_LARGE_SOURCE_MILLIMETERS = 200;
/// Point intensity for the 20 mm source, in candela. An order sees a source over a wavelength band proportional to
/// its radius, at a peak radiance proportional to intensity over radius squared, so a pixel's spectrum scales as
/// intensity over radius: the large source's intensity is scaled by the radius ratio to keep it equally bright.
constexpr float32 GRATING_ROOM_SMALL_SOURCE_INTENSITY = 2;
/// Columns around x = 0 on the back wall, where the point light's spectrum lies: the light and the camera are
/// both at x = 0.
constexpr usize GRATING_ROOM_CENTER_FIRST_COLUMN = WIDTH / 2 - 2;
constexpr usize GRATING_ROOM_CENTER_LAST_COLUMN = WIDTH / 2 + 1;
/// Back-wall rows of the first order's spectrum, below the mirror highlight (row 20) and above the second order.
/// With the default 740 nm period, violet reaches the camera from y = 0.2 (row 29) and red from y = -0.55 (row 41).
constexpr usize GRATING_ROOM_SPECTRUM_FIRST_ROW = 24;
constexpr usize GRATING_ROOM_SPECTRUM_LAST_ROW = 43;
/// Smallest color byte of a pixel included in saturation measurements.
constexpr uint8 GRATING_ROOM_BRIGHT_CHANNEL = 64;

/// The Cornell room with its back wall replaced by the grating and at most one analytic light. The mesh has no
/// tangents, so the grooves follow world +X and the grating vector is +Y: the spectrum spreads down the back wall.
struct GratingRoom final
{
    CornellBox Room;
    StaticArray<uint32, GRATING_ROOM_MATERIAL_COUNT> Bindings{
        {CORNELL_WHITE, CORNELL_RED, CORNELL_GREEN, CORNELL_LIGHT, GRATING_ROOM_GRATING}};
    StaticArray<renderer::SceneShaderMaterial, GRATING_ROOM_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::DirectLight, 1> Lights{};

    /// @param ceilingEmission Emission of the ceiling light; zero removes it from the light set.
    explicit GratingRoom(float32 ceilingEmission)
    {
        for (usize material = 0; material < CORNELL_MATERIAL_COUNT; ++material)
        {
            Materials[material] = Room.Materials[material];
        }
        Materials[CORNELL_LIGHT].Emission = {ceilingEmission, ceilingEmission, ceilingEmission};
        Materials[GRATING_ROOM_GRATING].BaseColor = {1, 1, 1};
        Materials[GRATING_ROOM_GRATING].Metallic = 1;
        Materials[GRATING_ROOM_GRATING].Roughness = GRATING_ROOM_ROUGHNESS;
        Room.Slots[GRATING_ROOM_BACK_WALL_QUAD * 2] = GRATING_ROOM_GRATING;
        Room.Slots[GRATING_ROOM_BACK_WALL_QUAD * 2 + 1] = GRATING_ROOM_GRATING;
        Room.Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Room.Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Lights[0].SourceId = 1;
    }
    GratingRoom(const GratingRoom&) = delete;
    GratingRoom& operator=(const GratingRoom&) = delete;

    /// A point light below the ceiling's centre, above the back wall's spectrum.
    void AddPointLight(float32 intensity)
    {
        Lights[0].Kind = renderer::LightKind::Point;
        Lights[0].Position = {0, .9F, 0};
        Lights[0].Intensity = intensity;
        Room.Inputs.Lights = {Lights.GetData(), Lights.GetSize()};
    }

    /// A directional light shining into the room through its open front, onto the back wall.
    void AddFrontDirectionalLight()
    {
        Lights[0].Kind = renderer::LightKind::Directional;
        Lights[0].Direction = {0, 0, -1};
        Lights[0].Intensity = 1;
        Room.Inputs.Lights = {Lights.GetData(), Lights.GetSize()};
    }
};

/// Render frameCount frames of the template and read each output's running mean after the last one.
void RenderSteinbergPltOutputs(PreparedGraph& inoutTemplate,
                               const GraphGpuFixture& fixture,
                               usize frameCount,
                               StaticArray<Array<uint8>, STEINBERG_PLT_OUTPUT_COUNT>& outPixels)
{
    REQUIRE(inoutTemplate.Plan.Passes.GetSize() == STEINBERG_PLT_FIRST_SHADE_PASS + STEINBERG_PLT_OUTPUT_COUNT);
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutTemplate.Graph, fixture);
    }
    for (usize output = 0; output < STEINBERG_PLT_OUTPUT_COUNT; ++output)
    {
        const uint32 resource = inoutTemplate.Plan.Passes[STEINBERG_PLT_FIRST_SHADE_PASS + output].Color;
        REQUIRE(resource < inoutTemplate.Plan.Resources.GetSize());
        REQUIRE(inoutTemplate.Plan.Resources[resource].IsExported == 1);
        ReadExport(inoutTemplate.Graph, fixture, resource, inoutTemplate.Extent, outPixels[output]);
        // Invalid hit records, exhausted budgets, failed queries and negative samples would show magenta.
        REQUIRE(CountFailurePixels(outPixels[output]) == 0);
    }
}

/// Colors of the grating's first-order spectrum: its most saturated bright pixel and the rows where blue and red
/// dominate most.
struct GratingSpectrum final
{
    float32 MaximumSaturation = 0;
    float32 MeanSaturation = 0;
    uint8 BrightestChannel = 0;
    usize BluestRow = 0;
    usize ReddestRow = 0;
};

GratingSpectrum MeasureGratingSpectrum(const Array<uint8>& pixels)
{
    GratingSpectrum result;
    float32 bluest = 0;
    float32 reddest = 0;
    float32 saturationSum = 0;
    usize brightPixels = 0;
    for (usize row = GRATING_ROOM_SPECTRUM_FIRST_ROW; row <= GRATING_ROOM_SPECTRUM_LAST_ROW; ++row)
    {
        for (usize column = GRATING_ROOM_CENTER_FIRST_COLUMN; column <= GRATING_ROOM_CENTER_LAST_COLUMN; ++column)
        {
            const usize address = GetPixel(column, row);
            const float32 red = pixels[address];
            const float32 green = pixels[address + 1];
            const float32 blue = pixels[address + 2];
            const uint8 brightest = math::Max(pixels[address], math::Max(pixels[address + 1], pixels[address + 2]));
            result.BrightestChannel = math::Max(result.BrightestChannel, brightest);
            if (brightest < GRATING_ROOM_BRIGHT_CHANNEL)
            {
                continue;
            }
            const float32 maximum = brightest;
            const float32 minimum = math::Min(red, math::Min(green, blue));
            result.MaximumSaturation = math::Max(result.MaximumSaturation, (maximum - minimum) / maximum);
            saturationSum += (maximum - minimum) / maximum;
            brightPixels += 1;
            if ((blue - red) / maximum > bluest)
            {
                bluest = (blue - red) / maximum;
                result.BluestRow = row;
            }
            if ((red - blue) / maximum > reddest)
            {
                reddest = (red - blue) / maximum;
                result.ReddestRow = row;
            }
        }
    }
    result.MeanSaturation = brightPixels > 0 ? saturationSum / static_cast<float32>(brightPixels) : 0;
    return result;
}
} // namespace

TEST_CASE("The Steinberg PLT template disperses a small natural source into a spectrum that geometric optics "
          "does not show",
          "[render-graph][gpu][steinberg-plt][template]")
{
    GraphGpuFixture fixture;
    GratingRoom room(0);
    room.AddPointLight(GRATING_ROOM_SMALL_SOURCE_INTENSITY);
    PreparedGraph graph(fixture,
                        {LUDUS_RG3_STEINBERG_PLT_SMALL_SOURCE_DIRECTORY, "rg2_steinberg_plt_small_source.lurgrt"},
                        room.Room,
                        1);
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == true);
    for (usize pass = 0; pass < graph.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(graph.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK((graph.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= STEINBERG_PLT_FIRST_SHADE_PASS));
        // The coherence radius is written linearly; the two radiance images are tone mapped.
        const bool isToneMapped =
            pass >= STEINBERG_PLT_FIRST_SHADE_PASS && pass < STEINBERG_PLT_FIRST_SHADE_PASS + STEINBERG_PLT_COHERENCE;
        CHECK((graph.Plan.Passes[pass].ToneMappingExposure == 1) == isToneMapped);
    }
    constexpr usize FRAME_COUNT = 256;
    StaticArray<Array<uint8>, STEINBERG_PLT_OUTPUT_COUNT> pixels;
    RenderSteinbergPltOutputs(graph, fixture, FRAME_COUNT, pixels);
    const GratingSpectrum wave = MeasureGratingSpectrum(pixels[STEINBERG_PLT_WAVE]);
    const GratingSpectrum geometric = MeasureGratingSpectrum(pixels[STEINBERG_PLT_GEOMETRIC]);
    INFO("wave: saturation " << wave.MaximumSaturation << ", brightest " << static_cast<uint32>(wave.BrightestChannel)
                             << ", bluest row " << wave.BluestRow << ", reddest row " << wave.ReddestRow
                             << "; geometric: saturation " << geometric.MaximumSaturation << ", brightest "
                             << static_cast<uint32>(geometric.BrightestChannel));
    // Both images reflect the source on the back wall's centre column: geometric optics as a streak of tilted facets.
    constexpr uint8 LIT_CHANNEL = 128;
    REQUIRE(wave.BrightestChannel >= LIT_CHANNEL);
    REQUIRE(geometric.BrightestChannel >= LIT_CHANNEL);
    // The first diffraction order is a spectrum: violet at the top, where the grating equation needs the shortest
    // wavelength, and red below. Geometric optics reflects every wavelength alike, so its streak stays white.
    constexpr float32 SPECTRAL_SATURATION = .6F;
    constexpr float32 NEUTRAL_SATURATION = .2F;
    CHECK(wave.MaximumSaturation > SPECTRAL_SATURATION);
    CHECK(wave.BluestRow < wave.ReddestRow);
    CHECK(geometric.MaximumSaturation < NEUTRAL_SATURATION);
}

TEST_CASE("A larger and so less coherent natural source blurs the Steinberg PLT template's spectrum",
          "[render-graph][gpu][steinberg-plt][template]")
{
    // The paper's Fig. 8: interference colors are most visible under the most coherent light, from the smallest
    // source. The two variants differ only in PLT_POINT_SOURCE_RADIUS_MILLIMETERS, 20 and 200 mm. The larger source's
    // light is spatially coherent over a 10 times smaller radius, so each pixel mixes many more wavelengths.
    GraphGpuFixture fixture;
    StaticArray<GratingSpectrum, 2> spectra{};
    const StaticArray<PackageLocation, 2> locations{{
        {LUDUS_RG3_STEINBERG_PLT_SMALL_SOURCE_DIRECTORY, "rg2_steinberg_plt_small_source.lurgrt"},
        {LUDUS_RG3_STEINBERG_PLT_LARGE_SOURCE_DIRECTORY, "rg2_steinberg_plt_large_source.lurgrt"},
    }};
    const StaticArray<float32, 2> radii{{GRATING_ROOM_SMALL_SOURCE_MILLIMETERS, GRATING_ROOM_LARGE_SOURCE_MILLIMETERS}};
    for (usize source = 0; source < spectra.GetSize(); ++source)
    {
        GratingRoom room(0);
        room.AddPointLight(GRATING_ROOM_SMALL_SOURCE_INTENSITY * radii[source] / GRATING_ROOM_SMALL_SOURCE_MILLIMETERS);
        PreparedGraph graph(fixture, locations[source], room.Room, 1);
        constexpr usize FRAME_COUNT = 256;
        StaticArray<Array<uint8>, STEINBERG_PLT_OUTPUT_COUNT> pixels;
        RenderSteinbergPltOutputs(graph, fixture, FRAME_COUNT, pixels);
        spectra[source] = MeasureGratingSpectrum(pixels[STEINBERG_PLT_WAVE]);
    }
    INFO("20 mm: mean saturation " << spectra[0].MeanSaturation << ", brightest "
                                   << static_cast<uint32>(spectra[0].BrightestChannel) << "; 200 mm: mean saturation "
                                   << spectra[1].MeanSaturation << ", brightest "
                                   << static_cast<uint32>(spectra[1].BrightestChannel));
    constexpr uint8 LIT_CHANNEL = 128;
    REQUIRE(spectra[0].BrightestChannel >= LIT_CHANNEL);
    REQUIRE(spectra[1].BrightestChannel >= LIT_CHANNEL);
    constexpr float32 SATURATION_LOSS = .15F;
    CHECK(spectra[1].MeanSaturation < spectra[0].MeanSaturation - SATURATION_LOSS);
}

TEST_CASE("A flat grating looks the same in the Steinberg PLT template's wave and geometric optics",
          "[render-graph][gpu][steinberg-plt][template]")
{
    // With zero amplitude only the mirror order exists (J_0(0) = 1) and every facet is the mean surface, so both
    // passes reflect the same direction at the same wavelengths: only rounding of that direction differs. The flat
    // variant also uses the 20 mm source.
    GraphGpuFixture fixture;
    constexpr float32 CEILING_EMISSION = 12;
    bool hasAreaLight = false;
    GratingRoom room(CEILING_EMISSION);
    SECTION("ceiling area light")
    {
        hasAreaLight = true;
    }
    SECTION("natural point source")
    {
        room.Materials[CORNELL_LIGHT].Emission = {0, 0, 0};
        room.AddPointLight(GRATING_ROOM_SMALL_SOURCE_INTENSITY);
    }
    PreparedGraph graph(fixture,
                        {LUDUS_RG3_STEINBERG_PLT_FLAT_DIRECTORY, "rg2_steinberg_plt_flat.lurgrt"},
                        room.Room,
                        1);
    constexpr usize FRAME_COUNT = 128;
    StaticArray<Array<uint8>, STEINBERG_PLT_OUTPUT_COUNT> pixels;
    RenderSteinbergPltOutputs(graph, fixture, FRAME_COUNT, pixels);
    const math::Vector3 wave = ComputeMeanRadiance(pixels[STEINBERG_PLT_WAVE]);
    const math::Vector3 geometric = ComputeMeanRadiance(pixels[STEINBERG_PLT_GEOMETRIC]);
    constexpr uint8 CHANNEL_TOLERANCE = 2;
    const usize differingPixels =
        CountDifferingPixels(pixels[STEINBERG_PLT_WAVE], pixels[STEINBERG_PLT_GEOMETRIC], CHANNEL_TOLERANCE);
    INFO("wave mean=" << wave.X << ',' << wave.Y << ',' << wave.Z << ", geometric mean=" << geometric.X << ','
                      << geometric.Y << ',' << geometric.Z << ", differing pixels=" << differingPixels);
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    CHECK(differingPixels <= static_cast<usize>(WIDTH) * HEIGHT / DIFFERING_PIXEL_DIVISOR);
    if (hasAreaLight == true)
    {
        // The back wall mirrors the white ceiling light at rows 18 to 20. Wavelengths are drawn for the mirror, but
        // the uplift turns white into a flat spectrum that the sensor reads back as white.
        constexpr usize MIRRORED_LIGHT_COLUMN = WIDTH / 2;
        constexpr usize MIRRORED_LIGHT_ROW = 19;
        const usize address = GetPixel(MIRRORED_LIGHT_COLUMN, MIRRORED_LIGHT_ROW);
        const uint8 red = pixels[STEINBERG_PLT_WAVE][address];
        const uint8 green = pixels[STEINBERG_PLT_WAVE][address + 1];
        const uint8 blue = pixels[STEINBERG_PLT_WAVE][address + 2];
        INFO("mirrored light " << static_cast<uint32>(red) << ',' << static_cast<uint32>(green) << ','
                               << static_cast<uint32>(blue));
        constexpr uint8 LIT_CHANNEL = 128;
        constexpr uint8 NEUTRAL_TOLERANCE = 3;
        CHECK(green >= LIT_CHANNEL);
        CHECK(math::Max(red, green) - math::Min(red, green) <= NEUTRAL_TOLERANCE);
        CHECK(math::Max(blue, green) - math::Min(blue, green) <= NEUTRAL_TOLERANCE);
    }
}

TEST_CASE("The Steinberg PLT template's coherence output reproduces the coherence radius of sunlight",
          "[render-graph][gpu][steinberg-plt][template]")
{
    // Section 5.1: a natural source of angular radius q0 gives light whose degree of coherence first vanishes at
    // r_c = 4.4934 / (k sin q0). The template's directional light is the sun (q0 = 0.004653 rad); the paper finds
    // about 77 um at 500 nm, and the coherence output shows r_c at 550 nm per 100 um.
    GraphGpuFixture fixture;
    GratingRoom room(0);
    room.AddFrontDirectionalLight();
    PreparedGraph graph(fixture,
                        {LUDUS_RG3_STEINBERG_PLT_TEMPLATE_DIRECTORY, "rg2_steinberg_plt_template.lurgrt"},
                        room.Room,
                        1);
    constexpr usize FRAME_COUNT = 4;
    StaticArray<Array<uint8>, STEINBERG_PLT_OUTPUT_COUNT> pixels;
    RenderSteinbergPltOutputs(graph, fixture, FRAME_COUNT, pixels);
    constexpr float64 COHERENCE_ZERO = 4.49340945790906;
    constexpr float64 SUN_ANGULAR_RADIUS = .004653;
    constexpr float64 WAVELENGTH_METERS = 550e-9;
    constexpr float64 DISPLAY_MICROMETERS = 100;
    constexpr float64 MICROMETERS_PER_METER = 1e6;
    constexpr float64 MAXIMUM_CHANNEL = 255;
    const float64 wavenumber = math::kTau / WAVELENGTH_METERS;
    const float64 radiusMicrometers =
        COHERENCE_ZERO / (wavenumber * math::Sin(SUN_ANGULAR_RADIUS)) * MICROMETERS_PER_METER;
    const float64 expected = radiusMicrometers / DISPLAY_MICROMETERS * MAXIMUM_CHANNEL;
    // The back wall faces the light; the floor is parallel to it and receives none.
    const usize wall = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize FLOOR_ROW = 55;
    const usize floor = GetPixel(WIDTH / 2, FLOOR_ROW);
    const Array<uint8>& coherence = pixels[STEINBERG_PLT_COHERENCE];
    INFO("coherence radius " << radiusMicrometers << " um, expected byte " << expected << ", wall "
                             << static_cast<uint32>(coherence[wall]) << ", floor "
                             << static_cast<uint32>(coherence[floor]));
    constexpr float64 BYTE_TOLERANCE = 1;
    CHECK(math::Abs(static_cast<float64>(coherence[wall]) - expected) <= BYTE_TOLERANCE);
    CHECK(coherence[wall + 1] == coherence[wall]);
    CHECK(coherence[floor] == 0);
}

namespace
{
// steinberg-physical-optics template tests. Thanks to Shlomi Steinberg, Pradeep Sen and Ling-Qi Yan, "Towards
// Practical Physical-Optics Rendering", ACM Transactions on Graphics 41(4), article 132, SIGGRAPH 2022,
// https://doi.org/10.1145/3528223.3530119 : the template transports beams with anisotropic Gaussian coherence and
// Stokes vectors through camera paths and scatters them with the wave BSDF. These tests check that a perfectly
// diffuse room looks the same in wave and radiometric optics (Eq. (32) has no coherence or polarizing action), the
// sunlight coherence length of section 4, that a grating disperses coherent light into a spectrum that the paper's
// default 1 mm^2 radiator blurs (its Figs. 8 and 10), and that polarizer images at 0 and 90 degrees add up to the
// unpolarized image.

/// Shade passes in output order: wave optics (the color output), radiometric, coherence.
constexpr usize PHYSICAL_OPTICS_OUTPUT_COUNT = 3;
constexpr usize PHYSICAL_OPTICS_FIRST_SHADE_PASS = 1;
constexpr usize PHYSICAL_OPTICS_WAVE = 0;
constexpr usize PHYSICAL_OPTICS_RADIOMETRIC = 1;
constexpr usize PHYSICAL_OPTICS_COHERENCE = 2;

/// Render frameCount frames of the template and read each output's running mean after the last one.
void RenderPhysicalOpticsOutputs(PreparedGraph& inoutTemplate,
                                 const GraphGpuFixture& fixture,
                                 usize frameCount,
                                 StaticArray<Array<uint8>, PHYSICAL_OPTICS_OUTPUT_COUNT>& outPixels)
{
    REQUIRE(inoutTemplate.Plan.Passes.GetSize() == PHYSICAL_OPTICS_FIRST_SHADE_PASS + PHYSICAL_OPTICS_OUTPUT_COUNT);
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutTemplate.Graph, fixture);
    }
    for (usize output = 0; output < PHYSICAL_OPTICS_OUTPUT_COUNT; ++output)
    {
        const uint32 resource = inoutTemplate.Plan.Passes[PHYSICAL_OPTICS_FIRST_SHADE_PASS + output].Color;
        REQUIRE(resource < inoutTemplate.Plan.Resources.GetSize());
        REQUIRE(inoutTemplate.Plan.Resources[resource].IsExported == 1);
        ReadExport(inoutTemplate.Graph, fixture, resource, inoutTemplate.Extent, outPixels[output]);
        // Invalid hit records, exhausted budgets, failed queries and negative samples would show magenta.
        REQUIRE(CountFailurePixels(outPixels[output]) == 0);
    }
}

/// Back-wall rows above the block, and the columns of the back wall on either side of its centre, where a coherent
/// first order does not reach: the light and the camera are both at x = 0.
constexpr usize GRATING_WALL_FIRST_ROW = 16;
constexpr usize GRATING_WALL_LAST_ROW = 36;
constexpr usize GRATING_WALL_FIRST_COLUMN = 33;
constexpr usize GRATING_WALL_LAST_COLUMN = 62;
constexpr usize GRATING_CENTER_FIRST_COLUMN = WIDTH / 2 - 3;
constexpr usize GRATING_CENTER_LAST_COLUMN = WIDTH / 2 + 2;

/// Bright back-wall pixels away from its centre columns: how far the grating's orders spread across the wall.
usize CountOffCenterGratingPixels(const Array<uint8>& pixels)
{
    usize count = 0;
    for (usize row = GRATING_WALL_FIRST_ROW; row <= GRATING_WALL_LAST_ROW; ++row)
    {
        for (usize column = GRATING_WALL_FIRST_COLUMN; column <= GRATING_WALL_LAST_COLUMN; ++column)
        {
            if (column >= GRATING_CENTER_FIRST_COLUMN && column <= GRATING_CENTER_LAST_COLUMN)
            {
                continue;
            }
            const usize address = GetPixel(column, row);
            const uint8 brightest = math::Max(pixels[address], math::Max(pixels[address + 1], pixels[address + 2]));
            count += brightest >= GRATING_ROOM_BRIGHT_CHANNEL ? 1 : 0;
        }
    }
    return count;
}

/// Mean linear radiance over a tone-mapped image's pixels and channels.
float32 ComputeMeanChannelRadiance(const Array<uint8>& pixels)
{
    const math::Vector3 mean = ComputeMeanRadiance(pixels);
    constexpr float32 CHANNELS = 3;
    return (mean.X + mean.Y + mean.Z) / CHANNELS;
}
} // namespace

TEST_CASE("A perfectly diffuse room looks the same in the Steinberg physical-optics template's wave and radiometric "
          "optics",
          "[render-graph][gpu][steinberg-physical-optics][template]")
{
    // Eq. (32): a perfectly diffuse surface has D = 1 and a Mueller matrix that only rotates the frame, so neither
    // coherence nor polarization changes what the camera sees. Both passes trace the same paths, lights and
    // wavelengths; only their beam evaluation differs.
    GraphGpuFixture fixture;
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    }
    PreparedGraph graph(
        fixture,
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_TEMPLATE_DIRECTORY, "rg2_steinberg_physical_optics_template.lurgrt"},
        room,
        1);
    // Every pass issues native ray queries, several surface and visibility queries per invocation in the shade passes.
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == true);
    for (usize pass = 0; pass < graph.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(graph.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK(graph.Plan.Passes[pass].Traversal == format::RayTraversal::NativeQuery);
        CHECK((graph.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= PHYSICAL_OPTICS_FIRST_SHADE_PASS));
        // The coherence length is written linearly; the two radiance images are tone mapped.
        const bool isToneMapped = pass >= PHYSICAL_OPTICS_FIRST_SHADE_PASS &&
                                  pass < PHYSICAL_OPTICS_FIRST_SHADE_PASS + PHYSICAL_OPTICS_COHERENCE;
        CHECK((graph.Plan.Passes[pass].ToneMappingExposure == 1) == isToneMapped);
    }
    constexpr usize FRAME_COUNT = 64;
    StaticArray<Array<uint8>, PHYSICAL_OPTICS_OUTPUT_COUNT> pixels;
    RenderPhysicalOpticsOutputs(graph, fixture, FRAME_COUNT, pixels);
    const math::Vector3 wave = ComputeMeanRadiance(pixels[PHYSICAL_OPTICS_WAVE]);
    const math::Vector3 radiometric = ComputeMeanRadiance(pixels[PHYSICAL_OPTICS_RADIOMETRIC]);
    constexpr uint8 CHANNEL_TOLERANCE = 1;
    const usize differingPixels =
        CountDifferingPixels(pixels[PHYSICAL_OPTICS_WAVE], pixels[PHYSICAL_OPTICS_RADIOMETRIC], CHANNEL_TOLERANCE);
    INFO("wave mean=" << wave.X << ',' << wave.Y << ',' << wave.Z << ", radiometric mean=" << radiometric.X << ','
                      << radiometric.Y << ',' << radiometric.Z << ", differing pixels=" << differingPixels);
    constexpr float32 LIT_MEAN = .05F;
    CHECK(wave.Y > LIT_MEAN);
    CHECK(differingPixels == 0);
}

TEST_CASE("The Steinberg physical-optics template's coherence output shows the coherence length of sunlight",
          "[render-graph][gpu][steinberg-physical-optics][template]")
{
    // Section 4: sunlight on earth has a characteristic coherence length of about sigma_sun = 50 um, which the
    // template fixes at 550 nm; the coherence output shows it at 550 nm per 100 um. A radiator's light instead has
    // (r / k) sqrt(2 pi Omega / A) (Eq. (25)).
    GraphGpuFixture fixture;
    GratingRoom room(0);
    room.AddFrontDirectionalLight();
    PreparedGraph graph(
        fixture,
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_TEMPLATE_DIRECTORY, "rg2_steinberg_physical_optics_template.lurgrt"},
        room.Room,
        1);
    constexpr usize FRAME_COUNT = 4;
    StaticArray<Array<uint8>, PHYSICAL_OPTICS_OUTPUT_COUNT> pixels;
    RenderPhysicalOpticsOutputs(graph, fixture, FRAME_COUNT, pixels);
    constexpr float64 SUN_COHERENCE_MICROMETERS = 50;
    constexpr float64 DISPLAY_MICROMETERS = 100;
    constexpr float64 MAXIMUM_CHANNEL = 255;
    const float64 expected = SUN_COHERENCE_MICROMETERS / DISPLAY_MICROMETERS * MAXIMUM_CHANNEL;
    const usize wall = GetPixel(WIDTH / 2, HEIGHT / 2);
    constexpr usize FLOOR_ROW = 55;
    const usize floor = GetPixel(WIDTH / 2, FLOOR_ROW);
    const Array<uint8>& coherence = pixels[PHYSICAL_OPTICS_COHERENCE];
    INFO("expected byte " << expected << ", wall " << static_cast<uint32>(coherence[wall]) << ", floor "
                          << static_cast<uint32>(coherence[floor]));
    constexpr float64 BYTE_TOLERANCE = 1;
    CHECK(math::Abs(static_cast<float64>(coherence[wall]) - expected) <= BYTE_TOLERANCE);
    CHECK(coherence[wall + 1] == coherence[wall]);
    CHECK(coherence[floor] == 0);
}

TEST_CASE("Less coherent light blurs the Steinberg physical-optics template's grating orders",
          "[render-graph][gpu][steinberg-physical-optics][template]")
{
    // Section 4.1.3 and Fig. 5: a grating's orders are Gaussians whose spread is the inverse of the incident light's
    // coherence, an angular blur of the wave BSDF. A radiator a thousand times smaller than the paper's 1 mm^2 makes
    // the point light 1.9 m away coherent over about 13 um: the first order is a thin spectrum on the back wall's
    // centre columns, violet above red. The paper's default radiator is coherent over about 0.4 um, which spreads each
    // order across the wall. The radiometric image renders the grating as a smooth conductor, which disperses nothing.
    GraphGpuFixture fixture;
    const StaticArray<PackageLocation, 2> locations{{
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_COHERENT_DIRECTORY, "rg2_steinberg_physical_optics_coherent.lurgrt"},
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_TEMPLATE_DIRECTORY, "rg2_steinberg_physical_optics_template.lurgrt"},
    }};
    StaticArray<GratingSpectrum, 2> spectra{};
    StaticArray<usize, 2> spread{};
    GratingSpectrum radiometric;
    for (usize source = 0; source < locations.GetSize(); ++source)
    {
        GratingRoom room(0);
        room.AddPointLight(GRATING_ROOM_SMALL_SOURCE_INTENSITY);
        PreparedGraph graph(fixture, locations[source], room.Room, 1);
        constexpr usize FRAME_COUNT = 128;
        StaticArray<Array<uint8>, PHYSICAL_OPTICS_OUTPUT_COUNT> pixels;
        RenderPhysicalOpticsOutputs(graph, fixture, FRAME_COUNT, pixels);
        spectra[source] = MeasureGratingSpectrum(pixels[PHYSICAL_OPTICS_WAVE]);
        spread[source] = CountOffCenterGratingPixels(pixels[PHYSICAL_OPTICS_WAVE]);
        if (source == 0)
        {
            radiometric = MeasureGratingSpectrum(pixels[PHYSICAL_OPTICS_RADIOMETRIC]);
        }
    }
    INFO("coherent: saturation " << spectra[0].MaximumSaturation << ", brightest "
                                 << static_cast<uint32>(spectra[0].BrightestChannel) << ", bluest row "
                                 << spectra[0].BluestRow << ", reddest row " << spectra[0].ReddestRow
                                 << ", off-centre pixels " << spread[0] << "; default: off-centre pixels " << spread[1]
                                 << "; radiometric: saturation " << radiometric.MaximumSaturation << " mean "
                                 << radiometric.MeanSaturation);
    constexpr uint8 LIT_CHANNEL = 128;
    REQUIRE(spectra[0].BrightestChannel >= LIT_CHANNEL);
    constexpr float32 SPECTRAL_SATURATION = .6F;
    CHECK(spectra[0].MaximumSaturation > SPECTRAL_SATURATION);
    CHECK(spectra[0].BluestRow < spectra[0].ReddestRow);
    constexpr usize COHERENT_SPREAD_MAXIMUM = 10;
    constexpr usize BLURRED_SPREAD_MINIMUM = 40;
    CHECK(spread[0] <= COHERENT_SPREAD_MAXIMUM);
    CHECK(spread[1] >= BLURRED_SPREAD_MINIMUM);
    CHECK(radiometric.MaximumSaturation < SPECTRAL_SATURATION);
}

TEST_CASE("The Steinberg physical-optics template's polarizer images add up to its unpolarized image",
          "[render-graph][gpu][steinberg-physical-optics][template]")
{
    // Behind ideal linear polarizers at 0 and 90 degrees the intensities are (S0 + S1) / 2 and (S0 - S1) / 2: their
    // sum is S0, the unpolarized image. Glossy dielectric surfaces reflect partially polarized light (Eq. (29)), so the
    // two images differ. The radiometric image is unpolarized: half its intensity passes either polarizer.
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr float32 GLOSSY_ROUGHNESS = .3F;
    room.Materials[CORNELL_WHITE].Roughness = GLOSSY_ROUGHNESS;
    const StaticArray<PackageLocation, 3> locations{{
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_TEMPLATE_DIRECTORY, "rg2_steinberg_physical_optics_template.lurgrt"},
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_POLARIZER_HORIZONTAL_DIRECTORY,
         "rg2_steinberg_physical_optics_polarizer_horizontal.lurgrt"},
        {LUDUS_RG3_STEINBERG_PHYSICAL_OPTICS_POLARIZER_VERTICAL_DIRECTORY,
         "rg2_steinberg_physical_optics_polarizer_vertical.lurgrt"},
    }};
    StaticArray<float32, 3> wave{};
    StaticArray<float32, 3> radiometric{};
    for (usize variant = 0; variant < locations.GetSize(); ++variant)
    {
        PreparedGraph graph(fixture, locations[variant], room, 1);
        constexpr usize FRAME_COUNT = 64;
        StaticArray<Array<uint8>, PHYSICAL_OPTICS_OUTPUT_COUNT> pixels;
        RenderPhysicalOpticsOutputs(graph, fixture, FRAME_COUNT, pixels);
        wave[variant] = ComputeMeanChannelRadiance(pixels[PHYSICAL_OPTICS_WAVE]);
        radiometric[variant] = ComputeMeanChannelRadiance(pixels[PHYSICAL_OPTICS_RADIOMETRIC]);
    }
    INFO("wave: unpolarized " << wave[0] << ", 0 degrees " << wave[1] << ", 90 degrees " << wave[2]
                              << "; radiometric: unpolarized " << radiometric[0] << ", 0 degrees " << radiometric[1]
                              << ", 90 degrees " << radiometric[2]);
    // Tone mapping is per pixel, so the decoded means add up only to the quantization of the 8-bit images.
    constexpr float32 RELATIVE_TOLERANCE = .03F;
    CHECK(math::Abs(wave[1] + wave[2] - wave[0]) <= RELATIVE_TOLERANCE * wave[0]);
    CHECK(math::Abs(radiometric[1] + radiometric[2] - radiometric[0]) <= RELATIVE_TOLERANCE * radiometric[0]);
    CHECK(math::Abs(radiometric[1] - radiometric[2]) <= RELATIVE_TOLERANCE * radiometric[0]);
    constexpr float32 POLARIZATION_CONTRAST = .01F;
    CHECK(math::Abs(wave[1] - wave[2]) > POLARIZATION_CONTRAST * wave[0]);
}

namespace
{
// ris-projected-solid-angle template tests. Thanks to Ishaan Shah, Aakash KT and P. J. Narayanan, "Combining Resampled
// Importance and Projected Solid Angle Samplings for Many Area Light Rendering", SIGGRAPH Asia 2023 Technical
// Communications, https://doi.org/10.1145/3610543.3626165 : the template resamples emissive triangles by their
// unshadowed LTC shading and samples the selected one with Christoph Peters' projected-solid-angle and LTC techniques
// ("BRDF Importance Sampling for Polygonal Lights", ACM Transactions on Graphics 40(4), Article 140, 2021,
// https://doi.org/10.1145/3450626.3459672). Its outputs follow the veach-guibas-mis order (combined MIS, light
// strategy, BSDF strategy), so the Veach and Guibas helpers above read them. Acceptance is
// docs/architecture/many-area-light-sampling-reference-review.md, "Acceptance", item 3.
constexpr uint32 EMISSION_MAP_SIDE = 4;
constexpr usize EMISSION_MAP_TEXEL_BYTES = 4;
constexpr usize EMISSION_MAP_BYTES =
    static_cast<usize>(EMISSION_MAP_SIDE) * EMISSION_MAP_SIDE * EMISSION_MAP_TEXEL_BYTES;
/// First corner of the Cornell light in CORNELL_CORNERS_WORLD.
constexpr usize CORNELL_LIGHT_FIRST_CORNER = 20;

/// A 4 x 4 linear emission map for the Cornell light, white, warm, cool and black texels in diagonal stripes, and the
/// room's UVs, which span the map over the light. The light's emission varies by a factor of four per channel and is
/// zero on a quarter of its area, while the emitter power CDF and the RIS target see its constant Emission: a light
/// sample that ignored the map at the sampled point, or a density that assumed uniform emission, would bias the image.
/// The room borrows this object's arrays, so it is neither copied nor moved.
struct EmissionMap final
{
    StaticArray<math::Vector2, CORNELL_VERTEX_COUNT> Texcoords{};
    StaticArray<uint8, EMISSION_MAP_BYTES> Texels{};
    EmissionMap()
    {
        constexpr usize COLOR_COUNT = 4;
        constexpr StaticArray<StaticArray<uint8, EMISSION_MAP_TEXEL_BYTES>, COLOR_COUNT> COLORS{
            {{{255, 255, 255, 255}}, {{255, 128, 64, 255}}, {{64, 128, 255, 255}}, {{0, 0, 0, 255}}}};
        for (uint32 y = 0; y < EMISSION_MAP_SIDE; ++y)
        {
            for (uint32 x = 0; x < EMISSION_MAP_SIDE; ++x)
            {
                const usize texel = (static_cast<usize>(y) * EMISSION_MAP_SIDE + x) * EMISSION_MAP_TEXEL_BYTES;
                const StaticArray<uint8, EMISSION_MAP_TEXEL_BYTES>& color = COLORS[(x + y) % COLOR_COUNT];
                for (usize channel = 0; channel < EMISSION_MAP_TEXEL_BYTES; ++channel)
                {
                    Texels[texel + channel] = color[channel];
                }
            }
        }
        // The light's corners in their winding order; every other corner keeps UV zero, where no map is bound.
        Texcoords[CORNELL_LIGHT_FIRST_CORNER] = {0, 0};
        Texcoords[CORNELL_LIGHT_FIRST_CORNER + 1] = {1, 0};
        Texcoords[CORNELL_LIGHT_FIRST_CORNER + 2] = {1, 1};
        Texcoords[CORNELL_LIGHT_FIRST_CORNER + 3] = {0, 1};
    }
    EmissionMap(const EmissionMap&) = delete;
    EmissionMap& operator=(const EmissionMap&) = delete;
};

/// Bind map to the Cornell light of inoutRoom; both must outlive every Update that reads the room.
void AttachEmissionMap(const EmissionMap& map, CornellBox& inoutRoom)
{
    inoutRoom.Meshes[0].Geometry.Texcoords = map.Texcoords.GetData();
    inoutRoom.Materials[CORNELL_LIGHT].EmissionTexture = {map.Texels.GetData(),
                                                          map.Texels.GetSize(),
                                                          static_cast<usize>(EMISSION_MAP_SIDE) *
                                                              EMISSION_MAP_TEXEL_BYTES,
                                                          EMISSION_MAP_SIDE,
                                                          EMISSION_MAP_SIDE,
                                                          rhi::RasterFormat::Rgba8Unorm};
}

// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const PackageLocation RIS_PROJECTED_SOLID_ANGLE_TEMPLATE{LUDUS_RG3_RIS_PROJECTED_SOLID_ANGLE_TEMPLATE_DIRECTORY,
                                                         "rg2_ris_projected_solid_angle_template.lurgrt"};
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const PackageLocation VEACH_GUIBAS_TRIANGLE_LOOP{LUDUS_RG3_VEACH_GUIBAS_MIS_TRIANGLE_LOOP_DIRECTORY,
                                                 "rg2_veach_guibas_mis_triangle_loop.lurgrt"};

/// Render both templates on one room at 256 samples per pixel and require that the three RIS outputs and the Veach and
/// Guibas output veachOutput (VEACH_GUIBAS_LIGHT_SAMPLING or VEACH_GUIBAS_MIS) estimate the same integral.
template <typename Room>
void CheckRisOutputsAgreeWithVeachGuibas(const GraphGpuFixture& fixture, const Room& room, usize veachOutput)
{
    PreparedGraph ris(fixture, RIS_PROJECTED_SOLID_ANGLE_TEMPLATE, room, 1);
    REQUIRE(ris.Programs.HasPersistentRayBuffers == true);
    // Every pass walks the compute BVH: a compute ray-tracing package with no native ray requirement.
    REQUIRE(renderer::RequiresHardwareRayTracing(ris.Plan) == false);
    REQUIRE(renderer::UsesRayTracing(ris.Plan) == true);
    for (usize pass = 0; pass < ris.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(ris.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK(ris.Plan.Passes[pass].Traversal == format::RayTraversal::ComputeBvh);
        CHECK((ris.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= VEACH_GUIBAS_FIRST_SHADE_PASS));
    }
    constexpr usize FRAME_COUNT = 256;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
    RenderVeachGuibasOutputs(ris, fixture, FRAME_COUNT, pixels);
    PreparedGraph veach(fixture, VEACH_GUIBAS_TRIANGLE_LOOP, room, 1);
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> veachPixels;
    RenderVeachGuibasOutputs(veach, fixture, FRAME_COUNT, veachPixels);
    const math::Vector3 veachMean = ComputeMeanRadiance(veachPixels[veachOutput]);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(veachMean.X > MINIMUM_MEAN_RADIANCE);
    // Estimates of one integral, compared after decoding the tone-mapped running means, at 256 samples per pixel as
    // for the Veach and Guibas template's same-integral check.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
    {
        const math::Vector3 mean = ComputeMeanRadiance(pixels[output]);
        INFO("RIS output " << output << " mean=" << mean.X << ',' << mean.Y << ',' << mean.Z
                           << ", Veach and Guibas output " << veachOutput << " mean=" << veachMean.X << ','
                           << veachMean.Y << ',' << veachMean.Z);
        CheckMeansAgree(mean, veachMean, RELATIVE_MEAN_TOLERANCE);
    }
}
} // namespace

TEST_CASE("The RIS projected-solid-angle template's outputs agree with the Veach and Guibas template",
          "[render-graph][gpu][ris-projected-solid-angle][template]")
{
    GraphGpuFixture fixture(false, false);
    {
        PreparedGraph ris(fixture, RIS_PROJECTED_SOLID_ANGLE_TEMPLATE, CornellBox{}, 1);
        CheckSameStage(
            ris.Programs.RayCompute,
            packages::rg2_ris_projected_solid_angle_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                           shaders::renderer_composite::Fragment())
                .RayCompute);
    }
    SECTION("glossy Cornell room with a sky")
    {
        CornellBox room;
        MakeRoomGlossy(room);
        CheckRisOutputsAgreeWithVeachGuibas(fixture, room, VEACH_GUIBAS_LIGHT_SAMPLING);
    }
    SECTION("many emitters of different power")
    {
        const ManyEmitterRoom room;
        CheckRisOutputsAgreeWithVeachGuibas(fixture, room, VEACH_GUIBAS_LIGHT_SAMPLING);
    }
    SECTION("a textured emitter over rough dielectric surfaces")
    {
        const EmissionMap map;
        CornellBox room;
        AttachEmissionMap(map, room);
        // A rough dielectric, as in the many-emitter room, so the diffuse and LTC techniques both carry weight.
        constexpr float32 DIELECTRIC_ROUGHNESS = .4F;
        room.Materials[CORNELL_WHITE].Roughness = DIELECTRIC_ROUGHNESS;
        CheckRisOutputsAgreeWithVeachGuibas(fixture, room, VEACH_GUIBAS_LIGHT_SAMPLING);
    }
    SECTION("a two-sided emitter over minimum-roughness metal")
    {
        // The LTC table's smallest roughness, where the specular technique carries almost all the weight.
        constexpr float32 MINIMUM_ROUGHNESS = .045F;
        CornellBox room;
        room.Materials[CORNELL_WHITE].Metallic = 1;
        room.Materials[CORNELL_WHITE].Roughness = MINIMUM_ROUGHNESS;
        room.Materials[CORNELL_LIGHT].IsEmissionTwoSided = true;
        // The upper face lights the ceiling 2 cm away, and the floor mirrors the light. There, Veach and Guibas
        // area-uniform light sampling has unbounded variance: at 256 samples per pixel its image mean is about 4%
        // low, while its MIS and BSDF outputs agree with every RIS output. Compare with its MIS output instead.
        CheckRisOutputsAgreeWithVeachGuibas(fixture, room, VEACH_GUIBAS_MIS);
    }
}

TEST_CASE("The RIS projected-solid-angle MIS output has less error than Veach and Guibas MIS with many emitters",
          "[render-graph][gpu][ris-projected-solid-angle][template][mis]")
{
    // Shah et al.'s motivation: with many emitters of unequal power, uniform emitter selection and area sampling waste
    // most light samples, while RIS over emitted power and the receiver's LTC shading concentrates them. Compare both
    // templates' MIS images at equal samples per pixel with an independent converged image: the Veach and Guibas MIS
    // output at 1024 samples per pixel, whose scene revision reseeds sampling. The error is measured on the tone-mapped
    // image (ComputeDisplayMeanSquaredError); the decoded linear error is reported beside it.
    GraphGpuFixture fixture(false, false);
    const ManyEmitterRoom room;
    // One graph at a time: the device admits a bounded number of ray graph jobs.
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> risPixels;
    {
        PreparedGraph ris(fixture, RIS_PROJECTED_SOLID_ANGLE_TEMPLATE, room, 1);
        RenderVeachGuibasOutputs(ris, fixture, LOW_FRAME_COUNT, risPixels);
    }
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> veachPixels;
    {
        PreparedGraph veach(fixture, VEACH_GUIBAS_TRIANGLE_LOOP, room, 1);
        RenderVeachGuibasOutputs(veach, fixture, LOW_FRAME_COUNT, veachPixels);
    }
    constexpr uint64 CONVERGED_REVISION = 2;
    constexpr usize CONVERGED_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> converged;
    {
        PreparedGraph convergedGraph(fixture, VEACH_GUIBAS_TRIANGLE_LOOP, room, CONVERGED_REVISION);
        RenderVeachGuibasOutputs(convergedGraph, fixture, CONVERGED_FRAME_COUNT, converged);
    }
    const float64 risError = ComputeDisplayMeanSquaredError(risPixels[VEACH_GUIBAS_MIS], converged[VEACH_GUIBAS_MIS]);
    const float64 veachError =
        ComputeDisplayMeanSquaredError(veachPixels[VEACH_GUIBAS_MIS], converged[VEACH_GUIBAS_MIS]);
    const float64 risLinearError = ComputeMeanSquaredError(risPixels[VEACH_GUIBAS_MIS], converged[VEACH_GUIBAS_MIS]);
    const float64 veachLinearError =
        ComputeMeanSquaredError(veachPixels[VEACH_GUIBAS_MIS], converged[VEACH_GUIBAS_MIS]);
    INFO("MIS mean squared error at " << LOW_FRAME_COUNT << " samples, tone-mapped: RIS projected solid angle="
                                      << risError << ", Veach and Guibas=" << veachError
                                      << "; decoded linear: RIS projected solid angle=" << risLinearError
                                      << ", Veach and Guibas=" << veachLinearError);
    CHECK(risError < veachError);
}

namespace
{
// polygonal-light-sampling template tests. Thanks to Christoph Peters, "BRDF Importance Sampling for Polygonal Lights",
// ACM Transactions on Graphics 40(4), Article 140, 2021, https://doi.org/10.1145/3450626.3459672 : the template shades
// every emissive triangle with his projected solid angle (section 3) and LTC (section 4.1) techniques and exports
// clamped optimal MIS (section 4.3), the balance heuristic, and each technique alone. Every pass is a shade pass; the
// first also records the primary hit. The CPU oracle and its parity with the template's estimators are in
// polygonal_light_sampling_oracle_tests.cpp and polygonal_light_sampling_parity_tests.cpp.
constexpr usize POLYGONAL_LIGHT_OUTPUT_COUNT = 4;
constexpr usize POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS = 0;
constexpr usize POLYGONAL_LIGHT_BALANCE_HEURISTIC = 1;
constexpr usize POLYGONAL_LIGHT_PROJECTED_SOLID_ANGLE = 2;
constexpr usize POLYGONAL_LIGHT_LTC = 3;
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const PackageLocation POLYGONAL_LIGHT_SAMPLING_TEMPLATE{LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_TEMPLATE_DIRECTORY,
                                                        "rg2_polygonal_light_sampling_template.lurgrt"};

/// Render frameCount frames of the template and read each output's running mean after the last one. The template's
/// four passes write its four outputs in output order.
void RenderPolygonalLightOutputs(PreparedGraph& inoutTemplate,
                                 const GraphGpuFixture& fixture,
                                 usize frameCount,
                                 StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT>& outPixels)
{
    REQUIRE(inoutTemplate.Plan.Passes.GetSize() == POLYGONAL_LIGHT_OUTPUT_COUNT);
    StaticArray<uint32, POLYGONAL_LIGHT_OUTPUT_COUNT> exports{};
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        exports[output] = inoutTemplate.Plan.Passes[output].Color;
        REQUIRE(exports[output] < inoutTemplate.Plan.Resources.GetSize());
        REQUIRE(inoutTemplate.Plan.Resources[exports[output]].IsExported == 1);
    }
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutTemplate.Graph, fixture);
    }
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        ReadExport(inoutTemplate.Graph, fixture, exports[output], {}, outPixels[output]);
    }
}

/// The Cornell room with glossy metal on its white surfaces, for comparisons of the mesh estimators alone.
void MakeRoomGlossyWithoutSky(CornellBox& inoutRoom)
{
    constexpr float32 GLOSSY_ROUGHNESS = .3F;
    inoutRoom.Materials[CORNELL_WHITE].Metallic = 1;
    inoutRoom.Materials[CORNELL_WHITE].Roughness = GLOSSY_ROUGHNESS;
}

/// Render the template and the Veach and Guibas triangle-loop template on one room at 256 samples per pixel. The
/// three unbiased outputs must agree with Veach and Guibas MIS; the LTC output estimates only the part of the integral
/// inside the LTC's support, so it may be lower but not higher.
void CheckPolygonalLightOutputsAgreeWithVeachGuibas(const GraphGpuFixture& fixture, const CornellBox& room)
{
    constexpr usize FRAME_COUNT = 256;
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> pixels;
    {
        PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
        REQUIRE(polygonal.Programs.HasPersistentRayBuffers == true);
        // Every pass walks the compute BVH and accumulates its own output.
        REQUIRE(renderer::RequiresHardwareRayTracing(polygonal.Plan) == false);
        REQUIRE(renderer::UsesRayTracing(polygonal.Plan) == true);
        for (usize pass = 0; pass < polygonal.Plan.Passes.GetSize(); ++pass)
        {
            INFO("pass " << pass);
            CHECK(polygonal.Plan.Passes[pass].Program == format::Technique::RayTracing);
            CHECK(polygonal.Plan.Passes[pass].Traversal == format::RayTraversal::ComputeBvh);
            CHECK(polygonal.Plan.Passes[pass].AccumulationSamples > 0);
        }
        RenderPolygonalLightOutputs(polygonal, fixture, FRAME_COUNT, pixels);
    }
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> veachPixels;
    {
        PreparedGraph veach(fixture, VEACH_GUIBAS_TRIANGLE_LOOP, room, 1);
        RenderVeachGuibasOutputs(veach, fixture, FRAME_COUNT, veachPixels);
    }
    const math::Vector3 veachMean = ComputeMeanRadiance(veachPixels[VEACH_GUIBAS_MIS]);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(veachMean.X > MINIMUM_MEAN_RADIANCE);
    // Estimates of one integral, compared after decoding the tone-mapped running means, as for the other templates.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        // Invalid hit records, exhausted budgets and failed queries would show magenta.
        REQUIRE(CountFailurePixels(pixels[output]) == 0);
        const math::Vector3 mean = ComputeMeanRadiance(pixels[output]);
        INFO("polygonal-light output " << output << " mean=" << mean.X << ',' << mean.Y << ',' << mean.Z
                                       << ", Veach and Guibas MIS mean=" << veachMean.X << ',' << veachMean.Y << ','
                                       << veachMean.Z);
        if (output == POLYGONAL_LIGHT_LTC)
        {
            CHECK(mean.X > MINIMUM_MEAN_RADIANCE);
            CHECK(mean.X < (1 + RELATIVE_MEAN_TOLERANCE) * veachMean.X);
            CHECK(mean.Y < (1 + RELATIVE_MEAN_TOLERANCE) * veachMean.Y);
            CHECK(mean.Z < (1 + RELATIVE_MEAN_TOLERANCE) * veachMean.Z);
            continue;
        }
        CheckMeansAgree(mean, veachMean, RELATIVE_MEAN_TOLERANCE);
    }
}
} // namespace

TEST_CASE("The polygonal-light-sampling template's unbiased outputs agree with Veach and Guibas MIS",
          "[render-graph][gpu][polygonal-light-sampling][template]")
{
    GraphGpuFixture fixture(false, false);
    {
        PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, CornellBox{}, 1);
        CheckSameStage(
            polygonal.Programs.RayCompute,
            packages::rg2_polygonal_light_sampling_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                          shaders::renderer_composite::Fragment())
                .RayCompute);
    }
    SECTION("diffuse Cornell room")
    {
        const CornellBox room;
        CheckPolygonalLightOutputsAgreeWithVeachGuibas(fixture, room);
    }
    SECTION("glossy Cornell room")
    {
        CornellBox room;
        MakeRoomGlossyWithoutSky(room);
        CheckPolygonalLightOutputsAgreeWithVeachGuibas(fixture, room);
    }
}

TEST_CASE("Polygonal-light clamped optimal MIS has less error than projected solid angle sampling on glossy metal",
          "[render-graph][gpu][polygonal-light-sampling][template][mis]")
{
    // Peters 2021, sections 4.2 and 6.3 and Figs. 10 and 14: projected solid angle sampling suits diffuse shading but
    // not specular highlights, which the LTC technique samples; MIS combines both. Compare low-sample images of each
    // output with an independent converged clamped optimal MIS image, whose scene revision reseeds sampling. The
    // error is measured on the tone-mapped image (ComputeDisplayMeanSquaredError); the decoded linear error and the
    // balance heuristic's are reported beside it.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> pixels;
    {
        PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
        RenderPolygonalLightOutputs(polygonal, fixture, LOW_FRAME_COUNT, pixels);
    }
    constexpr uint64 CONVERGED_REVISION = 2;
    constexpr usize CONVERGED_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> converged;
    {
        PreparedGraph convergedGraph(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, CONVERGED_REVISION);
        RenderPolygonalLightOutputs(convergedGraph, fixture, CONVERGED_FRAME_COUNT, converged);
    }
    const Array<uint8>& reference = converged[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS];
    const float64 clamped = ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference);
    const float64 balance = ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_BALANCE_HEURISTIC], reference);
    const float64 projectedSolidAngle =
        ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_PROJECTED_SOLID_ANGLE], reference);
    const float64 clampedLinear = ComputeMeanSquaredError(pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference);
    const float64 balanceLinear = ComputeMeanSquaredError(pixels[POLYGONAL_LIGHT_BALANCE_HEURISTIC], reference);
    const float64 projectedSolidAngleLinear =
        ComputeMeanSquaredError(pixels[POLYGONAL_LIGHT_PROJECTED_SOLID_ANGLE], reference);
    INFO("mean squared error at " << LOW_FRAME_COUNT << " samples, tone-mapped: clamped optimal MIS=" << clamped
                                  << ", balance heuristic=" << balance << ", projected solid angle="
                                  << projectedSolidAngle << "; decoded linear: clamped optimal MIS=" << clampedLinear
                                  << ", balance heuristic=" << balanceLinear
                                  << ", projected solid angle=" << projectedSolidAngleLinear);
    CHECK(clamped < projectedSolidAngle);
}

TEST_CASE("Polygonal-light outputs illuminate the same receiver from different scene light kinds",
          "[render-graph][gpu][polygonal-light-sampling][template]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    constexpr float32 CEILING_RADIANCE = 12;
    constexpr float32 SKY_RADIANCE = 2;
    constexpr float32 SUN_ILLUMINANCE = 2;
    constexpr usize FRAME_COUNT = 32;
    room.Materials[CORNELL_LIGHT].Emission = {CEILING_RADIANCE, 0, 0};
    room.Inputs.Environment = {0, 0, SKY_RADIANCE};
    renderer::DirectLight sun;
    sun.SourceId = 1;
    sun.Kind = renderer::LightKind::Directional;
    sun.Direction = {0, 0, -1};
    sun.Color = {0, 1, 0};
    sun.Intensity = SUN_ILLUMINANCE;
    room.Inputs.Lights = {&sun, 1};

    PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> pixels;
    RenderPolygonalLightOutputs(polygonal, fixture, FRAME_COUNT, pixels);

    // The center patch sees the non-emissive back wall. Red is from the ceiling mesh,
    // green from the directional light, and blue from the environment through the open front.
    // Average across the patch so the test does not rely on a single pixel sampling that opening.
    constexpr usize PATCH_RADIUS = 4;
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        REQUIRE(CountFailurePixels(pixels[output]) == 0);
        uint32 meshTotal = 0;
        uint32 sunTotal = 0;
        uint32 skyTotal = 0;
        uint32 expectedSunTotal = 0;
        uint32 expectedSkyTotal = 0;
        for (usize row = HEIGHT / 2 - PATCH_RADIUS; row < HEIGHT / 2 + PATCH_RADIUS; ++row)
        {
            for (usize column = WIDTH / 2 - PATCH_RADIUS; column < WIDTH / 2 + PATCH_RADIUS; ++column)
            {
                const usize address = GetPixel(column, row);
                meshTotal += pixels[output][address];
                sunTotal += pixels[output][address + 1];
                skyTotal += pixels[output][address + 2];
                expectedSunTotal += pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS][address + 1];
                expectedSkyTotal += pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS][address + 2];
            }
        }
        CHECK(meshTotal > 0);
        CHECK(sunTotal > 0);
        CHECK(skyTotal > 0);
        CHECK(sunTotal == expectedSunTotal);
        CHECK(skyTotal == expectedSkyTotal);
    }
}

TEST_CASE("The polygonal-light-sampling template fails explicitly beyond its emissive triangle budget",
          "[render-graph][gpu][polygonal-light-sampling][template]")
{
    // The many-emitter room has 32 emissive triangles. Both MIS passes would need 64 shadow rays against the
    // technique's 16, so every pass reports the failure color where it shades a surface instead of dropping lights.
    GraphGpuFixture fixture(false, false);
    const ManyEmitterRoom room;
    PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> pixels;
    RenderPolygonalLightOutputs(polygonal, fixture, 1, pixels);
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        // The room fills most of the view; only the open front shows the environment.
        CHECK(CountFailurePixels(pixels[output]) > static_cast<usize>(WIDTH) * HEIGHT / 2);
    }
}

namespace
{
// An occluded penumbra after Peters 2021, Fig. 10 and section 4.3: a blue diffuse plane and a white glossy plane lit
// by a rectangular Lambertian emitter, with a wall between them that casts a large penumbra over the lower half of both
// planes. Outside the specular highlight the specular coefficient c_1 is small, so the weighted balance heuristic
// (v = 1) gives the LTC samples almost no weight in the penumbra; clamped optimal MIS (v = 1/2) keeps half of the
// balance heuristic there. The planes face the camera at z = -1. The wall is a one-sided quad facing the emitter, so
// the camera sees its black back face; shadow rays meet it from either side.
constexpr usize PENUMBRA_QUAD_COUNT = 4;
constexpr usize PENUMBRA_VERTEX_COUNT = PENUMBRA_QUAD_COUNT * MANY_EMITTER_QUAD_CORNERS;
constexpr usize PENUMBRA_INDEX_COUNT = PENUMBRA_QUAD_COUNT * MANY_EMITTER_QUAD_INDICES;
constexpr usize PENUMBRA_TRIANGLE_COUNT = PENUMBRA_QUAD_COUNT * 2;
constexpr uint32 PENUMBRA_DIFFUSE = 0;
constexpr uint32 PENUMBRA_GLOSSY = 1;
constexpr uint32 PENUMBRA_WALL = 2;
constexpr uint32 PENUMBRA_LIGHT = 3;
constexpr usize PENUMBRA_MATERIAL_COUNT = 4;
/// Each quad's corners wind counterclockwise seen from the side its geometric normal faces.
constexpr StaticArray<math::Vector3, PENUMBRA_VERTEX_COUNT> PENUMBRA_CORNERS_WORLD{{
    // The blue diffuse plane (left) and the white glossy plane (right), facing the camera.
    {-1.6F, -1.2F, -1},
    {0, -1.2F, -1},
    {0, 1, -1},
    {-1.6F, 1, -1},
    {0, -1.2F, -1},
    {1.6F, -1.2F, -1},
    {1.6F, 1, -1},
    {0, 1, -1},
    // The wall, horizontal below the emitter and facing it, 0.45 in front of the planes so light passes beneath it.
    {-1.6F, .5F, .6F},
    {1.6F, .5F, .6F},
    {1.6F, .5F, -.55F},
    {-1.6F, .5F, -.55F},
    // The one-sided emitter, facing down.
    {-.8F, 1.1F, -.8F},
    {.8F, 1.1F, -.8F},
    {.8F, 1.1F, .2F},
    {-.8F, 1.1F, .2F},
}};
constexpr StaticArray<uint32, PENUMBRA_QUAD_COUNT> PENUMBRA_QUAD_MATERIALS{
    {PENUMBRA_DIFFUSE, PENUMBRA_GLOSSY, PENUMBRA_WALL, PENUMBRA_LIGHT}};

/// The occluded-penumbra scene with the Cornell room's camera. The mesh borrows this object's arrays, so it is neither
/// copied nor moved.
struct OccludedPenumbraRoom final
{
    StaticArray<math::Vector3, PENUMBRA_VERTEX_COUNT> Positions = PENUMBRA_CORNERS_WORLD;
    StaticArray<uint32, PENUMBRA_INDEX_COUNT> Indices{};
    StaticArray<uint32, PENUMBRA_TRIANGLE_COUNT> Slots{};
    StaticArray<uint32, PENUMBRA_MATERIAL_COUNT> Bindings{
        {PENUMBRA_DIFFUSE, PENUMBRA_GLOSSY, PENUMBRA_WALL, PENUMBRA_LIGHT}};
    StaticArray<renderer::SceneShaderMaterial, PENUMBRA_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;
    OccludedPenumbraRoom()
    {
        for (usize quad = 0; quad < PENUMBRA_QUAD_COUNT; ++quad)
        {
            WriteQuad(quad, PENUMBRA_QUAD_MATERIALS[quad], Indices.GetData(), Slots.GetData());
        }
        constexpr float32 DIFFUSE_ROUGHNESS = 1;
        constexpr float32 GLOSSY_ROUGHNESS = .25F;
        Materials[PENUMBRA_DIFFUSE].BaseColor = {.1F, .2F, .8F};
        Materials[PENUMBRA_DIFFUSE].Roughness = DIFFUSE_ROUGHNESS;
        Materials[PENUMBRA_GLOSSY].BaseColor = {.8F, .8F, .8F};
        Materials[PENUMBRA_GLOSSY].Roughness = GLOSSY_ROUGHNESS;
        Materials[PENUMBRA_WALL].BaseColor = {.5F, .5F, .5F};
        Materials[PENUMBRA_LIGHT].BaseColor = {.8F, .8F, .8F};
        Materials[PENUMBRA_LIGHT].Emission = {6, 6, 6};
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    OccludedPenumbraRoom(const OccludedPenumbraRoom&) = delete;
    OccludedPenumbraRoom& operator=(const OccludedPenumbraRoom&) = delete;
};

/// Pixels [FirstColumn, EndColumn) x [FirstRow, EndRow) of a WIDTH x HEIGHT image.
struct PixelRegion final
{
    uint32 FirstColumn = 0;
    uint32 EndColumn = WIDTH;
    uint32 FirstRow = 0;
    uint32 EndRow = HEIGHT;
};

// The Cornell camera maps a point (x, y, -1) on the planes to column 48 + 16 x and row 32 - 16 y. The penumbra covers
// the planes below y = 0.2, down to their lower edge at y = -1.2; the planes meet at x = 0.
constexpr PixelRegion PENUMBRA_DIFFUSE_REGION{23, 48, 29, 51};
constexpr PixelRegion PENUMBRA_GLOSSY_REGION{48, 73, 29, 51};

/// ComputeDisplayMeanSquaredError over one region of RGBA8 images of WIDTH x HEIGHT pixels.
float64 ComputeDisplayMeanSquaredError(const Array<uint8>& pixels, const Array<uint8>& converged, PixelRegion region)
{
    constexpr usize CHANNEL_COUNT = 3;
    constexpr usize BYTES_PER_PIXEL = 4;
    constexpr float64 MAXIMUM_CHANNEL = 255;
    REQUIRE(pixels.GetSize() == PIXEL_BYTES);
    REQUIRE(converged.GetSize() == pixels.GetSize());
    REQUIRE(region.FirstColumn < region.EndColumn);
    REQUIRE(region.EndColumn <= WIDTH);
    REQUIRE(region.FirstRow < region.EndRow);
    REQUIRE(region.EndRow <= HEIGHT);
    float64 sum = 0;
    for (uint32 row = region.FirstRow; row < region.EndRow; ++row)
    {
        for (uint32 column = region.FirstColumn; column < region.EndColumn; ++column)
        {
            const usize address = (static_cast<usize>(row) * WIDTH + column) * BYTES_PER_PIXEL;
            for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
            {
                const float64 difference = (static_cast<float64>(pixels[address + channel]) -
                                            static_cast<float64>(converged[address + channel])) /
                                           MAXIMUM_CHANNEL;
                sum += difference * difference;
            }
        }
    }
    const usize pixelCount =
        static_cast<usize>(region.EndColumn - region.FirstColumn) * (region.EndRow - region.FirstRow);
    return sum / static_cast<float64>(pixelCount * CHANNEL_COUNT);
}

} // namespace

TEST_CASE("Polygonal-light clamped optimal MIS beats the weighted balance heuristic in an occluded penumbra",
          "[render-graph][gpu][polygonal-light-sampling][template][mis]")
{
    // Peters 2021, section 4.3 and Fig. 10: the weighted balance heuristic is optimal without occlusion but noisy in a
    // diffuse penumbra, which clamped optimal MIS with v = 1/2 fixes. Peters reports the error with overexposed pixels
    // clamped, where clamped optimal MIS wins (RMSE 0.188 against 0.202); the tone-mapped error here is bounded the
    // same way. The two packages share the scene revision, so they draw the same samples, and the converged reference
    // has its own. On Apple M5, over six independent revisions against a 4096-sample reference, the clamped optimal
    // MIS error was 0.63 to 0.67 times the weighted balance heuristic's in the diffuse plane's penumbra, 0.82 to 0.86
    // times in the glossy plane's, about equal in the fully lit strip above the wall, and 0.93 to 0.96 times over the
    // image; the bounds below leave at least four of those revisions' standard deviations.
    GraphGpuFixture fixture(false, false);
    const OccludedPenumbraRoom room;
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> pixels;
    {
        PreparedGraph polygonal(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
        RenderPolygonalLightOutputs(polygonal, fixture, LOW_FRAME_COUNT, pixels);
    }
    // The template staged with PROJECTED_SOLID_ANGLE_MIS_VISIBILITY = 1 (CMakeLists.txt): its color output is the
    // weighted balance heuristic, and its other outputs do not depend on v.
    const PackageLocation weightedTemplate{LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_WEIGHTED_DIRECTORY,
                                           "rg2_polygonal_light_sampling_weighted.lurgrt"};
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> weightedPixels;
    {
        PreparedGraph weighted(fixture, weightedTemplate, room, 1);
        RenderPolygonalLightOutputs(weighted, fixture, LOW_FRAME_COUNT, weightedPixels);
    }
    constexpr uint64 CONVERGED_REVISION = 2;
    constexpr usize CONVERGED_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, POLYGONAL_LIGHT_OUTPUT_COUNT> converged;
    {
        PreparedGraph convergedGraph(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, CONVERGED_REVISION);
        RenderPolygonalLightOutputs(convergedGraph, fixture, CONVERGED_FRAME_COUNT, converged);
    }
    for (usize output = 0; output < POLYGONAL_LIGHT_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        REQUIRE(CountFailurePixels(pixels[output]) == 0);
        REQUIRE(CountFailurePixels(weightedPixels[output]) == 0);
        // Only the color output depends on v.
        if (output != POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS)
        {
            CHECK(CountDifferingPixels(pixels[output], weightedPixels[output], 0) == 0);
        }
    }
    const Array<uint8>& reference = converged[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS];
    const float64 clamped = ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference);
    const float64 weighted =
        ComputeDisplayMeanSquaredError(weightedPixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference);
    const float64 balance = ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_BALANCE_HEURISTIC], reference);
    const float64 clampedDiffusePenumbra =
        ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference, PENUMBRA_DIFFUSE_REGION);
    const float64 weightedDiffusePenumbra =
        ComputeDisplayMeanSquaredError(weightedPixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS],
                                       reference,
                                       PENUMBRA_DIFFUSE_REGION);
    const float64 clampedGlossyPenumbra =
        ComputeDisplayMeanSquaredError(pixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS], reference, PENUMBRA_GLOSSY_REGION);
    const float64 weightedGlossyPenumbra =
        ComputeDisplayMeanSquaredError(weightedPixels[POLYGONAL_LIGHT_CLAMPED_OPTIMAL_MIS],
                                       reference,
                                       PENUMBRA_GLOSSY_REGION);
    INFO("tone-mapped mean squared error at "
         << LOW_FRAME_COUNT << " samples: clamped optimal MIS=" << clamped
         << ", weighted balance heuristic=" << weighted << ", balance heuristic=" << balance
         << "; diffuse penumbra: clamped optimal MIS=" << clampedDiffusePenumbra << ", weighted balance heuristic="
         << weightedDiffusePenumbra << "; glossy penumbra: clamped optimal MIS=" << clampedGlossyPenumbra
         << ", weighted balance heuristic=" << weightedGlossyPenumbra);
    constexpr float64 DIFFUSE_PENUMBRA_ERROR_RATIO = .8;
    constexpr float64 GLOSSY_PENUMBRA_ERROR_RATIO = .95;
    REQUIRE(weightedDiffusePenumbra > 0);
    CHECK(clampedDiffusePenumbra < DIFFUSE_PENUMBRA_ERROR_RATIO * weightedDiffusePenumbra);
    CHECK(clampedGlossyPenumbra < GLOSSY_PENUMBRA_ERROR_RATIO * weightedGlossyPenumbra);
    CHECK(clamped < weighted);
}

namespace
{
// The partially occluded room of shadow_occlusion_oracle.h: a Lambertian wall lit through a louvre of black slats by
// one rectangular emitter, rendered with the Veach and Guibas template, whose three outputs are light sampling with a
// shadow ray, BSDF sampling and their MIS combination of the same direct lighting. The template computes no indirect
// light, so each pixel's expected value is exact: the wall's reflectance over pi, times the emitted radiance, times the
// visible part of the emitter's projected solid angle, averaged over the pixel's jitter footprint. Unlike the
// occluded-penumbra comparison above, which measures error against a converged image, this checks bias against an
// exact reference: umbrae must stay black, and penumbra and lit pixels must agree within their Monte Carlo error.
constexpr usize OCCLUDED_ROOM_FIXED_POLYGON_COUNT = 2;
constexpr usize OCCLUDED_ROOM_VERTEX_CAPACITY =
    (OCCLUDED_ROOM_FIXED_POLYGON_COUNT + testing::LOUVRE_SLAT_CAPACITY) * testing::OCCLUSION_POLYGON_CAPACITY;
constexpr usize OCCLUDED_ROOM_TRIANGLE_CAPACITY = OCCLUDED_ROOM_VERTEX_CAPACITY;
constexpr uint32 OCCLUDED_ROOM_WALL = 0;
constexpr uint32 OCCLUDED_ROOM_SLAT = 1;
constexpr uint32 OCCLUDED_ROOM_EMITTER = 2;
constexpr usize OCCLUDED_ROOM_MATERIAL_COUNT = 3;
/// Distinct per channel, so each channel checks the shading separately.
constexpr math::Vector3 OCCLUDED_ROOM_WALL_REFLECTANCE{.8F, .5F, .25F};
/// The wall's radiance stays below about 0.6, where one tone-mapped byte spans about 2% of the radiance.
constexpr float32 OCCLUDED_ROOM_EMITTED_RADIANCE = 6;
constexpr math::Vector3 OCCLUDED_ROOM_EMISSION{OCCLUDED_ROOM_EMITTED_RADIANCE,
                                               OCCLUDED_ROOM_EMITTED_RADIANCE,
                                               OCCLUDED_ROOM_EMITTED_RADIANCE};
constexpr float64 OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD = 3.2;
constexpr float64 OCCLUDED_ROOM_WALL_MINIMUM_Y_WORLD = -2.2;
constexpr math::Vector3d OCCLUDED_ROOM_WALL_NORMAL_WORLD{0, 0, 1};
constexpr math::Vector3d OCCLUDED_ROOM_EMITTING_NORMAL_WORLD{0, -1, 0};

/// The wall, ending at the emitter's plane, counterclockwise seen from +z.
testing::OcclusionPolygon MakeOccludedRoomWall()
{
    testing::OcclusionPolygon wall;
    wall.VerticesWorld[0] = {-OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD,
                             OCCLUDED_ROOM_WALL_MINIMUM_Y_WORLD,
                             testing::WALL_Z_WORLD};
    wall.VerticesWorld[1] = {OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD,
                             OCCLUDED_ROOM_WALL_MINIMUM_Y_WORLD,
                             testing::WALL_Z_WORLD};
    wall.VerticesWorld[2] = {OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD, testing::EMITTER_HEIGHT_WORLD, testing::WALL_Z_WORLD};
    wall.VerticesWorld[3] = {-OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD,
                             testing::EMITTER_HEIGHT_WORLD,
                             testing::WALL_Z_WORLD};
    wall.VertexCount = 4;
    return wall;
}

/// The room for one louvre, with the Cornell room's camera. The mesh borrows this object's arrays, so it is neither
/// copied nor moved.
struct PartiallyOccludedRoom final
{
    testing::Louvre Louvre;
    testing::OccludedPolygonLight Light;
    StaticArray<math::Vector3, OCCLUDED_ROOM_VERTEX_CAPACITY> Positions{};
    StaticArray<uint32, OCCLUDED_ROOM_TRIANGLE_CAPACITY * 3> Indices{};
    StaticArray<uint32, OCCLUDED_ROOM_TRIANGLE_CAPACITY> Slots{};
    usize VertexCount = 0;
    usize TriangleCount = 0;
    StaticArray<uint32, OCCLUDED_ROOM_MATERIAL_COUNT> Bindings{
        {OCCLUDED_ROOM_WALL, OCCLUDED_ROOM_SLAT, OCCLUDED_ROOM_EMITTER}};
    StaticArray<renderer::SceneShaderMaterial, OCCLUDED_ROOM_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;

    explicit PartiallyOccludedRoom(const testing::LouvreDescription& description)
    {
        REQUIRE(testing::TryBuildLouvre(description, Louvre) == true);
        Light.Emitter = testing::MakeCeilingEmitter();
        Light.EmittingNormalWorld = OCCLUDED_ROOM_EMITTING_NORMAL_WORLD;
        Light.Occluders = {Louvre.Slats.GetData(), Louvre.SlatCount};
        addPolygon(MakeOccludedRoomWall(), OCCLUDED_ROOM_WALL);
        addPolygon(Light.Emitter, OCCLUDED_ROOM_EMITTER);
        for (usize slat = 0; slat < Louvre.SlatCount; ++slat)
        {
            addPolygon(Louvre.Slats[slat], OCCLUDED_ROOM_SLAT);
        }
        for (renderer::SceneShaderMaterial& material : Materials)
        {
            material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
            material.BaseColor = {};
        }
        Materials[OCCLUDED_ROOM_WALL].BaseColor = OCCLUDED_ROOM_WALL_REFLECTANCE;
        Materials[OCCLUDED_ROOM_EMITTER].Emission = OCCLUDED_ROOM_EMISSION;
        Meshes[0].Geometry = {Positions.GetData(), VertexCount, Indices.GetData(), TriangleCount * 3};
        Meshes[0].MaterialSlots = {Slots.GetData(), TriangleCount};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    PartiallyOccludedRoom(const PartiallyOccludedRoom&) = delete;
    PartiallyOccludedRoom& operator=(const PartiallyOccludedRoom&) = delete;

private:
    /// Append a convex polygon as a triangle fan with its winding.
    void addPolygon(const testing::OcclusionPolygon& polygon, uint32 material)
    {
        REQUIRE(VertexCount + polygon.VertexCount <= Positions.GetSize());
        const uint32 first = static_cast<uint32>(VertexCount);
        for (usize i = 0; i < polygon.VertexCount; ++i)
        {
            const math::Vector3d vertex = polygon.VerticesWorld[i];
            Positions[VertexCount] = {static_cast<float32>(vertex.X),
                                      static_cast<float32>(vertex.Y),
                                      static_cast<float32>(vertex.Z)};
            ++VertexCount;
        }
        for (usize i = 1; i + 1 < polygon.VertexCount; ++i)
        {
            Indices[TriangleCount * 3] = first;
            Indices[TriangleCount * 3 + 1] = first + static_cast<uint32>(i);
            Indices[TriangleCount * 3 + 2] = first + static_cast<uint32>(i + 1);
            Slots[TriangleCount] = material;
            ++TriangleCount;
        }
    }
};

/// The affine map between pixel coordinates (column, row, with rows downwards, as MakeCameraRay jitters them) and
/// points of the wall's plane, which is parallel to the camera's image plane.
struct WallPixelMap final
{
    math::Vector3d OriginWorld{}; ///< The wall point at pixel coordinates (0, 0).
    math::Vector3d PerColumnWorld{};
    math::Vector3d PerRowWorld{};
};

/// Pixel coordinates of a world point through a world-to-clip matrix, in float64.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the pixel column, then its row
void ProjectToPixel(const math::Matrix4& worldToClip, math::Vector3d pointWorld, float64& outColumn, float64& outRow)
{
    const StaticArray<float64, 4> point{{pointWorld.X, pointWorld.Y, pointWorld.Z, 1}};
    StaticArray<float64, 4> clip{};
    for (usize column = 0; column < 4; ++column)
    {
        const math::Vector4& matrixColumn = worldToClip.Columns[column];
        clip[0] += static_cast<float64>(matrixColumn.X) * point[column];
        clip[1] += static_cast<float64>(matrixColumn.Y) * point[column];
        clip[3] += static_cast<float64>(matrixColumn.W) * point[column];
    }
    outColumn = (clip[0] / clip[3] + 1) / 2 * WIDTH;
    outRow = (1 - clip[1] / clip[3]) / 2 * HEIGHT;
}

WallPixelMap MakeWallPixelMap(const renderer::ViewDescription& camera)
{
    // Project the wall's origin and unit steps, then invert the 2 x 2 linear part.
    float64 originColumn = 0;
    float64 originRow = 0;
    float64 xColumn = 0;
    float64 xRow = 0;
    float64 yColumn = 0;
    float64 yRow = 0;
    ProjectToPixel(camera.WorldToClip, {0, 0, testing::WALL_Z_WORLD}, originColumn, originRow);
    ProjectToPixel(camera.WorldToClip, {1, 0, testing::WALL_Z_WORLD}, xColumn, xRow);
    ProjectToPixel(camera.WorldToClip, {0, 1, testing::WALL_Z_WORLD}, yColumn, yRow);
    const float64 columnPerX = xColumn - originColumn;
    const float64 rowPerX = xRow - originRow;
    const float64 columnPerY = yColumn - originColumn;
    const float64 rowPerY = yRow - originRow;
    const float64 determinant = columnPerX * rowPerY - columnPerY * rowPerX;
    REQUIRE(math::Abs(determinant) > 0);
    WallPixelMap map;
    map.PerColumnWorld = {rowPerY / determinant, -rowPerX / determinant, 0};
    map.PerRowWorld = {-columnPerY / determinant, columnPerX / determinant, 0};
    map.OriginWorld =
        math::Vector3d{0, 0, testing::WALL_Z_WORLD} - map.PerColumnWorld * originColumn - map.PerRowWorld * originRow;
    return map;
}

/// What a pixel's footprint shows.
enum class OccludedPixelKind : uint8
{
    Excluded, ///< Part of the footprint shows a slat, the emitter or the environment.
    Umbra,    ///< One slat hides the whole emitter from the whole footprint.
    Penumbra, ///< Some footprint point sees part of the emitter.
    Lit,      ///< Every quadrature point sees the whole emitter.
};

/// The exact expected value of one pixel.
struct ExactPixel final
{
    OccludedPixelKind Kind = OccludedPixelKind::Excluded;
    StaticArray<float64, 3> Radiance{};
    /// The visible projected solid angle averaged over the footprint, in steradians.
    float64 VisibleProjectedSolidAngle = 0;
    /// The same average from the coarse quadrature that bounds the footprint quadrature's error.
    float64 CoarseVisibleProjectedSolidAngle = 0;
    /// Difference from a quadrature of half the resolution: a bound on the footprint quadrature's error.
    StaticArray<float64, 3> QuadratureError{};
};

/// Midpoints per pixel side of the footprint quadrature, and of the coarse one that bounds its error.
constexpr usize FOOTPRINT_QUADRATURE_SIDE = 8;
constexpr usize COARSE_FOOTPRINT_QUADRATURE_SIDE = FOOTPRINT_QUADRATURE_SIDE / 2;

/// The wall's reflectance in one channel times the emitted radiance: the radiance a BSDF sample returns when it reaches
/// the emitter.
float64 GetWallReflectedRadiance(usize channel)
{
    const StaticArray<float64, 3> reflectance{{static_cast<float64>(OCCLUDED_ROOM_WALL_REFLECTANCE.X),
                                               static_cast<float64>(OCCLUDED_ROOM_WALL_REFLECTANCE.Y),
                                               static_cast<float64>(OCCLUDED_ROOM_WALL_REFLECTANCE.Z)}};
    return reflectance[channel] * static_cast<float64>(OCCLUDED_ROOM_EMITTED_RADIANCE);
}

/// Whether the camera's ray through a wall point reaches it first, so the primary hit is the wall.
bool IsWallFirstHit(const PartiallyOccludedRoom& room, math::Vector3d wallPointWorld)
{
    if (math::Abs(wallPointWorld.X) > OCCLUDED_ROOM_WALL_HALF_WIDTH_WORLD ||
        wallPointWorld.Y < OCCLUDED_ROOM_WALL_MINIMUM_Y_WORLD || wallPointWorld.Y >= testing::EMITTER_HEIGHT_WORLD)
    {
        return false;
    }
    const math::Vector3 eye = room.Cameras[0].CameraPosition;
    const math::Vector3d eyeWorld{static_cast<float64>(eye.X),
                                  static_cast<float64>(eye.Y),
                                  static_cast<float64>(eye.Z)};
    if (testing::DoesSegmentCrossPolygon(eyeWorld, wallPointWorld, room.Light.Emitter) == true)
    {
        return false;
    }
    for (usize slat = 0; slat < room.Louvre.SlatCount; ++slat)
    {
        if (testing::DoesSegmentCrossPolygon(eyeWorld, wallPointWorld, room.Louvre.Slats[slat]) == true)
        {
            return false;
        }
    }
    return true;
}

/// The visible projected solid angle at a wall point; the room's receivers are always supported.
testing::VisibleProjectedSolidAngle ComputeWallSolidAngle(const PartiallyOccludedRoom& room,
                                                          math::Vector3d wallPointWorld)
{
    testing::VisibleProjectedSolidAngle solidAngle;
    REQUIRE(testing::TryComputeVisibleProjectedSolidAngle(room.Light,
                                                          wallPointWorld,
                                                          OCCLUDED_ROOM_WALL_NORMAL_WORLD,
                                                          solidAngle) == testing::OcclusionOracleStatus::Success);
    return solidAngle;
}

/// The mean visible projected solid angle over a side x side midpoint grid of the pixel's footprint. Sets
/// inoutIsPartial when a grid point does not see the whole emitter.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): pixel column and row, then the grid side
float64 IntegrateFootprint(const PartiallyOccludedRoom& room,
                           const WallPixelMap& map,
                           usize column,
                           usize row,
                           usize side,
                           bool& inoutIsPartial)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    float64 sum = 0;
    for (usize j = 0; j < side; ++j)
    {
        for (usize i = 0; i < side; ++i)
        {
            const float64 u =
                static_cast<float64>(column) + (static_cast<float64>(i) + 0.5) / static_cast<float64>(side);
            const float64 v = static_cast<float64>(row) + (static_cast<float64>(j) + 0.5) / static_cast<float64>(side);
            const testing::VisibleProjectedSolidAngle solidAngle =
                ComputeWallSolidAngle(room, map.OriginWorld + map.PerColumnWorld * u + map.PerRowWorld * v);
            sum += solidAngle.Visible;
            inoutIsPartial = inoutIsPartial == true || solidAngle.Visible < solidAngle.Emitter;
        }
    }
    return sum / static_cast<float64>(side * side);
}

/// The exact image of the room, pixel by pixel.
Array<ExactPixel> ComputeExactImage(const PartiallyOccludedRoom& room)
{
    const WallPixelMap map = MakeWallPixelMap(room.Cameras[0]);
    Array<ExactPixel> image;
    REQUIRE(image.TryResize(static_cast<usize>(WIDTH) * HEIGHT) == true);
    for (usize row = 0; row < HEIGHT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            ExactPixel& pixel = image[row * WIDTH + column];
            pixel = {};
            const auto getWallPoint = [&map, column, row](float64 u, float64 v) {
                return map.OriginWorld + map.PerColumnWorld * (static_cast<float64>(column) + u) +
                       map.PerRowWorld * (static_cast<float64>(row) + v);
            };
            // Corners and every quadrature point must show the wall.
            bool isWall = true;
            constexpr usize CORNER_COUNT = 4;
            StaticArray<usize, CORNER_COUNT> coveringOccluders{};
            for (usize corner = 0; corner < CORNER_COUNT && isWall == true; ++corner)
            {
                const math::Vector3d cornerWorld =
                    getWallPoint(static_cast<float64>(corner & 1), static_cast<float64>(corner >> 1));
                isWall = IsWallFirstHit(room, cornerWorld);
                coveringOccluders[corner] = isWall == true ? ComputeWallSolidAngle(room, cornerWorld).CoveringOccluder
                                                           : testing::NO_COVERING_OCCLUDER;
            }
            for (usize j = 0; j < FOOTPRINT_QUADRATURE_SIDE && isWall == true; ++j)
            {
                for (usize i = 0; i < FOOTPRINT_QUADRATURE_SIDE && isWall == true; ++i)
                {
                    isWall = IsWallFirstHit(
                        room,
                        getWallPoint((static_cast<float64>(i) + 0.5) / static_cast<float64>(FOOTPRINT_QUADRATURE_SIDE),
                                     (static_cast<float64>(j) + 0.5) /
                                         static_cast<float64>(FOOTPRINT_QUADRATURE_SIDE)));
                }
            }
            if (isWall == false)
            {
                continue;
            }
            // The umbra of one convex slat is convex, so one that hides the emitter from all four corners hides it
            // from the whole footprint.
            const bool isUmbra =
                coveringOccluders[0] != testing::NO_COVERING_OCCLUDER && coveringOccluders[1] == coveringOccluders[0] &&
                coveringOccluders[2] == coveringOccluders[0] && coveringOccluders[3] == coveringOccluders[0];
            if (isUmbra == true)
            {
                pixel.Kind = OccludedPixelKind::Umbra;
                continue;
            }
            bool isPartial = false;
            const float64 fine = IntegrateFootprint(room, map, column, row, FOOTPRINT_QUADRATURE_SIDE, isPartial);
            const float64 coarse =
                IntegrateFootprint(room, map, column, row, COARSE_FOOTPRINT_QUADRATURE_SIDE, isPartial);
            pixel.Kind = isPartial == true ? OccludedPixelKind::Penumbra : OccludedPixelKind::Lit;
            pixel.VisibleProjectedSolidAngle = fine;
            pixel.CoarseVisibleProjectedSolidAngle = coarse;
            for (usize channel = 0; channel < 3; ++channel)
            {
                const float64 scale = GetWallReflectedRadiance(channel) / math::kPi;
                pixel.Radiance[channel] = scale * fine;
                pixel.QuadratureError[channel] = scale * math::Abs(fine - coarse);
            }
        }
    }
    return image;
}

/// The byte ToneMap writes for one linear radiance channel at exposure 1: Reinhard x / (1 + x), sRGB, then rounding to
/// the nearest unorm8 value. DecodeToneMapped inverts it.
uint8 EncodeToneMapped(float32 radiance)
{
    constexpr float32 MAXIMUM_CHANNEL = 255;
    constexpr float32 ROUNDING = .5F;
    return static_cast<uint8>(math::EncodeSrgb(radiance / (1 + radiance)) * MAXIMUM_CHANNEL + ROUNDING);
}

/// Mean and variance of one channel's decoded byte.
struct DecodedMoments final
{
    float64 Mean = 0;
    float64 Variance = 0;
};

/// The exact distribution of BSDF sampling's decoded byte at a wall pixel after frameCount frames.
///
/// Each frame jitters uniformly over the footprint and draws its cosine-weighted direction from an independent random
/// stream. So it reaches the visible emitter with probability p, the footprint's mean visible projected solid angle
/// over pi, and then returns the wall's reflectance times the emitted radiance; otherwise it returns zero. The running
/// mean is therefore hits / frameCount of that radiance, with binomially distributed hits. Where few samples reach the
/// emitter, these means lie on a lattice coarser than one tone-mapped byte, so byte rounding does not average out as
/// it does for continuous estimates: at p = 0.01 and 64 frames the decoded mean exceeds p times the radiance by 0.5% to
/// 0.8%, depending on the channel. Over the louvres' penumbrae that is +0.3% and +0.55%, about one standard error of
/// the region test at 16 renders, and a bias that more renders would reveal.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the exact value, its channel, then the frame count
DecodedMoments ComputeBsdfSamplingMoments(float64 visibleProjectedSolidAngle, usize channel, usize frameCount)
{
    const float64 probability = visibleProjectedSolidAngle / math::kPi;
    REQUIRE(probability >= 0);
    REQUIRE(probability < 1);
    // Binomial probabilities by the recurrence P(k + 1) = P(k) (n - k) / (k + 1) p / (1 - p), from P(0) = (1 - p)^n.
    float64 mass = 1;
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        mass *= 1 - probability;
    }
    // The same float32 arithmetic as the renderer's running mean of identical samples.
    const float32 hitRadiance = static_cast<float32>(GetWallReflectedRadiance(channel));
    float64 sum = 0;
    float64 sumOfSquares = 0;
    for (usize hits = 0; hits <= frameCount; ++hits)
    {
        const float32 meanRadiance = hitRadiance * static_cast<float32>(hits) / static_cast<float32>(frameCount);
        const float64 decoded = static_cast<float64>(DecodeToneMapped(EncodeToneMapped(meanRadiance)));
        sum += mass * decoded;
        sumOfSquares += mass * decoded * decoded;
        mass *=
            static_cast<float64>(frameCount - hits) / static_cast<float64>(hits + 1) * probability / (1 - probability);
    }
    return { .Mean = sum, .Variance = math::Max(sumOfSquares - sum * sum, 0.0) };
}

/// Half the radiance spanned by the tone-mapped bytes next to value: the rounding error of one decoded byte.
float64 ComputeHalfByteStep(uint8 value)
{
    constexpr uint8 MAXIMUM_BYTE = 255;
    const float64 center = static_cast<float64>(DecodeToneMapped(value));
    const float64 above =
        value < MAXIMUM_BYTE ? static_cast<float64>(DecodeToneMapped(static_cast<uint8>(value + 1))) : center;
    const float64 below = value > 0 ? static_cast<float64>(DecodeToneMapped(static_cast<uint8>(value - 1))) : center;
    return math::Max(above - center, center - below) / 2;
}

/// Per-pixel, per-channel statistics of one output over independently seeded renders.
struct OutputStatistics final
{
    Array<float64> Sum;
    Array<float64> SumOfSquares;
    Array<float64> HalfByteStep; ///< The largest over the renders.
    usize UmbraLeaks = 0;        ///< Umbra pixels with a nonzero byte in some render.
};

void AddRender(const Array<uint8>& pixels, const Array<ExactPixel>& exact, OutputStatistics& inoutStatistics)
{
    const usize pixelCount = static_cast<usize>(WIDTH) * HEIGHT;
    REQUIRE(pixels.GetSize() == PIXEL_BYTES);
    if (inoutStatistics.Sum.IsEmpty() == true)
    {
        REQUIRE(inoutStatistics.Sum.TryResize(pixelCount * 3) == true);
        REQUIRE(inoutStatistics.SumOfSquares.TryResize(pixelCount * 3) == true);
        REQUIRE(inoutStatistics.HalfByteStep.TryResize(pixelCount * 3) == true);
    }
    for (usize pixel = 0; pixel < pixelCount; ++pixel)
    {
        bool isLeaking = false;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const uint8 value = pixels[pixel * 4 + channel];
            const float64 radiance = static_cast<float64>(DecodeToneMapped(value));
            const usize entry = pixel * 3 + channel;
            inoutStatistics.Sum[entry] += radiance;
            inoutStatistics.SumOfSquares[entry] += radiance * radiance;
            inoutStatistics.HalfByteStep[entry] =
                math::Max(inoutStatistics.HalfByteStep[entry], ComputeHalfByteStep(value));
            isLeaking = isLeaking == true || value != 0;
        }
        const bool isUmbra = exact[pixel].Kind == OccludedPixelKind::Umbra;
        inoutStatistics.UmbraLeaks += isUmbra == true && isLeaking == true ? 1 : 0;
    }
}

/// Signed error summed over a set of pixel channels, and its tolerance.
struct SummedError final
{
    usize PixelCount = 0;
    float64 Expected = 0;   ///< Sum of the exact expected values.
    float64 Error = 0;      ///< Sum of mean minus exact expected value.
    float64 Variance = 0;   ///< Of Error: the means' squared standard errors plus uniform byte rounding.
    float64 Quadrature = 0; ///< Summed footprint quadrature error bound.

    /// Add independent terms; rounding is the half-width of uniform rounding noise.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): one pixel's named error terms, in report order
    void Add(float64 expected, float64 error, float64 standardError, float64 rounding, float64 quadrature)
    {
        Expected += expected;
        Error += error;
        Variance += standardError * standardError + rounding * rounding / 3;
        Quadrature += quadrature;
    }
    /// Standard errors by which the error exceeds the quadrature bound; zero within it.
    [[nodiscard]] float64 GetStandardScore() const
    {
        const float64 excess = math::Max(math::Abs(Error) - Quadrature, 0.0);
        return Variance > 0 ? excess / math::Sqrt(Variance) : (excess > 0 ? math::Abs(Error) : 0);
    }
};

/// Side of the square pixel tiles whose summed errors are tested.
constexpr usize ERROR_TILE_SIDE = 4;

/// Compare one output's mean over renderCount independent renders of frameCount samples with the exact image.
/// @param isBsdfSampling Compare with the exact distribution of BSDF sampling's decoded bytes instead of the exact
/// radiance, the renders' spread and byte rounding.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): render count, then frames per render
void CheckOutputAgainstExactImage(const OutputStatistics& statistics,
                                  const Array<ExactPixel>& exact,
                                  usize renderCount,
                                  usize frameCount,
                                  bool isBsdfSampling,
                                  bool shouldHaveUmbra)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    REQUIRE(renderCount > 1);
    const float64 count = static_cast<float64>(renderCount);
    // One pixel's mean over a few renders is too skewed to test alone where few samples reach the emitter, as for
    // BSDF sampling in a penumbra. A tile pools the errors of its pixels, so its summed error is close to normal: about
    // 400 tiles per channel stay within five standard errors under an unbiased estimator, while a band of biased
    // pixels, such as light leaking along a slat edge, does not. The penumbra and lit regions are tested as wholes. All
    // three channels of a pixel scale one sample, so a region's variance sums their standard errors before squaring.
    constexpr float64 TILE_STANDARD_ERRORS = 5;
    constexpr float64 REGION_STANDARD_ERRORS = 4;
    constexpr usize TILE_COLUMNS = WIDTH / ERROR_TILE_SIDE;
    constexpr usize TILE_COUNT = TILE_COLUMNS * (HEIGHT / ERROR_TILE_SIDE);
    StaticArray<SummedError, TILE_COUNT * 3> tiles{};
    SummedError penumbra;
    SummedError lit;
    usize umbraCount = 0;
    for (usize pixel = 0; pixel < exact.GetSize(); ++pixel)
    {
        const ExactPixel& expected = exact[pixel];
        umbraCount += expected.Kind == OccludedPixelKind::Umbra ? 1 : 0;
        if (expected.Kind != OccludedPixelKind::Penumbra && expected.Kind != OccludedPixelKind::Lit)
        {
            continue;
        }
        SummedError& region = expected.Kind == OccludedPixelKind::Penumbra ? penumbra : lit;
        ++region.PixelCount;
        const usize tile = pixel / WIDTH / ERROR_TILE_SIDE * TILE_COLUMNS + pixel % WIDTH / ERROR_TILE_SIDE;
        SummedError pixelError;
        float64 pixelRoundingVariance = 0;
        float64 pixelStandardError = 0;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const usize entry = pixel * 3 + channel;
            const float64 mean = statistics.Sum[entry] / count;
            const float64 spread = math::Max(statistics.SumOfSquares[entry] - count * mean * mean, 0.0) / (count - 1);
            float64 expectedValue = expected.Radiance[channel];
            float64 standardError = math::Sqrt(spread / count);
            float64 rounding = statistics.HalfByteStep[entry];
            float64 quadrature = expected.QuadratureError[channel];
            if (isBsdfSampling == true)
            {
                // The exact moments include byte rounding. Where few samples reach the emitter, the renders' spread
                // underestimates the exact variance, and it is zero where none do.
                const DecodedMoments moments =
                    ComputeBsdfSamplingMoments(expected.VisibleProjectedSolidAngle, channel, frameCount);
                const DecodedMoments coarse =
                    ComputeBsdfSamplingMoments(expected.CoarseVisibleProjectedSolidAngle, channel, frameCount);
                expectedValue = moments.Mean;
                standardError = math::Sqrt(moments.Variance / count);
                rounding = 0;
                quadrature = math::Abs(moments.Mean - coarse.Mean);
            }
            const float64 error = mean - expectedValue;
            pixelError.Add(expectedValue, error, 0, 0, quadrature);
            pixelRoundingVariance += rounding * rounding;
            pixelStandardError += standardError;
            tiles[tile * 3 + channel].Add(expectedValue, error, standardError, rounding, quadrature);
        }
        region.Add(pixelError.Expected,
                   pixelError.Error,
                   pixelStandardError,
                   math::Sqrt(pixelRoundingVariance),
                   pixelError.Quadrature);
    }
    float64 largestTileScore = 0;
    usize testedTiles = 0;
    for (const SummedError& tile : tiles)
    {
        testedTiles += tile.Expected > 0 ? 1 : 0;
        largestTileScore = math::Max(largestTileScore, tile.GetStandardScore());
    }
    INFO("umbra pixels " << umbraCount << " with " << statistics.UmbraLeaks << " lit in some render; penumbra pixels "
                         << penumbra.PixelCount << " relative error " << penumbra.Error / penumbra.Expected << " ("
                         << math::Sqrt(penumbra.Variance) / penumbra.Expected << " standard error); lit pixels "
                         << lit.PixelCount << " relative error " << lit.Error / lit.Expected << " ("
                         << math::Sqrt(lit.Variance) / lit.Expected << " standard error); largest score of "
                         << testedTiles << " tile channels " << largestTileScore);
    CHECK(statistics.UmbraLeaks == 0);
    CHECK((umbraCount > 0) == shouldHaveUmbra);
    REQUIRE(penumbra.PixelCount > 0);
    REQUIRE(lit.PixelCount > 0);
    CHECK(largestTileScore <= TILE_STANDARD_ERRORS);
    CHECK(lit.GetStandardScore() <= REGION_STANDARD_ERRORS);
    CHECK(penumbra.GetStandardScore() <= REGION_STANDARD_ERRORS);
}

/// Render each louvre's room with one Veach and Guibas package over independent revisions and compare its three
/// outputs with the exact image.
void CheckVeachGuibasAgainstExactOcclusion(const GraphGpuFixture& fixture, const PackageLocation& location)
{
    struct LouvreCase final
    {
        std::string_view Name;
        testing::LouvreDescription Description;
        bool ShouldHaveUmbra = false;
    };
    const StaticArray<LouvreCase, 2> cases{{
        {"slats near the emitter", testing::NEAR_EMITTER_LOUVRE, false},
        {"slats against the wall", testing::WALL_LOUVRE, true},
    }};
    constexpr usize RENDER_COUNT = 16;
    constexpr usize FRAME_COUNT = 64;
    for (const LouvreCase& louvreCase : cases)
    {
        INFO(louvreCase.Name);
        const PartiallyOccludedRoom room(louvreCase.Description);
        const Array<ExactPixel> exact = ComputeExactImage(room);
        StaticArray<OutputStatistics, VEACH_GUIBAS_OUTPUT_COUNT> statistics;
        PreparedGraph graph(fixture, location, room, 1);
        for (usize render = 0; render < RENDER_COUNT; ++render)
        {
            // Each revision restarts accumulation with its own samples.
            if (render > 0)
            {
                graph.Update(room, render + 1);
            }
            StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> pixels;
            RenderVeachGuibasOutputs(graph, fixture, FRAME_COUNT, pixels);
            for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
            {
                AddRender(pixels[output], exact, statistics[output]);
            }
        }
        constexpr StaticArray<std::string_view, VEACH_GUIBAS_OUTPUT_COUNT> OUTPUT_NAMES{
            {"MIS", "light sampling", "BSDF sampling"}};
        for (usize output = 0; output < VEACH_GUIBAS_OUTPUT_COUNT; ++output)
        {
            INFO("output " << OUTPUT_NAMES[output]);
            CheckOutputAgainstExactImage(statistics[output],
                                         exact,
                                         RENDER_COUNT,
                                         FRAME_COUNT,
                                         output == VEACH_GUIBAS_BSDF_SAMPLING,
                                         louvreCase.ShouldHaveUmbra);
        }
    }
}
} // namespace

TEST_CASE("Native shadow rays through a louvre match the exact partially occluded irradiance",
          "[render-graph][gpu][veach-guibas][template][shadow-occlusion]")
{
    GraphGpuFixture fixture;
    CheckVeachGuibasAgainstExactOcclusion(
        fixture,
        {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"});
}

TEST_CASE("Triangle-loop shadow rays through a louvre match the exact partially occluded irradiance",
          "[render-graph][gpu][veach-guibas][template][shadow-occlusion]")
{
    GraphGpuFixture fixture(false, false);
    CheckVeachGuibasAgainstExactOcclusion(fixture, VEACH_GUIBAS_TRIANGLE_LOOP);
}

namespace
{
namespace scene_source = ludus::content::scene_source;

// The engine's test scenes (tests/scenes) are Ludus scene source files that the Editor imports. These checks keep
// each file identical to the fixture its GPU test renders: polygons exactly in float64 where an oracle reads them,
// and every value the GPU sees after narrowing to float32.

/// Parse one of the engine's test scenes.
void ReadTestScene(std::string_view relative, scene_source::SceneSource& outScene)
{
    const std::string path = std::string(LUDUS_TEST_SCENES_DIR) + "/" + std::string(relative);
    std::ifstream stream(path, std::ios::binary);
    REQUIRE(stream.good() == true);
    const std::string text{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    scene_source::SceneSourceError error;
    const scene_source::SceneSourceStatus status = scene_source::ParseSceneSource(text, outScene, error);
    INFO(path << ": " << error.Message.View());
    REQUIRE(status == scene_source::SceneSourceStatus::Success);
}

/// A scene source value as the GPU fixtures store it.
math::Vector3 NarrowToFloat32(math::Vector3d value)
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

/// The object's polygon equals the oracle's polygon corner for corner, in float64.
void CheckPolygon(const scene_source::SourceObject& object, usize polygon, const testing::OcclusionPolygon& expected)
{
    usize first = 0;
    for (usize p = 0; p < polygon; ++p)
    {
        first += object.PolygonVertexCounts[p];
    }
    REQUIRE(object.PolygonVertexCounts[polygon] == expected.VertexCount);
    for (usize i = 0; i < expected.VertexCount; ++i)
    {
        CHECK(object.PositionsWorld[object.PolygonIndices[first + i]] == expected.VerticesWorld[i]);
    }
}

/// The file's vertical field of view is the fixture camera's, whose projection scales view y by its focal length.
void CheckVerticalFieldOfView(const scene_source::SourceCamera& camera, const renderer::ViewDescription& view)
{
    const float64 halfFov = camera.VerticalFovRadians / 2;
    const float64 focalLength = math::Cos(halfFov) / math::Sin(halfFov);
    // The fixture's focal length is a float32 constant.
    constexpr float64 FOCAL_LENGTH_TOLERANCE = 1e-6;
    CHECK(math::Abs(focalLength - static_cast<float64>(view.WorldToClip.Columns[1].Y)) < FOCAL_LENGTH_TOLERANCE);
}

/// The file's camera is the Cornell room's, which looks down -z with +y up.
void CheckCornellCamera(const scene_source::SourceCamera& camera, const renderer::ViewDescription& view)
{
    REQUIRE(camera.IsPresent == true);
    CHECK(NarrowToFloat32(camera.EyeWorld) == view.CameraPosition);
    CHECK(camera.TargetWorld.X == 0);
    CHECK(camera.TargetWorld.Y == 0);
    CHECK(camera.TargetWorld.Z < camera.EyeWorld.Z);
    CHECK(camera.UpWorld == math::Vector3d{0, 1, 0});
    CheckVerticalFieldOfView(camera, view);
}

/// The material's terms are the fixture material's after narrowing.
void CheckMaterial(const scene_source::SourceMaterial& material, const renderer::SceneShaderMaterial& expected)
{
    CHECK((material.Model == scene_source::SourceMaterialModel::Diffuse) ==
          (expected.Scattering.Model == ludus::content::scene_format::MaterialModel::Diffuse));
    CHECK(NarrowToFloat32(material.BaseColor) == expected.BaseColor);
    CHECK(static_cast<float32>(material.Metallic) == expected.Metallic);
    CHECK(static_cast<float32>(material.Roughness) == expected.Roughness);
    CHECK(NarrowToFloat32(material.EmittedRadiance) == expected.Emission);
    CHECK(material.IsEmissionTwoSided == expected.IsEmissionTwoSided);
}
} // namespace

TEST_CASE("The louvre test scene files match the partially occluded room",
          "[render-graph][scene-source][shadow-occlusion]")
{
    struct LouvreFile final
    {
        std::string_view File;
        testing::LouvreDescription Description{};
    };
    constexpr usize LOUVRE_FILE_COUNT = 2;
    const StaticArray<LouvreFile, LOUVRE_FILE_COUNT> files{{
        { .File = "light_occlusion/louvre-near-emitter.luscene.json", .Description = testing::NEAR_EMITTER_LOUVRE },
        { .File = "light_occlusion/louvre-at-wall.luscene.json", .Description = testing::WALL_LOUVRE },
    }};
    for (const LouvreFile& file : files)
    {
        INFO(file.File);
        const PartiallyOccludedRoom room(file.Description);
        scene_source::SceneSource scene;
        ReadTestScene(file.File, scene);
        CheckCornellCamera(scene.Camera, room.Cameras[0]);
        // The wall, the ceiling light and the slats, in the fixture's polygon order.
        constexpr usize LOUVRE_OBJECT_COUNT = 3;
        REQUIRE(scene.Objects.GetSize() == LOUVRE_OBJECT_COUNT);
        const scene_source::SourceObject& wall = scene.Objects[0];
        const scene_source::SourceObject& light = scene.Objects[1];
        const scene_source::SourceObject& slats = scene.Objects[2];
        REQUIRE(wall.PolygonVertexCounts.GetSize() == 1);
        CheckPolygon(wall, 0, MakeOccludedRoomWall());
        REQUIRE(light.PolygonVertexCounts.GetSize() == 1);
        CheckPolygon(light, 0, room.Light.Emitter);
        REQUIRE(slats.PolygonVertexCounts.GetSize() == room.Louvre.SlatCount);
        for (usize slat = 0; slat < room.Louvre.SlatCount; ++slat)
        {
            INFO("slat " << slat);
            CheckPolygon(slats, slat, room.Louvre.Slats[slat]);
        }
        CheckMaterial(scene.Materials[wall.Material], room.Materials[OCCLUDED_ROOM_WALL]);
        CheckMaterial(scene.Materials[light.Material], room.Materials[OCCLUDED_ROOM_EMITTER]);
        CheckMaterial(scene.Materials[slats.Material], room.Materials[OCCLUDED_ROOM_SLAT]);
    }
}

TEST_CASE("The occluded-penumbra test scene file matches its room", "[render-graph][scene-source][polygonal-light]")
{
    const OccludedPenumbraRoom room;
    scene_source::SceneSource scene;
    ReadTestScene("light_occlusion/occluded-penumbra.luscene.json", scene);
    CheckCornellCamera(scene.Camera, room.Cameras[0]);
    // One quad per object, in the fixture's quad order.
    REQUIRE(scene.Objects.GetSize() == PENUMBRA_QUAD_COUNT);
    for (usize quad = 0; quad < PENUMBRA_QUAD_COUNT; ++quad)
    {
        INFO("quad " << quad);
        const scene_source::SourceObject& object = scene.Objects[quad];
        REQUIRE(object.PolygonVertexCounts.GetSize() == 1);
        REQUIRE(object.PolygonVertexCounts[0] == MANY_EMITTER_QUAD_CORNERS);
        for (usize corner = 0; corner < MANY_EMITTER_QUAD_CORNERS; ++corner)
        {
            CHECK(NarrowToFloat32(object.PositionsWorld[object.PolygonIndices[corner]]) ==
                  PENUMBRA_CORNERS_WORLD[quad * MANY_EMITTER_QUAD_CORNERS + corner]);
        }
        CheckMaterial(scene.Materials[object.Material], room.Materials[PENUMBRA_QUAD_MATERIALS[quad]]);
    }
}

namespace
{
// The opt-in [.ris-projected-solid-angle-benchmark]: Shah et al.'s claim, lower error at equal time with many lights,
// on a procedural room with thousands of emissive triangles, against the Veach and Guibas template. Both packages
// trace with the compute BVH and replace their BSDF-only program by render_graph_query_count.luslh (CMakeLists.txt),
// so their MIS outputs are the templates' own, and their third output counts the MIS program's queries. Error is
// measured against a high-sample Veach and Guibas MIS image as MAPE (Shah et al., section 5) and RMSE of decoded linear
// radiance, beside the tone-mapped mean squared error the CTest comparison uses. The diffuse and specular variants
// follow the paper's Figure 3. Method and recorded results:
// docs/architecture/many-area-light-sampling-reference-review.md, "Equal-time benchmark".
constexpr usize EMITTER_FIELD_GRID = 40;
constexpr usize EMITTER_FIELD_TILE_COUNT = EMITTER_FIELD_GRID * EMITTER_FIELD_GRID;
constexpr usize EMITTER_FIELD_LEVEL_COUNT = 4;
constexpr usize EMITTER_FIELD_TINT_COUNT = 3;
constexpr usize EMITTER_FIELD_MATERIAL_COUNT =
    MANY_EMITTER_FIRST_LIGHT + EMITTER_FIELD_LEVEL_COUNT * EMITTER_FIELD_TINT_COUNT;

/// Reflectance of the room's white surfaces, after the diffuse and glossy scenes of Shah et al.'s Figure 3.
enum class SurfaceFinish : uint8
{
    Diffuse,  ///< Lambertian-like rough dielectric, roughness 1.
    Specular, ///< Glossy metal, roughness 0.2, which mirrors the emitter field.
};

/// The Cornell room with its ceiling light replaced by a 40 x 40 field of small one-sided emitters (3200 emissive
/// triangles), whose power spans a factor of 64 in four levels and three tints. The mesh borrows this object's arrays,
/// so it is neither copied nor moved.
struct EmitterFieldRoom final
{
    Array<math::Vector3> Positions;
    Array<uint32> Indices;
    Array<uint32> Slots;
    Array<uint32> Bindings;
    StaticArray<renderer::SceneShaderMaterial, EMITTER_FIELD_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;
    renderer::DirectLight Sun;
    explicit EmitterFieldRoom(SurfaceFinish finish, usize independentGrid = 0, bool hasSunAndSky = false)
    {
        const bool hasIndependentSources = independentGrid != 0;
        const usize grid = hasIndependentSources == true ? independentGrid : EMITTER_FIELD_GRID;
        const usize tileCount = grid * grid;
        const usize quadCount = MANY_EMITTER_ROOM_QUAD_COUNT + tileCount;
        REQUIRE(Positions.TryResize(quadCount * MANY_EMITTER_QUAD_CORNERS) == true);
        REQUIRE(Indices.TryResize(quadCount * MANY_EMITTER_QUAD_INDICES) == true);
        REQUIRE(Slots.TryResize(quadCount * 2) == true);
        REQUIRE(Bindings.TryResize(hasIndependentSources == true ? MANY_EMITTER_FIRST_LIGHT + tileCount
                                                                 : EMITTER_FIELD_MATERIAL_COUNT) == true);
        for (uint32 material = 0; material < EMITTER_FIELD_MATERIAL_COUNT && material < Bindings.GetSize(); ++material)
        {
            Bindings[material] = material;
        }
        for (usize quad = 0; quad < MANY_EMITTER_ROOM_QUAD_COUNT; ++quad)
        {
            for (usize corner = 0; corner < MANY_EMITTER_QUAD_CORNERS; ++corner)
            {
                Positions[quad * MANY_EMITTER_QUAD_CORNERS + corner] =
                    CORNELL_CORNERS_WORLD[MANY_EMITTER_ROOM_QUAD_FIRST_CORNERS[quad] + corner];
            }
            WriteQuad(quad, MANY_EMITTER_ROOM_QUAD_MATERIALS[quad], Indices.GetData(), Slots.GetData());
        }
        // Tiles face down like the Cornell light, with its corner order; centers 0.05 apart, sides 0.03 long.
        constexpr float32 TILE_HEIGHT_WORLD = .98F;
        const float32 tileSpacingWorld = 2.F / static_cast<float32>(grid);
        const float32 tileFirstCenterWorld = -1 + tileSpacingWorld / 2;
        constexpr float32 TILE_HALF_SIDE_WORLD = .015F;
        const float32 tileHalfSideWorld =
            TILE_HALF_SIDE_WORLD * (static_cast<float32>(EMITTER_FIELD_GRID) / static_cast<float32>(grid));
        // Each center is rounded to binary32 once. The scene files hold the centers an arm64 build computes, where the
        // compiler contracts first + spacing * index into one fused multiply-add; an x86-64 build without FMA rounds
        // the product and the sum separately and differs in the last bit for most tiles. In binary64 the product and
        // the sum are exact for these binary32 operands and small indices, so one narrowing gives the fused result on
        // every target.
        const auto computeTileCenterWorld = [tileFirstCenterWorld, tileSpacingWorld](usize index) {
            return static_cast<float32>(static_cast<float64>(tileFirstCenterWorld) +
                                        static_cast<float64>(tileSpacingWorld) * static_cast<float64>(index));
        };
        for (usize tile = 0; tile < tileCount; ++tile)
        {
            const float32 centerX = computeTileCenterWorld(tile % grid);
            const usize tileRow = tile / grid;
            const float32 centerZ = computeTileCenterWorld(tileRow);
            const usize quad = MANY_EMITTER_ROOM_QUAD_COUNT + tile;
            const usize first = quad * MANY_EMITTER_QUAD_CORNERS;
            Positions[first] = {centerX - tileHalfSideWorld, TILE_HEIGHT_WORLD, centerZ - tileHalfSideWorld};
            Positions[first + 1] = {centerX + tileHalfSideWorld, TILE_HEIGHT_WORLD, centerZ - tileHalfSideWorld};
            Positions[first + 2] = {centerX + tileHalfSideWorld, TILE_HEIGHT_WORLD, centerZ + tileHalfSideWorld};
            Positions[first + 3] = {centerX - tileHalfSideWorld, TILE_HEIGHT_WORLD, centerZ + tileHalfSideWorld};
            // Levels and tints cycle with different periods along and across rows, so neighbors differ in both.
            const usize level = (tile * 5 + tile / grid) % EMITTER_FIELD_LEVEL_COUNT;
            const usize tint = tile % EMITTER_FIELD_TINT_COUNT;
            const uint32 material =
                MANY_EMITTER_FIRST_LIGHT + static_cast<uint32>(level * EMITTER_FIELD_TINT_COUNT + tint);
            const uint32 slot =
                hasIndependentSources == true ? MANY_EMITTER_FIRST_LIGHT + static_cast<uint32>(tile) : material;
            Bindings[slot] = material;
            WriteQuad(quad, slot, Indices.GetData(), Slots.GetData());
        }
        constexpr StaticArray<float32, EMITTER_FIELD_LEVEL_COUNT> EMISSION_LEVELS{{.25F, 1, 4, 16}};
        constexpr StaticArray<math::Vector3, EMITTER_FIELD_TINT_COUNT> TINTS{{{1, 1, 1}, {1, .6F, .3F}, {.3F, .6F, 1}}};
        for (usize level = 0; level < EMITTER_FIELD_LEVEL_COUNT; ++level)
        {
            for (usize tint = 0; tint < EMITTER_FIELD_TINT_COUNT; ++tint)
            {
                renderer::SceneShaderMaterial& light =
                    Materials[MANY_EMITTER_FIRST_LIGHT + level * EMITTER_FIELD_TINT_COUNT + tint];
                light.BaseColor = {.8F, .8F, .8F};
                light.Emission = TINTS[tint] * EMISSION_LEVELS[level];
            }
        }
        Materials[MANY_EMITTER_WHITE].BaseColor = {.8F, .8F, .8F};
        if (finish == SurfaceFinish::Specular)
        {
            constexpr float32 GLOSSY_ROUGHNESS = .2F;
            Materials[MANY_EMITTER_WHITE].Metallic = 1;
            Materials[MANY_EMITTER_WHITE].Roughness = GLOSSY_ROUGHNESS;
        }
        Materials[MANY_EMITTER_RED].BaseColor = {.8F, .1F, .1F};
        Materials[MANY_EMITTER_GREEN].BaseColor = {.1F, .8F, .1F};
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        if (hasSunAndSky == true)
        {
            constexpr float32 SUN_ILLUMINANCE = .8F;
            constexpr math::Vector3 SKY_RADIANCE{.2F, .25F, .3F};
            Sun.SourceId = 1;
            Sun.Kind = renderer::LightKind::Directional;
            Sun.Direction = {0, 0, -1};
            Sun.Intensity = SUN_ILLUMINANCE;
            Inputs.Lights = {&Sun, 1};
            Inputs.Environment = SKY_RADIANCE;
        }
        // The Cornell room's camera.
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    EmitterFieldRoom(const EmitterFieldRoom&) = delete;
    EmitterFieldRoom& operator=(const EmitterFieldRoom&) = delete;
};

/// One ris-projected-solid-angle benchmark package and the Graph settings it was cooked with
/// (LUDUS_RIS_PROJECTED_SOLID_ANGLE_BENCHMARK_VARIANTS in CMakeLists.txt).
struct RisBenchmarkVariant final
{
    PackageLocation Location;
    uint32 Target = 0;             ///< RIS_TARGET: 0 exact clipped integrals, 1 approximate form factor.
    uint32 CandidateCount = 0;     ///< RIS_CANDIDATE_COUNT, M.
    uint32 NormalizationCount = 0; ///< RIS_NORMALIZATION_CANDIDATE_COUNT, K.
};
constexpr usize RIS_BENCHMARK_VARIANT_COUNT = LUDUS_RG3_RIS_BENCHMARK_VARIANT_COUNT;
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const StaticArray<RisBenchmarkVariant, RIS_BENCHMARK_VARIANT_COUNT> RIS_BENCHMARK_VARIANTS{
    {LUDUS_RG3_RIS_BENCHMARK_VARIANTS}};
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const PackageLocation VEACH_GUIBAS_BENCHMARK{LUDUS_RG3_VEACH_GUIBAS_MIS_BENCHMARK_DIRECTORY,
                                             "rg2_veach_guibas_mis_benchmark.lurgrt"};
/// The benchmark packages' third output, which counts the MIS program's queries.
constexpr usize BENCHMARK_QUERY_COUNT_OUTPUT = VEACH_GUIBAS_BSDF_SAMPLING;
/// render_graph_query_count.luslh's QUERY_COUNT_SCALE.
constexpr float64 BENCHMARK_QUERY_COUNT_SCALE = .25;
/// The Cornell camera's aspect ratio at nine times the CTest image area: the largest such extent whose RGBA8 readback,
/// with rows padded to 256 bytes, fits one default 256 KiB transfer slice (rhi::StorageLimits::TransferBytes).
constexpr ExportExtent BENCHMARK_EXTENT{WIDTH * 3, HEIGHT * 3};
constexpr usize BENCHMARK_WARMUP_FRAMES = 8;
constexpr usize BENCHMARK_TIMED_FRAMES = 64;
constexpr usize BENCHMARK_SAMPLE_BUDGET_COUNT = 3;
/// Samples per pixel of the RIS image at each budget; Veach and Guibas gets as many at equal samples, and the same
/// kernel time at equal time.
constexpr StaticArray<usize, BENCHMARK_SAMPLE_BUDGET_COUNT> BENCHMARK_SAMPLE_BUDGETS{{4, 16, 64}};
/// Accumulate's sample limit in both templates.
constexpr usize BENCHMARK_MAXIMUM_FRAMES = 4096;
constexpr usize BENCHMARK_REFERENCE_FRAMES = BENCHMARK_MAXIMUM_FRAMES;
/// Reseeds sampling, so the reference is independent of the measured images.
constexpr uint64 BENCHMARK_REFERENCE_REVISION = 2;
/// Linear radiance above which the 8-bit tone-mapped readback no longer resolves a reference channel: at 4 one byte
/// is about 2.5% of the value, and directly visible emitters (up to 16) saturate. Linear metrics skip such pixels,
/// which see emitters, whose primary-hit emission both templates evaluate identically.
constexpr float32 BENCHMARK_MAXIMUM_RESOLVED_RADIANCE = 4;
/// Guards MAPE's relative error against black reference channels.
constexpr float64 BENCHMARK_PERCENTAGE_GUARD = .01;
constexpr float64 BENCHMARK_NANOSECONDS_PER_MILLISECOND = 1'000'000;

/// Median kernel times and query counts per sample of one benchmark package.
struct EstimatorCost final
{
    float64 PrimaryMilliseconds = 0; ///< The primary-hit pass's kernel.
    float64 ShadeMilliseconds = 0;   ///< The MIS shade pass's kernel, without its Accumulate and ToneMap.
    float64 ShadowRaysPerPixel = 0;  ///< Mean visibility queries of the MIS program per pixel and sample.
    float64 BsdfRaysPerPixel = 0;    ///< Mean surface queries of the MIS program per pixel and sample.
};

/// Error of one image against the reference. Pixels that show the failure color in either image are left out of
/// every metric and counted instead.
struct ImageError final
{
    float64 MeanAbsolutePercentage = 0; ///< Mean |x - r| / (r + guard) over resolved RGB channels.
    float64 LinearRootMeanSquare = 0;   ///< RMSE of decoded linear radiance over resolved RGB channels.
    float64 DisplayMeanSquare = 0;      ///< Mean squared error of tone-mapped RGB in [0, 1] over every other pixel.
    usize FailurePixels = 0;            ///< Pixels left out because either image shows the failure color.
};

bool IsFailurePixelAt(const Array<uint8>& pixels, usize address)
{
    return pixels[address] == 255 && pixels[address + 1] == 0 && pixels[address + 2] == 255;
}

bool IsResolvedReferencePixel(const Array<uint8>& reference, usize address)
{
    for (usize channel = 0; channel < 3; ++channel)
    {
        if (DecodeToneMapped(reference[address + channel]) > BENCHMARK_MAXIMUM_RESOLVED_RADIANCE)
        {
            return false;
        }
    }
    return true;
}

usize CountResolvedReferencePixels(const Array<uint8>& reference)
{
    usize count = 0;
    for (usize address = 0; address + 3 < reference.GetSize(); address += 4)
    {
        count += IsResolvedReferencePixel(reference, address) == true ? 1 : 0;
    }
    return count;
}

ImageError ComputeImageError(const Array<uint8>& pixels, const Array<uint8>& reference)
{
    REQUIRE(pixels.GetSize() == reference.GetSize());
    constexpr float64 MAXIMUM_CHANNEL = 255;
    float64 percentageSum = 0;
    float64 squareSum = 0;
    float64 displaySquareSum = 0;
    usize channelCount = 0;
    usize displayChannelCount = 0;
    ImageError error;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        if (IsFailurePixelAt(pixels, address) == true || IsFailurePixelAt(reference, address) == true)
        {
            ++error.FailurePixels;
            continue;
        }
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 difference =
                (static_cast<float64>(pixels[address + channel]) - static_cast<float64>(reference[address + channel])) /
                MAXIMUM_CHANNEL;
            displaySquareSum += difference * difference;
            ++displayChannelCount;
        }
        if (IsResolvedReferencePixel(reference, address) == false)
        {
            continue;
        }
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 value = static_cast<float64>(DecodeToneMapped(pixels[address + channel]));
            const float64 expected = static_cast<float64>(DecodeToneMapped(reference[address + channel]));
            percentageSum += math::Abs(value - expected) / (expected + BENCHMARK_PERCENTAGE_GUARD);
            squareSum += (value - expected) * (value - expected);
            ++channelCount;
        }
    }
    REQUIRE(channelCount > 0);
    error.MeanAbsolutePercentage = percentageSum / static_cast<float64>(channelCount);
    error.LinearRootMeanSquare = math::Sqrt(squareSum / static_cast<float64>(channelCount));
    error.DisplayMeanSquare = displaySquareSum / static_cast<float64>(displayChannelCount);
    return error;
}

float64 ComputeMedian(Array<float64>& inoutValues)
{
    REQUIRE(inoutValues.GetSize() > 0);
    Sort(inoutValues.GetData(), inoutValues.GetSize(), [](float64 left, float64 right) noexcept {
        return left < right;
    });
    const usize middle = inoutValues.GetSize() / 2;
    return inoutValues.GetSize() % 2 == 1 ? inoutValues[middle] : (inoutValues[middle - 1] + inoutValues[middle]) / 2;
}

/// Render warmup and timed frames of one benchmark package, with per-pass GPU timing, and read its query counts. On
/// Metal the ray passes share one GPU scope, whose compute operations are the passes' kernels in pass order, with
/// each shade pass's Accumulate and ToneMap after its kernel.
EstimatorCost MeasureEstimatorCost(const GraphGpuFixture& fixture,
                                   const PackageLocation& location,
                                   const EmitterFieldRoom& room,
                                   std::string_view name)
{
    PreparedGraph graph(fixture, location, room, 1, BENCHMARK_EXTENT);
    constexpr usize PRIMARY_KERNEL = 0;
    constexpr usize SHADE_KERNEL = VEACH_GUIBAS_FIRST_SHADE_PASS + VEACH_GUIBAS_MIS;
    Array<float64> primary;
    Array<float64> shade;
    REQUIRE(primary.TryEnsureCapacity(BENCHMARK_TIMED_FRAMES) == true);
    REQUIRE(shade.TryEnsureCapacity(BENCHMARK_TIMED_FRAMES) == true);
    for (usize frame = 0; frame < BENCHMARK_WARMUP_FRAMES + BENCHMARK_TIMED_FRAMES; ++frame)
    {
        REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        RenderFrame(graph.Graph, fixture);
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
        REQUIRE(timings.State == rhi::GpuTimingState::Available);
        float64 primaryNanoseconds = -1;
        float64 shadeNanoseconds = -1;
        // The first timed frame's operations, as scope.operation, kind and milliseconds, show what is timed.
        std::string operations;
        usize kernel = 0;
        for (usize index = 0; index < timings.Count; ++index)
        {
            const rhi::GpuPassTiming& pass = timings.Passes[index];
            operations += ' ' + std::to_string(pass.Scope.Identity) + '.' + std::to_string(pass.ScopePassIndex) +
                          (pass.Kind == rhi::GpuPassKind::Compute ? " compute " : " other ") +
                          std::to_string(static_cast<float64>(pass.Timing.DurationNanoseconds) /
                                         BENCHMARK_NANOSECONDS_PER_MILLISECOND) +
                          ';';
            if (pass.Kind != rhi::GpuPassKind::Compute)
            {
                continue;
            }
            REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
            const float64 duration = static_cast<float64>(pass.Timing.DurationNanoseconds);
            primaryNanoseconds = kernel == PRIMARY_KERNEL ? duration : primaryNanoseconds;
            shadeNanoseconds = kernel == SHADE_KERNEL ? duration : shadeNanoseconds;
            ++kernel;
        }
        if (frame == BENCHMARK_WARMUP_FRAMES)
        {
            WARN(name << " GPU operations in one frame:" << operations);
        }
        INFO(name << " GPU operations:" << operations);
        REQUIRE(kernel == graph.Plan.Passes.GetSize());
        REQUIRE(primaryNanoseconds >= 0);
        REQUIRE(shadeNanoseconds >= 0);
        if (frame >= BENCHMARK_WARMUP_FRAMES)
        {
            REQUIRE(primary.TryAdd(primaryNanoseconds / BENCHMARK_NANOSECONDS_PER_MILLISECOND) == true);
            REQUIRE(shade.TryAdd(shadeNanoseconds / BENCHMARK_NANOSECONDS_PER_MILLISECOND) == true);
        }
    }
    const StaticArray<uint32, VEACH_GUIBAS_OUTPUT_COUNT> exports = graph.GetVeachGuibasExports();
    Array<uint8> counts;
    ReadExport(graph.Graph, fixture, exports[BENCHMARK_QUERY_COUNT_OUTPUT], graph.Extent, counts);
    REQUIRE(CountFailurePixels(counts) == 0);
    const math::Vector3 meanCounts = ComputeMeanRadiance(counts);
    EstimatorCost cost;
    cost.PrimaryMilliseconds = ComputeMedian(primary);
    cost.ShadeMilliseconds = ComputeMedian(shade);
    cost.ShadowRaysPerPixel = static_cast<float64>(meanCounts.X) / BENCHMARK_QUERY_COUNT_SCALE;
    cost.BsdfRaysPerPixel = static_cast<float64>(meanCounts.Y) / BENCHMARK_QUERY_COUNT_SCALE;
    return cost;
}

/// Veach and Guibas is read at each budget's equal samples and at each RIS variant's equal time.
constexpr usize BENCHMARK_MAXIMUM_CHECKPOINTS = BENCHMARK_SAMPLE_BUDGET_COUNT * (1 + RIS_BENCHMARK_VARIANT_COUNT);

/// Sample counts at which one package's MIS image is read, and the images read there.
struct MisCheckpoints final
{
    StaticArray<usize, BENCHMARK_MAXIMUM_CHECKPOINTS> FrameCounts{};
    usize Count = 0;
    StaticArray<Array<uint8>, BENCHMARK_MAXIMUM_CHECKPOINTS> Images;
};

/// Render one package's MIS output and read it after each checkpoint's number of samples.
void RenderMisCheckpoints(const GraphGpuFixture& fixture,
                          const PackageLocation& location,
                          const EmitterFieldRoom& room,
                          MisCheckpoints& inoutCheckpoints)
{
    PreparedGraph graph(fixture, location, room, 1, BENCHMARK_EXTENT);
    const uint32 output = graph.GetVeachGuibasExports()[VEACH_GUIBAS_MIS];
    usize lastFrame = 0;
    for (usize checkpoint = 0; checkpoint < inoutCheckpoints.Count; ++checkpoint)
    {
        REQUIRE(inoutCheckpoints.FrameCounts[checkpoint] >= 1);
        REQUIRE(inoutCheckpoints.FrameCounts[checkpoint] <= BENCHMARK_MAXIMUM_FRAMES);
        lastFrame = math::Max(lastFrame, inoutCheckpoints.FrameCounts[checkpoint]);
    }
    for (usize frame = 1; frame <= lastFrame; ++frame)
    {
        RenderFrame(graph.Graph, fixture);
        for (usize checkpoint = 0; checkpoint < inoutCheckpoints.Count; ++checkpoint)
        {
            if (inoutCheckpoints.FrameCounts[checkpoint] == frame)
            {
                ReadExport(graph.Graph, fixture, output, graph.Extent, inoutCheckpoints.Images[checkpoint]);
            }
        }
    }
}
} // namespace

TEST_CASE("Measure RIS projected-solid-angle and Veach and Guibas MIS error at equal samples and equal time",
          "[.ris-projected-solid-angle-benchmark]")
{
    SurfaceFinish finish = SurfaceFinish::Diffuse;
    std::string_view finishName = "diffuse";
    SECTION("diffuse surfaces") {}
    SECTION("specular surfaces")
    {
        finish = SurfaceFinish::Specular;
        finishName = "specular";
    }
    GraphGpuFixture fixture(true, false);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == rhi::RasterStatus::Ready);
    const EmitterFieldRoom room(finish);
    // Estimators 0 to RIS_BENCHMARK_VARIANT_COUNT - 1 are the RIS variants; the last is Veach and Guibas. Timing rounds
    // run every RIS variant, Veach and Guibas twice, then the RIS variants in reverse, so drift in machine load or
    // clocks affects all packages alike; each package's cost is the mean of its two rounds' medians. One graph at a
    // time: the device admits a bounded number of ray graph jobs.
    constexpr usize VEACH = RIS_BENCHMARK_VARIANT_COUNT;
    constexpr usize ESTIMATOR_COUNT = RIS_BENCHMARK_VARIANT_COUNT + 1;
    StaticArray<PackageLocation, ESTIMATOR_COUNT> locations{};
    StaticArray<std::string, ESTIMATOR_COUNT> names{};
    for (usize variant = 0; variant < RIS_BENCHMARK_VARIANT_COUNT; ++variant)
    {
        const RisBenchmarkVariant& settings = RIS_BENCHMARK_VARIANTS[variant];
        locations[variant] = settings.Location;
        names[variant] = std::string("ris-projected-solid-angle (") +
                         (settings.Target == 0 ? "exact target" : "form-factor target") +
                         ", M=" + std::to_string(settings.CandidateCount) +
                         ", K=" + std::to_string(settings.NormalizationCount) + ')';
    }
    locations[VEACH] = VEACH_GUIBAS_BENCHMARK;
    names[VEACH] = "veach-guibas-mis";
    StaticArray<EstimatorCost, ESTIMATOR_COUNT> costs{};
    constexpr usize ROUND_COUNT = 2 * ESTIMATOR_COUNT;
    StaticArray<usize, ROUND_COUNT> roundOrder{};
    for (usize variant = 0; variant < RIS_BENCHMARK_VARIANT_COUNT; ++variant)
    {
        roundOrder[variant] = variant;
        roundOrder[ROUND_COUNT - 1 - variant] = variant;
    }
    roundOrder[RIS_BENCHMARK_VARIANT_COUNT] = VEACH;
    roundOrder[RIS_BENCHMARK_VARIANT_COUNT + 1] = VEACH;
    for (const usize estimator : roundOrder)
    {
        const EstimatorCost measured = MeasureEstimatorCost(fixture, locations[estimator], room, names[estimator]);
        costs[estimator].PrimaryMilliseconds += measured.PrimaryMilliseconds / 2;
        costs[estimator].ShadeMilliseconds += measured.ShadeMilliseconds / 2;
        costs[estimator].ShadowRaysPerPixel = measured.ShadowRaysPerPixel;
        costs[estimator].BsdfRaysPerPixel = measured.BsdfRaysPerPixel;
    }
    StaticArray<float64, ESTIMATOR_COUNT> sampleMilliseconds{};
    for (usize estimator = 0; estimator < ESTIMATOR_COUNT; ++estimator)
    {
        sampleMilliseconds[estimator] = costs[estimator].PrimaryMilliseconds + costs[estimator].ShadeMilliseconds;
        REQUIRE(sampleMilliseconds[estimator] > 0);
        WARN(finishName << " room, " << EMITTER_FIELD_TILE_COUNT * 2 << " emissive triangles, "
                        << BENCHMARK_EXTENT.Width << 'x' << BENCHMARK_EXTENT.Height << ", " << adapter.Name << ": "
                        << names[estimator] << " primary kernel " << costs[estimator].PrimaryMilliseconds
                        << " ms, MIS shade kernel " << costs[estimator].ShadeMilliseconds
                        << " ms per sample; shadow rays per pixel " << costs[estimator].ShadowRaysPerPixel
                        << ", BSDF rays per pixel " << costs[estimator].BsdfRaysPerPixel);
    }
    // Only the MIS output is read. Failure pixels would be left out of every metric; none are expected since ComputeBvh
    // barycentrics stay within the bound GetSurfaceHit checks.
    Array<uint8> reference;
    {
        PreparedGraph referenceGraph(fixture,
                                     VEACH_GUIBAS_BENCHMARK,
                                     room,
                                     BENCHMARK_REFERENCE_REVISION,
                                     BENCHMARK_EXTENT);
        const uint32 output = referenceGraph.GetVeachGuibasExports()[VEACH_GUIBAS_MIS];
        for (usize frame = 0; frame < BENCHMARK_REFERENCE_FRAMES; ++frame)
        {
            RenderFrame(referenceGraph.Graph, fixture);
        }
        ReadExport(referenceGraph.Graph, fixture, output, referenceGraph.Extent, reference);
    }
    const usize pixelCount = static_cast<usize>(BENCHMARK_EXTENT.Width) * BENCHMARK_EXTENT.Height;
    const usize resolvedPixels = CountResolvedReferencePixels(reference);
    WARN(finishName << " room reference: veach-guibas-mis MIS at " << BENCHMARK_REFERENCE_FRAMES
                    << " samples per pixel, independent seed; " << CountFailurePixels(reference)
                    << " failure pixels; linear metrics cover " << resolvedPixels << " of " << pixelCount << " pixels");
    CHECK(CountFailurePixels(reference) == 0);
    // Veach and Guibas at each budget's samples, then at each RIS variant's primary and MIS kernel time.
    MisCheckpoints veach;
    for (usize budget = 0; budget < BENCHMARK_SAMPLE_BUDGET_COUNT; ++budget)
    {
        const usize samples = BENCHMARK_SAMPLE_BUDGETS[budget];
        veach.FrameCounts[budget] = samples;
        for (usize variant = 0; variant < RIS_BENCHMARK_VARIANT_COUNT; ++variant)
        {
            const float64 equalTimeSamples =
                static_cast<float64>(samples) * sampleMilliseconds[variant] / sampleMilliseconds[VEACH];
            veach.FrameCounts[BENCHMARK_SAMPLE_BUDGET_COUNT * (1 + variant) + budget] =
                math::Min(math::Max(static_cast<usize>(math::Floor(equalTimeSamples + 0.5)), usize{1}),
                          BENCHMARK_MAXIMUM_FRAMES);
        }
    }
    veach.Count = BENCHMARK_SAMPLE_BUDGET_COUNT * (1 + RIS_BENCHMARK_VARIANT_COUNT);
    RenderMisCheckpoints(fixture, VEACH_GUIBAS_BENCHMARK, room, veach);
    for (usize budget = 0; budget < BENCHMARK_SAMPLE_BUDGET_COUNT; ++budget)
    {
        const ImageError equalSamples = ComputeImageError(veach.Images[budget], reference);
        WARN(finishName << " room, veach-guibas-mis at " << veach.FrameCounts[budget] << " samples: MAPE "
                        << equalSamples.MeanAbsolutePercentage << ", linear RMSE " << equalSamples.LinearRootMeanSquare
                        << ", tone-mapped MSE " << equalSamples.DisplayMeanSquare
                        << "; failure pixels left out: " << equalSamples.FailurePixels);
        CHECK(equalSamples.FailurePixels == 0);
    }
    for (usize variant = 0; variant < RIS_BENCHMARK_VARIANT_COUNT; ++variant)
    {
        MisCheckpoints ris;
        for (usize budget = 0; budget < BENCHMARK_SAMPLE_BUDGET_COUNT; ++budget)
        {
            ris.FrameCounts[budget] = BENCHMARK_SAMPLE_BUDGETS[budget];
        }
        ris.Count = BENCHMARK_SAMPLE_BUDGET_COUNT;
        RenderMisCheckpoints(fixture, locations[variant], room, ris);
        for (usize budget = 0; budget < BENCHMARK_SAMPLE_BUDGET_COUNT; ++budget)
        {
            const ImageError risError = ComputeImageError(ris.Images[budget], reference);
            const usize equalTimeCheckpoint = BENCHMARK_SAMPLE_BUDGET_COUNT * (1 + variant) + budget;
            const ImageError equalTime = ComputeImageError(veach.Images[equalTimeCheckpoint], reference);
            WARN(finishName << " room, " << names[variant] << " at " << ris.FrameCounts[budget] << " samples ("
                            << static_cast<float64>(ris.FrameCounts[budget]) * sampleMilliseconds[variant]
                            << " ms of kernel time): MAPE " << risError.MeanAbsolutePercentage << ", linear RMSE "
                            << risError.LinearRootMeanSquare << ", tone-mapped MSE " << risError.DisplayMeanSquare
                            << "; veach-guibas-mis at equal time (" << veach.FrameCounts[equalTimeCheckpoint]
                            << " samples): MAPE " << equalTime.MeanAbsolutePercentage << ", linear RMSE "
                            << equalTime.LinearRootMeanSquare << ", tone-mapped MSE " << equalTime.DisplayMeanSquare
                            << "; failure pixels left out: " << risError.FailurePixels << ", "
                            << equalTime.FailurePixels);
            CHECK(risError.FailurePixels == 0);
            CHECK(equalTime.FailurePixels == 0);
        }
    }
}

TEST_CASE("Measure Veach and Guibas mesh power selection error at equal GPU time", "[.mesh-power-benchmark]")
{
    constexpr usize MANY_LIGHT_GRID = 24;
    constexpr usize MIXED_LIGHT_GRID = 5;
    bool hasSunAndSky = false;
    SECTION("many independent mesh lights") {}
    SECTION("mesh lights, sun and sky")
    {
        hasSunAndSky = true;
    }
    const usize grid = hasSunAndSky == true ? MIXED_LIGHT_GRID : MANY_LIGHT_GRID;
    const EmitterFieldRoom room(SurfaceFinish::Diffuse, grid, hasSunAndSky);
    GraphGpuFixture fixture(true, false);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == rhi::RasterStatus::Ready);
    constexpr PackageLocation weighted{LUDUS_RG3_VEACH_GUIBAS_MESH_POWER_DIRECTORY,
                                       "rg2_veach_guibas_mis_mesh_power.lurgrt"};
    const EstimatorCost uniformFirst = MeasureEstimatorCost(fixture, VEACH_GUIBAS_BENCHMARK, room, "uniform");
    const EstimatorCost powerFirst = MeasureEstimatorCost(fixture, weighted, room, "mesh power");
    const EstimatorCost powerSecond = MeasureEstimatorCost(fixture, weighted, room, "mesh power");
    const EstimatorCost uniformSecond = MeasureEstimatorCost(fixture, VEACH_GUIBAS_BENCHMARK, room, "uniform");
    const float64 uniformMilliseconds = (uniformFirst.PrimaryMilliseconds + uniformFirst.ShadeMilliseconds +
                                         uniformSecond.PrimaryMilliseconds + uniformSecond.ShadeMilliseconds) /
                                        2;
    const float64 powerMilliseconds = (powerFirst.PrimaryMilliseconds + powerFirst.ShadeMilliseconds +
                                       powerSecond.PrimaryMilliseconds + powerSecond.ShadeMilliseconds) /
                                      2;
    REQUIRE(uniformMilliseconds > 0);
    REQUIRE(powerMilliseconds > 0);
    WARN(adapter.Name << ", " << grid * grid << " independent mesh lights, sun and sky " << hasSunAndSky << ", "
                      << BENCHMARK_EXTENT.Width << 'x' << BENCHMARK_EXTENT.Height << ": uniform " << uniformMilliseconds
                      << " ms/sample, mesh power " << powerMilliseconds << " ms/sample");

    Array<uint8> reference;
    {
        PreparedGraph referenceGraph(fixture,
                                     VEACH_GUIBAS_BENCHMARK,
                                     room,
                                     BENCHMARK_REFERENCE_REVISION,
                                     BENCHMARK_EXTENT);
        const uint32 output = referenceGraph.GetVeachGuibasExports()[VEACH_GUIBAS_MIS];
        for (usize frame = 0; frame < BENCHMARK_REFERENCE_FRAMES; ++frame)
        {
            RenderFrame(referenceGraph.Graph, fixture);
        }
        ReadExport(referenceGraph.Graph, fixture, output, referenceGraph.Extent, reference);
    }
    REQUIRE(CountFailurePixels(reference) == 0);
    WARN("Uniform reference at " << BENCHMARK_REFERENCE_FRAMES << " independent samples; "
                                 << CountResolvedReferencePixels(reference) << " resolved pixels");

    MisCheckpoints uniform;
    MisCheckpoints power;
    uniform.Count = BENCHMARK_SAMPLE_BUDGET_COUNT * 2;
    power.Count = BENCHMARK_SAMPLE_BUDGET_COUNT;
    for (usize budget = 0; budget < power.Count; ++budget)
    {
        const usize samples = BENCHMARK_SAMPLE_BUDGETS[budget];
        power.FrameCounts[budget] = samples;
        uniform.FrameCounts[budget] = samples;
        const float64 equalTimeSamples = static_cast<float64>(samples) * powerMilliseconds / uniformMilliseconds;
        uniform.FrameCounts[BENCHMARK_SAMPLE_BUDGET_COUNT + budget] =
            math::Max(static_cast<usize>(math::Floor(equalTimeSamples + .5)), usize{1});
    }
    RenderMisCheckpoints(fixture, VEACH_GUIBAS_BENCHMARK, room, uniform);
    RenderMisCheckpoints(fixture, weighted, room, power);
    for (usize budget = 0; budget < power.Count; ++budget)
    {
        const usize matched = BENCHMARK_SAMPLE_BUDGET_COUNT + budget;
        const ImageError powerError = ComputeImageError(power.Images[budget], reference);
        const ImageError uniformError = ComputeImageError(uniform.Images[budget], reference);
        const ImageError matchedError = ComputeImageError(uniform.Images[matched], reference);
        WARN("Mesh power at " << power.FrameCounts[budget] << " spp: linear RMSE " << powerError.LinearRootMeanSquare
                              << ", MAPE " << powerError.MeanAbsolutePercentage << "; uniform at equal samples: RMSE "
                              << uniformError.LinearRootMeanSquare << ", MAPE " << uniformError.MeanAbsolutePercentage
                              << "; uniform at equal time (" << uniform.FrameCounts[matched] << " spp): RMSE "
                              << matchedError.LinearRootMeanSquare << ", MAPE " << matchedError.MeanAbsolutePercentage);
        CHECK(powerError.FailurePixels == 0);
        CHECK(uniformError.FailurePixels == 0);
        CHECK(matchedError.FailurePixels == 0);
    }
}

namespace
{
// Line visibility query tests (point-line spec PL1). Thanks to Niels Billen and Philip Dutre, "Line
// Sampling for Direct Illumination", Computer Graphics Forum 35(4) (EGSR 2016), pp. 93-102,
// https://doi.org/10/f84z2h : FindVisibleLineIntervals clips each occluder against their shadow
// triangle, so the visible parts of a segment have closed forms for these planar occluders.
//
// The line_visibility kernel's receiver is the World origin and its segment runs from (-1, 2, 0) to
// (1, 2, 0). An occluder crossing the shadow plane z = 0 at height y over [xa, xb] hides segment
// parameters [(xa / y + 1) / 2, (xb / y + 1) / 2]. Each kernel row is one query form; columns hold
// the status, count and HasMaskedOccluders bytes, the visible length and then each interval, as exact
// 24-bit fixed point (no Accumulate or ToneMap).
constexpr usize LINE_ROW_PLAIN = 0;
constexpr usize LINE_ROW_RECEIVER_EXCLUDED = 1;
constexpr usize LINE_ROW_SEGMENT_EXCLUDED = 2;
constexpr usize LINE_FIRST_FAILING_ROW = 3;
constexpr usize LINE_LAST_FAILING_ROW = 5;
constexpr usize LINE_FIRST_INTERVAL_COLUMN = 2;
constexpr usize LINE_INTERVAL_CAPACITY = renderer::SCENE_LINE_INTERVAL_CAPACITY;
constexpr float64 LINE_SEGMENT_LENGTH_WORLD = 2;
constexpr float64 LINE_FIXED_POINT_SCALE = 16777215;
constexpr uint8 LINE_QUERY_MISS = 0;
constexpr uint8 LINE_QUERY_SURFACE = 1;
/// Parameter tolerance against the analytic intervals: float32 rounding of the occluder vertices and
/// of the clip, plus 6e-8 of 24-bit readout quantization, stays below it; equal to the merge tolerance.
constexpr float64 LINE_PARAMETER_TOLERANCE = static_cast<float64>(renderer::SCENE_LINE_INTERVAL_MERGE_TOLERANCE);
constexpr usize LINE_MAXIMUM_TRIANGLES = 96;

/// Triangle soup for the line visibility kernel, with one neutral material and a camera the kernel
/// ignores. The mesh borrows this object's arrays, so it is neither copied nor moved.
struct LineScene final
{
    Array<math::Vector3> Positions;
    Array<uint32> Indices;
    StaticArray<uint32, 1> Bindings{{0}};
    StaticArray<renderer::SceneShaderMaterial, 1> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;
    LineScene()
    {
        REQUIRE(Positions.TryEnsureCapacity(LINE_MAXIMUM_TRIANGLES * 3) == true);
        REQUIRE(Indices.TryEnsureCapacity(LINE_MAXIMUM_TRIANGLES * 3) == true);
        // Occluders behind the receiver (y = -1) and beyond the segment (y = 3) are in every scene.
        AddTriangle({-1, -1, -1}, {1, -1, -1}, {0, -1, 1});
        AddTriangle({-1, 3, -1}, {1, 3, -1}, {0, 3, 1});
    }
    LineScene(const LineScene&) = delete;
    LineScene& operator=(const LineScene&) = delete;
    void AddTriangle(math::Vector3 position0World, math::Vector3 position1World, math::Vector3 position2World)
    {
        const uint32 first = static_cast<uint32>(Positions.GetSize());
        REQUIRE(Positions.TryAdd(position0World) == true);
        REQUIRE(Positions.TryAdd(position1World) == true);
        REQUIRE(Positions.TryAdd(position2World) == true);
        for (uint32 corner = 0; corner < 3; ++corner)
        {
            REQUIRE(Indices.TryAdd(first + corner) == true);
        }
    }
    /// An occluder at height y whose cross-section with z = 0 is [xa, xb]; its third vertex lies in
    /// the shadow plane, so it also covers a vertex that contributes itself to the clip.
    void AddOccluder(float32 heightWorld, float32 minimumWorld, float32 maximumWorld)
    {
        AddTriangle({minimumWorld, heightWorld, -1}, {minimumWorld, heightWorld, 1}, {maximumWorld, heightWorld, 0});
    }
    void Finish()
    {
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        constexpr float32 FOCAL_LENGTH = 2.2F;
        constexpr float32 NEAR_WORLD = .5F;
        constexpr float32 FAR_WORLD = 10;
        constexpr float32 EYE_Z_WORLD = 3.4F;
        constexpr float32 DEPTH_SCALE = FAR_WORLD / (NEAR_WORLD - FAR_WORLD);
        const float32 aspect = static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT);
        math::Matrix4& worldToClip = Cameras[0].WorldToClip;
        worldToClip.Columns[0] = {FOCAL_LENGTH / aspect, 0, 0, 0};
        worldToClip.Columns[1] = {0, FOCAL_LENGTH, 0, 0};
        worldToClip.Columns[2] = {0, 0, DEPTH_SCALE, -1};
        worldToClip.Columns[3] = {0, 0, DEPTH_SCALE * (NEAR_WORLD - EYE_Z_WORLD), EYE_Z_WORLD};
        Cameras[0].CameraPosition = {0, 0, EYE_Z_WORLD};
    }
};

/// Expected result of one kernel row: status and visible intervals as segment parameters.
struct LineExpectation final
{
    uint8 Status = LINE_QUERY_MISS;
    usize IntervalCount = 1;
    StaticArray<float64, LINE_INTERVAL_CAPACITY * 2> Bounds{{0, 1}};
};

/// K equal slats at y = 1 across the segment, each hiding the middle half of its 1 / K share.
void AddSlats(LineScene& inoutScene, usize slatCount, LineExpectation& outExpected)
{
    outExpected = {};
    outExpected.Status = LINE_QUERY_SURFACE;
    outExpected.IntervalCount = slatCount + 1;
    const float64 pitch = 1.0 / static_cast<float64>(slatCount);
    for (usize slat = 0; slat < slatCount; ++slat)
    {
        const float64 start = (static_cast<float64>(slat) + .25) * pitch;
        const float64 end = (static_cast<float64>(slat) + .75) * pitch;
        // On y = 1, segment parameter t covers x = t - 0.5.
        inoutScene.AddOccluder(1, static_cast<float32>(start - .5), static_cast<float32>(end - .5));
        if (slat + 1 < LINE_INTERVAL_CAPACITY)
        {
            outExpected.Bounds[slat * 2 + 1] = start;
            outExpected.Bounds[slat * 2 + 2] = end;
        }
    }
    if (slatCount < LINE_INTERVAL_CAPACITY)
    {
        outExpected.Bounds[slatCount * 2 + 1] = 1;
    }
}

float64 DecodeLineFixed(const Array<uint8>& pixels, usize column, usize row)
{
    const usize address = GetPixel(column, row);
    const uint32 bits = (static_cast<uint32>(pixels[address]) << 16) | (static_cast<uint32>(pixels[address + 1]) << 8) |
                        static_cast<uint32>(pixels[address + 2]);
    return static_cast<float64>(bits) / LINE_FIXED_POINT_SCALE;
}

bool IsFailurePixel(const Array<uint8>& pixels, usize column, usize row)
{
    const usize address = GetPixel(column, row);
    return pixels[address] == 255 && pixels[address + 1] == 0 && pixels[address + 2] == 255;
}

/// Compare one kernel row with its analytic intervals; returns the largest parameter error.
float64 CheckLineRow(const Array<uint8>& pixels, usize row, const LineExpectation& expected)
{
    INFO("row " << row);
    REQUIRE(IsFailurePixel(pixels, 0, row) == false);
    const usize header = GetPixel(0, row);
    CHECK(pixels[header] == expected.Status);
    CHECK(pixels[header + 1] == expected.IntervalCount);
    // Render-graph scenes are opaque, so no masked occluder is ever reported.
    CHECK(pixels[header + 2] == 0);
    float64 largestError = 0;
    float64 visibleParameter = 0;
    for (usize interval = 0; interval < expected.IntervalCount; ++interval)
    {
        for (usize bound = 0; bound < 2; ++bound)
        {
            const float64 measured = DecodeLineFixed(pixels, LINE_FIRST_INTERVAL_COLUMN + interval * 2 + bound, row);
            const float64 error = math::Abs(measured - expected.Bounds[interval * 2 + bound]);
            INFO("interval " << interval << " bound " << bound << ": measured " << measured << ", expected "
                             << expected.Bounds[interval * 2 + bound]);
            CHECK(error <= LINE_PARAMETER_TOLERANCE);
            largestError = math::Max(largestError, error);
        }
        visibleParameter += expected.Bounds[interval * 2 + 1] - expected.Bounds[interval * 2];
    }
    // Later interval slots are zero.
    for (usize column = LINE_FIRST_INTERVAL_COLUMN + expected.IntervalCount * 2;
         column < LINE_FIRST_INTERVAL_COLUMN + LINE_INTERVAL_CAPACITY * 2;
         ++column)
    {
        CHECK(DecodeLineFixed(pixels, column, row) == 0);
    }
    const float64 visibleLengthWorld = DecodeLineFixed(pixels, 1, row) * LINE_SEGMENT_LENGTH_WORLD;
    CHECK(math::Abs(visibleLengthWorld - visibleParameter * LINE_SEGMENT_LENGTH_WORLD) <=
          LINE_PARAMETER_TOLERANCE * LINE_SEGMENT_LENGTH_WORLD * static_cast<float64>(expected.IntervalCount * 2));
    return largestError;
}

/// The line_visibility package, initialized once and updated per scene.
struct LineVisibilityGraph final
{
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    renderer::RenderGraphPlan Plan;
    renderer::RenderGraphPrograms Programs;
    renderer::RenderGraph Graph;
    uint32 Output = 0;

    LineVisibilityGraph(const GraphGpuFixture& fixture, const PackageLocation& location)
        : Package(LoadPackage(location)), Plan(Package->GetPlan()),
          Programs(Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()))
    {
        for (uint32 resource = 0; resource < Plan.Resources.GetSize(); ++resource)
        {
            Output = Plan.Resources[resource].IsExported == 1 ? resource : Output;
        }
        wait(Graph.Initialize(fixture.Device, Plan, Programs, nullptr, WIDTH, HEIGHT));
    }
    LineVisibilityGraph(const LineVisibilityGraph&) = delete;
    LineVisibilityGraph& operator=(const LineVisibilityGraph&) = delete;

    void Render(const GraphGpuFixture& fixture, const LineScene& scene, uint64 revision, Array<uint8>& outPixels)
    {
        renderer::RenderGraphReport report;
        wait(Graph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                          {scene.Items.GetData(), scene.Items.GetSize()},
                          {scene.Cameras.GetData(), scene.Cameras.GetSize()},
                          revision,
                          renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                          report,
                          &scene.Inputs,
                          revision));
        RenderExport(Graph, fixture, Output, {}, outPixels);
    }

private:
    void wait(rhi::RasterStatus initial)
    {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < VEACH_GUIBAS_TIMEOUT)
        {
            status = Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
};

/// The analytic line visibility cases, each one World and the plain row's expected intervals.
enum class LineCase : uint8
{
    Unoccluded,
    OneOccluder,
    OverlappingOccluders,
    AbuttingQuad,
    CoplanarOccluder,
    FullyOccluded,
    FullCapacity,
    Overflow,
};
constexpr usize LINE_CASE_COUNT = 8;

/// Build one case. Returns false for the overflowing case, whose plain row must fail.
bool BuildLineCase(LineCase lineCase, LineScene& inoutScene, LineExpectation& outExpected)
{
    outExpected = {};
    bool isSuccessful = true;
    switch (lineCase)
    {
        case LineCase::Unoccluded:
            break;
        case LineCase::OneOccluder:
            inoutScene.AddOccluder(1, -.25F, .25F);
            outExpected.Status = LINE_QUERY_SURFACE;
            outExpected.IntervalCount = 2;
            outExpected.Bounds = {{0, .25, .75, 1}};
            break;
        case LineCase::OverlappingOccluders:
            // [.25, .75] and [.6, .9] merge; [.05, .15] stays disjoint.
            inoutScene.AddOccluder(1, -.25F, .25F);
            inoutScene.AddOccluder(1.5F, .15F, .6F);
            inoutScene.AddOccluder(1, -.45F, -.35F);
            outExpected.Status = LINE_QUERY_SURFACE;
            outExpected.IntervalCount = 3;
            outExpected.Bounds = {{0, .05, .15, .25, .9, 1}};
            break;
        case LineCase::AbuttingQuad:
            // Two triangles sharing a diagonal that crosses the shadow plane at a non-dyadic point: a
            // crack along it would split the occluded interval in two.
            inoutScene.AddTriangle({-.25F, 1, -.7F}, {.25F, 1, -.7F}, {.25F, 1, 1.3F});
            inoutScene.AddTriangle({-.25F, 1, -.7F}, {.25F, 1, 1.3F}, {-.25F, 1, 1.3F});
            outExpected.Status = LINE_QUERY_SURFACE;
            outExpected.IntervalCount = 2;
            outExpected.Bounds = {{0, .25, .75, 1}};
            break;
        case LineCase::CoplanarOccluder:
            inoutScene.AddTriangle({-.5F, 1, 0}, {.5F, 1, 0}, {0, 1.5F, 0});
            break;
        case LineCase::FullyOccluded:
            inoutScene.AddOccluder(1, -1, 2);
            outExpected.Status = LINE_QUERY_SURFACE;
            outExpected.IntervalCount = 0;
            break;
        case LineCase::FullCapacity:
            // CAPACITY - 1 occluded intervals leave exactly CAPACITY visible ones.
            AddSlats(inoutScene, LINE_INTERVAL_CAPACITY - 1, outExpected);
            break;
        case LineCase::Overflow:
            AddSlats(inoutScene, LINE_INTERVAL_CAPACITY, outExpected);
            isSuccessful = false;
            break;
    }
    inoutScene.Finish();
    return isSuccessful;
}

/// Render every case with one package and check each row; outImages keeps each case's pixels.
void CheckLineCases(const GraphGpuFixture& fixture,
                    const PackageLocation& location,
                    StaticArray<Array<uint8>, LINE_CASE_COUNT>& outImages)
{
    LineVisibilityGraph graph(fixture, location);
    float64 largestError = 0;
    for (usize index = 0; index < LINE_CASE_COUNT; ++index)
    {
        const LineCase lineCase = static_cast<LineCase>(index);
        INFO("case " << index);
        LineScene scene;
        LineExpectation expected;
        const bool isSuccessful = BuildLineCase(lineCase, scene, expected);
        graph.Render(fixture, scene, index + 1, outImages[index]);
        const Array<uint8>& pixels = outImages[index];
        if (isSuccessful == true)
        {
            largestError = math::Max(largestError, CheckLineRow(pixels, LINE_ROW_PLAIN, expected));
        }
        else
        {
            // Capacity overflow latches failure and shows the error color.
            CHECK(IsFailurePixel(pixels, 0, LINE_ROW_PLAIN) == true);
        }
        if (lineCase == LineCase::OneOccluder)
        {
            // Naming the occluder as the receiver's or the segment's carrying triangle excludes it.
            const LineExpectation unoccluded{};
            largestError = math::Max(largestError, CheckLineRow(pixels, LINE_ROW_RECEIVER_EXCLUDED, unoccluded));
            largestError = math::Max(largestError, CheckLineRow(pixels, LINE_ROW_SEGMENT_EXCLUDED, unoccluded));
        }
        // A zero-length segment, a second query beyond the budget of one and a receiver in the
        // segment's line fail in every World.
        for (usize row = LINE_FIRST_FAILING_ROW; row <= LINE_LAST_FAILING_ROW; ++row)
        {
            INFO("failing row " << row);
            CHECK(IsFailurePixel(pixels, 0, row) == true);
            CHECK(IsFailurePixel(pixels, WIDTH - 1, row) == true);
        }
    }
    INFO("largest interval error " << largestError);
    CHECK(largestError <= LINE_PARAMETER_TOLERANCE);
}
} // namespace

TEST_CASE("Line visibility queries match analytic intervals through a triangle-loop scene compute pass",
          "[render-graph][gpu][line-visibility]")
{
    GraphGpuFixture fixture(false, false);
    const PackageLocation location{LUDUS_RG3_LINE_VISIBILITY_LOOP_DIRECTORY, "rg2_line_visibility_loop.lurgrt"};
    {
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        // A triangle-loop pass that calls the line query stays a compute ray-tracing package (PL06).
        CHECK(renderer::RequiresHardwareRayTracing(package->GetPlan()) == false);
        CHECK(renderer::UsesRayTracing(package->GetPlan()) == true);
        CheckSameStage(package->GetPrograms({}, {}).RayCompute,
                       packages::rg2_line_visibility_loop::MakePrograms({}, {}).RayCompute);
    }
    StaticArray<Array<uint8>, LINE_CASE_COUNT> images;
    CheckLineCases(fixture, location, images);
}

TEST_CASE("Line visibility in a NativeQuery pass uses the same software traversal as the triangle loop",
          "[render-graph][gpu][line-visibility]")
{
    // Native traversal serves rays only; the line query scans the packed triangles in every pass, so
    // both strategies give byte-identical results (PL06).
    GraphGpuFixture fixture;
    const PackageLocation native{LUDUS_RG3_LINE_VISIBILITY_NATIVE_DIRECTORY, "rg2_line_visibility_native.lurgrt"};
    REQUIRE(renderer::RequiresHardwareRayTracing(LoadPackage(native)->GetPlan()) == true);
    StaticArray<Array<uint8>, LINE_CASE_COUNT> nativeImages;
    CheckLineCases(fixture, native, nativeImages);
    StaticArray<Array<uint8>, LINE_CASE_COUNT> loopImages;
    CheckLineCases(fixture, {LUDUS_RG3_LINE_VISIBILITY_LOOP_DIRECTORY, "rg2_line_visibility_loop.lurgrt"}, loopImages);
    for (usize index = 0; index < LINE_CASE_COUNT; ++index)
    {
        INFO("case " << index);
        CHECK(CountDifferingPixels(nativeImages[index], loopImages[index], 0) == 0);
    }
}

TEST_CASE("Line visibility through the packed BVH equals the linear scan in triangle-loop and native passes",
          "[render-graph][gpu][line-visibility][line-bvh]")
{
    // The default packages walk the packed BVH; the line-scan packages are the same fixture cooked with
    // scene_interface.line_traversal "TriangleLoop" (point-line PL3, design D5). Each set first passes
    // the analytic checks, then every readout byte must agree. The 31- and 32-slat cases pack 62 and
    // 64 occluder triangles into a multi-level tree, and the overflow case must fail under both.
    GraphGpuFixture fixture;
    const StaticArray<PackageLocation, 2> walks{{
        {LUDUS_RG3_LINE_VISIBILITY_LOOP_DIRECTORY, "rg2_line_visibility_loop.lurgrt"},
        {LUDUS_RG3_LINE_VISIBILITY_NATIVE_DIRECTORY, "rg2_line_visibility_native.lurgrt"},
    }};
    const StaticArray<PackageLocation, 2> scans{{
        {LUDUS_RG3_LINE_VISIBILITY_LOOP_LINE_SCAN_DIRECTORY, "rg2_line_visibility_loop_line_scan.lurgrt"},
        {LUDUS_RG3_LINE_VISIBILITY_NATIVE_LINE_SCAN_DIRECTORY, "rg2_line_visibility_native_line_scan.lurgrt"},
    }};
    for (usize strategy = 0; strategy < walks.GetSize(); ++strategy)
    {
        INFO("ray strategy " << (strategy == 0 ? "TriangleLoop" : "NativeQuery"));
        // The line traversal never changes whether a package needs hardware ray tracing (PL06).
        CHECK(renderer::RequiresHardwareRayTracing(LoadPackage(walks[strategy])->GetPlan()) ==
              renderer::RequiresHardwareRayTracing(LoadPackage(scans[strategy])->GetPlan()));
        StaticArray<Array<uint8>, LINE_CASE_COUNT> walkImages;
        CheckLineCases(fixture, walks[strategy], walkImages);
        StaticArray<Array<uint8>, LINE_CASE_COUNT> scanImages;
        CheckLineCases(fixture, scans[strategy], scanImages);
        for (usize index = 0; index < LINE_CASE_COUNT; ++index)
        {
            INFO("case " << index);
            CHECK(CountDifferingPixels(walkImages[index], scanImages[index], 0) == 0);
        }
    }
}

namespace
{
// Line-sampling template tests. Thanks to Billen and Dutre (2016), above, for the surface-area line
// estimator, and to Katherine Salesin and Wojciech Jarosz, "Combining Point and Line Samples for
// Direct Illumination", Computer Graphics Forum 38(4) (EGSR 2019), pp. 159-169,
// https://doi.org/10.1111/cgf.13779 , for treating a line sample as a point sample with a joint
// density: the template therefore estimates the same integral as ordinary light sampling.
constexpr usize LINE_SAMPLING_OUTPUT_COUNT = 2;
constexpr usize LINE_SAMPLING_COLOR = 0;
constexpr usize LINE_SAMPLING_VISIBLE_FRACTION = 1;
/// Index of the first shade pass; pass 0 records the primary hits.
constexpr usize LINE_SAMPLING_FIRST_SHADE_PASS = 1;

StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> GetLineSamplingExports(const renderer::RenderGraphPlan& plan)
{
    REQUIRE(plan.Passes.GetSize() == LINE_SAMPLING_FIRST_SHADE_PASS + LINE_SAMPLING_OUTPUT_COUNT);
    StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> exports{};
    for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        exports[output] = plan.Passes[LINE_SAMPLING_FIRST_SHADE_PASS + output].Color;
        REQUIRE(exports[output] < plan.Resources.GetSize());
        REQUIRE(plan.Resources[exports[output]].IsExported == 1);
    }
    REQUIRE(exports[LINE_SAMPLING_COLOR] != exports[LINE_SAMPLING_VISIBLE_FRACTION]);
    return exports;
}

/// Mean decoded value over a square of pixels centered on (column, row).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a pixel column and row, then the square's radius
float32 ComputeRegionMean(const Array<uint8>& pixels, usize column, usize row, usize radius)
{
    float32 sum = 0;
    usize count = 0;
    for (usize y = row - radius; y <= row + radius; ++y)
    {
        for (usize x = column - radius; x <= column + radius; ++x)
        {
            sum += DecodeToneMapped(pixels[GetPixel(x, y)]);
            ++count;
        }
    }
    return sum / static_cast<float32>(count);
}
} // namespace

TEST_CASE("The line-sampling template converges to light sampling and shows its visible fraction",
          "[render-graph][gpu][line-sampling][template]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    const PackageLocation location{LUDUS_RG3_LINE_SAMPLING_TEMPLATE_DIRECTORY, "rg2_line_sampling_template.lurgrt"};
    PreparedGraph lines(fixture, location, room, 1);
    CheckSameStage(lines.Programs.RayCompute,
                   packages::rg2_line_sampling_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                      shaders::renderer_composite::Fragment())
                       .RayCompute);
    REQUIRE(lines.Programs.HasPersistentRayBuffers == true);
    // Every pass is a triangle loop: a compute ray-tracing package with no native ray requirement.
    REQUIRE(renderer::RequiresHardwareRayTracing(lines.Plan) == false);
    REQUIRE(renderer::UsesRayTracing(lines.Plan) == true);
    for (usize pass = 0; pass < lines.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(lines.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK((lines.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= LINE_SAMPLING_FIRST_SHADE_PASS));
    }
    const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> exports = GetLineSamplingExports(lines.Plan);
    constexpr usize FRAME_COUNT = 256;
    for (usize frame = 0; frame < FRAME_COUNT; ++frame)
    {
        RenderFrame(lines.Graph, fixture);
    }
    StaticArray<Array<uint8>, LINE_SAMPLING_OUTPUT_COUNT> pixels;
    for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        ReadExport(lines.Graph, fixture, exports[output], {}, pixels[output]);
        // Invalid hit records, exhausted budgets and failed line queries would show magenta.
        REQUIRE(CountFailurePixels(pixels[output]) == 0);
    }

    // The same room through the Veach and Guibas template's light-sampling output, with every pass
    // on the triangle loop. Both read the area point that seeds the chord from dimensions 2 to 5.
    PreparedGraph veach(
        fixture,
        {LUDUS_RG3_VEACH_GUIBAS_MIS_TRIANGLE_LOOP_DIRECTORY, "rg2_veach_guibas_mis_triangle_loop.lurgrt"},
        room,
        1);
    REQUIRE(renderer::RequiresHardwareRayTracing(veach.Plan) == false);
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> veachPixels;
    RenderVeachGuibasOutputs(veach, fixture, FRAME_COUNT, veachPixels);
    const math::Vector3 lineMean = ComputeMeanRadiance(pixels[LINE_SAMPLING_COLOR]);
    const math::Vector3 lightMean = ComputeMeanRadiance(veachPixels[VEACH_GUIBAS_LIGHT_SAMPLING]);
    INFO("line sampling mean=" << lineMean.X << ',' << lineMean.Y << ',' << lineMean.Z
                               << ", light sampling mean=" << lightMean.X << ',' << lightMean.Y << ',' << lightMean.Z);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(lightMean.X > MINIMUM_MEAN_RADIANCE);
    // Estimates of one integral, compared after decoding the tone-mapped running means, at 256
    // samples per pixel as for the MIS template's same-integral check.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CheckMeansAgree(lineMean, lightMean, RELATIVE_MEAN_TOLERANCE);

    // The visible fraction is exact per sample: one where the light is unoccluded, zero in the umbra
    // of the block top. The floor point (0.6, -1, 0.3) sees the whole light past the block; every
    // segment from a floor point with x and z in [-0.58, -0.19] to the light crosses the block top.
    // With this camera, pixel (61, 54) and its neighbors are lit, and the umbra covers pixel row 50
    // from column 38 to 43, whose pixel footprints lie wholly inside it; rows 49 and 51 reach penumbra.
    constexpr usize LIT_RADIUS = 1;
    constexpr usize LIT_COLUMN = 61;
    constexpr usize LIT_ROW = 54;
    constexpr usize UMBRA_FIRST_COLUMN = 39;
    constexpr usize UMBRA_LAST_COLUMN = 42;
    constexpr usize UMBRA_ROW = 50;
    // ToneMap quantizes one to a byte of 188 of 255; decoding recovers it within this tolerance.
    constexpr float32 FRACTION_TOLERANCE = .02F;
    const float32 litFraction =
        ComputeRegionMean(pixels[LINE_SAMPLING_VISIBLE_FRACTION], LIT_COLUMN, LIT_ROW, LIT_RADIUS);
    float32 umbraFraction = 0;
    for (usize column = UMBRA_FIRST_COLUMN; column <= UMBRA_LAST_COLUMN; ++column)
    {
        umbraFraction =
            math::Max(umbraFraction,
                      DecodeToneMapped(pixels[LINE_SAMPLING_VISIBLE_FRACTION][GetPixel(column, UMBRA_ROW)]));
    }
    INFO("visible fraction: lit=" << litFraction << ", largest in umbra=" << umbraFraction);
    CHECK(math::Abs(litFraction - 1) < FRACTION_TOLERANCE);
    CHECK(umbraFraction == 0);
}

TEST_CASE("The line-sampling template accumulates byte-identical images with the BVH and the line scan",
          "[render-graph][gpu][line-sampling][template][line-bvh]")
{
    // The shipped template walks the packed BVH; the line-scan package is the same template cooked with
    // scene_interface.line_traversal "TriangleLoop" (point-line PL3). Rays are unchanged, and the BVH
    // changes only which triangles the line query visits, so every running mean is byte-identical
    // after one sample and after many. Graphs are prepared one at a time: the device holds two.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    const StaticArray<PackageLocation, 2> locations{{
        {LUDUS_RG3_LINE_SAMPLING_TEMPLATE_DIRECTORY, "rg2_line_sampling_template.lurgrt"},
        {LUDUS_RG3_LINE_SAMPLING_LINE_SCAN_DIRECTORY, "rg2_line_sampling_line_scan.lurgrt"},
    }};
    constexpr usize FRAME_COUNT = 64;
    StaticArray<StaticArray<Array<uint8>, LINE_SAMPLING_OUTPUT_COUNT>, 2> first;
    StaticArray<StaticArray<Array<uint8>, LINE_SAMPLING_OUTPUT_COUNT>, 2> last;
    for (usize traversal = 0; traversal < locations.GetSize(); ++traversal)
    {
        PreparedGraph graph(fixture, locations[traversal], room, 1);
        REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
        const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> exports = GetLineSamplingExports(graph.Plan);
        for (usize frame = 0; frame < FRAME_COUNT; ++frame)
        {
            RenderFrame(graph.Graph, fixture);
            for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT && (frame == 0 || frame + 1 == FRAME_COUNT);
                 ++output)
            {
                Array<uint8>& pixels = frame == 0 ? first[traversal][output] : last[traversal][output];
                ReadExport(graph.Graph, fixture, exports[output], {}, pixels);
                REQUIRE(CountFailurePixels(pixels) == 0);
            }
        }
    }
    for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        CHECK(CountDifferingPixels(first[0][output], first[1][output], 0) == 0);
        CHECK(CountDifferingPixels(last[0][output], last[1][output], 0) == 0);
    }
}

namespace
{
/// A large scene for the hidden line traversal measurement, read from the file that
/// LUDUS_LINE_TRAVERSAL_SCENE names: a little-endian uint32 vertex count and index count, then float32
/// x, y, z World positions and uint32 triangle indices, as export_line_traversal_scene.py writes them
/// from a glTF file. A square emitter facing down, lightHalfWidthWorld from its center to each side, is
/// added above the scene's horizontal center, and the camera looks along -X from inside its bounds. A
/// generated floor and ceiling stand in for the file where a test needs a large scene without the
/// reference assets.
struct LargeLineScene final
{
    static constexpr usize MATERIAL_COUNT = 2;
    static constexpr uint32 SURFACE = 0;
    static constexpr uint32 LIGHT = 1;
    static constexpr usize LIGHT_CORNERS = 4;
    static constexpr usize LIGHT_INDEX_COUNT = 6;
    /// The 2 m square light of the line traversal measurement.
    static constexpr float32 DEFAULT_LIGHT_HALF_WIDTH_WORLD = 1;
    Array<math::Vector3> Positions;
    Array<uint32> Indices;
    Array<uint32> Slots;
    StaticArray<uint32, MATERIAL_COUNT> Bindings{{SURFACE, LIGHT}};
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;

    explicit LargeLineScene(std::string_view path, float32 lightHalfWidthWorld = DEFAULT_LIGHT_HALF_WIDTH_WORLD)
    {
        const usize separator = path.rfind('/');
        REQUIRE(separator != std::string_view::npos);
        filesystem::Directory directory;
        REQUIRE(directory.Open(path.substr(0, separator)).Succeeded() == true);
        filesystem::File file;
        REQUIRE(directory.OpenRead(path.substr(separator + 1), file).Succeeded() == true);
        Array<uint8> bytes;
        REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
        const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
        REQUIRE(read.Outcome.Succeeded() == true);
        REQUIRE(read.BytesRead == bytes.GetSize());
        constexpr usize WORD_BYTES = 4;
        usize offset = 0;
        const auto readWord = [&bytes, &offset]() {
            uint32 word = 0;
            REQUIRE(TryReadLittleEndian({bytes.GetData() + offset, bytes.GetSize() - offset}, word) == true);
            offset += WORD_BYTES;
            return word;
        };
        const usize vertexCount = readWord();
        const usize indexCount = readWord();
        REQUIRE(indexCount % 3 == 0);
        REQUIRE(bytes.GetSize() == (2 + vertexCount * 3 + indexCount) * WORD_BYTES);
        reserve(vertexCount, indexCount);
        for (usize vertex = 0; vertex < vertexCount; ++vertex)
        {
            StaticArray<float32, 3> coordinates{};
            for (usize axis = 0; axis < 3; ++axis)
            {
                const uint32 bits = readWord();
                std::memcpy(&coordinates[axis], &bits, sizeof(bits));
            }
            Positions[vertex] = {coordinates[0], coordinates[1], coordinates[2]};
        }
        for (usize index = 0; index < indexCount; ++index)
        {
            Indices[index] = readWord();
            REQUIRE(Indices[index] < vertexCount);
        }
        finish(vertexCount, indexCount, lightHalfWidthWorld);
    }
    /// A floor and a ceiling, each a square grid of gridQuads x gridQuads quads: 4 * gridQuads^2 triangles.
    explicit LargeLineScene(uint32 gridQuads)
    {
        constexpr usize GRID_COUNT = 2;
        constexpr float32 GRID_WIDTH_WORLD = 20;
        constexpr float32 CEILING_HEIGHT_WORLD = 4;
        constexpr usize QUAD_INDEX_COUNT = 6;
        const usize rowVertices = usize{gridQuads} + 1;
        const usize gridVertices = rowVertices * rowVertices;
        const usize vertexCount = GRID_COUNT * gridVertices;
        const usize indexCount = GRID_COUNT * usize{gridQuads} * gridQuads * QUAD_INDEX_COUNT;
        reserve(vertexCount, indexCount);
        const float32 spacingWorld = GRID_WIDTH_WORLD / static_cast<float32>(gridQuads);
        usize index = 0;
        for (usize grid = 0; grid < GRID_COUNT; ++grid)
        {
            const bool isCeiling = grid == 1;
            const float32 heightWorld = isCeiling == true ? CEILING_HEIGHT_WORLD : 0;
            const usize first = grid * gridVertices;
            for (usize row = 0; row < rowVertices; ++row)
            {
                for (usize column = 0; column < rowVertices; ++column)
                {
                    Positions[first + row * rowVertices + column] = {static_cast<float32>(column) * spacingWorld,
                                                                     heightWorld,
                                                                     static_cast<float32>(row) * spacingWorld};
                }
            }
            for (usize row = 0; row < gridQuads; ++row)
            {
                for (usize column = 0; column < gridQuads; ++column)
                {
                    const uint32 corner = static_cast<uint32>(first + row * rowVertices + column);
                    const uint32 nextRow = corner + static_cast<uint32>(rowVertices);
                    // The floor faces +Y and the ceiling -Y, both toward the room.
                    const StaticArray<uint32, QUAD_INDEX_COUNT> quad =
                        isCeiling == true ? StaticArray<uint32, QUAD_INDEX_COUNT>{{corner,
                                                                                   corner + 1,
                                                                                   nextRow,
                                                                                   corner + 1,
                                                                                   nextRow + 1,
                                                                                   nextRow}}
                                          : StaticArray<uint32, QUAD_INDEX_COUNT>{
                                                {corner, nextRow, corner + 1, corner + 1, nextRow, nextRow + 1}};
                    for (uint32 vertex : quad)
                    {
                        Indices[index++] = vertex;
                    }
                }
            }
        }
        finish(vertexCount, indexCount, DEFAULT_LIGHT_HALF_WIDTH_WORLD);
    }
    LargeLineScene(const LargeLineScene&) = delete;
    LargeLineScene& operator=(const LargeLineScene&) = delete;

private:
    /// Size the arrays for the scene's vertices and indices plus the added emitter.
    // The two topology counts are paired explicitly at each fixture construction.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void reserve(usize vertexCount, usize indexCount)
    {
        REQUIRE(Positions.TryResize(vertexCount + LIGHT_CORNERS) == true);
        REQUIRE(Indices.TryResize(indexCount + LIGHT_INDEX_COUNT) == true);
        REQUIRE(Slots.TryResize((indexCount + LIGHT_INDEX_COUNT) / 3) == true);
    }
    /// Add the emitter, materials and camera around the first vertexCount positions.
    void finish(usize vertexCount, usize indexCount, float32 lightHalfWidthWorld)
    {
        math::Vector3 minimumWorld{1e30F, 1e30F, 1e30F};
        math::Vector3 maximumWorld{-1e30F, -1e30F, -1e30F};
        for (usize vertex = 0; vertex < vertexCount; ++vertex)
        {
            const math::Vector3 positionWorld = Positions[vertex];
            minimumWorld = {math::Min(minimumWorld.X, positionWorld.X),
                            math::Min(minimumWorld.Y, positionWorld.Y),
                            math::Min(minimumWorld.Z, positionWorld.Z)};
            maximumWorld = {math::Max(maximumWorld.X, positionWorld.X),
                            math::Max(maximumWorld.Y, positionWorld.Y),
                            math::Max(maximumWorld.Z, positionWorld.Z)};
        }
        for (usize triangle = 0; triangle < indexCount / 3; ++triangle)
        {
            Slots[triangle] = SURFACE;
        }
        // A square light, facing down, at 60% of the scene's height above its horizontal center.
        constexpr float32 LIGHT_HEIGHT_FRACTION = .6F;
        const float32 centerX = (minimumWorld.X + maximumWorld.X) * .5F;
        const float32 centerZ = (minimumWorld.Z + maximumWorld.Z) * .5F;
        const float32 lightY = minimumWorld.Y + (maximumWorld.Y - minimumWorld.Y) * LIGHT_HEIGHT_FRACTION;
        const uint32 firstCorner = static_cast<uint32>(vertexCount);
        Positions[vertexCount] = {centerX - lightHalfWidthWorld, lightY, centerZ - lightHalfWidthWorld};
        // Counterclockwise seen from below, so the one-sided emitter faces -Y.
        Positions[vertexCount + 1] = {centerX + lightHalfWidthWorld, lightY, centerZ - lightHalfWidthWorld};
        Positions[vertexCount + 2] = {centerX + lightHalfWidthWorld, lightY, centerZ + lightHalfWidthWorld};
        Positions[vertexCount + 3] = {centerX - lightHalfWidthWorld, lightY, centerZ + lightHalfWidthWorld};
        const StaticArray<uint32, LIGHT_INDEX_COUNT> corners{{0, 1, 2, 0, 2, 3}};
        for (usize corner = 0; corner < LIGHT_INDEX_COUNT; ++corner)
        {
            Indices[indexCount + corner] = firstCorner + corners[corner];
        }
        Slots[indexCount / 3] = LIGHT;
        Slots[indexCount / 3 + 1] = LIGHT;
        Materials[SURFACE].BaseColor = {.8F, .8F, .8F};
        Materials[LIGHT].BaseColor = {.8F, .8F, .8F};
        Materials[LIGHT].Emission = {50, 50, 50};
        Meshes[0].Geometry = {Positions.GetData(), Positions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[0].MaterialSlots = {Slots.GetData(), Slots.GetSize()};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        // Eye at 15% of the scene's height, a quarter of the X extent in from the +X end, looking along -X.
        constexpr float32 EYE_HEIGHT_FRACTION = .15F;
        constexpr float32 EYE_INSET_FRACTION = .25F;
        const math::Vector3 eyeWorld{maximumWorld.X - (maximumWorld.X - minimumWorld.X) * EYE_INSET_FRACTION,
                                     minimumWorld.Y + (maximumWorld.Y - minimumWorld.Y) * EYE_HEIGHT_FRACTION,
                                     centerZ};
        // View axes: right -Z, up +Y, forward -X; clip depth 0 at the near plane and 1 at the far plane.
        constexpr float32 FOCAL_LENGTH = 1.2F;
        constexpr float32 NEAR_WORLD = .1F;
        constexpr float32 FAR_WORLD = 100;
        constexpr float32 DEPTH_SCALE = FAR_WORLD / (NEAR_WORLD - FAR_WORLD);
        const float32 aspect = static_cast<float32>(WIDTH) / static_cast<float32>(HEIGHT);
        math::Matrix4& worldToClip = Cameras[0].WorldToClip;
        // Rows of the view: x = -(z - eye.z), y = y - eye.y, view z = -forward = +(x - eye.x).
        worldToClip.Columns[0] = {0, 0, DEPTH_SCALE, -1};
        worldToClip.Columns[1] = {0, FOCAL_LENGTH, 0, 0};
        worldToClip.Columns[2] = {-FOCAL_LENGTH / aspect, 0, 0, 0};
        worldToClip.Columns[3] = {FOCAL_LENGTH / aspect * eyeWorld.Z,
                                  -FOCAL_LENGTH * eyeWorld.Y,
                                  DEPTH_SCALE * (NEAR_WORLD - eyeWorld.X),
                                  eyeWorld.X};
        Cameras[0].CameraPosition = eyeWorld;
        WARN("large line scene: " << vertexCount << " vertices, " << indexCount / 3 << " triangles, "
                                  << 2 * lightHalfWidthWorld << " m square light at y=" << lightY << ", eye "
                                  << eyeWorld.X << ',' << eyeWorld.Y << ',' << eyeWorld.Z);
    }
};

/// Quads per side of the generated large line scene's floor and ceiling: 102,400 triangles, which the shared-scene-copy
/// test uploads and line_sampling/large-line-grid.luscene.json reproduces.
constexpr uint32 LARGE_LINE_GRID_QUADS = 160;

/// Whether fixture triangle `triangle` has the corners cornersWorld, starting at any of its corners.
bool IsSameTriangle(const StaticArray<math::Vector3, 3>& cornersWorld,
                    const renderer::MeshDescription& geometry,
                    usize triangle)
{
    for (usize rotation = 0; rotation < 3; ++rotation)
    {
        bool isSame = true;
        for (usize corner = 0; corner < 3; ++corner)
        {
            const uint32 vertex = geometry.Indices[triangle * 3 + (rotation + corner) % 3];
            isSame = isSame == true && cornersWorld[corner] == geometry.Positions[vertex];
        }
        if (isSame == true)
        {
            return true;
        }
    }
    return false;
}

/// The file's materials are the fixture's, in binding order, and its polygons reproduce the fixture mesh triangle for
/// triangle as the cook triangulates them: each polygon's fan from its first corner gives the fixture's next triangles
/// of the polygon's material, with the same corners after narrowing to float32. Objects may group the fixture's
/// triangles of one material, so the order is the fixture's within each material.
void CheckSceneMatchesMesh(const scene_source::SceneSource& scene,
                           const renderer::RenderGraphMesh& mesh,
                           BorrowedView<const renderer::SceneShaderMaterial> materials)
{
    REQUIRE(scene.Materials.GetSize() == materials.GetSize());
    for (usize material = 0; material < materials.GetSize(); ++material)
    {
        INFO("material " << material);
        CheckMaterial(scene.Materials[material], materials[material]);
    }
    const usize triangleCount = mesh.Geometry.IndexCount / 3;
    REQUIRE(mesh.MaterialSlots.GetSize() == triangleCount);
    const auto getMaterial = [&mesh](usize triangle) {
        return static_cast<usize>(mesh.MaterialBindings[mesh.MaterialSlots[triangle]]);
    };
    // The next fixture triangle that each material's polygons may match.
    Array<usize> cursors;
    REQUIRE(cursors.TryResize(materials.GetSize()) == true);
    for (usize material = 0; material < materials.GetSize(); ++material)
    {
        cursors[material] = 0;
    }
    usize matchedCount = 0;
    usize mismatchCount = 0;
    for (usize objectIndex = 0; objectIndex < scene.Objects.GetSize(); ++objectIndex)
    {
        const scene_source::SourceObject& object = scene.Objects[objectIndex];
        usize first = 0;
        for (usize polygon = 0; polygon < object.PolygonVertexCounts.GetSize(); ++polygon)
        {
            const usize cornerCount = object.PolygonVertexCounts[polygon];
            for (usize fan = 1; fan + 1 < cornerCount; ++fan)
            {
                usize& cursor = cursors[object.Material];
                while (cursor < triangleCount && getMaterial(cursor) != object.Material)
                {
                    ++cursor;
                }
                INFO(object.Name.GetView() << " polygon " << polygon << ", fixture triangle " << cursor);
                REQUIRE(cursor < triangleCount);
                const StaticArray<math::Vector3, 3> cornersWorld{{
                    NarrowToFloat32(object.PositionsWorld[object.PolygonIndices[first]]),
                    NarrowToFloat32(object.PositionsWorld[object.PolygonIndices[first + fan]]),
                    NarrowToFloat32(object.PositionsWorld[object.PolygonIndices[first + fan + 1]]),
                }};
                const bool isSame = IsSameTriangle(cornersWorld, mesh.Geometry, cursor);
                // Report the first difference only; a large scene would otherwise repeat it thousands of times.
                if (isSame == false && mismatchCount == 0)
                {
                    CHECK(isSame == true);
                }
                mismatchCount += isSame == true ? 0 : 1;
                ++cursor;
                ++matchedCount;
            }
            first += cornerCount;
        }
    }
    CHECK(mismatchCount == 0);
    CHECK(matchedCount == triangleCount);
}
} // namespace

TEST_CASE("The Cornell box test scene files match the Cornell room", "[render-graph][scene-source]")
{
    CornellBox room;
    scene_source::SceneSource scene;
    ReadTestScene("cornell_box/cornell-box.luscene.json", scene);
    CheckCornellCamera(scene.Camera, room.Cameras[0]);
    CheckSceneMatchesMesh(scene, room.Meshes[0], room.Inputs.Materials);
    // The polygonal-light-sampling tests' glossy room has no sky, which version 1 files cannot describe.
    MakeRoomGlossyWithoutSky(room);
    scene_source::SceneSource glossy;
    ReadTestScene("cornell_box/cornell-box-glossy.luscene.json", glossy);
    CheckCornellCamera(glossy.Camera, room.Cameras[0]);
    CheckSceneMatchesMesh(glossy, room.Meshes[0], room.Inputs.Materials);
}

TEST_CASE("The grain mix test scene file compiles to the renderer's grain mix program",
          "[render-graph][scene-source][program]")
{
    namespace format = ludus::content::scene_format;
    scene_source::SceneSource scene;
    ReadTestScene("materials/grain-mix-board.luscene.json", scene);
    usize programCount = 0;
    for (const scene_source::SourceMaterial& material : scene.Materials)
    {
        if (material.Model != scene_source::SourceMaterialModel::Program)
        {
            continue;
        }
        ++programCount;
        // The CPU oracle, the GPU reference and both graphs load the fixture, so it must be the file's record.
        CHECK(static_cast<float32>(material.Roughness) == ludus::renderer_tests::GRAIN_MIX_ROUGHNESS);
        format::MaterialProgramBytes compiled{};
        format::MaterialProgramBytes expected{};
        format::EncodeMaterialProgram(material.Program, compiled);
        format::EncodeMaterialProgram(ludus::renderer_tests::MakeGrainMixProgram(), expected);
        usize mismatch = 0;
        while (mismatch < compiled.GetSize() && compiled[mismatch] == expected[mismatch])
        {
            ++mismatch;
        }
        CAPTURE(mismatch);
        CHECK(mismatch == compiled.GetSize());
    }
    CHECK(programCount == 1);
}

TEST_CASE("The Oren-Nayar provider test scene file compiles to the renderer's Oren-Nayar program",
          "[render-graph][scene-source][program][oren-nayar]")
{
    namespace format = ludus::content::scene_format;
    scene_source::SceneSource scene;
    ReadTestScene("materials/oren-nayar-provider.luscene.json", scene);
    REQUIRE(scene.Materials.GetSize() == 1);
    const scene_source::SourceMaterial& material = scene.Materials[0];
    REQUIRE(material.Model == scene_source::SourceMaterialModel::Program);
    // The provider World of the Editor and the standalone app draws this record; the renderer's two-light
    // reference test qualifies the same record, so both claims are about one program.
    format::MaterialProgramBytes compiled{};
    format::MaterialProgramBytes expected{};
    format::EncodeMaterialProgram(material.Program, compiled);
    format::EncodeMaterialProgram(
        ludus::renderer_tests::MakeOrenNayarProgram(ludus::renderer_tests::OREN_NAYAR_SIGMA_RADIANS),
        expected);
    usize mismatch = 0;
    while (mismatch < compiled.GetSize() && compiled[mismatch] == expected[mismatch])
    {
        ++mismatch;
    }
    CAPTURE(mismatch);
    CHECK(mismatch == compiled.GetSize());
}

TEST_CASE("The many-emitter test scene file matches its room",
          "[render-graph][scene-source][ris-projected-solid-angle][polygonal-light-sampling]")
{
    const ManyEmitterRoom room;
    scene_source::SceneSource scene;
    ReadTestScene("many_lights/many-emitter-room.luscene.json", scene);
    CheckCornellCamera(scene.Camera, room.Cameras[0]);
    CheckSceneMatchesMesh(scene, room.Meshes[0], room.Inputs.Materials);
}

TEST_CASE("The emitter-field test scene files match their rooms",
          "[render-graph][scene-source][ris-projected-solid-angle]")
{
    struct EmitterFieldFile final
    {
        std::string_view File;
        SurfaceFinish Finish = SurfaceFinish::Diffuse;
    };
    constexpr usize EMITTER_FIELD_FILE_COUNT = 2;
    const StaticArray<EmitterFieldFile, EMITTER_FIELD_FILE_COUNT> files{{
        { .File = "many_lights/emitter-field-diffuse.luscene.json", .Finish = SurfaceFinish::Diffuse },
        { .File = "many_lights/emitter-field-specular.luscene.json", .Finish = SurfaceFinish::Specular },
    }};
    for (const EmitterFieldFile& file : files)
    {
        INFO(file.File);
        const EmitterFieldRoom room(file.Finish);
        scene_source::SceneSource scene;
        ReadTestScene(file.File, scene);
        CheckCornellCamera(scene.Camera, room.Cameras[0]);
        // The room's six quads and one object per emitter level and tint.
        CHECK(scene.Objects.GetSize() ==
              MANY_EMITTER_ROOM_QUAD_COUNT + EMITTER_FIELD_LEVEL_COUNT * EMITTER_FIELD_TINT_COUNT);
        CheckSceneMatchesMesh(scene, room.Meshes[0], room.Inputs.Materials);
    }
}

TEST_CASE("The large line grid test scene file matches the generated large line scene",
          "[render-graph][scene-source][line-sampling]")
{
    const LargeLineScene room(LARGE_LINE_GRID_QUADS);
    scene_source::SceneSource scene;
    ReadTestScene("line_sampling/large-line-grid.luscene.json", scene);
    // The camera looks along -x with +y up.
    const scene_source::SourceCamera& camera = scene.Camera;
    REQUIRE(camera.IsPresent == true);
    CHECK(NarrowToFloat32(camera.EyeWorld) == room.Cameras[0].CameraPosition);
    CHECK(camera.TargetWorld.X < camera.EyeWorld.X);
    CHECK(camera.TargetWorld.Y == camera.EyeWorld.Y);
    CHECK(camera.TargetWorld.Z == camera.EyeWorld.Z);
    CHECK(camera.UpWorld == math::Vector3d{0, 1, 0});
    CheckVerticalFieldOfView(camera, room.Cameras[0]);
    CheckSceneMatchesMesh(scene, room.Meshes[0], room.Inputs.Materials);
}

TEST_CASE("Measure BVH line queries against the line scan on a large reference scene", "[.line-traversal-performance]")
{
    // A measurement for point-line PL3, not an acceptance threshold. The line-sampling template runs
    // with every ray pass on ComputeBvh, once with the default BVH line walk and once with the line
    // scan, so the two runs differ only in the line traversal: their images must be byte-identical,
    // and their shade passes' GPU times compare one line query per pixel (plus its shading).
    const char* pathOrNull = std::getenv("LUDUS_LINE_TRAVERSAL_SCENE");
    if (pathOrNull == nullptr)
    {
        SKIP("Set LUDUS_LINE_TRAVERSAL_SCENE to an exported scene, for example Intel Sponza.");
    }
    const LargeLineScene scene(pathOrNull);
    // The Editor viewport's device budget (MakeViewportDeviceDescription), so the measurement admits
    // what the Editor admits rather than rhi::StorageLimits' 512 MiB default.
    constexpr uint64 EDITOR_RESOURCE_BYTES = uint64{2} * 1024 * 1024 * 1024;
    GraphGpuFixture fixture(true, false, EDITOR_RESOURCE_BYTES);
    const StaticArray<PackageLocation, 2> locations{{
        {LUDUS_RG3_LINE_SAMPLING_COMPUTE_BVH_DIRECTORY, "rg2_line_sampling_compute_bvh.lurgrt"},
        {LUDUS_RG3_LINE_SAMPLING_COMPUTE_BVH_LINE_SCAN_DIRECTORY, "rg2_line_sampling_compute_bvh_line_scan.lurgrt"},
    }};
    const StaticArray<const char*, 2> names{{"BVH", "scan"}};
    constexpr usize FRAME_COUNT = 8;
    constexpr usize PASS_COUNT = LINE_SAMPLING_FIRST_SHADE_PASS + LINE_SAMPLING_OUTPUT_COUNT;
    StaticArray<StaticArray<Array<uint8>, LINE_SAMPLING_OUTPUT_COUNT>, 2> pixels;
    StaticArray<StaticArray<float64, PASS_COUNT>, 2> passNanoseconds{};
    for (usize traversal = 0; traversal < locations.GetSize(); ++traversal)
    {
        PreparedGraph graph(fixture, locations[traversal], scene, 1);
        REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
        usize timedFrames = 0;
        for (usize frame = 0; frame < FRAME_COUNT; ++frame)
        {
            REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
            RenderFrame(graph.Graph, fixture);
            rhi::GpuPassTimings timings;
            if (rhi::GetGpuPassTimings(fixture.Device, timings) != rhi::RasterStatus::Ready)
            {
                continue;
            }
            timedFrames += 1;
            // The ordered sequence's Compute operations are its passes in plan order.
            usize computePass = 0;
            for (usize pass = 0; pass < timings.Count; ++pass)
            {
                if (timings.Passes[pass].Kind != rhi::GpuPassKind::Compute)
                {
                    continue;
                }
                REQUIRE(computePass < PASS_COUNT);
                if (timings.Passes[pass].Timing.State == rhi::GpuTimingState::Available)
                {
                    passNanoseconds[traversal][computePass] +=
                        static_cast<float64>(timings.Passes[pass].Timing.DurationNanoseconds);
                }
                computePass += 1;
            }
            REQUIRE(computePass == PASS_COUNT);
        }
        REQUIRE(timedFrames > 0);
        const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> exports = GetLineSamplingExports(graph.Plan);
        for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
        {
            ReadExport(graph.Graph, fixture, exports[output], {}, pixels[traversal][output]);
            // Parity over a dark image would say little, so report how much of it is lit.
            usize litPixels = 0;
            for (usize address = 0; address + 3 < pixels[traversal][output].GetSize(); address += 4)
            {
                litPixels += pixels[traversal][output][address] != 0 ? 1 : 0;
            }
            const math::Vector3 mean = ComputeMeanRadiance(pixels[traversal][output]);
            WARN(names[traversal] << " output " << output << ": " << CountFailurePixels(pixels[traversal][output])
                                  << " failure pixels, " << litPixels << " of " << WIDTH * HEIGHT
                                  << " pixels with nonzero red, mean " << mean.X << ',' << mean.Y << ',' << mean.Z);
        }
        constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000;
        for (usize pass = 0; pass < PASS_COUNT; ++pass)
        {
            passNanoseconds[traversal][pass] /= static_cast<float64>(timedFrames);
            WARN(names[traversal] << " pass " << pass << " mean GPU ms per frame over " << timedFrames << " frames at "
                                  << WIDTH << 'x' << HEIGHT << ": "
                                  << passNanoseconds[traversal][pass] / NANOSECONDS_PER_MILLISECOND);
        }
    }
    for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        CHECK(CountFailurePixels(pixels[0][output]) == 0);
        CHECK(CountDifferingPixels(pixels[0][output], pixels[1][output], 0) == 0);
    }
}

TEST_CASE("Ray passes that read the same scene data upload and charge one packed copy of the scene",
          "[render-graph][gpu][line-sampling][scene-capacity]")
{
    // The ComputeBvh line-sampling template has three ray passes over the same scene data. Each pass
    // used to pack and upload its own copy of the triangles and BVH, so every scene byte budget held
    // a third of the scene it should: Intel Sponza's first million triangles needed three copies of
    // 321,936,656 bytes against rhi::StorageLimits' 512 MiB default and failed CapacityExceeded. The
    // passes now share the first pass's copy, so the graph's logical RHI bytes grow by one copy.
    const LargeLineScene scene(LARGE_LINE_GRID_QUADS);
    GraphGpuFixture fixture(false, false);
    rhi::StorageUsage before;
    REQUIRE(rhi::GetStorageUsage(fixture.Device, before) == rhi::RasterStatus::Ready);
    PreparedGraph graph(fixture,
                        {LUDUS_RG3_LINE_SAMPLING_COMPUTE_BVH_DIRECTORY, "rg2_line_sampling_compute_bvh.lurgrt"},
                        scene,
                        1);
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
    const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> exports = GetLineSamplingExports(graph.Plan);
    rhi::StorageUsage after;
    REQUIRE(rhi::GetStorageUsage(fixture.Device, after) == rhi::RasterStatus::Ready);
    // Each packed triangle takes LUDUS_GPU_PREVIEW_TRIANGLE_WORDS float4 words before its BVH nodes,
    // order word and the scene's surfaces, so this is a lower bound on one copy. The graph's targets,
    // accumulation and LTC table take a few MiB, well under one copy of this scene.
    const uint64 copyLowerBound =
        uint64{scene.Indices.GetSize() / 3} * LUDUS_GPU_PREVIEW_TRIANGLE_WORDS * sizeof(math::Vector4);
    const uint64 graphBytes = after.ResourceBytes - before.ResourceBytes;
    INFO("graph RHI bytes " << graphBytes << ", one packed copy is at least " << copyLowerBound);
    CHECK(graphBytes >= copyLowerBound);
    CHECK(graphBytes < 2 * copyLowerBound);
    // Every pass reads the shared copy: each output renders without failure pixels.
    RenderFrame(graph.Graph, fixture);
    for (usize output = 0; output < LINE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        Array<uint8> pixels;
        ReadExport(graph.Graph, fixture, exports[output], {}, pixels);
        CHECK(CountFailurePixels(pixels) == 0);
    }
}

namespace
{
// Point-and-line MIS template tests (point-line spec PL2). Thanks to Katherine Salesin and Wojciech
// Jarosz, "Combining Point and Line Samples for Direct Illumination", Computer Graphics Forum 38(4)
// (EGSR 2019), pp. 159-169, https://doi.org/10.1111/cgf.13779 : a line sample is a point sample with
// a joint density, so BSDF samples and line samples in two directions combine by MIS (their section
// 4.2), and line samples lower penumbra noise. Thanks to Veach and Guibas (1995), above, for the
// multi-sample estimator that stays unbiased whenever the weights sum to one.
constexpr usize POINT_LINE_OUTPUT_COUNT = 3;
/// Index of the first shade pass; pass 0 records the primary hits.
constexpr usize POINT_LINE_FIRST_SHADE_PASS = 1;
constexpr usize POINT_LINE_MIS = 0;
constexpr usize POINT_LINE_LINE_SAMPLING = 1;
constexpr usize POINT_LINE_POINT_SAMPLING = 2;
/// The point_line_densities kernel's rows and its error scale (point_line_densities.slang).
constexpr usize POINT_LINE_DENSITY_COUNT = 8;
constexpr usize POINT_LINE_WEIGHT_ROW_COUNT = 8;
constexpr usize POINT_LINE_SINGLE_WEIGHT_ROW = 8;
constexpr usize POINT_LINE_DENSITY_FIRST_ROW = 16;
constexpr usize POINT_LINE_VERTEX_CHORD_ROW = 9;
constexpr usize POINT_LINE_VERTEX_CHORD_CASES = 6;
constexpr float64 POINT_LINE_QUERYABLE_CHORD = .25;
constexpr float64 POINT_LINE_DEGENERATE_CHORD = .5;
constexpr float64 POINT_LINE_POSITIVE_DENSITY = .75;
/// The vertex chord case along the first edge through vertex 2, whose chord always has zero length.
constexpr usize POINT_LINE_U_VERTEX_2_CHORD = 4;
constexpr float64 POINT_LINE_ERROR_SCALE = 1000;
constexpr float64 POINT_LINE_SKIPPED = 1;

StaticArray<uint32, POINT_LINE_OUTPUT_COUNT> GetPointLineExports(const renderer::RenderGraphPlan& plan)
{
    REQUIRE(plan.Passes.GetSize() == POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_OUTPUT_COUNT);
    StaticArray<uint32, POINT_LINE_OUTPUT_COUNT> exports{};
    for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
    {
        exports[output] = plan.Passes[POINT_LINE_FIRST_SHADE_PASS + output].Color;
        REQUIRE(exports[output] < plan.Resources.GetSize());
        REQUIRE(plan.Resources[exports[output]].IsExported == 1);
    }
    REQUIRE(exports[POINT_LINE_MIS] != exports[POINT_LINE_LINE_SAMPLING]);
    REQUIRE(exports[POINT_LINE_MIS] != exports[POINT_LINE_POINT_SAMPLING]);
    REQUIRE(exports[POINT_LINE_LINE_SAMPLING] != exports[POINT_LINE_POINT_SAMPLING]);
    return exports;
}

/// Mean GPU time per frame of each timed physical pass, in the order the device reports them.
struct PassTimings final
{
    StaticArray<rhi::GpuPassTiming, rhi::MAX_GPU_TIMED_PASSES> Passes{};
    StaticArray<float64, rhi::MAX_GPU_TIMED_PASSES> Nanoseconds{};
    usize Count = 0;
    usize FrameCount = 0;
};

/// Render frameCount frames and read each output's running mean after the last one. With
/// timingsOrNull, arm GPU pass timing for every frame and add each available pass duration to it.
void RenderPointLineOutputs(PreparedGraph& inoutGraph,
                            const GraphGpuFixture& fixture,
                            usize frameCount,
                            StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>& outPixels,
                            PassTimings* timingsOrNull = nullptr)
{
    const StaticArray<uint32, POINT_LINE_OUTPUT_COUNT> exports = GetPointLineExports(inoutGraph.Plan);
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        if (timingsOrNull != nullptr)
        {
            REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        }
        RenderFrame(inoutGraph.Graph, fixture);
        rhi::GpuPassTimings timings;
        if (timingsOrNull == nullptr || rhi::GetGpuPassTimings(fixture.Device, timings) != rhi::RasterStatus::Ready)
        {
            continue;
        }
        timingsOrNull->Count = math::Max(timingsOrNull->Count, timings.Count);
        timingsOrNull->FrameCount += 1;
        for (usize pass = 0; pass < timings.Count; ++pass)
        {
            timingsOrNull->Passes[pass] = timings.Passes[pass];
            if (timings.Passes[pass].Timing.State == rhi::GpuTimingState::Available)
            {
                timingsOrNull->Nanoseconds[pass] +=
                    static_cast<float64>(timings.Passes[pass].Timing.DurationNanoseconds);
            }
        }
    }
    for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
    {
        ReadExport(inoutGraph.Graph, fixture, exports[output], {}, outPixels[output]);
        // Invalid hit records, exhausted budgets and failed line queries would show magenta.
        REQUIRE(CountFailurePixels(outPixels[output]) == 0);
    }
}

/// Move the Cornell block's top far behind the camera, leaving no occluder between any room surface
/// and the light.
void RemoveCornellBlock(CornellBox& inoutRoom)
{
    constexpr float32 BEHIND_CAMERA_WORLD = 6;
    for (usize corner = CORNELL_VERTEX_COUNT - CORNELL_QUAD_CORNERS; corner < CORNELL_VERTEX_COUNT; ++corner)
    {
        inoutRoom.Positions[corner].Z += BEHIND_CAMERA_WORLD;
    }
}

/// Mean squared error of decoded linear radiance against a reference, over the masked pixels only.
float64
ComputeMaskedMeanSquaredError(const Array<uint8>& pixels, const Array<uint8>& reference, const Array<bool>& mask)
{
    REQUIRE(pixels.GetSize() == reference.GetSize());
    REQUIRE(mask.GetSize() * 4 == pixels.GetSize());
    float64 sum = 0;
    usize count = 0;
    for (usize pixel = 0; pixel < mask.GetSize(); ++pixel)
    {
        if (mask[pixel] == false)
        {
            continue;
        }
        for (usize channel = 0; channel < 3; ++channel)
        {
            const float64 difference = static_cast<float64>(DecodeToneMapped(pixels[pixel * 4 + channel])) -
                                       static_cast<float64>(DecodeToneMapped(reference[pixel * 4 + channel]));
            sum += difference * difference;
            ++count;
        }
    }
    REQUIRE(count > 0);
    return sum / static_cast<float64>(count);
}

/// The three outputs and the Veach and Guibas light-sampling image estimate one integral.
void CheckPointLineOutputsAgree(const GraphGpuFixture& fixture,
                                const PackageLocation& location,
                                const CornellBox& room,
                                StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>& outPixels)
{
    PreparedGraph graph(fixture, location, room, 1);
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
    constexpr usize FRAME_COUNT = 256;
    RenderPointLineOutputs(graph, fixture, FRAME_COUNT, outPixels);
    PreparedGraph veach(
        fixture,
        {LUDUS_RG3_VEACH_GUIBAS_MIS_TRIANGLE_LOOP_DIRECTORY, "rg2_veach_guibas_mis_triangle_loop.lurgrt"},
        room,
        1);
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> veachPixels;
    RenderVeachGuibasOutputs(veach, fixture, FRAME_COUNT, veachPixels);
    const math::Vector3 mis = ComputeMeanRadiance(outPixels[POINT_LINE_MIS]);
    const math::Vector3 lines = ComputeMeanRadiance(outPixels[POINT_LINE_LINE_SAMPLING]);
    const math::Vector3 points = ComputeMeanRadiance(outPixels[POINT_LINE_POINT_SAMPLING]);
    const math::Vector3 lightSampling = ComputeMeanRadiance(veachPixels[VEACH_GUIBAS_LIGHT_SAMPLING]);
    WARN("MIS mean=" << mis.X << ',' << mis.Y << ',' << mis.Z << ", line sampling mean=" << lines.X << ',' << lines.Y
                     << ',' << lines.Z << ", point sampling mean=" << points.X << ',' << points.Y << ',' << points.Z
                     << ", Veach and Guibas light sampling mean=" << lightSampling.X << ',' << lightSampling.Y << ','
                     << lightSampling.Z);
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(points.X > MINIMUM_MEAN_RADIANCE);
    // Estimates of one integral, compared after decoding the tone-mapped running means, at 256
    // samples per pixel as for the MIS template's same-integral check.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CheckMeansAgree(mis, points, RELATIVE_MEAN_TOLERANCE);
    CheckMeansAgree(lines, points, RELATIVE_MEAN_TOLERANCE);
    CheckMeansAgree(points, lightSampling, RELATIVE_MEAN_TOLERANCE);
}
} // namespace

TEST_CASE("Point-and-line MIS weights sum to one and an unoccluded line density equals the area density",
          "[render-graph][gpu][point-line][mis]")
{
    GraphGpuFixture fixture(false, false);
    PackageLocation location{LUDUS_RG3_POINT_LINE_DENSITIES_BALANCE_DIRECTORY,
                             "rg2_point_line_densities_balance.lurgrt"};
    SECTION("balance") {}
    SECTION("power")
    {
        location = {LUDUS_RG3_POINT_LINE_DENSITIES_POWER_DIRECTORY, "rg2_point_line_densities_power.lurgrt"};
    }
    CornellBox room;
    RemoveCornellBlock(room);
    PreparedGraph graph(fixture, location, room, 1);
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
    Array<uint8> pixels;
    RenderExport(graph.Graph, fixture, graph.GetOnlyExport(), {}, pixels);
    REQUIRE(CountFailurePixels(pixels) == 0);

    // Over every triple of densities from zero through 1e-20 to 1e12, including equal ones, the three
    // strategies' weights sum to one, or to zero when no strategy has a positive density.
    // Float rounding of three quotients (and of pow under the power heuristic) stays below this.
    constexpr float64 WEIGHT_SUM_TOLERANCE = 2e-6;
    float64 largestSumError = 0;
    for (usize row = 0; row < POINT_LINE_WEIGHT_ROW_COUNT; ++row)
    {
        for (usize column = 0; column < POINT_LINE_DENSITY_COUNT * POINT_LINE_DENSITY_COUNT; ++column)
        {
            largestSumError = math::Max(largestSumError, DecodeLineFixed(pixels, column, row) / POINT_LINE_ERROR_SCALE);
        }
    }
    // Delta light (both line strategies propose it with one probability, BSDF sampling never), the
    // only strategy, a strategy that did not propose the sample, and three equal densities.
    constexpr usize SINGLE_WEIGHT_COUNT = 4;
    constexpr StaticArray<float64, SINGLE_WEIGHT_COUNT> SINGLE_WEIGHTS{{.5, 1, 0, 1.0 / 3.0}};
    constexpr float64 WEIGHT_TOLERANCE = 1e-6;
    float64 largestWeightError = 0;
    for (usize column = 0; column < SINGLE_WEIGHTS.GetSize(); ++column)
    {
        largestWeightError = math::Max(
            largestWeightError,
            math::Abs(DecodeLineFixed(pixels, column, POINT_LINE_SINGLE_WEIGHT_ROW) - SINGLE_WEIGHTS[column]));
    }

    // With no occluder, the chord through any light point is wholly visible, so both line strategies'
    // densities at that point equal EvaluateLightPdfSolidAngle (design D6 step 6).
    constexpr float64 DENSITY_RELATIVE_TOLERANCE = 1e-5;
    constexpr usize LINE_DIRECTION_COUNT = 2;
    StaticArray<usize, LINE_DIRECTION_COUNT> evaluatedPixels{};
    StaticArray<float64, LINE_DIRECTION_COUNT> largestDensityError{};
    for (usize row = POINT_LINE_DENSITY_FIRST_ROW; row < HEIGHT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            const float64 value = DecodeLineFixed(pixels, column, row);
            if (value == POINT_LINE_SKIPPED)
            {
                continue;
            }
            const usize direction = column % LINE_DIRECTION_COUNT;
            evaluatedPixels[direction] += 1;
            largestDensityError[direction] = math::Max(largestDensityError[direction], value / POINT_LINE_ERROR_SCALE);
        }
    }
    WARN("largest weight-sum error=" << largestSumError << ", largest single-weight error=" << largestWeightError
                                     << ", U density pixels=" << evaluatedPixels[0] << " largest relative error="
                                     << largestDensityError[0] << ", V density pixels=" << evaluatedPixels[1]
                                     << " largest relative error=" << largestDensityError[1]);
    CHECK(largestSumError <= WEIGHT_SUM_TOLERANCE);
    CHECK(largestWeightError <= WEIGHT_TOLERANCE);
    // Most of the image is room surface; the light and the open front are skipped.
    const usize minimumEvaluated = static_cast<usize>(WIDTH) * (HEIGHT - POINT_LINE_DENSITY_FIRST_ROW) / 4;
    CHECK(evaluatedPixels[0] > minimumEvaluated);
    CHECK(evaluatedPixels[1] > minimumEvaluated);
    CHECK(largestDensityError[0] <= DENSITY_RELATIVE_TOLERANCE);
    CHECK(largestDensityError[1] <= DENSITY_RELATIVE_TOLERANCE);

    // Chords through a light triangle's vertices (design D6, section 5.1). IsSceneEmitterChordQueryable rejects
    // the zero-length chord along the first edge through vertex 2, and any other vertex chord that
    // rounding leaves shorter than SCENE_UNIT_TOLERANCE. Such a chord latched a shader failure,
    // which the failure-pixel check above would now catch. On Sponza, the area point at vertex 0
    // did this across an acute angle. A rejected chord's density is zero.
    constexpr float64 CHORD_FLAG_TOLERANCE = 1e-6;
    usize degenerateChords = 0;
    for (usize chordCase = 0; chordCase < POINT_LINE_VERTEX_CHORD_CASES; ++chordCase)
    {
        const float64 flag = DecodeLineFixed(pixels, chordCase * 2, POINT_LINE_VERTEX_CHORD_ROW);
        const float64 density = DecodeLineFixed(pixels, chordCase * 2 + 1, POINT_LINE_VERTEX_CHORD_ROW);
        const bool isDegenerate = math::Abs(flag - POINT_LINE_DEGENERATE_CHORD) <= CHORD_FLAG_TOLERANCE;
        INFO("vertex chord case " << chordCase << ": flag " << flag << ", density flag " << density);
        CHECK((isDegenerate == true || math::Abs(flag - POINT_LINE_QUERYABLE_CHORD) <= CHORD_FLAG_TOLERANCE));
        CHECK((density == 0 || math::Abs(density - POINT_LINE_POSITIVE_DENSITY) <= CHORD_FLAG_TOLERANCE));
        if (isDegenerate == true)
        {
            CHECK(density == 0);
        }
        CHECK((chordCase != POINT_LINE_U_VERTEX_2_CHORD || isDegenerate == true));
        degenerateChords += isDegenerate == true ? 1 : 0;
    }
    WARN(degenerateChords << " of " << POINT_LINE_VERTEX_CHORD_CASES << " vertex chords rejected");
}

TEST_CASE("The point-and-line MIS template's three outputs estimate one integral under both heuristics",
          "[render-graph][gpu][point-line][template]")
{
    GraphGpuFixture fixture(false, false);
    PackageLocation location{LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY,
                             "rg2_salesin_jarosz_lines_template.lurgrt"};
    // The Cornell room: the block top casts a penumbra from the two-triangle quad light.
    CornellBox room;
    SECTION("balance (default)")
    {
        PreparedGraph graph(fixture, location, room, 1);
        CheckSameStage(
            graph.Programs.RayCompute,
            packages::rg2_salesin_jarosz_lines_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                      shaders::renderer_composite::Fragment())
                .RayCompute);
        REQUIRE(graph.Programs.HasPersistentRayBuffers == true);
        // Every pass is a triangle loop: a compute ray-tracing package with no native ray requirement.
        REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
        for (usize pass = 0; pass < graph.Plan.Passes.GetSize(); ++pass)
        {
            INFO("pass " << pass);
            CHECK(graph.Plan.Passes[pass].Program == format::Technique::RayTracing);
            CHECK((graph.Plan.Passes[pass].AccumulationSamples > 0) == (pass >= POINT_LINE_FIRST_SHADE_PASS));
        }
    }
    SECTION("power")
    {
        location = {LUDUS_RG3_SALESIN_JAROSZ_LINES_POWER_DIRECTORY, "rg2_salesin_jarosz_lines_power.lurgrt"};
    }
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> pixels;
    CheckPointLineOutputsAgree(fixture, location, room, pixels);
}

TEST_CASE("An analytic point light and a constant environment take the point fallback in every point-and-line output",
          "[render-graph][gpu][point-line][template]")
{
    // An analytic point light and a constant environment through the open front, with the ceiling
    // light's emission removed: each line strategy proposes them with the point proposal (design D6).
    GraphGpuFixture fixture(false, false);
    PackageLocation location{LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY,
                             "rg2_salesin_jarosz_lines_template.lurgrt"};
    SECTION("balance (default)") {}
    SECTION("power")
    {
        location = {LUDUS_RG3_SALESIN_JAROSZ_LINES_POWER_DIRECTORY, "rg2_salesin_jarosz_lines_power.lurgrt"};
    }
    CornellBox room;
    room.Materials[CORNELL_LIGHT].Emission = {0, 0, 0};
    StaticArray<renderer::DirectLight, 1> lights{};
    lights[0].SourceId = 1;
    lights[0].Kind = renderer::LightKind::Point;
    lights[0].Position = {0, .6F, .2F};
    constexpr float32 POINT_INTENSITY = 2;
    lights[0].Intensity = POINT_INTENSITY;
    room.Inputs.Lights = {lights.GetData(), lights.GetSize()};
    constexpr float32 SKY_RADIANCE = .5F;
    room.Inputs.Environment = {SKY_RADIANCE, SKY_RADIANCE, SKY_RADIANCE};
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> pixels;
    CheckPointLineOutputsAgree(fixture, location, room, pixels);
}

TEST_CASE("After 16 samples per pixel point-and-line MIS has less penumbra error than point sampling",
          "[render-graph][gpu][point-line][template][mis]")
{
    GraphGpuFixture fixture(true, false);
    CornellBox room;
    // The penumbra: pixels below eye height (the floor and lower walls, where the block's shadow falls)
    // whose mean visible chord fraction, from the line-sampling template, lies strictly between umbra
    // (0) and full light (1). The light and ceiling project above eye height: pixels at the light's edge
    // mix emission with the dark ceiling, and one tone-mapped byte there decodes to a large radiance.
    // The graph is released before the template's two graphs are prepared: the device holds two at once.
    Array<uint8> fractionPixels;
    {
        PreparedGraph fraction(fixture,
                               {LUDUS_RG3_LINE_SAMPLING_TEMPLATE_DIRECTORY, "rg2_line_sampling_template.lurgrt"},
                               room,
                               1);
        constexpr usize FRACTION_FRAME_COUNT = 256;
        for (usize frame = 0; frame < FRACTION_FRAME_COUNT; ++frame)
        {
            RenderFrame(fraction.Graph, fixture);
        }
        const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> fractionExports = GetLineSamplingExports(fraction.Plan);
        ReadExport(fraction.Graph, fixture, fractionExports[LINE_SAMPLING_VISIBLE_FRACTION], {}, fractionPixels);
    }
    Array<bool> penumbra;
    REQUIRE(penumbra.TryResize(fractionPixels.GetSize() / 4) == true);
    constexpr float32 PENUMBRA_LOWEST_FRACTION = .1F;
    constexpr float32 PENUMBRA_HIGHEST_FRACTION = .9F;
    usize penumbraPixels = 0;
    for (usize pixel = 0; pixel < penumbra.GetSize(); ++pixel)
    {
        const float32 visible = DecodeToneMapped(fractionPixels[pixel * 4]);
        penumbra[pixel] =
            pixel / WIDTH >= HEIGHT / 2 && visible > PENUMBRA_LOWEST_FRACTION && visible < PENUMBRA_HIGHEST_FRACTION;
        penumbraPixels += penumbra[pixel] == true ? 1 : 0;
    }
    constexpr usize MINIMUM_PENUMBRA_PIXELS = 32;
    REQUIRE(penumbraPixels >= MINIMUM_PENUMBRA_PIXELS);

    const PackageLocation location{LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY,
                                   "rg2_salesin_jarosz_lines_template.lurgrt"};
    PreparedGraph graph(fixture, location, room, 1);
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> pixels;
    PassTimings timings;
    RenderPointLineOutputs(graph, fixture, LOW_FRAME_COUNT, pixels, &timings);
    // An independently seeded reference: another graph instance whose scene revision reseeds sampling.
    constexpr uint64 REFERENCE_REVISION = 2;
    PreparedGraph referenceGraph(fixture, location, room, REFERENCE_REVISION);
    constexpr usize REFERENCE_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> reference;
    RenderPointLineOutputs(referenceGraph, fixture, REFERENCE_FRAME_COUNT, reference);
    const float64 misError = ComputeMaskedMeanSquaredError(pixels[POINT_LINE_MIS], reference[POINT_LINE_MIS], penumbra);
    const float64 lineError =
        ComputeMaskedMeanSquaredError(pixels[POINT_LINE_LINE_SAMPLING], reference[POINT_LINE_MIS], penumbra);
    const float64 pointError =
        ComputeMaskedMeanSquaredError(pixels[POINT_LINE_POINT_SAMPLING], reference[POINT_LINE_MIS], penumbra);
    WARN("point-and-line penumbra (" << penumbraPixels << " pixels) mean squared error at " << LOW_FRAME_COUNT
                                     << " samples: MIS=" << misError << ", line sampling=" << lineError
                                     << ", point sampling=" << pointError);
    // Equal samples, not equal time: line samples cost line queries, so the mean GPU time of every timed
    // operation is reported beside the errors and supports no speed claim.
    constexpr float64 NANOSECONDS_PER_MILLISECOND = 1'000'000;
    REQUIRE(timings.FrameCount > 0);
    for (usize pass = 0; pass < timings.Count; ++pass)
    {
        const rhi::GpuPassTiming& timing = timings.Passes[pass];
        WARN("mean GPU ms per frame over "
             << timings.FrameCount << " frames: " << timing.Scope.Name.GetData() << " operation "
             << timing.ScopePassIndex << " (kind " << static_cast<uint32>(timing.Kind) << ")="
             << timings.Nanoseconds[pass] / static_cast<float64>(timings.FrameCount) / NANOSECONDS_PER_MILLISECOND);
    }
    CHECK(misError < pointError);
}

TEST_CASE("The point-and-line MIS template accumulates byte-identical images with the BVH and the line scan",
          "[render-graph][gpu][point-line][template][line-bvh]")
{
    // As for the line-sampling template: the line-scan package differs only in
    // scene_interface.line_traversal "TriangleLoop" (point-line PL3), so all three outputs, including
    // the BSDF and point samples that share their passes with line queries, must match byte for byte.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    const StaticArray<PackageLocation, 2> locations{{
        {LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY, "rg2_salesin_jarosz_lines_template.lurgrt"},
        {LUDUS_RG3_SALESIN_JAROSZ_LINES_LINE_SCAN_DIRECTORY, "rg2_salesin_jarosz_lines_line_scan.lurgrt"},
    }};
    constexpr usize SINGLE_FRAME_COUNT = 1;
    constexpr usize FRAME_COUNT = 64;
    StaticArray<StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>, 2> first;
    StaticArray<StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>, 2> last;
    for (usize traversal = 0; traversal < locations.GetSize(); ++traversal)
    {
        PreparedGraph graph(fixture, locations[traversal], room, 1);
        REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
        RenderPointLineOutputs(graph, fixture, SINGLE_FRAME_COUNT, first[traversal]);
        RenderPointLineOutputs(graph, fixture, FRAME_COUNT - SINGLE_FRAME_COUNT, last[traversal]);
    }
    for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
    {
        INFO("output " << output);
        CHECK(CountDifferingPixels(first[0][output], first[1][output], 0) == 0);
        CHECK(CountDifferingPixels(last[0][output], last[1][output], 0) == 0);
    }
}

TEST_CASE("Measure point-and-line MIS against point sampling in the penumbra at equal GPU time",
          "[.point-line-performance]")
{
    // A measurement for point-line PL3, not an acceptance threshold: GPU time varies with machine load.
    // Each estimator alone needs the primary pass and its own shading pass per sample, so point
    // sampling receives round(colorFrames * (primary + shade) / (primary + shadePoints)) samples, and
    // both are compared with the independently seeded 1024-sample reference over the PL2 penumbra.
    GraphGpuFixture fixture(true, false);
    CornellBox room;
    Array<uint8> fractionPixels;
    {
        PreparedGraph fraction(fixture,
                               {LUDUS_RG3_LINE_SAMPLING_TEMPLATE_DIRECTORY, "rg2_line_sampling_template.lurgrt"},
                               room,
                               1);
        constexpr usize FRACTION_FRAME_COUNT = 256;
        for (usize frame = 0; frame < FRACTION_FRAME_COUNT; ++frame)
        {
            RenderFrame(fraction.Graph, fixture);
        }
        const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> fractionExports = GetLineSamplingExports(fraction.Plan);
        ReadExport(fraction.Graph, fixture, fractionExports[LINE_SAMPLING_VISIBLE_FRACTION], {}, fractionPixels);
    }
    Array<bool> penumbra;
    REQUIRE(penumbra.TryResize(fractionPixels.GetSize() / 4) == true);
    constexpr float32 PENUMBRA_LOWEST_FRACTION = .1F;
    constexpr float32 PENUMBRA_HIGHEST_FRACTION = .9F;
    usize penumbraPixels = 0;
    for (usize pixel = 0; pixel < penumbra.GetSize(); ++pixel)
    {
        const float32 visible = DecodeToneMapped(fractionPixels[pixel * 4]);
        penumbra[pixel] =
            pixel / WIDTH >= HEIGHT / 2 && visible > PENUMBRA_LOWEST_FRACTION && visible < PENUMBRA_HIGHEST_FRACTION;
        penumbraPixels += penumbra[pixel] == true ? 1 : 0;
    }
    constexpr usize MINIMUM_PENUMBRA_PIXELS = 32;
    REQUIRE(penumbraPixels >= MINIMUM_PENUMBRA_PIXELS);

    const PackageLocation location{LUDUS_RG3_SALESIN_JAROSZ_LINES_TEMPLATE_DIRECTORY,
                                   "rg2_salesin_jarosz_lines_template.lurgrt"};
    // Mean GPU time per frame of each pass. The ordered sequence is one timing scope whose Compute
    // operations are its passes in plan order; its Raster operations write the color targets.
    constexpr usize TIMING_FRAME_COUNT = 64;
    constexpr usize PASS_COUNT = POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_OUTPUT_COUNT;
    const StaticArray<PackageLocation, 2> timedLocations{{
        location,
        {LUDUS_RG3_SALESIN_JAROSZ_LINES_LINE_SCAN_DIRECTORY, "rg2_salesin_jarosz_lines_line_scan.lurgrt"},
    }};
    StaticArray<StaticArray<float64, PASS_COUNT>, 2> traversalNanoseconds{};
    for (usize traversal = 0; traversal < timedLocations.GetSize(); ++traversal)
    {
        PreparedGraph timed(fixture, timedLocations[traversal], room, 1);
        StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> ignored;
        PassTimings timings;
        RenderPointLineOutputs(timed, fixture, TIMING_FRAME_COUNT, ignored, &timings);
        REQUIRE(timings.FrameCount > 0);
        usize computePass = 0;
        for (usize pass = 0; pass < timings.Count; ++pass)
        {
            if (timings.Passes[pass].Kind != rhi::GpuPassKind::Compute)
            {
                continue;
            }
            REQUIRE(computePass < PASS_COUNT);
            traversalNanoseconds[traversal][computePass] =
                timings.Nanoseconds[pass] / static_cast<float64>(timings.FrameCount);
            WARN((traversal == 0 ? "BVH" : "scan")
                 << " pass " << computePass << " mean GPU ns per frame over " << timings.FrameCount
                 << " frames: " << traversalNanoseconds[traversal][computePass]);
            computePass += 1;
        }
        REQUIRE(computePass == PASS_COUNT);
    }
    const StaticArray<float64, PASS_COUNT>& passNanoseconds = traversalNanoseconds[0];
    const float64 primary = passNanoseconds[0];
    const float64 colorCost = primary + passNanoseconds[POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_MIS];
    const float64 pointCost = primary + passNanoseconds[POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_POINT_SAMPLING];
    REQUIRE(colorCost > 0);
    REQUIRE(pointCost > 0);
    constexpr usize COLOR_FRAME_COUNT = 16;
    constexpr float64 MAXIMUM_POINT_FRAMES = 1024;
    const usize pointFrameCount = static_cast<usize>(
        math::Min(MAXIMUM_POINT_FRAMES,
                  math::Max(1.0, static_cast<float64>(COLOR_FRAME_COUNT) * colorCost / pointCost + .5)));
    // One run: the running means after the fewer frames, then after the more.
    const usize fewerFrameCount = math::Min(COLOR_FRAME_COUNT, pointFrameCount);
    const usize moreFrameCount = math::Max(COLOR_FRAME_COUNT, pointFrameCount);
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> atFewerFrames;
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> atMoreFrames;
    {
        PreparedGraph graph(fixture, location, room, 1);
        RenderPointLineOutputs(graph, fixture, fewerFrameCount, atFewerFrames);
        RenderPointLineOutputs(graph, fixture, moreFrameCount - fewerFrameCount, atMoreFrames);
    }
    const StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>& atColorFrames =
        COLOR_FRAME_COUNT == fewerFrameCount ? atFewerFrames : atMoreFrames;
    const StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>& atPointFrames =
        pointFrameCount == moreFrameCount ? atMoreFrames : atFewerFrames;
    StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> reference;
    {
        constexpr uint64 REFERENCE_REVISION = 2;
        PreparedGraph referenceGraph(fixture, location, room, REFERENCE_REVISION);
        constexpr usize REFERENCE_FRAME_COUNT = 1024;
        RenderPointLineOutputs(referenceGraph, fixture, REFERENCE_FRAME_COUNT, reference);
    }
    const float64 misError =
        ComputeMaskedMeanSquaredError(atColorFrames[POINT_LINE_MIS], reference[POINT_LINE_MIS], penumbra);
    const float64 pointError =
        ComputeMaskedMeanSquaredError(atPointFrames[POINT_LINE_POINT_SAMPLING], reference[POINT_LINE_MIS], penumbra);
    const float64 equalSamplePointError =
        ComputeMaskedMeanSquaredError(atColorFrames[POINT_LINE_POINT_SAMPLING], reference[POINT_LINE_MIS], penumbra);
    WARN("equal GPU time over " << penumbraPixels << " penumbra pixels: primary " << primary << " ns, MIS sample "
                                << colorCost << " ns, point sample " << pointCost << " ns; MIS at " << COLOR_FRAME_COUNT
                                << " samples MSE=" << misError << ", point sampling at " << pointFrameCount
                                << " samples MSE=" << pointError << " (at " << COLOR_FRAME_COUNT << " samples "
                                << equalSamplePointError << ")");
}

TEST_CASE("Measure point-and-line MIS against point sampling in a large scene's penumbra at equal GPU time",
          "[.point-line-large-scene-performance]")
{
    // A point-line measurement after PL3, not an acceptance threshold: GPU time varies with machine load
    // and clock state. PL3's equal-time comparison ([.point-line-performance]) on the scene of the line
    // traversal measurement, which LUDUS_LINE_TRAVERSAL_SCENE names, lit by a 6 m square light so that
    // its occluders cast wide penumbrae. Both templates run with every ray pass on ComputeBvh. The
    // penumbra is PL2's: pixels below eye height whose mean visible chord fraction, from the
    // line-sampling template, lies strictly between 0.1 and 0.9. The rest of the lower half is reported
    // separately. For each color budget, point sampling receives
    // round(colorFrames * (primary + shade) / (primary + shadePoints)) samples.
    const char* pathOrNull = std::getenv("LUDUS_LINE_TRAVERSAL_SCENE");
    if (pathOrNull == nullptr)
    {
        SKIP("Set LUDUS_LINE_TRAVERSAL_SCENE to an exported scene, for example Intel Sponza.");
    }
    constexpr float32 LIGHT_HALF_WIDTH_WORLD = 3;
    const LargeLineScene scene(pathOrNull, LIGHT_HALF_WIDTH_WORLD);
    // The Editor viewport's device budget, as in the line traversal measurement.
    constexpr uint64 EDITOR_RESOURCE_BYTES = uint64{2} * 1024 * 1024 * 1024;
    GraphGpuFixture fixture(true, false, EDITOR_RESOURCE_BYTES);
    // The graph is released before the template's graphs are prepared: the device holds two at once.
    Array<uint8> fractionPixels;
    {
        PreparedGraph fraction(fixture,
                               {LUDUS_RG3_LINE_SAMPLING_COMPUTE_BVH_DIRECTORY, "rg2_line_sampling_compute_bvh.lurgrt"},
                               scene,
                               1);
        REQUIRE(renderer::RequiresHardwareRayTracing(fraction.Plan) == false);
        constexpr usize FRACTION_FRAME_COUNT = 256;
        for (usize frame = 0; frame < FRACTION_FRAME_COUNT; ++frame)
        {
            RenderFrame(fraction.Graph, fixture);
        }
        const StaticArray<uint32, LINE_SAMPLING_OUTPUT_COUNT> fractionExports = GetLineSamplingExports(fraction.Plan);
        ReadExport(fraction.Graph, fixture, fractionExports[LINE_SAMPLING_VISIBLE_FRACTION], {}, fractionPixels);
    }
    constexpr usize MASK_COUNT = 2;
    constexpr usize PENUMBRA = 0;
    constexpr usize OUTSIDE_PENUMBRA = 1;
    const StaticArray<const char*, MASK_COUNT> maskNames{{"penumbra", "outside the penumbra"}};
    StaticArray<Array<bool>, MASK_COUNT> masks;
    StaticArray<usize, MASK_COUNT> maskPixels{};
    for (usize mask = 0; mask < MASK_COUNT; ++mask)
    {
        REQUIRE(masks[mask].TryResize(fractionPixels.GetSize() / 4) == true);
    }
    constexpr float32 PENUMBRA_LOWEST_FRACTION = .1F;
    constexpr float32 PENUMBRA_HIGHEST_FRACTION = .9F;
    for (usize pixel = 0; pixel < masks[PENUMBRA].GetSize(); ++pixel)
    {
        const float32 visible = DecodeToneMapped(fractionPixels[pixel * 4]);
        const bool isBelowEye = pixel / WIDTH >= HEIGHT / 2;
        const bool isPenumbra = visible > PENUMBRA_LOWEST_FRACTION && visible < PENUMBRA_HIGHEST_FRACTION;
        // A visible fraction showing the error color says nothing about the penumbra.
        const bool isFailure = fractionPixels[pixel * 4] == 255 && fractionPixels[pixel * 4 + 1] == 0 &&
                               fractionPixels[pixel * 4 + 2] == 255;
        masks[PENUMBRA][pixel] = isBelowEye == true && isFailure == false && isPenumbra == true;
        masks[OUTSIDE_PENUMBRA][pixel] = isBelowEye == true && isFailure == false && isPenumbra == false;
        for (usize mask = 0; mask < MASK_COUNT; ++mask)
        {
            maskPixels[mask] += masks[mask][pixel] == true ? 1 : 0;
        }
    }
    constexpr usize MINIMUM_PENUMBRA_PIXELS = 32;
    REQUIRE(maskPixels[PENUMBRA] >= MINIMUM_PENUMBRA_PIXELS);
    REQUIRE(maskPixels[OUTSIDE_PENUMBRA] > 0);
    WARN(maskPixels[PENUMBRA] << " penumbra pixels and " << maskPixels[OUTSIDE_PENUMBRA]
                              << " other pixels below eye height, of " << WIDTH * HEIGHT << "; "
                              << CountFailurePixels(fractionPixels) << " visible fraction failure pixels");

    const PackageLocation location{LUDUS_RG3_SALESIN_JAROSZ_LINES_COMPUTE_BVH_DIRECTORY,
                                   "rg2_salesin_jarosz_lines_compute_bvh.lurgrt"};
    // Mean GPU time per frame of each pass: the ordered sequence's Compute operations in plan order.
    constexpr usize TIMING_FRAME_COUNT = 64;
    constexpr usize PASS_COUNT = POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_OUTPUT_COUNT;
    StaticArray<float64, PASS_COUNT> passNanoseconds{};
    {
        PreparedGraph timed(fixture, location, scene, 1);
        REQUIRE(renderer::RequiresHardwareRayTracing(timed.Plan) == false);
        StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> ignored;
        PassTimings timings;
        RenderPointLineOutputs(timed, fixture, TIMING_FRAME_COUNT, ignored, &timings);
        REQUIRE(timings.FrameCount > 0);
        usize computePass = 0;
        for (usize pass = 0; pass < timings.Count; ++pass)
        {
            if (timings.Passes[pass].Kind != rhi::GpuPassKind::Compute)
            {
                continue;
            }
            REQUIRE(computePass < PASS_COUNT);
            passNanoseconds[computePass] = timings.Nanoseconds[pass] / static_cast<float64>(timings.FrameCount);
            WARN("pass " << computePass << " mean GPU ns per frame over " << timings.FrameCount
                         << " frames: " << passNanoseconds[computePass]);
            computePass += 1;
        }
        REQUIRE(computePass == PASS_COUNT);
    }
    const float64 primary = passNanoseconds[0];
    const float64 colorCost = primary + passNanoseconds[POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_MIS];
    const float64 pointCost = primary + passNanoseconds[POINT_LINE_FIRST_SHADE_PASS + POINT_LINE_POINT_SAMPLING];
    REQUIRE(colorCost > 0);
    REQUIRE(pointCost > 0);
    WARN("GPU ns per sample: primary " << primary << ", color (primary + shade) " << colorCost
                                       << ", pointSampling (primary + shadePoints) " << pointCost << ", ratio "
                                       << colorCost / pointCost);

    // A failed sample shows the error color in its output. At this scale a few pixels can fail over
    // thousands of samples, so failures are counted per output and their pixels leave both masks
    // instead of ending the measurement.
    const auto renderOutputs = [&fixture](PreparedGraph& inoutGraph,
                                          usize frameCount,
                                          StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>& outPixels) {
        const StaticArray<uint32, POINT_LINE_OUTPUT_COUNT> exports = GetPointLineExports(inoutGraph.Plan);
        for (usize frame = 0; frame < frameCount; ++frame)
        {
            RenderFrame(inoutGraph.Graph, fixture);
        }
        for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
        {
            ReadExport(inoutGraph.Graph, fixture, exports[output], {}, outPixels[output]);
        }
    };

    // Two color budgets, each with its equal-time point budget, read from one run in increasing order.
    constexpr usize BUDGET_COUNT = 2;
    const StaticArray<usize, BUDGET_COUNT> colorFrameCounts{{16, 64}};
    StaticArray<usize, BUDGET_COUNT> pointFrameCounts{};
    constexpr float64 MAXIMUM_POINT_FRAMES = 4096;
    constexpr usize CHECKPOINT_COUNT = 2 * BUDGET_COUNT;
    StaticArray<usize, CHECKPOINT_COUNT> checkpoints{};
    for (usize budget = 0; budget < BUDGET_COUNT; ++budget)
    {
        pointFrameCounts[budget] = static_cast<usize>(
            math::Min(MAXIMUM_POINT_FRAMES,
                      math::Max(1.0, static_cast<float64>(colorFrameCounts[budget]) * colorCost / pointCost + .5)));
        checkpoints[budget * 2] = colorFrameCounts[budget];
        checkpoints[budget * 2 + 1] = pointFrameCounts[budget];
    }
    Sort(checkpoints.GetData(), checkpoints.GetSize(), [](usize left, usize right) noexcept { return left < right; });
    StaticArray<StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT>, CHECKPOINT_COUNT> atCheckpoints;
    {
        PreparedGraph graph(fixture, location, scene, 1);
        usize renderedFrames = 0;
        for (usize checkpoint = 0; checkpoint < CHECKPOINT_COUNT; ++checkpoint)
        {
            // A repeated frame count renders no frame and reads the same running means again.
            renderOutputs(graph, checkpoints[checkpoint] - renderedFrames, atCheckpoints[checkpoint]);
            renderedFrames = checkpoints[checkpoint];
        }
    }
    const auto getOutputsAt = [&checkpoints, &atCheckpoints](usize frameCount) {
        usize found = 0;
        while (checkpoints[found] != frameCount)
        {
            ++found;
            REQUIRE(found < CHECKPOINT_COUNT);
        }
        return &atCheckpoints[found];
    };

    // The reference: the mean decoded color of independently seeded graph instances, whose scene
    // revisions reseed sampling. A ray pass stops accumulating at MAX_ACCUMULATION_SAMPLES, so each
    // instance contributes that many samples. The spread between instances estimates the noise that
    // the reference adds to every error below: the sample variance over REFERENCE_COUNT.
    constexpr usize REFERENCE_COUNT = 8;
    constexpr uint64 FIRST_REFERENCE_REVISION = 2;
    constexpr usize REFERENCE_FRAME_COUNT = format::MAX_ACCUMULATION_SAMPLES;
    const usize valueCount = masks[PENUMBRA].GetSize() * 3;
    Array<float64> referenceSum;
    Array<float64> referenceSquareSum;
    REQUIRE(referenceSum.TryResize(valueCount) == true);
    REQUIRE(referenceSquareSum.TryResize(valueCount) == true);
    for (usize value = 0; value < valueCount; ++value)
    {
        referenceSum[value] = 0;
        referenceSquareSum[value] = 0;
    }
    const StaticArray<const char*, POINT_LINE_OUTPUT_COUNT> outputNames{{"color", "lineSampling", "pointSampling"}};
    StaticArray<usize, POINT_LINE_OUTPUT_COUNT> referenceFailurePixels{};
    const auto removeFailurePixels = [&masks](const Array<uint8>& pixels) {
        for (usize pixel = 0; pixel < masks[PENUMBRA].GetSize(); ++pixel)
        {
            const bool isFailure =
                pixels[pixel * 4] == 255 && pixels[pixel * 4 + 1] == 0 && pixels[pixel * 4 + 2] == 255;
            for (usize mask = 0; mask < MASK_COUNT; ++mask)
            {
                masks[mask][pixel] = masks[mask][pixel] == true && isFailure == false;
            }
        }
    };
    for (usize reference = 0; reference < REFERENCE_COUNT; ++reference)
    {
        StaticArray<Array<uint8>, POINT_LINE_OUTPUT_COUNT> referencePixels;
        {
            PreparedGraph referenceGraph(fixture, location, scene, FIRST_REFERENCE_REVISION + reference);
            renderOutputs(referenceGraph, REFERENCE_FRAME_COUNT, referencePixels);
        }
        for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
        {
            referenceFailurePixels[output] += CountFailurePixels(referencePixels[output]);
        }
        removeFailurePixels(referencePixels[POINT_LINE_MIS]);
        for (usize pixel = 0; pixel < masks[PENUMBRA].GetSize(); ++pixel)
        {
            for (usize channel = 0; channel < 3; ++channel)
            {
                const float64 radiance =
                    static_cast<float64>(DecodeToneMapped(referencePixels[POINT_LINE_MIS][pixel * 4 + channel]));
                referenceSum[pixel * 3 + channel] += radiance;
                referenceSquareSum[pixel * 3 + channel] += radiance * radiance;
            }
        }
    }
    for (usize output = 0; output < POINT_LINE_OUTPUT_COUNT; ++output)
    {
        WARN(outputNames[output] << " failure pixels after " << checkpoints[CHECKPOINT_COUNT - 1]
                                 << " samples: " << CountFailurePixels(atCheckpoints[CHECKPOINT_COUNT - 1][output])
                                 << "; summed over " << REFERENCE_COUNT << " references of " << REFERENCE_FRAME_COUNT
                                 << " samples: " << referenceFailurePixels[output]);
    }
    for (usize checkpoint = 0; checkpoint < CHECKPOINT_COUNT; ++checkpoint)
    {
        removeFailurePixels(atCheckpoints[checkpoint][POINT_LINE_MIS]);
        removeFailurePixels(atCheckpoints[checkpoint][POINT_LINE_POINT_SAMPLING]);
    }
    const auto computeError = [&referenceSum](const Array<uint8>& pixels, const Array<bool>& mask) {
        float64 sum = 0;
        usize count = 0;
        for (usize pixel = 0; pixel < mask.GetSize(); ++pixel)
        {
            for (usize channel = 0; mask[pixel] == true && channel < 3; ++channel)
            {
                const float64 difference = static_cast<float64>(DecodeToneMapped(pixels[pixel * 4 + channel])) -
                                           referenceSum[pixel * 3 + channel] / static_cast<float64>(REFERENCE_COUNT);
                sum += difference * difference;
                ++count;
            }
        }
        REQUIRE(count > 0);
        return sum / static_cast<float64>(count);
    };

    math::Vector3 referenceMean{};
    for (usize pixel = 0; pixel < masks[PENUMBRA].GetSize(); ++pixel)
    {
        referenceMean = referenceMean + math::Vector3{static_cast<float32>(referenceSum[pixel * 3]),
                                                      static_cast<float32>(referenceSum[pixel * 3 + 1]),
                                                      static_cast<float32>(referenceSum[pixel * 3 + 2])} /
                                            static_cast<float32>(REFERENCE_COUNT * masks[PENUMBRA].GetSize());
    }
    WARN("reference color mean " << referenceMean.X << ',' << referenceMean.Y << ',' << referenceMean.Z << " from "
                                 << REFERENCE_COUNT * REFERENCE_FRAME_COUNT << " samples");
    for (usize mask = 0; mask < MASK_COUNT; ++mask)
    {
        usize keptPixels = 0;
        float64 referenceNoise = 0;
        for (usize pixel = 0; pixel < masks[mask].GetSize(); ++pixel)
        {
            if (masks[mask][pixel] == false)
            {
                continue;
            }
            keptPixels += 1;
            for (usize channel = 0; channel < 3; ++channel)
            {
                const float64 mean = referenceSum[pixel * 3 + channel] / static_cast<float64>(REFERENCE_COUNT);
                const float64 variance =
                    (referenceSquareSum[pixel * 3 + channel] - mean * referenceSum[pixel * 3 + channel]) /
                    static_cast<float64>(REFERENCE_COUNT - 1);
                referenceNoise += variance / static_cast<float64>(REFERENCE_COUNT);
            }
        }
        REQUIRE(keptPixels > 0);
        referenceNoise /= static_cast<float64>(keptPixels * 3);
        WARN(maskNames[mask] << " (" << keptPixels << " of " << maskPixels[mask]
                             << " pixels without failures): estimated reference noise " << referenceNoise);
        for (usize budget = 0; budget < BUDGET_COUNT; ++budget)
        {
            const float64 colorError =
                computeError((*getOutputsAt(colorFrameCounts[budget]))[POINT_LINE_MIS], masks[mask]);
            const float64 pointError =
                computeError((*getOutputsAt(pointFrameCounts[budget]))[POINT_LINE_POINT_SAMPLING], masks[mask]);
            const float64 equalSamplePointError =
                computeError((*getOutputsAt(colorFrameCounts[budget]))[POINT_LINE_POINT_SAMPLING], masks[mask]);
            WARN(maskNames[mask] << " at equal GPU time: color at " << colorFrameCounts[budget]
                                 << " samples MSE=" << colorError << ", pointSampling at " << pointFrameCounts[budget]
                                 << " samples MSE=" << pointError << ", point/color MSE ratio "
                                 << pointError / colorError << " (pointSampling at " << colorFrameCounts[budget]
                                 << " samples " << equalSamplePointError << ")");
        }
    }
}

TEST_CASE("ToneMap applies exposure after linear accumulation and can be bypassed",
          "[render-graph][gpu][accumulation][tone-mapping]")
{
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_ordered_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    renderer::RenderGraphPlan plan = packages::rg2_ordered_ray::MakePlan();
    StaticArray<format::Pass, format::MAX_RAY_PASSES> passes{};
    REQUIRE(plan.Passes.GetSize() <= passes.GetSize());
    for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        passes[pass] = plan.Passes[pass];
    }
    constexpr uint32 SAMPLE_LIMIT = 2;
    float32 exposure = 1;
    SECTION("unit exposure") {}
    SECTION("bypass")
    {
        exposure = 0;
    }
    SECTION("double exposure")
    {
        exposure = 2;
    }
    passes[plan.Passes.GetSize() - 1].AccumulationSamples = SAMPLE_LIMIT;
    passes[plan.Passes.GetSize() - 1].ToneMappingExposure = exposure;
    plan.Passes = {passes.GetData(), plan.Passes.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        if (plan.Resources[resource].IsExported == 1)
        {
            output = resource;
        }
    }
    REQUIRE(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const uint8 firstExpected = exposure == 0 ? 255 : exposure == 1 ? 188 : 213;
    const uint8 meanExpected = exposure == 0 ? 255 : exposure == 1 ? 203 : 225;
    CHECK(fixture.Pixels[center] == firstExpected); // Display conversion of linear sample 1.
    CHECK(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == meanExpected); // Exposure scales mean(1, 2) = 1.5, before encoding.
    CHECK(fixture.Pixels[center + 1] == 0);
    CHECK(fixture.Graph.HasPendingSamples() == false);
    ReadGraphFrame(fixture, output);
    CHECK(fixture.Pixels[center] == meanExpected);
    // An accepted camera revision restarts the averaging budget without clearing shared buffers.
    finish(fixture.Graph.Update({},
                                {},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                2,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    CHECK(fixture.Graph.HasPendingSamples() == true);
}

TEST_CASE("OIDN presents stable accumulation after sampling stops", "[render-graph][gpu][accumulation][denoising]")
{
    if (renderer::internal::IsGpuDenoisingAvailable() == false)
    {
        SKIP("This build has no native OIDN adapter");
    }
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_ordered_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    renderer::RenderGraphPlan plan = packages::rg2_ordered_ray::MakePlan();
    StaticArray<format::Pass, format::MAX_RAY_PASSES> passes{};
    REQUIRE(plan.Passes.GetSize() <= passes.GetSize());
    for (usize pass = 0; pass < plan.Passes.GetSize(); ++pass)
    {
        passes[pass] = plan.Passes[pass];
    }
    constexpr uint32 SAMPLE_LIMIT = 2;
    float32 exposure = 1;
    SECTION("unit exposure") {}
    SECTION("bypass")
    {
        exposure = 0;
    }
    SECTION("double exposure")
    {
        exposure = 2;
    }
    passes[plan.Passes.GetSize() - 1].AccumulationSamples = SAMPLE_LIMIT;
    passes[plan.Passes.GetSize() - 1].ToneMappingExposure = exposure;
    passes[plan.Passes.GetSize() - 1].DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    plan.Passes = {passes.GetData(), plan.Passes.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        if (plan.Resources[resource].IsExported == 1)
        {
            output = resource;
        }
    }
    REQUIRE(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
    const uint8 firstFiltered = fixture.Pixels[center];
    CHECK(firstFiltered > 0);
    CHECK(fixture.Pixels[center + 1] <= 2);
    CHECK(fixture.Pixels[center + 2] <= 2);
    CHECK(fixture.Graph.HasPendingSamples() == true);
    ReadGraphFrame(fixture, output);
    const uint8 meanFiltered = fixture.Pixels[center];
    CHECK(meanFiltered > 0);
    CHECK(fixture.Pixels[center + 1] <= 2);
    CHECK(fixture.Graph.HasPendingSamples() == false);
    ReadGraphFrame(fixture, output);
    // The filter may change radiance. Repeated presentation must still start from the raw mean,
    // rather than feed its previous output back into accumulation or denoising.
    CHECK(fixture.Pixels[center] == meanFiltered);
    // An accepted camera revision restarts the averaging budget without clearing shared buffers.
    finish(fixture.Graph.Update({},
                                {},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                2,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report,
                                nullptr,
                                1));
    CHECK(fixture.Graph.HasPendingSamples() == true);
}

TEST_CASE("Builds without OIDN reject denoising at setup, not at scene preparation", "[render-graph][gpu][denoising]")
{
    if (renderer::IsDenoisingAvailable() == true)
    {
        SKIP("This build has a native OIDN adapter");
    }
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_scene_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    renderer::RenderGraphPlan plan = packages::rg2_scene_ray::MakePlan();
    format::Pass operation = plan.Passes[0];
    plan.Passes = {&operation, 1};
    CHECK(renderer::RequiresDenoising(plan) == false);
    operation.DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    CHECK(renderer::RequiresDenoising(plan) == true);
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Unsupported);
    // The rejected setup leaves the graph unstarted, so the same plan without denoising still starts.
    operation.DenoisingQuality = 0;
    rhi::RasterStatus status = fixture.Graph.Initialize(fixture.Device, plan, programs);
    const uint64 start = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < 30 * time::NANOSECONDS_PER_SECOND)
    {
        status = fixture.Graph.Poll();
    }
    CHECK(status == rhi::RasterStatus::Ready);
}

TEST_CASE("OIDN preserves scene material metadata and accepts material replacements", "[render-graph][gpu][denoising]")
{
    if (renderer::internal::IsGpuDenoisingAvailable() == false)
    {
        SKIP("This build has no native OIDN adapter");
    }
    GraphGpuFixture fixture;
    const renderer::RenderGraphPrograms programs =
        packages::rg2_scene_ray::MakePrograms(shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    renderer::RenderGraphPlan plan = packages::rg2_scene_ray::MakePlan();
    format::Pass operation = plan.Passes[0];
    operation.DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    operation.ToneMappingExposure = 1;
    operation.AccumulationSamples = 2;
    plan.Passes = {&operation, 1};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 start = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < 30 * time::NANOSECONDS_PER_SECOND)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, programs));
    fixture.Cameras[0].OrthographicCamera = true;
    uint32 binding = 0;
    fixture.Meshes[0].MaterialBindings = {&binding, 1};
    renderer::SceneShaderMaterial material;
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    for (uint64 revision = 1; revision <= 2; ++revision)
    {
        material.BaseColor = revision == 1 ? math::Vector3{1, 0, 0} : math::Vector3{0, 1, 0};
        renderer::RenderGraphReport report;
        finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                    {fixture.Items.GetData(), fixture.Items.GetSize()},
                                    {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    &inputs,
                                    revision));
        ReadGraphFrame(fixture, operation.Color);
        const usize center = GetPixel(WIDTH / 2, HEIGHT / 2);
        const usize selectedChannel = revision == 1 ? 0 : 1;
        // OIDN may alter intensity; material replacement must preserve the selected color,
        // and must never turn a valid hit into the magenta invalid-scene diagnostic.
        CHECK(fixture.Pixels[center + selectedChannel] > 0);
        CHECK(fixture.Pixels[center + 1 - selectedChannel] <= 2);
        CHECK(fixture.Pixels[center + 2] <= 2);
    }
}

TEST_CASE("A render graph kernel reads the renderer-bound LTC table like the CPU lookup",
          "[render-graph][gpu][compute-ray-tracing][scene-shader][ltc]")
{
    // ltc_lookup.slang writes, per target column, unit-range functions of LookupSpecularLtc for the
    // cases of ltc_lookup_cases.h. They come from the table buffer the renderer binds at slot 13.
    static_assert(LTC_LOOKUP_CASE_COUNT < WIDTH);
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        LoadPackage({LUDUS_RG3_LTC_TABLE_DIRECTORY, "rg2_ltc_table.lurgrt"});
    const renderer::RenderGraphPrograms decoded =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const renderer::RenderGraphPrograms compiled =
        packages::rg2_ltc_table::MakePrograms(shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    REQUIRE(decoded.HasLtcTable == true);
    REQUIRE(compiled.HasLtcTable == true);
    // The package rebuilds the reflected binding list of the generated header: the table slot, then the failure
    // summary, then the Atmosphere sky when the kernel calls EvaluateEnvironment.
    CheckSameStage(decoded.RayCompute, compiled.RayCompute);
    CHECK(decoded.HasAtmosphereSky == compiled.HasAtmosphereSky);
    const usize bindingCount = decoded.RayCompute.Bindings.GetSize() - (decoded.HasAtmosphereSky == true ? 1 : 0);
    REQUIRE(bindingCount >= 2);
    CHECK(decoded.RayCompute.Bindings[bindingCount - 2].Binding == LUDUS_GRAPH_LTC_TABLE_BINDING);
    CHECK(decoded.RayCompute.Bindings[bindingCount - 1].Binding == LUDUS_GRAPH_FAILURE_BINDING);
    renderer::RenderGraphPlan plan = package->GetPlan();
    constexpr usize PASS_COUNT = 1;
    REQUIRE(plan.Passes.GetSize() == PASS_COUNT);
    StaticArray<format::Pass, PASS_COUNT> passes{{plan.Passes[0]}};
    passes[0].ToneMappingExposure = 0; // Bypass ToneMap: linear values read back as 255 * value.
    plan.Passes = {passes.GetData(), passes.GetSize()};
    const auto finish = [&fixture](rhi::RasterStatus status) {
        const uint64 beginning = time::NowTicks();
        constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TIMEOUT)
        {
            status = fixture.Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    finish(fixture.Graph.Initialize(fixture.Device, plan, decoded));
    fixture.Cameras[0].OrthographicCamera = true;
    renderer::RenderGraphReport report;
    finish(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                {fixture.Items.GetData(), fixture.Items.GetSize()},
                                {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                1,
                                renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                report));
    uint32 output = 0;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        output = plan.Resources[resource].IsExported == 1 ? resource : output;
    }
    ReadGraphFrame(fixture, output);
    // RGBA8 quantization and rounding leave at most a step or two; a missing or misindexed table differs by far more.
    constexpr float32 TOLERANCE_STEPS = 2.0F;
    constexpr float32 UNORM_MAXIMUM = 255.0F;
    const usize row = HEIGHT / 2;
    for (uint32 column = 0; column < LTC_LOOKUP_CASE_COUNT; ++column)
    {
        const uint32 roughnessIndex = column % LTC_LOOKUP_ROUGHNESS_COUNT;
        const uint32 viewIndex = (column / LTC_LOOKUP_ROUGHNESS_COUNT) % LTC_LOOKUP_VIEW_COUNT;
        const uint32 fresnelIndex = column / (LTC_LOOKUP_ROUGHNESS_COUNT * LTC_LOOKUP_VIEW_COUNT);
        const float32 roughness = (static_cast<float32>(roughnessIndex) + 0.5F) / LTC_LOOKUP_ROUGHNESS_COUNT;
        const float32 viewCosine = (static_cast<float32>(viewIndex) + 0.5F) / LTC_LOOKUP_VIEW_COUNT;
        const float32 f0 = static_cast<float32>(fresnelIndex) / (LTC_LOOKUP_FRESNEL_COUNT - 1);
        const renderer::internal::SpecularLtc ltc =
            renderer::internal::LookupSpecularLtc(roughness,
                                                  {math::Sqrt(1 - viewCosine * viewCosine), 0, viewCosine},
                                                  {f0, f0, f0});
        const math::Matrix3& inverse = ltc.InverseTransform;
        const float32 spread = math::Abs(inverse.Columns[0].Z) + math::Abs(inverse.Columns[1].Y) +
                               math::Abs(inverse.Columns[2].X) + math::Abs(inverse.Columns[2].Z);
        const StaticArray<float32, 3> expected{{ltc.Norm, ltc.FresnelNorm / ltc.Norm, 1 / (1 + spread)}};
        for (usize channel = 0; channel < expected.GetSize(); ++channel)
        {
            CAPTURE(column, channel, expected[channel]);
            const float32 actual = fixture.Pixels[GetPixel(column, row) + channel];
            CHECK(math::Abs(actual - expected[channel] * UNORM_MAXIMUM) <= TOLERANCE_STEPS);
        }
    }
    CHECK(fixture.Pixels[GetPixel(static_cast<usize>(LTC_LOOKUP_CASE_COUNT), row)] == 0);
}

namespace
{
/// Time allowed for one capture to finish, including its private graph's preparation.
constexpr uint64 CAPTURE_TIMEOUT = 180 * time::NANOSECONDS_PER_SECOND;
/// A small target keeps the GPU captures quick; it still exceeds the reduced authored limit below.
constexpr uint32 CAPTURE_TARGET_SAMPLES = 6;
/// An authored Accumulate limit below CAPTURE_TARGET_SAMPLES, so reaching the target needs the override.
constexpr uint32 REDUCED_AUTHORED_LIMIT = 2;
/// More readbacks than any device configures at once; requesting stops at the first CapacityExceeded.
constexpr usize MAX_HELD_READBACKS = 64;
/// Services a capture spends waiting on held readback slots before they are released.
constexpr uint32 BUSY_READBACK_SERVICES = 8;

/// The polygonal-light template's clamped optimal MIS output: the first pass's colour.
uint32 GetClampedMisOutput(const renderer::RenderGraphPlan& plan)
{
    REQUIRE(plan.Passes.IsEmpty() == false);
    return plan.Passes[0].Color;
}

/// Service a capture until it ends, submitting the room when it waits for a scene.
// The scene revision and the frame count that triggers Stop are distinct quantities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
template <typename Room>
renderer::RenderGraphCapturePhase
FinishCapture(renderer::RenderGraphCapture& inoutCapture, const Room& room, uint64 revision, uint32 stopAfterOrZero = 0)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const uint64 beginning = time::NowTicks();
    renderer::RenderGraphCapturePhase phase = inoutCapture.GetPhase();
    while (time::NowTicks() - beginning < CAPTURE_TIMEOUT)
    {
        phase = inoutCapture.Service();
        if (phase == renderer::RenderGraphCapturePhase::AwaitingScene)
        {
            const rhi::RasterStatus submitted =
                inoutCapture.SubmitScene({room.Meshes.GetData(), room.Meshes.GetSize()},
                                         {room.Items.GetData(), room.Items.GetSize()},
                                         {room.Cameras.GetData(), room.Cameras.GetSize()},
                                         revision,
                                         &room.Inputs);
            REQUIRE((submitted == rhi::RasterStatus::Ready || submitted == rhi::RasterStatus::Pending));
        }
        if (stopAfterOrZero != 0 && inoutCapture.GetInfo().SubmittedSamples >= stopAfterOrZero)
        {
            inoutCapture.Stop();
        }
        if (phase == renderer::RenderGraphCapturePhase::Complete ||
            phase == renderer::RenderGraphCapturePhase::Stopped || phase == renderer::RenderGraphCapturePhase::Failed)
        {
            return phase;
        }
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
    }
    const renderer::RenderGraphCaptureInfo info = inoutCapture.GetInfo();
    CAPTURE(phase, info.SubmittedSamples, info.MinimumSamples);
    FAIL("The capture did not finish, including private graph preparation");
    return phase;
}

/// Read a ray pass's accumulation records after the graph's last producer completed.
void ReadAccumulation(const renderer::RenderGraph& graph,
                      const GraphGpuFixture& fixture,
                      uint32 pass,
                      Array<math::Vector4>& outRecords,
                      ExportExtent extent = {})
{
    rhi::BufferHandle buffer;
    REQUIRE(graph.GetAccumulation(pass, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(outRecords.TryResize(usize{extent.Width} * extent.Height * renderer::RENDER_GRAPH_ACCUMULATION_WORDS) ==
            true);
    rhi::LifetimeCapabilities capabilities;
    REQUIRE(rhi::GetLifetimeCapabilities(fixture.Device, capabilities) == rhi::RasterStatus::Ready);
    const usize totalBytes = outRecords.GetSize() * sizeof(math::Vector4);
    for (usize offset = 0; offset < totalBytes; offset += capabilities.TransferBytes)
    {
        const usize bytes = math::Min(capabilities.TransferBytes, totalBytes - offset);
        rhi::ReadbackTicket ticket;
        rhi::RasterStatus status = rhi::RequestBufferReadback(fixture.Device, buffer, offset, bytes, ticket);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TRAVERSAL_TIMEOUT)
        {
            status = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(
            rhi::CopyReadback(fixture.Device, ticket, reinterpret_cast<uint8*>(outRecords.GetData()) + offset, bytes) ==
            rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
    }
}

constexpr PackageLocation VEACH_DEFAULT_PROPOSAL{LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY,
                                                 "rg2_veach_guibas_mis_template.lurgrt"};
constexpr PackageLocation VEACH_COSINE_PROPOSAL{LUDUS_RG3_VEACH_GUIBAS_MIS_COSINE_DIRECTORY,
                                                "rg2_veach_guibas_mis_cosine.lurgrt"};

// NOLINTBEGIN(bugprone-easily-swappable-parameters): output index, then frame count
void ReadContinuationMean(const PreparedGraph& graph,
                          const GraphGpuFixture& fixture,
                          usize output,
                          uint32 frameCount,
                          Array<math::Vector3>& outPixels)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    Array<math::Vector4> records;
    ReadAccumulation(graph.Graph,
                     fixture,
                     static_cast<uint32>(VEACH_GUIBAS_FIRST_SHADE_PASS + output),
                     records,
                     graph.Extent);
    REQUIRE(outPixels.TryResize(usize{graph.Extent.Width} * graph.Extent.Height) == true);
    for (usize pixel = 0; pixel < outPixels.GetSize(); ++pixel)
    {
        const math::Vector4& sum = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        const float32 reciprocal = 1.0F / static_cast<float32>(frameCount);
        outPixels[pixel] = {sum.X * reciprocal, sum.Y * reciprocal, sum.Z * reciprocal};
    }
}

struct ContinuationTiming final
{
    uint32 Frames = 0;
    /// Time of the timed kernels, or of the frames after the first on a software adapter.
    float64 GpuNanoseconds = 0;
};

/// Render until maximumFrames, or until gpuBudgetNanoseconds when that is positive. A software adapter runs kernels on
/// the CPU and llvmpipe's pass timestamps leave them out, so its time is from each frame's submission to its
/// completion. The first frame compiles the kernels and is not counted there.
/// @param room A scene fixture that PreparedGraph accepts.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): seed, frame limit, then GPU budget
template <typename Room>
ContinuationTiming RenderTimedContinuation(const GraphGpuFixture& fixture,
                                           const PackageLocation& location,
                                           const Room& room,
                                           uint64 seed,
                                           uint32 maximumFrames,
                                           float64 gpuBudgetNanoseconds,
                                           Array<math::Vector3>& outPixels,
                                           ExportExtent extent = {})
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == rhi::RasterStatus::Ready);
    PreparedGraph graph(fixture, location, room, seed, extent);
    ContinuationTiming result;
    for (uint32 frame = 0; frame < maximumFrames; ++frame)
    {
        REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        const time::Timestamp beginning = time::Now();
        RenderFrame(graph.Graph, fixture, extent);
        const uint64 frameNanoseconds = time::Now().Nanoseconds - beginning.Nanoseconds;
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
        REQUIRE(timings.State == rhi::GpuTimingState::Available);
        if (adapter.Software == true && frame > 0)
        {
            result.GpuNanoseconds += static_cast<float64>(frameNanoseconds);
        }
        // Time only the primary and MIS kernels. The two comparison outputs have their own dispatches.
        constexpr usize MIS_KERNEL = VEACH_GUIBAS_FIRST_SHADE_PASS + VEACH_GUIBAS_MIS;
        usize kernel = 0;
        for (usize index = 0; index < timings.Count; ++index)
        {
            const rhi::GpuPassTiming& pass = timings.Passes[index];
            if (pass.Kind == rhi::GpuPassKind::Compute)
            {
                if (adapter.Software == false && (kernel == 0 || kernel == MIS_KERNEL))
                {
                    REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
                    result.GpuNanoseconds += pass.Timing.DurationNanoseconds;
                }
                ++kernel;
            }
        }
        REQUIRE(kernel == graph.Plan.Passes.GetSize());
        ++result.Frames;
        if (gpuBudgetNanoseconds > 0 && result.GpuNanoseconds >= gpuBudgetNanoseconds)
        {
            break;
        }
    }
    ReadContinuationMean(graph, fixture, VEACH_GUIBAS_MIS, result.Frames, outPixels);
    REQUIRE(result.GpuNanoseconds > 0);
    return result;
}

void ReportContinuationError(std::string_view proposal,
                             std::string_view budget,
                             uint64 seed,
                             const ContinuationTiming& timing,
                             const Array<math::Vector3>& pixels,
                             const Array<math::Vector3>& reference,
                             Array<float64>& inoutMeans)
{
    REQUIRE(pixels.GetSize() == reference.GetSize());
    float64 sum = 0;
    float64 squaredError = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const math::Vector3 value = pixels[pixel];
        const math::Vector3 error = value - reference[pixel];
        sum += static_cast<float64>(value.X) + static_cast<float64>(value.Y) + static_cast<float64>(value.Z);
        squaredError += static_cast<float64>(math::Dot(error, error));
    }
    constexpr float64 CHANNELS = 3;
    const float64 count = static_cast<float64>(pixels.GetSize()) * CHANNELS;
    REQUIRE(inoutMeans.TryAdd(sum / count) == true);
    WARN(proposal << ' ' << budget << " seed=" << seed << " spp=" << timing.Frames
                  << " GPU ns=" << timing.GpuNanoseconds << " linear mean=" << sum / count
                  << " RGB RMSE=" << math::Sqrt(squaredError / count));
}

uint32 ReadFileUint32(const Array<uint8>& bytes, usize offset)
{
    uint32 value = 0;
    REQUIRE(TryReadLittleEndian({bytes.GetData() + offset, sizeof(uint32)}, value) == true);
    return value;
}
} // namespace

TEST_CASE("Both Veach continuation proposals recover Lambertian reflection of a constant environment",
          "[render-graph][gpu][veach-guibas][template]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize BACK_WALL_QUAD = 2;
    constexpr usize QUAD_INDEX_COUNT = 6;
    room.Meshes[0].Geometry.Indices = room.Indices.GetData() + BACK_WALL_QUAD * QUAD_INDEX_COUNT;
    room.Meshes[0].Geometry.IndexCount = QUAD_INDEX_COUNT;
    room.Meshes[0].MaterialSlots = {room.Slots.GetData(), 2};
    constexpr float32 REFLECTANCE = .5F;
    constexpr float32 ENVIRONMENT = .75F;
    room.Materials[CORNELL_WHITE].BaseColor = {REFLECTANCE, REFLECTANCE, REFLECTANCE};
    room.Materials[CORNELL_WHITE].Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    room.Inputs.Environment = {ENVIRONMENT, ENVIRONMENT, ENVIRONMENT};
    constexpr uint32 FRAME_COUNT = 8;
    constexpr uint64 SEED = 2116;
    constexpr float32 RADIANCE_TOLERANCE = 1.0e-5F;
    constexpr StaticArray<PackageLocation, 2> LOCATIONS{{VEACH_DEFAULT_PROPOSAL, VEACH_COSINE_PROPOSAL}};
    for (const PackageLocation& location : LOCATIONS)
    {
        PreparedGraph graph(fixture, location, room, SEED);
        for (uint32 frame = 0; frame < FRAME_COUNT; ++frame)
        {
            RenderFrame(graph.Graph, fixture);
        }
        Array<math::Vector3> pixels;
        ReadContinuationMean(graph, fixture, VEACH_GUIBAS_BSDF_SAMPLING, FRAME_COUNT, pixels);
        const math::Vector3 actual = pixels[usize{HEIGHT / 2} * WIDTH + WIDTH / 2];
        constexpr float32 EXPECTED = REFLECTANCE * ENVIRONMENT;
        // The draw's cosine cancels its solid-angle PDF, making the center-pixel control deterministic.
        CHECK(math::Abs(actual.X - EXPECTED) <= RADIANCE_TOLERANCE);
        CHECK(math::Abs(actual.Y - EXPECTED) <= RADIANCE_TOLERANCE);
        CHECK(math::Abs(actual.Z - EXPECTED) <= RADIANCE_TOLERANCE);
    }
}

TEST_CASE("Measure Veach continuation proposal error at equal samples and GPU time",
          "[.continuation-proposal-benchmark]")
{
    const GraphGpuFixture fixture(true);
    CornellBox room;
    MakeRoomGlossy(room);
    constexpr uint32 REFERENCE_FRAMES = 1024;
    constexpr uint64 REFERENCE_SEED = 211600;
    Array<math::Vector3> reference;
    {
        PreparedGraph graph(fixture, VEACH_DEFAULT_PROPOSAL, room, REFERENCE_SEED);
        for (uint32 frame = 0; frame < REFERENCE_FRAMES; ++frame)
        {
            RenderFrame(graph.Graph, fixture);
        }
        ReadContinuationMean(graph, fixture, VEACH_GUIBAS_MIS, REFERENCE_FRAMES, reference);
    }

    constexpr StaticArray<uint64, 4> SEEDS{{211601, 211602, 211603, 211604}};
    constexpr uint32 FRAME_COUNT = 32;
    constexpr uint32 MAXIMUM_MATCHED_FRAMES = 128;
    Array<float64> defaultMeans;
    Array<float64> cosineMeans;
    Array<float64> matchedMeans;
    for (uint64 seed : SEEDS)
    {
        Array<math::Vector3> pixels;
        const ContinuationTiming defaultTime =
            RenderTimedContinuation(fixture, VEACH_DEFAULT_PROPOSAL, room, seed, FRAME_COUNT, 0, pixels);
        ReportContinuationError("default", "equal samples/time", seed, defaultTime, pixels, reference, defaultMeans);
        const ContinuationTiming cosineTime =
            RenderTimedContinuation(fixture, VEACH_COSINE_PROPOSAL, room, seed, FRAME_COUNT, 0, pixels);
        ReportContinuationError("cosine", "equal samples", seed, cosineTime, pixels, reference, cosineMeans);
        const ContinuationTiming matchedTime = RenderTimedContinuation(fixture,
                                                                       VEACH_COSINE_PROPOSAL,
                                                                       room,
                                                                       seed,
                                                                       MAXIMUM_MATCHED_FRAMES,
                                                                       defaultTime.GpuNanoseconds,
                                                                       pixels);
        REQUIRE(matchedTime.GpuNanoseconds >= defaultTime.GpuNanoseconds);
        ReportContinuationError("cosine", "equal time", seed, matchedTime, pixels, reference, matchedMeans);
    }

    for (const Array<float64>* means : {&defaultMeans, &cosineMeans, &matchedMeans})
    {
        float64 mean = 0;
        for (float64 value : *means)
        {
            mean += value / static_cast<float64>(SEEDS.GetSize());
        }
        float64 sumSquared = 0;
        for (float64 value : *means)
        {
            const float64 difference = value - mean;
            sumSquared += difference * difference;
        }
        const float64 degreesOfFreedom = static_cast<float64>(SEEDS.GetSize() * (SEEDS.GetSize() - 1));
        WARN("Across-seed linear mean=" << mean << " standard error=" << math::Sqrt(sumSquared / degreesOfFreedom));
    }
}

namespace
{
/// The sky over a SkylitRoom.
enum class RoomSky : uint8
{
    SunAndSky, ///< A blue gradient with a small sun that holds most of its power.
    Overcast,  ///< The gradient alone.
    Constant,  ///< One radiance and no map.
};

/// The Cornell room without its ceiling and light, open to the sky above and in front.
struct SkylitRoom final
{
    static constexpr uint32 SKY_WIDTH = 256;
    static constexpr uint32 SKY_HEIGHT = 128;
    CornellBox Room;
    Array<math::Vector3> SkyPixels;
    StaticArray<renderer::RenderGraphMesh, 1>& Meshes = Room.Meshes;
    StaticArray<renderer::RenderGraphItem, 1>& Items = Room.Items;
    StaticArray<renderer::ViewDescription, 1>& Cameras = Room.Cameras;
    renderer::SceneShaderInputs& Inputs = Room.Inputs;

    explicit SkylitRoom(RoomSky sky)
    {
        constexpr usize QUAD_INDICES = 6;
        constexpr usize KEPT_QUAD_COUNT = 5;
        // Floor, back, left and right walls, and the block.
        constexpr StaticArray<uint32, KEPT_QUAD_COUNT> KEPT_QUADS{{0, 2, 3, 4, 6}};
        for (usize quad = 0; quad < KEPT_QUAD_COUNT; ++quad)
        {
            for (usize index = 0; index < QUAD_INDICES; ++index)
            {
                Room.Indices[quad * QUAD_INDICES + index] = Room.Indices[KEPT_QUADS[quad] * QUAD_INDICES + index];
            }
            Room.Slots[quad * 2] = CORNELL_QUAD_MATERIALS[KEPT_QUADS[quad]];
            Room.Slots[quad * 2 + 1] = CORNELL_QUAD_MATERIALS[KEPT_QUADS[quad]];
        }
        Meshes[0].Geometry.IndexCount = KEPT_QUAD_COUNT * QUAD_INDICES;
        Meshes[0].MaterialSlots = {Room.Slots.GetData(), KEPT_QUAD_COUNT * 2};
        Room.Materials[CORNELL_LIGHT].Emission = {0, 0, 0};
        constexpr math::Vector3 ZENITH_RADIANCE{.3F, .45F, .8F};
        constexpr math::Vector3 GROUND_RADIANCE{.15F, .13F, .1F};
        if (sky == RoomSky::Constant)
        {
            Inputs.Environment = ZENITH_RADIANCE;
            return;
        }
        REQUIRE(SkyPixels.TryResize(usize{SKY_WIDTH} * SKY_HEIGHT) == true);
        for (usize texel = 0; texel < SkyPixels.GetSize(); ++texel)
        {
            const usize row = texel / SKY_WIDTH;
            const float32 height = 1 - 2 * static_cast<float32>(row) / SKY_HEIGHT;
            SkyPixels[texel] = height > 0 ? ZENITH_RADIANCE * (1 + (1 - height)) : GROUND_RADIANCE;
        }
        if (sky == RoomSky::SunAndSky)
        {
            // Two by two texels, about 0.0017 sr, 45 degrees up in front of the room and to its left.
            constexpr usize SUN_COLUMN = 80;
            constexpr usize SUN_ROW = 31;
            constexpr math::Vector3 SUN_RADIANCE{1800, 1600, 1300};
            for (usize texel = 0; texel < 4; ++texel)
            {
                SkyPixels[(SUN_ROW + texel / 2) * SKY_WIDTH + SUN_COLUMN + texel % 2] = SUN_RADIANCE;
            }
        }
        Inputs.Environment = {1, 1, 1};
        Inputs.EnvironmentWidth = SKY_WIDTH;
        Inputs.EnvironmentHeight = SKY_HEIGHT;
        Inputs.EnvironmentPixels = {SkyPixels.GetData(), SkyPixels.GetSize()};
    }
    SkylitRoom(const SkylitRoom&) = delete;
    SkylitRoom& operator=(const SkylitRoom&) = delete;
};

float64 ComputeRadianceRootMeanSquareError(const Array<math::Vector3>& pixels, const Array<math::Vector3>& reference)
{
    REQUIRE(pixels.GetSize() == reference.GetSize());
    float64 squares = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const math::Vector3 error = pixels[pixel] - reference[pixel];
        squares += static_cast<float64>(math::Dot(error, error));
    }
    constexpr float64 CHANNELS = 3;
    return math::Sqrt(squares / (static_cast<float64>(pixels.GetSize()) * CHANNELS));
}

/// Write binary32 linear RGB, top row first, as <directory>/<name>.rgb32f when directoryOrNull names one.
void WriteLinearImage(const char* directoryOrNull, const std::string& name, const Array<math::Vector3>& pixels)
{
    if (directoryOrNull == nullptr)
    {
        return;
    }
    const std::string path = std::string(directoryOrNull) + '/' + name + ".rgb32f";
    std::FILE* fileOrNull = std::fopen(path.c_str(), "wb");
    REQUIRE(fileOrNull != nullptr);
    CHECK(std::fwrite(pixels.GetData(), sizeof(math::Vector3), pixels.GetSize(), fileOrNull) == pixels.GetSize());
    CHECK(std::fclose(fileOrNull) == 0);
}
} // namespace

// Issue 3278: the environment proposal's error in the compute ray tracing template's ComputeBvh configuration, against
// the same template cooked from an earlier SDK revision. LUDUS_ENVIRONMENT_SAMPLING_BASELINE names the directory that
// holds that revision's rg2_compute_ray_tracing_bvh_template.lurgrt; LUDUS_ENVIRONMENT_SAMPLING_IMAGES optionally names
// one for the linear images. As in the Veach and Guibas template, the first kernel traces and the second shades.
// Method and recorded results: docs/development/render-graph-scene-shaders.md, "Sample the environment".
TEST_CASE("Measure the environment proposal's error against an earlier template at equal samples and GPU time",
          "[.environment-sampling-benchmark]")
{
    const char* baselineOrNull = std::getenv("LUDUS_ENVIRONMENT_SAMPLING_BASELINE");
    if (baselineOrNull == nullptr)
    {
        SKIP("LUDUS_ENVIRONMENT_SAMPLING_BASELINE names no earlier package");
    }
    const char* imagesOrNull = std::getenv("LUDUS_ENVIRONMENT_SAMPLING_IMAGES");
    const PackageLocation current{LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_TEMPLATE_DIRECTORY,
                                  "rg2_compute_ray_tracing_bvh_template.lurgrt"};
    const PackageLocation baseline{baselineOrNull, current.File};
    const GraphGpuFixture fixture(true, false);
    rhi::MeasurementAdapter adapter;
    REQUIRE(rhi::GetMeasurementAdapter(fixture.Device, adapter) == rhi::RasterStatus::Ready);
    constexpr uint64 REFERENCE_SEED = 327800;
    constexpr StaticArray<uint64, 4> SEEDS{{327801, 327802, 327803, 327804}};
    // The kernels outweigh the rest of the frame at this size, with the camera's aspect ratio.
    constexpr uint32 EXTENT_SCALE = 4;
    constexpr ExportExtent EXTENT{ .Width = WIDTH * EXTENT_SCALE, .Height = HEIGHT * EXTENT_SCALE };
    constexpr uint32 FRAME_COUNT = 64;
    constexpr uint32 REFERENCE_FRAMES = 4096;
    constexpr uint32 MAXIMUM_MATCHED_FRAMES = 512;

    SECTION("a constant environment keeps every pixel")
    {
        const SkylitRoom room(RoomSky::Constant);
        Array<math::Vector3> before;
        Array<math::Vector3> after;
        static_cast<void>(RenderTimedContinuation(fixture, baseline, room, SEEDS[0], FRAME_COUNT, 0, before, EXTENT));
        static_cast<void>(RenderTimedContinuation(fixture, current, room, SEEDS[0], FRAME_COUNT, 0, after, EXTENT));
        REQUIRE(before.GetSize() == after.GetSize());
        CHECK(std::memcmp(before.GetData(), after.GetData(), before.GetSize() * sizeof(math::Vector3)) == 0);
    }
    SECTION("HDR environments")
    {
        const RoomSky sky = GENERATE(RoomSky::SunAndSky, RoomSky::Overcast);
        const std::string name = sky == RoomSky::SunAndSky ? "sun-and-sky" : "overcast";
        const SkylitRoom room(sky);
        Array<math::Vector3> reference;
        static_cast<void>(
            RenderTimedContinuation(fixture, current, room, REFERENCE_SEED, REFERENCE_FRAMES, 0, reference, EXTENT));
        WriteLinearImage(imagesOrNull, name + "-reference", reference);
        for (const uint64 seed : SEEDS)
        {
            Array<math::Vector3> pixels;
            const ContinuationTiming before =
                RenderTimedContinuation(fixture, baseline, room, seed, FRAME_COUNT, 0, pixels, EXTENT);
            const float64 beforeError = ComputeRadianceRootMeanSquareError(pixels, reference);
            WriteLinearImage(seed == SEEDS[0] ? imagesOrNull : nullptr, name + "-before", pixels);
            const ContinuationTiming after =
                RenderTimedContinuation(fixture, current, room, seed, FRAME_COUNT, 0, pixels, EXTENT);
            const float64 afterError = ComputeRadianceRootMeanSquareError(pixels, reference);
            WriteLinearImage(seed == SEEDS[0] ? imagesOrNull : nullptr, name + "-after", pixels);
            const ContinuationTiming matched = RenderTimedContinuation(fixture,
                                                                       current,
                                                                       room,
                                                                       seed,
                                                                       MAXIMUM_MATCHED_FRAMES,
                                                                       before.GpuNanoseconds,
                                                                       pixels,
                                                                       EXTENT);
            WARN(adapter.Name << ", " << name << ", " << EXTENT.Width << 'x' << EXTENT.Height << ", seed " << seed
                              << ": linear RMSE before " << beforeError << " (" << before.Frames << " spp, "
                              << before.GpuNanoseconds << " ns), after at equal samples " << afterError << " ("
                              << after.GpuNanoseconds << " ns), after at equal GPU time "
                              << ComputeRadianceRootMeanSquareError(pixels, reference) << " (" << matched.Frames
                              << " spp, " << matched.GpuNanoseconds << " ns); reference " << REFERENCE_FRAMES
                              << " spp");
        }
    }
}

TEST_CASE("A render graph capture reaches its target past the authored limit and saves the graph's own mean",
          "[render-graph][gpu][render-graph-capture]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 3;
    PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, REVISION);
    // Reduce the authored limit of every pass, so the capture's target is above it.
    StaticArray<format::Pass, format::MAX_PASSES> passes{};
    for (usize pass = 0; pass < live.Plan.Passes.GetSize(); ++pass)
    {
        passes[pass] = live.Plan.Passes[pass];
        passes[pass].AccumulationSamples = REDUCED_AUTHORED_LIMIT;
    }
    renderer::RenderGraphPlan plan = live.Plan;
    plan.Passes = {passes.GetData(), live.Plan.Passes.GetSize()};
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
    settings.PackageIdentity[0] = 1;
    StaticArray<Array<uint8>, 2> files;
    for (Array<uint8>& file : files)
    {
        renderer::RenderGraphCapture capture;
        const rhi::RasterStatus started =
            capture.Start(fixture.Device, fixture.Surface, plan, live.Programs, WIDTH, HEIGHT, settings);
        REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
        REQUIRE(FinishCapture(capture, room, REVISION) == renderer::RenderGraphCapturePhase::Complete);
        const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
        CHECK(info.SubmittedSamples == CAPTURE_TARGET_SAMPLES);
        CHECK(info.MinimumSamples == CAPTURE_TARGET_SAMPLES);
        CHECK(info.AuthoredLimit == REDUCED_AUTHORED_LIMIT);
        CHECK(info.FailedPixels == 0);
        CHECK((info.Width == WIDTH && info.Height == HEIGHT));
        REQUIRE(capture.Encode(file) == rhi::RasterStatus::Ready);
        // The live graph with the authored package averages the same estimator from the same revision: its first
        // pass after CAPTURE_TARGET_SAMPLES frames is the captured mean.
        if (&file == &files[0])
        {
            for (uint32 frame = 0; frame < CAPTURE_TARGET_SAMPLES; ++frame)
            {
                RenderFrame(live.Graph, fixture);
            }
            Array<math::Vector4> records;
            ReadAccumulation(live.Graph, fixture, 0, records);
            const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
            REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
            usize differing = 0;
            for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
            {
                const math::Vector4& sum = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
                const float32 scale = 1.0F / static_cast<float32>(CAPTURE_TARGET_SAMPLES);
                const math::Vector3 expected{sum.X * scale, sum.Y * scale, sum.Z * scale};
                differing += expected == pixels[pixel].Mean ? 0 : 1;
            }
            CHECK(differing == 0);
        }
    }
    // Equal inputs reproduce the file bit for bit.
    CHECK(files[0] == files[1]);
    const Array<uint8>& file = files[0];
    REQUIRE(file.GetSize() == format::CAPTURE_HEADER_BYTES + usize{WIDTH} * HEIGHT * format::CAPTURE_PIXEL_BYTES);
    CHECK(std::memcmp(file.GetData(), format::CAPTURE_MAGIC, format::CAPTURE_MAGIC_BYTES) == 0);
    CHECK(ReadFileUint32(file, format::CAPTURE_TARGET_SAMPLES_OFFSET) == CAPTURE_TARGET_SAMPLES);
    CHECK(ReadFileUint32(file, format::CAPTURE_SUBMITTED_SAMPLES_OFFSET) == CAPTURE_TARGET_SAMPLES);
    CHECK(ReadFileUint32(file, format::CAPTURE_AUTHORED_LIMIT_OFFSET) == REDUCED_AUTHORED_LIMIT);
    CHECK(ReadFileUint32(file, format::CAPTURE_OUTPUT_RESOURCE_OFFSET) == settings.Output);
    CHECK(ReadFileUint32(file, format::CAPTURE_FLAGS_OFFSET) ==
          static_cast<uint32>(format::CaptureFlag::LimitOverride));
    CHECK(file[format::CAPTURE_PACKAGE_IDENTITY_OFFSET] == 1);
}

TEST_CASE("A stopped render graph capture keeps exact counts and leaves the live graph unchanged",
          "[render-graph][gpu][render-graph-capture]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 5;
    PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, REVISION);
    constexpr uint32 LIVE_FRAMES = 2;
    for (uint32 frame = 0; frame < LIVE_FRAMES; ++frame)
    {
        RenderFrame(live.Graph, fixture);
    }
    Array<math::Vector4> before;
    ReadAccumulation(live.Graph, fixture, 0, before);
    const bool wasPending = live.Graph.HasPendingSamples();
    const uint64 drawableRevision = live.Graph.GetDrawableSceneRevision();

    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(live.Plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES * 2;
    constexpr uint32 STOP_AFTER = 3;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, live.Plan, live.Programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    // A different revision reseeds the capture; the live graph must not notice it either way.
    REQUIRE(FinishCapture(capture, room, REVISION + 1, STOP_AFTER) == renderer::RenderGraphCapturePhase::Stopped);
    const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    CHECK(info.SubmittedSamples == STOP_AFTER);
    CHECK(info.MinimumSamples == STOP_AFTER);
    Array<uint8> file;
    REQUIRE(capture.Encode(file) == rhi::RasterStatus::Ready);
    CHECK(
        ReadFileUint32(file, format::CAPTURE_FLAGS_OFFSET) ==
        (static_cast<uint32>(format::CaptureFlag::Partial) | static_cast<uint32>(format::CaptureFlag::LimitOverride)));
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
    REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        REQUIRE(pixels[pixel].Samples == STOP_AFTER);
    }
    capture.Release();

    Array<math::Vector4> after;
    ReadAccumulation(live.Graph, fixture, 0, after);
    CHECK(after == before);
    CHECK(live.Graph.HasPendingSamples() == wasPending);
    CHECK(live.Graph.GetDrawableSceneRevision() == drawableRevision);
}

TEST_CASE("A render graph capture waits for readback slots that other work holds",
          "[render-graph][gpu][render-graph-capture]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 7;
    PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, REVISION);
    RenderFrame(live.Graph, fixture);
    rhi::BufferHandle held;
    REQUIRE(live.Graph.GetAccumulation(0, held) == rhi::RasterStatus::Ready);

    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(live.Plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, live.Plan, live.Programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    const uint64 beginning = time::NowTicks();
    while (capture.GetPhase() != renderer::RenderGraphCapturePhase::ReadingBack &&
           time::NowTicks() - beginning < CAPTURE_TIMEOUT)
    {
        const renderer::RenderGraphCapturePhase phase = capture.Service();
        REQUIRE(phase != renderer::RenderGraphCapturePhase::Failed);
        if (phase == renderer::RenderGraphCapturePhase::AwaitingScene)
        {
            const rhi::RasterStatus submitted = capture.SubmitScene({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                                    {room.Items.GetData(), room.Items.GetSize()},
                                                                    {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                                    REVISION,
                                                                    &room.Inputs);
            REQUIRE((submitted == rhi::RasterStatus::Ready || submitted == rhi::RasterStatus::Pending));
        }
    }
    REQUIRE(capture.GetPhase() == renderer::RenderGraphCapturePhase::ReadingBack);

    // Hold every readback slot, as a reference capture tracing on the same device does.
    Array<rhi::ReadbackTicket> tickets;
    REQUIRE(tickets.TryEnsureCapacity(MAX_HELD_READBACKS) == true);
    rhi::RasterStatus requested = rhi::RasterStatus::Ready;
    while (tickets.GetSize() < MAX_HELD_READBACKS)
    {
        rhi::ReadbackTicket ticket;
        requested = rhi::RequestBufferReadback(fixture.Device, held, 0, sizeof(math::Vector4), ticket);
        if (requested == rhi::RasterStatus::CapacityExceeded)
        {
            break;
        }
        REQUIRE((requested == rhi::RasterStatus::Pending || requested == rhi::RasterStatus::Ready));
        REQUIRE(tickets.TryAdd(ticket) == true);
    }
    REQUIRE(requested == rhi::RasterStatus::CapacityExceeded);
    REQUIRE(tickets.IsEmpty() == false);
    for (uint32 service = 0; service < BUSY_READBACK_SERVICES; ++service)
    {
        CHECK(capture.Service() == renderer::RenderGraphCapturePhase::ReadingBack);
    }
    for (rhi::ReadbackTicket& ticket : tickets)
    {
        const uint64 waited = time::NowTicks();
        rhi::RasterStatus status = rhi::GetStatus(fixture.Device, ticket);
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - waited < TRAVERSAL_TIMEOUT)
        {
            status = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
    }

    INFO(static_cast<uint32>(capture.GetStatus()));
    REQUIRE(FinishCapture(capture, room, REVISION) == renderer::RenderGraphCapturePhase::Complete);
    CHECK(capture.GetInfo().MinimumSamples == CAPTURE_TARGET_SAMPLES);
}

TEST_CASE("A render graph capture fails with the latched pixel count beyond the template's emitter budget",
          "[render-graph][gpu][render-graph-capture][polygonal-light-sampling]")
{
    GraphGpuFixture fixture(false, false);
    const ManyEmitterRoom room;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = 1;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    REQUIRE(FinishCapture(capture, room, 1) == renderer::RenderGraphCapturePhase::Failed);
    CHECK(capture.GetProblem() == renderer::RenderGraphCaptureProblem::LatchedPixels);
    // As in the template's own budget test, the room fills most of the view.
    CHECK(capture.GetInfo().FailedPixels > WIDTH * HEIGHT / 2);
    Array<uint8> file;
    REQUIRE(capture.Encode(file) == rhi::RasterStatus::Ready);
    CHECK((ReadFileUint32(file, format::CAPTURE_FLAGS_OFFSET) & static_cast<uint32>(format::CaptureFlag::Failed)) != 0);
    CHECK(ReadFileUint32(file, format::CAPTURE_FAILED_PIXELS_OFFSET) == capture.GetInfo().FailedPixels);
}

TEST_CASE("A render graph capture rejects routes and settings it cannot capture without changing anything",
          "[render-graph][gpu][render-graph-capture]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan authored = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    StaticArray<format::Pass, format::MAX_PASSES> passes{};
    for (usize pass = 0; pass < authored.Passes.GetSize(); ++pass)
    {
        passes[pass] = authored.Passes[pass];
    }
    StaticArray<format::Resource, format::MAX_RESOURCES> resources{};
    for (usize resource = 0; resource < authored.Resources.GetSize(); ++resource)
    {
        resources[resource] = authored.Resources[resource];
    }
    renderer::RenderGraphPlan plan = authored;
    plan.Passes = {passes.GetData(), authored.Passes.GetSize()};
    plan.Resources = {resources.GetData(), authored.Resources.GetSize()};
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(authored);
    renderer::RenderGraphCaptureProblem expected = renderer::RenderGraphCaptureProblem::None;
    SECTION("a surface-backed output, which would present the capture's frames")
    {
        resources[settings.Output].IsSurface = 1;
        expected = renderer::RenderGraphCaptureProblem::NoOutput;
    }
    SECTION("several exports and no chosen output")
    {
        settings.Output = format::ABSENT;
        expected = renderer::RenderGraphCaptureProblem::NoOutput;
    }
    SECTION("a ray pass without an Accumulate")
    {
        passes[0].AccumulationSamples = 0;
        expected = renderer::RenderGraphCaptureProblem::NoAccumulation;
    }
    SECTION("a raster writer")
    {
        passes[0].Program = format::Technique::ColorAndDepth;
        expected = renderer::RenderGraphCaptureProblem::RasterRoute;
    }
    SECTION("a target above the capture maximum")
    {
        settings.TargetSamples = renderer::MAX_RENDER_GRAPH_CAPTURE_SAMPLES + 1;
        expected = renderer::RenderGraphCaptureProblem::InvalidSettings;
    }
    // The device-free route check reports the same route problems before anything is created; settings are
    // judged by Start alone.
    CHECK(renderer::FindRenderGraphCaptureProblem(plan, settings.Output) ==
          (expected == renderer::RenderGraphCaptureProblem::InvalidSettings ? renderer::RenderGraphCaptureProblem::None
                                                                            : expected));
    renderer::RenderGraphCapture capture;
    CHECK(capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(capture.GetPhase() == renderer::RenderGraphCapturePhase::Failed);
    CHECK(capture.GetProblem() == expected);
    CHECK(capture.GetPixels().IsEmpty() == true);
    Array<uint8> file;
    CHECK(capture.Encode(file) == rhi::RasterStatus::NotReady);
    CHECK(file.IsEmpty() == true);
}

TEST_CASE("Render graph capture progress read-backs show exact partial counts and then resume",
          "[render-graph][gpu][render-graph-capture]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
    constexpr uint32 PREVIEW_INTERVAL = 2;
    settings.PreviewInterval = PREVIEW_INTERVAL;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    // Progress read-backs follow the first sample and then every PREVIEW_INTERVAL samples.
    Array<uint32> previews;
    uint32 lastReadback = 0;
    const uint64 beginning = time::NowTicks();
    renderer::RenderGraphCapturePhase phase = capture.GetPhase();
    while (phase != renderer::RenderGraphCapturePhase::Complete && phase != renderer::RenderGraphCapturePhase::Failed &&
           time::NowTicks() - beginning < CAPTURE_TIMEOUT)
    {
        phase = capture.Service();
        if (phase == renderer::RenderGraphCapturePhase::AwaitingScene)
        {
            const rhi::RasterStatus submitted = capture.SubmitScene({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                                    {room.Items.GetData(), room.Items.GetSize()},
                                                                    {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                                    1,
                                                                    &room.Inputs);
            REQUIRE((submitted == rhi::RasterStatus::Ready || submitted == rhi::RasterStatus::Pending));
        }
        const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
        if (phase == renderer::RenderGraphCapturePhase::Rendering && info.ReadbackSamples != lastReadback)
        {
            lastReadback = info.ReadbackSamples;
            REQUIRE(previews.TryAdd(lastReadback) == true);
            const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
            REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
            CHECK(pixels[0].Samples == lastReadback);
            CHECK(info.MinimumSamples == lastReadback);
        }
    }
    REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
    const Array<uint32> expected{1, 2, 4};
    CHECK(previews == expected);
    CHECK(capture.GetInfo().MinimumSamples == CAPTURE_TARGET_SAMPLES);
    CHECK(capture.GetInfo().ReadbackSamples == CAPTURE_TARGET_SAMPLES);
}

TEST_CASE("Measure the GPU cost of polygonal-light shadow queries per emissive triangle",
          "[.capture-budget-measurement]")
{
    // Phase 3 evidence for docs/architecture/render-graph-frame-capture.md: GPU time of the polygonal-light
    // template's four shade passes as the number of emissive triangles grows. The many-emitter room keeps its
    // geometry; only the first tiles emit, so the emitter loop is the variable. Clamped MIS and balance cost
    // two shadow queries per triangle, projected solid angle and LTC one.
    GraphGpuFixture fixture(true, false);
    constexpr usize MEASURED_TILE_COUNTS = 4;
    constexpr usize SHADE_KERNELS = 4;
    const usize pixels = usize{BENCHMARK_EXTENT.Width} * BENCHMARK_EXTENT.Height;
    std::string report = "pixels " + std::to_string(pixels) + "; per triangle count, median ms of the four passes:";
    for (usize tiles = 1; tiles <= MEASURED_TILE_COUNTS; ++tiles)
    {
        ManyEmitterRoom room;
        for (usize tile = tiles; tile < MANY_EMITTER_COUNT; ++tile)
        {
            room.Materials[MANY_EMITTER_FIRST_LIGHT + tile].Emission = {};
        }
        PreparedGraph graph(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1, BENCHMARK_EXTENT);
        StaticArray<Array<float64>, SHADE_KERNELS> durations;
        for (Array<float64>& values : durations)
        {
            REQUIRE(values.TryEnsureCapacity(BENCHMARK_TIMED_FRAMES) == true);
        }
        for (usize frame = 0; frame < BENCHMARK_WARMUP_FRAMES + BENCHMARK_TIMED_FRAMES; ++frame)
        {
            const rhi::RasterStatus armed = rhi::ArmGpuPassTimings(fixture.Device);
            if (armed == rhi::RasterStatus::Unsupported)
            {
                SKIP("Per-pass GPU timestamps are required for this measurement");
            }
            REQUIRE(armed == rhi::RasterStatus::Ready);
            RenderFrame(graph.Graph, fixture);
            rhi::GpuPassTimings timings;
            REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
            REQUIRE(timings.State == rhi::GpuTimingState::Available);
            if (frame < BENCHMARK_WARMUP_FRAMES)
            {
                continue;
            }
            // The k-th compute operation of the ordered ray sequence is its k-th pass.
            usize kernel = 0;
            for (usize index = 0; index < timings.Count && kernel < SHADE_KERNELS; ++index)
            {
                const rhi::GpuPassTiming& pass = timings.Passes[index];
                if (pass.Kind != rhi::GpuPassKind::Compute)
                {
                    continue;
                }
                REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
                REQUIRE(durations[kernel].TryAdd(static_cast<float64>(pass.Timing.DurationNanoseconds) /
                                                 BENCHMARK_NANOSECONDS_PER_MILLISECOND) == true);
                ++kernel;
            }
            REQUIRE(kernel == SHADE_KERNELS);
        }
        report += "\n  " + std::to_string(tiles * 2) + " triangles:";
        for (Array<float64>& values : durations)
        {
            report += ' ' + std::to_string(ComputeMedian(values));
        }
    }
    WARN(report);
}

TEST_CASE("A capture profile lets a frame capture shade the 32-emitter room that the interactive budget rejects",
          "[render-graph][gpu][render-graph-capture][polygonal-light-sampling]")
{
    // The many-emitter room has 32 emissive triangles: 64 shadow queries per MIS invocation. The interactive
    // package's budget of 16 fails explicitly; the capture profile links the template's
    // capture_visibility_queries (256) and shades every triangle, as Peters' protocol requires.
    GraphGpuFixture fixture(false, false);
    const ManyEmitterRoom room;
    const Array<uint8> bytes = ReadPackageBytes(
        {LUDUS_RG3_POLYGONAL_LIGHT_SAMPLING_CAPTURE_DIRECTORY, "rg2_polygonal_light_sampling_capture.lurgcp"});
    renderer::RenderGraphPackage refused;
    // Runtime decoding refuses a capture profile, so its budget never reaches an interactive graph.
    CHECK(refused.Decode({bytes.GetData(), bytes.GetSize()}) != renderer::RenderGraphPackageStatus::Ready);
    CHECK(refused.IsLoaded() == false);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    const core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->DecodeCaptureProfile({bytes.GetData(), bytes.GetSize()}) ==
            renderer::RenderGraphPackageStatus::Ready);
    CHECK(package->IsCaptureProfile() == true);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = 2;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    REQUIRE(FinishCapture(capture, room, 1) == renderer::RenderGraphCapturePhase::Complete);
    const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    CHECK(info.FailedPixels == 0);
    CHECK(info.MinimumSamples == settings.TargetSamples);
    // The tiles light the room. After two samples, surfaces the shadow rays found occluded and the open front's
    // environment stay black; about half of the image receives radiance on Metal.
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
    usize lit = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        lit += pixels[pixel].Mean.X + pixels[pixel].Mean.Y + pixels[pixel].Mean.Z > 0 ? 1 : 0;
    }
    constexpr usize MINIMUM_LIT_DIVISOR = 4;
    CHECK(lit > pixels.GetSize() / MINIMUM_LIT_DIVISOR);
}

namespace
{
/// Render one frame of a graph, retrying while it prepares row bands, and wait for its producer.
void RenderPreparedFrame(renderer::RenderGraph& inoutGraph, const GraphGpuFixture& fixture)
{
    const uint32 submittedSamples = inoutGraph.GetSubmittedRaySamples();
    const uint64 timeoutNanoseconds =
        submittedSamples == 0 ? FIRST_SAMPLE_TIMEOUT_NANOSECONDS : FRAME_TIMEOUT_NANOSECONDS;
    const uint64 beginning = time::NowTicks();
    rhi::SubmissionToken completion;
    rhi::RasterStatus rendered = inoutGraph.Render(fixture.Surface, WIDTH, HEIGHT, completion);
    while (rendered == rhi::RasterStatus::NotReady && time::NowTicks() - beginning < timeoutNanoseconds)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        rendered = inoutGraph.Render(fixture.Surface, WIDTH, HEIGHT, completion);
    }
    REQUIRE(rendered == rhi::RasterStatus::Ready);
    rhi::RasterStatus result = rhi::GetStatus(fixture.Device, completion);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < timeoutNanoseconds)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        result = rhi::GetStatus(fixture.Device, completion);
    }
    CAPTURE(submittedSamples, timeoutNanoseconds);
    REQUIRE(result == rhi::RasterStatus::Ready);
}
} // namespace

TEST_CASE("A tiled render graph capture accumulates exactly the pixels of an untiled one",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles]")
{
    // Bands change only the submission boundaries: pixel indices, sample streams and accumulation stay those of a
    // whole-image dispatch, so the means must match bit for bit. The polygonal-light template's four passes share
    // a hit record indexed by the full extent, so every pass must dispatch the same band. Five bands split the 64
    // rows unevenly; MAX_RENDER_GRAPH_RAY_TILES bands outnumber the rows and leave empty bands.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 7;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasRayTiles == true);
    constexpr uint32 UNEVEN_TILES = 5;
    const StaticArray<uint32, 3> tileCounts{{1, UNEVEN_TILES, renderer::MAX_RENDER_GRAPH_RAY_TILES}};
    StaticArray<Array<renderer::RenderGraphCapturePixel>, 3> captured;
    for (usize run = 0; run < tileCounts.GetSize(); ++run)
    {
        renderer::RenderGraphCaptureSettings settings;
        settings.Output = GetClampedMisOutput(plan);
        settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
        settings.TileCount = tileCounts[run];
        renderer::RenderGraphCapture capture;
        const rhi::RasterStatus started =
            capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
        REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
        const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, REVISION);
        CAPTURE(tileCounts[run], capture.GetProblem(), capture.GetStatus(), capture.GetInfo().SubmittedSamples);
        REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
        const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
        CHECK(info.TileCount == tileCounts[run]);
        CHECK(info.SubmittedSamples == CAPTURE_TARGET_SAMPLES);
        CHECK(info.MinimumSamples == CAPTURE_TARGET_SAMPLES);
        CHECK(info.FailedPixels == 0);
        const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
        REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
        REQUIRE(captured[run].TryResize(pixels.GetSize()) == true);
        for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
        {
            captured[run][pixel] = pixels[pixel];
        }
    }
    for (usize run = 1; run < captured.GetSize(); ++run)
    {
        CAPTURE(tileCounts[run]);
        usize differing = 0;
        for (usize pixel = 0; pixel < captured[0].GetSize(); ++pixel)
        {
            differing += captured[run][pixel].Mean == captured[0][pixel].Mean &&
                                 captured[run][pixel].Samples == captured[0][pixel].Samples
                             ? 0
                             : 1;
        }
        CHECK(differing == 0);
    }
}

TEST_CASE("A render graph capture sizes its bands from measured band times without changing its pixels",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles]")
{
    // Automatic bands follow each grid cell's measured time (#3214, #3829). A target no band can exceed collapses
    // them to one band after the first sample; a target every band exceeds splits every row of the first sample into
    // column tiles of 512 pixels, the smallest. Later samples merge a row's tiles again unless a Service call saw them
    // running. Whatever the bands, the means match a whole-image capture bit for bit.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 7;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasRayTiles == true);
    constexpr uint64 UNREACHABLE_TILE_NANOSECONDS = uint64{1} << 62U;
    constexpr uint64 IMMEDIATE_TILE_NANOSECONDS = 1;
    // Wide enough for two of the smallest tiles across.
    constexpr uint32 TILE_PIXELS = 512;
    constexpr uint32 CAPTURE_WIDTH = TILE_PIXELS * 2;
    constexpr uint32 CAPTURE_HEIGHT = 16;
    const uint32 rowTiles = (CAPTURE_HEIGHT - 1) / programs.RayCompute.WorkgroupSize[1] + 1;
    const uint32 finestTiles = CAPTURE_WIDTH / TILE_PIXELS * rowTiles;
    struct Run final
    {
        uint32 TileCount = 0;
        uint64 TileNanoseconds = renderer::RENDER_GRAPH_CAPTURE_TILE_NANOSECONDS;
        uint32 Samples = CAPTURE_TARGET_SAMPLES;
        /// Bounds on the bands of the last sample.
        uint32 FewestTiles = 1;
        uint32 MostTiles = 1;
        /// Run whose pixels this one matches.
        usize Reference = 0;
    };
    constexpr usize RUN_COUNT = 5;
    const StaticArray<Run, RUN_COUNT> runs{{
        { .TileCount = 1 },
        { .TileNanoseconds = UNREACHABLE_TILE_NANOSECONDS },
        { .TileNanoseconds = IMMEDIATE_TILE_NANOSECONDS, .FewestTiles = rowTiles, .MostTiles = finestTiles },
        { .TileCount = 1, .Samples = 1, .Reference = 3 },
        {
            .TileNanoseconds = IMMEDIATE_TILE_NANOSECONDS,
            .Samples = 1,
            .FewestTiles = finestTiles,
            .MostTiles = finestTiles,
            .Reference = 3,
        },
    }};
    StaticArray<Array<renderer::RenderGraphCapturePixel>, RUN_COUNT> captured;
    for (usize run = 0; run < runs.GetSize(); ++run)
    {
        renderer::RenderGraphCaptureSettings settings;
        settings.Output = GetClampedMisOutput(plan);
        settings.TargetSamples = runs[run].Samples;
        settings.TileCount = runs[run].TileCount;
        settings.TileNanoseconds = runs[run].TileNanoseconds;
        renderer::RenderGraphCapture capture;
        const rhi::RasterStatus started =
            capture.Start(fixture.Device, fixture.Surface, plan, programs, CAPTURE_WIDTH, CAPTURE_HEIGHT, settings);
        REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
        const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, REVISION);
        CAPTURE(run, capture.GetProblem(), capture.GetStatus(), capture.GetInfo().SubmittedSamples);
        REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
        const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
        CHECK(info.TileCount >= runs[run].FewestTiles);
        CHECK(info.TileCount <= runs[run].MostTiles);
        // Only measured bands report a band time.
        CHECK((info.LongestTileNanoseconds != 0) == (runs[run].TileCount == 0));
        CHECK(info.SubmittedSamples == runs[run].Samples);
        CHECK(info.MinimumSamples == runs[run].Samples);
        CHECK(info.FailedPixels == 0);
        const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
        REQUIRE(pixels.GetSize() == usize{CAPTURE_WIDTH} * CAPTURE_HEIGHT);
        REQUIRE(captured[run].TryResize(pixels.GetSize()) == true);
        for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
        {
            captured[run][pixel] = pixels[pixel];
        }
    }
    for (usize run = 1; run < captured.GetSize(); ++run)
    {
        CAPTURE(run);
        const Array<renderer::RenderGraphCapturePixel>& reference = captured[runs[run].Reference];
        usize differing = 0;
        for (usize pixel = 0; pixel < reference.GetSize(); ++pixel)
        {
            differing += captured[run][pixel].Mean == reference[pixel].Mean &&
                                 captured[run][pixel].Samples == reference[pixel].Samples
                             ? 0
                             : 1;
        }
        CHECK(differing == 0);
    }
}

TEST_CASE("A render graph capture stopped before its first band ends with a readable partial sample",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles]")
{
    // Stop can arrive while the scene is prepared; the capture then renders one band, so it has means to read back.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    constexpr uint64 REVISION = 7;
    constexpr uint32 CAPTURE_WIDTH = 1024;
    constexpr uint32 CAPTURE_HEIGHT = 64;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasRayTiles == true);
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
    settings.TileNanoseconds = 1;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, CAPTURE_WIDTH, CAPTURE_HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    capture.Stop();
    const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, REVISION);
    CAPTURE(capture.GetProblem(), capture.GetStatus());
    CHECK(phase == renderer::RenderGraphCapturePhase::Stopped);
    CHECK(capture.GetInfo().SubmittedSamples == 0);
    CHECK(capture.GetInfo().MinimumSamples == 0);
    CHECK(capture.GetInfo().FailedPixels == 0);
    CHECK(capture.GetPixels().GetSize() == usize{CAPTURE_WIDTH} * CAPTURE_HEIGHT);
}

TEST_CASE("A render graph capture bands a ray pass that starts from a visibility buffer",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles][visibility-buffer]")
{
    // The first band is prepared before any whole-image sequence has given the ray job its visibility views, so
    // preparing the band must attach them itself. Otherwise every Render returns NotReady and the capture stays in
    // Rendering. The bands' raster producer runs again for each band and must not change the means.
    PackageLocation location{LUDUS_RG3_VISIBILITY_SECONDARY_RAYS_TEMPLATE_DIRECTORY,
                             "rg2_visibility_secondary_rays_template.lurgrt"};
    CornellBox room;
    // The room does not fill the frame: a sky lights the pixels whose visibility ID is empty.
    constexpr float32 SKY_RADIANCE = .5F;
    room.Inputs.Environment = {SKY_RADIANCE, SKY_RADIANCE, SKY_RADIANCE};
    SECTION("visibility_secondary_rays")
    {
        // This graph shows emission only: let every surface emit its colour, so each pixel depends on its own hit.
        constexpr float32 EMITTED_FRACTION = .1F;
        for (renderer::SceneShaderMaterial& material : room.Materials)
        {
            if (material.Emission == math::Vector3{})
            {
                material.Emission = material.BaseColor * EMITTED_FRACTION;
                material.IsEmissionTwoSided = true;
            }
        }
    }
    SECTION("tiled_vbuffer_nee")
    {
        location = {LUDUS_RG3_TILED_VBUFFER_NEE_TEMPLATE_DIRECTORY, "rg2_tiled_vbuffer_nee_template.lurgrt"};
    }
    // Both templates trace native ray queries, so devices without them skip.
    GraphGpuFixture fixture;
    constexpr uint64 REVISION = 7;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(programs.HasRayTiles == true);
    // The template also exports its visibility IDs, so name the accumulated output.
    uint32 output = format::ABSENT;
    for (const format::Pass& pass : plan.Passes)
    {
        output = pass.Program == format::Technique::RayTracing ? pass.Color : output;
    }
    REQUIRE(output != format::ABSENT);
    constexpr uint32 FEW_TILES = 2;
    constexpr uint64 IMMEDIATE_TILE_NANOSECONDS = 1;
    // Whole images, authored bands, and automatic bands that a one-nanosecond target keeps at the smallest size: as
    // many rows of the narrow image as hold MIN_CAPTURE_TILE_CELLS.
    const renderer::RenderGraphRayTileGrid grid =
        renderer::internal::MakeCaptureTileGrid(WIDTH,
                                                HEIGHT,
                                                programs.RayCompute.WorkgroupSize[0],
                                                programs.RayCompute.WorkgroupSize[1]);
    const uint32 rowsPerTile = (renderer::internal::MIN_CAPTURE_TILE_CELLS - 1) / grid.Columns + 1;
    const uint32 finestTiles = (grid.Rows - 1) / rowsPerTile + 1;
    REQUIRE(finestTiles > FEW_TILES);
    const StaticArray<uint32, 3> requestedTiles{{1, FEW_TILES, 0}};
    const StaticArray<uint32, 3> finalTiles{{1, FEW_TILES, finestTiles}};
    StaticArray<Array<renderer::RenderGraphCapturePixel>, 3> captured;
    for (usize run = 0; run < requestedTiles.GetSize(); ++run)
    {
        renderer::RenderGraphCaptureSettings settings;
        settings.Output = output;
        settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
        settings.TileCount = requestedTiles[run];
        settings.TileNanoseconds = IMMEDIATE_TILE_NANOSECONDS;
        renderer::RenderGraphCapture capture;
        const rhi::RasterStatus started =
            capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
        REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
        CAPTURE(requestedTiles[run]);
        const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, REVISION);
        CAPTURE(capture.GetProblem(), capture.GetStatus());
        REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
        const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
        CHECK(info.TileCount == finalTiles[run]);
        CHECK(info.MinimumSamples == CAPTURE_TARGET_SAMPLES);
        CHECK(info.FailedPixels == 0);
        const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
        REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
        REQUIRE(captured[run].TryResize(pixels.GetSize()) == true);
        for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
        {
            captured[run][pixel] = pixels[pixel];
        }
    }
    usize lit = 0;
    for (const renderer::RenderGraphCapturePixel& pixel : captured[0])
    {
        lit += pixel.Mean == math::Vector3{} ? 0 : 1;
    }
    CHECK(lit > captured[0].GetSize() / 2);
    for (usize run = 1; run < captured.GetSize(); ++run)
    {
        CAPTURE(requestedTiles[run]);
        usize differing = 0;
        for (usize pixel = 0; pixel < captured[0].GetSize(); ++pixel)
        {
            differing += captured[run][pixel].Mean == captured[0][pixel].Mean &&
                                 captured[run][pixel].Samples == captured[0][pixel].Samples
                             ? 0
                             : 1;
        }
        CHECK(differing == 0);
    }
}

TEST_CASE("A render graph capture of a package without bands renders whole samples when they are cheap",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles]")
{
    // Measured bands need tiled kernels; a pre-28 package falls back to the workload estimate, which needs one
    // band for the small room.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    programs.HasRayTiles = false;
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TargetSamples = CAPTURE_TARGET_SAMPLES;
    renderer::RenderGraphCapture capture;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    constexpr uint64 REVISION = 7;
    const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, REVISION);
    CAPTURE(capture.GetProblem(), capture.GetStatus());
    REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
    CHECK(capture.GetInfo().TileCount == 1);
    CHECK(capture.GetInfo().LongestTileNanoseconds == 0);
}

TEST_CASE("A tiled render graph counts a sample once every band was submitted",
          "[render-graph][gpu][render-graph-tiles]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
    CHECK(live.Graph.SetRayTileCount(0) == rhi::RasterStatus::InvalidDescription);
    CHECK(live.Graph.SetRayTileCount(renderer::MAX_RENDER_GRAPH_RAY_TILES + 1) ==
          rhi::RasterStatus::InvalidDescription);
    renderer::RenderGraphRayWorkload workload;
    REQUIRE(live.Graph.GetRayWorkload(workload) == rhi::RasterStatus::Ready);
    // Every pass renders at the drawable extent; the room's ceiling light is emissive geometry.
    CHECK(workload.Pixels == uint64{WIDTH} * HEIGHT * live.Plan.Passes.GetSize());
    CHECK(workload.Lights > 0);
    constexpr uint32 TILES = 3;
    REQUIRE(live.Graph.SetRayTileCount(TILES) == rhi::RasterStatus::Ready);
    for (uint32 band = 0; band + 1 < TILES; ++band)
    {
        RenderPreparedFrame(live.Graph, fixture);
        CHECK(live.Graph.GetSubmittedRaySamples() == 0);
        CHECK(live.Graph.HasPendingSamples() == true);
        // The band layout changes only at a sample boundary.
        CHECK(live.Graph.SetRayTileCount(1) == rhi::RasterStatus::InvalidState);
    }
    RenderPreparedFrame(live.Graph, fixture);
    CHECK(live.Graph.GetSubmittedRaySamples() == 1);
    // Every pixel committed exactly one sample, in whichever band it was dispatched.
    Array<math::Vector4> records;
    ReadAccumulation(live.Graph, fixture, 0, records);
    usize wrong = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        uint32 count = 0;
        std::memcpy(&count, &records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS].W, sizeof(count));
        wrong += count == 1 ? 0 : 1;
    }
    CHECK(wrong == 0);
    CHECK(live.Graph.SetRayTileCount(1) == rhi::RasterStatus::Ready);
    RenderPreparedFrame(live.Graph, fixture);
    CHECK(live.Graph.GetSubmittedRaySamples() == 2);
}

TEST_CASE("A render graph's bands of grid cells may change size within a sample",
          "[render-graph][gpu][render-graph-tiles]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    MakeRoomGlossyWithoutSky(room);
    PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
    constexpr renderer::RenderGraphRayTileGrid GRID{ .Columns = 5, .Rows = 3 };
    CHECK(live.Graph.SetRayTileGrid({ .Columns = 0, .Rows = 1 }) == rhi::RasterStatus::InvalidDescription);
    CHECK(live.Graph.SetRayTileGrid(
    {
        .Columns = 1,
        .Rows = renderer::MAX_RENDER_GRAPH_RAY_TILE_GRID_EXTENT + 1,
    }) == rhi::RasterStatus::InvalidDescription);
    CHECK(live.Graph.SetRayTileCells(0) == rhi::RasterStatus::InvalidDescription);
    REQUIRE(live.Graph.SetRayTileGrid(GRID) == rhi::RasterStatus::Ready);
    // Part of a row, the rest of that row though more was asked for, then whole rows to the end.
    struct Band final
    {
        uint32 Cells = 0;
        uint32 NextCell = 0;
    };
    constexpr StaticArray<Band, 3> BANDS{{
        { .Cells = 2, .NextCell = 2 },
        { .Cells = GRID.Columns * 2, .NextCell = GRID.Columns },
        { .Cells = GRID.Columns * GRID.Rows, .NextCell = 0 },
    }};
    for (const Band& band : BANDS)
    {
        CHECK(live.Graph.GetSubmittedRaySamples() == 0);
        REQUIRE(live.Graph.SetRayTileCells(band.Cells) == rhi::RasterStatus::Ready);
        RenderPreparedFrame(live.Graph, fixture);
        CHECK(live.Graph.GetNextRayTileCell() == band.NextCell);
        // The grid changes only at a sample boundary.
        CHECK(live.Graph.SetRayTileGrid(GRID) ==
              (band.NextCell == 0 ? rhi::RasterStatus::Ready : rhi::RasterStatus::InvalidState));
    }
    CHECK(live.Graph.GetSubmittedRaySamples() == 1);
    Array<math::Vector4> records;
    ReadAccumulation(live.Graph, fixture, 0, records);
    usize wrong = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        uint32 count = 0;
        std::memcpy(&count, &records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS].W, sizeof(count));
        wrong += count == 1 ? 0 : 1;
    }
    CHECK(wrong == 0);
}

TEST_CASE("A render graph capture refuses bands that its package's ray kernels cannot dispatch",
          "[render-graph][gpu][render-graph-capture][render-graph-tiles]")
{
    GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(POLYGONAL_LIGHT_SAMPLING_TEMPLATE);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    // Kernels cooked before package version 28 cover the whole image on every dispatch.
    programs.HasRayTiles = false;
    renderer::RenderGraphCaptureSettings settings;
    settings.Output = GetClampedMisOutput(plan);
    settings.TileCount = 2;
    renderer::RenderGraphCapture capture;
    CHECK(capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings) ==
          rhi::RasterStatus::Unsupported);
    CHECK(capture.GetPhase() == renderer::RenderGraphCapturePhase::Failed);
    CHECK(capture.GetProblem() == renderer::RenderGraphCaptureProblem::UntiledPackage);
    settings.TileCount = renderer::MAX_RENDER_GRAPH_RAY_TILES + 1;
    CHECK(capture.Start(fixture.Device, fixture.Surface, plan, programs, WIDTH, HEIGHT, settings) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(capture.GetProblem() == renderer::RenderGraphCaptureProblem::InvalidSettings);
}

namespace
{
/// Poll a graph's failure summary of one ray pass until its read-back completes.
renderer::RenderGraphRayFailures ReadRayFailures(renderer::RenderGraph& inoutGraph, uint32 pass)
{
    renderer::RenderGraphRayFailures failures;
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus status = inoutGraph.PollRayFailures(pass, failures);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < TRAVERSAL_TIMEOUT)
    {
        status = inoutGraph.PollRayFailures(pass, failures);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    return failures;
}

/// Pixels of a ray pass whose accumulation latched the failure colour (an odd history tag).
usize CountLatchedPixels(const renderer::RenderGraph& graph, const GraphGpuFixture& fixture, uint32 pass)
{
    Array<math::Vector4> records;
    ReadAccumulation(graph, fixture, pass, records);
    usize latched = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        latched +=
            static_cast<uint32>(records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS + 1].W) % 2 == 1 ? 1 : 0;
    }
    return latched;
}
} // namespace

TEST_CASE("Latched graph pixels name the check that failed them",
          "[render-graph][gpu][render-graph-failures][polygonal-light-sampling]")
{
    GraphGpuFixture fixture(false, false);
    SECTION("the polygonal-light template beyond its visibility budget")
    {
        // 32 emissive triangles need 64 shadow queries per MIS invocation; the interactive budget is 16.
        const ManyEmitterRoom room;
        PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
        RenderFrame(live.Graph, fixture);
        const renderer::RenderGraphRayFailures failures = ReadRayFailures(live.Graph, 0);
        const usize latched = CountLatchedPixels(live.Graph, fixture, 0);
        constexpr uint32 BUDGET = static_cast<uint32>(renderer::RenderGraphFailureReason::VisibilityBudget);
        REQUIRE(latched > 0);
        // Every latched pixel is counted once, under the reason its shader recorded.
        CHECK(failures.TotalPixels == latched);
        CHECK(failures.Pixels[BUDGET] == latched);
        CHECK(failures.MainReason == BUDGET);
        // A latched pixel never samples again: a later frame counts only the pixels that latch in it.
        RenderFrame(live.Graph, fixture);
        const renderer::RenderGraphRayFailures later = ReadRayFailures(live.Graph, 0);
        CHECK(later.TotalPixels == CountLatchedPixels(live.Graph, fixture, 0));
        CHECK(later.TotalPixels >= latched);
    }
    SECTION("a lit room within every budget")
    {
        CornellBox room;
        MakeRoomGlossyWithoutSky(room);
        PreparedGraph live(fixture, POLYGONAL_LIGHT_SAMPLING_TEMPLATE, room, 1);
        constexpr uint32 FRAMES = 2;
        for (uint32 frame = 0; frame < FRAMES; ++frame)
        {
            RenderFrame(live.Graph, fixture);
        }
        CHECK(CountLatchedPixels(live.Graph, fixture, 0) == 0);
        CHECK(ReadRayFailures(live.Graph, 0).TotalPixels == 0);
    }
}

namespace
{
// slice-sampling-luminaire template tests. Thanks to Shlomi Steinberg, "Slice Sampling: Importance sampling with an
// auxiliary map" (draft, University of Waterloo), section 6: the template lights the room with the scene's analytic
// directional LED panels (renderer::PanelLuminaire) and exports a defensive slice-sampling mixture (Eq. 15), slice
// sampling alone and uniform panel-area sampling. Every pass is a shade pass; the first also records the primary hit.
// The proposals' unbiasedness on raw linear irradiance is checked in slice_sampling_luminaire_estimator_tests.cpp.
constexpr usize SLICE_SAMPLING_OUTPUT_COUNT = 3;
constexpr usize SLICE_SAMPLING_DEFENSIVE = 0;
constexpr usize SLICE_SAMPLING_ALONE = 1;
constexpr usize SLICE_SAMPLING_UNIFORM_AREA = 2;
// NOLINTNEXTLINE(bugprone-throwing-static-initialization): string views of compile-time paths
const PackageLocation SLICE_SAMPLING_LUMINAIRE_TEMPLATE{LUDUS_RG3_SLICE_SAMPLING_LUMINAIRE_TEMPLATE_DIRECTORY,
                                                        "rg2_slice_sampling_luminaire_template.lurgrt"};

/// The Cornell box's luminaire: a 0.7 x 0.7 panel facing down at y = 0.97, just below the ceiling light, with a new
/// World luminaire's beam profile. slice_sampling_luminaire_estimators.slang tests the same panel.
renderer::PanelLuminaire MakeCornellLuminaire()
{
    renderer::PanelLuminaire luminaire;
    luminaire.SourceId = 1;
    luminaire.CenterWorld = {0, .97F, 0};
    luminaire.TangentWorld = {1, 0, 0};
    luminaire.BitangentWorld = {0, 0, 1};
    return luminaire;
}

/// Mean linear radiance of one tone-mapped RGBA8 image's left (isRight false) or right third of columns.
math::Vector3 ComputeSideMeanRadiance(const Array<uint8>& pixels, uint32 width, bool isRight)
{
    constexpr uint32 SIDE_FRACTION = 3;
    constexpr usize CHANNELS = 4;
    const uint32 sideWidth = width / SIDE_FRACTION;
    const uint32 firstColumn = isRight == true ? width - sideWidth : 0;
    const usize rows = pixels.GetSize() / (usize{width} * CHANNELS);
    math::Vector3 sum{};
    for (usize row = 0; row < rows; ++row)
    {
        for (uint32 column = firstColumn; column < firstColumn + sideWidth; ++column)
        {
            const usize address = (row * width + column) * CHANNELS;
            sum = sum + math::Vector3{DecodeToneMapped(pixels[address]),
                                      DecodeToneMapped(pixels[address + 1]),
                                      DecodeToneMapped(pixels[address + 2])};
        }
    }
    return sum / static_cast<float32>(rows * sideWidth);
}

/// Render frameCount frames of the template and read each output's running mean after the last one. The template's
/// three passes write its three outputs in output order.
void RenderSliceSamplingOutputs(PreparedGraph& inoutTemplate,
                                const GraphGpuFixture& fixture,
                                usize frameCount,
                                StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT>& outPixels)
{
    REQUIRE(inoutTemplate.Plan.Passes.GetSize() == SLICE_SAMPLING_OUTPUT_COUNT);
    StaticArray<uint32, SLICE_SAMPLING_OUTPUT_COUNT> exports{};
    for (usize output = 0; output < SLICE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        exports[output] = inoutTemplate.Plan.Passes[output].Color;
        REQUIRE(exports[output] < inoutTemplate.Plan.Resources.GetSize());
        REQUIRE(inoutTemplate.Plan.Resources[exports[output]].IsExported == 1);
    }
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutTemplate.Graph, fixture);
    }
    for (usize output = 0; output < SLICE_SAMPLING_OUTPUT_COUNT; ++output)
    {
        ReadExport(inoutTemplate.Graph, fixture, exports[output], {}, outPixels[output]);
        // Invalid hit records, exhausted budgets and failed queries would show magenta.
        REQUIRE(CountFailurePixels(outPixels[output]) == 0);
    }
}
} // namespace

TEST_CASE("The slice-sampling-luminaire template lights the room with its panel through three compute-BVH passes",
          "[render-graph][gpu][slice-sampling-luminaire][template]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    const renderer::PanelLuminaire panel = MakeCornellLuminaire();
    room.Inputs.Luminaires = {&panel, 1};
    PreparedGraph luminaire(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 1);
    CheckSameStage(
        luminaire.Programs.RayCompute,
        packages::rg2_slice_sampling_luminaire_template::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                      shaders::renderer_composite::Fragment())
            .RayCompute);
    REQUIRE(luminaire.Programs.HasPersistentRayBuffers == true);
    // Every pass walks the compute BVH and accumulates its own output.
    REQUIRE(renderer::RequiresHardwareRayTracing(luminaire.Plan) == false);
    REQUIRE(renderer::UsesRayTracing(luminaire.Plan) == true);
    for (usize pass = 0; pass < luminaire.Plan.Passes.GetSize(); ++pass)
    {
        INFO("pass " << pass);
        CHECK(luminaire.Plan.Passes[pass].Program == format::Technique::RayTracing);
        CHECK(luminaire.Plan.Passes[pass].Traversal == format::RayTraversal::ComputeBvh);
        CHECK(luminaire.Plan.Passes[pass].AccumulationSamples > 0);
    }
    constexpr usize FRAME_COUNT = 256;
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> pixels;
    RenderSliceSamplingOutputs(luminaire, fixture, FRAME_COUNT, pixels);
    const math::Vector3 defensive = ComputeMeanRadiance(pixels[SLICE_SAMPLING_DEFENSIVE]);
    const math::Vector3 slice = ComputeMeanRadiance(pixels[SLICE_SAMPLING_ALONE]);
    const math::Vector3 area = ComputeMeanRadiance(pixels[SLICE_SAMPLING_UNIFORM_AREA]);
    INFO("defensive mean=" << defensive.X << ',' << defensive.Y << ',' << defensive.Z << ", slice mean=" << slice.X
                           << ',' << slice.Y << ',' << slice.Z << ", uniform area mean=" << area.X << ',' << area.Y
                           << ',' << area.Z);
    // The panel's footprints light the floor and the block; the ceiling light is only seen directly.
    constexpr float32 MINIMUM_MEAN_RADIANCE = .01F;
    REQUIRE(defensive.X > MINIMUM_MEAN_RADIANCE);
    // Both low-variance proposals estimate the same image after 256 samples per pixel. The mixture differs from slice
    // sampling alone only through the far tails that uniform seeds miss, which are below a display step here.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .02F;
    CheckMeansAgree(slice, defensive, RELATIVE_MEAN_TOLERANCE);
    // Uniform area sampling is unbiased too, but at 256 samples most pixels' running means are still noisy, and the
    // tone mapping of a noisy mean is biased; the raw estimators' agreement is checked in linear float elsewhere.
    constexpr float32 NOISY_RELATIVE_MEAN_TOLERANCE = .15F;
    CheckMeansAgree(area, defensive, NOISY_RELATIVE_MEAN_TOLERANCE);
}

TEST_CASE("Slice sampling the template's luminaire has far less error than uniform panel-area sampling",
          "[render-graph][gpu][slice-sampling-luminaire][template]")
{
    // Steinberg's section 6.4: a narrow, position-dependent beam profile lights each receiver from small panel regions
    // that uniform area sampling rarely hits, while slice sampling proposes them directly. Compare low-sample images
    // of each output with an independent converged defensive image, whose scene revision reseeds sampling.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    const renderer::PanelLuminaire panel = MakeCornellLuminaire();
    room.Inputs.Luminaires = {&panel, 1};
    constexpr usize LOW_FRAME_COUNT = 16;
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> pixels;
    {
        PreparedGraph luminaire(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 1);
        RenderSliceSamplingOutputs(luminaire, fixture, LOW_FRAME_COUNT, pixels);
    }
    constexpr uint64 CONVERGED_REVISION = 2;
    constexpr usize CONVERGED_FRAME_COUNT = 1024;
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> converged;
    {
        PreparedGraph convergedGraph(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, CONVERGED_REVISION);
        RenderSliceSamplingOutputs(convergedGraph, fixture, CONVERGED_FRAME_COUNT, converged);
    }
    const Array<uint8>& reference = converged[SLICE_SAMPLING_DEFENSIVE];
    const float64 defensive = ComputeDisplayMeanSquaredError(pixels[SLICE_SAMPLING_DEFENSIVE], reference);
    const float64 slice = ComputeDisplayMeanSquaredError(pixels[SLICE_SAMPLING_ALONE], reference);
    const float64 area = ComputeDisplayMeanSquaredError(pixels[SLICE_SAMPLING_UNIFORM_AREA], reference);
    INFO("mean squared error at " << LOW_FRAME_COUNT << " samples, tone-mapped: defensive slice sampling=" << defensive
                                  << ", slice sampling=" << slice << ", uniform area=" << area);
    // Pixel jitter and shadow edges add noise that every output shares, so the image error ratio is far smaller than
    // the per-sample variance ratio of the raw estimators.
    constexpr float64 ERROR_REDUCTION = 4;
    CHECK(defensive * ERROR_REDUCTION < area);
    CHECK(slice * ERROR_REDUCTION < area);
}

TEST_CASE("The slice-sampling-luminaire template lights the room from the scene's luminaires only",
          "[render-graph][gpu][slice-sampling-luminaire][template]")
{
    // The panel is scene data, not a shader constant: without a luminaire only the ceiling light's own emission is
    // seen, and a panel moved onto the red left wall, facing the green right wall, lights that wall instead of the
    // floor. Two panels split one sample between them by uniform selection.
    GraphGpuFixture fixture(false, false);
    constexpr usize FRAME_COUNT = 64;
    CornellBox room;
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> unlit;
    {
        PreparedGraph graph(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 1);
        RenderSliceSamplingOutputs(graph, fixture, FRAME_COUNT, unlit);
    }
    const renderer::PanelLuminaire ceiling = MakeCornellLuminaire();
    room.Inputs.Luminaires = {&ceiling, 1};
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> lit;
    {
        PreparedGraph graph(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 2);
        RenderSliceSamplingOutputs(graph, fixture, FRAME_COUNT, lit);
    }
    renderer::PanelLuminaire wall = MakeCornellLuminaire();
    wall.SourceId = 2;
    wall.CenterWorld = {-.97F, 0, 0};
    // cross(tangent, bitangent) = +X: the panel faces the green wall.
    wall.TangentWorld = {0, 0, 1};
    wall.BitangentWorld = {0, -1, 0};
    room.Inputs.Luminaires = {&wall, 1};
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> moved;
    {
        PreparedGraph graph(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 3);
        RenderSliceSamplingOutputs(graph, fixture, FRAME_COUNT, moved);
    }
    const StaticArray<renderer::PanelLuminaire, 2> both{{ceiling, wall}};
    room.Inputs.Luminaires = {both.GetData(), both.GetSize()};
    StaticArray<Array<uint8>, SLICE_SAMPLING_OUTPUT_COUNT> paired;
    {
        PreparedGraph graph(fixture, SLICE_SAMPLING_LUMINAIRE_TEMPLATE, room, 4);
        RenderSliceSamplingOutputs(graph, fixture, FRAME_COUNT, paired);
    }
    const math::Vector3 unlitMean = ComputeMeanRadiance(unlit[SLICE_SAMPLING_DEFENSIVE]);
    const math::Vector3 litMean = ComputeMeanRadiance(lit[SLICE_SAMPLING_DEFENSIVE]);
    const math::Vector3 movedMean = ComputeMeanRadiance(moved[SLICE_SAMPLING_DEFENSIVE]);
    const math::Vector3 pairedMean = ComputeMeanRadiance(paired[SLICE_SAMPLING_DEFENSIVE]);
    const math::Vector3 unlitRight = ComputeSideMeanRadiance(unlit[SLICE_SAMPLING_DEFENSIVE], WIDTH, true);
    const math::Vector3 litRight = ComputeSideMeanRadiance(lit[SLICE_SAMPLING_DEFENSIVE], WIDTH, true);
    const math::Vector3 movedRight = ComputeSideMeanRadiance(moved[SLICE_SAMPLING_DEFENSIVE], WIDTH, true);
    INFO("mean green: unlit=" << unlitMean.Y << ", ceiling panel=" << litMean.Y << ", wall panel=" << movedMean.Y
                              << ", both=" << pairedMean.Y << "; right third green: unlit=" << unlitRight.Y
                              << ", ceiling panel=" << litRight.Y << ", wall panel=" << movedRight.Y);
    // Without a luminaire only the visible ceiling light remains; each panel adds its own light to the room.
    constexpr float32 MINIMUM_PANEL_GAIN = .005F;
    CHECK(litMean.Y - unlitMean.Y > MINIMUM_PANEL_GAIN);
    CHECK(movedMean.Y - unlitMean.Y > MINIMUM_PANEL_GAIN);
    // The wall panel lights the green wall on the image's right far more than the ceiling panel does.
    constexpr float32 MOVED_GAIN = 4;
    CHECK(movedRight.Y - unlitRight.Y > MOVED_GAIN * (litRight.Y - unlitRight.Y) + MINIMUM_PANEL_GAIN);
    // Two panels light the room more than either alone: uniform selection keeps the estimate the sum of both.
    CHECK(pairedMean.Y - unlitMean.Y > litMean.Y - unlitMean.Y);
    CHECK(pairedMean.Y - unlitMean.Y > movedMean.Y - unlitMean.Y);
}

namespace
{
/// The native-multi-query fixture: one scene compute pass tracing camera paths of up to three surfaces, each with a
/// closest query, a light sample and a visibility query.
constexpr PackageLocation NATIVE_MULTI_QUERY{LUDUS_RG3_NATIVE_MULTI_QUERY_DIRECTORY, "rg2_native_multi_query.lurgrt"};
constexpr usize NATIVE_MULTI_QUERY_FRAMES = 8;

/// Render the fixture's frames in a fresh graph and read its last sample per pixel.
void RenderNativeMultiQuery(const GraphGpuFixture& fixture,
                            const CornellBox& room,
                            Array<math::Vector4>& outRecords,
                            renderer::RenderGraphRayFailures& outFailures)
{
    PreparedGraph graph(fixture, NATIVE_MULTI_QUERY, room, 1);
    REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == true);
    for (usize frame = 0; frame < NATIVE_MULTI_QUERY_FRAMES; ++frame)
    {
        RenderFrame(graph.Graph, fixture);
    }
    outFailures = ReadRayFailures(graph.Graph, 0);
    ReadAccumulation(graph.Graph, fixture, 0, outRecords);
}
} // namespace

TEST_CASE("Native ray queries keep their results with several surface and visibility queries per invocation",
          "[render-graph][gpu][native-ray-queries]")
{
    // Inlined into a large merged Metal kernel, native ray queries corrupted live state on an Apple M5: the
    // steinberg-physical-optics template's camera paths returned infinite radiance and failures without a reason, in
    // pixels that differed between identical runs. The Metal translation now keeps every query in the renderer's
    // out-of-line TraceNative, and rejects a kernel that would inline one.
    GraphGpuFixture fixture;
    CornellBox room;
    {
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(NATIVE_MULTI_QUERY);
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const std::string_view metal = programs.RayCompute.Artifact.Msl;
        // Metal profiles only; a Vulkan package carries SPIR-V.
        if (metal.empty() == false)
        {
            constexpr std::string_view QUERY = "raytracing::intersection_query<";
            constexpr std::string_view NOINLINE = "__attribute__((noinline))";
            const usize kernel = metal.find("kernel void ");
            const usize query = metal.find(QUERY);
            REQUIRE(kernel != std::string_view::npos);
            REQUIRE(query < kernel);
            CHECK(metal.find(QUERY, kernel) == std::string_view::npos);
            // The function that declares the query is the one that follows the last attribute line before it.
            const usize attribute = metal.rfind("__attribute__((", query);
            REQUIRE(attribute != std::string_view::npos);
            CHECK(metal.substr(attribute, NOINLINE.size()) == NOINLINE);
        }
    }
    Array<math::Vector4> first;
    renderer::RenderGraphRayFailures firstFailures;
    RenderNativeMultiQuery(fixture, room, first, firstFailures);
    CHECK(firstFailures.TotalPixels == 0);
    // An identical graph traces the same rays, so every pixel's sample repeats bit for bit.
    Array<math::Vector4> second;
    renderer::RenderGraphRayFailures secondFailures;
    RenderNativeMultiQuery(fixture, room, second, secondFailures);
    CHECK(secondFailures.TotalPixels == 0);
    REQUIRE(first.GetSize() == second.GetSize());
    usize differingPixels = 0;
    usize litPixels = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        const usize address = pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS;
        const math::Vector4& sample = first[address];
        const math::Vector4& repeated = second[address];
        const bool isSame = sample.X == repeated.X && sample.Y == repeated.Y && sample.Z == repeated.Z &&
                            first[address + 1].W == second[address + 1].W;
        differingPixels += isSame == true ? 0 : 1;
        litPixels += sample.X + sample.Y + sample.Z > 0 ? 1 : 0;
    }
    INFO("differing pixels " << differingPixels << ", lit pixels " << litPixels);
    CHECK(differingPixels == 0);
    // The room's walls, lit by its ceiling light directly and through bounces, fill most of the view.
    CHECK(litPixels * 2 > usize{WIDTH} * HEIGHT);
}

// restir-gi template tests. Thanks to Yaobin Ouyang, Shiqiu Liu, Markus Kettunen, Matt Pharr and Jacopo Pantaleoni,
// "ReSTIR GI: Path Resampling for Real-Time Path Tracing", Computer Graphics Forum 40(8), 2021,
// https://doi.org/10.1111/cgf.14378 . The diffuse Cornell box is lit by its ceiling light alone, so a large part of
// what the walls show arrives through bounces.
namespace
{
constexpr PackageLocation RESTIR_GI_PAIRWISE{LUDUS_RG3_RESTIR_GI_PAIRWISE_DIRECTORY, "rg2_restir_gi_pairwise.lurgrt"};
constexpr PackageLocation RESTIR_GI_TEMPLATE{LUDUS_RG3_RESTIR_GI_TEMPLATE_DIRECTORY, "rg2_restir_gi_template.lurgrt"};
constexpr PackageLocation RESTIR_GI_NO_REUSE{LUDUS_RG3_RESTIR_GI_NO_REUSE_DIRECTORY, "rg2_restir_gi_no_reuse.lurgrt"};
constexpr PackageLocation RESTIR_GI_PRODUCTION{LUDUS_RG3_RESTIR_GI_PRODUCTION_DIRECTORY,
                                               "rg2_restir_gi_production.lurgrt"};
constexpr PackageLocation RESTIR_GI_BIASED{LUDUS_RG3_RESTIR_GI_BIASED_DIRECTORY, "rg2_restir_gi_biased.lurgrt"};
// Initial samples, temporal reuse, spatial reuse and shading; only the last pass is presented.
constexpr usize RESTIR_GI_PASS_COUNT = 4;

/// Render frameCount more frames, require every pass to be failure-free and read the shade pass's accumulated sum of
/// linear radiance, one value per pixel, which must hold accumulatedCount frames.
void RenderRestirGiSums(PreparedGraph& inoutGraph,
                        const GraphGpuFixture& fixture,
                        // Incremental and total counts are independently checked against readback.
                        usize frameCount, // NOLINT(bugprone-easily-swappable-parameters)
                        usize accumulatedCount,
                        Array<math::Vector3>& outSums)
{
    const usize passCount = inoutGraph.Plan.Passes.GetSize();
    REQUIRE((passCount == RESTIR_GI_PASS_COUNT || passCount == 1));
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutGraph.Graph, fixture);
    }
    // Every pass reports its own failures; a later pass would otherwise hide an earlier one's.
    for (uint32 pass = 0; pass < passCount; ++pass)
    {
        const renderer::RenderGraphRayFailures failures = ReadRayFailures(inoutGraph.Graph, pass);
        INFO("pass " << pass << " failed pixels " << failures.TotalPixels << ", main reason " << failures.MainReason);
        REQUIRE(failures.TotalPixels == 0);
    }
    Array<math::Vector4> records;
    ReadAccumulation(inoutGraph.Graph, fixture, static_cast<uint32>(passCount - 1), records);
    REQUIRE(outSums.TryResize(usize{WIDTH} * HEIGHT) == true);
    for (usize pixel = 0; pixel < outSums.GetSize(); ++pixel)
    {
        const math::Vector4& sum = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        uint32 count = 0;
        std::memcpy(&count, &sum.W, sizeof(count));
        REQUIRE(count == accumulatedCount);
        outSums[pixel] = math::Vector3{sum.X, sum.Y, sum.Z};
    }
}

/// Render frameCount frames and read the shade pass's running mean of linear radiance, one value per pixel.
void RenderRestirGiMean(PreparedGraph& inoutGraph,
                        const GraphGpuFixture& fixture,
                        usize frameCount,
                        Array<math::Vector3>& outMean)
{
    RenderRestirGiSums(inoutGraph, fixture, frameCount, frameCount, outMean);
    for (math::Vector3& pixel : outMean)
    {
        pixel = pixel / static_cast<float32>(frameCount);
    }
}

/// Render frameCount frames and read the last frame's radiance alone: the difference of the last two running sums.
void RenderRestirGiLastFrame(PreparedGraph& inoutGraph,
                             const GraphGpuFixture& fixture,
                             usize frameCount,
                             Array<math::Vector3>& outFrame)
{
    REQUIRE(frameCount > 1);
    Array<math::Vector3> previous;
    RenderRestirGiSums(inoutGraph, fixture, frameCount - 1, frameCount - 1, previous);
    RenderRestirGiSums(inoutGraph, fixture, 1, frameCount, outFrame);
    for (usize pixel = 0; pixel < outFrame.GetSize(); ++pixel)
    {
        outFrame[pixel] = outFrame[pixel] - previous[pixel];
    }
}

math::Vector3 ComputeImageMean(const Array<math::Vector3>& pixels)
{
    math::Vector3 sum{};
    for (const math::Vector3& pixel : pixels)
    {
        sum = sum + pixel;
    }
    return sum / static_cast<float32>(pixels.GetSize());
}

/// Mean squared error of linear radiance against a converged image, over pixels and RGB channels.
float64 ComputeLinearMeanSquaredError(const Array<math::Vector3>& pixels, const Array<math::Vector3>& converged)
{
    REQUIRE(pixels.GetSize() == converged.GetSize());
    float64 sum = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const math::Vector3 difference = pixels[pixel] - converged[pixel];
        const float64 x = static_cast<float64>(difference.X);
        const float64 y = static_cast<float64>(difference.Y);
        const float64 z = static_cast<float64>(difference.Z);
        sum += x * x + y * y + z * z;
    }
    constexpr float64 CHANNEL_COUNT = 3;
    return sum / (static_cast<float64>(pixels.GetSize()) * CHANNEL_COUNT);
}
} // namespace

TEST_CASE("The ReSTIR GI template's unbiased reuse converges to its estimator without reuse",
          "[render-graph][gpu][restir-gi][template]")
{
    // Without temporal and spatial reuse every pixel keeps its own initial sample, whose weight is the inverse source
    // PDF: plain Monte Carlo with the same direct lighting and sample-point paths. Unbiased reuse (the reconnection
    // Jacobian, visibility rays and the count Z) must estimate the same image; a missing Jacobian brightens corners
    // and darkens open walls (the paper's Figure 7), and a wrong Z scales whole regions.
    const uint32 variant = GENERATE(0U, 1U, 2U);
    const bool isProduction = variant == 1;
    INFO("GI configuration " << variant);
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize FRAME_COUNT = 256;
    // One graph at a time: each holds its own scene copy and buffers within the device's resource budget.
    Array<math::Vector3> reused;
    {
        PreparedGraph restir(fixture,
                             variant == 2           ? RESTIR_GI_PAIRWISE
                             : isProduction == true ? RESTIR_GI_PRODUCTION
                                                    : RESTIR_GI_TEMPLATE,
                             room,
                             1);
        REQUIRE(restir.Programs.HasPersistentRayBuffers == true);
        REQUIRE(renderer::RequiresHardwareRayTracing(restir.Plan) == true);
        for (usize pass = 0; pass < restir.Plan.Passes.GetSize(); ++pass)
        {
            INFO("pass " << pass);
            CHECK(restir.Plan.Passes[pass].Program == format::Technique::RayTracing);
            CHECK(restir.Plan.Passes[pass].Traversal == format::RayTraversal::NativeQuery);
            CHECK((restir.Plan.Passes[pass].AccumulationSamples > 0) == (pass == restir.Plan.Passes.GetSize() - 1));
        }
        RenderRestirGiMean(restir, fixture, FRAME_COUNT, reused);
    }
    Array<math::Vector3> independent;
    {
        PreparedGraph plain(fixture, RESTIR_GI_NO_REUSE, room, 1);
        RenderRestirGiMean(plain, fixture, FRAME_COUNT, independent);
    }
    const math::Vector3 mean = ComputeImageMean(reused);
    const math::Vector3 expected = ComputeImageMean(independent);
    INFO("reuse mean=" << mean.X << ',' << mean.Y << ',' << mean.Z << ", no-reuse mean=" << expected.X << ','
                       << expected.Y << ',' << expected.Z);
    constexpr float32 LIT_MEAN = .05F;
    REQUIRE(expected.Y > LIT_MEAN);
    // Reused samples are correlated across frames and pixels, so 256 frames hold fewer independent samples than
    // 256 plain ones; the image means still agree within 3%.
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .03F;
    CheckMeansAgree(mean, expected, RELATIVE_MEAN_TOLERANCE);
    // Agreement must not come from indirect lighting that is missing in both: the Veach and Guibas template estimates
    // the same direct lighting alone, which leaves the room clearly darker.
    PreparedGraph direct(fixture,
                         {LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY, "rg2_veach_guibas_mis_template.lurgrt"},
                         room,
                         1);
    StaticArray<Array<uint8>, VEACH_GUIBAS_OUTPUT_COUNT> directPixels;
    RenderVeachGuibasOutputs(direct, fixture, FRAME_COUNT, directPixels);
    const math::Vector3 directMean = ComputeMeanRadiance(directPixels[VEACH_GUIBAS_MIS]);
    INFO("direct-only mean=" << directMean.X << ',' << directMean.Y << ',' << directMean.Z);
    constexpr float32 MINIMUM_INDIRECT_GAIN = 1.15F;
    CHECK(mean.Y > MINIMUM_INDIRECT_GAIN * directMean.Y);
}

TEST_CASE("A ReSTIR GI frame has less error than a frame of its estimator without reuse",
          "[render-graph][gpu][restir-gi][template]")
{
    // The paper's central result (section 6, Figure 13): at one sample per pixel, a frame whose reservoirs have
    // resampled earlier frames and nearby pixels has much less error than one path-traced frame. Each image is a single
    // frame, the difference of the last two accumulated sums. The reference is an independent converged image: another
    // instance whose scene revision reseeds sampling.
    const bool isProduction = GENERATE(false, true);
    INFO("production configuration " << isProduction);
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize REFERENCE_FRAME_COUNT = 2048;
    // The paper shows frames after 32 frames of temporal resampling.
    constexpr usize FRAME_COUNT = 32;
    // One graph at a time: each holds its own scene copy and buffers within the device's resource budget.
    Array<math::Vector3> converged;
    {
        PreparedGraph reference(fixture, RESTIR_GI_NO_REUSE, room, 2);
        RenderRestirGiMean(reference, fixture, REFERENCE_FRAME_COUNT, converged);
    }
    Array<math::Vector3> reused;
    {
        PreparedGraph restir(fixture, isProduction == true ? RESTIR_GI_PRODUCTION : RESTIR_GI_TEMPLATE, room, 1);
        RenderRestirGiLastFrame(restir, fixture, FRAME_COUNT, reused);
    }
    Array<math::Vector3> independent;
    {
        PreparedGraph plain(fixture, RESTIR_GI_NO_REUSE, room, 1);
        RenderRestirGiLastFrame(plain, fixture, FRAME_COUNT, independent);
    }
    const float64 reuseError = ComputeLinearMeanSquaredError(reused, converged);
    const float64 plainError = ComputeLinearMeanSquaredError(independent, converged);
    INFO("reuse MSE=" << reuseError << ", no-reuse MSE=" << plainError);
    // Both frames share the direct lighting estimate, which reuse does not change, so the whole-image gain
    // understates the indirect one.
    constexpr float64 REQUIRED_ERROR_RATIO = .5;
    CHECK(reuseError < REQUIRED_ERROR_RATIO * plainError);
}

TEST_CASE("The ReSTIR GI template's biased reuse renders without visibility rays",
          "[render-graph][gpu][restir-gi][template]")
{
    // Section 4.3: the biased variant normalizes by every merged M and traces no visibility ray for reused samples.
    // In the closed box every wall sees every other one, so its bias stays small.
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize FRAME_COUNT = 256;
    Array<math::Vector3> reused;
    {
        PreparedGraph biased(fixture, RESTIR_GI_BIASED, room, 1);
        RenderRestirGiMean(biased, fixture, FRAME_COUNT, reused);
    }
    Array<math::Vector3> independent;
    {
        PreparedGraph plain(fixture, RESTIR_GI_NO_REUSE, room, 1);
        RenderRestirGiMean(plain, fixture, FRAME_COUNT, independent);
    }
    const math::Vector3 mean = ComputeImageMean(reused);
    const math::Vector3 expected = ComputeImageMean(independent);
    INFO("biased mean=" << mean.X << ',' << mean.Y << ',' << mean.Z << ", no-reuse mean=" << expected.X << ','
                        << expected.Y << ',' << expected.Z);
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .1F;
    CheckMeansAgree(mean, expected, RELATIVE_MEAN_TOLERANCE);
}

TEST_CASE("Production ReSTIR GI admits its maximum path depth with cosine sampling and a scattered target",
          "[render-graph][gpu][restir-gi][template]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    const PackageLocation maximum{LUDUS_RG3_RESTIR_GI_PRODUCTION_MAX_BOUNCES_DIRECTORY,
                                  "rg2_restir_gi_production_max_bounces.lurgrt"};
    PreparedGraph restir(fixture, maximum, room, 1);
    REQUIRE(restir.Plan.Passes.GetSize() == 1);
    // At maximum depth the fused kernel needs five surface queries: camera, sample point, two path continuations
    // and the visible point's direct-light BSDF ray. The source/target alternatives exercise the same budget.
    constexpr usize FRAME_COUNT = 32;
    Array<math::Vector3> mean;
    RenderRestirGiMean(restir, fixture, FRAME_COUNT, mean);
    constexpr float32 MINIMUM_ROOM_RADIANCE = .05F;
    CHECK(ComputeImageMean(mean).Y > MINIMUM_ROOM_RADIANCE);
}

namespace
{
constexpr usize OMV_TEST_COMPONENT_COUNT = 4;
constexpr usize OMV_TEST_ESTIMATOR_COUNT = 3;
constexpr uint32 OMV_TEST_WIDTH = 24;
constexpr uint32 OMV_TEST_HEIGHT = 16;
constexpr uint32 OMV_TEST_SAMPLES = 128;
constexpr StaticArray<PackageLocation, OMV_TEST_COMPONENT_COUNT> OMV_TEST_PACKAGES{{
    {LUDUS_RG3_ONE_MORE_VERTEX_NEE_TEMPLATE_DIRECTORY, "rg2_one_more_vertex_nee_template.lurgrt"},
    {LUDUS_RG3_ONE_MORE_VERTEX_COMPONENT_1_DIRECTORY, "rg2_one_more_vertex_component_1.lurgrt"},
    {LUDUS_RG3_ONE_MORE_VERTEX_COMPONENT_2_DIRECTORY, "rg2_one_more_vertex_component_2.lurgrt"},
    {LUDUS_RG3_ONE_MORE_VERTEX_COMPONENT_3_DIRECTORY, "rg2_one_more_vertex_component_3.lurgrt"},
}};

/// Independent CPU camera projection and sampling; mirrors the declared pixel footprint, not GPU scheduling.
rhi::RayInput MakeOmvOracleRay(const math::Matrix4& clipToWorld,
                               math::Vector3 eyeWorld,
                               uint32 pixel,
                               uint32 sample,
                               math::RandomKey key)
{
    const float32 jitterX = math::SampleFloat01(key, {pixel, sample, 0});
    const float32 jitterY = math::SampleFloat01(key, {pixel, sample, 1});
    const float32 x = 2 * (static_cast<float32>(pixel % OMV_TEST_WIDTH) + jitterX) / OMV_TEST_WIDTH - 1;
    const uint32 pixelRow = pixel / OMV_TEST_WIDTH;
    const float32 y = 1 - 2 * (static_cast<float32>(pixelRow) + jitterY) / OMV_TEST_HEIGHT;
    math::Vector4 nearWorld = clipToWorld * math::Vector4{x, y, 0, 1};
    math::Vector4 farWorld = clipToWorld * math::Vector4{x, y, 1, 1};
    nearWorld = nearWorld / nearWorld.W;
    farWorld = farWorld / farWorld.W;
    const math::Vector3 farOffsetWorld = math::Vector3{farWorld.X, farWorld.Y, farWorld.Z} - eyeWorld;
    const math::Vector3 nearOffsetWorld = math::Vector3{nearWorld.X, nearWorld.Y, nearWorld.Z} - eyeWorld;
    const math::Vector3 directionWorld = farOffsetWorld / math::Length(farOffsetWorld);
    rhi::RayInput ray;
    ray.Origin[0] = eyeWorld.X;
    ray.Origin[1] = eyeWorld.Y;
    ray.Origin[2] = eyeWorld.Z;
    ray.Direction[0] = directionWorld.X;
    ray.Direction[1] = directionWorld.Y;
    ray.Direction[2] = directionWorld.Z;
    ray.MinDistance = math::Dot(nearOffsetWorld, directionWorld);
    ray.MaxDistance = math::Dot(farOffsetWorld, directionWorld);
    return ray;
}
} // namespace

TEST_CASE("One-more-vertex HGS and both comparison estimators match CPU raw-linear transport",
          "[render-graph][gpu][one-more-vertex-nee][template]")
{
    const uint64 revision = GENERATE(uint64{1}, uint64{17});
    using ludus::content::scene_format::MaterialModel;
    const MaterialModel model =
        GENERATE(MaterialModel::Diffuse, MaterialModel::MetallicRoughness, MaterialModel::Conductor);
    CAPTURE(static_cast<uint32>(model));
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = model;
        material.Scattering.AlphaU = 0.4F;
        material.Scattering.AlphaV = 0.4F;
        material.Scattering.Eta = {0.2F, 0.2F, 0.2F};
        material.Scattering.K = {3, 3, 3};
    }
    constexpr usize COLOR_BYTES = 8;
    constexpr usize MAP_BYTES = 4;
    const StaticArray<uint8, COLOR_BYTES> colorTexels{{204, 230, 255, 255, 255, 128, 64, 0}};
    const StaticArray<uint8, MAP_BYTES> surfaceTexel{{128, 128, 255, 255}};
    const StaticArray<uint8, MAP_BYTES> emissionTexel{{180, 220, 255, 255}};
    StaticArray<math::Vector2, CORNELL_VERTEX_COUNT> texcoordsUv{};
    const bool hasTextures = revision == 17;
    if (hasTextures == true)
    {
        const StaticArray<math::Vector2, CORNELL_QUAD_CORNERS> cornersUv{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
        for (usize vertex = 0; vertex < CORNELL_VERTEX_COUNT; ++vertex)
        {
            texcoordsUv[vertex] = cornersUv[vertex % CORNELL_QUAD_CORNERS];
        }
        room.Meshes[0].Geometry.Texcoords = texcoordsUv.GetData();
        for (renderer::SceneShaderMaterial& material : room.Materials)
        {
            material.ColorTexture =
                {colorTexels.GetData(), colorTexels.GetSize(), COLOR_BYTES, 2, 1, rhi::RasterFormat::Rgba8Unorm};
            material.SurfaceTexture =
                {surfaceTexel.GetData(), surfaceTexel.GetSize(), MAP_BYTES, 1, 1, rhi::RasterFormat::Rgba8Unorm};
            material.IsAlphaMasked = true;
            material.Sampler.Filter = rhi::RasterFilter::Nearest;
        }
        room.Materials[CORNELL_LIGHT].EmissionTexture =
            {emissionTexel.GetData(), emissionTexel.GetSize(), MAP_BYTES, 1, 1, rhi::RasterFormat::Rgba8Unorm};
    }
    renderer::RenderGraphSceneDescription source;
    source.Meshes = {room.Meshes.GetData(), room.Meshes.GetSize()};
    source.Items = {room.Items.GetData(), room.Items.GetSize()};
    source.Inputs = room.Inputs;
    source.HasMaterialInterface = true;
    core::UniquePtr<renderer::internal::ReferenceJob> cpu;
    constexpr usize CPU_BYTES = usize{16} * 1024 * 1024;
    renderer::ReferenceCaptureDescription cameraDescription;
    cameraDescription.WorldToClip = room.Cameras[0].WorldToClip;
    cameraDescription.CameraPosition = room.Cameras[0].CameraPosition;
    cameraDescription.Width = OMV_TEST_WIDTH;
    cameraDescription.Height = OMV_TEST_HEIGHT;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(source, cameraDescription, CPU_BYTES, cpu) ==
            rhi::RasterStatus::Ready);
    renderer::testing::OneMoreVertexOracle oracle;
    REQUIRE(oracle.Build(cpu->Scene) == true);
    REQUIRE(cpu->Scene.Emitters.IsEmpty() == false);
    const float32 integratedPdf = oracle.IntegratePdf(cpu->Scene, 0, cpu->Scene.Emitters[0]);
    CHECK(math::Abs(integratedPdf - 1) < 0.00001F);
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(room.Cameras[0].WorldToClip, clipToWorld) == math::MathStatus::Success);
    StaticArray<math::Vector3d, OMV_TEST_COMPONENT_COUNT> cpuSums{};
    const math::RandomKey key{revision};
    for (uint32 sample = 0; sample < OMV_TEST_SAMPLES; ++sample)
    {
        for (uint32 pixel = 0; pixel < OMV_TEST_WIDTH * OMV_TEST_HEIGHT; ++pixel)
        {
            math::Vector3 emission;
            math::Vector3 direct;
            math::Vector3 indirect;
            const math::Vector3 total =
                oracle.Evaluate(cpu->Scene,
                                MakeOmvOracleRay(clipToWorld, room.Cameras[0].CameraPosition, pixel, sample, key),
                                key,
                                pixel,
                                sample,
                                0,
                                emission,
                                direct,
                                indirect);
            const StaticArray<math::Vector3, OMV_TEST_COMPONENT_COUNT> values{{total, emission, direct, indirect}};
            for (usize component = 0; component < OMV_TEST_COMPONENT_COUNT; ++component)
            {
                REQUIRE(math::IsFinite(values[component]) == true);
                cpuSums[component] = cpuSums[component] + math::Vector3d{static_cast<float64>(values[component].X),
                                                                         static_cast<float64>(values[component].Y),
                                                                         static_cast<float64>(values[component].Z)};
            }
        }
    }
    constexpr float64 VALUE_COUNT = static_cast<float64>(OMV_TEST_SAMPLES) * OMV_TEST_WIDTH * OMV_TEST_HEIGHT;
    for (usize component = 0; component < OMV_TEST_COMPONENT_COUNT; ++component)
    {
        const math::Vector3d expected = cpuSums[component] * (1 / VALUE_COUNT);
        CAPTURE(revision, component, expected.X, expected.Y, expected.Z);
        // Raw means are compared before display mapping and without denoising/temporal reuse.
        PreparedGraph graph(fixture, OMV_TEST_PACKAGES[component], room, revision, {OMV_TEST_WIDTH, OMV_TEST_HEIGHT});
        REQUIRE(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
        REQUIRE(graph.Plan.Passes.GetSize() == OMV_TEST_ESTIMATOR_COUNT + 1);
        for (uint32 frame = 0; frame < OMV_TEST_SAMPLES; ++frame)
        {
            RenderFrame(graph.Graph, fixture);
        }
        for (uint32 pass = 0; pass <= OMV_TEST_ESTIMATOR_COUNT; ++pass)
        {
            REQUIRE(ReadRayFailures(graph.Graph, pass).TotalPixels == 0);
            if (pass == 0)
            {
                continue;
            }
            Array<math::Vector4> sums;
            ReadAccumulation(graph.Graph, fixture, pass, sums, graph.Extent);
            math::Vector3d actual{};
            for (usize pixel = 0; pixel < usize{OMV_TEST_WIDTH} * OMV_TEST_HEIGHT; ++pixel)
            {
                const math::Vector4 sum = sums[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
                uint32 samples = 0;
                std::memcpy(&samples, &sum.W, sizeof(samples));
                REQUIRE(samples == OMV_TEST_SAMPLES);
                actual = actual + math::Vector3d{static_cast<float64>(sum.X),
                                                 static_cast<float64>(sum.Y),
                                                 static_cast<float64>(sum.Z)};
            }
            actual = actual * (1 / VALUE_COUNT);
            CAPTURE(pass, actual.X, actual.Y, actual.Z);
            constexpr float64 RELATIVE_TOLERANCE = 0.08;
            constexpr float64 ABSOLUTE_TOLERANCE = 0.025;
            CHECK(math::Abs(actual.X - expected.X) < ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.X);
            CHECK(math::Abs(actual.Y - expected.Y) < ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.Y);
            CHECK(math::Abs(actual.Z - expected.Z) < ABSOLUTE_TOLERANCE + RELATIVE_TOLERANCE * expected.Z);
        }
    }
    CHECK(cpuSums[3].X > 0);
}

TEST_CASE("One-more-vertex preparation rejects an undersized hierarchy before indexing",
          "[render-graph][gpu][one-more-vertex-nee][template]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(OMV_TEST_PACKAGES[0]);
    renderer::RenderGraphPlan plan = package->GetPlan();
    StaticArray<format::Resource, format::MAX_RESOURCES> resources{};
    for (usize index = 0; index < plan.Resources.GetSize(); ++index)
    {
        resources[index] = plan.Resources[index];
        if (resources[index].Kind == format::Aspect::Buffer && resources[index].BytesPerPixel == 0)
        {
            resources[index].Width = sizeof(math::Vector4);
        }
    }
    plan.Resources = {resources.GetData(), plan.Resources.GetSize()};
    renderer::RenderGraph graph;
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    const auto wait = [&graph](rhi::RasterStatus status) {
        const uint64 start = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < TRAVERSAL_TIMEOUT)
        {
            status = graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    };
    wait(graph.Initialize(fixture.Device, plan, programs, nullptr, WIDTH, HEIGHT));
    renderer::RenderGraphReport report;
    wait(graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                      {room.Items.GetData(), room.Items.GetSize()},
                      {room.Cameras.GetData(), room.Cameras.GetSize()},
                      1,
                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                      report,
                      &room.Inputs,
                      1));
    RenderFrame(graph, fixture);
    const renderer::RenderGraphRayFailures prepare = ReadRayFailures(graph, 0);
    CHECK(prepare.TotalPixels == 1);
    CHECK(prepare.MainReason == static_cast<uint32>(renderer::RenderGraphFailureReason::GeometryStatisticsCapacity));
    const renderer::RenderGraphRayFailures shade = ReadRayFailures(graph, 1);
    CHECK(shade.TotalPixels > 0);
    CHECK(shade.MainReason == static_cast<uint32>(renderer::RenderGraphFailureReason::GeometryStatisticsCapacity));
}

TEST_CASE("One-more-vertex unsupported lighting has a repair and clears after scene replacement",
          "[render-graph][gpu][one-more-vertex-nee][template]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    room.Inputs.Environment = {0.1F, 0.1F, 0.1F};
    PreparedGraph graph(fixture, OMV_TEST_PACKAGES[0], room, 1, {OMV_TEST_WIDTH, OMV_TEST_HEIGHT});
    RenderFrame(graph.Graph, fixture);
    const renderer::RenderGraphRayFailures failure = ReadRayFailures(graph.Graph, 1);
    REQUIRE(failure.TotalPixels > 0);
    CHECK(failure.MainReason == static_cast<uint32>(renderer::RenderGraphFailureReason::GeometrySamplingLights));
    const std::string_view repair = renderer::DescribeRenderGraphFailureReason(failure.MainReason);
    CHECK(repair.find("mesh emitters") != std::string_view::npos);
    room.Inputs.Environment = {};
    room.Materials[CORNELL_RED].BaseColor = {0.2F, 0.3F, 0.4F};
    // A changed material generation must not reuse the previous scene's cached hierarchy.
    renderer::RenderGraphReport report;
    rhi::RasterStatus status = graph.Graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                  {room.Items.GetData(), room.Items.GetSize()},
                                                  {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                  2,
                                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                  report,
                                                  &room.Inputs,
                                                  2);
    const uint64 start = time::NowTicks();
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - start < TRAVERSAL_TIMEOUT)
    {
        status = graph.Graph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    RenderFrame(graph.Graph, fixture);
    for (uint32 pass = 0; pass <= OMV_TEST_ESTIMATOR_COUNT; ++pass)
    {
        CHECK(ReadRayFailures(graph.Graph, pass).TotalPixels == 0);
    }
}

// Conditional ReSTIR adapts Kettunen et al. (SIGGRAPH Asia 2023), Equation 22,
// https://doi.org/10.1145/3610548.3618245 , to marked area suffixes with cached path tails.
// The CPU oracle uses independent path tracing, emitter power selection and BSDF/light MIS;
// it shares neither reservoirs nor conditional contribution weights with the GPU implementation.
namespace
{
constexpr PackageLocation CONDITIONAL_RESTIR_TEMPLATE{LUDUS_RG3_CONDITIONAL_RESTIR_TEMPLATE_DIRECTORY,
                                                      "rg2_conditional_restir_template.lurgrt"};
constexpr PackageLocation CONDITIONAL_RESTIR_NO_REUSE{LUDUS_RG3_CONDITIONAL_RESTIR_NO_REUSE_DIRECTORY,
                                                      "rg2_conditional_restir_no_reuse.lurgrt"};
constexpr PackageLocation CONDITIONAL_RESTIR_DIRECT{LUDUS_RG3_CONDITIONAL_RESTIR_DIRECT_DIRECTORY,
                                                    "rg2_conditional_restir_direct.lurgrt"};

constexpr PackageLocation CONDITIONAL_RESTIR_ENDPOINTS{LUDUS_RG3_CONDITIONAL_RESTIR_ENDPOINTS_DIRECTORY,
                                                       "rg2_conditional_restir_endpoints.lurgrt"};
constexpr PackageLocation CONDITIONAL_RESTIR_IMMEDIATE{LUDUS_RG3_CONDITIONAL_RESTIR_IMMEDIATE_DIRECTORY,
                                                       "rg2_conditional_restir_immediate.lurgrt"};
constexpr PackageLocation CONDITIONAL_RESTIR_MAXIMUM{LUDUS_RG3_CONDITIONAL_RESTIR_MAXIMUM_DIRECTORY,
                                                     "rg2_conditional_restir_maximum.lurgrt"};

math::Vector3 ComputeConditionalOracleMean(const CornellBox& room,
                                           uint32 scatteringCount,
                                           math::RandomKey randomKey = math::RandomKey{123})
{
    namespace internal = renderer::internal;
    renderer::RenderGraphSceneDescription scene;
    scene.Meshes = {room.Meshes.GetData(), room.Meshes.GetSize()};
    scene.Items = {room.Items.GetData(), room.Items.GetSize()};
    scene.Inputs = room.Inputs;
    scene.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.WorldToClip = room.Cameras[0].WorldToClip;
    camera.CameraPosition = room.Cameras[0].CameraPosition;
    camera.Width = WIDTH;
    camera.Height = HEIGHT;
    camera.CenterRays = true;
    camera.MaxDepth = scatteringCount;
    camera.RouletteDepth = scatteringCount + 1;
    constexpr usize SCENE_BYTES = usize{8} * 1024 * 1024;
    core::UniquePtr<internal::ReferenceJob> oracle;
    REQUIRE(internal::BuildMaterialGraphRayScene(scene, camera, SCENE_BYTES, oracle) == rhi::RasterStatus::Ready);
    oracle->Key = randomKey;
    // Graph traversal preserves original mesh primitive IDs across material slots. CPU transport expects
    // material-instance-local IDs when indexing FirstTriangle + Primitive; adapt only this oracle snapshot.
    for (const internal::ReferenceInstance& instance : oracle->Scene.Instances)
    {
        for (usize primitive = 0; primitive < instance.TriangleCount; ++primitive)
        {
            oracle->Scene.Triangles[instance.FirstTriangle + primitive].Primitive = static_cast<uint32>(primitive);
        }
    }
    constexpr uint32 SAMPLE_COUNT = 128;
    internal::ReferenceSum sum;
    for (uint32 pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
        {
            sum.Add(testing::TraceReferenceRadiance(*oracle, pixel, sample));
        }
    }
    return sum.Value / static_cast<float32>(WIDTH * HEIGHT * SAMPLE_COUNT);
}
} // namespace

TEST_CASE("Conditional ReSTIR independent final gather agrees with CPU transport and fresh proposals",
          "[render-graph][gpu][conditional-restir][template]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize FRAME_COUNT = 2048;
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .05F;
    const math::Vector3 expected = ComputeConditionalOracleMean(room, 5);
    constexpr usize ESTIMATOR_COUNT = 2;
    StaticArray<math::Vector3, ESTIMATOR_COUNT> means;
    usize estimator = 0;
    for (const PackageLocation& location : {CONDITIONAL_RESTIR_TEMPLATE, CONDITIONAL_RESTIR_NO_REUSE})
    {
        PreparedGraph graph(fixture, location, room, 1);
        Array<math::Vector3> pixels;
        RenderRestirGiMean(graph, fixture, FRAME_COUNT, pixels);
        const math::Vector3 actual = ComputeImageMean(pixels);
        math::Vector3 peak{};
        for (const math::Vector3& pixel : pixels)
        {
            peak = {math::Max(peak.X, pixel.X), math::Max(peak.Y, pixel.Y), math::Max(peak.Z, pixel.Z)};
        }
        INFO("image peak RGB " << peak.X << ',' << peak.Y << ',' << peak.Z);
        INFO("conditional gather RGB " << actual.X << ',' << actual.Y << ',' << actual.Z << ", CPU RGB " << expected.X
                                       << ',' << expected.Y << ',' << expected.Z);
        CheckMeansAgree(actual, expected, RELATIVE_MEAN_TOLERANCE);
        means[estimator++] = actual;
    }
    const math::Vector3 directExpected = ComputeConditionalOracleMean(room, 1);
    PreparedGraph direct(fixture, CONDITIONAL_RESTIR_DIRECT, room, 1);
    Array<math::Vector3> pixels;
    RenderRestirGiMean(direct, fixture, FRAME_COUNT, pixels);
    const math::Vector3 directMean = ComputeImageMean(pixels);
    CheckMeansAgree(directMean, directExpected, RELATIVE_MEAN_TOLERANCE);
    // Isolate indirect energy so primary emission/direct lighting cannot hide a missing tail.
    constexpr float32 RELATIVE_INDIRECT_TOLERANCE = .1F;
    for (const math::Vector3& mean : means)
    {
        CheckMeansAgree(mean - directMean, expected - directExpected, RELATIVE_INDIRECT_TOLERANCE);
    }
    // The CPU oracle must contain actual indirect transport, rather than agreeing because both paths omit it.
    constexpr float32 MINIMUM_INDIRECT_GAIN = 1.1F;
    CHECK(expected.Y > MINIMUM_INDIRECT_GAIN * directExpected.Y);
}

TEST_CASE("Conditional ReSTIR traces variable-length suffixes at immediate and maximum gather depths",
          "[render-graph][gpu][conditional-restir][suffix-depth]")
{
    const uint64 randomSeed = GENERATE(1, 2);
    INFO("sampling seed " << randomSeed);
    GraphGpuFixture fixture;
    CornellBox room;
    constexpr usize FRAME_COUNT = 4096;
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .05F;
    struct DepthCase
    {
        PackageLocation Location;
        uint32 ScatteringCount;
    };
    constexpr usize DEPTH_CASE_COUNT = 3;
    const StaticArray<DepthCase, DEPTH_CASE_COUNT> cases{{
        {CONDITIONAL_RESTIR_ENDPOINTS, 2},
        {CONDITIONAL_RESTIR_IMMEDIATE, 4},
        {CONDITIONAL_RESTIR_MAXIMUM, 9},
    }};
    for (const DepthCase& depthCase : cases)
    {
        const math::Vector3 expected =
            ComputeConditionalOracleMean(room, depthCase.ScatteringCount, math::RandomKey{randomSeed});
        PreparedGraph graph(fixture, depthCase.Location, room, randomSeed);
        Array<math::Vector3> pixels;
        RenderRestirGiMean(graph, fixture, FRAME_COUNT, pixels);
        const math::Vector3 actual = ComputeImageMean(pixels);
        INFO("scattering count " << depthCase.ScatteringCount << ", GPU RGB " << actual.X << ',' << actual.Y << ','
                                 << actual.Z << ", CPU RGB " << expected.X << ',' << expected.Y << ',' << expected.Z);
        CheckMeansAgree(actual, expected, RELATIVE_MEAN_TOLERANCE);
    }
    const math::Vector3 shortMean = ComputeConditionalOracleMean(room, 2);
    const math::Vector3 longMean = ComputeConditionalOracleMean(room, 9);
    // The matched integral must contain substantial higher-order light, so parity cannot pass by
    // accidentally rendering the old one-bounce approximation at every configured length.
    constexpr float32 MINIMUM_HIGHER_ORDER_GAIN = 1.1F;
    CHECK(longMean.Y > MINIMUM_HIGHER_ORDER_GAIN * shortMean.Y);
}

TEST_CASE("Conditional ReSTIR preserves layered and glossy BSDF weights along multi-bounce suffixes",
          "[render-graph][gpu][conditional-restir][coating]")
{
    using ludus::content::scene_format::MaterialModel;
    const MaterialModel model = GENERATE(MaterialModel::CoatedDiffuse, MaterialModel::Conductor);
    INFO("material model " << static_cast<uint32>(model));
    GraphGpuFixture fixture;
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = model;
        material.Scattering.AlphaU = model == MaterialModel::CoatedDiffuse ? .1F : .6F;
        material.Scattering.AlphaV = material.Scattering.AlphaU;
        material.Scattering.Eta = {.2F, .2F, .2F};
        material.Scattering.K = {3, 3, 3};
    }
    const math::Vector3 expected = ComputeConditionalOracleMean(room, 5);
    for (const PackageLocation& location : {CONDITIONAL_RESTIR_TEMPLATE, CONDITIONAL_RESTIR_NO_REUSE})
    {
        PreparedGraph graph(fixture, location, room, 1);
        Array<math::Vector3> pixels;
        constexpr usize FRAME_COUNT = 4096;
        RenderRestirGiMean(graph, fixture, FRAME_COUNT, pixels);
        const math::Vector3 actual = ComputeImageMean(pixels);
        INFO("layered/glossy GPU RGB " << actual.X << ',' << actual.Y << ',' << actual.Z << ", CPU RGB " << expected.X
                                       << ',' << expected.Y << ',' << expected.Z);
        constexpr float32 RELATIVE_MEAN_TOLERANCE = .05F;
        CheckMeansAgree(actual, expected, RELATIVE_MEAN_TOLERANCE);
    }
}

TEST_CASE("Conditional ReSTIR separates primary emission from all reflected scattering orders",
          "[render-graph][gpu][conditional-restir][emission]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
        material.BaseColor = {};
    }
    const math::Vector3 expected = ComputeConditionalOracleMean(room, 5);
    REQUIRE(expected.Y > 0);
    PreparedGraph graph(fixture, CONDITIONAL_RESTIR_NO_REUSE, room, 1);
    Array<math::Vector3> pixels;
    RenderRestirGiMean(graph, fixture, 2, pixels);
    constexpr float32 RELATIVE_MEAN_TOLERANCE = .00001F;
    CheckMeansAgree(ComputeImageMean(pixels), expected, RELATIVE_MEAN_TOLERANCE);
}

TEST_CASE("Conditional ReSTIR propagates empty light domains after a scene replacement",
          "[render-graph][gpu][conditional-restir][history]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    PreparedGraph graph(fixture, CONDITIONAL_RESTIR_TEMPLATE, room, 1);
    Array<math::Vector3> before;
    RenderRestirGiMean(graph, fixture, 2, before);
    CHECK(ComputeImageMean(before).Y > 0);
    room.Materials[CORNELL_LIGHT].Emission = {};
    renderer::RenderGraphReport report;
    WaitForGraph(graph.Graph,
                 graph.Graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                    {room.Items.GetData(), room.Items.GetSize()},
                                    {room.Cameras.GetData(), room.Cameras.GetSize()},
                                    2,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    &room.Inputs,
                                    2));
    Array<math::Vector3> after;
    // Updating the scene restarts sample identity and accumulation, with no mesh-light proposals.
    RenderRestirGiMean(graph, fixture, 1, after);
    for (const math::Vector3& pixel : after)
    {
        CHECK(pixel.X == 0);
        CHECK(pixel.Y == 0);
        CHECK(pixel.Z == 0);
    }
}

namespace
{
void RenderGuidedFgMean(PreparedGraph& inoutGraph,
                        const GraphGpuFixture& fixture,
                        usize frameCount,
                        Array<math::Vector3>& outMean,
                        ExportExtent extent = {})
{
    constexpr uint32 PASS_COUNT = 10;
    REQUIRE(inoutGraph.Plan.Passes.GetSize() == PASS_COUNT);
    for (usize frame = 0; frame < frameCount; ++frame)
    {
        RenderFrame(inoutGraph.Graph, fixture);
    }
    for (uint32 pass = 0; pass < PASS_COUNT; ++pass)
    {
        const renderer::RenderGraphRayFailures failures = ReadRayFailures(inoutGraph.Graph, pass);
        INFO("pass " << pass << " failed pixels " << failures.TotalPixels << " reason " << failures.MainReason);
        REQUIRE(failures.TotalPixels == 0);
    }
    Array<math::Vector4> records;
    ReadAccumulation(inoutGraph.Graph, fixture, PASS_COUNT - 1, records, extent);
    REQUIRE(outMean.TryResize(usize{extent.Width} * extent.Height) == true);
    for (usize pixel = 0; pixel < outMean.GetSize(); ++pixel)
    {
        const math::Vector4& sum = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        uint32 count = 0;
        std::memcpy(&count, &sum.W, sizeof(count));
        REQUIRE(count == frameCount);
        outMean[pixel] = math::Vector3{sum.X, sum.Y, sum.Z} / static_cast<float32>(count);
    }
}
} // namespace

TEST_CASE("Guided FG's complete graph matches CPU primary emission and clears photon history on scene edits",
          "[render-graph][gpu][guided-fg]")
{
    // A black diffuse room isolates camera emission. It also exercises all ten callback
    // selectors, pool initialization, empty photon RIS, and temporal caustic publication.
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.BaseColor = {0, 0, 0};
        material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    }
    constexpr PackageLocation LOCATION{LUDUS_RG3_GUIDED_RESTIR_FG_PLUS_TEMPLATE_DIRECTORY,
                                       "rg2_guided_restir_fg_plus_template.lurgrt"};
    // The template defaults to half resolution; doubling its view gives WIDTH x HEIGHT.
    PreparedGraph graph(fixture, LOCATION, room, 1, {WIDTH * 2, HEIGHT * 2});
    REQUIRE(graph.Plan.Passes.GetSize() == 10);
    CHECK(renderer::RequiresHardwareRayTracing(graph.Plan) == false);
    Array<math::Vector3> mean;
    constexpr usize FRAME_COUNT = 3;
    RenderGuidedFgMean(graph, fixture, FRAME_COUNT, mean);
    renderer::RenderGraphSceneDescription scene;
    scene.Meshes = {room.Meshes.GetData(), room.Meshes.GetSize()};
    scene.Items = {room.Items.GetData(), room.Items.GetSize()};
    scene.Inputs = room.Inputs;
    scene.HasMaterialInterface = true;
    renderer::ReferenceCaptureDescription camera;
    camera.WorldToClip = room.Cameras[0].WorldToClip;
    camera.CameraPosition = room.Cameras[0].CameraPosition;
    camera.Width = WIDTH;
    camera.Height = HEIGHT;
    constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
    core::UniquePtr<renderer::internal::ReferenceJob> oracle;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(scene, camera, CPU_SCENE_BYTES, oracle) ==
            rhi::RasterStatus::Ready);
    math::Matrix4 clipToWorld;
    REQUIRE(math::TryInverse(room.Cameras[0].WorldToClip, clipToWorld) == math::MathStatus::Success);
    usize emitterPixels = 0;
    constexpr float32 LINEAR_TOLERANCE = 1e-4F;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const math::Vector4 farH = clipToWorld * math::Vector4{(static_cast<float32>(x) + 0.5F) / WIDTH * 2 - 1,
                                                                   1 - (static_cast<float32>(y) + 0.5F) / HEIGHT * 2,
                                                                   1,
                                                                   1};
            const math::Vector3 farWorld{farH.X / farH.W, farH.Y / farH.W, farH.Z / farH.W};
            const math::Vector3 eyeWorld = room.Cameras[0].CameraPosition;
            math::Vector3 directionWorld = farWorld - eyeWorld;
            directionWorld = directionWorld / math::Length(directionWorld);
            rhi::RayInput ray;
            ray.Origin[0] = eyeWorld.X;
            ray.Origin[1] = eyeWorld.Y;
            ray.Origin[2] = eyeWorld.Z;
            ray.Direction[0] = directionWorld.X;
            ray.Direction[1] = directionWorld.Y;
            ray.Direction[2] = directionWorld.Z;
            rhi::RayResult hit;
            REQUIRE(renderer::internal::TraceReferenceOracle(oracle->Scene, ray, hit) == rhi::RasterStatus::Ready);
            const bool isEmitter = hit.Hit != 0 && room.Slots[hit.Primitive] == CORNELL_LIGHT;
            const float32 expected = isEmitter == true ? room.Materials[CORNELL_LIGHT].Emission.X : 0;
            emitterPixels += isEmitter == true ? 1 : 0;
            const math::Vector3 pixel = mean[static_cast<usize>(y) * WIDTH + x];
            CHECK(math::Abs(pixel.X - expected) < LINEAR_TOLERANCE);
            CHECK(math::Abs(pixel.Y - expected) < LINEAR_TOLERANCE);
            CHECK(math::Abs(pixel.Z - expected) < LINEAR_TOLERANCE);
        }
    }
    REQUIRE(emitterPixels > 0);
    room.Materials[CORNELL_LIGHT].Emission = {0, 0, 0};
    renderer::RenderGraphReport report;
    rhi::RasterStatus updated = graph.Graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                   {room.Items.GetData(), room.Items.GetSize()},
                                                   {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                   2,
                                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                   report,
                                                   &room.Inputs,
                                                   2);
    constexpr uint64 TIMEOUT = 10 * time::NANOSECONDS_PER_SECOND;
    const uint64 start = time::NowTicks();
    while (updated == rhi::RasterStatus::Pending && time::NowTicks() - start < TIMEOUT)
    {
        updated = graph.Graph.Poll();
    }
    REQUIRE(updated == rhi::RasterStatus::Ready);
    RenderGuidedFgMean(graph, fixture, 1, mean);
    for (const math::Vector3& pixel : mean)
    {
        CHECK(pixel.X == 0);
    }
    REQUIRE(graph.Graph.SetRayTileCount(2) == rhi::RasterStatus::Ready);
    RenderFrame(graph.Graph, fixture);
    RenderFrame(graph.Graph, fixture);
    const renderer::RenderGraphRayFailures tiled = ReadRayFailures(graph.Graph, 0);
    CHECK(tiled.TotalPixels > 0);
    CHECK(tiled.MainReason == static_cast<uint32>(renderer::RenderGraphFailureReason::PhotonDispatch));
}

TEST_CASE("Guided FG transports reflected photons and agrees with independent sampling",
          "[render-graph][gpu][guided-fg][convergence]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    }
    constexpr usize FRAME_COUNT = 64;
    // Both templates render at half the view extent. Keep every temporal sample while
    // bounding per-frame software rendering cost for the image-mean comparison.
    constexpr ExportExtent VIEW_EXTENT{WIDTH, HEIGHT};
    constexpr ExportExtent SAMPLE_EXTENT{VIEW_EXTENT.Width / 2, VIEW_EXTENT.Height / 2};
    Array<math::Vector3> guided;
    {
        PreparedGraph graph(
            fixture,
            {LUDUS_RG3_GUIDED_RESTIR_FG_PLUS_TEMPLATE_DIRECTORY, "rg2_guided_restir_fg_plus_template.lurgrt"},
            room,
            1,
            VIEW_EXTENT);
        RenderGuidedFgMean(graph, fixture, FRAME_COUNT, guided, SAMPLE_EXTENT);
    }
    Array<math::Vector3> independent;
    {
        PreparedGraph graph(fixture,
                            {LUDUS_RG3_GUIDED_FG_INDEPENDENT_DIRECTORY, "rg2_guided_fg_independent.lurgrt"},
                            room,
                            1,
                            VIEW_EXTENT);
        RenderGuidedFgMean(graph, fixture, FRAME_COUNT, independent, SAMPLE_EXTENT);
    }
    const math::Vector3 expected = ComputeImageMean(independent);
    const math::Vector3 measured = ComputeImageMean(guided);
    INFO("guided linear mean " << measured.X << ',' << measured.Y << ',' << measured.Z << "; independent " << expected.X
                               << ',' << expected.Y << ',' << expected.Z);
    constexpr float32 MINIMUM_RADIANCE = 0.1F;
    REQUIRE(expected.Y > MINIMUM_RADIANCE);
    constexpr float32 RELATIVE_TOLERANCE = 0.15F;
    CheckMeansAgree(measured, expected, RELATIVE_TOLERANCE);
}

namespace
{
constexpr ExportExtent FG_IMAGE_EXTENT{testing::FG_IMAGE_WIDTH, testing::FG_IMAGE_HEIGHT};
constexpr ExportExtent FG_VIEW_EXTENT{FG_IMAGE_EXTENT.Width * 2, FG_IMAGE_EXTENT.Height * 2};
constexpr uint32 FG_IMAGE_FRAMES = 32;
constexpr usize FG_IMAGE_SEED_COUNT = 3;
constexpr StaticArray<uint64, FG_IMAGE_SEED_COUNT> FG_IMAGE_SEEDS{{1, 17, 43}};
constexpr PackageLocation FG_DIRECT_PACKAGE{LUDUS_RG3_GUIDED_FG_COMPONENT_1_DIRECTORY,
                                            "rg2_guided_fg_component_1.lurgrt"};
constexpr PackageLocation FG_GATHER_PACKAGE{LUDUS_RG3_GUIDED_FG_COMPONENT_2_DIRECTORY,
                                            "rg2_guided_fg_component_2.lurgrt"};
constexpr PackageLocation FG_CAUSTIC_PACKAGE{LUDUS_RG3_GUIDED_FG_COMPONENT_3_DIRECTORY,
                                             "rg2_guided_fg_component_3.lurgrt"};

constexpr PackageLocation FG_FROZEN_PACKAGE{LUDUS_RG3_GUIDED_FG_COMPONENT_FROZEN_DIRECTORY,
                                            "rg2_guided_fg_component_frozen.lurgrt"};

struct FgImageRegion final
{
    uint32 Left;
    uint32 Top;
    uint32 Right;
    uint32 Bottom;
};

constexpr FgImageRegion FG_RECEIVER_REGION{6, 4, 17, 12};
constexpr FgImageRegion FG_BLOCKED_REGION{20, 7, 21, 9};

template <typename Image>
float64 ComputeFgRegionRed(const Image& image, FgImageRegion region)
{
    float64 sum = 0;
    for (uint32 y = region.Top; y < region.Bottom; ++y)
    {
        for (uint32 x = region.Left; x < region.Right; ++x)
        {
            sum += static_cast<float64>(image[usize{y} * FG_IMAGE_EXTENT.Width + x].X);
        }
    }
    return sum / ((region.Right - region.Left) * (region.Bottom - region.Top));
}

struct FgImagePairs final
{
    StaticArray<float64, FG_IMAGE_SEED_COUNT> Cpu{};
    StaticArray<float64, FG_IMAGE_SEED_COUNT> Gpu{};
};

void CheckFgImageAgreement(const FgImagePairs& values)
{
    float64 cpu = 0;
    float64 gpu = 0;
    for (usize seed = 0; seed < FG_IMAGE_SEED_COUNT; ++seed)
    {
        cpu += values.Cpu[seed] / FG_IMAGE_SEED_COUNT;
        gpu += values.Gpu[seed] / FG_IMAGE_SEED_COUNT;
    }
    float64 differenceVariance = 0;
    for (usize seed = 0; seed < FG_IMAGE_SEED_COUNT; ++seed)
    {
        const float64 centered = values.Gpu[seed] - values.Cpu[seed] - (gpu - cpu);
        differenceVariance += centered * centered / (FG_IMAGE_SEED_COUNT - 1);
    }
    const float64 standardError = math::Sqrt(differenceVariance / FG_IMAGE_SEED_COUNT);
    CAPTURE(cpu, gpu, standardError);
    REQUIRE(cpu > 0);
    REQUIRE(gpu > 0);
    // Three paired replicates estimate variation from RGB reservoir selection and edge decisions.
    // Five standard errors are approximately the 95% two-sided t bound at two degrees of freedom.
    // The relative floor covers projections or the gather disk touching a triangle/pixel edge.
    constexpr float64 ERROR_MULTIPLIER = 5;
    constexpr float64 RELATIVE_FLOOR = 0.03;
    CHECK(math::Abs(gpu - cpu) <= ERROR_MULTIPLIER * standardError + RELATIVE_FLOOR * cpu);
}
} // namespace

TEST_CASE("Guided FG raw gather and visible caustic channels agree with independent photon transport",
          "[render-graph][gpu][guided-fg][template]")
{
    scene_source::SceneSource scene;
    ReadTestScene("reflective_caustics/reflective-caustics.luscene.json", scene);
    testing::FgImageFixture room;
    room.Build(scene);
    GraphGpuFixture fixture(false, false);
    FgImagePairs indirect;
    FgImagePairs caustic;
    for (usize repeat = 0; repeat < FG_IMAGE_SEED_COUNT; ++repeat)
    {
        const uint64 seed = FG_IMAGE_SEEDS[repeat];
        testing::FgImageOracleResult expected;
        const uint64 cpuStart = time::NowTicks();
        testing::ComputeFgImageOracle(room, seed, FG_IMAGE_FRAMES, expected);
        const uint64 cpuTicks = time::NowTicks() - cpuStart;
        CAPTURE(seed, FG_IMAGE_FRAMES, cpuTicks, expected.StoredPhotons, expected.VisibleCausticPhotons);
        REQUIRE(expected.VisibleCausticPhotons > 0);
        indirect.Cpu[repeat] = ComputeFgRegionRed(expected.Indirect, FG_RECEIVER_REGION);
        caustic.Cpu[repeat] = ComputeFgRegionRed(expected.VisibleCaustics, FG_RECEIVER_REGION);
        constexpr float64 DARK_TOLERANCE = 1e-6;
        CHECK(ComputeFgRegionRed(expected.Indirect, FG_BLOCKED_REGION) <= DARK_TOLERANCE);
        CHECK(ComputeFgRegionRed(expected.VisibleCaustics, FG_BLOCKED_REGION) <= DARK_TOLERANCE);
        const auto capture = [&](PackageLocation location, uint32 frameCount, Array<math::Vector3>& outImage) {
            const uint64 setupStart = time::NowTicks();
            PreparedGraph graph(fixture, location, room, seed, FG_VIEW_EXTENT);
            const uint64 setupTicks = time::NowTicks() - setupStart;
            const uint64 captureStart = time::NowTicks();
            RenderGuidedFgMean(graph, fixture, frameCount, outImage, FG_IMAGE_EXTENT);
            const uint64 captureTicks = time::NowTicks() - captureStart;
            CAPTURE(setupTicks, captureTicks);
            CHECK(ComputeFgRegionRed(outImage, FG_BLOCKED_REGION) <= DARK_TOLERANCE);
        };
        Array<math::Vector3> measured;
        capture(FG_GATHER_PACKAGE, FG_IMAGE_FRAMES, measured);
        indirect.Gpu[repeat] = ComputeFgRegionRed(measured, FG_RECEIVER_REGION);
        capture(FG_CAUSTIC_PACKAGE, FG_IMAGE_FRAMES, measured);
        caustic.Gpu[repeat] = ComputeFgRegionRed(measured, FG_RECEIVER_REGION);
        CAPTURE(indirect.Cpu[repeat], indirect.Gpu[repeat], caustic.Cpu[repeat], caustic.Gpu[repeat]);
        if (repeat == 0)
        {
            capture(FG_DIRECT_PACKAGE, FG_IMAGE_FRAMES, measured);
            CHECK(ComputeFgRegionRed(measured, FG_RECEIVER_REGION) > 0);
        }
    }
    CheckFgImageAgreement(indirect);
    CheckFgImageAgreement(caustic);

    PreparedGraph replacement(fixture, FG_CAUSTIC_PACKAGE, room, FG_IMAGE_SEEDS[0], FG_VIEW_EXTENT);
    Array<math::Vector3> pixels;
    RenderGuidedFgMean(replacement, fixture, FG_IMAGE_FRAMES, pixels, FG_IMAGE_EXTENT);
    REQUIRE(ComputeFgRegionRed(pixels, FG_RECEIVER_REGION) > 0);
    room.Materials[room.MaterialSlots[room.FirstEmitterTriangle]].Emission = {};
    replacement.Update(room, FG_IMAGE_SEEDS[0] + 1);
    RenderGuidedFgMean(replacement, fixture, 1, pixels, FG_IMAGE_EXTENT);
    CHECK(ComputeFgRegionRed(pixels, {0, 0, FG_IMAGE_EXTENT.Width, FG_IMAGE_EXTENT.Height}) == 0);
}

TEST_CASE("Guided FG matches the CPU disk estimate for caustics seen through a glossy reflector",
          "[render-graph][gpu][guided-fg][template][reference-compute]")
{
    scene_source::SceneSource scene;
    ReadTestScene("reflective_caustics/reflective-caustics.luscene.json", scene);
    testing::FgImageFixture room;
    room.Build(scene);
    room.Cameras[0] = testing::MakeFgGlossyEdgeView();
    constexpr PackageLocation PACKAGE{LUDUS_RG3_GUIDED_FG_COMPONENT_4_DIRECTORY, "rg2_guided_fg_component_4.lurgrt"};
    constexpr uint32 FRAME_COUNT = 128;
    constexpr usize COLOR_CHANNELS = 3;
    constexpr uint32 MINIMUM_DETACHED_HITS = FRAME_COUNT / 8;
    StaticArray<FgImagePairs, COLOR_CHANNELS> channels{};
    FgImagePairs detachedRegion;
    GraphGpuFixture fixture(false, false);
    PreparedGraph graph(fixture, PACKAGE, room, FG_IMAGE_SEEDS[0], FG_VIEW_EXTENT);
    for (usize repeat = 0; repeat < FG_IMAGE_SEED_COUNT; ++repeat)
    {
        const uint64 seed = FG_IMAGE_SEEDS[repeat];
        if (repeat > 0)
        {
            graph.Update(room, seed);
        }
        testing::FgGlossyCausticsResult expected;
        testing::FgEdgeProfile profile{};
        testing::ComputeFgGlossyCaustics(room, room.Cameras[0], seed, FRAME_COUNT, expected, &profile);
        CAPTURE(seed, expected.ReflectedReceiverSamples, expected.DetachedReceiverSamples, expected.RetainedCaustics);
        REQUIRE(expected.RetainedCaustics > 0);
        REQUIRE(expected.ReflectedReceiverSamples > 0);
        REQUIRE(expected.DetachedReceiverSamples > 0);
        float64 detachedExcess = 0;
        for (usize row = 0; row < testing::FG_DETACHED_EDGE_ROWS; ++row)
        {
            REQUIRE(profile[row].DistanceFromEdgeWorld < 0);
            detachedExcess += profile[row].CrossSurfaceRadiance * profile[row].AreaWorld;
        }
        // The detached strip is within the disk and plane tests. A same-surface
        // reference excludes the excess contributed by photons on the main receiver.
        CHECK(detachedExcess > 0);
        Array<math::Vector3> measured;
        RenderGuidedFgMean(graph, fixture, FRAME_COUNT, measured, FG_IMAGE_EXTENT);
        math::Vector3d referenceMean{};
        usize detachedPixelCount = 0;
        float64 detachedCpu = 0;
        float64 detachedGpu = 0;
        for (usize pixelIndex = 0; pixelIndex < expected.Image.GetSize(); ++pixelIndex)
        {
            const math::Vector3d referencePixel = expected.Image[pixelIndex];
            referenceMean = referenceMean + referencePixel * (1.0 / testing::FG_IMAGE_PHOTON_PATHS);
            const uint32 detachedHits = expected.DetachedHitsPerPixel[pixelIndex];
            if (detachedHits >= MINIMUM_DETACHED_HITS && 2 * detachedHits >= expected.ReflectedHitsPerPixel[pixelIndex])
            {
                detachedCpu += referencePixel.X;
                detachedGpu += static_cast<float64>(measured[pixelIndex].X);
                ++detachedPixelCount;
            }
        }
        REQUIRE(detachedPixelCount > 0);
        detachedRegion.Cpu[repeat] = detachedCpu / static_cast<float64>(detachedPixelCount);
        detachedRegion.Gpu[repeat] = detachedGpu / static_cast<float64>(detachedPixelCount);
        const math::Vector3 measuredMean = ComputeImageMean(measured);
        channels[0].Cpu[repeat] = referenceMean.X;
        channels[1].Cpu[repeat] = referenceMean.Y;
        channels[2].Cpu[repeat] = referenceMean.Z;
        channels[0].Gpu[repeat] = static_cast<float64>(measuredMean.X);
        channels[1].Gpu[repeat] = static_cast<float64>(measuredMean.Y);
        channels[2].Gpu[repeat] = static_cast<float64>(measuredMean.Z);
    }
    for (const FgImagePairs& channel : channels)
    {
        CheckFgImageAgreement(channel);
    }
    CheckFgImageAgreement(detachedRegion);
}

// Run this hidden evidence case with -s to print the physical profile and its
// independently seeded, radius-free reference over the same receiver rows.
TEST_CASE("Guided FG measures the saved receiver's physical edge", "[.guided-fg-edge-profile]")
{
    scene_source::SceneSource scene;
    ReadTestScene("reflective_caustics/reflective-caustics.luscene.json", scene);
    testing::FgImageFixture room;
    room.Build(scene);
    const renderer::ViewDescription view = testing::MakeFgGlossyEdgeView();
    constexpr uint32 REFERENCE_FRAMES = 8192;
    constexpr usize BUDGET_COUNT = 3;
    constexpr StaticArray<uint32, BUDGET_COUNT> BUDGETS{{32, 128, 512}};
    constexpr StaticArray<uint64, FG_IMAGE_SEED_COUNT> REFERENCE_SEEDS{{701, 1701, 2701}};
    for (usize repeat = 0; repeat < FG_IMAGE_SEED_COUNT; ++repeat)
    {
        testing::FgEdgeProfile unfiltered{};
        testing::ComputeFgUnfilteredEdge(room, REFERENCE_SEEDS[repeat], REFERENCE_FRAMES, unfiltered);
        for (uint32 budget : BUDGETS)
        {
            testing::FgGlossyCausticsResult result;
            testing::FgEdgeProfile filtered{};
            testing::ComputeFgGlossyCaustics(room, view, FG_IMAGE_SEEDS[repeat], budget, result, &filtered);
            for (usize row = 0; row < filtered.GetSize(); ++row)
            {
                const testing::FgEdgeRow& probe = filtered[row];
                INFO("seed " << FG_IMAGE_SEEDS[repeat] << " frames " << budget << " edge distance "
                             << probe.DistanceFromEdgeWorld << " row area " << probe.AreaWorld << " red "
                             << probe.Radiance << " cross-surface red " << probe.CrossSurfaceRadiance
                             << " reference seed " << REFERENCE_SEEDS[repeat] << " reference red "
                             << unfiltered[row].Radiance);
                CHECK(math::IsFinite(probe.Radiance) == true);
                CHECK(probe.DistanceFromEdgeWorld == unfiltered[row].DistanceFromEdgeWorld);
                CHECK(probe.AreaWorld == unfiltered[row].AreaWorld);
            }
        }
    }
}

TEST_CASE("Guided FG retains the low-score caustic under a frozen direction schedule",
          "[render-graph][gpu][guided-fg][template]")
{
    scene_source::SceneSource scene;
    ReadTestScene("reflective_caustics/reflective-caustics.luscene.json", scene);
    testing::FgImageFixture room;
    room.Build(scene);
    GraphGpuFixture fixture(false, false);
    PreparedGraph graph(fixture, FG_FROZEN_PACKAGE, room, FG_IMAGE_SEEDS[0], FG_VIEW_EXTENT);
    FgImagePairs guided;
    FgImagePairs uniformVersusGuided;
    uint64 lowScoreVisible = 0;
    for (usize repeat = 0; repeat < FG_IMAGE_SEED_COUNT; ++repeat)
    {
        const uint64 seed = FG_IMAGE_SEEDS[repeat];
        if (repeat > 0)
        {
            graph.Update(room, seed);
        }
        testing::FgImageOracleResult frozen;
        testing::ComputeFgImageOracle(room, seed, FG_IMAGE_FRAMES, frozen, true);
        testing::FgImageOracleResult uniform;
        testing::ComputeFgImageOracle(room, seed, FG_IMAGE_FRAMES, uniform);
        CAPTURE(seed,
                frozen.StoredPhotons,
                frozen.VisibleCausticPhotons,
                frozen.LowScoreEmitted,
                frozen.LowScoreVisible,
                uniform.StoredPhotons,
                uniform.VisibleCausticPhotons,
                uniform.LowScoreEmitted,
                uniform.LowScoreVisible);
        REQUIRE(frozen.LowScoreEmitted > 0);
        lowScoreVisible += frozen.LowScoreVisible;
        Array<math::Vector3> measured;
        RenderGuidedFgMean(graph, fixture, FG_IMAGE_FRAMES, measured, FG_IMAGE_EXTENT);
        guided.Cpu[repeat] = ComputeFgRegionRed(frozen.VisibleCaustics, FG_RECEIVER_REGION);
        guided.Gpu[repeat] = ComputeFgRegionRed(measured, FG_RECEIVER_REGION);
        uniformVersusGuided.Cpu[repeat] = ComputeFgRegionRed(uniform.VisibleCaustics, FG_RECEIVER_REGION);
        uniformVersusGuided.Gpu[repeat] = guided.Cpu[repeat];
        constexpr float64 DARK_TOLERANCE = 1e-6;
        CHECK(ComputeFgRegionRed(measured, FG_BLOCKED_REGION) <= DARK_TOLERANCE);
    }
    CHECK(lowScoreVisible > 0);
    CheckFgImageAgreement(guided);
    CheckFgImageAgreement(uniformVersusGuided);
}

TEST_CASE("Guided FG preserves radiance when one point source is split into many lights",
          "[render-graph][gpu][guided-fg][many-lights]")
{
    GraphGpuFixture fixture(false, false);
    CornellBox room;
    room.Materials[CORNELL_LIGHT].Emission = {0, 0, 0};
    for (renderer::SceneShaderMaterial& material : room.Materials)
    {
        material.Scattering.Model = ludus::content::scene_format::MaterialModel::Diffuse;
    }
    constexpr usize LIGHT_COUNT = 64;
    constexpr usize FRAME_COUNT = 64;
    constexpr float32 TOTAL_INTENSITY = 2;
    constexpr math::Vector3 POSITION_WORLD{0, .6F, .2F};
    StaticArray<renderer::DirectLight, LIGHT_COUNT> lights{};
    for (usize light = 0; light < lights.GetSize(); ++light)
    {
        lights[light].SourceId = light + 1;
        lights[light].Kind = renderer::LightKind::Point;
        lights[light].Position = POSITION_WORLD;
        lights[light].Intensity = TOTAL_INTENSITY / static_cast<float32>(LIGHT_COUNT);
    }
    constexpr PackageLocation LOCATION{LUDUS_RG3_GUIDED_RESTIR_FG_PLUS_TEMPLATE_DIRECTORY,
                                       "rg2_guided_restir_fg_plus_template.lurgrt"};
    // The template renders at half the view extent. Keep every light and temporal sample while
    // reducing per-frame software rendering cost for the image-mean comparison.
    constexpr ExportExtent VIEW_EXTENT{WIDTH, HEIGHT};
    constexpr ExportExtent SAMPLE_EXTENT{VIEW_EXTENT.Width / 2, VIEW_EXTENT.Height / 2};
    Array<math::Vector3> many;
    room.Inputs.Lights = {lights.GetData(), lights.GetSize()};
    {
        PreparedGraph graph(fixture, LOCATION, room, 1, VIEW_EXTENT);
        RenderGuidedFgMean(graph, fixture, FRAME_COUNT, many, SAMPLE_EXTENT);
    }
    lights[0].Intensity = TOTAL_INTENSITY;
    room.Inputs.Lights = {lights.GetData(), 1};
    Array<math::Vector3> single;
    {
        PreparedGraph graph(fixture, LOCATION, room, 1, VIEW_EXTENT);
        RenderGuidedFgMean(graph, fixture, FRAME_COUNT, single, SAMPLE_EXTENT);
    }
    const math::Vector3 expected = ComputeImageMean(single);
    const math::Vector3 measured = ComputeImageMean(many);
    INFO("64 lights " << measured.X << ',' << measured.Y << ',' << measured.Z << "; one light " << expected.X << ','
                      << expected.Y << ',' << expected.Z);
    constexpr float32 MINIMUM_RADIANCE = .01F;
    REQUIRE(expected.Y > MINIMUM_RADIANCE);
    constexpr float32 RELATIVE_TOLERANCE = .15F;
    CheckMeansAgree(measured, expected, RELATIVE_TOLERANCE);
}

TEST_CASE("Stochastic pairwise GI admits maximum draws, scattered targets and path depth",
          "[render-graph][gpu][restir-gi][pairwise-reuse]")
{
    GraphGpuFixture fixture;
    CornellBox room;
    const PackageLocation maximum{LUDUS_RG3_RESTIR_GI_PAIRWISE_MAX_DRAWS_DIRECTORY,
                                  "rg2_restir_gi_pairwise_max_draws.lurgrt"};
    PreparedGraph restir(fixture, maximum, room, 1);
    constexpr usize PASS_COUNT = 4;
    REQUIRE(restir.Plan.Passes.GetSize() == PASS_COUNT);
    // Eight inverse-support and eight forward-support tests share the spatial
    // pass's 16 visibility queries; path transport runs in the initial pass.
    constexpr usize FRAME_COUNT = 32;
    Array<math::Vector3> mean;
    RenderRestirGiMean(restir, fixture, FRAME_COUNT, mean);
    constexpr float32 MINIMUM_ROOM_RADIANCE = .05F;
    CHECK(ComputeImageMean(mean).Y > MINIMUM_ROOM_RADIANCE);
}

TEST_CASE("Rough pair graph captures fresh and cached analytic transport in linear radiance",
          "[render-graph][gpu][rough-pair-slice][template][reference-compute]")
{
    const bool isCached = GENERATE(false, true);
    const PackageLocation cached{LUDUS_RG3_ROUGH_PAIR_SLICE_TEMPLATE_DIRECTORY, "rg2_rough_pair_slice_template.lurgrt"};
    const PackageLocation fresh{LUDUS_RG3_ROUGH_PAIR_SLICE_FRESH_DIRECTORY, "rg2_rough_pair_slice_fresh.lurgrt"};
    const GraphGpuFixture fixture(false, false);
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(isCached == true ? cached : fresh);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    const renderer::RenderGraphPrograms programs =
        package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    REQUIRE(plan.Passes.GetSize() == (isCached == true ? 2 : 1));
    REQUIRE(renderer::RequiresHardwareRayTracing(plan) == false);

    // A 9x9 capture exercises the unpaired last column and row-band dispatch.
    constexpr uint32 REFERENCE_EXTENT = 36;
    constexpr uint32 CAPTURE_EXTENT = 9;
    constexpr uint32 SAMPLE_COUNT = 256;
    renderer::RenderGraphCapture capture;
    renderer::RenderGraphCaptureSettings settings;
    settings.TargetSamples = SAMPLE_COUNT;
    settings.TileCount = 2;
    const rhi::RasterStatus started =
        capture.Start(fixture.Device, fixture.Surface, plan, programs, REFERENCE_EXTENT, REFERENCE_EXTENT, settings);
    REQUIRE((started == rhi::RasterStatus::Ready || started == rhi::RasterStatus::Pending));
    const CornellBox room;
    const renderer::RenderGraphCapturePhase phase = FinishCapture(capture, room, 1);
    const renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    CAPTURE(isCached, phase, capture.GetStatus(), capture.GetProblem(), info.FailedPixels);
    REQUIRE(phase == renderer::RenderGraphCapturePhase::Complete);
    REQUIRE(info.Width == CAPTURE_EXTENT);
    REQUIRE(info.Height == CAPTURE_EXTENT);
    CHECK(info.MinimumSamples == SAMPLE_COUNT);
    const BorrowedView<const renderer::RenderGraphCapturePixel> pixels = capture.GetPixels();
    REQUIRE(pixels.GetSize() == static_cast<usize>(CAPTURE_EXTENT) * CAPTURE_EXTENT);
    // Independent 34-point per-segment Gauss–Legendre quadrature in tools/sms-benchmark/rough_pair.py.
    // The bound allows Monte Carlo error at SAMPLE_COUNT and covers a pair and an unpaired receiver.
    constexpr uint32 MIDDLE = CAPTURE_EXTENT / 2;
    constexpr float32 ABSOLUTE_TOLERANCE = .002F;
    CHECK(math::Abs(pixels[0].Mean.X - .00370181F) < ABSOLUTE_TOLERANCE);
    CHECK(math::Abs(pixels[MIDDLE * CAPTURE_EXTENT + MIDDLE].Mean.X - .05130686F) < ABSOLUTE_TOLERANCE);
    CHECK(math::Abs(pixels[(MIDDLE + 1) * CAPTURE_EXTENT - 1].Mean.X - .01486625F) < ABSOLUTE_TOLERANCE);
}

namespace
{
/// Material slots of the thin-emitter scenes.
constexpr uint32 THIN_RECEIVER_MATERIAL = 0;
constexpr uint32 THIN_WIRE_MATERIAL = 1;
constexpr uint32 THIN_BLOCKER_MATERIAL = 2;
constexpr usize THIN_MATERIAL_COUNT = 3;

/// Thin-emitter quads as one mesh, seen from one metre past the wire. The mesh borrows this object's arrays, so it is
/// neither copied nor moved.
struct ThinEmitterRoom final
{
    static constexpr usize QUAD_CAPACITY = testing::THIN_EMITTER_QUAD_COUNT;
    StaticArray<math::Vector3, QUAD_CAPACITY * testing::THIN_EMITTER_QUAD_CORNERS> Positions{};
    StaticArray<uint32, QUAD_CAPACITY * testing::THIN_EMITTER_QUAD_INDICES> Indices{};
    StaticArray<uint32, QUAD_CAPACITY * 2> Slots{};
    StaticArray<uint32, THIN_MATERIAL_COUNT> Bindings{
        {THIN_RECEIVER_MATERIAL, THIN_WIRE_MATERIAL, THIN_BLOCKER_MATERIAL}};
    StaticArray<renderer::SceneShaderMaterial, THIN_MATERIAL_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    StaticArray<renderer::DirectLight, 1> Lights{};
    renderer::SceneShaderInputs Inputs;
    usize QuadCount = 0;

    explicit ThinEmitterRoom(testing::ThinEmitterVariant variant) : ThinEmitterRoom()
    {
        const testing::ThinEmitterQuads quads = testing::MakeThinEmitterQuads(variant);
        for (usize quad = 0; quad < testing::GetThinEmitterQuadCount(variant); ++quad)
        {
            addQuad(quads[quad],
                    quad == testing::THIN_RECEIVER_QUAD  ? THIN_RECEIVER_MATERIAL
                    : quad == testing::THIN_BLOCKER_QUAD ? THIN_BLOCKER_MATERIAL
                                                         : THIN_WIRE_MATERIAL);
        }
    }
    /// The receiver lit by a point light at the origin, with or without the blocker in front of the light.
    explicit ThinEmitterRoom(bool hasPointLightBlocker) : ThinEmitterRoom()
    {
        addQuad(
            testing::MakeFacingSquare(testing::THIN_RECEIVER_HALF_EXTENT_WORLD, testing::THIN_RECEIVER_DISTANCE_WORLD),
            THIN_RECEIVER_MATERIAL);
        if (hasPointLightBlocker == true)
        {
            addQuad(testing::MakeThinBlocker(testing::POINT_LIGHT_BLOCKER_DISTANCE_WORLD), THIN_BLOCKER_MATERIAL);
        }
        Lights[0].SourceId = 1;
        Lights[0].Kind = renderer::LightKind::Point;
        Lights[0].Range = 100;
        Inputs.Lights = {Lights.GetData(), Lights.GetSize()};
    }
    ThinEmitterRoom(const ThinEmitterRoom&) = delete;
    ThinEmitterRoom& operator=(const ThinEmitterRoom&) = delete;

private:
    ThinEmitterRoom()
    {
        Materials[THIN_RECEIVER_MATERIAL].BaseColor = testing::THIN_RECEIVER_ALBEDO;
        Materials[THIN_WIRE_MATERIAL].BaseColor = {};
        Materials[THIN_WIRE_MATERIAL].Emission = {testing::WIRE_RADIANCE,
                                                  testing::WIRE_RADIANCE,
                                                  testing::WIRE_RADIANCE};
        Materials[THIN_BLOCKER_MATERIAL].BaseColor = {};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        // A pinhole at z = 1 looks along +z, so its rays see only the receiver.
        constexpr float32 EYE_Z_WORLD = 1;
        constexpr float32 FOCAL_LENGTH = 2;
        constexpr float32 NEAR_WORLD = .5F;
        constexpr float32 FAR_WORLD = 10;
        constexpr float32 DEPTH_SCALE = FAR_WORLD / (FAR_WORLD - NEAR_WORLD);
        math::Matrix4& worldToClip = Cameras[0].WorldToClip;
        worldToClip.Columns[0] = {FOCAL_LENGTH * static_cast<float32>(HEIGHT) / static_cast<float32>(WIDTH), 0, 0, 0};
        worldToClip.Columns[1] = {0, FOCAL_LENGTH, 0, 0};
        worldToClip.Columns[2] = {0, 0, DEPTH_SCALE, 1};
        worldToClip.Columns[3] = {0, 0, -DEPTH_SCALE * (NEAR_WORLD + EYE_Z_WORLD), -EYE_Z_WORLD};
        Cameras[0].CameraPosition = {0, 0, EYE_Z_WORLD};
    }
    void addQuad(const testing::ThinEmitterQuad& cornersWorld, uint32 material)
    {
        const usize firstVertex = QuadCount * testing::THIN_EMITTER_QUAD_CORNERS;
        const usize firstIndex = QuadCount * testing::THIN_EMITTER_QUAD_INDICES;
        for (usize corner = 0; corner < testing::THIN_EMITTER_QUAD_CORNERS; ++corner)
        {
            Positions[firstVertex + corner] = cornersWorld[corner];
        }
        for (usize index = 0; index < testing::THIN_EMITTER_QUAD_INDICES; ++index)
        {
            Indices[firstIndex + index] = static_cast<uint32>(firstVertex) + testing::THIN_EMITTER_TRIANGULATION[index];
        }
        Slots[QuadCount * 2] = material;
        Slots[QuadCount * 2 + 1] = material;
        ++QuadCount;
        Meshes[0].Geometry = {Positions.GetData(),
                              QuadCount * testing::THIN_EMITTER_QUAD_CORNERS,
                              Indices.GetData(),
                              QuadCount * testing::THIN_EMITTER_QUAD_INDICES};
        Meshes[0].MaterialSlots = {Slots.GetData(), QuadCount * 2};
        Meshes[0].MaterialBindings = {Bindings.GetData(), Bindings.GetSize()};
    }
};
/// Compare the thin wire's light with the enlarged wire's, then check both nearby blockers, in one cooked graph.
void CheckThinEmitterGraph(const PackageLocation& location, bool isNativeTraversal)
{
    const GraphGpuFixture fixture(false, isNativeTraversal);
    constexpr uint32 SHADE_PASS = 1;
    constexpr uint64 REVISION = 1;
    // Mean linear radiance, red channel. Equal revisions repeat the same random draws for every room.
    const auto measure = [&fixture, &location](const ThinEmitterRoom& room, uint32 frameCount) {
        PreparedGraph graph(fixture, location, room, REVISION);
        for (uint32 frame = 0; frame < frameCount; ++frame)
        {
            RenderFrame(graph.Graph, fixture);
        }
        Array<uint8> pixels;
        ReadExport(graph.Graph, fixture, graph.GetOnlyExport(), {}, pixels);
        REQUIRE(CountFailurePixels(pixels) == 0);
        Array<math::Vector4> records;
        ReadAccumulation(graph.Graph, fixture, SHADE_PASS, records);
        float64 sum = 0;
        for (usize record = 0; record < records.GetSize(); record += renderer::RENDER_GRAPH_ACCUMULATION_WORDS)
        {
            sum += static_cast<float64>(records[record].X);
        }
        return sum / (static_cast<float64>(WIDTH) * HEIGHT * frameCount);
    };
    constexpr uint32 FRAME_COUNT = 64;
    constexpr float64 RELATIVE_TOLERANCE = 2e-3;
    const float64 controlMean = measure(ThinEmitterRoom(testing::ThinEmitterVariant::Control), FRAME_COUNT);
    REQUIRE(controlMean > 0);
    const float64 thinMean = measure(ThinEmitterRoom(testing::ThinEmitterVariant::Thin), FRAME_COUNT);
    const float64 keptShare = thinMean * testing::WIRE_CONTROL_AREA_SCALE / controlMean;
    CAPTURE(thinMean, controlMean, keptShare);
    CHECK(math::Abs(keptShare - 1) <= RELATIVE_TOLERANCE);
    CHECK(measure(ThinEmitterRoom(testing::ThinEmitterVariant::Blocked), FRAME_COUNT) == 0);
    // A point light is no surface, so its ray still ends one representable step before it.
    CHECK(measure(ThinEmitterRoom(false), 1) > 0);
    CHECK(measure(ThinEmitterRoom(true), 1) == 0);
}
} // namespace

TEST_CASE("Render graph shadow rays keep a micrometre-scale emitter's light and the shadows of nearby blockers",
          "[render-graph][gpu][compute-ray-tracing][template][thin-emitter]")
{
    SECTION("LUSL")
    {
        CheckThinEmitterGraph(
            {LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_TEMPLATE_DIRECTORY, "rg2_compute_ray_tracing_bvh_template.lurgrt"},
            false);
    }
    SECTION("Slang original")
    {
        CheckThinEmitterGraph({LUDUS_RG3_COMPUTE_RAY_TRACING_BVH_SLANG_ORACLE_DIRECTORY,
                               "rg2_compute_ray_tracing_bvh_slang_oracle.lurgrt"},
                              false);
    }
}

TEST_CASE("Render graph native shadow rays keep a micrometre-scale emitter's light and nearby blockers' shadows",
          "[render-graph][gpu][compute-ray-tracing][template][thin-emitter]")
{
    CheckThinEmitterGraph({LUDUS_RG3_COMPUTE_RAY_TRACING_TEMPLATE_DIRECTORY, "rg2_compute_ray_tracing_template.lurgrt"},
                          true);
}
