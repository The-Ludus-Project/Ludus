#include "internal/world_workspace.h"

#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_celestial_light.h"
#include "internal/world_foliage.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_scene.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_analysis.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_foliage_editor.h"
#include "internal/world_terrain_geography.h"
#include "internal/world_terrain_landform_editor.h"
#include "internal/world_terrain_landforms.h"
#include "internal/world_terrain_layers.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_probe.h"
#include "internal/world_terrain_repair.h"
#include "internal/world_terrain_route_editor.h"
#include "internal/world_terrain_routes.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_terrain_stroke.h"
#include "internal/world_terrain_water_editor.h"
#include "internal/world_terrain_waterways.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#if !defined(Q_OS_WASM)
#    include <QFutureWatcher>
#    include <QtConcurrent/QtConcurrentRun>
#endif

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 TERRAIN_PREVIEW_DELAY_MILLISECONDS = 100;
constexpr int32 FLAT_TAB = 0;
constexpr int32 GENERATE_TAB = 1;
constexpr int32 IMPORT_TAB = 2;
constexpr float64 DEFAULT_BRUSH_RADIUS_METRES = 2;
constexpr int32 BRUSH_DECIMAL_PLACES = 3;
constexpr QLatin1StringView HEIGHTMAP_FIELD("heightmap");
constexpr QLatin1StringView HEIGHTMAP_SHAPE("Heightmap");

QJsonObject GetTerrainRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}

/// The drawn mesh of a terrain entity, or null while the scene has none.
const PreviewMesh* FindTerrainMeshOrNull(const RenderScene& scene, const QString& key)
{
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == key && object.Mesh >= 0 && object.Mesh < scene.Meshes.size() &&
            scene.Meshes[object.Mesh].Positions.size() > 1)
        {
            return &scene.Meshes[object.Mesh];
        }
    }
    return nullptr;
}

/// Uniform scale of a drawn terrain, which its foliage follows. The panel edits the recipe and keeps the transform. One
/// without a drawn terrain or an even scale, whose own message then names the transform to change.
float32 GetTerrainFoliageScale(const RenderScene& scene, const QString& key)
{
    float32 scale = 1;
    QString error;
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == key && TryGetWorldFoliageScale(object.Transform, scale, error) == true)
        {
            return scale;
        }
    }
    return 1;
}

QString FormatTerrainNumber(const QString& key, float64 value)
{
    if (key == QStringLiteral("seed") || key == QStringLiteral("samples"))
    {
        return QString::number(static_cast<int32>(value));
    }
    return QString::number(value, 'g', QLocale::FloatingPointShortest);
}
} // namespace

class WorldTerrainPanel final : public QWidget
{
public:
    enum class Request : uint8
    {
        Idle,
        LoadingWorld,
        DrawingWorld,
        AssemblingScene
    };

