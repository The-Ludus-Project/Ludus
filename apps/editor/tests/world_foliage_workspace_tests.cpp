// The Paint Foliage dock as its author uses it: layers, strokes, erased ground, single plants, drafted settings and the
// confirmed repair, always with Properties hidden. The cook's own rules are covered by world_foliage_tests.cpp.

#include "viewport_fixture.h"

#include "entropy_fixture.h"
#include "foliage_fixture.h"
#include "internal/builtin_world.h"
#include "internal/graph_display_frames.h"
#include "internal/offscreen_frame_reader.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_foliage.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_foliage_species.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_foliage_editor.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QQuickWindow>
#include <QScreen>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWindow>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
using content::foliage_cook::FoliageCandidateKey;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint16;
using foundation::uint64;

constexpr int32 WAIT_MILLISECONDS = 20000;
constexpr float64 EXTENT_METRES = 32;
constexpr int32 SAMPLES = 33;
/// The first frame compiles the project graph's shaders.
constexpr int32 COLD_GRAPH_WAIT_MILLISECONDS = 120000;
constexpr int32 QUIET_MILLISECONDS = 500;
/// A native window reports a resize some time after its layout asked for it.
constexpr int32 RESIZE_SETTLE_MILLISECONDS = 250;
constexpr int32 NATIVE_WIDTH_PIXELS = 1400;
constexpr int32 NATIVE_HEIGHT_PIXELS = 900;
constexpr float64 SUN_INTENSITY = 4;
constexpr uint16 TREES = 1;
constexpr uint16 GRASS = 2;

[[nodiscard]] QJsonObject GetRecipe(const WorldDocument& world, const QString& key)
{
    return world.Entity(key).value(QStringLiteral("components")).toObject().value(GetTerrainComponentId()).toObject();
}

[[nodiscard]] WorldFoliageSettings ReadSettings(const WorldDocument& world, const QString& key)
{
    WorldFoliageSettings settings;
    QString error;
    const bool isRead = ReadWorldFoliage(GetRecipe(world, key), settings, error);
    INFO(error.toStdString());
    REQUIRE(isRead == true);
    return settings;
}

[[nodiscard]] WorldFoliageBuild CookClean(const WorldDocument& world, const QString& key)
{
    TerrainBuild terrain;
    WorldFoliageBuild build;
    QString error;
    REQUIRE(BuildTerrainGround(GetRecipe(world, key), terrain, error) == true);
    const bool isCooked = RefreshWorldFoliage(terrain, ReadSettings(world, key), 1, build, error);
    INFO(error.toStdString());
    REQUIRE(isCooked == true);
    return build;
}

[[nodiscard]] QSet<uint64> CollectKeys(const WorldFoliageBuild& build, uint16 layerId)
{
    constexpr int32 CELL_BITS = 24;
    constexpr int32 SLOT_BITS = 16;
    constexpr int32 CELL_BIAS = 1 << (CELL_BITS - 1);
    QSet<uint64> keys;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(build, layerId))
    {
        const uint64 cellX = static_cast<uint64>(plant.Key.CellX + CELL_BIAS);
        const uint64 cellZ = static_cast<uint64>(plant.Key.CellZ + CELL_BIAS);
        keys.insert((((cellX << CELL_BITS) | cellZ) << SLOT_BITS) | plant.Key.Slot);
    }
    return keys;
}

