#include "internal/graph_binding_dialog.h"
#include "design_tokens.h"
#include "internal/graph_bindings_document.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Text for one scope's change in the preview.
[[nodiscard]] QString DescribeChange(const GraphBindingChange& change, const QString& key)
{
    QStringList parts;
    if (change.WasAvailable == false && change.IsAvailable == true)
    {
        parts.append(QStringLiteral("gains %1").arg(key));
    }
    else if (change.WasAvailable == true && change.IsAvailable == false)
    {
        parts.append(QStringLiteral("loses %1").arg(key));
    }
    if (change.IsInheritedBefore == true && change.IsInheritedAfter == false)
    {
        parts.append(QStringLiteral("gets its own choices (copied from shared)"));
    }
    if (change.IsReplacementNeeded == true)
    {
        parts.append(QStringLiteral("needs a replacement starting graph"));
    }
    else if (change.DefaultBefore != change.DefaultAfter)
    {
        parts.append(QStringLiteral("starts with %1 instead of %2").arg(change.DefaultAfter, change.DefaultBefore));
    }
    if (change.IsInheritedAfter == true)
    {
        parts.append(QStringLiteral("through shared choices"));
    }
    return DescribeGraphBindingScope(change.Scope) + QStringLiteral(": ") + parts.join(QStringLiteral(", "));
}
} // namespace