    explicit WorldTerrainPanel(QWidget* parent)
        : QWidget(parent), Title(new QLabel(this)), Mode(new QTabBar(this)), Preset(new QComboBox(this)),
          Randomize(new QPushButton(QStringLiteral("Randomize"), this)),
          Advanced(new QCheckBox(QStringLiteral("Advanced"), this)), Status(new QLabel(this)),
          Compare(new QCheckBox(QStringLiteral("Compare with committed"), this)),
          Frame(new QPushButton(QStringLiteral("Frame Preview"), this)),
          Refresh(new QPushButton(QStringLiteral("Refresh Draft"), this)),
          Cancel(new QPushButton(QStringLiteral("Cancel"), this)), Commit(new QPushButton(this)),
          Import(new QPushButton(QStringLiteral("Choose Height Source…"), this)), HeightmapInfo(new QLabel(this)),
          FlipX(new QCheckBox(QStringLiteral("Flip X"), this)), FlipZ(new QCheckBox(QStringLiteral("Flip Z"), this)),
          Landforms(new WorldTerrainLandformEditor(this)),
          PaintSurface(new QCheckBox(QStringLiteral("Paint surface materials"), this)),
          LayeredMaterials(new QCheckBox(QStringLiteral("Layered materials"), this)),
          Rivers(new QCheckBox(QStringLiteral("Carve rivers"), this)), Water(new WorldTerrainWaterEditor(this)),
          Routes(new WorldTerrainRouteEditor(this)), Foliage(new WorldTerrainFoliageEditor(this)),
          Repair(new QPushButton(this)), ChangeInfo(new QLabel(this)), Sculpt(new QComboBox(this)),
          PaintMaterial(new QComboBox(this)), PickHeight(new QPushButton(QStringLiteral("Pick from surface"), this)),
          BrushRadius(new QDoubleSpinBox(this)), BrushHeight(new QDoubleSpinBox(this)),
          BrushDelta(new QDoubleSpinBox(this)), BrushStrength(new QDoubleSpinBox(this)), Rise(new QDoubleSpinBox(this)),
          ShowSlope(new QCheckBox(QStringLiteral("Show slope at cursor"), this)),
          CookedPages(new QCheckBox(QStringLiteral("Show cooked pages"), this)), CookedInfo(new QLabel(this)),
          Probe(new WorldTerrainProbe(this)), mForm(new QFormLayout), mPresetRow(new QWidget(this))
    {
        setObjectName(QStringLiteral("worldTerrainPanel"));
        QVBoxLayout* layout = new QVBoxLayout(this);
        Title->setWordWrap(true);
        layout->addWidget(Title);
        Mode->setObjectName(QStringLiteral("worldTerrainMode"));
        Mode->setAccessibleName(QStringLiteral("Terrain source"));
        Mode->addTab(QStringLiteral("Flat"));
        Mode->addTab(QStringLiteral("Generate"));
        Mode->addTab(QStringLiteral("Import"));
        layout->addWidget(Mode);
        // The panel column is narrow, so long rows wrap instead of scrolling sideways.
        mForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
        QScrollArea* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        QWidget* fields = new QWidget(scroll);
        QVBoxLayout* fieldLayout = new QVBoxLayout(fields);
        fieldLayout->addLayout(mForm);
        fieldLayout->addStretch();
        scroll->setWidget(fields);
        layout->addWidget(scroll, 1);
        QHBoxLayout* presetLayout = new QHBoxLayout(mPresetRow);
        presetLayout->setContentsMargins(0, 0, 0, 0);
        Preset->setObjectName(QStringLiteral("worldTerrainField:shape"));
        Preset->setAccessibleName(QStringLiteral("Terrain preset"));
        Randomize->setObjectName(QStringLiteral("worldTerrainRandomize"));
        presetLayout->addWidget(Preset, 1);
        presetLayout->addWidget(Randomize);
        mForm->addRow(QStringLiteral("Preset"), mPresetRow);
        Import->setObjectName(QStringLiteral("worldTerrainImportHeightmap"));
        HeightmapInfo->setObjectName(QStringLiteral("worldTerrainHeightmapInfo"));
        HeightmapInfo->setWordWrap(true);
        HeightmapInfo->setTextFormat(Qt::PlainText);
        FlipX->setObjectName(QStringLiteral("worldTerrainFlipX"));
        FlipZ->setObjectName(QStringLiteral("worldTerrainFlipZ"));
#if defined(Q_OS_WASM)
        Import->setEnabled(false);
        Import->setToolTip(
            QStringLiteral("Import terrain height sources in the native editor, then open the saved World here."));
#endif
        mForm->addRow(Import);
#if !defined(Q_OS_WASM)
        Geography = new QPushButton(QStringLiteral("Import Earth terrain…"), this);
        Geography->setObjectName(QStringLiteral("worldTerrainGeography"));
        mForm->addRow(Geography);
#endif
        mForm->addRow(HeightmapInfo);
        mForm->addRow(FlipX);
        mForm->addRow(FlipZ);
        addField(QStringLiteral("width"), QStringLiteral("Width (m)"));
        addField(QStringLiteral("depth"), QStringLiteral("Depth (m)"));
        addField(QStringLiteral("relief"), QStringLiteral("Relief (m)"));
        mForm->addRow(Advanced);
        addField(QStringLiteral("minimumElevation"), QStringLiteral("Base elevation (m)"));
        addField(QStringLiteral("seed"), QStringLiteral("Seed"));
        addField(QStringLiteral("featureSize"), QStringLiteral("Feature size (m)"));
        addField(QStringLiteral("roughness"), QStringLiteral("Roughness"));
        addField(QStringLiteral("samples"), QStringLiteral("Samples per side"));
        Landforms->setObjectName(QStringLiteral("worldTerrainLandforms"));
        mForm->addRow(Landforms);
        PaintSurface->setObjectName(QStringLiteral("worldTerrainPaintSurface"));
        mForm->addRow(PaintSurface);
        Rules = new QPlainTextEdit(this);
        Rules->setObjectName(QStringLiteral("worldTerrainRules"));
        Rules->setAccessibleName(QStringLiteral("Material rules JSON"));
        Rules->setPlaceholderText(QStringLiteral("Empty uses the snow line profile."));
        Rules->setToolTip(
            QStringLiteral("IDs: 1 Grass, 2 Dirt, 3 Rock, 4 Mud, 5 Snow. Ranges are [minimum, maximum, feather]. "
                           "Altitude in metres, slope in m/m, aspect distance from facingDegrees, curvature in 1/m."));
        constexpr int32 RULE_LINES = 8;
        Rules->setMinimumHeight(fontMetrics().lineSpacing() * RULE_LINES);
        Rules->setTabChangesFocus(true);
        Example = new QPushButton(QStringLiteral("Start with example rules"), this);
        Example->setObjectName(QStringLiteral("worldTerrainExampleRules"));
        mForm->addRow(Example);
        mForm->addRow(Rules);
        MaterialInfo = new QLabel(this);
        MaterialInfo->setObjectName(QStringLiteral("worldTerrainMaterialInfo"));
        MaterialInfo->setTextFormat(Qt::PlainText);
        MaterialInfo->setWordWrap(true);
        MaterialInfo->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        mForm->addRow(MaterialInfo);
        LayeredMaterials->setObjectName(QStringLiteral("worldTerrainLayeredMaterials"));
        LayeredMaterials->setToolTip(
            QStringLiteral("Tile a texture set over each material instead of the baked colour. Raster only."));
        mForm->addRow(LayeredMaterials);
        LayerBindings = new QPlainTextEdit(this);
        LayerBindings->setObjectName(QStringLiteral("worldTerrainLayerBindings"));
        LayerBindings->setAccessibleName(QStringLiteral("Material layers JSON"));
        LayerBindings->setToolTip(
            QStringLiteral("Per material ID: repeatMetres, normalScale, projection (Planar or Cliff) and optional "
                           "baseColor, normal and roughness PNG paths in the project, such as "
                           "assets/rock-color.png. Omitted textures use built-in tiles."));
        LayerBindings->setMinimumHeight(fontMetrics().lineSpacing() * RULE_LINES);
        LayerBindings->setTabChangesFocus(true);
        mForm->addRow(LayerBindings);
        addField(QStringLiteral("snowLine"), QStringLiteral("Snow line (m)"));
        Rivers->setObjectName(QStringLiteral("worldTerrainRivers"));
        mForm->addRow(Rivers);
        addField(QStringLiteral("riverSource"), QStringLiteral("River sources"));
        Water->setObjectName(QStringLiteral("worldTerrainWater"));
        mForm->addRow(Water);
        Routes->setObjectName(QStringLiteral("worldTerrainRoutes"));
        mForm->addRow(Routes);
        Foliage->setObjectName(QStringLiteral("worldTerrainFoliage"));
        mForm->addRow(Foliage);
        Sculpt->setObjectName(QStringLiteral("worldTerrainSculptBrush"));
        Sculpt->addItem(QStringLiteral("Off"), static_cast<int32>(TerrainBrush::Off));
        Sculpt->addItem(QStringLiteral("Flatten"), static_cast<int32>(TerrainBrush::Flatten));
        Sculpt->addItem(QStringLiteral("Raise / Lower"), static_cast<int32>(TerrainBrush::RaiseLower));
        Sculpt->addItem(QStringLiteral("Smooth"), static_cast<int32>(TerrainBrush::Smooth));
        Sculpt->addItem(QStringLiteral("Paint"), static_cast<int32>(TerrainBrush::Paint));
        Sculpt->addItem(QStringLiteral("Relax steep slopes"), static_cast<int32>(TerrainBrush::RelaxSlope));
        PaintMaterial->setObjectName(QStringLiteral("worldTerrainPaintMaterial"));
        PaintMaterial->addItem(QStringLiteral("Grass"), terrain_palette::GRASS);
        PaintMaterial->addItem(QStringLiteral("Dirt"), terrain_palette::DIRT);
        PaintMaterial->addItem(QStringLiteral("Rock"), terrain_palette::ROCK);
        PaintMaterial->addItem(QStringLiteral("Mud"), terrain_palette::MUD);
        PaintMaterial->addItem(QStringLiteral("Snow"), terrain_palette::SNOW);
        PickHeight->setObjectName(QStringLiteral("worldTerrainPickHeight"));
        PickHeight->setCheckable(true);
        BrushRadius->setObjectName(QStringLiteral("worldTerrainBrushRadius"));
        BrushRadius->setDecimals(BRUSH_DECIMAL_PLACES);
        BrushRadius->setRange(MIN_TERRAIN_BRUSH_RADIUS_METRES, MAX_TERRAIN_BRUSH_RADIUS_METRES);
        BrushRadius->setValue(DEFAULT_BRUSH_RADIUS_METRES);
        BrushHeight->setObjectName(QStringLiteral("worldTerrainBrushHeight"));
        BrushHeight->setDecimals(BRUSH_DECIMAL_PLACES);
        BrushHeight->setRange(-MAX_TERRAIN_BRUSH_HEIGHT_METRES, MAX_TERRAIN_BRUSH_HEIGHT_METRES);
        BrushDelta->setObjectName(QStringLiteral("worldTerrainBrushDelta"));
        BrushDelta->setDecimals(BRUSH_DECIMAL_PLACES);
        BrushDelta->setRange(-MAX_TERRAIN_BRUSH_HEIGHT_METRES, MAX_TERRAIN_BRUSH_HEIGHT_METRES);
        BrushDelta->setValue(1);
        BrushStrength->setObjectName(QStringLiteral("worldTerrainBrushStrength"));
        BrushStrength->setDecimals(BRUSH_DECIMAL_PLACES);
        constexpr float64 MINIMUM_SMOOTH_STRENGTH = 0.001;
        BrushStrength->setRange(MINIMUM_SMOOTH_STRENGTH, 1);
        constexpr float64 SMOOTH_STRENGTH_STEP = 0.1;
        BrushStrength->setSingleStep(SMOOTH_STRENGTH_STEP);
        BrushStrength->setValue(0.5);
        mForm->addRow(QStringLiteral("Sculpt brush"), Sculpt);
        mForm->addRow(QStringLiteral("Material"), PaintMaterial);
        mForm->addRow(QStringLiteral("Radius (m)"), BrushRadius);
        mForm->addRow(QStringLiteral("Target height (m)"), BrushHeight);
        mForm->addRow(PickHeight);
        mForm->addRow(QStringLiteral("Height change (m)"), BrushDelta);
        mForm->addRow(QStringLiteral("Strength"), BrushStrength);
        Rise->setObjectName(QStringLiteral("worldTerrainRise"));
        Rise->setDecimals(BRUSH_DECIMAL_PLACES);
        Rise->setRange(MINIMUM_SMOOTH_STRENGTH, MAX_TERRAIN_RISE);
        Rise->setValue(1);
        mForm->addRow(QStringLiteral("Rise threshold (m/m)"), Rise);
        ShowSlope->setObjectName(QStringLiteral("worldTerrainShowSlope"));
        mForm->addRow(ShowSlope);
        Status->setObjectName(QStringLiteral("worldTerrainStatus"));
        Status->setWordWrap(true);
        Status->setTextFormat(Qt::PlainText);
        Status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        QScrollArea* messages = new QScrollArea(this);
        messages->setWidgetResizable(true);
        messages->setFrameShape(QFrame::NoFrame);
        constexpr int32 STATUS_LINES = 4;
        messages->setFixedHeight(fontMetrics().lineSpacing() * STATUS_LINES);
        messages->setWidget(Status);
        layout->addWidget(messages);
        // The repair sits under the message that explains it.
        Repair->setObjectName(QStringLiteral("worldTerrainRepair"));
        Repair->hide();
        layout->addWidget(Repair);
        ChangeInfo->setObjectName(QStringLiteral("worldTerrainChangeInfo"));
        ChangeInfo->setWordWrap(true);
        ChangeInfo->setTextFormat(Qt::PlainText);
        ChangeInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
        ChangeInfo->hide();
        layout->addWidget(ChangeInfo);
        Compare->setObjectName(QStringLiteral("worldTerrainCompare"));
        Frame->setObjectName(QStringLiteral("worldTerrainFrame"));
        Refresh->setObjectName(QStringLiteral("worldTerrainRefresh"));
        Cancel->setObjectName(QStringLiteral("worldTerrainCancel"));
        Commit->setObjectName(QStringLiteral("worldTerrainCommit"));
        layout->addWidget(Compare);
        CookedPages->setObjectName(QStringLiteral("worldTerrainCookedPages"));
        CookedPages->setToolTip(QStringLiteral("Cook this terrain into versioned height pages, read each page back "
                                               "and draw the page borders at the decoded heights."));
        CookedInfo->setObjectName(QStringLiteral("worldTerrainCookedInfo"));
        CookedInfo->setWordWrap(true);
        CookedInfo->setTextFormat(Qt::PlainText);
        CookedInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
        CookedInfo->hide();
        layout->addWidget(CookedPages);
        layout->addWidget(CookedInfo);
        Probe->hide();
        layout->addWidget(Probe);
        layout->addWidget(Frame);
        layout->addWidget(Refresh);
        QHBoxLayout* footer = new QHBoxLayout;
        footer->addWidget(Cancel);
        footer->addWidget(Commit);
        layout->addLayout(footer);
        Timer.setSingleShot(true);
        Timer.setInterval(TERRAIN_PREVIEW_DELAY_MILLISECONDS);
        // A dragged stroke previews as soon as the event loop is free; the busy pipeline paces it.
        LiveTimer.setSingleShot(true);
        LiveTimer.setInterval(0);
        hide();
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the component schema, then the recipe it describes.
    void Begin(const QJsonObject& definition, const QJsonObject& recipe, const QString& name)
    {
        mDefinitions = {};
        mInitialRecipe = recipe;
        if (recipe.isEmpty() == true)
        {
            // New terrain records the latest noise layout; an existing recipe keeps the layout it was saved with.
            SetLatestTerrainNoiseLayout(mInitialRecipe);
        }
        for (const QJsonValue entry : definition.value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = entry.toObject();
            const QString key = property.value(QStringLiteral("id")).toString();
            mDefinitions.insert(key, property);
            if (mInitialRecipe.contains(key) == false)
            {
                mInitialRecipe.insert(key, property.value(QStringLiteral("default")));
            }
        }
        const QSignalBlocker rulesBlock(Rules);
        const QSignalBlocker layeredBlock(LayeredMaterials);
        const QSignalBlocker bindingsBlock(LayerBindings);
        const QJsonObject layers = recipe.value(TERRAIN_LAYERS_FIELD).toObject();
        LayeredMaterials->setChecked(recipe.contains(TERRAIN_LAYERS_FIELD));
        LayerBindings->setPlainText(layers.isEmpty() == true
                                        ? QString()
                                        : QString::fromUtf8(QJsonDocument(layers).toJson(QJsonDocument::Indented)));
        const QJsonObject rules = recipe.value(TERRAIN_RULES_FIELD).toObject();
        Rules->setPlainText(rules.isEmpty() == true
                                ? QString{}
                                : QString::fromUtf8(QJsonDocument(rules).toJson(QJsonDocument::Indented)));
        MaterialInfo->clear();
        const QSignalBlocker modeBlock(Mode);
        const QSignalBlocker presetBlock(Preset);
        const QSignalBlocker compareBlock(Compare);
        const QSignalBlocker advancedBlock(Advanced);
        const QSignalBlocker sculptBlock(Sculpt);
        const QSignalBlocker pickBlock(PickHeight);
        Sculpt->setCurrentIndex(0);
        PickHeight->setChecked(false);
        for (int32 row = 0; row < mForm->rowCount(); ++row)
        {
            mForm->setRowVisible(row, true);
        }
        mForm->setRowVisible(Foliage, IsPaintingFoliage);
        mForm->setRowVisible(Sculpt, name.isEmpty() == false && IsPaintingFoliage == false);
        Sculpt->setEnabled(false);
        const QString shape = mInitialRecipe.value(QStringLiteral("shape")).toString();
        const bool hasSampledSource = shape == SAMPLED_TERRAIN_SHAPE;
        const bool hasHeightSource = shape == HEIGHTMAP_SHAPE || hasSampledSource == true;
        SetHeightSource(
            mInitialRecipe.value(hasSampledSource == true ? SAMPLED_TERRAIN_FIELD : HEIGHTMAP_FIELD).toObject(),
            hasSampledSource);
        Mode->setCurrentIndex(hasHeightSource == true           ? IMPORT_TAB
                              : shape == QStringLiteral("Flat") ? FLAT_TAB
                                                                : GENERATE_TAB);
        Preset->clear();
        const QJsonArray choices =
            mDefinitions.value(QStringLiteral("shape")).toObject().value(QStringLiteral("choices")).toArray();
        for (const QJsonValue choice : choices)
        {
            if (choice.toString() != QStringLiteral("Flat") && choice.toString() != HEIGHTMAP_SHAPE &&
                choice.toString() != SAMPLED_TERRAIN_SHAPE)
            {
                Preset->addItem(choice.toString());
            }
        }
        if (shape != QStringLiteral("Flat") && hasHeightSource == false)
        {
            Preset->setCurrentText(shape);
        }
        Advanced->setChecked(false);
        Compare->setChecked(false);
        {
            const QSignalBlocker surfaceBlock(PaintSurface);
            const QSignalBlocker riversBlock(Rivers);
            PaintSurface->setChecked(mInitialRecipe.value(QStringLiteral("surface")).toString() !=
                                     QStringLiteral("Plain"));
            PaintSurface->setToolTip(
                mDefinitions.value(QStringLiteral("surface")).toObject().value(QStringLiteral("help")).toString());
            Rivers->setChecked(mInitialRecipe.value(QStringLiteral("rivers")).toBool());
            Rivers->setToolTip(
                mDefinitions.value(QStringLiteral("rivers")).toObject().value(QStringLiteral("help")).toString());
        }
        {
            const QSignalBlocker waterBlock(Water);
            Water->SetRecipe(mInitialRecipe);
            const QSignalBlocker landformBlock(Landforms);
            Landforms->SetRecipe(mInitialRecipe);
            const QSignalBlocker routesBlock(Routes);
            Routes->SetRecipe(mInitialRecipe);
            const QSignalBlocker foliageBlock(Foliage);
            Foliage->SetRecipe(mInitialRecipe);
            IsProposalQueued = false;
        }
        ReadyPositionsMesh.clear();
        ChangeInfo->hide();
        ClearRepair();
        for (QMap<QString, QLineEdit*>::const_iterator field = Fields.constBegin(); field != Fields.constEnd(); ++field)
        {
            const QSignalBlocker blocker(field.value());
            if (field.key() != QStringLiteral("relief"))
            {
                field.value()->setText(FormatTerrainNumber(field.key(), mInitialRecipe.value(field.key()).toDouble()));
                field.value()->setToolTip(
                    mDefinitions.value(field.key()).toObject().value(QStringLiteral("help")).toString());
            }
        }
        SetNumber(QStringLiteral("relief"),
                  mInitialRecipe.value(QStringLiteral("maximumElevation")).toDouble() -
                      mInitialRecipe.value(QStringLiteral("minimumElevation")).toDouble());
        Fields.value(QStringLiteral("relief"))
            ->setToolTip(QStringLiteral("The configured elevation range in metres above the base."));
        Title->setText(name.isEmpty() == true      ? QStringLiteral("Add Terrain")
                       : IsPaintingFoliage == true ? QStringLiteral("Paint Foliage · %1").arg(name)
                                                   : QStringLiteral("Terrain · %1 · Source").arg(name));
        Commit->setText(name.isEmpty() == true      ? QStringLiteral("Create Terrain")
                        : IsPaintingFoliage == true ? QStringLiteral("Apply Layer Settings")
                                                    : QStringLiteral("Apply Source Changes"));
        Mode->setVisible(IsPaintingFoliage == false);
        Compare->setVisible(name.isEmpty() == false);
        Compare->setEnabled(false);
        Frame->setEnabled(false);
        Refresh->hide();
        UpdateFields();
        show();
    }

    void UpdateFields()
    {
        if (IsPaintingFoliage == true)
        {
            // The dock shows the plants alone; Edit Terrain owns the ground below them.
            for (int32 row = 0; row < mForm->rowCount(); ++row)
            {
                mForm->setRowVisible(row, false);
            }
            mForm->setRowVisible(Foliage, true);
            mForm->setRowVisible(ShowSlope, Foliage->IsBrushing());
            return;
        }
        const bool isFlat = Mode->currentIndex() == FLAT_TAB;
        const bool isImport = Mode->currentIndex() == IMPORT_TAB;
        const bool hasSampledSource = isImport == true && mHasSampledSource == true;
        const bool isGenerate = Mode->currentIndex() == GENERATE_TAB;
        const bool hasAdvanced = isGenerate == true && Advanced->isChecked() == true;
        mForm->setRowVisible(mPresetRow, isGenerate);
        mForm->setRowVisible(Import, isImport);
#if !defined(Q_OS_WASM)
        mForm->setRowVisible(Geography, isImport == true && Target.isEmpty() == true);
#endif
        mForm->setRowVisible(HeightmapInfo, isImport);
        mForm->setRowVisible(FlipX, isImport == true && hasSampledSource == false);
        mForm->setRowVisible(FlipZ, isImport == true && hasSampledSource == false);
        mForm->setRowVisible(Fields.value(QStringLiteral("width")), hasSampledSource == false);
        mForm->setRowVisible(Fields.value(QStringLiteral("depth")), hasSampledSource == false);
        mForm->setRowVisible(Fields.value(QStringLiteral("relief")), isFlat == false && hasSampledSource == false);
        mForm->setRowVisible(Advanced, isGenerate);
        mForm->setRowVisible(Fields.value(QStringLiteral("minimumElevation")),
                             isFlat == true || (isImport == true && hasSampledSource == false) || hasAdvanced == true);
        const TerrainBrush brush = GetBrush();
        mForm->setRowVisible(BrushRadius, brush != TerrainBrush::Off);
        mForm->setRowVisible(BrushHeight, brush == TerrainBrush::Flatten);
        const bool hasRules = Rules->toPlainText().trimmed().isEmpty() == false;
        const bool hasSurface = PaintSurface->isChecked();
        const bool canInspect = hasSurface == true && hasRules == true;
        mForm->setRowVisible(Example, hasSurface == true && hasRules == false);
        mForm->setRowVisible(Rules, hasSurface);
        mForm->setRowVisible(LayeredMaterials, hasSurface);
        mForm->setRowVisible(LayerBindings, hasSurface == true && LayeredMaterials->isChecked() == true);
        mForm->setRowVisible(MaterialInfo, canInspect);
        mForm->setRowVisible(PickHeight, brush == TerrainBrush::Flatten || canInspect == true);
        PickHeight->setText(brush == TerrainBrush::Flatten ? QStringLiteral("Pick from surface")
                                                           : QStringLiteral("Pick material weights"));
        mForm->setRowVisible(BrushDelta, brush == TerrainBrush::RaiseLower);
        mForm->setRowVisible(BrushStrength, brush == TerrainBrush::Smooth || brush == TerrainBrush::Paint);
        mForm->setRowVisible(PaintMaterial, brush == TerrainBrush::Paint);
        mForm->setRowVisible(Rise, brush == TerrainBrush::RelaxSlope);
        mForm->setRowVisible(ShowSlope, brush != TerrainBrush::Off);
        mForm->setRowVisible(Fields.value(QStringLiteral("snowLine")), hasSurface == true && hasRules == false);
        mForm->setRowVisible(Fields.value(QStringLiteral("riverSource")), Rivers->isChecked());
        mForm->setRowVisible(Water, Rivers->isChecked());
        for (const QString& key : {QStringLiteral("seed"),
                                   QStringLiteral("featureSize"),
                                   QStringLiteral("roughness"),
                                   QStringLiteral("samples")})
        {
            mForm->setRowVisible(Fields.value(key), hasAdvanced);
        }
    }

    [[nodiscard]] bool ReadRecipe(QJsonObject& outRecipe)
    {
        QJsonObject recipe = mInitialRecipe;
        const bool isFlat = Mode->currentIndex() == FLAT_TAB;
        const bool isImport = Mode->currentIndex() == IMPORT_TAB;
        const bool hasSampledSource = isImport == true && mHasSampledSource == true;
        if (isImport == true && mHeightSource.isEmpty() == true)
        {
#if defined(Q_OS_WASM)
            Status->setText(
                QStringLiteral("Import the height source in the native editor, then reopen the saved World here."));
#else
            Status->setText(QStringLiteral("Choose a grayscale PNG or a sampled height JSON file."));
#endif
            return false;
        }
        recipe.remove(HEIGHTMAP_FIELD);
        recipe.remove(SAMPLED_TERRAIN_FIELD);
        if (hasSampledSource == true)
        {
            SetSampledTerrainSource(mHeightSource, recipe);
        }
        else
        {
            recipe.insert(QStringLiteral("shape"),
                          isImport == true ? QString(HEIGHTMAP_SHAPE)
                          : isFlat == true ? QStringLiteral("Flat")
                                           : Preset->currentText());
        }
        if (isImport == true && hasSampledSource == false)
        {
            QJsonObject map = mHeightSource;
            map.insert(QStringLiteral("flipX"), FlipX->isChecked());
            map.insert(QStringLiteral("flipZ"), FlipZ->isChecked());
            recipe.insert(HEIGHTMAP_FIELD, map);
        }
        recipe.insert(QStringLiteral("surface"),
                      PaintSurface->isChecked() == true ? QStringLiteral("Generated") : QStringLiteral("Plain"));
        recipe.insert(QStringLiteral("rivers"), Rivers->isChecked());
        const QString text = Rules->toPlainText().trimmed();
        if (text.isEmpty() == true)
        {
            recipe.remove(TERRAIN_RULES_FIELD);
        }
        else
        {
            QJsonParseError error;
            const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &error);
            if (document.isObject() == false)
            {
                Status->setText(QStringLiteral("Enter a material rules JSON object. Check byte %1 or clear the field "
                                               "for the snow line profile.")
                                    .arg(error.offset));
                return false;
            }
            recipe.insert(TERRAIN_RULES_FIELD, document.object());
        }
        // Plain terrain has no materials to layer, so its bindings leave with the painted surface.
        if (PaintSurface->isChecked() == false || LayeredMaterials->isChecked() == false)
        {
            recipe.remove(TERRAIN_LAYERS_FIELD);
        }
        else
        {
            QJsonParseError error;
            const QJsonDocument document = QJsonDocument::fromJson(LayerBindings->toPlainText().toUtf8(), &error);
            if (document.isObject() == false)
            {
                Status->setText(QStringLiteral("Enter a material layers JSON object. Check byte %1, or turn Layered "
                                               "materials off and on to restore the built-in tiles.")
                                    .arg(error.offset));
                return false;
            }
            recipe.insert(TERRAIN_LAYERS_FIELD, document.object());
        }
        Water->WriteRecipe(recipe);
        Landforms->WriteRecipe(recipe);
        Routes->WriteRecipe(recipe);
        Foliage->WriteRecipe(recipe);
        SetTerrainRecipeVersion(recipe);
        for (QMap<QString, QLineEdit*>::const_iterator field = Fields.constBegin(); field != Fields.constEnd(); ++field)
        {
            if (hasSampledSource == true && IsTerrainSurfaceProperty(field.key()) == false)
            {
                continue;
            }
            // Surface and river fields apply to every source; the shape fields only to generated terrain.
            const bool isSourceIndependent =
                field.key() == QStringLiteral("width") || field.key() == QStringLiteral("depth") ||
                field.key() == QStringLiteral("minimumElevation") || IsTerrainSurfaceProperty(field.key()) == true;
            if (field.key() == QStringLiteral("relief") ||
                ((isFlat == true || isImport == true) && isSourceIndependent == false))
            {
                continue;
            }
            if (readField(field.key(), mDefinitions.value(field.key()).toObject(), recipe) == false)
            {
                return false;
            }
        }
        if (hasSampledSource == true)
        {
            outRecipe = foundation::Move(recipe);
            return true;
        }
        const float64 base = recipe.value(QStringLiteral("minimumElevation")).toDouble();
        const QJsonObject upper = mDefinitions.value(QStringLiteral("maximumElevation")).toObject();
        if (isFlat == true)
        {
            if (recipe.value(QStringLiteral("maximumElevation")).toDouble() < base)
            {
                recipe.insert(QStringLiteral("maximumElevation"), base);
            }
        }
        else
        {
            const QJsonObject reliefDefinition{
                {QStringLiteral("type"), QStringLiteral("number")},
                {QStringLiteral("label"), QStringLiteral("Relief")},
                {QStringLiteral("min"), 0},
                {QStringLiteral("max"), upper.value(QStringLiteral("max")).toDouble() - base}};
            if (readField(QStringLiteral("relief"), reliefDefinition, recipe) == false)
            {
                return false;
            }
            const float64 relief = recipe.take(QStringLiteral("relief")).toDouble();
            const float64 initialBase = mInitialRecipe.value(QStringLiteral("minimumElevation")).toDouble();
            const float64 initialMaximum = mInitialRecipe.value(QStringLiteral("maximumElevation")).toDouble();
            // Preserve the stored JSON value when the elevation mapping is unchanged.
            if (base != initialBase || relief != initialMaximum - initialBase)
            {
                recipe.insert(QStringLiteral("maximumElevation"), base + relief);
            }
        }
        outRecipe = foundation::Move(recipe);
        return true;
    }

