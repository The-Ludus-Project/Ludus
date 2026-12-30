#include "design_tokens.h"
#include "internal/action_strip.h"
#include "internal/chip_strip.h"
#include "internal/content_browser.h"
#include "internal/editor_files.h"
#include "internal/editor_icons.h"
#include "internal/item_selection.h"
#include "internal/state_view.h"

#include <QAbstractItemView>
#include <QAccessible>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

#include <utility>

#if !defined(Q_OS_WASM)
#    include <QFileSystemWatcher>
#endif

namespace ludus::editor
{
namespace
{
/// Height of the per-row import progress bar drawn under the status text.
constexpr int ROW_PROGRESS_HEIGHT = 3;
/// Steps of the overall progress bar.
constexpr int PROGRESS_STEPS = 1000;
/// Quiet period after a catalog folder changes before the list refreshes, so one import's several writes refresh once.
constexpr int WATCH_DELAY_MILLISECONDS = 250;
/// Fewest list rows a short dock should keep; the action row never takes this space.
constexpr int CONTENT_LIST_MINIMUM_ROWS = 6;
/// Rows the list keeps while a problem is shown, so a narrow dock gives the problem the height its wrapped text
/// needs instead of squeezing it.
constexpr int CONTENT_PROBLEM_LIST_MINIMUM_ROWS = 1;
#if !defined(Q_OS_WASM)
/// Poll interval of the cooked-output watch; the browser editor has no file watcher.
constexpr int COOKED_WATCH_INTERVAL_MILLISECONDS = 100;
#endif

[[nodiscard]] QString GetStageText(ContentImportStage stage)
{
    switch (stage)
    {
        case ContentImportStage::Waiting:
            return QStringLiteral("Waiting");
        case ContentImportStage::Reading:
            return QStringLiteral("Reading source");
        case ContentImportStage::Validating:
            return QStringLiteral("Validating dependencies");
        case ContentImportStage::Checking:
            return QStringLiteral("Checking for changes");
        case ContentImportStage::Publishing:
            return QStringLiteral("Publishing");
    }
    return {};
}

/// Draws the status text and, while a row imports, a thin progress bar along the bottom of its cell.
class ContentStatusDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        // A status reads from its start ("Failed: Source decoding…"); the tooltip carries the whole reason.
        option->textElideMode = Qt::ElideRight;
    }

public:
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        const double progress = index.data(CONTENT_PROGRESS_ROLE).toDouble();
        if (progress < 0.0)
        {
            return;
        }
        const QRect track(option.rect.left() + design::SPACING_EXTRA_SMALL,
                          option.rect.bottom() - ROW_PROGRESS_HEIGHT - design::SPACING_EXTRA_SMALL / 2,
                          option.rect.width() - 2 * design::SPACING_EXTRA_SMALL,
                          ROW_PROGRESS_HEIGHT);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.color(QPalette::Mid));
        painter->drawRoundedRect(track, ROW_PROGRESS_HEIGHT * 0.5, ROW_PROGRESS_HEIGHT * 0.5);
        QRect filled = track;
        filled.setWidth(qRound(track.width() * qBound(0.0, progress, 1.0)));
        painter->setBrush(option.palette.color(QPalette::Link));
        painter->drawRoundedRect(filled, ROW_PROGRESS_HEIGHT * 0.5, ROW_PROGRESS_HEIGHT * 0.5);
        painter->restore();
    }
};

/// Marks a failed import on the Name cell while the dock is too narrow to show the Status column.
class ContentNameDelegate final : public QStyledItemDelegate
{
public:
    explicit ContentNameDelegate(QTableView* table) : QStyledItemDelegate(table), mTable(table) {}

protected:
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        const bool isStatusHidden = mTable->isColumnHidden(static_cast<int>(ContentColumn::Status));
        if (isStatusHidden == true && index.data(CONTENT_FAILED_ROLE).toBool() == true)
        {
            option->icon = GetEditorIcon(EditorIcon::Error);
        }
    }

private:
    const QTableView* mTable;
};
} // namespace

