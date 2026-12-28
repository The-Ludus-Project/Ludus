#pragma once

#include "internal/world_foliage.h"
#include "internal/world_foliage_build.h"
#include "internal/world_terrain.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace ludus::editor
{
/// What a press on the terrain does in the Paint Foliage dock.
enum class WorldFoliageTool : foundation::uint8
{
    Off,
    Paint,   ///< Drag to blend the layer's coverage toward the amount.
    Erase,   ///< Drag to keep ground free of the layer.
    Inspect, ///< Click to read the nearest plant.
};

/// The Paint Foliage rows of the Terrain panel: layers, brush, removed plants and what the last stroke produced.
///
/// The widget keeps only the settings the author is drafting. Strokes, layers and removed plants go straight into the
/// recipe the panel prepares and commits, so the World document owns the only undo history. GUI thread only.
class WorldTerrainFoliageEditor final : public QWidget
{
    Q_OBJECT

public:
    explicit WorldTerrainFoliageEditor(QWidget* parent);

    /// Show a recipe's foliage and drop every drafted setting. Emits nothing.
    void SetRecipe(const QJsonObject& recipe);
    /// Show a newer committed recipe and keep the drafted settings of the layers it still has. Emits nothing.
    void RebaseRecipe(const QJsonObject& recipe);
    /// Replace the draft with a repaired recipe's foliage and emit Edited.
    void ApplyRecipe(const QJsonObject& recipe);
    /// Write the drafted settings over the recipe's own foliage. Without a draft the payload stays exact.
    void WriteRecipe(QJsonObject& inoutRecipe) const;
    /// Show the plants of the ready view.
    void SetBuild(const WorldFoliageBuild& build);

    [[nodiscard]] WorldFoliageTool GetTool() const;
    /// Whether a drag on the terrain paints or erases.
    [[nodiscard]] bool IsBrushing() const;
    [[nodiscard]] foundation::float32 GetRadius() const;
    void StopTool();
    /// What the tool does next, naming the layer it changes.
    [[nodiscard]] QString DescribeTool() const;
    /// The tool and the layer it changes, for the label above the viewport. Empty without a tool.
    [[nodiscard]] QString DescribeTarget() const;
    /// What a drag in progress does to which layer.
    [[nodiscard]] QString DescribeLiveStroke() const;

    /// Append a dragged stroke to the selected layer of a recipe.
    /// @param points Terrain-local [X, Z] pairs of the drag.
    /// @param outError The next step on failure, which preserves inoutRecipe.
    [[nodiscard]] bool AppendStroke(const QJsonArray& points, QJsonObject& inoutRecipe, QString& outError);
    /// Apply the change that StepRequested announced to a recipe.
    /// @param outError The next step on failure, which preserves inoutRecipe.
    [[nodiscard]] bool ApplyStep(QJsonObject& inoutRecipe, QString& outError);
    /// Explain the last stroke against the ground and plants that include it.
    void ReportStroke(const TerrainBuild& terrain, const WorldFoliageBuild& build, const QJsonObject& recipe);
    /// Forget a stroke that was cancelled or refused.
    void DropStroke();
    /// Select the plant nearest to a clicked point.
    void InspectAt(foundation::math::Vector3 positionMesh, const WorldFoliageBuild& build);
    /// Border of the last stroke, crosses over ground that grows nothing in it, and the inspected plant.
    [[nodiscard]] const QList<QList<foundation::math::Vector3>>& GetOverlayLines() const noexcept;

Q_SIGNALS:
    /// A drafted setting changed and needs a new preview.
    void Edited();
    /// Another tool or brush size was chosen.
    void ToolChanged();
    /// GetOverlayLines changed.
    void LinesChanged();
    /// The author asked for one finished change: adding or removing a layer, or removing or restoring plants.
    void StepRequested();

private:
    enum class Step : foundation::uint8
    {
        None,
        AddLayer,
        RemoveLayer,
        RemovePlant,
        RestorePlants,
    };
    /// Drafted settings of one layer.
    struct LayerDraft final
    {
        foundation::float32 Density = 0;
        foundation::float32 Coverage = 0;
        foundation::float32 MaximumRise = 0;
        foundation::int32 Seed = 0;
    };

    void rebuildList(foundation::uint16 selectedLayerId);
    void updateFields();
    void applyFields();
    [[nodiscard]] static bool isSaved(const LayerDraft& draft, const WorldFoliageLayer& layer) noexcept;
    void requestStep(Step step);
    void clearInspection();
    void updateLines();
    [[nodiscard]] foundation::uint16 getSelectedLayerId() const;
    [[nodiscard]] const WorldFoliageLayer* findSelectedLayerOrNull() const;
    [[nodiscard]] qsizetype countRemovals(foundation::uint16 layerId) const;
    /// Saved settings with the drafted values.
    [[nodiscard]] WorldFoliageSettings makeSettings(const WorldFoliageSettings& saved) const;

    QFormLayout* mForm;
    QListWidget* mLayers;
    QComboBox* mSpecies;
    QPushButton* mAdd;
    QPushButton* mRemoveLayer;
    QComboBox* mTool;
    QDoubleSpinBox* mRadius;
    QDoubleSpinBox* mAmount;
    QCheckBox* mReplant;
    QLabel* mReport;
    QPushButton* mRemovePlant;
    QPushButton* mRestorePlants;
    QDoubleSpinBox* mDensity;
    QDoubleSpinBox* mCoverage;
    QDoubleSpinBox* mMaximumRise;
    QSpinBox* mSeed;
    QLabel* mCookInfo;

    WorldFoliageSettings mSaved;
    QHash<foundation::uint16, LayerDraft> mDrafts;
    /// Payload of an accepted repair, which replaces the recipe's own until the next commit.
    QJsonObject mRepairedPayload;
    WorldFoliageBuild mBuild;
    WorldFoliageStroke mLastStroke;
    foundation::uint16 mLastStrokeLayer = 0;
    content::foliage_cook::FoliageCandidateKey mInspectedKey{};
    QList<QList<foundation::math::Vector3>> mStrokeLinesMesh;
    QList<QList<foundation::math::Vector3>> mPlantLinesMesh;
    QList<QList<foundation::math::Vector3>> mLinesMesh;
    Step mStep = Step::None;
    bool mHasInspectedPlant = false;
};
} // namespace ludus::editor
