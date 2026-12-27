#pragma once

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <QByteArray>
#include <QString>
#include <QVector>

namespace ludus::editor
{
struct RenderScene;
class SaveFileWriter;

/// Most undo/redo steps retained by one open voxel editing session.
inline constexpr foundation::usize MAX_VOXEL_UNDO_STEPS = 64;

/// Build per-material preview meshes, surfaces and objects from an already-built chunk cache
/// and append them to inoutScene with IsVoxelChunkMesh set. Untouched chunks are never re-meshed.
/// On failure, inoutScene is unchanged and outError explains why.
[[nodiscard]] bool AppendVoxelChunkMeshesToScene(const QString& entityKey,
                                                 const QString& entityName,
                                                 const content::voxel::VoxelGrid& grid,
                                                 const content::voxel::VoxelChunkMeshCache& cache,
                                                 const foundation::math::Affine3& objectToWorld,
                                                 RenderScene& inoutScene,
                                                 QString& outError,
                                                 bool shouldAttachSurfaces = true);

/// Replace an existing voxel entity's native PreviewVoxel and IsVoxelChunkMesh draw objects in
/// inoutScene with a newly published revision, folding the revision into inoutScene.Identity.
/// On failure, inoutScene is unchanged and outError explains why.
[[nodiscard]] bool ReplaceVoxelEntityInScene(const QString& entityKey,
                                             const QString& entityName,
                                             const content::voxel::VoxelGrid& grid,
                                             const content::voxel::VoxelChunkMeshCache& cache,
                                             const foundation::SharedPtr<const graphics::renderer::VoxelAsset>& asset,
                                             const foundation::math::Affine3& objectToWorld,
                                             foundation::uint64 revision,
                                             RenderScene& inoutScene,
                                             QString& outError);

/// Editor-owned working session for editing one cooked LUVOX asset in a World.
///
/// WorkingGrid holds the latest accepted CPU edits immediately; PublishedGrid, PublishedCache
/// and PublishedAsset keep the last drawable revision until a pending rebuild completes and
/// passes revision gating. Stale or failed rebuilds leave the published revision untouched.
class VoxelEditSession final
{
public:
    /// Prepare a replacement completely before the caller commits it. Each accepted asset starts
    /// above every revision ever requested by the previous session in this panel.
    [[nodiscard]] bool LoadFromAsset(const QString& entityKey,
                                     const QString& entityName,
                                     const QString& projectRelativePath,
                                     const QString& absolutePath,
                                     foundation::uint64 initialRevision,
                                     QString& outError);
    [[nodiscard]] bool PrepareImport(const VoxelEditSession& current,
                                     const QString& sourcePath,
                                     foundation::uint32 cellSizeMicrometres,
                                     QString& outError);

    /// Import a `.vox` or `.luvox.json` file, cook deterministic LUVOX bytes and write them
    /// atomically to destinationLuvoxPath. On failure the destination file is unchanged.
    [[nodiscard]] static bool ImportSourceToAsset(const QString& sourcePath,
                                                  const QString& destinationLuvoxPath,
                                                  foundation::uint32 cellSizeMicrometres,
                                                  QString& outError);

    /// Discard the open session and return to an unloaded state.
    void Clear() noexcept;