    /// Fill the rules with a meadow, outcrop and snow profile.
    void StartRules()
    {
        Rules->setPlainText(QStringLiteral(R"({
  "seed": 42,
  "rules": [
    {"name":"Meadow","material":1,"weight":1,"slope":[0,0.45,0.3]},
    {"name":"Outcrop","material":3,"weight":2,"slope":[0.65,100,0.3],"variation":0.15},
    {"name":"Sheltered snow","material":5,"weight":3,"altitude":[5,128,1],"facingDegrees":0,"aspect":[0,65,30],"curvature":[-10,0,0.1]}
  ]
})"));
    }

    /// Restore the built-in layers. Layers blend named rules, so a terrain without any also gets the example ones.
    void StartLayers()
    {
        if (Rules->toPlainText().trimmed().isEmpty() == true)
        {
            const QSignalBlocker block(Rules);
            StartRules();
        }
        const QSignalBlocker block(LayerBindings);
        LayerBindings->setPlainText(
            QString::fromUtf8(QJsonDocument(MakeDefaultTerrainLayers()).toJson(QJsonDocument::Indented)));
    }

    void SetHeightSource(const QJsonObject& source, bool hasSampledSource)
    {
        mHeightSource = source;
        mHasSampledSource = hasSampledSource;
        const QSignalBlocker blockX(FlipX);
        const QSignalBlocker blockZ(FlipZ);
        FlipX->setChecked(source.value(QStringLiteral("flipX")).toBool());
        FlipZ->setChecked(source.value(QStringLiteral("flipZ")).toBool());
        const QJsonArray rows = source.value(QStringLiteral("rows")).toArray();
        if (hasSampledSource == true && rows.isEmpty() == false)
        {
            const QJsonObject geography = source.value(QStringLiteral("copernicus")).toObject();
            if (geography.isEmpty() == false)
            {
                HeightmapInfo->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
                HeightmapInfo->setText(
                    QStringLiteral("GLO-30 · %1 · centre %2 m above EGM2008. Copy this credit when distributing. "
                                   "Copernicus providers accept no liability.\n%3\n%4")
                        .arg(geography.value(QStringLiteral("tile")).toString())
                        .arg(geography.value(QStringLiteral("datumMetres")).toDouble())
                        .arg(geography.value(QStringLiteral("notice")).toString(),
                             geography.value(QStringLiteral("terms")).toString()));
                return;
            }
            HeightmapInfo->setText(QStringLiteral("%1 × %2 exact samples, %3 m apart. First sample at local −X, −Z.")
                                       .arg(rows.first().toArray().size())
                                       .arg(rows.size())
                                       .arg(source.value(QStringLiteral("spacingMetres")).toDouble(),
                                            0,
                                            'g',
                                            QLocale::FloatingPointShortest));
            return;
        }
        HeightmapInfo->setText(
            rows.isEmpty() == true
                ? QStringLiteral("Choose a grayscale PNG or a sampled height JSON file.")
                : QStringLiteral("%1 × %2 samples. Image top-left maps to local −X, −Z before flips.")
                      .arg(rows.first().toArray().size())
                      .arg(rows.size()));
    }

    [[nodiscard]] const QJsonObject& GetCommittedRecipe() const
    {
        return mInitialRecipe;
    }

    [[nodiscard]] LUDUS_INLINE TerrainBrush GetBrush() const
    {
        return static_cast<TerrainBrush>(Sculpt->currentData().toInt());
    }

    [[nodiscard]] float32 GetBrushValue() const
    {
        switch (GetBrush())
        {
            case TerrainBrush::Flatten:
                return static_cast<float32>(BrushHeight->value());
            case TerrainBrush::RaiseLower:
                return static_cast<float32>(BrushDelta->value());
            case TerrainBrush::RelaxSlope:
                return static_cast<float32>(Rise->value());
            case TerrainBrush::Paint:
            case TerrainBrush::Smooth:
                return static_cast<float32>(BrushStrength->value());
            case TerrainBrush::Off:
                return 0;
        }
        return 0;
    }

    /// Whether a drag on the terrain makes a sculpt, paint or foliage stroke.
    [[nodiscard]] bool HasStrokeTool() const
    {
        return GetBrush() != TerrainBrush::Off || Foliage->IsBrushing() == true;
    }

    [[nodiscard]] float32 GetBrushRadius() const
    {
        return Foliage->GetTool() != WorldFoliageTool::Off ? Foliage->GetRadius()
                                                           : static_cast<float32>(BrushRadius->value());
    }

    [[nodiscard]] bool AppendStroke(QJsonObject& inoutRecipe, const QJsonArray& points, QString& outError) const
    {
        if (Foliage->IsBrushing() == true)
        {
            return Foliage->AppendStroke(points, inoutRecipe, outError);
        }
        return AppendTerrainStroke(inoutRecipe,
                                   points,
                                   static_cast<float32>(BrushRadius->value()),
                                   GetBrush(),
                                   GetBrushValue(),
                                   outError,
                                   static_cast<uint16>(PaintMaterial->currentData().toUInt()));
    }

    void SetStrokePending(bool isPending)
    {
        Mode->setEnabled(isPending == false);
        Preset->setEnabled(isPending == false);
        Randomize->setEnabled(isPending == false);
        Advanced->setEnabled(isPending == false);
#if !defined(Q_OS_WASM)
        Import->setEnabled(isPending == false);
        Geography->setEnabled(isPending == false);
#endif
        FlipX->setEnabled(isPending == false);
        FlipZ->setEnabled(isPending == false);
        PaintSurface->setEnabled(isPending == false);
        Rules->setEnabled(isPending == false);
        LayeredMaterials->setEnabled(isPending == false);
        LayerBindings->setEnabled(isPending == false);
        Example->setEnabled(isPending == false);
        Rivers->setEnabled(isPending == false);
        Water->setEnabled(isPending == false);
        Landforms->setEnabled(isPending == false);
        Routes->setEnabled(isPending == false);
        Foliage->setEnabled(isPending == false);
        BrushRadius->setEnabled(isPending == false);
        BrushHeight->setEnabled(isPending == false);
        BrushDelta->setEnabled(isPending == false);
        Rise->setEnabled(isPending == false);
        BrushStrength->setEnabled(isPending == false);
        PaintMaterial->setEnabled(isPending == false);
        PickHeight->setEnabled(isPending == false);
        for (QLineEdit* field : Fields)
        {
            field->setEnabled(isPending == false);
        }
    }

    void RebaseRecipe(const QJsonObject& recipe)
    {
        if (recipe.isEmpty() == false)
        {
            mInitialRecipe = recipe;
            const QSignalBlocker foliageBlock(Foliage);
            Foliage->RebaseRecipe(recipe);
        }
    }

    /// Whether the next click on the terrain places water or part of the planned routes, uses the landform tool or
    /// inspects a plant.
    [[nodiscard]] bool IsPlacing() const
    {
        return Water->IsPlacing() == true || Routes->IsPlacing() == true ||
               Landforms->GetTool() != TerrainLandformTool::Off || Foliage->GetTool() == WorldFoliageTool::Inspect;
    }

    void StopPlacing()
    {
        Water->StopPlacing();
        Routes->StopPlacing();
        Landforms->StopTool();
        Foliage->StopTool();
    }

    void ClearRepair()
    {
        DraftRepair = {};
        Repair->hide();
    }

    /// Offer the change that resolves a failed draft's guide, water or foliage conflict, if one does.
    /// @param foliageScale Uniform scale of the terrain's World transform.
    void OfferRepair(const QJsonObject& recipe, float32 foliageScale)
    {
        content::terrain::TerrainLandformConflict landform;
        IsLandformRepair = FindTerrainLandformConflict(recipe, landform);
        IsFoliageRepair = false;
        bool isRepairable = false;
        if (IsLandformRepair == true)
        {
            // The guide to change is the one the message names first.
            Landforms->SelectGuide(static_cast<qsizetype>(landform.Guide));
            isRepairable = ProposeTerrainLandformRepair(recipe, landform, DraftRepair);
        }
        else
        {
            content::terrain::TerrainWaterwayConflict water;
            isRepairable = FindTerrainWaterConflict(recipe, water) == true &&
                           ProposeTerrainWaterRepair(recipe, water, DraftRepair) == true;
            if (isRepairable == false)
            {
                const uint64 domainId = QRandomGenerator::system()->generate64();
                IsFoliageRepair =
                    ProposeWorldFoliageRepair(recipe, domainId == 0 ? 1 : domainId, foliageScale, DraftRepair);
                isRepairable = IsFoliageRepair;
            }
        }
        if (isRepairable == true)
        {
            Repair->setText(DraftRepair.Action + QStringLiteral("…"));
            Repair->show();
        }
    }

    /// Report what the ready view changed since the last one and how long its preview took.
    void ShowChange(const QList<math::Vector3>& positionsMesh)
    {
        TerrainChange change;
        const bool hasPrevious = ReadyPositionsMesh.isEmpty() == false;
        const bool isComparable = MeasureTerrainChange(ReadyPositionsMesh, positionsMesh, change);
        ReadyPositionsMesh = positionsMesh;
        ChangeInfo->setVisible(hasPrevious);
        if (hasPrevious == false)
        {
            return;
        }
        const QString latency = QStringLiteral("Preview ready in %1 ms.").arg(PreviewClock.elapsed());
        constexpr int32 EXTENT_DECIMALS = 1;
        const auto format = [](float32 metres) -> QString {
            return QString::number(static_cast<float64>(metres), 'f', EXTENT_DECIMALS);
        };
        ChangeInfo->setText(isComparable == false ? QStringLiteral("The sample grid changed. ") + latency
                            : change.Samples == 0
                                ? QStringLiteral("No height changed. ") + latency
                                : QStringLiteral("Changed %1 of %2 samples, X %3 to %4 m and Z %5 to %6 m. ")
                                          .arg(change.Samples)
                                          .arg(positionsMesh.size())
                                          .arg(format(change.MinimumMesh.X), format(change.MaximumMesh.X))
                                          .arg(format(change.MinimumMesh.Y), format(change.MaximumMesh.Y)) +
                                      latency);
    }

    void ClearStroke()
    {
        StrokeRecipe = {};
        StrokeBaseScene = {};
        IsStrokeLive = false;
        IsFoliageStep = false;
        LiveTimer.stop();
        SetStrokePending(false);
    }

    void AcceptStroke(const QJsonObject& recipe)
    {
        RebaseRecipe(recipe);
        ClearStroke();
    }

    void RandomizeSeed()
    {
        const uint32 maximum = static_cast<uint32>(
            mDefinitions.value(QStringLiteral("seed")).toObject().value(QStringLiteral("max")).toDouble());
        const uint32 count = maximum + 1;
        const uint32 seed = QRandomGenerator::global()->bounded(count);
        const uint32 current = Fields.value(QStringLiteral("seed"))->text().toUInt();
        SetNumber(QStringLiteral("seed"), seed == current ? (seed + 1) % count : seed);
    }

