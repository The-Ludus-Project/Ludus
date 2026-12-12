#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

#include <string_view>

namespace ludus::graphics::rhi::internal
{
enum class MetalEncoderState : foundation::uint8
{
    Unknown,
    Completed,
    Affected,
    Pending,
    Faulted,
};
inline constexpr foundation::usize MAX_METAL_ENCODER_RECORDS = 16;
inline constexpr foundation::usize METAL_ENCODER_RECORD_BYTES =
    GPU_SCOPE_NAME_BYTES + sizeof("Metal encoder '' state Completed (label truncated)");
struct MetalEncoderRecord final
{
    foundation::StaticString<METAL_ENCODER_RECORD_BYTES> Message;
    GpuDebugName Label;
};
[[nodiscard]] foundation::usize CountMetalEncoderRecords(foundation::usize available) noexcept;
[[nodiscard]] MetalEncoderRecord
FormatMetalEncoderRecord(MetalEncoderState state, std::string_view label, bool isNativeLabelTruncated) noexcept;
} // namespace ludus::graphics::rhi::internal
