#include "internal/world_play_behavior.h"

#include "internal/world_document.h"

#include <ludus/content/scene_format/playable_world.h>

#include <QCryptographicHash>
#include <QHash>
#include <QRegularExpression>

namespace ludus::editor
{
bool EncodeWorldPlayBehaviors(const WorldDocument& world,
                              const QByteArray& cookedPackage,
                              QJsonArray& inoutEntities,
                              QJsonObject& outPackage,
                              QString& outError)
{
    using namespace Qt::StringLiterals;
    const QString componentId = QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data());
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
        if (components.contains(componentId) == false)
        {
            continue;
        }
        const QJsonObject behavior = components.value(componentId).toObject();
        const QString key = world.GetEntityKey(entity);
        const QString assetText = behavior.value("asset"_L1).toString();
        constexpr foundation::int32 HEX_BASE = 16;
        const foundation::uint64 asset = assetText.toULongLong(nullptr, HEX_BASE);
        const foundation::uint64 revision = behavior.value("revision"_L1).toString().toULongLong();
        if (assetPattern.match(assetText).hasMatch() == false || asset == 0 || revision == 0)
        {
            outError =
                QStringLiteral(
                    "%1 / Interact Behavior: enter the entrypoint asset ID and revision from the script package.")
                    .arg(key);
            return false;
        }
        const QJsonObject target = preparedById.value(behavior.value("light"_L1).toString());
        if (target.value("light"_L1).toObject().value("enabled"_L1).toBool() == false)
        {
            outError = QStringLiteral("%1 / Interact Behavior: choose an enabled World Light as the target.").arg(key);
            return false;
        }
        const QJsonObject position = components.value("transform"_L1).toObject();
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
        QJsonObject record = inoutEntities[index].toObject();
        record.insert(componentId,
                      QJsonObject{{"asset"_L1, QString::number(asset)},
                                  {"revision"_L1, QString::number(revision)},
                                  {"light"_L1, target.value("lightSourceId"_L1)},
                                  {"position"_L1, origin},
                                  {"reach"_L1, reachMetres}});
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
