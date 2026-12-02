// Installed SDK: identical masked/opaque overlap through the default graph's two configurations.
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
#    include "ExposureHigh.h"
#    include "ExposureLow.h"
#    include <ludus/content/json.h>
#endif
#include "masked_Default.h"
#include "masked_ZPrepass.h"
#include "renderer_composite.h"

#include <ludus/foundation/base/diagnostic.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/content/content.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize TEXEL_BYTES = 4;
constexpr usize PIXEL_BYTES = usize{WIDTH} * HEIGHT * TEXEL_BYTES;
constexpr usize CORNER_COUNT = 3;
constexpr usize MATERIAL_COUNT = 3;
constexpr usize MASK_BYTES = TEXEL_BYTES * 2;
using Pixels = StaticArray<uint8, PIXEL_BYTES>;

struct ExposureRequest final
{
    std::string_view Directory;
    bool IsHigh = false;
    bool IsShifted = false;
    bool ShouldReadPatchEmission = false;
    bool ShouldRepeatTexture = false;
    bool ShouldChangeTexture = false;
};

bool Fail(std::string_view message) noexcept
{
    base::EmergencyReport(base::DiagnosticSeverity::Error, "SDK masked prepass", message);
    return false;
}

bool WaitForGraph(renderer::RenderGraph& inoutGraph, rhi::RasterStatus status) noexcept
{
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm graph preparation deadline");
    }
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = inoutGraph.Poll();
    }
    return status == rhi::RasterStatus::Ready;
}

bool DrawAndRead(rhi::DeviceHandle device,
                 rhi::SurfaceHandle surface,
                 renderer::RenderGraph& inoutGraph,
                 Pixels& outPixels) noexcept
{
    if (rhi::BeginFrame(device, surface) != rhi::DeviceStatus::Ready ||
        inoutGraph.Encode(surface) != rhi::RasterStatus::Ready)
    {
        return Fail("Cannot acquire or encode the graph frame");
    }
    rhi::SubmissionToken completion;
    if (rhi::EndFrame(device, completion) != rhi::RasterStatus::Ready ||
        WaitForGraph(inoutGraph, inoutGraph.ConfirmSubmission(completion)) == false)
    {
        return Fail("Cannot submit or confirm graph frame");
    }
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    time::Deadline exportDeadline;
    if (exportDeadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm export deadline");
    }
    rhi::RasterStatus exported = inoutGraph.GetExport(0, texture, aspect);
    while ((exported == rhi::RasterStatus::Pending || exported == rhi::RasterStatus::NotReady) &&
           exportDeadline.IsExpired(time::Now()) == false)
    {
        threading::SleepFor(time::Milliseconds(1));
        static_cast<void>(inoutGraph.Poll());
        exported = inoutGraph.GetExport(0, texture, aspect);
    }
    if (exported != rhi::RasterStatus::Ready || aspect != rhi::TextureAspect::Color)
    {
        return Fail("Cannot read the submitted color export");
    }
    rhi::ReadbackTicket ticket;
    const rhi::RasterStatus requested = rhi::RequestTextureReadback(device,
                                                                    texture,
                                                                    { .Width = WIDTH, .Height = HEIGHT },
                                                                    usize{WIDTH} * TEXEL_BYTES,
                                                                    ticket);
    if (requested != rhi::RasterStatus::Ready && requested != rhi::RasterStatus::Pending)
    {
        return Fail("Cannot request color readback");
    }
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(120)) != time::TimeStatus::Ok)
    {
        return Fail("Cannot arm readback deadline");
    }
    rhi::RasterStatus copied = rhi::RasterStatus::Pending;
    while ((copied == rhi::RasterStatus::Pending || copied == rhi::RasterStatus::NotReady) &&
           deadline.IsExpired(time::Now()) == false)
    {
        copied = rhi::CopyReadback(device, ticket, outPixels.GetData(), outPixels.GetSize());
        threading::SleepFor(time::Milliseconds(1));
    }
    const rhi::RasterStatus released = rhi::Release(device, ticket);
    return copied == rhi::RasterStatus::Ready && released == rhi::RasterStatus::Ready;
}

#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
bool SavePixels(std::string_view directory, std::string_view name, const Pixels& pixels) noexcept
{
    return ludus::content::SaveFile(directory, name, {pixels.GetData(), pixels.GetSize()}, nullptr) ==
           ludus::content::Status::Ok;
}

