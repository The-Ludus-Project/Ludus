#include "internal/world_property_editor.h"

#include <ludus/foundation/base/core.h>

#include "design_tokens.h"
#include "internal/edit_history.h"
#include "internal/inspector_fields.h"
#include "internal/inspector_section.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"

#include <QAccessible>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSet>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
QString GetValueText(const QJsonValue& value, const QString& unit)
{
    if (value.isArray() == true)
    {
        QStringList keys;
        for (const QJsonValue key : value.toArray())
        {
            keys.append(key.toString());
        }
        return keys.join(QStringLiteral(", "));
    }
    const QString text = FormatInspectorNumber(value.toDouble());
    return unit.isEmpty() == true ? text : QStringLiteral("%1 %2").arg(text, unit);
}

QString GetFieldLabel(const QJsonObject& property, const QString& unit)
{
    const QString label = property.value(QStringLiteral("label")).toString();
    return unit.isEmpty() == true ? label : QStringLiteral("%1 (%2)").arg(label, unit);
}

QJsonObject ReadComponent(const WorldDocument& document, const WorldPropertyAddress& address)
{
    return document.Entity(address.Entity)
        .value(QStringLiteral("components"))
        .toObject()
        .value(address.Component)
        .toObject();
}
} // namespace

WorldPropertyEditor::WorldPropertyEditor(WorldDocument& inoutDocument,
                                         const QStringList& selection,
                                         QWidget& inoutParent)
    : QWidget(&inoutParent), mDocument(inoutDocument), mErrorLabel(new QLabel(this)),
      mReview(new QPushButton(QStringLiteral("Review Changes"), this))
{
    QVBoxLayout* rows = new QVBoxLayout(this);
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setSpacing(design::SPACING_SMALL);

    // Thanks to Boyu Li, Linjie Qiu and colleagues, Spatula: Exploring On-Demand In-Situ Interfaces and
    // Interaction for Attribute Control, UIST 2026, §§3.2.4–3.2.5.
    // Make the scope and mixed values visible where shared attributes are edited.
    // https://arxiv.org/html/2607.10405v1
    const bool hasMultipleObjects = selection.size() > 1;
    if (hasMultipleObjects == true)
    {
        QStringList names;
        for (const QString& key : selection)
        {
            names.append(mDocument.GetQualifiedEntityName(key));
        }
        QLabel* scope = new QLabel(QStringLiteral("Shared properties · %1 selected objects\n%2")
                                       .arg(selection.size())
                                       .arg(names.join(QLatin1Char('\n'))),
                                   this);
        scope->setObjectName(QStringLiteral("worldPropertyScope"));
        scope->setTextFormat(Qt::PlainText);
        scope->setWordWrap(true);
        rows->addWidget(scope);
    }

    QVector<QJsonObject> selectedComponents;
    for (const QString& key : selection)
    {
        selectedComponents.append(mDocument.Entity(key).value(QStringLiteral("components")).toObject());
    }
    for (const QJsonValue definition : mDocument.Schema().value(QStringLiteral("components")).toArray())
    {
        const QJsonObject component = definition.toObject();
        const QString componentId = component.value(QStringLiteral("id")).toString();
        if (mDocument.HasBuiltInTerrain() == true && componentId == GetTerrainComponentId())
        {
            continue;
        }
        for (const QJsonValue definitionValue : component.value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = definitionValue.toObject();
            const QString propertyId = property.value(QStringLiteral("id")).toString();
            const QJsonValue type = property.value(QStringLiteral("type"));
            if (type == QJsonValue(WORLD_NUMBER_LIST_TYPE))
            {
                for (qsizetype index = 0; index < selection.size(); ++index)
                {
                    const QJsonObject values = selectedComponents.at(index).value(componentId).toObject();
                    if (values.value(propertyId).isArray() == true && IsWorldPropertyActive(property, values) == true)
                    {
                        addList({selection.at(index), componentId, propertyId, {}},
                                property,
                                values.value(propertyId).toArray(),
                                *rows);
                    }
                }
                continue;
            }
            if (hasMultipleObjects == false ||
                (type != QJsonValue(QStringLiteral("number")) && type != QJsonValue(QStringLiteral("integer"))))
            {
                continue;
            }
            const QJsonObject firstValues = selectedComponents.first().value(componentId).toObject();
            const QString unit = GetWorldPropertyUnit(property, firstValues);
            const QJsonValue first = firstValues.value(propertyId);
            QVector<WorldPropertyAddress> targets;
            bool hasMixedValues = false;
            for (qsizetype index = 0; index < selection.size(); ++index)
            {
                const QJsonObject values = selectedComponents.at(index).value(componentId).toObject();
                const QJsonValue value = values.value(propertyId);
                if (value.isUndefined() == true || IsWorldPropertyActive(property, values) == false ||
                    GetWorldPropertyUnit(property, values) != unit)
                {
                    break;
                }
                hasMixedValues = hasMixedValues == true || value != first;
                targets.append({selection.at(index), componentId, propertyId, {}});
            }
            if (targets.size() == selection.size())
            {
                const QString label = QStringLiteral("%1 / %2").arg(component.value(QStringLiteral("label")).toString(),
                                                                    GetFieldLabel(property, unit));
                addField(targets, property, label, first, hasMixedValues, *rows);
            }
        }
    }
    if (hasMultipleObjects == true && HasFields() == false)
    {
        QLabel* empty = new QLabel(QStringLiteral("No editable numeric fields in this selection."), this);
        empty->setWordWrap(true);
        rows->addWidget(empty);
    }
    mErrorLabel->setObjectName(QStringLiteral("worldPropertyError"));
    mErrorLabel->setTextFormat(Qt::PlainText);
    mErrorLabel->setWordWrap(true);
    mErrorLabel->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mErrorLabel->hide();
    rows->addWidget(mErrorLabel);
    mReview->setObjectName(QStringLiteral("worldReviewProperties"));
    mReview->setToolTip(QStringLiteral("Validate and stage the draft. Apply Changes publishes it."));
    mReview->hide();
    rows->addWidget(mReview);
    connect(mReview, &QPushButton::clicked, this, [this]() {
        if (prepare() == true && mPrepared.IsPrepared() == true)
        {
            mReview->setText(QStringLiteral("Changes Reviewed"));
            mReview->setEnabled(false);
        }
    });
}

