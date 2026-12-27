#include "internal/world_properties.h"
#include "internal/world_renderable.h"

#include <ludus/foundation/base/core.h>

#include "internal/world_document.h"

#include <QHash>
#include <QSet>
#include <QStringList>

namespace ludus::editor
{
namespace
{
qsizetype FindElement(const QJsonArray& elements, const QString& key)
{
    for (qsizetype index = 0; index < elements.size(); ++index)
    {
        if (elements.at(index).toObject().value(WORLD_NUMBER_LIST_KEY) == QJsonValue(key))
        {
            return index;
        }
    }
    return -1;
}

bool TryReorderElements(const QJsonValue& order, QJsonArray& inoutElements)
{
    if (order.isArray() == false || order.toArray().size() != inoutElements.size())
    {
        return false;
    }
    QJsonArray reordered;
    for (const QJsonValue key : order.toArray())
    {
        const qsizetype index = FindElement(inoutElements, key.toString());
        if (index < 0)
        {
            return false;
        }
        reordered.append(inoutElements.takeAt(index));
    }
    inoutElements = foundation::Move(reordered);
    return true;
}

QString DescribeField(const WorldPropertyAddress& address, const QJsonObject& property)
{
    QString field = property.value(QStringLiteral("label")).toString(address.Property);
    if (address.Element.isEmpty() == false)
    {
        field += QStringLiteral(" [%1]").arg(address.Element);
    }
    else if (property.value(QStringLiteral("type")) == QJsonValue(WORLD_NUMBER_LIST_TYPE))
    {
        field += QStringLiteral(" order");
    }
    return field;
}

bool Reject(QString& outError, const WorldPropertyChange& change, const QString& reason)
{
    outError = QStringLiteral("%1 · %2. %3").arg(change.ObjectName, change.FieldName, reason);
    return false;
}

QJsonValue ReadValue(const QJsonObject& values, const WorldPropertyChange& change)
{
    const QJsonValue field = values.value(change.Address.Property);
    if (field.isArray() == false)
    {
        return change.Address.Element.isEmpty() == true ? field : QJsonValue(QJsonValue::Undefined);
    }
    const QJsonArray elements = field.toArray();
    if (change.Address.Element.isEmpty() == true)
    {
        return GetWorldNumberListOrder(elements);
    }
    const qsizetype index = FindElement(elements, change.Address.Element);
    return index < 0 ? QJsonValue(QJsonValue::Undefined) : elements.at(index).toObject().value(WORLD_NUMBER_LIST_VALUE);
}

bool WriteValue(QJsonObject& inoutValues, const WorldPropertyChange& change, const QJsonValue& replacement)
{
    const QJsonValue field = inoutValues.value(change.Address.Property);
    if (field.isArray() == false)
    {
        inoutValues.insert(change.Address.Property, replacement);
        return true;
    }
    QJsonArray elements = field.toArray();
    if (change.Address.Element.isEmpty() == true)
    {
        if (TryReorderElements(replacement, elements) == false)
        {
            return false;
        }
    }
    else
    {
        const qsizetype index = FindElement(elements, change.Address.Element);
        QJsonObject element = elements.at(index).toObject();
        element.insert(WORLD_NUMBER_LIST_VALUE, replacement);
        elements.replace(index, element);
    }
    inoutValues.insert(change.Address.Property, elements);
    return true;
}
} // namespace

QJsonArray GetWorldNumberListOrder(const QJsonArray& elements)
{
    QJsonArray order;
    for (const QJsonValue element : elements)
    {
        order.append(element.toObject().value(WORLD_NUMBER_LIST_KEY));
    }
    return order;
}

bool PreparedWorldProperties::IsPrepared() const noexcept
{
    return mOwnerOrNull != nullptr;
}

QJsonObject FindWorldProperty(const QJsonObject& component, const QString& id)
{
    for (const QJsonValue definition : component.value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = definition.toObject();
        if (property.value(QStringLiteral("id")) == QJsonValue(id))
        {
            return property;
        }
    }
    return {};
}

QString GetWorldPropertyUnit(const QJsonObject& property, const QJsonObject& values)
{
    const QJsonObject units = property.value(QStringLiteral("unit_for")).toObject();
    const QString unit = property.value(QStringLiteral("unit")).toString();
    if (units.isEmpty() == true)
    {
        return unit;
    }
    return units.begin().value().toObject().value(values.value(units.begin().key()).toString()).toString(unit);
}

bool IsWorldPropertyActive(const QJsonObject& property, const QJsonObject& values)
{
    const QJsonObject condition = property.value(QStringLiteral("when")).toObject();
    return condition.isEmpty() == true ||
           condition.begin().value().toArray().contains(values.value(condition.begin().key()));
}

QString WorldDocument::GetQualifiedEntityName(const QString& key) const
{
    QStringList path;
    QString current = key;
    while (current.isEmpty() == false)
    {
        const QJsonObject entity = Entity(current);
        if (entity.isEmpty() == true)
        {
            break;
        }
        path.prepend(entity.value(QStringLiteral("name")).toString());
        current = ReadWorldSceneSlot(entity).value(QStringLiteral("parent")).toString();
    }
    return path.isEmpty() == true ? key : QStringLiteral("%1 (%2)").arg(path.join(QStringLiteral(" / ")), key);
}

bool WorldDocument::PrepareProperties(const QVector<WorldPropertyEdit>& edits,
                                      PreparedWorldProperties& outPlan,
                                      QString& outError) const
{
    if (Loaded() == false || edits.isEmpty() == true)
    {
        outError = QStringLiteral("Open a World and enter a property change before applying.");
        return false;
    }

    PreparedWorldProperties plan;
    plan.mOwnerOrNull = this;
    plan.mSession = mPropertySession;
    plan.mRevision = mHistory.Revision();
    QSet<QString> addresses;
    for (const WorldPropertyEdit& edit : edits)
    {
        const WorldPropertyAddress& address = edit.Address;
        const QJsonObject component = Component(address.Component);
        const QJsonObject property = FindWorldProperty(component, address.Property);
        const QJsonObject values =
            Entity(address.Entity).value(QStringLiteral("components")).toObject().value(address.Component).toObject();
        const QJsonValue type = property.value(QStringLiteral("type"));
        const bool isList = type == QJsonValue(WORLD_NUMBER_LIST_TYPE);
        WorldPropertyChange change
        {
            .Address = address,
            .Before = {},
            .After = edit.Value,
            .ObjectName = GetQualifiedEntityName(address.Entity),
            .FieldName =
                QStringLiteral("%1 / %2").arg(component.value(QStringLiteral("label")).toString(address.Component),
                                              DescribeField(address, property)),
            .Unit = GetWorldPropertyUnit(property, values),
            .ObservedOrder = {},
        };
        const QString addressKey =
            QStringLiteral("%1/%2/%3/%4").arg(address.Entity, address.Component, address.Property, address.Element);
        if (addresses.contains(addressKey) == true)
        {
            return Reject(outError, change, QStringLiteral("Edit this field only once in a batch."));
        }
        addresses.insert(addressKey);
        const bool isScalar =
            type == QJsonValue(QStringLiteral("number")) || type == QJsonValue(QStringLiteral("integer"));
        if ((isScalar == false && isList == false) || (isList == false && address.Element.isEmpty() == false) ||
            IsWorldPropertyActive(property, values) == false)
        {
            return Reject(outError,
                          change,
                          QStringLiteral("This field is unavailable for the object. Reset the draft or select objects "
                                         "that support the field."));
        }
        change.Before = ReadValue(values, change);
        if (change.Before.isUndefined() == true)
        {
            return Reject(outError,
                          change,
                          QStringLiteral("The field or list key no longer exists. Reset Fields and select it again."));
        }
        if (isList == true)
        {
            change.ObservedOrder = GetWorldNumberListOrder(values.value(address.Property).toArray());
        }
        if (change.Before != change.After)
        {
            plan.mChanges.append(foundation::Move(change));
        }
    }
    if (stageProperties(Draft_, plan.mChanges, false, plan.mCandidate, outError) == false)
    {
        return false;
    }
    outPlan = foundation::Move(plan);
    return true;
}

bool WorldDocument::CommitProperties(PreparedWorldProperties& inoutPlan, QString& outError)
{
    if (inoutPlan.mOwnerOrNull != this || inoutPlan.mSession != mPropertySession)
    {
        outError = QStringLiteral("The open World changed. Review Changes again.");
        return false;
    }
    // Thanks to Tim Harris and Keir Fraser, Language Support for Lightweight Transactions, OOPSLA 2003,
    // §§5.3.4–5.3.6. Validate the observed owner revision before publishing the staged writes.
    // https://courses.cs.vt.edu/cs5204/fall10-kafura-BB/Papers/TransactionalMemory/LanguageSupport.pdf
    if (inoutPlan.mRevision != mHistory.Revision())
    {
        for (const WorldPropertyChange& change : inoutPlan.mChanges)
        {
            const WorldPropertyAddress& address = change.Address;
            const QJsonValue field = Entity(address.Entity)
                                         .value(QStringLiteral("components"))
                                         .toObject()
                                         .value(address.Component)
                                         .toObject()
                                         .value(address.Property);
            if (field.isArray() == true && GetWorldNumberListOrder(field.toArray()) != change.ObservedOrder)
            {
                return Reject(outError,
                              change,
                              QStringLiteral("The prepared list order is stale. Review Changes or Apply Changes again "
                                             "to use the current order."));
            }
        }
        if (inoutPlan.mChanges.isEmpty() == false)
        {
            return Reject(outError,
                          inoutPlan.mChanges.first(),
                          QStringLiteral("The World changed after review. Review Changes or Apply Changes again."));
        }
        outError = QStringLiteral("The World changed after review. Review Changes again.");
        return false;
    }
    if (inoutPlan.mChanges.isEmpty() == false)
    {
        if (mHistory.CommitChange({ .Properties = inoutPlan.mChanges }, "Edit Properties") == false)
        {
            outError = QStringLiteral("History revision exhausted; save and reopen.");
            return false;
        }
        Draft_ = foundation::Move(inoutPlan.mCandidate);
    }
    inoutPlan = {};
    outError.clear();
    return true;
}

bool WorldDocument::stageProperties(const QJsonObject& current,
                                    const QVector<WorldPropertyChange>& changes,
                                    bool isUndo,
                                    QJsonObject& outCandidate,
                                    QString& outError) const
{
    if (changes.isEmpty() == true)
    {
        outCandidate = current;
        outError.clear();
        return true;
    }

    QJsonArray entities = current.value(QStringLiteral("entities")).toArray();
    QHash<QString, qsizetype> indices;
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        indices.insert(GetEntityKey(entities.at(index).toObject()), index);
    }
    for (const WorldPropertyChange& change : changes)
    {
        const WorldPropertyAddress& address = change.Address;
        const qsizetype index = indices.value(address.Entity, -1);
        if (index < 0)
        {
            return Reject(outError,
                          change,
                          QStringLiteral("The object no longer exists. Reset Fields and select again."));
        }
        QJsonObject entity = entities.at(index).toObject();
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject values = components.value(address.Component).toObject();
        const QJsonValue& expected = isUndo == true ? change.After : change.Before;
        const QJsonValue& replacement = isUndo == true ? change.Before : change.After;
        if (ReadValue(values, change) != expected)
        {
            return Reject(outError,
                          change,
                          QStringLiteral("The recorded value changed. Review the current field before retrying."));
        }
        if (WriteValue(values, change, replacement) == false)
        {
            return Reject(
                outError,
                change,
                QStringLiteral("The order must include every current key exactly once. Reset Fields and try again."));
        }
        components.insert(address.Component, values);
        entity.insert(QStringLiteral("components"), components);
        entities.replace(index, entity);
    }
    QJsonObject candidate = current;
    candidate.insert(QStringLiteral("entities"), entities);
    QString reason;
    QString invalidEntity;
    if (Validate(candidate, reason, &invalidEntity) == false)
    {
        QStringList affectedFields;
        QString objectName;
        for (const WorldPropertyChange& change : changes)
        {
            if (invalidEntity.isEmpty() == true || change.Address.Entity == invalidEntity)
            {
                objectName = change.ObjectName;
                affectedFields.append(change.FieldName);
            }
        }
        affectedFields.removeDuplicates();
        outError = QStringLiteral("%1. %2").arg(
            invalidEntity.isEmpty() == true
                ? affectedFields.join(QStringLiteral(", "))
                : QStringLiteral("%1 · %2").arg(objectName, affectedFields.join(QStringLiteral(", "))),
            reason);
        return false;
    }
    outCandidate = foundation::Move(candidate);
    outError.clear();
    return true;
}

