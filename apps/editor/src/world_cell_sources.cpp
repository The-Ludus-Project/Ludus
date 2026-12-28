#include "internal/world_cell_sources.h"

#include "internal/builtin_world.h"
#include "internal/cooked_content_watch.h"
#include "internal/playable_world.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_renderable.h"
#include "internal/world_terrain.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_cook/limits.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStringList>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace cells = content::world_cells;
namespace cook = content::world_cell_cook;

constexpr QLatin1StringView TRANSFORM_COMPONENT{"transform"};
constexpr QLatin1StringView LIGHT_COMPONENT{"light"};
constexpr QLatin1StringView PARENT_RELATION{"renderable.parent"};
/// Resource kind prefix of an import's environment and lights.
constexpr QLatin1StringView LIGHTING_KIND{"lighting"};
/// Problems one message spells out; the rest are counted.
constexpr qsizetype MAX_DESCRIBED_PROBLEMS = 8;

/// World box grown point by point.
struct SourceBounds final
{
    bool HasPoint = false;
    math::Vector3d Minimum{};
    math::Vector3d Maximum{};

    void Include(const math::Vector3d& pointWorld)
    {
        if (HasPoint == false)
        {
            HasPoint = true;
            Minimum = pointWorld;
            Maximum = pointWorld;
            return;
        }
        Minimum = {math::Min(Minimum.X, pointWorld.X),
                   math::Min(Minimum.Y, pointWorld.Y),
                   math::Min(Minimum.Z, pointWorld.Z)};
        Maximum = {math::Max(Maximum.X, pointWorld.X),
                   math::Max(Maximum.Y, pointWorld.Y),
                   math::Max(Maximum.Z, pointWorld.Z)};
    }
    void IncludeBox(const math::Vector3d& centerWorld, float64 halfExtent)
    {
        const math::Vector3d offset{halfExtent, halfExtent, halfExtent};
        Include(centerWorld - offset);
        Include(centerWorld + offset);
    }
};

