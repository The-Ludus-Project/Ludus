#include "internal/render_logic_dialogs.h"

#include "internal/render_logic_sources.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 DIALOG_WIDTH = 560;
constexpr int32 READS_HEIGHT = 110;
constexpr int32 MAX_RECORDS = 32;
constexpr int32 VALUE_DIGITS = 9;
constexpr float64 MAX_FLOAT32 = 3.402823466e38;
constexpr float64 MAX_UINT32 = 4294967295.0;
constexpr float64 MIN_INT32 = -2147483648.0;
constexpr float64 MAX_INT32 = 2147483647.0;
const QString NEW_VARIABLE = QStringLiteral("new:");
const QString NOTHING = QStringLiteral("nothing:");
const QString FROM_VARIABLES = QStringLiteral("variables:");
const QString NO_SOURCE = QStringLiteral("none");
const QString FROM_FIELD = QStringLiteral("field");
const QString FROM_CARRY = QStringLiteral("carry");
const QString TARGET = QStringLiteral("Target");
const QString VIEW = QStringLiteral("View");
const QString FLOAT32 = QStringLiteral("Float32");
const QString UINT32 = QStringLiteral("UInt32");
const QString BOOLEAN = QStringLiteral("Boolean");
const QString INPUTS_CHANGED = QStringLiteral("InputsChanged");
const QString BEFORE_RENDER = QStringLiteral("BeforeRender");
const QString EVERY_RENDER = QStringLiteral("EveryRender");
const QString SOURCE_FOLDER = QStringLiteral("scripts/render");
const QString DEFAULT_NAMESPACE = QStringLiteral("Project");
const QString COLLECTION = QStringLiteral("collection:");
const QString HOST = QStringLiteral("host:");
const QString ENTITY = QStringLiteral("entity:");
const QStringList CHANGE_KINDS{QStringLiteral("Membership"),
                               QStringLiteral("Light"),
                               QStringLiteral("Topology"),
                               QStringLiteral("Placement"),
                               QStringLiteral("Material"),
                               QStringLiteral("Deformation")};

[[nodiscard]] QLabel* MakeText(const QString& name, QWidget& inoutParent, bool isError = false)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    if (isError == true)
    {
        label->setProperty("visualRole", QStringLiteral("error"));
        label->hide();
    }
    return label;
}

void ShowText(QLabel& inoutLabel, const QString& text)
{
    inoutLabel.setText(text);
    inoutLabel.setVisible(text.isEmpty() == false);
}

[[nodiscard]] QPushButton* AddButtons(QDialog& inoutDialog, QVBoxLayout& inoutLayout, const QString& accept)
{
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &inoutDialog);
    QPushButton* button = buttons->addButton(accept, QDialogButtonBox::AcceptRole);
    button->setObjectName(QStringLiteral("renderLogicAccept"));
    button->setDefault(true);
    inoutLayout.addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &inoutDialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &inoutDialog, &QDialog::reject);
    return button;
}

void FillScopes(QComboBox& inoutBox)
{
    for (const QString& scope : GetRenderVariableScopes())
    {
        inoutBox.addItem(GetRenderVariableScopeLabel(scope), scope);
        inoutBox.setItemData(inoutBox.count() - 1, DescribeRenderVariableScope(scope), Qt::ToolTipRole);
    }
}

/// IDs already used by variables, scripts and callback files.
[[nodiscard]] QStringList GetTakenIds(RenderLogicActions& inoutActions, const QVector<RenderVariable>& variables)
{
    QStringList taken;
    for (const RenderVariable& variable : variables)
    {
        taken.append(variable.Id);
    }
    QVector<RenderScriptAttachment> attachments;
    QString ignored;
    static_cast<void>(ParseRenderScripts(inoutActions.GetScripts().GetDocument().GetScripts(), attachments, ignored));
    for (const RenderScriptAttachment& attachment : attachments)
    {
        taken.append(attachment.Id);
    }
    return taken;
}

/// The script or event that already supplies this pass input where `event` would run. Empty when the input is free.
[[nodiscard]] QString FindSupplier(const RenderGraphScriptFiles& files,
                                   const RenderScriptAttachment& event,
                                   const RenderScriptCandidate& input)
{
    QVector<RenderScriptAttachment> attachments;
    QString ignored;
    static_cast<void>(ParseRenderScripts(files, attachments, ignored));
    for (const RenderScriptAttachment& attachment : attachments)
    {
        if (attachment.Graph != event.Graph || attachment.Root != event.Root ||
            attachment.Configuration != event.Configuration)
        {
            continue;
        }
        bool isShared = attachment.IsForAllTargets == true || event.IsForAllTargets == true;
        for (const GraphBindingScope& target : attachment.Targets)
        {
            isShared = isShared == true || event.Targets.contains(target) == true;
        }
        for (const QJsonValueConstRef value : attachment.Ports)
        {
            const QJsonObject port = value.toObject();
            if (isShared == true && port.value(QStringLiteral("kind")).toString() == input.Kind &&
                port.value(QStringLiteral("access")).toString() == QStringLiteral("Write") &&
                port.value(QStringLiteral("producer")).toString() == input.Producer &&
                port.value(QStringLiteral("port")).toString() == input.Port)
            {
                return attachment.Id;
            }
        }
    }
    return {};
}

/// "Aperture power" -> "AperturePower", then a free ID. Letters outside ASCII leave the general name.
[[nodiscard]] QString MakeVariableId(const QString& name, const QStringList& taken)
{
    QString id;
    bool shouldRaise = true;
    for (const QChar character : name)
    {
        const bool isPlain = character.unicode() < 128 && character.isLetterOrNumber() == true;
        if (isPlain == true && (id.isEmpty() == false || character.isLetter() == true))
        {
            id += shouldRaise == true ? character.toUpper() : character;
        }
        shouldRaise = isPlain == false;
    }
    return GetAvailableRenderScriptId(id.isEmpty() == true ? QStringLiteral("Value") : id, taken);
}

[[nodiscard]] bool IsScalar(const RenderVariable& variable)
{
    return variable.Type.isString();
}

[[nodiscard]] bool IsOutputType(const RenderVariable& variable)
{
    return variable.Type == QJsonValue(FLOAT32) || variable.Type == QJsonValue(UINT32);
}

/// Parse a bounded decimal of a scalar type.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the typed text, then the scalar type.
[[nodiscard]] bool ReadNumber(const QString& text, const QString& type, QJsonValue& outValue)
{
    bool isNumber = false;
    const float64 number = text.trimmed().toDouble(&isNumber);
    if (isNumber == false || qIsFinite(number) == false)
    {
        return false;
    }
    if (type == UINT32 || type == QStringLiteral("Int32"))
    {
        const float64 minimum = type == UINT32 ? 0.0 : MIN_INT32;
        const float64 maximum = type == UINT32 ? MAX_UINT32 : MAX_INT32;
        if (number < minimum || number > maximum || number != static_cast<float64>(static_cast<qint64>(number)))
        {
            return false;
        }
        outValue = static_cast<qint64>(number);
        return true;
    }
    outValue = number;
    return type != FLOAT32 || qAbs(number) <= MAX_FLOAT32;
}

[[nodiscard]] QString WriteNumber(const QJsonValue& value)
{
    return value.isBool() == true     ? (value.toBool() == true ? QStringLiteral("On") : QStringLiteral("Off"))
           : value.isDouble() == true ? QString::number(value.toDouble(), 'g', VALUE_DIGITS)
                                      : QString();
}

