#pragma once

#include "internal/voxel_edit_session.h"

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/transform.hpp>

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

/// Editor panel for inspecting and editing a Voxel Grid entity's cells with undo, redo,
/// incremental chunk updates and inline rejection diagnostics.
class WorldVoxelPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldVoxelPanel(QWidget* parentOrNull = nullptr);

    /// Open a Voxel Grid entity's cooked LUVOX asset for editing.
    /// On failure the previous state is preserved and outError states the cause and fix.
    [[nodiscard]] bool Open(const QString& entityKey,
                            const QString& entityName,
                            const QString& projectRelativePath,
                            const QString& absolutePath,
                            const foundation::math::Affine3& objectToWorld,
                            QString& outError);

    /// Close the panel and discard the in-memory editing session.
    void Close() noexcept;

    /// Update the entity's world transform used when publishing chunk meshes to the viewport.
    void SetObjectToWorld(const foundation::math::Affine3& objectToWorld) noexcept;

    /// Apply an edit request through the panel, updating status/error in place.
    /// When shouldPublishImmediately is false, the viewport keeps showing the previous revision.
    [[nodiscard]] bool ApplyEdit(const content::voxel::VoxelEditRequest& request,
                                 QString& outError,
                                 bool shouldPublishImmediately = true,
                                 foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Undo the latest voxel edit and update the status line.
    [[nodiscard]] bool UndoEdit(QString& outError,
                                bool shouldPublishImmediately = true,
                                foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Redo the latest undone voxel edit and update the status line.
    [[nodiscard]] bool RedoEdit(QString& outError,
                                bool shouldPublishImmediately = true,
                                foundation::uint64* outRequestedRevisionOrNull = nullptr);

    /// Publish a pending rebuild for candidateRevision into the active RenderScene.
    [[nodiscard]] bool
    TryPublishRebuild(foundation::uint64 candidateRevision, QString& outError, bool shouldSimulateFailure = false);

    /// Atomically save WorkingGrid to the asset file on disk.
    [[nodiscard]] bool SaveAsset(QString& outError);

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

    [[nodiscard]] LUDUS_INLINE bool CanUndo() const noexcept
    {
        return mSession.CanUndo();
    }

    [[nodiscard]] LUDUS_INLINE bool CanRedo() const noexcept
    {
        return mSession.CanRedo();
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
    /// Emitted after an edit, undo or redo changes the working grid or published revision.
    void SessionChanged();
    /// Emitted after a new revision should be synchronized into the viewport preview.
    void PreviewSyncRequested();
    /// Emitted when the user requests importing a `.vox` or `.luvox.json` file into a `.luvox` asset.
    void ImportRequested();
    /// Emitted when the user requests saving the asset.
    void SaveRequested();
    /// Emitted when the panel is closed.
    void Closed();

private:
    void applyFromControls();
    void updateRegionVisibility();
    void refreshPalette();
    void refreshBounds();
    void refreshControls();
    void refreshInspection(const content::voxel::VoxelCellCoordinate& cell);
    [[nodiscard]] content::voxel::VoxelEditRequest readRequestFromControls() const;

    VoxelEditSession mSession;
    foundation::math::Affine3 mObjectToWorld{};
    QLabel* mTitleOrNull = nullptr;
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
    QPushButton* mImportOrNull = nullptr;
    QPushButton* mCloseOrNull = nullptr;
    QLabel* mInspectionOrNull = nullptr;
    QLabel* mStatusOrNull = nullptr;
    bool mHasLastError = false;
};
} // namespace ludus::editor
