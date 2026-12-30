#include "internal/render_result_dialogs.h"

#include "design_tokens.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QtGlobal>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 SAVE_WIDTH = 640;
constexpr int32 COMPARE_WIDTH = 820;
constexpr int32 COMPARE_HEIGHT = 560;
constexpr int32 LIST_HEIGHT = 130;
constexpr int32 VALUE_DIGITS = 9;
constexpr int32 DIFFERENCE_DIGITS = 4;
constexpr int32 MAX_NAME_LENGTH = 80;
/// yyyy-mm-dd at the start of a saved time.
constexpr int32 ISO_DATE_LENGTH = 10;
constexpr float64 PERCENT = 100.0;
/// A one percent difference is a usual first question for a sampled integral. The author sees and edits it.
constexpr float64 DEFAULT_RELATIVE = 0.01;
constexpr int32 ID_ROLE = Qt::UserRole;
constexpr int32 SETTING_ROLE = Qt::UserRole + 1;
const QString UNKNOWN = QStringLiteral("Unknown");
const QString EXACT = QStringLiteral("Exact");
const QString ENTERED = QStringLiteral("Entered");
const QString VARIABLE = QStringLiteral("Variable");
const QString EXISTS_CODE = QStringLiteral("RenderResultExists");
const QString NAME = QStringLiteral("name");
const QString PATH = QStringLiteral("path");
const QString PROBLEM = QStringLiteral("problem");
const QString MESSAGE = QStringLiteral("message");
const QString VERDICT = QStringLiteral("verdict");
const QString UNIT = QStringLiteral("unit");
const QString FIELDS = QStringLiteral("fields");
const QString NONE = QStringLiteral("—");

enum ValueColumn : int32
{
    NameColumn,
    NowColumn,
    UncertaintyColumn,
    AllowedColumn,
    ValueColumnCount,
};
enum ReportColumn : int32
{
    ReportNameColumn,
    BaselineColumn,
    ResultColumn,
    DifferenceColumn,
    AbsoluteColumn,
    ReportAllowedColumn,
    ReportUncertaintyColumn,
    VerdictColumn,
    ReportColumnCount,
};
enum DifferenceTableColumn : int32
{
    SubjectColumn,
    BeforeColumn,
    AfterColumn,
    EffectColumn,
    DifferenceColumnCount,
};

[[nodiscard]] QLabel* MakeText(const QString& name, QWidget& inoutParent)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

void MarkProblem(QLabel& inoutLabel, bool isProblem)
{
    inoutLabel.setProperty("visualRole", isProblem == true ? QStringLiteral("error") : QString());
    inoutLabel.style()->unpolish(&inoutLabel);
    inoutLabel.style()->polish(&inoutLabel);
}

[[nodiscard]] QLineEdit* MakeEdit(const QString& name, const QString& toolTip, QWidget& inoutParent)
{
    QLineEdit* edit = new QLineEdit(&inoutParent);
    edit->setObjectName(name);
    edit->setToolTip(toolTip);
    return edit;
}

[[nodiscard]] QTreeWidget* MakeTable(const QString& name, const QStringList& columns, QWidget& inoutParent)
{
    QTreeWidget* table = new QTreeWidget(&inoutParent);
    table->setObjectName(name);
    table->setColumnCount(static_cast<int32>(columns.size()));
    table->setHeaderLabels(columns);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->header()->setStretchLastSection(true);
    return table;
}

[[nodiscard]] QString FormatNumber(const QJsonValue& value, int32 digits = VALUE_DIGITS)
{
    // Whole numbers beyond the exact range of a double arrive as text.
    return value.isString() == true ? value.toString()
           : value.isBool() == true ? (value.toBool() == true ? QStringLiteral("true") : QStringLiteral("false"))
           : value.isNull() == true ? NONE
                                    : QString::number(value.toDouble(), 'g', digits);
}

/// A rejected comparison reads as "Not comparable", in the headline and in every value.
[[nodiscard]] QString GetVerdictText(const QString& verdict)
{
    return verdict == QStringLiteral("Rejected") ? QStringLiteral("Not comparable") : verdict;
}

[[nodiscard]] bool HasOnlyNumbers(const QJsonValue& type)
{
    if (type.isString() == true)
    {
        return type.toString() != QStringLiteral("Boolean");
    }
    const QJsonObject shape = type.toObject();
    for (const QJsonValueConstRef member : shape.value(QStringLiteral("record")).toArray())
    {
        if (HasOnlyNumbers(member.toObject().value(QStringLiteral("type"))) == false)
        {
            return false;
        }
    }
    return shape.contains(QStringLiteral("record")) == true ||
           HasOnlyNumbers(shape.value(shape.contains(QStringLiteral("vector")) == true ? QStringLiteral("vector")
                                                                                       : QStringLiteral("array"))) ==
               true;
}

