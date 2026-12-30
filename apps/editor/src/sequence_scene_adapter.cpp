#include "internal/sequence_scene_adapter.h"

#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonArray>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequencer = gameplay::sequencer;
namespace
{
constexpr qsizetype AXIS_COUNT = 3;
/// Metres, or relative axis length, by which a recomposed pose may differ from the authored one and still match it.
constexpr float32 POSE_TOLERANCE = 1.0e-4F;

math::Vector3 ReadVector(const QJsonArray& values, qsizetype first = 0)
{
    return {static_cast<float32>(values.at(first).toDouble()),
            static_cast<float32>(values.at(first + 1).toDouble()),
            static_cast<float32>(values.at(first + 2).toDouble())};
}

[[nodiscard]] bool IsSamePose(const math::Affine3& pose, const math::Affine3& authored)
{
    const float32 reach = math::Max(math::Length(authored.Translation), 1.0F);
    bool isSame = math::Length(pose.Translation - authored.Translation) <= reach * POSE_TOLERANCE;
    for (qsizetype column = 0; column < AXIS_COUNT; ++column)
    {
        const math::Vector3 axis = authored.Columns[column];
        isSame = isSame == true && math::Length(pose.Columns[column] - axis) <= math::Length(axis) * POSE_TOLERANCE;
    }
    return isSame;
}

QJsonObject GetPlacementOf(const WorldDocument& world, const RenderScene& scene, const QJsonObject& entity)
{
    QJsonObject placement = world.GetObjectPlacement(entity);
    if (placement.isEmpty() == false)
    {
        return placement;
    }
    // A schema-bound World names its transform component in the preview descriptor.
    return WorldDocument::MakeBoundPlacement(scene.TransformBinding, entity.value("components"_L1).toObject());
}
} // namespace

bool TryMakeSequenceObjectId(const QString& key, identity::SourceObjectId& outObject)
{
    const QByteArray bytes = key.toLatin1();
    return identity::TryParseUuid(bytes.constData(),
                                  static_cast<usize>(bytes.size()),
                                  identity::UuidPolicy::RequireVersion4,
                                  outObject.Value) == identity::UuidStatus::Success;
}

