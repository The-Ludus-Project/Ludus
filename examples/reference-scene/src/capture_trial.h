#pragma once

#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::trial
{
/// Return a completed capture after extending its initial one-sample target.
/// Retain the snapshot until the reset and cancellation checks finish.
[[nodiscard]] bool RunCaptureTrial(graphics::renderer::Renderer& inoutRenderer,
                                   graphics::rhi::DeviceHandle device,
                                   graphics::rhi::SurfaceHandle surface,
                                   graphics::renderer::Snapshot snapshot,
                                   const graphics::renderer::ReferenceCaptureDescription& description,
                                   graphics::renderer::ReferenceTraversal traversal,
                                   graphics::renderer::ReferenceCapture& outCapture) noexcept;
} // namespace ludus::trial