[[nodiscard]] bool IsFraction(const QJsonValue& type)
{
    return type.toString().startsWith(QStringLiteral("Int")) == false &&
           type.toString().startsWith(QStringLiteral("UInt")) == false;
}

/// Read a finite number of at least zero; an empty text is zero.
[[nodiscard]] bool ReadPositive(const QString& text, float64& outValue)
{
    if (text.trimmed().isEmpty() == true)
    {
        outValue = 0;
        return true;
    }
    bool isNumber = false;
    const float64 value = text.trimmed().toDouble(&isNumber);
    if (isNumber == false || qIsFinite(value) == false || value < 0)
    {
        return false;
    }
    outValue = value;
    return true;
}

[[nodiscard]] QString DescribeFields(const QJsonObject& baseline)
{
    QStringList names;
    for (const QJsonValueConstRef field : baseline.value(FIELDS).toArray())
    {
        names.append(field.toObject().value(NAME).toString());
    }
    return names.join(QStringLiteral(", "));
}
} // namespace

RenderResultSaveDialog::RenderResultSaveDialog(const ToolingPaths& tooling,
                                               const QSharedPointer<RenderResultCapture>& capture,
                                               const RenderResultOffer& offer,
                                               QWidget* parentOrNull)
    : QDialog(parentOrNull), mTool(tooling), mCapture(capture), mOffer(offer),
      mName(MakeEdit(QStringLiteral("renderBaselineName"),
                     QStringLiteral("Names the file in render-baselines. Saving never replaces another one unasked."),
                     *this)),
      mValues(MakeTable(QStringLiteral("renderBaselineValues"),
                        {QStringLiteral("Value"),
                         QStringLiteral("Now"),
                         QStringLiteral("Uncertainty"),
                         QStringLiteral("Allowed difference")},
                        *this)),
      mUncertainty(new QComboBox(this)),
      mEntered(MakeEdit(QStringLiteral("renderBaselineEntered"),
                        QStringLiteral("One standard deviation, in the value's unit."),
                        *this)),
      mAbsolute(MakeEdit(QStringLiteral("renderBaselineAbsolute"),
                         QStringLiteral("In the value's unit. Required when the baseline is zero or near zero."),
                         *this)),
      mRelative(MakeEdit(QStringLiteral("renderBaselineRelative"),
                         QStringLiteral("Percent of the baseline. The larger of the two limits applies."),
                         *this)),
      mInputs(new QListWidget(this)),
      mView(new QCheckBox(QStringLiteral("Depends on the camera and viewport size"), this)),
      mComparison(MakeEdit(QStringLiteral("renderBaselineCapture"),
                           QStringLiteral("Optional comparison.json of a render capture in this project. Its contents "
                                          "are checked when you compare."),
                           *this)),
      mSummary(MakeText(QStringLiteral("renderBaselineSummary"), *this)),
      mError(MakeText(QStringLiteral("renderBaselineError"), *this)), mAccept(nullptr)
{
    setObjectName(QStringLiteral("renderBaselineSave"));
    setWindowTitle(QStringLiteral("Save as Baseline"));
    resize(SAVE_WIDTH, sizeHint().height());
    mName->setMaxLength(MAX_NAME_LENGTH);
    mValues->setRootIsDecorated(false);
    mValues->setAccessibleName(QStringLiteral("Values"));
    mValues->setMinimumHeight(LIST_HEIGHT);
    mUncertainty->setObjectName(QStringLiteral("renderBaselineUncertainty"));
    mUncertainty->setToolTip(
        QStringLiteral("How far the value may be from the truth. A comparison needs it to decide."));
    mInputs->setObjectName(QStringLiteral("renderBaselineInputs"));
    mInputs->setAccessibleName(QStringLiteral("Must stay the same"));
    mInputs->setMaximumHeight(LIST_HEIGHT);
    mInputs->setToolTip(
        QStringLiteral("Tick what defines the physical problem, such as a wavelength or a receiver "
                       "width. Leave sampling choices clear: a comparison lists them and asks before it "
                       "accepts another method. The World must always stay the same."));
    mView->setObjectName(QStringLiteral("renderBaselineView"));
    mView->setChecked(true);
    mView->setToolTip(
        QStringLiteral("Clear it when no saved value uses the camera, such as the power through a slit."));
    mError->setProperty("visualRole", QStringLiteral("error"));
    mError->hide();

    for (const RenderVariable& variable : mOffer.Variables)
    {
        Row row;
        row.Field.Id = variable.Id;
        row.IsNumber = HasOnlyNumbers(variable.Type);
        row.Field.Uncertainty.Kind = mOffer.Sampled.contains(variable.Id) == true ? UNKNOWN : EXACT;
        row.Field.Relative = row.IsNumber == true && IsFraction(variable.Type) == true ? DEFAULT_RELATIVE : 0;
        mRows.append(row);
        QTreeWidgetItem* item = new QTreeWidgetItem(mValues, {variable.GetTitle()});
        item->setData(NameColumn, ID_ROLE, variable.Id);
        item->setCheckState(NameColumn, variable.Id == mOffer.Selected ? Qt::Checked : Qt::Unchecked);
        const QString text = mOffer.Texts.value(mOffer.Variables.indexOf(variable));
        item->setText(NowColumn,
                      text + (variable.Unit.isEmpty() == true ? QString() : QLatin1Char(' ') + variable.Unit));
        if (variable.Id == mOffer.Selected)
        {
            mValues->setCurrentItem(item);
        }
    }
    if (mValues->currentItem() == nullptr && mValues->topLevelItemCount() != 0)
    {
        mValues->setCurrentItem(mValues->topLevelItem(0));
    }
    for (const RenderResultInput& input : mOffer.Inputs)
    {
        QListWidgetItem* item = new QListWidgetItem(input.Label, mInputs);
        item->setData(ID_ROLE, input.Id);
        item->setData(SETTING_ROLE, input.IsSetting);
        // A typed input variable usually is a physical quantity; a Graph setting usually is a sampling choice.
        item->setCheckState(input.IsSetting == true ? Qt::Unchecked : Qt::Checked);
    }

    QPushButton* browse = new QPushButton(QStringLiteral("Choose..."), this);
    browse->setObjectName(QStringLiteral("renderBaselineChooseCapture"));
    QHBoxLayout* comparison = new QHBoxLayout;
    comparison->addWidget(mComparison, 1);
    comparison->addWidget(browse);
    QFormLayout* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->addRow(QStringLiteral("Name"), mName);
    form->addRow(QStringLiteral("Values"), mValues);
    form->addRow(QStringLiteral("Uncertainty"), mUncertainty);
    form->addRow(QStringLiteral("Standard deviation"), mEntered);
    form->addRow(QStringLiteral("Allowed difference"), mAbsolute);
    form->addRow(QStringLiteral("Allowed percent"), mRelative);
    form->addRow(QStringLiteral("Must stay the same"), mInputs);
    form->addRow(QString(), mView);
    form->addRow(QStringLiteral("Capture record"), comparison);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    mAccept = buttons->addButton(QStringLiteral("Save"), QDialogButtonBox::AcceptRole);
    mAccept->setObjectName(QStringLiteral("renderBaselineAccept"));
    mAccept->setDefault(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(mSummary);
    layout->addWidget(mError);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &RenderResultSaveDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(browse, &QPushButton::clicked, this, &RenderResultSaveDialog::chooseCapture);
    connect(mName, &QLineEdit::textEdited, this, [this]() { mIsNameEdited = true; });
    connect(mValues, &QTreeWidget::currentItemChanged, this, &RenderResultSaveDialog::showRow);
    connect(mValues, &QTreeWidget::itemChanged, this, [this]() {
        if (mIsShowing == false)
        {
            refreshSummary();
        }
    });
    connect(mUncertainty, &QComboBox::activated, this, [this]() {
        readRow();
        showRow();
    });
    for (QLineEdit* edit : {mEntered, mAbsolute, mRelative})
    {
        connect(edit, &QLineEdit::textEdited, this, &RenderResultSaveDialog::readRow);
    }
    connect(&mTool, &RenderResultTool::Finished, this, &RenderResultSaveDialog::acceptTool);
    refreshRows();
    showRow();
    refreshSummary();
    mName->setFocus();
    setBusy(true);
    mTool.List(mCapture->ProjectRoot);
}

void RenderResultSaveDialog::fillUncertainty(qsizetype row)
{
    const RenderVariable& variable = mOffer.Variables.at(row);
    const RenderResultUncertainty& chosen = mRows.at(row).Field.Uncertainty;
    mUncertainty->clear();
    mUncertainty->addItem(QStringLiteral("None: the value has no noise"), EXACT);
    if (mRows.at(row).IsNumber == true)
    {
        mUncertainty->addItem(QStringLiteral("Unknown"), UNKNOWN);
        mUncertainty->addItem(QStringLiteral("Enter a standard deviation"), ENTERED);
        for (const RenderVariable& source : mOffer.Variables)
        {
            const bool isScalar = source.Type == QStringLiteral("Float32") || source.Type == QStringLiteral("Float64");
            if (source.Id != variable.Id && source.Unit == variable.Unit &&
                (isScalar == true || (source.Type == variable.Type && HasOnlyNumbers(source.Type) == true)))
            {
                mUncertainty->addItem(QStringLiteral("Standard deviation in %1").arg(source.GetTitle()),
                                      VARIABLE + QLatin1Char(':') + source.Id);
            }
        }
    }
    const QString key = chosen.Kind == VARIABLE ? VARIABLE + QLatin1Char(':') + chosen.Variable : chosen.Kind;
    mUncertainty->setCurrentIndex(qMax(0, mUncertainty->findData(key)));
}

void RenderResultSaveDialog::showRow()
{
    const qsizetype row = mValues->indexOfTopLevelItem(mValues->currentItem());
    const bool hasRow = row >= 0;
    const bool isNumber = hasRow == true && mRows.at(row).IsNumber == true;
    mUncertainty->setEnabled(isNumber);
    mAbsolute->setEnabled(isNumber);
    mRelative->setEnabled(isNumber);
    if (hasRow == false)
    {
        mEntered->setEnabled(false);
        return;
    }
    mIsShowing = true;
    fillUncertainty(row);
    const RenderResultField& field = mRows.at(row).Field;
    mEntered->setEnabled(field.Uncertainty.Kind == ENTERED);
    if (mEntered->hasFocus() == false)
    {
        mEntered->setText(field.Uncertainty.Kind == ENTERED
                              ? QString::number(field.Uncertainty.Value, 'g', VALUE_DIGITS)
                              : QString());
    }
    mAbsolute->setText(QString::number(field.Absolute, 'g', VALUE_DIGITS));
    mRelative->setText(QString::number(field.Relative * PERCENT, 'g', VALUE_DIGITS));
    mAbsolute->setPlaceholderText(mOffer.Variables.at(row).Unit);
    mIsShowing = false;
}

void RenderResultSaveDialog::readRow()
{
    const qsizetype row = mValues->indexOfTopLevelItem(mValues->currentItem());
    if (row < 0 || mIsShowing == true)
    {
        return;
    }
    RenderResultField& field = mRows[row].Field;
    const QString key = mUncertainty->currentData().toString();
    field.Uncertainty.Kind = key.section(QLatin1Char(':'), 0, 0);
    field.Uncertainty.Variable = key.section(QLatin1Char(':'), 1);
    float64 relative = 0;
    // An unfinished number stays NaN, so Save names it instead of using the last complete one.
    if (ReadPositive(mEntered->text(), field.Uncertainty.Value) == false)
    {
        field.Uncertainty.Value = qQNaN();
    }
    if (ReadPositive(mAbsolute->text(), field.Absolute) == false)
    {
        field.Absolute = qQNaN();
    }
    field.Relative = ReadPositive(mRelative->text(), relative) == true ? relative / PERCENT : qQNaN();
    refreshRows();
    refreshSummary();
}

void RenderResultSaveDialog::refreshRows()
{
    const QSignalBlocker blocker(mValues);
    for (qsizetype index = 0; index < mRows.size(); ++index)
    {
        const RenderResultField& field = mRows.at(index).Field;
        const QString& unit = mOffer.Variables.at(index).Unit;
        QTreeWidgetItem& item = *mValues->topLevelItem(static_cast<int32>(index));
        QString uncertainty = field.Uncertainty.Kind == EXACT ? QStringLiteral("None") : QStringLiteral("Unknown");
        if (field.Uncertainty.Kind == ENTERED)
        {
            uncertainty = QStringLiteral("%1 %2").arg(field.Uncertainty.Value).arg(unit).trimmed();
        }
        for (const RenderVariable& variable : mOffer.Variables)
        {
            uncertainty = field.Uncertainty.Kind == VARIABLE && variable.Id == field.Uncertainty.Variable
                              ? variable.GetTitle()
                              : uncertainty;
        }
        QStringList allowed;
        if (field.Relative != 0)
        {
            allowed.append(QStringLiteral("%1 %").arg(field.Relative * PERCENT));
        }
        if (field.Absolute != 0)
        {
            allowed.append(QStringLiteral("%1 %2").arg(field.Absolute).arg(unit).trimmed());
        }
        item.setText(UncertaintyColumn, uncertainty);
        item.setText(AllowedColumn,
                     allowed.isEmpty() == true ? QStringLiteral("None") : allowed.join(QStringLiteral(" or ")));
    }
}

void RenderResultSaveDialog::refreshSummary()
{
    QStringList undecided;
    int32 count = 0;
    for (qsizetype index = 0; index < mRows.size(); ++index)
    {
        if (mValues->topLevelItem(static_cast<int32>(index))->checkState(NameColumn) != Qt::Checked)
        {
            continue;
        }
        ++count;
        if (mRows.at(index).Field.Uncertainty.Kind == UNKNOWN)
        {
            undecided.append(mOffer.Variables.at(index).Name);
        }
    }
    mSummary->setText(
        count == 0 ? QStringLiteral("Tick at least one value to save.")
        : undecided.isEmpty() == true
            ? QStringLiteral("The project keeps these values with their units, inputs, method and samples.")
            : QStringLiteral("The uncertainty of %1 is unknown, so a comparison can show its difference but not accept "
                             "it. Choose a variable that estimates it, enter one, or choose None if it has no noise.")
                  .arg(undecided.join(QStringLiteral(", "))));
}

void RenderResultSaveDialog::chooseCapture()
{
    const QString file = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Choose a Capture Record"),
                                                      mCapture->ProjectRoot,
                                                      QStringLiteral("Capture record (comparison.json)"));
    if (file.isEmpty() == true)
    {
        return;
    }
    const QString relative = QDir(QFileInfo(mCapture->ProjectRoot).canonicalFilePath())
                                 .relativeFilePath(QFileInfo(file).canonicalFilePath());
    if (relative.startsWith(QStringLiteral("..")) == true || QDir::isAbsolutePath(relative) == true)
    {
        showError(QStringLiteral("That capture is outside the project, so the baseline could not find it after a move. "
                                 "Save the capture inside the project first."));
        return;
    }
    mComparison->setText(relative);
    showError({});
}