math::Vector3d Widen(const math::Vector3& value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

content::Digest ComputeDigest(const QJsonObject& value)
{
    // Members of a QJsonObject are sorted, so the compact text is canonical.
    const QByteArray bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    return content::Hash({reinterpret_cast<const uint8*>(bytes.constData()), static_cast<usize>(bytes.size())});
}

bool TryReadKey(const QString& text, content::Digest& outKey)
{
    const QByteArray bytes = QByteArray::fromHex(text.toLatin1());
    if (bytes.size() != static_cast<qsizetype>(sizeof(outKey.Data)) || bytes.toHex() != text.toLatin1())
    {
        return false;
    }
    for (qsizetype i = 0; i < bytes.size(); ++i)
    {
        outKey.Data[i] = static_cast<uint8>(bytes[i]);
    }
    return true;
}

/// Name an entity as the World Hierarchy shows it.
QString DescribeEntity(const WorldDocument& world, const QString& key)
{
    const QJsonObject entity = world.Entity(key);
    const QString name = entity.value("name"_L1).toString();
    const QString label = world.GetEntityLabel(entity);
    return name.isEmpty() == true ? key : QStringLiteral("“%1” (%2)").arg(name, label.isEmpty() == true ? key : label);
}

QString
DescribeMissingTarget(const WorldDocument& world, const QString& key, const QString& relation, const QString& target)
{
    return QStringLiteral("%1: %2 names “%3”, which is not in this World. Choose another entity or clear the field.")
        .arg(DescribeEntity(world, key), relation, target);
}

QString JoinProblems(QStringList lines, qsizetype count)
{
    if (count > lines.size())
    {
        lines.append(QStringLiteral("%1 more problems are not listed.").arg(count - lines.size()));
    }
    return lines.join(u'\n');
}

/// Collect the resource IDs that value names anywhere below it.
void CollectResourceIds(const QJsonValue& value,
                        const QHash<QString, QJsonObject>& catalog,
                        QSet<QString>& inoutResources)
{
    if (value.isString() == true)
    {
        const QString text = value.toString();
        if (catalog.contains(text) == true)
        {
            inoutResources.insert(text);
        }
        return;
    }
    if (value.isArray() == true)
    {
        for (const QJsonValue item : value.toArray())
        {
            CollectResourceIds(item, catalog, inoutResources);
        }
        return;
    }
    const QJsonObject object = value.toObject();
    for (QJsonObject::const_iterator member = object.constBegin(); member != object.constEnd(); ++member)
    {
        CollectResourceIds(member.value(), catalog, inoutResources);
    }
}

/// World poses and boxes of a World's entities in its composed scene.
class EntityPlacements final
{
public:
    EntityPlacements(const WorldDocument& world, const RenderScene& scene)
        : mWorld(world), mMediumId(scene.Medium.Id), mMediumCornersWorld(scene.Medium.BoundaryCornersWorld),
          mSceneBounds(CollectSceneObjectBounds(scene))
    {
        for (const PreviewObject& object : scene.Objects)
        {
            if (mSceneTransforms.contains(object.Id) == false)
            {
                mSceneTransforms.insert(object.Id, object.Transform);
            }
        }
        // Analytic spheres have a box but no mesh. Planes have none and stay loaded (IsWorldWide).
        for (const PreviewAnalyticSurface& surface : scene.AnalyticSurfaces)
        {
            math::Aabb3 boundsWorld;
            if (scene.TryGetBounds(surface.Id, boundsWorld) == true)
            {
                mSceneBounds.insert(surface.Id, boundsWorld);
            }
        }
        for (const PreviewField& field : scene.DistanceFields)
        {
            math::Aabb3 boundsWorld;
            if (scene.TryGetBounds(field.Id, boundsWorld) == true)
            {
                mSceneBounds.insert(field.Id, boundsWorld);
            }
        }
        for (const QJsonValue value : world.Draft().value("entities"_L1).toArray())
        {
            const QJsonObject entity = value.toObject();
            const QJsonObject placement =
                world.IsTransformHinge(entity) == true || world.GetHierarchyParent(entity).isEmpty() == false
                    ? world.GetObjectPlacement(entity)
                    : world.ScenePlacement(entity);
            if (placement.isEmpty() == false)
            {
                mPlacements.insert(world.GetEntityKey(entity), placement);
            }
        }
    }

    [[nodiscard]] QString GetParent(const QString& key) const
    {
        return mPlacements.value(key).value("parent"_L1).toString();
    }

    /// Read the entity's origin. Entities without a Transform or an imported slot have none.
    [[nodiscard]] bool TryGetPivot(const QJsonObject& entity, math::Vector3d& outPivotWorld) const
    {
        const QString key = mWorld.GetEntityKey(entity);
        if (mPlacements.contains(key) == true)
        {
            outPivotWorld = Widen(getSceneTransform(key).Translation);
            return true;
        }
        const QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(TRANSFORM_COMPONENT) == false)
        {
            return false;
        }
        const QJsonObject transform = components.value(TRANSFORM_COMPONENT).toObject();
        const math::Vector3d position{transform.value("x"_L1).toDouble(),
                                      transform.value("y"_L1).toDouble(),
                                      transform.value("z"_L1).toDouble()};
        const QString fixture = components.value(LIGHT_COMPONENT).toObject().value(WORLD_LIGHT_FIXTURE_MESH).toString();
        if (fixture.isEmpty() == true)
        {
            outPivotWorld = position;
            return true;
        }
        const math::Vector3 positionFixture{static_cast<float32>(position.X),
                                            static_cast<float32>(position.Y),
                                            static_cast<float32>(position.Z)};
        outPivotWorld = Widen(math::TransformPoint(getSceneTransform(fixture), positionFixture));
        return true;
    }

    /// Box of everything the entity draws, lights or absorbs; the pivot alone when it has no extent.
    [[nodiscard]] SourceBounds GetBounds(const QJsonObject& entity, const math::Vector3d& pivotWorld) const
    {
        SourceBounds bounds;
        const QString key = mWorld.GetEntityKey(entity);
        const QHash<QString, math::Aabb3>::const_iterator drawn = mSceneBounds.constFind(key);
        if (drawn != mSceneBounds.constEnd())
        {
            bounds.Include(Widen(drawn.value().Min));
            bounds.Include(Widen(drawn.value().Max));
        }
        if (key == mMediumId)
        {
            for (const math::Vector3& corner : mMediumCornersWorld)
            {
                bounds.Include(Widen(corner));
            }
        }
        const QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(LIGHT_COMPONENT) == true)
        {
            bounds.IncludeBox(pivotWorld, components.value(LIGHT_COMPONENT).toObject().value("range"_L1).toDouble());
        }
        if (components.contains("luminaire"_L1) == true)
        {
            bounds.IncludeBox(pivotWorld,
                              components.value("luminaire"_L1).toObject().value("halfExtent"_L1).toDouble());
        }
        if (bounds.HasPoint == false)
        {
            bounds.Include(pivotWorld);
        }
        return bounds;
    }