bool CaptureExposure(rhi::DeviceHandle device,
                     rhi::SurfaceHandle surface,
                     renderer::RenderGraph& inoutGraph,
                     std::string_view directory,
                     std::string_view outputName) noexcept
{
    constexpr uint64 CAPTURE_DEADLINE_MILLISECONDS = 120'000;
    const rhi::GraphicsCaptureRequest request =
    {
        .Destination = {directory.data(), directory.size()},
        .DeadlineMilliseconds = CAPTURE_DEADLINE_MILLISECONDS,
        .Target = {},
    };
    rhi::GraphicsCaptureIdentity identity;
    if (rhi::RequestGraphicsCapture(device, request, identity) != rhi::GraphicsCaptureError::None)
    {
        return Fail("Cannot arm exposure capture. Launch with MTL_CAPTURE_ENABLED=1 or under RenderDoc.");
    }
    Pixels image;
    if (DrawAndRead(device, surface, inoutGraph, image) == false)
    {
        return Fail("Cannot read the captured display output");
    }
    rhi::GraphicsCaptureReport report;
    if (rhi::GetGraphicsCaptureReport(identity, report) != rhi::GraphicsCaptureError::None ||
        report.State != rhi::GraphicsCaptureState::Complete)
    {
        return Fail("Cannot finalize the exposure capture");
    }
    return SavePixels(directory, outputName, image);
}
#endif

