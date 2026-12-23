#include "internal/render_callback_dialogs.h"
#include "design_tokens.h"
#include "internal/panel_layout.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QStringView>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr int DIALOG_WIDTH = 560;
constexpr int TABLE_HEIGHT = 150;
constexpr int NAME_COLUMN = 0;
constexpr int TYPE_COLUMN = 1;
constexpr int ACCESS_COLUMN = 2;
/// Characters that keep a choice readable without widening the dialog.
constexpr int CHOICE_CHARACTERS = 18;
/// Shown for a type without a short form.
constexpr const char* RECORD_TEXT = "Record";

[[nodiscard]] QLineEdit*
MakeField(const QString& name, const QString& text, const QString& placeholder, QWidget* parent)
{
    QLineEdit* field = new QLineEdit(text, parent);
    field->setObjectName(name);
    field->setPlaceholderText(placeholder);
    return field;
}

[[nodiscard]] QTableWidget* MakeTable(const QString& name, const QStringList& headers, QWidget* parent)
{
    QTableWidget* table = new QTableWidget(0, static_cast<int>(headers.size()), parent);
    table->setObjectName(name);
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setSectionResizeMode(NAME_COLUMN, QHeaderView::Stretch);
    table->verticalHeader()->hide();
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setMinimumHeight(TABLE_HEIGHT);
    return table;
}

/// JSON text of one value, such as 1.5 or [0, 1]. Empty for null.
[[nodiscard]] QString MakeJsonText(const QJsonValue& value)
{
    if (value.isNull() == true || value.isUndefined() == true)
    {
        return {};
    }
    const QByteArray array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

/// Read JSON text. False for malformed text. Empty text gives null.
[[nodiscard]] bool ReadJsonText(const QString& text, QJsonValue& outValue)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() == true)
    {
        outValue = QJsonValue(QJsonValue::Null);
        return true;
    }
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray("[") + trimmed.toUtf8() + QByteArray("]"));
    if (document.isArray() == false || document.array().size() != 1)
    {
        return false;
    }
    outValue = document.array().at(0);
    return true;
}
} // namespace

QString DescribeRenderCallbackCadence(const QString& cadence)
{
    struct Name final
    {
        QStringView Cadence;
        const char* Text;
    };
    static constexpr Name NAMES[] = {
        {u"InputsChanged", "When an input changes"},
        {u"RunOnce", "When you run it"},
        {u"Activated", "When the target opens"},
        {u"HostFrame", "Every presented frame"},
        {u"BeforeRender", "Before every render"},
        {u"OnDemand", "After a render, on request"},
        {u"AfterAccumulation", "After accumulation finishes"},
        {u"EveryRender", "After every render"},
    };
    for (const Name& name : NAMES)
    {
        if (name.Cadence == cadence)
        {
            return QString::fromLatin1(name.Text);
        }
    }
    return cadence;
}

RenderCallbackEditDialog::RenderCallbackEditDialog(const QString& acceptText, QWidget* parentOrNull)
    : QDialog(parentOrNull), mLayout(new QVBoxLayout(this)), mForm(new QFormLayout),
      mError(new WrappingLabel(QString(), this)), mAccept(nullptr)
{
    resize(DIALOG_WIDTH, sizeHint().height());
    mLayout->setSpacing(design::SPACING_SMALL);
    ConfigureForm(*mForm);
    mLayout->addLayout(mForm);
    mError->setObjectName(QStringLiteral("renderCallbackDialogError"));
    mError->setProperty("visualRole", QStringLiteral("error"));
    mError->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mError->hide();
    mLayout->addWidget(mError);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    mAccept = buttons->addButton(acceptText, QDialogButtonBox::AcceptRole);
    mAccept->setObjectName(QStringLiteral("renderCallbackDialogAccept"));
    mAccept->setDefault(true);
    mLayout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &RenderCallbackEditDialog::Submit);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void RenderCallbackEditDialog::addWide(QWidget* widget)
{
    mLayout->insertWidget(mLayout->indexOf(mError), widget);
}

