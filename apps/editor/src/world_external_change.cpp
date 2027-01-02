#include "internal/world_external_change.h"

#include "design_tokens.h"
#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_demo_support.h"
#include "internal/world_grid_save.h"
#include "internal/world_material_document.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

// Outside changes to the open World file (issue #4582). The behaviour follows the code editor's conflict bar
// (CodeConflictBanner) and the graph editor's clean refresh (RendererWorkspace::refreshWatchedSources): a clean World
// takes the new revision as one undoable edit, and unsaved edits are replaced only when the author asks.
//
// Thanks to Weekr, "Weekr MCP server — plan your week with Claude on your Mac", https://theweekr.com/claude. Its Mac
// app lets AI apps change a plan while it is open, which raised the question of what an open World does when another
// program writes it. Only that question was taken from there.

namespace ludus::editor
{
using namespace foundation;

namespace
{
/// Quiet time in milliseconds that ends a burst of writes, as RenderGraphSourceWatch uses. A branch switch touches
/// each file more than once.
constexpr int32 SETTLE_MILLISECONDS = 250;

[[nodiscard]] QString QuoteFileName(const QString& path)
{
    return QStringLiteral("“%1”").arg(QFileInfo(path).fileName());
}

/// The Voxel Grid asset an entity names; empty without one.
[[nodiscard]] QString GetVoxelAssetPath(const QJsonObject& entity)
{
    return entity.value(QStringLiteral("components"))
        .toObject()
        .value(GetVoxelComponentId())
        .toObject()
        .value(QStringLiteral("asset"))
        .toString();
}
} // namespace

WorldFileWatch::WorldFileWatch(QObject* parentOrNull) : QObject(parentOrNull)
{
    mSettle.setSingleShot(true);
    mSettle.setInterval(SETTLE_MILLISECONDS);
    connect(&mSettle, &QTimer::timeout, this, &WorldFileWatch::Settled);
    connect(&mWatch, &CodeExternalChangeWatch::FileMayHaveChanged, this, &WorldFileWatch::Schedule);
}

void WorldFileWatch::SetFiles(const QStringList& files)
{
    const QStringList watched = mStamps.keys();
    for (const QString& file : watched)
    {
        if (files.contains(file) == false)
        {
            mWatch.Unwatch(file);
            mStamps.remove(file);
        }
    }
    for (const QString& file : files)
    {
        if (mStamps.contains(file) == false)
        {
            mStamps.insert(file, readStamp(file));
            mWatch.Watch(file);
        }
    }
}

void WorldFileWatch::Schedule()
{
    mSettle.start();
}

bool WorldFileWatch::TakeStampChange(const QString& file)
{
    const QHash<QString, Stamp>::iterator entry = mStamps.find(file);
    if (entry == mStamps.end())
    {
        return false;
    }
    const Stamp current = readStamp(file);
    const bool hasChanged = current != entry.value();
    entry.value() = current;
    return hasChanged;
}

WorldFileWatch::Stamp WorldFileWatch::readStamp(const QString& file)
{
    const QFileInfo info(file);
    return info.exists() == true ? Stamp{ .Size = info.size(), .Modified = info.lastModified() } : Stamp{};
}

WorldExternalChangeNotice::WorldExternalChangeNotice(QWidget* parentOrNull) : QFrame(parentOrNull)
{
    setObjectName(QStringLiteral("worldExternalChange"));
    setFrameShape(QFrame::StyledPanel);
    QHBoxLayout* layout = new QHBoxLayout(this);
    layout->setContentsMargins(design::SPACING_SMALL,
                               design::SPACING_EXTRA_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_EXTRA_SMALL);
    layout->setSpacing(design::SPACING_SMALL);
    mMessage = new QLabel(this);
    mMessage->setObjectName(QStringLiteral("worldExternalChangeText"));
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mMessage->setWordWrap(true);
    layout->addWidget(mMessage, 1);
    mKeep = new QPushButton(QStringLiteral("Keep Mine"), this);
    mKeep->setObjectName(QStringLiteral("worldExternalKeep"));
    mKeep->setToolTip(QStringLiteral("Keep the open World and its undo history. The next Save replaces the file."));
    layout->addWidget(mKeep);
    mReload = new QPushButton(this);
    mReload->setObjectName(QStringLiteral("worldExternalReload"));
    layout->addWidget(mReload);
    connect(mKeep, &QPushButton::clicked, this, &WorldExternalChangeNotice::KeepRequested);
    connect(mReload, &QPushButton::clicked, this, &WorldExternalChangeNotice::ReloadRequested);
    hide();
}

void WorldExternalChangeNotice::Present(const QString& message, const Actions& actions)
{
    mMessage->setText(message);
    mKeep->setVisible(actions.CanKeep);
    mReload->setText(actions.Reload);
    mReload->setVisible(actions.Reload.isEmpty() == false);
    show();
}

void WorldWorkspace::initializeExternalChange(QVBoxLayout& inoutLayout)
{
    mExternalChangeNotice = new WorldExternalChangeNotice(this);
    inoutLayout.addWidget(mExternalChangeNotice);
    connect(mExternalChangeNotice, &WorldExternalChangeNotice::KeepRequested, this, &WorldWorkspace::keepOpenWorld);
    connect(mExternalChangeNotice, &WorldExternalChangeNotice::ReloadRequested, this, &WorldWorkspace::reloadFromDisk);
    mWorldFileWatch = new WorldFileWatch(this);
    connect(mWorldFileWatch, &WorldFileWatch::Settled, this, &WorldWorkspace::CheckForExternalChange);
    connect(this, &WorldWorkspace::DocumentChanged, this, &WorldWorkspace::watchOpenWorld);
    // Covers late file-system events and the browser editor, as the code editor does.
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive)
        {
            mWorldFileWatch->Schedule();
        }
    });
}

