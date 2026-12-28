#pragma once

#include "../../shaders/renderer_gpu_preview_layout.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::graphics::renderer::internal
{
/// Contents of the kernel's failure summary (graphFailures), read back from a GPU job or a CPU dispatch.
using GraphFailureWords = foundation::StaticArray<foundation::uint32, LUDUS_GRAPH_FAILURE_WORDS>;
/// Decode the per-reason pixel counts and the checked LUSL line.
[[nodiscard]] RenderGraphRayFailures DecodeGraphFailures(const GraphFailureWords& words) noexcept;
} // namespace ludus::graphics::renderer::internal
