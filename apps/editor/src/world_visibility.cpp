#include "internal/world_visibility.h"

#include "internal/builtin_world.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
const QString SCENE_MEMBER = QStringLiteral("scene");
const QString PARENT_MEMBER = QStringLiteral("parent");
const QString COMPONENTS_MEMBER = QStringLiteral("components");
const QString VISIBLE_PROPERTY = QStringLiteral("visible");

/// Component and property that hold an authored mesh's visibility, or empty strings when the World binds none.
struct RenderableVisibilityTarget final
{
    QString Component;
    QString Property;
};

RenderableVisibilityTarget GetRenderableVisibilityTarget(const WorldDocument& world, const QJsonObject& binding)
{
    if (binding.isEmpty() == true)
    {
        // Before its preview descriptor is read, a default World's Renderable component is the binding.
        return IsBuiltInWorld(world) == true
                   ? RenderableVisibilityTarget{.Component = GetWorldRenderableComponentId(),
                                                .Property = VISIBLE_PROPERTY,}
                   : RenderableVisibilityTarget{};
    }
    return
    {
        .Component = binding.value(QStringLiteral("component")).toString(),
        .Property = binding.value(QStringLiteral("properties")).toObject().value(VISIBLE_PROPERTY).toString(),
    };
}

bool IsMarkedHidden(const QJsonObject& entity)
{
    return entity.value(WORLD_ENTITY_VISIBLE) == QJsonValue(false);
}
} // namespace

QSet<QString> GetHiddenSceneEntityKeys(const QJsonObject& draft)
{
    // Imported instances exist only in version-1 records, whose key is `id` and whose parent names that key.
    QHash<QString, QString> parents;
    QSet<QString> marked;
    for (const QJsonValue value : draft.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (entity.value(SCENE_MEMBER).isObject() == false)
        {
            continue;
        }
        const QString key = entity.value(QStringLiteral("id")).toString();
        parents.insert(key, entity.value(SCENE_MEMBER).toObject().value(PARENT_MEMBER).toString());
        if (IsMarkedHidden(entity) == true)
        {
            marked.insert(key);
        }
    }
    QSet<QString> hidden;
    if (marked.isEmpty() == true)
    {
        return hidden;
    }
    for (QHash<QString, QString>::const_iterator entry = parents.constBegin(); entry != parents.constEnd(); ++entry)
    {
        // A chain is at most every instance long; the bound stops a malformed cycle.
        QString ancestor = entry.key();
        for (qsizetype depth = 0; depth <= parents.size() && ancestor.isEmpty() == false; ++depth)
        {
            if (marked.contains(ancestor) == true)
            {
                hidden.insert(entry.key());
                break;
            }
            ancestor = parents.value(ancestor);
        }
    }
    return hidden;
}

WorldEntityVisibility GetWorldEntityVisibility(const WorldDocument& world,
                                               const QJsonObject& entity,
                                               const QJsonObject& renderableBinding,
                                               const QSet<QString>& hiddenSceneKeys)
{
    if (entity.value(SCENE_MEMBER).isObject() == true)
    {
        if (IsMarkedHidden(entity) == true)
        {
            return WorldEntityVisibility::Hidden;
        }
        return hiddenSceneKeys.contains(world.GetEntityKey(entity)) == true ? WorldEntityVisibility::HiddenByParent
                                                                            : WorldEntityVisibility::Visible;
    }
    const RenderableVisibilityTarget target = GetRenderableVisibilityTarget(world, renderableBinding);
    const QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
    if (target.Component.isEmpty() == true || target.Property.isEmpty() == true ||
        components.value(target.Component).isObject() == false)
    {
        return WorldEntityVisibility::NotApplicable;
    }
    return components.value(target.Component).toObject().value(target.Property).toBool() == true
               ? WorldEntityVisibility::Visible
               : WorldEntityVisibility::Hidden;
}

bool SetWorldEntitiesVisible(WorldDocument& inoutWorld,
                             const QStringList& keys,
                             bool isVisible,
                             const QJsonObject& renderableBinding,
                             QString& outError)
{
    if (inoutWorld.Loaded() == false)
    {
        outError = QStringLiteral("Open a World before hiding or showing its entities.");
        return false;
    }
    const RenderableVisibilityTarget target = GetRenderableVisibilityTarget(inoutWorld, renderableBinding);
    QJsonObject candidate = inoutWorld.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    QSet<QString> remaining(keys.cbegin(), keys.cend());
    for (qsizetype i = 0; i < entities.size() && remaining.isEmpty() == false; ++i)
    {
        QJsonObject entity = entities[i].toObject();
        if (remaining.remove(inoutWorld.GetEntityKey(entity)) == false)
        {
            continue;
        }
        if (entity.value(SCENE_MEMBER).isObject() == true)
        {
            if (isVisible == true)
            {
                entity.remove(WORLD_ENTITY_VISIBLE);
            }
            else
            {
                entity.insert(WORLD_ENTITY_VISIBLE, false);
            }
        }
        else
        {
            QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
            if (target.Component.isEmpty() == true || target.Property.isEmpty() == true ||
                components.value(target.Component).isObject() == false)
            {
                outError = QStringLiteral("“%1” has no mesh to hide. Switch lights in the Lights list, or select only "
                                          "imported meshes and Renderable entities.")
                               .arg(entity.value(QStringLiteral("name")).toString());
                return false;
            }
            QJsonObject values = components.value(target.Component).toObject();
            values.insert(target.Property, isVisible);
            components.insert(target.Component, values);
            entity.insert(COMPONENTS_MEMBER, components);
        }
        entities[i] = entity;
    }
    if (remaining.isEmpty() == false)
    {
        outError = QStringLiteral("An entity to hide or show is no longer in this World. Select it again.");
        return false;
    }
    candidate.insert(QStringLiteral("entities"), entities);
    return inoutWorld.Restore(candidate, outError, isVisible == true ? "Show Entities" : "Hide Entities");
}

bool IsWorldEntityVisibleMemberValid(const QJsonObject& entity, QString& outError)
{
    if (entity.contains(WORLD_ENTITY_VISIBLE) == false)
    {
        return true;
    }
    if (entity.value(SCENE_MEMBER).isObject() == false)
    {
        outError = QStringLiteral("Only an imported scene instance has an entity-level \"visible\" member. Hide an "
                                  "authored mesh with its Renderable component's Visible property.");
        return false;
    }
    if (IsMarkedHidden(entity) == false)
    {
        outError = QStringLiteral("An imported instance's \"visible\" member is written only as false. Remove it to "
                                  "show the instance.");
        return false;
    }
    return true;
}
} // namespace ludus::editor