void WorldWorkspace::watchOpenWorld()
{
    const uint64 revision = Document_.GetHistory().Revision();
    const bool isSameDocument = mWatchedWorld == Path_ && mWatchedGeneration == DocumentGeneration_;
    if (isSameDocument == true && mWatchedRevision == revision && mIsWatchingWorld == (Unsaved_ == false))
    {
        return;
    }
    if (isSameDocument == false)
    {
        mIsMissingFileKept = false;
        mNoticedRevision = {};
        mExternalChangeNotice->hide();
    }
    mWatchedWorld = Path_;
    mWatchedGeneration = DocumentGeneration_;
    mWatchedRevision = revision;
    mIsWatchingWorld = Unsaved_ == false;
    QStringList files;
    if (Document_.Loaded() == true && Unsaved_ == false && Path_.isEmpty() == false)
    {
        files.append(Path_);
        for (const QJsonValue entity : Document_.Draft().value(QStringLiteral("entities")).toArray())
        {
            const QString asset = GetVoxelAssetPath(entity.toObject());
            const QString path = QDir(Root_).filePath(asset);
            if (asset.isEmpty() == false && files.contains(path) == false && Inside(path, true) == true)
            {
                files.append(path);
            }
        }
    }
    mWorldFileWatch->SetFiles(files);
}

bool WorldWorkspace::canReplaceOpenWorld() const
{
    return isSceneWorkerActive() == false && DraftPreview_ == false && Importing_ == false && SavePending_ == false &&
           mHasInterruptedSave == false && Render_->IsLoading() == false && Render_->IsPlaying() == false &&
           Render_->IsPlayingElsewhere() == false && QApplication::activeModalWidget() == nullptr &&
           QApplication::activePopupWidget() == nullptr && QApplication::mouseButtons() == Qt::NoButton;
}