/// Fill the target choice. An edited event keeps its own targets first.
void FillTargets(QComboBox& inoutBox, const RenderScriptContext& context, const RenderScriptAttachment* editedOrNull)
{
    if (editedOrNull != nullptr && editedOrNull->IsForAllTargets == false)
    {
        QStringList names;
        for (const GraphBindingScope& target : editedOrNull->Targets)
        {
            names.append(DescribeGraphBindingScope(target));
        }
        inoutBox.addItem(names.join(QStringLiteral(", ")), QStringLiteral("keep"));
    }
    if (context.Target.IsShared() == false &&
        (editedOrNull == nullptr || editedOrNull->Targets.contains(context.Target) == false))
    {
        inoutBox.addItem(QStringLiteral("Only %1").arg(DescribeGraphBindingScope(context.Target)),
                         QStringLiteral("this"));
    }
    inoutBox.addItem(QStringLiteral("Every World and scene that can use this graph"), QStringLiteral("all"));
    inoutBox.setCurrentIndex(editedOrNull != nullptr && editedOrNull->IsForAllTargets == true
                                 ? inoutBox.findData(QStringLiteral("all"))
                                 : 0);
}

void ReadTargets(const QComboBox& box, const RenderScriptContext& context, RenderScriptAttachment& inoutAttachment)
{
    const QString choice = box.currentData().toString();
    if (choice != QStringLiteral("keep"))
    {
        inoutAttachment.IsForAllTargets = choice == QStringLiteral("all");
        inoutAttachment.Targets = inoutAttachment.IsForAllTargets == true ? QVector<GraphBindingScope>()
                                                                          : QVector<GraphBindingScope>{context.Target};
    }
}
} // namespace

RenderLogicVariableDialog::RenderLogicVariableDialog(RenderLogicActions& inoutActions,
                                                     const RenderVariable& variable,
                                                     bool isEditing,
                                                     QWidget* parentOrNull)
    : QDialog(parentOrNull), mActions(inoutActions), mVariable(variable), mIsEditing(isEditing), mForm(new QFormLayout),
      mName(new QLineEdit(this)), mNamespace(new QLineEdit(this)), mSource(new QComboBox(this)),
      mField(new QComboBox(this)), mCarry(new QComboBox(this)),
      mReset(new QCheckBox(QStringLiteral("Return to the default when a render has no result"), this)),
      mType(new QComboBox(this)), mScope(new QComboBox(this)), mUnit(new QLineEdit(this)),
      mDefault(new QLineEdit(this)), mMinimum(new QLineEdit(this)), mMaximum(new QLineEdit(this)),
      mSummary(MakeText(QStringLiteral("renderVariableSummary"), *this)),
      mError(MakeText(QStringLiteral("renderVariableError"), *this, true))
{
    setObjectName(QStringLiteral("renderVariableDialog"));
    setWindowTitle(isEditing == true ? QStringLiteral("Edit Variable — %1").arg(variable.Name)
                                     : QStringLiteral("New Variable"));
    mName->setObjectName(QStringLiteral("renderVariableName"));
    mNamespace->setObjectName(QStringLiteral("renderVariableNamespace"));
    mSource->setObjectName(QStringLiteral("renderVariableSource"));
    mField->setObjectName(QStringLiteral("renderVariableField"));
    mCarry->setObjectName(QStringLiteral("renderVariableCarry"));
    mReset->setObjectName(QStringLiteral("renderVariableReset"));
    mType->setObjectName(QStringLiteral("renderVariableType"));
    mScope->setObjectName(QStringLiteral("renderVariableScope"));
    mUnit->setObjectName(QStringLiteral("renderVariableUnit"));
    mDefault->setObjectName(QStringLiteral("renderVariableDefault"));
    mMinimum->setObjectName(QStringLiteral("renderVariableMinimum"));
    mMaximum->setObjectName(QStringLiteral("renderVariableMaximum"));
    mName->setText(variable.Name);
    mNamespace->setText(variable.Namespace.isEmpty() == true ? DEFAULT_NAMESPACE : variable.Namespace);
    mUnit->setText(variable.Unit);
    mUnit->setPlaceholderText(QStringLiteral("Optional, such as W or m"));
    mDefault->setText(variable.Default.isNull() == true ? QString() : WriteNumber(variable.Default));
    mMinimum->setText(WriteNumber(variable.Bounds.at(0)));
    mMaximum->setText(WriteNumber(variable.Bounds.at(1)));
    mMinimum->setPlaceholderText(QStringLiteral("None"));
    mMaximum->setPlaceholderText(QStringLiteral("None"));
    mReset->setChecked(variable.ShouldResetOnMissing);

    if (variable.Type.isString() == true)
    {
        mType->addItems(GetRenderVariableTypes());
        if (mType->findText(variable.Type.toString()) < 0)
        {
            mType->addItem(variable.Type.toString());
        }
        mType->setCurrentText(variable.Type.toString());
    }
    else
    {
        mType->addItem(DescribeRenderVariableType(variable.Type));
        mType->setEnabled(false);
        mDefault->setEnabled(false);
        mDefault->setText(QStringLiteral("Set in %1").arg(GetRenderScriptsFileName()));
    }
    FillScopes(*mScope);
    mScope->setCurrentIndex(qMax(0, mScope->findData(variable.Scope)));

    const QJsonObject& world = inoutActions.GetController().GetWorld();
    for (const QJsonObject& entity : GetRenderLogicEntities(world))
    {
        for (const RenderLogicEntityField& field : GetRenderLogicEntityFields(entity))
        {
            const RenderLogicField link
            {
                .Variable = {},
                .Entity = GetRenderLogicEntityKey(entity),
                .Component = field.Component,
                .Field = field.Field,
            };
            mFields.append(link);
            mFieldValues.append(field);
            mField->addItem(QStringLiteral("%1 · %2.%3 (%4)")
                                .arg(GetRenderLogicEntityName(entity), field.Component, field.Field)
                                .arg(field.IsSwitch == true
                                         ? (field.Value != 0 ? QStringLiteral("On") : QStringLiteral("Off"))
                                         : QString::number(field.Value, 'g', VALUE_DIGITS)));
            if (link.Entity == variable.Field.Entity && link.Component == variable.Field.Component &&
                link.Field == variable.Field.Field)
            {
                mField->setCurrentIndex(mField->count() - 1);
            }
        }
    }
    if (variable.Field.Entity.isEmpty() == false &&
        (mFields.isEmpty() == true || mFields.at(mField->currentIndex()).Entity != variable.Field.Entity))
    {
        // The object belongs to another World; keep the link until the author picks another.
        mFields.prepend(variable.Field);
        mFieldValues.prepend({});
        mField->insertItem(0,
                           QStringLiteral("%1 · %2.%3 (not in this World)")
                               .arg(variable.Field.Entity, variable.Field.Component, variable.Field.Field));
        mField->setCurrentIndex(0);
    }
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString ignored;
    static_cast<void>(inoutActions.ReadDraft(variables, events, ignored));
    for (const RenderVariable& other : variables)
    {
        if (other.Scope == QStringLiteral("Render") && other.Writer.isEmpty() == false && other.Id != variable.Id)
        {
            mCarried.append(other.Id);
            mCarry->addItem(other.GetTitle(), other.Id);
        }
    }
    mSource->addItem(QStringLiteral("Its default, or an event that writes it"), NO_SOURCE);
    if (mFields.isEmpty() == false)
    {
        mSource->addItem(QStringLiteral("A World field"), FROM_FIELD);
    }
    if (mCarried.isEmpty() == false)
    {
        mSource->addItem(QStringLiteral("The last completed render"), FROM_CARRY);
    }
    mSource->setEnabled(variable.Writer.isEmpty());
    mSource->setCurrentIndex(qMax(0,
                                  mSource->findData(variable.Field.Entity.isEmpty() == false ? FROM_FIELD
                                                    : variable.CarryFrom.isEmpty() == false  ? FROM_CARRY
                                                                                             : NO_SOURCE)));
    mCarry->setCurrentIndex(qMax(0, mCarry->findData(variable.CarryFrom)));

    QHBoxLayout* bounds = new QHBoxLayout;
    bounds->addWidget(mMinimum);
    bounds->addWidget(new QLabel(QStringLiteral("to"), this));
    bounds->addWidget(mMaximum);
    mForm->addRow(QStringLiteral("Name"), mName);
    mForm->addRow(QStringLiteral("Group"), mNamespace);
    mForm->addRow(QStringLiteral("Value from"), mSource);
    mForm->addRow(QStringLiteral("World field"), mField);
    mForm->addRow(QStringLiteral("Result"), mCarry);
    mForm->addRow(QString(), mReset);
    mForm->addRow(QStringLiteral("Keep one per"), mScope);
    mForm->addRow(QStringLiteral("Type"), mType);
    mForm->addRow(QStringLiteral("Unit"), mUnit);
    mForm->addRow(QStringLiteral("Default"), mDefault);
    mForm->addRow(QStringLiteral("Range"), bounds);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addLayout(mForm);
    layout->addWidget(mSummary);
    layout->addWidget(mError);
    layout->addStretch();
    static_cast<void>(
        AddButtons(*this, *layout, isEditing == true ? QStringLiteral("Apply") : QStringLiteral("Add Variable")));
    connect(mSource, &QComboBox::currentIndexChanged, this, &RenderLogicVariableDialog::refreshSource);
    connect(mField, &QComboBox::currentIndexChanged, this, &RenderLogicVariableDialog::refreshSource);
    connect(mCarry, &QComboBox::currentIndexChanged, this, &RenderLogicVariableDialog::refreshSource);
    connect(mType, &QComboBox::currentIndexChanged, this, &RenderLogicVariableDialog::refreshSummary);
    connect(mScope, &QComboBox::currentIndexChanged, this, &RenderLogicVariableDialog::refreshSummary);
    resize(DIALOG_WIDTH, sizeHint().height());
    const QString name = mName->text();
    const QString defaultText = mDefault->text();
    refreshSource();
    if (isEditing == true)
    {
        // Opening the form changes nothing.
        mName->setText(name);
        mDefault->setText(defaultText);
    }
    mName->setFocus();
}

