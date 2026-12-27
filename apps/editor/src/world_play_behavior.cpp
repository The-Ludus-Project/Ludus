#include "internal/world_play_behavior.h"

#include "internal/world_document.h"

#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/world_celestial_light.h"

#include <ludus/content/scene_format/playable_world.h>

#include <QCryptographicHash>
#include <QHash>
#include <QRegularExpression>

namespace ludus::editor
{
bool CanToggleWorldLight(const QJsonObject& entity)
{
    using namespace Qt::StringLiterals;
    const QJsonObject light = entity.value("components"_L1).toObject().value("light"_L1).toObject();
    return light.value("enabled"_L1).toBool() == true && light.value("intensity"_L1).toDouble() > 0 &&
           (light.value("r"_L1).toDouble() > 0 || light.value("g"_L1).toDouble() > 0 ||
            light.value("b"_L1).toDouble() > 0) &&
           light.value("bakeAlwaysOn"_L1).toBool() == false && IsWorldEarthLight(light) == false &&
           IsWorldCustomOrbitLight(light) == false;
}

namespace
{
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the rule owner and its resolved light.
QString GetSwitchRepair(const QJsonObject& owner, const QJsonObject& target)
{
    using namespace Qt::StringLiterals;
    namespace format = content::scene_format;
    const QJsonObject components = owner.value("components"_L1).toObject();
    const QJsonObject rule = components.value(QString::fromLatin1(format::PLAYABLE_ON_INTERACT.data())).toObject();
    if (components.value("transform"_L1).toObject().isEmpty() == true ||
        rule.value("action"_L1).toString() != QString::fromLatin1(format::PLAYABLE_TOGGLE_LIGHT.data()))
    {
        return QStringLiteral("Add a Transform and choose Toggle Light.");
    }
    if (CanToggleWorldLight(target) == false)
    {
        const QString targetKey = rule.value("light"_L1).toString();
        return QStringLiteral("Choose an enabled, non-baked Light with positive brightness. Current target: %1.")
            .arg(targetKey.isEmpty() == true ? QStringLiteral("None") : targetKey);
    }
    const foundation::float64 reach = rule.value("reach"_L1).toDouble();
    if (reach < static_cast<foundation::float64>(format::MIN_PLAYABLE_INTERACT_REACH_METRES) ||
        reach > static_cast<foundation::float64>(format::MAX_PLAYABLE_INTERACT_REACH_METRES))
    {
        return QStringLiteral("Set Reach between 0.1 and 10 metres.");
    }
    return {};
}
} // namespace

QString FindWorldSwitchProblem(const WorldDocument& world, QString& outRepair)
{
    using namespace Qt::StringLiterals;
    outRepair.clear();
    const QJsonArray entities = world.Draft().value("entities"_L1).toArray();
    const QString component = QString::fromLatin1(content::scene_format::PLAYABLE_ON_INTERACT.data());
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QJsonValue rule = entity.value("components"_L1).toObject().value(component);
        if (rule.isObject() == false)
        {
            continue;
        }
        outRepair = GetSwitchRepair(entity, world.Entity(rule.toObject().value("light"_L1).toString()));
        if (outRepair.isEmpty() == false)
        {
            return world.GetEntityKey(entity);
        }
    }
    return {};
}