WorldWorkspace::DiskInspection WorldWorkspace::inspectDiskRevision() const
{
    DiskInspection inspection;
    const QFileInfo file(Path_);
    if (file.exists() == false && file.isSymLink() == false)
    {
        inspection.Revision.State = mIsMissingFileKept == true ? DiskState::Current : DiskState::Missing;
        return inspection;
    }
    QFile source(Path_);
    if (Inside(Path_, true) == false)
    {
        inspection.Problem = QStringLiteral("It is now a symbolic link or not a regular file in the project.");
    }
    else if (file.size() > WorldDocument::MAX_BYTES)
    {
        inspection.Problem = QStringLiteral("It is %1 bytes and this Editor opens Worlds up to %2 bytes.")
                                 .arg(file.size())
                                 .arg(WorldDocument::MAX_BYTES);
    }
    else if (source.open(QIODevice::ReadOnly) == false)
    {
        inspection.Problem = QStringLiteral("It could not be read (%1).").arg(source.errorString());
    }
    if (inspection.Problem.isEmpty() == false)
    {
        inspection.Revision.State = DiskState::Unusable;
        return inspection;
    }
    inspection.Revision.Bytes = source.read(WorldDocument::MAX_BYTES + 1);
    const QByteArray& bytes = inspection.Revision.Bytes;
    bool isCurrent = bytes == Disk_ && mIsMissingFileKept == false;
#if defined(Q_OS_WASM)
    // This editor's own save reached the session copy but not the folder on disk yet.
    isCurrent = isCurrent == true || (mUnpublishedBrowserSave.isEmpty() == false && bytes == mUnpublishedBrowserSave);
#endif
    if (isCurrent == true)
    {
        inspection.Revision.State = DiskState::Current;
        return inspection;
    }
    InterruptedWorldSave save;
    const InterruptedWorldSaveState saveState = InspectInterruptedWorldSave(Root_, Path_, save);
    if (saveState != InterruptedWorldSaveState::None && saveState != InterruptedWorldSaveState::Complete)
    {
        // The World and its grid are one pair that another editor has not finished writing.
        QLockFile lock(Path_ + QStringLiteral(".ludus-editor-lock"));
        const bool isAbandoned = QFileInfo(lock.fileName()).isSymLink() == true || lock.tryLock(0) == true;
        inspection.Revision.State = isAbandoned == true ? DiskState::NeedsReopen : DiskState::Writing;
        inspection.Problem = QStringLiteral("Another Editor did not finish saving it with its voxel grid.");
        return inspection;
    }
    QByteArray schema;
    const bool isDemo = HasWorldDemoSchema(Document_);
    if (loadProjectSchema(inspection.Candidate, schema, inspection.Problem, isDemo) == false)
    {
        inspection.Revision.State = DiskState::Unusable;
        return inspection;
    }
    if (schema != SchemaDisk_ || inspection.Candidate.GetProjectTags() != Document_.GetProjectTags())
    {
        inspection.Revision.State = DiskState::NeedsReopen;
        inspection.Problem = QStringLiteral("The project schema changed too, and an open World keeps the schema it was "
                                            "opened with.");
        return inspection;
    }
    const WorldDemoSupport* demoOrNull = isDemo == true ? GetWorldDemoSupportOrNull() : nullptr;
    if (inspection.Candidate.Load(bytes, inspection.Problem) == false ||
        (demoOrNull != nullptr && demoOrNull->CheckWorld(inspection.Candidate, inspection.Problem) == false))
    {
        inspection.Revision.State = DiskState::Invalid;
        return inspection;
    }
    for (const QLatin1StringView identity : {QLatin1StringView("version"), QLatin1StringView("document")})
    {
        if (inspection.Candidate.Draft().value(identity) != Document_.Draft().value(identity))
        {
            inspection.Revision.State = DiskState::Replaced;
            inspection.Problem = QStringLiteral("It now holds a different World or World version.");
            return inspection;
        }
    }
    inspection.Revision.State = DiskState::Changed;
    return inspection;
}

void WorldWorkspace::CheckForExternalChange()
{
    if (Document_.Loaded() == false || Unsaved_ == true || Path_.isEmpty() == true)
    {
        return;
    }
    if (canReplaceOpenWorld() == false)
    {
        // Scene preparation, Play, a save, a dialog or a drag ends at its own time; none of the tests above reads a
        // file, so asking again after the settle time is cheap.
        mWorldFileWatch->Schedule();
        return;
    }
    const DiskInspection inspection = inspectDiskRevision();
    if (inspection.Revision.State == DiskState::Writing)
    {
        mWorldFileWatch->Schedule();
        return;
    }
    if (inspection.Revision.State == DiskState::Changed && hasUnsavedWork() == false)
    {
        acceptDiskRevision(inspection);
        return;
    }
    presentDiskRevision(inspection);
    if (inspection.Revision.State == DiskState::Current)
    {
        refreshChangedGrids();
    }
}

