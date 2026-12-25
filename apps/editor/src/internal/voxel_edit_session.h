#pragma once

#include "internal/render_scene.h"

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>

#include <QByteArray>
#include <QString>
#include <QVector>

namespace ludus::editor
{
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
    /// Decode a cooked LUVOX file from disk and build its initial chunk mesh cache.
    /// On failure the previous session state is preserved and outError states the cause and fix.
    [[nodiscard]] bool LoadFromAsset(const QString& entityKey,
                                     const QString& entityName,
                                     const QString& projectRelativePath,
                                     const QString& absolutePath,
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

    /// Undo the most recent edit on WorkingGrid and request an incremental chunk rebuild.
    [[nodiscard]] bool Undo(QString& outError,
                            bool shouldPublishImmediately = true,
                            foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Redo the most recently undone edit on WorkingGrid and request an incremental chunk rebuild.
    [[nodiscard]] bool Redo(QString& outError,
                            bool shouldPublishImmediately = true,
                            foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Publish pending chunk updates for candidateRevision into PublishedCache and PublishedAsset.
    /// Returns false without changing the published revision if candidateRevision is stale, if
    /// nothing is pending, or if the rebuild fails (or shouldSimulateFailure is true).
    [[nodiscard]] bool TryPublishPendingRebuild(foundation::uint64 candidateRevision,
                                                QString& outError,
                                                bool shouldSimulateFailure = false);

    /// Cook WorkingGrid deterministically and atomically save it to the asset file on disk.
    /// On failure the file on disk and dirty flag remain unchanged.
    [[nodiscard]] bool Save(QString& outError);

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

    [[nodiscard]] LUDUS_INLINE bool CanUndo() const noexcept
    {
        return mIsOpen == true && mUndoStack.isEmpty() == false;
    }

    [[nodiscard]] LUDUS_INLINE bool CanRedo() const noexcept
    {
        return mIsOpen == true && mRedoStack.isEmpty() == false;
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

    [[nodiscard]] LUDUS_INLINE foundation::usize GetUndoCount() const noexcept
    {
        return static_cast<foundation::usize>(mUndoStack.size());
    }

    [[nodiscard]] LUDUS_INLINE foundation::usize GetRedoCount() const noexcept
    {
        return static_cast<foundation::usize>(mRedoStack.size());
    }

private:
    struct PendingPatch final
    {
        content::voxel::VoxelEditPatch Patch;
        bool IsUndo = false;
    };

    [[nodiscard]] bool buildAssetFromGrid(const content::voxel::VoxelGrid& grid,
                                          foundation::SharedPtr<const graphics::renderer::VoxelAsset>& outAsset,
                                          QString& outError) const;

    [[nodiscard]] bool failWithMessage(QString& outError, const QString& message);

    bool mIsOpen = false;
    QString mEntityKey;
    QString mEntityName;
    QString mProjectRelativePath;
    QString mAbsolutePath;
    content::voxel::VoxelGrid mWorkingGrid;
    content::voxel::VoxelGrid mPublishedGrid;
    content::voxel::VoxelChunkMeshCache mPublishedCache;
    foundation::SharedPtr<const graphics::renderer::VoxelAsset> mPublishedAsset;
    content::voxel::VoxelMeshRevisionState mRevisionState;
    QVector<content::voxel::VoxelEditPatch> mUndoStack;
    QVector<content::voxel::VoxelEditPatch> mRedoStack;
    QVector<PendingPatch> mPendingPatches;
    foundation::uint64 mWorkingRevision = 0;
    foundation::uint64 mSavedRevision = 0;
    content::voxel::VoxelEditReport mLastReport;
    QString mLastError;
};
} // namespace ludus::editor