/// One workspace over a saved World with a gently rolling terrain, and the dock's controls.
struct Dock final
{
    explicit Dock(float64 relief, RendererWorkspace* rendererOrNull = nullptr) : RendererOrNull(rendererOrNull)
    {
        const QString root = QFileInfo(Directory.path()).canonicalFilePath();
        Path = QDir(root).filePath(QStringLiteral("foliage.world.json"));
        QByteArray schema;
        QString error;
        WorldDocument world;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
        REQUIRE(world.LoadSchema(schema, error) == true);
        REQUIRE(world.New(error) == true);
        QJsonObject recipe;
        for (const QJsonValue value :
             world.Component(GetTerrainComponentId()).value(QStringLiteral("properties")).toArray())
        {
            const QJsonObject property = value.toObject();
            recipe.insert(property.value(QStringLiteral("id")).toString(), property.value(QStringLiteral("default")));
        }
        recipe.insert(QStringLiteral("width"), EXTENT_METRES);
        recipe.insert(QStringLiteral("depth"), EXTENT_METRES);
        recipe.insert(QStringLiteral("samples"), SAMPLES);
        recipe.insert(QStringLiteral("minimumElevation"), 0);
        recipe.insert(QStringLiteral("maximumElevation"), relief);
        recipe.insert(QStringLiteral("rivers"), false);
        SetTerrainRecipeVersion(recipe);
        REQUIRE(EditWorldTerrain(world, tests::MakeFixedEntropySource(), {}, recipe, Key, error) == true);
        if (RendererOrNull != nullptr)
        {
            QString sun;
            tests::SequentialEntropy state;
            const foundation::identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);
            REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
            QJsonObject components = world.Entity(sun).value(QStringLiteral("components")).toObject();
            QJsonObject light = components.value(QStringLiteral("light")).toObject();
            light.insert(QStringLiteral("intensity"), SUN_INTENSITY);
            components.insert(QStringLiteral("light"), light);
            REQUIRE(world.Edit(sun, components, QStringLiteral("Sun"), error) == true);
        }
        QFile file(Path);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = world.Encode();
        REQUIRE(file.write(bytes) == bytes.size());
        file.close();
        Workspace.SetEntropySource(tests::MakeFixedEntropySource());
        if (RendererOrNull != nullptr)
        {
            Workspace.UseProjectGraph(*RendererOrNull);
            RendererOrNull->SetPreviewSource(&Workspace.GetRenderPreview());
            RendererOrNull->EnableWorldRendering();
            RendererOrNull->SetProject(root, 1);
            Workspace.resize(NATIVE_WIDTH_PIXELS, NATIVE_HEIGHT_PIXELS);
        }
        Workspace.SetProject(root, 1);
        REQUIRE(Workspace.Open(Path) == true);
        Workspace.TakePropertiesPanel(&Properties)->hide();
        Workspace.show();
        REQUIRE(Workspace.SelectEntity(Key) == true);
        RenderOrNull = Workspace.findChild<RenderPanel*>();
        REQUIRE(RenderOrNull != nullptr);
        PanelOrNull = Find<QWidget>("worldTerrainPanel");
    }

    template <typename Widget>
    [[nodiscard]] Widget* Find(const char* name)
    {
        Widget* widgetOrNull = Workspace.findChild<Widget*>(QString::fromLatin1(name));
        INFO(name);
        REQUIRE(widgetOrNull != nullptr);
        return widgetOrNull;
    }

    [[nodiscard]] ViewportObjectInteraction& GetInteraction()
    {
        return RenderOrNull->GetViewport().GetObjectInteraction();
    }

    [[nodiscard]] const RenderScene& GetScene()
    {
        return RenderOrNull->Preview().Scene();
    }

    [[nodiscard]] WorldFoliageBuild GetShownBuild()
    {
        return GetScene().Foliage.value(Key);
    }

    /// Process events, and draw the project graph when the fixture has one, until the predicate holds.
    template <typename Predicate>
    [[nodiscard]] bool Wait(Predicate predicate)
    {
        return QTest::qWaitFor(
            [this, &predicate]() {
                if (RendererOrNull != nullptr)
                {
                    RendererOrNull->ServicePreview();
                }
                return predicate();
            },
            RendererOrNull == nullptr ? WAIT_MILLISECONDS : COLD_GRAPH_WAIT_MILLISECONDS);
    }

    /// Read the native viewport once it has stopped presenting new frames. A resized view keeps showing the previous
    /// image, stretched, until the graph has one of the new size.
    [[nodiscard]] QImage ReadSettledFrame()
    {
        REQUIRE(RendererOrNull != nullptr);
        PreviewViewport& viewport = RenderOrNull->GetViewport();
        uint64 frames = viewport.PresentedFrames();
        QElapsedTimer quiet;
        quiet.start();
        REQUIRE(Wait([&]() {
                    const RenderGraphPreview* graphOrNull = RendererOrNull->GetPreviewOrNull();
                    if (viewport.PresentedFrames() != frames || graphOrNull == nullptr ||
                        graphOrNull->GetTargetSize() != viewport.GetDrawableSize() ||
                        graphOrNull->HasPendingWork() == true)
                    {
                        frames = viewport.PresentedFrames();
                        quiet.start();
                    }
                    return quiet.elapsed() >= QUIET_MILLISECONDS;
                }) == true);
        for (QWindow* window : QGuiApplication::allWindows())
        {
            if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
            {
                return static_cast<QQuickWindow*>(window)->grabWindow();
            }
        }
        return {};
    }

    /// The panel enables Apply once the ready view matches the draft.
    void WaitForReady()
    {
        const QPushButton* commit = Find<QPushButton>("worldTerrainCommit");
        const bool isReady = Wait([commit]() { return commit->isEnabled(); });
        INFO(Find<QLabel>("worldTerrainStatus")->text().toStdString());
        REQUIRE(isReady == true);
    }

    void WaitForEdit(const QJsonObject& before)
    {
        const bool isEdited = Wait([this, &before]() { return Workspace.Document().Draft() != before; });
        INFO(Find<QLabel>("worldTerrainStatus")->text().toStdString());
        REQUIRE(isEdited == true);
    }

    void Open()
    {
        RenderOrNull->GetViewport().GetPaintFoliageAction().trigger();
        REQUIRE(PanelOrNull->isVisible() == true);
        WaitForReady();
        GetInteraction().SetActive(true);
        RenderOrNull->Preview().SetAxisView(EditorAxisView::Top);
        GetInteraction().ClearPresentedView();
    }

    void AddLayer(uint64 speciesKey)
    {
        QComboBox* species = Find<QComboBox>("worldFoliageSpecies");
        species->setCurrentIndex(species->findData(QVariant::fromValue(speciesKey)));
        const QJsonObject before = Workspace.Document().Draft();
        Find<QPushButton>("worldFoliageAddLayer")->click();
        WaitForEdit(before);
    }

    void ChooseTool(WorldFoliageTool tool)
    {
        QComboBox* tools = Find<QComboBox>("worldFoliageTool");
        tools->setCurrentIndex(tools->findData(static_cast<int32>(tool)));
    }

    void PressAndMove(QPointF startPixel, QPointF offsetPixel)
    {
        // Resizing the viewport cancels a stroke, so let the last edit's layout reach the window first.
        QTest::qWait(RESIZE_SETTLE_MILLISECONDS);
        REQUIRE(GetInteraction().Press(startPixel, FramePixel) == true);
        REQUIRE(GetInteraction().Move(startPixel + offsetPixel, false) == true);
    }

    void Drag(QPointF startPixel, QPointF offsetPixel)
    {
        const QJsonObject before = Workspace.Document().Draft();
        PressAndMove(startPixel, offsetPixel);
        REQUIRE(GetInteraction().Release() == true);
        WaitForEdit(before);
    }

    /// Answer the next confirmation, which must default to Cancel.
    void AnswerNextDialog(bool shouldAccept)
    {
        QTimer::singleShot(0, &Workspace, [this, shouldAccept]() {
            const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(boxOrNull != nullptr);
            CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
            DialogText = boxOrNull->text();
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if ((boxOrNull->buttonRole(button) == QMessageBox::AcceptRole) == shouldAccept)
                {
                    button->click();
                    return;
                }
            }
        });
    }

    QTemporaryDir Directory;
    QString Path;
    QString Key;
    QWidget Properties;
    RendererWorkspace* RendererOrNull = nullptr;
    WorldWorkspace Workspace;
    RenderPanel* RenderOrNull = nullptr;
    QWidget* PanelOrNull = nullptr;
    QRectF FramePixel{0, 0, 800, 600};
    QString DialogText;
};
} // namespace