bool EncodeWorldPlaySwitches(const WorldDocument& world,
                             QJsonArray& inoutEntities,
                             bool& outHasSwitches,
                             QString& outError)
{
    using namespace Qt::StringLiterals;
    namespace format = content::scene_format;
    const QString component = QString::fromLatin1(format::PLAYABLE_ON_INTERACT.data());
    const QJsonArray authored = world.Draft().value("entities"_L1).toArray();
    QHash<QString, qsizetype> entityIndices;
    for (qsizetype index = 0; index < authored.size(); ++index)
    {
        entityIndices.insert(world.GetEntityKey(authored[index].toObject()), index);
    }
    outHasSwitches = false;
    for (qsizetype index = 0; index < authored.size(); ++index)
    {
        const QJsonObject entity = authored[index].toObject();
        const QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(component) == false)
        {
            continue;
        }
        const QString key = world.GetEntityKey(entity);
        const QJsonObject rule = components.value(component).toObject();
        const QJsonObject transform = components.value("transform"_L1).toObject();
        const qsizetype targetIndex = entityIndices.value(rule.value("light"_L1).toString(), -1);
        const QJsonObject authoredTarget = targetIndex >= 0 ? authored[targetIndex].toObject() : QJsonObject{};
        const QString repair = GetSwitchRepair(entity, authoredTarget);
        if (repair.isEmpty() == false)
        {
            outError = QStringLiteral("%1 / On Interact: %2").arg(key, repair);
            return false;
        }
        const foundation::float64 reach = rule.value("reach"_L1).toDouble();
        const QJsonObject target = inoutEntities[targetIndex].toObject();
        QJsonObject record = inoutEntities[index].toObject();
        record.insert(
            component,
            QJsonObject{
                {"action"_L1, rule.value("action"_L1)},
                {"switch"_L1, QString::number(ComputeEntitySourceId(key))},
                {"light"_L1, target.value("lightSourceId"_L1)},
                {"position"_L1, QJsonArray{transform.value("x"_L1), transform.value("y"_L1), transform.value("z"_L1)}},
                {"reach"_L1, reach},
                {"startsOff"_L1,
                 target.value("light"_L1)
                     .toObject()
                     .value(QString::fromLatin1(format::PLAYABLE_LIGHT_STARTS_OFF.data()))
                     .toBool()}});
        inoutEntities.replace(index, record);
        outHasSwitches = true;
    }
    return true;
}

namespace
{
/// Explain why an authored entity cannot be the door of a behavior. Empty when it can.
QString GetDoorRepair(const QJsonObject& door)
{
    using namespace Qt::StringLiterals;
    const QJsonObject components = door.value("components"_L1).toObject();
    if (components.value("renderable"_L1).toObject().value("visible"_L1).toBool() == false)
    {
        return QStringLiteral("choose a visible entity with geometry as the Door, or clear it");
    }
    if (components.contains(GetStaticColliderComponentId()) == false)
    {
        return QStringLiteral("add a Static Collider to the Door, so it blocks the way until it opens");
    }
    if (components.contains(QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data())) == true)
    {
        return QStringLiteral("remove Interact Sequence from the Door, or choose another Door");
    }
    return {};
}
} // namespace

