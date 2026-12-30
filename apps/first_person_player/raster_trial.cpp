#include "player_renderer.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>

#include <span>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;
using Status = rhi::RasterStatus;
constexpr usize WARMUP_FRAMES = 10;
constexpr usize MEASURED_FRAMES = 100;
constexpr usize REPORT_BYTES = 1024 * 1024;
constexpr uint64 TIMEOUT = 5 * time::NANOSECONDS_PER_SECOND;

bool WriteSample(rhi::DeviceHandle device, parsing::JsonWriter& inoutWriter) noexcept
{
    rhi::GpuTiming frame;
    rhi::GpuPassTimings passes;
    const uint64 start = time::NowTicks();
    do
    {
        if (rhi::PollLifetime(device) != Status::Ready || rhi::GetGpuTiming(device, frame) != Status::Ready ||
            rhi::GetGpuPassTimings(device, passes) != Status::Ready || time::NowTicks() - start > TIMEOUT)
        {
            return false;
        }
        threading::YieldThread();
    } while (frame.State == rhi::GpuTimingState::Pending || passes.State == rhi::GpuTimingState::Pending);
    if (frame.State != rhi::GpuTimingState::Available || passes.State != rhi::GpuTimingState::Available ||
        passes.DroppedPasses != 0 || passes.Count == 0)
    {
        return false;
    }
    inoutWriter.Raw(R"({"frameNs":)");
    inoutWriter.Number(frame.DurationNanoseconds);
    inoutWriter.Raw(R"(,"passCount":)");
    inoutWriter.Integer(passes.Count);
    inoutWriter.Raw(R"(,"rasterNs":[)");
    bool hasRaster = false;
    for (usize i = 0; i < passes.Count; ++i)
    {
        const rhi::GpuPassTiming& pass = passes.Passes[i];
        if (pass.Kind != rhi::GpuPassKind::Raster)
        {
            continue;
        }
        if (pass.Timing.State != rhi::GpuTimingState::Available)
        {
            return false;
        }
        if (hasRaster == true)
        {
            inoutWriter.Raw(",");
        }
        hasRaster = true;
        inoutWriter.Raw("[");
        inoutWriter.String(pass.Scope.Name.GetData());
        inoutWriter.Raw(",");
        inoutWriter.Number(pass.Timing.DurationNanoseconds);
        inoutWriter.Raw("]");
    }
    inoutWriter.Raw("]}");
    return hasRaster;
}
} // namespace