    void SetNumber(const QString& key, float64 number)
    {
        QLineEdit* field = Fields.value(key);
        LUDUS_REQUIRE(field != nullptr);
        const QSignalBlocker blocker(field);
        field->setText(FormatTerrainNumber(key, number));
    }

    [[nodiscard]] float64 ClampExtent(const QString& key, float64 extent) const
    {
        const QJsonObject definition = mDefinitions.value(key).toObject();
        const float64 minimum = definition.value(QStringLiteral("min")).toDouble();
        const float64 maximum = definition.value(QStringLiteral("max")).toDouble();
        return extent < minimum ? minimum : extent > maximum ? maximum : extent;
    }

    QLabel* Title;
    QTabBar* Mode;
    QComboBox* Preset;
    QPushButton* Randomize;
    QCheckBox* Advanced;
    QLabel* Status;
    QCheckBox* Compare;
    QPushButton* Frame;
    QPushButton* Refresh;
    QPushButton* Cancel;
    QPushButton* Commit;
    QPushButton* Import;
#if !defined(Q_OS_WASM)
    QPushButton* Geography;
#endif
    QLabel* HeightmapInfo;
    QCheckBox* FlipX;
    QCheckBox* FlipZ;
    WorldTerrainLandformEditor* Landforms;
    QCheckBox* PaintSurface;
    QCheckBox* LayeredMaterials;
    QPlainTextEdit* LayerBindings;
    QPlainTextEdit* Rules;
    QPushButton* Example;
    QLabel* MaterialInfo;
    QCheckBox* Rivers;
    WorldTerrainWaterEditor* Water;
    WorldTerrainRouteEditor* Routes;
    WorldTerrainFoliageEditor* Foliage;
    QPushButton* Repair;
    QLabel* ChangeInfo;
    QComboBox* Sculpt;
    QComboBox* PaintMaterial;
    QPushButton* PickHeight;
    QDoubleSpinBox* BrushRadius;
    QDoubleSpinBox* BrushHeight;
    QDoubleSpinBox* BrushDelta;
    QDoubleSpinBox* BrushStrength;
    QDoubleSpinBox* Rise;
    QCheckBox* ShowSlope;
    QCheckBox* CookedPages;
    QLabel* CookedInfo;
    WorldTerrainProbe* Probe;
    QMap<QString, QLineEdit*> Fields;
    QTimer Timer;
    QTimer LiveTimer;

    // The existing renderer and World document own the derived frame and the undo stack.
    QJsonObject Base;
    QJsonObject Transform;
    WorldDocument ReadyWorld;
    QJsonObject ReadyRecipe;
    /// The recipe Cooked was cooked from; empty when no inspection is held.
    QJsonObject CookedRecipe;
    /// The ready view's cooked revision while Show cooked pages is on.
    TerrainCookedInspection Cooked;
#if !defined(Q_OS_WASM)
    /// The one route solve or proposal in flight. A newer recipe waits for it.
    QFutureWatcher<TerrainRouteJob> RouteWatcher;
#endif
    QJsonObject StrokeRecipe;
    /// The ready committed view a live stroke started from; failure and cancellation show it again.
    RenderScene StrokeBaseScene;
    qsizetype RemovedStrokes = 0;
    /// Outlets, lakes and crossings a smaller footprint cuts from the ready draft.
    qsizetype RemovedWater = 0;
    /// Landform guides a smaller footprint cuts from the ready draft.
    qsizetype RemovedLandforms = 0;
    /// Places, routes and protected areas a smaller footprint cuts from the ready draft.
    qsizetype RemovedRoutes = 0;
    /// Foliage strokes a smaller footprint cuts from the ready draft.
    qsizetype RemovedFoliage = 0;
    /// The change the Repair button offers; its recipe is empty while there is none.
    TerrainRepair DraftRepair;
    /// Positions of the last ready view, to measure what the next one changes.
    QList<math::Vector3> ReadyPositionsMesh;
    /// Started when the author's edit asked for a preview.
    QElapsedTimer PreviewClock;
    WorldDocument Candidate;
    RenderScene PreviousScene;
    /// The scene the viewport presented when the request in flight began.
    QByteArray PriorIdentity;
    QByteArray DrawingIdentity;
    QString Target;
    QString ReadyKey;
    QString CandidateKey;
    uint64 WorldGeneration = 0;
    uint64 Sequence = 0;
    uint64 RequestedSequence = 0;
    uint64 ReadySequence = 0;
    // A live stroke's points advance LiveSequence without invalidating the ready committed view.
    uint64 LiveSequence = 0;
    uint64 RequestedLiveSequence = 0;
    Request Stage = Request::Idle;
    bool IsOpen = false;
    bool IsComparing = false;
    bool HasDraftView = false;
    bool ShouldFrame = false;
    bool IsCancellingScene = false;
    bool ShouldRestore = false;
    bool HasConflict = false;
    /// StrokeRecipe holds the stroke still being dragged. Its previews are shown but never committed.
    bool IsStrokeLive = false;
    /// DraftRepair changes the landform guides instead of the water.
    bool IsLandformRepair = false;
    /// DraftRepair changes the foliage, or the cell shape it needs.
    bool IsFoliageRepair = false;
    /// The panel is the Paint Foliage dock: it shows only the plants and stays open after an edit.
    bool IsPaintingFoliage = false;
    /// StrokeRecipe holds a layer or plant change instead of a stroke.
    bool IsFoliageStep = false;
    /// The author asked for a network proposal that has not started yet.
    bool IsProposalQueued = false;
    /// The request in flight previews a live stroke.
    bool IsRequestLive = false;

private:
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the recipe key, then its visible label.
    void addField(const QString& key, const QString& label)
    {
        QLineEdit* field = new QLineEdit(this);
        field->setObjectName(QStringLiteral("worldTerrainField:") + key);
        mForm->addRow(label, field);
        Fields.insert(key, field);
    }

    [[nodiscard]] bool readField(const QString& key, const QJsonObject& definition, QJsonObject& inoutRecipe)
    {
        const QLineEdit* field = Fields.value(key);
        LUDUS_REQUIRE(field != nullptr);
        const float64 initial = key == QStringLiteral("relief")
                                    ? mInitialRecipe.value(QStringLiteral("maximumElevation")).toDouble() -
                                          mInitialRecipe.value(QStringLiteral("minimumElevation")).toDouble()
                                    : mInitialRecipe.value(key).toDouble();
        const QJsonValue minimum = definition.value(QStringLiteral("min"));
        const QJsonValue maximum = definition.value(QStringLiteral("max"));
        // World number entry parses float32. Untouched fields keep the stored JSON precision.
        if (field->text() == FormatTerrainNumber(key, initial) && initial >= minimum.toDouble() &&
            initial <= maximum.toDouble())
        {
            if (key == QStringLiteral("relief"))
            {
                inoutRecipe.insert(key, initial);
            }
            return true;
        }
        QJsonValue value;
        QString error;
        if (WorldDocument::ParseValue(definition, field->text(), value, error) == false)
        {
            if (field->isHidden() == true && Mode->currentIndex() == GENERATE_TAB)
            {
                Advanced->setChecked(true);
            }
            Status->setText(QStringLiteral("%1 Enter a value from %2 to %3.")
                                .arg(error, minimum.toVariant().toString(), maximum.toVariant().toString()));
            return false;
        }
        inoutRecipe.insert(key, value);
        return true;
    }

    QFormLayout* mForm;
    QWidget* mPresetRow;
    QJsonObject mDefinitions;
    QJsonObject mInitialRecipe;
    QJsonObject mHeightSource;
    bool mHasSampledSource = false;
};

