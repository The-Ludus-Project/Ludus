// Installed-SDK consumer for a World exported through ExportCookedWorldScene.
#include "clear_glass_pane.h"
#include "renderer_composite.h"

#include <ludus/content/content.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/runtime/resources/scene.h>

#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace content = ludus::content;
namespace format = ludus::content::scene_format;
namespace renderer = ludus::graphics::renderer;
namespace pane = ludus::examples::clear_glass;
namespace graphFormat = ludus::content::render_graph_format;
namespace resources = ludus::resources;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
LUDUS_DEFINE_LOG_CATEGORY(LOG_CLEAR_GLASS, "clear-glass-scene");

constexpr uint32 WIDTH = 640;
constexpr uint32 HEIGHT = 360;
constexpr usize ROW_BYTES = usize{WIDTH} * format::TEXEL_BYTES;
constexpr usize IMAGE_BYTES = ROW_BYTES * HEIGHT;
constexpr usize MAXIMUM_PACKAGE_BYTES = usize{64} * 1024 * 1024;
constexpr int64 WAIT_SECONDS = 60;
constexpr usize WARM_FRAMES = 3;
constexpr usize MEASURED_FRAMES = 11;
constexpr float32 TRIAL_THICKNESS_METRES = 0.01F;

template <typename Poll>
Status WaitFor(Status status, const Poll& poll) noexcept
{
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(WAIT_SECONDS)) != time::TimeStatus::Ok)
    {
        return Status::Failed;
    }
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
        status = poll();
    }
    return status;
}

rhi::TextureCpuContent GetTexture(const resources::SceneDefinition& scene, uint32 index) noexcept
{
    if (index >= scene.Textures.GetSize())
    {
        return {};
    }
    const resources::SceneTexture& texture = scene.Textures[index];
    return {texture.Pixels.GetData(),
            texture.Pixels.GetSize(),
            usize{texture.Width} * format::TEXEL_BYTES,
            texture.Width,
            texture.Height,
            texture.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb};
}

struct WorldBinding final
{
    Array<renderer::RenderGraphMesh> Meshes;
    Array<renderer::RenderGraphItem> Items;
    Array<renderer::SceneShaderMaterial> Materials;
    Array<renderer::DirectLight> Lights;
    renderer::SceneShaderInputs Inputs;
};

