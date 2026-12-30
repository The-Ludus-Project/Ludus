#include "internal/world_voxel_panel.h"

#include "internal/render_preview.h"
#include "internal/voxel_asset_usage.h"
#include "internal/world_grid_save.h"

#include <QColor>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace voxel = content::voxel;

constexpr int32 OPERATION_ADD = 0;
constexpr int32 OPERATION_REMOVE = 1;
constexpr int32 OPERATION_PAINT = 2;
constexpr int32 REGION_BOX = 1;
constexpr int32 SWATCH_SIZE = 12;
/// Worlds the sharing line names before it counts the rest.
constexpr qsizetype MAX_NAMED_WORLDS = 2;

[[nodiscard]] QSpinBox* MakeCoordinateSpin(QWidget* parentOrNull, const QString& objectName)
{
    QSpinBox* spin = new QSpinBox(parentOrNull);
    spin->setObjectName(objectName);
    spin->setRange(0, 0);
    return spin;
}

[[nodiscard]] QString FormatMaterialSummary(uint16 index, const voxel::VoxelMaterial& material)
{
    QString text =
        QStringLiteral("%1 · rgb(%2, %3, %4)").arg(index).arg(material.Red).arg(material.Green).arg(material.Blue);
    if (material.EmissionNits > 0.0F)
    {
        text += QStringLiteral(" · %1 nt").arg(static_cast<double>(material.EmissionNits), 0, 'f', 1);
    }
    return text;
}
} // namespace

