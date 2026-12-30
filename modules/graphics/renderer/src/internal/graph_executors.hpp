#pragma once

#include <ludus/graphics/renderer/graph_executors.hpp>

namespace ludus::graphics::renderer::internal
{
/// Pure predicate shared by admission and synthetic profile tests.
[[nodiscard]] GraphExclusion CheckGraphExecutor(const GraphRequirements& configuration,
                                                const GraphPassRequirements& pass,
                                                const GraphExecutor& executor) noexcept;
} // namespace ludus::graphics::renderer::internal
