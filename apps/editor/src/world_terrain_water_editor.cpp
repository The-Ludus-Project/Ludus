#include "internal/world_terrain_water_editor.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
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
using foundation::usize;

/// Depth above the clicked ground of a newly placed lake.
constexpr float32 NEW_LAKE_DEPTH_METRES = 0.5F;
constexpr float32 NEW_LANDING_RADIUS_METRES = 1;
constexpr int32 WATER_DECIMAL_PLACES = 3;
constexpr float64 WATER_STEP_METRES = 0.25;
constexpr float64 MINIMUM_POSITIVE_METRES = 0.001;
/// Half of the largest terrain extent.
constexpr float64 MAX_POSITION_METRES = 128;
constexpr int32 VISIBLE_LIST_ROWS = 5;

QDoubleSpinBox* MakeSpin(QWidget* parent, const QString& name, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* spin = new QDoubleSpinBox(parent);
    spin->setObjectName(name);
    spin->setDecimals(WATER_DECIMAL_PLACES);
    spin->setRange(minimum, maximum);
    spin->setSingleStep(WATER_STEP_METRES);
    spin->setKeyboardTracking(false);
    return spin;
}

void ShowValue(QDoubleSpinBox* spin, float32 value)
{
    const QSignalBlocker blocker(spin);
    spin->setValue(static_cast<float64>(value));
}

/// Keep the stored number when the field still shows it, so opening a draft never rounds it.
void ReadValue(const QDoubleSpinBox* spin, float32& inoutValue)
{
    if (spin->text() != spin->textFromValue(static_cast<float64>(inoutValue)))
    {
        inoutValue = static_cast<float32>(spin->value());
    }
}

QString FormatMetres(float32 value)
{
    constexpr int32 LIST_DECIMALS = 2;
    return QString::number(static_cast<float64>(value), 'f', LIST_DECIMALS);
}
} // namespace

