#include "internal/world_terrain_analysis.h"
#include "internal/render_scene.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QList>
#include <QMessageBox>
#include <QPixmap>
#include <QRect>
#include <QSize>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 MAP_SIZE = 480;
constexpr usize CORNERS = 3;
constexpr float32 STEEP_RISE_PER_METRE = 3;
constexpr float32 THIN_RATIO = 10;
constexpr QRgb BACKGROUND = 0xff161d25;
constexpr QRgb GENTLE = 0xff427570;
constexpr QRgb STEEP = 0xffffba50;
// Light enough to stand out from gentle ground with red-green colour blindness, where a deeper pink does not.
constexpr QRgb CONFLICT = 0xffff7ac0;
constexpr QRgb SPIKE = 0xff71ccff;

struct Neighborhood final
{
    bool CanPeak = true;
    bool CanPit = true;
    usize IncidentFaces = 0;
};

void ExamineNeighbor(Neighborhood& inoutVertex, math::Vector3 delta)
{
    const float32 threshold = STEEP_RISE_PER_METRE * math::Sqrt(delta.X * delta.X + delta.Z * delta.Z);
    inoutVertex.CanPeak = inoutVertex.CanPeak == true && delta.Y < -threshold;
    inoutVertex.CanPit = inoutVertex.CanPit == true && delta.Y > threshold;
}
} // namespace

bool AnalyzeTerrainMesh(const RenderScene& scene, const QString& id, TerrainAnalysis& outReport)
{
    int32 meshIndex = -1;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == id)
        {
            meshIndex = object.Mesh;
            break;
        }
    }
    if (meshIndex < 0 || meshIndex >= scene.Meshes.size() ||
        (scene.Definition != nullptr && static_cast<usize>(meshIndex) >= scene.Definition->Meshes.GetSize()))
    {
        return false;
    }
    const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(scene, meshIndex);
    const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(scene, meshIndex);
    if (indices.IsEmpty() == true || indices.GetSize() % CORNERS != 0 || positions.IsEmpty() == true)
    {
        return false;
    }
    BorrowedView<const math::Vector3> normals;
    if (scene.Definition != nullptr)
    {
        const resources::SceneMesh& mesh = scene.Definition->Meshes[static_cast<usize>(meshIndex)];
        normals = {mesh.Normals.GetData(), mesh.Normals.GetSize()};
    }
    else
    {
        const PreviewMesh& mesh = scene.Meshes[meshIndex];
        normals = {mesh.Normals.constData(), static_cast<usize>(mesh.Normals.size())};
    }
    TerrainAnalysis report;
    report.HasNormals = normals.GetSize() == positions.GetSize();
    report.Triangles = indices.GetSize() / CORNERS;
    math::Vector3 low = positions[0];
    math::Vector3 high = low;
    for (usize i = 0; i < positions.GetSize(); ++i)
    {
        const math::Vector3 pointMesh = positions[i];
        if (math::IsFinite(pointMesh) == false)
        {
            return false;
        }
        low.X = math::Min(low.X, pointMesh.X);
        low.Z = math::Min(low.Z, pointMesh.Z);
        high.X = math::Max(high.X, pointMesh.X);
        high.Z = math::Max(high.Z, pointMesh.Z);
    }
    const float64 extent = math::Max(static_cast<float64>(high.X) - static_cast<float64>(low.X),
                                     static_cast<float64>(high.Z) - static_cast<float64>(low.Z));
    if (extent <= 0)
    {
        return false;
    }
    report.Heatmap = QImage(MAP_SIZE, MAP_SIZE, QImage::Format_RGB32);
    if (report.Heatmap.isNull() == true)
    {
        return false;
    }
    report.Heatmap.fill(BACKGROUND);
    // A mark covers the vertex spacing of a grid with as many samples along X as along Z, rounded up so that
    // neighbouring marks meet.
    const float64 cells = math::Max(math::Sqrt(static_cast<float64>(positions.GetSize())) - 1, 1.0);
    const auto getMarkSize = [&](float64 sideMesh) {
        return static_cast<int32>(sideMesh / extent * (MAP_SIZE / cells)) + 2;
    };
    const QSize markSize(getMarkSize(static_cast<float64>(high.X) - static_cast<float64>(low.X)),
                         getMarkSize(static_cast<float64>(high.Z) - static_cast<float64>(low.Z)));
    const auto mark = [&](math::Vector3 pointMesh, QRgb colour) {
        const int32 x = static_cast<int32>((static_cast<float64>(pointMesh.X) - static_cast<float64>(low.X)) / extent *
                                           (MAP_SIZE - 1));
        const int32 z = static_cast<int32>((static_cast<float64>(pointMesh.Z) - static_cast<float64>(low.Z)) / extent *
                                           (MAP_SIZE - 1));
        const QRect covered = QRect(QPoint(x - (markSize.width() / 2), z - (markSize.height() / 2)), markSize)
                                  .intersected(report.Heatmap.rect());
        for (int32 row = covered.top(); row <= covered.bottom(); ++row)
        {
            for (int32 column = covered.left(); column <= covered.right(); ++column)
            {
                const QRgb previous = report.Heatmap.pixel(column, row);
                if (previous == BACKGROUND || previous == GENTLE || colour == CONFLICT || colour == SPIKE)
                {
                    report.Heatmap.setPixel(column, row, colour);
                }
            }
        }
    };
    QList<Neighborhood> neighbors(static_cast<qsizetype>(positions.GetSize()));
    for (usize first = 0; first < indices.GetSize(); first += CORNERS)
    {
        const uint32 a = indices[first];
        const uint32 b = indices[first + 1];
        const uint32 c = indices[first + 2];
        if (math::Max(a, math::Max(b, c)) >= positions.GetSize())
        {
            return false;
        }
        const math::Vector3 face = math::Cross(positions[b] - positions[a], positions[c] - positions[a]);
        const bool hasConflict =
            report.HasNormals == true &&
            (math::Dot(face, normals[a]) <= 0 || math::Dot(face, normals[b]) <= 0 || math::Dot(face, normals[c]) <= 0);
        const bool isSteep = math::Length(math::Vector2{face.X, face.Z}) > STEEP_RISE_PER_METRE * math::Abs(face.Y);
        float32 longestSquared = 0;
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            const uint32 vertex = indices[first + corner];
            const math::Vector3 delta = positions[indices[first + (corner + 1) % CORNERS]] - positions[vertex];
            Neighborhood& neighborhood = neighbors[vertex];
            ++neighborhood.IncidentFaces;
            ExamineNeighbor(neighborhood, delta);
            ExamineNeighbor(neighborhood, positions[indices[first + (corner + 2) % CORNERS]] - positions[vertex]);
            longestSquared = math::Max(longestSquared, math::Dot(delta, delta));
            report.MaximumRise = math::Max(report.MaximumRise, math::Abs(delta.Y));
            mark(positions[vertex], hasConflict == true ? CONFLICT : isSteep == true ? STEEP : GENTLE);
        }
        // Longest edge divided by its opposite altitude.
        if (longestSquared > THIN_RATIO * math::Length(face))
        {
            ++report.Thin;
        }
        if (isSteep == true)
        {
            ++report.Steep;
        }
        if (hasConflict == true)
        {
            ++report.Conflicts;
        }
    }
    for (qsizetype i = 0; i < neighbors.size(); ++i)
    {
        const Neighborhood& vertex = neighbors[i];
        if (vertex.IncidentFaces >= CORNERS && (vertex.CanPeak == true || vertex.CanPit == true))
        {
            ++report.Spikes;
            mark(positions[static_cast<usize>(i)], SPIKE);
        }
    }
    outReport = Move(report);
    return true;
}

