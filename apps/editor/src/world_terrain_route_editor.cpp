#include "internal/world_terrain_route_editor.h"

#include "internal/world_settlement_editor.h"
#include "internal/world_settlements.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::Move;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

constexpr float32 NEW_AREA_RADIUS_METRES = 5;
constexpr int32 POSITION_DECIMAL_PLACES = 3;
constexpr float64 POSITION_STEP_METRES = 0.25;
constexpr float64 MINIMUM_POSITIVE_METRES = 0.001;
/// Half of the largest terrain extent.
constexpr float64 MAX_POSITION_METRES = 128;
constexpr int32 VISIBLE_LIST_ROWS = 8;
constexpr float64 PERCENT = 100;
constexpr float64 MAX_RULE_METRES = 256;
constexpr float64 MAX_RULE_COST = 10000;
constexpr float64 MINIMUM_GRADE_PERCENT = 0.1;
constexpr float64 MAX_GRADE_PERCENT = PERCENT * static_cast<float64>(terrain::MAX_TERRAIN_ROUTE_GRADE);

/// A number of a route class in the panel.
struct RuleField final
{
    const char* ObjectName;
    const char* Label;
    const char* Help;
    float32 terrain::TerrainRouteClass::* Member;
    float64 Minimum;
    float64 Maximum;
    /// Shown value of one stored unit.
    float64 Scale;
};
constexpr foundation::StaticArray<RuleField, WorldTerrainRouteEditor::RULE_COUNT> RULES{
    RuleField{"Width",
              "Width (m)",
              "Width of the level surface.",
              &terrain::TerrainRouteClass::WidthMetres,
              MINIMUM_POSITIVE_METRES,
              MAX_RULE_METRES,
              1},
    RuleField{"Grade",
              "Steepest grade (%)",
              "Largest climb per distance along the route.",
              &terrain::TerrainRouteClass::MaximumGrade,
              MINIMUM_GRADE_PERCENT,
              MAX_GRADE_PERCENT,
              PERCENT},
    RuleField{"BendRadius",
              "Bend radius (m)",
              "Smallest radius of a bend. Sharper turns become switchbacks on level ground.",
              &terrain::TerrainRouteClass::MinimumBendRadiusMetres,
              0,
              MAX_RULE_METRES,
              1},
    RuleField{"Earthwork",
              "Cut or fill limit (m)",
              "Largest height the ground may be cut or filled anywhere across the width.",
              &terrain::TerrainRouteClass::MaximumEarthworkMetres,
              0,
              MAX_RULE_METRES,
              1},
    RuleField{"Span",
              "Longest crossing (m)",
              "Largest distance between the dry banks of a crossing.",
              &terrain::TerrainRouteClass::MaximumSpanMetres,
              0,
              MAX_RULE_METRES,
              1},
    RuleField{"FordDepth",
              "Deepest ford (m)",
              "Deepest water a ford may pass.",
              &terrain::TerrainRouteClass::MaximumFordDepthMetres,
              0,
              MAX_RULE_METRES,
              1},
    RuleField{"ClimbCost",
              "Climb cost (m/m)",
              "Extra route worth avoiding one metre of climb or descent.",
              &terrain::TerrainRouteClass::ClimbCost,
              0,
              MAX_RULE_COST,
              1},
    RuleField{"EarthworkCost",
              "Earthwork cost (m/m³)",
              "Extra route worth avoiding one cubic metre of cut or fill.",
              &terrain::TerrainRouteClass::EarthworkCost,
              0,
              MAX_RULE_COST,
              1},
    RuleField{"CrossingCost",
              "Crossing cost (m)",
              "Extra route worth avoiding one crossing.",
              &terrain::TerrainRouteClass::CrossingCost,
              0,
              MAX_RULE_COST,
              1},
    RuleField{"CrossingCostPerMetre",
              "Crossing cost per metre",
              "Cost of one metre of crossing compared with one metre of level route.",
              &terrain::TerrainRouteClass::CrossingCostPerMetre,
              1,
              MAX_RULE_COST,
              1},
    RuleField{"SwitchbackCost",
              "Switchback cost (m)",
              "Extra route worth avoiding one switchback.",
              &terrain::TerrainRouteClass::SwitchbackCost,
              0,
              MAX_RULE_COST,
              1}};

QDoubleSpinBox* MakeSpin(QWidget* parent, const QString& name, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* spin = new QDoubleSpinBox(parent);
    spin->setObjectName(name);
    spin->setDecimals(POSITION_DECIMAL_PLACES);
    spin->setRange(minimum, maximum);
    spin->setSingleStep(POSITION_STEP_METRES);
    spin->setKeyboardTracking(false);
    return spin;
}

void ShowValue(QDoubleSpinBox* spin, float32 value, float64 scale = 1)
{
    const QSignalBlocker blocker(spin);
    spin->setValue(static_cast<float64>(value) * scale);
}