WorldTerrainWaterEditor::WorldTerrainWaterEditor(QWidget* parent)
    : QWidget(parent), mAuthor(new QCheckBox(QStringLiteral("Edit lakes and outlets"), this)), mRows(new QWidget(this)),
      mForm(new QFormLayout(mRows)), mList(new QListWidget(mRows)),
      mAddOutlet(new QPushButton(QStringLiteral("Place outlet"), mRows)),
      mAddLake(new QPushButton(QStringLiteral("Place lake"), mRows)),
      mAddCrossing(new QPushButton(QStringLiteral("Place crossing"), mRows)),
      mRemove(new QPushButton(QStringLiteral("Remove"), mRows)),
      mPositionX(MakeSpin(mRows, QStringLiteral("worldTerrainWaterX"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mPositionZ(MakeSpin(mRows, QStringLiteral("worldTerrainWaterZ"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mToX(MakeSpin(mRows, QStringLiteral("worldTerrainWaterToX"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mToZ(MakeSpin(mRows, QStringLiteral("worldTerrainWaterToZ"), -MAX_POSITION_METRES, MAX_POSITION_METRES)),
      mLevel(MakeSpin(mRows,
                      QStringLiteral("worldTerrainWaterLevel"),
                      -MAX_TERRAIN_WATER_LEVEL_METRES,
                      MAX_TERRAIN_WATER_LEVEL_METRES)),
      mRadius(MakeSpin(mRows,
                       QStringLiteral("worldTerrainWaterRadius"),
                       MINIMUM_POSITIVE_METRES,
                       MAX_TERRAIN_WATER_REACH_METRES)),
      mBank(MakeSpin(mRows, QStringLiteral("worldTerrainWaterBank"), 0, MAX_TERRAIN_WATER_REACH_METRES)),
      mCut(MakeSpin(mRows,
                    QStringLiteral("worldTerrainWaterCut"),
                    MINIMUM_POSITIVE_METRES,
                    MAX_TERRAIN_WATER_CUT_METRES))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mAuthor->setObjectName(QStringLiteral("worldTerrainWaterAuthor"));
    mAuthor->setToolTip(QStringLiteral("Solve rivers after sculpting, so that they run downhill through the lakes and "
                                       "outlets you place and keep crossings intact. Off keeps the original carve."));
    layout->addWidget(mAuthor);
    layout->addWidget(mRows);
    mForm->setContentsMargins(0, 0, 0, 0);
    mAddOutlet->setObjectName(QStringLiteral("worldTerrainWaterAddOutlet"));
    mAddOutlet->setToolTip(QStringLiteral("Click the terrain near the border where water leaves. Without an outlet, "
                                          "water leaves across the whole border."));
    mAddLake->setObjectName(QStringLiteral("worldTerrainWaterAddLake"));
    mAddLake->setToolTip(QStringLiteral("Click a hollow. The lake fills it to the level you set."));
    mAddCrossing->setObjectName(QStringLiteral("worldTerrainWaterAddCrossing"));
    mAddCrossing->setToolTip(QStringLiteral("Click both landings of a bridge or ford. Rivers pass between them and "
                                            "leave the landing ground uncut."));
    // The panel column is narrow, so the actions stack and long rows wrap instead of scrolling sideways.
    mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    for (QPushButton* button : {mAddOutlet, mAddLake, mAddCrossing})
    {
        button->setCheckable(true);
        mForm->addRow(button);
    }
    mList->setObjectName(QStringLiteral("worldTerrainWaterList"));
    mList->setAccessibleName(QStringLiteral("Outlets, lakes and crossings"));
    mList->setFixedHeight(fontMetrics().lineSpacing() * VISIBLE_LIST_ROWS);
    mForm->addRow(mList);
    mRemove->setObjectName(QStringLiteral("worldTerrainWaterRemove"));
    mForm->addRow(QStringLiteral("X (m)"), mPositionX);
    mForm->addRow(QStringLiteral("Z (m)"), mPositionZ);
    mForm->addRow(QStringLiteral("Other landing X (m)"), mToX);
    mForm->addRow(QStringLiteral("Other landing Z (m)"), mToZ);
    mForm->addRow(QStringLiteral("Water level (m)"), mLevel);
    mForm->addRow(QStringLiteral("Landing radius (m)"), mRadius);
    mForm->addRow(mRemove);
    mBank->setToolTip(QStringLiteral("Ground this close to water is kept free of placement."));
    mCut->setToolTip(QStringLiteral("Rivers deeper than this below the sculpted ground are refused."));
    mForm->addRow(QStringLiteral("Bank clearance (m)"), mBank);
    mForm->addRow(QStringLiteral("Cut limit (m)"), mCut);

    connect(mAuthor, &QCheckBox::toggled, this, [this]() {
        StopPlacing();
        updateFields();
        Q_EMIT Edited();
    });
    connect(mAddOutlet, &QPushButton::clicked, this, [this](bool isChecked) {
        beginPlacement(TerrainWaterConstraint::Outlet, isChecked);
    });
    connect(mAddLake, &QPushButton::clicked, this, [this](bool isChecked) {
        beginPlacement(TerrainWaterConstraint::Lake, isChecked);
    });
    connect(mAddCrossing, &QPushButton::clicked, this, [this](bool isChecked) {
        beginPlacement(TerrainWaterConstraint::Crossing, isChecked);
    });
    connect(mList, &QListWidget::currentRowChanged, this, &WorldTerrainWaterEditor::updateFields);
    connect(mRemove, &QPushButton::clicked, this, &WorldTerrainWaterEditor::removeSelected);
    for (QDoubleSpinBox* spin : {mPositionX, mPositionZ, mToX, mToZ, mLevel, mRadius, mBank, mCut})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, &WorldTerrainWaterEditor::applyFields);
    }
    updateFields();
}

void WorldTerrainWaterEditor::SetRecipe(const QJsonObject& recipe)
{
    TerrainWaterwaySettings settings;
    QString error;
    // A payload this editor cannot read stays in the recipe untouched, and the preview reports why.
    static_cast<void>(ReadTerrainWaterways(recipe, settings, error));
    mSettings = foundation::Move(settings);
    mSavedRecipe = recipe;
    mIsEdited = false;
    StopPlacing();
    const QSignalBlocker blocker(mAuthor);
    mAuthor->setChecked(recipe.contains(TERRAIN_WATERWAYS_FIELD));
    rebuildList(0);
}

void WorldTerrainWaterEditor::ApplyRecipe(const QJsonObject& recipe)
{
    TerrainWaterwaySettings settings;
    QString error;
    if (ReadTerrainWaterways(recipe, settings, error) == true)
    {
        mSettings = foundation::Move(settings);
        markEdited(mList->currentRow());
    }
}

void WorldTerrainWaterEditor::WriteRecipe(QJsonObject& inoutRecipe) const
{
    if (mAuthor->isChecked() == false)
    {
        inoutRecipe.remove(TERRAIN_WATERWAYS_FIELD);
    }
    else if (mIsEdited == false && mSavedRecipe.contains(TERRAIN_WATERWAYS_FIELD) == true)
    {
        inoutRecipe.insert(TERRAIN_WATERWAYS_FIELD, mSavedRecipe.value(TERRAIN_WATERWAYS_FIELD));
    }
    else
    {
        WriteTerrainWaterways(mSettings, inoutRecipe);
    }
}

qsizetype WorldTerrainWaterEditor::CountDiscardedEntries() const
{
    if (mAuthor->isChecked() == true)
    {
        return 0;
    }
    // Count what the World holds, not entries placed and dropped within this draft.
    TerrainWaterwaySettings saved;
    QString error;
    static_cast<void>(ReadTerrainWaterways(mSavedRecipe, saved, error));
    return saved.OutletsMesh.size() + saved.LakesMesh.size() + saved.CrossingsMesh.size();
}

bool WorldTerrainWaterEditor::IsPlacing() const
{
    return mIsPlacing;
}

void WorldTerrainWaterEditor::PlaceAt(math::Vector3 positionMesh)
{
    if (mIsPlacing == false)
    {
        return;
    }
    const math::Vector2 pointMesh{positionMesh.X, positionMesh.Z};
    qsizetype row = 0;
    switch (mPlacing)
    {
        case TerrainWaterConstraint::Outlet:
            mSettings.OutletsMesh.append(pointMesh);
            row = mSettings.OutletsMesh.size() - 1;
            break;
        case TerrainWaterConstraint::Lake:
            mSettings.LakesMesh.append(
            {
                .PositionMetres = pointMesh,
                .LevelMetres = positionMesh.Y + NEW_LAKE_DEPTH_METRES,
            });
            row = mSettings.OutletsMesh.size() + mSettings.LakesMesh.size() - 1;
            break;
        case TerrainWaterConstraint::Crossing:
            if (mHasCrossingStart == false)
            {
                mCrossingStartMesh = pointMesh;
                mHasCrossingStart = true;
                Q_EMIT PlacementChanged();
                return;
            }
            mSettings.CrossingsMesh.append(
            {
                .FromMetres = mCrossingStartMesh,
                .ToMetres = pointMesh,
                .LandingRadiusMetres = NEW_LANDING_RADIUS_METRES,
            });
            row = mSettings.OutletsMesh.size() + mSettings.LakesMesh.size() + mSettings.CrossingsMesh.size() - 1;
            break;
    }
    StopPlacing();
    markEdited(row);
}

void WorldTerrainWaterEditor::StopPlacing()
{
    const bool wasPlacing = mIsPlacing;
    mIsPlacing = false;
    mHasCrossingStart = false;
    for (QPushButton* button : {mAddOutlet, mAddLake, mAddCrossing})
    {
        button->setChecked(false);
    }
    if (wasPlacing == true)
    {
        Q_EMIT PlacementChanged();
    }
}

QString WorldTerrainWaterEditor::DescribePlacement() const
{
    if (mIsPlacing == false)
    {
        return {};
    }
    switch (mPlacing)
    {
        case TerrainWaterConstraint::Outlet:
            return QStringLiteral("Click near the terrain's border to place an outlet.");
        case TerrainWaterConstraint::Lake:
            return QStringLiteral("Click a hollow to place a lake.");
        case TerrainWaterConstraint::Crossing:
            return mHasCrossingStart == true ? QStringLiteral("Click the other landing, across the river.")
                                             : QStringLiteral("Click the first landing of the crossing.");
    }
    return {};
}

void WorldTerrainWaterEditor::beginPlacement(TerrainWaterConstraint kind, bool isStarting)
{
    StopPlacing();
    if (isStarting == false)
    {
        return;
    }
    mPlacing = kind;
    mIsPlacing = true;
    (kind == TerrainWaterConstraint::Outlet ? mAddOutlet
     : kind == TerrainWaterConstraint::Lake ? mAddLake
                                            : mAddCrossing)
        ->setChecked(true);
    Q_EMIT PlacementChanged();
}

void WorldTerrainWaterEditor::rebuildList(qsizetype selectedRow)
{
    const QSignalBlocker blocker(mList);
    mList->clear();
    for (qsizetype index = 0; index < mSettings.OutletsMesh.size(); ++index)
    {
        mList->addItem(QStringLiteral("Outlet %1").arg(index + 1));
    }
    for (qsizetype index = 0; index < mSettings.LakesMesh.size(); ++index)
    {
        mList->addItem(QStringLiteral("Lake %1 · level %2 m")
                           .arg(index + 1)
                           .arg(FormatMetres(mSettings.LakesMesh[index].LevelMetres)));
    }
    for (qsizetype index = 0; index < mSettings.CrossingsMesh.size(); ++index)
    {
        mList->addItem(QStringLiteral("Crossing %1 · landings %2 m")
                           .arg(index + 1)
                           .arg(FormatMetres(mSettings.CrossingsMesh[index].LandingRadiusMetres)));
    }
    mList->setCurrentRow(static_cast<int32>(qMin(selectedRow, static_cast<qsizetype>(mList->count()) - 1)));
    updateFields();
}

bool WorldTerrainWaterEditor::findEntry(qsizetype row, TerrainWaterConstraint& outKind, qsizetype& outIndex) const
{
    if (row < 0)
    {
        return false;
    }
    if (row < mSettings.OutletsMesh.size())
    {
        outKind = TerrainWaterConstraint::Outlet;
        outIndex = row;
        return true;
    }
    row -= mSettings.OutletsMesh.size();
    if (row < mSettings.LakesMesh.size())
    {
        outKind = TerrainWaterConstraint::Lake;
        outIndex = row;
        return true;
    }
    row -= mSettings.LakesMesh.size();
    outKind = TerrainWaterConstraint::Crossing;
    outIndex = row;
    return row < mSettings.CrossingsMesh.size();
}

void WorldTerrainWaterEditor::updateFields()
{
    mRows->setVisible(mAuthor->isChecked());
    TerrainWaterConstraint kind = TerrainWaterConstraint::Outlet;
    qsizetype index = 0;
    const bool hasEntry = findEntry(mList->currentRow(), kind, index);
    const bool isLake = hasEntry == true && kind == TerrainWaterConstraint::Lake;
    const bool isCrossing = hasEntry == true && kind == TerrainWaterConstraint::Crossing;
    mForm->setRowVisible(mPositionX, hasEntry);
    mForm->setRowVisible(mPositionZ, hasEntry);
    mForm->setRowVisible(mRemove, hasEntry);
    mForm->setRowVisible(mLevel, isLake);
    mForm->setRowVisible(mToX, isCrossing);
    mForm->setRowVisible(mToZ, isCrossing);
    mForm->setRowVisible(mRadius, isCrossing);
    mAddOutlet->setEnabled(static_cast<usize>(mSettings.OutletsMesh.size()) < terrain::MAX_TERRAIN_WATERWAY_OUTLETS);
    mAddLake->setEnabled(static_cast<usize>(mSettings.LakesMesh.size()) < terrain::MAX_TERRAIN_WATERWAY_LAKES);
    mAddCrossing->setEnabled(static_cast<usize>(mSettings.CrossingsMesh.size()) <
                             terrain::MAX_TERRAIN_WATERWAY_CROSSINGS);
    ShowValue(mBank, mSettings.BankMetres);
    ShowValue(mCut, mSettings.MaximumCutMetres);
    if (hasEntry == false)
    {
        return;
    }
    const math::Vector2 positionMesh = isLake == true       ? mSettings.LakesMesh[index].PositionMetres
                                       : isCrossing == true ? mSettings.CrossingsMesh[index].FromMetres
                                                            : mSettings.OutletsMesh[index];
    ShowValue(mPositionX, positionMesh.X);
    ShowValue(mPositionZ, positionMesh.Y);
    if (isLake == true)
    {
        ShowValue(mLevel, mSettings.LakesMesh[index].LevelMetres);
    }
    if (isCrossing == true)
    {
        ShowValue(mToX, mSettings.CrossingsMesh[index].ToMetres.X);
        ShowValue(mToZ, mSettings.CrossingsMesh[index].ToMetres.Y);
        ShowValue(mRadius, mSettings.CrossingsMesh[index].LandingRadiusMetres);
    }
}

void WorldTerrainWaterEditor::applyFields()
{
    ReadValue(mBank, mSettings.BankMetres);
    ReadValue(mCut, mSettings.MaximumCutMetres);
    const qsizetype row = mList->currentRow();
    TerrainWaterConstraint kind = TerrainWaterConstraint::Outlet;
    qsizetype index = 0;
    if (findEntry(row, kind, index) == true)
    {
        const bool isLake = kind == TerrainWaterConstraint::Lake;
        const bool isCrossing = kind == TerrainWaterConstraint::Crossing;
        math::Vector2& positionMesh = isLake == true       ? mSettings.LakesMesh[index].PositionMetres
                                      : isCrossing == true ? mSettings.CrossingsMesh[index].FromMetres
                                                           : mSettings.OutletsMesh[index];
        ReadValue(mPositionX, positionMesh.X);
        ReadValue(mPositionZ, positionMesh.Y);
        if (isLake == true)
        {
            ReadValue(mLevel, mSettings.LakesMesh[index].LevelMetres);
        }
        if (isCrossing == true)
        {
            ReadValue(mToX, mSettings.CrossingsMesh[index].ToMetres.X);
            ReadValue(mToZ, mSettings.CrossingsMesh[index].ToMetres.Y);
            ReadValue(mRadius, mSettings.CrossingsMesh[index].LandingRadiusMetres);
        }
    }
    markEdited(row);
}

void WorldTerrainWaterEditor::removeSelected()
{
    const qsizetype row = mList->currentRow();
    TerrainWaterConstraint kind = TerrainWaterConstraint::Outlet;
    qsizetype index = 0;
    if (findEntry(row, kind, index) == false)
    {
        return;
    }
    switch (kind)
    {
        case TerrainWaterConstraint::Outlet:
            mSettings.OutletsMesh.removeAt(index);
            break;
        case TerrainWaterConstraint::Lake:
            mSettings.LakesMesh.removeAt(index);
            break;
        case TerrainWaterConstraint::Crossing:
            mSettings.CrossingsMesh.removeAt(index);
            break;
    }
    markEdited(row);
}

void WorldTerrainWaterEditor::markEdited(qsizetype selectedRow)
{
    mIsEdited = true;
    rebuildList(selectedRow);
    Q_EMIT Edited();
}
} // namespace ludus::editor