WorldVoxelPanel::WorldVoxelPanel(QWidget* parentOrNull) : QWidget(parentOrNull), mSaveWriter(&GetDefaultSaveWriter())
{
    setObjectName(QStringLiteral("worldVoxelPanel"));
    QVBoxLayout* rootLayout = new QVBoxLayout(this);

    mTitleOrNull = new QLabel(QStringLiteral("Voxel Editor"), this);
    mTitleOrNull->setObjectName(QStringLiteral("worldVoxelTitle"));
    mTitleOrNull->setWordWrap(true);
    rootLayout->addWidget(mTitleOrNull);

    mSharingOrNull = new QLabel(this);
    mSharingOrNull->setObjectName(QStringLiteral("worldVoxelSharing"));
    mSharingOrNull->setWordWrap(true);
    mSharingOrNull->setTextFormat(Qt::PlainText);
    mSharingOrNull->hide();
    rootLayout->addWidget(mSharingOrNull);

    QScrollArea* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    QWidget* content = new QWidget(scroll);
    QFormLayout* form = new QFormLayout(content);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);

    mOperationOrNull = new QComboBox(content);
    mOperationOrNull->setObjectName(QStringLiteral("worldVoxelOperation"));
    mOperationOrNull->addItem(QStringLiteral("Add"));
    mOperationOrNull->addItem(QStringLiteral("Remove"));
    mOperationOrNull->addItem(QStringLiteral("Paint"));
    form->addRow(QStringLiteral("Operation"), mOperationOrNull);

    mRegionModeOrNull = new QComboBox(content);
    mRegionModeOrNull->setObjectName(QStringLiteral("worldVoxelRegionMode"));
    mRegionModeOrNull->addItem(QStringLiteral("Single cell"));
    mRegionModeOrNull->addItem(QStringLiteral("Box region"));
    form->addRow(QStringLiteral("Region"), mRegionModeOrNull);

    mMinXOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMinX"));
    mMinYOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMinY"));
    mMinZOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMinZ"));
    QHBoxLayout* minRow = new QHBoxLayout;
    minRow->addWidget(mMinXOrNull);
    minRow->addWidget(mMinYOrNull);
    minRow->addWidget(mMinZOrNull);
    form->addRow(QStringLiteral("Cell / Min (X, Y, Z)"), minRow);

    mMaxXOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMaxX"));
    mMaxYOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMaxY"));
    mMaxZOrNull = MakeCoordinateSpin(content, QStringLiteral("worldVoxelMaxZ"));
    QHBoxLayout* maxRow = new QHBoxLayout;
    maxRow->addWidget(mMaxXOrNull);
    maxRow->addWidget(mMaxYOrNull);
    maxRow->addWidget(mMaxZOrNull);
    form->addRow(QStringLiteral("Max (X, Y, Z)"), maxRow);

    mMaterialOrNull = new QComboBox(content);
    mMaterialOrNull->setObjectName(QStringLiteral("worldVoxelMaterial"));
    form->addRow(QStringLiteral("Material"), mMaterialOrNull);

    mInspectionOrNull = new QLabel(QStringLiteral("Click a cell or adjust coordinates to inspect."), content);
    mInspectionOrNull->setObjectName(QStringLiteral("worldVoxelInspection"));
    mInspectionOrNull->setWordWrap(true);
    mInspectionOrNull->setTextFormat(Qt::PlainText);
    form->addRow(QStringLiteral("Inspect"), mInspectionOrNull);

    scroll->setWidget(content);
    rootLayout->addWidget(scroll, 1);

    mStatusOrNull = new QLabel(QStringLiteral("No voxel asset loaded."), this);
    mStatusOrNull->setObjectName(QStringLiteral("worldVoxelStatus"));
    mStatusOrNull->setWordWrap(true);
    mStatusOrNull->setTextFormat(Qt::PlainText);
    rootLayout->addWidget(mStatusOrNull);

    QHBoxLayout* editButtons = new QHBoxLayout;
    mApplyOrNull = new QPushButton(QStringLiteral("Apply Edit"), this);
    mApplyOrNull->setObjectName(QStringLiteral("worldVoxelApply"));
    mUndoOrNull = new QPushButton(QStringLiteral("Undo"), this);
    mUndoOrNull->setObjectName(QStringLiteral("worldVoxelUndo"));
    mRedoOrNull = new QPushButton(QStringLiteral("Redo"), this);
    mRedoOrNull->setObjectName(QStringLiteral("worldVoxelRedo"));
    editButtons->addWidget(mApplyOrNull);
    editButtons->addWidget(mUndoOrNull);
    editButtons->addWidget(mRedoOrNull);
    rootLayout->addLayout(editButtons);

    QHBoxLayout* fileButtons = new QHBoxLayout;
    mSaveOrNull = new QPushButton(QStringLiteral("Save Asset"), this);
    mSaveOrNull->setObjectName(QStringLiteral("worldVoxelSave"));
    mPrivateCopyOrNull = new QPushButton(QStringLiteral("Private Copy"), this);
    mPrivateCopyOrNull->setObjectName(QStringLiteral("worldVoxelPrivateCopy"));
    mPrivateCopyOrNull->setToolTip(
        QStringLiteral("Write these cells to a new asset and use it for this entity. The current asset keeps its saved "
                       "cells for every World and entity that uses it. Undo returns the entity to it."));
    mImportOrNull = new QPushButton(QStringLiteral("Import .vox…"), this);
    mImportOrNull->setObjectName(QStringLiteral("worldVoxelImport"));
    mCloseOrNull = new QPushButton(QStringLiteral("Close"), this);
    mCloseOrNull->setObjectName(QStringLiteral("worldVoxelClose"));
    fileButtons->addWidget(mSaveOrNull);
    fileButtons->addWidget(mPrivateCopyOrNull);
    fileButtons->addWidget(mImportOrNull);
    fileButtons->addWidget(mCloseOrNull);
    rootLayout->addLayout(fileButtons);

    connect(mRegionModeOrNull, &QComboBox::currentIndexChanged, this, [this](int) { updateRegionVisibility(); });
    connect(mOperationOrNull, &QComboBox::currentIndexChanged, this, [this](int) { refreshControls(); });
    connect(mMinXOrNull, &QSpinBox::valueChanged, this, [this](int) {
        refreshInspection(readRequestFromControls().Box.Minimum);
    });
    connect(mMinYOrNull, &QSpinBox::valueChanged, this, [this](int) {
        refreshInspection(readRequestFromControls().Box.Minimum);
    });
    connect(mMinZOrNull, &QSpinBox::valueChanged, this, [this](int) {
        refreshInspection(readRequestFromControls().Box.Minimum);
    });
    connect(mApplyOrNull, &QPushButton::clicked, this, [this]() { applyFromControls(); });
    connect(mUndoOrNull, &QPushButton::clicked, this, &WorldVoxelPanel::UndoRequested);
    connect(mRedoOrNull, &QPushButton::clicked, this, &WorldVoxelPanel::RedoRequested);
    connect(mSaveOrNull, &QPushButton::clicked, this, [this]() { Q_EMIT SaveRequested(); });
    connect(mPrivateCopyOrNull, &QPushButton::clicked, this, &WorldVoxelPanel::PrivateCopyRequested);
    connect(mImportOrNull, &QPushButton::clicked, this, [this]() { Q_EMIT ImportRequested(); });
    connect(mCloseOrNull, &QPushButton::clicked, this, &WorldVoxelPanel::CloseRequested);

    updateRegionVisibility();
    refreshControls();
    hide();
}