void RenderResultSaveDialog::showError(const QString& message)
{
    mError->setText(message);
    mError->setVisible(message.isEmpty() == false);
}

void RenderResultSaveDialog::setBusy(bool isBusy)
{
    mAccept->setEnabled(isBusy == false);
}

bool RenderResultSaveDialog::readChoice(RenderResultChoice& outChoice, QString& outError) const
{
    outChoice.Name = mName->text().trimmed();
    outChoice.IsViewFixed = mView->isChecked();
    outChoice.Comparison = mComparison->text().trimmed();
    if (outChoice.Name.isEmpty() == true)
    {
        outError = QStringLiteral("Name the baseline.");
        return false;
    }
    for (qsizetype index = 0; index < mRows.size(); ++index)
    {
        if (mValues->topLevelItem(static_cast<int32>(index))->checkState(NameColumn) != Qt::Checked)
        {
            continue;
        }
        const RenderResultField& field = mRows.at(index).Field;
        const bool hasEntered = field.Uncertainty.Kind != ENTERED || qIsFinite(field.Uncertainty.Value) == true;
        if (hasEntered == false || qIsFinite(field.Absolute) == false || qIsFinite(field.Relative) == false)
        {
            outError = QStringLiteral("Enter finite numbers of at least zero for %1.")
                           .arg(mOffer.Variables.at(index).GetTitle());
            return false;
        }
        outChoice.Fields.append(field);
    }
    if (outChoice.Fields.isEmpty() == true)
    {
        outError = QStringLiteral("Tick at least one value to save.");
        return false;
    }
    for (int32 index = 0; index < mInputs->count(); ++index)
    {
        const QListWidgetItem& item = *mInputs->item(index);
        if (item.checkState() == Qt::Checked)
        {
            (item.data(SETTING_ROLE).toBool() == true ? outChoice.FixedSettings : outChoice.FixedVariables)
                .append(item.data(ID_ROLE).toString());
        }
    }
    return true;
}

