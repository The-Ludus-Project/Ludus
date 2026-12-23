#include "internal/graph_bindings_settings.h"
#include "design_tokens.h"
#include "internal/graph_bindings_document.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QStyle>
#include <QVBoxLayout>

#include <initializer_list>

namespace ludus::editor
{
namespace
{
/// Inheriting targets named in the shared summary before it counts the rest.
constexpr qsizetype MAX_LISTED_INHERITING_TARGETS = 6;

[[nodiscard]] QLabel* MakeText(const QString& name, QWidget* parent)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): objectName, then the visible label
[[nodiscard]] QPushButton* MakeButton(const QString& name, const QString& text, QWidget* parent)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(name);
    return button;
}

} // namespace

GraphBindingsSettings::GraphBindingsSettings(GraphBindingsDocument& inoutDocument, QWidget* parentOrNull)
    : QWidget(parentOrNull), mDocument(inoutDocument)
{
    setObjectName(QStringLiteral("graphBindingSettings"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mStatus = MakeText(QStringLiteral("graphBindingStatus"), this);
    layout->addWidget(mStatus);
    mFeedback = MakeText(QStringLiteral("graphBindingFeedback"), this);
    mFeedback->hide();
    layout->addWidget(mFeedback);

    QHBoxLayout* fileActions = new QHBoxLayout;
    fileActions->setSpacing(design::SPACING_SMALL);
    mSetUp = MakeButton(QStringLiteral("graphBindingSetUp"), QStringLiteral("Set &Up Bindings"), this);
    mSetUp->setToolTip(QStringLiteral("Start a draft that lists the project's graph packages as shared choices, "
                                      "with today's starting graph. Nothing is written until you save."));
    mSave = MakeButton(QStringLiteral("graphBindingSave"), QStringLiteral("Save Bindings"), this);
    mSave->setToolTip(QStringLiteral("Validate the draft with the project tools and write ludus.rendering.json."));
    mDiscard = MakeButton(QStringLiteral("graphBindingDiscard"), QStringLiteral("Discard Changes"), this);
    mDiscard->setToolTip(QStringLiteral("Return the draft to the saved file. Undo brings the changes back."));
    mReload = MakeButton(QStringLiteral("graphBindingReload"), QStringLiteral("Reload"), this);
    mReload->setToolTip(QStringLiteral("Read ludus.rendering.json and the project's graphs again."));
    mReplaceFile = MakeButton(QStringLiteral("graphBindingReplaceFile"), QStringLiteral("Replace File"), this);
    mReplaceFile->setToolTip(QStringLiteral("Save this draft over the version that changed on disk."));
    mOpenFile = MakeButton(QStringLiteral("graphBindingOpenFile"), QStringLiteral("Open as Text"), this);
    for (QPushButton* button : {mSetUp, mSave, mDiscard, mReload, mReplaceFile, mOpenFile})
    {
        fileActions->addWidget(button);
    }
    fileActions->addStretch();
    layout->addLayout(fileActions);

    QLabel* scopesLabel = new QLabel(QStringLiteral("&Targets"), this);
    layout->addWidget(scopesLabel);
    mScopes = new QListWidget(this);
    mScopes->setObjectName(QStringLiteral("graphBindingTargets"));
    mScopes->setAccessibleName(QStringLiteral("Binding targets"));
    mScopes->setUniformItemSizes(true);
    scopesLabel->setBuddy(mScopes);
    layout->addWidget(mScopes);
    mScopeSummary = MakeText(QStringLiteral("graphBindingScopeSummary"), this);
    layout->addWidget(mScopeSummary);
    QHBoxLayout* scopeActions = new QHBoxLayout;
    scopeActions->setSpacing(design::SPACING_SMALL);
    mCustomize = MakeButton(QStringLiteral("graphBindingCustomize"), QStringLiteral("&Customize"), this);
    mCustomize->setToolTip(QStringLiteral("Give this target its own choices, starting as a copy of the shared ones."));
    mUseShared = MakeButton(QStringLiteral("graphBindingUseShared"), QStringLiteral("Use S&hared Choices"), this);
    mUseShared->setToolTip(QStringLiteral("Remove this target's own choices so it inherits the shared ones again."));
    mRetarget = MakeButton(QStringLiteral("graphBindingRetarget"), QStringLiteral("Rebind &Target…"), this);
    mRetarget->setToolTip(QStringLiteral("Move these choices to another World or scene, for example after a move."));
    for (QPushButton* button : {mCustomize, mUseShared, mRetarget})
    {
        scopeActions->addWidget(button);
    }
    scopeActions->addStretch();
    layout->addLayout(scopeActions);

    QLabel* choicesLabel = new QLabel(QStringLiteral("Selectable &graphs"), this);
    layout->addWidget(choicesLabel);
    mChoices = new QListWidget(this);
    mChoices->setObjectName(QStringLiteral("graphBindingChoices"));
    mChoices->setAccessibleName(QStringLiteral("Selectable graphs"));
    choicesLabel->setBuddy(mChoices);
    layout->addWidget(mChoices);
    QHBoxLayout* choiceActions = new QHBoxLayout;
    choiceActions->setSpacing(design::SPACING_SMALL);
    mAddGraph = new QComboBox(this);
    mAddGraph->setObjectName(QStringLiteral("graphBindingAddGraph"));
    mAddGraph->setAccessibleName(QStringLiteral("Graph to add"));
    mAdd = MakeButton(QStringLiteral("graphBindingAdd"), QStringLiteral("&Add"), this);
    mRemove = MakeButton(QStringLiteral("graphBindingRemove"), QStringLiteral("&Remove"), this);
    mMakeDefault = MakeButton(QStringLiteral("graphBindingMakeDefault"), QStringLiteral("Make &Default"), this);
    mConfiguration = new QComboBox(this);
    mConfiguration->setObjectName(QStringLiteral("graphBindingConfiguration"));
    mConfiguration->setAccessibleName(QStringLiteral("Starting configuration"));
    mConfiguration->setToolTip(QStringLiteral("The configuration the default graph starts with. Other "
                                              "configurations of the same graph stay selectable."));
    choiceActions->addWidget(mAddGraph, 1);
    for (QWidget* widget : std::initializer_list<QWidget*>{mAdd, mRemove, mMakeDefault, mConfiguration})
    {
        choiceActions->addWidget(widget);
    }
    layout->addLayout(choiceActions);
    QHBoxLayout* graphActions = new QHBoxLayout;
    graphActions->setSpacing(design::SPACING_SMALL);
    mRebindGraph = MakeButton(QStringLiteral("graphBindingRebindGraph"), QStringLiteral("Re&bind Graph…"), this);
    mRebindGraph->setToolTip(QStringLiteral("Point this graph key at another package root, for example after the "
                                            "package moved. Every list that names the key follows."));
    mRemoveGraph = MakeButton(QStringLiteral("graphBindingRemoveGraph"), QStringLiteral("Remove Graph"), this);
    mRemoveGraph->setToolTip(QStringLiteral("Remove this graph from every list and from the declared roots."));
    graphActions->addWidget(mRebindGraph);
    graphActions->addWidget(mRemoveGraph);
    graphActions->addStretch();
    layout->addLayout(graphActions);
    mUses = MakeText(QStringLiteral("graphBindingUses"), this);
    layout->addWidget(mUses);
    mUnassigned = MakeText(QStringLiteral("graphBindingUnassigned"), this);
    mUnassigned->setProperty("visualRole", QStringLiteral("secondary"));
    layout->addWidget(mUnassigned);

    connect(&mDocument, &GraphBindingsDocument::Changed, this, &GraphBindingsSettings::refresh);
    connect(mSetUp, &QPushButton::clicked, this, [this]() { static_cast<void>(SetUp()); });
    connect(mSave, &QPushButton::clicked, this, [this]() {
        showFeedback({}, false);
        static_cast<void>(mDocument.Save());
    });
    connect(mReplaceFile, &QPushButton::clicked, this, [this]() { static_cast<void>(mDocument.Save(true)); });
    connect(mDiscard, &QPushButton::clicked, this, [this]() {
        if (mDocument.Revert() == true)
        {
            showFeedback(QStringLiteral("Discarded unsaved binding changes. Undo brings them back."), false);
        }
    });
    connect(mReload, &QPushButton::clicked, this, [this]() {
        showFeedback({}, false);
        mDocument.Reload(true);
    });
    connect(mOpenFile, &QPushButton::clicked, this, [this]() {
        Q_EMIT OpenFileRequested(QDir(mDocument.GetProjectRoot()).filePath(GetGraphBindingsFileName()));
    });
    connect(mScopes, &QListWidget::currentRowChanged, this, [this](int row) {
        if (mIsRefreshing == false && row >= 0)
        {
            mSelectedScopeKey = mScopes->item(row)->data(Qt::UserRole).toString();
            mSelectedChoice.clear();
            refreshChoices();
        }
    });
    connect(mChoices, &QListWidget::currentRowChanged, this, [this](int row) {
        if (mIsRefreshing == false && row >= 0)
        {
            mSelectedChoice = mChoices->item(row)->data(Qt::UserRole).toString();
            refreshChoices();
        }
    });
    connect(mCustomize, &QPushButton::clicked, this, [this]() { static_cast<void>(CustomizeSelected()); });
    connect(mUseShared, &QPushButton::clicked, this, [this]() { static_cast<void>(UseSharedChoicesForSelected()); });
    connect(mRetarget, &QPushButton::clicked, this, &GraphBindingsSettings::promptRetarget);
    connect(mAdd, &QPushButton::clicked, this, [this]() {
        static_cast<void>(AddChoice(mAddGraph->currentData().toString()));
    });
    connect(mRemove, &QPushButton::clicked, this, [this]() { static_cast<void>(RemoveSelectedChoice()); });
    connect(mMakeDefault, &QPushButton::clicked, this, [this]() {
        static_cast<void>(MakeSelectedChoiceDefault(mConfiguration->currentText()));
    });
    connect(mConfiguration, &QComboBox::activated, this, [this]() {
        // Choosing a configuration of the starting graph changes what it starts with; for another graph the
        // choice waits for Make Default.
        const GraphBindingChoice& choice = mDocument.GetDraft().GetEffectiveChoice(GetSelectedScope());
        if (getSelectedChoice() == choice.DefaultGraph && mConfiguration->currentText() != choice.DefaultConfiguration)
        {
            static_cast<void>(MakeSelectedChoiceDefault(mConfiguration->currentText()));
        }
    });
    connect(mRebindGraph, &QPushButton::clicked, this, &GraphBindingsSettings::promptRebindGraph);
    connect(mRemoveGraph, &QPushButton::clicked, this, [this]() {
        static_cast<void>(RemoveGraph(getSelectedChoice()));
    });
    // Delete removes the selected graph from the shown list; Return moves from a target to its graphs.
    mScopes->installEventFilter(this);
    mChoices->installEventFilter(this);
    refresh();
}

bool GraphBindingsSettings::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() != QEvent::KeyPress)
    {
        return QWidget::eventFilter(watched, event);
    }
    const QKeyEvent* key = static_cast<const QKeyEvent*>(event);
    const bool isPlain = key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier;
    if (watched == mChoices && isPlain == true && (key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace))
    {
        static_cast<void>(RemoveSelectedChoice());
        return true;
    }
    if (watched == mScopes && isPlain == true && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter))
    {
        FocusChoices();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

bool GraphBindingsSettings::SelectScope(const GraphBindingScope& scope)
{
    const QString key = GetGraphBindingScopeKey(scope);
    for (int row = 0; row < mScopes->count(); ++row)
    {
        if (mScopes->item(row)->data(Qt::UserRole).toString() == key)
        {
            mSelectedScopeKey = key;
            mSelectedChoice.clear();
            refresh();
            return true;
        }
    }
    return false;
}

GraphBindingScope GraphBindingsSettings::GetSelectedScope() const
{
    GraphBindingScope scope;
    static_cast<void>(ParseGraphBindingScopeKey(mSelectedScopeKey, scope));
    return scope;
}

bool GraphBindingsSettings::SelectChoice(const QString& key)
{
    if (mDocument.GetDraft().GetEffectiveChoice(GetSelectedScope()).Allowed.contains(key) == false)
    {
        return false;
    }
    mSelectedChoice = key;
    refreshChoices();
    return true;
}

void GraphBindingsSettings::FocusTargets()
{
    mScopes->setFocus(Qt::OtherFocusReason);
}

void GraphBindingsSettings::FocusChoices()
{
    mChoices->setFocus(Qt::OtherFocusReason);
    if (mChoices->currentRow() < 0 && mChoices->count() > 0)
    {
        mChoices->setCurrentRow(0);
    }
}

bool GraphBindingsSettings::ContainsFocus() const
{
    const QWidget* focusOrNull = QApplication::focusWidget();
    return focusOrNull != nullptr && (focusOrNull == this || isAncestorOf(focusOrNull) == true);
}

void GraphBindingsSettings::SetProjectEditable(bool canEdit)
{
    mCanEdit = canEdit;
    refresh();
}

QString GraphBindingsSettings::GetFeedback() const
{
    return mFeedback->isHidden() == true ? QString() : mFeedback->text();
}

bool GraphBindingsSettings::edit(const GraphBindings& after, const char* name)
{
    if (mCanEdit == false)
    {
        showFeedback(QStringLiteral("Project settings cannot be edited right now. Wait for the current project "
                                    "operation to finish."),
                     true);
        return false;
    }
    QString error;
    if (mDocument.Edit(after, name, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    return true;
}

void GraphBindingsSettings::showFeedback(const QString& message, bool isFailure)
{
    mFeedback->setText(message);
    mFeedback->setProperty("visualRole", isFailure == true ? QStringLiteral("error") : QStringLiteral("secondary"));
    mFeedback->setVisible(message.isEmpty() == false);
    mFeedback->style()->unpolish(mFeedback);
    mFeedback->style()->polish(mFeedback);
}

QString GraphBindingsSettings::getSelectedChoice() const
{
    return mSelectedChoice;
}

QString GraphBindingsSettings::describeChoice(const QString& key, const GraphBindingChoice& choice) const
{
    QString text = key;
    if (key == GetEngineRasterGraphKey())
    {
        text += QStringLiteral(" — built-in Engine Raster");
    }
    else
    {
        const QString path = mDocument.GetDraft().GetRootPath(key);
        text += QStringLiteral(" — ") + path;
        const GraphBindingRootInfo* infoOrNull = mDocument.GetProject().FindRootByPathOrNull(path);
        const bool isMissing = QFileInfo(QDir(mDocument.GetProjectRoot()).filePath(path)).isFile() == false;
        if (isMissing == true)
        {
            text += QStringLiteral(" (missing: Rebind Graph or Remove Graph)");
        }
        else if (infoOrNull != nullptr && infoOrNull->Error.isEmpty() == false)
        {
            text += QStringLiteral(" (cannot be used: ") + infoOrNull->Error + QLatin1Char(')');
        }
    }
    if (choice.DefaultGraph == key)
    {
        text += QStringLiteral(" · starts with ") + choice.DefaultConfiguration;
    }
    return text;
}

void GraphBindingsSettings::refresh()
{
    mIsRefreshing = true;
    const GraphBindings& draft = mDocument.GetDraft();
    const GraphBindingProject& project = mDocument.GetProject();
    const bool isLoaded = mDocument.IsLoaded();
    const bool canEdit = mCanEdit == true && mDocument.CanEdit() == true;
    QString status;
    if (mDocument.GetUnavailableReason().isEmpty() == false)
    {
        status = mDocument.GetUnavailableReason();
    }
    else if (mDocument.GetProjectRoot().isEmpty() == true)
    {
        status = QStringLiteral("Open a project to choose which render graphs its Worlds and scenes use.");
    }
    else if (isLoaded == false)
    {
        status = QStringLiteral("Reading graph bindings…");
    }
    else if (draft.IsPresent == false)
    {
        const GraphBindingChoice& proposal = project.Proposal.Shared;
        status = QStringLiteral("No %1: every World and scene starts with discovery's choice (Main, then the first "
                                "graph package, then Engine Raster), which is %2 / %3 today. Set Up Bindings lists "
                                "the project's graph packages as shared choices with the same start, so nothing "
                                "changes until you narrow them. Play keeps its own renderer until it supports "
                                "project graphs.")
                     .arg(GetGraphBindingsFileName(), proposal.DefaultGraph, proposal.DefaultConfiguration);
    }
    else if (mDocument.IsDirty() == true)
    {
        status = QStringLiteral("Unsaved binding changes. Save Project Settings (or Save Bindings) to write %1, or "
                                "Discard Changes.")
                     .arg(GetGraphBindingsFileName());
    }
    else
    {
        status = QStringLiteral("Saved in %1. Worlds and scenes without their own choices use the shared choices.")
                     .arg(GetGraphBindingsFileName());
    }
    mStatus->setText(status);
    if (mDocument.HasFailed() == true)
    {
        showFeedback(mDocument.GetMessage(), true);
    }
    else if (mDocument.GetMessage().isEmpty() == false)
    {
        showFeedback(mDocument.GetMessage(), false);
    }
    const bool isFilePresent =
        QFileInfo(QDir(mDocument.GetProjectRoot()).filePath(GetGraphBindingsFileName())).isFile();
    mSetUp->setVisible(isLoaded == true && draft.IsPresent == false);
    mSetUp->setEnabled(canEdit);
    mSave->setEnabled(canEdit == true && draft.IsPresent == true && mDocument.IsDirty() == true);
    mDiscard->setEnabled(canEdit == true && mDocument.IsDirty() == true);
    mReload->setEnabled(isLoaded == true && mDocument.IsBusy() == false);
    mReplaceFile->setVisible(mDocument.HasExternalChange() == true);
    mReplaceFile->setEnabled(canEdit);
    mOpenFile->setVisible(isFilePresent == true && mDocument.HasFailed() == true);

    mScopes->clear();
    const auto addScope = [this](const GraphBindingScope& scope, const QString& text) {
        QListWidgetItem* item = new QListWidgetItem(text, mScopes);
        item->setData(Qt::UserRole, GetGraphBindingScopeKey(scope));
        item->setToolTip(text);
    };
    if (draft.IsPresent == true)
    {
        addScope({},
                 QStringLiteral("Shared choices — starts with %1 / %2")
                     .arg(draft.Shared.DefaultGraph, draft.Shared.DefaultConfiguration));
        const QDir root(mDocument.GetProjectRoot());
        for (const GraphBindingRow& row : draft.Targets)
        {
            const bool isMissing = QFileInfo(root.filePath(row.Target.Path)).isFile() == false;
            addScope(row.Target,
                     DescribeGraphBindingScope(row.Target) +
                         (isMissing == true ? QStringLiteral(" — missing on disk: Rebind Target or Use Shared Choices")
                                            : QStringLiteral(" — own choices, starts with %1 / %2")
                                                  .arg(row.Choice.DefaultGraph, row.Choice.DefaultConfiguration)));
        }
        for (const GraphBindingScope& target : project.GetTargets())
        {
            if (draft.FindRowOrNull(target) == nullptr)
            {
                addScope(target, DescribeGraphBindingScope(target) + QStringLiteral(" — shared choices"));
            }
        }
    }
    qsizetype selectedRow = 0;
    for (int row = 0; row < mScopes->count(); ++row)
    {
        if (mScopes->item(row)->data(Qt::UserRole).toString() == mSelectedScopeKey)
        {
            selectedRow = row;
        }
    }
    if (mScopes->count() > 0)
    {
        mScopes->setCurrentRow(static_cast<int>(selectedRow));
        mSelectedScopeKey = mScopes->item(static_cast<int>(selectedRow))->data(Qt::UserRole).toString();
    }
    mScopes->setEnabled(draft.IsPresent == true);
    mIsRefreshing = false;
    refreshChoices();
}

void GraphBindingsSettings::refreshChoices()
{
    mIsRefreshing = true;
    const GraphBindings& draft = mDocument.GetDraft();
    const GraphBindingProject& project = mDocument.GetProject();
    const bool canEdit = mCanEdit == true && mDocument.CanEdit() == true && draft.IsPresent == true;
    const GraphBindingScope scope = GetSelectedScope();
    const GraphBindingChoice& choice = draft.GetEffectiveChoice(scope);
    const bool isOwn = scope.IsShared() == true || draft.FindRowOrNull(scope) != nullptr;
    const bool isRow = scope.IsShared() == false && isOwn == true;

    QString summary;
    if (draft.IsPresent == false)
    {
        summary.clear();
    }
    else if (scope.IsShared() == true)
    {
        QStringList inheriting;
        for (const GraphBindingScope& target : project.GetTargets())
        {
            if (draft.FindRowOrNull(target) == nullptr)
            {
                inheriting.append(DescribeGraphBindingScope(target));
            }
        }
        const qsizetype count = inheriting.size();
        if (count > MAX_LISTED_INHERITING_TARGETS)
        {
            inheriting = inheriting.mid(0, MAX_LISTED_INHERITING_TARGETS);
            inheriting.append(QStringLiteral("%1 more").arg(count - MAX_LISTED_INHERITING_TARGETS));
        }
        summary =
            QStringLiteral("Changes here apply to every new World, every unlisted scene and %1 listed "
                           "target(s) that inherit: %2.")
                .arg(count)
                .arg(inheriting.isEmpty() == true ? QStringLiteral("none") : inheriting.join(QStringLiteral(", ")));
    }
    else if (isRow == true)
    {
        summary = QStringLiteral("Own choices: they replace the shared choices for this target only. Use Shared "
                                 "Choices returns it to inheritance.");
    }
    else
    {
        summary = QStringLiteral("Inherits the shared choices. Customize gives it its own list, starting as a copy.");
    }
    mScopeSummary->setText(summary);
    mCustomize->setEnabled(canEdit == true && scope.IsShared() == false && isOwn == false);
    mUseShared->setEnabled(canEdit == true && isRow == true);
    mRetarget->setEnabled(canEdit == true && isRow == true);

    mChoices->clear();
    if (draft.IsPresent == true)
    {
        for (const QString& key : choice.Allowed)
        {
            QListWidgetItem* item = new QListWidgetItem(describeChoice(key, choice), mChoices);
            item->setData(Qt::UserRole, key);
            item->setToolTip(item->text());
        }
    }
    if (choice.Allowed.contains(mSelectedChoice) == false)
    {
        mSelectedChoice = choice.Allowed.isEmpty() == true ? QString() : choice.DefaultGraph;
    }
    for (int row = 0; row < mChoices->count(); ++row)
    {
        if (mChoices->item(row)->data(Qt::UserRole).toString() == mSelectedChoice)
        {
            mChoices->setCurrentRow(row);
        }
    }
    mChoices->setEnabled(draft.IsPresent == true);

    mAddGraph->clear();
    for (const GraphBindingRoot& root : draft.Graphs)
    {
        if (choice.Allowed.contains(root.Key) == false)
        {
            mAddGraph->addItem(root.Key + QStringLiteral(" — ") + root.Path, root.Key);
        }
    }
    for (const GraphBindingRootInfo& candidate : project.Candidates)
    {
        if (draft.FindKey(candidate.Path).isEmpty() == true && candidate.Error.isEmpty() == true)
        {
            mAddGraph->addItem(candidate.Path + QStringLiteral(" (not yet bound)"), candidate.Path);
        }
    }
    if (choice.Allowed.contains(GetEngineRasterGraphKey()) == false)
    {
        mAddGraph->addItem(QStringLiteral("Engine Raster (built in)"), GetEngineRasterGraphKey());
    }
    mAddGraph->setEnabled(canEdit == true && isOwn == true && mAddGraph->count() > 0);
    mAdd->setEnabled(mAddGraph->isEnabled());

    const QString selected = mSelectedChoice;
    const bool hasSelection = selected.isEmpty() == false;
    mRemove->setEnabled(canEdit == true && isOwn == true && hasSelection == true && choice.Allowed.size() > 1 &&
                        selected != choice.DefaultGraph);
    mConfiguration->clear();
    QStringList configurations;
    if (selected == GetEngineRasterGraphKey())
    {
        configurations.append(GetEngineRasterConfiguration());
    }
    else if (const GraphBindingRootInfo* infoOrNull = project.FindRootByPathOrNull(draft.GetRootPath(selected));
             infoOrNull != nullptr)
    {
        configurations = infoOrNull->Configurations;
    }
    if (selected == choice.DefaultGraph && configurations.contains(choice.DefaultConfiguration) == false &&
        choice.DefaultConfiguration.isEmpty() == false)
    {
        // Keep a configuration the graph no longer exposes visible, so its repair is a choice of another one.
        configurations.prepend(choice.DefaultConfiguration);
    }
    mConfiguration->addItems(configurations);
    if (selected == choice.DefaultGraph)
    {
        mConfiguration->setCurrentText(choice.DefaultConfiguration);
    }
    else if (const GraphBindingRootInfo* infoOrNull = project.FindRootByPathOrNull(draft.GetRootPath(selected));
             infoOrNull != nullptr)
    {
        mConfiguration->setCurrentText(infoOrNull->DefaultConfiguration);
    }
    mConfiguration->setEnabled(canEdit == true && isOwn == true && mConfiguration->count() > 0);
    mMakeDefault->setEnabled(canEdit == true && isOwn == true && hasSelection == true &&
                             selected != choice.DefaultGraph && mConfiguration->count() > 0);
    const bool isDeclared = draft.GetRootPath(selected).isEmpty() == false;
    mRebindGraph->setEnabled(canEdit == true && isDeclared == true);
    mRemoveGraph->setEnabled(canEdit == true && isDeclared == true);

    QStringList uses;
    if (hasSelection == true && draft.IsPresent == true)
    {
        for (const GraphBindingUse& use : FindGraphBindingUses(draft, selected, project.GetTargets()))
        {
            QString line = DescribeGraphBindingScope(use.Scope);
            if (use.IsDefault == true)
            {
                line += QStringLiteral(" (starts with ") + use.Configuration + QLatin1Char(')');
            }
            if (use.IsInherited == true)
            {
                line += QStringLiteral(" (through shared choices)");
            }
            uses.append(line);
        }
        mUses->setText(uses.isEmpty() == true
                           ? QStringLiteral("%1 is not selectable anywhere.").arg(selected)
                           : QStringLiteral("%1 is selectable in:\n%2").arg(selected, uses.join(QLatin1Char('\n'))));
    }
    else
    {
        mUses->clear();
    }
    mUses->setVisible(mUses->text().isEmpty() == false);
    QStringList unassigned;
    if (draft.IsPresent == true)
    {
        for (const GraphBindingRootInfo& candidate : project.Candidates)
        {
            if (draft.FindKey(candidate.Path).isEmpty() == true)
            {
                unassigned.append(candidate.Path);
            }
        }
    }
    mUnassigned->setText(unassigned.isEmpty() == true
                             ? QString()
                             : QStringLiteral("Not bound to any target: %1. New and copied packages start unassigned; "
                                              "add one to a list to make it selectable.")
                                   .arg(unassigned.join(QStringLiteral(", "))));
    mUnassigned->setVisible(unassigned.isEmpty() == false);
    mIsRefreshing = false;
}

bool GraphBindingsSettings::SetUp()
{
    if (mDocument.IsLoaded() == false || mDocument.GetDraft().IsPresent == true)
    {
        showFeedback(QStringLiteral("This project already has graph bindings."), true);
        return false;
    }
    if (edit(mDocument.GetProject().Proposal, "Set Up Graph Bindings") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("Drafted bindings from the project's graph packages. Review them, then save Project "
                                "Settings to write %1.")
                     .arg(GetGraphBindingsFileName()),
                 false);
    return true;
}

bool GraphBindingsSettings::CustomizeSelected()
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    const GraphBindingScope scope = GetSelectedScope();
    if (CustomizeGraphBindingTarget(draft, scope, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Customize Target Bindings") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("%1 now has its own choices, copied from the shared ones.")
                     .arg(DescribeGraphBindingScope(scope)),
                 false);
    return true;
}

bool GraphBindingsSettings::UseSharedChoicesForSelected()
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    const GraphBindingScope scope = GetSelectedScope();
    if (UseSharedGraphChoices(draft, scope, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Use Shared Choices") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("%1 inherits the shared choices again.").arg(DescribeGraphBindingScope(scope)), false);
    return true;
}

bool GraphBindingsSettings::AddChoice(const QString& keyOrRootPath)
{
    GraphBindings draft = mDocument.GetDraft();
    QString key = keyOrRootPath;
    QString rootPath;
    if (keyOrRootPath.contains(QLatin1Char('/')) == true)
    {
        rootPath = keyOrRootPath;
        key = ProposeGraphKey(draft, mDocument.GetProject(), rootPath);
    }
    QString error;
    const GraphBindingScope scope = GetSelectedScope();
    if (AddGraphChoice(draft, scope, key, rootPath, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Add Graph Choice") == false)
    {
        return false;
    }
    mSelectedChoice = key;
    refreshChoices();
    showFeedback(QStringLiteral("%1 can now select %2.").arg(DescribeGraphBindingScope(scope), key), false);
    return true;
}

bool GraphBindingsSettings::RemoveSelectedChoice()
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    const GraphBindingScope scope = GetSelectedScope();
    const QString key = getSelectedChoice();
    if (RemoveGraphChoice(draft, scope, key, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Remove Graph Choice") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("%1 can no longer select %2.").arg(DescribeGraphBindingScope(scope), key), false);
    return true;
}

bool GraphBindingsSettings::MakeSelectedChoiceDefault(const QString& configuration)
{
    GraphBindings draft = mDocument.GetDraft();
    const GraphBindingScope scope = GetSelectedScope();
    const QString key = getSelectedChoice();
    QString selected = configuration;
    if (selected.isEmpty() == true)
    {
        const GraphBindingRootInfo* infoOrNull = mDocument.GetProject().FindRootByPathOrNull(draft.GetRootPath(key));
        selected = key == GetEngineRasterGraphKey() ? GetEngineRasterConfiguration()
                   : infoOrNull != nullptr          ? infoOrNull->DefaultConfiguration
                                                    : QString();
    }
    const bool isSameGraph = draft.GetEffectiveChoice(scope).DefaultGraph == key;
    QString error;
    if (SetDefaultGraphChoice(draft, scope, key, selected, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, isSameGraph == true ? "Change Starting Configuration" : "Make Default Graph") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("%1 starts with %2 / %3.").arg(DescribeGraphBindingScope(scope), key, selected), false);
    return true;
}

bool GraphBindingsSettings::RetargetSelected(const GraphBindingScope& to)
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    const GraphBindingScope from = GetSelectedScope();
    if (RetargetGraphBinding(draft, from, to, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Rebind Target") == false)
    {
        return false;
    }
    mSelectedScopeKey = GetGraphBindingScopeKey(to);
    refresh();
    showFeedback(QStringLiteral("Moved the choices of %1 to %2.")
                     .arg(DescribeGraphBindingScope(from), DescribeGraphBindingScope(to)),
                 false);
    return true;
}

bool GraphBindingsSettings::RebindGraph(const QString& key, const QString& rootPath)
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    if (RebindGraphRoot(draft, key, rootPath, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Rebind Graph Root") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("%1 now refers to %2. Save to check its configurations.").arg(key, rootPath), false);
    return true;
}

bool GraphBindingsSettings::RemoveGraph(const QString& key)
{
    GraphBindings draft = mDocument.GetDraft();
    QString error;
    if (RemoveGraphRoot(draft, key, error) == false)
    {
        showFeedback(error, true);
        return false;
    }
    if (edit(draft, "Remove Graph Root") == false)
    {
        return false;
    }
    showFeedback(QStringLiteral("Removed %1 from every list.").arg(key), false);
    return true;
}

void GraphBindingsSettings::promptRetarget()
{
    const GraphBindings& draft = mDocument.GetDraft();
    QStringList names;
    QVector<GraphBindingScope> targets;
    for (const GraphBindingScope& target : mDocument.GetProject().GetTargets())
    {
        if (draft.FindRowOrNull(target) == nullptr)
        {
            names.append(DescribeGraphBindingScope(target));
            targets.append(target);
        }
    }
    if (targets.isEmpty() == true)
    {
        showFeedback(QStringLiteral("Every World and scene already has its own choices. Use Shared Choices to remove "
                                    "this row instead."),
                     true);
        return;
    }
    bool isAccepted = false;
    const QString name = QInputDialog::getItem(this,
                                               QStringLiteral("Rebind Target"),
                                               QStringLiteral("Move these choices to:"),
                                               names,
                                               0,
                                               false,
                                               &isAccepted);
    if (isAccepted == true)
    {
        static_cast<void>(RetargetSelected(targets.at(names.indexOf(name))));
    }
}

void GraphBindingsSettings::promptRebindGraph()
{
    const QString key = getSelectedChoice();
    QStringList roots;
    for (const GraphBindingRootInfo& candidate : mDocument.GetProject().Candidates)
    {
        if (mDocument.GetDraft().FindKey(candidate.Path).isEmpty() == true)
        {
            roots.append(candidate.Path);
        }
    }
    if (roots.isEmpty() == true)
    {
        showFeedback(QStringLiteral("No unbound graph package is available. Restore or create the package, then "
                                    "choose Reload."),
                     true);
        return;
    }
    bool isAccepted = false;
    const QString root = QInputDialog::getItem(this,
                                               QStringLiteral("Rebind Graph"),
                                               QStringLiteral("Package root for %1:").arg(key),
                                               roots,
                                               0,
                                               false,
                                               &isAccepted);
    if (isAccepted == true)
    {
        static_cast<void>(RebindGraph(key, root));
    }
}
} // namespace ludus::editor