bool WorldVoxelPanel::ConfirmReplacement(const QString& action, bool isImport)
{
    if (IsDirty() == false && isImport == false)
    {
        return true;
    }
    const uint64 revision = mSession.GetRequestedRevision();
    const QString asset = mSession.GetProjectRelativePath();
    const QString message = isImport == true ? QStringLiteral("Replace %1 with %2?").arg(asset, action)
                                             : QStringLiteral("Save changes to %1 before %2?").arg(asset, action);
    QMessageBox decision(QMessageBox::Warning,
                         QStringLiteral("Voxel edits"),
                         message,
                         QMessageBox::Discard | QMessageBox::Cancel,
                         this);
    decision.setTextFormat(Qt::PlainText);
    if (IsDirty() == true)
    {
        decision.addButton(QMessageBox::Save);
    }
    if (isImport == true)
    {
        decision.button(QMessageBox::Discard)
            ->setText(IsDirty() == true ? QStringLiteral("Discard and replace") : QStringLiteral("Replace asset"));
        decision.setInformativeText(
            IsDirty() == true ? QStringLiteral("Save keeps your edits and stops the import. Discard and replace "
                                               "overwrites the asset and clears its edit history.")
                              : QStringLiteral("This overwrites the saved grid and clears its edit history."));
    }
    decision.setDefaultButton(QMessageBox::Cancel);
    const int32 answer = decision.exec();
    if (IsOpen() == false || mSession.GetRequestedRevision() != revision)
    {
        return false;
    }
    if (answer == QMessageBox::Save)
    {
        QString error;
        if (SaveAsset(error) == false)
        {
            return false;
        }
        return isImport == false;
    }
    return answer == QMessageBox::Discard;
}

bool WorldVoxelPanel::BelongsTo(uint64 projectEpoch, uint64 worldGeneration) const noexcept
{
    return IsOpen() == true && mProjectEpoch == projectEpoch && mWorldGeneration == worldGeneration;
}

uint64 WorldVoxelPanel::GetNextAssetRevision() const noexcept
{
    return IsOpen() == true ? mSession.GetRequestedRevision() + 1 : mAssetRevision;
}

void WorldVoxelPanel::Accept(VoxelEditSession&& candidate,
                             const math::Affine3& objectToWorld,
                             uint64 projectEpoch,
                             uint64 worldGeneration)
{
    mPreview.clear();
    mAssetRevision = candidate.GetRequestedRevision();
    mSession = foundation::Move(candidate);
    mProjectEpoch = projectEpoch;
    mWorldGeneration = worldGeneration;
    mObjectToWorld = objectToWorld;
    mHasLastError = false;
    refreshTitle();
    mSharingOrNull->hide();
    refreshBounds();
    refreshPalette();
    refreshInspection(readRequestFromControls().Box.Minimum);
    mStatusOrNull->setText(mSession.FormatStatusSummary());
    refreshControls();
    show();
}