void WorldWorkspace::initializeTerrainAuthoring()
{
    WorldTerrainPanel* panel = new WorldTerrainPanel(Split_);
    mTerrainPanelOrNull = panel;
    Split_->setCollapsible(Split_->indexOf(panel), false);
    connect(&panel->Timer, &QTimer::timeout, this, &WorldWorkspace::prepareTerrainPreview);
    connect(&panel->LiveTimer, &QTimer::timeout, this, &WorldWorkspace::prepareTerrainPreview);
    connect(panel->Cancel, &QPushButton::clicked, this, [this]() { closeTerrainAuthoring(true); });
    connect(panel->Commit, &QPushButton::clicked, this, &WorldWorkspace::commitTerrainDraft);
    connect(panel->Frame, &QPushButton::clicked, this, &WorldWorkspace::frameTerrainDraft);
    connect(panel->Refresh, &QPushButton::clicked, this, &WorldWorkspace::refreshTerrainBase);
    const auto changeSource = [this, panel]() {
        const QSignalBlocker compareBlock(panel->Compare);
        panel->Compare->setChecked(false);
        panel->IsComparing = false;
        queueTerrainPreview();
    };
    connect(panel->Mode, &QTabBar::currentChanged, this, [panel, changeSource]() {
        panel->UpdateFields();
        changeSource();
    });
    connect(panel->Advanced, &QCheckBox::toggled, panel, &WorldTerrainPanel::UpdateFields);
    connect(panel->FlipX, &QCheckBox::toggled, this, changeSource);
    const auto changePresentation = [panel, changeSource]() {
        panel->UpdateFields();
        changeSource();
    };
    connect(panel->PaintSurface, &QCheckBox::toggled, this, changePresentation);
    connect(panel->Rules, &QPlainTextEdit::textChanged, this, changePresentation);
    connect(panel->Example, &QPushButton::clicked, this, [panel]() {
        panel->StartRules();
        panel->Rules->setFocus();
    });
    connect(panel->LayeredMaterials, &QCheckBox::toggled, this, [panel, changePresentation](bool isChecked) {
        if (isChecked == true)
        {
            panel->StartLayers();
        }
        changePresentation();
    });
    connect(panel->LayerBindings, &QPlainTextEdit::textChanged, this, changePresentation);
    connect(panel->Rivers, &QCheckBox::toggled, this, [panel, changePresentation]() {
        panel->StopPlacing();
        changePresentation();
    });
    connect(panel->Landforms, &WorldTerrainLandformEditor::Edited, this, changeSource);
    connect(panel->Landforms, &WorldTerrainLandformEditor::OutlinesChanged, this, [this, panel]() {
        if (panel->Landforms->IsDrawing() == true)
        {
            panel->Status->setText(panel->Landforms->DescribeTool());
        }
        showTerrainLandforms();
    });
    connect(panel->Landforms, &WorldTerrainLandformEditor::ToolChanged, this, [this, panel]() {
        if (panel->Landforms->GetTool() != TerrainLandformTool::Off)
        {
            // One tool owns the click.
            panel->Water->StopPlacing();
            panel->Routes->StopPlacing();
            const QSignalBlocker blockPick(panel->PickHeight);
            const QSignalBlocker blockSculpt(panel->Sculpt);
            panel->PickHeight->setChecked(false);
            panel->Sculpt->setCurrentIndex(0);
            panel->UpdateFields();
            panel->Status->setText(panel->Landforms->DescribeTool());
        }
        applyTerrainInteraction();
    });
    connect(panel->Water, &WorldTerrainWaterEditor::Edited, this, changeSource);
    connect(panel->Water, &WorldTerrainWaterEditor::PlacementChanged, this, [this, panel]() {
        if (panel->Water->IsPlacing() == true)
        {
            // One tool owns the click.
            const QSignalBlocker blocker(panel->PickHeight);
            panel->PickHeight->setChecked(false);
            panel->Landforms->StopTool();
            panel->Routes->StopPlacing();
            panel->Status->setText(panel->Water->DescribePlacement());
        }
        applyTerrainInteraction();
    });
    connect(panel->Foliage, &WorldTerrainFoliageEditor::Edited, this, changeSource);
    connect(panel->Foliage, &WorldTerrainFoliageEditor::StepRequested, this, &WorldWorkspace::queueTerrainFoliageStep);
    connect(panel->Foliage, &WorldTerrainFoliageEditor::LinesChanged, this, [this]() { applyTerrainInteraction(); });
    connect(panel->Foliage, &WorldTerrainFoliageEditor::ToolChanged, this, [this, panel]() {
        // The gesture belongs to the brush and layer it started with.
        cancelTerrainBrushGesture();
        panel->UpdateFields();
        applyTerrainInteraction();
        if (panel->ReadySequence == panel->Sequence)
        {
            panel->Status->setText(panel->Foliage->DescribeTool());
        }
    });
    connect(panel->Routes, &WorldTerrainRouteEditor::Edited, this, changeSource);
    connect(panel->Routes, &WorldTerrainRouteEditor::LinesChanged, this, [this]() { applyTerrainInteraction(); });
    connect(panel->Routes, &WorldTerrainRouteEditor::ProposalRequested, this, &WorldWorkspace::proposeTerrainRoutes);
    connect(panel->Routes, &WorldTerrainRouteEditor::PlacementChanged, this, [this, panel]() {
        if (panel->Routes->IsPlacing() == true)
        {
            const QSignalBlocker blocker(panel->PickHeight);
            panel->PickHeight->setChecked(false);
            panel->Water->StopPlacing();
            panel->Landforms->StopTool();
            panel->Status->setText(panel->Routes->DescribePlacement());
        }
        applyTerrainInteraction();
    });
#if !defined(Q_OS_WASM)
    connect(&panel->RouteWatcher, &QFutureWatcher<TerrainRouteJob>::finished, this, [this, panel]() {
        finishTerrainRoutes(panel->RouteWatcher.result());
    });
#endif
    connect(panel->Repair, &QPushButton::clicked, this, &WorldWorkspace::repairTerrainDraft);
    connect(panel->FlipZ, &QCheckBox::toggled, this, changeSource);
#if !defined(Q_OS_WASM)
    connect(panel->Geography, &QPushButton::clicked, this, [this, panel, changeSource]() {
        const uint64 sequence = panel->Sequence;
        QJsonObject map;
        if (ChooseGeographicTerrain(*this, mTerrainPython, GetWorldEarthObserver(panel->Base), map) == false ||
            panel->IsOpen == false || panel->Sequence != sequence || panel->HasConflict == true)
        {
            return;
        }
        const QSignalBlocker blockRivers(panel->Rivers);
        panel->Rivers->setChecked(false);
        panel->SetHeightSource(map, true);
        panel->UpdateFields();
        changeSource();
    });
    connect(panel->Import, &QPushButton::clicked, this, [this, panel, changeSource]() {
        const uint64 sequence = panel->Sequence;
        const QString path = QFileDialog::getOpenFileName(this,
                                                          QStringLiteral("Import Terrain Height Source"),
                                                          {},
                                                          QStringLiteral("Terrain height sources (*.png *.json)"));
        if (path.isEmpty() == true || panel->IsOpen == false || panel->Sequence != sequence)
        {
            return;
        }
        QJsonObject map;
        QString error;
        const bool hasSampledSource =
            QFileInfo(path).suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0;
        const bool isImported = hasSampledSource == true ? ImportSampledTerrainHeights(path, map, error)
                                                         : ImportTerrainHeightmap(path, map, error);
        if (isImported == false)
        {
            panel->Status->setText(error);
            return;
        }
        panel->SetHeightSource(map, hasSampledSource);
        panel->UpdateFields();
        changeSource();
    });
#endif
    const auto cancelBrushGesture = [this]() { cancelTerrainBrushGesture(); };
    connect(panel->Sculpt, &QComboBox::currentIndexChanged, this, [this, panel, cancelBrushGesture]() {
        cancelBrushGesture();
        panel->StopPlacing();
        const QSignalBlocker blocker(panel->PickHeight);
        panel->PickHeight->setChecked(false);
        panel->UpdateFields();
        applyTerrainInteraction();
        switch (panel->GetBrush())
        {
            case TerrainBrush::Off:
                panel->Status->setText(QStringLiteral("Choose a brush to sculpt, or change the terrain source."));
                break;
            case TerrainBrush::Flatten:
                panel->Status->setText(
                    QStringLiteral("Drag to flatten to the target height. Release keeps the stroke."));
                break;
            case TerrainBrush::RaiseLower:
                panel->Status->setText(QStringLiteral("Enter a positive amount to raise terrain or a negative amount "
                                                      "to lower it. Drag to sculpt, and release to keep the stroke."));
                break;
            case TerrainBrush::Paint:
                panel->Status->setText(QStringLiteral(
                    "Drag to paint the selected material. Release keeps the stroke without changing height."));
                break;
            case TerrainBrush::RelaxSlope:
                panel->Status->setText(QStringLiteral(
                    "Drag to redistribute excess rise between adjacent samples. "
                    "Use a radius that covers both samples. Release keeps one pass. Undo restores the heights."));
                break;
            case TerrainBrush::Smooth:
                panel->Status->setText(
                    QStringLiteral("Drag to blend the terrain toward nearby heights. Release keeps the stroke."));
                break;
        }
    });
    connect(panel->PickHeight, &QPushButton::toggled, this, [this, panel](bool isPicking) {
        if (isPicking == true)
        {
            panel->StopPlacing();
        }
        applyTerrainInteraction();
        if (isPicking == true)
        {
            panel->Status->setText(
                QStringLiteral("Click the terrain to inspect the nearest sample. Apply source edits before picking."));
        }
    });
    connect(panel->BrushRadius, &QDoubleSpinBox::valueChanged, this, [this]() { applyTerrainInteraction(); });
    connect(panel->ShowSlope, &QCheckBox::toggled, this, [this]() { applyTerrainInteraction(); });
    connect(panel->PaintMaterial, &QComboBox::currentIndexChanged, this, cancelBrushGesture);
    connect(panel->BrushHeight, &QDoubleSpinBox::valueChanged, this, cancelBrushGesture);
    connect(panel->BrushDelta, &QDoubleSpinBox::valueChanged, this, cancelBrushGesture);
    connect(panel->Rise, &QDoubleSpinBox::valueChanged, this, cancelBrushGesture);
    connect(panel->BrushStrength, &QDoubleSpinBox::valueChanged, this, cancelBrushGesture);
    connect(panel->Preset, &QComboBox::currentIndexChanged, this, changeSource);
    connect(panel->Randomize, &QPushButton::clicked, this, [panel, changeSource]() {
        panel->RandomizeSeed();
        changeSource();
    });
    for (QLineEdit* field : panel->Fields)
    {
        connect(field, &QLineEdit::textChanged, this, changeSource);
    }
    connect(panel->Probe->Show, &QCheckBox::toggled, this, [this]() { updateTerrainCookedPages(); });
    connect(panel->Probe->Endpoint, &QDoubleSpinBox::valueChanged, this, [this]() { updateTerrainCookedPages(); });
    connect(panel->CookedPages, &QCheckBox::toggled, this, [this]() { updateTerrainCookedPages(); });
    connect(panel->Compare, &QCheckBox::toggled, this, [this, panel](bool isChecked) {
        panel->IsComparing = isChecked;
        queueTerrainPreview();
    });

    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->SetTerrainActions();
        connect(&viewport->GetAddTerrainAction(), &QAction::triggered, this, [this]() { showTerrainAuthoring(); });
        connect(&viewport->GetEditTerrainAction(), &QAction::triggered, this, [this]() {
            showTerrainAuthoring(Selected_);
        });
        connect(&viewport->GetPaintFoliageAction(), &QAction::triggered, this, [this]() {
            showTerrainAuthoring(Selected_, true);
        });
        ViewportObjectInteraction& interaction = viewport->GetObjectInteraction();
        connect(&interaction,
                &ViewportObjectInteraction::TerrainStrokeChanged,
                this,
                &WorldWorkspace::previewTerrainStroke);
        connect(&interaction,
                &ViewportObjectInteraction::TerrainStrokeFinished,
                this,
                &WorldWorkspace::queueTerrainStroke);
        connect(&interaction,
                &ViewportObjectInteraction::TerrainStrokeRejected,
                this,
                [this, panel](const QString& message) {
                    if (panel->IsStrokeLive == true)
                    {
                        abandonTerrainStroke();
                    }
                    panel->Status->setText(message);
                });
        connect(&interaction, &ViewportObjectInteraction::TerrainStrokeCancelled, this, [this, panel]() {
            panel->Landforms->CancelDrag();
            if (panel->IsStrokeLive == true)
            {
                abandonTerrainStroke();
                panel->Status->setText(QStringLiteral("Stroke cancelled. The surface is unchanged."));
            }
        });
        connect(&interaction, &ViewportObjectInteraction::TerrainSculptRefused, this, [this, panel]() {
            panel->Status->setText(
                panel->IsPlacing() == true
                    ? QStringLiteral("Wait for the terrain preview, then click again. Turn off Compare with committed "
                                     "or refresh the draft if it does not start.")
                : Pending_ == true           ? QStringLiteral("Apply or reset the Properties changes, then sculpt.")
                : panel->IsComparing == true ? QStringLiteral("Turn off Compare with committed to sculpt.")
                : panel->HasConflict == true ? QStringLiteral("The World changed. Refresh Draft, then sculpt.")
                : panel->StrokeRecipe.isEmpty() == false || panel->ReadySequence != panel->Sequence
                    ? QStringLiteral("Applying the previous stroke. Sculpt again when the preview is ready.")
                    : QStringLiteral("Apply or cancel the source changes before sculpting."));
        });
        connect(&interaction,
                &ViewportObjectInteraction::TerrainPointPicked,
                this,
                [this, panel](math::Vector3 positionMesh) {
                    if (panel->Water->IsPlacing() == true)
                    {
                        panel->Water->PlaceAt(positionMesh);
                        return;
                    }
                    if (panel->Routes->IsPlacing() == true)
                    {
                        panel->Routes->PlaceAt(positionMesh);
                        return;
                    }
                    if (panel->Foliage->GetTool() == WorldFoliageTool::Inspect)
                    {
                        panel->Foliage->InspectAt(positionMesh,
                                                  GetRenderPreview().Scene().Foliage.value(panel->ReadyKey));
                        return;
                    }
                    if (panel->Landforms->GetTool() == TerrainLandformTool::Inspect)
                    {
                        inspectTerrainLandforms(positionMesh);
                        return;
                    }
                    if (panel->Landforms->GetTool() != TerrainLandformTool::Off)
                    {
                        QString message;
                        panel->Landforms->PlaceAt({positionMesh.X, positionMesh.Z}, message);
                        if (message.isEmpty() == false)
                        {
                            panel->Status->setText(message);
                        }
                        return;
                    }
                    panel->PickHeight->setChecked(false);
                    if (panel->ReadyRecipe.contains(TERRAIN_RULES_FIELD) == true)
                    {
                        const TerrainMaterialLayers layers =
                            GetRenderPreview().Scene().TerrainMaterials.value(panel->ReadyKey);
                        panel->MaterialInfo->setText(
                            DescribeTerrainMaterialSample(layers, {positionMesh.X, positionMesh.Z}));
                    }
                    if (panel->GetBrush() == TerrainBrush::Flatten)
                    {
                        panel->BrushHeight->setValue(static_cast<float64>(positionMesh.Y));
                        panel->Status->setText(
                            QStringLiteral("Target height %1 m. Drag to flatten.").arg(panel->BrushHeight->text()));
                    }
                    else
                    {
                        panel->Status->setText(QStringLiteral("See Material rules for the picked sample."));
                    }
                });
        connect(&interaction,
                &ViewportObjectInteraction::TerrainExtentCommitted,
                this,
                [panel, changeSource](const QString& key, float64 extent) {
                    panel->SetNumber(key, panel->ClampExtent(key, extent));
                    changeSource();
                });
    }
    mEntityMenu->addSeparator();
    mEntityMenu->addAction(&Render_->GetViewport().GetAddTerrainAction());
    mEntityMenu->addAction(&Render_->GetViewport().GetEditTerrainAction());
    mEntityMenu->addAction(&Render_->GetViewport().GetPaintFoliageAction());
    QAction* analysis = mEntityMenu->addAction(QStringLiteral("Analyze terrain mesh…"));
    analysis->setObjectName(QStringLiteral("worldAnalyzeTerrain"));
    connect(analysis, &QAction::triggered, this, [this]() {
        ShowTerrainAnalysis(this, Scene_->PreviewScene(), Selected_);
    });
    connect(Render_, &RenderPanel::Loaded, this, &WorldWorkspace::terrainBoundLoaded);
    connect(&Render_->Preview(), &RenderPreview::FrameReady, this, [this, panel]() {
        if (panel->Stage == WorldTerrainPanel::Request::DrawingWorld &&
            panel->DrawingIdentity == Render_->Preview().Scene().Identity &&
            Render_->Preview().HasCurrentSceneFrame() == true)
        {
            finishTerrainPreview(true);
        }
    });
    connect(&Render_->Preview(), &RenderPreview::Stopped, this, [this, panel]() {
        QTimer::singleShot(0, this, [this, panel]() {
            if (panel->Stage == WorldTerrainPanel::Request::DrawingWorld && Render_->Preview().Running() == false)
            {
                finishTerrainPreview(false, QStringLiteral("The viewport stopped. Resume it and refresh the draft."));
            }
        });
    });
    const auto failedFrame = [this, panel](const QString& error) {
        if (panel->Stage == WorldTerrainPanel::Request::DrawingWorld)
        {
            finishTerrainPreview(false, error);
        }
    };
    connect(&Render_->Preview(), &RenderPreview::Failed, this, failedFrame);
    connect(&Render_->Preview(), &RenderPreview::BuiltInViewFailed, this, failedFrame);
    connect(Scene_, &LevelWorkspace::OperationFinished, this, [this, panel](bool isAccepted) {
        if (panel->Stage == WorldTerrainPanel::Request::AssemblingScene)
        {
            finishTerrainPreview(isAccepted, Scene_->StatusText());
        }
    });
}

bool WorldWorkspace::isTerrainAuthoringOpen() const
{
    return mTerrainPanelOrNull != nullptr && mTerrainPanelOrNull->IsOpen == true;
}

const TerrainCookedInspection* WorldWorkspace::GetTerrainCookedInspectionOrNull() const noexcept
{
    if (isTerrainAuthoringOpen() == false)
    {
        return nullptr;
    }
    const WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.CookedPages->isChecked() == false || panel.CookedRecipe.isEmpty() == true ||
        panel.CookedRecipe != panel.ReadyRecipe)
    {
        return nullptr;
    }
    return &panel.Cooked;
}

bool WorldWorkspace::isTerrainStrokeLive() const
{
    return isTerrainAuthoringOpen() == true && mTerrainPanelOrNull->IsStrokeLive == true;
}

void WorldWorkspace::cancelTerrainBrushGesture()
{
    Render_->GetViewport().GetObjectInteraction().Cancel();
    Scene_->GetViewport().GetObjectInteraction().Cancel();
}

bool WorldWorkspace::canEditTerrain(const QString& key) const
{
    return key.isEmpty() == false && Document_.HasBuiltInTerrain() == true &&
           Document_.Entity(key).value(QStringLiteral("components")).toObject().contains(GetTerrainComponentId());
}

void WorldWorkspace::updateTerrainActions()
{
    if (mTerrainPanelOrNull == nullptr)
    {
        return;
    }
    const bool canOpen = Document_.Loaded() == true && Document_.HasBuiltInTerrain() == true && Pending_ == false &&
                         isSceneWorkerActive() == false && IsPlayingInViewport() == false;
    const bool isTerrainSelected = mSelectedEntities.size() == 1 && canEditTerrain(Selected_) == true;
    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->GetAddTerrainAction().setEnabled(canOpen == true && mAddEntity->isEnabled() == true);
        viewport->GetEditTerrainAction().setVisible(isTerrainSelected);
        viewport->GetEditTerrainAction().setEnabled(canOpen == true && isTerrainSelected == true);
        viewport->GetPaintFoliageAction().setVisible(isTerrainSelected);
        viewport->GetPaintFoliageAction().setEnabled(canOpen == true && isTerrainSelected == true);
    }
}

void WorldWorkspace::showTerrainAuthoring(const QString& key, bool isPaintingFoliage)
{
    if (Document_.Loaded() == false || Document_.HasBuiltInTerrain() == false || Pending_ == true ||
        IsPlayingInViewport() == true || isSceneWorkerActive() == true ||
        (key.isEmpty() == true ? mAddEntity->isEnabled() == false : canEditTerrain(key) == false))
    {
        Changed(QStringLiteral("Open an editable default World and finish pending edits before opening Terrain."));
        return;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == true)
    {
        panel.Status->setText(QStringLiteral("Apply or cancel this terrain draft before starting another."));
        panel.Mode->setFocus();
        return;
    }
    DraftTimer_.stop();
    const QJsonObject entity = Document_.Entity(key);
    panel.Target = key;
    panel.Base = Document_.Draft();
    panel.WorldGeneration = DocumentGeneration_;
    panel.Transform = {};
    panel.IsOpen = true;
    panel.IsPaintingFoliage = isPaintingFoliage;
    panel.IsComparing = false;
    panel.HasConflict = false;
    panel.ClearStroke();
    panel.ShouldFrame = key.isEmpty() == true && panel.Base.value(QStringLiteral("entities")).toArray().isEmpty();
    panel.Begin(Document_.Component(GetTerrainComponentId()),
                entity.value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject(),
                entity.value(QStringLiteral("name")).toString());
    queueTerrainPreview();
}

void WorldWorkspace::queueTerrainPreview()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false)
    {
        return;
    }
    if (panel.IsStrokeLive == true)
    {
        // A source or comparison change replaces the drag's base surface.
        panel.ClearStroke();
        cancelTerrainBrushGesture();
    }
    ++panel.Sequence;
    panel.PreviewClock.start();
    panel.ClearRepair();
    panel.Routes->SetPending(QStringLiteral("Routes update when the terrain preview is ready."));
    panel.Commit->setEnabled(false);
    panel.Compare->setEnabled(false);
    panel.Sculpt->setEnabled(false);
    panel.MaterialInfo->clear();
    if (panel.PickHeight->isChecked() == true)
    {
        panel.PickHeight->setChecked(false);
    }
    if (panel.HasStrokeTool() == true)
    {
        applyTerrainInteraction();
    }
    checkTerrainBase();
    if (panel.HasConflict == true)
    {
        return;
    }
    cancelTerrainRequest();
    panel.Status->setText(QStringLiteral("Updating preview…"));
    panel.Timer.start();
    if (panel.Landforms->GetTool() != TerrainLandformTool::Off)
    {
        // The guide tool stays chosen between edits, so its clicks wait for the surface they land on.
        applyTerrainInteraction();
    }
    else
    {
        showTerrainLandforms();
    }
}