private:
    /// Compose the authored chain for hidden meshes and hinges without a draw.
    [[nodiscard]] math::Affine3 getSceneTransform(const QString& key) const
    {
        const QHash<QString, math::Affine3>::const_iterator drawn = mSceneTransforms.constFind(key);
        if (drawn != mSceneTransforms.constEnd())
        {
            return drawn.value();
        }
        math::Affine3 meshToWorld;
        QString ancestor = key;
        // A chain is at most every instance long; the bound stops a malformed cycle.
        for (qsizetype depth = 0; depth < mPlacements.size() && mPlacements.contains(ancestor) == true; ++depth)
        {
            const QHash<QString, math::Affine3>::const_iterator drawnAncestor = mSceneTransforms.constFind(ancestor);
            if (drawnAncestor != mSceneTransforms.constEnd())
            {
                return math::Compose(drawnAncestor.value(), meshToWorld);
            }
            const QJsonObject& placement = mPlacements.constFind(ancestor).value();
            meshToWorld = math::Compose(WorldDocument::MakeSceneMeshToParent(placement), meshToWorld);
            ancestor = placement.value("parent"_L1).toString();
        }
        return meshToWorld;
    }

    const WorldDocument& mWorld;
    QString mMediumId;
    QVector<math::Vector3> mMediumCornersWorld;
    QHash<QString, math::Aabb3> mSceneBounds;
    QHash<QString, math::Affine3> mSceneTransforms;
    QHash<QString, QJsonObject> mPlacements;
};

/// Whether an entity is whole-World state or has no bounded location.
bool IsWorldWide(const WorldDocument& world, const QJsonObject& entity)
{
    const QJsonObject components = entity.value("components"_L1).toObject();
    const bool isDirectional =
        components.contains(LIGHT_COMPONENT) == true &&
        components.value(LIGHT_COMPONENT).toObject().value("kind"_L1).toString() == "directional"_L1;
    const QString shape = components.value(GetAnalyticSurfaceComponentId()).toObject().value("shape"_L1).toString();
    const bool isUnboundedPlane = shape == "plane"_L1 || shape == "halfPlane"_L1 || shape == "planarMask"_L1;
    return isDirectional == true || isUnboundedPlane == true ||
           components.contains(GetWorldAtmosphereComponentId()) == true ||
           components.contains(GetGiProbeVolumeComponentId()) == true ||
           components.contains(GetTerrainComponentId()) == true ||
           components.contains("firstPersonPlayer"_L1) == true ||
           (components.contains(TRANSFORM_COMPONENT) == false && world.ScenePlacement(entity).isEmpty() == true);
}

