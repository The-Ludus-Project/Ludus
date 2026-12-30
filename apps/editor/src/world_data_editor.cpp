#include "internal/world_data_editor.h"

#include "internal/world_data_world.h"

#include <ludus/foundation/base/core.h>

#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSplitter>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
namespace world_data = runtime::world_data;
using foundation::int32;
using foundation::int64;

constexpr int32 WINDOW_WIDTH = 960;
constexpr int32 WINDOW_HEIGHT = 720;
/// Decoded rows shown at once. The counts always describe every record.
constexpr int64 MAX_VISIBLE_ROWS = 256;
/// Of 64 hexadecimal digits.
constexpr int32 VISIBLE_KEY_CHARACTERS = 12;
constexpr int32 TAB_STRETCH = 3;
constexpr int32 RECORD_STRETCH = 2;

enum RecordColumn : int32
{
    RecordIndex,
    RecordEntity,
    RecordElement,
    FirstRecordField,
};

[[nodiscard]] QLabel* MakeState(const QString& name, QWidget* parent)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

[[nodiscard]] QPushButton* MakeButton(const QString& name, const QString& text, QWidget* parent)
{
    QPushButton* button = new QPushButton(text, parent);
    button->setObjectName(name);
    // Return edits and maps in this window; it must not press an unrelated button.
    button->setAutoDefault(false);
    return button;
}

/// Display path of an entity, or its key when the World has none.
[[nodiscard]] QString DescribeEntity(const WorldDataWorld* worldOrNull, const QString& key)
{
    const QString name = worldOrNull == nullptr ? QString() : worldOrNull->GetEntityName(key);
    return name.isEmpty() == true ? key : name;
}
} // namespace

WorldDataEditor::WorldDataEditor(WorldDataDocument& inoutDocument,
                                 WorldDataHost& inoutHost,
                                 WorldDataLiveSet& inoutLive,
                                 QWidget* parentOrNull)
    : QDialog(parentOrNull), mDocument(inoutDocument), mHost(inoutHost), mLive(inoutLive),
      mEntries(new QComboBox(this)), mName(new QLineEdit(this)),
      mNew(MakeButton(QStringLiteral("worldDataNew"), QStringLiteral("New"), this)),
      mRemove(MakeButton(QStringLiteral("worldDataRemove"), QStringLiteral("Remove"), this)),
      mTabs(new QTabWidget(this)), mSelectionPage(new WorldDataSelectionPage(*this)),
      mExtractionPage(new WorldDataExtractionPage(*this)), mLayoutPage(new WorldDataLayoutPage(*this)),
      mMappingPage(new WorldDataMappingPage(*this)), mSchedulingPage(new WorldDataSchedulingPage),
      mDraftState(MakeState(QStringLiteral("worldDataDraftState"), this)),
      mPreviewState(MakeState(QStringLiteral("worldDataPreviewState"), this)),
      mRenderState(MakeState(QStringLiteral("worldDataRenderState"), this)), mRecords(new QTreeWidget(this)),
      mCounts(MakeState(QStringLiteral("worldDataRecordCounts"), this)),
      mLocateRow(MakeButton(QStringLiteral("worldDataLocateRow"), QStringLiteral("Locate Source"), this)),
      mProblem(MakeState(QStringLiteral("worldDataProblem"), this)),
      mShowProblem(MakeButton(QStringLiteral("worldDataShowProblem"), QStringLiteral("Show Problem"), this)),
      mFileState(MakeState(QStringLiteral("worldDataFileState"), this)),
      mReload(MakeButton(QStringLiteral("worldDataReload"), QStringLiteral("Reload"), this)),
      mReplaceFile(MakeButton(QStringLiteral("worldDataReplaceFile"), QStringLiteral("Replace File…"), this)),
      mUndo(MakeButton(QStringLiteral("worldDataUndo"), QStringLiteral("Undo"), this)),
      mRedo(MakeButton(QStringLiteral("worldDataRedo"), QStringLiteral("Redo"), this)),
      mCancel(MakeButton(QStringLiteral("worldDataCancel"), QStringLiteral("Cancel"), this)),
      mApply(MakeButton(QStringLiteral("worldDataApply"), QStringLiteral("Apply"), this)),
      mSave(MakeButton(QStringLiteral("worldDataSave"), QStringLiteral("Save"), this))
{
    setObjectName(QStringLiteral("worldDataEditor"));
    setWindowTitle(QStringLiteral("World Data"));
    setModal(false);
    resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    buildWindow();
    mTimer.setSingleShot(true);
    mTimer.setInterval(0);
    connect(&mTimer, &QTimer::timeout, this, &WorldDataEditor::refreshPreview);
    connect(&mDocument, &WorldDataDocument::Changed, this, &WorldDataEditor::followDocument);
    connect(&mHost, &WorldDataHost::GraphChanged, this, &WorldDataEditor::followGraph);
    connect(&mHost, &WorldDataHost::WorldChanged, this, &WorldDataEditor::schedulePreview);
    connect(&mHost, &WorldDataHost::LayoutChanged, this, &WorldDataEditor::schedulePreview);
    connect(&mHost, &WorldDataHost::ProvidersChanged, this, &WorldDataEditor::schedulePreview);
    connect(&mHost, &WorldDataHost::RenderStateChanged, this, &WorldDataEditor::schedulePreview);
    connect(&mLive, &WorldDataLiveSet::Changed, this, &WorldDataEditor::schedulePreview);
    render();
}