void RenderCallbackEditDialog::ShowError(const QString& message)
{
    mError->setText(message);
    mError->setVisible(message.isEmpty() == false);
    mAccept->setEnabled(true);
}

QString RenderCallbackEditDialog::GetError() const
{
    return mError->text();
}

void RenderCallbackEditDialog::Submit()
{
    ShowError({});
    QJsonObject edit;
    if (makeEdit(edit) == true)
    {
        mAccept->setEnabled(false);
        Q_EMIT Submitted(edit);
    }
}

// The project's declarations, then the selected target.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderCallbackDialog::RenderCallbackDialog(const QJsonObject& description,
                                           const QJsonObject& target,
                                           const QString& callback,
                                           QWidget* parentOrNull)
    // NOLINTEND(bugprone-easily-swappable-parameters)
    : RenderCallbackEditDialog(callback.isEmpty() == true ? QStringLiteral("Create") : QStringLiteral("Apply"),
                               parentOrNull),
      mTarget(target), mCallback(callback),
      mId(MakeField(QStringLiteral("renderCallbackId"), callback, QStringLiteral("exposure_meter"), this)),
      mSource(
          MakeField(QStringLiteral("renderCallbackSource"), {}, QStringLiteral("render/callbacks/<name>.cpp"), this)),
      mCadence(new QComboBox(this)), mBuilds(new QComboBox(this)),
      mAccess(MakeTable(QStringLiteral("renderCallbackAccess"),
                        {QStringLiteral("Variable"), QStringLiteral("Type"), QStringLiteral("Access")},
                        this)),
      mOutputs(MakeTable(QStringLiteral("renderCallbackOutputs"),
                         {QStringLiteral("New output"), QStringLiteral("Type")},
                         this))
{
    const bool isNew = callback.isEmpty();
    setObjectName(QStringLiteral("renderCallbackDialog"));
    setWindowTitle(isNew == true ? QStringLiteral("New C++ Callback")
                                 : QStringLiteral("Inputs and Outputs of %1").arg(callback));
    QJsonObject current;
    for (const QJsonValue& value : description.value(QStringLiteral("callbacks")).toArray())
    {
        if (isNew == false && value.toObject().value(QStringLiteral("id")).toString() == callback)
        {
            current = value.toObject();
        }
    }
    mId->setReadOnly(isNew == false);
    getForm().addRow(QStringLiteral("&Name"), mId);
    if (isNew == true)
    {
        mSource->setToolTip(QStringLiteral("Project-relative .cpp file. An existing file is attached unchanged. Leave "
                                           "empty for the default folder."));
        getForm().addRow(QStringLiteral("&Source file"), mSource);
    }
    else
    {
        mSource->hide();
    }
    mCadence->setObjectName(QStringLiteral("renderCallbackCadence"));
    ConfigureChoice(*mCadence, CHOICE_CHARACTERS);
    for (const QJsonValue& value : description.value(QStringLiteral("cadences")).toArray())
    {
        mCadence->addItem(DescribeRenderCallbackCadence(value.toString()), value.toString());
    }
    const int cadence = mCadence->findData(current.value(QStringLiteral("cadence")).toString());
    mCadence->setCurrentIndex(cadence < 0 ? 0 : cadence);
    getForm().addRow(QStringLiteral("&Runs"), mCadence);
    mBuilds->setObjectName(QStringLiteral("renderCallbackBuilds"));
    ConfigureChoice(*mBuilds, CHOICE_CHARACTERS);
    mBuilds->addItem(QStringLiteral("Every build"), QStringLiteral("Required"));
    mBuilds->addItem(QStringLiteral("Development builds only"), QStringLiteral("Development"));
    mBuilds->setCurrentIndex(
        mBuilds->findData(current.value(QStringLiteral("purpose")).toString(QStringLiteral("Required"))));
    mBuilds->setToolTip(QStringLiteral("A shipping player leaves a development callback out."));
    getForm().addRow(QStringLiteral("&Included in"), mBuilds);
    if (isNew == true)
    {
        mExampleOrNull = new QCheckBox(QStringLiteral("Add a &worked example"), this);
        mExampleOrNull->setObjectName(QStringLiteral("renderCallbackExample"));
        mExampleOrNull->setToolTip(QStringLiteral("Adds an input value, a second callback that fills a list of 8 "
                                                  "samples from it, and their average as this callback's output."));
        mExampleOrNull->setChecked(description.value(QStringLiteral("callbacks")).toArray().isEmpty());
        getForm().addRow(QString(), mExampleOrNull);
    }
    const QJsonArray bindings = current.value(QStringLiteral("bindings")).toArray();
    for (const QJsonValue& value : description.value(QStringLiteral("variables")).toArray())
    {
        const QJsonObject row = value.toObject();
        const QString id = row.value(QStringLiteral("id")).toString();
        QString access;
        for (const QJsonValue& binding : bindings)
        {
            if (binding.toObject().value(QStringLiteral("id")).toString() == id)
            {
                access = binding.toObject().value(QStringLiteral("access")).toString();
            }
        }
        const QString type = row.value(QStringLiteral("short_type")).toString(QString::fromLatin1(RECORD_TEXT));
        addVariable(id, type, access);
    }
    mAccess->setAccessibleName(QStringLiteral("Access to existing variables"));
    mAccess->setVisible(mAccess->rowCount() != 0);
    addWide(mAccess);
    mOutputs->setAccessibleName(QStringLiteral("New output variables"));
    mOutputs->setToolTip(QStringLiteral("Types: Float32, Float32x3 for a vector, Float32[8] for a list of up to 8 "
                                        "values, Float32x3[8] for a list of vectors."));
    addWide(mOutputs);
    QPushButton* add = new QPushButton(QStringLiteral("Add &Output"), this);
    add->setObjectName(QStringLiteral("renderCallbackAddOutput"));
    add->setAutoDefault(false);
    connect(add, &QPushButton::clicked, this, &RenderCallbackDialog::addOutput);
    addWide(add);
}