    /// Validate and apply an edit to WorkingGrid, record an undo patch and advance the requested
    /// revision. When shouldPublishImmediately is false, the previous published revision remains
    /// active until TryPublishPendingRebuild is called with the returned revision.
    [[nodiscard]] bool RequestEdit(const content::voxel::VoxelEditRequest& request,
                                   QString& outError,
                                   bool shouldPublishImmediately = true,
                                   foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Replay the exact patches selected by World history. A rejected jump preserves the working cells.
    [[nodiscard]] bool Replay(const QVector<foundation::uint64>& revisions, bool isUndo, QString& outError);

    /// Publish pending chunk updates for candidateRevision into PublishedCache and PublishedAsset.
    /// Returns false without changing the published revision if candidateRevision is stale, if
    /// nothing is pending, or if the rebuild fails (or shouldSimulateFailure is true).
    [[nodiscard]] bool TryPublishPendingRebuild(foundation::uint64 candidateRevision,
                                                QString& outError,
                                                bool shouldSimulateFailure = false);

    /// Cook WorkingGrid to the deterministic LUVOX bytes a save writes. On failure outBytes is unchanged.
    [[nodiscard]] bool CookWorkingGrid(QByteArray& outBytes, QString& outError);

    /// Cook WorkingGrid and replace the asset file while it still holds the revision this session opened or last
    /// saved. On failure, including a grid another writer changed, the file on disk and dirty flag remain unchanged.
    [[nodiscard]] bool Save(QString& outError, SaveFileWriter& inoutWriter);

    /// Record that `savedBytes`, cooked from the current WorkingGrid, are now the asset file's contents.
    void AcknowledgeSave(const QByteArray& savedBytes);

    /// Accept the asset file whose ComputeSaveDigest is `digest` as the one the next save replaces, without
    /// changing which edits are unsaved.
    void ExpectSavedDigest(const QByteArray& digest);

    /// Write the working cells to the new file `absolutePath` and continue editing that file. The previous asset
    /// file is not touched, and UseAsset can return to it. On failure, including an existing destination, the session
    /// is unchanged.
    [[nodiscard]] bool SaveAsCopy(const QString& projectRelativePath,
                                  const QString& absolutePath,
                                  QString& outError,
                                  SaveFileWriter& inoutWriter);

    /// Publish the current PublishedGrid/Cache/Asset into inoutScene for this session's entity.
    [[nodiscard]] bool ApplyToRenderScene(const foundation::math::Affine3& objectToWorld,
                                          RenderScene& inoutScene,
                                          QString& outError) const;

    /// Inspect a cell in the currently published grid (or working grid when shouldInspectWorking).
    [[nodiscard]] bool InspectCell(const content::voxel::VoxelCellCoordinate& cell,
                                   content::voxel::VoxelCellInspection& outInspection,
                                   bool shouldInspectWorking = false) const noexcept;

    /// Verify every cached chunk mesh equals a fresh TryBuildVoxelChunkMesh of PublishedGrid.
    [[nodiscard]] bool VerifyPublishedCacheMatchesCleanCook(QString& outError) const;

    /// Human-readable status line describing the published revision, rebuilt chunk count and dirty state.
    [[nodiscard]] QString FormatStatusSummary() const;

    [[nodiscard]] LUDUS_INLINE bool IsOpen() const noexcept
    {
        return mIsOpen;
    }

    [[nodiscard]] LUDUS_INLINE bool IsDirty() const noexcept
    {
        return mIsOpen == true && mSavedRevision != mWorkingRevision;
    }

    [[nodiscard]] LUDUS_INLINE bool HasPendingRebuild() const noexcept
    {
        return mRevisionState.HasPendingRevision();
    }

    [[nodiscard]] LUDUS_INLINE const QString& GetEntityKey() const noexcept
    {
        return mEntityKey;
    }

    [[nodiscard]] LUDUS_INLINE const QString& GetEntityName() const noexcept
    {
        return mEntityName;
    }

    [[nodiscard]] LUDUS_INLINE const QString& GetProjectRelativePath() const noexcept
    {
        return mProjectRelativePath;
    }

    [[nodiscard]] LUDUS_INLINE const QString& GetAbsolutePath() const noexcept
    {
        return mAbsolutePath;
    }

    /// Continue with an asset this session edited before or after SaveAsCopy, as undo and redo of the copy need. The
    /// working cells stay; whether they are unsaved is judged against that asset's own last saved revision.
    /// @return False, leaving the session unchanged, for the current asset and for one it never edited.
    [[nodiscard]] bool UseAsset(const QString& projectRelativePath);

    /// ComputeSaveDigest of the asset file this session opened or last saved.
    [[nodiscard]] LUDUS_INLINE const QByteArray& GetSavedDigest() const noexcept
    {
        return mSavedDigest;
    }

    [[nodiscard]] LUDUS_INLINE const content::voxel::VoxelGrid& GetWorkingGrid() const noexcept
    {
        return mWorkingGrid;
    }

    [[nodiscard]] LUDUS_INLINE const content::voxel::VoxelGrid& GetPublishedGrid() const noexcept
    {
        return mPublishedGrid;
    }

    [[nodiscard]] LUDUS_INLINE const content::voxel::VoxelChunkMeshCache& GetPublishedCache() const noexcept
    {
        return mPublishedCache;
    }

    [[nodiscard]] LUDUS_INLINE const foundation::SharedPtr<const graphics::renderer::VoxelAsset>&
    GetPublishedAsset() const noexcept
    {
        return mPublishedAsset;
    }

    [[nodiscard]] LUDUS_INLINE const content::voxel::VoxelEditReport& GetLastReport() const noexcept
    {
        return mLastReport;
    }

    [[nodiscard]] LUDUS_INLINE const QString& GetLastError() const noexcept
    {
        return mLastError;
    }

    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetRequestedRevision() const noexcept
    {
        return mRevisionState.GetRequestedRevision();
    }

    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetPublishedRevision() const noexcept
    {
        return mRevisionState.GetPublishedRevision();
    }

private:
    struct Edit final
    {
        foundation::uint64 BeforeRevision;
        content::voxel::VoxelEditPatch Patch;
    };

    [[nodiscard]] bool loadBytes(const QString& entityKey,
                                 const QString& entityName,
                                 const QString& projectRelativePath,
                                 const QString& absolutePath,
                                 foundation::uint64 initialRevision,
                                 const QByteArray& bytes,
                                 QString& outError);

    [[nodiscard]] bool buildAssetFromGrid(const content::voxel::VoxelGrid& grid,
                                          foundation::SharedPtr<const graphics::renderer::VoxelAsset>& outAsset,
                                          QString& outError) const;

    [[nodiscard]] bool failWithMessage(QString& outError, const QString& message);

    bool mIsOpen = false;
    QString mEntityKey;
    QString mEntityName;
    QString mProjectRelativePath;
    QString mAbsolutePath;
    QByteArray mSavedDigest;
    /// An asset SaveAsCopy or UseAsset moved away from.
    struct OtherAsset final
    {
        QString ProjectRelativePath;
        QString AbsolutePath;
        QByteArray SavedDigest;
        foundation::uint64 SavedRevision = 0;
    };
    QVector<OtherAsset> mOtherAssets;
    content::voxel::VoxelGrid mWorkingGrid;
    content::voxel::VoxelGrid mPublishedGrid;
    content::voxel::VoxelChunkMeshCache mPublishedCache;
    foundation::SharedPtr<const graphics::renderer::VoxelAsset> mPublishedAsset;
    content::voxel::VoxelMeshRevisionState mRevisionState;
    QVector<Edit> mEdits;
    QVector<content::voxel::VoxelEditPatch> mPendingPatches;
    // Content identity moves back on Undo. Rebuild requests always advance, including on Undo.
    foundation::uint64 mWorkingRevision = 0;
    foundation::uint64 mSavedRevision = 0;
    content::voxel::VoxelEditReport mLastReport;
    QString mLastError;
};
} // namespace ludus::editor
