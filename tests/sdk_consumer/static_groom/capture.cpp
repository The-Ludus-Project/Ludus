#include "renderer_flat.h"
#include "renderer_reference_reduce.h"
#include "renderer_reference_strand.h"
#include "study.h"

#include <ludus/content/scene_cook/static_groom.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <cstdio>

namespace
{
using namespace groom_study;
namespace cook = ludus::content::scene_cook;
namespace shaders = ludus::shaders;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
constexpr usize MAX_WORLD_BYTES = 65536;
constexpr usize PIXELS = WIDTH * HEIGHT;
using Pixels = StaticArray<renderer::ReferencePixel, PIXELS>;

bool ReadFile(const char* path, usize maximum, Array<uint8>& outBytes)
{
    std::FILE* fileOrNull = std::fopen(path, "rb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const bool hasSize = std::fseek(fileOrNull, 0, SEEK_END) == 0;
    const long size = std::ftell(fileOrNull);
    const bool isRead = hasSize == true && size > 0 && static_cast<usize>(size) <= maximum &&
                        std::fseek(fileOrNull, 0, SEEK_SET) == 0 &&
                        outBytes.TryResize(static_cast<usize>(size)) == true &&
                        std::fread(outBytes.GetData(), 1, outBytes.GetSize(), fileOrNull) == outBytes.GetSize();
    return std::fclose(fileOrNull) == 0 && isRead == true;
}

bool LoadWorld(cook::StaticGroomSettings& outSettings, Array<geometry::StrandSpan>& outSpans)
{
    Array<uint8> world;
    parsing::JsonDocument document;
    parsing::ParseError error;
    Array<uint8> source;
    if (ReadFile("lock.world.json", MAX_WORLD_BYTES, world) == false ||
        document.Read({reinterpret_cast<const char*>(world.GetData()), world.GetSize()}, error) !=
            parsing::ParseStatus::Ok ||
        cook::ReadStaticGroomSettings(document.Root().Get("staticGroom"), outSettings) == false ||
        outSettings.Source.View() != "black_hair.pbrt" ||
        ReadFile(outSettings.Source.Data, cook::MAX_GROOM_SOURCE_BYTES, source) == false ||
        cook::CookStaticGroom({source.GetData(), source.GetSize()}, outSpans) != cook::GroomStatus::Ready)
    {
        return false;
    }
    return outSpans.GetSize() == cook::MAX_GROOM_SPANS;
}

bool BuildCamera(const cook::StaticGroomSettings& settings, renderer::ReferenceCaptureDescription& outDescription)
{
    renderer::ViewMapping mapping;
    renderer::ProjectionDescription projection;
    projection.Kind = renderer::ProjectionKind::Orthographic;
    projection.OrthographicHeight = settings.VerticalSpan;
    projection.Near = settings.NearPlane;
    projection.Far = settings.FarPlane;
    math::TransformTRS inverse;
    inverse.Translation = -settings.EyeWorld;
    projection.WorldToView = math::ToMatrix4(math::ToAffine3(inverse));
    renderer::ViewDescription view;
    if (renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                     {0, 0, WIDTH, HEIGHT},
                                     WIDTH,
                                     HEIGHT,
                                     mapping) != Status::Ready ||
        renderer::BuildViewDescription(projection, mapping, view) != Status::Ready)
    {
        return false;
    }
    outDescription.WorldToClip = view.WorldToClip;
    outDescription.CameraPosition = settings.EyeWorld;
    outDescription.OrthographicCamera = true;
    outDescription.ReverseZ = true;
    outDescription.Width = WIDTH;
    outDescription.Height = HEIGHT;
    return true;
}

bool Trace(renderer::Renderer& inoutRenderer,
           renderer::Snapshot snapshot,
           rhi::SurfaceHandle surface,
           const renderer::ReferenceCaptureDescription& description,
           Pixels& outPixels)
{
    renderer::ReferenceCapture capture;
    const Status begun = inoutRenderer.BeginReferenceCapture(snapshot, description, capture);
    if (begun != Status::Ready && begun != Status::Pending)
    {
        std::fprintf(stderr, "Begin failed with status %u\n", static_cast<uint32>(begun));
        return false;
    }
    time::Deadline deadline;
    constexpr int64 CAPTURE_TIMEOUT_SECONDS = 600;
    if (deadline.Arm(time::Now(), time::Seconds(CAPTURE_TIMEOUT_SECONDS)) != time::TimeStatus::Ok)
    {
        return false;
    }
    Status status = Status::Pending;
    while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
    {
        status = inoutRenderer.AdvanceReferenceCapture(capture, surface);
        threading::YieldThread();
    }
    renderer::ReferenceCaptureInfo info;
    if (inoutRenderer.GetReferenceCaptureInfo(capture, info) != Status::Ready || status != Status::Ready ||
        inoutRenderer.CopyReferencePixels(capture, outPixels.GetData(), PIXELS) != Status::Ready)
    {
        std::fprintf(stderr,
                     "Trace status %u failure %u pixel %u depth %u sample %u\n",
                     static_cast<uint32>(status),
                     static_cast<uint32>(info.Failure),
                     info.FailurePixel,
                     info.FailureDepth,
                     info.FailureSample);
        return false;
    }
    renderer::ReferenceStrandCaptureDescription oversized = *description.StrandsOrNull;
    oversized.GeometryByteBudget = 1;
    renderer::ReferenceCaptureDescription replacement = description;
    replacement.StrandsOrNull = &oversized;
    Pixels retained;
    if (inoutRenderer.UpdateReferenceCapture(capture, snapshot, replacement) != Status::CapacityExceeded ||
        inoutRenderer.CopyReferencePixels(capture, retained.GetData(), PIXELS) != Status::Ready)
    {
        return false;
    }
    for (usize i = 0; i < PIXELS; ++i)
    {
        if (retained[i].Radiance != outPixels[i].Radiance || retained[i].Samples != SAMPLES ||
            retained[i].Indirect != outPixels[i].Indirect)
        {
            return false;
        }
    }
    return inoutRenderer.Release(capture) == Status::Ready;
}

bool Run(rhi::DeviceHandle device,
         rhi::SurfaceHandle surface,
         renderer::ReferenceTraversal traversal,
         renderer::ReferenceCaptureDescription description)
{
    renderer::Renderer engine;
    const bool isCompute = traversal == renderer::ReferenceTraversal::GpuCompute;
    const usize budget = renderer::ReferenceStrandCaptureDescription{}.GeometryByteBudget;
    const renderer::ReferenceRenderingOptions options
    {
        .Traversal = traversal,
        .CpuByteBudget = budget,
        .TilePixels = PIXELS,
        .GpuByteBudget = budget,
        .HasStrandTrace = isCompute,
    };
    if (engine.Initialize(device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) !=
        Status::Ready)
    {
        return false;
    }
    const Status enabled = isCompute == true
                               ? engine.EnableReferenceRendering(shaders::renderer_reference_strand::Compute(),
                                                                 shaders::renderer_reference_reduce::Compute(),
                                                                 options)
                               : engine.EnableReferenceRendering({}, options);
    renderer::Snapshot snapshot;
    if (enabled != Status::Ready || engine.CreateSnapshot(nullptr, 0, snapshot) != Status::Ready)
    {
        return false;
    }
    for (const uint64 seed : SEEDS)
    {
        description.Seed = seed;
        Pixels pixels;
        if (Trace(engine, snapshot, surface, description, pixels) == false ||
            WritePixels("sdk", traversal, seed, {pixels.GetData(), PIXELS}) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

int main()
{
    cook::StaticGroomSettings settings;
    Array<geometry::StrandSpan> spans;
    renderer::ReferenceCaptureDescription description;
    if (LoadWorld(settings, spans) == false || BuildCamera(settings, description) == false)
    {
        std::fputs("Check lock.world.json and the complete black_hair.pbrt include in this directory.\n", stderr);
        return 1;
    }
    renderer::ReferenceStrandCaptureDescription strands;
    strands.Spans = {spans.GetData(), spans.GetSize()};
    strands.Absorption = settings.Absorption;
    strands.GeometryByteBudget -= spans.GetCapacity() * sizeof(geometry::StrandSpan);
    strands.ShouldGroupByStrand = true;
    strands.BacklightDirectionWorld = {0, 0, -1};
    description.StrandsOrNull = &strands;
    description.Environment = settings.Backlight;
    description.MaxDepth = DEPTH;
    description.RouletteDepth = DEPTH;
    description.TargetSamples = SAMPLES;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription request;
    request.Required.PortableRaster = true;
    request.Required.Compute = true;
    const bool isComplete = rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, request, device, surface) ==
                                rhi::DeviceStatus::Ready &&
                            Run(device, surface, renderer::ReferenceTraversal::GpuCompute, description) == true &&
                            Run(device, surface, renderer::ReferenceTraversal::CpuOracle, description) == true;
    rhi::Shutdown();
    if (isComplete == false)
    {
        std::fputs("Groom study failed. Check compute storage support, geometry budget and output permissions.\n",
                   stderr);
        return 1;
    }
    return 0;
}
