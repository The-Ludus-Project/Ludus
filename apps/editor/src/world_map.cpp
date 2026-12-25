// World Map data (WB01): features, named areas, picking, scale and the bounded ground summary.
// See docs/architecture/world-building.md#map-and-landforms.

#include "internal/world_map.h"

#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_landforms.h"
#include "internal/world_visibility.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QHash>
#include <QJsonArray>
#include <QLocale>
#include <QSet>

#include <limits>

namespace ludus::editor
{
using namespace foundation;

namespace
{
const QString COMPONENTS_MEMBER = QStringLiteral("components");
const QString TRANSFORM_COMPONENT = QStringLiteral("transform");
const QString PLAYER_COMPONENT = QStringLiteral("firstPersonPlayer");
const QString LIGHT_COMPONENT = QStringLiteral("light");
const QString LUMINAIRE_COMPONENT = QStringLiteral("luminaire");
const QString AREA_ID = QStringLiteral("id");
const QString AREA_NAME = QStringLiteral("name");
const QString AREA_MINIMUM_X = QStringLiteral("minimumX");
const QString AREA_MINIMUM_Z = QStringLiteral("minimumZ");
const QString AREA_MAXIMUM_X = QStringLiteral("maximumX");
const QString AREA_MAXIMUM_Z = QStringLiteral("maximumZ");

/// Tolerance on the rotation quaternion's unit length when a Transform becomes an affine matrix.
constexpr float32 ROTATION_UNIT_TOLERANCE = 1.0e-3F;
/// Steps of the round scale bar lengths within each power of ten.
constexpr usize SCALE_BAR_STEP_COUNT = 3;
constexpr StaticArray<float64, SCALE_BAR_STEP_COUNT> SCALE_BAR_STEPS{1, 2, 5}; // ludus-style: magic-number 1-2-5 series
/// Decades tried around the estimated power of ten: below, at and above it.
constexpr int32 SCALE_BAR_DECADES = 3;
/// Significant digits of a labelled length in metres or kilometres, and in centimetres.
constexpr int32 LENGTH_SIGNIFICANT_DIGITS = 4;
constexpr int32 CENTIMETRE_SIGNIFICANT_DIGITS = 3;
/// Components of a placement position (x, y, z) and the index of z.
constexpr qsizetype POSITION_COMPONENT_COUNT = 3;
constexpr qsizetype POSITION_Z = 2;
/// Base of the scale bar's powers.
constexpr float64 SCALE_BAR_BASE = 10;
constexpr float64 METRES_PER_KILOMETRE = 1000;
constexpr float64 CENTIMETRES_PER_METRE = 100;
/// Smallest scale bar the map labels, in metres.
constexpr float64 MINIMUM_SCALE_BAR_METRES = 0.01;
/// Triangles rasterized between cancellation polls.
constexpr usize TRIANGLES_PER_POLL = 4096;
/// Indices of one triangle in a mesh's index list.
constexpr qsizetype INDICES_PER_TRIANGLE = 3;
/// Corners of a plan rectangle.
constexpr usize RECTANGLE_CORNER_COUNT = 4;

[[nodiscard]] bool IsCancelled(const QAtomicInt* cancelOrNull) noexcept
{
    return cancelOrNull != nullptr && cancelOrNull->loadRelaxed() != 0;
}

/// The Transform component's numeric value, or `fallback` when it is absent.
[[nodiscard]] float32 ReadTransformValue(const QJsonObject& transform, const QString& key, float64 fallback)
{
    return static_cast<float32>(transform.value(key).toDouble(fallback));
}

/// Terrain-local to World of a built-in Transform: translation, rotation Rz·Ry·Rx in degrees and scale, as the
/// viewport extraction composes it.
[[nodiscard]] bool TryMakeTransformToWorld(const QJsonObject& transform, math::Affine3& outLocalToWorld)
{
    math::TransformTRS trs;
    trs.Translation = {ReadTransformValue(transform, QStringLiteral("x"), 0),
                       ReadTransformValue(transform, QStringLiteral("y"), 0),
                       ReadTransformValue(transform, QStringLiteral("z"), 0)};
    trs.Scale = {ReadTransformValue(transform, QStringLiteral("sx"), 1),
                 ReadTransformValue(transform, QStringLiteral("sy"), 1),
                 ReadTransformValue(transform, QStringLiteral("sz"), 1)};
    math::Quaternion rotationX;
    math::Quaternion rotationY;
    math::Quaternion rotationZ;
    if (math::IsFinite(trs.Translation) == false || trs.Scale.X <= 0 || trs.Scale.Y <= 0 || trs.Scale.Z <= 0 ||
        math::TryFromAxisAngle({1, 0, 0},
                               math::DegreesToRadians(ReadTransformValue(transform, QStringLiteral("rx"), 0)),
                               rotationX) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 1, 0},
                               math::DegreesToRadians(ReadTransformValue(transform, QStringLiteral("ry"), 0)),
                               rotationY) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 0, 1},
                               math::DegreesToRadians(ReadTransformValue(transform, QStringLiteral("rz"), 0)),
                               rotationZ) != math::MathStatus::Success ||
        math::TryNormalize(rotationZ * rotationY * rotationX, trs.Rotation) != math::MathStatus::Success)
    {
        return false;
    }
    return math::TryToAffine3(trs, ROTATION_UNIT_TOLERANCE, outLocalToWorld) == math::MathStatus::Success;
}

