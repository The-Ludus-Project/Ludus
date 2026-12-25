#pragma once

#include "internal/world_terrain_landforms.h"

#include <ludus/content/terrain/terrain_landforms.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QString>
#include <QWidget>

class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace ludus::editor
{
class TerrainSectionView;

/// What a click or drag on the terrain does while the landform rows own the viewport.
enum class TerrainLandformTool : foundation::uint8
{
    Off,
    DrawRidge,
    DrawValley,
    DrawBasin,
    DrawPlateau,
    MoveControl,
    InsertControl,
    LockHeight,
    Inspect,
};

/// Rows of the Terrain panel that author landform guides.
///
/// The widget owns the draft guides, the guide being drawn and the control being dragged, and nothing else: the panel
/// turns the draft into a recipe, and the World document keeps the only undo history. GUI thread only.
class WorldTerrainLandformEditor final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldTerrainLandformEditor(QWidget* parent);

    /// Show a recipe's guides, turn the tool off and drop unfinished gestures and the section. Emits nothing but
    /// ToolChanged.
    void SetRecipe(const QJsonObject& recipe);
    /// Replace the draft with a recipe's guides, keep the selection and emit Edited.
    void ApplyRecipe(const QJsonObject& recipe);
    /// Write the draft into a recipe. An unchanged draft keeps the stored numbers exactly. Call
    /// SetTerrainRecipeVersion afterwards.
    void WriteRecipe(QJsonObject& inoutRecipe) const;
    /// Tell the tools how large the terrain and its cells are, which sizes new guides and the reach of a click.
    void SetGround(foundation::math::Vector2 extentMetres, foundation::float32 spacingMetres);

    [[nodiscard]] TerrainLandformTool GetTool() const;
    /// Turn the tool off. A guide being drawn is kept when it has enough controls and dropped otherwise.
    void StopTool();
    /// What the next click or drag does, for the panel's status line; empty while the tool is off.
    [[nodiscard]] QString DescribeTool() const;
    /// Whether a guide has controls that are not part of the draft yet.
    [[nodiscard]] bool IsDrawing() const;
    /// Apply a click of a drawing, insert or lock tool.
    /// @param outMessage What happened when the click changed nothing.
    void PlaceAt(foundation::math::Vector2 positionMesh, QString& outMessage);
    /// Start dragging the control under a press.
    /// @return False when no control is within reach.
    [[nodiscard]] bool BeginDrag(foundation::math::Vector2 positionMesh);
    /// Move the dragged control; without a drag this does nothing.
    void DragTo(foundation::math::Vector2 positionMesh);
    /// Keep the dragged control where it is, joined to another guide's control within reach.
    void FinishDrag();
    void CancelDrag();

    /// The guides the viewport draws: the draft with the drag in progress and the guide being drawn.
    [[nodiscard]] TerrainLandformSettings GetShownGuides() const;
    /// Size of a control's marker for this terrain.
    [[nodiscard]] foundation::float32 GetControlRadius() const;
    /// Select a guide of the draft in the list; an index out of range changes nothing.
    void SelectGuide(qsizetype guide);

    /// Whether a point is being inspected; the panel refreshes its section after every preview.
    [[nodiscard]] bool HasInspection() const;
    [[nodiscard]] foundation::math::Vector2 GetInspectedPoint() const;
    [[nodiscard]] const TerrainLandformSection& GetSection() const;
    /// Show the ground at a point and select the guide that produces it.
    void ShowSection(foundation::math::Vector2 positionMesh, const TerrainLandformSection& section);
    void ClearSection();

Q_SIGNALS:
    /// The draft changed and needs a new preview.
    void Edited();
    /// The tool was chosen or turned off.
    void ToolChanged();
    /// Only the guides' outlines changed: a gesture advanced.
    void OutlinesChanged();

private:
    void changeTool();
    void finishDrawing();
    void discardDrawing();
    void rebuildGuides(qsizetype guide, qsizetype entry);
    void rebuildEntries(qsizetype entry);
    void updateFields();
    void applyFields();
    void removeGuide();
    void removeEntry();
    void markEdited(qsizetype guide, qsizetype entry);
    [[nodiscard]] TerrainLandform makeGuide(content::terrain::TerrainLandformKind kind) const;
    /// Whether the tool draws a guide, and which kind.
    [[nodiscard]] bool getDrawnKind(content::terrain::TerrainLandformKind& outKind) const;
    /// Place a control on another guide's control within reach, so branches share one point.
    [[nodiscard]] foundation::math::Vector2 joinControl(foundation::math::Vector2 positionMesh,
                                                        qsizetype ownGuide) const;

    QFormLayout* mForm;
    QComboBox* mTool;
    QPushButton* mFinish;
    QPushButton* mDiscard;
    QListWidget* mGuides;
    QListWidget* mEntries;
    QDoubleSpinBox* mWidth;
    QDoubleSpinBox* mRelief;
    QDoubleSpinBox* mFalloff;
    QDoubleSpinBox* mVariation;
    QSpinBox* mSeed;
    QDoubleSpinBox* mPositionX;
    QDoubleSpinBox* mPositionZ;
    QDoubleSpinBox* mLockRadius;
    QDoubleSpinBox* mLockRelief;
    QPushButton* mRemoveEntry;
    QPushButton* mRemoveGuide;
    TerrainSectionView* mSectionView;
    QLabel* mSectionInfo;
    TerrainLandformSettings mSettings;
    /// Recipe the draft started from.
    QJsonObject mSavedRecipe;
    /// The guide being drawn; it has no controls while nothing is drawn.
    TerrainLandform mDrawn;
    /// The draft with the dragged control moved; meaningful while mDragged is valid.
    TerrainLandformSettings mDragSettings;
    TerrainLandformControl mDragged;
    TerrainLandformSection mSection;
    foundation::math::Vector2 mInspectedMesh{};
    foundation::math::Vector2 mExtentMetres{};
    foundation::float32 mSpacingMetres = 1;
    bool mHasInspection = false;
    bool mIsEdited = false;
};
} // namespace ludus::editor
