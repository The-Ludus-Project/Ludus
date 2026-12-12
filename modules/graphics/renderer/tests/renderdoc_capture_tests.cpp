// G3 repeatable Vulkan and Metal capture pair. This is a small derivative of the clustered
// deferred parity fixture, with opaque overlap and an alpha cutout at known depths.
#include "render_graph_readback_fixture.h"
#include "renderer_composite.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graphics_capture.h>

#include "test_files.hpp"

#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace format = ludus::content::render_graph_format;
namespace files = ludus::test_support;
namespace
{
std::string MakeHex(BorrowedView<const uint8> bytes)
{
    constexpr std::string_view DIGITS = "0123456789abcdef";
    constexpr uint32 NIBBLE_BITS = 4;
    constexpr uint32 NIBBLE_MASK = 15;
    std::string text;
    for (const uint8 byte : bytes)
    {
        text += DIGITS[byte >> NIBBLE_BITS];
        text += DIGITS[byte & NIBBLE_MASK];
    }
    return text;
}
std::string ReadProgramName(const rhi::RasterShaderDescription& shader)
{
    const BorrowedView<const char> name = shader.Artifact.DebugName;
    REQUIRE(name.IsEmpty() == false);
    return {name.GetDataOrNull(), name.GetSize()};
}
void WriteText(const std::string& path, const std::string& text)
{
    REQUIRE(files::WriteFile(path, {reinterpret_cast<const uint8*>(text.data()), text.size()}) == true);
}
} // namespace

