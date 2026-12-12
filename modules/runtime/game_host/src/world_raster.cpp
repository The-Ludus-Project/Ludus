#include "internal/world_raster.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/render_graph_format.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/views.hpp>

#if defined(LUDUS_GAME_HOST_WORLD_RASTER)
#    include "host_world_raster.h"
#    include "renderer_composite.h"
#    include "renderer_flat.h"
#endif

// The preparation and drawing sequence follows the first-person player's renderer
// (apps/first_person_player/player_renderer.cpp), split into steps that never wait.

namespace ludus::runtime::game_host
{
using namespace ludus::foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
using Status = rhi::RasterStatus;

namespace
{
[[nodiscard]] bool IsSettled(Status status) noexcept
{
    return status != Status::Pending;
}
} // namespace

WorldRaster::~WorldRaster() noexcept
{
    Stop();
}

bool WorldRaster::IsAvailable() noexcept
{
#if defined(LUDUS_GAME_HOST_WORLD_RASTER)
    return true;
#else
    return false;
#endif
}

void WorldRaster::Start(rhi::DeviceHandle device) noexcept
{
    LUDUS_ASSERT(mIsStarted == false);
    mDevice = device;
    mIsStarted = true;
    mStage = IsAvailable() == true ? Stage::Compositor : Stage::Failed;
}

Status WorldRaster::advance() noexcept
{
#if defined(LUDUS_GAME_HOST_WORLD_RASTER)
    namespace graph = render_graph_packages::host_world_raster;
    Status status = Status::Ready;
    switch (mStage)
    {
        case Stage::Compositor:
            status = mIsPublishing == true ? mCompositor.Poll()
                                           : mCompositor.Initialize(mDevice,
                                                                    shaders::renderer_flat::Vertex(),
                                                                    shaders::renderer_flat::Fragment());
            break;
        case Stage::Views:
            status = mIsPublishing == true ? mCompositor.PollViews()
                                           : mCompositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                                                         shaders::renderer_composite::Fragment());
            break;
        case Stage::Graph: {
            if (mIsPublishing == false)
            {
                status = mGraph.Initialize(
                    mDevice,
                    graph::MakePlan(),
                    graph::MakePrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()),
                    nullptr,
                    mPendingWidth,
                    mPendingHeight);
            }
            else
            {
                status = mGraph.Poll();
            }
            if (status == Status::Ready)
            {
                const rr::RenderGraphPlan plan = graph::MakePlan();
                bool hasColorExport = false;
                for (usize i = 0; i < plan.Resources.GetSize() && hasColorExport == false; ++i)
                {
                    if (plan.Resources[i].IsExported != 0 &&
                        plan.Resources[i].Kind == content::render_graph_format::Aspect::Color)
                    {
                        mColorResource = static_cast<uint32>(i);
                        hasColorExport = true;
                    }
                }
                status = hasColorExport == true ? Status::Ready : Status::InvalidDescription;
                mWidth = mPendingWidth;
                mHeight = mPendingHeight;
                mShouldPreparePresentation = true;
            }
            break;
        }
        case Stage::Presentation:
            status = mCompositor.GetStatus(mPresentation);
            break;
        case Stage::Idle:
        case Stage::Ready:
            return Status::Ready;
        case Stage::Failed:
            return Status::Failed;
    }
    if (status == Status::Pending)
    {
        mIsPublishing = true;
        return status;
    }
    mIsPublishing = false;
    if (status != Status::Ready)
    {
        mStage = Stage::Failed;
        return status;
    }
    mStage = mStage == Stage::Compositor ? Stage::Views : (mStage == Stage::Views ? Stage::Graph : Stage::Ready);
    return mStage == Stage::Ready ? Status::Ready : Status::Pending;
#else
    mStage = Stage::Failed;
    return Status::Unsupported;
#endif
}