bool BuildWorldBinding(const resources::SceneDefinition& scene, WorldBinding& outBinding) noexcept
{
    if (outBinding.Meshes.TryResize(scene.Meshes.GetSize()) == false ||
        outBinding.Items.TryResize(scene.Objects.GetSize()) == false ||
        outBinding.Materials.TryResize(scene.Materials.GetSize()) == false)
    {
        return false;
    }
    for (usize index = 0; index < scene.Meshes.GetSize(); ++index)
    {
        const resources::SceneMesh& source = scene.Meshes[index];
        renderer::MeshDescription& mesh = outBinding.Meshes[index].Geometry;
        mesh.Positions = source.Positions.GetData();
        mesh.VertexCount = source.Positions.GetSize();
        mesh.Indices = source.Indices.GetData();
        mesh.IndexCount = source.Indices.GetSize();
        mesh.Normals = source.Normals.GetData();
        mesh.Texcoords = source.Texcoords.GetData();
        mesh.Tangents = source.Tangents.AsView();
    }
    usize glassObjects = 0;
    for (usize index = 0; index < scene.Objects.GetSize(); ++index)
    {
        const resources::SceneObject& source = scene.Objects[index];
        renderer::RenderGraphItem& item = outBinding.Items[index];
        item.SourceId = source.SourceId;
        item.MeshIndex = source.Mesh;
        item.MeshToWorld = source.Transform;
        item.MaterialOverrides = {&source.Material, 1};
        const resources::SceneMaterial& material = scene.Materials[source.Material];
        item.Coverage = material.IsAlphaMasked == true ? renderer::RenderGraphMaterial::Masked
                                                       : renderer::RenderGraphMaterial::Opaque;
        if (material.IsAlphaMasked == false && format::IsDielectricModel(material.Scattering.Model) == true)
        {
            ++glassObjects;
        }
    }
    if (glassObjects == 0)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                        "Export a World containing a typed smooth dielectric. For Modern Hall, "
                        "import scene-v4.pbrt with material preservation.");
        return false;
    }
    for (usize index = 0; index < scene.Materials.GetSize(); ++index)
    {
        const resources::SceneMaterial& source = scene.Materials[index];
        renderer::SceneShaderMaterial& material = outBinding.Materials[index];
        material.BaseColor = source.Reflectance;
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        material.Emission = source.Emission;
        material.IsEmissionTwoSided = source.IsEmissionTwoSided;
        material.Scattering = source.Scattering;
        material.Program = source.Program;
        material.IsAlphaMasked = source.IsAlphaMasked;
        material.AlphaCutoff = source.AlphaCutoff;
        material.ColorTexture = GetTexture(scene, source.Texture);
        material.SurfaceTexture = GetTexture(scene, source.SurfaceTexture);
        material.EmissionTexture = GetTexture(scene, source.EmissionTexture);
        material.NormalScale = source.NormalScale;
        material.Sampler.Filter = rhi::RasterFilter::Linear;
        material.Sampler.U = source.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        material.Sampler.V = material.Sampler.U;
    }
    for (const resources::SceneLight& source : scene.Lights)
    {
        if (source.IsEnabled == false)
        {
            continue;
        }
        renderer::DirectLight light;
        light.SourceId = source.SourceId;
        light.Kind = source.Kind == resources::SceneLightKind::Directional ? renderer::LightKind::Directional
                     : source.Kind == resources::SceneLightKind::Spot      ? renderer::LightKind::Spot
                                                                           : renderer::LightKind::Point;
        const math::Vector3 intensity = source.IntensityRgb;
        light.Intensity = math::Max(intensity.X, math::Max(intensity.Y, intensity.Z));
        light.Color = light.Intensity > 0 ? intensity / light.Intensity : math::Vector3{1, 1, 1};
        light.Position = source.PositionWorld;
        light.Direction = source.DirectionWorld;
        light.Range = source.Range;
        light.InnerCos = source.InnerCos;
        light.OuterCos = source.OuterCos;
        light.AngularRadiusRadians = source.AngularRadiusRadians;
        if (outBinding.Lights.TryAdd(light) == false)
        {
            return false;
        }
    }
    outBinding.Inputs.Materials = outBinding.Materials.AsView();
    outBinding.Inputs.Lights = outBinding.Lights.AsView();
    outBinding.Inputs.Environment = scene.Environment.Rgb;
    outBinding.Inputs.EnvironmentWidth = scene.Environment.Width;
    outBinding.Inputs.EnvironmentHeight = scene.Environment.Height;
    outBinding.Inputs.EnvironmentPixels = scene.Environment.Pixels.AsView();
    LUDUS_LOG_INFO(LOG_CLEAR_GLASS, "{} typed glass object(s)", glassObjects);
    return true;
}

struct FrameMeasurements final
{
    float64 MedianNanoseconds = 0;
    usize TimedFrames = 0;
    uint64 AttachmentBytes = 0;
    bool HasPassTimestamps = false;
};

void WriteMeasurements(parsing::JsonWriter& inoutWriter, const FrameMeasurements& measurements) noexcept
{
    inoutWriter.Raw(R"({"timedFrames":)");
    inoutWriter.Integer(measurements.TimedFrames);
    inoutWriter.Raw(R"(,"medianGpuNanoseconds":)");
    if (measurements.TimedFrames == MEASURED_FRAMES)
    {
        inoutWriter.Number(measurements.MedianNanoseconds);
    }
    else
    {
        inoutWriter.Raw("null");
    }
    inoutWriter.Raw(R"(,"attachmentBytes":)");
    inoutWriter.Integer(measurements.AttachmentBytes);
    inoutWriter.Raw(R"(,"hasPassTimestamps":)");
    inoutWriter.Boolean(measurements.HasPassTimestamps);
    inoutWriter.Raw("}");
}

