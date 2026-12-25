#include "internal/render_scene.h"
#include "internal/wave_power.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>

#include <QPair>

namespace ludus::editor::wave_power
{
namespace
{
constexpr usize MAX_SCREEN_TRIANGLES = 128;
constexpr qsizetype MAX_EDGES = 64;
constexpr usize CORNERS = graphics::renderer::AREA_TRIANGLE_CORNERS;

struct Sheet final
{
    QString Name;
    float64 Depth = 0;
    QVector<math::Vector3d> Points;
};

bool ReadSheet(const RenderScene& scene, const PreviewObject& object, math::Vector3 lightWorld, Sheet& outSheet)
{
    if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size() ||
        (scene.Definition != nullptr && static_cast<usize>(object.Mesh) >= scene.Definition->Meshes.GetSize()) ||
        object.Surface < 0 || object.Surface >= scene.Surfaces.size() ||
        scene.Surfaces[object.Surface].Emission != math::Vector3{} ||
        scene.Surfaces[object.Surface].IsAlphaMasked == true)
    {
        return false;
    }
    const foundation::BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(scene, object.Mesh);
    const foundation::BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(scene, object.Mesh);
    if (indices.GetSize() == 0 || indices.GetSize() % CORNERS != 0 ||
        indices.GetSize() > MAX_SCREEN_TRIANGLES * CORNERS)
    {
        return false;
    }
    outSheet.Name = object.Name;
    for (uint32 vertex : indices)
    {
        if (vertex >= positions.GetSize())
            return false;
        const math::Vector3 pointWorld = math::TransformPoint(object.Transform, positions[vertex]);
        if (math::IsFinite(pointWorld) == false)
            return false;
        if (outSheet.Points.isEmpty() == true)
            outSheet.Depth = static_cast<float64>(pointWorld.Z);
        if (static_cast<float64>(pointWorld.Z) != outSheet.Depth)
            return false;
        outSheet.Points.append(math::Vector3d{static_cast<float64>(pointWorld.X) - static_cast<float64>(lightWorld.X),
                                              static_cast<float64>(pointWorld.Y) - static_cast<float64>(lightWorld.Y),
                                              0});
    }
    return true;
}

// Cut collinear segments at every endpoint before cancelling internal seams.
// The generated aperture has T junctions where the short bars meet the tall ones.
bool ExtractEdges(const Sheet& sheet, Screen& inoutScreen)
{
    QVector<Edge> sides;
    QVector<QPair<math::Vector3d, math::Vector3d>> diagonals;
    for (usize i = 0; i < static_cast<usize>(sheet.Points.size()); ++i)
    {
        const usize base = i - i % CORNERS;
        const math::Vector3d a = sheet.Points[static_cast<qsizetype>(i)];
        const math::Vector3d b = sheet.Points[static_cast<qsizetype>(base + (i + 1) % CORNERS)];
        const math::Vector3d c = sheet.Points[static_cast<qsizetype>(base + (i + 2) % CORNERS)];
        if (math::Cross(b - a, c - a).Z == 0)
            return false;
        if (a.X != b.X && a.Y != b.Y)
        {
            const QPair<math::Vector3d, math::Vector3d> diagonal = a.X < b.X ? qMakePair(a, b) : qMakePair(b, a);
            if (diagonals.removeOne(diagonal) == false)
                diagonals.append(diagonal);
            continue;
        }
        const bool isHorizontal = a.Y == b.Y;
        const float64 offset = isHorizontal ? a.Y : a.X;
        const float64 start = isHorizontal ? a.X : a.Y;
        const float64 end = isHorizontal ? b.X : b.Y;
        sides.append(Edge{offset,
                          math::Min(start, end),
                          math::Max(start, end),
                          (isHorizontal ? c.Y : c.X) > offset ? 1.0 : -1.0,
                          isHorizontal});
    }
    if (diagonals.isEmpty() == false)
        return false;
    while (sides.isEmpty() == false)
    {
        const Edge line = sides.last();
        QVector<Edge> group;
        QVector<float64> cuts;
        for (qsizetype i = sides.size(); i > 0; --i)
        {
            const Edge side = sides[i - 1];
            if (side.IsHorizontal != line.IsHorizontal || side.Offset != line.Offset)
                continue;
            group.append(side);
            sides.removeAt(i - 1);
            for (float64 endpoint : {side.Low, side.High})
            {
                qsizetype at = 0;
                while (at < cuts.size() && cuts[at] < endpoint)
                    ++at;
                if (at == cuts.size() || cuts[at] != endpoint)
                    cuts.insert(at, endpoint);
            }
        }
        bool canMerge = false;
        for (qsizetype i = 1; i < cuts.size(); ++i)
        {
            float64 face = 0;
            int32 count = 0;
            for (const Edge& side : group)
            {
                if (side.Low <= cuts[i - 1] && side.High >= cuts[i])
                {
                    face += side.Face;
                    ++count;
                }
            }
            if (count > 2 || math::Abs(face) > 1)
                return false;
            if (face == 0)
            {
                canMerge = false;
                continue;
            }
            if (canMerge == true && inoutScreen.Edges.last().Face == face)
            {
                inoutScreen.Edges.last().High = cuts[i];
            }
            else
            {
                inoutScreen.Edges.append(Edge{line.Offset, cuts[i - 1], cuts[i], face, line.IsHorizontal});
                canMerge = true;
            }
        }
    }
    return inoutScreen.Edges.isEmpty() == false && inoutScreen.Edges.size() <= MAX_EDGES;
}
} // namespace