ContentWorkspace::ContentWorkspace(QWidget* parentOrNull, const foundation::filesystem::WatchConfig& cookedWatchConfig)
    : QWidget(parentOrNull), mCookedWatchTimer(this), mCookedWatch(cookedWatchConfig)
{
    setObjectName(QStringLiteral("contentWorkspace"));
    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(design::SPACING_SMALL);
    Search_ = new QLineEdit(this);
    Search_->setObjectName(QStringLiteral("contentSearch"));
    Search_->setAccessibleName(QStringLiteral("Search content by name, type or path"));
    Search_->setPlaceholderText(QStringLiteral("Search by name or type"));
    const QString searchHelp = QStringLiteral(
        "To find cooked assets that directly use a resource, enter uses: followed by its full, case-sensitive ID.");
    Search_->setToolTip(searchHelp);
    Search_->setAccessibleDescription(searchHelp);
    Search_->setClearButtonEnabled(true);
    layout->addWidget(Search_);
    // Type filter chips: none checked shows every type; each checked chip adds its category. Chips the dock's width
    // cannot hold move into the strip's More menu rather than being clipped ("Meshe…").
    ChipStrip* chips = new ChipStrip(this);
    chips->setObjectName(QStringLiteral("contentFilters"));
    for (foundation::usize index = 0; index < CONTENT_CATEGORY_COUNT; ++index)
    {
        const ContentCategory category = static_cast<ContentCategory>(index);
        QToolButton* chip = new QToolButton(this);
        chip->setObjectName(QStringLiteral("contentFilter") + GetContentCategoryName(category));
        chip->setCheckable(true);
        chip->setAutoRaise(true);
        chip->setProperty("visualRole", QStringLiteral("toggle"));
        chip->setAccessibleName(QStringLiteral("Show only ") + GetContentCategoryName(category).toLower());
        connect(chip, &QToolButton::toggled, this, [this]() { applyFilter(); });
        chips->AddChip(*chip);
        mChips.append(chip);
    }
    layout->addWidget(chips);
    Model_ = new ContentCatalogModel(this);
    mThumbnailsOrNull = new ContentThumbnailCache(this);
    Model_->SetThumbnailCache(mThumbnailsOrNull);
    mFilterOrNull = new ContentFilterProxyModel(this);
    mFilterOrNull->SetCatalogModel(Model_);
    Table_ = new QTableView(this);
    Table_->setObjectName(QStringLiteral("contentTable"));
    Table_->setAccessibleName(QStringLiteral("Project content resources"));
    Table_->setModel(mFilterOrNull);
    Table_->installEventFilter(this);
    Table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    ConfigureItemSelection(*Table_);
    Table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    Table_->setSortingEnabled(true);
    // One line per row keeps the list scannable and every row the same height; long IDs and paths lose their
    // middle, where catalog keys differ least, and the tooltip carries the full text.
    Table_->setWordWrap(false);
    Table_->setTextElideMode(Qt::ElideMiddle);
    Table_->sortByColumn(0, Qt::AscendingOrder);
    Table_->setIconSize(QSize(CONTENT_THUMBNAIL_SIZE, CONTENT_THUMBNAIL_SIZE));
    Table_->setContextMenuPolicy(Qt::CustomContextMenu);
    Table_->setItemDelegateForColumn(static_cast<int>(ContentColumn::Name), new ContentNameDelegate(Table_));
    Table_->setItemDelegateForColumn(static_cast<int>(ContentColumn::Status), new ContentStatusDelegate(Table_));
    // Fixed row heights let the view lay out thousands of rows without measuring them.
    Table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    Table_->verticalHeader()->setDefaultSectionSize(CONTENT_THUMBNAIL_SIZE + design::SPACING_EXTRA_SMALL);
    Table_->verticalHeader()->hide();
    Table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    Table_->horizontalHeader()->setStretchLastSection(true);
    // The columns that fit the dock are chosen whenever the viewport resizes, so a narrow dock shows Name alone
    // instead of scrolling sideways with a scrollbar under the last row.
    Table_->viewport()->installEventFilter(this);
    fitColumns();
    layout->addWidget(Table_, 1);
    mNoMatchesOrNull = new QLabel(this);
    mNoMatchesOrNull->setObjectName(QStringLiteral("contentNoMatches"));
    mNoMatchesOrNull->setWordWrap(true);
    mNoMatchesOrNull->setProperty("visualRole", QStringLiteral("secondary"));
    mNoMatchesOrNull->hide();
    layout->addWidget(mNoMatchesOrNull);
    // The checked chip may sit in the strip's More menu, so one button undoes the search and every chip.
    mShowAllOrNull = new QPushButton(QStringLiteral("Show all assets"), this);
    mShowAllOrNull->setObjectName(QStringLiteral("contentShowAll"));
    mShowAllOrNull->setProperty("density", QStringLiteral("compact"));
    mShowAllOrNull->setToolTip(QStringLiteral("Clear the search and turn off every type filter."));
    mShowAllOrNull->hide();
    connect(mShowAllOrNull, &QPushButton::clicked, this, [this]() {
        // The button hides once rows return, so hand the keyboard to the search field first.
        Search_->setFocus(Qt::OtherFocusReason);
        clearFilters();
    });
    layout->addWidget(mShowAllOrNull, 0, Qt::AlignLeft);
    // Overall import progress: which import of how many, its stage, and the bar for the whole batch.
    mProgressRowOrNull = new QWidget(this);
    mProgressRowOrNull->setObjectName(QStringLiteral("contentProgress"));
    QHBoxLayout* progressLayout = new QHBoxLayout(mProgressRowOrNull);
    progressLayout->setContentsMargins(0, 0, 0, 0);
    progressLayout->setSpacing(design::SPACING_SMALL);
    mProgressLabelOrNull = new QLabel(mProgressRowOrNull);
    mProgressLabelOrNull->setObjectName(QStringLiteral("contentProgressLabel"));
    mProgressBarOrNull = new QProgressBar(mProgressRowOrNull);
    mProgressBarOrNull->setObjectName(QStringLiteral("contentProgressBar"));
    mProgressBarOrNull->setRange(0, PROGRESS_STEPS);
    mProgressBarOrNull->setTextVisible(false);
    mProgressBarOrNull->setAccessibleName(QStringLiteral("Import progress"));
    progressLayout->addWidget(mProgressLabelOrNull, 1);
    progressLayout->addWidget(mProgressBarOrNull, 1);
    mProgressRowOrNull->hide();
    layout->addWidget(mProgressRowOrNull);
    // One compact row: actions that do not fit the width move into More, so a short dock
    // keeps the list instead of stacking a grid of buttons.
    mActionsOrNull = new ActionStrip(this);
    mActionsOrNull->setObjectName(QStringLiteral("contentActions"));
    layout->addWidget(mActionsOrNull);
    const auto button = [this](const QString& label, const char* name) {
        auto* value = new QPushButton(label, this);
        value->setObjectName(QString::fromLatin1(name));
        value->setProperty("density", QStringLiteral("compact"));
        mActionsOrNull->AddAction(*value);
        return value;
    };
    Refresh_ = button(QStringLiteral("Refresh"), "contentRefresh");
    Refresh_->setIcon(GetEditorIcon(EditorIcon::Refresh));
    Refresh_->setToolTip(QStringLiteral("Reload the project's cooked content catalog."));
    Import_ = button(QStringLiteral("Import audio…"), "contentImport");
#if defined(Q_OS_WASM)
    Import_->setToolTip(QStringLiteral("Import a WAV or FLAC audio source into the project."));
#else
    Import_->setToolTip(QStringLiteral("Import WAV, FLAC or 48 kHz stereo Ogg Vorbis (requires FFmpeg)."));
#endif
    Reimport_ = button(QStringLiteral("Reimport selected…"), "contentReimport");
    Reimport_->setToolTip(QStringLiteral("Reimport the selected audio source from its original file."));
    mFindUsersOrNull = button(QStringLiteral("Find direct users"), "contentFindUsers");
    mFindUsersOrNull->setToolTip(QStringLiteral("List cooked assets that directly use the selected resource's ID."));
    connect(mFindUsersOrNull, &QPushButton::clicked, this, [this]() {
        Search_->setText(CONTENT_USES_PREFIX + SelectedId());
        for (QToolButton* chip : mChips)
        {
            chip->setChecked(false);
        }
    });
    mFindWorldUsersOrNull = button(QStringLiteral("Find World users"), "contentFindWorldUsers");
    mFindWorldUsersOrNull->setToolTip(
        QStringLiteral("List the project Worlds, entities and fields that use the selected mesh, material or scene."));
    connect(mFindWorldUsersOrNull, &QPushButton::clicked, this, [this]() { Q_EMIT WorldUsersRequested(SelectedId()); });
    mRetryOrNull = button(QStringLiteral("Retry import"), "contentRetry");
    mRetryOrNull->setToolTip(QStringLiteral("Try the failed import again."));
    Cancel_ = button(QStringLiteral("Cancel operation"), "contentCancel");
    Cancel_->setIcon(GetEditorIcon(EditorIcon::Cancel));
    Cancel_->setToolTip(QStringLiteral("Cancel the import or catalog operation that is running."));
    mActionsOrNull->SetActionVisible(*mRetryOrNull, false);
    // A message that names a resource ID or a path wraps at the dock's width; a word too long for it is shortened in
    // the middle, with the whole message in the tooltip and in the problem's details.
    mStatusOrNull = new LongWordLabel(this);
    mStatusOrNull->SetFullText(QStringLiteral("Open a project to browse content/catalog.json."));
    mStatusOrNull->setObjectName(QStringLiteral("contentStatus"));
    mStatusOrNull->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mProblemOrNull = new StateView(this);
    mProblemOrNull->setObjectName(QStringLiteral("contentProblem"));
    mProblemOrNull->hide();
    connect(mProblemOrNull, &StateView::ActionTriggered, this, [this]() {
        if (mProblemImportId.isEmpty() == false)
        {
            (void)RetryImport(mProblemImportId);
            return;
        }
        Refresh();
    });
    // Centre the problem with stretches, not an alignment flag: an aligned item loses its height-for-width, which
    // clipped the wrapped sentence, cause and fix.
    QHBoxLayout* problemRow = new QHBoxLayout;
    problemRow->addStretch();
    problemRow->addWidget(mProblemOrNull, 1);
    problemRow->addStretch();
    layout->addLayout(problemRow);
    layout->addWidget(mStatusOrNull);
    applyProblemLayout();
    Jobs_ = new ContentJobs(this);
    connect(Jobs_, &ContentJobs::Completed, this, &ContentWorkspace::Accept);
    connect(Jobs_, &ContentJobs::ProgressChanged, this, [this]() { renderProgress(); });
    connect(Jobs_, &ContentJobs::BusyChanged, this, [this]() {
        if (Jobs_->Busy() == false && Closing_ == false && mImportQueue.isEmpty() == false)
        {
            startNextImport();
        }
        RenderActions();
        renderProgress();
        Q_EMIT BusyChanged();
        if (RefreshPending_ && Busy() == false && Closing_ == false)
        {
            RefreshPending_ = false;
            Refresh();
        }
    });
    connect(Search_, &QLineEdit::textChanged, this, [this]() { applyFilter(); });
    connect(Table_->selectionModel(), &QItemSelectionModel::currentChanged, this, [this](const QModelIndex& index) {
        if (Applying_ == false && index.isValid())
        {
            SelectedId_ = index.data(Qt::UserRole).toString();
        }
        RenderActions();
    });
    connect(Table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        if (Applying_ == true)
        {
            return;
        }
        mSelectedIds.clear();
        for (const QModelIndex& index : Table_->selectionModel()->selectedRows())
        {
            mSelectedIds.append(index.data(Qt::UserRole).toString());
        }
    });
    connect(Table_, &QTableView::activated, this, &ContentWorkspace::activateResource);
    connect(Table_, &QTableView::customContextMenuRequested, this, [this](const QPoint& position) {
        const QModelIndex index = Table_->indexAt(position);
        const QString id = index.data(Qt::UserRole).toString();
        if (id.isEmpty() == true || mFailedImports.contains(id) == false)
        {
            return;
        }
        QMenu menu(this);
        menu.addAction(getRetryLabel(id), this, [this, id]() { (void)RetryImport(id); });
        menu.addAction(QStringLiteral("Dismiss"), this, [this, id]() { DismissFailure(id); });
        menu.exec(Table_->viewport()->mapToGlobal(position));
    });
    connect(Refresh_, &QPushButton::clicked, this, &ContentWorkspace::Refresh);
    connect(Import_, &QPushButton::clicked, this, [this]() { ChooseImport(false); });
    connect(Reimport_, &QPushButton::clicked, this, [this]() { ChooseImport(true); });
    connect(mRetryOrNull, &QPushButton::clicked, this, [this]() { (void)RetryImport(SelectedId()); });
    connect(Cancel_, &QPushButton::clicked, this, &ContentWorkspace::Cancel);
    mWatchDelay.setSingleShot(true);
    mWatchDelay.setInterval(WATCH_DELAY_MILLISECONDS);
    connect(&mWatchDelay, &QTimer::timeout, this, [this]() {
        if (Busy() == true)
        {
            RefreshPending_ = true;
            return;
        }
        Refresh();
    });
