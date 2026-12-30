#include "internal/world_terrain_foliage_editor.h"

#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_species.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <limits>

// The brush keeps a density stroke and a clearing apart, and reports the ground that refuses plants beside the plants
// that stand. See docs/architecture/foliage.md#paint-foliage-in-world.

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint16;
using foundation::uint64;

constexpr int32 SETTING_DECIMAL_PLACES = 3;
constexpr float64 MINIMUM_DENSITY = 0.001;
constexpr float64 DENSITY_STEP = 0.05;
constexpr float64 SHARE_STEP = 0.1;
constexpr float64 DEFAULT_RADIUS_METRES = 3;
constexpr int32 VISIBLE_LAYER_ROWS = 5;
constexpr int32 AREA_DECIMAL_PLACES = 1;
/// Height of the marker over an inspected plant, in terrain-local metres.
constexpr float32 PLANT_MARKER_METRES = 2;

[[nodiscard]] QDoubleSpinBox* MakeSpin(QWidget* parent, const QString& name, float64 minimum, float64 maximum)
{
    QDoubleSpinBox* spin = new QDoubleSpinBox(parent);
    spin->setObjectName(name);
    spin->setDecimals(SETTING_DECIMAL_PLACES);
    spin->setRange(minimum, maximum);
    spin->setKeyboardTracking(false);
    return spin;
}

void ShowValue(QDoubleSpinBox* spin, float32 value)
{
    const QSignalBlocker blocker(spin);
    spin->setValue(static_cast<float64>(value));
}

/// Keep the stored number when the field still shows it, so opening a draft never rounds it.
[[nodiscard]] float32 ReadValue(const QDoubleSpinBox* spin, float32 stored)
{
    return spin->text() == spin->textFromValue(static_cast<float64>(stored)) ? stored
                                                                             : static_cast<float32>(spin->value());
}

[[nodiscard]] QLabel* MakeInfo(QWidget* parent, const QString& name)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(name);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

[[nodiscard]] QString FormatArea(float32 squareMetres)
{
    return QString::number(static_cast<float64>(squareMetres), 'f', AREA_DECIMAL_PLACES);
}

[[nodiscard]] uint64 MakeDomainId()
{
    const uint64 id = QRandomGenerator::system()->generate64();
    return id == 0 ? 1 : id;
}
} // namespace

