#pragma once

#include <ludus/foundation/base/core.h>

#include <atomic>

namespace ludus::graphics::renderer::internal
{
/// Cooperative stop request for a long CPU scene build running on another thread. The thread that no longer wants
/// the result sets IsRequested; the builder reads it at coarse checkpoints and returns early, leaving a partial
/// result for its owner to discard.
struct ReferenceBuildStop final
{
    std::atomic<bool> IsRequested{false};
};
} // namespace ludus::graphics::renderer::internal
