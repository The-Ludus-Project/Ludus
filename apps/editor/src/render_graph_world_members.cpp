#include "internal/render_graph_world_members.h"

namespace ludus::editor
{
using namespace foundation;

QVector<uint64> RenderGraphWorldMembers::FindSourceIds(const QString& objectId) const
{
    QVector<uint64> identities;
    for (qsizetype i = 0; i < Objects.size(); ++i)
    {
        if (Objects[i].Id == objectId)
        {
            const uint64 sourceId = static_cast<uint64>(i) + 1;
            identities.append(sourceId);
        }
    }
    for (const PreviewAnalyticSurface& surface : AnalyticSurfaces)
    {
        if (surface.Id == objectId)
        {
            identities.append(surface.SourceId);
        }
    }
    return identities;
}
} // namespace ludus::editor