WorldTerrainFoliageEditor::WorldTerrainFoliageEditor(QWidget* parent)
    : QWidget(parent), mForm(new QFormLayout(this)), mLayers(new QListWidget(this)), mSpecies(new QComboBox(this)),
      mAdd(new QPushButton(QStringLiteral("Add layer"), this)),
      mRemoveLayer(new QPushButton(QStringLiteral("Remove layer"), this)), mTool(new QComboBox(this)),
      mRadius(MakeSpin(this,
                       QStringLiteral("worldFoliageRadius"),
                       MIN_TERRAIN_BRUSH_RADIUS_METRES,
                       MAX_TERRAIN_BRUSH_RADIUS_METRES)),
      mAmount(MakeSpin(this, QStringLiteral("worldFoliageAmount"), 0, 1)),
      mReplant(new QCheckBox(QStringLiteral("Replant erased ground"), this)),
      mReport(MakeInfo(this, QStringLiteral("worldFoliageReport"))),
      mRemovePlant(new QPushButton(QStringLiteral("Remove plant"), this)), mRestorePlants(new QPushButton(this)),
      mDensity(MakeSpin(this, QStringLiteral("worldFoliageDensity"), MINIMUM_DENSITY, MAX_WORLD_FOLIAGE_DENSITY)),
      mCoverage(MakeSpin(this, QStringLiteral("worldFoliageCoverage"), 0, 1)),
      mMaximumRise(MakeSpin(this, QStringLiteral("worldFoliageMaximumRise"), 0, MAX_WORLD_FOLIAGE_RISE)),
      mSeed(new QSpinBox(this)), mCookInfo(MakeInfo(this, QStringLiteral("worldFoliageCookInfo")))
{
    mForm->setContentsMargins(0, 0, 0, 0);
    // The panel column is narrow, so long rows wrap instead of scrolling sideways.
    mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    mLayers->setObjectName(QStringLiteral("worldFoliageLayers"));
    mLayers->setAccessibleName(QStringLiteral("Foliage layers"));
    mLayers->setFixedHeight(fontMetrics().lineSpacing() * VISIBLE_LAYER_ROWS);
    // The list takes the whole row, so a layer's name stays readable in a narrow dock.
    QLabel* layersLabel = new QLabel(QStringLiteral("Layers"), this);
    layersLabel->setBuddy(mLayers);
    mForm->addRow(layersLabel);
    mForm->addRow(mLayers);
    mSpecies->setObjectName(QStringLiteral("worldFoliageSpecies"));
    for (const WorldFoliageSpecies& species : GetWorldFoliageSpecies())
    {
        mSpecies->addItem(species.Name, QVariant::fromValue(species.Key));
    }
    mForm->addRow(QStringLiteral("New layer"), mSpecies);
    mAdd->setObjectName(QStringLiteral("worldFoliageAddLayer"));
    mAdd->setToolTip(QStringLiteral("Add a layer of this plant. It starts empty, ready to paint."));
    mForm->addRow(mAdd);
    mRemoveLayer->setObjectName(QStringLiteral("worldFoliageRemoveLayer"));
    mRemoveLayer->setToolTip(QStringLiteral("Remove the selected layer with its strokes. Undo restores it."));
    mForm->addRow(mRemoveLayer);
    mTool->setObjectName(QStringLiteral("worldFoliageTool"));
    mTool->addItem(QStringLiteral("Off"), static_cast<int32>(WorldFoliageTool::Off));
    mTool->addItem(QStringLiteral("Paint"), static_cast<int32>(WorldFoliageTool::Paint));
    mTool->addItem(QStringLiteral("Erase"), static_cast<int32>(WorldFoliageTool::Erase));
    mTool->addItem(QStringLiteral("Inspect"), static_cast<int32>(WorldFoliageTool::Inspect));
    mForm->addRow(QStringLiteral("Brush"), mTool);
    mRadius->setValue(DEFAULT_RADIUS_METRES);
    mForm->addRow(QStringLiteral("Radius (m)"), mRadius);
    mAmount->setSingleStep(SHARE_STEP);
    mAmount->setValue(1);
    mAmount->setToolTip(
        QStringLiteral("Share of the layer's density the stroke leaves behind. 0 thins the ground out completely."));
    mForm->addRow(QStringLiteral("Amount"), mAmount);
    mReplant->setObjectName(QStringLiteral("worldFoliageReplant"));
    mReplant->setToolTip(QStringLiteral("Erased ground stays free under later strokes. Turn this on to let the stroke "
                                        "grow plants there again."));
    mForm->addRow(mReplant);
    mForm->addRow(mReport);
    mRemovePlant->setObjectName(QStringLiteral("worldFoliageRemovePlant"));
    mRemovePlant->setToolTip(QStringLiteral("Remove only the inspected plant. Every other plant stays in place."));
    mForm->addRow(mRemovePlant);
    mRestorePlants->setObjectName(QStringLiteral("worldFoliageRestorePlants"));
    mForm->addRow(mRestorePlants);
    mDensity->setSingleStep(DENSITY_STEP);
    mForm->addRow(QStringLiteral("Density (plants/m²)"), mDensity);
    mCoverage->setSingleStep(SHARE_STEP);
    mCoverage->setToolTip(QStringLiteral(
        "Coverage before strokes. Highland restricts each layer to its biome mask and keeps clearings empty."));
    mForm->addRow(QStringLiteral("Coverage without strokes"), mCoverage);
    mMaximumRise->setSingleStep(SHARE_STEP);
    mMaximumRise->setToolTip(QStringLiteral("Steepest ground the layer grows on, as rise over run. 1 is a 45° slope."));
    mForm->addRow(QStringLiteral("Steepest ground (m/m)"), mMaximumRise);
    mSeed->setObjectName(QStringLiteral("worldFoliageSeed"));
    mSeed->setRange(0, std::numeric_limits<int32>::max());
    mSeed->setKeyboardTracking(false);
    mSeed->setToolTip(QStringLiteral("Another seed gives the layer another arrangement."));
    mForm->addRow(QStringLiteral("Seed"), mSeed);
    mForm->addRow(mCookInfo);

    connect(mLayers, &QListWidget::currentRowChanged, this, [this]() {
        clearInspection();
        DropStroke();
        updateFields();
        Q_EMIT ToolChanged();
    });
    connect(mAdd, &QPushButton::clicked, this, [this]() { requestStep(Step::AddLayer); });
    connect(mRemoveLayer, &QPushButton::clicked, this, [this]() { requestStep(Step::RemoveLayer); });
    connect(mRemovePlant, &QPushButton::clicked, this, [this]() { requestStep(Step::RemovePlant); });
    connect(mRestorePlants, &QPushButton::clicked, this, [this]() { requestStep(Step::RestorePlants); });
    connect(mTool, &QComboBox::currentIndexChanged, this, [this]() {
        clearInspection();
        updateFields();
        Q_EMIT ToolChanged();
    });
    connect(mRadius, &QDoubleSpinBox::valueChanged, this, &WorldTerrainFoliageEditor::ToolChanged);
    connect(mAmount, &QDoubleSpinBox::valueChanged, this, &WorldTerrainFoliageEditor::ToolChanged);
    connect(mReplant, &QCheckBox::toggled, this, &WorldTerrainFoliageEditor::ToolChanged);
    for (QDoubleSpinBox* spin : {mDensity, mCoverage, mMaximumRise})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, &WorldTerrainFoliageEditor::applyFields);
    }
    connect(mSeed, &QSpinBox::valueChanged, this, &WorldTerrainFoliageEditor::applyFields);
    updateFields();
}

