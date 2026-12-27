#include "internal/builtin_world.h"
#include "internal/render_panel.h"
#include "internal/voxel_asset_usage.h"
#include "internal/world_grid_save.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>

// World workspace decisions around a World and grid save: what an interrupted save left, and what to do when another
// writer changed the shared grid. The file protocol is world_grid_save.h; see docs/architecture/voxel-worlds.md.

namespace ludus::editor
{
namespace
{
constexpr QLatin1StringView GRID_EXTENSION{".luvox"};
constexpr QLatin1StringView WORLD_EXTENSION{".world.json"};

/// Excludes other editors from a World while its files are inspected or repaired.
class WorldLock final
{
public:
    explicit WorldLock(const QString& worldPath) : mFile(worldPath + QStringLiteral(".ludus-editor-lock"))
    {
        mIsLocked = QFileInfo(mFile.fileName()).isSymLink() == false && mFile.tryLock(0) == true;
    }
    [[nodiscard]] bool IsLocked() const noexcept
    {
        return mIsLocked;
    }

private:
    QLockFile mFile;
    bool mIsLocked = false;
};

/// `world` with every Voxel Grid that names `asset` naming `replacement` instead.
[[nodiscard]] QByteArray ReplaceVoxelAsset(const QByteArray& world, const QString& asset, const QString& replacement)
{
    QJsonObject document = QJsonDocument::fromJson(world).object();
    QJsonArray entities = document.value(QStringLiteral("entities")).toArray();
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        QJsonObject entity = entities.at(i).toObject();
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject voxel = components.value(GetVoxelComponentId()).toObject();
        if (voxel.value(QStringLiteral("asset")).toString() == asset)
        {
            voxel.insert(QStringLiteral("asset"), replacement);
            components.insert(GetVoxelComponentId(), voxel);
            entity.insert(QStringLiteral("components"), components);
            entities.replace(i, entity);
        }
    }
    document.insert(QStringLiteral("entities"), entities);
    return QJsonDocument(document).toJson();
}

/// Ask with Cancel as the default. @return The chosen button, or null for Cancel.
struct SaveQuestion final
{
    QString Title;
    QString Text;
    QString Explanation;
    QString Accept;
    /// Empty when there is only one repair.
    QString Alternative;
};

enum class SaveAnswer : foundation::uint8
{
    Cancel,
    Accept,
    Alternative,
};

[[nodiscard]] SaveAnswer AskAboutSave(QWidget& inoutParent, const SaveQuestion& question)
{
    QMessageBox box(QMessageBox::Warning, question.Title, question.Text, QMessageBox::Cancel, &inoutParent);
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(question.Explanation);
    const QPushButton* accept = box.addButton(question.Accept, QMessageBox::AcceptRole);
    const QPushButton* alternativeOrNull = nullptr;
    if (question.Alternative.isEmpty() == false)
    {
        alternativeOrNull = box.addButton(question.Alternative, QMessageBox::DestructiveRole);
    }
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == accept)
    {
        return SaveAnswer::Accept;
    }
    return alternativeOrNull != nullptr && box.clickedButton() == alternativeOrNull ? SaveAnswer::Alternative
                                                                                    : SaveAnswer::Cancel;
}
} // namespace

void WorldWorkspace::SetSaveWriter(SaveFileWriter& inoutWriter) noexcept
{
    mSaveWriter = &inoutWriter;
    mVoxelPanelOrNull->SetSaveWriter(inoutWriter);
}