/// Plan polylines of a terrain recipe's landform guides under its Transform; empty when it has none or they cannot be
/// read, which the Terrain panel reports.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the terrain recipe, then its Transform component values.
[[nodiscard]] QList<QList<QPointF>> MakeTerrainGuides(const QJsonObject& recipe, const QJsonObject& transform)
{
    TerrainLandformSettings settings;
    QString error;
    math::Affine3 localToWorld;
    if (ReadTerrainLandforms(recipe, settings, error) == false ||
        TryMakeTransformToWorld(transform, localToWorld) == false)
    {
        return {};
    }
    QList<QList<QPointF>> guidesPlan;
    for (const TerrainLandform& guide : settings.Guides)
    {
        QList<QPointF> guidePlan;
        for (const math::Vector2 pointLocal : guide.PointsMesh)
        {
            const math::Vector3 pointWorld = math::TransformPoint(localToWorld, {pointLocal.X, 0, pointLocal.Y});
            guidePlan.append(QPointF(static_cast<float64>(pointWorld.X), static_cast<float64>(pointWorld.Z)));
        }
        if (content::terrain::IsTerrainLandformOutline(guide.Kind) == true)
        {
            guidePlan.append(guidePlan.first());
        }
        guidesPlan.append(guidePlan);
    }
    return guidesPlan;
}

/// Plan footprint of a terrain recipe's local extent, centred on its origin, under its Transform.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the terrain recipe, then its Transform component values.
[[nodiscard]] QRectF MakeTerrainFootprint(const QJsonObject& recipe, const QJsonObject& transform)
{
    math::Affine3 localToWorld;
    const float64 halfWidth = recipe.value(QStringLiteral("width")).toDouble() * 0.5;
    const float64 halfDepth = recipe.value(QStringLiteral("depth")).toDouble() * 0.5;
    if (halfWidth <= 0 || halfDepth <= 0 || TryMakeTransformToWorld(transform, localToWorld) == false)
    {
        return {};
    }
    const StaticArray<math::Vector3, RECTANGLE_CORNER_COUNT> cornersLocal{
        math::Vector3{static_cast<float32>(-halfWidth), 0, static_cast<float32>(-halfDepth)},
        math::Vector3{static_cast<float32>(halfWidth), 0, static_cast<float32>(-halfDepth)},
        math::Vector3{static_cast<float32>(-halfWidth), 0, static_cast<float32>(halfDepth)},
        math::Vector3{static_cast<float32>(halfWidth), 0, static_cast<float32>(halfDepth)},
    };
    WorldMapBounds footprint;
    for (const math::Vector3& cornerLocal : cornersLocal)
    {
        const math::Vector3 cornerWorld = math::TransformPoint(localToWorld, cornerLocal);
        footprint.Include(QPointF(static_cast<float64>(cornerWorld.X), static_cast<float64>(cornerWorld.Z)));
    }
    return footprint.BoundsPlan;
}

[[nodiscard]] bool TryReadPlanPosition(const QJsonObject& values,
                                       const QString& xProperty,
                                       const QString& zProperty,
                                       QPointF& outPositionPlan)
{
    const QJsonValue x = values.value(xProperty);
    const QJsonValue z = values.value(zProperty);
    if (x.isDouble() == false || z.isDouble() == false || math::IsFinite(x.toDouble()) == false ||
        math::IsFinite(z.toDouble()) == false)
    {
        return false;
    }
    outPositionPlan = QPointF(x.toDouble(), z.toDouble());
    return true;
}

/// Corners of a box.
constexpr usize BOX_CORNER_COUNT = 8;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an entity's components, then a scene binding descriptor.
[[nodiscard]] bool IsAttached(const QJsonObject& components, const QJsonObject& binding)
{
    const QString component = binding.value(QStringLiteral("component")).toString();
    return component.isEmpty() == false && components.contains(component) == true;
}