TEST_CASE("G3 capture pairs verify opaque and masked prepass parity", "[gpu][renderdoc]")
{
    const bool hasAlphaMask = GENERATE(false, true);
    const bool shouldUseSlang = GENERATE(false, true);
    // Exercise early negotiation even when adapter enumeration precedes device startup.
    rhi::AdapterCatalog catalog;
    REQUIRE(rhi::GetAdapterCatalog(catalog) == rhi::AdapterStatus::Ready);
    constexpr usize MATERIAL_COUNT = 3;
    constexpr usize MASK_BYTES = TEXEL_BYTES * 2;
#if defined(LUDUS_PLATFORM_MACOS)
    constexpr rhi::GraphicsCaptureTool TOOL = rhi::GraphicsCaptureTool::Metal;
    const char* destinationOrNull = std::getenv("LUDUS_METAL_CAPTURE_DIRECTORY");
#else
    constexpr rhi::GraphicsCaptureTool TOOL = rhi::GraphicsCaptureTool::RenderDoc;
    const char* destinationOrNull = std::getenv("LUDUS_RENDERDOC_CAPTURE_DIRECTORY");
#endif
    StaticArray<uint8, PIXEL_BYTES> ordinary{};
    for (const bool shouldUsePrepass : {false, true})
    {
        GraphGpuFixture fixture;
        rhi::GraphicsCaptureCapabilities capabilities;
        REQUIRE(rhi::GetGraphicsCaptureCapabilities(fixture.Device, capabilities) == rhi::GraphicsCaptureError::None);
        REQUIRE(capabilities.Tool == TOOL);
        if (capabilities.IsToolAttached == false)
        {
            CHECK(capabilities.Unavailable == rhi::GraphicsCaptureError::RestartRequired);
        }
        const std::string configuration = shouldUsePrepass == true ? "ZPrepass" : "Default";
        const PackageLocation location =
            shouldUseSlang == true
                ? (shouldUsePrepass == true
                       ? PackageLocation{LUDUS_CAPTURE_SLANG_ZPREPASS_DIRECTORY, "capture_slang_ZPrepass.lurgrt"}
                       : PackageLocation{LUDUS_CAPTURE_SLANG_DEFAULT_DIRECTORY, "capture_slang_Default.lurgrt"})
                : (shouldUsePrepass == true
                       ? PackageLocation{LUDUS_CAPTURE_ZPREPASS_DIRECTORY, "capture_ZPrepass.lurgrt"}
                       : PackageLocation{LUDUS_CAPTURE_DEFAULT_DIRECTORY, "capture_Default.lurgrt"});
        const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const renderer::RenderGraphPrograms programs =
            package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        const std::string lightingName = ReadProgramName(programs.DeferredLightingFragment);
        const std::string gbufferName = ReadProgramName(programs.DeferredGBufferFragment);
        const std::string opaqueGbufferName = ReadProgramName(programs.DeferredOpaqueGBufferFragment);
        REQUIRE(PollAtmosphereGraph(
                    fixture,
                    fixture.Graph.Initialize(fixture.Device, package->GetPlan(), programs, nullptr, WIDTH, HEIGHT)) ==
                rhi::RasterStatus::Ready);
        // Identity orthographic projection: reverse-Z means greater depth wins. The
        // background is larger so it remains visible outside the overlapping pair.
        const StaticArray<math::Vector3, VERTEX_COUNT> backgroundPositionsMesh{
            {{-.8F, -.8F, .25F}, {.8F, -.8F, .25F}, {0, .8F, .25F}}};
        const StaticArray<math::Vector3, VERTEX_COUNT> normalsMesh{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
        const StaticArray<math::Vector2, VERTEX_COUNT> texcoordsUv{{{0, 0}, {1, 0}, {.5F, 1}}};
        const StaticArray<math::Vector4, VERTEX_COUNT> colors{{{1, 1, 1, .5F}, {1, 1, 1, .5F}, {1, 1, 1, .5F}}};
        const StaticArray<uint8, MASK_BYTES> mask{{255, 255, 255, 0, 255, 255, 255, 255}};
        const StaticArray<uint32, MATERIAL_COUNT> bindings{{0, 1, 2}};
        StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
        StaticArray<renderer::RenderGraphItem, MATERIAL_COUNT> items{};
        StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
        for (usize index = 0; index < MATERIAL_COUNT; ++index)
        {
            meshes[index] = fixture.Meshes[0];
            meshes[index].Geometry.Normals = normalsMesh.GetData();
            meshes[index].Geometry.Texcoords = texcoordsUv.GetData();
            meshes[index].MaterialBindings = {&bindings[index], 1};
            items[index] = fixture.Items[0];
            items[index].SourceId = index + 1;
            items[index].MeshIndex = static_cast<uint32>(index);
            materials[index].BaseColor = {};
        }
        meshes[0].Geometry.Positions = backgroundPositionsMesh.GetData();
        meshes[2].Geometry.Colors = {colors.GetData(), colors.GetSize()};
        items[2].MeshToWorld.Translation.Z = .25F;
        materials[0].Emission = {.25F, 0, 0};
        materials[1].Emission = {0, .5F, 0};
        materials[2].Emission = {0, 0, .75F};
        materials[2].IsAlphaMasked = hasAlphaMask;
        materials[2].AlphaCutoff = .5F;
        materials[2].ColorTexture = {mask.GetData(), mask.GetSize(), MASK_BYTES, 2, 1, rhi::RasterFormat::Rgba8Srgb};
        fixture.Cameras[0].Depth = renderer::DepthConvention::ReverseZ;
        fixture.Cameras[0].OrthographicCamera = true;
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {materials.GetData(), materials.GetSize()};
        renderer::RenderGraphReport sceneReport;
        const rhi::RasterStatus updated =
            PollAtmosphereGraph(fixture,
                                fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                     {items.GetData(), items.GetSize()},
                                                     {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                     1,
                                                     renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                     sceneReport,
                                                     &inputs,
                                                     1));
        REQUIRE(updated == rhi::RasterStatus::Ready);
        rhi::GraphicsCaptureIdentity identity;
        std::string destination;
        if (destinationOrNull != nullptr)
        {
            destination = std::string(destinationOrNull) + "/" + (shouldUseSlang == true ? "Slang" : "") +
                          configuration + (hasAlphaMask == true ? "Cutout" : "");
            REQUIRE(files::IsExistingPath(destination) == false);
            REQUIRE(files::CreateDirectories(destination) == true);
            const rhi::GraphicsCaptureRequest request
            {
                .Destination = {destination.data(), destination.size()},
                .DeadlineMilliseconds = rhi::MAX_GRAPHICS_CAPTURE_DEADLINE_MILLISECONDS,
                .Target = {},
            };
            REQUIRE(rhi::RequestGraphicsCapture(fixture.Device, request, identity) == rhi::GraphicsCaptureError::None);
        }
        ReadAtmosphereFrame(fixture);
        if (destinationOrNull != nullptr)
        {
            rhi::GraphicsCaptureReport report;
            REQUIRE(rhi::GetGraphicsCaptureReport(identity, report) == rhi::GraphicsCaptureError::None);
            CAPTURE(report.Diagnostic.GetData());
            REQUIRE(report.State == rhi::GraphicsCaptureState::Complete);
            REQUIRE(files::CopyRegularFile(std::string(location.Directory) + "/" + std::string(location.File),
                                           destination + "/package.lurgrt") == true);
            REQUIRE(files::CopyRegularFile(std::string(location.Directory) + "/" + std::string(location.File) +
                                               ".resources.json",
                                           destination + "/package.lurgrt.resources.json") == true);
            const std::string depthNames =
                shouldUsePrepass == true ? "\"depthPrograms\":[\"" + ReadProgramName(programs.ForwardDepth) + "\",\"" +
                                               ReadProgramName(programs.ForwardShadow) + "\"],\"transferProgram\":\"" +
                                               ReadProgramName(programs.DeferredDepthCopyFragment) + "\","
                                         : "";
            WriteText(destination + "/fixture.json",
                      "{\"configuration\":\"" + configuration +
                          "\",\"hasAlphaMask\":" + (hasAlphaMask == true ? "true" : "false") + ",\"generation\":\"" +
                          MakeHex(package->GetGenerationIdentity()) +
                          "\",\"width\":96,\"height\":64,"
                          "\"depth\":\"reverse-Z\",\"format\":\"Depth32Float\"," +
                          depthNames + "\"gbufferPrograms\":[\"" + gbufferName + "\",\"" + opaqueGbufferName +
                          "\"],\"lightingProgram\":\"" + lightingName + "\",\"artifact\":\"" +
                          report.Artifact.GetData() + "\"}\n");
            REQUIRE(files::WriteFile(destination + "/final.rgba8",
                                     {fixture.Pixels.GetData(), fixture.Pixels.GetSize()}) == true);
        }
        const StaticArray<uint8, PIXEL_BYTES> acceptedPixels = fixture.Pixels;
        materials[2].AlphaCutoff = 2;
        CHECK(fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                   {items.GetData(), items.GetSize()},
                                   {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                   2,
                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                   sceneReport,
                                   &inputs,
                                   2) == rhi::RasterStatus::InvalidDescription);
        ReadAtmosphereFrame(fixture);
        CHECK(fixture.Pixels == acceptedPixels);
        materials[2].AlphaCutoff = .5F;
        if (shouldUsePrepass == true)
        {
            CHECK(fixture.Pixels == ordinary);
        }
        else
        {
            ordinary = fixture.Pixels;
        }
        // Inspect the depth target consumed by the G-buffer/resolve. The last depth
        // resource is the copied destination in ZPrepass and the ordinary target in Default.
        uint32 depthResource = format::ABSENT;
        for (usize index = 0; index < package->GetPlan().Resources.GetSize(); ++index)
        {
            if (package->GetPlan().Resources[index].Kind == format::Aspect::Depth)
            {
                depthResource = static_cast<uint32>(index);
            }
        }
        REQUIRE(depthResource != format::ABSENT);
        rhi::TextureHandle depth;
        rhi::TextureAspect aspect;
        REQUIRE(fixture.Graph.GetResourceAllocation(depthResource, depth, aspect) == rhi::RasterStatus::Ready);
        DepthDisplay display(fixture.Device, shaders::rg2_depth_bits::Vertex(), shaders::rg2_depth_bits::Fragment());
        StaticArray<uint8, PIXEL_BYTES> depthPixels{};
        display.Show(fixture.Surface, depth, depthPixels);
        CHECK(ReadDepthBits(depthPixels, 30, HEIGHT / 2) == .25F);
        CHECK(ReadDepthBits(depthPixels, 40, HEIGHT / 2) == (hasAlphaMask == true ? .5F : .75F));
        CHECK(ReadDepthBits(depthPixels, 56, HEIGHT / 2) == .75F);
        CHECK(ReadDepthBits(depthPixels, 0, 0) == 0);
        if (hasAlphaMask == true)
        {
            // Texture alpha one times vertex alpha 0.5 passes at the inclusive cutoff above.
            // Raising the cutoff must reveal the middle triangle even at the solid texel.
            materials[2].AlphaCutoff = .75F;
            REQUIRE(PollAtmosphereGraph(fixture,
                                        fixture.Graph.Update({meshes.GetData(), meshes.GetSize()},
                                                             {items.GetData(), items.GetSize()},
                                                             {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                                             3,
                                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                             sceneReport,
                                                             &inputs,
                                                             3)) == rhi::RasterStatus::Ready);
            ReadAtmosphereFrame(fixture);
            display.Show(fixture.Surface, depth, depthPixels);
            CHECK(ReadDepthBits(depthPixels, 40, HEIGHT / 2) == .5F);
            CHECK(ReadDepthBits(depthPixels, 56, HEIGHT / 2) == .5F);
        }
    }
}