bool WorldWorkspace::hasUnsavedWork() const
{
    const WorldMaterialDocument* materialOrNull = mMaterialDocumentOrNull.data();
    return Dirty() == true || (materialOrNull != nullptr && materialOrNull->isVisible() == true &&
                               materialOrNull->HasUnappliedEdits() == true);
}

void WorldWorkspace::presentDiskRevision(const DiskInspection& inspection)
{
    const bool isNews = inspection.Revision != mNoticedRevision;
    mNoticedRevision = inspection.Revision;
    const QString name = QuoteFileName(Path_);
    const QString kept = hasUnsavedWork() == true ? QStringLiteral("Your unsaved edits are kept.")
                                                  : QStringLiteral("The open World is unchanged.");
    const QString keepHint = QStringLiteral("Keep Mine replaces the file the next time you save.");
    QString message;
    WorldExternalChangeNotice::Actions actions;
    switch (inspection.Revision.State)
    {
        case DiskState::Current:
        case DiskState::Writing:
            mExternalChangeNotice->hide();
            return;
        case DiskState::Changed:
            message = QStringLiteral("%1 changed on disk. %2 %3 Reload from Disk takes the file instead.")
                          .arg(name, kept, keepHint);
            actions = { .CanKeep = true, .Reload = QStringLiteral("Reload from Disk…") };
            break;
        case DiskState::Missing:
            message = QStringLiteral("%1 was moved or deleted. %2 Put the file back to continue from it. %3")
                          .arg(name, kept, keepHint);
            actions.CanKeep = true;
            break;
        case DiskState::Invalid:
            message = QStringLiteral("%1 changed on disk and is not a usable World: %2 %3 Correct the file and the "
                                     "Editor picks it up. %4")
                          .arg(name, inspection.Problem, kept, keepHint);
            actions.CanKeep = true;
            break;
        case DiskState::Unusable:
            message = QStringLiteral("%1 changed on disk and cannot be used: %2 %3 Restore a readable file and the "
                                     "Editor picks it up.")
                          .arg(name, inspection.Problem, kept);
            break;
        case DiskState::Replaced:
            message = QStringLiteral("%1 changed on disk. %2 %3 %4 Reopen World loads the file and starts a new undo "
                                     "history.")
                          .arg(name, inspection.Problem, kept, keepHint);
            actions = { .CanKeep = true, .Reload = QStringLiteral("Reopen World…") };
            break;
        case DiskState::NeedsReopen:
            message = QStringLiteral("%1 changed on disk. %2 %3 Reopen World loads the file and starts a new undo "
                                     "history.")
                          .arg(name, inspection.Problem, kept);
            actions.Reload = QStringLiteral("Reopen World…");
            break;
    }
    mExternalChangeNotice->Present(message, actions);
    if (isNews == true)
    {
        Changed(message);
    }
}

void WorldWorkspace::acceptDiskRevision(const DiskInspection& inspection)
{
    const bool hasDiscarded = Dirty();
    if (hasDiscarded == false && inspection.Candidate.Draft() == Document_.Draft())
    {
        // Only the file's formatting changed.
        Disk_ = inspection.Revision.Bytes;
        mNoticedRevision = {};
        mExternalChangeNotice->hide();
        refreshChangedGrids();
        return;
    }
    QString error;
    if (Document_.Restore(inspection.Candidate.Draft(), error, "Reload World from Disk") == false)
    {
        Changed(error);
        return;
    }
    if (hasDiscarded == true)
    {
        // Undo still returns to the applied edits, but their recovery snapshot names the earlier file.
        removeDiscardedRecovery();
    }
    DraftTimer_.stop();
    mIsApplyQueued = false;
    Pending_ = false;
    Document_.AcknowledgeSave();
    Disk_ = inspection.Revision.Bytes;
    mIsMissingFileKept = false;
    mNoticedRevision = {};
    mExternalChangeNotice->hide();
    const bool hasStaleGrid = hasStalePreviewGrid();
    const QString gridProblem = reloadVoxelSession();
    Render();
    if (hasStaleGrid == true)
    {
        invalidateScene();
    }
    Snapshot();
    if (hasStaleGrid == true && Document_.SceneLevel().isEmpty() == true)
    {
        // A light-only World edit is presented without extraction, which would keep the earlier cells.
        static_cast<void>(Render_->Refresh(Render_->Preview().Running()));
    }
    QString message = QStringLiteral("World refreshed: %1 changed on disk. Undo returns to the version before it.")
                          .arg(QuoteFileName(Path_));
    if (gridProblem.isEmpty() == false)
    {
        message += QStringLiteral(" The voxel editor was closed: ") + gridProblem;
    }
    Changed(message);
}