[[nodiscard]] WorldMapLayer ClassifyEntity(const QJsonObject& entity, const RenderScene* sceneOrNull, bool isBuiltIn)
{
    const QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
    if (isBuiltIn == true && components.contains(GetTerrainComponentId()) == true)
    {
        return WorldMapLayer::Terrain;
    }
    if (isBuiltIn == true && components.contains(PLAYER_COMPONENT) == true)
    {
        return WorldMapLayer::Players;
    }
    const bool isBuiltInLight =
        isBuiltIn == true && (components.contains(LIGHT_COMPONENT) == true || components.contains(LUMINAIRE_COMPONENT));
    const bool isBoundLight = sceneOrNull != nullptr && (IsAttached(components, sceneOrNull->LightBinding) == true ||
                                                         IsAttached(components, sceneOrNull->LuminaireBinding) == true);
    if (isBuiltInLight == true || isBoundLight == true)
    {
        return WorldMapLayer::Lights;
    }
    const QJsonObject renderableBinding = sceneOrNull != nullptr ? sceneOrNull->RenderableBinding : QJsonObject{};
    const bool isAnalyticSurface =
        (isBuiltIn == true && components.contains(GetAnalyticSurfaceComponentId()) == true) ||
        (sceneOrNull != nullptr && IsAttached(components, sceneOrNull->AnalyticSurfaceBinding) == true);
    if (isAnalyticSurface == true ||
        ReadWorldRenderable(entity, renderableBinding).Source != WorldRenderableSource::None)
    {
        return WorldMapLayer::Objects;
    }
    return WorldMapLayer::Other;
}