void SequenceSceneAdapter::Capture(const WorldDocument& world,
                                   const RenderScene& scene,
                                   const sequencer::SequenceWorldReference& reference)
{
    *this = SequenceSceneAdapter{};
    mWorld = reference;
    QHash<QString, bool> drawn;
    for (const PreviewObject& object : scene.Objects)
    {
        drawn.insert(object.Id, true);
    }
    QSet<uint64> lights;
    for (uint32 i = 0; i < scene.AuthoredLights.Count; ++i)
    {
        lights.insert(scene.AuthoredLights.Lights[i].SourceId);
    }
    const bool hasUuids = world.HasUuidRecords();
    const QJsonArray entities = world.Draft().value("entities"_L1).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QString key = world.GetEntityKey(entity);
        const QJsonObject placement = GetPlacementOf(world, scene, entity);
        sequencer::SequenceSceneTarget target;
        if (placement.value("position"_L1).toArray().size() != AXIS_COUNT ||
            placement.value("rotation"_L1).toArray().size() != AXIS_COUNT ||
            placement.value("scale"_L1).toArray().size() != AXIS_COUNT ||
            (hasUuids == true && TryMakeSequenceObjectId(key, target.Object) == false))
        {
            continue;
        }
        target.BaseTransformLocal =
        {
            .Translation = ReadVector(placement.value("position"_L1).toArray()),
            .Rotation = WorldDocument::MakeScenePlacementRotation(placement.value("rotation"_L1).toArray()),
            .Scale = ReadVector(placement.value("scale"_L1).toArray()),
        };
        const QJsonArray basis = placement.value("basis"_L1).toArray();
        if (basis.size() == AXIS_COUNT * AXIS_COUNT)
        {
            for (qsizetype column = 0; column < AXIS_COUNT; ++column)
            {
                target.BasisLocal.Columns[column] = ReadVector(basis, column * AXIS_COUNT);
            }
        }
        const bool isDrawn = drawn.contains(key);
        const bool hasMesh = ReadWorldRenderable(entity).Source != WorldRenderableSource::None;
        // A light visibility key only gates an existing, enabled source. Never synthesize a switched-off light.
        const uint64 source = ComputeEntitySourceId(key);
        const bool hasLight = lights.contains(source);
        if (hasLight == true)
        {
            mLightSources.insert(static_cast<usize>(mTargets.size()), source);
        }
        target.CanWriteLocalTransform = isDrawn == true || hasMesh == true || world.IsTransformHinge(entity) == true;
        target.CanWriteVisibility = isDrawn == true || hasMesh == true || hasLight == true;
        target.IsBaseVisible = isDrawn == true || hasLight == true;
        mIndices.insert(key, static_cast<usize>(mTargets.size()));
        mTargets.append(target);
        mKeys.append(key);
        mPlacements.append(placement);
        mLegacyKeys.append(hasUuids == true ? QByteArray{} : key.toUtf8());
    }
    // Parents may follow their children in the record, so link them once every index is known.
    for (qsizetype index = 0; index < mTargets.size(); ++index)
    {
        const QString parent = mPlacements.at(index).value("parent"_L1).toString();
        mTargets[index].ParentIndex = mIndices.value(parent, sequencer::SEQUENCE_NO_INDEX);
        mTargets[index].LegacyKey = {mLegacyKeys.at(index).constData(),
                                     static_cast<usize>(mLegacyKeys.at(index).size())};
    }
    for (qsizetype index = 0; index < mTargets.size(); ++index)
    {
        math::Affine3 parentToWorld;
        usize ancestor = mTargets.at(index).ParentIndex;
        // World validation rejects parent cycles; the step bound only protects against a stale record.
        for (qsizetype step = 0; ancestor != sequencer::SEQUENCE_NO_INDEX && step < mTargets.size(); ++step)
        {
            parentToWorld =
                math::Compose(WorldDocument::MakeSceneMeshToParent(mPlacements.at(static_cast<qsizetype>(ancestor))),
                              parentToWorld);
            ancestor = mTargets.at(static_cast<qsizetype>(ancestor)).ParentIndex;
        }
        mParentsToWorld.append(parentToWorld);
    }
    for (const PreviewObject& object : scene.Objects)
    {
        const usize targetIndex = FindTarget(object.Id);
        if (targetIndex == sequencer::SEQUENCE_NO_INDEX)
        {
            continue;
        }
        const qsizetype index = static_cast<qsizetype>(targetIndex);
        const math::Affine3 localToWorld =
            math::Compose(mParentsToWorld.at(index), WorldDocument::MakeSceneMeshToParent(mPlacements.at(index)));
        PreviewGeometry geometry;
        geometry.Id = object.Id;
        geometry.TargetIndex = targetIndex;
        geometry.MeshToWorld = object.Transform;
        if (localToWorld != object.Transform)
        {
            math::Affine3 worldToLocal;
            geometry.IsCollapsed = math::TryInverse(localToWorld, worldToLocal) != math::MathStatus::Success;
            geometry.MeshToLocal = math::Compose(worldToLocal, object.Transform);
            geometry.HasOffset = true;
        }
        mGeometry.append(geometry);
    }
    for (const PreviewFoliagePart& part : scene.FoliageParts)
    {
        for (const PreviewObject& object : scene.Objects)
        {
            if (object.Id == part.TerrainId)
            {
                mFoliage.append(
                {
                    .Id = part.Draw.Id,
                    .TerrainId = part.TerrainId,
                    .TerrainToWorld = object.Transform,
                });
                break;
            }
        }
    }
}

sequencer::SequenceSceneCatalog SequenceSceneAdapter::GetCatalog() const noexcept
{
    return
    {
        .WorldDocument = mWorld.Document,
        .ContentDigest = mWorld.ContentDigest,
        .HasContentDigest = mWorld.HasContentDigest,
        .Targets = {mTargets.constData(), static_cast<usize>(mTargets.size())},
    };
}

usize SequenceSceneAdapter::FindTarget(const QString& key) const
{
    return mIndices.value(key, sequencer::SEQUENCE_NO_INDEX);
}

QString SequenceSceneAdapter::GetKey(usize targetIndex) const
{
    return mKeys.value(static_cast<qsizetype>(targetIndex));
}

const QJsonObject& SequenceSceneAdapter::GetPlacement(usize targetIndex) const
{
    return mPlacements.at(static_cast<qsizetype>(targetIndex));
}

math::Affine3 SequenceSceneAdapter::MakeParentToWorld(usize targetIndex,
                                                      BorrowedView<const sequencer::SequenceTargetOverride> overrides,
                                                      bool& outIsAnimated) const
{
    outIsAnimated = false;
    math::Affine3 parentToAncestor;
    usize ancestor = mTargets.at(static_cast<qsizetype>(targetIndex)).ParentIndex;
    for (qsizetype step = 0; ancestor != sequencer::SEQUENCE_NO_INDEX && step < mTargets.size(); ++step)
    {
        for (const sequencer::SequenceTargetOverride& override : overrides)
        {
            if (override.TargetIndex == ancestor && override.HasTransform == true)
            {
                outIsAnimated = true;
                return math::Compose(override.LocalToWorld, parentToAncestor);
            }
        }
        const qsizetype index = static_cast<qsizetype>(ancestor);
        parentToAncestor = math::Compose(WorldDocument::MakeSceneMeshToParent(mPlacements.at(index)), parentToAncestor);
        ancestor = mTargets.at(index).ParentIndex;
    }
    return mParentsToWorld.at(static_cast<qsizetype>(targetIndex));
}

