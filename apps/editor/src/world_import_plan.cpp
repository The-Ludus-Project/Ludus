#include "internal/world_import_plan.h"

#include "internal/builtin_world.h"
#include "internal/world_document.h"
#include "internal/world_renderable.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_format/playable_world.h>

#include <QHash>
#include <QSet>
#include <QStringList>

#include <utility>

namespace ludus::editor
{
namespace
{
using content::scene_cook::SourceComponent;
using content::scene_cook::SourceComponentDefinition;

const QString COMPONENTS_MEMBER = QStringLiteral("components");
const QString SOURCE_NODE_MEMBER = QStringLiteral("source_node");
/// Most entities one preview line names.
constexpr qsizetype MAX_NAMED_ENTITIES = 12;

QString GetWorldComponentId(SourceComponent component)
{
    switch (component)
    {
        case SourceComponent::StaticCollider:
            return GetStaticColliderComponentId();
        case SourceComponent::AlwaysLoaded:
            return GetAlwaysLoadedComponentId();
    }
    return {};
}

/// Component a new entity starts with when the import adds it.
QJsonObject MakeComponentValues(const QJsonObject& definition)
{
    QJsonObject values;
    for (const QJsonValue value : definition.value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        values.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
    }
    return values;
}

QString DescribeDecision(const QString& label, ImportComponentAction action)
{
    switch (action)
    {
        case ImportComponentAction::Add:
            return QStringLiteral("add %1").arg(label);
        case ImportComponentAction::Keep:
            return QStringLiteral("keep %1").arg(label);
        case ImportComponentAction::LeaveOff:
            return QStringLiteral("leave %1 off, because it was removed in the World").arg(label);
        case ImportComponentAction::KeepUndeclared:
            return QStringLiteral("keep %1, which the source no longer declares; remove it in the World if it is "
                                  "unwanted")
                .arg(label);
        case ImportComponentAction::Unread:
            return QStringLiteral("leave %1 as it is, because its source value is invalid").arg(label);
        case ImportComponentAction::Unavailable:
            return QStringLiteral("leave %1 out, because this World's component schema does not define it").arg(label);
        case ImportComponentAction::LeaveOffWater:
            return QStringLiteral("leave %1 off, because the entity is a Fluid Surface").arg(label);
    }
    return {};
}

/// Names joined with commas, cut to a readable count.
QString JoinNames(const QStringList& names)
{
    const QString shown = names.mid(0, MAX_NAMED_ENTITIES).join(QStringLiteral(", "));
    return names.size() <= MAX_NAMED_ENTITIES
               ? shown
               : QStringLiteral("%1 and %2 more").arg(shown).arg(names.size() - MAX_NAMED_ENTITIES);
}
} // namespace

QList<ImportComponentDecision>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the plan entry, then the entity's current components.
ResolveImportComponents(const WorldDocument& world, const QJsonObject& entry, const QJsonObject& components)
{
    QList<ImportComponentDecision> decisions;
    const QJsonArray declared = entry.value(QStringLiteral("declared")).toArray();
    const QJsonArray previous = entry.value(QStringLiteral("previous")).toArray();
    const QJsonArray unread = entry.value(QStringLiteral("unread")).toArray();
    for (const SourceComponentDefinition& definition : content::scene_cook::SOURCE_COMPONENTS)
    {
        const QJsonValue name =
            QString::fromLatin1(definition.Name.data(), static_cast<qsizetype>(definition.Name.size()));
        const QString component = GetWorldComponentId(definition.Component);
        const bool isPresent = components.contains(component);
        const bool wasDeclared = previous.contains(name);
        if (unread.contains(name) == true)
        {
            decisions.append({component, ImportComponentAction::Unread});
        }
        else if (declared.contains(name) == false)
        {
            if (wasDeclared == true && isPresent == true)
            {
                decisions.append({component, ImportComponentAction::KeepUndeclared});
            }
        }
        else if (isPresent == true)
        {
            decisions.append({component, ImportComponentAction::Keep});
        }
        else if (world.Component(component).isEmpty() == true)
        {
            decisions.append({component, ImportComponentAction::Unavailable});
        }
        else if (wasDeclared == true)
        {
            decisions.append({component, ImportComponentAction::LeaveOff});
        }
        else if (definition.Component == SourceComponent::StaticCollider &&
                 components.contains(QString::fromLatin1(
                     content::scene_format::PLAYABLE_FLUID_SURFACE.data(),
                     static_cast<qsizetype>(content::scene_format::PLAYABLE_FLUID_SURFACE.size()))) == true)
        {
            decisions.append({component, ImportComponentAction::LeaveOffWater});
        }
        else
        {
            decisions.append({component, ImportComponentAction::Add});
        }
    }
    return decisions;
}

bool ApplyImportPlan(const WorldDocument& world, const QJsonObject& plan, QJsonArray& inoutEntities, QString& outError)
{
    QHash<QString, qsizetype> indices;
    for (qsizetype i = 0; i < inoutEntities.size(); ++i)
    {
        indices.insert(world.GetEntityKey(inoutEntities[i].toObject()), i);
    }
    QJsonArray entities = inoutEntities;
    for (const QJsonValue value : plan.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entry = value.toObject();
        if (entry.value(QStringLiteral("action")).toString() == QStringLiteral("missing"))
        {
            continue;
        }
        const qsizetype index = indices.value(entry.value(QStringLiteral("id")).toString(), -1);
        QJsonObject entity = index < 0 ? QJsonObject() : entities[index].toObject();
        QJsonObject slot = ReadWorldSceneSlot(entity);
        if (slot.isEmpty() == true)
        {
            outError = QStringLiteral("%1 is no longer an imported entity of this World. Preview the import again.")
                           .arg(entry.value(QStringLiteral("name")).toString());
            return false;
        }
        for (const QString& member : {QStringLiteral("mesh"), QStringLiteral("material"), SOURCE_NODE_MEMBER})
        {
            slot.insert(member, entry.value(member));
        }
        WriteWorldSceneSlot(entity, slot);
        QJsonObject components = entity.value(COMPONENTS_MEMBER).toObject();
        for (const ImportComponentDecision& decision : ResolveImportComponents(world, entry, components))
        {
            if (decision.Action == ImportComponentAction::Add)
            {
                components.insert(decision.Component, MakeComponentValues(world.Component(decision.Component)));
            }
        }
        entity.insert(COMPONENTS_MEMBER, components);
        entities[index] = entity;
    }
    inoutEntities = std::move(entities);
    return true;
}

QString DescribeImportPlan(const WorldDocument& world, const QJsonObject& plan)
{
    QStringList added;
    QStringList missing;
    QStringList components;
    qsizetype updated = 0;
    for (const QJsonValue value : plan.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entry = value.toObject();
        const QString action = entry.value(QStringLiteral("action")).toString();
        const QString name = entry.value(QStringLiteral("name")).toString();
        if (action == QStringLiteral("missing"))
        {
            missing.append(name);
            continue;
        }
        const bool isAddition = action == QStringLiteral("add");
        const QJsonObject current =
            isAddition == true
                ? QJsonObject()
                : world.Entity(entry.value(QStringLiteral("id")).toString()).value(COMPONENTS_MEMBER).toObject();
        updated += isAddition == true ? 0 : 1;
        if (isAddition == true)
        {
            added.append(name);
        }
        QStringList decisions;
        for (const ImportComponentDecision& decision : ResolveImportComponents(world, entry, current))
        {
            const QString label = world.Component(decision.Component).value(QStringLiteral("label")).toString();
            decisions.append(DescribeDecision(label.isEmpty() == true ? decision.Component : label, decision.Action));
        }
        if (decisions.isEmpty() == false)
        {
            components.append(QStringLiteral("  %1: %2").arg(name, decisions.join(QStringLiteral("; "))));
        }
    }
    if (added.isEmpty() == true && missing.isEmpty() == true && updated == 0)
    {
        return {};
    }
    QStringList lines{
        QStringLiteral("Entities: %1 added, %2 updated in place, %3 no longer in the source")
            .arg(QString::number(added.size()), QString::number(updated), QString::number(missing.size()))};
    if (added.isEmpty() == false && updated + missing.size() > 0)
    {
        lines.append(QStringLiteral("Added: %1").arg(JoinNames(added)));
    }
    if (missing.isEmpty() == false)
    {
        lines.append(QStringLiteral("No longer in the source, kept unchanged: %1. Delete the entities you no longer "
                                    "want.")
                         .arg(JoinNames(missing)));
    }
    lines.append(components.isEmpty() == true
                     ? QStringLiteral("Components from the source: none")
                     : QStringLiteral("Components from the source:\n") + components.join(QLatin1Char('\n')));
    return lines.join(QLatin1Char('\n'));
}
} // namespace ludus::editor