WorldDataEditor::~WorldDataEditor() = default;

void WorldDataEditor::buildWindow()
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    QHBoxLayout* header = new QHBoxLayout;
    mEntries->setObjectName(QStringLiteral("worldDataEntries"));
    mName->setObjectName(QStringLiteral("worldDataName"));
    mName->setPlaceholderText(QStringLiteral("Name"));
    header->addWidget(mEntries, 1);
    header->addWidget(mName, 1);
    header->addWidget(mNew);
    header->addWidget(mRemove);
    layout->addLayout(header);

    QSplitter* splitter = new QSplitter(Qt::Vertical, this);
    mTabs->setObjectName(QStringLiteral("worldDataTabs"));
    mTabs->addTab(mSelectionPage, QStringLiteral("Selection"));
    mTabs->addTab(mExtractionPage, QStringLiteral("Extraction"));
    mTabs->addTab(mLayoutPage, QStringLiteral("Output Layout"));
    mTabs->addTab(mMappingPage, QStringLiteral("Mapping"));
    mTabs->addTab(mSchedulingPage, QStringLiteral("Scheduling"));
    splitter->addWidget(mTabs);
    splitter->addWidget(buildRecords());
    splitter->setStretchFactor(0, TAB_STRETCH);
    splitter->setStretchFactor(1, RECORD_STRETCH);
    layout->addWidget(splitter, 1);

    QHBoxLayout* problem = new QHBoxLayout;
    problem->addWidget(mProblem, 1);
    problem->addWidget(mShowProblem);
    layout->addLayout(problem);
    QHBoxLayout* file = new QHBoxLayout;
    file->addWidget(mFileState, 1);
    file->addWidget(mReload);
    file->addWidget(mReplaceFile);
    layout->addLayout(file);

    QHBoxLayout* actions = new QHBoxLayout;
    mCancel->setToolTip(QStringLiteral("Drop the unapplied edits and close"));
    mApply->setToolTip(QStringLiteral("Publish these records to the graph (%1)")
                           .arg(QKeySequence(Qt::CTRL | Qt::Key_Return).toString(QKeySequence::NativeText)));
    mApply->setShortcut(Qt::CTRL | Qt::Key_Return);
    actions->addWidget(mUndo);
    actions->addWidget(mRedo);
    actions->addStretch(1);
    actions->addWidget(mCancel);
    actions->addWidget(mApply);
    actions->addWidget(mSave);
    layout->addLayout(actions);
    // The pages' buttons too: Return maps the selected field.
    for (QPushButton* button : findChildren<QPushButton*>())
    {
        button->setAutoDefault(false);
    }

    connect(mEntries, &QComboBox::activated, this, [this]() {
        if (Open(mEntries->currentData().toString()) == false)
        {
            renderEntries();
        }
    });
    connect(mName, &QLineEdit::editingFinished, this, [this]() {
        WorldDataCandidate candidate = mCandidate;
        candidate.Entry.Name = mName->text().trimmed();
        CommitCandidate(candidate, "Rename World Data");
    });
    connect(mNew, &QPushButton::clicked, this, [this]() {
        if (ConfirmLeave() == true)
        {
            BeginNew();
        }
    });
    connect(mRemove, &QPushButton::clicked, this, &WorldDataEditor::removeEntry);
    connect(mShowProblem, &QPushButton::clicked, this, &WorldDataEditor::showProblem);
    connect(mReload, &QPushButton::clicked, this, &WorldDataEditor::reloadFile);
    connect(mReplaceFile, &QPushButton::clicked, this, &WorldDataEditor::replaceFile);
    connect(mUndo, &QPushButton::clicked, this, &WorldDataEditor::undo);
    connect(mRedo, &QPushButton::clicked, this, &WorldDataEditor::redo);
    connect(new QShortcut(QKeySequence::Undo, this), &QShortcut::activated, this, &WorldDataEditor::undo);
    connect(new QShortcut(QKeySequence::Redo, this), &QShortcut::activated, this, &WorldDataEditor::redo);
    connect(new QShortcut(QKeySequence::Save, this), &QShortcut::activated, this, &WorldDataEditor::save);
    connect(mCancel, &QPushButton::clicked, this, [this]() {
        Cancel();
        QDialog::reject();
    });
    connect(mApply, &QPushButton::clicked, this, [this]() { static_cast<void>(Apply()); });
    connect(mSave, &QPushButton::clicked, this, &WorldDataEditor::save);
}