bool RunPair(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const ExposureRequest* exposureOrNull) noexcept
{
    const StaticArray<math::Vector3, CORNER_COUNT> positionsMesh{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
    const StaticArray<math::Vector3, CORNER_COUNT> normalsMesh{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    const StaticArray<math::Vector2, CORNER_COUNT> texcoordsUv{{{0, 0}, {1, 0}, {.5F, 1}}};
    const StaticArray<uint32, CORNER_COUNT> indices{{0, 1, 2}};
    constexpr uint8 MASK_RED_MARKER = 21;
    constexpr uint8 MASK_GREEN_MARKER = 77;
    constexpr uint8 MASK_BLUE_MARKER = 138;
    constexpr uint8 FULL_OPACITY = 255;
    const StaticArray<uint8, MASK_BYTES> mask{{MASK_RED_MARKER,
                                               MASK_GREEN_MARKER,
                                               MASK_BLUE_MARKER,
                                               0,
                                               MASK_RED_MARKER,
                                               MASK_GREEN_MARKER,
                                               MASK_BLUE_MARKER,
                                               FULL_OPACITY}};
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
    const StaticArray<uint8, MASK_BYTES> changedMask{{MASK_RED_MARKER,
                                                      MASK_GREEN_MARKER,
                                                      MASK_BLUE_MARKER,
                                                      FULL_OPACITY,
                                                      MASK_RED_MARKER,
                                                      MASK_GREEN_MARKER,
                                                      MASK_BLUE_MARKER,
                                                      0}};
#endif
    const StaticArray<uint32, MATERIAL_COUNT> bindings{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, MATERIAL_COUNT> meshes{};
    StaticArray<renderer::RenderGraphItem, MATERIAL_COUNT> items{};
    StaticArray<renderer::SceneShaderMaterial, MATERIAL_COUNT> materials{};
    for (usize index = 0; index < MATERIAL_COUNT; ++index)
    {
        meshes[index].Geometry.Positions = positionsMesh.GetData();
        meshes[index].Geometry.Normals = normalsMesh.GetData();
        meshes[index].Geometry.Texcoords = texcoordsUv.GetData();
        meshes[index].Geometry.VertexCount = CORNER_COUNT;
        meshes[index].Geometry.Indices = indices.GetData();
        meshes[index].Geometry.IndexCount = CORNER_COUNT;
        meshes[index].MaterialBindings = {&bindings[index], 1};
        items[index].SourceId = index + 1;
        items[index].MeshIndex = static_cast<uint32>(index);
        materials[index].BaseColor = {};
        materials[index].ShouldRegisterRasterMeshLight = false;
    }
    items[0].MeshToWorld.Translation.Z = -.25F;
    items[2].MeshToWorld.Translation.Z = .25F;
    materials[0].Emission = {.25F, 0, 0};
    materials[1].Emission = {0, .5F, 0};
    materials[2].Emission = {0, 0, .75F};
    materials[2].IsAlphaMasked = true;
    materials[2].ColorTexture = {mask.GetData(), mask.GetSize(), MASK_BYTES, 2, 1, rhi::RasterFormat::Rgba8Srgb};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    renderer::ViewDescription camera;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    camera.OrthographicCamera = true;
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
    if (exposureOrNull != nullptr && exposureOrNull->ShouldReadPatchEmission == true)
    {
        constexpr usize MAX_WORLD_FIXTURE_BYTES = 4096;
        ludus::content::Bytes bytes;
        ludus::content::Diagnostic diagnostic;
        ludus::content::JsonDocument document;
        float64 emission = 0;
        if (ludus::content::ReadFile(exposureOrNull->Directory, "world.json", MAX_WORLD_FIXTURE_BYTES, bytes) !=
                ludus::content::Status::Ok ||
            document.Read(bytes.String(), diagnostic) != ludus::content::Status::Ok ||
            document.Root().Get("emission").At(1).At(1).Number(emission) == false || emission < 0 || emission > 1)
        {
            return Fail("Restore world.json with the patch's green emission in [0, 1] and repeat the capture.");
        }
        materials[1].Emission.Y = static_cast<float32>(emission);
    }
    constexpr usize TRANSLATION_COLUMN = 3;
    constexpr float32 SHIFTED_CAMERA_CLIP_OFFSET = 0.125F;
    if (exposureOrNull != nullptr && exposureOrNull->IsShifted == true)
    {
        camera.WorldToClip.Columns[TRANSLATION_COLUMN].X = SHIFTED_CAMERA_CLIP_OFFSET;
        camera.CameraPosition.X = -SHIFTED_CAMERA_CLIP_OFFSET;
    }
#else
    static_cast<void>(exposureOrNull);
#endif
    Pixels ordinary;
    for (usize configuration = 0; configuration < 2; ++configuration)
    {
        renderer::RenderGraph graph;
        renderer::RenderGraphPrograms programs =
            configuration == 0
                ? packages::masked_Default::MakePrograms(ludus::shaders::renderer_composite::Vertex(),
                                                         ludus::shaders::renderer_composite::Fragment())
                : packages::masked_ZPrepass::MakePrograms(ludus::shaders::renderer_composite::Vertex(),
                                                          ludus::shaders::renderer_composite::Fragment());
        renderer::RenderGraphPlan plan =
            configuration == 0 ? packages::masked_Default::MakePlan() : packages::masked_ZPrepass::MakePlan();
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
        if (exposureOrNull != nullptr && configuration != 0)
        {
            using MakePrograms = decltype(&packages::ExposureLow::MakePrograms);
            const MakePrograms makePrograms = exposureOrNull->IsHigh == true ? packages::ExposureHigh::MakePrograms
                                                                             : packages::ExposureLow::MakePrograms;
            programs = makePrograms(ludus::shaders::renderer_composite::Vertex(),
                                    ludus::shaders::renderer_composite::Fragment());
            plan =
                exposureOrNull->IsHigh == true ? packages::ExposureHigh::MakePlan() : packages::ExposureLow::MakePlan();
        }
#endif
        if (WaitForGraph(graph, graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT)) == false)
        {
            return Fail("Cannot initialize installed graph programs");
        }
        renderer::RenderGraphReport report;
        const auto update = [&](uint64 sceneRevision, uint64 contentRevision) noexcept {
            return WaitForGraph(graph,
                                graph.Update({meshes.GetData(), meshes.GetSize()},
                                             {items.GetData(), items.GetSize()},
                                             {&camera, 1},
                                             sceneRevision,
                                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                             report,
                                             &inputs,
                                             contentRevision));
        };
        if (update(1, 1) == false)
        {
            return Fail("Cannot prepare identical masked scene");
        }
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
        if (exposureOrNull != nullptr && configuration != 0)
        {
            if (exposureOrNull->ShouldRepeatTexture == false)
            {
                return CaptureExposure(device, surface, graph, exposureOrNull->Directory, "display.rgba8");
            }
            if (CaptureExposure(device, surface, graph, exposureOrNull->Directory, "before.rgba8") == false)
            {
                return false;
            }
            const StaticArray<uint8, MASK_BYTES>& usedMask =
                exposureOrNull->ShouldChangeTexture == true ? changedMask : mask;
            materials[2].ColorTexture =
                {usedMask.GetData(), usedMask.GetSize(), MASK_BYTES, 2, 1, rhi::RasterFormat::Rgba8Srgb};
            const uint64 contentRevision = exposureOrNull->ShouldChangeTexture == true ? 2 : 1;
            return update(2, contentRevision) == true && graph.GetDrawableSceneRevision() == 2 &&
                   CaptureExposure(device, surface, graph, exposureOrNull->Directory, "display.rgba8") == true &&
                   ludus::content::SaveFile(exposureOrNull->Directory,
                                            "mask.rgba8",
                                            {usedMask.GetData(), usedMask.GetSize()},
                                            nullptr) == ludus::content::Status::Ok;
        }
#endif
        Pixels pixels;
        if (DrawAndRead(device, surface, graph, pixels) == false)
        {
            return Fail("Cannot draw or read installed graph");
        }
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
        if (exposureOrNull != nullptr)
        {
            if (SavePixels(exposureOrNull->Directory, "linear-control.rgba8", pixels) == false)
            {
                return Fail("Cannot write the tone-map bypass control");
            }
            continue;
        }
#endif
        constexpr usize HOLE_PIXEL = (usize{32} * WIDTH + 40) * TEXEL_BYTES;
        constexpr usize SOLID_PIXEL = (usize{32} * WIDTH + 56) * TEXEL_BYTES;
        if (pixels[HOLE_PIXEL + 1] == 0 || pixels[HOLE_PIXEL + 2] != 0 || pixels[SOLID_PIXEL + 2] == 0 ||
            pixels[SOLID_PIXEL + 1] != 0)
        {
            return Fail("Known hole or solid pixel has the wrong winner");
        }
        if (configuration == 0)
        {
            ordinary = pixels;
        }
        else if (pixels != ordinary)
        {
            return Fail("Default and ZPrepass installed images differ");
        }
    }
    return true;
}
} // namespace

int main(int argumentCount, char** arguments)
{
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
    ExposureRequest exposure;
#endif
    const ExposureRequest* exposureOrNull = nullptr;
    if (argumentCount != 1)
    {
#if defined(LUDUS_SDK_EXPOSURE_CAPTURE)
        constexpr int CAPTURE_ARGUMENT_COUNT = 5;
        constexpr int UPDATE_ARGUMENT_COUNT = CAPTURE_ARGUMENT_COUNT + 1;
        if ((argumentCount != CAPTURE_ARGUMENT_COUNT && argumentCount != UPDATE_ARGUMENT_COUNT) ||
            std::string_view(arguments[1]) != "--capture-exposure")
        {
            static_cast<void>(
                Fail("Use --capture-exposure DIRECTORY low|high center|shifted [updated|unchanged|saved-world]"));
            return 1;
        }
        constexpr usize EXPOSURE_ARGUMENT_INDEX = 3;
        constexpr usize CAMERA_ARGUMENT_INDEX = 4;
        const std::string_view exposureText(arguments[EXPOSURE_ARGUMENT_INDEX]);
        const std::string_view cameraText(arguments[CAMERA_ARGUMENT_INDEX]);
        if ((exposureText != "low" && exposureText != "high") || (cameraText != "center" && cameraText != "shifted"))
        {
            return 1;
        }
        exposure.Directory = arguments[2];
        exposure.IsHigh = exposureText == "high";
        exposure.IsShifted = cameraText == "shifted";
        if (argumentCount == UPDATE_ARGUMENT_COUNT)
        {
            constexpr usize RESOURCE_ARGUMENT_INDEX = 5;
            const std::string_view updateText(arguments[RESOURCE_ARGUMENT_INDEX]);
            if (updateText != "updated" && updateText != "unchanged" && updateText != "saved-world")
            {
                return 1;
            }
            exposure.ShouldReadPatchEmission = updateText == "saved-world";
            exposure.ShouldRepeatTexture = exposure.ShouldReadPatchEmission == false;
            exposure.ShouldChangeTexture = updateText == "updated";
        }
        exposureOrNull = &exposure;
#else
        static_cast<void>(arguments);
        return 1;
#endif
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    const bool hasPassed = RunPair(device, surface, exposureOrNull);
    const rhi::DeviceStatus destroyed = rhi::DestroyDevice(device);
    return hasPassed == true && destroyed == rhi::DeviceStatus::Ready ? 0 : 1;
}
