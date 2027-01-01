#include "device_renderer.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/graph.h>

#include "player_raster.h"
#include "renderer_composite.h"
#include "renderer_flat.h"

#include <cstring>

namespace ludus::device_player
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace engine_raster = render_graph_packages::player_raster;
using Status = rhi::RasterStatus;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_DEVICE_RENDERER, "DeviceRenderer");

constexpr usize PIXEL_BYTES = 4;
constexpr usize CLIP_DIMENSIONS = 4;
constexpr uint64 DRAIN_TIMEOUT_NANOSECONDS = 2 * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Microseconds(250);

/// Wait a bounded time for work the caller must finish now.
template <typename Poll>
[[nodiscard]] Status AwaitStatus(Status status, const Poll& poll) noexcept
{
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < DRAIN_TIMEOUT_NANOSECONDS)
    {
        threading::SleepFor(POLL_INTERVAL);
        status = poll();
    }
    return status;
}

[[nodiscard]] bool IsSameView(const rr::ViewDescription& left, const rr::ViewDescription& right) noexcept
{
    for (usize row = 0; row < CLIP_DIMENSIONS; ++row)
    {
        for (usize column = 0; column < CLIP_DIMENSIONS; ++column)
        {
            if (left.WorldToClip.At(row, column) != right.WorldToClip.At(row, column))
            {
                return false;
            }
        }
    }
    return left.LodWidth == right.LodWidth && left.LodHeight == right.LodHeight;
}

/// Name the repair for a World that the package's graph refuses.
[[nodiscard]] std::string_view DescribeRejection(const rr::RenderGraph& graph, Status status) noexcept
{
    switch (graph.GetLastRejection())
    {
        case rr::RenderGraphSceneRejection::Coverage:
            return "The demo's graph does not draw every object of its World. Connect a pass for the missing materials "
                   "in "
                   "the Editor, then prepare and deploy the demo again.";
        case rr::RenderGraphSceneRejection::ClearGlassProfile:
            return "The demo's World uses clear glass or water, which its graph cannot draw on this device. Change "
                   "those "
                   "materials or the graph, then prepare and deploy the demo again.";
        case rr::RenderGraphSceneRejection::UniformSets:
            return "The demo's objects use too many different graph values. Reduce them in the Editor, then prepare "
                   "and "
                   "deploy the demo again.";
        case rr::RenderGraphSceneRejection::TerrainLayers:
            return "The demo's graph was built before layered terrain. Rebuild the graph in the Editor or turn off "
                   "Layered materials on the Terrain, then prepare and deploy the demo again.";
        case rr::RenderGraphSceneRejection::Foliage:
            return "The demo's World has painted foliage that its graph cannot draw. Use Engine Raster, or remove the "
                   "layers under Paint Foliage in the Editor, then prepare and deploy the demo again.";
        case rr::RenderGraphSceneRejection::AnalyticSurfaceProvider:
            return "The demo's World has analytic spheres or planes that its graph's ray queries cannot intersect. Add "
                   "the Analytic query provider to the graph and build it again, or disable them in the Editor, then "
                   "prepare and deploy the demo again.";
        case rr::RenderGraphSceneRejection::FieldProvider:
            return "The demo's World has distance fields that its graph's ray queries cannot march. Add the Field "
                   "query provider to the graph or disable them in the Editor, then prepare and deploy the demo again.";
        default:
            break;
    }
    if (status == Status::CapacityExceeded || status == Status::OutOfMemory)
    {
        return "The demo's World does not fit this device's graphics memory. Use a smaller World or smaller textures, "
               "then prepare and deploy the demo again.";
    }
    return "This device could not draw the demo's World with its graph. Prepare the demo again in the Editor and "
           "deploy it.";
}
} // namespace

bool IsDeviceGraphInterface(const rr::RenderGraphPackage& graph) noexcept
{
    const BorrowedView<const uint8> identity = graph.GetInterfaceIdentity();
    return identity.GetSize() == engine_raster::INTERFACE_IDENTITY.GetSize() &&
           std::memcmp(identity.GetDataOrNull(), engine_raster::INTERFACE_IDENTITY.GetData(), identity.GetSize()) == 0;
}

DeviceRenderer::Step DeviceRenderer::fail(std::string_view problem) noexcept
{
    mPhase = Phase::Failed;
    mProblem = problem;
    return Step::Failed;
}