QWidget* WorldDataEditor::buildRecords()
{
    QWidget* panel = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(mDraftState);
    layout->addWidget(mPreviewState);
    layout->addWidget(mRenderState);
    mRecords->setObjectName(QStringLiteral("worldDataRecords"));
    mRecords->setRootIsDecorated(false);
    mRecords->setUniformRowHeights(true);
    mRecords->setAlternatingRowColors(true);
    mRecords->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(mRecords, 1);
    QHBoxLayout* actions = new QHBoxLayout;
    mLocateRow->setToolTip(QStringLiteral("Select the entity that owns the record (Return)"));
    actions->addWidget(mCounts, 1);
    actions->addWidget(mLocateRow);
    layout->addLayout(actions);
    connect(mRecords, &QTreeWidget::itemSelectionChanged, this, [this]() {
        mLocateRow->setEnabled(mRecords->selectedItems().isEmpty() == false);
    });
    connect(mRecords, &QTreeWidget::itemDoubleClicked, this, &WorldDataEditor::locateRow);
    ConnectWorldDataReturn(*mRecords, [this]() { locateRow(); });
    connect(mLocateRow, &QPushButton::clicked, this, &WorldDataEditor::locateRow);
    return panel;
}

void WorldDataEditor::BeginNew(const QString& input)
{
    WorldDataCandidate candidate;
    candidate.Entry.Name = input.isEmpty() == true ? QStringLiteral("World Data") : input.section(QLatin1Char('/'), -1);
    candidate.Entry.Id = MakeWorldDataId(mDocument.GetDraft(), candidate.Entry.Name);
    candidate.Entry.Graph = mHost.GetGraph();
    candidate.Input.Name = input;
    for (const WorldDataInput& existing : mHost.ListInputs())
    {
        if (existing.Name == input && input.isEmpty() == false)
        {
            candidate.Input = existing;
            // Each source is one record until an operation is chosen, so start within the input's capacity.
            candidate.Entry.Selection.Capacity = qMin(candidate.Entry.Selection.Capacity, existing.Capacity);
        }
    }
    if (input.isEmpty() == true)
    {
        candidate.Input.Name = mHost.MakeInputName(candidate.Entry.Name);
    }
    candidate.Entry.Input = candidate.Input.Name;
    mIsNew = true;
    showCandidate(candidate, candidate);
}

bool WorldDataEditor::Open(const QString& entry)
{
    const qsizetype index = FindWorldDataEntry(mDocument.GetDraft(), entry);
    if (index < 0)
    {
        return false;
    }
    if (mHasEntry == true && mIsNew == false && entry == mCandidate.Entry.Id)
    {
        return true;
    }
    if (ConfirmLeave() == false)
    {
        return false;
    }
    mIsNew = false;
    const WorldDataCandidate applied = makeApplied(mDocument.GetDraft().Entries[index]);
    showCandidate(applied, applied);
    return true;
}

void WorldDataEditor::showCandidate(const WorldDataCandidate& candidate, const WorldDataCandidate& applied)
{
    mCandidate = candidate;
    mApplied = applied;
    mHistory.Reset();
    mPreview.Reset();
    mReport.clear();
    mHasEntry = true;
    refreshPreview();
}

WorldDataCandidate WorldDataEditor::makeApplied(const WorldDataEntry& entry) const
{
    WorldDataCandidate candidate
    {
        .Entry = entry,
        .Input = { .Name = entry.Input, .Source = {}, .Type = {}, .Capacity = DEFAULT_WORLD_DATA_CAPACITY },
    };
    if (entry.Graph == mHost.GetGraph())
    {
        for (const WorldDataInput& input : mHost.ListInputs())
        {
            if (input.Name == entry.Input)
            {
                candidate.Input = input;
            }
        }
    }
    return candidate;
}