void RenderResultSaveDialog::accept()
{
    if (mAccept->isEnabled() == true)
    {
        save({});
    }
}

void RenderResultSaveDialog::save(const QString& replacedDigest)
{
    RenderResultChoice choice;
    QString error;
    if (readChoice(choice, error) == false)
    {
        showError(error);
        return;
    }
    showError({});
    setBusy(true);
    mTool.Save(*mCapture, choice, replacedDigest);
}

bool RenderResultSaveDialog::confirmReplacement(const QString& path)
{
    QString text = QStringLiteral("%1 already exists, but it cannot be read.").arg(path);
    for (const QJsonValueConstRef value : mBaselines)
    {
        const QJsonObject baseline = value.toObject();
        if (baseline.value(PATH).toString() == path && baseline.value(PROBLEM).toString().isEmpty() == true)
        {
            text = QStringLiteral("“%1” was saved on %2 and holds %3.")
                       .arg(baseline.value(NAME).toString(),
                            baseline.value(QStringLiteral("saved")).toString().left(ISO_DATE_LENGTH),
                            DescribeFields(baseline));
        }
    }
    QMessageBox box(QMessageBox::Question,
                    QStringLiteral("Replace Baseline"),
                    text + QStringLiteral("\n\nReplacing overwrites its values, tolerances and recorded inputs in %1. "
                                          "Undo does not bring them back.")
                               .arg(path),
                    {},
                    this);
    box.setObjectName(QStringLiteral("renderBaselineReplace"));
    QPushButton* replace = box.addButton(QStringLiteral("Replace Baseline"), QMessageBox::DestructiveRole);
    replace->setObjectName(QStringLiteral("renderBaselineReplaceAccept"));
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    static_cast<void>(box.exec());
    return box.clickedButton() == replace;
}