Status WorldRaster::Prepare(uint32 width, uint32 height) noexcept
{
    if (mIsStarted == false || mStage == Stage::Failed)
    {
        return mIsStarted == false ? Status::NotReady : Status::Failed;
    }
    if (width == 0 || height == 0)
    {
        return Status::NotReady;
    }
    if (mStage != Stage::Ready && mStage != Stage::Presentation)
    {
        if (mStage == Stage::Compositor || mStage == Stage::Views)
        {
            mPendingWidth = width;
            mPendingHeight = height;
        }
        const Status advanced = advance();
        if (advanced != Status::Ready || mStage != Stage::Ready)
        {
            return advanced == Status::Ready ? Status::Pending : advanced;
        }
    }
    if (mStage == Stage::Ready && (width != mWidth || height != mHeight) && mIsReading == false &&
        IsProducerIdle() == true)
    {
        const Status resized = mGraph.Resize(width, height);
        if (resized != Status::Ready && resized != Status::Pending)
        {
            mStage = Stage::Failed;
            return resized;
        }
        mWidth = width;
        mHeight = height;
        // The graph publishes replacement attachments with the next drawable scene.
        mShouldPreparePresentation = true;
        mHasPublished = false;
    }
    return mStage == Stage::Presentation ? Status::Pending : Status::Ready;
}

Status WorldRaster::startPresentation() noexcept
{
    if (mHasPresentation == true && mCompositor.Release(mPresentation) != Status::Ready)
    {
        return Status::Failed;
    }
    mHasPresentation = false;
    rr::ViewMapping mapping;
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    // The graph exports sRGB codes from its enabled PBR Neutral ToneMap node.
    if (rr::ResolveViewMapping({static_cast<float32>(mWidth), static_cast<float32>(mHeight), rr::ScreenFit::Stretch},
                               {0, 0, mWidth, mHeight},
                               mWidth,
                               mHeight,
                               mapping) != Status::Ready ||
        mGraph.GetExportAllocation(mColorResource, output, aspect) != Status::Ready)
    {
        return Status::Failed;
    }
    const Status prepared = mCompositor.PrepareSdrPresentation(output,
                                                               mapping,
                                                               rr::PresentationTransfer::Srgb,
                                                               rhi::RasterTarget::Surface,
                                                               mPresentation);
    if (prepared != Status::Ready && prepared != Status::Pending)
    {
        return prepared;
    }
    mHasPresentation = true;
    mShouldPreparePresentation = false;
    if (prepared == Status::Pending)
    {
        mStage = Stage::Presentation;
        mIsPublishing = true;
    }
    return prepared;
}

Status WorldRaster::Publish(BorrowedView<const rr::RenderGraphMesh> meshes, const WorldDrawable& drawable) noexcept
{
    if (mStage == Stage::Presentation)
    {
        const Status presented = advance();
        return presented == Status::Ready ? Status::Ready : presented;
    }
    if (mStage != Stage::Ready)
    {
        return mStage == Stage::Failed ? Status::Failed : Status::NotReady;
    }
    if (IsProducerIdle() == false)
    {
        return Status::Pending;
    }
    Status status = Status::Ready;
    if (mIsPublishing == true)
    {
        status = mGraph.Poll();
    }
    else if (drawable.Identity == mPublished && mHasPublished == true)
    {
        mPublishing = drawable.Identity;
        status = Status::Ready;
    }
    else
    {
        if (drawable.ContentGeneration != mGeometryGeneration || drawable.InstanceDigest != mInstanceDigest)
        {
            ++mInstanceRevision;
            mInstanceDigest = drawable.InstanceDigest;
        }
        if (drawable.ContentGeneration != mGeometryGeneration || drawable.LightDigest != mLightDigest)
        {
            ++mLightRevision;
            mLightDigest = drawable.LightDigest;
        }
        mGeometryGeneration = drawable.ContentGeneration;
        // Geometry follows the prepared content generation; equal digests keep the scene and
        // let a camera-only snapshot reuse it.
        const rr::RenderGraphSceneRevisions revisions
        {
            .Geometry = mGeometryGeneration,
            .Instances = mInstanceRevision,
            .Materials = mInstanceRevision,
            .Lights = mLightRevision,
            .Environment = mInstanceRevision,
        };
        rr::RenderGraphReport report;
        mPublishing = drawable.Identity;
        status = mGraph.Update(meshes,
                               drawable.Items.AsView(),
                               {&drawable.View, 1},
                               ++mSceneRevision,
                               rr::RenderGraphCoveragePolicy::RejectIncomplete,
                               report,
                               &drawable.Inputs,
                               0,
                               mGeometryGeneration != 0 ? revisions : rr::RenderGraphSceneRevisions{});
    }
    if (status == Status::Pending)
    {
        mIsPublishing = true;
        return status;
    }
    mIsPublishing = false;
    if (status != Status::Ready)
    {
        mHasPublished = false;
        return status;
    }
    if (mPublishing != drawable.Identity)
    {
        // An older drawable settled; the next call publishes this one.
        mHasPublished = false;
        return Status::Pending;
    }
    mPublished = drawable.Identity;
    mHasPublished = true;
    return mShouldPreparePresentation == true ? startPresentation() : Status::Ready;
}