void RenderLogicVariableDialog::FocusName()
{
    mName->setFocus();
    mName->selectAll();
}

void RenderLogicVariableDialog::refreshSource()
{
    const QString source = mSource->currentData().toString();
    mForm->setRowVisible(mField, source == FROM_FIELD);
    mForm->setRowVisible(mCarry, source == FROM_CARRY);
    mForm->setRowVisible(mReset, source == FROM_CARRY);
    const int32 index = mField->currentIndex();
    if (source == FROM_FIELD && index >= 0)
    {
        const RenderLogicEntityField& field = mFieldValues.at(index);
        mScope->setCurrentIndex(mScope->findData(TARGET));
        if (field.Component.isEmpty() == false)
        {
            if (mIsEditing == false)
            {
                mType->setCurrentText(field.IsSwitch == true ? BOOLEAN : FLOAT32);
            }
            mDefault->setText(field.IsSwitch == true ? (field.Value != 0 ? QStringLiteral("On") : QStringLiteral("Off"))
                                                     : QString::number(field.Value, 'g', VALUE_DIGITS));
            if (mIsEditing == false)
            {
                const QString name = mField->currentText().section(QStringLiteral(" · "), 0, 0);
                mName->setText(QStringLiteral("%1 %2").arg(name, field.Field));
            }
        }
    }
    if (source == FROM_CARRY)
    {
        QVector<RenderVariable> variables;
        QVector<RenderEvent> events;
        QString ignored;
        static_cast<void>(mActions.ReadDraft(variables, events, ignored));
        for (const RenderVariable& variable : variables)
        {
            if (variable.Id == mCarry->currentData().toString())
            {
                mType->setCurrentText(variable.Type.toString());
                mUnit->setText(variable.Unit);
                if (mName->text().isEmpty() == true)
                {
                    mName->setText(QStringLiteral("Last %1").arg(variable.Name));
                }
            }
        }
        if (mScope->currentData() != VIEW && mScope->currentData() != TARGET)
        {
            mScope->setCurrentIndex(mScope->findData(VIEW));
        }
    }
    mScope->setEnabled(source != FROM_FIELD);
    mType->setEnabled(source != FROM_CARRY && mVariable.Type.isString() == true);
    refreshSummary();
}

void RenderLogicVariableDialog::refreshSummary()
{
    ShowText(*mError, {});
    const QJsonValue type = mVariable.Type.isString() == true ? QJsonValue(mType->currentText()) : mVariable.Type;
    QString text = DescribeRenderVariableScope(mScope->currentData().toString()) +
                   QStringLiteral(" %1 bytes each.").arg(GetRenderVariableBytes(type));
    if (mSource->currentData() == FROM_FIELD)
    {
        text += QStringLiteral(" The value follows the World while you edit. A built game keeps the value it was "
                               "saved with, and uses the default when the object is missing.");
    }
    else if (mSource->currentData() == FROM_CARRY)
    {
        text += QStringLiteral(" It receives the chosen result when a render completes, for the next render to use.");
    }
    else if (mVariable.Writer.isEmpty() == false)
    {
        text += QStringLiteral(" %1 writes it.").arg(mVariable.Writer);
    }
    mSummary->setText(text);
    mDefault->setPlaceholderText(
        mVariable.Writer.isEmpty() == false ? QStringLiteral("Empty: unset until its writer runs") : QString());
}