bool WorldWorkspace::settleOwnInterruptedSave()
{
    InterruptedWorldSave save;
    if (InspectInterruptedWorldSave(Root_, Path_, save) == InterruptedWorldSaveState::None)
    {
        mHasInterruptedSave = false;
        return true;
    }
    const WorldLock lock(Path_);
    if (lock.IsLocked() == false)
    {
        Changed(QStringLiteral("The World is locked. Close the other writer and retry Save."));
        return false;
    }
    const QString recordName = QFileInfo(GetWorldSaveRecordPath(Path_)).fileName();
    const InterruptedWorldSaveState state = InspectInterruptedWorldSave(Root_, Path_, save);
    if (state == InterruptedWorldSaveState::Complete)
    {
        if (mSaveWriter->Remove(GetWorldSaveRecordPath(Path_)) == false)
        {
            Changed(QStringLiteral("The previous save finished, but its record %1 could not be removed. Your edits "
                                   "remain open. Check write access to the World's folder, then save again.")
                        .arg(recordName));
            return false;
        }
        if (mHasInterruptedSave == true)
        {
            // Both of this editor's writes landed although one reported a failure. They are its own baseline.
            if (Unsaved_ == true)
            {
                Q_EMIT RenderTargetChanged(Path_);
            }
            Unsaved_ = false;
            Disk_ = save.World;
            if (hasCurrentVoxelAsset() == true &&
                mVoxelPanelOrNull->GetSession().GetProjectRelativePath() == save.GridRelativePath)
            {
                mVoxelPanelOrNull->GetSession().ExpectSavedDigest(ComputeSaveDigest(save.Grid));
            }
            mHasInterruptedSave = false;
        }
        return true;
    }
    if (mHasInterruptedSave == true &&
        (state == InterruptedWorldSaveState::NothingWritten || state == InterruptedWorldSaveState::WorldWritten))
    {
        const WorldGridSaveResult result = RestoreInterruptedWorldSave(Root_, Path_, *mSaveWriter);
        if (result.Status == WorldGridSaveStatus::NotSaved)
        {
            mHasInterruptedSave = false;
            return true;
        }
        Changed(QStringLiteral("The previous save is still unfinished: %1 could not be written. Your edits remain "
                               "open. Check write access and available space, then save again.")
                    .arg(QFileInfo(result.FailedPath).fileName()));
        return false;
    }
    Changed(
        QStringLiteral("An unfinished save of this World left %1, and this window cannot settle it because another "
                       "Editor wrote it or its files changed since. Nothing was written and your edits remain open. "
                       "Open the World in another Editor window to settle that save, then save again.")
            .arg(recordName));
    return false;
}