/// Keep the stored number when the field still shows it, so opening a draft never rounds it. Returns true on a change.
[[nodiscard]] bool ReadValue(const QDoubleSpinBox* spin, float32& inoutValue, float64 scale = 1)
{
    if (spin->text() == spin->textFromValue(static_cast<float64>(inoutValue) * scale))
    {
        return false;
    }
    inoutValue = static_cast<float32>(spin->value() / scale);
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then its visible label.
QComboBox* MakeClassChoice(QWidget* parent, const QString& name, const QString& label)
{
    QComboBox* choice = new QComboBox(parent);
    choice->setObjectName(name);
    choice->setAccessibleName(label);
    choice->addItem(QStringLiteral("Road"));
    choice->addItem(QStringLiteral("Trail"));
    return choice;
}

[[nodiscard]] TerrainRouteClassKind GetClass(const QComboBox* choice)
{
    return choice->currentIndex() == static_cast<int32>(TerrainRouteClassKind::Trail) ? TerrainRouteClassKind::Trail
                                                                                      : TerrainRouteClassKind::Road;
}

void SelectIndex(QComboBox* choice, int32 index)
{
    const QSignalBlocker blocker(choice);
    choice->setCurrentIndex(index);
}

[[nodiscard]] float32 MeasureDistance(math::Vector2 from, math::Vector2 to)
{
    const math::Vector2 step = to - from;
    return math::Sqrt(math::Dot(step, step));
}

[[nodiscard]] math::Vector2 FindPlacePosition(const TerrainRouteSettings& settings, uint32 id)
{
    for (const TerrainRoutePlace& place : settings.Places)
    {
        if (place.NodeMesh.Id == id)
        {
            return place.NodeMesh.PositionMetres;
        }
    }
    return {};
}

[[nodiscard]] qsizetype CountWaypoints(const TerrainRouteSettings& settings)
{
    qsizetype count = 0;
    for (const TerrainPlannedRoute& route : settings.Routes)
    {
        count += route.WaypointsMesh.size();
    }
    return count;
}
} // namespace