bool RenderLogicVariableDialog::read(RenderVariable& outVariable, QString& outError) const
{
    outVariable = mVariable;
    outVariable.Name = mName->text().trimmed();
    outVariable.Namespace = mNamespace->text().trimmed();
    outVariable.Unit = mUnit->text().trimmed();
    outVariable.Scope = mScope->currentData().toString();
    outVariable.Field = {};
    outVariable.CarryFrom.clear();
    if (outVariable.Name.isEmpty() == true)
    {
        outError = QStringLiteral("Enter a name, such as Aperture power.");
        return false;
    }
    if (mSource->currentData() == FROM_FIELD)
    {
        outVariable.Field = mFields.at(mField->currentIndex());
        outVariable.Field.Variable = outVariable.Id;
    }
    else if (mSource->currentData() == FROM_CARRY)
    {
        outVariable.CarryFrom = mCarry->currentData().toString();
        outVariable.ShouldResetOnMissing = mReset->isChecked();
    }
    if (mVariable.Type.isString() == false)
    {
        return true;
    }
    const QString type = mType->currentText();
    outVariable.Type = type;
    const QString text = mDefault->text().trimmed();
    if (text.isEmpty() == true)
    {
        outVariable.Default = QJsonValue();
    }
    else if (type == BOOLEAN)
    {
        const bool isOn = text.compare(QStringLiteral("On"), Qt::CaseInsensitive) == 0 || text == QStringLiteral("1");
        if (isOn == false && text.compare(QStringLiteral("Off"), Qt::CaseInsensitive) != 0 &&
            text != QStringLiteral("0"))
        {
            outError = QStringLiteral("A Boolean default is On or Off.");
            return false;
        }
        outVariable.Default = isOn;
    }
    else if (ReadNumber(text, type, outVariable.Default) == false)
    {
        outError = QStringLiteral("Enter a %1 number as the default, such as 1.").arg(type);
        return false;
    }
    outVariable.Bounds = {};
    if (mMinimum->text().trimmed().isEmpty() == false || mMaximum->text().trimmed().isEmpty() == false)
    {
        QJsonValue minimum;
        QJsonValue maximum;
        if (type == BOOLEAN || ReadNumber(mMinimum->text(), type, minimum) == false ||
            ReadNumber(mMaximum->text(), type, maximum) == false)
        {
            outError = QStringLiteral("Enter both ends of the range as %1 numbers, or leave both empty.").arg(type);
            return false;
        }
        outVariable.Bounds = {minimum, maximum};
    }
    return true;
}

void RenderLogicVariableDialog::accept()
{
    RenderVariable variable;
    QString error;
    if (read(variable, error) == true)
    {
        RenderScriptActions& scripts = mActions.GetScripts();
        RenderGraphSnapshot candidate = scripts.GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
        if (mIsEditing == false)
        {
            QVector<RenderVariable> variables;
            QVector<RenderEvent> events;
            if (ParseRenderVariables(candidate.Scripts, variables, events, error) == false)
            {
                ShowText(*mError, error);
                return;
            }
            variable.Id = MakeVariableId(variable.Name, GetTakenIds(mActions, variables));
            variable.Field.Variable = variable.Field.Entity.isEmpty() == true ? QString() : variable.Id;
        }
        const bool isEdited = mIsEditing == true ? ReplaceRenderVariable(candidate.Scripts, variable, error)
                                                 : AddRenderVariable(candidate.Scripts, variable, error);
        if (isEdited == true &&
            mActions.Commit(candidate, mIsEditing == true ? "Edit Variable" : "Add Variable", variable.Id, error) ==
                true)
        {
            mVariable = Move(variable);
            QDialog::accept();
            return;
        }
    }
    ShowText(*mError, error);
}

RenderEventDialog::RenderEventDialog(RenderLogicActions& inoutActions,
                                     const RenderEventPreset& preset,
                                     QWidget* parentOrNull)
    : QDialog(parentOrNull), mActions(inoutActions), mPreset(preset), mForm(new QFormLayout),
      mStatus(MakeText(QStringLiteral("renderEventStatus"), *this)), mOperation(new QComboBox(this)),
      mResult(new QComboBox(this)), mReads(new QListWidget(this)), mFirst(new QComboBox(this)),
      mSecond(new QComboBox(this)), mSupplied(new QComboBox(this)), mInput(new QComboBox(this)),
      mFieldType(new QComboBox(this)), mCount(new QSpinBox(this)), mOutput(new QComboBox(this)),
      mNewName(new QLineEdit(this)), mNewScope(new QComboBox(this)),
      mNewScopeText(MakeText(QStringLiteral("renderEventNewScopeText"), *this)), mTrigger(new QComboBox(this)),
      mName(new QLineEdit(this)), mTargets(new QComboBox(this)),
      mDevelopment(new QCheckBox(QStringLiteral("Leave out of released games"), this)),
      mSummary(MakeText(QStringLiteral("renderEventSummary"), *this)),
      mError(MakeText(QStringLiteral("renderEventError"), *this, true)), mAccept(nullptr)
{
    setObjectName(QStringLiteral("renderEventDialog"));
    setWindowTitle(QStringLiteral("New Event"));
    mOperation->setObjectName(QStringLiteral("renderEventOperation"));
    mResult->setObjectName(QStringLiteral("renderEventResult"));
    mReads->setObjectName(QStringLiteral("renderEventReads"));
    mFirst->setObjectName(QStringLiteral("renderEventFirst"));
    mSecond->setObjectName(QStringLiteral("renderEventSecond"));
    mSupplied->setObjectName(QStringLiteral("renderEventSupplied"));
    mInput->setObjectName(QStringLiteral("renderEventInput"));
    mFieldType->setObjectName(QStringLiteral("renderEventFieldType"));
    mCount->setObjectName(QStringLiteral("renderEventCount"));
    mOutput->setObjectName(QStringLiteral("renderEventOutput"));
    mNewName->setObjectName(QStringLiteral("renderEventNewName"));
    mNewScope->setObjectName(QStringLiteral("renderEventNewScope"));
    mTrigger->setObjectName(QStringLiteral("renderEventTrigger"));
    mName->setObjectName(QStringLiteral("renderEventName"));
    mTargets->setObjectName(QStringLiteral("renderEventTargets"));
    mDevelopment->setObjectName(QStringLiteral("renderEventDevelopment"));
    mReads->setMaximumHeight(READS_HEIGHT);
    mFieldType->addItems({FLOAT32, UINT32, QStringLiteral("Int32")});
    mCount->setRange(1, MAX_RECORDS);
    mName->setValidator(new QRegularExpressionValidator(
        QRegularExpression(
            QStringLiteral("[A-Za-z][A-Za-z0-9_-]{0,%1}").arg(RenderGraphDocument::MAX_IDENTIFIER_LENGTH - 1)),
        mName));
    FillScopes(*mNewScope);
    FillTargets(*mTargets, inoutActions.GetController().GetContext(), nullptr);

    QString error;
    static_cast<void>(inoutActions.ReadDraft(mVariables, mEvents, error));
    ShowText(*mStatus, error);
    for (const RenderLogicOperation& operation : GetRenderLogicOperations())
    {
        mOperation->addItem(operation.Label, operation.Id);
        mOperation->setItemData(mOperation->count() - 1, operation.Description, Qt::ToolTipRole);
    }
    mOperation->setCurrentIndex(qMax(0, mOperation->findData(preset.Operation)));
    for (const RenderVariable& variable : mVariables)
    {
        if (IsScalar(variable) == true)
        {
            QListWidgetItem* item = new QListWidgetItem(variable.GetTitle(), mReads);
            item->setData(Qt::UserRole, variable.Id);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            item->setCheckState(preset.Reads.contains(variable.Id) == true ? Qt::Checked : Qt::Unchecked);
            mFirst->addItem(variable.GetTitle(), variable.Id);
            mSecond->addItem(variable.GetTitle(), variable.Id);
            mSupplied->addItem(variable.GetTitle(), variable.Id);
        }
        if (IsOutputType(variable) == true && variable.Owner.isEmpty() == true && variable.Writer.isEmpty() == true &&
            variable.Field.Entity.isEmpty() == true && variable.CarryFrom.isEmpty() == true)
        {
            mOutput->addItem(variable.GetTitle(), variable.Id);
        }
    }
    mSupplied->addItem(QStringLiteral("New variable"), NEW_VARIABLE);
    mOutput->addItem(QStringLiteral("New variable"), NEW_VARIABLE);
    const int32 first = mFirst->findData(preset.Reads.value(0));
    const int32 second = mSecond->findData(preset.Reads.value(1));
    mFirst->setCurrentIndex(qMax(0, first));
    mSecond->setCurrentIndex(second >= 0 ? second : qMin(mSecond->count() - 1, mFirst->currentIndex() == 0 ? 1 : 0));
    mSupplied->setCurrentIndex(preset.Reads.isEmpty() == true ? mSupplied->count() - 1 : qMax(0, first));
    // A variable that already has a source cannot receive another one, so the form then offers a new variable.
    const int32 output = preset.Output.isEmpty() == true ? -1 : mOutput->findData(preset.Output);
    mOutput->setCurrentIndex(output >= 0 ? output : mOutput->count() - 1);

    mForm->addRow(QStringLiteral("Do"), mOperation);
    mForm->addRow(QStringLiteral("With"), mResult);
    mForm->addRow(QStringLiteral("Variables"), mReads);
    mForm->addRow(QStringLiteral("Value"), mFirst);
    mForm->addRow(QStringLiteral("Reference"), mSecond);
    mForm->addRow(QStringLiteral("Variable"), mSupplied);
    mForm->addRow(QStringLiteral("Graph input"), mInput);
    mForm->addRow(QStringLiteral("Buffer field"), mFieldType);
    mForm->addRow(QStringLiteral("Records"), mCount);
    mForm->addRow(QStringLiteral("Save to"), mOutput);
    mForm->addRow(QStringLiteral("New variable"), mNewName);
    mForm->addRow(QStringLiteral("Keep one per"), mNewScope);
    mForm->addRow(QString(), mNewScopeText);
    mForm->addRow(QStringLiteral("Runs"), mTrigger);
    mForm->addRow(QStringLiteral("Event name"), mName);
    mForm->addRow(QStringLiteral("Runs for"), mTargets);
    mForm->addRow(QString(), mDevelopment);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(mStatus);
    layout->addLayout(mForm);
    layout->addWidget(mSummary);
    layout->addWidget(mError);
    layout->addStretch();
    mAccept = AddButtons(*this, *layout, QStringLiteral("Add Event"));
    for (QComboBox* box : {mOperation, mResult, mFirst, mSecond, mSupplied, mInput, mOutput})
    {
        connect(box, &QComboBox::currentIndexChanged, this, &RenderEventDialog::refreshForm);
    }
    connect(mNewScope, &QComboBox::currentIndexChanged, this, &RenderEventDialog::refreshSummary);
    connect(mReads, &QListWidget::itemChanged, this, &RenderEventDialog::refreshForm);
    connect(mTrigger, &QComboBox::activated, this, [this]() { mIsTriggerEdited = true; });
    connect(mName, &QLineEdit::textEdited, this, [this]() { mIsNameEdited = true; });
    connect(&inoutActions.GetController(),
            &RenderScriptController::Changed,
            this,
            &RenderEventDialog::refreshCandidates);
    mIsRefreshing = true;
    mNewScope->setCurrentIndex(mNewScope->findData(getOperation().Shape == RenderLogicShape::Supply ? TARGET : VIEW));
    mIsRefreshing = false;
    refreshCandidates();
    resize(DIALOG_WIDTH, sizeHint().height());
    mOperation->setFocus();
}