void RenderCallbackDialog::addVariable(const QString& id, const QString& type, const QString& access)
{
    const int row = mAccess->rowCount();
    mAccess->insertRow(row);
    for (const int column : {NAME_COLUMN, TYPE_COLUMN})
    {
        QTableWidgetItem* item = new QTableWidgetItem(column == NAME_COLUMN ? id : type);
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        mAccess->setItem(row, column, item);
    }
    QComboBox* choice = new QComboBox(mAccess);
    choice->setAccessibleName(QStringLiteral("Access to %1").arg(id));
    choice->addItem(QStringLiteral("None"), QString());
    choice->addItem(QStringLiteral("Read"), QStringLiteral("Read"));
    choice->addItem(QStringLiteral("Read previous value"), QStringLiteral("Previous"));
    choice->addItem(QStringLiteral("Write"), QStringLiteral("Write"));
    choice->setCurrentIndex(choice->findData(access));
    if (choice->currentIndex() < 0)
    {
        choice->setCurrentIndex(0);
    }
    mAccess->setCellWidget(row, ACCESS_COLUMN, choice);
}

void RenderCallbackDialog::addOutput()
{
    const int row = mOutputs->rowCount();
    mOutputs->insertRow(row);
    mOutputs->setItem(row, NAME_COLUMN, new QTableWidgetItem());
    mOutputs->setItem(row, TYPE_COLUMN, new QTableWidgetItem(QStringLiteral("Float32")));
    mOutputs->setCurrentCell(row, NAME_COLUMN);
    mOutputs->editItem(mOutputs->item(row, NAME_COLUMN));
}

