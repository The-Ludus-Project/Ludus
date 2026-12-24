#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "internal/render_graph_targets.h"
#include "internal/render_target_reader.h"

#include <QPointF>
#include <QString>

namespace ludus::editor
{
/// Reads one normalized position across a paused graph. Only one attachment owns staging at a time.
/// The preview holds the drawing generation unchanged until completion or Reset.
class GraphPixelReader final
{
public:
    void Begin(QPointF position);
    void Reset() noexcept;
    void Poll(graphics::rhi::DeviceHandle device,
              graphics::rhi::SurfaceHandle surface,
              const graphics::renderer::RenderGraph& graph,
              const RenderGraphTargetCatalogue& catalogue);
    [[nodiscard]] LUDUS_INLINE bool IsBusy() const noexcept
    {
        return mIndex >= 0;
    }
    [[nodiscard]] LUDUS_INLINE QString GetReport() const
    {
        return mReport;
    }

private:
    RenderTargetReader mReader;
    QPointF mPosition;
    qsizetype mIndex = -1;
    QString mReport;
};
} // namespace ludus::editor
