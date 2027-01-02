#include "internal/render_graph_provider_library_window.h"

#include "design_tokens.h"
#include "internal/empty_search_notice.h"

#include <ludus/foundation/base/core.h>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QUuid>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
enum Column : uint8
{
    ID_COLUMN = 0,
    PACKAGE_COLUMN = 1,
    STATE_COLUMN = 2,
    EVIDENCE_COLUMN = 3,
    COLUMN_COUNT = 4,
};
/// Item data role holding a row index of mRows, or -1 for a group.
constexpr int32 ROW_ROLE = Qt::UserRole;
/// Typing pause before the providers are read again.
constexpr int32 REFRESH_DELAY_MILLISECONDS = 400;
constexpr int32 SOURCE_VIEW_WIDTH = 760;
constexpr int32 SOURCE_VIEW_HEIGHT = 560;

/// A header edit affects all programs using the file, even when the selected binding only changes one.
QStringList ListOperationSourceUses(const QJsonObject& inventory, const QueryProviderRow& row)
{
    QStringList uses;
    const QJsonValue source = row.Implementation.value(QStringLiteral("source"));
    for (const QJsonValueConstRef value : inventory.value(QStringLiteral("operation_choices")).toArray())
    {
        const QJsonObject operation = value.toObject();
        if (operation.value(QStringLiteral("source")) != source ||
            operation.value(QStringLiteral("is_bound")).toBool() == false)
        {
            continue;
        }
        QueryProviderRow binding;
        binding.Implementation = operation;
        for (const QString& caller : ListQueryProviderUses(binding))
        {
            const QString use = operation.value(QStringLiteral("program")).toString() + QStringLiteral(" / ") + caller;
            if (uses.contains(use) == false)
            {
                uses.append(use);
            }
        }
    }
    return uses;
}

/// Ask before a change that other passes share. Cancel is the default, so Enter never applies it.
bool ConfirmSharedChange(QWidget& inoutParent,
                         // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): object name, then the question
                         const QString& name,
                         const QString& question,
                         const QStringList& uses,
                         const QString& action)
{
    QMessageBox box(QMessageBox::Question,
                    QStringLiteral("Algorithm Library"),
                    question,
                    QMessageBox::Cancel,
                    &inoutParent);
    box.setObjectName(name);
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(uses.join(QLatin1Char('\n')));
    QPushButton* apply = box.addButton(action, QMessageBox::AcceptRole);
    apply->setObjectName(name + QStringLiteral("Apply"));
    box.setDefaultButton(QMessageBox::Cancel);
    static_cast<void>(box.exec());
    return box.clickedButton() == apply;
}
} // namespace