bool WorldDataEditor::HasUnappliedEdits() const
{
    return mHasEntry == true && (mCandidate == mApplied) == false;
}

bool WorldDataEditor::ConfirmLeave()
{
    return HasUnappliedEdits() == false ||
           ConfirmWorldDataChange(*this,
                                  QStringLiteral("Discard the unapplied edits to %1? The applied World Data and the "
                                                 "graph stay as they are.")
                                      .arg(mCandidate.Entry.Name),
                                  QStringLiteral("Discard Edits")) == true;
}

void WorldDataEditor::Cancel()
{
    if (mIsNew == true)
    {
        mIsNew = false;
        mHasEntry = false;
        mCandidate = {};
        mApplied = {};
        mHistory.Reset();
        mPreview.Reset();
        mReport.clear();
        refreshPreview();
        return;
    }
    if (mHasEntry == true)
    {
        showCandidate(mApplied, mApplied);
    }
}

void WorldDataEditor::reject()
{
    if (ConfirmLeave() == true)
    {
        Cancel();
        QDialog::reject();
    }
}

void WorldDataEditor::CommitCandidate(const WorldDataCandidate& candidate, const char* name)
{
    WorldDataCandidate next = candidate;
    // A new node follows the author's name until Apply. Never rename an existing graph input.
    if (mIsNew == true && next.Entry.Name != mCandidate.Entry.Name && next.Entry.Name.isEmpty() == false)
    {
        bool isExisting = false;
        for (const WorldDataInput& input : mHost.ListInputs())
        {
            isExisting = isExisting == true || input.Name == next.Input.Name;
        }
        if (isExisting == false)
        {
            next.Input.Name = mHost.MakeInputName(next.Entry.Name);
            next.Entry.Input = next.Input.Name;
        }
    }
    if (mHasEntry == false || mHistory.Commit(mCandidate, next, false, name) == false)
    {
        return;
    }
    mCandidate = foundation::Move(next);
    mReport.clear();
    // The refresh also redraws the pages, after the widget that made this edit has finished its event.
    schedulePreview();
}

void WorldDataEditor::LocateEntities(const QStringList& entities)
{
    if (entities.isEmpty() == true)
    {
        return;
    }
    const bool isFound = mHost.SelectEntities(entities);
    const WorldDataWorld* worldOrNull = mHost.GetWorldOrNull();
    const QString first = DescribeEntity(worldOrNull, entities.first());
    report(isFound == false       ? QStringLiteral("%1 is not in the open World. Remove it from the selection, or open "
                                                   "the World that has it.")
                                        .arg(entities.first())
           : entities.size() == 1 ? QStringLiteral("Selected %1 in the World.").arg(first)
                                  : QStringLiteral("Selected %1 entities in the World.").arg(entities.size()));
}

void WorldDataEditor::locateRow()
{
    const QList<QTreeWidgetItem*> selected = mRecords->selectedItems();
    if (selected.isEmpty() == true)
    {
        return;
    }
    const WorldDataRow row = mPreview.GetRow(selected.first()->data(0, Qt::UserRole).toLongLong());
    LocateEntities({row.Entity});
    if (row.Element.isEmpty() == false)
    {
        report(QStringLiteral("%1 This record is its element %2.").arg(mReport, row.Element));
    }
}

void WorldDataEditor::report(const QString& message)
{
    mReport = message;
    renderState();
}

void WorldDataEditor::followDocument()
{
    if (mIsApplying == true)
    {
        return;
    }
    const qsizetype index = FindWorldDataEntry(mDocument.GetDraft(), mCandidate.Entry.Id);
    if (mHasEntry == true && index >= 0)
    {
        const bool hasEdits = HasUnappliedEdits();
        const WorldDataCandidate applied = makeApplied(mDocument.GetDraft().Entries[index]);
        if (hasEdits == false && (mCandidate == applied) == false)
        {
            mCandidate = applied;
            mHistory.Reset();
        }
        mApplied = applied;
        mIsNew = false;
    }
    else if (mHasEntry == true && mIsNew == false)
    {
        // Undo or a reload removed the declaration. Keep it here, so Apply can add it again.
        mIsNew = true;
        mReport = QStringLiteral("%1 is no longer in the project. Apply adds it again.").arg(mCandidate.Entry.Name);
    }
    schedulePreview();
}