bool RenderCallbackDialog::makeEdit(QJsonObject& outEdit)
{
    const QString id = mId->text().trimmed();
    if (id.isEmpty() == true)
    {
        ShowError(QStringLiteral("Enter a name, such as exposure_meter."));
        mId->setFocus();
        return false;
    }
    QJsonArray reads;
    QJsonArray previous;
    QJsonArray writes;
    for (int row = 0; row < mAccess->rowCount(); ++row)
    {
        const QString access =
            qobject_cast<QComboBox*>(mAccess->cellWidget(row, ACCESS_COLUMN))->currentData().toString();
        const QString variable = mAccess->item(row, NAME_COLUMN)->text();
        if (access == QStringLiteral("Read"))
        {
            reads.append(variable);
        }
        else if (access == QStringLiteral("Previous"))
        {
            previous.append(variable);
        }
        else if (access == QStringLiteral("Write"))
        {
            writes.append(variable);
        }
    }
    QJsonArray declared;
    for (int row = 0; row < mOutputs->rowCount(); ++row)
    {
        const QString name = mOutputs->item(row, NAME_COLUMN)->text().trimmed();
        if (name.isEmpty() == false)
        {
            declared.append(QJsonObject{{QStringLiteral("id"), name},
                                        {QStringLiteral("type"), mOutputs->item(row, TYPE_COLUMN)->text().trimmed()}});
        }
    }
    const bool isNew = mCallback.isEmpty();
    outEdit = isNew == true ? mTarget : QJsonObject();
    outEdit.insert(QStringLiteral("action"),
                   isNew == true ? QStringLiteral("create-callback") : QStringLiteral("set-callback"));
    outEdit.insert(QStringLiteral("id"), id);
    outEdit.insert(QStringLiteral("cadence"), mCadence->currentData().toString());
    outEdit.insert(QStringLiteral("purpose"), mBuilds->currentData().toString());
    outEdit.insert(QStringLiteral("reads"), reads);
    outEdit.insert(QStringLiteral("previous"), previous);
    outEdit.insert(QStringLiteral("writes"), writes);
    outEdit.insert(QStringLiteral("declare"), declared);
    if (isNew == true)
    {
        outEdit.insert(QStringLiteral("example"), mExampleOrNull->isChecked());
        if (mSource->text().trimmed().isEmpty() == false)
        {
            outEdit.insert(QStringLiteral("source"), mSource->text().trimmed());
        }
    }
    return true;
}

