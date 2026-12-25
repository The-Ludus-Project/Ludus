#include "internal/render_graph_world_members.h"

#include "internal/world_terrain.h"

namespace ludus::editor
{
using namespace foundation;

QVector<uint64> RenderGraphWorldMembers::FindSourceIds(const QString& objectId) const
{
    QVector<uint64> identities;
    const QString water = GetTerrainWaterObjectId(objectId);
    for (qsizetype i = 0; i < Objects.size(); ++i)
    {
        if (Objects[i].Id == objectId || Objects[i].Id == water)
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
    for (const PreviewVoxel& voxel : Voxels)
    {
        if (voxel.Id == objectId)
        {
            identities.append(voxel.Instance.SourceId);
        }
    }
    for (const PreviewField& field : Fields)
    {
        if (field.Id == objectId)
        {
            identities.append(field.Instance.SourceId);
        }
    }
    return identities;
}
} // namespace ludus::editor
