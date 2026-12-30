#include "internal/viewport_analytic_surface.h"
#include "internal/render_scene.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QChar>
#include <QVector>

namespace ludus::editor
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace
{
constexpr usize CIRCLE_SEGMENTS = 48;
constexpr usize PLANE_CORNERS = 4;
constexpr StaticArray<math::Vector3, PLANE_CORNERS> PLANE_CORNERS_LOCAL{
    {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}}};
constexpr int32 READOUT_DECIMALS = 3;
constexpr int32 HEXADECIMAL = 16;
constexpr int32 IDENTITY_DIGITS = 16;

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// The camera position of a perspective view: clip (0, 0, 1, 0) is the one point every pixel's ray passes through.
bool TryGetCameraPosition(const ViewUnprojection& unprojection, math::Vector3d& outPositionWorld) noexcept
{
    const math::Vector4 position = unprojection.ClipToCameraOffset * math::Vector4{0, 0, 1, 0};
    const float32 magnitude = math::Length(math::Vector3{position.X, position.Y, position.Z});
    constexpr float32 PARALLEL_VIEW_TOLERANCE = 1e-6F;
    if (math::IsFinite(position) == false || math::Abs(position.W) <= PARALLEL_VIEW_TOLERANCE * magnitude ||
        position.W == 0)
    {
        return false;
    }
    outPositionWorld = Widen(unprojection.CameraWorld) +
                       Widen({position.X, position.Y, position.Z}) * (1.0 / static_cast<float64>(position.W));
    return true;
}

/// A component rounded for the readout, without the sign of a negative zero.
QString FormatComponent(float64 value)
{
    const QString text = QString::number(value, 'f', READOUT_DECIMALS);
    return text.toDouble() == 0 ? QString::number(0.0, 'f', READOUT_DECIMALS) : text;
}
} // namespace

bool TryPickAnalyticSurface(const RenderScene& scene,
                            const math::Ray3& rayWorld,
                            float64 maximumParameter,
                            const ViewUnprojection& unprojection,
                            AnalyticSurfacePick& outPick,
                            bool areAnalyticsShown,
                            bool areVoxelsShown,
                            bool areFieldsShown)
{
    const math::Vector3d originWorld = Widen(rayWorld.Origin);
    const math::Vector3d direction = Widen(rayWorld.Direction);
    const float64 length = math::Length(direction);
    if (length <= 0 || math::IsFinite(length) == false)
    {
        return false;
    }
    QVector<rr::AnalyticSurface> surfaces;
    surfaces.reserve(scene.AnalyticSurfaces.size());
    for (const PreviewAnalyticSurface& source : scene.AnalyticSurfaces)
    {
        rr::AnalyticSurface surface;
        surface.SourceId = source.SourceId;
        surface.Kind = source.Kind;
        surface.Mask = source.Mask;
        surface.ShapeToWorld = source.ShapeToWorld;
        surfaces.append(surface);
    }
    rr::AnalyticSurfaceHit hit;
    const bool hasAnalytic = areAnalyticsShown == true &&
                             rr::TryTraceAnalyticSurfaces({surfaces.constData(), static_cast<usize>(surfaces.size())},
                                                          originWorld,
                                                          direction * (1.0 / length),
                                                          0,
                                                          maximumParameter * length,
                                                          hit);
    AnalyticSurfacePick pick;
    if (hasAnalytic == true)
    {
        pick.Id = scene.AnalyticSurfaces[static_cast<qsizetype>(hit.Index)].Id;
    }
    if (areVoxelsShown == true && scene.Voxels.isEmpty() == false)
    {
        QVector<rr::VoxelInstance> grids;
        for (const PreviewVoxel& voxel : scene.Voxels)
        {
            grids.append(voxel.Instance);
        }
        const rr::VoxelQueryRay ray{originWorld,
                                    direction * (1.0 / length),
                                    0,
                                    hasAnalytic == true ? hit.DistanceWorld : maximumParameter * length};
        rr::VoxelInteraction cell;
        if (rr::TryTraceVoxels({grids.constData(), static_cast<usize>(grids.size())}, ray, cell) == true)
        {
            const PreviewVoxel& grid = scene.Voxels[static_cast<qsizetype>(cell.InstanceIndex)];
            if (hasAnalytic == false || cell.Hit.Distance < hit.DistanceWorld || grid.Instance.SourceId < hit.SourceId)
            {
                pick.Id = grid.Id;
                pick.Cell = cell.Hit;
                hit.SourceId = grid.Instance.SourceId;
                hit.PositionWorld = cell.PositionWorld;
                hit.NormalWorld = cell.NormalWorld;
                hit.DistanceWorld = cell.Hit.Distance;
            }
        }
    }
    if (areFieldsShown == true && scene.DistanceFields.isEmpty() == false)
    {
        QVector<rr::BoundedField> fields;
        fields.reserve(scene.DistanceFields.size());
        for (const PreviewField& source : scene.DistanceFields)
        {
            fields.append(source.Instance);
        }
        const bool hasOther = pick.Id.isEmpty() == false;
        const float64 otherDistanceWorld = hit.DistanceWorld;
        rr::BoundedFieldHit march;
        const rr::BoundedFieldStatus status =
            rr::TraceBoundedFields({fields.constData(), static_cast<usize>(fields.size())},
                                   {originWorld,
                                    direction * (1.0 / length),
                                    0,
                                    hasOther == true ? otherDistanceWorld : maximumParameter * length},
                                   march);
        const bool isNearest = hasOther == false || march.DistanceWorld < otherDistanceWorld ||
                               march.SourceId < hit.SourceId || status != rr::BoundedFieldStatus::Hit;
        if (status != rr::BoundedFieldStatus::Miss && isNearest == true)
        {
            pick = {};
            pick.Id = scene.DistanceFields[static_cast<qsizetype>(march.Index)].Id;
            pick.FieldStatus = status;
            pick.FieldSteps = march.Steps;
            hit.SourceId = march.SourceId;
            hit.PositionWorld = march.PositionWorld;
            hit.NormalWorld = march.NormalWorld;
            hit.DistanceWorld = march.DistanceWorld;
        }
    }
    if (pick.Id.isEmpty() == true)
    {
        return false;
    }
    pick.SourceId = hit.SourceId;
    pick.PositionWorld = hit.PositionWorld;
    pick.NormalWorld = hit.NormalWorld;
    pick.DistanceWorld = hit.DistanceWorld;
    math::Vector3d cameraWorld;
    if (TryGetCameraPosition(unprojection, cameraWorld) == true)
    {
        pick.DistanceWorld = math::Distance(hit.PositionWorld, cameraWorld);
    }
    outPick = foundation::Move(pick);
    return true;
}

