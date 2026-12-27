#include "internal/render_logic_sources.h"

#include <QJsonArray>
#include <QJsonDocument>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString ENTITY_CHANNEL = QStringLiteral("entity");
const QString COLLECTION_CHANNEL = QStringLiteral("collection");
const QString SETTING_CHANNEL = QStringLiteral("setting");
const QString HOST_CHANNEL = QStringLiteral("host");
const QString MEMBERSHIP = QStringLiteral("Membership");
const QString TOPOLOGY = QStringLiteral("Topology");
const QString TRANSFORM = QStringLiteral("transform");
const QStringList LIGHT_COMPONENTS{QStringLiteral("light"), QStringLiteral("luminaire")};
const QStringList GEOMETRY_COMPONENTS{QStringLiteral("renderable")};
/// Imported slot of older Worlds, which later ones keep in `renderable` (internal/world_renderable.h).
const QString SCENE_MEMBER = QStringLiteral("scene");
const QString PLACEMENT = QStringLiteral("Placement");
const QString MATERIAL = QStringLiteral("Material");
const QStringList PLACEMENT_FIELDS{QStringLiteral("position"),
                                   QStringLiteral("rotation"),
                                   QStringLiteral("scale"),
                                   QStringLiteral("parent")};
const QStringList MATERIAL_FIELDS{QStringLiteral("texture"),
                                  QStringLiteral("material"),
                                  QStringLiteral("r"),
                                  QStringLiteral("g"),
                                  QStringLiteral("b"),
                                  QStringLiteral("coating"),
                                  QStringLiteral("project_brdf"),
                                  QStringLiteral("hair_card"),
                                  QStringLiteral("skin"),
                                  QStringLiteral("eye"),
                                  QStringLiteral("emission_mode")};
/// Deepest parent chain whose motion a watched entity follows.
constexpr int32 MAX_PARENTS = 64;

[[nodiscard]] QJsonArray GetEntities(const QJsonObject& world)
{
    return world.value(QStringLiteral("entities")).toArray();
}

[[nodiscard]] QJsonObject FindEntity(const QJsonObject& world, const QString& key)
{
    const QJsonArray entities = GetEntities(world);
    for (const QJsonValueConstRef value : entities)
    {
        const QJsonObject entity = value.toObject();
        if (GetRenderLogicEntityKey(entity) == key)
        {
            return entity;
        }
    }
    return {};
}

/// Components of an entity, with an older World's imported slot as one of them.
[[nodiscard]] QJsonObject GetComponents(const QJsonObject& entity)
{
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    if (entity.contains(SCENE_MEMBER) == true)
    {
        QJsonObject renderable = components.value(GEOMETRY_COMPONENTS.first()).toObject();
        const QJsonObject slot = entity.value(SCENE_MEMBER).toObject();
        for (QJsonObject::const_iterator field = slot.constBegin(); field != slot.constEnd(); ++field)
        {
            renderable.insert(field.key(), field.value());
        }
        components.insert(GEOMETRY_COMPONENTS.first(), renderable);
    }
    return components;
}

/// The members of an entity that one kind of change covers.
[[nodiscard]] QJsonObject SelectChange(const QJsonObject& entity, const QString& change)
{
    const QJsonObject components = GetComponents(entity);
    QJsonObject selected;
    for (QJsonObject::const_iterator component = components.constBegin(); component != components.constEnd();
         ++component)
    {
        if (GEOMETRY_COMPONENTS.contains(component.key()) == false)
        {
            const QString kind = component.key() == TRANSFORM                         ? PLACEMENT
                                 : LIGHT_COMPONENTS.contains(component.key()) == true ? QStringLiteral("Light")
                                                                                      : TOPOLOGY;
            if (kind == change)
            {
                selected.insert(component.key(), component.value());
            }
            continue;
        }
        // A colour, material or placement edit keeps the geometry.
        QJsonObject covered;
        const QJsonObject fields = component.value().toObject();
        for (QJsonObject::const_iterator field = fields.constBegin(); field != fields.constEnd(); ++field)
        {
            const QString kind = PLACEMENT_FIELDS.contains(field.key()) == true  ? PLACEMENT
                                 : MATERIAL_FIELDS.contains(field.key()) == true ? MATERIAL
                                                                                 : TOPOLOGY;
            if (kind == change)
            {
                covered.insert(field.key(), field.value());
            }
        }
        selected.insert(component.key(), covered);
    }
    return selected;
}