void WorldTerrainFoliageEditor::SetRecipe(const QJsonObject& recipe)
{
    mDrafts.clear();
    mStep = Step::None;
    {
        const QSignalBlocker blocker(mTool);
        mTool->setCurrentIndex(0);
    }
    mBuild = {};
    mSaved = {};
    clearInspection();
    DropStroke();
    RebaseRecipe(recipe);
}

void WorldTerrainFoliageEditor::RebaseRecipe(const QJsonObject& recipe)
{
    WorldFoliageSettings settings;
    QString error;
    // A payload this editor cannot read stays in the recipe untouched, and the preview reports why.
    static_cast<void>(ReadWorldFoliage(recipe, settings, error));
    // A new layer is the one the author paints next.
    const bool hasNewLayer = mSaved.Layers.isEmpty() == false && settings.Layers.size() > mSaved.Layers.size();
    const uint16 selected = hasNewLayer == true ? settings.Layers.last().Id : getSelectedLayerId();
    mSaved = foundation::Move(settings);
    mRepairedPayload = {};
    mDrafts.removeIf([this](const std::pair<const uint16&, LayerDraft&>& draft) {
        for (const WorldFoliageLayer& layer : mSaved.Layers)
        {
            if (layer.Id == draft.first)
            {
                return isSaved(draft.second, layer);
            }
        }
        return true;
    });
    rebuildList(selected);
}

void WorldTerrainFoliageEditor::ApplyRecipe(const QJsonObject& recipe)
{
    WorldFoliageSettings settings;
    QString error;
    if (ReadWorldFoliage(recipe, settings, error) == false)
    {
        mReport->setText(error);
        return;
    }
    const uint16 selected = getSelectedLayerId();
    mSaved = foundation::Move(settings);
    mDrafts.clear();
    mRepairedPayload = recipe.value(TERRAIN_FOLIAGE_FIELD).toObject();
    rebuildList(selected);
    Q_EMIT Edited();
}

void WorldTerrainFoliageEditor::WriteRecipe(QJsonObject& inoutRecipe) const
{
    if (mRepairedPayload.isEmpty() == false)
    {
        inoutRecipe.insert(TERRAIN_FOLIAGE_FIELD, mRepairedPayload);
    }
    if (mDrafts.isEmpty() == true)
    {
        return;
    }
    WorldFoliageSettings settings;
    QString error;
    if (ReadWorldFoliage(inoutRecipe, settings, error) == true)
    {
        WriteWorldFoliage(makeSettings(settings), inoutRecipe);
    }
}

void WorldTerrainFoliageEditor::SetBuild(const WorldFoliageBuild& build)
{
    mBuild = build;
    rebuildList(getSelectedLayerId());
}

WorldFoliageTool WorldTerrainFoliageEditor::GetTool() const
{
    return static_cast<WorldFoliageTool>(mTool->currentData().toInt());
}

