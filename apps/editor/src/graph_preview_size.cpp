#include "internal/graph_preview_size.h"

#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;

QSize FitGraphPreviewSize(QSize drawable, BorrowedView<const format::Resource> resources) noexcept
{
    if (drawable.isEmpty() == true || resources.IsValid() == false)
    {
        return drawable;
    }
    // Resolve through the runtime so fractional scales, ceiling and byte limits agree with Stage and Resize.
    const auto fits = [resources](QSize reference) {
        for (const format::Resource& resource : resources)
        {
            if (resource.Kind != format::Aspect::Buffer || resource.ViewNumerator == 0)
            {
                continue;
            }
            format::Resource resolved{};
            if (graphics::renderer::ResolveRenderGraphResource(resource,
                                                               static_cast<uint32>(reference.width()),
                                                               static_cast<uint32>(reference.height()),
                                                               resolved) ==
                graphics::rhi::RasterStatus::CapacityExceeded)
            {
                return false;
            }
        }
        return true;
    };
    if (fits(drawable) == true)
    {
        return drawable;
    }
    // Buffer capacity grows monotonically with the longer side. Keep at least one pixel on the shorter side.
    const auto scaled = [drawable](int32 side) {
        return drawable.scaled(side, side, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
    };
    int32 lower = 0;
    int32 upper = drawable.width() > drawable.height() ? drawable.width() : drawable.height();
    while (upper - lower > 1)
    {
        const int32 middle = lower + (upper - lower) / 2;
        if (fits(scaled(middle)) == true)
        {
            lower = middle;
        }
        else
        {
            upper = middle;
        }
    }
    // Even a single pixel may be too large at an authored supersampling scale. Preserve the original rejection.
    return lower == 0 ? drawable : scaled(lower);
}
} // namespace ludus::editor
