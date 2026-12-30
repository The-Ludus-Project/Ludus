#pragma once

#include <ludus/graphics/renderer/graph_transfer.hpp>

namespace ludus::graphics::renderer::internal
{
[[nodiscard]] bool HasSameBacking(const GraphTransferBinding& first, const GraphTransferBinding& second) noexcept;
[[nodiscard]] rhi::RasterStatus CheckBinding(const GraphExecutor& executor,
                                             const GraphResidentCopy& copy,
                                             const GraphTransferBinding& binding) noexcept;
} // namespace ludus::graphics::renderer::internal