void WorldWorkspace::keepOpenWorld()
{
    const DiskInspection inspection = inspectDiskRevision();
    if (inspection.Revision != mNoticedRevision)
    {
        // The file changed again under the notice, so the answer was about another revision.
        CheckForExternalChange();
        return;
    }
    // The author saw this revision, so the check at Save compares with it from now on.
    Disk_ = inspection.Revision.Bytes;
    mIsMissingFileKept = inspection.Revision.State == DiskState::Missing;
    const bool isUsable =
        inspection.Revision.State == DiskState::Changed || inspection.Revision.State == DiskState::Replaced;
    Document_.AdoptSaved(isUsable == true ? inspection.Candidate.Draft() : QJsonObject{});
    mNoticedRevision = {};
    mExternalChangeNotice->hide();
    updateRecovery();
    Changed(QStringLiteral("Your version is kept. Save World replaces %1.").arg(QuoteFileName(Path_)));
}

void WorldWorkspace::reloadFromDisk()
{
    if (canReplaceOpenWorld() == false)
    {
        Changed(QStringLiteral("Wait for the scene, Play or save in progress to finish, then reload the World."));
        return;
    }
    WorldMaterialDocument* materialOrNull = mMaterialDocumentOrNull.data();
    if (materialOrNull != nullptr && materialOrNull->isVisible() == true && materialOrNull->HasUnappliedEdits() == true)
    {
        materialOrNull->ShowError(QStringLiteral("Apply or reset these fields before reloading the World."));
        materialOrNull->raise();
        materialOrNull->activateWindow();
        return;
    }
    const DiskInspection inspection = inspectDiskRevision();
    if (inspection.Revision.State == DiskState::Replaced || inspection.Revision.State == DiskState::NeedsReopen)
    {
        // Another document, schema or unfinished save: only Open validates and settles those, and it asks first.
        static_cast<void>(Open(Path_));
        return;
    }
    if (inspection.Revision.State != DiskState::Changed || confirmReload() == false)
    {
        CheckForExternalChange();
        return;
    }
    const DiskInspection current = inspectDiskRevision();
    if (current.Revision != inspection.Revision)
    {
        // The answer was about a revision that is gone; show the one there is now.
        presentDiskRevision(current);
        return;
    }
    acceptDiskRevision(inspection);
}

bool WorldWorkspace::confirmReload()
{
    QStringList replaced;
    if (Document_.Dirty() == true)
    {
        replaced.append(QStringLiteral("Your applied World edits are replaced. Undo returns to them."));
    }
    if (Pending_ == true)
    {
        replaced.append(QStringLiteral("Discarded: the fields in Properties that are not applied yet."));
    }
    if (mVoxelPanelOrNull->IsDirty() == true)
    {
        replaced.append(QStringLiteral("Discarded: the unsaved cells in %1 and their undo steps.")
                            .arg(mVoxelPanelOrNull->GetSession().GetProjectRelativePath()));
    }
    if (replaced.isEmpty() == true)
    {
        return true;
    }
    const uint64 generation = DocumentGeneration_;
    const uint64 revision = Document_.GetHistory().Revision();
    QMessageBox question(QMessageBox::Warning,
                         QStringLiteral("Reload World from Disk"),
                         QStringLiteral("Replace the open World with %1 from disk?").arg(QuoteFileName(Path_)),
                         QMessageBox::Cancel,
                         this);
    question.setTextFormat(Qt::PlainText);
    question.setInformativeText(replaced.join(QLatin1Char('\n')));
    const QPushButton* reload = question.addButton(QStringLiteral("Reload and Replace"), QMessageBox::DestructiveRole);
    question.setDefaultButton(QMessageBox::Cancel);
    question.exec();
    return question.clickedButton() == reload && DocumentGeneration_ == generation &&
           Document_.GetHistory().Revision() == revision;
}

