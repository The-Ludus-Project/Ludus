#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

namespace regression
{
// Increase only the sample target on the frozen capture. Each completed prefix
// forces a real readback even between the GPU's normal readback intervals.
bool RecordPrefixes(ludus::graphics::renderer::Renderer& inoutRenderer,
                    ludus::graphics::renderer::Snapshot snapshot,
                    ludus::graphics::renderer::ReferenceCapture capture,
                    ludus::graphics::renderer::ReferenceCaptureDescription description,
                    ludus::graphics::rhi::DeviceHandle device,
                    ludus::graphics::rhi::SurfaceHandle surface,
                    ludus::foundation::uint64 timeoutSeconds,
                    ludus::foundation::filesystem::WriteDirectory& inoutDirectory) noexcept;
} // namespace regression