TEST_CASE("The Paint Foliage dock paints, erases and reopens with Properties hidden", "[editor][world][foliage]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    Dock dock(1);
    WorldWorkspace& workspace = dock.Workspace;
    const QJsonObject bare = workspace.Document().Draft();
    dock.Open();
    QComboBox* tools = dock.Find<QComboBox>("worldFoliageTool");
    CHECK(tools->isEnabled() == false);
    CHECK(dock.Find<QComboBox>("worldTerrainSculptBrush")->isVisible() == false);
    CHECK(workspace.Document().Draft() == bare);

    // Adding a layer is one committed edit that keeps the dock open and grows nothing yet.
    dock.AddLayer(foliage_species::CONIFER);
    CHECK(dock.PanelOrNull->isVisible() == true);
    REQUIRE(ReadSettings(workspace.Document(), dock.Key).Layers.size() == 1);
    CHECK(dock.GetShownBuild().PlacementCount == 0);
    QListWidget* layers = dock.Find<QListWidget>("worldFoliageLayers");
    REQUIRE(layers->count() == 1);
    CHECK(tools->isEnabled() == true);

    // A dragged stroke previews before release, and Escape brings back the exact view.
    const QPointF centrePixel = dock.FramePixel.center();
    dock.ChooseTool(WorldFoliageTool::Paint);
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(6);
    const QByteArray emptyView = dock.GetScene().Identity;
    const QJsonObject empty = workspace.Document().Draft();
    dock.PressAndMove(centrePixel, QPointF(60, 0));
    REQUIRE(QTest::qWaitFor([&dock]() { return dock.GetShownBuild().PlacementCount > 0; }, WAIT_MILLISECONDS) == true);
    CHECK(workspace.Document().Draft() == empty);
    dock.GetInteraction().Cancel();
    CHECK(dock.GetScene().Identity == emptyView);
    CHECK(dock.GetInteraction().Release() == false);
    CHECK(workspace.Document().Draft() == empty);

    dock.Drag(centrePixel, QPointF(60, 0));
    const WorldFoliageBuild trees = dock.GetShownBuild();
    REQUIRE(trees.PlacementCount > 0);
    CHECK(trees.Pages == CookClean(workspace.Document(), dock.Key).Pages);
    const QLabel* report = dock.Find<QLabel>("worldFoliageReport");
    CHECK(report->text().contains(QStringLiteral("plants stand there")) == true);
    CHECK(dock.GetInteraction().GetTerrainFoliageLineCount() > 0);

    // A second layer over the same ground leaves the first one's plants alone.
    dock.AddLayer(foliage_species::GRASS);
    REQUIRE(layers->count() == 2);
    CHECK(layers->currentRow() == 1);
    CHECK(tools->currentData().toInt() == static_cast<int32>(WorldFoliageTool::Paint));
    CHECK(dock.GetInteraction().GetTerrainFoliageLineCount() == 0);
    dock.Drag(centrePixel - QPointF(20, 0), QPointF(60, 0));
    const WorldFoliageBuild mixed = dock.GetShownBuild();
    CHECK(mixed.LayerPlacements.value(GRASS) > 0);
    CHECK(CollectKeys(mixed, TREES) == CollectKeys(trees, TREES));

    // Erased ground refuses a later stroke and says so; the other layer keeps growing there.
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(2);
    dock.ChooseTool(WorldFoliageTool::Erase);
    dock.Drag(centrePixel, QPointF(10, 0));
    const QSet<uint64> erased = CollectKeys(dock.GetShownBuild(), GRASS);
    CHECK(erased.size() < CollectKeys(mixed, GRASS).size());
    CHECK(CollectKeys(dock.GetShownBuild(), TREES) == CollectKeys(trees, TREES));
    dock.ChooseTool(WorldFoliageTool::Paint);
    dock.Drag(centrePixel, QPointF(10, 0));
    CHECK(report->text().contains(QStringLiteral("was erased")) == true);
    CHECK(report->text().contains(QStringLiteral("Replant erased ground")) == true);
    dock.Find<QCheckBox>("worldFoliageReplant")->setChecked(true);
    dock.Drag(centrePixel, QPointF(10, 0));
    CHECK(CollectKeys(dock.GetShownBuild(), GRASS).size() > erased.size());

    // One Undo removes one stroke. The dock then asks for the current World before it paints again.
    const QJsonObject painted = workspace.Document().Draft();
    workspace.Undo();
    CHECK(CollectKeys(CookClean(workspace.Document(), dock.Key), GRASS).size() == erased.size());
    workspace.Redo();
    CHECK(workspace.Document().Draft() == painted);
    QPushButton* refresh = dock.Find<QPushButton>("worldTerrainRefresh");
    REQUIRE(QTest::qWaitFor([refresh]() { return refresh->isVisible(); }, WAIT_MILLISECONDS) == true);
    refresh->click();
    dock.WaitForReady();
    CHECK(layers->count() == 2);

    // Saving and reopening gives the same plants, byte for byte.
    const QByteArray pages = dock.GetShownBuild().Pages;
    dock.Find<QPushButton>("worldTerrainCancel")->click();
    CHECK(dock.PanelOrNull->isVisible() == false);
    CHECK(dock.GetInteraction().GetTerrainFoliageLineCount() == 0);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Open(dock.Path) == true);
    CHECK(workspace.Document().Draft() == painted);
    CHECK(CookClean(workspace.Document(), dock.Key).Pages == pages);
    REQUIRE(QTest::qWaitFor([&]() { return dock.GetShownBuild().Pages == pages; }, WAIT_MILLISECONDS) == true);
}