void WorldDataEditor::followGraph()
{
    if (mIsApplying == true)
    {
        return;
    }
    if (mHasEntry == true)
    {
        const WorldDataInput previous = mApplied.Input;
        mApplied.Input = makeApplied(mApplied.Entry).Input;
        if (mCandidate.Input == previous && (previous == mApplied.Input) == false)
        {
            // The graph changed the struct or capacity under an unedited layout, so local steps no longer apply.
            mCandidate.Input = mApplied.Input;
            mHistory.Reset();
        }
    }
    schedulePreview();
}

void WorldDataEditor::schedulePreview()
{
    if (mTimer.isActive() == false)
    {
        mTimer.start();
    }
}

void WorldDataEditor::refreshPreview()
{
    mTimer.stop();
    const WorldDataWorld* worldOrNull = mHost.GetWorldOrNull();
    const WorldDataEntry& entry = mCandidate.Entry;
    const world_data::WorldElementOperation* operationOrNull = nullptr;
    WorldDataProvider selected;
    for (const WorldDataProvider& provider : mHost.GetProviders())
    {
        if (provider.Id != entry.Extraction.Provider)
        {
            continue;
        }
        selected = provider;
        operationOrNull = FindWorldDataOperationOrNull(provider.ProviderOrNull, entry.Extraction.Operation);
    }
    const QString graph = mHost.GetGraph();
    const QString previousProblem = mPreview.GetSnapshot().Problem;
    if (mHasEntry == false)
    {
        mLayout = {};
        mSources.clear();
        mIssues.clear();
        render();
        return;
    }
    mLayout = mCandidate.Input.Type.isEmpty() == true ? WorldDataLayout() : mHost.GetLayout(mCandidate.Input);
    mSources = worldOrNull == nullptr ? QList<WorldDataSourceField>()
                                      : ListWorldDataSources(worldOrNull->GetSchema(), entry, operationOrNull);
    mIssues =
        mLayout.IsReady() == true ? FindWorldDataIssues(mLayout, mSources, entry.Mappings) : QList<WorldDataIssue>();
    if (worldOrNull == nullptr)
    {
        mPreview.Fail(WorldDataProblemPlace::Selection, QStringLiteral("Open a World to preview its records."));
    }
    else if (graph.isEmpty() == true)
    {
        mPreview.Fail(WorldDataProblemPlace::Layout,
                      QStringLiteral("Open a render graph to give these records an input."));
    }
    else if (entry.Graph != graph)
    {
        mPreview.Fail(
            WorldDataProblemPlace::Layout,
            QStringLiteral("%1 fills an input of %2. Open that graph to preview it, or choose an input of the "
                           "open graph.")
                .arg(entry.Name, entry.Graph));
    }
    else
    {
        const WorldDataPoses poses = mHost.GetPoses();
        const QString target = mHost.GetShaderTarget();
        const QString worldKey = mHost.GetWorldKey();
        static_cast<void>(mPreview.Refresh(
        {
            .World = *worldOrNull,
            .WorldKey = worldKey,
            .Entry = entry,
            .Layout = mLayout,
            .Target = target,
            .ProviderOrNull = selected.ProviderOrNull,
            .ShouldCountFilteredElements = selected.ShouldCountFilteredElements,
            .Poses = poses,
        }));
    }
    const QString& problem = mPreview.GetSnapshot().Problem;
    if (problem.isEmpty() == false && problem != previousProblem)
    {
        // The report of an earlier action must not hide what just stopped working.
        mReport.clear();
    }
    render();
}

void WorldDataEditor::render()
{
    renderEntries();
    if (mHasEntry == true)
    {
        const QList<WorldDataProvider> providers = mHost.GetProviders();
        const world_data::WorldElementOperation* operationOrNull = nullptr;
        for (const WorldDataProvider& provider : providers)
        {
            if (provider.Id == mCandidate.Entry.Extraction.Provider)
            {
                operationOrNull =
                    FindWorldDataOperationOrNull(provider.ProviderOrNull, mCandidate.Entry.Extraction.Operation);
            }
        }
        const WorldDataView view
        {
            .Candidate = mCandidate,
            .WorldOrNull = mHost.GetWorldOrNull(),
            .Layout = mLayout,
            .Sources = mSources,
            .Issues = mIssues,
            .Preview = mPreview,
            .Providers = providers,
            .OperationOrNull = operationOrNull,
        };
        const WorldDataRenderState drawn = mHost.GetRenderState(mApplied.Input.Name);
        mSelectionPage->Render(view);
        mExtractionPage->Render(view);
        mLayoutPage->Render(view, drawn);
        mMappingPage->Render(view);
        mSchedulingPage->Render(view, drawn);
    }
    renderRecords();
    renderState();
}