[[nodiscard]] bool IsAreaRecordValid(const QJsonObject& record)
{
    const QStringList members{AREA_ID, AREA_NAME, AREA_MINIMUM_X, AREA_MINIMUM_Z, AREA_MAXIMUM_X, AREA_MAXIMUM_Z};
    if (record.size() != members.size())
    {
        return false;
    }
    for (const QString& member : members)
    {
        if (record.contains(member) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsUuidText(const QString& text)
{
    const QByteArray bytes = text.toLatin1();
    identity::Uuid value;
    if (text.size() != static_cast<qsizetype>(identity::UUID_TEXT_LENGTH) ||
        identity::TryParseUuid(bytes.constData(),
                               static_cast<usize>(bytes.size()),
                               identity::UuidPolicy::RequireVersion4,
                               value) != identity::UuidStatus::Success)
    {
        return false;
    }
    // Only the canonical lowercase spelling, so one area has one saved ID.
    return text == text.toLower();
}

/// Twice the signed area of the plan triangle (a, b, c); positive when counter-clockwise in X/Z.
[[nodiscard]] float64 ComputeEdge(float64 ax, float64 az, float64 bx, float64 bz, float64 cx, float64 cz) noexcept
{
    return (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
}

struct SummaryGrid final
{
    float64 OriginX = 0;
    float64 OriginZ = 0;
    float64 StepX = 0;
    float64 StepZ = 0;
    int32 Columns = 0;
    int32 Rows = 0;
};

/// A triangle vertex widened to float64, so the rasterizer's arithmetic stays in double precision.
struct WideVertex final
{
    float64 X = 0;
    float64 Y = 0;
    float64 Z = 0;
};

[[nodiscard]] WideVertex Widen(math::Vector3 positionWorld) noexcept
{
    return
    {
        .X = static_cast<float64>(positionWorld.X),
        .Y = static_cast<float64>(positionWorld.Y),
        .Z = static_cast<float64>(positionWorld.Z),
    };
}

/// Rasterize one world-space triangle from above into the grid's sample centres, keeping the highest surface.
void RasterizeTriangle(const SummaryGrid& grid,
                       math::Vector3 aWorld,
                       math::Vector3 bWorld,
                       math::Vector3 cWorld,
                       QVector<float32>& inoutHeights)
{
    const WideVertex a = Widen(aWorld);
    const WideVertex b = Widen(bWorld);
    const WideVertex c = Widen(cWorld);
    const float64 area = ComputeEdge(a.X, a.Z, b.X, b.Z, c.X, c.Z);
    if (area == 0 || math::IsFinite(area) == false)
    {
        return;
    }
    const float64 minimumX = math::Min(math::Min(a.X, b.X), c.X);
    const float64 maximumX = math::Max(math::Max(a.X, b.X), c.X);
    const float64 minimumZ = math::Min(math::Min(a.Z, b.Z), c.Z);
    const float64 maximumZ = math::Max(math::Max(a.Z, b.Z), c.Z);
    // Sample centres lie at origin + (index + 0.5) · step.
    const int32 firstColumn =
        math::Max(0, static_cast<int32>(math::Ceil((minimumX - grid.OriginX) / grid.StepX - 0.5)));
    const int32 lastColumn =
        math::Min(grid.Columns - 1, static_cast<int32>(math::Floor((maximumX - grid.OriginX) / grid.StepX - 0.5)));
    const int32 firstRow = math::Max(0, static_cast<int32>(math::Ceil((minimumZ - grid.OriginZ) / grid.StepZ - 0.5)));
    const int32 lastRow =
        math::Min(grid.Rows - 1, static_cast<int32>(math::Floor((maximumZ - grid.OriginZ) / grid.StepZ - 0.5)));
    for (int32 row = firstRow; row <= lastRow; ++row)
    {
        const float64 z = grid.OriginZ + (static_cast<float64>(row) + 0.5) * grid.StepZ;
        for (int32 column = firstColumn; column <= lastColumn; ++column)
        {
            const float64 x = grid.OriginX + (static_cast<float64>(column) + 0.5) * grid.StepX;
            const float64 weightA = ComputeEdge(b.X, b.Z, c.X, c.Z, x, z) / area;
            const float64 weightB = ComputeEdge(c.X, c.Z, a.X, a.Z, x, z) / area;
            const float64 weightC = 1 - weightA - weightB;
            if (weightA < 0 || weightB < 0 || weightC < 0)
            {
                continue;
            }
            const float32 height = static_cast<float32>(weightA * a.Y + weightB * b.Y + weightC * c.Y);
            float32& sample = inoutHeights[static_cast<qsizetype>(row) * grid.Columns + column];
            if (math::IsNaN(sample) == true || height > sample)
            {
                sample = height;
            }
        }
    }
}
} // namespace

void WorldMapBounds::Include(QPointF pointPlan) noexcept
{
    Include(QRectF(pointPlan, QSizeF(0, 0)));
}

void WorldMapBounds::Include(const QRectF& boundsPlan) noexcept
{
    const QRectF bounds = boundsPlan.normalized();
    if (HasContent == false)
    {
        HasContent = true;
        BoundsPlan = bounds;
        return;
    }
    BoundsPlan =
        QRectF(QPointF(math::Min(BoundsPlan.left(), bounds.left()), math::Min(BoundsPlan.top(), bounds.top())),
               QPointF(math::Max(BoundsPlan.right(), bounds.right()), math::Max(BoundsPlan.bottom(), bounds.bottom())));
}

WorldMapLayerVisibility MakeAllWorldMapLayersVisible() noexcept
{
    WorldMapLayerVisibility layers{};
    layers.Fill(true);
    return layers;
}

QString GetWorldMapLayerName(WorldMapLayer layer)
{
    switch (layer)
    {
        case WorldMapLayer::Ground:
            return QStringLiteral("Ground heights");
        case WorldMapLayer::Terrain:
            return QStringLiteral("Terrain");
        case WorldMapLayer::Objects:
            return QStringLiteral("Objects");
        case WorldMapLayer::Lights:
            return QStringLiteral("Lights");
        case WorldMapLayer::Players:
            return QStringLiteral("Players");
        case WorldMapLayer::Other:
            return QStringLiteral("Other");
        case WorldMapLayer::Areas:
            return QStringLiteral("Areas");
    }
    return {};
}

QString GetWorldMapLayerKey(WorldMapLayer layer)
{
    switch (layer)
    {
        case WorldMapLayer::Ground:
            return QStringLiteral("ground");
        case WorldMapLayer::Terrain:
            return QStringLiteral("terrain");
        case WorldMapLayer::Objects:
            return QStringLiteral("objects");
        case WorldMapLayer::Lights:
            return QStringLiteral("lights");
        case WorldMapLayer::Players:
            return QStringLiteral("players");
        case WorldMapLayer::Other:
            return QStringLiteral("other");
        case WorldMapLayer::Areas:
            return QStringLiteral("areas");
    }
    return {};
}

QHash<QString, QRectF> CollectWorldMapSceneFootprints(const RenderScene& scene)
{
    QHash<QString, QRectF> footprints;
    QVector<math::Aabb3> meshBounds(scene.Meshes.size(), math::EmptyAabb3());
    QVector<bool> isMeshMeasured(scene.Meshes.size(), false);
    QVector<bool> isMeshValid(scene.Meshes.size(), false);
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Mesh < 0 || object.Mesh >= scene.Meshes.size() || object.Id.isEmpty() == true)
        {
            continue;
        }
        if (isMeshMeasured[object.Mesh] == false)
        {
            isMeshMeasured[object.Mesh] = true;
            const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(scene, object.Mesh);
            math::Aabb3 bounds = math::EmptyAabb3();
            bool isValid = positions.GetSize() != 0;
            for (usize i = 0; i < positions.GetSize(); ++i)
            {
                const math::Vector3 positionMesh = positions[i];
                isValid = isValid == true && math::IsFinite(positionMesh) == true;
                bounds.Min = {math::Min(bounds.Min.X, positionMesh.X),
                              math::Min(bounds.Min.Y, positionMesh.Y),
                              math::Min(bounds.Min.Z, positionMesh.Z)};
                bounds.Max = {math::Max(bounds.Max.X, positionMesh.X),
                              math::Max(bounds.Max.Y, positionMesh.Y),
                              math::Max(bounds.Max.Z, positionMesh.Z)};
            }
            meshBounds[object.Mesh] = bounds;
            isMeshValid[object.Mesh] = isValid;
        }
        if (isMeshValid[object.Mesh] == false)
        {
            continue;
        }
        const math::Aabb3& boundsMesh = meshBounds[object.Mesh];
        WorldMapBounds footprint;
        bool isFinite = true;
        for (usize corner = 0; corner < BOX_CORNER_COUNT; ++corner)
        {
            const math::Vector3 cornerMesh{(corner & 1U) != 0 ? boundsMesh.Max.X : boundsMesh.Min.X,
                                           (corner & 2U) != 0 ? boundsMesh.Max.Y : boundsMesh.Min.Y,
                                           (corner & 4U) != 0 ? boundsMesh.Max.Z : boundsMesh.Min.Z};
            const math::Vector3 cornerWorld = math::TransformPoint(object.Transform, cornerMesh);
            isFinite = isFinite == true && math::IsFinite(cornerWorld) == true;
            footprint.Include(QPointF(static_cast<float64>(cornerWorld.X), static_cast<float64>(cornerWorld.Z)));
        }
        if (isFinite == false)
        {
            continue;
        }
        // Instances of one entity (an imported object with several meshes) share its footprint.
        QHash<QString, QRectF>::iterator existing = footprints.find(object.Id);
        if (existing == footprints.end())
        {
            footprints.insert(object.Id, footprint.BoundsPlan);
            continue;
        }
        WorldMapBounds united{ .HasContent = true, .BoundsPlan = existing.value() };
        united.Include(footprint.BoundsPlan);
        existing.value() = united.BoundsPlan;
    }
    return footprints;
}

QList<WorldMapFeature> CollectWorldMapFeatures(const WorldDocument& world,
                                               const QJsonObject& transformBinding,
                                               const RenderScene* sceneOrNull,
                                               const QHash<QString, QRectF>& sceneFootprints)
{
    QList<WorldMapFeature> features;
    if (world.Loaded() == false)
    {
        return features;
    }
    const bool isBuiltIn = IsBuiltInWorld(world);
    QString transformComponent = transformBinding.value(QStringLiteral("component")).toString();
    QString xProperty =
        transformBinding.value(QStringLiteral("properties")).toObject().value(QStringLiteral("x")).toString();
    QString zProperty =
        transformBinding.value(QStringLiteral("properties")).toObject().value(QStringLiteral("z")).toString();
    if (transformBinding.isEmpty() == true && isBuiltIn == true)
    {
        transformComponent = TRANSFORM_COMPONENT;
        xProperty = QStringLiteral("x");
        zProperty = QStringLiteral("z");
    }
    const QSet<QString> hiddenSceneKeys = GetHiddenSceneEntityKeys(world.Draft());
    const QJsonObject renderableBinding = sceneOrNull != nullptr ? sceneOrNull->RenderableBinding : QJsonObject{};
    for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
        WorldMapFeature feature;
        feature.Key = world.GetEntityKey(entity);
        feature.Name = entity.value(QStringLiteral("name")).toString();
        feature.Layer = ClassifyEntity(entity, sceneOrNull, isBuiltIn);
        const WorldEntityVisibility visibility =
            GetWorldEntityVisibility(world, entity, renderableBinding, hiddenSceneKeys);
        feature.IsHidden =
            visibility == WorldEntityVisibility::Hidden || visibility == WorldEntityVisibility::HiddenByParent;
        const bool hasSceneBounds = sceneFootprints.contains(feature.Key);
        const QRectF boundsPlan = sceneFootprints.value(feature.Key);
        const QJsonObject placement = world.ScenePlacement(entity);
        bool hasPosition = false;
        if (feature.Layer == WorldMapLayer::Terrain)
        {
            const QJsonObject transform = components.value(TRANSFORM_COMPONENT).toObject();
            hasPosition =
                TryReadPlanPosition(transform, QStringLiteral("x"), QStringLiteral("z"), feature.PositionPlan);
            feature.FootprintPlan =
                MakeTerrainFootprint(components.value(GetTerrainComponentId()).toObject(), transform);
            feature.GuidesPlan = MakeTerrainGuides(components.value(GetTerrainComponentId()).toObject(), transform);
        }
        else if (placement.isEmpty() == false)
        {
            const QJsonArray position = placement.value(QStringLiteral("position")).toArray();
            const bool isWorldPlacement = placement.value(QStringLiteral("parent")).toString().isEmpty() == true;
            if (isWorldPlacement == true && position.size() == POSITION_COMPONENT_COUNT &&
                math::IsFinite(position[0].toDouble()) == true &&
                math::IsFinite(position[POSITION_Z].toDouble()) == true)
            {
                feature.PositionPlan = QPointF(position[0].toDouble(), position[POSITION_Z].toDouble());
                hasPosition = true;
            }
            else if (hasSceneBounds == true)
            {
                feature.PositionPlan = boundsPlan.center();
                hasPosition = true;
            }
        }
        else if (transformComponent.isEmpty() == false && components.contains(transformComponent) == true)
        {
            hasPosition = TryReadPlanPosition(components.value(transformComponent).toObject(),
                                              xProperty,
                                              zProperty,
                                              feature.PositionPlan);
        }
        if (hasPosition == false)
        {
            continue;
        }
        if (feature.FootprintPlan.isNull() == true && hasSceneBounds == true && feature.Layer == WorldMapLayer::Objects)
        {
            feature.FootprintPlan = boundsPlan;
        }
        features.append(feature);
    }
    return features;
}

