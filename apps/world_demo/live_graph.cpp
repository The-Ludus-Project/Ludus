#include "internal/live_graph.h"
#include "renderer_composite.h"
#include "world_graph.h"

#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::world_demo
{
namespace
{
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;
namespace development = runtime::shader_development;
using Candidate = renderer::RenderGraphCandidateState;
using RasterStatus = rhi::RasterStatus;
using ReloadState = development::ReloadState;
constexpr char PACKAGE[] = "main.lurgrt";

[[maybe_unused]] const char* DescribeDeliveryFailure(const development::ReloadReport& report) noexcept
{
    if (report.State == ReloadState::RestartRequired)
    {
        return "The CPU interface changed. Restore the World template interface or rebuild and restart the player.";
    }
    using Failure = development::ReloadFailure;
    switch (report.Failure)
    {
        case Failure::Unreadable:
            return "Cannot read main.lurgrt. Publish it with render-graph watch in the selected directory.";
        case Failure::TooLarge:
            return "main.lurgrt is empty or over budget. Republish the single-camera World template.";
        case Failure::OutOfMemory:
            return "Package allocation failed. Free memory and republish main.lurgrt.";
        case Failure::Malformed:
            return "Malformed main.lurgrt. Rebuild it with the matching shader worker.";
        case Failure::StageRejected:
            return "Renderer staging failed. Check the worker target and restore the World presentation template.";
        case Failure::None:
            break;
    }
    return "Republish main.lurgrt or remove --live-graph.";
}
} // namespace

RasterStatus LiveGraph::Initialize(rhi::DeviceHandle device, foundation::BorrowedView<const char> directory) noexcept
{
    const RasterStatus status = mActivation.Initialize(device,
                                                       render_graph_packages::world_graph::INTERFACE_IDENTITY,
                                                       shaders::renderer_composite::Vertex(),
                                                       shaders::renderer_composite::Fragment());
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    return mReload.Initialize(directory, {PACKAGE, sizeof(PACKAGE) - 1}, mActivation);
}

void LiveGraph::Service(uint64 revision, foundation::time::Timestamp now, uint32 width, uint32 height) noexcept
{
    // A view-relative publication needs a reference even on its very first Stage.
    if (width != 0 && height != 0 && (width != mWidth || height != mHeight))
    {
        const RasterStatus resized = mActivation.Resize(width, height);
        if (resized == RasterStatus::Ready || resized == RasterStatus::Pending)
        {
            mWidth = width;
            mHeight = height;
        }
    }
    if (mWidth == 0)
    {
        return;
    }
    const development::ReloadReport delivery = mReload.Service(now.Nanoseconds);
    if ((delivery.Request != mReport.Delivery.Request || delivery.State != mReport.Delivery.State) &&
        (delivery.State == ReloadState::Failed || delivery.State == ReloadState::RestartRequired))
    {
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "World graph delivery {} rejected. {}",
                       delivery.Request,
                       DescribeDeliveryFailure(delivery));
    }
    mReport.Delivery = delivery;
    const RasterStatus polled = mActivation.Poll();
    recordActivation();
    mRevision = revision;
    const renderer::RenderGraphActivationReport& activation = mReport.Activation;
    // Let accepted scene uploads finish. Replacing one every frame could starve publication.
    mCanUpdate = (polled == RasterStatus::Ready || activation.Candidate == Candidate::NeedsUpdate) &&
                 (activation.Candidate != Candidate::Preparing || activation.IsCandidateSetupReady == false);
    mHasDrawableSize = width == mWidth && height == mHeight;
}

void LiveGraph::recordActivation() noexcept
{
    const renderer::RenderGraphActivationReport activation = mActivation.GetReport();
    if (activation.Candidate == Candidate::Failed &&
        (activation.CandidateGeneration != mReport.Activation.CandidateGeneration ||
         mReport.Activation.Candidate != Candidate::Failed))
    {
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "World graph candidate {} failed (status {}). Check the worker target and graph coverage.",
                       activation.CandidateGeneration,
                       static_cast<uint32>(activation.LastFailure));
    }
    mReport.Activation = activation;
}

bool LiveGraph::Update(const renderer::ViewDescription& view,
                       foundation::BorrowedView<const renderer::SceneItem> items) noexcept
{
    renderer::RenderGraph* activeOrNull = mActivation.GetActiveOrNull();
    if (mHasDrawableSize == false ||
        (activeOrNull == nullptr && mReport.Activation.Candidate != Candidate::NeedsUpdate))
    {
        return false;
    }
    if (mCanUpdate == true)
    {
        LUDUS_ASSERT(items.GetSize() <= mItems.GetSize());
        for (usize index = 0; index < items.GetSize(); ++index)
        {
            mItems[index].SourceId = items[index].SourceId;
            mItems[index].MeshToWorld = items[index].Transform;
            mItems[index].Material = items[index].Material;
        }
        renderer::RenderGraphMesh quad;
        quad.Geometry = GetUnitQuadMesh();
        renderer::RenderGraphReport report;
        const RasterStatus updated = mActivation.Update({&quad, 1},
                                                        {mItems.GetData(), items.GetSize()},
                                                        {&view, 1},
                                                        mRevision,
                                                        renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                        report);
        recordActivation();
        if (updated != RasterStatus::Ready && updated != RasterStatus::Pending && updated != RasterStatus::NotReady)
        {
            LUDUS_LOG_WARN(
                logging::LOG_CORE,
                "World graph update failed (status {}). Restore the single-camera opaque presentation graph.",
                static_cast<uint32>(updated));
        }
    }
    return activeOrNull != nullptr && activeOrNull->HasPendingResize() == false &&
           activeOrNull->GetDrawableSceneRevision() != 0;
}

RasterStatus LiveGraph::Present(rhi::SurfaceHandle surface, rhi::SubmissionToken& outCompletion) noexcept
{
    renderer::RenderGraph* activeOrNull = mActivation.GetActiveOrNull();
    LUDUS_ASSERT(activeOrNull != nullptr);
    const RasterStatus status = activeOrNull->Render(surface, mWidth, mHeight, outCompletion);
    if (status == RasterStatus::Ready)
    {
        if (mReport.PresentedGeneration != mReport.Activation.ActiveGeneration)
        {
            LUDUS_LOG_INFO(logging::LOG_CORE,
                           "World graph presented generation {} on frame {}",
                           mReport.Activation.ActiveGeneration,
                           mRevision);
        }
        mReport.PresentedGeneration = mReport.Activation.ActiveGeneration;
        mReport.PresentedSceneRevision = activeOrNull->GetDrawableSceneRevision();
    }
    return status;
}

void LiveGraph::RecordViewportPresentation() noexcept
{
    mReport.PresentedGeneration = 0;
    mReport.PresentedSceneRevision = 0;
}
} // namespace ludus::world_demo