/// Compose the World's scene as Play does. A World without imports needs no asset catalog.
bool ComposeScene(const QString& root,
                  const WorldDocument& world,
                  const content::scene_cook::Cancellation* cancelOrNull,
                  RenderScene& outScene,
                  QHash<QString, QString>& outArtifacts,
                  QString& outError)
{
    if (world.SceneLevel().isEmpty() == true)
    {
        return RenderScene::Load(root, world, outScene, outError, false);
    }
    QByteArray bundle;
    QJsonObject manifest;
    if (ComposeCookedWorldScene(root, world, nullptr, cancelOrNull, bundle, manifest, outError, &outScene) == false)
    {
        return false;
    }
    for (const QJsonValue value : manifest.value("artifacts"_L1).toArray())
    {
        const QJsonObject artifact = value.toObject();
        outArtifacts.insert(artifact.value("id"_L1).toString(), artifact.value("key"_L1).toString());
    }
    return true;
}
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): project folder, then the World in it.
bool WorldCellSources::TryCollect(const QString& root,
                                  const QString& relativeWorld,
                                  const WorldDocument& world,
                                  const content::scene_cook::Cancellation* cancelOrNull,
                                  QString& outError)
{
    LUDUS_ASSERT(mObjects.isEmpty() == true, "World cell sources are collected once");
    if (world.Loaded() == false || world.HasBuiltInSchema() == false)
    {
        outError = QStringLiteral("World cells need a World that uses the built-in schema. Open one of this "
                                  "project's built-in Worlds, or create one with New World.");
        return false;
    }
    QJsonObject settings = world.Draft();
    settings.remove("entities"_L1);
    mSettingsDigest = ComputeDigest(settings);
    mWorldId = world.HasUuidRecords() == true
                   ? world.Draft().value("document"_L1).toString()
                   : world.Draft().value("scene"_L1).toObject().value("id"_L1).toString(relativeWorld);

    const QJsonArray entities = world.Draft().value("entities"_L1).toArray();
    mObjects.reserve(entities.size());
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        ObjectSource object;
        object.Key = world.GetEntityKey(entity);
        object.SourceDigest = ComputeDigest(entity);
        collectReferences(world, entity, object);
        mObjects.append(Move(object));
    }
    // Composition would fail on a missing target too, but could not name the entity and the field.
    outError = describeBrokenReferences(world);
    if (outError.isEmpty() == false)
    {
        return false;
    }

    RenderScene scene;
    QHash<QString, QString> artifacts;
    if (ComposeScene(root, world, cancelOrNull, scene, artifacts, outError) == false ||
        (artifacts.isEmpty() == false && tryReadCatalog(root, artifacts, outError) == false))
    {
        return false;
    }

    const EntityPlacements placements(world, scene);
    const QString sequenceComponent =
        QLatin1StringView(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data(),
                          static_cast<qsizetype>(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.size()));
    QHash<QString, math::Vector3d> animatedPivots;
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        const QJsonObject entity = entities[i].toObject();
        math::Vector3d pivotWorld{};
        if (entity.value("components"_L1).toObject().contains(sequenceComponent) == true &&
            placements.TryGetPivot(entity, pivotWorld) == true)
        {
            animatedPivots.insert(mObjects[i].Key, pivotWorld);
        }
    }
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        const QJsonObject entity = entities[i].toObject();
        ObjectSource& object = mObjects[i];
        collectEntityAssets(world, entity, object);
        if (IsWorldWide(world, entity) == true || placements.TryGetPivot(entity, object.Pivot) == false)
        {
            object.Scope = cook::WorldCellObjectScope::WorldWide;
            object.Minimum = object.Pivot;
            object.Maximum = object.Pivot;
            continue;
        }
        if (entity.value("components"_L1).toObject().contains(GetAlwaysLoadedComponentId()) == true)
        {
            object.Scope = cook::WorldCellObjectScope::Pinned;
        }
        SourceBounds bounds = placements.GetBounds(entity, object.Pivot);
        // Interaction rotates a mesh and its scene children about the mesh's origin: hold every angle.
        QString ancestor = object.Key;
        for (qsizetype depth = 0; depth < entities.size() && ancestor.isEmpty() == false; ++depth)
        {
            const QHash<QString, math::Vector3d>::const_iterator animated = animatedPivots.constFind(ancestor);
            if (animated != animatedPivots.constEnd())
            {
                const math::Vector3d center = animated.value();
                const math::Vector3d farthest{
                    math::Max(math::Abs(bounds.Minimum.X - center.X), math::Abs(bounds.Maximum.X - center.X)),
                    math::Max(math::Abs(bounds.Minimum.Y - center.Y), math::Abs(bounds.Maximum.Y - center.Y)),
                    math::Max(math::Abs(bounds.Minimum.Z - center.Z), math::Abs(bounds.Maximum.Z - center.Z))};
                bounds.IncludeBox(center, math::Length(farthest));
            }
            ancestor = placements.GetParent(ancestor);
        }
        object.Minimum = bounds.Minimum;
        object.Maximum = bounds.Maximum;
    }
    collectImports(world);
    bindInputs();
    return true;
}

