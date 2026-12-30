#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>

namespace preparation
{
// The installed SDK omits the renderer test target. Use its native cold GPU allowance for both paths.
inline constexpr ludus::foundation::uint64 TIMEOUT = 120 * ludus::foundation::time::NANOSECONDS_PER_SECOND;

struct Sample final
{
    ludus::graphics::renderer::RenderGraphExternalInput Publication;
    ludus::foundation::Array<ludus::foundation::uint8> Expected;
};

/// Keep both generations alive for the two consumer graphs after the producer has retired.
[[nodiscard]] bool Run(ludus::graphics::rhi::DeviceHandle device,
                       ludus::graphics::rhi::SurfaceHandle surface,
                       const ludus::runtime::render_script_staging::WorldRecordLayout& layout,
                       Sample& outCapture,
                       Sample& outReplacement) noexcept;
} // namespace preparation