QString FormatAnalyticSurfaceReadout(const AnalyticSurfacePick& pick)
{
    if (pick.Cell.IsHit == true)
    {
        using content::voxel::VoxelFace;
        constexpr usize FACE_COUNT = static_cast<usize>(VoxelFace::PositiveZ) + 1;
        constexpr StaticArray<const char*, FACE_COUNT> FACES{{"inside", "-X", "+X", "-Y", "+Y", "-Z", "+Z"}};
        const uint32 blockX = pick.Cell.CellX / content::voxel_format::BLOCK_EDGE_CELLS;
        const uint32 blockY = pick.Cell.CellY / content::voxel_format::BLOCK_EDGE_CELLS;
        const uint32 blockZ = pick.Cell.CellZ / content::voxel_format::BLOCK_EDGE_CELLS;
        const uint32 chunkX = pick.Cell.CellX / content::voxel_format::CHUNK_EDGE_CELLS;
        const uint32 chunkY = pick.Cell.CellY / content::voxel_format::CHUNK_EDGE_CELLS;
        const uint32 chunkZ = pick.Cell.CellZ / content::voxel_format::CHUNK_EDGE_CELLS;
        return QStringLiteral(
                   "Cell (%1, %2, %3) · block (%4, %5, %6) · chunk (%7, %8, %9) · face %10 · material %11 · %12 m")
            .arg(pick.Cell.CellX)
            .arg(pick.Cell.CellY)
            .arg(pick.Cell.CellZ)
            .arg(blockX)
            .arg(blockY)
            .arg(blockZ)
            .arg(chunkX)
            .arg(chunkY)
            .arg(chunkZ)
            .arg(QString::fromLatin1(FACES[static_cast<usize>(pick.Cell.EnteredFace)]))
            .arg(pick.Cell.Material)
            .arg(FormatComponent(pick.DistanceWorld));
    }
    const QString identity = QStringLiteral("%1").arg(pick.SourceId, IDENTITY_DIGITS, HEXADECIMAL, QLatin1Char('0'));
    if (pick.FieldStatus == rr::BoundedFieldStatus::StepBudget)
    {
        return QStringLiteral("March unfinished after %1 steps, clear to %2 m · raise Maximum steps · source %3")
            .arg(QString::number(pick.FieldSteps), FormatComponent(pick.DistanceWorld), identity);
    }
    if (pick.FieldStatus == rr::BoundedFieldStatus::DegenerateNormal)
    {
        return QStringLiteral("%1 m · no normal, the field is too thin here · raise Rounding · source %2")
            .arg(FormatComponent(pick.DistanceWorld), identity);
    }
    const QString steps = pick.FieldStatus == rr::BoundedFieldStatus::Hit
                              ? QStringLiteral(" · %1 steps").arg(pick.FieldSteps)
                              : QString();
    return QStringLiteral("%1 m · normal (%2, %3, %4)%5 · source %6")
        .arg(FormatComponent(pick.DistanceWorld),
             FormatComponent(pick.NormalWorld.X),
             FormatComponent(pick.NormalWorld.Y),
             FormatComponent(pick.NormalWorld.Z),
             steps,
             identity);
}