void WorldVoxelPanel::Reset() noexcept
{
    mPreview.clear();
    mAssetRevision = GetNextAssetRevision();
    mSession.Clear();
    mObjectToWorld = math::Affine3{};
    mHasLastError = false;
    if (mStatusOrNull != nullptr)
    {
        mStatusOrNull->setText(QStringLiteral("No voxel asset loaded."));
    }
    refreshControls();
    hide();
}

void WorldVoxelPanel::SetHistoryActions(bool canUndo, bool canRedo)
{
    mUndoOrNull->setEnabled(canUndo);
    mRedoOrNull->setEnabled(canRedo);
}

void WorldVoxelPanel::SetObjectToWorld(const math::Affine3& objectToWorld) noexcept
{
    mObjectToWorld = objectToWorld;
}

bool WorldVoxelPanel::ApplyEdit(const voxel::VoxelEditRequest& request,
                                QString& outError,
                                bool shouldPublishImmediately,
                                uint64* outRequestedRevisionOrNull)
{
    uint64 revision = 0;
    // During an active walk, admit the candidate before recording the user's command. A rejected
    // addition must not enter the saveable grid, the undo stack or the visible revision.
    const bool isLive = shouldPublishImmediately == true && hasLiveCollider() == true;
    if (isLive == true)
    {
        VoxelEditSession candidate = mSession;
        if (candidate.RequestEdit(request, outError, true, &revision) == false ||
            acceptLiveEdit(foundation::Move(candidate), outError) == false)
        {
            ShowError(outError);
            return false;
        }
    }
    else if (mSession.RequestEdit(request, outError, false, &revision) == false)
    {
        ShowError(outError);
        return false;
    }
    if (outRequestedRevisionOrNull != nullptr)
    {
        *outRequestedRevisionOrNull = revision;
    }
    // CPU acceptance creates one command even if the drawable rebuild fails or is delayed.
    Q_EMIT EditAccepted(revision);
    mHasLastError = false;
    refreshControls();
    if (isLive == false && shouldPublishImmediately == true && TryPublishRebuild(revision, outError) == false)
    {
        return false;
    }
    refreshInspection(request.Box.Minimum);
    return true;
}

bool WorldVoxelPanel::hasLiveCollider() const noexcept
{
    return mPreview.isNull() == false && mPreview->IsExploringFirstPerson() == true &&
           mPreview->Scene().StaticColliderEntityIds.contains(mSession.GetEntityKey()) == true;
}

bool WorldVoxelPanel::acceptLiveEdit(VoxelEditSession&& candidate, QString& outError)
{
    RenderScene updated = mPreview->Scene();
    if (candidate.ApplyToRenderScene(mObjectToWorld, updated, outError) == false)
    {
        return false;
    }
    if (mPreview->SetScene(updated, true) == false)
    {
        outError = mPreview->Status();
        return false;
    }
    mSession = foundation::Move(candidate);
    mHasLastError = false;
    mStatusOrNull->setText(mSession.FormatStatusSummary());
    refreshInspection(readRequestFromControls().Box.Minimum);
    refreshControls();
    return true;
}

bool WorldVoxelPanel::ReplayEdits(const QVector<uint64>& revisions, bool isUndo, QString& outError)
{
    if (hasLiveCollider() == false)
    {
        return mSession.Replay(revisions, isUndo, outError);
    }
    VoxelEditSession candidate = mSession;
    return candidate.Replay(revisions, isUndo, outError) == true &&
           candidate.TryPublishPendingRebuild(candidate.GetRequestedRevision(), outError) == true &&
           acceptLiveEdit(foundation::Move(candidate), outError) == true;
}

