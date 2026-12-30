#include <ludus/runtime/sequence_capture/raster.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/views.hpp>

namespace ludus::runtime::sequence_capture
{
namespace
{
namespace camera = gameplay::camera;
namespace math = foundation::math;
namespace rhi = graphics::rhi;
namespace sequencer = gameplay::sequencer;
namespace rr = graphics::renderer;
using foundation::float32;
using foundation::uint32;
using foundation::usize;
using Status = rhi::RasterStatus;

/// Row alignment of the RHI's internal readback staging rows, which must fit TransferBytes.
constexpr usize STAGING_ROW_ALIGNMENT = 256;

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

bool IsWaiting(Status status) noexcept
{
    return status == Status::Pending || status == Status::NotReady;
}
} // namespace

Status TryBuildSequenceView(const camera::CameraSample& sample,
                            uint32 width,
                            uint32 height,
                            rr::ViewDescription& outView) noexcept
{
    if (width == 0 || height == 0 || camera::ValidateCameraSample(sample) != camera::CameraStatus::Success)
    {
        return Status::InvalidDescription;
    }
    rr::ViewMapping mapping;
    if (rr::ResolveViewMapping({static_cast<float32>(width), static_cast<float32>(height), rr::ScreenFit::Stretch},
                               {0, 0, width, height},
                               width,
                               height,
                               mapping) != Status::Ready)
    {
        return Status::InvalidDescription;
    }
    math::TransformTRS pose;
    if (math::TryMakeRelative(sample.Pose.Position, {}, MAX_SEQUENCE_CAMERA_DISTANCE, pose.Translation) !=
        math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    pose.Rotation = sample.Pose.Orientation;
    math::Affine3 viewToWorld = math::ToAffine3(pose);
    math::Affine3 worldToView;
    if (math::TryInverse(viewToWorld, worldToView) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    rr::ProjectionDescription projection;
    projection.WorldToView = math::ToMatrix4(worldToView);
    switch (sample.Lens.Projection)
    {
        case camera::CameraProjection::PerspectiveFinite:
            projection.Kind = rr::ProjectionKind::Perspective;
            break;
        case camera::CameraProjection::PerspectiveInfinite:
            projection.Kind = rr::ProjectionKind::PerspectiveInfinite;
            break;
        case camera::CameraProjection::OrthographicFinite:
            projection.Kind = rr::ProjectionKind::Orthographic;
            break;
    }
    projection.VerticalFovRadians = sample.Lens.VerticalFov;
    projection.OrthographicHeight =
        math::Max(sample.Lens.VerticalSpan,
                  sample.Lens.MinimumVisibleWidth * static_cast<float32>(height) / static_cast<float32>(width));
    projection.Near = sample.Lens.NearPlane;
    projection.Far = sample.Lens.FarPlane;
    rr::ViewDescription view;
    if (rr::BuildViewDescription(projection, mapping, view) != Status::Ready)
    {
        return Status::InvalidDescription;
    }
    view.CameraPosition = pose.Translation;
    view.CameraForward = math::Rotate(pose.Rotation, {0, 0, -1});
    view.OrthographicCamera = projection.Kind == rr::ProjectionKind::Orthographic;
    outView = foundation::Move(view);
    return Status::Ready;
}

Status RasterSequenceFrameRenderer::Initialize(rr::Renderer& inoutRenderer,
                                               rhi::DeviceHandle device,
                                               rhi::SurfaceHandle surface,
                                               foundation::BorrowedView<const rr::SceneItem> items,
                                               foundation::BorrowedView<const RasterSequenceBinding> bindings,
                                               const RasterSequenceSettings& settings) noexcept
{
    if (mRendererOrNull != nullptr)
    {
        return Status::InvalidState;
    }
    if (items.IsValid() == false || bindings.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    usize targetCount = 0;
    for (const RasterSequenceBinding& binding : bindings)
    {
        if (binding.ItemIndex >= items.GetSize() || binding.TargetIndex == sequencer::SEQUENCE_NO_INDEX ||
            math::IsFinite(binding.ItemToTarget) == false)
        {
            return Status::InvalidDescription;
        }
        targetCount = binding.TargetIndex >= targetCount ? binding.TargetIndex + 1 : targetCount;
    }
    foundation::Array<rr::SceneItem> baseItems;
    foundation::Array<rr::SceneItem> posedItems;
    foundation::Array<RasterSequenceBinding> ownedBindings;
    foundation::Array<usize> itemBindings;
    foundation::Array<usize> targetOverrides;
    if (bindings.GetSize() != 0)
    {
        if (baseItems.TryEnsureCapacity(items.GetSize()) == false ||
            posedItems.TryEnsureCapacity(items.GetSize()) == false ||
            ownedBindings.TryEnsureCapacity(bindings.GetSize()) == false ||
            itemBindings.TryResize(items.GetSize(), sequencer::SEQUENCE_NO_INDEX) == false ||
            targetOverrides.TryResize(targetCount, sequencer::SEQUENCE_NO_INDEX) == false)
        {
            return Status::CapacityExceeded;
        }
        for (const rr::SceneItem& item : items)
        {
            (void)baseItems.TryAdd(item);
        }
        for (const RasterSequenceBinding& binding : bindings)
        {
            if (itemBindings[binding.ItemIndex] != sequencer::SEQUENCE_NO_INDEX)
            {
                return Status::InvalidDescription;
            }
            itemBindings[binding.ItemIndex] = ownedBindings.GetSize();
            (void)ownedBindings.TryAdd(binding);
        }
    }
    rr::Snapshot snapshot;
    const Status created = inoutRenderer.CreateSnapshot(items.GetDataOrNull(), items.GetSize(), snapshot);
    if (created != Status::Ready)
    {
        return created;
    }
    mRendererOrNull = &inoutRenderer;
    mDevice = device;
    mSurface = surface;
    mSnapshot = snapshot;
    mItems = foundation::Move(baseItems);
    mPosedItems = foundation::Move(posedItems);
    mBindings = foundation::Move(ownedBindings);
    mItemBindings = foundation::Move(itemBindings);
    mTargetOverrides = foundation::Move(targetOverrides);
    mSettings = settings;
    mPhase = Phase::Idle;
    return Status::Ready;
}

SequenceCaptureStatus RasterSequenceFrameRenderer::poseScene(
    foundation::BorrowedView<const sequencer::SequenceTargetOverride> overrides) noexcept
{
    for (usize& target : mTargetOverrides)
    {
        target = sequencer::SEQUENCE_NO_INDEX;
    }
    for (usize index = 0; index < overrides.GetSize(); ++index)
    {
        const usize target = overrides[index].TargetIndex;
        if (target >= mTargetOverrides.GetSize())
        {
            return SequenceCaptureStatus::UnsupportedAnimation;
        }
        mTargetOverrides[target] = index;
    }
    if (mBindings.GetSize() == 0)
    {
        return SequenceCaptureStatus::Success;
    }
    // Always start from the base items: the previous frame's pose is never an input.
    mPosedItems.Clear();
    for (usize index = 0; index < mItems.GetSize(); ++index)
    {
        rr::SceneItem item = mItems[index];
        const usize bindingIndex = mItemBindings[index];
        if (bindingIndex != sequencer::SEQUENCE_NO_INDEX)
        {
            const RasterSequenceBinding& binding = mBindings[bindingIndex];
            const usize overrideIndex = mTargetOverrides[binding.TargetIndex];
            if (overrideIndex != sequencer::SEQUENCE_NO_INDEX)
            {
                const sequencer::SequenceTargetOverride& target = overrides[overrideIndex];
                if (target.IsVisible == false)
                {
                    continue;
                }
                if (target.HasTransform == true)
                {
                    item.Transform = math::Compose(target.LocalToWorld, binding.ItemToTarget);
                }
            }
        }
        // Capacity for every item was reserved by Initialize.
        if (mPosedItems.TryAdd(item) == false)
        {
            return SequenceCaptureStatus::OutOfMemory;
        }
    }
    return mRendererOrNull->ReplaceSnapshot(mPosedItems.GetData(), mPosedItems.GetSize(), mSnapshot) == Status::Ready
               ? SequenceCaptureStatus::Success
               : SequenceCaptureStatus::RenderFailed;
}

SequenceCaptureStatus
RasterSequenceFrameRenderer::Begin(const SequenceCaptureFrame& frame,
                                   foundation::BorrowedView<const sequencer::SequenceTargetOverride> overrides,
                                   uint32 width,
                                   uint32 height) noexcept
{
    if (mRendererOrNull == nullptr || (mPhase != Phase::Idle && mPhase != Phase::Complete))
    {
        return SequenceCaptureStatus::InvalidState;
    }
    rr::ViewDescription view;
    if (TryBuildSequenceView(frame.Camera, width, height, view) != Status::Ready)
    {
        return SequenceCaptureStatus::InvalidArgument;
    }
    const SequenceCaptureStatus posed = poseScene(overrides);
    if (posed != SequenceCaptureStatus::Success)
    {
        return posed;
    }
    if (mHasViewport == false || mWidth != width || mHeight != height)
    {
        usize pixelBytes = 0;
        if (foundation::TryMultiply(static_cast<usize>(width) * SEQUENCE_CAPTURE_PIXEL_BYTES,
                                    static_cast<usize>(height),
                                    pixelBytes) == false ||
            mPixels.TryResize(pixelBytes) == false)
        {
            return SequenceCaptureStatus::OutOfMemory;
        }
        rhi::LifetimeCapabilities capabilities;
        if (rhi::GetLifetimeCapabilities(mDevice, capabilities) != Status::Ready)
        {
            return SequenceCaptureStatus::RenderFailed;
        }
        const usize rowPitch = static_cast<usize>(width) * SEQUENCE_CAPTURE_PIXEL_BYTES;
        const usize stagingRow = (rowPitch + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
        const usize rowsPerBand = capabilities.TransferBytes / stagingRow;
        if (rowsPerBand == 0)
        {
            return SequenceCaptureStatus::ReadbackFailed;
        }
        // Accepted GPU work retires through the RHI; the old targets cannot hold the new extent.
        mViewport.Reset();
        mHasViewport = false;
        if (rhi::SetFrameTarget(mDevice, mSurface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready)
        {
            return SequenceCaptureStatus::RenderFailed;
        }
        const Status initialized = mViewport.Initialize(*mRendererOrNull,
                                                        mDevice,
                                                        width,
                                                        height,
                                                        mSettings.Exposure,
                                                        mSettings.ColorMode,
                                                        false,
                                                        mSettings.Curve);
        if (IsAccepted(initialized) == false)
        {
            return SequenceCaptureStatus::RenderFailed;
        }
        mHasViewport = true;
        mWidth = width;
        mHeight = height;
        mRowsPerBand = rowsPerBand;
    }
    mView = foundation::Move(view);
    mCompletion = {};
    mNextBandRow = 0;
    mDelayPolls = 0;
    mPhase = Phase::PreparingTargets;
    return SequenceCaptureStatus::Success;
}

SequenceCaptureStatus RasterSequenceFrameRenderer::Poll(SequenceFrameImage& outImage) noexcept
{
    switch (mPhase)
    {
        case Phase::Idle:
        case Phase::Complete:
            return SequenceCaptureStatus::InvalidState;
        case Phase::PreparingTargets: {
            const Status setup = mViewport.Poll();
            if (IsWaiting(setup) == true)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (setup != Status::Ready)
            {
                return SequenceCaptureStatus::RenderFailed;
            }
            rr::ViewReport report;
            const Status updated = mViewport.Update(mSnapshot, mView, report);
            // NotReady: the viewport's setup is still finishing; retry the same view.
            if (updated == Status::NotReady)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (IsAccepted(updated) == false)
            {
                return SequenceCaptureStatus::RenderFailed;
            }
            mPhase = Phase::PreparingView;
            return SequenceCaptureStatus::Pending;
        }
        case Phase::PreparingView: {
            const Status setup = mViewport.Poll();
            if (IsWaiting(setup) == false && setup != Status::Ready)
            {
                return SequenceCaptureStatus::RenderFailed;
            }
            // Render draws the latest drawable view; wait until it is this frame's candidate.
            if (setup != Status::Ready || mViewport.HasPendingView() == true)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (mDelayPolls < mSettings.PreparationDelayPolls)
            {
                ++mDelayPolls;
                return SequenceCaptureStatus::Pending;
            }
            mDelayPolls = 0;
            mPhase = Phase::Rendering;
            return SequenceCaptureStatus::Pending;
        }
        case Phase::Rendering: {
            rhi::SubmissionToken completion;
            const Status rendered = mViewport.Render(mSurface, completion);
            if (IsWaiting(rendered) == true)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (rendered != Status::Ready)
            {
                return SequenceCaptureStatus::RenderFailed;
            }
            mCompletion = completion;
            mPhase = Phase::Completing;
            return SequenceCaptureStatus::Pending;
        }
        case Phase::Completing: {
            (void)rhi::PollLifetime(mDevice);
            const Status completed = rhi::GetStatus(mDevice, mCompletion);
            if (IsWaiting(completed) == true)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (completed != Status::Ready)
            {
                return SequenceCaptureStatus::RenderFailed;
            }
            mPhase = Phase::Acquiring;
            return SequenceCaptureStatus::Pending;
        }
        case Phase::Acquiring: {
            (void)mViewport.Poll();
            const Status acquired = mViewport.Acquire(mLease, mImage);
            if (IsWaiting(acquired) == true)
            {
                return SequenceCaptureStatus::Pending;
            }
            if (acquired != Status::Ready || mImage.Width != mWidth || mImage.Height != mHeight)
            {
                if (acquired == Status::Ready)
                {
                    (void)mViewport.Release(mLease);
                }
                return SequenceCaptureStatus::ReadbackFailed;
            }
            mHasLease = true;
            mPhase = Phase::ReadingBack;
            return requestBand();
        }
        case Phase::ReadingBack: {
            const SequenceCaptureStatus status = pollReadback();
            if (status != SequenceCaptureStatus::Success)
            {
                return status;
            }
            outImage =
            {
                .Pixels = {mPixels.GetData(), mPixels.GetSize()},
                .RowPitch = static_cast<usize>(mWidth) * SEQUENCE_CAPTURE_PIXEL_BYTES,
                .Width = mWidth,
                .Height = mHeight,
            };
            mPhase = Phase::Complete;
            return SequenceCaptureStatus::Success;
        }
    }
    return SequenceCaptureStatus::InvalidState;
}

SequenceCaptureStatus RasterSequenceFrameRenderer::requestBand() noexcept
{
    const uint32 remaining = mHeight - mNextBandRow;
    const uint32 rows = remaining < mRowsPerBand ? remaining : static_cast<uint32>(mRowsPerBand);
    const usize rowPitch = static_cast<usize>(mWidth) * SEQUENCE_CAPTURE_PIXEL_BYTES;
    rhi::ReadbackTicket ticket;
    const Status requested = rhi::RequestTextureReadback(mDevice,
                                                         mImage.Texture,
                                                         {
                                                             .Mip = 0,
                                                             .X = 0,
                                                             .Y = mNextBandRow,
                                                             .Width = mWidth,
                                                             .Height = rows,
                                                         },
                                                         rowPitch,
                                                         ticket);
    if (IsAccepted(requested) == false)
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    mTicket = ticket;
    mHasTicket = true;
    mBandRows = rows;
    return SequenceCaptureStatus::Pending;
}

SequenceCaptureStatus RasterSequenceFrameRenderer::pollReadback() noexcept
{
    (void)rhi::PollLifetime(mDevice);
    const Status ready = rhi::GetStatus(mDevice, mTicket);
    if (IsWaiting(ready) == true)
    {
        return SequenceCaptureStatus::Pending;
    }
    if (ready != Status::Ready)
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    // Fault injection holds the completed ticket and the lease, as a slow copy would.
    if (mNextBandRow == 0 && mDelayPolls < mSettings.ReadbackDelayPolls)
    {
        ++mDelayPolls;
        return SequenceCaptureStatus::Pending;
    }
    const usize rowPitch = static_cast<usize>(mWidth) * SEQUENCE_CAPTURE_PIXEL_BYTES;
    const usize offset = static_cast<usize>(mNextBandRow) * rowPitch;
    const usize bytes = static_cast<usize>(mBandRows) * rowPitch;
    if (rhi::CopyReadback(mDevice, mTicket, mPixels.GetData() + offset, bytes) != Status::Ready)
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    (void)rhi::Release(mDevice, mTicket);
    mHasTicket = false;
    mNextBandRow += mBandRows;
    if (mNextBandRow < mHeight)
    {
        return requestBand();
    }
    // Every byte is in CPU memory and the readback consumer has finished with the image.
    if (mViewport.Release(mLease) != Status::Ready)
    {
        return SequenceCaptureStatus::ReadbackFailed;
    }
    mHasLease = false;
    return SequenceCaptureStatus::Success;
}

void RasterSequenceFrameRenderer::releaseFrameResources() noexcept
{
    if (mHasTicket == true)
    {
        (void)rhi::Release(mDevice, mTicket);
        mHasTicket = false;
    }
    if (mHasLease == true)
    {
        (void)mViewport.Release(mLease);
        mHasLease = false;
    }
}

void RasterSequenceFrameRenderer::Abandon() noexcept
{
    releaseFrameResources();
    mCompletion = {};
    mPhase = mRendererOrNull == nullptr ? Phase::Idle : Phase::Complete;
}

void RasterSequenceFrameRenderer::Reset() noexcept
{
    releaseFrameResources();
    mViewport.Reset();
    if (mRendererOrNull != nullptr)
    {
        (void)mRendererOrNull->Release(mSnapshot);
    }
    mRendererOrNull = nullptr;
    mSnapshot = {};
    mView = {};
    mImage = {};
    mDevice = {};
    mSurface = {};
    mCompletion = {};
    mPixels.Clear();
    mItems.Clear();
    mPosedItems.Clear();
    mBindings.Clear();
    mItemBindings.Clear();
    mTargetOverrides.Clear();
    mRowsPerBand = 0;
    mWidth = 0;
    mHeight = 0;
    mNextBandRow = 0;
    mBandRows = 0;
    mDelayPolls = 0;
    mPhase = Phase::Idle;
    mHasViewport = false;
}
} // namespace ludus::runtime::sequence_capture