bool AppendFieldOutline(const rr::BoundedField& field,
                        const math::Affine3& fieldToWorld,
                        const math::Matrix4& worldToClip,
                        Array<SilhouetteSegment>& inoutSegments)
{
    const math::Matrix4 localToClip = worldToClip * math::ToMatrix4(fieldToWorld);
    const math::Vector3 extent = rr::GetBoundedFieldExtent(field);
    // Corner bits select the positive side of each axis; an edge joins two corners that differ in one bit.
    constexpr uint32 CORNERS = 8;
    const auto getCorner = [&](uint32 corner) {
        return localToClip * math::Vector4{(corner & 1U) != 0 ? extent.X : -extent.X,
                                           (corner & 2U) != 0 ? extent.Y : -extent.Y,
                                           (corner & (CORNERS / 2)) != 0 ? extent.Z : -extent.Z,
                                           1};
    };
    for (uint32 corner = 0; corner < CORNERS; ++corner)
    {
        for (uint32 axis = 1; axis < CORNERS; axis *= 2)
        {
            if ((corner & axis) == 0 && inoutSegments.TryAdd({getCorner(corner), getCorner(corner | axis)}) == false)
            {
                return false;
            }
        }
    }
    return true;
}

bool AppendAnalyticSurfaceOutline(rr::AnalyticSurfaceKind kind,
                                  const math::Affine3& shapeToWorld,
                                  const math::Matrix4& worldToClip,
                                  Array<SilhouetteSegment>& inoutSegments)
{
    const math::Matrix4 localToClip = worldToClip * math::ToMatrix4(shapeToWorld);
    const auto append = [&](math::Vector3 firstLocal, math::Vector3 secondLocal) {
        return inoutSegments.TryAdd({localToClip * math::Vector4{firstLocal.X, firstLocal.Y, firstLocal.Z, 1},
                                     localToClip * math::Vector4{secondLocal.X, secondLocal.Y, secondLocal.Z, 1}});
    };
    if (kind == rr::AnalyticSurfaceKind::Plane)
    {
        for (usize corner = 0; corner < PLANE_CORNERS; ++corner)
        {
            if (append(PLANE_CORNERS_LOCAL[corner], PLANE_CORNERS_LOCAL[(corner + 1) % PLANE_CORNERS]) == false)
            {
                return false;
            }
        }
        return append({0, 0, 0}, {0, 0, 1});
    }
    if (kind == rr::AnalyticSurfaceKind::HalfPlane)
    {
        // The first segment is also the edge-on pick target. Hatching and the arrow follow occupied X.
        constexpr float32 ARROW_BASE = 0.75F;
        constexpr float32 ARROW_HALF_WIDTH = 0.125F;
        return append({0, -SCREEN_EDGE_LOCAL, 0}, {0, SCREEN_EDGE_LOCAL, 0}) == true &&
               append({0, -1, 0}, {1, -1, 0}) == true && append({1, -1, 0}, {1, 1, 0}) == true &&
               append({1, 1, 0}, {0, 1, 0}) == true && append({0, 0, 0}, {0, 0, 1}) == true &&
               append({}, {1, 0, 0}) == true && append({1, 0, 0}, {ARROW_BASE, ARROW_HALF_WIDTH, 0}) == true &&
               append({1, 0, 0}, {ARROW_BASE, -ARROW_HALF_WIDTH, 0}) == true &&
               append({0, 0.5F, 0}, {0.5F, 1, 0}) == true && append({0.5F, -1, 0}, {1, -0.5F, 0}) == true;
    }
    math::Vector2 first{1, 0};
    for (usize segment = 1; segment <= CIRCLE_SEGMENTS; ++segment)
    {
        const float32 angle = 2 * math::kPiF * static_cast<float32>(segment) / static_cast<float32>(CIRCLE_SEGMENTS);
        const math::Vector2 second{math::Cos(angle), math::Sin(angle)};
        if (append({first.X, first.Y, 0}, {second.X, second.Y, 0}) == false ||
            append({first.X, 0, first.Y}, {second.X, 0, second.Y}) == false ||
            append({0, first.X, first.Y}, {0, second.X, second.Y}) == false)
        {
            return false;
        }
        first = second;
    }
    return true;
}