void RenderEventDialog::showError(const QString& message)
{
    ShowText(*mError, message);
}

const RenderLogicOperation& RenderEventDialog::getOperation() const
{
    return GetRenderLogicOperations().at(qMax(0, mOperation->currentIndex()));
}

const RenderScriptCandidate* RenderEventDialog::selectedCandidateOrNull() const
{
    const QComboBox* box = getOperation().Shape == RenderLogicShape::Supply ? mInput
                           : getOperation().Shape == RenderLogicShape::Pair ? nullptr
                                                                            : mResult;
    if (box == nullptr || box->currentIndex() < 0 || box->currentData().toString() == FROM_VARIABLES)
    {
        return nullptr;
    }
    const int32 index = box->currentData().toInt();
    return index >= 0 && index < mCandidates.size() ? &mCandidates.at(index) : nullptr;
}

QStringList RenderEventDialog::getReads() const
{
    const QString supplied = mSupplied->currentData().toString();
    switch (getOperation().Shape)
    {
        case RenderLogicShape::Pair:
            return mFirst->count() == 0
                       ? QStringList()
                       : QStringList{mFirst->currentData().toString(), mSecond->currentData().toString()};
        case RenderLogicShape::Supply:
            return supplied == NEW_VARIABLE ? QStringList() : QStringList{supplied};
        case RenderLogicShape::Reduce:
        case RenderLogicShape::Observe:
        case RenderLogicShape::Custom:
            break;
    }
    QStringList reads;
    if (selectedCandidateOrNull() != nullptr)
    {
        return reads;
    }
    for (int32 row = 0; row < mReads->count(); ++row)
    {
        if (mReads->item(row)->checkState() == Qt::Checked)
        {
            reads.append(mReads->item(row)->data(Qt::UserRole).toString());
        }
    }
    return reads;
}

void RenderEventDialog::refreshCandidates()
{
    const RenderScriptController& controller = mActions.GetController();
    if (mResult->count() > 0 && mCandidates == controller.GetCandidates())
    {
        refreshSummary();
        return;
    }
    mCandidates = controller.GetCandidates();
    mIsRefreshing = true;
    mResult->clear();
    mInput->clear();
    mResult->addItem(QStringLiteral("Variables"), FROM_VARIABLES);
    for (int32 index = 0; index < mCandidates.size(); ++index)
    {
        const RenderScriptCandidate& candidate = mCandidates.at(index);
        if (candidate.UnsupportedReason.isEmpty() == false)
        {
            continue;
        }
        QComboBox* box = candidate.IsWrite == true ? mInput : mResult;
        box->addItem(candidate.IsWrite == true ? candidate.GetName()
                                               : QStringLiteral("Result %1").arg(candidate.GetName()),
                     index);
        if (candidate.Producer == mPreset.Producer &&
            (mPreset.Port.isEmpty() == true || candidate.Port == mPreset.Port))
        {
            box->setCurrentIndex(box->count() - 1);
        }
    }
    mIsRefreshing = false;
    refreshForm();
}

QString RenderEventDialog::getProposedId() const
{
    QStringList taken = GetTakenIds(mActions, mVariables);
    const QDir folder(QDir(mActions.GetController().GetContext().ProjectRoot).filePath(SOURCE_FOLDER));
    for (const QString& file : folder.entryList(QDir::Files))
    {
        // A new callback never replaces a file.
        taken.append(file.section(QLatin1Char('.'), 0, 0));
    }
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    const QStringList reads = getReads();
    QString subject = candidateOrNull != nullptr ? candidateOrNull->Producer.section(QLatin1Char('/'), -1) +
                                                       QLatin1Char('_') + candidateOrNull->Port
                                                 : reads.value(0);
    return GetAvailableRenderScriptId(subject.isEmpty() == true ? getOperation().Id
                                                                : getOperation().Id + QLatin1Char('_') + subject,
                                      taken);
}

QString RenderEventDialog::getTrigger() const
{
    return mTrigger->currentData().toString();
}