bool WorldVoxelPanel::TryPublishRebuild(uint64 candidateRevision, QString& outError, bool shouldSimulateFailure)
{
    if (IsOpen() == false || candidateRevision < mAssetRevision)
    {
        // A late completion cannot replace even the current panel's diagnostic.
        outError = QStringLiteral("Ignored a stale rebuild from a previous voxel asset.");
        return false;
    }
    if (hasLiveCollider() == true)
    {
        VoxelEditSession candidate = mSession;
        if (candidate.TryPublishPendingRebuild(candidateRevision, outError, shouldSimulateFailure) == false ||
            acceptLiveEdit(foundation::Move(candidate), outError) == false)
        {
            ShowError(outError);
            return false;
        }
        return true;
    }
    if (mSession.TryPublishPendingRebuild(candidateRevision, outError, shouldSimulateFailure) == false)
    {
        ShowError(outError);
        refreshControls();
        return false;
    }
    mHasLastError = false;
    refreshInspection(readRequestFromControls().Box.Minimum);
    mStatusOrNull->setText(mSession.FormatStatusSummary());
    refreshControls();
    Q_EMIT PreviewSyncRequested();
    return true;
}

bool WorldVoxelPanel::SaveAsset(QString& outError)
{
    if (mSession.Save(outError, *mSaveWriter) == false)
    {
        ShowError(outError);
        return false;
    }
    mHasLastError = false;
    mStatusOrNull->setText(mSession.FormatStatusSummary());
    refreshControls();
    return true;
}

void WorldVoxelPanel::AcknowledgeSave(const QByteArray& savedBytes)
{
    mSession.AcknowledgeSave(savedBytes);
    mHasLastError = false;
    refreshControls();
}

bool WorldVoxelPanel::SaveAsCopy(const QString& projectRelativePath, const QString& absolutePath, QString& outError)
{
    if (mSession.SaveAsCopy(projectRelativePath, absolutePath, outError, *mSaveWriter) == false)
    {
        ShowError(outError);
        return false;
    }
    mHasLastError = false;
    refreshTitle();
    refreshControls();
    return true;
}

bool WorldVoxelPanel::UseAsset(const QString& projectRelativePath)
{
    if (mSession.UseAsset(projectRelativePath) == false)
    {
        return false;
    }
    refreshTitle();
    refreshControls();
    return true;
}

void WorldVoxelPanel::SetSharing(const VoxelAssetUsage& usage, int32 otherEntityCount)
{
    QStringList users = usage.Worlds.first(qMin(usage.Worlds.size(), MAX_NAMED_WORLDS));
    if (usage.Worlds.size() > users.size())
    {
        users.append(QStringLiteral("%1 more World(s)").arg(usage.Worlds.size() - users.size()));
    }
    if (otherEntityCount > 0)
    {
        users.append(QStringLiteral("%1 other entity(s) here").arg(otherEntityCount));
    }
    const bool isShared = users.isEmpty() == false;
    if (isShared == true)
    {
        mSharingOrNull->setText(QStringLiteral("Shared with %1. Saving changes the grid there too; Private Copy "
                                               "edits this entity alone.")
                                    .arg(users.join(QStringLiteral(", "))));
    }
    else if (usage.IsComplete == false)
    {
        mSharingOrNull->setText(QStringLiteral("Not every World in the project could be checked. Others may use this "
                                               "asset; Private Copy edits this entity alone."));
    }
    mSharingOrNull->setVisible(isShared == true || usage.IsComplete == false);
}

void WorldVoxelPanel::SetSaveWriter(SaveFileWriter& inoutWriter) noexcept
{
    mSaveWriter = &inoutWriter;
}