void WorldCellSources::collectReferences(const WorldDocument& world,
                                         const QJsonObject& entity,
                                         ObjectSource& inoutObject) const
{
    const QString parent = ReadWorldSceneSlot(entity).value("parent"_L1).toString();
    if (parent.isEmpty() == false)
    {
        inoutObject.References.append({ .Relation = PARENT_RELATION, .Target = parent });
    }
    const QJsonObject components = entity.value("components"_L1).toObject();
    const bool hasImportedMesh = HasWorldSceneSlot(entity);
    const QLatin1StringView behavior(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data(),
                                     static_cast<qsizetype>(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.size()));
    const QLatin1StringView sequence(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data(),
                                     static_cast<qsizetype>(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.size()));
    for (const QJsonValue definitionValue : world.Schema().value("components"_L1).toArray())
    {
        const QJsonObject definition = definitionValue.toObject();
        const QString component = definition.value("id"_L1).toString();
        // An imported mesh replaces the World assets a Renderable names; collectEntityAssets reads its resources.
        if (components.contains(component) == false ||
            (hasImportedMesh == true && component == GetWorldRenderableComponentId()))
        {
            continue;
        }
        const QJsonObject values = components.value(component).toObject();
        for (const QJsonValue propertyValue : definition.value("properties"_L1).toArray())
        {
            const QJsonObject property = propertyValue.toObject();
            const QString id = property.value("id"_L1).toString();
            const QString type = property.value("type"_L1).toString();
            const QString target = values.value(id).toString();
            const bool isProjectFile = ((component == behavior || component == "flashlight"_L1) && id == "asset"_L1) ||
                                       (component == sequence && id == "clip"_L1);
            if (target.isEmpty() == true || (type != "entity"_L1 && type != "asset"_L1 && isProjectFile == false))
            {
                continue;
            }
            inoutObject.References.append(
            {
                .Relation = component + u'.' + id,
                .Target = target,
                .Kind = type == "entity"_L1 ? cells::WorldCellReferenceKind::Required
                                            : cells::WorldCellReferenceKind::External,
            });
        }
    }
}

QString WorldCellSources::describeBrokenReferences(const WorldDocument& world) const
{
    QSet<QString> keys;
    keys.reserve(mObjects.size());
    for (const ObjectSource& object : mObjects)
    {
        keys.insert(object.Key);
    }
    QStringList lines;
    qsizetype count = 0;
    for (const ObjectSource& object : mObjects)
    {
        for (const Reference& reference : object.References)
        {
            if (reference.Kind == cells::WorldCellReferenceKind::External || keys.contains(reference.Target) == true)
            {
                continue;
            }
            ++count;
            if (lines.size() < MAX_DESCRIBED_PROBLEMS)
            {
                lines.append(DescribeMissingTarget(world, object.Key, reference.Relation, reference.Target));
            }
        }
    }
    return JoinProblems(Move(lines), count);
}

bool WorldCellSources::tryReadCatalog(const QString& root, const QHash<QString, QString>& artifacts, QString& outError)
{
    const QByteArray encodedRoot = root.toUtf8();
    content::Bytes bytes;
    QJsonParseError parseError;
    const content::Status status = content::ReadFile({encodedRoot.constData(), static_cast<usize>(encodedRoot.size())},
                                                     COOKED_CATALOG_PATH,
                                                     content::scene_cook::MAX_CATALOG_BYTES,
                                                     bytes);
    const QJsonObject resources =
        status == content::Status::Ok
            ? QJsonDocument::fromJson(
                  QByteArray::fromRawData(bytes.String().data(), static_cast<qsizetype>(bytes.String().size())),
                  &parseError)
                  .object()
                  .value("resources"_L1)
                  .toObject()
            : QJsonObject{};
    if (resources.isEmpty() == true)
    {
        outError = QStringLiteral("Could not read assets/catalog.json. Reimport the World's scene, then cook again.");
        return false;
    }
    // Composition verified these keys. A different key means an import replaced the catalog after it.
    for (QHash<QString, QString>::const_iterator artifact = artifacts.constBegin(); artifact != artifacts.constEnd();
         ++artifact)
    {
        const QJsonObject record = resources.value(artifact.key()).toObject();
        if (record.value("key"_L1).toString() != artifact.value())
        {
            outError = QStringLiteral("The project's assets changed during the cook. Cook the World cells again.");
            return false;
        }
        mCatalog.insert(artifact.key(), record);
    }
    return true;
}