QString FindFlashlightProblem(const WorldDocument& world, QString& outField, QString& outRepair)
{
    using namespace Qt::StringLiterals;
    const QJsonArray entities = world.Draft().value("entities"_L1).toArray();
    bool hasFlashlight = false;
    for (const QJsonValue value : entities)
    {
        const QJsonObject owner = value.toObject();
        const QJsonObject components = owner.value("components"_L1).toObject();
        if (components.contains("flashlight"_L1) == false)
        {
            continue;
        }
        const QString key = world.GetEntityKey(owner);
        const QJsonObject rule = components.value("flashlight"_L1).toObject();
        const auto reject = [&](QLatin1StringView field, const QString& message) {
            outField = field;
            outRepair = QStringLiteral("%1 / Flashlight / %2: %3").arg(key, outField, message);
            return key;
        };
        if (hasFlashlight == true || components.contains("interactBehavior"_L1) == true)
        {
            return reject("player"_L1,
                          QStringLiteral("Keep one Flashlight per World on an entity without Interact Behavior."));
        }
        hasFlashlight = true;
        if (world.Entity(rule.value("player"_L1).toString())
                .value("components"_L1)
                .toObject()
                .contains("firstPersonPlayer"_L1) == false)
        {
            return reject("player"_L1, QStringLiteral("Choose the First Person Player whose view carries this light."));
        }
        const QString pickup = rule.value("pickup"_L1).toString();
        const QJsonObject prop = world.Entity(pickup).value("components"_L1).toObject();
        if (rule.value("carryOnly"_L1).toBool() == true)
        {
            if (pickup.isEmpty() == false)
            {
                return reject("pickup"_L1, QStringLiteral("Clear Pickup or uncheck Carry in only to collect it here."));
            }
        }
        else if (prop.value("renderable"_L1).toObject().value("visible"_L1).toBool() == false ||
                 prop.contains("transform"_L1) == false || prop.contains(GetStaticColliderComponentId()) == true ||
                 prop.contains("interactSequence"_L1) == true)
        {
            return reject("pickup"_L1,
                          QStringLiteral(
                              "Choose a visible prop with a Transform, without Static Collider or Interact Sequence."));
        }
        const QString lightKey = rule.value("light"_L1).toString();
        const QJsonObject target = world.Entity(lightKey);
        const QJsonObject light = target.value("components"_L1).toObject().value("light"_L1).toObject();
        if (CanToggleWorldLight(target) == false || light.value("kind"_L1).toString() != "spot"_L1 ||
            light.value("flicker"_L1).toObject().value("enabled"_L1).toBool() == true ||
            light.value(WORLD_LIGHT_FIXTURE_MESH).toString().isEmpty() == false)
        {
            return reject("light"_L1,
                          QStringLiteral("Choose an enabled Spot Light with positive brightness, no bake, fixture mesh "
                                         "or flicker. Current target: %1.")
                              .arg(lightKey));
        }
        for (const QJsonValue other : entities)
        {
            const QJsonObject parts = other.toObject().value("components"_L1).toObject();
            if (parts.value("interactBehavior"_L1).toObject().value("light"_L1).toString() == lightKey ||
                parts.value("onInteract"_L1).toObject().value("light"_L1).toString() == lightKey)
            {
                return reject("light"_L1, QStringLiteral("Choose a dedicated Spot Light that no other rule controls."));
            }
        }
    }
    return {};
}

namespace
{
QJsonObject EncodeFlashlight(const QJsonObject& rule)
{
    using namespace Qt::StringLiterals;
    constexpr foundation::float64 SHOULDER_METRES = 0.2;
    const foundation::float64 shift =
        rule.value("attachment"_L1).toString() == "Right shoulder"_L1 ? SHOULDER_METRES : 0;
    return {{"player"_L1, rule.value("player"_L1)},
            {"pickup"_L1, rule.value("pickup"_L1)},
            {"action"_L1, rule.value("action"_L1)},
            {"startsOn"_L1, rule.value("startsOn"_L1)},
            {"offsetView"_L1,
             QJsonArray{rule.value("offsetX"_L1).toDouble() + shift,
                        rule.value("offsetY"_L1).toDouble() - shift,
                        rule.value("offsetZ"_L1)}}};
}
} // namespace