bool PlayerRenderer::MeasureRaster(rhi::SurfaceHandle surface,
                                   std::string_view directory,
                                   const PlayerScene& scene,
                                   const renderer::ViewDescription& view) noexcept
{
    filesystem::WriteDirectory destination;
    Array<uint8> bytes;
    if (destination.Open(directory).Succeeded() == false || bytes.TryResize(REPORT_BYTES) == false)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    writer.Raw(R"({"width":)");
    writer.Integer(mWidth);
    writer.Raw(R"(,"height":)");
    writer.Integer(mHeight);
    writer.Raw(R"(,"samples":[)");
    for (usize i = 0; i < WARMUP_FRAMES + MEASURED_FRAMES; ++i)
    {
        if (i >= WARMUP_FRAMES &&
            (rhi::ArmGpuPassTimings(mDevice) != Status::Ready || rhi::ArmGpuTiming(mDevice) != Status::Ready))
        {
            return false;
        }
        if (Present(surface) != Status::Ready)
        {
            return false;
        }
        if (i > WARMUP_FRAMES)
        {
            writer.Raw(",");
        }
        if (i >= WARMUP_FRAMES && WriteSample(mDevice, writer) == false)
        {
            return false;
        }
    }
    Array<uint8> pixels;
    if (readTrialFrame(pixels) == false)
    {
        return false;
    }
    // Exercise the same saved World, including paint across patch boundaries. Omit revision
    // promises so the graph has to inspect the replacement even though geometry is unchanged.
    bool hasCheckedReplacement = false;
    for (usize index = 0; index < scene.Materials.GetSize(); ++index)
    {
        if (scene.Materials[index].TerrainControl.Bytes == nullptr)
        {
            continue;
        }
        Array<renderer::SceneShaderMaterial> materials;
        if (materials.TryAddRange(scene.Materials.AsView()) == false)
        {
            return false;
        }
        materials[index].TerrainSurfaceAtlas = {};
        renderer::SceneShaderInputs inputs = scene.Inputs;
        inputs.Materials = materials.AsView();
        renderer::RenderGraphReport candidate;
        const uint64 revision = mGraph.GetDrawableSceneRevision();
        Status status = mGraph.Update(scene.Meshes.AsView(),
                                      scene.Items.AsView(),
                                      {&view, 1},
                                      revision + 1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      candidate,
                                      &inputs);
        const uint64 start = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
        {
            threading::YieldThread();
            status = mGraph.Poll();
        }
        Array<uint8> retained;
        if (status != Status::InvalidDescription || mGraph.GetDrawableSceneRevision() != revision ||
            Present(surface) != Status::Ready || readTrialFrame(retained) == false || (retained == pixels) == false)
        {
            return false;
        }
        hasCheckedReplacement = true;
        break;
    }
    writer.Raw(R"(],"checkedReplacement":)");
    writer.Boolean(hasCheckedReplacement);
    writer.Raw("}");
    std::span<const uint8> report;
    if (writer.Finish(report) != parsing::ParseStatus::Ok)
    {
        return false;
    }
    const filesystem::WriteOptions options
    {
        .MaxBytes = pixels.GetSize() + report.size(),
        .Sync = filesystem::SyncPolicy::PublishOnly,
        .Condition = filesystem::WriteCondition::Missing,
        .Expected = {},
    };
    return destination.Publish("frame.rgba", {pixels.GetData(), pixels.GetSize()}, options).Published == true &&
           destination.Publish("timings.json", report, options).Published == true;
}

bool PlayerRenderer::readTrialFrame(Array<uint8>& outPixels) noexcept
{
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    const usize rowBytes = static_cast<usize>(mWidth) * content::scene_format::TEXEL_BYTES;
    if (outPixels.TryResize(rowBytes * mHeight) == false ||
        mGraph.GetExport(mColorResource, output, aspect) != Status::Ready)
    {
        return false;
    }
    rhi::LifetimeCapabilities capabilities;
    constexpr usize STAGING_ROW_ALIGNMENT = 256;
    const usize pitch = (rowBytes + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
    if (rhi::GetLifetimeCapabilities(mDevice, capabilities) != Status::Ready || capabilities.TransferBytes < pitch)
    {
        return false;
    }
    const usize rowsPerSlice = capabilities.TransferBytes / pitch;
    for (usize y = 0; y < mHeight; y += rowsPerSlice)
    {
        const usize rows = mHeight - y < rowsPerSlice ? mHeight - y : rowsPerSlice;
        rhi::ReadbackTicket ticket;
        const rhi::TextureRegion region
        {
            .Y = static_cast<uint32>(y),
            .Width = mWidth,
            .Height = static_cast<uint32>(rows),
        };
        Status status = rhi::RequestTextureReadback(mDevice, output, region, rowBytes, ticket);
        if (status != Status::Ready && status != Status::Pending)
        {
            return false;
        }
        const uint64 start = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
        {
            static_cast<void>(rhi::PollLifetime(mDevice));
            status = rhi::GetStatus(mDevice, ticket);
            threading::YieldThread();
        }
        const bool isRead =
            status == Status::Ready &&
            rhi::CopyReadback(mDevice, ticket, outPixels.GetData() + y * rowBytes, rows * rowBytes) == Status::Ready;
        if (rhi::Release(mDevice, ticket) != Status::Ready || isRead == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::first_person