void RenderEventDialog::refreshForm()
{
    if (mIsRefreshing == true)
    {
        return;
    }
    mIsRefreshing = true;
    const RenderLogicOperation& operation = getOperation();
    const RenderLogicShape shape = operation.Shape;
    const bool isSupply = shape == RenderLogicShape::Supply;
    const bool isPair = shape == RenderLogicShape::Pair;
    const bool hasSourceChoice = isSupply == false && isPair == false;
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    const bool isResult = candidateOrNull != nullptr && isSupply == false;
    const bool isBuffer = isResult == true && candidateOrNull->Kind == QStringLiteral("Buffer");
    mForm->setRowVisible(mResult, hasSourceChoice);
    mForm->setRowVisible(mReads, hasSourceChoice == true && isResult == false && mReads->count() > 0);
    mForm->setRowVisible(mFirst, isPair);
    mForm->setRowVisible(mSecond, isPair);
    if (isPair == true)
    {
        qobject_cast<QLabel*>(mForm->labelForField(mFirst))->setText(operation.First);
        qobject_cast<QLabel*>(mForm->labelForField(mSecond))->setText(operation.Second);
    }
    mForm->setRowVisible(mSupplied, isSupply);
    mForm->setRowVisible(mInput, isSupply);
    mForm->setRowVisible(mFieldType, isBuffer);
    mForm->setRowVisible(mCount, isBuffer);
    if (isBuffer == true)
    {
        const int32 most = static_cast<int32>(
            qBound(int64{1}, candidateOrNull->Bytes / static_cast<int64>(sizeof(uint32)), int64{MAX_RECORDS}));
        const bool wasFull = mCount->value() == mCount->maximum() || mCount->value() == 1;
        mCount->setMaximum(most);
        mCount->setValue(wasFull == true ? most : mCount->value());
    }
    const bool hasOutput = isSupply == false && shape != RenderLogicShape::Observe;
    const int32 nothing = mOutput->findData(NOTHING);
    if (shape == RenderLogicShape::Custom && nothing < 0)
    {
        mOutput->addItem(QStringLiteral("Nothing; it only reports"), NOTHING);
    }
    else if (shape != RenderLogicShape::Custom && nothing >= 0)
    {
        mOutput->removeItem(nothing);
    }
    mForm->setRowVisible(mOutput, hasOutput);
    const bool isNew = (hasOutput == true && mOutput->currentData() == NEW_VARIABLE) ||
                       (isSupply == true && mSupplied->currentData() == NEW_VARIABLE);
    mForm->setRowVisible(mNewName, isNew);
    mForm->setRowVisible(mNewScope, isNew);
    mForm->setRowVisible(mNewScopeText, isNew);
    if (isNew == true && mNewName->isModified() == false)
    {
        QString subject = candidateOrNull != nullptr ? candidateOrNull->Port : operation.Label.toLower();
        subject.replace(0, qMin(subject.size(), qsizetype{1}), subject.left(1).toUpper());
        const QString name = isSupply == true || candidateOrNull == nullptr
                                 ? subject
                                 : QStringLiteral("%1 %2").arg(subject, operation.Label.toLower());
        mNewName->setText(name);
    }
    const QStringList reads = getReads();
    const QString previous = mIsTriggerEdited == true ? getTrigger() : QString();
    mTrigger->clear();
    QStringList triggers =
        isSupply == true   ? QStringList{BEFORE_RENDER, QStringLiteral("HostFrame")}
        : isResult == true ? QStringList{QStringLiteral("AfterAccumulation"), EVERY_RENDER, QStringLiteral("OnDemand")}
                           : GetRenderEventTriggers();
    if (isResult == true && candidateOrNull->Cadences.isEmpty() == false)
    {
        // A graph without Accumulate never completes an accumulation, for example.
        triggers.removeIf(
            [candidateOrNull](const QString& trigger) { return candidateOrNull->Cadences.contains(trigger) == false; });
    }
    const QString proposed = isSupply == true || isResult == true ? triggers.value(0, EVERY_RENDER)
                                                                  : GetRenderLogicTrigger(reads, mVariables, mEvents);
    if (triggers.contains(proposed) == false)
    {
        triggers.prepend(proposed);
    }
    for (const QString& trigger : triggers)
    {
        mTrigger->addItem(DescribeRenderScriptTrigger(trigger), trigger);
    }
    mTrigger->setCurrentIndex(qMax(0, mTrigger->findData(previous.isEmpty() == true ? proposed : previous)));
    if (mIsNameEdited == false)
    {
        mName->setText(getProposedId());
        mDevelopment->setChecked(shape == RenderLogicShape::Observe);
    }
    mIsRefreshing = false;
    refreshSummary();
}

void RenderEventDialog::refreshSummary()
{
    if (mIsRefreshing == true)
    {
        return;
    }
    showError({});
    const RenderScriptController& controller = mActions.GetController();
    const RenderLogicShape shape = getOperation().Shape;
    const bool shouldHaveInput = shape == RenderLogicShape::Supply;
    ShowText(*mStatus,
             shouldHaveInput == false || mInput->count() > 0 ? QString()
             : controller.HasCandidates() == true
                 ? QStringLiteral("This configuration has no input a variable can supply. Add a ToneMap or Accumulate "
                                  "node first.")
             : controller.GetProblem().isEmpty() == false
                 ? controller.GetProblem()
                 : QStringLiteral("Checking which values this configuration offers…"));
    mNewScopeText->setText(DescribeRenderVariableScope(mNewScope->currentData().toString()));
    QStringList summary{getOperation().Description};
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    if (candidateOrNull != nullptr && candidateOrNull->IsWrite == false)
    {
        const int64 bytes = candidateOrNull->Kind == QStringLiteral("Buffer")
                                ? static_cast<int64>(sizeof(uint32)) * mCount->value()
                                : candidateOrNull->Bytes;
        summary.append(QStringLiteral("Copies %1 bytes from the GPU per run, after the render completes.").arg(bytes));
        if (candidateOrNull->PreviewReason.isEmpty() == false)
        {
            summary.append(candidateOrNull->PreviewReason);
        }
    }
    if (controller.GetSetupCommands().isEmpty() == false)
    {
        summary.append(QStringLiteral("You can add the event now, but it cannot run yet. %1\n%2")
                           .arg(controller.GetSetupMessage(), controller.GetSetupCommands().join(QLatin1Char('\n'))));
    }
    mSummary->setText(summary.join(QLatin1Char('\n')));
    mAccept->setEnabled(shouldHaveInput == false || mInput->count() > 0);
}