bool DeviceRenderer::Open(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const DevicePackage& package) noexcept
{
    LUDUS_ASSERT(mPhase == Phase::Empty);
    mPackageOrNull = &package;
    mDevice = device;
    mSurface = surface;
    if (IsDeviceGraphInterface(package.GetGraph()) == false)
    {
        static_cast<void>(
            fail("The demo's graph declares its own per-object values or World inputs, which this player does not "
                 "supply. Use a graph with the default World interface, then prepare and deploy the demo again."));
        return false;
    }
    bool hasColorExport = false;
    const rr::RenderGraphPlan plan = package.GetGraph().GetPlan();
    for (usize i = 0; i < plan.Resources.GetSize() && hasColorExport == false; ++i)
    {
        if (plan.Resources[i].IsExported != 0 && plan.Resources[i].Kind == content::render_graph_format::Aspect::Color)
        {
            mColorResource = static_cast<uint32>(i);
            mIsSrgbExport = plan.Resources[i].Encoding == content::render_graph_format::ColorEncoding::Rgba8Unorm;
            hasColorExport = true;
        }
    }
    if (hasColorExport == false)
    {
        static_cast<void>(fail("The demo's graph has no color output. Connect its output in the Editor, then prepare "
                               "and deploy the demo again."));
        return false;
    }
    if (mScene.Build(package.GetScene()) == false)
    {
        static_cast<void>(
            fail("This device ran out of memory while preparing the demo's World. Close other apps and open "
                 "the demo again."));
        return false;
    }
    mScene.PublishTables();
    mPhase = Phase::Compositor;
    return true;
}

Status DeviceRenderer::initializeGraph() noexcept
{
    const rr::RenderGraphPackage& graph = mPackageOrNull->GetGraph();
    // Device libraries load without a compiler, but pipelines still build; keep that off the host's UI thread.
    return mGraph.Initialize(
        mDevice,
        graph.GetPlan(),
        graph.GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment(), true),
        nullptr,
        mFit.Width,
        mFit.Height);
}

Status DeviceRenderer::updateScene(const DeviceCamera& camera) noexcept
{
    if (camera.BuildView(mFit.Width, mFit.Height, mView) == false)
    {
        return Status::InvalidDescription;
    }
    // This player has no World Data producer. Its graph reads empty sets instead of failing the first frame.
    const Status bound = mGraph.BindEmptyExternalInputs();
    if (bound != Status::Ready)
    {
        return bound;
    }
    // Only the camera moves, so every other domain keeps its first revision and its GPU buffers.
    const rr::RenderGraphSceneRevisions revisions
    {
        .Geometry = 1,
        .Instances = 1,
        .Materials = 1,
        .Lights = 1,
        .Environment = 1,
    };
    rr::RenderGraphReport report;
    return mGraph.Update(mScene.Meshes.AsView(),
                         mScene.Items.AsView(),
                         {&mView, 1},
                         ++mViewRevision,
                         rr::RenderGraphCoveragePolicy::RejectIncomplete,
                         report,
                         &mScene.Inputs,
                         0,
                         revisions);
}

Status DeviceRenderer::preparePresentation() noexcept
{
    if (mHasPresentation == true)
    {
        if (mCompositor.Release(mPresentation) != Status::Ready)
        {
            return Status::Failed;
        }
        mHasPresentation = false;
    }
    rr::ViewMapping mapping;
    rhi::TextureHandle output;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    if (rr::ResolveViewMapping(
            {static_cast<float32>(mFit.Width), static_cast<float32>(mFit.Height), rr::ScreenFit::Fit},
            {0, 0, mDrawableWidth, mDrawableHeight},
            mDrawableWidth,
            mDrawableHeight,
            mapping) != Status::Ready ||
        mGraph.GetExportAllocation(mColorResource, output, aspect) != Status::Ready)
    {
        return Status::Failed;
    }
    const Status prepared = mCompositor.PrepareSdrPresentation(output,
                                                               mapping,
                                                               mIsSrgbExport == true ? rr::PresentationTransfer::Srgb
                                                                                     : rr::PresentationTransfer::Linear,
                                                               rhi::RasterTarget::Surface,
                                                               mPresentation);
    mHasPresentation = prepared == Status::Ready || prepared == Status::Pending;
    return prepared;
}

Status DeviceRenderer::prepare(const DeviceCamera& camera) noexcept
{
    const bool isPolling = mHasPendingStatus;
    switch (mPhase)
    {
        case Phase::Compositor:
            return isPolling == true ? mCompositor.Poll()
                                     : mCompositor.Initialize(mDevice,
                                                              shaders::renderer_flat::Vertex(),
                                                              shaders::renderer_flat::Fragment());
        case Phase::CompositorViews:
            return isPolling == true ? mCompositor.PollViews()
                                     : mCompositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                                                   shaders::renderer_composite::Fragment());
        case Phase::Graph:
            return isPolling == true ? mGraph.Poll() : initializeGraph();
        case Phase::Scene:
            return isPolling == true ? mGraph.Poll() : updateScene(camera);
        case Phase::Presentation:
            return isPolling == true ? mCompositor.GetStatus(mPresentation) : preparePresentation();
        case Phase::Empty:
        case Phase::Ready:
        case Phase::Failed:
            break;
    }
    return Status::Failed;
}