void ShowTerrainAnalysis(QWidget* parent, const RenderScene& scene, const QString& id)
{
    TerrainAnalysis report;
    if (AnalyzeTerrainMesh(scene, id, report) == false)
    {
        QMessageBox::information(parent,
                                 QStringLiteral("Terrain analysis"),
                                 QStringLiteral("Select a visible terrain or imported triangle mesh with an XZ "
                                                "footprint and retry after the preview loads."));
        return;
    }
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Terrain analysis"));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QLabel* map = new QLabel(&dialog);
    map->setPixmap(QPixmap::fromImage(report.Heatmap));
    layout->addWidget(map);
    QLabel* summary =
        new QLabel(QStringLiteral("Source mesh · %1 triangles · largest edge rise %2 m\n"
                                  "Amber   %3 slopes above %4 m/m\n"
                                  "Blue   %5 possible spikes or pits\n"
                                  "Pink   %6 faces with opposing normals\n"
                                  "%7 thin triangles (aspect above %8)\n"
                                  "Local X runs right and Z runs down. Review steep areas before sculpting.")
                       .arg(report.Triangles)
                       .arg(static_cast<float64>(report.MaximumRise), 0, 'f', 2)
                       .arg(report.Steep)
                       .arg(static_cast<float64>(STEEP_RISE_PER_METRE))
                       .arg(report.Spikes)
                       .arg(report.HasNormals == true ? QString::number(report.Conflicts)
                                                      : QStringLiteral("No source normals to check for"))
                       .arg(report.Thin)
                       .arg(static_cast<float64>(THIN_RATIO)),
                   &dialog);
    summary->setWordWrap(true);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(summary);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}
} // namespace ludus::editor
