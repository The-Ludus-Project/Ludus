#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::rhi::mobile
{
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

struct GraphicsEvent
{
    const char* Name;
    uint64 Window = 0;
    uint64 Swapchain = 0;
    const char* Detail = "";
    uint64 First = 0;
    uint64 Second = 0;
    uint64 Third = 0;
    uint64 Fourth = 0;
    foundation::int32 Status = 0;
    uint64 Host = 0;
};
using ReportGraphics = void (*)(const GraphicsEvent&) noexcept;

enum class RetirementSupport : foundation::uint8
{
    PresentFence,
    MissingInstanceExtensions,
    MissingDeviceExtension,
    MissingFeature
};

constexpr RetirementSupport
SelectRetirementSupport(bool hasInstanceExtensions, bool hasDeviceExtension, bool hasFeature) noexcept
{
    if (hasInstanceExtensions == false)
    {
        return RetirementSupport::MissingInstanceExtensions;
    }
    if (hasDeviceExtension == false)
    {
        return RetirementSupport::MissingDeviceExtension;
    }
    return hasFeature == true ? RetirementSupport::PresentFence : RetirementSupport::MissingFeature;
}

inline constexpr uint32 FIFO_BASELINE_IMAGES = 3;
inline constexpr uint32 FIFO_CONTROL_IMAGES = 2;

struct FifoImageLimits
{
    uint32 Minimum;
    uint32 Maximum;
};

constexpr uint32 SelectFifoImageCount(uint32 desired, FifoImageLimits limits) noexcept
{
    const uint32 requested = desired < limits.Minimum ? limits.Minimum : desired;
    return limits.Maximum != 0 && requested > limits.Maximum ? limits.Maximum : requested;
}
} // namespace ludus::graphics::rhi::mobile