QString ExtractScreen(const RenderScene& scene, Screen& outScreen)
{
    if (scene.AnalyticSurfaces.isEmpty() == false)
    {
        return QStringLiteral("Disable the analytic surface '%1'. This budget propagates light between meshes only.")
            .arg(scene.AnalyticSurfaces.constFirst().Name);
    }
    if (scene.DistanceFields.isEmpty() == false)
    {
        return QStringLiteral("Disable the distance field '%1'. This budget propagates light between meshes only.")
            .arg(scene.DistanceFields.constFirst().Name);
    }
    const graphics::renderer::DirectLight& light = scene.AuthoredLights.Lights[0];
    if (scene.AuthoredLights.Count != 1 || scene.AuthoredLights.Dropped != 0 ||
        light.Kind != graphics::renderer::LightKind::Point || light.Intensity <= 0 ||
        math::IsFinite(light.Intensity) == false || math::IsFinite(light.Color) == false ||
        light.Color == math::Vector3{} || math::IsFinite(light.Position) == false || scene.Luminaires.Count != 0 ||
        scene.Medium.IsPresent() == true || scene.Atmosphere.IsEnabled == true ||
        (scene.Definition != nullptr && scene.Definition->Environment.Rgb != math::Vector3{}))
    {
        return QStringLiteral("Use one enabled point light in free space. Disable other sources, the environment, "
                              "atmosphere and medium.");
    }
    Sheet first;
    Sheet second;
    if (scene.Objects.size() != 2 || ReadSheet(scene, scene.Objects[0], light.Position, first) == false ||
        ReadSheet(scene, scene.Objects[1], light.Position, second) == false)
    {
        return QStringLiteral("Use two non-emitting XY meshes with at most %1 triangles each, a screen and a sensor. "
                              "Remove alpha masks and check the mesh indices.")
            .arg(MAX_SCREEN_TRIANGLES);
    }
    const Sheet& mask = first.Depth > second.Depth ? first : second;
    Screen screen;
    screen.Name = mask.Name;
    screen.SourceHeight = static_cast<float64>(light.Position.Z) - mask.Depth;
    screen.WallDistance = math::Abs(first.Depth - second.Depth);
    if (screen.SourceHeight <= 0 || screen.WallDistance <= 0)
    {
        return QStringLiteral("Place the point light above the screen and the sensor below it along world Z.");
    }
    screen.Minimum = mask.Points.first();
    screen.Maximum = screen.Minimum;
    for (math::Vector3d point : mask.Points)
    {
        screen.Minimum.X = math::Min(screen.Minimum.X, point.X);
        screen.Minimum.Y = math::Min(screen.Minimum.Y, point.Y);
        screen.Maximum.X = math::Max(screen.Maximum.X, point.X);
        screen.Maximum.Y = math::Max(screen.Maximum.Y, point.Y);
    }
    if (ExtractEdges(mask, screen) == false)
    {
        return QStringLiteral("Use a flat PEC screen with axis-aligned openings and up to %1 boundary segments. Remove "
                              "overlapping or degenerate faces.")
            .arg(MAX_EDGES);
    }
    outScreen = foundation::Move(screen);
    return {};
}
} // namespace ludus::editor::wave_power