bool EncodeWorldPlayBehaviors(const WorldDocument& world,
                              const QByteArray& cookedPackage,
                              QJsonArray& inoutEntities,
                              QJsonObject& outPackage,
                              QString& outError)
{
    using namespace Qt::StringLiterals;
    const QString componentId = QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data());
    QString field;
    if (FindFlashlightProblem(world, field, outError).isEmpty() == false)
    {
        return false;
    }
    const QJsonArray authoredEntities = world.Draft().value("entities"_L1).toArray();
    QHash<QString, QJsonObject> preparedById;
    for (const QJsonValue entity : inoutEntities)
    {
        const QJsonObject record = entity.toObject();
        preparedById.insert(record.value("id"_L1).toString(), record);
    }
    const QRegularExpression assetPattern(QStringLiteral("^[0-9a-f]{16}$"));
    bool hasBinding = false;
    for (qsizetype index = 0; index < authoredEntities.size(); ++index)
    {
        const QJsonObject entity = authoredEntities[index].toObject();
        const QJsonObject components = entity.value("components"_L1).toObject();
        const bool isFlashlight = components.contains("flashlight"_L1);
        if (isFlashlight == false && components.contains(componentId) == false)
        {
            continue;
        }
        const QJsonObject behavior = isFlashlight == true ? components.value("flashlight"_L1).toObject()
                                                          : components.value(componentId).toObject();
        const QString key = world.GetEntityKey(entity);
        const QString assetText = behavior.value("asset"_L1).toString();
        constexpr foundation::int32 HEX_BASE = 16;
        const foundation::uint64 asset = assetText.toULongLong(nullptr, HEX_BASE);
        const foundation::uint64 revision = behavior.value("revision"_L1).toString().toULongLong();
        if (assetPattern.match(assetText).hasMatch() == false || asset == 0 || revision == 0)
        {
            outError =
                QStringLiteral("%1 / %2: enter the entrypoint asset ID and revision from the script package.")
                    .arg(key,
                         isFlashlight == true ? QStringLiteral("Flashlight") : QStringLiteral("Interact Behavior"));
            return false;
        }
        const QJsonObject target = preparedById.value(behavior.value("light"_L1).toString());
        if (target.value("light"_L1).toObject().value("enabled"_L1).toBool() == false)
        {
            outError = QStringLiteral("%1 / Interact Behavior: choose an enabled World Light as the target.").arg(key);
            return false;
        }
        const QString pickup = behavior.value("pickup"_L1).toString();
        const QJsonObject originComponents =
            pickup.isEmpty() == true ? components : world.Entity(pickup).value("components"_L1).toObject();
        const QJsonObject position = originComponents.value("transform"_L1).toObject();
        if (position.isEmpty() == true)
        {
            outError = QStringLiteral("%1 / Interact Behavior: add a Transform to place the interaction.").arg(key);
            return false;
        }
        const foundation::float64 reachMetres = behavior.value("reach"_L1).toDouble();
        if (reachMetres < static_cast<foundation::float64>(content::scene_format::MIN_PLAYABLE_INTERACT_REACH_METRES) ||
            reachMetres > static_cast<foundation::float64>(content::scene_format::MAX_PLAYABLE_INTERACT_REACH_METRES))
        {
            outError = QStringLiteral("%1 / Interact Behavior: set Reach between 0.1 and 10 metres.").arg(key);
            return false;
        }
        const QJsonArray origin{position.value("x"_L1).toDouble(),
                                position.value("y"_L1).toDouble(),
                                position.value("z"_L1).toDouble()};
        QJsonObject binding{{"asset"_L1, QString::number(asset)},
                            {"revision"_L1, QString::number(revision)},
                            {"light"_L1, target.value("lightSourceId"_L1)},
                            {"position"_L1, origin},
                            {"reach"_L1, reachMetres}};
        if (isFlashlight == true)
        {
            binding.insert("flashlight"_L1, EncodeFlashlight(behavior));
        }
        const QString doorField = QString::fromLatin1(content::scene_format::PLAYABLE_BEHAVIOR_DOOR.data());
        const QString door = behavior.value(doorField).toString();
        if (door.isEmpty() == false)
        {
            const QString repair = GetDoorRepair(world.Entity(door));
            if (repair.isEmpty() == false)
            {
                outError = QStringLiteral("%1 / Interact Behavior: %2. Current Door: %3.").arg(key, repair, door);
                return false;
            }
            binding.insert(doorField, door);
        }
        QJsonObject record = inoutEntities[index].toObject();
        record.insert(componentId, binding);
        inoutEntities.replace(index, record);
        hasBinding = true;
    }
    if (hasBinding == true)
    {
        if (cookedPackage.isEmpty() == true)
        {
            outError =
                QStringLiteral("Set up ludus.scripts.json and cook the project's World Interact package in Scripts.");
            return false;
        }
        outPackage = QJsonObject{
            {"bytes"_L1, QString::fromLatin1(cookedPackage.toHex())},
            {"sha256"_L1,
             QString::fromLatin1(QCryptographicHash::hash(cookedPackage, QCryptographicHash::Sha256).toHex())}};
    }
    return true;
}
} // namespace ludus::editor
