#pragma once

#include <ludus/foundation/base/types.h>

#include <QImage>
#include <QString>

class QWidget;
namespace ludus::editor
{
struct RenderScene;
struct TerrainAnalysis final
{
    QImage Heatmap;
    foundation::usize Steep = 0;
    foundation::usize Thin = 0;
    foundation::usize Conflicts = 0;
    foundation::usize Spikes = 0;
    foundation::usize Triangles = 0;
    foundation::float32 MaximumRise = 0;
    bool HasNormals = false;
};

/// Examine the selected mesh in local metres. A missing or malformed triangle stream leaves the report unchanged.
[[nodiscard]] bool AnalyzeTerrainMesh(const RenderScene& scene, const QString& id, TerrainAnalysis& outReport);
void ShowTerrainAnalysis(QWidget* parent, const RenderScene& scene, const QString& id);
} // namespace ludus::editor