void RenderResultSaveDialog::acceptTool(const RenderGraphJobResult& result)
{
    setBusy(false);
    if (result.Request.Action == QStringLiteral("list-results"))
    {
        if (result.IsSuccessful == false)
        {
            showError(result.Message);
        }
        mBaselines =
            result.Payload.value(QStringLiteral("results")).toObject().value(QStringLiteral("baselines")).toArray();
        if (mIsNameEdited == true || mName->text().isEmpty() == false)
        {
            return;
        }
        QStringList taken;
        for (const QJsonValueConstRef baseline : mBaselines)
        {
            taken.append(baseline.toObject().value(NAME).toString().toCaseFolded());
        }
        const QJsonObject target = mCapture->Request.value(QStringLiteral("target")).toObject();
        const QString scene = target.isEmpty() == true ? QStringLiteral("Render")
                                                       : QFileInfo(target.begin().value().toString()).baseName();
        QString title = QStringLiteral("result");
        for (const RenderVariable& variable : mOffer.Variables)
        {
            title = variable.Id == mOffer.Selected ? variable.Name : title;
        }
        const QString base = QStringLiteral("%1 %2").arg(scene, title).left(MAX_NAME_LENGTH - VALUE_DIGITS);
        QString name = base;
        for (int32 number = 2; taken.contains(name.toCaseFolded()) == true; ++number)
        {
            name = QStringLiteral("%1 %2").arg(base).arg(number);
        }
        mName->setText(name);
        mName->selectAll();
        return;
    }
    if (result.IsSuccessful == true)
    {
        mPath = result.Payload.value(QStringLiteral("result")).toObject().value(PATH).toString();
        QDialog::accept();
        return;
    }
    const QString path = result.Location.value(PATH).toString();
    const QString digest = result.Location.value(QStringLiteral("sha256")).toString();
    if (result.Code == EXISTS_CODE && digest.isEmpty() == false)
    {
        if (confirmReplacement(path) == true)
        {
            save(digest);
            return;
        }
        showError(QStringLiteral("%1 keeps its contents. Choose another name to save this result.").arg(path));
        mName->setFocus();
        mName->selectAll();
        return;
    }
    showError(result.IsCancelled == true ? QString() : result.Message);
}