RenderGraphProviderLibraryWindow::RenderGraphProviderLibraryWindow(QWidget* parentOrNull)
    : QWidget(parentOrNull), mCallerChoice(new QComboBox(this)), mFilter(new QLineEdit(this)),
      mSummary(new QLabel(this)),
      mNoMatches(new EmptySearchNotice(QStringLiteral("providers"), QStringLiteral("provider"), this)),
      mTree(new QTreeWidget(this)), mDetails(new QPlainTextEdit(this)),
      mBind(new QPushButton(QStringLiteral("&Bind"), this)),
      mCreateDraft(new QPushButton(QStringLiteral("Create Project &Draft…"), this)),
      mSetDefault(new QPushButton(QStringLiteral("Set Slot De&fault…"), this)),
      mOpenSource(new QPushButton(QStringLiteral("Open &Source"), this)),
      mShowCaller(new QPushButton(QStringLiteral("Show &Pass"), this)),
      mCopyId(new QPushButton(QStringLiteral("&Copy ID"), this)), mPreview(new QLabel(this)), mStatus(new QLabel(this)),
      mJob(this)
{
    setObjectName(QStringLiteral("renderGraphProviderLibrary"));
    setAccessibleName(QStringLiteral("Algorithm Library"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL);
    layout->setSpacing(design::SPACING_SMALL);
    QHBoxLayout* choice = new QHBoxLayout;
    QLabel* callerLabel = new QLabel(QStringLiteral("&Pass"), this);
    callerLabel->setBuddy(mCallerChoice);
    choice->addWidget(callerLabel);
    mCallerChoice->setObjectName(QStringLiteral("renderGraphProviderCaller"));
    mCallerChoice->setToolTip(QStringLiteral("The ray pass that binds a provider: graph / configuration / node, and "
                                             "what it binds now"));
    mCallerChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    choice->addWidget(mCallerChoice, 1);
    layout->addLayout(choice);
    mFilter->setObjectName(QStringLiteral("renderGraphProviderFilter"));
    mFilter->setPlaceholderText(QStringLiteral("Filter by ID, package, requirement or evidence"));
    mFilter->setClearButtonEnabled(true);
    layout->addWidget(mFilter);
    mSummary->setObjectName(QStringLiteral("renderGraphProviderSummary"));
    mSummary->setWordWrap(true);
    mSummary->setTextFormat(Qt::PlainText);
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mSummary);
    mNoMatches->setObjectName(QStringLiteral("renderGraphProviderNoMatches"));
    layout->addWidget(mNoMatches);
    QSplitter* splitter = new QSplitter(Qt::Vertical, this);
    mTree->setObjectName(QStringLiteral("renderGraphProviderTree"));
    mTree->setColumnCount(COLUMN_COUNT);
    mTree->setHeaderLabels({QStringLiteral("Implementation ID"),
                            QStringLiteral("Package"),
                            QStringLiteral("State"),
                            QStringLiteral("Evidence")});
    mTree->header()->setStretchLastSection(true);
    mTree->setUniformRowHeights(true);
    mTree->setAllColumnsShowFocus(true);
    mTree->setToolTip(QStringLiteral("Press Enter to bind the selected provider to the pass"));
    splitter->addWidget(mTree);
    mDetails->setObjectName(QStringLiteral("renderGraphProviderDetails"));
    mDetails->setAccessibleName(QStringLiteral("Provider details"));
    mDetails->setReadOnly(true);
    mDetails->setTabChangesFocus(true);
    splitter->addWidget(mDetails);
    layout->addWidget(splitter, 1);
    mBind->setObjectName(QStringLiteral("renderGraphProviderBind"));
    mBind->setToolTip(QStringLiteral("Bind the selected provider. Confirm the affected calls for a shared program."));
    mCreateDraft->setObjectName(QStringLiteral("renderGraphProviderCreateDraft"));
    mCreateDraft->setToolTip(QStringLiteral("Copy this provider into the project and bind the copy. The original is "
                                            "not changed."));
    mSetDefault->setObjectName(QStringLiteral("renderGraphProviderSetDefault"));
    mSetDefault->setToolTip(QStringLiteral("Change what passes that name no provider bind, after listing them"));
    mOpenSource->setObjectName(QStringLiteral("renderGraphProviderOpenSource"));
    mOpenSource->setToolTip(QStringLiteral("Edit a project provider in Code, or read SDK source"));
    mShowCaller->setObjectName(QStringLiteral("renderGraphProviderShowCaller"));
    mShowCaller->setToolTip(QStringLiteral("Select the pass on the canvas"));
    mCopyId->setObjectName(QStringLiteral("renderGraphProviderCopyId"));
    mCopyId->setToolTip(QStringLiteral("Copy the full implementation ID"));
    QPushButton* refresh = new QPushButton(QStringLiteral("&Refresh"), this);
    refresh->setObjectName(QStringLiteral("renderGraphProviderRefresh"));
    QHBoxLayout* edits = new QHBoxLayout;
    QHBoxLayout* views = new QHBoxLayout;
    for (QPushButton* button : {mBind, mCreateDraft, mSetDefault})
    {
        button->setAutoDefault(false);
        edits->addWidget(button);
    }
    edits->addStretch(1);
    for (QPushButton* button : {mOpenSource, mShowCaller, mCopyId, refresh})
    {
        button->setAutoDefault(false);
        views->addWidget(button);
    }
    views->addStretch(1);
    layout->addLayout(edits);
    layout->addLayout(views);
    mPreview->setObjectName(QStringLiteral("renderGraphProviderPreview"));
    mStatus->setObjectName(QStringLiteral("renderGraphProviderStatus"));
    for (QLabel* label : {mPreview, mStatus})
    {
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        label->hide();
        layout->addWidget(label);
    }
    mRefreshTimer.setSingleShot(true);
    mRefreshTimer.setInterval(REFRESH_DELAY_MILLISECONDS);
    connect(&mRefreshTimer, &QTimer::timeout, this, &RenderGraphProviderLibraryWindow::Refresh);
    connect(&mJob, &RenderGraphJob::Finished, this, &RenderGraphProviderLibraryWindow::acceptInventory);
    connect(mFilter, &QLineEdit::textChanged, this, &RenderGraphProviderLibraryWindow::applyFilter);
    connect(mCallerChoice, &QComboBox::currentIndexChanged, this, [this]() {
        const QueryProviderCaller* callerOrNull = currentCallerOrNull();
        if (callerOrNull != nullptr)
        {
            mWantedCaller = callerOrNull->Node;
        }
        report({});
        populateRows();
    });
    connect(mTree, &QTreeWidget::currentItemChanged, this, [this]() {
        report({});
        updateCurrent();
    });
    connect(mTree, &QTreeWidget::itemDoubleClicked, this, [this]() { static_cast<void>(BindCurrent()); });
    // Item views on macOS do not report Return as an activation, and some themes activate on a single click.
    mTree->installEventFilter(this);
    connect(mBind, &QPushButton::clicked, this, [this]() { static_cast<void>(BindCurrent()); });
    connect(mCreateDraft, &QPushButton::clicked, this, [this]() { static_cast<void>(PromptProjectDraft()); });
    connect(mSetDefault, &QPushButton::clicked, this, [this]() { static_cast<void>(PromptSlotDefault()); });
    connect(mOpenSource, &QPushButton::clicked, this, [this]() { static_cast<void>(OpenCurrentSource()); });
    connect(mShowCaller, &QPushButton::clicked, this, [this]() { static_cast<void>(ShowCaller()); });
    connect(mCopyId, &QPushButton::clicked, this, [this]() { static_cast<void>(CopyCurrentId()); });
    connect(refresh, &QPushButton::clicked, this, &RenderGraphProviderLibraryWindow::Refresh);
    populateRows();
}