bool RenderEventDialog::commit(QString& outError)
{
    const RenderScriptContext& context = mActions.GetController().GetContext();
    const RenderLogicOperation& operation = getOperation();
    const RenderScriptCandidate* candidateOrNull = selectedCandidateOrNull();
    const bool isSupply = operation.Shape == RenderLogicShape::Supply;
    const QString trigger = getTrigger();
    if (mName->hasAcceptableInput() == false)
    {
        outError = QStringLiteral("Name the event with a letter followed by letters, digits, - or _.");
        return false;
    }
    if (isSupply == true && candidateOrNull == nullptr)
    {
        outError = QStringLiteral("Choose the graph input to supply.");
        return false;
    }
    RenderGraphSnapshot candidate =
        mActions.GetScripts().GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    const QString rootGraph = mActions.GetScripts().GetDocument().GetRootGraph();
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    if (ParseRenderVariables(candidate.Scripts, variables, events, outError) == false)
    {
        return false;
    }
    QStringList reads = getReads();
    QString output = operation.Shape == RenderLogicShape::Observe || isSupply == true
                         ? QString()
                         : mOutput->currentData().toString();
    output = output == NOTHING ? QString() : output;
    if (output == NEW_VARIABLE || (isSupply == true && mSupplied->currentData() == NEW_VARIABLE))
    {
        RenderVariable created;
        created.Name = mNewName->text().trimmed();
        created.Namespace = DEFAULT_NAMESPACE;
        created.Scope = mNewScope->currentData().toString();
        if (isSupply == true)
        {
            // Start with the authored value, so nothing changes until the variable does.
            created.Type = candidateOrNull->Layout.isString() == true ? candidateOrNull->Layout : QJsonValue(FLOAT32);
            created.Default = candidateOrNull->Authored.isDouble() == true ? candidateOrNull->Authored : QJsonValue(1);
        }
        created.Id = MakeVariableId(created.Name, GetTakenIds(mActions, variables) + QStringList{mName->text()});
        if (AddRenderVariable(candidate.Scripts, created, outError) == false)
        {
            return false;
        }
        variables.append(created);
        if (isSupply == true)
        {
            reads = {created.Id};
        }
        else
        {
            output = created.Id;
        }
    }
    if (reads.isEmpty() == true && (candidateOrNull == nullptr || isSupply == true) &&
        operation.Shape != RenderLogicShape::Custom)
    {
        outError = variables.isEmpty() == true || mReads->count() == 0
                       ? QStringLiteral("The project has no variable to read. Add one first, or choose a result.")
                       : QStringLiteral("Choose at least one variable to read.");
        return false;
    }
    if (operation.Shape == RenderLogicShape::Pair && reads.value(0) == reads.value(1))
    {
        outError = QStringLiteral("Choose two different variables.");
        return false;
    }
    RenderEvent event;
    RenderScriptAttachment& attachment = event.Attachment;
    attachment.Id = mName->text();
    attachment.Source = SOURCE_FOLDER + QLatin1Char('/') + attachment.Id + GetRenderScriptSuffix();
    attachment.Graph = context.Graph;
    attachment.Root = context.Root;
    attachment.Configuration = context.Configuration;
    attachment.IsDevelopment = mDevelopment->isChecked();
    attachment.HasVariableBindings = true;
    ReadTargets(*mTargets, context, attachment);
    // Buffer writers may share a port through separate records, which the project tools check.
    const QString supplier = isSupply == true && candidateOrNull->Kind == QStringLiteral("Input")
                                 ? FindSupplier(candidate.Scripts, attachment, *candidateOrNull)
                                 : QString();
    if (supplier.isEmpty() == false)
    {
        outError = QStringLiteral("%1 already supplies %2.%3. Choose another input, or remove %1 first.")
                       .arg(supplier, candidateOrNull->Producer, candidateOrNull->Port);
        return false;
    }
    if (QFileInfo::exists(QDir(context.ProjectRoot).filePath(attachment.Source)) == true)
    {
        outError = QStringLiteral("%1 already exists. Choose another event name.").arg(attachment.Source);
        return false;
    }
    QStringList outputTypes;
    if (candidateOrNull != nullptr)
    {
        const QJsonArray declared = GetRenderScriptEndpoints(candidate, rootGraph, context.Configuration);
        QStringList ids;
        for (const QJsonValueConstRef port : declared)
        {
            ids.append(port.toObject().value(QStringLiteral("id")).toString());
        }
        attachment.Ports.append(MakeRenderScriptPort(*candidateOrNull,
                                                     GetAvailableRenderScriptId(candidateOrNull->Port, ids),
                                                     trigger,
                                                     mFieldType->currentText(),
                                                     mCount->value()));
        if (isSupply == true)
        {
            outputTypes.append(candidateOrNull->Layout.toString());
        }
    }
    else
    {
        attachment.Cadence = trigger;
    }
    for (const RenderVariable& variable : variables)
    {
        if (reads.contains(variable.Id) == true)
        {
            event.Bindings.append(
            {
                .Variable = variable.Id,
                .Access = GetRenderLogicAccess(variable, trigger, events),
            });
        }
        if (variable.Id == output)
        {
            event.Bindings.append({ .Variable = output, .Access = RenderVariableAccess::Write });
            outputTypes.append(variable.Type.toString());
        }
    }
    const QByteArray source = MakeRenderLogicSource(operation.Id, event, reads, outputTypes);
    if (AddRenderEvent(candidate, rootGraph, event, source, outError) == false ||
        mActions.Commit(candidate, "Add Event", attachment.Id, outError) == false)
    {
        return false;
    }
    mId = attachment.Id;
    return true;
}

void RenderEventDialog::accept()
{
    QString error;
    if (commit(error) == true)
    {
        QDialog::accept();
        return;
    }
    showError(error);
}

RenderTriggerDialog::RenderTriggerDialog(RenderLogicActions& inoutActions,
                                         const RenderEvent& event,
                                         QWidget* parentOrNull)
    : QDialog(parentOrNull), mActions(inoutActions), mEvent(event), mForm(new QFormLayout),
      mTrigger(new QComboBox(this)), mWatches(new QListWidget(this)), mWatched(new QComboBox(this)),
      mDetail(new QComboBox(this)), mAdd(new QPushButton(QStringLiteral("Add"), this)),
      mRemove(new QPushButton(QStringLiteral("Remove Selected"), this)), mTargets(new QComboBox(this)),
      mDevelopment(new QCheckBox(QStringLiteral("Leave out of released games"), this)),
      mSummary(MakeText(QStringLiteral("renderTriggerSummary"), *this)),
      mError(MakeText(QStringLiteral("renderTriggerError"), *this, true))
{
    setObjectName(QStringLiteral("renderTriggerDialog"));
    setWindowTitle(QStringLiteral("Edit Event — %1").arg(event.Attachment.Id));
    mTrigger->setObjectName(QStringLiteral("renderTrigger"));
    mWatches->setObjectName(QStringLiteral("renderTriggerWatches"));
    mWatched->setObjectName(QStringLiteral("renderTriggerSource"));
    mDetail->setObjectName(QStringLiteral("renderTriggerDetail"));
    mAdd->setObjectName(QStringLiteral("renderTriggerAdd"));
    mRemove->setObjectName(QStringLiteral("renderTriggerRemove"));
    mTargets->setObjectName(QStringLiteral("renderTriggerTargets"));
    mDevelopment->setObjectName(QStringLiteral("renderTriggerDevelopment"));
    mWatches->setMaximumHeight(READS_HEIGHT);
    mAdd->setAutoDefault(false);
    mRemove->setAutoDefault(false);

    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString ignored;
    static_cast<void>(inoutActions.ReadDraft(variables, events, ignored));
    QStringList triggers = GetRenderEventTriggers();
    const QString written = GetRenderLogicTrigger(event.GetVariables(RenderVariableAccess::Read), variables, events);
    for (const QString& needed : {event.Attachment.Cadence, written})
    {
        if (triggers.contains(needed) == false && needed.isEmpty() == false)
        {
            triggers.prepend(needed);
        }
    }
    for (const QString& trigger : triggers)
    {
        mTrigger->addItem(DescribeRenderScriptTrigger(trigger), trigger);
    }
    mTrigger->setCurrentIndex(qMax(0, mTrigger->findData(event.Attachment.Cadence)));
    mWatched->addItem(QStringLiteral("Any light"), COLLECTION + QStringLiteral("AnyLight"));
    mWatched->addItem(QStringLiteral("Any geometry"), COLLECTION + QStringLiteral("AnyGeometry"));
    mWatched->addItem(QStringLiteral("Camera"), HOST + QStringLiteral("Camera"));
    mWatched->addItem(QStringLiteral("Time"), HOST + QStringLiteral("Time"));
    mWatched->addItem(QStringLiteral("Random seed"), HOST + QStringLiteral("Seed"));
    for (const QJsonObject& entity : GetRenderLogicEntities(inoutActions.GetController().GetWorld()))
    {
        mWatched->addItem(GetRenderLogicEntityName(entity), ENTITY + GetRenderLogicEntityKey(entity));
    }
    FillTargets(*mTargets, inoutActions.GetController().GetContext(), &event.Attachment);
    mDevelopment->setChecked(event.Attachment.IsDevelopment);

    QHBoxLayout* picker = new QHBoxLayout;
    picker->addWidget(mWatched, 1);
    picker->addWidget(mDetail, 1);
    picker->addWidget(mAdd);
    mForm->addRow(QStringLiteral("Runs"), mTrigger);
    mForm->addRow(QStringLiteral("Also watches"), mWatches);
    mForm->addRow(QStringLiteral("Watch"), picker);
    mForm->addRow(QString(), mRemove);
    mForm->addRow(QStringLiteral("Runs for"), mTargets);
    mForm->addRow(QString(), mDevelopment);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addLayout(mForm);
    layout->addWidget(mSummary);
    layout->addWidget(mError);
    layout->addStretch();
    static_cast<void>(AddButtons(*this, *layout, QStringLiteral("Apply")));
    connect(mTrigger, &QComboBox::currentIndexChanged, this, &RenderTriggerDialog::refreshWatches);
    connect(mWatched, &QComboBox::currentIndexChanged, this, &RenderTriggerDialog::refreshDetails);
    connect(mDetail, &QComboBox::currentIndexChanged, this, &RenderTriggerDialog::refreshWatches);
    connect(mAdd, &QPushButton::clicked, this, &RenderTriggerDialog::addWatch);
    connect(mRemove, &QPushButton::clicked, this, [this]() {
        if (mWatches->currentRow() >= 0)
        {
            mEvent.Watch.removeAt(mWatches->currentRow());
            refreshWatches();
        }
    });
    refreshDetails();
    resize(DIALOG_WIDTH, sizeHint().height());
}