RenderResultCompareDialog::RenderResultCompareDialog(const ToolingPaths& tooling,
                                                     const QSharedPointer<RenderResultCapture>& capture,
                                                     const QString& selected,
                                                     QWidget* parentOrNull)
    : QDialog(parentOrNull), mTool(tooling), mCapture(capture), mSelected(selected), mBaseline(new QComboBox(this)),
      mMethod(new QCheckBox(QStringLiteral("Allow a method change"), this)),
      mVerdict(MakeText(QStringLiteral("renderBaselineVerdict"), *this)),
      mMessage(MakeText(QStringLiteral("renderBaselineMessage"), *this)),
      mValues(MakeTable(QStringLiteral("renderBaselineReport"),
                        {QStringLiteral("Value"),
                         QStringLiteral("Baseline"),
                         QStringLiteral("Now"),
                         QStringLiteral("Signed difference"),
                         QStringLiteral("Absolute"),
                         QStringLiteral("Allowed"),
                         QStringLiteral("Uncertainty"),
                         QStringLiteral("Verdict")},
                        *this)),
      mDifferences(MakeTable(
          QStringLiteral("renderBaselineDifferences"),
          {QStringLiteral("Input"), QStringLiteral("Baseline"), QStringLiteral("Now"), QStringLiteral("Effect")},
          *this)),
      mCopy(new QPushButton(QStringLiteral("Copy Report"), this))
{
    setObjectName(QStringLiteral("renderBaselineCompare"));
    setWindowTitle(QStringLiteral("Compare with Baseline"));
    resize(COMPARE_WIDTH, COMPARE_HEIGHT);
    mBaseline->setObjectName(QStringLiteral("renderBaselineChoice"));
    mMethod->setObjectName(QStringLiteral("renderBaselineMethod"));
    mMethod->setToolTip(QStringLiteral("Accept another graph, shader, event or sampling setting that computes the same "
                                       "quantity, such as an exhaustive and a sampled estimate. The World, units and "
                                       "fixed inputs must still match."));
    mCopy->setObjectName(QStringLiteral("renderBaselineCopy"));
    mValues->setAccessibleName(QStringLiteral("Values"));
    mDifferences->setAccessibleName(QStringLiteral("Changed inputs"));
    mDifferences->setRootIsDecorated(false);
    QFont bold = mVerdict->font();
    bold.setBold(true);
    mVerdict->setFont(bold);
    QFormLayout* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->addRow(QStringLiteral("Baseline"), mBaseline);
    form->addRow(QString(), mMethod);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    buttons->addButton(mCopy, QDialogButtonBox::ActionRole);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    layout->addLayout(form);
    layout->addWidget(mVerdict);
    layout->addWidget(mMessage);
    layout->addWidget(mValues, 2);
    layout->addWidget(mDifferences, 1);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mBaseline, &QComboBox::activated, this, &RenderResultCompareDialog::compare);
    connect(mMethod, &QCheckBox::clicked, this, &RenderResultCompareDialog::compare);
    connect(mCopy, &QPushButton::clicked, this, [this]() {
        QGuiApplication::clipboard()->setText(mReport.value(QStringLiteral("text")).toString());
    });
    connect(&mTool, &RenderResultTool::Finished, this, &RenderResultCompareDialog::acceptTool);
    // A comparison cancels an unfinished listing, so nothing can start one before a baseline is selected.
    mBaseline->setEnabled(false);
    mMethod->setEnabled(false);
    showMessage(QStringLiteral("Reading the baselines"), {}, false);
    mTool.List(mCapture->ProjectRoot);
}

