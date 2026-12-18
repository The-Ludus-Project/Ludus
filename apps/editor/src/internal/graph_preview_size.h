#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <QSize>

namespace ludus::editor
{
/// Largest proportional live preview reference whose view-relative ray buffers fit.
/// Empty drawables suspend rendering. Fixed resources and exact capture requests never scale.
[[nodiscard]] QSize
FitGraphPreviewSize(QSize drawable,
                    foundation::BorrowedView<const content::render_graph_format::Resource> resources) noexcept;
} // namespace ludus::editor