#if !defined(Q_OS_WASM)
    // Audio keeps its directory watcher. Cooked assets have explicit registrations and overflow recovery.
    mCookedWatchTimer.setObjectName(QStringLiteral("cookedContentWatch"));
    mCookedWatchTimer.setInterval(COOKED_WATCH_INTERVAL_MILLISECONDS);
    connect(&mCookedWatchTimer, &QTimer::timeout, this, &ContentWorkspace::pollCookedContent);
    mWatcherOrNull = new QFileSystemWatcher(this);
    connect(mWatcherOrNull, &QFileSystemWatcher::directoryChanged, this, [this]() { mWatchDelay.start(); });
#endif
    applyFilter();
    RenderActions();
}
ContentWorkspace::~ContentWorkspace()
{
    // Disconnect before QWidget destroys models and focused child controls.
    for (auto* child : findChildren<QObject*>())
    {
        disconnect(child, nullptr, this, nullptr);
    }
    Shutdown();
}
void ContentWorkspace::SetProject(const QString& root, foundation::uint64 epoch, const QString& assetRoot)
{
    if (Root_ == root && Epoch_ == epoch && mAssetRoot == assetRoot)
    {
        return;
    }
    (void)Jobs_->Cancel();
    clearImports();
    Root_ = root;
    mAssetRoot = assetRoot;
    Epoch_ = epoch;
    ActiveOperation_ = 0;
    HasCatalog_ = false;
    SelectedId_.clear();
    mSelectedIds.clear();
    mCatalogRows.clear();
    Applying_ = true;
    Model_->SetRoot(assetRoot);
    Model_->SetRows({});
    mProblemOrNull->hide();
    Applying_ = false;
    watchCatalogs();
#if !defined(Q_OS_WASM)
    mCookedWatchTimer.stop();
    if (mCookedWatch.Reset(mAssetRoot) == true)
    {
        mCookedWatchClock.start();
        mCookedWatchTimer.start();
    }
#endif
    RefreshPending_ = Busy() && Root_.isEmpty() == false;
    if (Root_.isEmpty() == false && Busy() == false)
    {
        Refresh();
    }
    else if (Root_.isEmpty())
    {
        setStatus(QStringLiteral("Open a project to browse content/catalog.json."));
    }
    applyFilter();
    RenderActions();
}
ContentRequest ContentWorkspace::Request() const
{
    ContentRequest request;
    request.ProjectEpoch = Epoch_;
    request.Root = Root_;
    request.CheckCatalog = HasCatalog_;
    request.CatalogDigest = CatalogDigest_;
    request.AssetRoot = mAssetRoot;
    return request;
}
void ContentWorkspace::Refresh()
{
    if (Root_.isEmpty() == true || Busy() == true || Closing_ == true || mCookedWatch.NeedsRescan() == true ||
        NextOperation_ == ~foundation::uint64{0})
    {
        return;
    }
    auto request = Request();
    request.Operation = ++NextOperation_;
    ActiveOperation_ = request.Operation;
    setStatus(QStringLiteral("Reading content catalog…"));
    if (Jobs_->Start(request) == false)
    {
        setStatus(QStringLiteral("Content worker unavailable; retry Refresh."));
    }
}
bool ContentWorkspace::Import(const QString& file, const QString& id)
{
    // A direct import starts now or not at all; QueueImport waits behind the running work instead.
    if (Busy() == true)
    {
        return false;
    }
    return QueueImport(file, id);
}
bool ContentWorkspace::QueueImport(const QString& file, const QString& id)
{
    if (Root_.isEmpty() || Closing_ || id.isEmpty() || NextOperation_ == ~foundation::uint64{0})
    {
        return false;
    }
    for (const QueuedImport& queued : mImportQueue)
    {
        if (queued.Id == id)
        {
            return false;
        }
    }
    if (mHasActiveImport == true && mActiveImport.Id == id)
    {
        return false;
    }
    // The repair controls can disappear when a retry is queued. Keep keyboard navigation in the Content table.
    const QWidget* focusOrNull = window()->focusWidget();
    if (mProblemImportId == id && focusOrNull != nullptr &&
        (focusOrNull == mRetryOrNull || mProblemOrNull->isAncestorOf(focusOrNull) == true))
    {
        Table_->setFocus(Qt::OtherFocusReason);
    }
    mFailedImports.remove(id);
    mImportQueue.append({ .File = file, .Id = id });
    ++mBatchTotal;
    Model_->SetOperation(id, { .Phase = ContentOperationPhase::Queued, .Progress = 0.0, .Message = {} });
    applyRows();
    if (mProblemImportId == id)
    {
        hideProblem();
    }
    if (Jobs_->Busy() == false)
    {
        startNextImport();
    }
    RenderActions();
    renderProgress();
    Q_EMIT BusyChanged();
    return mHasActiveImport == true || mImportQueue.isEmpty() == false;
}
QString ContentWorkspace::getRetryLabel(const QString& id) const
{
    return mFailedImports.value(id).ShouldChooseReplacement == true ? QStringLiteral("Choose corrected file…")
                                                                    : QStringLiteral("Retry import");
}