void RenderResultCompareDialog::showMessage(const QString& verdict, const QString& message, bool isProblem)
{
    mReport = {};
    mValues->clear();
    mDifferences->clear();
    mCopy->setEnabled(false);
    mVerdict->setText(verdict);
    mMessage->setText(message);
    MarkProblem(*mMessage, isProblem);
}

void RenderResultCompareDialog::fillBaselines(const QJsonArray& baselines)
{
    mBaselines = baselines;
    int32 preferred = 0;
    bool hasPreferred = false;
    for (qsizetype index = 0; index < mBaselines.size(); ++index)
    {
        const QJsonObject baseline = mBaselines.at(index).toObject();
        const bool isDamaged = baseline.value(PROBLEM).toString().isEmpty() == false;
        mBaseline->addItem(
            isDamaged == true
                ? QStringLiteral("%1 (cannot be read)").arg(baseline.value(NAME).toString())
                : QStringLiteral("%1 · %2").arg(baseline.value(NAME).toString(), DescribeFields(baseline)),
            baseline.value(PATH));
        bool hasSelected = false;
        for (const QJsonValueConstRef field : baseline.value(FIELDS).toArray())
        {
            hasSelected = hasSelected == true || field.toObject().value(QStringLiteral("id")).toString() == mSelected;
        }
        const bool isSameTarget =
            baseline.value(QStringLiteral("selection")).toObject().value(QStringLiteral("target")) ==
            mCapture->Request.value(QStringLiteral("target"));
        if (hasPreferred == false && hasSelected == true && isSameTarget == true)
        {
            preferred = static_cast<int32>(index);
            hasPreferred = true;
        }
    }
    mBaseline->setCurrentIndex(preferred);
}

void RenderResultCompareDialog::compare()
{
    if (mBaseline->currentIndex() < 0)
    {
        return;
    }
    const QJsonObject baseline = mBaselines.at(mBaseline->currentIndex()).toObject();
    const QString problem = baseline.value(PROBLEM).toString();
    if (problem.isEmpty() == false)
    {
        showMessage(QStringLiteral("Cannot be read"), problem, true);
        return;
    }
    showMessage(QStringLiteral("Comparing"), {}, false);
    mTool.Compare(*mCapture, baseline.value(PATH).toString(), mMethod->isChecked());
}

void RenderResultCompareDialog::acceptTool(const RenderGraphJobResult& result)
{
    if (result.IsSuccessful == false)
    {
        showMessage(QStringLiteral("Not compared"), result.Message, true);
        return;
    }
    if (result.Request.Action == QStringLiteral("list-results"))
    {
        const QJsonArray baselines =
            result.Payload.value(QStringLiteral("results")).toObject().value(QStringLiteral("baselines")).toArray();
        if (baselines.isEmpty() == true)
        {
            showMessage(QStringLiteral("No baseline yet"),
                        QStringLiteral("Select a value in the Variables view and choose Save as Baseline first."),
                        false);
            return;
        }
        mBaseline->setEnabled(true);
        mMethod->setEnabled(true);
        fillBaselines(baselines);
        compare();
        return;
    }
    mReport = result.Payload.value(QStringLiteral("comparison")).toObject();
    showReport();
}