void WorldPropertyEditor::addField(const QVector<WorldPropertyAddress>& targets,
                                   const QJsonObject& property,
                                   const QString& label,
                                   const QJsonValue& value,
                                   bool hasMixedValues,
                                   QVBoxLayout& inoutRows)
{
    const QString text = hasMixedValues == true ? QString() : GetValueText(value, {});
    QLineEdit* input = new QLineEdit(text, this);
    const WorldPropertyAddress& address = targets.first();
    const QString key = QStringLiteral("%1/%2").arg(address.Component, address.Property);
    input->setObjectName(address.Element.isEmpty() == true
                             ? QStringLiteral("worldSharedField:") + key
                             : QStringLiteral("worldListField:%1/%2/%3").arg(address.Entity, key, address.Element));
    input->setAccessibleName(label);
    input->setToolTip(QStringLiteral("Range %1 to %2")
                          .arg(GetValueText(property.value(QStringLiteral("min")), {}),
                               GetValueText(property.value(QStringLiteral("max")), {})));
    if (hasMixedValues == true)
    {
        input->setPlaceholderText(QStringLiteral("Mixed values"));
        input->setAccessibleDescription(QStringLiteral("Mixed values. Enter a value for all selected objects."));
    }
    QFormLayout* row = new QFormLayout;
    ConfigureInspectorForm(*row);
    AddInspectorRow(*row, label, *input);
    inoutRows.addLayout(row);
    mFields.append({targets, property, input, text});
    connect(input, &QLineEdit::textEdited, this, [this]() {
        mPrepared = {};
        mHasDraft = true;
        mReview->setText(QStringLiteral("Review Changes"));
        mReview->setEnabled(true);
        mReview->setVisible(CountChangedFields() > 0);
        showError({});
        Q_EMIT DraftChanged();
    });
}