// The project's declarations, then the one to change.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderVariableDialog::RenderVariableDialog(const QJsonObject& description,
                                           const QJsonObject& variable,
                                           QWidget* parentOrNull)
    // NOLINTEND(bugprone-easily-swappable-parameters)
    : RenderCallbackEditDialog(variable.isEmpty() == true ? QStringLiteral("Create") : QStringLiteral("Apply"),
                               parentOrNull),
      mVariable(variable), mId(MakeField(QStringLiteral("renderVariableId"),
                                         variable.value(QStringLiteral("id")).toString(),
                                         QStringLiteral("exposure_bias"),
                                         this)),
      mName(MakeField(QStringLiteral("renderVariableName"),
                      variable.value(QStringLiteral("name")).toString(),
                      QStringLiteral("Exposure bias"),
                      this)),
      mNamespace(MakeField(QStringLiteral("renderVariableNamespace"),
                           variable.value(QStringLiteral("namespace")).toString(QStringLiteral("Project")),
                           {},
                           this)),
      mType(new QComboBox(this)), mScope(new QComboBox(this)),
      mUnit(MakeField(QStringLiteral("renderVariableUnit"),
                      variable.value(QStringLiteral("unit")).toString(),
                      QStringLiteral("EV, m, …"),
                      this)),
      mDefault(MakeField(QStringLiteral("renderVariableDefault"),
                         MakeJsonText(variable.value(QStringLiteral("default"))),
                         QStringLiteral("0, [0, 1, 0] or empty"),
                         this)),
      mMinimum(MakeField(QStringLiteral("renderVariableMinimum"),
                         MakeJsonText(variable.value(QStringLiteral("bounds")).toArray().at(0)),
                         {},
                         this)),
      mMaximum(MakeField(QStringLiteral("renderVariableMaximum"),
                         MakeJsonText(variable.value(QStringLiteral("bounds")).toArray().at(1)),
                         {},
                         this))
{
    setObjectName(QStringLiteral("renderVariableDialog"));
    setWindowTitle(variable.isEmpty() == true
                       ? QStringLiteral("New Variable")
                       : QStringLiteral("Edit %1").arg(variable.value(QStringLiteral("id")).toString()));
    mId->setReadOnly(variable.isEmpty() == false);
    mType->setObjectName(QStringLiteral("renderVariableType"));
    mType->setEditable(true);
    mType->setInsertPolicy(QComboBox::NoInsert);
    ConfigureChoice(*mType, CHOICE_CHARACTERS);
    for (const QJsonValue& value : description.value(QStringLiteral("types")).toArray())
    {
        mType->addItem(value.toString());
    }
    mType->setCurrentText(
        variable.value(QStringLiteral("short_type"))
            .toString(variable.isEmpty() == true ? QStringLiteral("Float32") : QString::fromLatin1(RECORD_TEXT)));
    mType->setToolTip(QStringLiteral("Add x2 to x4 for a vector and [count] for a list, such as Float32x3[8]."));
    mScope->setObjectName(QStringLiteral("renderVariableScope"));
    ConfigureChoice(*mScope, CHOICE_CHARACTERS);
    for (const QJsonValue& value : description.value(QStringLiteral("scopes")).toArray())
    {
        mScope->addItem(value.toString());
    }
    mScope->setCurrentText(variable.value(QStringLiteral("scope")).toString(QStringLiteral("Target")));
    getForm().addRow(QStringLiteral("&Name"), mId);
    getForm().addRow(QStringLiteral("&Label"), mName);
    getForm().addRow(QStringLiteral("&Group"), mNamespace);
    getForm().addRow(QStringLiteral("&Type"), mType);
    getForm().addRow(QStringLiteral("&Scope"), mScope);
    getForm().addRow(QStringLiteral("&Unit"), mUnit);
    getForm().addRow(QStringLiteral("&Default"), mDefault);
    getForm().addRow(QStringLiteral("Mi&nimum"), mMinimum);
    getForm().addRow(QStringLiteral("Ma&ximum"), mMaximum);
}

bool RenderVariableDialog::makeEdit(QJsonObject& outEdit)
{
    QJsonValue initial;
    QJsonValue minimum;
    QJsonValue maximum;
    if (ReadJsonText(mDefault->text(), initial) == false || ReadJsonText(mMinimum->text(), minimum) == false ||
        ReadJsonText(mMaximum->text(), maximum) == false)
    {
        ShowError(QStringLiteral("Write values as 1.5, true or [0, 1, 0]."));
        return false;
    }
    if (minimum.isNull() != maximum.isNull())
    {
        ShowError(QStringLiteral("Enter both a minimum and a maximum, or neither."));
        return false;
    }
    // A record has no short form, so its field keeps this text and its type stays as declared.
    const bool isRecord = mType->currentText() == QString::fromLatin1(RECORD_TEXT) &&
                          mVariable.value(QStringLiteral("type")).isObject() == true;
    QJsonObject row{
        {QStringLiteral("id"), mId->text().trimmed()},
        {QStringLiteral("name"), mName->text().trimmed()},
        {QStringLiteral("namespace"), mNamespace->text().trimmed()},
        {QStringLiteral("type"),
         isRecord == true ? mVariable.value(QStringLiteral("type")) : QJsonValue(mType->currentText().trimmed())},
        {QStringLiteral("scope"), mScope->currentText()},
        {QStringLiteral("unit"), mUnit->text().trimmed()},
        {QStringLiteral("default"), initial}};
    if (minimum.isNull() == false)
    {
        row.insert(QStringLiteral("bounds"), QJsonArray{minimum, maximum});
    }
    outEdit = {{QStringLiteral("action"), QStringLiteral("set-variable")},
               {QStringLiteral("variable"), row},
               {QStringLiteral("replace"), mVariable.isEmpty() == false}};
    return true;
}
} // namespace ludus::editor