void RenderTriggerDialog::refreshDetails()
{
    const QSignalBlocker blocker(mDetail);
    mDetail->clear();
    const QString source = mWatched->currentData().toString();
    if (source.startsWith(HOST) == false)
    {
        for (const QString& change : CHANGE_KINDS)
        {
            const bool isEntityChange = change != QStringLiteral("Membership");
            mDetail->addItem(isEntityChange == true ? QStringLiteral("%1 changes").arg(change)
                                                    : QStringLiteral("Added or removed"),
                             change);
        }
    }
    if (source.startsWith(ENTITY) == true)
    {
        for (const QJsonObject& entity : GetRenderLogicEntities(mActions.GetController().GetWorld()))
        {
            if (ENTITY + GetRenderLogicEntityKey(entity) == source)
            {
                for (const RenderLogicEntityField& field : GetRenderLogicEntityFields(entity))
                {
                    const QString name = field.Component + QLatin1Char('.') + field.Field;
                    mDetail->addItem(name, name);
                }
            }
        }
    }
    mDetail->setEnabled(mDetail->count() > 0);
    refreshWatches();
}

void RenderTriggerDialog::addWatch()
{
    const QString source = mWatched->currentData().toString();
    const QString detail = mDetail->currentData().toString();
    const QString target = source.section(QLatin1Char(':'), 1);
    const QJsonObject watch = source.startsWith(HOST) == true         ? MakeRenderEventHostWatch(target)
                              : source.startsWith(COLLECTION) == true ? MakeRenderEventCollectionWatch(target, {detail})
                              : detail.contains(QLatin1Char('.')) == true
                                  ? MakeRenderEventFieldWatch(target,
                                                              detail.section(QLatin1Char('.'), 0, 0),
                                                              detail.section(QLatin1Char('.'), 1))
                                  : MakeRenderEventEntityWatch(target, {detail});
    const QStringList added = GetRenderEventWatchChannels(mEvent.Attachment.Id, watch);
    for (const QJsonValueConstRef existing : mEvent.Watch)
    {
        const QStringList channels = GetRenderEventWatchChannels(mEvent.Attachment.Id, existing.toObject());
        if (channels.contains(added.value(0)) == true)
        {
            ShowText(*mError, QStringLiteral("The event already watches this source."));
            return;
        }
    }
    mEvent.Watch.append(watch);
    refreshWatches();
}

void RenderTriggerDialog::refreshWatches()
{
    ShowText(*mError, {});
    const int32 row = mWatches->currentRow();
    mWatches->clear();
    const QJsonObject& world = mActions.GetController().GetWorld();
    for (const QJsonValueConstRef watch : mEvent.Watch)
    {
        mWatches->addItem(DescribeRenderEventWatch(watch.toObject(), world));
    }
    mWatches->setCurrentRow(qMin(row, mWatches->count() - 1));
    mRemove->setEnabled(mWatches->count() > 0);
    const bool isChange = mTrigger->currentData() == INPUTS_CHANGED;
    for (QWidget* widget : {static_cast<QWidget*>(mWatches), static_cast<QWidget*>(mRemove)})
    {
        mForm->setRowVisible(widget, isChange);
    }
    for (QWidget* widget :
         {static_cast<QWidget*>(mWatched), static_cast<QWidget*>(mDetail), static_cast<QWidget*>(mAdd)})
    {
        widget->setEnabled(isChange == true && (widget != mDetail || mDetail->count() > 0));
    }
    const QString source = mWatched->currentData().toString();
    mSummary->setText(
        isChange == false ? QStringLiteral("The event runs then, whether or not its inputs changed.")
        : source.startsWith(COLLECTION) == true
            ? QStringLiteral("It runs when a variable it reads changes. %1 covers every such object in the World, so "
                             "it runs more often than one object would.")
                  .arg(mWatched->currentText())
        : mDetail->currentData() == QStringLiteral("Placement")
            ? QStringLiteral("It runs when a variable it reads changes. Placement covers position, rotation, scale "
                             "and every parent that moves the object.")
            : QStringLiteral("It runs when a variable it reads changes, and for the sources listed here."));
}

void RenderTriggerDialog::accept()
{
    RenderEvent event = mEvent;
    event.Attachment.Cadence = mTrigger->currentData().toString();
    event.Attachment.IsDevelopment = mDevelopment->isChecked();
    if (event.Attachment.Cadence != INPUTS_CHANGED)
    {
        event.Watch = {};
    }
    ReadTargets(*mTargets, mActions.GetController().GetContext(), event.Attachment);
    RenderGraphSnapshot candidate =
        mActions.GetScripts().GetDocument().CaptureRecoverySnapshot(RenderGraphSource::Draft);
    QString error;
    if (ReplaceRenderEvent(candidate.Scripts, event, error) == true &&
        mActions.Commit(candidate, "Edit Event", event.Attachment.Id, error) == true)
    {
        QDialog::accept();
        return;
    }
    ShowText(*mError, error);
}
} // namespace ludus::editor