bool ContentWorkspace::RetryImport(const QString& id)
{
    if (mFailedImports.contains(id) == false)
    {
        return false;
    }
    if (mFailedImports.value(id).ShouldChooseReplacement == true)
    {
        chooseImportFile(id);
        return true;
    }
    // Take the failure out first: QueueImport clears it anyway, and the file and ID must outlive that.
    const QueuedImport retry = mFailedImports.take(id);
    if (QueueImport(retry.File, retry.Id) == false)
    {
        mFailedImports.insert(id, retry);
        return false;
    }
    return true;
}
void ContentWorkspace::DismissFailure(const QString& id)
{
    if (mFailedImports.remove(id) == false)
    {
        return;
    }
    Model_->ClearOperation(id);
    if (mProblemImportId == id)
    {
        hideProblem();
    }
    applyRows();
    RenderActions();
}
void ContentWorkspace::startNextImport()
{
    if (mImportQueue.isEmpty() == true || Jobs_->Busy() == true || Closing_ == true)
    {
        return;
    }
    mActiveImport = mImportQueue.takeFirst();
    mHasActiveImport = true;
    auto request = Request();
    request.Operation = ++NextOperation_;
    request.File = mActiveImport.File;
    request.Id = mActiveImport.Id;
    ActiveOperation_ = request.Operation;
    Model_->SetOperation(mActiveImport.Id,
                         {
                             .Phase = ContentOperationPhase::Importing,
                             .Progress = 0.0,
                             .Message = GetStageText(ContentImportStage::Waiting),
                         });
    setStatus(QStringLiteral("Reading and validating source and saved dependencies…"));
    if (Jobs_->Start(request) == false)
    {
        ContentResult failed;
        failed.Request = std::move(request);
        failed.Status = content::Status::IoError;
        failed.Message = QStringLiteral("Content worker unavailable; retry the import.");
        Accept(failed);
        // No worker ran, so no completion will start the next import; continue the batch here.
        startNextImport();
    }
}
void ContentWorkspace::ChooseImport(bool reimport)
{
    const QString selected = reimport == true ? SelectedId() : QString();
    if (reimport == false || selected.isEmpty() == false)
    {
        chooseImportFile(selected);
    }
}