void WorldCellSources::addDependency(const QString& asset,
                                     cells::WorldCellDependencyLevel level,
                                     ObjectSource& inoutObject) const
{
    const QHash<QString, QJsonObject>::const_iterator record = mCatalog.constFind(asset);
    if (record == mCatalog.constEnd())
    {
        return;
    }
    const QHash<QString, cells::WorldCellDependencyLevel>::iterator existing = inoutObject.Dependencies.find(asset);
    if (existing != inoutObject.Dependencies.end())
    {
        if (level == cells::WorldCellDependencyLevel::Required)
        {
            existing.value() = level;
        }
        return;
    }
    inoutObject.Dependencies.insert(asset, level);
    for (const QJsonValue dependency : record.value().value("dependencies"_L1).toArray())
    {
        addDependency(dependency.toString(), level, inoutObject);
    }
}

void WorldCellSources::collectEntityAssets(const WorldDocument& world,
                                           const QJsonObject& entity,
                                           ObjectSource& inoutObject) const
{
    QJsonObject slot = ReadWorldSceneSlot(entity);
    if (slot.isEmpty() == true)
    {
        return;
    }
    // Collision and water simulation read the mesh; everything else only changes the picture.
    const QJsonObject components = entity.value("components"_L1).toObject();
    const QLatin1StringView fluid(content::scene_format::PLAYABLE_FLUID_SURFACE.data(),
                                  static_cast<qsizetype>(content::scene_format::PLAYABLE_FLUID_SURFACE.size()));
    const bool isSimulated =
        components.contains(GetStaticColliderComponentId()) == true || components.contains(fluid) == true;
    addDependency(slot.value("mesh"_L1).toString(),
                  isSimulated == true ? cells::WorldCellDependencyLevel::Required
                                      : cells::WorldCellDependencyLevel::Optional,
                  inoutObject);
    // A material the World defines replaces the imported record and its textures.
    const QString material = world.GetMaterialResourceId(slot);
    const QJsonObject definition = world.GetSceneMaterialDefinition(material);
    slot.remove("mesh"_L1);
    slot.remove("parent"_L1);
    slot.remove("material"_L1);
    slot.remove("project_brdf"_L1);
    // The import that an instance came from is history, not something it needs in order to load.
    slot.remove("source_node"_L1);
    // Materials and coatings are World state, but a cell has to change when one of its objects uses an edited one.
    const QJsonObject coating = world.GetSharedCoating(material);
    if (definition.isEmpty() == false || coating.isEmpty() == false)
    {
        inoutObject.SourceDigest =
            ComputeDigest({{"entity"_L1, entity}, {"material"_L1, definition}, {"coating"_L1, coating}});
    }
    QSet<QString> resources;
    if (definition.isEmpty() == false)
    {
        CollectResourceIds(definition, mCatalog, resources);
    }
    else
    {
        resources.insert(material);
    }
    CollectResourceIds(slot, mCatalog, resources);
    CollectResourceIds(coating, mCatalog, resources);
    for (const QString& resource : resources)
    {
        addDependency(resource, cells::WorldCellDependencyLevel::Optional, inoutObject);
    }
}

void WorldCellSources::collectImports(const WorldDocument& world)
{
    // An import's environment and lights belong to the whole World. Its meshes belong to their entities.
    for (const QJsonValue value : world.Draft().value("scene"_L1).toObject().value("imports"_L1).toArray())
    {
        const QHash<QString, QJsonObject>::const_iterator record = mCatalog.constFind(value.toString());
        if (record == mCatalog.constEnd())
        {
            continue;
        }
        ObjectSource object;
        object.Key = value.toString();
        object.Scope = cook::WorldCellObjectScope::WorldWide;
        static_cast<void>(TryReadKey(record.value().value("key"_L1).toString(), object.SourceDigest));
        for (const QJsonValue dependency : record.value().value("dependencies"_L1).toArray())
        {
            const QString asset = dependency.toString();
            if (mCatalog.value(asset).value("kind"_L1).toString() == LIGHTING_KIND)
            {
                addDependency(asset, cells::WorldCellDependencyLevel::Optional, object);
            }
        }
        mObjects.append(Move(object));
    }
}

std::string_view WorldCellSources::holdText(const QString& text)
{
    // A QByteArray owns its characters on the heap, so they stay put when mTexts grows.
    mTexts.append(text.toUtf8());
    return {mTexts.constLast().constData(), static_cast<usize>(mTexts.constLast().size())};
}

