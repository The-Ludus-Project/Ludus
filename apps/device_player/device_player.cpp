#include "device_player.h"

#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <new>

namespace ludus::device_player
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace
{
/// The box around every drawn object, or an empty point for a World without geometry.
[[nodiscard]] math::Aabb3 ComputeBounds(const resources::SceneDefinition& scene) noexcept
{
    math::Aabb3 bounds;
    bool hasPoint = false;
    for (const resources::SceneObject& object : scene.Objects)
    {
        for (const math::Vector3 positionMesh : scene.Meshes[object.Mesh].Positions)
        {
            const math::Vector3 positionWorld = math::TransformPoint(object.Transform, positionMesh);
            if (hasPoint == false)
            {
                bounds = {positionWorld, positionWorld};
                hasPoint = true;
            }
            bounds.Min = {math::Min(bounds.Min.X, positionWorld.X),
                          math::Min(bounds.Min.Y, positionWorld.Y),
                          math::Min(bounds.Min.Z, positionWorld.Z)};
            bounds.Max = {math::Max(bounds.Max.X, positionWorld.X),
                          math::Max(bounds.Max.Y, positionWorld.Y),
                          math::Max(bounds.Max.Z, positionWorld.Z)};
        }
    }
    return bounds;
}
} // namespace

DevicePlayer::~DevicePlayer() noexcept
{
    Close();
}

void DevicePlayer::Adopt(core::UniquePtr<DevicePackage> package) noexcept
{
    LUDUS_ASSERT(mState == PlayerState::Empty && package.Get() != nullptr);
    mPackageOrNull = Move(package);
    mCamera.Start(mPackageOrNull->GetCamera(), ComputeBounds(mPackageOrNull->GetScene()));
    mState = PlayerState::Preparing;
}

void DevicePlayer::Reject(PackageProblem problem) noexcept
{
    LUDUS_ASSERT(mState == PlayerState::Empty);
    mProblem = Move(problem);
    mState = PlayerState::Rejected;
}

bool DevicePlayer::Open(const platform::NativeWindowInfo& window) noexcept
{
    if (mPackageOrNull.Get() == nullptr)
    {
        return false;
    }
    Close();
    mState = PlayerState::Failed;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourceBytes = graphics::renderer::RASTER_WORLD_RESOURCE_BYTES;
    description.Storage.HostBytes = graphics::renderer::RASTER_WORLD_HOST_BYTES;
    if (rhi::CreateDevice({ .Name = "Ludus Demo", .Version = 1 }, window, description, mDevice, mSurface) !=
        rhi::DeviceStatus::Ready)
    {
        mFailure = "This device's graphics cannot run the demo. Restart the device and open the demo again, or deploy "
                   "it to another one that Play on Device supports.";
        return false;
    }
    mHasDevice = true;
    DeviceRenderer* rendererOrNull = new (std::nothrow) DeviceRenderer;
    mRendererOrNull = core::UniquePtr<DeviceRenderer>{rendererOrNull};
    if (mRendererOrNull.Get() == nullptr)
    {
        mFailure = "This device ran out of memory while opening the demo. Close other apps and open it again.";
        return false;
    }
    if (mRendererOrNull->Open(mDevice, mSurface, *mPackageOrNull) == false)
    {
        mFailure = mRendererOrNull->GetProblem();
        return false;
    }
    mFailure = {};
    mState = PlayerState::Preparing;
    return true;
}

void DevicePlayer::Close() noexcept
{
    if (mRendererOrNull.Get() != nullptr)
    {
        static_cast<void>(mRendererOrNull->Drain());
        mRendererOrNull.Reset();
    }
    if (mHasDevice == true)
    {
        static_cast<void>(rhi::DestroyDevice(mDevice));
        mDevice = {};
        mSurface = {};
        mHasDevice = false;
    }
    if (mState == PlayerState::Running)
    {
        mState = PlayerState::Preparing;
    }
}

void DevicePlayer::SetInputGeneration(uint64 generation) noexcept
{
    mTouches.RequestReset(generation);
}

void DevicePlayer::Ingest(const input::TouchRecord& record) noexcept
{
    // The reducer counts refused and dropped records; a lost contact only ends its gesture.
    static_cast<void>(mTouches.Ingest(record));
}

DeviceRenderer::Step DevicePlayer::Advance(uint32 width, uint32 height, bool shouldPresent) noexcept
{
    if (mRendererOrNull.Get() == nullptr || (mState != PlayerState::Preparing && mState != PlayerState::Running))
    {
        return DeviceRenderer::Step::Failed;
    }
    if (mTouches.ConsumeStep(++mStep) == true)
    {
        static_cast<void>(
            mCamera.Navigate(mTouches.GetContacts(), FitCapturedAspect(mPackageOrNull->GetCamera(), width, height)));
    }
    const DeviceRenderer::Step step = mRendererOrNull->Advance(mCamera, width, height, shouldPresent);
    if (step == DeviceRenderer::Step::Failed)
    {
        mFailure = mRendererOrNull->GetProblem();
        mState = PlayerState::Failed;
    }
    else if (mRendererOrNull->GetCompletedFrames() != 0)
    {
        mState = PlayerState::Running;
    }
    return step;
}

void DevicePlayer::Suspend() noexcept
{
    SetInputGeneration(0);
    if (mRendererOrNull.Get() != nullptr)
    {
        static_cast<void>(mRendererOrNull->Drain());
        // The system may discard the drawable's contents while the app is hidden.
        mRendererOrNull->RequestFrame();
    }
}

void DevicePlayer::ResetView() noexcept
{
    mCamera.Reset();
}

bool DevicePlayer::IsAtCapturedView() const noexcept
{
    return mCamera.IsAtCapturedView();
}

PlayerState DevicePlayer::GetState() const noexcept
{
    return mState;
}

std::string_view DevicePlayer::GetProblem() const noexcept
{
    if (mState == PlayerState::Rejected)
    {
        return mProblem.Message.IsEmpty() == true ? DescribePackageStatus(mProblem.Status) : mProblem.Message.GetView();
    }
    return mState == PlayerState::Failed ? mFailure : std::string_view{};
}

PackageStatus DevicePlayer::GetPackageStatus() const noexcept
{
    return mProblem.Status;
}

const DevicePackage* DevicePlayer::GetPackageOrNull() const noexcept
{
    return mPackageOrNull.Get();
}

uint64 DevicePlayer::GetCompletedFrames() const noexcept
{
    return mRendererOrNull.Get() == nullptr ? 0 : mRendererOrNull->GetCompletedFrames();
}

bool DevicePlayer::ReadFrame(DeviceFrame& outFrame) noexcept
{
    return mRendererOrNull.Get() != nullptr && mRendererOrNull->ReadFrame(outFrame) == true;
}

bool DevicePlayer::GetAdapter(rhi::AdapterInfo& outAdapter) const noexcept
{
    rhi::DeviceInfo info;
    if (mHasDevice == false || rhi::GetDeviceInfo(mDevice, info) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    outAdapter = info.Adapter;
    return true;
}
} // namespace ludus::device_player