void WorldDataEditor::renderEntries()
{
    mEntries->clear();
    const QString graph = mHost.GetGraph();
    for (const WorldDataEntry& entry : mDocument.GetDraft().Entries)
    {
        mEntries->addItem(entry.Graph == graph
                              ? QStringLiteral("%1 → %2").arg(entry.Name, entry.Input)
                              : QStringLiteral("%1 → %2 · %3").arg(entry.Name, entry.Graph, entry.Input),
                          entry.Id);
    }
    if (mHasEntry == true && mIsNew == true)
    {
        mEntries->addItem(QStringLiteral("%1 (not applied)").arg(mCandidate.Entry.Name), QString());
        mEntries->setCurrentIndex(mEntries->count() - 1);
    }
    else
    {
        mEntries->setCurrentIndex(mHasEntry == true ? mEntries->findData(mCandidate.Entry.Id) : -1);
    }
    mName->setEnabled(mHasEntry);
    if (mName->hasFocus() == false || mName->text().trimmed() != mCandidate.Entry.Name)
    {
        mName->setText(mCandidate.Entry.Name);
    }
    mTabs->setEnabled(mHasEntry);
    mRemove->setEnabled(mHasEntry == true && mIsNew == false);
    mNew->setEnabled(mDocument.IsOpen() == true && graph.isEmpty() == false);
}

void WorldDataEditor::renderRecords()
{
    const WorldDataSnapshot& snapshot = mPreview.GetSnapshot();
    QStringList headers{QStringLiteral("#"), QStringLiteral("Source"), QStringLiteral("Element")};
    for (const WorldDataField& field : snapshot.Fields)
    {
        headers.append(field.Name);
    }
    mRecords->clear();
    mRecords->setColumnCount(static_cast<int32>(headers.size()));
    mRecords->setHeaderLabels(headers);
    mRecords->setColumnHidden(RecordElement, mCandidate.Entry.Extraction.IsReadComponent());
    const WorldDataWorld* worldOrNull = mHost.GetWorldOrNull();
    const int64 visible = qMin(snapshot.ActiveCount, MAX_VISIBLE_ROWS);
    for (int64 index = 0; index < visible; ++index)
    {
        const WorldDataRow row = mPreview.GetRow(index);
        QTreeWidgetItem* item = new QTreeWidgetItem(mRecords);
        item->setData(0, Qt::UserRole, static_cast<qlonglong>(index));
        item->setText(RecordIndex, QString::number(index));
        item->setText(RecordEntity, DescribeEntity(worldOrNull, row.Entity));
        // The start of a key tells elements apart; the whole key would push the decoded fields out of view.
        item->setText(RecordElement,
                      row.Element.size() > VISIBLE_KEY_CHARACTERS
                          ? row.Element.left(VISIBLE_KEY_CHARACTERS) + QChar(u'\u2026')
                          : row.Element);
        item->setToolTip(RecordElement, row.Element);
        for (qsizetype field = 0; field < row.Values.size(); ++field)
        {
            item->setText(FirstRecordField + static_cast<int32>(field), row.Values[field]);
        }
    }
    mLocateRow->setEnabled(false);
    QString counts = QStringLiteral("Matched sources %1 → Extracted elements %2 → Active records %3 → Capacity %4")
                         .arg(snapshot.MatchedCount)
                         .arg(snapshot.ExtractedCount)
                         .arg(snapshot.ActiveCount)
                         .arg(snapshot.Capacity);
    if (visible < snapshot.ActiveCount)
    {
        counts += QStringLiteral(" · showing the first %1").arg(visible);
    }
    mCounts->setText(counts);
}