RenderGraphProviderLibraryWindow::~RenderGraphProviderLibraryWindow()
{
    // The job may report its cancellation while the members it would update are being destroyed.
    disconnect(&mJob, nullptr, this, nullptr);
    mJob.Cancel();
}

void RenderGraphProviderLibraryWindow::Attach(RenderGraphProviderLibraryHost& inoutHost, QObject& inoutHostLifetime)
{
    mHostOrNull = &inoutHost;
    mHostLifetime = &inoutHostLifetime;
}

RenderGraphProviderLibraryHost* RenderGraphProviderLibraryWindow::hostOrNull() const
{
    return mHostLifetime.isNull() == true ? nullptr : mHostOrNull;
}

void RenderGraphProviderLibraryWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    RenderGraphProviderLibraryHost* host = hostOrNull();
    if (host != nullptr && mWantedCaller.Node.isEmpty() == true)
    {
        mWantedCaller = host->GetProviderCaller();
    }
    RefreshPreviewState();
    if (IsCurrent() == false && mJob.IsActive() == false)
    {
        mRefreshTimer.start(0);
    }
}

void RenderGraphProviderLibraryWindow::SetCaller(const RenderGraphNodeSelection& caller)
{
    mWantedCaller = caller;
    populateCallers();
    populateRows();
}

bool RenderGraphProviderLibraryWindow::IsCurrent() const
{
    const RenderGraphProviderLibraryHost* host = hostOrNull();
    return host != nullptr && mHasInventory == true && mJob.IsActive() == false &&
           mInventoryRevision == host->GetProviderDraftRevision();
}

QString RenderGraphProviderLibraryWindow::GetStatus() const
{
    return mStatus->text();
}

void RenderGraphProviderLibraryWindow::MarkDraftChanged()
{
    updateCurrent();
    if (isVisible() == true && IsCurrent() == false)
    {
        mRefreshTimer.start(REFRESH_DELAY_MILLISECONDS);
    }
}

void RenderGraphProviderLibraryWindow::RefreshPreviewState()
{
    const RenderGraphProviderLibraryHost* host = hostOrNull();
    mPreview->setText(host == nullptr ? QString() : host->DescribeProviderPreview());
    mPreview->setVisible(mPreview->text().isEmpty() == false);
}