bool DeviceRenderer::observeCompletion() noexcept
{
    if (mHasOutstandingFrame == false)
    {
        return true;
    }
    const Status status = rhi::GetStatus(mDevice, mCompletion);
    if (status == Status::Pending)
    {
        return false;
    }
    mHasOutstandingFrame = false;
    if (status != Status::Ready)
    {
        static_cast<void>(fail("The device's graphics stopped while drawing the demo. Open the demo again."));
        return true;
    }
    ++mCompletedFrames;
    return true;
}

DeviceRenderer::Step
DeviceRenderer::Advance(const DeviceCamera& camera, uint32 width, uint32 height, bool shouldPresent) noexcept
{
    if (mPhase == Phase::Failed || mPhase == Phase::Empty)
    {
        return Step::Failed;
    }
    static_cast<void>(rhi::PollLifetime(mDevice));
    // The graph admits one frame at a time: a new view, size or frame waits for the previous frame's GPU work.
    if (observeCompletion() == false)
    {
        return Step::Pending;
    }
    if (mPhase == Phase::Failed)
    {
        return Step::Failed;
    }
    if (width == 0 || height == 0)
    {
        return Step::Skipped;
    }
    if ((width != mDrawableWidth || height != mDrawableHeight) && mHasPendingStatus == false)
    {
        mFit = FitCapturedAspect(mPackageOrNull->GetCamera(), width, height);
        mDrawableWidth = width;
        mDrawableHeight = height;
        if (rhi::SetFrameTarget(mDevice, mSurface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready)
        {
            return fail(
                "This device cannot draw at its current screen size. Rotate the device and open the demo again.");
        }
        if (mPhase > Phase::Graph)
        {
            const Status resized = mGraph.Resize(mFit.Width, mFit.Height);
            if (resized != Status::Ready && resized != Status::Pending)
            {
                return fail("This device ran out of graphics memory at its new screen size. Open the demo again.");
            }
            mPhase = Phase::Scene;
        }
        mShouldPresentAnew = true;
        mShouldDraw = true;
    }
    if (mPhase == Phase::Ready)
    {
        rr::ViewDescription view;
        if (camera.BuildView(mFit.Width, mFit.Height, view) == false)
        {
            return fail("The demo's camera has no valid view. Prepare the demo again in the Editor and deploy it.");
        }
        if (IsSameView(view, mView) == false)
        {
            const Status updated = updateScene(camera);
            if (updated == Status::Pending)
            {
                mPhase = Phase::Scene;
                mHasPendingStatus = true;
                return Step::Pending;
            }
            if (updated != Status::Ready)
            {
                return fail(DescribeRejection(mGraph, updated));
            }
            mShouldDraw = true;
        }
        return mShouldDraw == true ? draw(shouldPresent) : Step::Idle;
    }
    const Status status = prepare(camera);
    mHasPendingStatus = status == Status::Pending;
    if (status == Status::Pending)
    {
        return Step::Pending;
    }
    if (status != Status::Ready)
    {
        LUDUS_LOG_ERROR(LOG_DEVICE_RENDERER,
                        "Preparation phase {} failed with status {} at stage {}.",
                        static_cast<uint32>(mPhase),
                        static_cast<uint32>(status),
                        static_cast<uint32>(mGraph.GetLastFailureStage()));
        return fail(
            mPhase == Phase::Scene
                ? DescribeRejection(mGraph, status)
                : std::string_view{"This device could not prepare the demo's render graph or its compiled shaders. "
                                   "Prepare the demo again in the Editor and deploy it."});
    }
    // A moved camera keeps the image's allocation, so its prepared presentation stays valid.
    mPhase = mPhase == Phase::Scene && mShouldPresentAnew == false ? Phase::Ready
                                                                   : static_cast<Phase>(static_cast<uint8>(mPhase) + 1);
    mShouldPresentAnew = mShouldPresentAnew == true && mPhase != Phase::Ready;
    mShouldDraw = true;
    return Step::Pending;
}

DeviceRenderer::Step DeviceRenderer::draw(bool shouldPresent) noexcept
{
    const rhi::FrameTarget target
    {
        .Width = mDrawableWidth,
        .Height = mDrawableHeight,
        .ShouldPresentToSurface = shouldPresent,
    };
    if (rhi::SetFrameTarget(mDevice, mSurface, target) != rhi::DeviceStatus::Ready ||
        mGraph.PrepareEncoding() != Status::Ready)
    {
        return fail("The device's graphics stopped before drawing the demo. Open the demo again.");
    }
    const rhi::DeviceStatus acquired = rhi::BeginFrame(mDevice, mSurface);
    if (acquired == rhi::DeviceStatus::Skipped)
    {
        return Step::Skipped;
    }
    if (acquired != rhi::DeviceStatus::Ready)
    {
        return fail("The device's screen became unavailable to the demo. Open the demo again.");
    }
    // Clearing the whole attachment paints the bars beside the captured aspect black.
    const bool isDrawn =
        mGraph.Encode(mSurface) == Status::Ready &&
        (shouldPresent == false ||
         mCompositor.DrawPresentation(mPresentation, { .ColorLoad = rhi::RasterLoad::Clear }) == Status::Ready);
    rhi::SubmissionToken completion;
    const Status ended = rhi::EndFrame(mDevice, completion);
    const Status confirmed =
        mGraph.HasUnconfirmedEncoding() == true ? mGraph.ConfirmSubmission(completion) : Status::Failed;
    if (ended != Status::Ready || isDrawn == false || (confirmed != Status::Ready && confirmed != Status::Pending))
    {
        return fail("The device's graphics rejected a frame of the demo. Open the demo again.");
    }
    mCompletion = completion;
    mHasOutstandingFrame = true;
    mShouldDraw = false;
    return Step::Drawn;
}

void DeviceRenderer::RequestFrame() noexcept
{
    mShouldDraw = true;
}

bool DeviceRenderer::Drain() noexcept
{
    if (mHasOutstandingFrame == false)
    {
        return true;
    }
    static_cast<void>(AwaitStatus(Status::Pending, [&] {
        static_cast<void>(rhi::PollLifetime(mDevice));
        return rhi::GetStatus(mDevice, mCompletion);
    }));
    return observeCompletion();
}

uint64 DeviceRenderer::GetCompletedFrames() const noexcept
{
    return mCompletedFrames;
}

std::string_view DeviceRenderer::GetProblem() const noexcept
{
    return mProblem;
}

bool DeviceRenderer::ReadFrame(DeviceFrame& outFrame) noexcept
{
    rhi::TextureHandle output;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    if (mPhase != Phase::Ready || mIsSrgbExport == false || Drain() == false || mPhase != Phase::Ready ||
        mGraph.GetExport(mColorResource, output, aspect) != Status::Ready)
    {
        return false;
    }
    // Staging rows are 256-byte aligned, so size each slice by the aligned row.
    constexpr usize STAGING_ROW_ALIGNMENT = 256;
    const usize rowBytes = static_cast<usize>(mFit.Width) * PIXEL_BYTES;
    const usize stagingRowBytes =
        (rowBytes + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
    const usize rowsPerSlice = rhi::StorageLimits{}.TransferBytes / stagingRowBytes;
    DeviceFrame frame{ .Width = mFit.Width, .Height = mFit.Height, .Pixels = {} };
    if (rowsPerSlice == 0 || frame.Pixels.TryResize(rowBytes * mFit.Height) == false)
    {
        return false;
    }
    for (usize y = 0; y < mFit.Height; y += rowsPerSlice)
    {
        const usize rows = mFit.Height - y < rowsPerSlice ? mFit.Height - y : rowsPerSlice;
        const rhi::TextureRegion region
        {
            .Y = static_cast<uint32>(y),
            .Width = mFit.Width,
            .Height = static_cast<uint32>(rows),
        };
        rhi::ReadbackTicket ticket;
        const Status requested = rhi::RequestTextureReadback(mDevice, output, region, rowBytes, ticket);
        if (requested != Status::Ready && requested != Status::Pending)
        {
            return false;
        }
        const Status read = AwaitStatus(requested, [&] {
            static_cast<void>(rhi::PollLifetime(mDevice));
            return rhi::GetStatus(mDevice, ticket);
        });
        const bool isCopied =
            read == Status::Ready &&
            rhi::CopyReadback(mDevice, ticket, frame.Pixels.GetData() + y * rowBytes, rows * rowBytes) == Status::Ready;
        if (rhi::Release(mDevice, ticket) != Status::Ready || isCopied == false)
        {
            return false;
        }
    }
    outFrame = Move(frame);
    return true;
}
} // namespace ludus::device_player
