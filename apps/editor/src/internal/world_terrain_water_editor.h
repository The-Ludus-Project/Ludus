#pragma once

#include "internal/world_terrain_waterways.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QString>
#include <QWidget>

class QCheckBox;
class QDoubleSpinBox;
class QFormLayout;
class QListWidget;
class QPushButton;

namespace ludus::editor
{
/// Rows of the Terrain panel that author outlets, lakes and crossings.
///
/// The widget owns the draft settings and nothing else: the panel turns them into a recipe, and the World document
/// keeps the only undo history. GUI thread only.
class WorldTerrainWaterEditor final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldTerrainWaterEditor(QWidget* parent);

    /// Show a recipe's authored water and drop any placement in progress. Emits nothing.
    void SetRecipe(const QJsonObject& recipe);
    /// Replace the draft with a recipe's authored water and emit Edited.
    void ApplyRecipe(const QJsonObject& recipe);
    /// Write the draft into a recipe, or remove its payload while authoring is off. An unchanged draft keeps the
    /// stored numbers exactly. Call SetTerrainRecipeVersion afterwards.
    void WriteRecipe(QJsonObject& inoutRecipe) const;
    /// Entries of the recipe given to SetRecipe that WriteRecipe drops because authoring was turned off.
    [[nodiscard]] qsizetype CountDiscardedEntries() const;
    /// Whether the next click on the terrain places a constraint.
    [[nodiscard]] bool IsPlacing() const;
    /// Place the chosen constraint at a clicked point. A crossing takes two points and stays in placement after the
    /// first one.
    void PlaceAt(foundation::math::Vector3 positionMesh);
    void StopPlacing();
    /// What the next click does, for the panel's status line; empty when nothing is being placed.
    [[nodiscard]] QString DescribePlacement() const;

Q_SIGNALS:
    /// The draft changed and needs a new preview.
    void Edited();
    /// Placement started, advanced or stopped.
    void PlacementChanged();

private:
    void beginPlacement(TerrainWaterConstraint kind, bool isStarting);
    void rebuildList(qsizetype selectedRow);
    void updateFields();
    void applyFields();
    void removeSelected();
    void markEdited(qsizetype selectedRow);
    /// Kind and index within its kind of a list row.
    [[nodiscard]] bool findEntry(qsizetype row, TerrainWaterConstraint& outKind, qsizetype& outIndex) const;

    QCheckBox* mAuthor;
    QWidget* mRows;
    QFormLayout* mForm;
    QListWidget* mList;
    QPushButton* mAddOutlet;
    QPushButton* mAddLake;
    QPushButton* mAddCrossing;
    QPushButton* mRemove;
    QDoubleSpinBox* mPositionX;
    QDoubleSpinBox* mPositionZ;
    QDoubleSpinBox* mToX;
    QDoubleSpinBox* mToZ;
    QDoubleSpinBox* mLevel;
    QDoubleSpinBox* mRadius;
    QDoubleSpinBox* mBank;
    QDoubleSpinBox* mCut;
    TerrainWaterwaySettings mSettings;
    /// Recipe the draft started from.
    QJsonObject mSavedRecipe;
    TerrainWaterConstraint mPlacing = TerrainWaterConstraint::Outlet;
    foundation::math::Vector2 mCrossingStartMesh{};
    bool mIsPlacing = false;
    bool mHasCrossingStart = false;
    bool mIsEdited = false;
};
} // namespace ludus::editor