void WorldWorkspace::prepareTerrainPreview()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false || panel.HasConflict == true)
    {
        return;
    }
    checkTerrainBase();
    if (panel.HasConflict == true)
    {
        return;
    }
    if (Pending_ == true)
    {
        panel.Status->setText(QStringLiteral("Apply or reset the Properties changes, then refresh this draft."));
        panel.Refresh->show();
        return;
    }
    if (panel.IsStrokeLive == true && panel.RequestedLiveSequence == panel.LiveSequence)
    {
        // The newest dragged points are already shown or in flight.
        return;
    }
    if (panel.Stage != WorldTerrainPanel::Request::Idle || isSceneWorkerActive() == true)
    {
        panel.Timer.start();
        return;
    }

    QJsonObject recipe = panel.StrokeRecipe;
    if (recipe.isEmpty() == true && panel.ReadRecipe(recipe) == false)
    {
        applyTerrainInteraction();
        return;
    }
    panel.RemovedStrokes = RemoveClippedTerrainStrokes(panel.GetCommittedRecipe(), recipe);
    panel.RemovedWater = RemoveClippedTerrainWaterways(panel.GetCommittedRecipe(), recipe);
    panel.RemovedLandforms = RemoveClippedTerrainLandforms(panel.GetCommittedRecipe(), recipe);
    panel.RemovedRoutes = RemoveClippedTerrainRoutes(panel.GetCommittedRecipe(), recipe);
    panel.RemovedFoliage = RemoveClippedWorldFoliage(panel.GetCommittedRecipe(), recipe);
    panel.Candidate = Document_;
    panel.CandidateKey = panel.Target;
    QString error;
    if (panel.IsComparing == false &&
        EditWorldTerrain(panel.Candidate, mEntropy, panel.Target, recipe, panel.CandidateKey, error, panel.Transform) ==
            false)
    {
        if (panel.IsStrokeLive == true)
        {
            abandonTerrainStroke();
        }
        else
        {
            panel.ClearStroke();
        }
        panel.Status->setText(error);
        // A guide or lake the message names can still be moved on the surface that is on screen.
        applyTerrainInteraction();
        return;
    }
    panel.RequestedSequence = panel.Sequence;
    panel.IsRequestLive = panel.IsStrokeLive;
    panel.RequestedLiveSequence = panel.LiveSequence;
    if (panel.Candidate.SceneLevel().isEmpty() == true)
    {
        panel.Stage = WorldTerrainPanel::Request::LoadingWorld;
        panel.PriorIdentity = Render_->Preview().Scene().Identity;
        // Stroke previews fall back to the surface the stroke started from, not to an earlier partial stroke.
        panel.PreviousScene = panel.StrokeRecipe.isEmpty() == false && panel.StrokeBaseScene.Identity.isEmpty() == false
                                  ? panel.StrokeBaseScene
                                  : Render_->Preview().Scene();
        Render_->PreviewTerrainDraft(panel.Candidate);
        return;
    }

    panel.Stage = WorldTerrainPanel::Request::AssemblingScene;
    DraftPreview_ = true;
    SceneGeneration_ = DocumentGeneration_;
    Scene_->SetWorldSnapshot(panel.Candidate);
    if (Scene_->Assemble(panel.Candidate.SceneLevel()) == false)
    {
        DraftPreview_ = false;
        finishTerrainPreview(false, QStringLiteral("Could not prepare the scene. Wait for the World, then retry."));
    }
}

void WorldWorkspace::terrainBoundLoaded(bool isAccepted)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.Stage != WorldTerrainPanel::Request::LoadingWorld)
    {
        return;
    }
    if (isAccepted == false)
    {
        finishTerrainPreview(false, Render_->GetLoadError());
        return;
    }
    if (PreviewViewport::CanPresent() == false || (Render_->Preview().HasCurrentSceneFrame() == true &&
                                                   Render_->Preview().Scene().Identity == panel.PriorIdentity))
    {
        finishTerrainPreview(true);
        return;
    }
    if (Render_->Preview().Running() == false)
    {
        finishTerrainPreview(false, Render_->Preview().Status());
        return;
    }
    panel.Stage = WorldTerrainPanel::Request::DrawingWorld;
    panel.DrawingIdentity = Render_->Preview().Scene().Identity;
    Render_->Preview().SetNeedsValidationFrame(true);
}

void WorldWorkspace::finishTerrainPreview(bool isAccepted, const QString& error)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const WorldTerrainPanel::Request stage = panel.Stage;
    const bool isLiveRequest = panel.IsRequestLive;
    panel.Stage = WorldTerrainPanel::Request::Idle;
    panel.IsRequestLive = false;
    panel.IsCancellingScene = false;
    if (stage == WorldTerrainPanel::Request::DrawingWorld)
    {
        Render_->Preview().SetNeedsValidationFrame(false);
    }
    const bool isBaseCurrent = panel.IsOpen == true && panel.HasConflict == false &&
                               panel.WorldGeneration == DocumentGeneration_ && panel.Base == Document_.Draft();
    const bool isCurrent = isBaseCurrent == true && panel.RequestedSequence == panel.Sequence;
    if (isCurrent == false)
    {
        if (panel.ShouldRestore == true)
        {
            QTimer::singleShot(0, this, &WorldWorkspace::restoreTerrainWorld);
        }
        else if (isLiveRequest == true && isBaseCurrent == true && panel.StrokeRecipe.isEmpty() == false)
        {
            // Release superseded this partial stroke. Show it while the released stroke prepares.
            if (isAccepted == true && stage == WorldTerrainPanel::Request::DrawingWorld)
            {
                Render_->GetViewport().ShowFrame();
            }
            panel.LiveTimer.start();
        }
        return;
    }
    if (isAccepted == false)
    {
        const bool hasLiveStroke = panel.IsStrokeLive;
        const bool hasStroke = panel.StrokeRecipe.isEmpty() == false;
        panel.ClearStroke();
        panel.Foliage->DropStroke();
        if (hasLiveStroke == true)
        {
            cancelTerrainBrushGesture();
            updateViewportInteraction();
        }
        if (stage == WorldTerrainPanel::Request::DrawingWorld || stage == WorldTerrainPanel::Request::LoadingWorld)
        {
            Render_->CancelTerrainDraft();
            if (panel.PreviousScene.Identity != Render_->Preview().Scene().Identity)
            {
                static_cast<void>(Render_->Preview().SetScene(panel.PreviousScene));
            }
            Render_->GetViewport().ShowFrame();
        }
        panel.Status->setText(error.isEmpty() == true
                                  ? QStringLiteral("Preview failed. Resume the viewport and refresh the draft.")
                                  : error);
        panel.Refresh->show();
        // A refused stroke is dropped, so only the source draft has something left to repair.
        if (hasStroke == false && panel.IsComparing == false)
        {
            panel.OfferRepair(GetTerrainRecipe(panel.Candidate, panel.CandidateKey),
                              GetTerrainFoliageScale(GetRenderPreview().Scene(), panel.CandidateKey));
        }
        applyTerrainInteraction();
        return;
    }
    if (stage == WorldTerrainPanel::Request::DrawingWorld)
    {
        Render_->GetViewport().ShowFrame();
    }
    if (isLiveRequest == true)
    {
        // A dragged stroke's preview is never ready to commit; the committed view stays the ready one.
        if (panel.IsStrokeLive == true && panel.RequestedLiveSequence != panel.LiveSequence)
        {
            panel.LiveTimer.start();
        }
        return;
    }
    panel.ReadySequence = panel.RequestedSequence;
    panel.ReadyKey = panel.CandidateKey;
    panel.HasDraftView = panel.IsComparing == false;
    panel.ReadyWorld = foundation::Move(panel.Candidate);
    panel.ReadyRecipe = panel.ReadyWorld.Entity(panel.ReadyKey)
                            .value(QStringLiteral("components"))
                            .toObject()
                            .value(GetTerrainComponentId())
                            .toObject();
    panel.PreviousScene = {};
    if (panel.IsStrokeLive == true)
    {
        // A drag began while this view prepared; preview its points next.
        panel.LiveTimer.start();
        return;
    }
    if (panel.StrokeRecipe.isEmpty() == false)
    {
        const uint64 sequence = panel.Sequence;
        QTimer::singleShot(0, this, [this, sequence]() {
            const WorldTerrainPanel& current = *mTerrainPanelOrNull;
            if (current.Sequence == sequence && current.StrokeRecipe.isEmpty() == false)
            {
                commitTerrainDraft();
            }
        });
        return;
    }
    panel.Sculpt->setEnabled(panel.Target.isEmpty() == false && panel.HasDraftView == true &&
                             panel.ReadyRecipe == panel.GetCommittedRecipe());
    panel.Compare->setEnabled(panel.Target.isEmpty() == false);
    panel.Frame->setEnabled(true);
    panel.Commit->setEnabled(panel.HasDraftView);
    panel.Refresh->hide();
    panel.Status->setText(PreviewViewport::CanPresent() == false
                              ? QStringLiteral("Recipe validated. This session cannot display the GPU viewport.")
                          : panel.IsComparing == true ? QStringLiteral("Showing committed terrain.")
                                                      : QStringLiteral("Terrain preview ready."));
    if (panel.IsComparing == false)
    {
        updateTerrainLandforms();
    }
    updateTerrainCookedPages();
    updateTerrainFoliage();
    updateTerrainRoutes();
    updateViewportInteraction();
    if (panel.ShouldFrame == true)
    {
        panel.ShouldFrame = false;
        frameTerrainDraft();
    }
}

void WorldWorkspace::cancelTerrainRequest()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.Stage == WorldTerrainPanel::Request::AssemblingScene)
    {
        if (panel.IsCancellingScene == false)
        {
            panel.IsCancellingScene = true;
            Scene_->CancelOperation();
        }
        return;
    }
    if (panel.Stage != WorldTerrainPanel::Request::Idle)
    {
        Render_->CancelTerrainDraft();
        if (panel.Stage == WorldTerrainPanel::Request::DrawingWorld)
        {
            Render_->Preview().SetNeedsValidationFrame(false);
            static_cast<void>(Render_->Preview().SetScene(panel.PreviousScene));
        }
        panel.Stage = WorldTerrainPanel::Request::Idle;
        panel.IsRequestLive = false;
        Render_->GetViewport().ShowFrame();
    }
}

void WorldWorkspace::closeTerrainAuthoring(bool shouldRestoreWorld)
{
    if (isTerrainAuthoringOpen() == false)
    {
        return;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    panel.IsOpen = false;
    panel.StopPlacing();
    panel.ClearRepair();
    panel.ReadyKey.clear();
    panel.hide();
    panel.Timer.stop();
    ++panel.Sequence;
    panel.ShouldRestore = shouldRestoreWorld;
    cancelTerrainRequest();
    Render_->CancelTerrainDraft();
    panel.HasDraftView = false;
    panel.ClearStroke();
    panel.ReadyWorld = {};
    panel.ReadyRecipe = {};
    panel.ReadyPositionsMesh.clear();
    panel.Probe->Clear();
    panel.CookedRecipe = {};
    panel.Cooked = {};
    panel.Candidate = {};
    panel.PreviousScene = {};
    if (panel.Stage == WorldTerrainPanel::Request::Idle)
    {
        restoreTerrainWorld();
    }
    updateViewportInteraction();
}

void WorldWorkspace::restoreTerrainWorld()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.ShouldRestore == false)
    {
        return;
    }
    panel.ShouldRestore = false;
    if (panel.WorldGeneration != DocumentGeneration_)
    {
        return;
    }
    if (Document_.SceneLevel().isEmpty() == true)
    {
        Render_->WorldChanged();
    }
    else
    {
        ValidatedWorld_.clear();
        RefreshScene();
    }
    if (Pending_ == true)
    {
        DraftTimer_.start();
    }
}

void WorldWorkspace::checkTerrainBase()
{
    if (isTerrainAuthoringOpen() == false)
    {
        return;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.HasConflict == true || (panel.WorldGeneration == DocumentGeneration_ && panel.Base == Document_.Draft()))
    {
        return;
    }
    panel.HasConflict = true;
    const bool hasLiveStroke = panel.IsStrokeLive;
    panel.ClearStroke();
    if (hasLiveStroke == true)
    {
        cancelTerrainBrushGesture();
    }
    panel.Sculpt->setEnabled(false);
    ++panel.Sequence;
    panel.Timer.stop();
    panel.HasDraftView = false;
    panel.Frame->setEnabled(false);
    panel.Compare->setEnabled(false);
    panel.Commit->setEnabled(false);
    panel.Refresh->setVisible(panel.Target.isEmpty() == true || canEditTerrain(panel.Target) == true);
    panel.Status->setText(
        panel.Refresh->isHidden() == true
            ? QStringLiteral("This terrain no longer exists. Cancel to close the draft.")
            : QStringLiteral("The World changed. Refresh Draft to keep your settings on the current World."));
    panel.ShouldRestore = panel.Stage == WorldTerrainPanel::Request::AssemblingScene;
    cancelTerrainRequest();
}

void WorldWorkspace::refreshTerrainBase()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (Pending_ == true || isSceneWorkerActive() == true)
    {
        panel.Status->setText(QStringLiteral("Finish pending World operations or reset Properties, then refresh."));
        return;
    }
    if (panel.Target.isEmpty() == false && canEditTerrain(panel.Target) == false)
    {
        checkTerrainBase();
        return;
    }
    panel.Base = Document_.Draft();
    panel.WorldGeneration = DocumentGeneration_;
    panel.RebaseRecipe(GetTerrainRecipe(Document_, panel.Target));
    panel.HasConflict = false;
    panel.Refresh->hide();
    queueTerrainPreview();
}

