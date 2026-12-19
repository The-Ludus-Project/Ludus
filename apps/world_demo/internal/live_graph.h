#pragma once

#include "render_items.h"
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/runtime/shader_development/reload.hpp>

namespace ludus::world_demo
{
/// Delivery, current activation and the last successful presentation are independent.
struct LiveGraphReport final
{
    runtime::shader_development::ReloadReport Delivery;
    graphics::renderer::RenderGraphActivationReport Activation;
    uint64 PresentedGeneration = 0;
    uint64 PresentedSceneRevision = 0;
};

/// One native development graph. Owned only while opted in, on the device thread.
class LiveGraph final
{
public:
    [[nodiscard]] graphics::rhi::RasterStatus Initialize(graphics::rhi::DeviceHandle device,
                                                         foundation::BorrowedView<const char> directory) noexcept;
    /// Service the publication and advance activation before accepting this frame's extraction.
    void Service(uint64 revision, foundation::time::Timestamp now, uint32 width, uint32 height) noexcept;
    /// True when the graph can draw this frame. Otherwise use the ordinary viewport.
    [[nodiscard]] bool Update(const graphics::renderer::ViewDescription& view,
                              foundation::BorrowedView<const graphics::renderer::SceneItem> items) noexcept;
    [[nodiscard]] graphics::rhi::RasterStatus Present(graphics::rhi::SurfaceHandle surface,
                                                      graphics::rhi::SubmissionToken& outCompletion) noexcept;
    void RecordViewportPresentation() noexcept;
    [[nodiscard]] LUDUS_INLINE const LiveGraphReport& GetReport() const noexcept
    {
        return mReport;
    }

private:
    void recordActivation() noexcept;
    graphics::renderer::RenderGraphActivation mActivation;
    // Destruction drains the read worker before releasing the activation it borrows.
    runtime::shader_development::ReloadSession mReload;
    foundation::StaticArray<graphics::renderer::RenderGraphItem, MAX_RENDER_DRAWS> mItems;
    LiveGraphReport mReport;
    uint64 mRevision = 0;
    uint32 mWidth = 0;
    uint32 mHeight = 0;
    bool mHasDrawableSize = false;
    bool mCanUpdate = false;
};
} // namespace ludus::world_demo