void RenderGraphProviderLibraryWindow::Refresh()
{
    mRefreshTimer.stop();
    RenderGraphProviderLibraryHost* host = hostOrNull();
    if (host == nullptr)
    {
        report(QStringLiteral("The render graph closed. Open it in the Renderer, then Refresh."));
        return;
    }
    if (mJob.IsActive() == true)
    {
        // The cancelled read is still exiting; acceptInventory starts this one after it.
        mShouldRestart = true;
        mJob.Cancel();
        return;
    }
    RenderGraphJobRequest request;
    QString reason;
    const QString directory =
        QDir::temp().filePath(QStringLiteral("ludus-providers-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (host->CaptureProviderRequest(directory, request, reason) == false)
    {
        report(reason);
        updateCurrent();
        Q_EMIT InventoryChanged();
        return;
    }
    request.Request = ++mNextRequest;
    if (mJob.Start(host->GetProviderTooling(), request) == false)
    {
        report(QStringLiteral("The render-graph tool is unavailable. Repair project setup, then Refresh."));
        updateCurrent();
        Q_EMIT InventoryChanged();
        return;
    }
    updateCurrent();
}

void RenderGraphProviderLibraryWindow::acceptInventory(const RenderGraphJobResult& result)
{
    if (mShouldRestart == true)
    {
        mShouldRestart = false;
        // Finished is emitted while the job still ends; start the replacement from a clean stack.
        mRefreshTimer.start(0);
        return;
    }
    if (result.IsSuccessful == false)
    {
        report(result.IsCancelled == true
                   ? QStringLiteral("Reading the providers was cancelled. Choose Refresh to read them again.")
                   : QStringLiteral("The providers could not be read: %1 Repair the draft or project setup, then "
                                    "Refresh.")
                         .arg(result.Message));
        updateCurrent();
        Q_EMIT InventoryChanged();
        return;
    }
    mInventory = result.Payload.value(QStringLiteral("provider_library")).toObject();
    mInventoryRevision = result.Request.Revision;
    mHasInventory = true;
    populateCallers();
    populateRows();
    RefreshPreviewState();
    if (IsCurrent() == false)
    {
        MarkDraftChanged();
    }
    else
    {
        revealPendingSource();
    }
    Q_EMIT InventoryChanged();
}

void RenderGraphProviderLibraryWindow::populateCallers()
{
    const QSignalBlocker blocker(mCallerChoice);
    mCallers = ListQueryProviderCallers(mInventory);
    mCallerChoice->clear();
    int32 current = -1;
    for (int32 index = 0; index < mCallers.size(); ++index)
    {
        const QueryProviderCaller& caller = mCallers.at(index);
        mCallerChoice->addItem(caller.Label);
        mCallerChoice->setItemData(index, caller.Label, Qt::ToolTipRole);
        if (caller.Node.File == mWantedCaller.File && caller.Node.Configuration == mWantedCaller.Configuration &&
            caller.Node.Node == mWantedCaller.Node)
        {
            current = index;
        }
    }
    // Without a selected pass, offer the first one that can bind.
    for (int32 index = 0; index < mCallers.size() && current < 0 && mWantedCaller.Node.isEmpty() == true; ++index)
    {
        current = mCallers.at(index).IsBindable == true ? index : -1;
    }
    mCallerChoice->setCurrentIndex(current);
}

void RenderGraphProviderLibraryWindow::populateRows()
{
    const QueryProviderRow* selectedOrNull = currentRowOrNull();
    const QString selectedId = selectedOrNull == nullptr ? QString() : selectedOrNull->Id;
    const QString selectedSlot = selectedOrNull == nullptr ? QString() : selectedOrNull->Slot;
    const QueryProviderCaller* callerOrNull = currentCallerOrNull();
    {
        const QSignalBlocker blocker(mTree);
        mTree->clear();
        mRows = ListQueryProviderRows(mInventory, callerOrNull);
        QTreeWidgetItem* compatible = new QTreeWidgetItem(mTree, {QStringLiteral("Compatible")});
        QTreeWidgetItem* rejected = new QTreeWidgetItem(mTree, {QStringLiteral("Not compatible")});
        for (QTreeWidgetItem* group : {compatible, rejected})
        {
            group->setData(ID_COLUMN, ROW_ROLE, -1);
            group->setExpanded(true);
        }
        for (int32 index = 0; index < mRows.size(); ++index)
        {
            const QueryProviderRow& row = mRows.at(index);
            QTreeWidgetItem* item = new QTreeWidgetItem(
                row.IsCompatible == true ? compatible : rejected,
                {row.Id,
                 row.IsReadOnly == true ? row.Package + QStringLiteral(" (SDK, read-only)") : row.Package,
                 QStringLiteral("%1 · %2").arg(DescribeQueryProviderState(row), row.Slot),
                 DescribeQueryProviderEvidence(row)});
            item->setData(ID_COLUMN, ROW_ROLE, index);
            for (int32 column = 0; column < COLUMN_COUNT; ++column)
            {
                item->setToolTip(column, item->text(column));
            }
        }
        rejected->setHidden(rejected->childCount() == 0);
        mTree->resizeColumnToContents(ID_COLUMN);
        mTree->resizeColumnToContents(PACKAGE_COLUMN);
        mTree->resizeColumnToContents(STATE_COLUMN);
    }
    applyFilter();
    if (SelectProvider(selectedId, selectedSlot) == false)
    {
        // Start on what the pass binds, or the first compatible choice, so Enter and the arrow keys work at once.
        int32 initial = mRows.isEmpty() == true ? -1 : 0;
        for (int32 index = 0; index < mRows.size(); ++index)
        {
            initial = mRows.at(index).IsBound == true ? index : initial;
        }
        if (initial >= 0)
        {
            static_cast<void>(SelectProvider(mRows.at(initial).Id, mRows.at(initial).Slot));
        }
    }
    updateCurrent();
}

void RenderGraphProviderLibraryWindow::applyFilter()
{
    const QString filter = mFilter->text().trimmed();
    bool hasMatch = false;
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        const int32 index = (*item)->data(ID_COLUMN, ROW_ROLE).toInt();
        if (index < 0 || index >= mRows.size())
        {
            continue;
        }
        const bool isMatch = filter.isEmpty() == true ||
                             DescribeQueryProvider(mRows.at(index)).contains(filter, Qt::CaseInsensitive) == true;
        hasMatch = hasMatch == true || isMatch == true;
        (*item)->setHidden(isMatch == false);
    }
    // The group rows stay, so the notice alone says that the search matched nothing. Without providers the summary
    // explains the empty list.
    mNoMatches->SetResult(filter, mRows.isEmpty() == true || hasMatch == true);
}

bool RenderGraphProviderLibraryWindow::SelectProvider(const QString& id, const QString& slot)
{
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        const int32 index = (*item)->data(ID_COLUMN, ROW_ROLE).toInt();
        if (index >= 0 && index < mRows.size() && (*item)->isHidden() == false && mRows.at(index).Id == id &&
            (slot.isEmpty() == true || mRows.at(index).Slot == slot))
        {
            mTree->setCurrentItem(*item);
            mTree->scrollToItem(*item);
            return true;
        }
    }
    return false;
}