void WorldWorkspace::previewTerrainStroke(const QJsonArray& points)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.Landforms->GetTool() == TerrainLandformTool::MoveControl)
    {
        const QJsonArray last = points.last().toArray();
        const math::Vector2 positionMesh{static_cast<float32>(last[0].toDouble()),
                                         static_cast<float32>(last[1].toDouble())};
        if (points.size() != 1)
        {
            panel.Landforms->DragTo(positionMesh);
        }
        else if (panel.Landforms->BeginDrag(positionMesh) == false)
        {
            panel.Status->setText(QStringLiteral("No control is there. Press the diamond of a control and drag it."));
        }
        return;
    }
    // Only a press on the ready committed view starts a live stroke; later points extend it.
    if (panel.IsStrokeLive == false &&
        (points.size() != 1 || panel.IsOpen == false || panel.Sculpt->isEnabled() == false ||
         panel.HasStrokeTool() == false || panel.ReadySequence != panel.Sequence ||
         panel.ReadyRecipe != panel.GetCommittedRecipe() || panel.Target != Selected_))
    {
        return;
    }
    QJsonObject recipe = panel.ReadyRecipe;
    QString error;
    if (panel.AppendStroke(recipe, points, error) == false)
    {
        // Release reports the same problem; the surface keeps the last previewed points until then.
        panel.Status->setText(error);
        return;
    }
    if (panel.IsStrokeLive == false)
    {
        panel.IsStrokeLive = true;
        if (Document_.SceneLevel().isEmpty() == true)
        {
            panel.StrokeBaseScene = Render_->Preview().Scene();
        }
        panel.SetStrokePending(true);
        panel.Status->setText(panel.Foliage->IsBrushing() == true ? panel.Foliage->DescribeLiveStroke()
                              : panel.GetBrush() == TerrainBrush::Paint
                                  ? QStringLiteral("Painting… Release keeps the stroke.")
                                  : QStringLiteral("Sculpting… Release keeps the stroke."));
    }
    panel.StrokeRecipe = Move(recipe);
    ++panel.LiveSequence;
    if (panel.Stage == WorldTerrainPanel::Request::Idle)
    {
        panel.LiveTimer.start();
    }
}

void WorldWorkspace::abandonTerrainStroke()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const RenderScene base = panel.StrokeBaseScene;
    panel.ClearStroke();
    panel.Foliage->DropStroke();
    cancelTerrainBrushGesture();
    if (Document_.SceneLevel().isEmpty() == false || base.Identity.isEmpty() == true)
    {
        // An assembled scene has no retained base view; assemble the committed terrain again.
        queueTerrainPreview();
        return;
    }
    cancelTerrainRequest();
    // The viewport's World draft is the committed document again, matching the ready view.
    Render_->CancelTerrainDraft();
    if (Render_->Preview().Scene().Identity != base.Identity)
    {
        static_cast<void>(Render_->Preview().SetScene(base));
    }
    Render_->GetViewport().ShowFrame();
    updateViewportInteraction();
}

void WorldWorkspace::queueTerrainStroke(const QJsonArray& points)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.Landforms->GetTool() == TerrainLandformTool::MoveControl)
    {
        panel.Landforms->FinishDrag();
        return;
    }
    if (panel.IsStrokeLive == true)
    {
        // The surface already shows the stroke. Prepare it once more as the edit to commit.
        QJsonObject recipe = panel.ReadyRecipe;
        QString error;
        if (panel.AppendStroke(recipe, points, error) == false)
        {
            abandonTerrainStroke();
            panel.Status->setText(error);
            return;
        }
        panel.IsStrokeLive = false;
        panel.StrokeRecipe = Move(recipe);
        ++panel.Sequence;
        panel.Commit->setEnabled(false);
        panel.Compare->setEnabled(false);
        panel.Sculpt->setEnabled(false);
        applyTerrainInteraction();
        panel.Status->setText(QStringLiteral("Applying stroke…"));
        // A partial stroke still in flight starts this request when it finishes.
        if (panel.Stage == WorldTerrainPanel::Request::Idle)
        {
            panel.LiveTimer.start();
        }
        return;
    }
    if (panel.IsOpen == false || panel.Sculpt->isEnabled() == false || panel.HasStrokeTool() == false ||
        panel.ReadySequence != panel.Sequence || panel.ReadyRecipe != panel.GetCommittedRecipe() ||
        panel.Target != Selected_)
    {
        return;
    }
    QJsonObject recipe = panel.ReadyRecipe;
    QString error;
    if (panel.AppendStroke(recipe, points, error) == false)
    {
        panel.Status->setText(error);
        return;
    }
    panel.StrokeRecipe = Move(recipe);
    panel.SetStrokePending(true);
    queueTerrainPreview();
}

void WorldWorkspace::queueTerrainFoliageStep()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    checkTerrainBase();
    if (panel.IsOpen == false || panel.HasConflict == true)
    {
        return;
    }
    if (panel.StrokeRecipe.isEmpty() == false || panel.ReadySequence != panel.Sequence)
    {
        panel.Status->setText(QStringLiteral("Wait for the preview, then try again."));
        return;
    }
    if (panel.IsComparing == true || panel.ReadyRecipe != panel.GetCommittedRecipe())
    {
        panel.Status->setText(QStringLiteral("Apply or cancel the drafted layer settings and turn off Compare with "
                                             "committed before changing layers or plants."));
        return;
    }
    QJsonObject recipe = panel.ReadyRecipe;
    QString error;
    if (panel.Foliage->ApplyStep(recipe, error) == false)
    {
        panel.Status->setText(error);
        return;
    }
    SetTerrainRecipeVersion(recipe);
    panel.StrokeRecipe = Move(recipe);
    panel.IsFoliageStep = true;
    panel.SetStrokePending(true);
    queueTerrainPreview();
}

void WorldWorkspace::updateTerrainFoliage()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsPaintingFoliage == false || panel.IsComparing == true)
    {
        return;
    }
    const WorldFoliageBuild build = GetRenderPreview().Scene().Foliage.value(panel.ReadyKey);
    const QSignalBlocker blocker(panel.Foliage);
    panel.Foliage->SetBuild(build);
    TerrainBuild terrain;
    QString error;
    if (build.Pages.isEmpty() == false && BuildTerrainGround(panel.ReadyRecipe, terrain, error) == true)
    {
        panel.Foliage->ReportStroke(terrain, build, panel.ReadyRecipe);
    }
    applyTerrainInteraction();
}

void WorldWorkspace::commitTerrainDraft()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    checkTerrainBase();
    if (panel.IsOpen == false || panel.HasConflict == true || panel.IsComparing == true || panel.IsStrokeLive == true ||
        panel.ReadySequence != panel.Sequence)
    {
        return;
    }
    const bool isStroke = panel.StrokeRecipe.isEmpty() == false;
    if (panel.Landforms->IsDrawing() == true)
    {
        panel.Status->setText(QStringLiteral("Finish or discard the guide you are drawing, then apply. %1")
                                  .arg(panel.Landforms->DescribeTool()));
        return;
    }
    if (Pending_ == true || isSceneWorkerActive() == true || IsPlayingInViewport() == true)
    {
        panel.Status->setText(
            isStroke == true
                ? QStringLiteral("Finish pending World edits or stop Play, then refresh the draft to apply the stroke.")
                : QStringLiteral("Finish pending World edits or stop Play before applying this draft."));
        panel.Refresh->setVisible(isStroke);
        return;
    }
    const QLatin1StringView previousSourceField =
        panel.GetCommittedRecipe().contains(SAMPLED_TERRAIN_FIELD) == true ? SAMPLED_TERRAIN_FIELD : HEIGHTMAP_FIELD;
    const QJsonArray previousRows =
        panel.GetCommittedRecipe().value(previousSourceField).toObject().value(QStringLiteral("rows")).toArray();
    const QJsonArray nextRows =
        panel.ReadyRecipe.value(previousSourceField).toObject().value(QStringLiteral("rows")).toArray();
    const bool shouldReplaceHeightmap = previousRows.isEmpty() == false && previousRows != nextRows;
    const qsizetype discardedWater = isStroke == true ? 0 : panel.Water->CountDiscardedEntries();
    const qsizetype discardedRoutes = isStroke == true ? 0 : panel.Routes->CountDiscardedEntries();
    const QString removedSettlements = DescribeRemovedSettlements(panel.GetCommittedRecipe(), panel.ReadyRecipe);
    if (removedSettlements.isEmpty() == false || panel.RemovedStrokes != 0 || panel.RemovedWater != 0 ||
        panel.RemovedLandforms != 0 || panel.RemovedRoutes != 0 || panel.RemovedFoliage != 0 || discardedWater != 0 ||
        discardedRoutes != 0 || shouldReplaceHeightmap == true)
    {
        const uint64 sequence = panel.Sequence;
        QString message;
        if (panel.RemovedStrokes != 0)
        {
            message =
                QStringLiteral(
                    "The smaller footprint cuts %1 terrain strokes. Applying removes those sculpt or paint strokes.")
                    .arg(panel.RemovedStrokes);
        }
        if (panel.RemovedWater != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("The smaller footprint leaves %1 outlets, lakes or crossings outside the "
                                      "terrain. Applying removes them.")
                           .arg(panel.RemovedWater);
        }
        if (panel.RemovedLandforms != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("The smaller footprint leaves controls or locks of %1 landform guides outside "
                                      "the terrain. Applying removes those guides.")
                           .arg(panel.RemovedLandforms);
        }
        if (discardedWater != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("Editing of outlets, lakes and crossings is off. Applying removes the %1 placed "
                                      "on this terrain.")
                           .arg(discardedWater);
        }
        if (panel.RemovedRoutes != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("The smaller footprint cuts %1 planned places, routes or protected areas. "
                                      "Applying removes them.")
                           .arg(panel.RemovedRoutes);
        }
        if (panel.RemovedFoliage != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("The smaller footprint cuts %1 foliage strokes. Applying removes them.")
                           .arg(panel.RemovedFoliage);
        }
        if (discardedRoutes != 0)
        {
            message += (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                       QStringLiteral("Planning of roads and trails is off. Applying removes the %1 places, routes and "
                                      "protected areas planned on this terrain.")
                           .arg(discardedRoutes);
        }
        if (removedSettlements.isEmpty() == false)
        {
            message +=
                (message.isEmpty() == true ? QString{} : QStringLiteral(" ")) +
                QStringLiteral("Applying removes settlement plans and all parcel pins at %1.").arg(removedSettlements);
        }
        if (shouldReplaceHeightmap == true)
        {
            if (message.isEmpty() == false)
            {
                message += QLatin1Char(' ');
            }
            message += QStringLiteral("Applying replaces the embedded %1 × %2 height samples with the selected source.")
                           .arg(previousRows.first().toArray().size())
                           .arg(previousRows.size());
        }
        QMessageBox confirmation(QMessageBox::Question,
                                 QStringLiteral("Apply Terrain Source Changes"),
                                 message,
                                 QMessageBox::Cancel,
                                 this);
        confirmation.setTextFormat(Qt::PlainText);
        QPushButton* apply = confirmation.addButton(QStringLiteral("Remove and apply"), QMessageBox::AcceptRole);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        checkTerrainBase();
        if (confirmation.clickedButton() != apply || panel.IsOpen == false || panel.HasConflict == true ||
            panel.Sequence != sequence || Pending_ == true || isSceneWorkerActive() == true ||
            IsPlayingInViewport() == true)
        {
            return;
        }
    }
    QString error;
    if (Document_.Restore(panel.ReadyWorld.Draft(),
                          error,
                          panel.IsPaintingFoliage == true ? "Paint Foliage" : "Apply Terrain Changes") == false)
    {
        panel.ClearStroke();
        panel.Status->setText(error);
        return;
    }
    Selected_ = panel.ReadyKey;
    mSelectedEntities = {Selected_};
    if (Document_.SceneLevel().isEmpty() == false)
    {
        ValidatedScene_ = Scene_->Document();
        ValidatedWorld_ = Document_.Encode();
    }
    if (isStroke == true || panel.IsPaintingFoliage == true)
    {
        const bool isFoliageStep = isStroke == false || panel.IsFoliageStep == true;
        panel.Base = Document_.Draft();
        panel.AcceptStroke(panel.ReadyRecipe);
        panel.HasDraftView = false;
        panel.Sculpt->setEnabled(true);
        panel.Compare->setEnabled(true);
        panel.Commit->setEnabled(false);
        updateTerrainCookedPages();
        updateTerrainFoliage();
        updateTerrainRoutes();
        panel.Status->setText(
            panel.IsPaintingFoliage == false ? QStringLiteral("Stroke applied. Undo restores the previous surface.")
            : isFoliageStep == true
                ? QStringLiteral("Foliage changed. Undo restores the previous plants. ") + panel.Foliage->DescribeTool()
                : QStringLiteral("Stroke applied. Undo restores the previous plants."));
    }
    else
    {
        closeTerrainAuthoring(false);
    }
    Render();
    Snapshot();
    Changed(panel.IsPaintingFoliage == true
                ? QStringLiteral("Foliage applied. Save World to keep it. Undo is available.")
                : QStringLiteral("Terrain applied. Save World to keep it. Undo is available."));
}

void WorldWorkspace::repairTerrainDraft()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false || panel.DraftRepair.Recipe.isEmpty() == true)
    {
        return;
    }
    const uint64 sequence = panel.Sequence;
    const TerrainRepair repair = panel.DraftRepair;
    const bool isLandformRepair = panel.IsLandformRepair;
    const bool isFoliageRepair = panel.IsFoliageRepair;
    QMessageBox confirmation(QMessageBox::Question,
                             isLandformRepair == true  ? QStringLiteral("Repair Landform Guides")
                             : isFoliageRepair == true ? QStringLiteral("Repair Foliage")
                                                       : QStringLiteral("Repair Terrain Water"),
                             repair.Consequence + QStringLiteral(" The draft keeps every other setting, and undo "
                                                                 "restores the terrain as a whole after you apply it."),
                             QMessageBox::Cancel,
                             this);
    QPushButton* apply = confirmation.addButton(repair.Action, QMessageBox::AcceptRole);
    confirmation.setDefaultButton(QMessageBox::Cancel);
    confirmation.exec();
    if (confirmation.clickedButton() != apply || panel.IsOpen == false || panel.Sequence != sequence)
    {
        return;
    }
    if (isLandformRepair == true)
    {
        panel.Landforms->ApplyRecipe(repair.Recipe);
        return;
    }
    if (isFoliageRepair == true)
    {
        // Square cells come from the footprint, whose fields hold the draft.
        for (const QString& key : {QStringLiteral("width"), QStringLiteral("depth")})
        {
            panel.SetNumber(key, repair.Recipe.value(key).toDouble());
        }
        panel.Foliage->ApplyRecipe(repair.Recipe);
        return;
    }
    panel.Water->ApplyRecipe(repair.Recipe);
}

void WorldWorkspace::updateTerrainLandforms()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const PreviewMesh* meshOrNull = FindTerrainMeshOrNull(GetRenderPreview().Scene(), panel.ReadyKey);
    if (meshOrNull == nullptr)
    {
        return;
    }
    const QList<math::Vector3>& positionsMesh = meshOrNull->Positions;
    panel.ShowChange(positionsMesh);
    const math::Vector2 extentMetres{positionsMesh.last().X - positionsMesh.first().X,
                                     positionsMesh.last().Z - positionsMesh.first().Z};
    // Samples in a row share their Z, so the second position gives the column spacing.
    panel.Landforms->SetGround(extentMetres, positionsMesh[1].X - positionsMesh.first().X);
    if (panel.Landforms->HasInspection() == true)
    {
        const math::Vector2 pointMesh = panel.Landforms->GetInspectedPoint();
        inspectTerrainLandforms({pointMesh.X, 0, pointMesh.Y});
    }
}