bool WorldWorkspace::settleInterruptedSave(const QString& path, QString& outNote)
{
    InterruptedWorldSave save;
    if (InspectInterruptedWorldSave(Root_, path, save) == InterruptedWorldSaveState::None)
    {
        return true;
    }
    if (mHasInterruptedSave == true && path == Path_)
    {
        return settleOwnInterruptedSave();
    }
    const QString worldName = QFileInfo(path).fileName();
    const QString recordName = QFileInfo(GetWorldSaveRecordPath(path)).fileName();
    const WorldOpenFailure busy
    {
        .Reason = QStringLiteral("Another Editor is saving this World."),
        .NextStep = QStringLiteral("Wait for it to finish or close it, then retry."),
    };
    InterruptedWorldSaveState state = InterruptedWorldSaveState::None;
    {
        // A record is ordinary while its writer holds the lock. Release it before asking the user.
        const WorldLock lock(path);
        if (lock.IsLocked() == false)
        {
            return reportOpenFailure(path, busy);
        }
        state = InspectInterruptedWorldSave(Root_, path, save);
        if (state == InterruptedWorldSaveState::Complete)
        {
            static_cast<void>(mSaveWriter->Remove(GetWorldSaveRecordPath(path)));
        }
    }
    if (state == InterruptedWorldSaveState::None || state == InterruptedWorldSaveState::Complete)
    {
        return true;
    }
    if (state == InterruptedWorldSaveState::Damaged)
    {
        return reportOpenFailure(
            path,
            {
                .Reason = QStringLiteral("A save of this World did not finish, and its record %1 is damaged or from "
                                         "another Editor version.")
                              .arg(recordName),
                .NextStep = QStringLiteral("Check the World and its voxel grid, move %1 out of the folder, then "
                                           "retry.")
                                .arg(recordName),
            });
    }
    const bool hasChanged = state == InterruptedWorldSaveState::Changed;
    const QString gridCopy =
        FindFreeSiblingPath(Root_, save.GridRelativePath, QStringLiteral("-unfinished"), GRID_EXTENSION);
    const QString worldCopy =
        FindFreeSiblingPath(Root_, QDir(Root_).relativeFilePath(path), QStringLiteral("-unfinished"), WORLD_EXTENSION);
    SaveQuestion question
    {
        .Title = QStringLiteral("Unfinished save"),
        .Text = {},
        .Explanation = {},
        .Accept = QStringLiteral("Finish Save"),
        .Alternative = QStringLiteral("Restore Previous"),
    };
    if (hasChanged == true)
    {
        question.Text = QStringLiteral("The last save of %1 did not finish, and the World or %2 changed since.")
                            .arg(worldName, save.GridRelativePath);
        question.Explanation = QStringLiteral("Keep Both Versions writes the unfinished save to %1 and %2 and leaves "
                                              "the current files unchanged.")
                                   .arg(worldCopy, gridCopy);
        question.Accept = QStringLiteral("Keep Both Versions");
        question.Alternative.clear();
    }
    else
    {
        const bool isWorldWritten = state == InterruptedWorldSaveState::WorldWritten;
        question.Text = (isWorldWritten == true
                             ? QStringLiteral("The last save of %1 did not finish. The World was written but %2 was "
                                              "not.")
                             : QStringLiteral("The last save of %1 did not finish. Neither the World nor %2 was "
                                              "written."))
                            .arg(worldName, save.GridRelativePath);
        QString restored = QStringLiteral("discards that save and keeps the files as they are");
        if (isWorldWritten == true)
        {
            restored = save.PreviousWorld.isEmpty() == true
                           ? QStringLiteral("discards that save and removes the new World")
                           : QStringLiteral("discards that save and puts the previous World back");
        }
        question.Explanation = QStringLiteral("Finish Save writes the saved World and grid together. Restore Previous "
                                              "%1.")
                                   .arg(restored);
    }
    const SaveAnswer answer = AskAboutSave(*this, question);
    if (answer == SaveAnswer::Cancel)
    {
        Changed(QStringLiteral("%1 was not opened. Its unfinished save is unchanged.").arg(worldName));
        return false;
    }
    const WorldLock lock(path);
    if (lock.IsLocked() == false)
    {
        return reportOpenFailure(path, busy);
    }
    // The World was unlocked while the question was open, so the answer holds only for the save it named.
    InterruptedWorldSave current;
    if (InspectInterruptedWorldSave(Root_, path, current) != state || current != save)
    {
        return reportOpenFailure(
            path,
            {
                .Reason = QStringLiteral("Another program changed the unfinished save while the question was open. "
                                         "Nothing was written."),
                .NextStep = QStringLiteral("Retry to see the current state."),
            });
    }
    if (hasChanged == true)
    {
        QString failedName;
        if (keepBothVersions(path, save, worldCopy, gridCopy, failedName) == false)
        {
            return reportOpenFailure(
                path,
                {
                    .Reason =
                        QStringLiteral("%1 could not be written, so the unfinished save was kept.").arg(failedName),
                    .NextStep = QStringLiteral("Check write access and available space, then retry."),
                });
        }
        outNote = QStringLiteral("The unfinished save was kept as %1 and %2.").arg(worldCopy, gridCopy);
        return true;
    }
    const bool shouldFinish = answer == SaveAnswer::Accept;
    const WorldGridSaveResult result = shouldFinish == true ? FinishInterruptedWorldSave(Root_, path, *mSaveWriter)
                                                            : RestoreInterruptedWorldSave(Root_, path, *mSaveWriter);
    if (result.Status != (shouldFinish == true ? WorldGridSaveStatus::Saved : WorldGridSaveStatus::NotSaved))
    {
        return reportOpenFailure(
            path,
            {
                .Reason =
                    QStringLiteral("Its unfinished save could not be settled: %1%2.")
                        .arg(QFileInfo(result.FailedPath).fileName(),
                             result.Detail.isEmpty() == true ? QString() : QStringLiteral(" (%1)").arg(result.Detail)),
                .NextStep = QStringLiteral("Check write access and available space, then retry. The unfinished save "
                                           "is still recorded."),
            });
    }
    if (shouldFinish == true)
    {
        // Finishing completes that Save, which clears the snapshot of the edits it contains.
        static_cast<void>(mSaveWriter->Remove(path + QStringLiteral(".ludus-recovery")));
        outNote =
            QStringLiteral("The unfinished save was completed. The World and %1 match.").arg(save.GridRelativePath);
        return true;
    }
    outNote = QStringLiteral("The unfinished save was discarded. The World and %1 are the previous versions.")
                  .arg(save.GridRelativePath);
    return true;
}

