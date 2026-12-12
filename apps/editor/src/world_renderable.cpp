#include "internal/world_renderable.h"

#include "internal/world_visibility.h"

#include <QJsonValue>
#include <QUuid>

namespace ludus::editor
{
namespace
{
const QString SCENE_MEMBER = QStringLiteral("scene");
const QString COMPONENTS_MEMBER = QStringLiteral("components");
const QString MESH_PROPERTY = QStringLiteral("mesh");
const QString VISIBLE_PROPERTY = QStringLiteral("visible");
const QString IMPORTED_MESH_PREFIX = QStringLiteral("mesh/");

QJsonObject GetRenderableValues(const QJsonObject& entity)
{
    return entity.value(COMPONENTS_MEMBER).toObject().value(GetWorldRenderableComponentId()).toObject();
}
} // namespace

QString GetWorldRenderableComponentId()
{
    return QStringLiteral("renderable");
}

QString WorldRenderable::GetMesh() const
{
    return Properties.value(MESH_PROPERTY).toString();
}

bool WorldRenderable::IsVisible() const
{
    // An imported slot's own and inherited visibility is GetHiddenSceneEntityKeys's; its draw is the cooked level's.
    return Source == WorldRenderableSource::ImportedMesh ||
           (Source == WorldRenderableSource::WorldAsset && Properties.value(VISIBLE_PROPERTY).toBool());
}

bool IsWorldImportedRenderable(const QJsonObject& renderableValues)
{
    const QString mesh = renderableValues.value(MESH_PROPERTY).toString();
    if (mesh.startsWith(IMPORTED_MESH_PREFIX) == false)
    {
        return false;
    }
    const QString uuid = mesh.mid(IMPORTED_MESH_PREFIX.size());
    return QUuid(uuid).toString(QUuid::WithoutBraces) == uuid;
}

WorldSceneSlotRecord GetWorldSceneSlotRecord(const QJsonObject& entity)
{
    if (entity.value(SCENE_MEMBER).isObject() == true)
    {
        return WorldSceneSlotRecord::SceneMember;
    }
    return IsWorldImportedRenderable(GetRenderableValues(entity)) == true ? WorldSceneSlotRecord::Renderable
                                                                          : WorldSceneSlotRecord::None;
}

bool HasWorldSceneSlot(const QJsonObject& entity)
{
    return GetWorldSceneSlotRecord(entity) != WorldSceneSlotRecord::None;
}

QJsonObject ReadWorldSceneSlot(const QJsonObject& entity)
{
    switch (GetWorldSceneSlotRecord(entity))
    {
        case WorldSceneSlotRecord::SceneMember:
            return entity.value(SCENE_MEMBER).toObject();
        case WorldSceneSlotRecord::Renderable: {
            QJsonObject slot = GetRenderableValues(entity);
            slot.remove(VISIBLE_PROPERTY);
            return slot;
        }
        case WorldSceneSlotRecord::None:
            break;
    }
    return {};
}

void WriteWorldSceneSlot(QJsonObject& inoutEntity, const QJsonObject& slot)
{
    switch (GetWorldSceneSlotRecord(inoutEntity))
    {
        case WorldSceneSlotRecord::SceneMember:
            inoutEntity.insert(SCENE_MEMBER, slot);
            break;
        case WorldSceneSlotRecord::Renderable: {
            QJsonObject components = inoutEntity.value(COMPONENTS_MEMBER).toObject();
            const bool isVisible = GetRenderableValues(inoutEntity).value(VISIBLE_PROPERTY).toBool();
            components.insert(GetWorldRenderableComponentId(), MakeWorldImportedRenderable(slot, isVisible));
            inoutEntity.insert(COMPONENTS_MEMBER, components);
            break;
        }
        case WorldSceneSlotRecord::None:
            break;
    }
}

QJsonObject MakeWorldImportedRenderable(const QJsonObject& slot, bool isVisible)
{
    QJsonObject values = slot;
    values.insert(VISIBLE_PROPERTY, isVisible);
    return values;
}

bool IsWorldSceneSlotMarkedHidden(const QJsonObject& entity)
{
    switch (GetWorldSceneSlotRecord(entity))
    {
        case WorldSceneSlotRecord::SceneMember:
            return entity.value(WORLD_ENTITY_VISIBLE) == QJsonValue(false);
        case WorldSceneSlotRecord::Renderable:
            return GetRenderableValues(entity).value(VISIBLE_PROPERTY) != QJsonValue(true);
        case WorldSceneSlotRecord::None:
            break;
    }
    return false;
}

void SetWorldSceneSlotVisible(QJsonObject& inoutEntity, bool isVisible)
{
    switch (GetWorldSceneSlotRecord(inoutEntity))
    {
        case WorldSceneSlotRecord::SceneMember:
            if (isVisible == true)
            {
                inoutEntity.remove(WORLD_ENTITY_VISIBLE);
            }
            else
            {
                inoutEntity.insert(WORLD_ENTITY_VISIBLE, false);
            }
            break;
        case WorldSceneSlotRecord::Renderable: {
            QJsonObject components = inoutEntity.value(COMPONENTS_MEMBER).toObject();
            QJsonObject values = GetRenderableValues(inoutEntity);
            values.insert(VISIBLE_PROPERTY, isVisible);
            components.insert(GetWorldRenderableComponentId(), values);
            inoutEntity.insert(COMPONENTS_MEMBER, components);
            break;
        }
        case WorldSceneSlotRecord::None:
            break;
    }
}

WorldRenderable ReadWorldRenderable(const QJsonObject& entity, const QJsonObject& binding)
{
    const WorldSceneSlotRecord record = GetWorldSceneSlotRecord(entity);
    if (record != WorldSceneSlotRecord::None)
    {
        return {WorldRenderableSource::ImportedMesh, record, ReadWorldSceneSlot(entity)};
    }

    const QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
    const QString component = binding.isEmpty() == true ? GetWorldRenderableComponentId()
                                                        : binding.value(QStringLiteral("component")).toString();
    if (components.contains(component) == false)
    {
        return {};
    }
    const QJsonObject values = components.value(component).toObject();
    if (binding.isEmpty() == true)
    {
        return {WorldRenderableSource::WorldAsset, WorldSceneSlotRecord::None, values};
    }
    QJsonObject properties;
    const QJsonObject mapping = binding.value(QStringLiteral("properties")).toObject();
    for (QJsonObject::const_iterator property = mapping.constBegin(); property != mapping.constEnd(); ++property)
    {
        properties.insert(property.key(), values.value(property.value().toString()));
    }
    return {WorldRenderableSource::WorldAsset, WorldSceneSlotRecord::None, properties};
}
} // namespace ludus::editor