bool WorldTerrainFoliageEditor::IsBrushing() const
{
    return GetTool() == WorldFoliageTool::Paint || GetTool() == WorldFoliageTool::Erase;
}

float32 WorldTerrainFoliageEditor::GetRadius() const
{
    return static_cast<float32>(mRadius->value());
}

void WorldTerrainFoliageEditor::StopTool()
{
    mTool->setCurrentIndex(0);
}

QString WorldTerrainFoliageEditor::DescribeTool() const
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr)
    {
        return QStringLiteral("Choose a plant and use Add layer, then paint it on the terrain.");
    }
    const QString name = GetWorldFoliageLayerName(*layerOrNull);
    switch (GetTool())
    {
        case WorldFoliageTool::Off:
            return QStringLiteral("Choose a brush to change %1.").arg(name);
        case WorldFoliageTool::Paint:
            return QStringLiteral("Drag to paint %1. Release keeps the stroke, Escape cancels it.").arg(name);
        case WorldFoliageTool::Erase:
            return QStringLiteral("Drag to erase %1. The ground stays free under later strokes.").arg(name);
        case WorldFoliageTool::Inspect:
            return QStringLiteral("Click a plant of %1 to inspect it.").arg(name);
    }
    return {};
}

QString WorldTerrainFoliageEditor::DescribeTarget() const
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr || GetTool() == WorldFoliageTool::Off)
    {
        return {};
    }
    return QStringLiteral("%1: %2").arg(mTool->currentText(), GetWorldFoliageLayerName(*layerOrNull));
}

QString WorldTerrainFoliageEditor::DescribeLiveStroke() const
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr)
    {
        return {};
    }
    return (GetTool() == WorldFoliageTool::Erase ? QStringLiteral("Erasing %1… Release keeps the stroke.")
                                                 : QStringLiteral("Painting %1… Release keeps the stroke."))
        .arg(GetWorldFoliageLayerName(*layerOrNull));
}

bool WorldTerrainFoliageEditor::AppendStroke(const QJsonArray& points, QJsonObject& inoutRecipe, QString& outError)
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr)
    {
        outError = QStringLiteral("Add a foliage layer, then paint it.");
        return false;
    }
    WorldFoliageStroke stroke;
    for (const QJsonValue point : points)
    {
        const QJsonArray positionMesh = point.toArray();
        stroke.Shape.PointsMesh.append(
            {static_cast<float32>(positionMesh[0].toDouble()), static_cast<float32>(positionMesh[1].toDouble())});
    }
    stroke.Shape.Radius = GetRadius();
    stroke.Kind =
        GetTool() == WorldFoliageTool::Erase ? WorldFoliageStrokeKind::Clear : WorldFoliageStrokeKind::Density;
    const bool isPainting = stroke.Kind == WorldFoliageStrokeKind::Density;
    stroke.Shape.Value = isPainting == true ? static_cast<float32>(mAmount->value()) : 1;
    stroke.ShouldReplant = isPainting == true && mReplant->isChecked() == true;
    if (AppendWorldFoliageStroke(layerOrNull->Id, stroke, inoutRecipe, outError) == false)
    {
        return false;
    }
    mLastStroke = foundation::Move(stroke);
    mLastStrokeLayer = layerOrNull->Id;
    return true;
}

bool WorldTerrainFoliageEditor::ApplyStep(QJsonObject& inoutRecipe, QString& outError)
{
    const Step step = mStep;
    mStep = Step::None;
    WorldFoliageSettings settings;
    if (ReadWorldFoliage(inoutRecipe, settings, outError) == false)
    {
        return false;
    }
    switch (step)
    {
        case Step::None:
            outError = QStringLiteral("Choose a foliage change first.");
            return false;
        case Step::AddLayer: {
            TerrainBuild terrain;
            uint16 layerId = 0;
            if (BuildTerrainGround(inoutRecipe, terrain, outError) == false ||
                AddWorldFoliageLayer(terrain.Grid,
                                     mSpecies->currentData().toULongLong(),
                                     MakeDomainId(),
                                     settings,
                                     layerId,
                                     outError) == false)
            {
                return false;
            }
            break;
        }
        case Step::RemoveLayer:
            if (RemoveWorldFoliageLayer(getSelectedLayerId(), settings) == false)
            {
                outError = QStringLiteral("Select the foliage layer to remove.");
                return false;
            }
            break;
        case Step::RemovePlant:
            if (mHasInspectedPlant == false)
            {
                outError = QStringLiteral("Inspect a plant first, then remove it.");
                return false;
            }
            if (SetWorldFoliageRemoval(mInspectedKey, true, settings, outError) == false)
            {
                return false;
            }
            clearInspection();
            break;
        case Step::RestorePlants: {
            const uint16 layerId = getSelectedLayerId();
            settings.Removals.removeIf(
                [layerId](const content::foliage_cook::FoliageCandidateKey& key) { return key.Layer == layerId; });
            break;
        }
    }
    WriteWorldFoliage(settings, inoutRecipe);
    return true;
}