bool WorldDocument::Undo() noexcept
{
    return CanUndo() == true && JumpToHistory(mHistory.GetCursor() - 1) == true;
}

bool WorldDocument::Redo() noexcept
{
    return CanRedo() == true && JumpToHistory(mHistory.GetCursor() + 1) == true;
}

bool WorldDocument::RecordVoxelEdit(foundation::uint64 revision) noexcept
{
    return revision != 0 && mHistory.CommitChange({ .Properties = {}, .VoxelRevision = revision }, "Edit Voxel Cells");
}

void WorldDocument::DetachVoxelHistory() noexcept
{
    mHistory.RemoveChangesIf([](const Change& change) { return change.VoxelRevision != 0; });
}

bool WorldDocument::JumpToHistory(foundation::usize cursor,
                                  QVector<foundation::uint64>* outVoxelRevisionsOrNull) noexcept
{
    // Thanks to Leino, Poetzsch-Heffter and Zhou, Using Data Groups to Specify and Check Side Effects,
    // PLDI 2002, §4.1. Replay changes only at the stable property addresses recorded by the edit.
    // https://www.microsoft.com/en-us/research/wp-content/uploads/2016/12/krml108.pdf
    QVector<foundation::uint64> revisions;
    const bool hasMoved =
        mHistory.JumpToWith(Draft_, cursor, [&](QJsonObject& inoutCandidate, const Change& change, bool isUndo) {
            if (change.VoxelRevision != 0)
            {
                if (outVoxelRevisionsOrNull == nullptr)
                {
                    return false;
                }
                revisions.append(change.VoxelRevision);
                return true;
            }
            QString error;
            return stageProperties(inoutCandidate, change.Properties, isUndo, inoutCandidate, error);
        });
    if (hasMoved == true && outVoxelRevisionsOrNull != nullptr)
    {
        *outVoxelRevisionsOrNull = foundation::Move(revisions);
    }
    return hasMoved;
}
} // namespace ludus::editor