/// SelectChange, with the placement of every parent.
[[nodiscard]] QJsonArray SelectEntityChange(const QJsonObject& world, QJsonObject entity, const QString& change)
{
    QJsonArray selected;
    for (int32 depth = 0; depth < MAX_PARENTS && entity.isEmpty() == false; ++depth)
    {
        selected.append(SelectChange(entity, change));
        const QString parent = GetComponents(entity)
                                   .value(GEOMETRY_COMPONENTS.first())
                                   .toObject()
                                   .value(QStringLiteral("parent"))
                                   .toString();
        entity = change == PLACEMENT && parent.isEmpty() == false ? FindEntity(world, parent) : QJsonObject();
    }
    return selected;
}

[[nodiscard]] QStringList GetCollectionComponents(const QString& collection)
{
    return collection == QStringLiteral("AnyLight")      ? LIGHT_COMPONENTS
           : collection == QStringLiteral("AnyGeometry") ? GEOMETRY_COMPONENTS
                                                         : collection.split(QLatin1Char('+'));
}

[[nodiscard]] bool IsMember(const QJsonObject& entity, const QStringList& anyOf, bool shouldHaveEvery)
{
    const QJsonObject components = GetComponents(entity);
    qsizetype found = 0;
    for (const QString& name : anyOf)
    {
        found += components.contains(name) == true ? 1 : 0;
    }
    return shouldHaveEvery == true ? found == anyOf.size() : found != 0;
}

/// Split "entity:<key>:<subject>"; a version-1 key may itself contain a colon.
struct Channel final
{
    explicit Channel(const QString& text)
    {
        const qsizetype first = text.indexOf(QLatin1Char(':'));
        const qsizetype last = text.lastIndexOf(QLatin1Char(':'));
        Kind = text.first(first < 0 ? 0 : first);
        Target = last > first ? text.sliced(first + 1, last - first - 1) : QString();
        Subject = text.sliced(last + 1);
    }

    QString Kind;
    QString Target;
    QString Subject;
};
} // namespace

QVector<RenderLogicField> ReadRenderLogicFields(const QJsonObject& logic)
{
    QVector<RenderLogicField> fields;
    for (const QJsonValueConstRef value : logic.value(QStringLiteral("slots")).toArray())
    {
        const QJsonObject slot = value.toObject();
        const QJsonObject link = slot.value(QStringLiteral("field")).toObject();
        if (link.isEmpty() == false)
        {
            fields.append(
            {
                .Variable = slot.value(QStringLiteral("id")).toString(),
                .Entity = link.value(QStringLiteral("entity")).toString(),
                .Component = link.value(QStringLiteral("component")).toString(),
                .Field = link.value(QStringLiteral("field")).toString(),
            });
        }
    }
    return fields;
}

QString GetRenderLogicEntityKey(const QJsonObject& entity)
{
    const QString uuid = entity.value(QStringLiteral("uuid")).toString();
    return uuid.isEmpty() == false ? uuid : entity.value(QStringLiteral("id")).toString();
}

QString GetRenderLogicEntityName(const QJsonObject& entity)
{
    const QString name = entity.value(QStringLiteral("name")).toString();
    const QString label = entity.value(QStringLiteral("label")).toString();
    return name.isEmpty() == false ? name : label.isEmpty() == false ? label : GetRenderLogicEntityKey(entity);
}

QVector<QJsonObject> GetRenderLogicEntities(const QJsonObject& world)
{
    QVector<QJsonObject> entities;
    for (const QJsonValueConstRef value : GetEntities(world))
    {
        entities.append(value.toObject());
    }
    return entities;
}

QVector<RenderLogicEntityField> GetRenderLogicEntityFields(const QJsonObject& entity)
{
    QVector<RenderLogicEntityField> fields;
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    for (QJsonObject::const_iterator component = components.constBegin(); component != components.constEnd();
         ++component)
    {
        const QJsonObject members = component.value().toObject();
        for (QJsonObject::const_iterator field = members.constBegin(); field != members.constEnd(); ++field)
        {
            if (field.value().isDouble() == true || field.value().isBool() == true)
            {
                fields.append(
                {
                    .Component = component.key(),
                    .Field = field.key(),
                    .Value = field.value().isBool() == true ? (field.value().toBool() == true ? 1.0 : 0.0)
                                                            : field.value().toDouble(),
                    .IsSwitch = field.value().isBool(),
                });
            }
        }
    }
    return fields;
}