WorldTerrainRouteEditor::WorldTerrainRouteEditor(QWidget* parent)
    : QWidget(parent), mPlan(new QCheckBox(QStringLiteral("Plan roads and trails"), this)), mRows(new QWidget(this)),
      mForm(new QFormLayout(mRows)),
      mNewClass(MakeClassChoice(mRows, QStringLiteral("worldTerrainRouteNewClass"), QStringLiteral("New routes"))),
      mPropose(new QPushButton(QStringLiteral("Propose network"), mRows)), mList(new QListWidget(mRows)),
      mName(new QLineEdit(mRows)),
      mPositionX(MakeSpin(mRows, QStringLiteral("worldTerrainRouteX"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mPositionZ(MakeSpin(mRows, QStringLiteral("worldTerrainRouteZ"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mRadius(MakeSpin(mRows,
                       QStringLiteral("worldTerrainRouteRadius"),
                       MINIMUM_POSITIVE_METRES,
                       MAX_TERRAIN_PROTECTED_RADIUS_METRES)),
      mClass(MakeClassChoice(mRows, QStringLiteral("worldTerrainRouteClass"), QStringLiteral("Class"))),
      mLocked(new QCheckBox(QStringLiteral("Keep when proposing"), mRows)), mRemove(new QPushButton(mRows)),
      mReport(new QLabel(mRows)), mRepair(new QPushButton(QStringLiteral("Change a rule…"), mRows)),
      mRepairMenu(new QMenu(this)), mSettlement(new WorldSettlementEditor(mRows)),
      mShowRules(new QCheckBox(QStringLiteral("Edit road and trail rules"), mRows)),
      mRulesClass(MakeClassChoice(mRows, QStringLiteral("worldTerrainRouteRulesClass"), QStringLiteral("Rules for"))),
      mCrossing(new QComboBox(mRows)), mRestoreRules(new QPushButton(QStringLiteral("Restore default rules"), mRows))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mPlan->setObjectName(QStringLiteral("worldTerrainRoutePlan"));
    mPlan->setToolTip(QStringLiteral("Connect named places with road and trail proposals. Planning draws lines and "
                                     "saves them with the terrain. It never changes the ground."));
    layout->addWidget(mPlan);
    layout->addWidget(mRows);
    mForm->setContentsMargins(0, 0, 0, 0);
    // The panel column is narrow, so the actions stack and long rows wrap instead of scrolling sideways.
    mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mForm->addRow(makeTool(TerrainRouteTool::Anchor, QStringLiteral("AddAnchor"), QStringLiteral("Place anchor")));
    mForm->addRow(
        makeTool(TerrainRouteTool::Junction, QStringLiteral("AddJunction"), QStringLiteral("Place junction")));
    mForm->addRow(makeTool(TerrainRouteTool::Area, QStringLiteral("AddArea"), QStringLiteral("Protect area")));
    mForm->addRow(QStringLiteral("New routes"), mNewClass);
    mPropose->setObjectName(QStringLiteral("worldTerrainRoutePropose"));
    mPropose->setToolTip(QStringLiteral("Connect every anchor. Kept junctions, kept routes and routes with waypoints "
                                        "stay; other junctions and routes are replaced."));
    mForm->addRow(mPropose);
    mForm->addRow(makeTool(TerrainRouteTool::Route, QStringLiteral("AddRoute"), QStringLiteral("Add route")));
    mList->setObjectName(QStringLiteral("worldTerrainRouteList"));
    mList->setAccessibleName(QStringLiteral("Places, routes and protected areas"));
    mList->setFixedHeight(fontMetrics().lineSpacing() * VISIBLE_LIST_ROWS);
    mForm->addRow(mList);
    mReport->setObjectName(QStringLiteral("worldTerrainRouteReport"));
    mReport->setWordWrap(true);
    mReport->setTextFormat(Qt::PlainText);
    mReport->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mForm->addRow(mReport);
    mRepair->setObjectName(QStringLiteral("worldTerrainRouteRepair"));
    mRepair->setMenu(mRepairMenu);
    mForm->addRow(mRepair);
    mForm->addRow(makeTool(TerrainRouteTool::Waypoint, QStringLiteral("AddWaypoint"), QStringLiteral("Add waypoint")));
    mName->setObjectName(QStringLiteral("worldTerrainRouteName"));
    mName->setMaxLength(static_cast<int32>(MAX_TERRAIN_ROUTE_NAME_LENGTH));
    mForm->addRow(QStringLiteral("Name"), mName);
    mForm->addRow(QStringLiteral("X (m)"), mPositionX);
    mForm->addRow(QStringLiteral("Z (m)"), mPositionZ);
    mForm->addRow(QStringLiteral("Radius (m)"), mRadius);
    mForm->addRow(QStringLiteral("Class"), mClass);
    mLocked->setObjectName(QStringLiteral("worldTerrainRouteLocked"));
    mForm->addRow(mLocked);
    mRemove->setObjectName(QStringLiteral("worldTerrainRouteRemove"));
    mForm->addRow(mSettlement);
    connect(mSettlement, &WorldSettlementEditor::SelectionChanged, this, &WorldTerrainRouteEditor::LinesChanged);
    connect(mSettlement, &WorldSettlementEditor::Edited, this, [this](const SettlementSettings& settings) {
        const Entry selected = getSelected();
        if (selected.Kind == EntryKind::Place)
        {
            mSettings.Places[selected.Index].Settlement = settings;
            markEdited(selected);
        }
    });
    mForm->addRow(mRemove);
    mShowRules->setObjectName(QStringLiteral("worldTerrainRouteShowRules"));
    mForm->addRow(mShowRules);
    mForm->addRow(QStringLiteral("Rules for"), mRulesClass);
    mCrossing->setObjectName(QStringLiteral("worldTerrainRouteCrossing"));
    // Items follow content::terrain::TerrainCrossingPolicy.
    mCrossing->addItem(QStringLiteral("Avoid water"));
    mCrossing->addItem(QStringLiteral("Ford"));
    mCrossing->addItem(QStringLiteral("Bridge"));
    for (usize index = 0; index < RULE_COUNT; ++index)
    {
        const RuleField& rule = RULES[index];
        mRules[index] = MakeSpin(mRows,
                                 QStringLiteral("worldTerrainRouteRule") + QLatin1StringView(rule.ObjectName),
                                 rule.Minimum,
                                 rule.Maximum);
        mRules[index]->setToolTip(QString::fromUtf8(rule.Help));
        if (rule.Member == &terrain::TerrainRouteClass::MaximumSpanMetres)
        {
            mForm->addRow(QStringLiteral("Water"), mCrossing);
        }
        mForm->addRow(QString::fromUtf8(rule.Label), mRules[index]);
        connect(mRules[index], &QDoubleSpinBox::valueChanged, this, &WorldTerrainRouteEditor::applyRules);
    }
    mRestoreRules->setObjectName(QStringLiteral("worldTerrainRouteRestoreRules"));
    mForm->addRow(mRestoreRules);

    connect(mPlan, &QCheckBox::toggled, this, [this]() {
        StopPlacing();
        updateFields();
        Q_EMIT Edited();
        Q_EMIT LinesChanged();
    });
    connect(mPropose, &QPushButton::clicked, this, [this]() {
        StopPlacing();
        Q_EMIT ProposalRequested();
    });
    connect(mList, &QListWidget::currentRowChanged, this, [this]() {
        updateFields();
        Q_EMIT LinesChanged();
    });
    connect(mRemove, &QPushButton::clicked, this, &WorldTerrainRouteEditor::removeSelected);
    connect(mName, &QLineEdit::editingFinished, this, &WorldTerrainRouteEditor::applyFields);
    for (QDoubleSpinBox* spin : {mPositionX, mPositionZ, mRadius})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, &WorldTerrainRouteEditor::applyFields);
    }
    connect(mClass, &QComboBox::currentIndexChanged, this, &WorldTerrainRouteEditor::applyFields);
    connect(mLocked, &QCheckBox::toggled, this, &WorldTerrainRouteEditor::applyFields);
    connect(mShowRules, &QCheckBox::toggled, this, &WorldTerrainRouteEditor::updateRules);
    connect(mRulesClass, &QComboBox::currentIndexChanged, this, &WorldTerrainRouteEditor::updateRules);
    connect(mCrossing, &QComboBox::currentIndexChanged, this, &WorldTerrainRouteEditor::applyRules);
    connect(mRestoreRules, &QPushButton::clicked, this, [this]() {
        mSettings.Classes = TerrainRouteSettings{}.Classes;
        markEdited(getSelected());
    });
    updateFields();
    updateRules();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the object name, then its visible label.
QPushButton* WorldTerrainRouteEditor::makeTool(TerrainRouteTool tool, const QString& name, const QString& label)
{
    QPushButton* button = new QPushButton(label, mRows);
    button->setObjectName(QStringLiteral("worldTerrainRoute") + name);
    button->setCheckable(true);
    button->setProperty("tool", static_cast<int32>(tool));
    connect(button, &QPushButton::clicked, this, [this, tool](bool isChecked) { beginPlacement(tool, isChecked); });
    mTools.append(button);
    return button;
}

void WorldTerrainRouteEditor::SetRecipe(const QJsonObject& recipe)
{
    TerrainRouteSettings settings;
    QString error;
    // A payload this editor cannot read stays in the recipe untouched, and the preview reports why.
    static_cast<void>(ReadTerrainRoutes(recipe, settings, error));
    mSettings = Move(settings);
    mSavedRecipe = recipe;
    mIsEdited = false;
    ++mRevision;
    mBuild = {};
    mPendingMessage = QStringLiteral("Routes update when the terrain preview is ready.");
    StopPlacing();
    const QSignalBlocker planBlocker(mPlan);
    mPlan->setChecked(recipe.contains(TERRAIN_ROUTES_FIELD));
    const QSignalBlocker rulesBlocker(mShowRules);
    mShowRules->setChecked(false);
    rebuildList({});
    updateRules();
}

void WorldTerrainRouteEditor::ApplySettings(const TerrainRouteSettings& settings)
{
    const uint32 id = getSelectedId();
    mSettings = settings;
    markEdited(findEntry(id));
}

void WorldTerrainRouteEditor::WriteRecipe(QJsonObject& inoutRecipe) const
{
    if (mPlan->isChecked() == false)
    {
        inoutRecipe.remove(TERRAIN_ROUTES_FIELD);
    }
    else if (mIsEdited == false && mSavedRecipe.contains(TERRAIN_ROUTES_FIELD) == true)
    {
        inoutRecipe.insert(TERRAIN_ROUTES_FIELD, mSavedRecipe.value(TERRAIN_ROUTES_FIELD));
    }
    else
    {
        WriteTerrainRoutes(mSettings, inoutRecipe);
    }
}

qsizetype WorldTerrainRouteEditor::CountDiscardedEntries() const
{
    if (mPlan->isChecked() == true)
    {
        return 0;
    }
    // Count what the World holds, not entries placed and dropped within this draft.
    TerrainRouteSettings saved;
    QString error;
    static_cast<void>(ReadTerrainRoutes(mSavedRecipe, saved, error));
    return saved.Places.size() + saved.Routes.size() + saved.AreasMesh.size();
}

bool WorldTerrainRouteEditor::IsPlanning() const
{
    return mPlan->isChecked();
}

TerrainRouteClassKind WorldTerrainRouteEditor::GetNewRouteClass() const
{
    return GetClass(mNewClass);
}

void WorldTerrainRouteEditor::SetBuild(TerrainRouteBuild&& build)
{
    mBuild = Move(build);
    mPendingMessage.clear();
    rebuildList(getSelected());
    Q_EMIT LinesChanged();
}

void WorldTerrainRouteEditor::SetPending(const QString& message)
{
    if (mPendingMessage == message)
    {
        return;
    }
    mPendingMessage = message;
    rebuildList(getSelected());
}

QList<QList<math::Vector3>> WorldTerrainRouteEditor::CollectLines() const
{
    if (mPlan->isChecked() == false)
    {
        return {};
    }
    QList<QList<math::Vector3>> linesMesh = mBuild.AreaLinesMesh;
    for (const TerrainRouteReport& report : mBuild.Reports)
    {
        linesMesh.append(report.LinesMesh);
        if (report.Id == getSelectedId())
        {
            linesMesh.append(report.SelectedLinesMesh);
            for (const SettlementParcel& parcel : report.Settlement.Parcels)
            {
                if (parcel.Number == mSettlement->GetParcelNumber() && parcel.LinesMesh.isEmpty() == false)
                {
                    QList<math::Vector3> highlight = parcel.LinesMesh.first();
                    for (math::Vector3& positionMesh : highlight)
                    {
                        positionMesh.Y += 0.5F;
                    }
                    linesMesh.append(highlight);
                    if (parcel.PathMesh.isEmpty() == false)
                    {
                        linesMesh.append(parcel.PathMesh);
                    }
                }
            }
        }
    }
    return linesMesh;
}

QString WorldTerrainRouteEditor::DescribeSettlement() const
{
    const TerrainRouteReport* reportOrNull = findReport(getSelectedId());
    if (IsPlanning() == false || reportOrNull == nullptr || mPendingMessage.isEmpty() == false ||
        reportOrNull->Settlement.Parcels.isEmpty() == true)
    {
        return {};
    }
    const SettlementPlan& plan = reportOrNull->Settlement;
    for (const SettlementParcel& parcel : plan.Parcels)
    {
        if (parcel.Number == mSettlement->GetParcelNumber())
        {
            const QString state = parcel.Conflict.isEmpty() == true ? DescribeUse(parcel.Use) : parcel.Conflict;
            return QStringLiteral("%1 · %2 · %3").arg(DescribeParcel(parcel.Number), state, plan.Summary);
        }
    }
    return plan.Summary;
}

bool WorldTerrainRouteEditor::IsPlacing() const
{
    return mTool != TerrainRouteTool::None;
}

void WorldTerrainRouteEditor::PlaceAt(math::Vector3 positionMesh)
{
    const math::Vector2 pointMesh{positionMesh.X, positionMesh.Z};
    Entry placed;
    switch (mTool)
    {
        case TerrainRouteTool::None:
            return;
        case TerrainRouteTool::Anchor:
        case TerrainRouteTool::Junction: {
            const bool isAnchor = mTool == TerrainRouteTool::Anchor;
            TerrainRoutePlace place;
            place.NodeMesh.Id = mSettings.NextId++;
            place.NodeMesh.Kind =
                isAnchor == true ? terrain::TerrainRouteNodeKind::Anchor : terrain::TerrainRouteNodeKind::Junction;
            // A proposal must keep what the author placed; it always keeps anchors.
            place.NodeMesh.IsLocked = isAnchor == false;
            place.NodeMesh.PositionMetres = pointMesh;
            mSettings.Places.append(Move(place));
            placed = { .Kind = EntryKind::Place, .Index = mSettings.Places.size() - 1 };
            break;
        }
        case TerrainRouteTool::Area:
            mSettings.AreasMesh.append({ .CentreMetres = pointMesh, .RadiusMetres = NEW_AREA_RADIUS_METRES });
            placed = { .Kind = EntryKind::Area, .Index = mSettings.AreasMesh.size() - 1 };
            break;
        case TerrainRouteTool::Waypoint:
            placeWaypoint(pointMesh);
            return;
        case TerrainRouteTool::Route:
            if (placeRouteEnd(pointMesh) == false)
            {
                Q_EMIT PlacementChanged();
                return;
            }
            placed = { .Kind = EntryKind::Route, .Index = mSettings.Routes.size() - 1 };
            break;
    }
    StopPlacing();
    markEdited(placed);
}

void WorldTerrainRouteEditor::placeWaypoint(math::Vector2 pointMesh)
{
    const Entry selected = getSelected();
    StopPlacing();
    if (selected.Kind != EntryKind::Route && selected.Kind != EntryKind::Waypoint)
    {
        return;
    }
    TerrainPlannedRoute& route = mSettings.Routes[selected.Index];
    // Insert where the detour through the new point is shortest, so clicks need no particular order.
    QList<math::Vector2> pathMesh = route.WaypointsMesh;
    pathMesh.prepend(FindPlacePosition(mSettings, route.FromPlace));
    pathMesh.append(FindPlacePosition(mSettings, route.ToPlace));
    qsizetype best = 0;
    float32 bestDetour = 0;
    for (qsizetype index = 0; index + 1 < pathMesh.size(); ++index)
    {
        const float32 detour = MeasureDistance(pathMesh[index], pointMesh) +
                               MeasureDistance(pointMesh, pathMesh[index + 1]) -
                               MeasureDistance(pathMesh[index], pathMesh[index + 1]);
        if (index == 0 || detour < bestDetour)
        {
            best = index;
            bestDetour = detour;
        }
    }
    route.WaypointsMesh.insert(best, pointMesh);
    markEdited({ .Kind = EntryKind::Waypoint, .Index = selected.Index, .Waypoint = best });
}

bool WorldTerrainRouteEditor::placeRouteEnd(math::Vector2 pointMesh)
{
    uint32 nearest = terrain::TERRAIN_ROUTE_NONE;
    float32 nearestDistance = 0;
    for (const TerrainRoutePlace& place : mSettings.Places)
    {
        const float32 distance = MeasureDistance(place.NodeMesh.PositionMetres, pointMesh);
        if (nearest == terrain::TERRAIN_ROUTE_NONE || distance < nearestDistance)
        {
            nearest = place.NodeMesh.Id;
            nearestDistance = distance;
        }
    }
    if (mRouteStart == terrain::TERRAIN_ROUTE_NONE || nearest == mRouteStart || nearest == terrain::TERRAIN_ROUTE_NONE)
    {
        mRouteStart = nearest;
        return false;
    }
    mSettings.Routes.append(
    {
        .Id = mSettings.NextId++,
        .FromPlace = mRouteStart,
        .ToPlace = nearest,
        .Class = GetNewRouteClass(),
        .IsLocked = true,
        .WaypointsMesh = {},
    });
    return true;
}

void WorldTerrainRouteEditor::StopPlacing()
{
    const bool wasPlacing = IsPlacing();
    mTool = TerrainRouteTool::None;
    mRouteStart = terrain::TERRAIN_ROUTE_NONE;
    for (QPushButton* button : mTools)
    {
        button->setChecked(false);
    }
    if (wasPlacing == true)
    {
        Q_EMIT PlacementChanged();
    }
}

QString WorldTerrainRouteEditor::DescribePlacement() const
{
    switch (mTool)
    {
        case TerrainRouteTool::None:
            break;
        case TerrainRouteTool::Anchor:
            return QStringLiteral("Click dry ground to place an anchor that routes must reach.");
        case TerrainRouteTool::Junction:
            return QStringLiteral("Click dry ground to place a junction that routes may share.");
        case TerrainRouteTool::Area:
            return QStringLiteral("Click the centre of an area that routes must stay out of.");
        case TerrainRouteTool::Waypoint:
            return QStringLiteral("Click where the selected route should pass. The other routes stay as they are.");
        case TerrainRouteTool::Route:
            return mRouteStart == terrain::TERRAIN_ROUTE_NONE
                       ? QStringLiteral("Click near the first anchor or junction of the route.")
                       : QStringLiteral("Route from %1. Click near a different anchor or junction.")
                             .arg(DescribeTerrainRoutePlace(mSettings, mRouteStart));
    }
    return {};
}

void WorldTerrainRouteEditor::beginPlacement(TerrainRouteTool tool, bool isStarting)
{
    StopPlacing();
    if (isStarting == false)
    {
        return;
    }
    mTool = tool;
    for (QPushButton* button : mTools)
    {
        button->setChecked(button->property("tool").toInt() == static_cast<int32>(tool));
    }
    Q_EMIT PlacementChanged();
}

WorldTerrainRouteEditor::Entry WorldTerrainRouteEditor::getSelected() const
{
    const qsizetype row = mList->currentRow();
    return row < 0 || row >= mEntries.size() ? Entry{} : mEntries[row];
}

WorldTerrainRouteEditor::Entry WorldTerrainRouteEditor::findEntry(uint32 id) const
{
    for (qsizetype index = 0; index < mSettings.Places.size(); ++index)
    {
        if (mSettings.Places[index].NodeMesh.Id == id)
        {
            return { .Kind = EntryKind::Place, .Index = index };
        }
    }
    for (qsizetype index = 0; index < mSettings.Routes.size(); ++index)
    {
        if (mSettings.Routes[index].Id == id)
        {
            return { .Kind = EntryKind::Route, .Index = index };
        }
    }
    return {};
}

uint32 WorldTerrainRouteEditor::getSelectedId() const
{
    const Entry selected = getSelected();
    switch (selected.Kind)
    {
        case EntryKind::Place:
            return mSettings.Places[selected.Index].NodeMesh.Id;
        case EntryKind::Route:
        case EntryKind::Waypoint:
            return mSettings.Routes[selected.Index].Id;
        case EntryKind::None:
        case EntryKind::Area:
            break;
    }
    return terrain::TERRAIN_ROUTE_NONE;
}

const TerrainRouteReport* WorldTerrainRouteEditor::findReport(uint32 id) const
{
    for (const TerrainRouteReport& report : mBuild.Reports)
    {
        if (report.Id == id && mPendingMessage.isEmpty() == true)
        {
            return &report;
        }
    }
    return nullptr;
}

math::Vector2* WorldTerrainRouteEditor::findPosition(const Entry& entry)
{
    switch (entry.Kind)
    {
        case EntryKind::Place:
            return &mSettings.Places[entry.Index].NodeMesh.PositionMetres;
        case EntryKind::Waypoint:
            return &mSettings.Routes[entry.Index].WaypointsMesh[entry.Waypoint];
        case EntryKind::Area:
            return &mSettings.AreasMesh[entry.Index].CentreMetres;
        case EntryKind::None:
        case EntryKind::Route:
            break;
    }
    return nullptr;
}

void WorldTerrainRouteEditor::rebuildList(const Entry& selected)
{
    const QSignalBlocker blocker(mList);
    mList->clear();
    mEntries.clear();
    for (qsizetype index = 0; index < mSettings.Places.size(); ++index)
    {
        const terrain::TerrainRouteNode& nodeMesh = mSettings.Places[index].NodeMesh;
        const bool isKeptJunction =
            nodeMesh.Kind == terrain::TerrainRouteNodeKind::Junction && nodeMesh.IsLocked == true;
        mList->addItem(
            DescribeTerrainRoutePlace(mSettings, nodeMesh.Id) +
            (mSettings.Places[index].Settlement.IsEnabled == true ? QStringLiteral(" · settlement") : QString{}) +
            (isKeptJunction == true ? QStringLiteral(" · kept") : QString{}));
        mEntries.append({ .Kind = EntryKind::Place, .Index = index });
    }
    for (qsizetype index = 0; index < mSettings.Routes.size(); ++index)
    {
        const TerrainPlannedRoute& route = mSettings.Routes[index];
        const TerrainRouteReport* reportOrNull = findReport(route.Id);
        mList->addItem(
            QStringLiteral("%1 %2 · %3 – %4%5%6")
                .arg(route.Class == TerrainRouteClassKind::Road ? QStringLiteral("Road") : QStringLiteral("Trail"))
                .arg(route.Id)
                .arg(DescribeTerrainRoutePlace(mSettings, route.FromPlace),
                     DescribeTerrainRoutePlace(mSettings, route.ToPlace),
                     reportOrNull != nullptr ? QStringLiteral(" · ") + reportOrNull->State : QString{},
                     route.IsLocked == true ? QStringLiteral(" · kept") : QString{}));
        mEntries.append({ .Kind = EntryKind::Route, .Index = index });
        for (qsizetype waypoint = 0; waypoint < route.WaypointsMesh.size(); ++waypoint)
        {
            mList->addItem(QStringLiteral("    Waypoint %1").arg(waypoint + 1));
            mEntries.append({ .Kind = EntryKind::Waypoint, .Index = index, .Waypoint = waypoint });
        }
    }
    for (qsizetype index = 0; index < mSettings.AreasMesh.size(); ++index)
    {
        mList->addItem(QStringLiteral("Protected area %1").arg(index + 1));
        mEntries.append({ .Kind = EntryKind::Area, .Index = index });
    }
    // No selection shows the summary of the whole network.
    mList->setCurrentRow(static_cast<int32>(mEntries.indexOf(selected)));
    updateFields();
}

void WorldTerrainRouteEditor::updateFields()
{
    mRows->setVisible(mPlan->isChecked());
    const Entry selected = getSelected();
    const bool isPlace = selected.Kind == EntryKind::Place;
    const bool isRoute = selected.Kind == EntryKind::Route;
    const bool isOnRoute = isRoute == true || selected.Kind == EntryKind::Waypoint;
    const bool isJunction =
        isPlace == true && mSettings.Places[selected.Index].NodeMesh.Kind == terrain::TerrainRouteNodeKind::Junction;
    const math::Vector2* positionOrNull = findPosition(selected);
    mForm->setRowVisible(mSettlement, isPlace == true && isJunction == false);
    if (isPlace == true && isJunction == false)
    {
        const TerrainRoutePlace& place = mSettings.Places[selected.Index];
        SettlementSettings settings = place.Settlement;
        if (settings.IsEnabled == false)
        {
            settings.CentreMesh = place.NodeMesh.PositionMetres;
        }
        const TerrainRouteReport* reportOrNull = findReport(place.NodeMesh.Id);
        mSettlement->ShowAnchor(place.NodeMesh.Id,
                                settings,
                                reportOrNull == nullptr || mPendingMessage.isEmpty() == false
                                    ? SettlementPlan{}
                                    : reportOrNull->Settlement);
    }
    mForm->setRowVisible(mName, isPlace);
    mForm->setRowVisible(mPositionX, positionOrNull != nullptr);
    mForm->setRowVisible(mPositionZ, positionOrNull != nullptr);
    mForm->setRowVisible(mRadius, selected.Kind == EntryKind::Area);
    mForm->setRowVisible(mClass, isRoute);
    mForm->setRowVisible(mLocked, isRoute == true || isJunction == true);
    mForm->setRowVisible(mRemove, selected.Kind != EntryKind::None);
    const usize placeCount = static_cast<usize>(mSettings.Places.size());
    for (QPushButton* button : mTools)
    {
        switch (static_cast<TerrainRouteTool>(button->property("tool").toInt()))
        {
            case TerrainRouteTool::Anchor:
            case TerrainRouteTool::Junction:
                button->setEnabled(placeCount < terrain::MAX_TERRAIN_ROUTE_NODES);
                break;
            case TerrainRouteTool::Area:
                button->setEnabled(static_cast<usize>(mSettings.AreasMesh.size()) <
                                   terrain::MAX_TERRAIN_PROTECTED_AREAS);
                break;
            case TerrainRouteTool::Route:
                button->setEnabled(placeCount >= 2 &&
                                   static_cast<usize>(mSettings.Routes.size()) < terrain::MAX_TERRAIN_ROUTE_EDGES);
                break;
            case TerrainRouteTool::Waypoint:
                mForm->setRowVisible(button, isOnRoute);
                button->setEnabled(static_cast<usize>(CountWaypoints(mSettings)) <
                                   terrain::MAX_TERRAIN_ROUTE_WAYPOINTS);
                break;
            case TerrainRouteTool::None:
                break;
        }
    }
    mPropose->setEnabled(placeCount >= 2);
    updateReport();
    if (positionOrNull != nullptr)
    {
        ShowValue(mPositionX, positionOrNull->X);
        ShowValue(mPositionZ, positionOrNull->Y);
    }
    if (selected.Kind == EntryKind::Area)
    {
        ShowValue(mRadius, mSettings.AreasMesh[selected.Index].RadiusMetres);
    }
    qsizetype attached = 0;
    if (isPlace == true)
    {
        const TerrainRoutePlace& place = mSettings.Places[selected.Index];
        for (const TerrainPlannedRoute& route : mSettings.Routes)
        {
            attached += route.FromPlace == place.NodeMesh.Id || route.ToPlace == place.NodeMesh.Id ? 1 : 0;
        }
        const QSignalBlocker blocker(mName);
        mName->setText(place.Name);
        mName->setPlaceholderText(DescribeTerrainRoutePlace(mSettings, place.NodeMesh.Id));
    }
    mRemove->setText(attached == 0   ? QStringLiteral("Remove")
                     : attached == 1 ? QStringLiteral("Remove with its route")
                                     : QStringLiteral("Remove with its %1 routes").arg(attached));
    if (isPlace == true && mSettings.Places[selected.Index].Settlement.IsEnabled == true)
    {
        mRemove->setText(QStringLiteral("Remove gate, settlement and %1 routes").arg(attached));
    }
    const QSignalBlocker lockBlocker(mLocked);
    if (isRoute == true)
    {
        const TerrainPlannedRoute& route = mSettings.Routes[selected.Index];
        const bool hasWaypoints = route.WaypointsMesh.isEmpty() == false;
        SelectIndex(mClass, static_cast<int32>(route.Class));
        mLocked->setChecked(route.IsLocked == true || hasWaypoints == true);
        mLocked->setEnabled(hasWaypoints == false);
        mLocked->setToolTip(hasWaypoints == true
                                ? QStringLiteral("A route with waypoints is always kept.")
                                : QStringLiteral("A new proposal keeps this route and both of its ends."));
    }
    else if (isJunction == true)
    {
        mLocked->setChecked(mSettings.Places[selected.Index].NodeMesh.IsLocked);
        mLocked->setEnabled(true);
        mLocked->setToolTip(QStringLiteral("A new proposal keeps this junction where it is and connects it."));
    }
}

void WorldTerrainRouteEditor::updateReport()
{
    const uint32 id = getSelectedId();
    const TerrainRouteReport* reportOrNull = findReport(id);
    const bool hasText = reportOrNull != nullptr && reportOrNull->Text.isEmpty() == false;
    mReport->setText(mPendingMessage.isEmpty() == false ? mPendingMessage
                     : hasText == true                  ? reportOrNull->Text
                                                        : mBuild.Summary);
    mRepairMenu->clear();
    if (hasText == true)
    {
        for (const TerrainRouteRepair& repair : reportOrNull->Repairs)
        {
            QAction* action = mRepairMenu->addAction(repair.Action + QStringLiteral("…"));
            // Queued, because accepting the change rebuilds this menu.
            connect(
                action,
                &QAction::triggered,
                this,
                [this, repair]() { confirmRepair(repair); },
                Qt::QueuedConnection);
        }
    }
    mForm->setRowVisible(mRepair, mRepairMenu->isEmpty() == false);
}

void WorldTerrainRouteEditor::updateRules()
{
    const bool isShown = mShowRules->isChecked();
    const terrain::TerrainRouteClass& routeClass = mSettings.Classes[static_cast<usize>(GetClass(mRulesClass))];
    mForm->setRowVisible(mRulesClass, isShown);
    mForm->setRowVisible(mCrossing, isShown);
    mForm->setRowVisible(mRestoreRules, isShown);
    SelectIndex(mCrossing, static_cast<int32>(routeClass.Crossing));
    for (usize index = 0; index < RULE_COUNT; ++index)
    {
        mForm->setRowVisible(mRules[index], isShown);
        ShowValue(mRules[index], routeClass.*RULES[index].Member, RULES[index].Scale);
    }
}

void WorldTerrainRouteEditor::applyFields()
{
    const Entry selected = getSelected();
    bool isChanged = false;
    if (math::Vector2* positionOrNull = findPosition(selected); positionOrNull != nullptr)
    {
        isChanged = ReadValue(mPositionX, positionOrNull->X);
        isChanged = ReadValue(mPositionZ, positionOrNull->Y) == true || isChanged == true;
    }
    if (selected.Kind == EntryKind::Place)
    {
        TerrainRoutePlace& place = mSettings.Places[selected.Index];
        const bool isLocked = place.NodeMesh.Kind == terrain::TerrainRouteNodeKind::Junction &&
                              (mLocked->isChecked() == true || isChanged == true);
        const QString name = mName->text().trimmed();
        isChanged = isChanged == true || isLocked != place.NodeMesh.IsLocked || name != place.Name;
        // A junction the author moved is the author's.
        place.NodeMesh.IsLocked = isLocked;
        place.Name = name;
    }
    else if (selected.Kind == EntryKind::Route)
    {
        TerrainPlannedRoute& route = mSettings.Routes[selected.Index];
        const bool isReclassed = GetClass(mClass) != route.Class;
        const bool isLocked = route.WaypointsMesh.isEmpty() == false
                                  ? route.IsLocked
                                  : mLocked->isChecked() == true || isReclassed == true;
        isChanged = isReclassed == true || isLocked != route.IsLocked;
        route.Class = GetClass(mClass);
        route.IsLocked = isLocked;
    }
    else if (selected.Kind == EntryKind::Area)
    {
        isChanged = ReadValue(mRadius, mSettings.AreasMesh[selected.Index].RadiusMetres) == true || isChanged == true;
    }
    if (isChanged == true)
    {
        markEdited(selected);
    }
}

void WorldTerrainRouteEditor::applyRules()
{
    terrain::TerrainRouteClass& routeClass = mSettings.Classes[static_cast<usize>(GetClass(mRulesClass))];
    const terrain::TerrainCrossingPolicy crossing =
        static_cast<terrain::TerrainCrossingPolicy>(math::Max(0, mCrossing->currentIndex()));
    bool isChanged = crossing != routeClass.Crossing;
    routeClass.Crossing = crossing;
    for (usize index = 0; index < RULE_COUNT; ++index)
    {
        isChanged =
            ReadValue(mRules[index], routeClass.*RULES[index].Member, RULES[index].Scale) == true || isChanged == true;
    }
    if (isChanged == true)
    {
        markEdited(getSelected());
    }
}

void WorldTerrainRouteEditor::removeSelected()
{
    const Entry selected = getSelected();
    Entry next;
    switch (selected.Kind)
    {
        case EntryKind::None:
            return;
        case EntryKind::Place:
            RemoveTerrainRoutePlace(mSettings.Places[selected.Index].NodeMesh.Id, mSettings);
            break;
        case EntryKind::Route:
            mSettings.Routes.removeAt(selected.Index);
            break;
        case EntryKind::Waypoint:
            mSettings.Routes[selected.Index].WaypointsMesh.removeAt(selected.Waypoint);
            next = { .Kind = EntryKind::Route, .Index = selected.Index };
            break;
        case EntryKind::Area:
            mSettings.AreasMesh.removeAt(selected.Index);
            break;
    }
    StopPlacing();
    markEdited(next);
}

void WorldTerrainRouteEditor::confirmRepair(const TerrainRouteRepair& repair)
{
    const uint64 revision = mRevision;
    QMessageBox confirmation(QMessageBox::Question,
                             QStringLiteral("Change Route Rules"),
                             repair.Consequence + QStringLiteral(" The draft keeps every other setting, and undo "
                                                                 "restores the terrain as a whole after you apply it."),
                             QMessageBox::Cancel,
                             this);
    const QPushButton* apply = confirmation.addButton(repair.Action, QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != apply || mRevision != revision || isVisible() == false)
    {
        return;
    }
    ApplySettings(repair.Settings);
}

void WorldTerrainRouteEditor::markEdited(const Entry& selected)
{
    mIsEdited = true;
    ++mRevision;
    mPendingMessage = QStringLiteral("Routes update when the terrain preview is ready.");
    rebuildList(selected);
    updateRules();
    Q_EMIT Edited();
}
} // namespace ludus::editor