void WorldDataEditor::renderState()
{
    const WorldDataSnapshot& snapshot = mPreview.GetSnapshot();
    const bool hasEdits = HasUnappliedEdits();
    mDraftState->setText(mHasEntry == false            ? QStringLiteral("Draft: choose New to declare World Data.")
                         : mIsNew == true              ? QStringLiteral("Draft: new, not applied")
                         : hasEdits == true            ? QStringLiteral("Draft: unapplied edits")
                         : mDocument.IsDirty() == true ? QStringLiteral("Draft: applied, not saved")
                                                       : QStringLiteral("Draft: applied and saved"));
    mPreviewState->setText(snapshot.HasRecords == false
                               ? QStringLiteral("Packed preview: none")
                               : QStringLiteral("Packed preview: version %1 · %2 of %3 records · %L4 bytes · %5%6")
                                     .arg(snapshot.Version)
                                     .arg(snapshot.ActiveCount)
                                     .arg(snapshot.Capacity)
                                     .arg(snapshot.Bytes.size())
                                     .arg(snapshot.Reason,
                                          snapshot.Problem.isEmpty() == true
                                              ? QString()
                                              : QStringLiteral(" · kept until the problem is repaired")));
    const WorldDataRenderState drawn =
        mHasEntry == true && mIsNew == false ? mHost.GetRenderState(mApplied.Input.Name) : WorldDataRenderState();
    QString render = drawn.IsAdmitted == true
                         ? QStringLiteral("Admitted render: applied version %1 · %2 active records · last upload %L3 "
                                          "bytes")
                               .arg(drawn.Version)
                               .arg(drawn.ActiveCount)
                               .arg(drawn.UploadBytes)
                         : QStringLiteral("Admitted render: none");
    if (drawn.Problem.isEmpty() == false)
    {
        render += QStringLiteral(" · ") + drawn.Problem;
    }
    mRenderState->setText(render);

    const QString problem = mHasEntry == true ? snapshot.Problem : QString();
    mProblem->setText(mReport.isEmpty() == false ? mReport : problem);
    mProblem->setVisible(mProblem->text().isEmpty() == false);
    mShowProblem->setVisible(problem.isEmpty() == false && mReport.isEmpty() == true);
    mFileState->setText(mDocument.GetMessage());
    mFileState->setVisible(mDocument.GetMessage().isEmpty() == false);
    const bool canReplace = mDocument.HasExternalChange() == true || mDocument.IsFileInvalid() == true;
    mReload->setVisible(canReplace);
    mReplaceFile->setVisible(canReplace);
    mUndo->setEnabled(mHistory.CanUndo() == true || (hasEdits == false && mDocument.CanUndo() == true));
    mRedo->setEnabled(mHistory.CanRedo() == true || (hasEdits == false && mDocument.CanRedo() == true));
    mApply->setEnabled(mHasEntry == true && (mIsNew == true || hasEdits == true));
    mSave->setEnabled(mDocument.IsDirty());
}

void WorldDataEditor::showProblem()
{
    const WorldDataSnapshot& snapshot = mPreview.GetSnapshot();
    switch (snapshot.Place)
    {
        case WorldDataProblemPlace::Selection:
            mTabs->setCurrentWidget(mSelectionPage);
            break;
        case WorldDataProblemPlace::Extraction:
            mTabs->setCurrentWidget(mExtractionPage);
            break;
        case WorldDataProblemPlace::Layout:
            mTabs->setCurrentWidget(mLayoutPage);
            break;
        case WorldDataProblemPlace::Mapping:
            mTabs->setCurrentWidget(mMappingPage);
            if (mIssues.isEmpty() == false)
            {
                mMappingPage->SelectField(mIssues.first().Destination);
            }
            break;
        case WorldDataProblemPlace::None:
            break;
    }
    if (snapshot.ProblemEntity.isEmpty() == false)
    {
        const QString problem = snapshot.Problem;
        LocateEntities({snapshot.ProblemEntity});
        // Keep the cause beside the navigation result.
        report(snapshot.ProblemElement.isEmpty() == true
                   ? QStringLiteral("%1 %2").arg(problem, mReport)
                   : QStringLiteral("%1 %2 Its element is %3.").arg(problem, mReport, snapshot.ProblemElement));
    }
}

QString WorldDataEditor::findApplyProblem() const
{
    if (mCandidate.Entry.Name.isEmpty() == true)
    {
        return QStringLiteral("Name the World Data before applying it.");
    }
    if (mCandidate.Input.Name.isEmpty() == true)
    {
        return QStringLiteral("Choose a graph input in Output Layout before applying.");
    }
    const WorldDataProject& project = mDocument.GetDraft();
    const qsizetype bound = FindWorldDataBinding(project, mCandidate.Entry.Graph, mCandidate.Entry.Input);
    if (bound >= 0 && (mIsNew == true || project.Entries[bound].Id != mCandidate.Entry.Id))
    {
        return QStringLiteral("%1 already fills %2. Choose another input in Output Layout, or edit %1.")
            .arg(project.Entries[bound].Name, mCandidate.Entry.Input);
    }
    return mPreview.GetSnapshot().Problem;
}