TEST_CASE("Paint Foliage edits only the layer it names", "[editor][world][foliage]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    Dock dock(1);
    WorldWorkspace& workspace = dock.Workspace;
    dock.Open();
    // Each viewport has its own label; the scene viewport's stays empty.
    const QLabel* target = dock.RenderOrNull->GetViewport().findChild<QLabel*>(QStringLiteral("viewportTerrainLabel"));
    REQUIRE(target != nullptr);
    const QLabel* status = dock.Find<QLabel>("worldTerrainStatus");
    QListWidget* layers = dock.Find<QListWidget>("worldFoliageLayers");
    const QPointF centrePixel = dock.FramePixel.center();
    const QStringList names{QStringLiteral("Conifer (layer 1)"), QStringLiteral("Grass (layer 2)")};
    dock.AddLayer(foliage_species::CONIFER);
    dock.ChooseTool(WorldFoliageTool::Paint);
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(6);
    dock.Drag(centrePixel - QPointF(40, 0), QPointF(80, 0));
    dock.AddLayer(foliage_species::GRASS);
    dock.Drag(centrePixel - QPointF(40, 0), QPointF(80, 0));
    CHECK(target->isVisible() == true);
    CHECK(target->text().contains(QStringLiteral("Paint: ") + names[1]) == true);

    // Erase in the overlap with each layer in turn. The brush and the live stroke name their layer, and the other
    // layer keeps its strokes and every plant.
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(4);
    dock.ChooseTool(WorldFoliageTool::Erase);
    for (int32 row = 1; row >= 0; --row)
    {
        INFO("erased row " << row);
        const uint16 erased = row == 0 ? TREES : GRASS;
        const uint16 kept = row == 0 ? GRASS : TREES;
        const QJsonObject beforeDraft = workspace.Document().Draft();
        const WorldFoliageBuild before = dock.GetShownBuild();
        const QByteArray view = dock.GetScene().Identity;

        // Choosing another layer during a drag drops the stroke instead of moving it to that layer.
        layers->setCurrentRow(row);
        CHECK(target->text().contains(QStringLiteral("Erase: ") + names[row]) == true);
        dock.PressAndMove(centrePixel, QPointF(20, 0));
        CHECK(status->text().contains(QStringLiteral("Erasing ") + names[row]) == true);
        layers->setCurrentRow(1 - row);
        CHECK(dock.GetInteraction().Release() == false);
        CHECK(target->text().contains(QStringLiteral("Erase: ") + names[1 - row]) == true);
        CHECK(workspace.Document().Draft() == beforeDraft);
        CHECK(dock.GetScene().Identity == view);

        layers->setCurrentRow(row);
        dock.Drag(centrePixel, QPointF(20, 0));
        const WorldFoliageBuild after = dock.GetShownBuild();
        CHECK(tests::DescribeFoliagePlants(after, kept) == tests::DescribeFoliagePlants(before, kept));
        CHECK(after.LayerPlacements.value(erased) < before.LayerPlacements.value(erased));
        const WorldFoliageSettings settings = ReadSettings(workspace.Document(), dock.Key);
        CHECK(settings.Layers[row].Strokes.size() == 2);
        CHECK(settings.Layers[1 - row].Strokes.size() == (row == 1 ? 1 : 2));
        CHECK(after.Pages == CookClean(workspace.Document(), dock.Key).Pages);
    }

    // Each layer keeps its own drafted density while the other is selected. Apply writes only the drafted layer.
    const QJsonObject accepted = workspace.Document().Draft();
    const WorldFoliageBuild sparse = dock.GetShownBuild();
    const WorldFoliageSettings saved = ReadSettings(workspace.Document(), dock.Key);
    QDoubleSpinBox* density = dock.Find<QDoubleSpinBox>("worldFoliageDensity");
    layers->setCurrentRow(0);
    const float64 treeDensity = density->value();
    layers->setCurrentRow(1);
    const float64 grassDensity = density->value();
    density->setValue(grassDensity * 1.5);
    dock.WaitForReady();
    layers->setCurrentRow(0);
    CHECK(density->value() == treeDensity);
    layers->setCurrentRow(1);
    CHECK(density->value() == grassDensity * 1.5);
    layers->setCurrentRow(0);
    CHECK(workspace.Document().Draft() == accepted);
    dock.Find<QPushButton>("worldTerrainCommit")->click();
    const WorldFoliageBuild dense = dock.GetShownBuild();
    const WorldFoliageSettings applied = ReadSettings(workspace.Document(), dock.Key);
    CHECK(applied.Layers[0].Density == saved.Layers[0].Density);
    CHECK(applied.Layers[1].Density > saved.Layers[1].Density);
    CHECK(applied.Layers[1].Strokes.size() == saved.Layers[1].Strokes.size());
    CHECK(tests::DescribeFoliagePlants(dense, TREES) == tests::DescribeFoliagePlants(sparse, TREES));
    CHECK(dense.LayerPlacements.value(GRASS) > sparse.LayerPlacements.value(GRASS));
    CHECK(tests::AreSharedPlantsEqual(tests::DescribeFoliagePlants(sparse, GRASS),
                                      tests::DescribeFoliagePlants(dense, GRASS)) == true);

    // The whole density change is one undo step, and the saved World grows the same plants.
    const QJsonObject changed = workspace.Document().Draft();
    workspace.Undo();
    CHECK(workspace.Document().Draft() == accepted);
    CHECK(CookClean(workspace.Document(), dock.Key).Pages == sparse.Pages);
    workspace.Redo();
    CHECK(workspace.Document().Draft() == changed);
    dock.Find<QPushButton>("worldTerrainCancel")->click();
    CHECK(target->isVisible() == false);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Open(dock.Path) == true);
    CHECK(workspace.Document().Draft() == changed);
    CHECK(CookClean(workspace.Document(), dock.Key).Pages == dense.Pages);
}

