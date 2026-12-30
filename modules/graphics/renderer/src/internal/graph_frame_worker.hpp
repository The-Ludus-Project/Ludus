#pragma once

#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/graphics/renderer/graph_frame.hpp>

namespace ludus::graphics::renderer::internal
{
// One sealed job per CPU executor. Only the owner submits or collects. The job
// borrows slots until collection and never touches queue, runner or device state.
class GraphFrameWorker final
{
public:
    [[nodiscard]] bool Initialize() noexcept;
    [[nodiscard]] bool Submit(GraphHostKernel kernel, const GraphFramePass& pass) noexcept;
    [[nodiscard]] foundation::threading::JobOutcome Collect(bool shouldCancel,
                                                            GraphFrameInterval& outInterval) noexcept;

private:
    static foundation::threading::JobOutcome run(void* context) noexcept;

    GraphHostKernel mKernelOrNull = nullptr;
    GraphFramePass mPass{};
    GraphFrameInterval mInterval{};
    foundation::threading::JobHandle mHandle{};
    foundation::threading::JobGraph mJob;
    // Shutdown joins before the borrowed job context is destroyed.
    foundation::threading::JobSystem mSystem;
};
} // namespace ludus::graphics::renderer::internal