void WorldCellSources::bindInputs()
{
    mWorldIdText = holdText(mWorldId);
    QHash<QString, std::string_view> assetTexts;
    for (ObjectSource& object : mObjects)
    {
        for (const Reference& reference : object.References)
        {
            object.ReferenceInputs.append(
            {
                .Relation = holdText(reference.Relation),
                .Target = holdText(reference.Target),
                .Kind = reference.Kind,
            });
        }
        for (QHash<QString, cells::WorldCellDependencyLevel>::const_iterator dependency =
                 object.Dependencies.constBegin();
             dependency != object.Dependencies.constEnd();
             ++dependency)
        {
            QHash<QString, std::string_view>::const_iterator text = assetTexts.constFind(dependency.key());
            if (text == assetTexts.constEnd())
            {
                text = assetTexts.insert(dependency.key(), holdText(dependency.key()));
                const QJsonObject record = mCatalog.value(dependency.key());
                cook::WorldCellAssetInput asset;
                asset.Id = text.value();
                asset.Kind = holdText(record.value("kind"_L1).toString());
                asset.Bytes = static_cast<uint64>(record.value("bytes"_L1).toInteger());
                static_cast<void>(TryReadKey(record.value("key"_L1).toString(), asset.Key));
                mAssetInputs.append(asset);
            }
            object.DependencyInputs.append({ .Asset = text.value(), .Level = dependency.value() });
        }
    }
    mObjectInputs.reserve(mObjects.size());
    for (const ObjectSource& object : mObjects)
    {
        mObjectInputs.append(
        {
            .Id = holdText(object.Key),
            .Scope = object.Scope,
            .Pivot = object.Pivot,
            .Minimum = object.Minimum,
            .Maximum = object.Maximum,
            .SourceDigest = object.SourceDigest,
            .References = {object.ReferenceInputs.constData(), static_cast<usize>(object.ReferenceInputs.size())},
            .Dependencies = {object.DependencyInputs.constData(), static_cast<usize>(object.DependencyInputs.size())},
        });
    }
}

cook::WorldCellCookInput WorldCellSources::GetInput() const
{
    return
    {
        .WorldId = mWorldIdText,
        .SettingsDigest = mSettingsDigest,
        .Objects = {mObjectInputs.constData(), static_cast<usize>(mObjectInputs.size())},
        .Assets = {mAssetInputs.constData(), static_cast<usize>(mAssetInputs.size())},
    };
}

QString WorldCellSources::GetObjectKey(qsizetype index) const
{
    return index >= 0 && index < mObjects.size() ? mObjects[index].Key : QString();
}

QString WorldCellSources::DescribeProblems(const cook::WorldCellCookReport& report, const WorldDocument& world) const
{
    QStringList lines;
    for (const cook::WorldCellProblem& problem : report.Problems)
    {
        if (lines.size() == MAX_DESCRIBED_PROBLEMS)
        {
            break;
        }
        const qsizetype index = static_cast<qsizetype>(problem.Object);
        const QString entity = DescribeEntity(world, GetObjectKey(index));
        const qsizetype item = static_cast<qsizetype>(problem.Item);
        switch (problem.Kind)
        {
            case cook::WorldCellProblemKind::ObjectBounds:
                lines.append(
                    QStringLiteral("%1 has no finite bounds. Check its Transform and its light range.").arg(entity));
                break;
            case cook::WorldCellProblemKind::ObjectOutOfRange:
                lines.append(
                    QStringLiteral("%1 lies too far from the World origin to address. Move it closer.").arg(entity));
                break;
            case cook::WorldCellProblemKind::MissingTarget:
                lines.append(DescribeMissingTarget(world,
                                                   mObjects[index].Key,
                                                   mObjects[index].References[item].Relation,
                                                   mObjects[index].References[item].Target));
                break;
            case cook::WorldCellProblemKind::ReferenceText:
                lines.append(QStringLiteral("%1: %2 is too long. Choose it again.")
                                 .arg(entity, mObjects[index].References[item].Relation));
                break;
            case cook::WorldCellProblemKind::ObjectId:
            case cook::WorldCellProblemKind::DuplicateObject:
            case cook::WorldCellProblemKind::MissingDependency:
            case cook::WorldCellProblemKind::AssetText:
            case cook::WorldCellProblemKind::DuplicateAsset:
                lines.append(QStringLiteral("%1 has an invalid record. Reimport the World's scene, then cook again.")
                                 .arg(entity));
                break;
        }
    }
    return JoinProblems(Move(lines), static_cast<qsizetype>(report.ProblemCount));
}
} // namespace ludus::editor