QString DescribeRenderLogicChannel(const QString& channel, const QJsonObject& world)
{
    const Channel parts(channel);
    if (parts.Kind == ENTITY_CHANNEL)
    {
        const QJsonObject entity = FindEntity(world, parts.Target);
        return QStringLiteral("%1 · %2").arg(entity.isEmpty() == true ? parts.Target : GetRenderLogicEntityName(entity),
                                             parts.Subject);
    }
    if (parts.Kind == COLLECTION_CHANNEL)
    {
        const QString collection = parts.Target == QStringLiteral("AnyLight")      ? QStringLiteral("Any light")
                                   : parts.Target == QStringLiteral("AnyGeometry") ? QStringLiteral("Any geometry")
                                                                                   : parts.Target;
        return QStringLiteral("%1 · %2").arg(collection, parts.Subject);
    }
    if (parts.Kind == SETTING_CHANNEL)
    {
        return QStringLiteral("Setting %1").arg(parts.Subject.section(QLatin1Char('.'), 1));
    }
    return parts.Kind == HOST_CHANNEL ? parts.Subject : channel;
}

void RenderLogicSources::Reset()
{
    *this = RenderLogicSources();
}

void RenderLogicSources::Follow(const QVector<RenderLogicField>& fields, const QStringList& channels)
{
    mFields = fields;
    mChannels = channels;
    const QStringList known = mContents.keys();
    for (const QString& channel : known)
    {
        if (channels.contains(channel) == false)
        {
            mContents.remove(channel);
        }
    }
}

void RenderLogicSources::readFields()
{
    mValues.clear();
    mOrigins.clear();
    for (const RenderLogicField& link : mFields)
    {
        const QJsonObject entity = FindEntity(mWorld, link.Entity);
        const QJsonValue value =
            entity.value(QStringLiteral("components")).toObject().value(link.Component).toObject().value(link.Field);
        mOrigins.insert(
            link.Variable,
            QStringLiteral("%1 · %2").arg(entity.isEmpty() == true ? link.Entity : GetRenderLogicEntityName(entity),
                                          link.Field));
        if (value.isDouble() == true || value.isBool() == true)
        {
            mValues.insert(link.Variable,
                           value.isBool() == true ? (value.toBool() == true ? 1.0 : 0.0) : value.toDouble());
        }
    }
}

QByteArray RenderLogicSources::getContent(const QString& channel, const QMap<QString, QByteArray>& settings) const
{
    const Channel parts(channel);
    if (parts.Kind == SETTING_CHANNEL)
    {
        // `setting:<event>.<name>` names a setting of the shown graph, shared by every event that watches it.
        return settings.value(parts.Subject.section(QLatin1Char('.'), 1));
    }
    QJsonArray content;
    if (parts.Kind == ENTITY_CHANNEL)
    {
        const QJsonObject entity = FindEntity(mWorld, parts.Target);
        const QString component = parts.Subject.section(QLatin1Char('.'), 0, 0);
        const QString field = parts.Subject.section(QLatin1Char('.'), 1);
        content.append(entity.isEmpty() == false);
        content.append(
            field.isEmpty() == true
                ? QJsonValue(SelectEntityChange(mWorld, entity, parts.Subject))
                : entity.value(QStringLiteral("components")).toObject().value(component).toObject().value(field));
    }
    else if (parts.Kind == COLLECTION_CHANNEL)
    {
        const QStringList components = GetCollectionComponents(parts.Target);
        const bool isListed = parts.Target.startsWith(QStringLiteral("Any")) == false;
        const QJsonArray entities = GetEntities(mWorld);
        for (const QJsonValueConstRef value : entities)
        {
            const QJsonObject entity = value.toObject();
            if (IsMember(entity, components, isListed) == true)
            {
                content.append(parts.Subject == MEMBERSHIP
                                   ? QJsonValue(GetRenderLogicEntityKey(entity))
                                   : QJsonValue(SelectEntityChange(mWorld, entity, parts.Subject)));
            }
        }
    }
    return QJsonDocument(content).toJson(QJsonDocument::Compact);
}

QMap<QString, QString> RenderLogicSources::Update(const QJsonObject& world, const QMap<QString, QByteArray>& settings)
{
    mWorld = world;
    readFields();
    QMap<QString, QString> changes;
    for (const QString& channel : mChannels)
    {
        if (channel.startsWith(HOST_CHANNEL) == true)
        {
            // Time and Camera change with a render, which reports them itself.
            continue;
        }
        const QByteArray content = getContent(channel, settings);
        const QMap<QString, QByteArray>::iterator known = mContents.find(channel);
        if (known == mContents.end())
        {
            mContents.insert(channel, content);
        }
        else if (known.value() != content)
        {
            known.value() = content;
            changes.insert(channel, DescribeRenderLogicChannel(channel, world) + QStringLiteral(" changed"));
        }
    }
    return changes;
}
} // namespace ludus::editor