bool SaveMeasurements(rhi::DeviceHandle device,
                      const FrameMeasurements& baseline,
                      const FrameMeasurements& trial) noexcept
{
    // Allow for a fully escaped adapter name and the two fixed-size records.
    constexpr usize REPORT_BYTES = 2048;
    StaticArray<uint8, REPORT_BYTES> storage{};
    parsing::JsonWriter writer(MakeSpan(storage));
    rhi::MeasurementAdapter adapter;
    writer.Raw(R"({"adapter":)");
    if (rhi::GetMeasurementAdapter(device, adapter) == Status::Ready)
    {
        writer.String(adapter.Name);
    }
    else
    {
        writer.Raw("null");
    }
    writer.Raw(R"(,"warmFrames":)");
    writer.Integer(WARM_FRAMES);
    writer.Raw(R"(,"baseline":)");
    WriteMeasurements(writer, baseline);
    writer.Raw(R"(,"trial":)");
    WriteMeasurements(writer, trial);
    writer.Raw("}");
    std::span<const uint8> bytes;
    return writer.Finish(bytes) == parsing::ParseStatus::Ok &&
           content::SaveFile(".", "measurements.json", bytes, nullptr) == content::Status::Ok;
}

bool RenderFrames(rhi::DeviceHandle device,
                  rhi::SurfaceHandle surface,
                  renderer::RenderGraph& inoutGraph,
                  FrameMeasurements& outMeasurements) noexcept
{
    // Check pass timestamp admission on the first warm frame, outside the frame timing sample.
    const bool hasPassTimestamps = rhi::ArmGpuPassTimings(device) == Status::Ready;
    StaticArray<float64, MEASURED_FRAMES> times{};
    usize timedCount = 0;
    for (usize frame = 0; frame < WARM_FRAMES + MEASURED_FRAMES; ++frame)
    {
        const bool isTimed = frame >= WARM_FRAMES && rhi::ArmGpuTiming(device) == Status::Ready;
        rhi::SubmissionToken completion;
        if (inoutGraph.Render(surface, WIDTH, HEIGHT, completion) != Status::Ready ||
            WaitFor(rhi::GetStatus(device, completion), [&] { return rhi::GetStatus(device, completion); }) !=
                Status::Ready)
        {
            return false;
        }
        rhi::GpuTiming sample;
        if (isTimed == true && rhi::GetGpuTiming(device, sample) == Status::Ready &&
            sample.State == rhi::GpuTimingState::Available)
        {
            usize position = timedCount++;
            while (position > 0 && times[position - 1] > sample.DurationNanoseconds)
            {
                times[position] = times[position - 1];
                --position;
            }
            times[position] = sample.DurationNanoseconds;
        }
    }
    outMeasurements =
    {
        .MedianNanoseconds = timedCount == MEASURED_FRAMES ? times[timedCount / 2] : 0,
        .TimedFrames = timedCount,
        .AttachmentBytes = inoutGraph.GetAllocationReport().ClearGlassAttachmentBytes,
        .HasPassTimestamps = hasPassTimestamps,
    };
    return true;
}

bool SaveCapture(rhi::DeviceHandle device,
                 renderer::RenderGraph& inoutGraph,
                 uint32 resource,
                 std::string_view output) noexcept
{
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    if (inoutGraph.GetExport(resource, texture, aspect) != Status::Ready || aspect != rhi::TextureAspect::Color)
    {
        return false;
    }
    Array<uint8> bytes;
    if (bytes.TryResize(IMAGE_BYTES) == false)
    {
        return false;
    }
    constexpr uint32 ROWS_PER_TRANSFER = static_cast<uint32>(rhi::StorageLimits{}.TransferBytes / ROW_BYTES);
    static_assert(ROWS_PER_TRANSFER > 0);
    for (uint32 row = 0; row < HEIGHT;)
    {
        const uint32 rows = math::Min(ROWS_PER_TRANSFER, HEIGHT - row);
        rhi::ReadbackTicket readback;
        const Status requested = rhi::RequestTextureReadback(device,
                                                             texture,
                                                             { .Y = row, .Width = WIDTH, .Height = rows },
                                                             ROW_BYTES,
                                                             readback);
        if (requested != Status::Ready && requested != Status::Pending)
        {
            return false;
        }
        const Status ready = WaitFor(requested, [&] {
            static_cast<void>(rhi::PollLifetime(device));
            return rhi::GetStatus(device, readback);
        });
        const bool hasRead =
            ready == Status::Ready &&
            rhi::CopyReadback(device, readback, bytes.GetData() + row * ROW_BYTES, rows * ROW_BYTES) == Status::Ready;
        static_cast<void>(rhi::Release(device, readback));
        if (hasRead == false)
        {
            return false;
        }
        row += rows;
    }
    return content::SaveFile(".", output, {bytes.GetData(), bytes.GetSize()}, nullptr) == content::Status::Ok;
}