// Root path, then the configuration shown on the canvas.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
GraphBindingDialog::GraphBindingDialog(GraphBindingsDocument& inoutDocument,
                                       const QString& rootPath,
                                       const QString& configuration,
                                       QWidget* parentOrNull)
    // NOLINTEND(bugprone-easily-swappable-parameters)
    : QDialog(parentOrNull), mDocument(inoutDocument), mRootPath(rootPath)
{
    setObjectName(QStringLiteral("graphBindingDialog"));
    setWindowTitle(QStringLiteral("Bind to World or Scene"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    const GraphBindings draft = mDocument.GetEditableDraft();
    const GraphBindingProject& project = mDocument.GetProject();
    mSummary = new QLabel(this);
    mSummary->setObjectName(QStringLiteral("graphBindingDialogSummary"));
    mSummary->setTextFormat(Qt::PlainText);
    mSummary->setWordWrap(true);
    mSummary->setText(
        QStringLiteral("Choose where %1 can be selected. The change joins the Project Settings draft: review it, undo "
                       "it there, and save Project Settings to write %2. Opening a graph never changes bindings.")
            .arg(rootPath, GetGraphBindingsFileName()));
    layout->addWidget(mSummary);
    QFormLayout* form = new QFormLayout;
    mKey = new QLineEdit(this);
    mKey->setObjectName(QStringLiteral("graphBindingDialogKey"));
    mKey->setText(ProposeGraphKey(draft, project, rootPath));
    mKey->setReadOnly(draft.FindKey(rootPath).isEmpty() == false);
    mKey->setToolTip(mKey->isReadOnly() == true
                         ? QStringLiteral("The project already declares this root with this key.")
                         : QStringLiteral("A stable name for this root in %1: a letter, then letters, digits, - or _.")
                               .arg(GetGraphBindingsFileName()));
    form->addRow(QStringLiteral("Graph &key"), mKey);
    layout->addLayout(form);

    QLabel* targetsLabel = new QLabel(QStringLiteral("&Targets that can select it"), this);
    layout->addWidget(targetsLabel);
    mTargets = new QListWidget(this);
    mTargets->setObjectName(QStringLiteral("graphBindingDialogTargets"));
    targetsLabel->setBuddy(mTargets);
    const QString key = GetKey();
    QVector<GraphBindingScope> scopes{GraphBindingScope{}};
    for (const GraphBindingRow& row : draft.Targets)
    {
        scopes.append(row.Target);
    }
    for (const GraphBindingScope& target : project.GetTargets())
    {
        if (draft.FindRowOrNull(target) == nullptr)
        {
            scopes.append(target);
        }
    }
    for (const GraphBindingScope& scope : scopes)
    {
        const GraphBindingChoice& choice = draft.GetEffectiveChoice(scope);
        QString text = DescribeGraphBindingScope(scope);
        if (choice.Allowed.contains(key) == true)
        {
            const bool isInherited = scope.IsShared() == false && draft.FindRowOrNull(scope) == nullptr;
            text += isInherited == true ? QStringLiteral(" — available now through shared choices")
                                        : QStringLiteral(" — available now");
            if (choice.DefaultGraph == key)
            {
                text += QStringLiteral(", starts with it");
            }
        }
        QListWidgetItem* item = new QListWidgetItem(text, mTargets);
        item->setData(Qt::UserRole, GetGraphBindingScopeKey(scope));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    layout->addWidget(mTargets);
    mExclusive = new QCheckBox(QStringLiteral("&Only selected targets"), this);
    mExclusive->setObjectName(QStringLiteral("graphBindingDialogExclusive"));
    mExclusive->setToolTip(QStringLiteral("Remove this graph from the shared choices and from every target that is "
                                          "not selected. Selected targets that inherit get their own copy first, "
                                          "so their other choices stay the same."));
    layout->addWidget(mExclusive);
    QHBoxLayout* defaultRow = new QHBoxLayout;
    mMakeDefault = new QCheckBox(QStringLiteral("&Start selected targets with this graph"), this);
    mMakeDefault->setObjectName(QStringLiteral("graphBindingDialogMakeDefault"));
    mConfiguration = new QComboBox(this);
    mConfiguration->setObjectName(QStringLiteral("graphBindingDialogConfiguration"));
    mConfiguration->setAccessibleName(QStringLiteral("Starting configuration"));
    const GraphBindingRootInfo* infoOrNull = project.FindRootByPathOrNull(rootPath);
    if (infoOrNull != nullptr)
    {
        mConfiguration->addItems(infoOrNull->Configurations);
        mConfiguration->setCurrentText(infoOrNull->Configurations.contains(configuration) == true
                                           ? configuration
                                           : infoOrNull->DefaultConfiguration);
    }
    mConfiguration->setEnabled(false);
    defaultRow->addWidget(mMakeDefault);
    defaultRow->addWidget(mConfiguration, 1);
    layout->addLayout(defaultRow);

    QLabel* previewLabel = new QLabel(QStringLiteral("&What changes"), this);
    layout->addWidget(previewLabel);
    mPreview = new QListWidget(this);
    mPreview->setObjectName(QStringLiteral("graphBindingDialogPreview"));
    previewLabel->setBuddy(mPreview);
    layout->addWidget(mPreview);
    mReplacementPanel = new QWidget(this);
    mReplacementPanel->setObjectName(QStringLiteral("graphBindingDialogReplacements"));
    mReplacements = new QFormLayout(mReplacementPanel);
    mReplacements->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mReplacementPanel);
    mError = new QLabel(this);
    mError->setObjectName(QStringLiteral("graphBindingDialogError"));
    mError->setTextFormat(Qt::PlainText);
    mError->setWordWrap(true);
    mError->setProperty("visualRole", QStringLiteral("error"));
    layout->addWidget(mError);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    mApply = buttons->addButton(QStringLiteral("&Bind"), QDialogButtonBox::AcceptRole);
    mApply->setObjectName(QStringLiteral("graphBindingDialogApply"));
    QPushButton* cancel = buttons->button(QDialogButtonBox::Cancel);
    // Applying changes authored choices of the listed targets: Cancel stays the default.
    mApply->setAutoDefault(false);
    cancel->setDefault(true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(mApply, &QPushButton::clicked, this, [this]() { static_cast<void>(Apply()); });
    connect(mTargets, &QListWidget::itemChanged, this, [this]() {
        if (mIsUpdating == false)
        {
            replan();
        }
    });
    connect(mExclusive, &QCheckBox::toggled, this, &GraphBindingDialog::replan);
    connect(mMakeDefault, &QCheckBox::toggled, this, [this](bool isChecked) {
        mConfiguration->setEnabled(isChecked);
        replan();
    });
    connect(mConfiguration, &QComboBox::currentTextChanged, this, &GraphBindingDialog::replan);
    connect(mKey, &QLineEdit::textEdited, this, &GraphBindingDialog::replan);
    connect(&mDocument, &GraphBindingsDocument::Changed, this, &GraphBindingDialog::replan);
    replan();
}

void GraphBindingDialog::SetSelected(const QVector<GraphBindingScope>& scopes)
{
    mIsUpdating = true;
    for (int row = 0; row < mTargets->count(); ++row)
    {
        QListWidgetItem* item = mTargets->item(row);
        GraphBindingScope scope;
        static_cast<void>(ParseGraphBindingScopeKey(item->data(Qt::UserRole).toString(), scope));
        item->setCheckState(scopes.contains(scope) == true ? Qt::Checked : Qt::Unchecked);
    }
    mIsUpdating = false;
    replan();
}

void GraphBindingDialog::SetExclusive(bool isExclusive)
{
    mExclusive->setChecked(isExclusive);
}

void GraphBindingDialog::SetMakeDefault(bool shouldMakeDefault, const QString& configuration)
{
    if (configuration.isEmpty() == false)
    {
        mConfiguration->setCurrentText(configuration);
    }
    mMakeDefault->setChecked(shouldMakeDefault);
}

bool GraphBindingDialog::SetReplacement(const GraphBindingScope& scope, const QString& key)
{
    const QString scopeKey = GetGraphBindingScopeKey(scope);
    QComboBox* comboOrNull =
        mReplacementPanel->findChild<QComboBox*>(QStringLiteral("graphBindingReplacement:") + scopeKey);
    if (comboOrNull == nullptr)
    {
        return false;
    }
    const int index = comboOrNull->findData(key);
    if (index < 0)
    {
        return false;
    }
    comboOrNull->setCurrentIndex(index);
    replan();
    return true;
}

QString GraphBindingDialog::GetKey() const
{
    return mKey->text().trimmed();
}

QString GraphBindingDialog::GetError() const
{
    return mError->text();
}

GraphBindingRequest GraphBindingDialog::makeRequest() const
{
    GraphBindingRequest request;
    request.Key = GetKey();
    request.RootPath = mRootPath;
    for (int row = 0; row < mTargets->count(); ++row)
    {
        const QListWidgetItem* item = mTargets->item(row);
        GraphBindingScope scope;
        if (item->checkState() == Qt::Checked &&
            ParseGraphBindingScopeKey(item->data(Qt::UserRole).toString(), scope) == true)
        {
            request.Selected.append(scope);
        }
    }
    request.IsExclusive = mExclusive->isChecked();
    request.ShouldMakeDefault = mMakeDefault->isChecked();
    request.Configuration = mConfiguration->currentText();
    request.Replacements = mReplacementChoices;
    return request;
}

void GraphBindingDialog::replan()
{
    if (mIsUpdating == true)
    {
        return;
    }
    mPlan = PlanGraphBinding(mDocument.GetDraft(), mDocument.GetProject(), makeRequest());
    mPreview->clear();
    for (const GraphBindingChange& change : mPlan.Changes)
    {
        QListWidgetItem* item = new QListWidgetItem(DescribeChange(change, GetKey()), mPreview);
        item->setToolTip(item->text());
    }
    if (mPlan.Changes.isEmpty() == true && mPlan.Error.isEmpty() == true)
    {
        static_cast<void>(new QListWidgetItem(
            QStringLiteral("Nothing changes yet. Select targets that should be able to choose this graph."),
            mPreview));
    }
    rebuildReplacements();
    QString error = mPlan.Error;
    if (error.isEmpty() == true && mDocument.CanEdit() == false)
    {
        error = mDocument.GetUnavailableReason().isEmpty() == false
                    ? mDocument.GetUnavailableReason()
                    : QStringLiteral("Graph bindings are loading or saving. Wait a moment, then bind again.");
    }
    if (error.isEmpty() == true && mPlan.MissingReplacements.isEmpty() == false)
    {
        error = QStringLiteral("Choose a replacement starting graph for:\n%1")
                    .arg(DescribeGraphBindingScopes(mPlan.MissingReplacements));
    }
    mError->setText(error);
    mError->setVisible(error.isEmpty() == false);
    mApply->setEnabled(mPlan.CanApply() == true && mDocument.CanEdit() == true);
}

void GraphBindingDialog::rebuildReplacements()
{
    // Ask for every list whose starting graph this request removes, keeping replacements already chosen.
    GraphBindingRequest bare = makeRequest();
    bare.Replacements.clear();
    const QVector<GraphBindingScope> needed =
        PlanGraphBinding(mDocument.GetDraft(), mDocument.GetProject(), bare).MissingReplacements;
    while (mReplacements->rowCount() > 0)
    {
        mReplacements->removeRow(0);
    }
    const GraphBindings& result = mPlan.Result;
    for (const GraphBindingScope& scope : needed)
    {
        const QString scopeKey = GetGraphBindingScopeKey(scope);
        QComboBox* combo = new QComboBox(mReplacementPanel);
        combo->setObjectName(QStringLiteral("graphBindingReplacement:") + scopeKey);
        combo->setAccessibleName(QStringLiteral("Replacement starting graph for ") + DescribeGraphBindingScope(scope));
        combo->addItem(QStringLiteral("Choose a replacement…"), QString());
        QStringList keys = result.GetEffectiveChoice(scope).Allowed;
        for (const GraphBindingRoot& root : result.Graphs)
        {
            if (keys.contains(root.Key) == false)
            {
                keys.append(root.Key);
            }
        }
        if (keys.contains(GetEngineRasterGraphKey()) == false)
        {
            keys.append(GetEngineRasterGraphKey());
        }
        keys.removeAll(GetKey());
        for (const QString& key : keys)
        {
            combo->addItem(key, key);
        }
        for (const QPair<QString, QString>& item : mReplacementChoices)
        {
            if (item.first == scopeKey)
            {
                combo->setCurrentIndex(qMax(0, combo->findData(item.second)));
            }
        }
        connect(combo, &QComboBox::currentIndexChanged, this, [this, combo, scopeKey]() {
            for (qsizetype i = 0; i < mReplacementChoices.size(); ++i)
            {
                if (mReplacementChoices.at(i).first == scopeKey)
                {
                    mReplacementChoices.removeAt(i);
                    break;
                }
            }
            const QString key = combo->currentData().toString();
            if (key.isEmpty() == false)
            {
                mReplacementChoices.append({scopeKey, key});
            }
            // Rebuilding destroys this combo box; finish its signal first.
            QMetaObject::invokeMethod(this, &GraphBindingDialog::replan, Qt::QueuedConnection);
        });
        mReplacements->addRow(DescribeGraphBindingScope(scope), combo);
    }
    mReplacementPanel->setVisible(needed.isEmpty() == false);
}

bool GraphBindingDialog::Apply()
{
    replan();
    if (mPlan.CanApply() == false)
    {
        if (mError->text().isEmpty() == true)
        {
            mError->setText(QStringLiteral("Nothing changes. Select targets or choose Only selected targets."));
            mError->setVisible(true);
        }
        return false;
    }
    QString error;
    if (mDocument.Edit(mPlan.Result, "Bind Graph to Targets", error) == false)
    {
        mError->setText(error);
        mError->setVisible(true);
        return false;
    }
    accept();
    return true;
}
} // namespace ludus::editor
