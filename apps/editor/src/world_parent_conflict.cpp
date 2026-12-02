#include "internal/world_parent_conflict.h"

#include "internal/world_document.h"

#include <QHash>

namespace ludus::editor
{
namespace
{
QHash<QString, QString> GetParents(const WorldDocument& document, const QJsonObject& world)
{
    QHash<QString, QString> parents;
    for (const QJsonValue& value : world.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject placement = entity.value(QStringLiteral("scene")).toObject();
        if (placement.isEmpty() == false)
        {
            parents.insert(document.GetEntityKey(entity), placement.value(QStringLiteral("parent")).toString());
        }
    }
    return parents;
}

QString FormatParent(const QString& id)
{
    return id.isEmpty() == true ? QStringLiteral("(World root)") : id;
}
} // namespace

QString DescribeWorldParentConflict(const WorldDocument& draft, const QByteArray& diskBytes)
{
    // Scene placements are currently a version-1 extension. The persistent
    // entity key, not the visual tree row, identifies each parent edge.
    if (draft.HasUuidRecords() == true || draft.Draft().contains(QStringLiteral("scene")) == false)
    {
        return {};
    }
    WorldDocument disk = draft;
    QString error;
    if (disk.Load(diskBytes, error) == false)
    {
        return {};
    }
    const QJsonValue sceneId = draft.GetSaved().value(QStringLiteral("scene")).toObject().value(QStringLiteral("id"));
    if (sceneId.isString() == false ||
        sceneId != disk.Draft().value(QStringLiteral("scene")).toObject().value(QStringLiteral("id")) ||
        sceneId != draft.Draft().value(QStringLiteral("scene")).toObject().value(QStringLiteral("id")))
    {
        return {};
    }
    const QHash<QString, QString> savedParents = GetParents(draft, draft.GetSaved());
    const QHash<QString, QString> draftParents = GetParents(draft, draft.Draft());
    QJsonObject candidate = disk.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    QStringList changes;
    bool hasDifferentProposals = false;
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities.at(index).toObject();
        const QString key = disk.GetEntityKey(entity);
        if (savedParents.contains(key) == false || draftParents.contains(key) == false ||
            entity.contains(QStringLiteral("scene")) == false)
        {
            continue;
        }
        QJsonObject placement = entity.value(QStringLiteral("scene")).toObject();
        const QString savedParent = savedParents.value(key);
        const QString draftParent = draftParents.value(key);
        const QString diskParent = placement.value(QStringLiteral("parent")).toString();
        if (savedParent == diskParent && savedParent == draftParent)
        {
            continue;
        }
        changes.append(QStringLiteral("%1\n  Saved parent  %2\n  On disk  %3\n  Pending draft  %4")
                           .arg(key, FormatParent(savedParent), FormatParent(diskParent), FormatParent(draftParent)));
        if (savedParent != draftParent)
        {
            if (diskParent != savedParent && diskParent != draftParent)
            {
                hasDifferentProposals = true;
            }
            placement.insert(QStringLiteral("parent"), draftParent);
            entity.insert(QStringLiteral("scene"), placement);
            entities.replace(index, entity);
        }
    }
    if (changes.isEmpty() == true)
    {
        return {};
    }
    candidate.insert(QStringLiteral("entities"), entities);
    QString conclusion;
    if (hasDifferentProposals == true)
    {
        conclusion =
            QStringLiteral("The same entity has different proposed parents. Choose one before reapplying the edit.");
    }
    else if (draft.Validate(candidate, error) == false)
    {
        conclusion =
            QStringLiteral("Applying these parent changes together to the disk revision fails World validation. %1 "
                           "Change one of the parent edges before saving.")
                .arg(error);
    }
    else
    {
        conclusion = QStringLiteral("These parent changes pass World validation on the disk revision.");
    }
    return changes.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + conclusion;
}
} // namespace ludus::editor