bool ReadWorldMapAreas(const QJsonValue& member, QList<WorldMapArea>& outAreas, QString& outError)
{
    if (member.isUndefined() == true)
    {
        outAreas.clear();
        return true;
    }
    const QString repair = QStringLiteral(" Redraw the area on the World Map, or remove the mapAreas member.");
    if (member.isArray() == false || member.toArray().isEmpty() == true)
    {
        outError = QStringLiteral("World map areas must be a nonempty list.") + repair;
        return false;
    }
    const QJsonArray records = member.toArray();
    if (records.size() > MAX_WORLD_MAP_AREAS)
    {
        outError = QStringLiteral("A World saves at most %1 map areas. Delete areas you no longer need.")
                       .arg(MAX_WORLD_MAP_AREAS);
        return false;
    }
    QList<WorldMapArea> areas;
    QSet<QString> ids;
    for (qsizetype index = 0; index < records.size(); ++index)
    {
        const QJsonObject record = records[index].toObject();
        const QString label = QStringLiteral("Map area %1").arg(index + 1);
        if (records[index].isObject() == false || IsAreaRecordValid(record) == false)
        {
            outError =
                label + QStringLiteral(" needs exactly id, name, minimumX, minimumZ, maximumX and maximumZ.") + repair;
            return false;
        }
        WorldMapArea area;
        area.Id = record.value(AREA_ID).toString();
        area.Name = record.value(AREA_NAME).toString();
        if (IsUuidText(area.Id) == false || ids.contains(area.Id) == true)
        {
            outError = label + QStringLiteral(" needs its own lowercase version-4 UUID.") + repair;
            return false;
        }
        ids.insert(area.Id);
        if (record.value(AREA_NAME).isString() == false || area.Name.trimmed().isEmpty() == true ||
            area.Name.toUtf8().size() > MAX_WORLD_MAP_AREA_NAME_BYTES)
        {
            outError = label + QStringLiteral(" needs a name of 1 to %1 bytes. Rename it on the World Map.")
                                   .arg(MAX_WORLD_MAP_AREA_NAME_BYTES);
            return false;
        }
        // Edges in member order: minimum X, minimum Z, maximum X, maximum Z.
        enum Edge : uint8
        {
            MINIMUM_X,
            MINIMUM_Z,
            MAXIMUM_X,
            MAXIMUM_Z,
        };
        StaticArray<float64, RECTANGLE_CORNER_COUNT> edges{};
        const StaticArray<QString, RECTANGLE_CORNER_COUNT> edgeMembers{AREA_MINIMUM_X,
                                                                       AREA_MINIMUM_Z,
                                                                       AREA_MAXIMUM_X,
                                                                       AREA_MAXIMUM_Z};
        for (usize edge = 0; edge < edges.GetSize(); ++edge)
        {
            const QJsonValue edgeValue = record.value(edgeMembers[edge]);
            edges[edge] = edgeValue.toDouble();
            if (edgeValue.isDouble() == false || math::IsFinite(edges[edge]) == false ||
                math::Abs(edges[edge]) > MAX_WORLD_MAP_COORDINATE_METRES)
            {
                outError = label +
                           QStringLiteral(" (%1) needs finite edges within %2 km of the World origin.")
                               .arg(area.Name)
                               .arg(MAX_WORLD_MAP_COORDINATE_METRES / METRES_PER_KILOMETRE) +
                           repair;
                return false;
            }
        }
        if (edges[MAXIMUM_X] - edges[MINIMUM_X] < MIN_WORLD_MAP_AREA_SIDE_METRES ||
            edges[MAXIMUM_Z] - edges[MINIMUM_Z] < MIN_WORLD_MAP_AREA_SIDE_METRES)
        {
            outError = label +
                       QStringLiteral(" (%1) needs maximum edges at least %2 m past its minimum edges.")
                           .arg(area.Name)
                           .arg(MIN_WORLD_MAP_AREA_SIDE_METRES) +
                       repair;
            return false;
        }
        area.BoundsPlan =
            QRectF(QPointF(edges[MINIMUM_X], edges[MINIMUM_Z]), QPointF(edges[MAXIMUM_X], edges[MAXIMUM_Z]));
        areas.append(area);
    }
    outAreas = foundation::Move(areas);
    return true;
}