bool AppendPlanarMaskOutline(const rr::PlanarMask& mask,
                             const math::Affine3& shapeToWorld,
                             const math::Matrix4& worldToClip,
                             Array<SilhouetteSegment>& inoutSegments)
{
    const math::Matrix4 localToClip = worldToClip * math::ToMatrix4(shapeToWorld);
    const auto append = [&](math::Vector3 firstLocal, math::Vector3 secondLocal) {
        return inoutSegments.TryAdd({localToClip * math::Vector4{firstLocal.X, firstLocal.Y, firstLocal.Z, 1},
                                     localToClip * math::Vector4{secondLocal.X, secondLocal.Y, secondLocal.Z, 1}});
    };
    const content::scene_format::PlanarMaskBoundaries boundaries = content::scene_format::GetPlanarMaskBoundaries(mask);
    if (mask.SegmentCount != 0)
    {
        for (uint32 index = 0; index < mask.SegmentCount; ++index)
        {
            const content::scene_format::PlanarMaskSegment& side = mask.Segments[index];
            if (append({side.BeginU, side.BeginV, 0}, {side.EndU, side.EndV, 0}) == false)
            {
                return false;
            }
        }
        return true;
    }
    // The far and near sides of one opaque strip; its ends are edges of the mask or, for an outer strip, not drawn.
    const auto appendStrip = [&](float32 beginLocal, float32 endLocal) {
        return append({beginLocal, -1, 0}, {endLocal, -1, 0}) == true &&
               append({beginLocal, 1, 0}, {endLocal, 1, 0}) == true;
    };
    bool isOpen = boundaries.IsOpenBelow;
    for (uint32 index = 0; index < boundaries.Count; ++index)
    {
        const float32 boundaryLocal = boundaries.ValuesLocal[index];
        const float32 beginLocal = index == 0 ? boundaryLocal - 1 : boundaries.ValuesLocal[index - 1];
        if (append({boundaryLocal, -SCREEN_EDGE_LOCAL, 0}, {boundaryLocal, SCREEN_EDGE_LOCAL, 0}) == false ||
            (isOpen == false && appendStrip(beginLocal, boundaryLocal) == false))
        {
            return false;
        }
        isOpen = isOpen == false;
        if (index + 1 == boundaries.Count && isOpen == false && appendStrip(boundaryLocal, boundaryLocal + 1) == false)
        {
            return false;
        }
    }
    return append({0, 0, 0}, {0, 0, 1});
}

math::Aabb3 ComputePlanarMaskOutlineBounds(const rr::PlanarMask& mask, const math::Affine3& shapeToWorld) noexcept
{
    const content::scene_format::PlanarMaskBoundaries boundaries = content::scene_format::GetPlanarMaskBoundaries(mask);
    math::Aabb3 bounds = math::EmptyAabb3();
    for (uint32 index = 0; index < mask.SegmentCount; ++index)
    {
        const content::scene_format::PlanarMaskSegment& side = mask.Segments[index];
        const math::Vector3 pointWorld = math::TransformPoint(shapeToWorld, {side.BeginU, side.BeginV, 0});
        bounds = math::Merge(bounds, math::Aabb3{pointWorld, pointWorld});
    }
    for (uint32 index = 0; index < boundaries.Count; ++index)
    {
        // The outline's square, centred on each edge in turn.
        math::Affine3 edgeToWorld = shapeToWorld;
        edgeToWorld.Translation = math::TransformPoint(shapeToWorld, {boundaries.ValuesLocal[index], 0, 0});
        bounds = math::Merge(bounds, ComputePlaneOutlineBounds(edgeToWorld));
    }
    return bounds;
}

math::Aabb3 ComputePlaneOutlineBounds(const math::Affine3& shapeToWorld) noexcept
{
    math::Aabb3 bounds = math::EmptyAabb3();
    for (const math::Vector3& corner : PLANE_CORNERS_LOCAL)
    {
        const math::Vector3 cornerWorld = math::TransformPoint(shapeToWorld, corner);
        bounds.Min = {math::Min(bounds.Min.X, cornerWorld.X),
                      math::Min(bounds.Min.Y, cornerWorld.Y),
                      math::Min(bounds.Min.Z, cornerWorld.Z)};
        bounds.Max = {math::Max(bounds.Max.X, cornerWorld.X),
                      math::Max(bounds.Max.Y, cornerWorld.Y),
                      math::Max(bounds.Max.Z, cornerWorld.Z)};
    }
    return bounds;
}
} // namespace ludus::editor