bool WorldDataEditor::Apply()
{
    if (mHasEntry == false)
    {
        return false;
    }
    if (mName->text().trimmed() != mCandidate.Entry.Name)
    {
        WorldDataCandidate renamed = mCandidate;
        renamed.Entry.Name = mName->text().trimmed();
        CommitCandidate(renamed, "Rename World Data");
    }
    refreshPreview();
    const QString problem = findApplyProblem();
    if (problem.isEmpty() == false)
    {
        // A declaration problem is already shown with its navigation; the others have no page of their own.
        if (problem != mPreview.GetSnapshot().Problem)
        {
            report(problem);
        }
        else
        {
            mReport.clear();
            showProblem();
            renderState();
        }
        return false;
    }
    WorldDataProject project = mDocument.GetDraft();
    WorldDataEntry entry = mCandidate.Entry;
    const char* name = "Edit World Data";
    if (mIsNew == true)
    {
        entry.Id = MakeWorldDataId(project, entry.Name);
        project.Entries.append(entry);
        name = "Add World Data";
    }
    else
    {
        project.Entries[FindWorldDataEntry(project, entry.Id)] = entry;
    }
    QString error = FindWorldDataProblem(project);
    if (error.isEmpty() == false)
    {
        report(error);
        return false;
    }
    const bool isInputChanged = mIsNew == true ? mHost.ListInputs().contains(mCandidate.Input) == false
                                               : (mCandidate.Input == mApplied.Input) == false;
    {
        const QScopedValueRollback<bool> applying(mIsApplying, true);
        if (mHost.ApplyInput(mCandidate.Input, error) == false)
        {
            report(error);
            return false;
        }
        if ((project == mDocument.GetDraft()) == false && mDocument.Edit(project, name, error) == false)
        {
            report(isInputChanged == true
                       ? QStringLiteral("%1 The graph input was changed; Undo in the graph reverts it.").arg(error)
                       : error);
            return false;
        }
    }
    mCandidate.Entry = foundation::Move(entry);
    mApplied = mCandidate;
    mIsNew = false;
    mHistory.Reset();
    mReport = isInputChanged == true ? QStringLiteral("Applied. The graph input is a separate Undo step in the graph.")
                                     : QStringLiteral("Applied.");
    refreshPreview();
    return true;
}

void WorldDataEditor::undo()
{
    if (mHistory.CanUndo() == true)
    {
        if (mHistory.Undo(mCandidate) == true)
        {
            mReport.clear();
            refreshPreview();
        }
        return;
    }
    if (HasUnappliedEdits() == false)
    {
        mReport.clear();
        static_cast<void>(mDocument.Undo());
    }
}

void WorldDataEditor::redo()
{
    if (mHistory.CanRedo() == true)
    {
        if (mHistory.Redo(mCandidate) == true)
        {
            mReport.clear();
            refreshPreview();
        }
        return;
    }
    if (HasUnappliedEdits() == false)
    {
        mReport.clear();
        static_cast<void>(mDocument.Redo());
    }
}

void WorldDataEditor::removeEntry()
{
    WorldDataProject project = mDocument.GetDraft();
    const qsizetype index = FindWorldDataEntry(project, mCandidate.Entry.Id);
    if (index < 0 || ConfirmLeave() == false)
    {
        return;
    }
    const QString name = mCandidate.Entry.Name;
    const QString input = mCandidate.Entry.Input;
    project.Entries.removeAt(index);
    QString error;
    {
        const QScopedValueRollback<bool> applying(mIsApplying, true);
        if (mDocument.Edit(project, "Remove World Data", error) == false)
        {
            report(error);
            return;
        }
    }
    mHasEntry = false;
    mCandidate = {};
    mApplied = {};
    mHistory.Reset();
    mPreview.Reset();
    if (project.Entries.isEmpty() == false)
    {
        static_cast<void>(Open(project.Entries.first().Id));
    }
    mReport =
        QStringLiteral("Removed %1. The graph input %2 stays, without records. Undo restores it.").arg(name, input);
    refreshPreview();
}

void WorldDataEditor::save()
{
    static_cast<void>(mDocument.Save());
}

void WorldDataEditor::reloadFile()
{
    if (mDocument.IsDirty() == true &&
        ConfirmWorldDataChange(
            *this,
            QStringLiteral("Reload %1? Your unsaved World Data edits are dropped.").arg(GetWorldDataFileName()),
            QStringLiteral("Reload")) == false)
    {
        return;
    }
    static_cast<void>(mDocument.Reload());
}

void WorldDataEditor::replaceFile()
{
    const qsizetype count = mDocument.GetDraft().Entries.size();
    if (ConfirmWorldDataChange(*this,
                               QStringLiteral("Replace %1 on disk with the %2 declaration(s) open here? The file's "
                                              "current contents are lost.")
                                   .arg(GetWorldDataFileName())
                                   .arg(count),
                               QStringLiteral("Replace File")) == true)
    {
        static_cast<void>(mDocument.Save(true));
    }
}
} // namespace ludus::editor