void WorldTerrainFoliageEditor::ReportStroke(const TerrainBuild& terrain,
                                             const WorldFoliageBuild& build,
                                             const QJsonObject& recipe)
{
    WorldFoliageSettings settings;
    QString error;
    if (mLastStrokeLayer == 0 || ReadWorldFoliage(recipe, settings, error) == false)
    {
        return;
    }
    for (const WorldFoliageLayer& layer : settings.Layers)
    {
        if (layer.Id != mLastStrokeLayer)
        {
            continue;
        }
        const WorldFoliageStrokeReport report =
            ReportWorldFoliageStroke(terrain,
                                     build,
                                     layer,
                                     mLastStroke.Shape,
                                     build.SampleMetres / terrain.Grid.SpacingXMetres);
        QString text = QStringLiteral("%1 on %2 m² of ground: %3 plants stand there.")
                           .arg(GetWorldFoliageLayerName(layer), FormatArea(report.PaintedSquareMetres))
                           .arg(report.PlantCount);
        QStringList exclusions;
        QStringList repairs;
        if (report.SteepSquareMetres > 0)
        {
            exclusions.append(QStringLiteral("%1 m² is too steep").arg(FormatArea(report.SteepSquareMetres)));
            repairs.append(QStringLiteral("raise Steepest ground"));
        }
        if (report.WaterSquareMetres > 0)
        {
            exclusions.append(
                QStringLiteral("%1 m² is water, bank or crossing").arg(FormatArea(report.WaterSquareMetres)));
        }
        if (report.ClearedSquareMetres > 0 && mLastStroke.Kind == WorldFoliageStrokeKind::Density)
        {
            exclusions.append(QStringLiteral("%1 m² was erased").arg(FormatArea(report.ClearedSquareMetres)));
            repairs.append(QStringLiteral("paint with Replant erased ground"));
        }
        if (exclusions.isEmpty() == false)
        {
            text += QStringLiteral(" Crosses mark ground that grows nothing: %1.")
                        .arg(exclusions.join(QStringLiteral(", ")));
        }
        if (repairs.isEmpty() == false)
        {
            text += QStringLiteral(" To plant it, %1.").arg(repairs.join(QStringLiteral(" or ")));
        }
        mReport->setText(text);
        mStrokeLinesMesh = report.BorderLinesMesh;
        // An erased area is free on purpose; crosses over all of it would hide the ground.
        if (mLastStroke.Kind == WorldFoliageStrokeKind::Density)
        {
            mStrokeLinesMesh += report.ExcludedLinesMesh;
        }
        updateLines();
        return;
    }
}

void WorldTerrainFoliageEditor::DropStroke()
{
    mLastStroke = {};
    mLastStrokeLayer = 0;
    if (mStrokeLinesMesh.isEmpty() == true)
    {
        return;
    }
    mStrokeLinesMesh.clear();
    mReport->clear();
    updateLines();
}