void WorldVoxelPanel::InspectPickedCell(const voxel::VoxelCellCoordinate& cell)
{
    if (mSession.IsOpen() == false)
    {
        return;
    }
    const QSignalBlocker blockX(mMinXOrNull);
    const QSignalBlocker blockY(mMinYOrNull);
    const QSignalBlocker blockZ(mMinZOrNull);
    mMinXOrNull->setValue(static_cast<int32>(cell.X));
    mMinYOrNull->setValue(static_cast<int32>(cell.Y));
    mMinZOrNull->setValue(static_cast<int32>(cell.Z));
    refreshInspection(cell);
}

bool WorldVoxelPanel::SyncToPreview(RenderPreview& inoutPreview, QString& outError)
{
    mPreview = &inoutPreview;
    RenderScene updated = inoutPreview.Scene();
    if (mSession.ApplyToRenderScene(mObjectToWorld, updated, outError) == false)
    {
        ShowError(outError);
        return false;
    }
    if (inoutPreview.SetScene(updated, true) == false)
    {
        outError = inoutPreview.Status();
        ShowError(outError);
        return false;
    }
    return true;
}

void WorldVoxelPanel::ShowError(const QString& message)
{
    mHasLastError = true;
    mStatusOrNull->setText(message);
}

QString WorldVoxelPanel::GetStatusText() const
{
    return mStatusOrNull != nullptr ? mStatusOrNull->text() : QString();
}

QString WorldVoxelPanel::GetInspectionText() const
{
    return mInspectionOrNull != nullptr ? mInspectionOrNull->text() : QString();
}

void WorldVoxelPanel::applyFromControls()
{
    QString error;
    static_cast<void>(ApplyEdit(readRequestFromControls(), error, true));
}

void WorldVoxelPanel::updateRegionVisibility()
{
    const bool isBox = mRegionModeOrNull->currentIndex() == REGION_BOX;
    mMaxXOrNull->setEnabled(isBox);
    mMaxYOrNull->setEnabled(isBox);
    mMaxZOrNull->setEnabled(isBox);
}

void WorldVoxelPanel::refreshTitle()
{
    mTitleOrNull->setText(
        QStringLiteral("Voxel Editor — %1 (%2)").arg(mSession.GetEntityName(), mSession.GetProjectRelativePath()));
}

void WorldVoxelPanel::refreshPalette()
{
    const QSignalBlocker block(mMaterialOrNull);
    mMaterialOrNull->clear();
    const voxel::VoxelGrid& grid = mSession.GetWorkingGrid();
    for (usize i = 0; i < grid.Palette.GetSize(); ++i)
    {
        const uint16 materialIndex = static_cast<uint16>(i + 1);
        const voxel::VoxelMaterial& entry = grid.Palette[i];
        QPixmap swatch(SWATCH_SIZE, SWATCH_SIZE);
        swatch.fill(QColor(entry.Red, entry.Green, entry.Blue));
        mMaterialOrNull->addItem(QIcon(swatch), FormatMaterialSummary(materialIndex, entry), materialIndex);
    }
}

void WorldVoxelPanel::refreshBounds()
{
    const voxel::VoxelGrid& grid = mSession.GetWorkingGrid();
    const int32 maxX = grid.SizeX > 0 ? static_cast<int32>(grid.SizeX - 1) : 0;
    const int32 maxY = grid.SizeY > 0 ? static_cast<int32>(grid.SizeY - 1) : 0;
    const int32 maxZ = grid.SizeZ > 0 ? static_cast<int32>(grid.SizeZ - 1) : 0;
    for (QSpinBox* spin : {mMinXOrNull, mMaxXOrNull})
    {
        spin->setRange(0, maxX);
    }
    for (QSpinBox* spin : {mMinYOrNull, mMaxYOrNull})
    {
        spin->setRange(0, maxY);
    }
    for (QSpinBox* spin : {mMinZOrNull, mMaxZOrNull})
    {
        spin->setRange(0, maxZ);
    }
}