QJsonValue WriteWorldMapAreas(const QList<WorldMapArea>& areas)
{
    if (areas.isEmpty() == true)
    {
        return QJsonValue::Undefined;
    }
    QJsonArray records;
    for (const WorldMapArea& area : areas)
    {
        const QRectF bounds = area.BoundsPlan.normalized();
        records.append(QJsonObject{{AREA_ID, area.Id},
                                   {AREA_NAME, area.Name},
                                   {AREA_MINIMUM_X, bounds.left()},
                                   {AREA_MINIMUM_Z, bounds.top()},
                                   {AREA_MAXIMUM_X, bounds.right()},
                                   {AREA_MAXIMUM_Z, bounds.bottom()}});
    }
    return records;
}

QString MakeWorldMapAreaName(const QList<WorldMapArea>& areas)
{
    QSet<QString> names;
    for (const WorldMapArea& area : areas)
    {
        names.insert(area.Name);
    }
    for (qsizetype number = 1;; ++number)
    {
        const QString name = QStringLiteral("Area %1").arg(number);
        if (names.contains(name) == false)
        {
            return name;
        }
    }
}

QList<WorldMapHit> PickWorldMap(const QList<WorldMapFeature>& features,
                                const QList<WorldMapArea>& areas,
                                const WorldMapLayerVisibility& layers,
                                QPointF pointPlan,
                                float64 radiusMetres)
{
    struct RankedHit final
    {
        WorldMapHit Hit;
        /// Point hits rank before footprints; then by distance or footprint area.
        bool IsPoint = false;
        float64 Rank = 0;
    };
    QList<RankedHit> ranked;
    for (const WorldMapFeature& feature : features)
    {
        if (layers[static_cast<usize>(feature.Layer)] == false)
        {
            continue;
        }
        const QPointF offset = feature.PositionPlan - pointPlan;
        const float64 distance = math::Sqrt(offset.x() * offset.x() + offset.y() * offset.y());
        const WorldMapHit hit
        {
            .HitKind = WorldMapHit::Kind::Feature,
            .Key = feature.Key,
            .Name = feature.Name,
            .Layer = feature.Layer,
        };
        if (distance <= radiusMetres)
        {
            ranked.append({ .Hit = hit, .IsPoint = true, .Rank = distance });
        }
        else if (feature.FootprintPlan.isNull() == false && feature.FootprintPlan.contains(pointPlan) == true)
        {
            ranked.append(
            {
                .Hit = hit,
                .IsPoint = false,
                .Rank = feature.FootprintPlan.width() * feature.FootprintPlan.height(),
            });
        }
    }
    if (layers[static_cast<usize>(WorldMapLayer::Areas)] == true)
    {
        for (const WorldMapArea& area : areas)
        {
            if (area.BoundsPlan.contains(pointPlan) == true)
            {
                ranked.append(
                {
                    .Hit =
                    {
                        .HitKind = WorldMapHit::Kind::Area,
                        .Key = area.Id,
                        .Name = area.Name,
                        .Layer = WorldMapLayer::Areas,
                    },
                    .IsPoint = false,
                    .Rank = area.BoundsPlan.width() * area.BoundsPlan.height(),
                });
            }
        }
    }
    // Insertion sort keeps equal ranks in World order; the list is short (what lies under one pointer).
    for (qsizetype i = 1; i < ranked.size(); ++i)
    {
        for (qsizetype j = i; j > 0; --j)
        {
            const RankedHit& previous = ranked[j - 1];
            const RankedHit& current = ranked[j];
            const bool isBefore =
                current.IsPoint != previous.IsPoint ? current.IsPoint == true : current.Rank < previous.Rank;
            if (isBefore == false)
            {
                break;
            }
            ranked.swapItemsAt(j - 1, j);
        }
    }
    QList<WorldMapHit> hits;
    for (const RankedHit& entry : ranked)
    {
        hits.append(entry.Hit);
    }
    return hits;
}