void WorldTerrainFoliageEditor::InspectAt(math::Vector3 positionMesh, const WorldFoliageBuild& build)
{
    clearInspection();
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr)
    {
        mReport->setText(DescribeTool());
        return;
    }
    const math::Vector2 clickedMesh{positionMesh.X, positionMesh.Z};
    float32 nearest = GetRadius();
    WorldFoliagePlant selected;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, layerOrNull->Id))
    {
        const float32 distance = math::Distance(clickedMesh, {plant.PositionMesh.X, plant.PositionMesh.Z});
        if (distance <= nearest)
        {
            nearest = distance;
            selected = plant;
            mHasInspectedPlant = true;
        }
    }
    if (mHasInspectedPlant == false)
    {
        mReport->setText(QStringLiteral("No plant of %1 stands within %2 m of the click. Click closer to one, choose "
                                        "its layer, or raise Radius.")
                             .arg(GetWorldFoliageLayerName(*layerOrNull), mRadius->text()));
        return;
    }
    mInspectedKey = selected.Key;
    const WorldFoliageSpecies* speciesOrNull = FindWorldFoliageSpeciesOrNull(selected.SpeciesKey);
    mReport->setText(QStringLiteral("%1, layer %2, cell %3 / %4, slot %5. Scale %6 at X %7, Z %8 m.")
                         .arg(speciesOrNull != nullptr ? speciesOrNull->Name : QStringLiteral("Unknown plant"))
                         .arg(selected.Key.Layer)
                         .arg(selected.Key.CellX)
                         .arg(selected.Key.CellZ)
                         .arg(selected.Key.Slot)
                         .arg(static_cast<float64>(selected.Scale), 0, 'f', 2)
                         .arg(static_cast<float64>(selected.PositionMesh.X), 0, 'f', 2)
                         .arg(static_cast<float64>(selected.PositionMesh.Z), 0, 'f', 2));
    mPlantLinesMesh = {{selected.PositionMesh, selected.PositionMesh + math::Vector3{0, PLANT_MARKER_METRES, 0}}};
    updateLines();
    updateFields();
}

const QList<QList<math::Vector3>>& WorldTerrainFoliageEditor::GetOverlayLines() const noexcept
{
    return mLinesMesh;
}

void WorldTerrainFoliageEditor::rebuildList(uint16 selectedLayerId)
{
    {
        const QSignalBlocker blocker(mLayers);
        mLayers->clear();
        for (const WorldFoliageLayer& layer : mSaved.Layers)
        {
            const QString plants = mBuild.Pages.isEmpty() == true
                                       ? QString{}
                                       : QStringLiteral(" · %1 plants").arg(mBuild.LayerPlacements.value(layer.Id));
            mLayers->addItem(GetWorldFoliageLayerName(layer) + plants);
            if (layer.Id == selectedLayerId)
            {
                mLayers->setCurrentRow(mLayers->count() - 1);
            }
        }
        if (mLayers->currentRow() < 0 && mLayers->count() != 0)
        {
            mLayers->setCurrentRow(0);
        }
    }
    updateFields();
}

void WorldTerrainFoliageEditor::updateFields()
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    const bool hasLayer = layerOrNull != nullptr;
    mTool->setEnabled(hasLayer);
    if (hasLayer == false && GetTool() != WorldFoliageTool::Off)
    {
        const QSignalBlocker blocker(mTool);
        mTool->setCurrentIndex(0);
    }
    const WorldFoliageTool tool = GetTool();
    mForm->setRowVisible(mLayers, hasLayer);
    mForm->setRowVisible(mRemoveLayer, hasLayer);
    mForm->setRowVisible(mRadius, tool != WorldFoliageTool::Off);
    mForm->setRowVisible(mAmount, tool == WorldFoliageTool::Paint);
    mForm->setRowVisible(mReplant, tool == WorldFoliageTool::Paint);
    mForm->setRowVisible(mRemovePlant, tool == WorldFoliageTool::Inspect);
    mRemovePlant->setEnabled(mHasInspectedPlant);
    const qsizetype removals = hasLayer == true ? countRemovals(layerOrNull->Id) : 0;
    mRestorePlants->setText(QStringLiteral("Restore %1 removed plants").arg(removals));
    mForm->setRowVisible(mRestorePlants, removals != 0);
    mForm->setRowVisible(mDensity, hasLayer);
    mForm->setRowVisible(mCoverage, hasLayer);
    mForm->setRowVisible(mMaximumRise, hasLayer);
    mForm->setRowVisible(mSeed, hasLayer);
    mForm->setRowVisible(mCookInfo, mBuild.Pages.isEmpty() == false);
    mCookInfo->setText(QStringLiteral("%1 plants. The last change recooked %2 of %3 pages.")
                           .arg(mBuild.PlacementCount)
                           .arg(mBuild.RecookedPages)
                           .arg(mBuild.RecookedPages + mBuild.ReusedPages));
    if (hasLayer == false)
    {
        return;
    }
    WorldFoliageLayer layer = *layerOrNull;
    if (mDrafts.contains(layer.Id) == true)
    {
        const LayerDraft draft = mDrafts.value(layer.Id);
        layer.Density = draft.Density;
        layer.Coverage = draft.Coverage;
        layer.MaximumRise = draft.MaximumRise;
        layer.Seed = draft.Seed;
    }
    const float32 sampleMetres = mBuild.Pages.isEmpty() == true ? mSaved.Lattice.SpacingMetres : mBuild.SampleMetres;
    {
        const QSignalBlocker blocker(mDensity);
        const float64 limit = GetWorldFoliageDensityLimit(layer, sampleMetres);
        mDensity->setMaximum(math::Max(limit, static_cast<float64>(layer.Density)));
        mDensity->setToolTip(
            QStringLiteral("Plants per square metre where the layer covers the ground fully, up to %1.")
                .arg(limit, 0, 'g', SETTING_DECIMAL_PLACES));
    }
    ShowValue(mDensity, layer.Density);
    ShowValue(mCoverage, layer.Coverage);
    ShowValue(mMaximumRise, layer.MaximumRise);
    const QSignalBlocker blocker(mSeed);
    mSeed->setValue(layer.Seed);
}