void ContentWorkspace::chooseImportFile(const QString& resourceId)
{
    if (Root_.isEmpty() || Closing_)
    {
        setStatus(QStringLiteral("Open a project, then retry Import."));
        return;
    }
    const auto identity = Epoch_;
    const QString root = Root_;
    const bool isReimport = resourceId.isEmpty() == false;
    const QWidget* focusOrNull = window()->focusWidget();
    const bool shouldRestoreRepairFocus =
        mProblemImportId == resourceId && focusOrNull != nullptr &&
        (focusOrNull == mRetryOrNull || mProblemOrNull->isAncestorOf(focusOrNull) == true);
    OpenEditorDocument(
        this,
        {
            .Title = isReimport == true ? QStringLiteral("Reimport source") : QStringLiteral("Import source"),
            .Directory = {},
#if defined(Q_OS_WASM)
            .Filter = QStringLiteral("Audio (*.wav *.flac)"),
#else
            .Filter = QStringLiteral("Audio (*.wav *.flac *.ogg)"),
#endif
            .ProjectFolder = false,
            .IsAudioSource = true,
        },
        [this, identity, root, resourceId, shouldRestoreRepairFocus](const QString& file) {
            if (identity != Epoch_ || root != Root_ || Closing_ == true)
            {
                return;
            }
            QString id = resourceId;
            if (id.isEmpty() == true)
            {
                bool isAccepted = false;
                id = QInputDialog::getText(this,
                                           QStringLiteral("Stable resource ID"),
                                           QStringLiteral("Lowercase resource ID (not a file path)"),
                                           QLineEdit::Normal,
                                           QStringLiteral("source/") + QFileInfo(file).completeBaseName().toLower(),
                                           &isAccepted);
                if (isAccepted == false || identity != Epoch_ || root != Root_)
                {
                    return;
                }
            }
            if (QueueImport(file, id) == true && shouldRestoreRepairFocus == true)
            {
                Table_->setFocus(Qt::OtherFocusReason);
            }
        });
}
void ContentWorkspace::Accept(const ContentResult& result)
{
    if (Closing_ || result.Request.ProjectEpoch != Epoch_ || result.Request.Root != Root_ ||
        result.Request.Operation != ActiveOperation_)
    {
        return;
    }
    setStatus(result.Message);
    if (result.Request.Id.isEmpty() == false)
    {
        finishImport(result);
    }
    showProblem(result);
    if (result.Status != content::Status::Ok)
    {
        return;
    }
    if (result.Request.Id.isEmpty() == false)
    {
#if defined(Q_OS_WASM)
        MarkBrowserEdited();
#endif
        SelectedId_ = result.Request.Id;
        mSelectedIds = {SelectedId_};
        // Retain the explicit import result while refreshing its new catalog.
        RefreshPending_ = true;
        HasCatalog_ = false;
        Q_EMIT CatalogChanged();
        return;
    }
    CatalogDigest_ = result.CatalogDigest;
    HasCatalog_ = result.HasAudioCatalog;
    mCatalogRows = result.Rows;
    applyRows();
    QStringList texturePaths;
    for (const ContentRow& row : mCatalogRows)
    {
        if (row.Type == ContentType::Texture)
        {
            texturePaths.append(row.Path);
        }
    }
    const QString failedPath = mCookedWatch.SetTexturePaths(texturePaths);
    if (failedPath.isEmpty() == false)
    {
        reportCookedWatchFailure(
            QStringLiteral("Could not watch %1. Keep its cooked artifact accessible or use Refresh to validate it.")
                .arg(failedPath));
    }
}
void ContentWorkspace::finishImport(const ContentResult& result)
{
    const QString& id = result.Request.Id;
    if (mHasActiveImport == false || mActiveImport.Id != id)
    {
        return;
    }
    QueuedImport finished = mActiveImport;
    mHasActiveImport = false;
    ++mBatchDone;
    if (result.Status == content::Status::Ok || result.Status == content::Status::Cancelled)
    {
        // The refreshed catalog row replaces the pending one; a cancelled import simply leaves the list.
        Model_->ClearOperation(id);
        mThumbnailsOrNull->Invalidate(id);
    }
    else
    {
        finished.ShouldChooseReplacement = result.ReplacementGuidance.isEmpty() == false;
        mFailedImports.insert(id, finished);
        Model_->SetOperation(id,
                             {
                                 .Phase = ContentOperationPhase::Failed,
                                 .Progress = 0.0,
                                 .Message = result.Message,
                             });
    }
    applyRows();
    renderProgress();
}
void ContentWorkspace::showProblem(const ContentResult& result)
{
    // A failure says what failed, why (the worker's message), and what to do. Cancelling is the user's choice,
    // not a problem.
    if (result.Status == content::Status::Ok || result.Status == content::Status::Cancelled ||
        result.Status == content::Status::Pending)
    {
        // A successful catalog read clears a catalog problem, and a successful import clears its own failure.
        if (result.Request.Id == mProblemImportId)
        {
            hideProblem();
        }
        return;
    }
    const bool isImport = result.Request.Id.isEmpty() == false;
    StateViewContent state;
    state.Icon = EditorIcon::Error;
    state.Message = isImport ? QStringLiteral("The import of %1 did not finish.").arg(result.Request.Id)
                             : QStringLiteral("The content catalog could not be read.");
    state.Cause = result.Message;
    state.Details = result.Message;
    switch (result.Status)
    {
        case content::Status::Limit:
            state.Fix = QStringLiteral("Use a smaller file or fewer entries, then try again.");
            break;
        case content::Status::OutOfMemory:
            state.Fix = QStringLiteral("Close other applications or use a smaller file, then try again.");
            break;
        case content::Status::IoError:
            state.Fix =
                QStringLiteral("Check that the file exists and the project folder can be written, then try again.");
            break;
        case content::Status::Conflict:
            state.Fix = QStringLiteral("The catalog changed underneath this action. Refresh, then repeat it.");
            break;
        case content::Status::NotFound:
            state.Fix = QStringLiteral("Check the file path and the resource ID, then try again.");
            break;
        case content::Status::Unsupported:
            state.Fix = QStringLiteral("Use a WAV or FLAC file.");
            break;
        default:
            state.Fix = QStringLiteral("Fix the source file or catalog entry the message names, then try again.");
            break;
    }
    if (result.ReplacementGuidance.isEmpty() == false)
    {
        state.Fix = result.ReplacementGuidance;
    }
    if (isImport == false)
    {
        state.ActionLabel = QStringLiteral("Refresh");
        mProblemImportId.clear();
    }
    else
    {
        state.ActionLabel = getRetryLabel(result.Request.Id);
        mProblemImportId = result.Request.Id;
    }
    mProblemOrNull->SetContent(state);
    mProblemOrNull->show();
    applyProblemLayout();
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    const QWidget* focusOrNull = QApplication::focusWidget();
    if (result.ReplacementGuidance.isEmpty() == false && focusOrNull != nullptr && isAncestorOf(focusOrNull) == true)
    {
        QAccessibleAnnouncementEvent announcement(mProblemOrNull, state.Cause + QLatin1Char(' ') + state.Fix);
        QAccessible::updateAccessibility(&announcement);
    }
#endif
}
void ContentWorkspace::hideProblem()
{
    mProblemImportId.clear();
    mProblemOrNull->hide();
    applyProblemLayout();
}
void ContentWorkspace::setStatus(const QString& message)
{
    mStatusOrNull->SetFullText(message);
    applyProblemLayout();
}
void ContentWorkspace::fitColumns()
{
    const ContentColumnFit fit = FitContentColumns(Table_->viewport()->width());
    Table_->setColumnWidth(static_cast<int>(ContentColumn::Name), fit.NameWidth);
    Table_->setColumnWidth(static_cast<int>(ContentColumn::Type), fit.TypeWidth);
    Table_->setColumnWidth(static_cast<int>(ContentColumn::Status), fit.StatusWidth);
    Table_->setColumnHidden(static_cast<int>(ContentColumn::Type), fit.IsTypeShown == false);
    Table_->setColumnHidden(static_cast<int>(ContentColumn::Status), fit.IsStatusShown == false);
    Table_->setColumnHidden(static_cast<int>(ContentColumn::Path), fit.IsPathShown == false);
}
void ContentWorkspace::applyProblemLayout()
{
    const bool isProblemShown = mProblemOrNull->isHidden() == false;
    // While a problem is shown, the list keeps fewer rows so the problem's wrapped text is not squeezed, and the
    // status line steps aside when it would only repeat the problem's cause word for word.
    const int minimumRows = isProblemShown == true ? CONTENT_PROBLEM_LIST_MINIMUM_ROWS : CONTENT_LIST_MINIMUM_ROWS;
    Table_->setMinimumHeight(Table_->horizontalHeader()->sizeHint().height() +
                             minimumRows * (CONTENT_THUMBNAIL_SIZE + design::SPACING_EXTRA_SMALL));
    mStatusOrNull->setVisible(isProblemShown == false ||
                              mStatusOrNull->GetFullText() != mProblemOrNull->GetContent().Cause);
}
void ContentWorkspace::applyRows()
{
    // Imports of IDs the catalog does not list yet appear as pending rows, so their progress and failures show
    // where the asset will be.
    QVector<ContentRow> rows = mCatalogRows;
    QSet<QString> listed;
    listed.reserve(rows.size());
    for (const ContentRow& row : rows)
    {
        listed.insert(row.Id);
    }
    const auto addPending = [&rows, &listed](const QueuedImport& item) {
        if (listed.contains(item.Id) == true)
        {
            return;
        }
        listed.insert(item.Id);
        ContentRow row;
        row.Id = item.Id;
        row.Path = QFileInfo(item.File).fileName();
        row.Type = ContentType::AudioSource;
        row.IsPending = true;
        rows.append(row);
    };
    if (mHasActiveImport == true)
    {
        addPending(mActiveImport);
    }
    for (const QueuedImport& item : mImportQueue)
    {
        addPending(item);
    }
    for (const QueuedImport& item : mFailedImports)
    {
        addPending(item);
    }
    Applying_ = true;
    Model_->SetRows(rows);
    Applying_ = false;
    RestoreSelection();
    renderChips();
}
void ContentWorkspace::applyFilter()
{
    ContentCategoryMask mask = 0;
    for (qsizetype index = 0; index < mChips.size(); ++index)
    {
        if (mChips[index]->isChecked() == true)
        {
            mask |= GetContentCategoryBit(static_cast<ContentCategory>(index));
        }
    }
    Applying_ = true;
    mFilterOrNull->SetSearchText(Search_->text());
    mFilterOrNull->SetCategoryMask(mask);
    Applying_ = false;
    RestoreSelection();
    renderChips();
}
void ContentWorkspace::renderChips()
{
    const QVector<int> counts = mFilterOrNull->CountCategories();
    for (qsizetype index = 0; index < mChips.size(); ++index)
    {
        const ContentCategory category = static_cast<ContentCategory>(index);
        QToolButton* chip = mChips[index];
        chip->setText(QStringLiteral("%1 %2").arg(GetContentCategoryName(category)).arg(counts[index]));
        // An empty category stays visible, so the row of chips never shifts, but cannot be chosen unless it is on.
        chip->setEnabled(counts[index] > 0 || chip->isChecked() == true);
    }
    const bool hasHiddenEverything = Model_->rowCount() > 0 && mFilterOrNull->rowCount() == 0;
    if (hasHiddenEverything == true)
    {
        mNoMatchesOrNull->setText(
            QStringLiteral("None of the %1 assets match this search and filter.").arg(Model_->rowCount()));
    }
    mNoMatchesOrNull->setVisible(hasHiddenEverything);
    mShowAllOrNull->setVisible(hasHiddenEverything);
}
void ContentWorkspace::clearFilters()
{
    const QSignalBlocker blocker(Search_);
    Search_->clear();
    for (QToolButton* chip : mChips)
    {
        const QSignalBlocker chipBlocker(chip);
        chip->setChecked(false);
    }
    applyFilter();
}
void ContentWorkspace::renderProgress()
{
    const bool isActive = mHasActiveImport == true || mImportQueue.isEmpty() == false;
    if (isActive == false)
    {
        mBatchTotal = 0;
        mBatchDone = 0;
        mProgressRowOrNull->hide();
        return;
    }
    double current = 0.0;
    QString stage = GetStageText(ContentImportStage::Waiting);
    if (mHasActiveImport == true)
    {
        const ContentImportProgress progress = Jobs_->GetProgress();
        current = GetContentImportFraction(progress);
        stage = GetStageText(progress.Stage);
        if (progress.Stage == ContentImportStage::Validating && progress.TotalSteps > 1)
        {
            stage += QStringLiteral(" (%1 of %2)").arg(progress.CompletedSteps).arg(progress.TotalSteps);
        }
        Model_->SetOperation(mActiveImport.Id,
                             {
                                 .Phase = ContentOperationPhase::Importing,
                                 .Progress = current,
                                 .Message = GetStageText(progress.Stage),
                             });
    }
    const int total = qMax(1, mBatchTotal);
    const int position = qMin(total, mBatchDone + 1);
    mProgressLabelOrNull->setText(QStringLiteral("Importing %1 of %2 · %3 · %4")
                                      .arg(position)
                                      .arg(total)
                                      .arg(mHasActiveImport == true ? mActiveImport.Id : QString())
                                      .arg(stage));
    mProgressBarOrNull->setValue(qRound(PROGRESS_STEPS * (mBatchDone + current) / total));
    mProgressRowOrNull->show();
}
void ContentWorkspace::clearImports()
{
    for (const QueuedImport& item : mImportQueue)
    {
        Model_->ClearOperation(item.Id);
    }
    for (const QueuedImport& item : mFailedImports)
    {
        Model_->ClearOperation(item.Id);
    }
    if (mHasActiveImport == true)
    {
        Model_->ClearOperation(mActiveImport.Id);
    }
    mImportQueue.clear();
    mFailedImports.clear();
    mHasActiveImport = false;
    mBatchTotal = 0;
    mBatchDone = 0;
    hideProblem();
    renderProgress();
}
void ContentWorkspace::watchCatalogs()
{
#if !defined(Q_OS_WASM)
    const QStringList watched = mWatcherOrNull->directories();
    if (watched.isEmpty() == false)
    {
        (void)mWatcherOrNull->removePaths(watched);
    }
    QStringList folders;
    if (Root_.isEmpty() == false && QFileInfo(Root_).isDir() == true)
    {
        folders.append(Root_);
    }
    if (folders.isEmpty() == false)
    {
        (void)mWatcherOrNull->addPaths(folders);
    }
#endif
}
void ContentWorkspace::pollCookedContent()
{
    if (Busy() == true || Closing_ == true)
    {
        return;
    }
    const CookedContentWatchStep step =
        mCookedWatch.Poll(static_cast<foundation::uint64>(mCookedWatchClock.nsecsElapsed()));
    if (step.FailedPath.isEmpty() == false)
    {
        reportCookedWatchFailure(
            QStringLiteral("Could not observe %1. Cooked content recovery is pending; restore a readable cooked "
                           "artifact at that path. The last valid previews remain available.")
                .arg(step.FailedPath));
    }
    if (step.ShouldRefresh == true)
    {
        Refresh();
    }
}
void ContentWorkspace::reportCookedWatchFailure(const QString& message)
{
    setStatus(message);
    if (mProblemImportId.isEmpty() == true)
    {
        ContentResult result;
        result.Status = content::Status::IoError;
        result.Message = message;
        showProblem(result);
    }
}
bool ContentWorkspace::event(QEvent* event)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    constexpr QEvent::Type RATIO_CHANGE = QEvent::DevicePixelRatioChange;
#else
    // Before Qt 6.6 a widget hears of a new device pixel ratio only through the screen change it comes with.
    constexpr QEvent::Type RATIO_CHANGE = QEvent::ScreenChangeInternal;