bool RenderGraphProviderLibraryWindow::RevealSource(const QString& file)
{
    if (hostOrNull() == nullptr)
    {
        return false;
    }
    mPendingSource = file;
    mFilter->clear();
    Q_EMIT RevealRequested();
    if (IsCurrent() == true)
    {
        revealPendingSource();
    }
    else if (mJob.IsActive() == false)
    {
        Refresh();
    }
    return true;
}

void RenderGraphProviderLibraryWindow::revealPendingSource()
{
    if (mPendingSource.isEmpty() == true)
    {
        return;
    }
    const QString file = mPendingSource;
    mPendingSource.clear();
    for (const QueryProviderRow& row : mRows)
    {
        if (row.Implementation.value(QStringLiteral("source")).toString() == file)
        {
            static_cast<void>(SelectProvider(row.Id, row.Slot));
            return;
        }
    }
    report(
        QStringLiteral("%1 declares no query provider. Create Project Draft copies one into the package.").arg(file));
}

const QueryProviderRow* RenderGraphProviderLibraryWindow::currentRowOrNull() const
{
    const QTreeWidgetItem* itemOrNull = mTree->currentItem();
    const int32 index = itemOrNull == nullptr ? -1 : itemOrNull->data(ID_COLUMN, ROW_ROLE).toInt();
    return index < 0 || index >= mRows.size() ? nullptr : &mRows.at(index);
}

const QueryProviderCaller* RenderGraphProviderLibraryWindow::currentCallerOrNull() const
{
    const int32 index = mCallerChoice->currentIndex();
    return index < 0 || index >= mCallers.size() ? nullptr : &mCallers.at(index);
}

bool RenderGraphProviderLibraryWindow::canEdit(QString& outReason) const
{
    if (hostOrNull() == nullptr)
    {
        outReason = QStringLiteral("The render graph closed. Open it in the Renderer, then Refresh.");
        return false;
    }
    if (IsCurrent() == false)
    {
        outReason = QStringLiteral("The draft changed after these providers were read. Wait for the new list, or "
                                   "choose Refresh.");
        return false;
    }
    if (currentRowOrNull() == nullptr)
    {
        outReason = QStringLiteral("Select a provider first.");
        return false;
    }
    return true;
}

void RenderGraphProviderLibraryWindow::updateCurrent()
{
    const QueryProviderRow* rowOrNull = currentRowOrNull();
    const QueryProviderCaller* callerOrNull = currentCallerOrNull();
    QString reason;
    const bool isEditable = canEdit(reason);
    const bool canBind = isEditable == true && rowOrNull->IsCompatible == true && callerOrNull != nullptr &&
                         callerOrNull->IsBindable == true && rowOrNull->IsBound == false;
    mBind->setEnabled(canBind == true && rowOrNull->IsCollection == false);
    mCreateDraft->setEnabled(isEditable == true && rowOrNull->IsOperation == false && rowOrNull->IsCollection == false);
    mSetDefault->setEnabled(isEditable == true && rowOrNull->IsCompatible == true && rowOrNull->IsDeclared == true &&
                            rowOrNull->IsDefault == false);
    mOpenSource->setEnabled(rowOrNull != nullptr && rowOrNull->IsCollection == false);
    mCopyId->setEnabled(rowOrNull != nullptr);
    mShowCaller->setEnabled(callerOrNull != nullptr);
    const QString details = rowOrNull == nullptr ? QString() : DescribeQueryProvider(*rowOrNull);
    if (mDetails->toPlainText() != details)
    {
        mDetails->setPlainText(details);
    }
    QStringList summary;
    if (mJob.IsActive() == true)
    {
        summary.append(QStringLiteral("Reading providers and checking their sources…"));
    }
    else if (mHasInventory == true && IsCurrent() == false)
    {
        summary.append(QStringLiteral("The draft changed after this list was read. Bind is available after Refresh."));
    }
    if (mHasInventory == false)
    {
        summary.append(QStringLiteral("Open a render graph, then Refresh to list the providers a ray pass can bind."));
    }
    else
    {
        const QJsonObject sdk = mInventory.value(QStringLiteral("sdk")).toObject();
        if (sdk.value(QStringLiteral("is_available")).toBool() == false)
        {
            summary.append(sdk.value(QStringLiteral("message")).toString());
        }
        for (const QJsonValueConstRef diagnostic : mInventory.value(QStringLiteral("diagnostics")).toArray())
        {
            summary.append(diagnostic.toObject().value(QStringLiteral("message")).toString());
        }
        if (mCallers.isEmpty() == true)
        {
            summary.append(QStringLiteral("The package has no scene ray pass. Add a ray pipeline or a compute pipeline "
                                          "with Scene and View inputs on the canvas."));
        }
        else if (callerOrNull == nullptr)
        {
            summary.append(QStringLiteral("Choose a pass above."));
        }
        else
        {
            summary.append(callerOrNull->Failure);
            summary.append(callerOrNull->Message);
        }
    }
    summary.removeAll(QString());
    mSummary->setText(summary.join(QLatin1Char('\n')));
    mSummary->setVisible(summary.isEmpty() == false);
}