bool WorldWorkspace::hasStalePreviewGrid()
{
    const QString openEntity =
        mVoxelPanelOrNull->IsOpen() == true ? mVoxelPanelOrNull->GetSession().GetEntityKey() : QString();
    QHash<QString, bool> staleByPath;
    for (const PreviewVoxel& voxel : GetRenderPreview().Scene().Voxels)
    {
        // The open grid draws the voxel editor's cells, which reloadVoxelSession compares.
        const QString asset = GetVoxelAssetPath(Document_.Entity(voxel.Id));
        if (voxel.Id == openEntity || voxel.AssetSha256.isEmpty() == true || asset.isEmpty() == true)
        {
            continue;
        }
        const QString path = QDir(Root_).filePath(asset);
        if (staleByPath.contains(path) == false)
        {
            staleByPath.insert(path,
                               CheckGridRevision(path, voxel.AssetSha256.toHex()) == WorldGridSaveStatus::GridChanged);
        }
        if (staleByPath.value(path) == true)
        {
            return true;
        }
    }
    return false;
}

QString WorldWorkspace::reloadVoxelSession()
{
    WorldVoxelPanel& panel = *mVoxelPanelOrNull;
    if (panel.IsOpen() == false)
    {
        return {};
    }
    QString problem = QStringLiteral("its entity no longer uses that grid.");
    if (hasCurrentVoxelAsset() == true)
    {
        const VoxelEditSession& session = panel.GetSession();
        if (panel.IsDirty() == false &&
            CheckGridRevision(session.GetAbsolutePath(), session.GetSavedDigest()) == WorldGridSaveStatus::Saved)
        {
            return {};
        }
        VoxelEditSession candidate;
        if (candidate.LoadFromAsset(session.GetEntityKey(),
                                    Document_.Entity(session.GetEntityKey()).value(QStringLiteral("name")).toString(),
                                    session.GetProjectRelativePath(),
                                    session.GetAbsolutePath(),
                                    panel.GetNextAssetRevision(),
                                    problem) == true)
        {
            Document_.DetachVoxelHistory();
            panel.Accept(foundation::Move(candidate), panel.GetObjectToWorld(), Epoch_, DocumentGeneration_);
            refreshVoxelSharing();
            return {};
        }
    }
    Document_.DetachVoxelHistory();
    panel.Reset();
    return problem;
}

void WorldWorkspace::refreshChangedGrids()
{
    bool hasChange = false;
    for (const QJsonValue entity : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QString asset = GetVoxelAssetPath(entity.toObject());
        hasChange =
            (asset.isEmpty() == false && mWorldFileWatch->TakeStampChange(QDir(Root_).filePath(asset)) == true) ||
            hasChange;
    }
    // Unsaved cells stay open; Save offers a private copy when their file changed.
    if (hasChange == false || mVoxelPanelOrNull->IsDirty() == true)
    {
        return;
    }
    const VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
    const bool isSessionStale =
        hasCurrentVoxelAsset() == true &&
        CheckGridRevision(session.GetAbsolutePath(), session.GetSavedDigest()) == WorldGridSaveStatus::GridChanged;
    if (isSessionStale == false && hasStalePreviewGrid() == false)
    {
        return;
    }
    const QString problem = isSessionStale == true ? reloadVoxelSession() : QString();
    invalidateScene();
    RefreshScene();
    if (Document_.SceneLevel().isEmpty() == true)
    {
        static_cast<void>(Render_->Refresh(Render_->Preview().Running()));
    }
    Changed(problem.isEmpty() == true
                ? QStringLiteral("Voxel grid changed on disk. The World shows its new cells.")
                : QStringLiteral("Voxel grid changed on disk. The voxel editor was closed: ") + problem);
}
} // namespace ludus::editor