void WorldPropertyEditor::addList(const WorldPropertyAddress& address,
                                  const QJsonObject& property,
                                  const QJsonArray& elements,
                                  QVBoxLayout& inoutRows)
{
    const QJsonObject values = ReadComponent(mDocument, address);
    const QString unit = GetWorldPropertyUnit(property, values);
    const QString label = GetFieldLabel(property, unit);
    const QString objectName = mDocument.GetQualifiedEntityName(address.Entity);
    QLabel* heading = new QLabel(QStringLiteral("%1 · %2").arg(objectName, label), this);
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    inoutRows.addWidget(heading);

    QLabel* order =
        new QLabel(QStringLiteral("Order: %1").arg(GetValueText(GetWorldNumberListOrder(elements), {})), this);
    order->setWordWrap(true);
    order->setTextFormat(Qt::PlainText);
    inoutRows.addWidget(order);
    for (const QJsonValue element : elements)
    {
        const QJsonObject entry = element.toObject();
        WorldPropertyAddress target = address;
        target.Element = entry.value(WORLD_NUMBER_LIST_KEY).toString();
        addField({target},
                 property,
                 QStringLiteral("%1 [%2]").arg(label, target.Element),
                 entry.value(WORLD_NUMBER_LIST_VALUE),
                 false,
                 inoutRows);
        QHBoxLayout* controls = new QHBoxLayout;
        for (const qsizetype offset : {qsizetype{-1}, qsizetype{1}})
        {
            const QString text = offset < 0 ? QStringLiteral("Move %1 up") : QStringLiteral("Move %1 down");
            QPushButton* move = new QPushButton(text.arg(target.Element), this);
            move->setAccessibleName(QStringLiteral("%1 in %2, %3").arg(move->text(), label, objectName));
            move->setToolTip(QStringLiteral("Apply an independent list reorder."));
            controls->addWidget(move);
            connect(move, &QPushButton::clicked, this, [this, target, offset, order]() {
                moveElement(target, offset, *order);
            });
        }
        inoutRows.addLayout(controls);
    }
}

void WorldPropertyEditor::moveElement(const WorldPropertyAddress& address, qsizetype offset, QLabel& inoutOrder)
{
    QJsonArray order = GetWorldNumberListOrder(ReadComponent(mDocument, address).value(address.Property).toArray());
    qsizetype index = 0;
    while (index < order.size() && order.at(index) != QJsonValue(address.Element))
    {
        ++index;
    }
    if (index >= order.size() || index + offset < 0 || index + offset >= order.size())
    {
        showError(
            QStringLiteral("%1 cannot move further in that direction. Try the other direction.").arg(address.Element));
        return;
    }
    const QJsonValue key = order.takeAt(index);
    order.insert(index + offset, key);
    WorldPropertyAddress listAddress = address;
    listAddress.Element.clear();
    PreparedWorldProperties reorder;
    QString error;
    if (mDocument.PrepareProperties({{listAddress, order}}, reorder, error) == false ||
        mDocument.CommitProperties(reorder, error) == false)
    {
        showError(error);
        return;
    }
    showError({});
    inoutOrder.setText(QStringLiteral("Order: %1").arg(GetValueText(order, {})));
    Q_EMIT Reordered();
}

bool WorldPropertyEditor::HasFields() const noexcept
{
    return mFields.isEmpty() == false;
}

bool WorldPropertyEditor::HasDraft() const noexcept
{
    return mHasDraft;
}

foundation::int32 WorldPropertyEditor::CountChangedFields() const
{
    foundation::int32 count = 0;
    for (const Field& field : mFields)
    {
        count += field.Input->text() != field.InitialText ? 1 : 0;
    }
    return count;
}

