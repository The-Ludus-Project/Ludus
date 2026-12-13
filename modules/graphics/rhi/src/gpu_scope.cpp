#include <ludus/foundation/base/config.h>
#include <ludus/graphics/rhi/gpu_scope.h>

#include "internal/device.h"
#include "internal/gpu_scope_backend.h"
#include "internal/measurement.h"
#include "internal/resources.h"

#include <ludus/foundation/strings/utf8.hpp>

#include <cstring>
#include <string_view>

namespace ludus::graphics::rhi
{
using namespace foundation;
namespace
{
/// Shared validation for scope and object names: storage, UTF-8, no zero, bounded length.
bool IsAnnotationText(BorrowedView<const char> name) noexcept
{
    if (name.IsValid() == false || name.GetSize() >= GPU_SCOPE_NAME_BYTES)
    {
        return false;
    }
    if (name.IsEmpty() == true)
    {
        return true;
    }
    // Adapt to the existing FoundationStrings validation boundary; no owning STL text.
    const std::string_view text(name.GetDataOrNull(), name.GetSize());
    Utf8View validated;
    usize errorOffset = 0;
    return ValidateUtf8(text, validated, errorOffset) == StringStatus::Ok && ValidateCString(text) == StringStatus::Ok;
}
} // namespace
bool MakeGpuScope(uint64 identity,
                  BorrowedView<const char> name,
                  GpuScopeDescription& outScope,
                  uint32 logicalPassCount) noexcept
{
    if (identity == 0 || logicalPassCount == 0 || name.IsEmpty() == true || IsAnnotationText(name) == false)
    {
        return false;
    }
    GpuScopeDescription candidate;
    candidate.Identity = identity;
    candidate.LogicalPassCount = logicalPassCount;
    std::memcpy(candidate.Name.GetData(), name.GetDataOrNull(), name.GetSize());
    outScope = candidate;
    return true;
}
bool MakeGpuDebugName(BorrowedView<const char> name, GpuDebugName& outName) noexcept
{
    if (IsAnnotationText(name) == false)
    {
        return false;
    }
    GpuDebugName candidate;
    if (name.IsEmpty() == false)
    {
        std::memcpy(candidate.Text.GetData(), name.GetDataOrNull(), name.GetSize());
    }
    outName = candidate;
    return true;
}
RasterStatus ArmGpuPassTimings(DeviceHandle device, bool shouldCollectStatistics) noexcept
{
    const RasterStatus status = internal::ValidateDeviceReadiness(device);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    if (internal::FrameOpen() == true)
    {
        return RasterStatus::InvalidState;
    }
    const RasterStatus armed = internal::GpuTimingRequested() == true ? backend::ArmPassTimings(shouldCollectStatistics)
                                                                      : RasterStatus::Unsupported;
    const RasterStatus completed = internal::ValidateDeviceReadiness(device);
    return completed == RasterStatus::Ready ? armed : completed;
}
RasterStatus GetGpuPassTimings(DeviceHandle device, GpuPassTimings& outTimings) noexcept
{
    const RasterStatus status = internal::ValidateDeviceReadiness(device);
    if (status == RasterStatus::InvalidHandle)
    {
        return status;
    }
    outTimings = {};
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    outTimings = internal::GpuTimingRequested() == true ? backend::PollPassTimings()
                                                        : GpuPassTimings{ .State = GpuTimingState::Unavailable };
    const RasterStatus completed = internal::ValidateDeviceReadiness(device);
    if (completed != RasterStatus::Ready)
    {
        outTimings = {};
    }
    return completed;
}
RasterStatus BeginGpuScope(DeviceHandle device, const GpuScopeDescription& scope) noexcept
{
    const RasterStatus status = internal::ValidateDeviceReadiness(device);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    if (internal::FrameOpen() == false)
    {
        return RasterStatus::InvalidState;
    }
    usize length = 0;
    while (length < GPU_SCOPE_NAME_BYTES && scope.Name[length] != '\0')
    {
        ++length;
    }
    GpuScopeDescription validated;
    if (MakeGpuScope(scope.Identity, {scope.Name.GetData(), length}, validated, scope.LogicalPassCount) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    return backend::BeginScope(validated);
}
RasterStatus EndGpuScope(DeviceHandle device) noexcept
{
    const RasterStatus status = internal::ValidateDeviceReadiness(device);
    return status == RasterStatus::Ready ? backend::EndScope() : status;
}
GpuScope::GpuScope(DeviceHandle device, const GpuScopeDescription& scope) noexcept : mDevice(device)
{
    if (BeginGpuScope(device, scope) == RasterStatus::Ready)
    {
        const internal::GpuScopePosition position = backend::GetScopePosition();
        mEpoch = position.Epoch;
        mDepth = position.Depth;
        mIsActive = true;
    }
}
GpuScope::~GpuScope() noexcept
{
    if (mIsActive == false || internal::ValidateDeviceReadiness(mDevice) != RasterStatus::Ready)
    {
        return;
    }
    // Submission, reset or an inner scope left open make this scope's native region not the
    // innermost one; closing anyway would end a region this instance does not own.
    const internal::GpuScopePosition position = backend::GetScopePosition();
    if (position.Epoch == mEpoch && position.Depth == mDepth)
    {
        static_cast<void>(EndGpuScope(mDevice));
    }
}
} // namespace ludus::graphics::rhi

#if LUDUS_TARGET_OS == LUDUS_OS_WEB
namespace ludus::graphics::rhi::backend
{
RasterStatus ArmPassTimings(bool) noexcept
{
    return RasterStatus::Unsupported;
}
GpuPassTimings PollPassTimings() noexcept
{
    return { .State = GpuTimingState::Unavailable };
}
RasterStatus BeginScope(const GpuScopeDescription&) noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus EndScope() noexcept
{
    return RasterStatus::Unsupported;
}
internal::GpuScopePosition GetScopePosition() noexcept
{
    return {};
}
void BeginPassLabel(const char*) noexcept {}
void EndPassLabel() noexcept {}
void ResetPassTimings() noexcept {}
} // namespace ludus::graphics::rhi::backend
#endif
