#pragma once

#include "internal/render_scene.h"

#include <ludus/foundation/base/types.h>

#include <QString>
#include <QVector>

namespace ludus::editor
{
/// Named World members of one extraction. RenderGraph records only SourceIds, and an item's SourceId is its position
/// in the extraction, so each drawn or refused extraction keeps its own names. Copies share storage.
struct RenderGraphWorldMembers final
{
    QVector<PreviewObject> Objects;                   ///< Items; the SourceId of entry i is i + 1.
    QVector<PreviewAnalyticSurface> AnalyticSurfaces; ///< Analytic surfaces with their own SourceId.
    QVector<PreviewVoxel> Voxels;                     ///< Voxel grids with their Instance's SourceId.
    QVector<PreviewField> Fields;                     ///< Distance fields with their Instance's SourceId.

    /// SourceIds of every member that belongs to a World object, including a terrain's water, in extraction order;
    /// empty when it has none.
    [[nodiscard]] QVector<foundation::uint64> FindSourceIds(const QString& objectId) const;
};
} // namespace ludus::editor