bool WorldWorkspace::keepBothVersions(const QString& path,
                                      const InterruptedWorldSave& save,
                                      const QString& worldCopy,
                                      const QString& gridCopy,
                                      QString& outFailedName)
{
    const QDir root(Root_);
    if (gridCopy.isEmpty() == true || worldCopy.isEmpty() == true ||
        CreateGridFile(root.filePath(gridCopy), save.Grid, *mSaveWriter).Status != WorldGridSaveStatus::Saved)
    {
        outFailedName = gridCopy;
        return false;
    }
    QString detail;
    const QByteArray world = ReplaceVoxelAsset(save.World, save.GridRelativePath, gridCopy);
    if (QFileInfo::exists(root.filePath(worldCopy)) == true ||
        mSaveWriter->Write(root.filePath(worldCopy), world, detail) == false)
    {
        static_cast<void>(mSaveWriter->Remove(root.filePath(gridCopy)));
        outFailedName = worldCopy;
        return false;
    }
    if (mSaveWriter->Remove(GetWorldSaveRecordPath(path)) == false)
    {
        outFailedName = QFileInfo(GetWorldSaveRecordPath(path)).fileName();
        return false;
    }
    return true;
}

WorldWorkspace::GridConflict WorldWorkspace::resolveGridConflict()
{
    if (mVoxelPanelOrNull->IsDirty() == false)
    {
        return GridConflict::None;
    }
    const VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
    const WorldGridSaveStatus revision = CheckGridRevision(session.GetAbsolutePath(), session.GetSavedDigest());
    if (revision == WorldGridSaveStatus::Saved)
    {
        return GridConflict::None;
    }
    const QString asset = session.GetProjectRelativePath();
    const QString message =
        DescribeGridSaveFailure(asset, { .Status = revision, .FailedPath = session.GetAbsolutePath(), .Detail = {} });
    mVoxelPanelOrNull->ShowError(message);
    if (revision == WorldGridSaveStatus::GridUnavailable)
    {
        Changed(message);
        return GridConflict::Unresolved;
    }
    const bool isMissing = revision == WorldGridSaveStatus::GridMissing;
    const foundation::uint64 generation = DocumentGeneration_;
    const foundation::uint64 worldRevision = Document_.GetHistory().Revision();
    const foundation::uint64 gridRevision = session.GetRequestedRevision();
    const SaveQuestion question
    {
        .Title = QStringLiteral("Voxel asset changed"),
        .Text = (isMissing == true ? QStringLiteral("%1 was removed or replaced since you opened it.")
                                   : QStringLiteral("%1 changed on disk since you opened it."))
                    .arg(asset),
        .Explanation = QStringLiteral("Save Private Copy writes your cells to %1, uses it for “%2” in this World and "
                                      "then saves the World. %3 Cancel keeps your draft open and writes nothing.")
                           .arg(FindFreeSiblingPath(Root_, asset, QStringLiteral("-copy"), GRID_EXTENSION),
                                session.GetEntityName(),
                                isMissing == true
                                    ? QStringLiteral("Other Worlds and entities that name the old asset are unchanged.")
                                    : QStringLiteral("%1 keeps the other version for every World and entity that "
                                                     "uses it.")
                                          .arg(asset)),
        .Accept = QStringLiteral("Save Private Copy"),
        .Alternative = {},
    };
    if (AskAboutSave(*this, question) != SaveAnswer::Accept)
    {
        Changed(message);
        return GridConflict::Unresolved;
    }
    if (DocumentGeneration_ != generation || Document_.GetHistory().Revision() != worldRevision ||
        hasCurrentVoxelAsset() == false || session.GetRequestedRevision() != gridRevision)
    {
        Changed(QStringLiteral("The World changed while the question was open. Save again."));
        return GridConflict::Unresolved;
    }
    return makePrivateVoxelCopy() == true ? GridConflict::Copied : GridConflict::Unresolved;
}