TEST_CASE("Foliage layer settings stay a draft until they are applied", "[editor][world][foliage]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    Dock dock(1);
    WorldWorkspace& workspace = dock.Workspace;
    dock.Open();
    dock.AddLayer(foliage_species::GRASS);
    const QPointF centrePixel = dock.FramePixel.center();
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(8);
    dock.ChooseTool(WorldFoliageTool::Paint);
    dock.Drag(centrePixel, QPointF(20, 0));
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(2);
    dock.ChooseTool(WorldFoliageTool::Erase);
    dock.Drag(centrePixel, QPointF(10, 0));
    const QJsonObject accepted = workspace.Document().Draft();
    const WorldFoliageBuild sparse = dock.GetShownBuild();

    // Cancel drops the drafted density and brings the accepted plants back.
    QDoubleSpinBox* density = dock.Find<QDoubleSpinBox>("worldFoliageDensity");
    const float64 acceptedDensity = density->value();
    density->setValue(acceptedDensity * 2);
    dock.WaitForReady();
    CHECK(dock.GetShownBuild().PlacementCount > sparse.PlacementCount);
    CHECK(workspace.Document().Draft() == accepted);
    dock.Find<QPushButton>("worldTerrainCancel")->click();
    CHECK(workspace.Document().Draft() == accepted);
    REQUIRE(QTest::qWaitFor([&]() { return dock.GetShownBuild().Pages == sparse.Pages; }, WAIT_MILLISECONDS) == true);

    // A step cannot commit a draft by accident; Apply does, in one undoable edit, and the clearing stays free.
    dock.Open();
    CHECK(density->value() == acceptedDensity);
    density->setValue(acceptedDensity * 2);
    dock.WaitForReady();
    dock.Find<QPushButton>("worldFoliageAddLayer")->click();
    CHECK(dock.Find<QLabel>("worldTerrainStatus")->text().contains(QStringLiteral("Apply or cancel")) == true);
    CHECK(workspace.Document().Draft() == accepted);
    dock.Find<QPushButton>("worldTerrainCommit")->click();
    CHECK(dock.PanelOrNull->isVisible() == true);
    const QJsonObject dense = workspace.Document().Draft();
    REQUIRE(dense != accepted);
    // The erase stroke runs from the centre along X.
    constexpr float32 CLEAR_RADIUS_METRES = 0.5F;
    for (const WorldFoliagePlant& plant : CollectWorldFoliagePlants(dock.GetShownBuild(), TREES))
    {
        const math::Vector2 positionMesh{plant.PositionMesh.X, plant.PositionMesh.Z};
        CHECK(math::LengthSquared(positionMesh) > CLEAR_RADIUS_METRES * CLEAR_RADIUS_METRES);
    }

    // Inspecting names one plant, and removing it leaves every other plant in place. The density draft kept them all.
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(8);
    dock.ChooseTool(WorldFoliageTool::Inspect);
    REQUIRE(dock.GetInteraction().Hover(centrePixel, dock.FramePixel) == true);
    REQUIRE(dock.GetInteraction().Press(centrePixel, dock.FramePixel) == true);
    QPushButton* removePlant = dock.Find<QPushButton>("worldFoliageRemovePlant");
    INFO(dock.Find<QLabel>("worldFoliageReport")->text().toStdString());
    REQUIRE(removePlant->isEnabled() == true);
    const QSet<uint64> before = CollectKeys(dock.GetShownBuild(), TREES);
    removePlant->click();
    dock.WaitForEdit(dense);
    const QSet<uint64> after = CollectKeys(dock.GetShownBuild(), TREES);
    CHECK(after.size() + 1 == before.size());
    CHECK(before.contains(after) == true);
    QPushButton* restore = dock.Find<QPushButton>("worldFoliageRestorePlants");
    CHECK(restore->isVisible() == true);
    const QJsonObject removed = workspace.Document().Draft();
    restore->click();
    dock.WaitForEdit(removed);
    CHECK(CollectKeys(dock.GetShownBuild(), TREES) == before);
    CHECK(workspace.Document().Draft() == dense);
}