void WorldTerrainFoliageEditor::applyFields()
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    if (layerOrNull == nullptr)
    {
        return;
    }
    const LayerDraft draft
    {
        .Density = ReadValue(mDensity, layerOrNull->Density),
        .Coverage = ReadValue(mCoverage, layerOrNull->Coverage),
        .MaximumRise = ReadValue(mMaximumRise, layerOrNull->MaximumRise),
        .Seed = mSeed->value(),
    };
    if (isSaved(draft, *layerOrNull) == true)
    {
        mDrafts.remove(layerOrNull->Id);
    }
    else
    {
        mDrafts.insert(layerOrNull->Id, draft);
    }
    DropStroke();
    Q_EMIT Edited();
}

bool WorldTerrainFoliageEditor::isSaved(const LayerDraft& draft, const WorldFoliageLayer& layer) noexcept
{
    return draft.Density == layer.Density && draft.Coverage == layer.Coverage &&
           draft.MaximumRise == layer.MaximumRise && draft.Seed == layer.Seed;
}

void WorldTerrainFoliageEditor::requestStep(Step step)
{
    mStep = step;
    DropStroke();
    Q_EMIT StepRequested();
}

void WorldTerrainFoliageEditor::clearInspection()
{
    mHasInspectedPlant = false;
    mRemovePlant->setEnabled(false);
    if (mPlantLinesMesh.isEmpty() == false)
    {
        mPlantLinesMesh.clear();
        mReport->clear();
        updateLines();
    }
}

void WorldTerrainFoliageEditor::updateLines()
{
    mLinesMesh = mStrokeLinesMesh + mPlantLinesMesh;
    Q_EMIT LinesChanged();
}

uint16 WorldTerrainFoliageEditor::getSelectedLayerId() const
{
    const WorldFoliageLayer* layerOrNull = findSelectedLayerOrNull();
    return layerOrNull == nullptr ? 0 : layerOrNull->Id;
}

const WorldFoliageLayer* WorldTerrainFoliageEditor::findSelectedLayerOrNull() const
{
    const qsizetype row = mLayers->currentRow();
    return row >= 0 && row < mSaved.Layers.size() ? &mSaved.Layers.at(row) : nullptr;
}

qsizetype WorldTerrainFoliageEditor::countRemovals(uint16 layerId) const
{
    qsizetype count = 0;
    for (const content::foliage_cook::FoliageCandidateKey& key : mSaved.Removals)
    {
        count += key.Layer == layerId ? 1 : 0;
    }
    return count;
}

WorldFoliageSettings WorldTerrainFoliageEditor::makeSettings(const WorldFoliageSettings& saved) const
{
    WorldFoliageSettings settings = saved;
    for (WorldFoliageLayer& layer : settings.Layers)
    {
        if (mDrafts.contains(layer.Id) == true)
        {
            const LayerDraft draft = mDrafts.value(layer.Id);
            layer.Density = draft.Density;
            layer.Coverage = draft.Coverage;
            layer.MaximumRise = draft.MaximumRise;
            layer.Seed = draft.Seed;
        }
    }
    return settings;
}
} // namespace ludus::editor