bool WorldPropertyEditor::prepare()
{
    QVector<WorldPropertyEdit> edits;
    QString error;
    for (const Field& field : mFields)
    {
        if (field.Input->text() == field.InitialText)
        {
            continue;
        }
        QJsonObject property = field.Property;
        property.insert(QStringLiteral("label"), field.Input->accessibleName());
        QJsonValue value;
        if (WorldDocument::ParseValue(property, field.Input->text(), value, error) == false)
        {
            const WorldPropertyAddress& target = field.Targets.first();
            showError(QStringLiteral("%1 · %2 %3.")
                          .arg(mDocument.GetQualifiedEntityName(target.Entity), error, field.Input->toolTip()));
            field.Input->setFocus();
            return false;
        }
        for (const WorldPropertyAddress& target : field.Targets)
        {
            edits.append({target, value});
        }
    }
    if (edits.isEmpty() == false && mDocument.PrepareProperties(edits, mPrepared, error) == false)
    {
        showError(error);
        return false;
    }
    showError({});
    return true;
}

bool WorldPropertyEditor::Apply()
{
    if (mPrepared.IsPrepared() == false && prepare() == false)
    {
        return false;
    }
    QString error;
    if (mPrepared.IsPrepared() == true && mDocument.CommitProperties(mPrepared, error) == false)
    {
        mPrepared = {};
        mReview->setText(QStringLiteral("Review Changes"));
        mReview->setEnabled(true);
        showError(error);
        return false;
    }
    return true;
}

const QString& WorldPropertyEditor::GetError() const noexcept
{
    return mError;
}

void WorldPropertyEditor::showError(const QString& error)
{
    mError = error;
    mErrorLabel->setText(error);
    mErrorLabel->setVisible(error.isEmpty() == false);
    if (error.isEmpty() == false)
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        QAccessibleAnnouncementEvent announcement(mErrorLabel, error);
        QAccessible::updateAccessibility(&announcement);
#else
        QAccessibleEvent alert(mErrorLabel, QAccessible::Alert);
        QAccessible::updateAccessibility(&alert);
#endif
    }
}

void AddWorldPropertyHistory(const WorldDocument& document, EditHistoryState& inoutState)
{
    // Thanks to Yi-Hao Peng, Jason Wu, Jeffrey P. Bigham and Amy Pavel, Diffscriber: Describing Visual
    // Design Changes to Support Mixed-Ability Collaborative Presentation Authoring, UIST 2022, §4.
    // The summary and per-object descriptions come from the accepted field-value record.
    // https://www.yihaopeng.tw/pdf/UIST22_Diffscriber.pdf
    const WorldDocument::History& history = document.GetHistory();
    for (foundation::usize index = 0; index < history.GetCount(); ++index)
    {
        const WorldDocument::Change* changeOrNull = history.GetChangeOrNull(index);
        if (changeOrNull == nullptr || changeOrNull->VoxelRevision != 0)
        {
            continue;
        }
        QSet<QString> entities;
        QStringList fields;
        QStringList details;
        for (const WorldPropertyChange& change : changeOrNull->Properties)
        {
            entities.insert(change.Address.Entity);
            fields.append(change.FieldName);
            details.append(QStringLiteral("%1. %2. Before: %3. After: %4.")
                               .arg(change.ObjectName,
                                    change.FieldName,
                                    GetValueText(change.Before, change.Unit),
                                    GetValueText(change.After, change.Unit)));
        }
        fields.removeDuplicates();
        const QString fieldNames = fields.join(QStringLiteral(", "));
        inoutState.Names[static_cast<qsizetype>(index)] =
            entities.size() == 1
                ? QStringLiteral("Edit %1 on 1 object").arg(fieldNames)
                : QStringLiteral("Edit %1 on %2 objects").arg(fieldNames, QString::number(entities.size()));
        inoutState.Details.insert(static_cast<foundation::int32>(index), details);
    }
}
} // namespace ludus::editor