void SequenceSceneAdapter::MakePreview(BorrowedView<const sequencer::SequenceTargetOverride> overrides,
                                       SequencePreviewSample& inoutSample,
                                       PreviewLimits& outLimits) const
{
    inoutSample.Transforms.clear();
    inoutSample.HiddenObjects.clear();
    inoutSample.HiddenLights.clear();
    outLimits = {};
    QHash<usize, const sequencer::SequenceTargetOverride*> byTarget;
    for (const sequencer::SequenceTargetOverride& override : overrides)
    {
        byTarget.insert(override.TargetIndex, &override);
        if (override.HasVisibility == true && override.IsVisible == false &&
            mLightSources.contains(override.TargetIndex) == true)
        {
            inoutSample.HiddenLights.insert(mLightSources.value(override.TargetIndex));
        }
        const bool isShownHere = override.HasVisibility == true && override.IsVisible == true;
        if (isShownHere == true && mTargets.at(static_cast<qsizetype>(override.TargetIndex)).IsBaseVisible == false &&
            outLimits.HiddenInWorld.isEmpty() == true)
        {
            outLimits.HiddenInWorld = GetKey(override.TargetIndex);
        }
    }
    for (const PreviewGeometry& geometry : mGeometry)
    {
        const sequencer::SequenceTargetOverride* overrideOrNull = byTarget.value(geometry.TargetIndex, nullptr);
        if (overrideOrNull == nullptr)
        {
            continue;
        }
        if (overrideOrNull->HasVisibility == true && overrideOrNull->IsVisible == false)
        {
            inoutSample.HiddenObjects.insert(geometry.Id);
        }
        if (overrideOrNull->HasTransform == false)
        {
            continue;
        }
        if (geometry.IsCollapsed == true)
        {
            outLimits.Collapsed = geometry.Id;
            continue;
        }
        inoutSample.Transforms.insert(geometry.Id,
                                      geometry.HasOffset == true
                                          ? math::Compose(overrideOrNull->LocalToWorld, geometry.MeshToLocal)
                                          : overrideOrNull->LocalToWorld);
    }
    outLimits.MovedFoliage = updateFoliage(inoutSample);
}

QString SequenceSceneAdapter::updateFoliage(SequencePreviewSample& inoutSample) const
{
    QString moved;
    for (const PreviewFoliage& foliage : mFoliage)
    {
        const math::Affine3 terrainToWorld = inoutSample.Transforms.value(foliage.TerrainId, foliage.TerrainToWorld);
        const bool isMoved = IsSamePose(terrainToWorld, foliage.TerrainToWorld) == false;
        if (isMoved == true || inoutSample.HiddenObjects.contains(foliage.TerrainId) == true)
        {
            inoutSample.HiddenObjects.insert(foliage.Id);
        }
        else
        {
            inoutSample.HiddenObjects.remove(foliage.Id);
        }
        if (isMoved == true && moved.isEmpty() == true)
        {
            moved = foliage.TerrainId;
        }
    }
    return moved;
}

bool SequenceSceneAdapter::isInSubtree(usize targetIndex, usize rootIndex) const noexcept
{
    for (qsizetype step = 0; targetIndex != sequencer::SEQUENCE_NO_INDEX && step <= mTargets.size(); ++step)
    {
        if (targetIndex == rootIndex)
        {
            return true;
        }
        targetIndex = mTargets.at(static_cast<qsizetype>(targetIndex)).ParentIndex;
    }
    return false;
}

void SequenceSceneAdapter::ApplyPose(usize targetIndex,
                                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
                                     const math::Affine3& currentToWorld,
                                     const math::Affine3& posedToWorld,
                                     SequencePreviewSample& inoutSample) const
{
    math::Affine3 worldToCurrent;
    if (math::TryInverse(currentToWorld, worldToCurrent) != math::MathStatus::Success)
    {
        return;
    }
    const math::Affine3 currentWorldToPosedWorld = math::Compose(posedToWorld, worldToCurrent);
    for (const PreviewGeometry& geometry : mGeometry)
    {
        if (isInSubtree(geometry.TargetIndex, targetIndex) == true)
        {
            const math::Affine3 meshToWorld = inoutSample.Transforms.value(geometry.Id, geometry.MeshToWorld);
            inoutSample.Transforms.insert(geometry.Id, math::Compose(currentWorldToPosedWorld, meshToWorld));
        }
    }
    static_cast<void>(updateFoliage(inoutSample));
}
} // namespace ludus::editor
