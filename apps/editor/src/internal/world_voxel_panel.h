#pragma once

#include "internal/voxel_edit_session.h"

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/transform.hpp>

#include <QPointer>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
class RenderPreview;
class SaveFileWriter;
struct VoxelAssetUsage;

/// Editor panel for inspecting and editing a Voxel Grid entity's cells with undo, redo,
/// incremental chunk updates and inline rejection diagnostics.
class WorldVoxelPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldVoxelPanel(QWidget* parentOrNull = nullptr);

    /// A prepared grid replaces the previous session only after validation and the user's decision.
    void Accept(VoxelEditSession&& candidate,
                const foundation::math::Affine3& objectToWorld,
                foundation::uint64 projectEpoch,
                foundation::uint64 worldGeneration);
    void Reset() noexcept;
    [[nodiscard]] bool ConfirmReplacement(const QString& action, bool isImport);
    [[nodiscard]] bool BelongsTo(foundation::uint64 projectEpoch, foundation::uint64 worldGeneration) const noexcept;
    [[nodiscard]] foundation::uint64 GetNextAssetRevision() const noexcept;
    void SetHistoryActions(bool canUndo, bool canRedo);

    [[nodiscard]] LUDUS_INLINE foundation::math::Affine3 GetObjectToWorld() const noexcept
    {
        return mObjectToWorld;
    }

    /// Update the entity's world transform used when publishing chunk meshes to the viewport.
    void SetObjectToWorld(const foundation::math::Affine3& objectToWorld) noexcept;

    /// Apply an edit request through the panel, updating status/error in place.
    /// When shouldPublishImmediately is false, the viewport keeps showing the previous revision.
    [[nodiscard]] bool ApplyEdit(const content::voxel::VoxelEditRequest& request,
                                 QString& outError,
                                 bool shouldPublishImmediately = true,
                                 foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Stage a history jump against a live player before the World commits its history cursor.
    [[nodiscard]] bool ReplayEdits(const QVector<foundation::uint64>& revisions, bool isUndo, QString& outError);

    /// Publish a pending rebuild for candidateRevision into the active RenderScene.
    [[nodiscard]] bool
    TryPublishRebuild(foundation::uint64 candidateRevision, QString& outError, bool shouldSimulateFailure = false);

    /// Save WorkingGrid to its asset file, unless another writer changed that file since it was opened.
    [[nodiscard]] bool SaveAsset(QString& outError);
    /// Record that the World's save wrote `savedBytes`, cooked from the working cells, to the asset file.
    void AcknowledgeSave(const QByteArray& savedBytes);
    /// Write the working cells to a new asset and continue editing it; the shared asset file is not touched.
    [[nodiscard]] bool SaveAsCopy(const QString& projectRelativePath, const QString& absolutePath, QString& outError);
    /// Follow the World's undo or redo of a private copy to `projectRelativePath`, keeping the open cells.
    /// @return True when the panel now edits that asset instead of the previous one.
    [[nodiscard]] bool UseAsset(const QString& projectRelativePath);
    /// Say who else a save of this asset changes.
    /// @param otherEntityCount Other entities of the open World that use the same asset.
    void SetSharing(const VoxelAssetUsage& usage, foundation::int32 otherEntityCount);
    /// Write through `inoutWriter`, which must outlive this panel.
    void SetSaveWriter(SaveFileWriter& inoutWriter) noexcept;

    /// Update the inspection readout for a cell coordinate (e.g., from a viewport pick).
    void InspectPickedCell(const content::voxel::VoxelCellCoordinate& cell);

    /// Apply the currently published chunk meshes and native VoxelAsset to preview.
    [[nodiscard]] bool SyncToPreview(RenderPreview& inoutPreview, QString& outError);

    /// Show an error message directly in this panel where the user acted.
    void ShowError(const QString& message);

    [[nodiscard]] LUDUS_INLINE bool IsOpen() const noexcept
    {
        return mSession.IsOpen();
    }

    [[nodiscard]] LUDUS_INLINE bool IsDirty() const noexcept
    {
        return mSession.IsDirty();
    }

    [[nodiscard]] LUDUS_INLINE VoxelEditSession& GetSession() noexcept
    {
        return mSession;
    }

    [[nodiscard]] LUDUS_INLINE const VoxelEditSession& GetSession() const noexcept
    {
        return mSession;
    }

    [[nodiscard]] QString GetStatusText() const;
    [[nodiscard]] QString GetInspectionText() const;

Q_SIGNALS:
    void EditAccepted(foundation::uint64 revision);
    void CloseRequested();
    void UndoRequested();
    void RedoRequested();
    /// Emitted after a new revision should be synchronized into the viewport preview.
    void PreviewSyncRequested();
    /// Emitted when the user requests importing a `.vox` or `.luvox.json` file into a `.luvox` asset.
    void ImportRequested();
    /// Emitted when the user requests saving the asset.
    void SaveRequested();
    /// Emitted when the user asks to move this entity to its own copy of the asset.
    void PrivateCopyRequested();

private:
    [[nodiscard]] bool hasLiveCollider() const noexcept;
    [[nodiscard]] bool acceptLiveEdit(VoxelEditSession&& candidate, QString& outError);
    void applyFromControls();
    void updateRegionVisibility();
    void refreshPalette();
    void refreshTitle();
    void refreshBounds();
    void refreshControls();
    void refreshInspection(const content::voxel::VoxelCellCoordinate& cell);
    [[nodiscard]] content::voxel::VoxelEditRequest readRequestFromControls() const;

    QPointer<RenderPreview> mPreview;
    VoxelEditSession mSession;
    SaveFileWriter* mSaveWriter;
    foundation::uint64 mProjectEpoch = 0;
    foundation::uint64 mWorldGeneration = 0;
    /// Lower bound for this asset's rebuilds, advanced past every outstanding request on reset.
    foundation::uint64 mAssetRevision = 1;
    foundation::math::Affine3 mObjectToWorld{};
    QLabel* mTitleOrNull = nullptr;
    QLabel* mSharingOrNull = nullptr;
    QComboBox* mOperationOrNull = nullptr;
    QComboBox* mRegionModeOrNull = nullptr;
    QSpinBox* mMinXOrNull = nullptr;
    QSpinBox* mMinYOrNull = nullptr;
    QSpinBox* mMinZOrNull = nullptr;
    QSpinBox* mMaxXOrNull = nullptr;
    QSpinBox* mMaxYOrNull = nullptr;
    QSpinBox* mMaxZOrNull = nullptr;
    QComboBox* mMaterialOrNull = nullptr;
    QPushButton* mApplyOrNull = nullptr;
    QPushButton* mUndoOrNull = nullptr;
    QPushButton* mRedoOrNull = nullptr;
    QPushButton* mSaveOrNull = nullptr;
    QPushButton* mPrivateCopyOrNull = nullptr;
    QPushButton* mImportOrNull = nullptr;
    QPushButton* mCloseOrNull = nullptr;
    QLabel* mInspectionOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
    bool mHasLastError = false;
};
} // namespace ludus::editor