TEST_CASE("A terrain edit that moves the foliage lattice is repaired only after confirmation",
          "[editor][world][foliage]")
{
#if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#endif
    Dock dock(1);
    WorldWorkspace& workspace = dock.Workspace;
    dock.Open();
    dock.AddLayer(foliage_species::GRASS);
    dock.ChooseTool(WorldFoliageTool::Paint);
    dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(8);
    dock.Drag(dock.FramePixel.center(), QPointF(20, 0));
    dock.Find<QPushButton>("worldTerrainCancel")->click();
    const QJsonObject accepted = workspace.Document().Draft();
    const uint64 domain = ReadSettings(workspace.Document(), dock.Key).Lattice.DomainId;

    // Another sample spacing gives every plant another identity, so the draft is refused where it was made.
    REQUIRE(workspace.SelectEntity(dock.Key) == true);
    dock.RenderOrNull->GetViewport().GetEditTerrainAction().trigger();
    dock.WaitForReady();
    CHECK(dock.Find<WorldTerrainFoliageEditor>("worldTerrainFoliage")->isVisible() == false);
    const QByteArray view = dock.GetScene().Identity;
    dock.Find<QLineEdit>("worldTerrainField:samples")->setText(QStringLiteral("17"));
    QPushButton* repair = dock.Find<QPushButton>("worldTerrainRepair");
    const bool isOffered = QTest::qWaitFor([repair]() { return repair->isVisible(); }, WAIT_MILLISECONDS);
    INFO(dock.Find<QLabel>("worldTerrainStatus")->text().toStdString());
    REQUIRE(isOffered == true);
    CHECK(dock.Find<QPushButton>("worldTerrainCommit")->isEnabled() == false);
    CHECK(dock.GetScene().Identity == view);
    CHECK(repair->text().startsWith(QStringLiteral("Replace lattice")) == true);

    dock.AnswerNextDialog(false);
    repair->click();
    CHECK(repair->isVisible() == true);
    CHECK(dock.GetScene().Identity == view);
    CHECK(workspace.Document().Draft() == accepted);
    dock.AnswerNextDialog(true);
    repair->click();
    dock.WaitForReady();
    CHECK(workspace.Document().Draft() == accepted);
    CHECK(dock.GetShownBuild().PlacementCount > 0);
    dock.Find<QPushButton>("worldTerrainCommit")->click();
    CHECK(ReadSettings(workspace.Document(), dock.Key).Lattice.DomainId != domain);
    CHECK(ReadSettings(workspace.Document(), dock.Key).Layers.first().Strokes.size() == 1);
    workspace.Undo();
    CHECK(workspace.Document().Draft() == accepted);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace
{
/// Pixels whose colour differs visibly between two frames of one size.
[[nodiscard]] int32 CountChangedPixels(const QImage& before, const QImage& after)
{
    constexpr int32 CHANNEL_CHANGE = 16;
    REQUIRE(before.isNull() == false);
    REQUIRE(before.size() == after.size());
    int32 changed = 0;
    for (int32 y = 0; y < before.height(); ++y)
    {
        for (int32 x = 0; x < before.width(); ++x)
        {
            const QColor old = before.pixelColor(x, y);
            const QColor current = after.pixelColor(x, y);
            changed += qAbs(old.red() - current.red()) >= CHANNEL_CHANGE ||
                               qAbs(old.green() - current.green()) >= CHANNEL_CHANGE ||
                               qAbs(old.blue() - current.blue()) >= CHANNEL_CHANGE
                           ? 1
                           : 0;
        }
    }
    return changed;
}

/// Save review evidence when LUDUS_FOLIAGE_CAPTURE names a directory.
void SaveCapture(const QImage& image, const QString& name)
{
    const QString directory = qEnvironmentVariable("LUDUS_FOLIAGE_CAPTURE");
    if (directory.isEmpty() == false)
    {
        REQUIRE(image.save(QDir(directory).filePath(name)) == true);
    }
}
} // namespace

TEST_CASE("Painted foliage draws in the navigated and resized World viewport", "[editor][world][foliage][world-graph]")
{
#    if defined(Q_OS_WIN)
    const tests::ScopedViewportMode viewportMode(QByteArrayLiteral("native"));
#    endif
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("[capability-unavailable:surface-presentation] Requires a native rendered World viewport.");
    }
    constexpr int32 MINIMUM_PLANT_PIXELS = 500;
    constexpr int32 RESIZED_WIDTH_PIXELS = 1240;
    constexpr int32 RESIZED_HEIGHT_PIXELS = 800;
    constexpr float32 ORBIT_YAW = 40;
    constexpr float32 ORBIT_PITCH = -150;
    RendererWorkspace renderer({});
    {
        Dock dock(2, &renderer);
        WorldWorkspace& workspace = dock.Workspace;
        PreviewViewport& viewport = dock.RenderOrNull->GetViewport();
        REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
        dock.Open();
        REQUIRE(dock.Wait([&viewport]() { return viewport.PresentedFrames() > 0; }) == true);
        dock.Find<QPushButton>("worldTerrainFrame")->click();
        dock.RenderOrNull->Preview().SetAxisView(EditorAxisView::Top);
        dock.AddLayer(foliage_species::BROADLEAF);
        dock.ChooseTool(WorldFoliageTool::Paint);
        dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(5);
        const QImage bare = dock.ReadSettledFrame();
        const QPointF centrePixel = dock.FramePixel.center();
        dock.Drag(centrePixel - QPointF(120, 60), QPointF(200, 0));
        REQUIRE(dock.GetShownBuild().PlacementCount > 0);
        const QImage painted = dock.ReadSettledFrame();
        CHECK(CountChangedPixels(bare, painted) >= MINIMUM_PLANT_PIXELS);
        dock.AddLayer(foliage_species::GRASS);
        dock.Drag(centrePixel + QPointF(-120, 60), QPointF(200, 0));
        dock.Find<QDoubleSpinBox>("worldFoliageRadius")->setValue(2);
        dock.ChooseTool(WorldFoliageTool::Erase);
        dock.Drag(centrePixel + QPointF(-20, 60), QPointF(40, 0));
        SaveCapture(dock.ReadSettledFrame(), QStringLiteral("foliage-brush.png"));

        // The plants stay with the World while its view turns and changes size.
        dock.Find<QPushButton>("worldTerrainCancel")->click();
        workspace.resize(RESIZED_WIDTH_PIXELS, RESIZED_HEIGHT_PIXELS);
        dock.RenderOrNull->Preview().Orbit(ORBIT_YAW, ORBIT_PITCH);
        const QImage planted = dock.ReadSettledFrame();
        CHECK(planted.size() != painted.size());
        SaveCapture(planted, QStringLiteral("foliage-world.png"));
        // Undo clears the ground and Redo brings back the same picture. The first image after a resize can sit a
        // fraction of a pixel off, grid and outline included, so the exact comparison starts after one round trip.
        const QJsonObject accepted = workspace.Document().Draft();
        QImage restored;
        // PROBE: read every state twice, two seconds apart, and log what the frame claims to show.
        const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch());
        const auto probe = [&](const QString& name) {
            QElapsedTimer clock;
            clock.start();
            const auto describe = [&]() {
                const RenderGraphPreview* graph = renderer.GetPreviewOrNull();
                return QStringLiteral("%1ms frames=%2 revision=%3 target=%4x%5 drawable=%6x%7 world=%8 camera=%9")
                           .arg(clock.elapsed())
                           .arg(viewport.PresentedFrames())
                           .arg(graph->GetPresentedRevision())
                           .arg(graph->GetTargetSize().width())
                           .arg(graph->GetTargetSize().height())
                           .arg(viewport.GetDrawableSize().width())
                           .arg(viewport.GetDrawableSize().height())
                           .arg(dock.RenderOrNull->Preview().GetWorldRevision())
                           .arg(dock.RenderOrNull->Preview().GetCameraRevision()) +
                       QStringLiteral(" scene=") + QString::fromLatin1(dock.GetScene().Identity.toHex().left(12)) +
                       QStringLiteral(" pages=") +
                       QString::fromLatin1(QCryptographicHash::hash(dock.GetShownBuild().Pages, QCryptographicHash::Md5)
                                               .toHex()
                                               .left(12));
            };
            const QImage early = dock.ReadSettledFrame();
            const QString first = describe();
            QElapsedTimer pause;
            pause.start();
            REQUIRE(dock.Wait([&pause]() { return pause.elapsed() > 2000; }) == true);
            const QImage late = dock.ReadSettledFrame();
            const QString text = name + QStringLiteral(" early: ") + first + QStringLiteral("\n") + name +
                                 QStringLiteral(" late:  ") + describe() +
                                 QStringLiteral(" early-late=%1\n").arg(CountChangedPixels(early, late));
            SaveCapture(early, stamp + QLatin1Char('-') + name + QStringLiteral("-early.png"));
            // PROBE: read the display images themselves, apart from Qt.
            GraphDisplayFrames& display = renderer.GetPreviewOrNull()->GetDisplayFrames();
            const auto readBack = [&](bool isClean) {
                OffscreenFrameReader reader;
                const QSize size = display.GetShownSize();
                REQUIRE(reader.Begin(dock.RenderOrNull->Preview().GetDevice(),
                                     display.ProbeTexture(isClean),
                                     static_cast<uint32>(size.width()),
                                     static_cast<uint32>(size.height())) == true);
                REQUIRE(dock.Wait([&reader]() { return reader.Poll() == OffscreenReadStatus::Complete; }) == true);
                return reader.TakeImage();
            };
            const QImage clean = readBack(true);
            const QImage latest = readBack(false);
            SaveCapture(clean, stamp + QLatin1Char('-') + name + QStringLiteral("-slot-clean.png"));
            SaveCapture(latest, stamp + QLatin1Char('-') + name + QStringLiteral("-slot-latest.png"));
            ProbeLog(QStringLiteral("STATE %1 painted=%2 latest=%3 clean=%4 image=%5")
                         .arg(name)
                         .arg(viewport.GetPresentedGraphFrameSerial())
                         .arg(display.GetLatestSerial())
                         .arg(QString::fromLatin1(
                             QCryptographicHash::hash(QByteArrayView(clean.constBits(), clean.sizeInBytes()),
                                                      QCryptographicHash::Md5)
                                 .toHex()
                                 .left(6)))
                         .arg(QString::fromLatin1(
                             QCryptographicHash::hash(QByteArrayView(latest.constBits(), latest.sizeInBytes()),
                                                      QCryptographicHash::Md5)
                                 .toHex()
                                 .left(6))));
            SaveCapture(late, stamp + QLatin1Char('-') + name + QStringLiteral("-late.png"));
            QFile log(QDir(qEnvironmentVariable("LUDUS_FOLIAGE_CAPTURE")).filePath(QStringLiteral("probe.txt")));
            REQUIRE(log.open(QIODevice::Append) == true);
            log.write((stamp + QLatin1Char(' ') + text).toUtf8());
            return early;
        };
        ProbeLog(QStringLiteral("EDIT planted"));
        static_cast<void>(probe(QStringLiteral("0-planted")));
        for (int32 round = 0; round < 4; ++round)
        {
            ProbeLog(QStringLiteral("EDIT clear"));
            while (ReadSettings(workspace.Document(), dock.Key).Layers.isEmpty() == false)
            {
                ProbeLog(QStringLiteral("undo"));
                workspace.Undo();
            }
            REQUIRE(dock.Wait([&dock]() { return dock.GetShownBuild().PlacementCount == 0; }) == true);
            CHECK(CountChangedPixels(planted, probe(QStringLiteral("%1-cleared").arg(round + 1))) >=
                  MINIMUM_PLANT_PIXELS);
            ProbeLog(QStringLiteral("EDIT restore"));
            while (workspace.Document().Draft() != accepted)
            {
                ProbeLog(QStringLiteral("redo"));
                workspace.Redo();
            }
            REQUIRE(dock.Wait([&dock]() { return dock.GetShownBuild().PlacementCount > 0; }) == true);
            const QImage current = probe(QStringLiteral("%1-restored").arg(round + 1));
            if (round != 0)
            {
                CHECK(CountChangedPixels(restored, current) == 0);
            }
            restored = current;
        }
        workspace.StopPreview();
        renderer.SetPreviewSource(nullptr);
    }
}
#endif
} // namespace ludus::editor