#endif
    if (event->type() == RATIO_CHANGE || event->type() == QEvent::Show)
    {
        Model_->SetDevicePixelRatio(devicePixelRatioF());
    }
    return QWidget::event(event);
}
bool ContentWorkspace::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == Table_->viewport() && event->type() == QEvent::Resize)
    {
        fitColumns();
        return false;
    }
    if (watched == Table_ && event->type() == QEvent::KeyPress)
    {
        const QKeyEvent& key = *static_cast<const QKeyEvent*>(event);
        if (key.modifiers() == Qt::NoModifier && (key.key() == Qt::Key_Return || key.key() == Qt::Key_Enter))
        {
            activateResource(Table_->currentIndex());
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ContentWorkspace::activateResource(const QModelIndex& index)
{
    const ContentRow* rowOrNull = Model_->Row(mFilterOrNull->mapToSource(index));
    if (rowOrNull != nullptr && (rowOrNull->Type == ContentType::Sound || rowOrNull->Type == ContentType::Music))
    {
        Q_EMIT OpenAudio(rowOrNull->Id);
    }
    else if (rowOrNull != nullptr && rowOrNull->Type == ContentType::Mesh)
    {
        setStatus(QStringLiteral("Mesh editing is not available yet."));
    }
}

void ContentWorkspace::RestoreSelection()
{
    const QModelIndex index = mFilterOrNull->mapFromSource(Model_->FindId(SelectedId_));
    Applying_ = true;
    Table_->selectionModel()->clearSelection();
    for (const QString& id : mSelectedIds)
    {
        const QModelIndex selected = mFilterOrNull->mapFromSource(Model_->FindId(id));
        if (selected.isValid() == true)
        {
            Table_->selectionModel()->select(selected, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
    }
    Table_->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
    Applying_ = false;
    RenderActions();
}
QString ContentWorkspace::SelectedId() const
{
    return Table_->currentIndex().isValid() ? Table_->currentIndex().data(Qt::UserRole).toString() : QString();
}
ContentThumbnailCache& ContentWorkspace::GetThumbnails() noexcept
{
    return *mThumbnailsOrNull;
}
const QVector<ContentRow>& ContentWorkspace::GetRows() const noexcept
{
    return Model_->GetRows();
}
const QString& ContentWorkspace::GetAssetRoot() const noexcept
{
    return mAssetRoot;
}
bool ContentWorkspace::RevealResource(const QString& id)
{
    const QModelIndex source = Model_->FindId(id);
    if (source.isValid() == false)
    {
        return false;
    }
    if (mFilterOrNull->mapFromSource(source).isValid() == false)
    {
        // The search or a type chip hides the row: show every row, as Find direct users does.
        clearFilters();
    }
    SelectedId_ = id;
    mSelectedIds = {id};
    RestoreSelection();
    Table_->scrollTo(mFilterOrNull->mapFromSource(source));
    Table_->setFocus(Qt::OtherFocusReason);
    return true;
}
void ContentWorkspace::RenderActions()
{
    const bool isAvailable = Root_.isEmpty() == false && Busy() == false && Closing_ == false;
    const bool canImport = Root_.isEmpty() == false && Closing_ == false;
    Refresh_->setEnabled(isAvailable);
    // Imports queue behind the active one, so Import stays available while another runs.
    Import_->setEnabled(canImport);
    const ContentRow* row = Model_->Row(mFilterOrNull->mapToSource(Table_->currentIndex()));
    mFindUsersOrNull->setEnabled(row != nullptr && row->Key.isEmpty() == false);
    // Worlds name meshes, materials and scenes; other catalog types have no World users.
    mFindWorldUsersOrNull->setEnabled(
        row != nullptr && row->IsPending == false &&
        (row->Type == ContentType::Mesh || row->Type == ContentType::Material || row->Type == ContentType::Scene));
    Reimport_->setEnabled(canImport && row != nullptr && row->Type == ContentType::AudioSource &&
                          row->IsPending == false);
    mRetryOrNull->setText(getRetryLabel(SelectedId()));
    mRetryOrNull->setEnabled(canImport && row != nullptr && mFailedImports.contains(row->Id) == true);
    if (mActionsOrNull != nullptr)
    {
        mActionsOrNull->SetActionVisible(*mRetryOrNull, mFailedImports.isEmpty() == false);
    }
    Cancel_->setEnabled(Busy() && Closing_ == false);
}
void ContentWorkspace::Cancel()
{
    // Cancelling stops the whole batch: queued imports leave the list, the active one stops before publication.
    for (const QueuedImport& item : mImportQueue)
    {
        Model_->ClearOperation(item.Id);
    }
    mImportQueue.clear();
    applyRows();
    setStatus(Jobs_->Cancel() ? QStringLiteral("Cancellation requested; waiting for acknowledgement…")
                              : QStringLiteral("Publication already began; waiting for its result…"));
    renderProgress();
    RenderActions();
}
void ContentWorkspace::Shutdown()
{
    Closing_ = true;
    mImportQueue.clear();
    mWatchDelay.stop();
    mCookedWatchTimer.stop();
    static_cast<void>(mCookedWatch.Reset({}));
    Jobs_->Shutdown();
    RenderActions();
}
bool ContentWorkspace::Finished() const noexcept
{
    return Jobs_->Finished();
}
bool ContentWorkspace::Busy() const noexcept
{
    return Jobs_->Busy() || mImportQueue.isEmpty() == false;
}
bool ContentWorkspace::Importing() const noexcept
{
    return Jobs_->Importing() || mImportQueue.isEmpty() == false;
}
} // namespace ludus::editor