void RenderResultCompareDialog::showReport()
{
    mCopy->setEnabled(true);
    const QString verdict = mReport.value(VERDICT).toString();
    mVerdict->setText(GetVerdictText(verdict));
    QStringList lines;
    for (const QJsonValueConstRef value : mReport.value(QStringLiteral("problems")).toArray())
    {
        const QJsonObject problem = value.toObject();
        lines.append(QStringLiteral("%1 %2").arg(problem.value(MESSAGE).toString(),
                                                 problem.value(QStringLiteral("repair")).toString()));
    }
    if (lines.isEmpty() == true)
    {
        lines.append(mReport.value(QStringLiteral("summary")).toString());
    }
    for (const QJsonValueConstRef value : mReport.value(FIELDS).toArray())
    {
        const QJsonObject field = value.toObject();
        const QString unit = field.value(UNIT).toString();
        const QString title =
            field.value(NAME).toString() + (unit.isEmpty() == true ? QString() : QStringLiteral(" (%1)").arg(unit));
        const QJsonArray components = field.value(QStringLiteral("components")).toArray();
        const bool isSingle = components.size() == 1;
        QTreeWidgetItem* parent = new QTreeWidgetItem(mValues, {title});
        parent->setText(VerdictColumn, GetVerdictText(field.value(VERDICT).toString()));
        parent->setToolTip(VerdictColumn, field.value(MESSAGE).toString());
        if (field.value(MESSAGE).toString().isEmpty() == false && verdict != QStringLiteral("Rejected"))
        {
            lines.append(QStringLiteral("%1: %2 %3")
                             .arg(field.value(NAME).toString(),
                                  field.value(MESSAGE).toString(),
                                  field.value(QStringLiteral("repair")).toString()));
        }
        for (const QJsonValueConstRef component : components)
        {
            const QJsonObject row = component.toObject();
            QTreeWidgetItem* item =
                isSingle == true ? parent : new QTreeWidgetItem(parent, {row.value(PATH).toString()});
            QString difference = FormatNumber(row.value(QStringLiteral("signed")), DIFFERENCE_DIGITS);
            const QJsonValue relative = row.value(QStringLiteral("relative"));
            difference += relative.isDouble() == true
                              ? QStringLiteral(" (%1 %)").arg(relative.toDouble() * PERCENT, 0, 'g', DIFFERENCE_DIGITS)
                              : QString();
            item->setText(BaselineColumn, FormatNumber(row.value(QStringLiteral("baseline"))));
            item->setText(ResultColumn, FormatNumber(row.value(QStringLiteral("result"))));
            item->setText(DifferenceColumn, difference);
            item->setText(AbsoluteColumn, FormatNumber(row.value(QStringLiteral("absolute")), DIFFERENCE_DIGITS));
            item->setText(ReportAllowedColumn, FormatNumber(row.value(QStringLiteral("allowed")), DIFFERENCE_DIGITS));
            item->setText(ReportUncertaintyColumn,
                          FormatNumber(row.value(QStringLiteral("uncertainty")), DIFFERENCE_DIGITS));
            item->setText(VerdictColumn, GetVerdictText(row.value(VERDICT).toString()));
        }
        const int32 omitted = field.value(QStringLiteral("omitted")).toInt();
        if (omitted != 0)
        {
            static_cast<void>(
                new QTreeWidgetItem(parent,
                                    {QStringLiteral("%1 more elements with smaller differences").arg(omitted)}));
        }
        parent->setExpanded(true);
    }
    for (const QJsonValueConstRef value : mReport.value(QStringLiteral("differences")).toArray())
    {
        const QJsonObject difference = value.toObject();
        QTreeWidgetItem* item = new QTreeWidgetItem(mDifferences);
        item->setText(SubjectColumn,
                      QStringLiteral("%1 · %2").arg(difference.value(QStringLiteral("role")).toString(),
                                                    difference.value(QStringLiteral("label")).toString()));
        item->setText(BeforeColumn, difference.value(QStringLiteral("baseline")).toString());
        item->setText(AfterColumn, difference.value(QStringLiteral("result")).toString());
        item->setText(EffectColumn,
                      difference.value(QStringLiteral("is_allowed")).toBool() == true
                          ? QStringLiteral("Allowed")
                          : QStringLiteral("Prevents the comparison"));
    }
    mMessage->setText(lines.join(QLatin1Char('\n')));
    MarkProblem(*mMessage, verdict != QStringLiteral("Passed") && verdict != QStringLiteral("Unresolved"));
}
} // namespace ludus::editor