bool Capture(rhi::DeviceHandle device,
             rhi::SurfaceHandle surface,
             const renderer::RenderGraphPackage& package,
             const renderer::RenderGraphSceneDescription& scene,
             renderer::ViewDescription camera,
             float32 trialThicknessMetres) noexcept
{
    renderer::RenderGraph graph;
    const renderer::RenderGraphPlan plan = package.GetPlan();
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    if (WaitFor(graph.Initialize(device, plan, programs, nullptr, WIDTH, HEIGHT), [&] { return graph.Poll(); }) !=
        Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS, "Could not prepare the Default raster graph. Check portable raster support.");
        return false;
    }
    uint32 color = graphFormat::ABSENT;
    for (uint32 resource = 0; resource < plan.Resources.GetSize(); ++resource)
    {
        if (plan.Resources[resource].IsExported == 1 && plan.Resources[resource].Kind == graphFormat::Aspect::Color)
        {
            color = resource;
            break;
        }
    }
    if (color == graphFormat::ABSENT)
    {
        return false;
    }
    uint64 revision = 0;
    FrameMeasurements baseline;
    FrameMeasurements trial;
    for (float32 thicknessMetres : {0.0F, trialThicknessMetres})
    {
        camera.RasterClearGlassThicknessMetres = thicknessMetres;
        renderer::RenderGraphReport report;
        const Status updated = graph.Update(scene.Meshes,
                                            scene.Items,
                                            {&camera, 1},
                                            ++revision,
                                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                            report,
                                            &scene.Inputs,
                                            1);
        const Status prepared = WaitFor(updated, [&] { return graph.Poll(); });
        if (prepared != Status::Ready)
        {
            if (graph.GetLastRejection() == renderer::RenderGraphSceneRejection::ClearGlassProfile)
            {
                LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                                "Clear glass requires the Default graph on HDR-capable Metal or Vulkan. "
                                "Use an SDK built with LUDUS_SLANG_COMPILER set, then rebuild and reinstall "
                                "the example. Setting it only for the example cannot enable the glass pass.");
                return false;
            }
            LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                            "World preparation failed ({}, rejection {}). Use the Default "
                            "clustered deferred graph on Metal or Vulkan.",
                            static_cast<uint32>(prepared),
                            static_cast<uint32>(graph.GetLastRejection()));
            return false;
        }
        FrameMeasurements& measurements = thicknessMetres == 0 ? baseline : trial;
        if (RenderFrames(device, surface, graph, measurements) == false)
        {
            LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                            "Rendering failed at {} m. Check device availability and retry.",
                            thicknessMetres);
            return false;
        }
        const std::string_view output = thicknessMetres == 0 ? "baseline.rgba" : "glass.rgba";
        if (SaveCapture(device, graph, color, output) == false)
        {
            LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                            "Could not capture {}. Use a writable package directory without previous captures.",
                            output);
            return false;
        }
        LUDUS_LOG_INFO(LOG_CLEAR_GLASS,
                       "{} m, median GPU nanoseconds {} (0 if unavailable), pre-glass bytes {}",
                       thicknessMetres,
                       measurements.MedianNanoseconds,
                       measurements.AttachmentBytes);
        if (thicknessMetres > 0 && measurements.AttachmentBytes == 0)
        {
            LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                            "The saved camera cannot see the glass. Save a view of the balustrade "
                            "and export the World again.");
            return false;
        }
    }
    if (SaveMeasurements(device, baseline, trial) == false)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS,
                        "Could not save measurements.json. Run in a fresh writable package directory.");
        return false;
    }
    return true;
}
bool CaptureWorld(rhi::DeviceHandle device,
                  rhi::SurfaceHandle surface,
                  const renderer::RenderGraphPackage& package) noexcept
{
    content::Bytes bytes;
    resources::SceneDefinition scene;
    if (content::ReadFile(".", "scene.luscn", format::ASSEMBLED_IMPORT_LIMITS.BundleBytes, bytes) !=
            content::Status::Ok ||
        resources::SceneDefinition::Decode(bytes.Data().data(), bytes.Data().size(), scene) != resources::Status::Ok)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS, "Stage a valid World export as scene.luscn alongside the app.");
        return false;
    }
    WorldBinding world;
    if (BuildWorldBinding(scene, world) == false)
    {
        return false;
    }
    renderer::ViewDescription camera;
    camera.CameraPosition = scene.Eye;
    camera.Depth = renderer::DepthConvention::ReverseZ;
    constexpr float32 NEAR_METRES = 0.01F;
    constexpr float32 FAR_METRES = 100;
    math::Matrix4 viewToClip;
    math::Matrix4 worldToView;
    if (math::TryLookAt(scene.Eye, scene.Target, scene.Up, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov,
                                     static_cast<float32>(WIDTH) / HEIGHT,
                                     NEAR_METRES,
                                     FAR_METRES,
                                     viewToClip) != math::MathStatus::Success)
    {
        return false;
    }
    camera.WorldToClip = viewToClip * worldToView;

    const renderer::RenderGraphSceneDescription extraction
    {
        .Meshes = world.Meshes.AsView(),
        .Items = world.Items.AsView(),
        .Inputs = world.Inputs,
        .HasMaterialInterface = true,
    };
    return Capture(device, surface, package, extraction, camera, TRIAL_THICKNESS_METRES);
}