void WorldVoxelPanel::refreshControls()
{
    const bool isOpen = mSession.IsOpen();
    const bool isRemove = mOperationOrNull->currentIndex() == OPERATION_REMOVE;
    mOperationOrNull->setEnabled(isOpen);
    mRegionModeOrNull->setEnabled(isOpen);
    mMinXOrNull->setEnabled(isOpen);
    mMinYOrNull->setEnabled(isOpen);
    mMinZOrNull->setEnabled(isOpen);
    const bool isBox = isOpen == true && mRegionModeOrNull->currentIndex() == REGION_BOX;
    mMaxXOrNull->setEnabled(isBox);
    mMaxYOrNull->setEnabled(isBox);
    mMaxZOrNull->setEnabled(isBox);
    mMaterialOrNull->setEnabled(isOpen == true && isRemove == false && mMaterialOrNull->count() > 0);
    mApplyOrNull->setEnabled(isOpen);
    mSaveOrNull->setEnabled(mSession.IsDirty());
    mPrivateCopyOrNull->setEnabled(isOpen);
    if (mHasLastError == false && isOpen == true)
    {
        mStatusOrNull->setText(mSession.FormatStatusSummary());
    }
}

void WorldVoxelPanel::refreshInspection(const voxel::VoxelCellCoordinate& cell)
{
    voxel::VoxelCellInspection info;
    if (mSession.InspectCell(cell, info, false) == false)
    {
        mInspectionOrNull->setText(QStringLiteral("Cell out of published grid bounds."));
        return;
    }
    const QString materialText = info.IsOccupied == true ? FormatMaterialSummary(info.Material, info.MaterialValues)
                                                         : QStringLiteral("empty (0)");
    const QString boundsText =
        info.HasDirectionalBounds == true ? QStringLiteral("present") : QStringLiteral("none (LUVOX v1)");
    mInspectionOrNull->setText(
        QStringLiteral("Cell (%1, %2, %3) · block (%4, %5, %6) · chunk (%7, %8, %9) · material %10 · bounds: %11")
            .arg(info.Cell.X)
            .arg(info.Cell.Y)
            .arg(info.Cell.Z)
            .arg(info.Block.X)
            .arg(info.Block.Y)
            .arg(info.Block.Z)
            .arg(info.Chunk.X)
            .arg(info.Chunk.Y)
            .arg(info.Chunk.Z)
            .arg(materialText, boundsText));
}

voxel::VoxelEditRequest WorldVoxelPanel::readRequestFromControls() const
{
    voxel::VoxelEditRequest request;
    switch (mOperationOrNull->currentIndex())
    {
        case OPERATION_REMOVE:
            request.Operation = voxel::VoxelEditOperation::Remove;
            break;
        case OPERATION_PAINT:
            request.Operation = voxel::VoxelEditOperation::Paint;
            break;
        case OPERATION_ADD:
        default:
            request.Operation = voxel::VoxelEditOperation::Add;
            break;
    }
    const voxel::VoxelCellCoordinate minimum
    {
        .X = static_cast<uint32>(mMinXOrNull->value()),
        .Y = static_cast<uint32>(mMinYOrNull->value()),
        .Z = static_cast<uint32>(mMinZOrNull->value()),
    };
    const voxel::VoxelCellCoordinate maximum =
        mRegionModeOrNull->currentIndex() == REGION_BOX
            ? voxel::VoxelCellCoordinate{ .X = static_cast<uint32>(mMaxXOrNull->value()),
                                          .Y = static_cast<uint32>(mMaxYOrNull->value()),
                                          .Z = static_cast<uint32>(mMaxZOrNull->value()), }
            : minimum;
    request.Box = voxel::VoxelCellBox{ .Minimum = minimum, .Maximum = maximum };
    request.Material = static_cast<uint16>(mMaterialOrNull->currentData().toUInt());
    return request;
}
} // namespace ludus::editor
