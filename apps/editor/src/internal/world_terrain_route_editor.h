#pragma once

#include "internal/world_terrain_routes.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QMenu;
class QPushButton;

namespace ludus::editor
{
class WorldSettlementEditor;

/// What the next click on the terrain places for the planned routes.
enum class TerrainRouteTool : foundation::uint8
{
    None,
    Anchor,
    Junction,
    Route,
    Waypoint,
    Area,
};

/// Rows of the Terrain panel that plan roads and trails.
///
/// The widget owns the draft settings and shows the last solve; the panel turns the draft into a recipe and runs the
/// solve, and the World document keeps the only undo history. GUI thread only.
class WorldTerrainRouteEditor final : public QWidget
{
    Q_OBJECT

public:
    /// Numbers of a route class that the panel edits.
    static constexpr foundation::usize RULE_COUNT = 11;

    explicit WorldTerrainRouteEditor(QWidget* parent);

    /// Show a recipe's planned routes, forget the last solve and drop any placement in progress. Emits nothing.
    void SetRecipe(const QJsonObject& recipe);
    /// Replace the draft and emit Edited.
    void ApplySettings(const TerrainRouteSettings& settings);
    /// Write the draft into a recipe, or remove its payload while planning is off. An unchanged draft keeps the stored
    /// numbers exactly. Call SetTerrainRecipeVersion afterwards.
    void WriteRecipe(QJsonObject& inoutRecipe) const;
    /// Places, routes and areas of the recipe given to SetRecipe that WriteRecipe drops because planning was turned
    /// off.
    [[nodiscard]] qsizetype CountDiscardedEntries() const;
    /// Whether planning is on.
    [[nodiscard]] bool IsPlanning() const;
    /// Class of new routes.
    [[nodiscard]] TerrainRouteClassKind GetNewRouteClass() const;

    /// Show the solve of the current draft.
    void SetBuild(TerrainRouteBuild&& build);
    /// Say why the draft has no current solve. The lines of the last one stay until SetBuild replaces them.
    void SetPending(const QString& message);
    /// Status of the selected district and parcel for the terrain viewport.
    [[nodiscard]] QString DescribeSettlement() const;
    /// Lines of the last solve in terrain-local space, with the selected entry emphasised.
    [[nodiscard]] QList<QList<foundation::math::Vector3>> CollectLines() const;

    /// Whether the next click on the terrain places something.
    [[nodiscard]] bool IsPlacing() const;
    /// Place the chosen entry at a clicked point. A route takes two points, each choosing the nearest place.
    void PlaceAt(foundation::math::Vector3 positionMesh);
    void StopPlacing();
    /// What the next click does, for the panel's status line; empty when nothing is being placed.
    [[nodiscard]] QString DescribePlacement() const;

Q_SIGNALS:
    /// The draft changed and needs a new preview and solve.
    void Edited();
    /// Placement started, advanced or stopped.
    void PlacementChanged();
    /// The lines to draw changed without an edit.
    void LinesChanged();
    /// The author asked for a proposal on the current draft.
    void ProposalRequested();

private:
    enum class EntryKind : foundation::uint8
    {
        None,
        Place,
        Route,
        Waypoint,
        Area,
    };
    /// One row of the list.
    struct Entry final
    {
        EntryKind Kind = EntryKind::None;
        /// Index into the settings' places, routes or areas.
        qsizetype Index = 0;
        /// Index into the route's waypoints for Waypoint.
        qsizetype Waypoint = 0;
        bool operator==(const Entry&) const = default;
    };

    [[nodiscard]] QPushButton* makeTool(TerrainRouteTool tool, const QString& name, const QString& label);
    void beginPlacement(TerrainRouteTool tool, bool isStarting);
    void placeWaypoint(foundation::math::Vector2 pointMesh);
    /// Returns true when the click completed a route.
    [[nodiscard]] bool placeRouteEnd(foundation::math::Vector2 pointMesh);
    [[nodiscard]] Entry getSelected() const;
    /// Entry of the place or route with this ID, or none.
    [[nodiscard]] Entry findEntry(foundation::uint32 id) const;
    [[nodiscard]] foundation::uint32 getSelectedId() const;
    [[nodiscard]] const TerrainRouteReport* findReport(foundation::uint32 id) const;
    /// Position of a place, waypoint or area; null for a route.
    [[nodiscard]] foundation::math::Vector2* findPosition(const Entry& entry);
    void rebuildList(const Entry& selected);
    void updateFields();
    void updateReport();
    void updateRules();
    void applyFields();
    void applyRules();
    void removeSelected();
    void confirmRepair(const TerrainRouteRepair& repair);
    void markEdited(const Entry& selected);

    QCheckBox* mPlan;
    QWidget* mRows;
    QFormLayout* mForm;
    QList<QPushButton*> mTools;
    QComboBox* mNewClass;
    QPushButton* mPropose;
    QListWidget* mList;
    QLineEdit* mName;
    QDoubleSpinBox* mPositionX;
    QDoubleSpinBox* mPositionZ;
    QDoubleSpinBox* mRadius;
    QComboBox* mClass;
    QCheckBox* mLocked;
    QPushButton* mRemove;
    QLabel* mReport;
    QPushButton* mRepair;
    QMenu* mRepairMenu;
    WorldSettlementEditor* mSettlement;
    QCheckBox* mShowRules;
    QComboBox* mRulesClass;
    QComboBox* mCrossing;
    foundation::StaticArray<QDoubleSpinBox*, RULE_COUNT> mRules{};
    QPushButton* mRestoreRules;
    TerrainRouteSettings mSettings;
    /// Recipe the draft started from.
    QJsonObject mSavedRecipe;
    QList<Entry> mEntries;
    TerrainRouteBuild mBuild;
    QString mPendingMessage;
    TerrainRouteTool mTool = TerrainRouteTool::None;
    /// First place of the route being added.
    foundation::uint32 mRouteStart = content::terrain::TERRAIN_ROUTE_NONE;
    /// Counts drafts, so a confirmation never applies to another one.
    foundation::uint64 mRevision = 0;
    bool mIsEdited = false;
};
} // namespace ludus::editor