void RenderGraphProviderLibraryWindow::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->setVisible(message.isEmpty() == false);
}

bool RenderGraphProviderLibraryWindow::reportEdit(bool isApplied, const QString& reason, const QString& success)
{
    report(isApplied == true ? success : reason);
    if (isApplied == true)
    {
        Q_EMIT EditApplied();
    }
    return isApplied;
}

bool RenderGraphProviderLibraryWindow::confirmBinding(QWidget& inoutParent,
                                                      const QueryProviderCaller& caller,
                                                      const QueryProviderChoice& choice,
                                                      bool& outShouldRemove)
{
    if (choice.Operation.isEmpty() == false)
    {
        outShouldRemove = false;
        QueryProviderRow row;
        row.Implementation = choice.Operation;
        const QString domain = choice.Operation.value(QStringLiteral("class")).toString();
        const QString scope = domain.isEmpty() == true ? QStringLiteral("all classes")
                                                       : choice.Operation.value(QStringLiteral("role")).toString() +
                                                             QLatin1Char('/') + domain;
        return ConfirmSharedChange(
            inoutParent,
            QStringLiteral("renderGraphProviderBindConfirmation"),
            QStringLiteral(
                "Bind %1 in manifest program %2 for %3 in every call below? One Undo restores the previous choice.")
                .arg(choice.Operation.value(QStringLiteral("id")).toString(),
                     choice.Operation.value(QStringLiteral("program")).toString(),
                     scope),
            ListQueryProviderUses(row),
            QStringLiteral("Bind all"));
    }
    const QStringList removals = hostOrNull()->ListProviderRemovals(caller.Node, choice);
    outShouldRemove = removals.isEmpty() == false;
    QStringList details;
    if (caller.Uses.size() > 1)
    {
        details.append(QStringLiteral("%1 passes share this node and change together:").arg(caller.Uses.size()));
        details += caller.Uses;
    }
    if (removals.isEmpty() == false)
    {
        details.append(QStringLiteral("These public options select another traversal and are removed:"));
        details += removals;
    }
    if (details.isEmpty() == true)
    {
        return true;
    }
    return ConfirmSharedChange(inoutParent,
                               QStringLiteral("renderGraphProviderBindConfirmation"),
                               QStringLiteral("Bind %1 / %2 / %3 to slot %4? One Undo restores everything.")
                                   .arg(caller.Node.File, caller.Node.Configuration, caller.Node.Node, choice.SlotId),
                               details,
                               removals.isEmpty() == true ? QStringLiteral("Bind all")
                                                          : QStringLiteral("Remove and bind"));
}

bool RenderGraphProviderLibraryWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mTree && event->type() == QEvent::KeyPress)
    {
        const QKeyEvent* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            (key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier)
        {
            static_cast<void>(BindCurrent());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool RenderGraphProviderLibraryWindow::BindCurrent()
{
    QString reason;
    if (canEdit(reason) == false)
    {
        report(reason);
        return false;
    }
    const QueryProviderRow row = *currentRowOrNull();
    const QueryProviderCaller* callerOrNull = currentCallerOrNull();
    if (callerOrNull == nullptr || callerOrNull->IsBindable == false)
    {
        report(callerOrNull == nullptr ? QStringLiteral("Choose the pass to bind above.") : callerOrNull->Message);
        return false;
    }
    if (row.IsCollection == true || row.IsBound == true)
    {
        report(row.IsCollection == true ? QStringLiteral("Edit the collection in the package manifest and rebuild.")
                                        : QStringLiteral("The draft already uses this provider."));
        return false;
    }
    if (row.IsCompatible == false)
    {
        report(QStringLiteral("%1 is not compatible at %2: %3")
                   .arg(row.Id,
                        row.Compatibility.value(QStringLiteral("path")).toString(),
                        row.Compatibility.value(QStringLiteral("message")).toString()));
        return false;
    }
    const RenderGraphNodeSelection caller = callerOrNull->Node;
    QueryProviderChoice choice = MakeQueryProviderChoice(mInventory, row);
    if (confirmBinding(*this, QueryProviderCaller(*callerOrNull), choice, choice.ShouldRemoveOptions) == false)
    {
        report(QStringLiteral("Cancelled. The draft is unchanged."));
        return false;
    }
    if (canEdit(reason) == false)
    {
        report(reason);
        return false;
    }
    const bool isApplied = hostOrNull()->BindProvider(caller, choice, reason);
    return reportEdit(isApplied,
                      reason,
                      QStringLiteral("Bound %1 / %2 to %3. Undo restores the previous choice; Save publishes it.")
                          .arg(caller.Configuration, caller.Node, row.Id));
}

bool RenderGraphProviderLibraryWindow::PromptProjectDraft()
{
    QString reason;
    if (canEdit(reason) == false)
    {
        report(reason);
        return false;
    }
    const QueryProviderRow row = *currentRowOrNull();
    if (row.IsOperation == true || row.IsCollection == true)
    {
        report(QStringLiteral("Select a traversal provider to change a slot."));
        return false;
    }
    const QueryProviderCaller* callerOrNull = currentCallerOrNull();
    const bool canBind = callerOrNull != nullptr && callerOrNull->IsBindable == true;
    const QueryProviderCaller bound = canBind == true ? *callerOrNull : QueryProviderCaller{};
    const RenderGraphNodeSelection caller = bound.Node;
    RenderGraphProviderLibraryHost& host = *hostOrNull();
    QueryProviderDraft draft =
        MakeQueryProviderDraft(mInventory,
                               row,
                               host.GetProviderSource(row.Implementation.value(QStringLiteral("source")).toString()),
                               host.GetProviderPackageFiles());
    if (draft.ExampleText.isEmpty() == true)
    {
        report(QStringLiteral("%1 has no readable source to copy. Repair its source path in the manifest, or install "
                              "the SDK that owns it.")
                   .arg(row.Id));
        return false;
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("renderGraphProviderDraftDialog"));
    dialog.setWindowTitle(QStringLiteral("Create Project Provider"));
    QFormLayout fields(&dialog);
    QLabel* example = new QLabel(row.Id, &dialog);
    example->setTextFormat(Qt::PlainText);
    fields.addRow(QStringLiteral("Copy of"), example);
    QLineEdit* provider = new QLineEdit(draft.Provider, &dialog);
    provider->setObjectName(QStringLiteral("renderGraphProviderDraftId"));
    fields.addRow(QStringLiteral("&Provider ID"), provider);
    QLineEdit* type = new QLineEdit(draft.Type, &dialog);
    type->setObjectName(QStringLiteral("renderGraphProviderDraftType"));
    fields.addRow(QStringLiteral("&Struct type"), type);
    QLineEdit* source = new QLineEdit(draft.Source, &dialog);
    source->setObjectName(QStringLiteral("renderGraphProviderDraftSource"));
    fields.addRow(QStringLiteral("&New file"), source);
    QCheckBox* bind =
        new QCheckBox(canBind == true ? QStringLiteral("&Bind %1 / %2").arg(caller.Configuration, caller.Node)
                                      : QStringLiteral("Bind a pass (choose a compute ray pass first)"),
                      &dialog);
    bind->setObjectName(QStringLiteral("renderGraphProviderDraftBind"));
    bind->setChecked(canBind);
    bind->setEnabled(canBind);
    fields.addRow(bind);
    QLabel* problem = new QLabel(&dialog);
    problem->setObjectName(QStringLiteral("renderGraphProviderDraftError"));
    problem->setTextFormat(Qt::PlainText);
    problem->setWordWrap(true);
    fields.addRow(problem);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    QPushButton* create = buttons->addButton(QStringLiteral("Create"), QDialogButtonBox::AcceptRole);
    create->setObjectName(QStringLiteral("renderGraphProviderDraftCreate"));
    create->setDefault(true);
    fields.addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(create, &QPushButton::clicked, &dialog, [&]() {
        draft.Provider = provider->text().trimmed();
        draft.Type = type->text().trimmed();
        draft.Source = source->text().trimmed();
        draft.ShouldRemoveOptions = false;
        if (bind->isChecked() == true)
        {
            QueryProviderChoice choice;
            choice.SlotId = draft.SlotId;
            choice.Declaration.insert(QStringLiteral("id"), draft.Provider);
            if (confirmBinding(dialog, bound, choice, draft.ShouldRemoveOptions) == false)
            {
                problem->setText(QStringLiteral("Cancelled. The draft is unchanged."));
                return;
            }
        }
        QString error;
        // A refused draft keeps the dialog and its fields, with the repair next to them.
        if (host.CreateProviderDraft(draft, bind->isChecked() == true ? caller : RenderGraphNodeSelection{}, error) ==
            false)
        {
            problem->setText(error);
            return;
        }
        dialog.accept();
    });
    provider->selectAll();
    provider->setFocus();
    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }
    return reportEdit(
        true,
        {},
        QStringLiteral("Created %1 in %2. Undo removes it; Open Source edits it.").arg(draft.Provider, draft.Source));
}

bool RenderGraphProviderLibraryWindow::PromptSlotDefault()
{
    QString reason;
    if (canEdit(reason) == false)
    {
        report(reason);
        return false;
    }
    const QueryProviderRow row = *currentRowOrNull();
    if (row.IsOperation == true || row.IsCollection == true)
    {
        report(QStringLiteral("Select a traversal provider to change a slot."));
        return false;
    }
    const QStringList uses = ListQuerySlotDefaultUses(mInventory, row.Slot);
    if (ConfirmSharedChange(*this,
                            QStringLiteral("renderGraphProviderDefaultConfirmation"),
                            uses.isEmpty() == true
                                ? QStringLiteral("Make %1 the default of slot %2? No pass uses the default now.")
                                      .arg(row.Provider, row.Slot)
                                : QStringLiteral("Make %1 the default of slot %2? These %3 pass(es) name no provider, "
                                                 "so they change:")
                                      .arg(row.Provider, row.Slot)
                                      .arg(uses.size()),
                            uses,
                            QStringLiteral("Set default")) == false)
    {
        report(QStringLiteral("Cancelled. The draft is unchanged."));
        return false;
    }
    const bool isApplied = hostOrNull()->SetProviderDefault(row.Slot, row.Provider, reason);
    return reportEdit(isApplied,
                      reason,
                      QStringLiteral("%1 is the default of slot %2. Undo restores the previous default.")
                          .arg(row.Provider, row.Slot));
}

bool RenderGraphProviderLibraryWindow::OpenCurrentSource()
{
    const QueryProviderRow* rowOrNull = currentRowOrNull();
    RenderGraphProviderLibraryHost* host = hostOrNull();
    if (rowOrNull == nullptr || host == nullptr)
    {
        report(host == nullptr ? QStringLiteral("The render graph closed. Open it in the Renderer, then Refresh.")
                               : QStringLiteral("Select a provider first."));
        return false;
    }
    const QueryProviderRow row = *rowOrNull;
    if (row.IsReadOnly == true)
    {
        const QString text = row.Implementation.value(QStringLiteral("text")).toString();
        if (text.isEmpty() == true)
        {
            report(QStringLiteral("The selected SDK does not install %1. Install a matching SDK, then Refresh.")
                       .arg(row.Id));
            return false;
        }
        QDialog dialog(this);
        dialog.setObjectName(QStringLiteral("renderGraphProviderSourceDialog"));
        dialog.setWindowTitle(QStringLiteral("%1 (SDK, read-only)").arg(row.Id));
        QVBoxLayout layout(&dialog);
        QPlainTextEdit* view = new QPlainTextEdit(text, &dialog);
        view->setObjectName(QStringLiteral("renderGraphProviderSourceText"));
        view->setReadOnly(true);
        view->setLineWrapMode(QPlainTextEdit::NoWrap);
        view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout.addWidget(view);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout.addWidget(buttons);
        dialog.resize(SOURCE_VIEW_WIDTH, SOURCE_VIEW_HEIGHT);
        static_cast<void>(dialog.exec());
        return true;
    }
    const QStringList uses =
        row.IsOperation == true ? ListOperationSourceUses(mInventory, row) : ListQueryProviderUses(row);
    const QString question = row.IsOperation == true
                                 ? QStringLiteral("Editing %1 changes every program using this header. To isolate a "
                                                  "caller, assign a separate provider source in the manifest.")
                                       .arg(row.Implementation.value(QStringLiteral("source")).toString())
                                 : QStringLiteral("%1 pass(es) share %2, so an edit changes all of them. To change one "
                                                  "pass, cancel and choose Create Project Draft.")
                                       .arg(uses.size())
                                       .arg(row.Id);
    if (uses.size() > 1 && ConfirmSharedChange(*this,
                                               QStringLiteral("renderGraphProviderSharedConfirmation"),
                                               question,
                                               uses,
                                               QStringLiteral("Edit shared source")) == false)
    {
        report(QStringLiteral("Cancelled. The shared source was not opened."));
        return false;
    }
    QString reason;
    const bool isOpened =
        host->OpenProviderSource(row.Implementation.value(QStringLiteral("source")).toString(), reason);
    report(reason);
    if (isOpened == true)
    {
        Q_EMIT NavigationStarted();
    }
    return isOpened;
}

bool RenderGraphProviderLibraryWindow::ShowCaller()
{
    const QueryProviderCaller* callerOrNull = currentCallerOrNull();
    RenderGraphProviderLibraryHost* host = hostOrNull();
    if (callerOrNull == nullptr || host == nullptr)
    {
        report(QStringLiteral("Choose a pass of an open render graph first."));
        return false;
    }
    QString reason;
    const bool isShown = host->ShowProviderCaller(callerOrNull->Node, reason);
    report(reason);
    if (isShown == true)
    {
        Q_EMIT NavigationStarted();
    }
    return isShown;
}

bool RenderGraphProviderLibraryWindow::CopyCurrentId()
{
    const QueryProviderRow* rowOrNull = currentRowOrNull();
    if (rowOrNull == nullptr)
    {
        report(QStringLiteral("Select a provider first."));
        return false;
    }
    QApplication::clipboard()->setText(rowOrNull->Id);
    report(QStringLiteral("Copied %1.").arg(rowOrNull->Id));
    return true;
}
} // namespace ludus::editor