bool WorldRaster::IsProducerIdle() noexcept
{
    if (mHasSubmission == false)
    {
        return true;
    }
    static_cast<void>(rhi::PollLifetime(mDevice));
    if (rhi::GetStatus(mDevice, mLastSubmission) == Status::Pending)
    {
        return false;
    }
    mHasSubmission = false;
    return true;
}

Status WorldRaster::Encode(rhi::SurfaceHandle surface) noexcept
{
    if (mStage != Stage::Ready || mHasPresentation == false)
    {
        return Status::NotReady;
    }
    const Status encoded = mGraph.Encode(surface);
    return encoded == Status::Ready ? mCompositor.DrawPresentation(mPresentation) : encoded;
}

Status WorldRaster::Confirm(rhi::SubmissionToken completion) noexcept
{
    if (mGraph.HasUnconfirmedEncoding() == false)
    {
        return Status::NotReady;
    }
    const Status confirmed = mGraph.ConfirmSubmission(completion);
    if (confirmed == Status::Ready || confirmed == Status::Pending)
    {
        mLastSubmission = completion;
        mHasSubmission = true;
    }
    return confirmed;
}

Status WorldRaster::ReadPixel(uint32 x, uint32 y, uint32& outRgb) noexcept
{
    constexpr usize CHANNEL_COUNT = content::scene_format::TEXEL_BYTES;
    if (mIsReading == false)
    {
        if (IsProducerIdle() == false)
        {
            return Status::Pending;
        }
        rhi::TextureHandle output;
        rhi::TextureAspect aspect;
        const Status exported = mGraph.GetExport(mColorResource, output, aspect);
        if (exported != Status::Ready)
        {
            return exported;
        }
        const Status requested = rhi::RequestTextureReadback(mDevice,
                                                             output,
                                                             {
                                                                 .X = x,
                                                                 .Y = y,
                                                                 .Width = 1,
                                                                 .Height = 1,
                                                             },
                                                             CHANNEL_COUNT,
                                                             mReadback);
        if (requested != Status::Ready && requested != Status::Pending)
        {
            return requested;
        }
        mIsReading = true;
    }
    static_cast<void>(rhi::PollLifetime(mDevice));
    const Status ready = rhi::GetStatus(mDevice, mReadback);
    if (IsSettled(ready) == false)
    {
        return ready;
    }
    StaticArray<uint8, CHANNEL_COUNT> pixel;
    const Status copied =
        ready == Status::Ready ? rhi::CopyReadback(mDevice, mReadback, pixel.GetData(), pixel.GetSize()) : ready;
    static_cast<void>(rhi::Release(mDevice, mReadback));
    mReadback = {};
    mIsReading = false;
    if (copied == Status::Ready)
    {
        constexpr uint32 CHANNEL_BITS = 8;
        outRgb = (static_cast<uint32>(pixel[0]) << (2 * CHANNEL_BITS)) |
                 (static_cast<uint32>(pixel[1]) << CHANNEL_BITS) | static_cast<uint32>(pixel[2]);
    }
    return copied;
}

void WorldRaster::Stop() noexcept
{
    if (mIsStarted == false)
    {
        return;
    }
    if (mIsReading == true)
    {
        static_cast<void>(rhi::Release(mDevice, mReadback));
        mIsReading = false;
    }
    if (mHasPresentation == true)
    {
        static_cast<void>(mCompositor.Release(mPresentation));
        mHasPresentation = false;
    }
    mGraph.Reset();
    mCompositor.Reset();
    mIsStarted = false;
    mStage = Stage::Idle;
    mHasSubmission = false;
    mIsPublishing = false;
    mHasPublished = false;
    mPublished = {};
}
} // namespace ludus::runtime::game_host
