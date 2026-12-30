#pragma once

#include <ludus/graphics/renderer/cpu_graph.hpp>

namespace ludus::graphics::renderer
{
/// Owner-thread adapter for the admitted host shader package and portable offscreen exports.
/// Use one instance per private capture. All selected device sessions retire with it.
class GraphCapturePlacement final
{
public:
    /// No devices or allocation for the existing single CPU path.
    GraphCapturePlacement() noexcept;
    /// Retire owned devices on the preparing thread.
    ~GraphCapturePlacement() noexcept;
    /// Device sessions have a single owner.
    GraphCapturePlacement(const GraphCapturePlacement&) = delete;
    /// Device sessions have a single owner.
    GraphCapturePlacement& operator=(const GraphCapturePlacement&) = delete;

    /// Inspect the checked descriptor from render_graph_controls.capture_request, before loading shaders.
    /// Empty input preserves the default CPU path. Returns a static repair on rejection.
    [[nodiscard]] const char* Prepare(foundation::BorrowedView<const foundation::uint8> description) noexcept;
    /// JSON assignment on success, borrowed for this object's lifetime.
    [[nodiscard]] foundation::BorrowedView<const foundation::uint8> GetReport() const noexcept;
    /// Name of a rejected pass, resource, pin or adapter when known.
    [[nodiscard]] foundation::BorrowedView<const char> GetSubject() const noexcept;
    /// Complete offscreen replicas and retire their readbacks before publishing the frame.
    /// Discard the private capture on failure. The previous displayed frame remains with the caller.
    [[nodiscard]] bool FinishExports(const CpuRenderGraph& graph,
                                     render_graph_cpu::CpuCancellation cancellation) noexcept;
    /// Read the assigned export or an inspected local texture after FinishExports succeeds.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus
    ReadOutput(const CpuRenderGraph& graph,
               foundation::uint32 resource,
               foundation::BorrowedView<foundation::uint8> outBytes) const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