void WorldWorkspace::inspectTerrainLandforms(math::Vector3 positionMesh)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    TerrainLandformSection section;
    QString error;
    if (InspectTerrainLandforms(panel.ReadyRecipe, positionMesh, section, error) == false)
    {
        panel.Landforms->ClearSection();
        panel.Status->setText(error);
        return;
    }
    const bool isNewPoint = panel.Landforms->GetTool() == TerrainLandformTool::Inspect;
    panel.Landforms->ShowSection({positionMesh.X, positionMesh.Z}, section);
    if (isNewPoint == true)
    {
        panel.Landforms->SelectGuide(section.ProducingGuide);
    }
    showTerrainLandforms();
}

void WorldWorkspace::showTerrainLandforms()
{
    if (mTerrainPanelOrNull == nullptr)
    {
        return;
    }
    const WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    ViewportObjectInteraction& interaction =
        (Document_.SceneLevel().isEmpty() == true ? Render_->GetViewport() : Scene_->GetViewport())
            .GetObjectInteraction();
    const bool shouldShow = panel.IsOpen == true && panel.HasConflict == false && panel.IsComparing == false &&
                            panel.ReadyKey.isEmpty() == false && IsPlayingInViewport() == false;
    // Guides drape over the surface on screen, so a rejected draft still shows its outline on the accepted ground.
    const PreviewMesh* meshOrNull =
        shouldShow == true ? FindTerrainMeshOrNull(GetRenderPreview().Scene(), panel.ReadyKey) : nullptr;
    if (meshOrNull == nullptr)
    {
        interaction.SetTerrainLandformLines({}, {});
        return;
    }
    QList<QList<math::Vector3>> linesMesh = BuildTerrainLandformLines(meshOrNull->Positions,
                                                                      panel.Landforms->GetShownGuides().Guides,
                                                                      panel.Landforms->GetControlRadius());
    if (panel.Landforms->HasInspection() == true)
    {
        const TerrainLandformSection& section = panel.Landforms->GetSection();
        QList<math::Vector3> sectionLineMesh;
        for (qsizetype sample = 0; sample < section.FinalMetres.size(); ++sample)
        {
            const float32 along = static_cast<float32>(sample) / static_cast<float32>(section.FinalMetres.size() - 1);
            const math::Vector2 pointMesh = math::Lerp(section.StartMesh, section.EndMesh, along);
            sectionLineMesh.append({pointMesh.X, section.FinalMetres[sample], pointMesh.Y});
        }
        linesMesh.append(sectionLineMesh);
    }
    interaction.SetTerrainLandformLines(panel.ReadyKey, linesMesh);
}

void WorldWorkspace::updateTerrainRoutes()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false || panel.IsComparing == true || panel.Routes->IsPlanning() == false ||
        panel.ReadySequence != panel.Sequence || panel.ReadyRecipe.contains(TERRAIN_ROUTES_FIELD) == false)
    {
        return;
    }
#if !defined(Q_OS_WASM)
    if (panel.RouteWatcher.isRunning() == true)
    {
        // finishTerrainRoutes comes back here for the newer draft or the queued proposal.
        return;
    }
#endif
    TerrainRouteJob job;
    job.Recipe = panel.ReadyRecipe;
    job.Class = panel.Routes->GetNewRouteClass();
    job.IsProposal = panel.IsProposalQueued;
    panel.IsProposalQueued = false;
    panel.Routes->SetPending(job.IsProposal == true ? QStringLiteral("Proposing a network…")
                                                    : QStringLiteral("Solving routes…"));
#if defined(Q_OS_WASM)
    finishTerrainRoutes(RunTerrainRouteJob(foundation::Move(job)));
#else
    panel.RouteWatcher.setFuture(QtConcurrent::run(RunTerrainRouteJob, foundation::Move(job)));
#endif
}

void WorldWorkspace::proposeTerrainRoutes()
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false)
    {
        return;
    }
    if (panel.HasConflict == true || panel.IsComparing == true)
    {
        panel.Status->setText(
            panel.HasConflict == true
                ? QStringLiteral("The World changed. Refresh Draft, then propose the network.")
                : QStringLiteral("Turn off Compare with committed, then propose the network for the draft."));
        return;
    }
    // Starts now, or as soon as the preview and the solve before it finish.
    panel.IsProposalQueued = true;
    updateTerrainRoutes();
}

void WorldWorkspace::finishTerrainRoutes(TerrainRouteJob&& job)
{
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    if (panel.IsOpen == false || panel.IsComparing == true || panel.ReadySequence != panel.Sequence ||
        panel.ReadyRecipe != job.Recipe)
    {
        // The draft moved on. Its own ready preview solves it, or did not start because this job was running.
        updateTerrainRoutes();
        return;
    }
    if (job.HasSucceeded == false)
    {
        if (job.IsProposal == true)
        {
            panel.Status->setText(job.Error);
            updateTerrainRoutes();
            return;
        }
        panel.Routes->SetPending(job.Error);
        return;
    }
    if (job.IsProposal == true)
    {
        QJsonObject proposed = job.Recipe;
        WriteTerrainRoutes(job.Proposal, proposed);
        if (proposed == job.Recipe)
        {
            panel.Status->setText(QStringLiteral("The proposal matches the planned network. Add or move a place, or "
                                                 "change the route rules, then propose again."));
            updateTerrainRoutes();
            return;
        }
        panel.Routes->ApplySettings(job.Proposal);
        panel.Status->setText(QStringLiteral("Network proposed. Keep, move or reroute parts of it, then propose again "
                                             "to fill in the rest."));
        return;
    }
    panel.Routes->SetBuild(foundation::Move(job.Build));
    if (panel.IsProposalQueued == true)
    {
        updateTerrainRoutes();
    }
}

void WorldWorkspace::frameTerrainDraft()
{
    const WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    RenderPreview& preview = GetRenderPreview();
    preview.SetSelection(panel.ReadyKey);
    if (preview.FrameSelection() == false)
    {
        panel.Status->setText(
            QStringLiteral("No drawable terrain to frame. Refresh the draft after the viewport starts."));
    }
}

void WorldWorkspace::applyTerrainInteraction()
{
    if (mTerrainPanelOrNull == nullptr)
    {
        return;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const bool hasDraft = panel.IsOpen == true && panel.HasDraftView == true && panel.HasConflict == false;
    PreviewViewport& viewport =
        Document_.SceneLevel().isEmpty() == true ? Render_->GetViewport() : Scene_->GetViewport();
    QStringList labels;
    if (hasDraft == true)
    {
        labels.append(QStringLiteral("Terrain preview"));
    }
    // The brush names its layer beside the ground it changes, not only in the dock.
    const QString foliageTarget =
        panel.IsOpen == true && panel.IsPaintingFoliage == true ? panel.Foliage->DescribeTarget() : QString{};
    if (foliageTarget.isEmpty() == false)
    {
        labels.append(foliageTarget);
    }
    if (panel.IsOpen == true && panel.IsComparing == false && panel.HasConflict == false)
    {
        const QString settlement = panel.Routes->DescribeSettlement();
        if (settlement.isEmpty() == false)
        {
            labels.append(settlement);
        }
    }
    viewport.SetTerrainLabel(labels.join(QStringLiteral(" · ")));
    ViewportObjectInteraction& interaction = viewport.GetObjectInteraction();
    PreviewViewport& otherViewport =
        &viewport == &Render_->GetViewport() ? Scene_->GetViewport() : Render_->GetViewport();
    otherViewport.GetObjectInteraction().SetTerrainBrush({}, 0, false, false, false);
    otherViewport.GetObjectInteraction().SetTerrainCookedPages({}, {});
    otherViewport.GetObjectInteraction().SetTerrainWaterLines({}, {});
    otherViewport.GetObjectInteraction().SetTerrainLandformLines({}, {});
    otherViewport.GetObjectInteraction().SetTerrainPointDragging(false);
    showTerrainLandforms();
    otherViewport.GetObjectInteraction().SetTerrainRouteLines({}, {});
    otherViewport.GetObjectInteraction().SetTerrainFoliageLines({}, {});
    // Page borders follow the ready view; a dragged stroke's partial preview has not been cooked.
    const bool shouldShowCookedPages = panel.IsOpen == true && panel.HasConflict == false &&
                                       panel.IsStrokeLive == false && panel.CookedPages->isChecked() == true &&
                                       panel.CookedRecipe.isEmpty() == false && panel.CookedRecipe == panel.ReadyRecipe;
    interaction.SetTerrainCookedPages(shouldShowCookedPages == true ? panel.ReadyKey : QString{},
                                      panel.Cooked.BorderLinesMesh,
                                      panel.Probe->GetOverlay());
    // The lines come from the scene on screen, so a failed solve keeps the accepted shores and their outline.
    const bool shouldShowWater =
        panel.IsOpen == true && panel.HasConflict == false && panel.ReadyKey.isEmpty() == false;
    interaction.SetTerrainWaterLines(shouldShowWater == true ? panel.ReadyKey : QString{},
                                     GetRenderPreview().Scene().TerrainWaterLines.value(panel.ReadyKey));
    // The committed terrain can have other routes than the draft whose solve the panel holds.
    interaction.SetTerrainRouteLines(shouldShowWater == true && panel.IsComparing == false ? panel.ReadyKey : QString{},
                                     panel.Routes->CollectLines());
    interaction.SetTerrainFoliageLines(
        shouldShowWater == true && panel.IsPaintingFoliage == true && panel.IsComparing == false ? panel.ReadyKey
                                                                                                 : QString{},
        panel.Foliage->GetOverlayLines());
    const TerrainLandformTool landformTool = panel.Landforms->GetTool();
    const bool isMovingControl = panel.IsOpen == true && landformTool == TerrainLandformTool::MoveControl;
    interaction.SetTerrainPointDragging(isMovingControl);
    // Placement works on any drawn draft, including a new terrain and one whose last solve failed: moving a
    // constraint is how the author resolves it.
    if (panel.IsOpen == true && panel.IsPlacing() == true && IsPlayingInViewport() == false)
    {
        const bool canPlace = panel.HasConflict == false && panel.IsComparing == false && Pending_ == false &&
                              panel.ReadyKey.isEmpty() == false && panel.Timer.isActive() == false &&
                              panel.Stage == WorldTerrainPanel::Request::Idle;
        interaction.SetTerrainBrush(panel.ReadyKey.isEmpty() == false ? panel.ReadyKey : panel.Target,
                                    landformTool != TerrainLandformTool::Off ? panel.Landforms->GetControlRadius()
                                                                             : panel.GetBrushRadius(),
                                    isMovingControl == false,
                                    false,
                                    canPlace);
        return;
    }
    // The chosen brush stays the viewport tool while a stroke's preview is pending, so clicks in that window
    // are refused instead of selecting the terrain and showing its transform handles.
    const bool hasBrush =
        panel.IsOpen == true && (panel.HasStrokeTool() == true || panel.PickHeight->isChecked() == true) &&
        IsPlayingInViewport() == false && panel.Target.isEmpty() == false && panel.Target == Selected_;
    const bool canSculpt =
        hasBrush == true && panel.Sculpt->isEnabled() == true && panel.IsComparing == false && Pending_ == false;
    interaction.SetTerrainBrush(hasBrush == true ? panel.Target : QString{},
                                hasBrush == true ? panel.GetBrushRadius() : 0,
                                hasBrush == true && panel.PickHeight->isChecked() == true,
                                hasBrush == true && panel.ShowSlope->isChecked() == true,
                                canSculpt);
    if (hasDraft == true && panel.Target.isEmpty() == true)
    {
        interaction.SetWorld(panel.ReadyWorld, panel.ReadyKey, true);
        interaction.SetTerrainFootprint(panel.ReadyRecipe);
        GetRenderPreview().SetSelection(panel.ReadyKey);
        return;
    }
    interaction.SetTerrainFootprint({});
}

void WorldWorkspace::updateTerrainCookedPages()
{
    if (mTerrainPanelOrNull == nullptr)
    {
        return;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const bool isChecked = panel.CookedPages->isChecked();
    panel.CookedInfo->setVisible(isChecked);
    if (isChecked == false || panel.IsOpen == false || panel.ReadyRecipe.isEmpty() == true)
    {
        panel.CookedRecipe = {};
        panel.Cooked = {};
        panel.Probe->Clear();
        panel.Probe->hide();
        panel.CookedInfo->setText(QStringLiteral("Cooked pages appear when the terrain preview is ready."));
        applyTerrainInteraction();
        return;
    }
    if (panel.CookedRecipe != panel.ReadyRecipe)
    {
        QString error;
        if (RefreshTerrainCookedInspection(panel.ReadyRecipe, panel.Cooked, error) == true)
        {
            panel.CookedRecipe = panel.ReadyRecipe;
            const uint32 foliagePlacements =
                static_cast<uint32>(GetRenderPreview().Scene().Foliage.value(panel.ReadyKey).PlacementCount);
            QString description = QStringLiteral("%1 %2").arg(DescribeTerrainCookedInspection(panel.Cooked),
                                                              DescribeTerrainBudget(panel.Cooked, foliagePlacements));
            const TerrainMaterialLayers layers = GetRenderPreview().Scene().TerrainMaterials.value(panel.ReadyKey);
            if (layers.Updates.isEmpty() == false)
            {
                qsizetype rebuilt = 0;
                for (const content::terrain::TerrainPatchUpdate& update : layers.Updates)
                {
                    rebuilt += update.IsRebuilt == true ? 1 : 0;
                }
                description += QStringLiteral(" Material pages rebuilt %1, reused %2.")
                                   .arg(rebuilt)
                                   .arg(layers.Updates.size() - rebuilt);
            }
            panel.CookedInfo->setText(description);
        }
        else
        {
            // Retain the last successful revision for reuse. Never draw its lines over a different source.
            panel.CookedRecipe = {};
            panel.CookedInfo->setText(error);
        }
    }
    const bool hasCookedPage = panel.CookedRecipe.isEmpty() == false;
    panel.Probe->setVisible(hasCookedPage);
    if (hasCookedPage == true)
    {
        panel.Probe->Refresh(panel.Cooked, panel.ReadySequence);
    }
    else
    {
        panel.Probe->Clear();
    }
    applyTerrainInteraction();
}

bool WorldWorkspace::tryPlaceTerrainDraft(const QString& id, const QJsonObject& placement)
{
    if (isTerrainAuthoringOpen() == false || mTerrainPanelOrNull->Target.isEmpty() == false ||
        mTerrainPanelOrNull->ReadyKey != id)
    {
        return false;
    }
    WorldTerrainPanel& panel = *mTerrainPanelOrNull;
    const QJsonArray position = placement.value(QStringLiteral("position")).toArray();
    const QJsonArray rotation = placement.value(QStringLiteral("rotation")).toArray();
    const QJsonArray scale = placement.value(QStringLiteral("scale")).toArray();
    for (int32 axis = 0; axis < ViewportObjectInteraction::AXIS_COUNT; ++axis)
    {
        const QString coordinate(QChar('x' + axis));
        panel.Transform.insert(coordinate, position[axis]);
        panel.Transform.insert(QStringLiteral("r") + coordinate, rotation[axis]);
        panel.Transform.insert(QStringLiteral("s") + coordinate, scale[axis]);
    }
    queueTerrainPreview();
    return true;
}
} // namespace ludus::editor