void WorldWorkspace::refreshVoxelSharing()
{
    const QString asset = mVoxelPanelOrNull->GetSession().GetProjectRelativePath();
    mVoxelPanelOrNull->SetSharing(FindVoxelAssetUsage(Root_, asset, Path_),
                                  CountVoxelAssetEntities(Document_.Draft(), asset) - 1);
}

void WorldWorkspace::followVoxelAsset()
{
    if (mVoxelPanelOrNull->BelongsTo(Epoch_, DocumentGeneration_) == false)
    {
        return;
    }
    const QJsonObject components =
        Document_.Entity(mVoxelPanelOrNull->GetSession().GetEntityKey()).value(QStringLiteral("components")).toObject();
    if (mVoxelPanelOrNull->UseAsset(
            components.value(GetVoxelComponentId()).toObject().value(QStringLiteral("asset")).toString()) == true)
    {
        refreshVoxelSharing();
    }
}

bool WorldWorkspace::makePrivateVoxelCopy()
{
    const auto reject = [this](const QString& message) {
        mVoxelPanelOrNull->ShowError(message);
        Changed(message);
        return false;
    };
    if (Pending_ == true && Apply() == false)
    {
        return reject(QStringLiteral("Apply or reset the pending World edits, then choose Private Copy again."));
    }
    if (hasCurrentVoxelAsset() == false || SceneBusy() == true)
    {
        return reject(QStringLiteral("The grid no longer belongs to this entity or the scene is still being prepared. "
                                     "Wait, or reopen the voxel editor, then choose Private Copy again."));
    }
    const VoxelEditSession& session = mVoxelPanelOrNull->GetSession();
    const QString key = session.GetEntityKey();
    const QString copy =
        FindFreeSiblingPath(Root_, session.GetProjectRelativePath(), QStringLiteral("-copy"), GRID_EXTENSION);
    const QString copyPath = QDir(Root_).filePath(copy);
    if (copy.isEmpty() == true || Inside(copyPath, false) == false)
    {
        return reject(QStringLiteral("No free name for a copy of %1. Rename or remove unused copies, then retry.")
                          .arg(session.GetProjectRelativePath()));
    }
    WorldDocument candidate = Document_;
    const QJsonObject entity = candidate.Entity(key);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject voxel = components.value(GetVoxelComponentId()).toObject();
    voxel.insert(QStringLiteral("asset"), copy);
    components.insert(GetVoxelComponentId(), voxel);
    QString error;
    // The new file is unused until the World names it, so a failure here leaves every saved pair intact.
    if (candidate.Edit(key,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       nullptr,
                       "Make Private Copy") == false ||
        mVoxelPanelOrNull->SaveAsCopy(copy, copyPath, error) == false)
    {
        return reject(error);
    }
    Document_ = foundation::Move(candidate);
    refreshVoxelSharing();
    Render();
    Snapshot();
    Changed(QStringLiteral("“%1” now uses %2. Save World to keep it.").arg(session.GetEntityName(), copy));
    return true;
}
} // namespace ludus::editor