WorldMapScaleBar ChooseWorldMapScaleBar(float64 metresPerPixel, float64 maximumPixels) noexcept
{
    if (metresPerPixel <= 0 || maximumPixels <= 0 || math::IsFinite(metresPerPixel) == false ||
        math::IsFinite(maximumPixels) == false)
    {
        return {};
    }
    const float64 maximumMetres = metresPerPixel * maximumPixels;
    float64 power = math::Pow(SCALE_BAR_BASE, math::Floor(math::Log(maximumMetres) / math::Log(SCALE_BAR_BASE)));
    WorldMapScaleBar best;
    // The power estimate may be one off near exact powers of ten; try the decade above and below.
    power /= SCALE_BAR_BASE;
    for (int32 decade = 0; decade < SCALE_BAR_DECADES; ++decade)
    {
        for (const float64 step : SCALE_BAR_STEPS)
        {
            const float64 length = step * power;
            if (length <= maximumMetres && length >= MINIMUM_SCALE_BAR_METRES && length > best.LengthMetres)
            {
                best = { .LengthMetres = length, .LengthPixels = length / metresPerPixel };
            }
        }
        power *= SCALE_BAR_BASE;
    }
    return best;
}

QString FormatWorldMapLength(float64 metres)
{
    const QLocale locale;
    const float64 magnitude = math::Abs(metres);
    if (magnitude == 0)
    {
        return QStringLiteral("0 m");
    }
    if (magnitude >= METRES_PER_KILOMETRE)
    {
        return QStringLiteral("%1 km").arg(
            locale.toString(metres / METRES_PER_KILOMETRE, 'g', LENGTH_SIGNIFICANT_DIGITS));
    }
    if (magnitude < 1)
    {
        return QStringLiteral("%1 cm").arg(
            locale.toString(metres * CENTIMETRES_PER_METRE, 'g', CENTIMETRE_SIGNIFICANT_DIGITS));
    }
    return QStringLiteral("%1 m").arg(locale.toString(metres, 'g', LENGTH_SIGNIFICANT_DIGITS));
}