bool CaptureOverlappingPanes(rhi::DeviceHandle device,
                             rhi::SurfaceHandle surface,
                             const renderer::RenderGraphPackage& package) noexcept
{
    const pane::PaneScene scene(pane::THICK_SLAB_METRES);
    renderer::ViewDescription camera;
    if (pane::MakePaneCamera({ .IncidentCosine = pane::OBLIQUE_COSINE, .ThicknessMetres = pane::THICK_SLAB_METRES },
                             camera) == false)
    {
        return false;
    }
    const renderer::RenderGraphSceneDescription extraction
    {
        .Meshes = {scene.Meshes.GetData(), scene.Meshes.GetSize()},
        .Items = {scene.Items.GetData(), scene.Items.GetSize()},
        .Inputs = scene.Inputs,
        .HasMaterialInterface = true,
    };
    return Capture(device, surface, package, extraction, camera, pane::THICK_SLAB_METRES);
}

int Run(int argc, char** argv)
{
    const bool shouldCapturePanes = argc == 2 && std::string_view(argv[1]) == "--overlap-pane";
    if (argc != 1 && shouldCapturePanes == false)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS, "Usage: clear_glass_scene [--overlap-pane]");
        return 1;
    }
    content::Bytes packageBytes;
    renderer::RenderGraphPackage package;
    if (content::ReadFile(".", "default.lurgrt", MAXIMUM_PACKAGE_BYTES, packageBytes) != content::Status::Ok ||
        package.Decode({packageBytes.Data().data(), packageBytes.Data().size()}) !=
            renderer::RenderGraphPackageStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS, "Install the example to stage its Default graph beside the app.");
        return 1;
    }
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = true;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_CLEAR_GLASS, "Create a native Vulkan or Metal device with portable raster support.");
        return 1;
    }
    rhi::MeasurementAdapter adapter;
    if (rhi::GetMeasurementAdapter(device, adapter) == Status::Ready)
    {
        LUDUS_LOG_INFO(LOG_CLEAR_GLASS, "Adapter {} at {}x{}", std::string_view(adapter.Name), WIDTH, HEIGHT);
    }
    const bool isCaptured = shouldCapturePanes == true ? CaptureOverlappingPanes(device, surface, package)
                                                       : CaptureWorld(device, surface, package);
    static_cast<void>(rhi::DestroyDevice(device));
    rhi::Shutdown();
    return isCaptured == true ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace ludus::foundation::logging;
    LogConfig config;
    config.EnableFile = false;
    config.EnableDebugger = false;
    LogSystem::Initialize(config);
    const int result = Run(argc, argv);
    LogSystem::Shutdown();
    return result;
}