QList<WorldMapGroundSource> CollectWorldMapGroundSources(const WorldDocument& world)
{
    QList<WorldMapGroundSource> sources;
    if (world.Loaded() == false || IsBuiltInWorld(world) == false)
    {
        return sources;
    }
    const QString terrainComponent = GetTerrainComponentId();
    for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
        if (components.contains(terrainComponent) == false)
        {
            continue;
        }
        WorldMapGroundSource source;
        source.Key = world.GetEntityKey(entity);
        source.Recipe = components.value(terrainComponent).toObject();
        source.Transform = components.value(TRANSFORM_COMPONENT).toObject();
        source.FootprintPlan = MakeTerrainFootprint(source.Recipe, source.Transform);
        if (source.FootprintPlan.isNull() == false)
        {
            sources.append(source);
        }
    }
    return sources;
}

WorldMapSummaryStatus ComputeWorldMapSummary(const WorldMapSummaryRequest& request,
                                             const QAtomicInt* cancelOrNull,
                                             WorldMapSummary& outSummary)
{
    const QRectF bounds = request.BoundsPlan.normalized();
    if (request.Columns < 1 || request.Rows < 1 || request.Columns > MAX_WORLD_MAP_SUMMARY_SAMPLES ||
        request.Rows > MAX_WORLD_MAP_SUMMARY_SAMPLES || bounds.width() <= 0 || bounds.height() <= 0 ||
        math::IsFinite(bounds.left()) == false || math::IsFinite(bounds.right()) == false ||
        math::IsFinite(bounds.top()) == false || math::IsFinite(bounds.bottom()) == false)
    {
        return WorldMapSummaryStatus::InvalidRequest;
    }
    WorldMapSummary summary;
    summary.Sequence = request.Sequence;
    summary.Revision = request.Revision;
    summary.DocumentGeneration = request.DocumentGeneration;
    summary.BoundsPlan = bounds;
    summary.Columns = request.Columns;
    summary.Rows = request.Rows;
    summary.HeightsMetres.fill(std::numeric_limits<float32>::quiet_NaN(),
                               static_cast<qsizetype>(request.Columns) * request.Rows);
    const SummaryGrid grid
    {
        .OriginX = bounds.left(),
        .OriginZ = bounds.top(),
        .StepX = bounds.width() / request.Columns,
        .StepZ = bounds.height() / request.Rows,
        .Columns = request.Columns,
        .Rows = request.Rows,
    };
    for (const WorldMapGroundSource& source : request.Sources)
    {
        if (IsCancelled(cancelOrNull) == true)
        {
            return WorldMapSummaryStatus::Cancelled;
        }
        if (source.FootprintPlan.intersects(bounds) == false)
        {
            continue;
        }
        PreviewMesh mesh;
        QString error;
        math::Affine3 localToWorld;
        if (TryMakeTransformToWorld(source.Transform, localToWorld) == false)
        {
            summary.Failures.append(source.Key + QStringLiteral(": invalid Transform."));
            continue;
        }
        if (BuildTerrainMesh(source.Recipe, mesh, error) == false)
        {
            summary.Failures.append(source.Key + QStringLiteral(": ") + error);
            continue;
        }
        const usize triangleCount = static_cast<usize>(mesh.Indices.size()) / 3;
        for (usize triangle = 0; triangle < triangleCount; ++triangle)
        {
            if (triangle % TRIANGLES_PER_POLL == 0 && IsCancelled(cancelOrNull) == true)
            {
                return WorldMapSummaryStatus::Cancelled;
            }
            const qsizetype first = static_cast<qsizetype>(triangle) * INDICES_PER_TRIANGLE;
            const uint32 a = mesh.Indices[first];
            const uint32 b = mesh.Indices[first + 1];
            const uint32 c = mesh.Indices[first + 2];
            if (a >= static_cast<uint32>(mesh.Positions.size()) || b >= static_cast<uint32>(mesh.Positions.size()) ||
                c >= static_cast<uint32>(mesh.Positions.size()))
            {
                continue;
            }
            RasterizeTriangle(grid,
                              math::TransformPoint(localToWorld, mesh.Positions[a]),
                              math::TransformPoint(localToWorld, mesh.Positions[b]),
                              math::TransformPoint(localToWorld, mesh.Positions[c]),
                              summary.HeightsMetres);
        }
    }
    bool hasCovered = false;
    for (const float32 height : summary.HeightsMetres)
    {
        if (math::IsNaN(height) == true)
        {
            continue;
        }
        summary.MinimumMetres = hasCovered == true ? math::Min(summary.MinimumMetres, height) : height;
        summary.MaximumMetres = hasCovered == true ? math::Max(summary.MaximumMetres, height) : height;
        hasCovered = true;
        ++summary.CoveredSamples;
    }
    outSummary = foundation::Move(summary);
    return WorldMapSummaryStatus::Ready;
}
} // namespace ludus::editor
