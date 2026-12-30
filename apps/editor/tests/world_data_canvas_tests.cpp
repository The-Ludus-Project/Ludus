#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/renderer_workspace.h"
#include "internal/world_data_document.h"
#include "internal/world_data_editor.h"
#include "internal/world_data_graph_host.h"
#include "internal/world_data_pages.h"
#include "internal/world_document_screens.h"
#include "internal/world_planar_screen.h"
#include "internal/world_strip.h"
#include "internal/world_workspace.h"
#include "planar_screen_fixture.h"
#include "world_data_fixture.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <catch2/catch_test_macros.hpp>

#include <functional>

#if defined(LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_SOURCE)
#    include "internal/preview_viewport.h"
#    include "internal/render_graph_preview.h"
#    include "internal/render_preview.h"
#    include "internal/world_virtual_detector.h"
#    include "virtual_detector_world.h"
#    include <ludus/foundation/math/scalar.hpp>
#    include <ludus/graphics/renderer/virtual_detector.hpp>

#    include <ludus/graphics/rhi/rhi.h>
#endif

// World Data from the graph canvas with Properties hidden (issue 4207).

namespace
{
using namespace ludus::editor;
using namespace ludus::editor::tests;
using ludus::foundation::int32;
using ludus::foundation::uint64;

constexpr int32 WORKSPACE_WIDTH = 1280;
constexpr int32 WORKSPACE_HEIGHT = 800;
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString RECORD_SOURCE = QStringLiteral("records.luslh");

/// What a context menu offered. The menu runs its own event loop, so assertions follow its close.
struct MenuObservation final
{
    QStringList Actions;
    QStringList Enabled;
    bool WasTriggered = false;
};

/// Open the canvas context menu of a node, or of the background when node is empty, then trigger one action.
MenuObservation UseCanvasMenu(RendererWorkspace& inoutWorkspace, const QString& node, const QString& trigger)
{
    MenuObservation observation;
    QTimer::singleShot(0, qApp, [&observation, trigger]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menuOrNull == nullptr)
        {
            return;
        }
        QAction* selectedOrNull = nullptr;
        for (QAction* action : menuOrNull->findChildren<QAction*>())
        {
            observation.Actions.append(action->objectName());
            if (action->isEnabled() == true)
            {
                observation.Enabled.append(action->objectName());
            }
            selectedOrNull = action->objectName() == trigger ? action : selectedOrNull;
        }
        menuOrNull->close();
        if (trigger.isEmpty() == false && selectedOrNull != nullptr)
        {
            observation.WasTriggered = true;
            selectedOrNull->trigger();
        }
    });
    RenderGraphCanvas& canvas = inoutWorkspace.GetCanvas();
    Q_EMIT canvas.ContextMenuRequested(node, canvas.mapToGlobal(canvas.rect().center()));
    return observation;
}

void HideProperties(RendererWorkspace& inoutWorkspace)
{
    QWidget* propertiesOrNull = inoutWorkspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
}
} // namespace

TEST_CASE("The graph canvas creates, maps and finds World Data with Properties hidden",
          "[editor][render-graph][world-data]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QDir(project.path()).canonicalPath();
    const QString package = QDir(root).filePath(QStringLiteral("graphs/room"));
    REQUIRE(QDir().mkpath(package) == true);
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    for (const QString& file : {ROOT_GRAPH, QStringLiteral("rasterize.lurender.json")})
    {
        REQUIRE(QFile::copy(source.filePath(file), QDir(package).filePath(file)) == true);
    }
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/world_records/records.luslh"),
                        QDir(package).filePath(RECORD_SOURCE)) == true);
    WorldDataTestWorld world;
    WorldDataDocument document;
    document.SetProject(root);
    RendererWorkspace workspace({});
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.SetWorldData(document);
    workspace.SetWorldDataWorld(&world.Data, QStringLiteral("room"), {});
    // Without a project graph the menu says what to open instead of failing later.
    CHECK(workspace.NewWorldData() == false);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    workspace.show();
    HideProperties(workspace);
    QApplication::processEvents();
    const MenuObservation background = UseCanvasMenu(workspace, {}, QStringLiteral("worldDataNewAction"));
    CHECK(background.Enabled.contains(QStringLiteral("worldDataNewAction")) == true);
    REQUIRE(background.WasTriggered == true);
    WorldDataEditor* editorOrNull = workspace.GetWorldDataEditorOrNull();
    REQUIRE(editorOrNull != nullptr);
    CHECK(editorOrNull->isVisible() == true);
    CHECK(editorOrNull->GetCandidate().Entry.Graph == QStringLiteral("graphs/room/main.lurender.json"));
    CHECK(editorOrNull->GetCandidate().Input.Name == QStringLiteral("Main/World_Data"));
    QComboBox* typesOrNull = editorOrNull->findChild<QComboBox*>(QStringLiteral("worldDataType"));
    REQUIRE(typesOrNull != nullptr);
    CHECK(typesOrNull->findText(QStringLiteral("KnifeEdgeData"), Qt::MatchContains) >= 0);
    editorOrNull->Cancel();

    // Applying an input adds one node to the graph in one graph Undo step.
    WorldDataGraphHost& host = *workspace.GetWorldDataHostOrNull();
    const QByteArray before = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    QString error;
    constexpr int32 CAPACITY = 4;
    const WorldDataInput edges
    {
        .Name = QStringLiteral("Main/edges"),
        .Source = RECORD_SOURCE,
        .Type = QStringLiteral("KnifeEdgeData"),
        .Capacity = CAPACITY,
    };
    const bool isApplied = host.ApplyInput(edges, error);
    INFO(error.toStdString());
    REQUIRE(isApplied == true);
    CHECK(host.ListInputs() == QList<WorldDataInput>{edges});
    CHECK(host.MakeInputName(QStringLiteral("edges")) == QStringLiteral("Main/edges_2"));
    const QByteArray after = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    REQUIRE(workspace.GetDocument().Undo() == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == before);
    REQUIRE(workspace.GetDocument().Redo() == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == after);

    // The node's own menu maps it, then edits the declaration and finds its sources.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("edges")) == true);
    const MenuObservation unmapped =
        UseCanvasMenu(workspace, QStringLiteral("edges"), QStringLiteral("worldDataMap:Main/edges"));
    REQUIRE(unmapped.WasTriggered == true);
    CHECK(editorOrNull->GetCandidate().Input == edges);
    editorOrNull->Cancel();
    WorldDataProject declared;
    declared.Entries = {MakeSurfaceEntry()};
    REQUIRE(document.Edit(declared, "Add World Data", error) == true);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("edges")) == true);
    const MenuObservation mapped =
        UseCanvasMenu(workspace, QStringLiteral("edges"), QStringLiteral("worldDataEdit:edges"));
    CHECK(mapped.Actions.contains(QStringLiteral("worldDataMap:Main/edges")) == false);
    CHECK(mapped.Actions.contains(QStringLiteral("worldDataLocate:Main/edges")) == true);
    REQUIRE(mapped.WasTriggered == true);
    CHECK(editorOrNull->GetEntry() == QStringLiteral("edges"));

    // Another node kind offers no World Data action.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("color")) == true);
    const MenuObservation other = UseCanvasMenu(workspace, QStringLiteral("color"), {});
    REQUIRE(other.Actions.isEmpty() == false);
    for (const QString& action : other.Actions)
    {
        CHECK(action.startsWith(QStringLiteral("worldData")) == false);
    }
}

#if defined(LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_SOURCE)
namespace
{
namespace rhi = ludus::graphics::rhi;

constexpr int32 BUILD_WAIT_MILLISECONDS = 180000;
constexpr int32 DRAW_WAIT_MILLISECONDS = 30000;
constexpr int32 COLUMN_PIXELS = 2;

/// Save a widget for the documentation when the screenshot directory is set.
void Capture(QWidget& inoutWidget, const QString& name)
{
    const QString directory = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
    if (directory.isEmpty() == false)
    {
        QApplication::processEvents();
        REQUIRE(inoutWidget.grab().save(QDir(directory).filePath(name)) == true);
    }
}

struct CanvasDevice final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    bool IsAvailable = false;

    CanvasDevice()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo failure;
        IsAvailable = rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, Device, Surface, &failure) ==
                      rhi::DeviceStatus::Ready;
    }
    ~CanvasDevice()
    {
        if (IsAvailable == true)
        {
            static_cast<void>(rhi::DestroyDevice(Device));
        }
        rhi::Shutdown();
    }
    CanvasDevice(const CanvasDevice&) = delete;
    CanvasDevice& operator=(const CanvasDevice&) = delete;
};

/// One triangle, because the compute pass needs a scene that packs for its queries.
RenderGraphExtraction MakeTriangleExtraction(uint64 revision, uint64 contentRevision)
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("world-data-canvas");
    PreviewMesh mesh;
    mesh.Id = QStringLiteral("triangle");
    mesh.Positions = {{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}};
    mesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    mesh.Indices = {0, 1, 2};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("object");
    object.Mesh = 0;
    object.Tint = {1, 0, 0, 1};
    scene.Objects.append(object);
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, revision, extraction, error) == true);
    extraction.View.OrthographicCamera = true;
    extraction.ContentRevision = contentRevision;
    return extraction;
}

void CopyFiles(const QString& from, const QString& to)
{
    REQUIRE(QDir().mkpath(to) == true);
    const QDir source(from);
    for (const QString& file : source.entryList(QDir::Files))
    {
        REQUIRE(QFile::copy(source.filePath(file), QDir(to).filePath(file)) == true);
    }
}

/// Copy the chosen edge graph and the shader helper that builds it.
/// @return The graph package.
QString CopyEdgeGraph(const QString& root, const QString& suffix = {})
{
    const QString package = QDir(root).filePath(QStringLiteral("graphs/room"));
    const QString source = QStringLiteral(LUDUS_EDITOR_EXTERNAL_INPUT_GRAPH_SOURCE) + suffix;
    CopyFiles(source, package);
    CopyFiles(QDir(source).filePath(QStringLiteral("main_shaders")),
              QDir(package).filePath(QStringLiteral("main_shaders")));
    CopyFiles(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                  .filePath(QStringLiteral("helper")),
              QDir(root).filePath(QStringLiteral("shader-helper")));
    return package;
}

#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// Let the graph's rays intersect screens, which the triangle-only fixture does not declare.
void AddAnalyticQueries(const QString& package)
{
    QFile file(QDir(package).filePath(QStringLiteral("main.lushader.json")));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QJsonObject manifest = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques[index].toObject();
        QJsonObject scene = technique.value(QStringLiteral("scene_interface")).toObject();
        if (scene.isEmpty() == false)
        {
            scene.insert(QStringLiteral("scene_query_providers"),
                         QJsonArray{QStringLiteral("TriangleBvh"), QStringLiteral("Analytic")});
            technique.insert(QStringLiteral("scene_interface"), scene);
            techniques[index] = technique;
        }
    }
    manifest.insert(QStringLiteral("techniques"), techniques);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(QJsonDocument(manifest).toJson()) > 0);
}
#    endif

void SetBuildTools(RendererWorkspace& inoutWorkspace, const QString& root)
{
    RenderGraphBuildSettings settings = inoutWorkspace.GetBuildSettings();
    settings.ShouldOverrideTools = true;
    settings.WorkerSocket.clear();
    settings.Tools.Helper = QDir(root).filePath(QStringLiteral("shader-helper"));
    settings.Tools.Compiler = QStringLiteral(LUDUS_EDITOR_TEST_SLANG);
#    if defined(LUDUS_EDITOR_TEST_LUSLC)
    // CTest names this tree's luslc. The macOS sanitizer job runs the native cases directly, without it.
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        qputenv("LUDUS_LUSLC", QByteArrayLiteral(LUDUS_EDITOR_TEST_LUSLC));
    }
#    endif
#    if defined(Q_OS_MACOS)
    settings.Tools.SpirvCross = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_CROSS);
#    else
    settings.Tools.Validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
#    endif
    inoutWorkspace.SetBuildSettings(settings);
}

const QString KNIFE_TAG = QStringLiteral("Optics.KnifeEdge");
constexpr int32 KNIFE_COLUMNS = 65;
constexpr int32 KNIFE_ROWS = 33;
constexpr ludus::foundation::float64 HALF_WIDTH = 0.025;
/// Long enough for several uploads and draws, to show that an image is held.
constexpr int32 HELD_MILLISECONDS = 300;

const QString SCREEN_TAG = QStringLiteral("DiffractionGeometry");
const QString SCREEN_INPUT = QStringLiteral("VirtualDetector/diffractionEdges");

QString PrepareKnife(WorldDataTestWorld& inoutWorld, const QString& tag)
{
    QString error;
    WorldDocument& document = inoutWorld.Document;
    REQUIRE(document.RemoveEntities({inoutWorld.Right}, error) == true);
    REQUIRE(document.AddProjectTag(tag, error) == true);
    REQUIRE(document.Attach(inoutWorld.Left, error, tag) == true);
    const QString transform = QStringLiteral("transform");
    inoutWorld.SetProperty(inoutWorld.Left, transform, QStringLiteral("x"), 0);
    const QString light = inoutWorld.Create(QStringLiteral("Point Light"), 0);
    inoutWorld.SetProperty(light, transform, QStringLiteral("y"), 0);
    inoutWorld.SetProperty(light, transform, QStringLiteral("z"), 0.5);
    const QString sensor = inoutWorld.Create(QStringLiteral("Virtual Detector"), 0);
    inoutWorld.SetProperty(sensor, transform, QStringLiteral("z"), -1);
    REQUIRE(EditComponent(document,
                          sensor,
                          GetVirtualDetectorComponentId(),
                          {{QStringLiteral("columns"), KNIFE_COLUMNS},
                           {QStringLiteral("rows"), KNIFE_ROWS},
                           {QStringLiteral("width"), 0.8},
                           {QStringLiteral("height"), 0.8},
                           {QStringLiteral("footprint"), 1},
                           {QStringLiteral("wavelength"), 0.005}},
                          error) == true);
    return sensor;
}

RenderGraphExtraction ExtractDetectorScene(const RenderScene& scene, uint64 revision)
{
    RenderGraphExtraction extraction;
    QString error;
    REQUIRE(MakeRenderGraphExtraction(scene, {}, revision, extraction, error) == true);
    extraction.ContentRevision = revision;
    extraction.View.OrthographicCamera = true;
    return extraction;
}

void MapScreen(WorldDataEditor& inoutEditor)
{
    const auto choose = [&](const QString& name, const QString& value) {
        QComboBox* boxOrNull = inoutEditor.findChild<QComboBox*>(name);
        REQUIRE(boxOrNull != nullptr);
        REQUIRE(QTest::qWaitFor([&]() { return boxOrNull->findText(value, Qt::MatchContains) >= 0; }) == true);
        const int32 index = boxOrNull->findText(value, Qt::MatchContains);
        boxOrNull->setCurrentIndex(index);
        Q_EMIT boxOrNull->activated(index);
    };
    choose(QStringLiteral("worldDataOperation"), QStringLiteral("Evaluated Geometry · Enumerate Boundaries"));
    // Changing space commits the current element limit. Wait for the operation's controls to populate first.
    QComboBox* fieldsOrNull = inoutEditor.findChild<QComboBox*>(QStringLiteral("worldDataPredicateField"));
    REQUIRE(fieldsOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return fieldsOrNull->findData(QStringLiteral("Domain")) >= 0; }) == true);
    choose(QStringLiteral("worldDataSpace"), QStringLiteral("World"));
    choose(QStringLiteral("worldDataPredicateField"), QStringLiteral("Domain"));
    QLineEdit* valueOrNull = inoutEditor.findChild<QLineEdit*>(QStringLiteral("worldDataPredicateValue"));
    REQUIRE(valueOrNull != nullptr);
    valueOrNull->setText(QStringLiteral("1"));
    QTest::keyClick(valueOrNull, Qt::Key_Return);
    REQUIRE(inoutEditor.GetCandidate().Entry.Extraction.Predicates.size() == 1);
}

void CheckScreenRows(WorldDataEditor& inoutEditor)
{
    QLabel* countsOrNull = inoutEditor.findChild<QLabel*>(QStringLiteral("worldDataRecordCounts"));
    REQUIRE(countsOrNull != nullptr);
    const bool hasRows =
        QTest::qWaitFor([&]() { return countsOrNull->text().contains(QStringLiteral("Active records 4")); });
    INFO(countsOrNull->text().toStdString());
    REQUIRE(hasRows == true);
    CHECK(countsOrNull->text().contains(QStringLiteral("Matched sources 1")) == true);
    CHECK(countsOrNull->text().contains(QStringLiteral("Extracted elements 4")) == true);
    CHECK(countsOrNull->text().contains(QStringLiteral("Capacity 8")) == true);
    QTabWidget* tabsOrNull = inoutEditor.findChild<QTabWidget*>(QStringLiteral("worldDataTabs"));
    REQUIRE(tabsOrNull != nullptr);
    for (int32 index = 0; index < tabsOrNull->count(); ++index)
    {
        if (tabsOrNull->tabText(index) == QStringLiteral("Mapping"))
        {
            tabsOrNull->setCurrentIndex(index);
        }
    }
    QTreeWidget* recordsOrNull = inoutEditor.findChild<QTreeWidget*>(QStringLiteral("worldDataRecords"));
    REQUIRE(recordsOrNull != nullptr);
    REQUIRE(recordsOrNull->topLevelItemCount() == 4);
    recordsOrNull->setMinimumHeight(6 * recordsOrNull->sizeHintForRow(0));
    Capture(inoutEditor, QStringLiteral("slit-boundaries.png"));
}

struct DetectorExperiment final
{
    WorldDataTestWorld& World;
    const QString& Sensor;
    WorldDataDocument& Document;
    WorldDataEditor& Editor;
    RenderGraphPreview& Preview;
    const RenderScene& Scene;
    uint64& Revision;

    template <typename Measure>
    void CheckScreen(const Measure& measure, const DetectorMeasurement& graph)
    {
        namespace renderer = ludus::graphics::renderer;
        QString error;
        const uint64 generation = Preview.GetPresentedGeneration();
        const renderer::VirtualDetectorCell full = measure(4, false);
        REQUIRE(full.IsDirectVisible == false);
        CHECK(full.RelativePower > 0);
        const DetectorMeasurement original = graph;
        const QString directory = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
        if (directory.isEmpty() == false)
        {
            REQUIRE(Preview.GetImage().save(QDir(directory).filePath(QStringLiteral("slit-viewport.png"))) == true);
        }

        const WorldDataProject mapping = Document.GetDraft();
        REQUIRE(mapping.Entries.size() == 1);
        const WorldDataEntry& entry = mapping.Entries.first();
        CHECK(entry.Selection.Tag == SCREEN_TAG);
        CHECK(entry.Input == SCREEN_INPUT);
        CHECK(entry.Extraction.Operation == QStringLiteral("Enumerate Boundaries"));
        CHECK(entry.Extraction.Space == ludus::runtime::world_data::WorldElementSpace::World);
        REQUIRE(entry.Extraction.Predicates.size() == 1);
        CHECK(entry.Extraction.Predicates.first().Field == QStringLiteral("Domain"));
        CHECK(entry.Extraction.Predicates.first().Value == 1);
        REQUIRE(Document.Save() == true);
        QFile worldFile(QDir(Document.GetProjectRoot()).filePath(QStringLiteral("slits.world.json")));
        REQUIRE(worldFile.open(QIODevice::WriteOnly) == true);
        const QByteArray saved = World.Document.Encode();
        REQUIRE(worldFile.write(saved) == saved.size());
        worldFile.close();
        World.Document.AcknowledgeSave();
        WorldDataProject partial = mapping;
        partial.Entries.first().Extraction.Predicates.append(
        {
            .Field = QStringLiteral("BoundaryId"),
            .Comparison = ludus::runtime::world_data::WorldElementComparison::NotEqual,
            .Value = 1,
        });
        REQUIRE(Document.Edit(partial, "Omit the left inner boundary", error) == true);
        const renderer::VirtualDetectorCell three = measure(3, true);
        CHECK(three.RelativePower != full.RelativePower);
        REQUIRE(Document.Undo() == true);
        REQUIRE(World.Document.Detach(World.Left, error, SCREEN_TAG) == true);
        const renderer::VirtualDetectorCell direct = measure(0, true);
        CHECK(direct.RelativePower == 0);
        for (qsizetype index = 0; index < graph.Cells.size(); ++index)
        {
            CHECK(graph.Cells.at(index).IsDirectVisible == original.Cells.at(index).IsDirectVisible);
        }
        REQUIRE(World.Document.Undo() == true);
        World.SetProperty(World.Left, GetAnalyticSurfaceComponentId(), WORLD_PLANAR_SCREEN, MakeSlitConstruction(0.24));
        const renderer::VirtualDetectorCell moved = measure(4, false);
        CHECK(moved.RelativePower != full.RelativePower);
        REQUIRE(World.Document.Undo() == true);
        static_cast<void>(measure(4, false));
        RequireEqualCells(original, graph);
        REQUIRE(Document.Reload() == true);
        REQUIRE(Document.GetDraft().Entries == mapping.Entries);
        REQUIRE(worldFile.open(QIODevice::ReadOnly) == true);
        REQUIRE(World.Document.Load(worldFile.readAll(), error) == true);
        static_cast<void>(measure(4, false));
        RequireEqualCells(original, graph);
        CHECK(Preview.GetPresentedGeneration() == generation);
    }

    template <typename FollowWorld, typename Extract, typename WaitFor>
    void Run(const FollowWorld& followWorld, const Extract& extract, const WaitFor& waitFor, bool isScreen)
    {
        namespace renderer = ludus::graphics::renderer;
        const auto getState = [&]() {
            return Preview.GetWorldDataState(isScreen == true ? SCREEN_INPUT : QStringLiteral("Main/edges"));
        };
        DetectorMeasurement graph;
        QString error;
        const auto measure = [&](int32 count, bool hasOmittedEdges) {
            followWorld();
            const uint64 requested = ++Revision;
            extract();
            waitFor(
                [&]() {
                    return getState().IsAdmitted == true && getState().ActiveCount == count &&
                           Preview.GetPresentedRevision() >= requested && Preview.GetPresentedRevision() == Revision;
                },
                DRAW_WAIT_MILLISECONDS);
            QSignalSpy read(&Preview, &RenderGraphPreview::DetectorRead);
            bool isOrdered = false;
            waitFor(
                [&]() {
                    isOrdered = isOrdered == true ||
                                Preview.RequestDetector(Scene.Identity, error) == RenderGraphDetectorRequest::Ordered;
                    return isOrdered;
                },
                DRAW_WAIT_MILLISECONDS);
            waitFor([&]() { return read.isEmpty() == false; }, DRAW_WAIT_MILLISECONDS);
            const QByteArray records = read.first().first().toByteArray();
            const DetectorMeasurement cpu = Measure(Scene);
            const QString problem = DecodeGraphDetector(records, cpu, graph);
            INFO(problem.toStdString());
            REQUIRE(problem.isEmpty() == true);
            CHECK(graph.SourceGeneration == Revision);
            constexpr qsizetype CENTER = KNIFE_COLUMNS * KNIFE_ROWS / 2;
            const renderer::VirtualDetectorCell& center = graph.Cells.at(CENTER);
            REQUIRE(center.Status == renderer::VirtualDetectorStatus::Measured);
            REQUIRE(center.HasOmittedEdges == hasOmittedEdges);
            if (hasOmittedEdges == false)
            {
                const DetectorDifference difference = CompareDetectors(cpu, graph);
                CHECK(difference.StatusChanges == 0);
                CHECK(difference.Compared == KNIFE_COLUMNS * KNIFE_ROWS);
                CHECK(difference.LargestDistance < 0.000001);
                CHECK(difference.LargestField < 0.0015);
                CHECK(difference.LargestPower < 0.004);
            }
            return center;
        };
        if (isScreen == true)
        {
            CheckScreen(measure, graph);
            return;
        }
        const renderer::VirtualDetectorCell knife = measure(1, false);
        CHECK(ludus::foundation::math::Abs(knife.RelativePower - 0.25) < 0.004);
        const uint64 initialVersion = getState().Version;
        static_cast<void>(measure(1, false));
        CHECK(getState().Version == initialVersion);
        REQUIRE(World.Document.SetTransformParent({World.Left}, World.Hinge, error) == true);
        Preview.SetPaused(true);
        const uint64 paused = Preview.GetPresentedRevision();
        World.RotateHinge(90);
        followWorld();
        ++Revision;
        extract();
        QApplication::processEvents();
        Preview.Tick();
        CHECK(Preview.GetPresentedRevision() == paused);
        CHECK(getState().Version == initialVersion);
        Preview.SetPaused(false);
        static_cast<void>(measure(1, false));
        CHECK(getState().Version > initialVersion);
        World.SetProperty(Sensor, QStringLiteral("transform"), QStringLiteral("y"), HALF_WIDTH);
        static_cast<void>(measure(1, false));
        REQUIRE(World.Document.Undo() == true);
        World.RotateHinge(0);
        World.SetProperty(World.Left, QStringLiteral("transform"), QStringLiteral("x"), -HALF_WIDTH);
        World.SetProperty(World.Left, GetAnalyticSurfaceComponentId(), QStringLiteral("flipCoveredSide"), true);
        static_cast<void>(measure(1, false));
        SequentialEntropy sequence;
        sequence.NextByte = 150;
        REQUIRE(World.Document.DuplicateEntity(MakeSequentialEntropySource(sequence), error, World.Left, World.Right) ==
                true);
        REQUIRE(World.Document.Undo() == true);
        REQUIRE(World.Document.Redo() == true);
        World.SetProperty(World.Right, QStringLiteral("transform"), QStringLiteral("x"), HALF_WIDTH);
        World.SetProperty(World.Right, GetAnalyticSurfaceComponentId(), QStringLiteral("flipCoveredSide"), false);
        const renderer::VirtualDetectorCell slit = measure(2, false);
        REQUIRE(slit.IsDirectVisible == true);
        REQUIRE(Document.Save() == true);
        REQUIRE(Document.Reload() == true);
        const QByteArray saved = World.Document.Encode();
        REQUIRE(World.Document.Load(saved, error) == true);
        const renderer::VirtualDetectorCell reopened = measure(2, false);
        CHECK(reopened.RelativePower == slit.RelativePower);
        QTabWidget* tabsOrNull = Editor.findChild<QTabWidget*>(QStringLiteral("worldDataTabs"));
        REQUIRE(tabsOrNull != nullptr);
        for (int32 index = 0; index < tabsOrNull->count(); ++index)
        {
            if (tabsOrNull->tabText(index) == QStringLiteral("Mapping"))
            {
                tabsOrNull->setCurrentIndex(index);
            }
        }
        Capture(Editor, QStringLiteral("moving-knife.png"));
        const QString directory = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
        if (directory.isEmpty() == false)
        {
            QFile file(QDir(directory).filePath(QStringLiteral("slit.ludetector")));
            REQUIRE(file.open(QIODevice::WriteOnly) == true);
            const QByteArray measurement = EncodeDetectorMeasurement(graph);
            REQUIRE(file.write(measurement) == measurement.size());
            REQUIRE(Preview.GetImage().save(QDir(directory).filePath(QStringLiteral("slit-power.png"))) == true);
        }
        CAPTURE(slit.Field.Real, slit.Field.Imaginary, slit.RelativePower, graph.SourceGeneration);
        REQUIRE(World.Document.Detach(World.Right, error, KNIFE_TAG) == true);
        const renderer::VirtualDetectorCell partial = measure(1, true);
        CHECK(partial.IsDirectVisible == slit.IsDirectVisible);
        CHECK(partial.RelativePower != slit.RelativePower);
        // Clear only the predicate. The untagged screen is already present in the visibility scene.
        QComboBox* tagOrNull = Editor.findChild<QComboBox*>(QStringLiteral("worldDataTag"));
        REQUIRE(tagOrNull != nullptr);
        tagOrNull->setCurrentIndex(0);
        Q_EMIT tagOrNull->activated(0);
        REQUIRE(Editor.Apply() == true);
        const renderer::VirtualDetectorCell all = measure(2, false);
        CHECK(all.RelativePower == slit.RelativePower);
        REQUIRE(Document.Undo() == true);
        const renderer::VirtualDetectorCell tagged = measure(1, true);
        CHECK(tagged.RelativePower == partial.RelativePower);
        REQUIRE(World.Document.Detach(World.Left, error, KNIFE_TAG) == true);
        const renderer::VirtualDetectorCell direct = measure(0, true);
        CHECK(direct.RelativePower == 1);
        REQUIRE(World.Document.Undo() == true);
        REQUIRE(World.Document.Undo() == true);
        const renderer::VirtualDetectorCell restored = measure(2, false);
        CHECK(restored.RelativePower == slit.RelativePower);
    }
};

enum class CanvasGraph : ludus::foundation::uint8
{
    Directions,
    Knife,
    Slits,
};

void ExerciseCanvas(CanvasGraph kind)
{
    const bool isScreen = kind == CanvasGraph::Slits;
    const bool isDetector = kind != CanvasGraph::Directions;
    const QString input = isScreen == true ? SCREEN_INPUT : QStringLiteral("Main/edges");
    const QString tag = isScreen == true ? SCREEN_TAG : KNIFE_TAG;
    CanvasDevice device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:portable-raster] No raster device for the graph preview.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QDir(project.path()).canonicalPath();
    const QString package = CopyEdgeGraph(root,
                                          isScreen == true     ? QStringLiteral("-slits")
                                          : isDetector == true ? QStringLiteral("-knife")
                                                               : QString());

    WorldDataTestWorld world(isScreen == true     ? QStringLiteral("Analytic Planar Mask")
                             : isDetector == true ? QStringLiteral("Analytic Half-Plane")
                                                  : QStringLiteral("Cube"));
    const QString sensor = isDetector == true ? PrepareKnife(world, tag) : QString();
    WorldDocumentScreens screens(world.Data);
    if (isScreen == true)
    {
        QString error;
        REQUIRE(world.Document.RenameEntity(world.Left, error, QStringLiteral("Screen")) == true);
        world.SetProperty(world.Left, GetAnalyticSurfaceComponentId(), WORLD_PLANAR_SCREEN, MakeSlitConstruction());
    }
    WorldDataDocument document;
    document.SetProject(root);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.SetWorldData(document);
    if (isScreen == true)
    {
        REQUIRE(workspace.GetWorldDataHostOrNull() != nullptr);
        screens.RegisterProviders(*workspace.GetWorldDataHostOrNull());
    }
    const auto followWorld = [&]() { workspace.SetWorldDataWorld(&world.Data, QStringLiteral("room"), {}); };
    followWorld();
    workspace.SetProject(root, 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    SetBuildTools(workspace, root);
    workspace.show();
    HideProperties(workspace);
    QApplication::processEvents();

    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    RenderPreview camera;
    constexpr int32 VIEW_SIZE = 512;
    if (isScreen == true)
    {
        const QString configuration = QStringLiteral("Default");
        const QString from = QStringLiteral("diffractionEdges.buffer");
        const QString to = QStringLiteral("measure.diffractionEdges");
        RenderGraphDocument& graph = workspace.GetDocument();
        REQUIRE(graph.Disconnect(ROOT_GRAPH, configuration, from, to) == RenderGraphDocumentStatus::Ok);
        REQUIRE(graph.Connect(ROOT_GRAPH, configuration, from, to) == RenderGraphDocumentStatus::Ok);
        QStringList files;
        REQUIRE(graph.Save(files) == RenderGraphDocumentStatus::Ok);
        preview.SetReferenceSize(QSize(VIEW_SIZE, VIEW_SIZE));
        // The inspection camera looks along -Z from between the screen and the detector.
        constexpr ludus::foundation::float32 CAMERA_Z_WORLD = -0.1F;
        ShowScene(camera, LoadScene(world.Document), CAMERA_Z_WORLD);
    }
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    uint64 revision = 1;
    uint64 contentRevision = 1;
    RenderScene scene;
    const auto extract = [&]() {
        if (isDetector == true)
        {
            scene = LoadScene(world.Document);
            RenderGraphExtraction extraction = ExtractDetectorScene(scene, revision);
            if (isScreen == true)
            {
                QString error;
                REQUIRE(camera.DescribeConventionalView(VIEW_SIZE, VIEW_SIZE, extraction.View, error) == true);
            }
            preview.SetExtraction(extraction);
        }
        else
        {
            preview.SetExtraction(MakeTriangleExtraction(revision, contentRevision));
        }
    };
    extract();
    // The World viewport offers a new view for new records; this test has no World viewport.
    QObject::connect(&preview, &RenderGraphPreview::WorldDataReady, &workspace, [&]() {
        ++revision;
        extract();
    });
    const auto waitFor = [&](const auto& isReady, int32 timeout) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < timeout)
        {
            QTest::qWait(1);
            preview.Tick();
        }
        INFO(preview.GetStatus().toStdString());
        INFO(preview.GetDisplayStatus().toStdString());
        INFO(preview.GetWorldDataState(input).Problem.toStdString());
        REQUIRE(isReady() == true);
    };
    // Long enough to draw whatever is not held.
    const auto settle = [&]() {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < HELD_MILLISECONDS)
        {
            QTest::qWait(1);
            preview.Tick();
        }
    };
    std::function<void()> observeFrame;
    const auto build = [&]() {
        QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
        const uint64 generation = preview.GetPresentedGeneration();
        REQUIRE(workspace.BuildAndPreview() == true);
        REQUIRE((finished.isEmpty() == false || finished.wait(BUILD_WAIT_MILLISECONDS) == true));
        INFO(workspace.GetLastResult().Message.toStdString());
        REQUIRE(workspace.GetLastResult().IsSuccessful == true);
        waitFor(
            [&]() {
                if (observeFrame != nullptr)
                {
                    observeFrame();
                }
                return preview.GetPresentedGeneration() > generation;
            },
            DRAW_WAIT_MILLISECONDS);
    };
    const auto getColumn = [&](int32 column) { return preview.GetImage().pixelColor(column * COLUMN_PIXELS, 0); };
    build();
    if (isDetector == false)
    {
        CHECK(getColumn(0) == QColor(Qt::black));
    }
    else
    {
        const QColor missing =
            isScreen == true ? preview.GetImage().pixelColor(preview.GetImage().rect().center()) : getColumn(0);
        CHECK(missing.red() > missing.green());
        CHECK(missing.blue() > missing.green());
    }

    // Map from the input's own node menu.
    const QString node = input.section(QLatin1Char('/'), 1);
    const QString configuration = isScreen == true     ? QStringLiteral("Default")
                                  : isDetector == true ? QStringLiteral("Knife")
                                                       : QStringLiteral("Directions");
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, configuration, node) == true);
    REQUIRE(UseCanvasMenu(workspace, node, QStringLiteral("worldDataMap:") + input).WasTriggered == true);
    WorldDataEditor& editor = *workspace.GetWorldDataEditorOrNull();
    QComboBox* componentOrNull = editor.findChild<QComboBox*>(QStringLiteral("worldDataComponent"));
    REQUIRE(componentOrNull != nullptr);
    componentOrNull->setCurrentIndex(componentOrNull->findText(isDetector == true ? QStringLiteral("Analytic Surface")
                                                                                  : QStringLiteral("Renderable")));
    Q_EMIT componentOrNull->activated(componentOrNull->currentIndex());
    if (isDetector == true)
    {
        const auto select = [&](const QString& name, const QString& value) {
            QComboBox* boxOrNull = editor.findChild<QComboBox*>(name);
            REQUIRE(boxOrNull != nullptr);
            // A component change repopulates its kind choices after the activation event returns.
            REQUIRE(QTest::qWaitFor([&]() { return boxOrNull->findData(value) >= 0; }) == true);
            const int32 index = boxOrNull->findData(value);
            boxOrNull->setCurrentIndex(index);
            Q_EMIT boxOrNull->activated(index);
        };
        select(QStringLiteral("worldDataTag"), tag);
        if (isScreen == true)
        {
            MapScreen(editor);
        }
        else
        {
            select(QStringLiteral("worldDataKind"), QStringLiteral("halfPlane"));
        }
        QComboBox* enabledOrNull = editor.findChild<QComboBox*>(QStringLiteral("worldDataEnabled"));
        REQUIRE(enabledOrNull != nullptr);
        enabledOrNull->setCurrentIndex(1);
        Q_EMIT enabledOrNull->activated(1);
    }
    WorldDataFieldTree* fieldsOrNull = editor.findChild<WorldDataFieldTree*>();
    REQUIRE(fieldsOrNull != nullptr);
    const bool isReflected =
        QTest::qWaitFor([&]() { return fieldsOrNull->topLevelItemCount() == 3; }, BUILD_WAIT_MILLISECONDS);
    INFO(editor.findChild<QLabel*>(QStringLiteral("worldDataProblem"))->text().toStdString());
    REQUIRE(isReflected == true);
    if (isScreen == true)
    {
        DropSource(*fieldsOrNull, QStringLiteral("OriginWorld"), QStringLiteral("element.Origin"));
        DropSource(*fieldsOrNull, QStringLiteral("DirectionWorld"), QStringLiteral("element.Direction"));
        DropSource(*fieldsOrNull, QStringLiteral("CoveredDirectionWorld"), QStringLiteral("element.CoveredDirection"));
        CheckScreenRows(editor);
    }
    else
    {
        DropSource(*fieldsOrNull, QStringLiteral("OriginWorld"), QStringLiteral("pose.position"));
        DropSource(*fieldsOrNull, QStringLiteral("DirectionWorld"), QStringLiteral("pose.axis-y"));
        DropSource(*fieldsOrNull,
                   QStringLiteral("CoveredDirectionWorld"),
                   isDetector == true ? QStringLiteral("analyticSurface.coveredDirectionWorld")
                                      : QStringLiteral("pose.axis-x"));
    }
    const bool isApplied = editor.Apply();
    INFO(editor.findChild<QLabel*>(QStringLiteral("worldDataProblem"))->text().toStdString());
    REQUIRE(isApplied == true);
    const auto getState = [&]() { return preview.GetWorldDataState(input); };
    if (isDetector == true)
    {
        DetectorExperiment{world, sensor, document, editor, preview, scene, revision}.Run(followWorld,
                                                                                          extract,
                                                                                          waitFor,
                                                                                          isScreen);
        preview.Detach();
        return;
    }
    waitFor([&]() { return getState().IsAdmitted == true && getState().ActiveCount == 2; }, DRAW_WAIT_MILLISECONDS);
    const QColor upright = getColumn(0);
    CHECK(upright.green() > upright.red());
    CHECK(getColumn(1) == upright);
    CHECK(getColumn(2) == QColor(Qt::black));
    CHECK(getState().UploadBytes > 0);
    Capture(workspace, QStringLiteral("world-data-canvas.png"));

    // A parent's rotation moves the record of its child only.
    QString error;
    REQUIRE(world.Document.SetTransformParent({world.Left}, world.Hinge, error) == true);
    constexpr double QUARTER_TURN = 90;
    world.RotateHinge(QUARTER_TURN);
    followWorld();
    waitFor([&]() { return getColumn(0) != upright; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getColumn(1) == upright);

    // Every image of a changed World shows its own records, although their upload takes longer than the scene.
    const auto changeWorld = [&]() {
        followWorld();
        QApplication::processEvents();
        ++contentRevision;
        ++revision;
        extract();
        return revision;
    };
    world.RotateHinge(0);
    const uint64 changedRevision = changeWorld();
    bool hasMismatch = false;
    waitFor(
        [&]() {
            const bool isChanged = preview.GetPresentedRevision() >= changedRevision;
            hasMismatch = hasMismatch == true || (isChanged == true && getColumn(0) != upright);
            return isChanged;
        },
        DRAW_WAIT_MILLISECONDS);
    CHECK(hasMismatch == false);

    // A debugger step keeps the World and the records it started with. Both edits follow it together.
    const QImage beforeStep = preview.GetImage();
    preview.SetPaused(true);
    REQUIRE(preview.Step() == true);
    world.RotateHinge(QUARTER_TURN);
    const uint64 parkedRevision = changeWorld();
    waitFor([&]() { return preview.IsStepping() == false; }, DRAW_WAIT_MILLISECONDS);
    CHECK(preview.GetPresentedRevision() < parkedRevision);
    CHECK(preview.GetImage() == beforeStep);
    preview.SetPaused(false);
    waitFor([&]() { return preview.GetPresentedRevision() >= parkedRevision; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getColumn(0) != upright);
    CHECK(getColumn(1) == upright);

    // A graph edit that changes the capacity keeps the drawn records until the graph is built again.
    const QImage drawn = preview.GetImage();
    WorldDataGraphHost& host = *workspace.GetWorldDataHostOrNull();
    WorldDataInput larger = host.ListInputs().first();
    larger.Capacity *= 2;
    REQUIRE(host.ApplyInput(larger, error) == true);
    waitFor([&]() { return getState().ShouldBuild == true; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getState().Problem.contains(QStringLiteral("capacity")) == true);
    CHECK(getState().IsAdmitted == true);
    CHECK(preview.GetImage() == drawn);
    // Another view of the same World still draws. A changed World waits with its records for that build.
    const uint64 viewRevision = ++revision;
    extract();
    waitFor([&]() { return preview.GetPresentedRevision() >= viewRevision; }, DRAW_WAIT_MILLISECONDS);
    CHECK(preview.GetImage() == drawn);
    world.RotateHinge(0);
    const uint64 refusedRevision = changeWorld();
    settle();
    CHECK(preview.GetPresentedRevision() < refusedRevision);
    CHECK(preview.GetImage() == drawn);
    // The drawn graph never shows the changed World with the records that it can still read.
    const uint64 refusingGeneration = preview.GetPresentedGeneration();
    bool isHeld = true;
    observeFrame = [&]() {
        isHeld = isHeld == true && (preview.GetPresentedGeneration() != refusingGeneration ||
                                    preview.GetPresentedRevision() < refusedRevision);
    };
    build();
    observeFrame = nullptr;
    CHECK(isHeld == true);
    waitFor([&]() { return getState().ShouldBuild == false && getState().ActiveCount == 2; }, DRAW_WAIT_MILLISECONDS);
    CHECK(preview.GetPresentedRevision() >= refusedRevision);
    CHECK(getColumn(0) == upright);

    // A World without valid records keeps the last complete image until its records are valid again.
    const QImage complete = preview.GetImage();
    WorldDataProject broken = document.GetDraft();
    broken.Entries.first().Selection.Capacity = 1;
    REQUIRE(document.Edit(broken, "Lower World Data capacity", error) == true);
    world.RotateHinge(QUARTER_TURN);
    const uint64 failedRevision = changeWorld();
    settle();
    CHECK(preview.GetPresentedRevision() < failedRevision);
    CHECK(preview.GetImage() == complete);
    REQUIRE(document.Undo() == true);
    waitFor([&]() { return preview.GetPresentedRevision() >= failedRevision; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getColumn(0) != upright);

    // Without its last member the input reads an empty set, and nothing is painted.
    REQUIRE(world.Document.RemoveEntities({world.Left, world.Right}, error) == true);
    followWorld();
    waitFor([&]() { return getState().ActiveCount == 0; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getColumn(0) == QColor(Qt::black));
    preview.Detach();
}
} // namespace

TEST_CASE("A tool change during layout reflection still reads the layout", "[editor][world-data]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QDir(project.path()).canonicalPath();
    const QString package = CopyEdgeGraph(root);
    WorldDataDocument document;
    document.SetProject(root);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetWorldData(document);
    workspace.SetProject(root, 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    SetBuildTools(workspace, root);
    WorldDataGraphHost& host = *workspace.GetWorldDataHostOrNull();
    const WorldDataInput input = host.ListInputs().first();
    CHECK(host.GetLayout(input).Fields.isEmpty() == true);
    QApplication::processEvents();

    // The same helper under another path. Its job starts while the cancelled one still exits.
    const QString helper = QDir(root).filePath(QStringLiteral("other-helper"));
    REQUIRE(QFile::link(QDir(root).filePath(QStringLiteral("shader-helper")), helper) == true);
    RenderGraphBuildSettings settings = workspace.GetBuildSettings();
    settings.Tools.Helper = helper;
    workspace.SetBuildSettings(settings);
    // One request, as World Data makes. Asking again would hide a request that was dropped.
    QSignalSpy changed(&host, &WorldDataHost::LayoutChanged);
    CHECK(host.GetLayout(input).Fields.isEmpty() == true);
    REQUIRE((changed.isEmpty() == false || changed.wait(BUILD_WAIT_MILLISECONDS) == true));
    const WorldDataLayout layout = host.GetLayout(input);
    INFO(layout.Problem.toStdString());
    CHECK(layout.Fields.size() == 3);
}

TEST_CASE("Mapped World records are drawn by the graph, follow the World and wait for an incompatible build",
          "[editor][render-graph][preview][external-inputs][world-data]")
{
    ExerciseCanvas(CanvasGraph::Directions);
}

TEST_CASE("A tagged knife becomes a slit on the live detector without rebuilding",
          "[editor][render-graph][preview][external-inputs][world-data][moving-knife]")
{
    ExerciseCanvas(CanvasGraph::Knife);
}

TEST_CASE("A saved screen maps four boundaries into the Virtual detector graph",
          "[editor][render-graph][preview][external-inputs][world-data][planar-csg][slit-detector]")
{
    ExerciseCanvas(CanvasGraph::Slits);
}

namespace
{
using namespace Qt::StringLiterals;
const QString APERTURE_FIXTURE = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/world_boundaries");
const QString APERTURE_WORLD = QStringLiteral("aperture.world.json");

WorldDocument MakeApertureWorld(const QString& root)
{
    WorldDocument world = MakeDefaultWorld(root);
    QString error;
    const QString screen = AddPreset(world, QStringLiteral("Analytic Planar Mask"));
    REQUIRE(EditComponent(world,
                          screen,
                          QStringLiteral("transform"),
                          {{"x"_L1, 0}, {"y"_L1, 0}, {"z"_L1, 0}, {"rx"_L1, 0}},
                          error) == true);
    REQUIRE(EditComponent(world,
                          screen,
                          GetAnalyticSurfaceComponentId(),
                          {{WORLD_PLANAR_SCREEN, MakeRectangleScreen(false)}},
                          error) == true);
    REQUIRE(
        world.Edit(screen, world.Entity(screen).value("components"_L1).toObject(), QStringLiteral("Screen"), error) ==
        true);
    REQUIRE(world.GetProjectTags() == QStringList{SCREEN_TAG});
    REQUIRE(world.Attach(screen, error, SCREEN_TAG) == true);
    const QString source = AddPreset(world, QStringLiteral("Point Light"));
    REQUIRE(
        EditComponent(world, source, QStringLiteral("transform"), {{"x"_L1, 0}, {"y"_L1, 0}, {"z"_L1, 0.5}}, error) ==
        true);
    const QString sensor = AddPreset(world, QStringLiteral("Virtual Detector"));
    REQUIRE(
        EditComponent(world, sensor, QStringLiteral("transform"), {{"x"_L1, 0}, {"y"_L1, 0}, {"z"_L1, -1}}, error) ==
        true);
    REQUIRE(EditComponent(world,
                          sensor,
                          GetVirtualDetectorComponentId(),
                          {{"width"_L1, 0.8}, {"height"_L1, 0.8}, {"footprint"_L1, 1}},
                          error) == true);
    return world;
}

void AddProjection(RendererWorkspace& inoutWorkspace, bool isCorner)
{
    const QString name = isCorner == true ? QStringLiteral("corners") : QStringLiteral("edges");
    REQUIRE(UseCanvasMenu(inoutWorkspace, {}, QStringLiteral("worldDataNewAction")).WasTriggered == true);
    WorldDataEditor& editor = *inoutWorkspace.GetWorldDataEditorOrNull();
    QLineEdit* nameOrNull = editor.findChild<QLineEdit*>(QStringLiteral("worldDataName"));
    REQUIRE(nameOrNull != nullptr);
    nameOrNull->setText(name);
    Q_EMIT nameOrNull->editingFinished();
    REQUIRE(editor.GetCandidate().Input.Name == QStringLiteral("Main/") + name);
    const auto choose = [&](const QString& box, const QString& value) {
        CAPTURE(box.toStdString(), value.toStdString());
        QComboBox* choicesOrNull = editor.findChild<QComboBox*>(box);
        REQUIRE(choicesOrNull != nullptr);
        const auto find = [&]() { return choicesOrNull->findText(value, Qt::MatchContains); };
        REQUIRE(QTest::qWaitFor([&]() { return find() >= 0; }) == true);
        choicesOrNull->setCurrentIndex(find());
        Q_EMIT choicesOrNull->activated(choicesOrNull->currentIndex());
        QApplication::processEvents();
    };
    choose(QStringLiteral("worldDataComponent"), QStringLiteral("Analytic Surface"));
    choose(QStringLiteral("worldDataTag"), SCREEN_TAG);
    choose(QStringLiteral("worldDataEnabled"), QStringLiteral("Enabled"));
    choose(QStringLiteral("worldDataOperation"),
           isCorner == true ? QStringLiteral("Planar Contours · Enumerate Corners → Corner")
                            : QStringLiteral("Planar Contours · Enumerate Boundaries → Finite Segment"));
    choose(QStringLiteral("worldDataType"),
           isCorner == true ? QStringLiteral("CornerData") : QStringLiteral("FiniteEdgeData"));
    QSpinBox* capacityOrNull = editor.findChild<QSpinBox*>(QStringLiteral("worldDataCapacity"));
    REQUIRE(capacityOrNull != nullptr);
    capacityOrNull->setValue(isCorner == true ? 8 : 12);
    QTabWidget* tabsOrNull = editor.findChild<QTabWidget*>(QStringLiteral("worldDataTabs"));
    REQUIRE(tabsOrNull != nullptr);
    tabsOrNull->setCurrentIndex(3);
    WorldDataFieldTree* fieldsOrNull = editor.findChild<WorldDataFieldTree*>();
    REQUIRE(fieldsOrNull != nullptr);
    const bool isReady =
        QTest::qWaitFor([&]() { return fieldsOrNull->topLevelItemCount() == (isCorner == true ? 4 : 3); },
                        BUILD_WAIT_MILLISECONDS);
    INFO(editor.findChild<QLabel*>(QStringLiteral("worldDataProblem"))->text().toStdString());
    REQUIRE(isReady == true);
    if (isCorner == true)
    {
        DropSource(*fieldsOrNull, QStringLiteral("PositionWorld"), QStringLiteral("element.Position"));
        DropSource(*fieldsOrNull, QStringLiteral("FirstDirectionWorld"), QStringLiteral("element.FirstDirection"));
        DropSource(*fieldsOrNull, QStringLiteral("SecondDirectionWorld"), QStringLiteral("element.SecondDirection"));
        DropSource(*fieldsOrNull, QStringLiteral("NormalWorld"), QStringLiteral("element.SurfaceNormal"));
    }
    else
    {
        DropSource(*fieldsOrNull, QStringLiteral("BeginWorld"), QStringLiteral("element.Begin"));
        DropSource(*fieldsOrNull, QStringLiteral("EndWorld"), QStringLiteral("element.End"));
        DropSource(*fieldsOrNull, QStringLiteral("CoveredDirectionWorld"), QStringLiteral("element.CoveredDirection"));
    }
    const bool isApplied = editor.Apply();
    INFO(editor.findChild<QLabel*>(QStringLiteral("worldDataProblem"))->text().toStdString());
    REQUIRE(isApplied == true);
    const QString counts = editor.findChild<QLabel*>(QStringLiteral("worldDataRecordCounts"))->text();
    INFO(counts.toStdString());
    REQUIRE(counts.contains(QStringLiteral("Matched sources 1")) == true);
    REQUIRE(counts.contains(QStringLiteral("Extracted elements 4")) == true);
    REQUIRE(counts.contains(QStringLiteral("Active records 4")) == true);
    Capture(editor, name + QStringLiteral(".png"));

    // An intentional subset must be declared. Complete must preserve the accepted rows on rejection.
    tabsOrNull->setCurrentIndex(1);
    QComboBox* fieldOrNull = editor.findChild<QComboBox*>(QStringLiteral("worldDataPredicateField"));
    REQUIRE(fieldOrNull != nullptr);
    const QString field = isCorner == true ? QStringLiteral("SurfaceNormal.z") : QStringLiteral("CoveredDirection.x");
    fieldOrNull->setCurrentText(field);
    REQUIRE(fieldOrNull->currentText() == field);
    QLineEdit* valueOrNull = editor.findChild<QLineEdit*>(QStringLiteral("worldDataPredicateValue"));
    REQUIRE(valueOrNull != nullptr);
    valueOrNull->setText(QStringLiteral("0"));
    QTest::keyClick(valueOrNull, Qt::Key_Return);
    REQUIRE(editor.Apply() == false);
    QLabel* problemOrNull = editor.findChild<QLabel*>(QStringLiteral("worldDataProblem"));
    REQUIRE(problemOrNull != nullptr);
    CHECK(problemOrNull->text().contains(QStringLiteral("Partial")) == true);
    choose(QStringLiteral("worldDataCoverage"), QStringLiteral("Partial"));
    QLabel* summaryOrNull = editor.findChild<QLabel*>(QStringLiteral("worldDataRecordCounts"));
    REQUIRE(summaryOrNull != nullptr);
    const QString subset = isCorner == true ? QStringLiteral("Active records 0") : QStringLiteral("Active records 2");
    const bool hasSubset = QTest::qWaitFor([&]() { return summaryOrNull->text().contains(subset); });
    INFO(summaryOrNull->text().toStdString());
    INFO(problemOrNull->text().toStdString());
    REQUIRE(hasSubset == true);
    editor.Cancel();
    Q_EMIT inoutWorkspace.GetCanvas().ConnectRequested(name + QStringLiteral(".buffer"),
                                                       QStringLiteral("Measure.") + name);
}

void AuthorAperture(const QString& root)
{
    const QString path = QDir(root).filePath(APERTURE_WORLD);
    WorldDocument world = MakeApertureWorld(root);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    WorldDocumentData data(world);
    WorldDocumentScreens screens(data);
    WorldDataDocument document;
    document.SetProject(root);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetWorldData(document);
    screens.RegisterProviders(*workspace.GetWorldDataHostOrNull());
    workspace.SetWorldDataWorld(&data, path, {});
    workspace.SetProject(root, 1);
    REQUIRE(workspace.OpenGraph(QDir(root).filePath(QStringLiteral("graphs/room/main.lurender.json"))) == true);
    workspace.SetLivePreview(false);
    SetBuildTools(workspace, root);
    workspace.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    workspace.show();
    HideProperties(workspace);
    QApplication::processEvents();
    AddProjection(workspace, false);
    AddProjection(workspace, true);
    static_cast<void>(workspace.GetCanvas().AutoLayout());
    workspace.GetCanvas().FitGraph();
    REQUIRE(document.Save() == true);
    REQUIRE(workspace.Save() == true);
    Capture(workspace, QStringLiteral("aperture-canvas.png"));
    const QString captures = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
    if (captures.isEmpty() == false)
    {
        for (const QString& name : {APERTURE_WORLD, GetWorldDataFileName()})
        {
            QFile saved(QDir(root).filePath(name));
            REQUIRE(saved.open(QIODevice::ReadOnly) == true);
            QFile example(QDir(captures).filePath(name));
            REQUIRE(example.open(QIODevice::WriteOnly) == true);
            REQUIRE(example.write(saved.readAll()) == saved.size());
        }
    }
}
} // namespace

TEST_CASE("A saved rectangular aperture sends two canvas projections to Measure with Properties hidden",
          "[editor][world-data][planar-csg][rectangle]")
{
    CanvasDevice device;
    if (device.IsAvailable == false)
    {
        SKIP("[capability-unavailable:compute-storage] No device for the aperture graph.");
    }
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QDir(project.path()).canonicalPath();
#    if defined(Q_OS_MACOS)
    const QString profile = QStringLiteral("metal");
#    else
    const QString profile = QStringLiteral("spirv");
#    endif
    const QString script = QDir(APERTURE_FIXTURE).filePath(QStringLiteral("prepare_aperture.py"));
    CopyFiles(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                  .filePath(QStringLiteral("helper")),
              QDir(root).filePath(QStringLiteral("shader-helper")));
    SECTION("Create, map, connect and reopen")
    {
        REQUIRE(QProcess::execute(QString::fromUtf8(LUDUS_TEST_PYTHON),
                                  {script, root, profile, QStringLiteral("--blank")}) == 0);
        AuthorAperture(root);
    }
    SECTION("Open the distributed example")
    {
        REQUIRE(QProcess::execute(QString::fromUtf8(LUDUS_TEST_PYTHON), {script, root, profile}) == 0);
    }

    // A fresh document, provider and workspace must use the saved declarations and graph connections.
    WorldDocument world = MakeDefaultWorld(root);
    QFile file(QDir(root).filePath(APERTURE_WORLD));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    QString error;
    REQUIRE(world.Load(file.readAll(), error) == true);
    WorldDocumentData data(world);
    WorldDocumentScreens screens(data);
    WorldDataDocument document;
    document.SetProject(root);
    REQUIRE(document.GetDraft().Entries.size() == 2);
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetWorldData(document);
    screens.RegisterProviders(*workspace.GetWorldDataHostOrNull());
    workspace.SetWorldDataWorld(&data, file.fileName(), {});
    workspace.SetProject(root, 1);
    REQUIRE(workspace.OpenGraph(QDir(root).filePath(QStringLiteral("graphs/room/main.lurender.json"))) == true);
    workspace.SetLivePreview(false);
    SetBuildTools(workspace, root);
    HideProperties(workspace);
    RenderGraphPreview& preview = *workspace.GetPreviewOrNull();
    REQUIRE(preview.Attach(device.Device, device.Surface) == true);
    uint64 revision = 0;
    const auto extract = [&]() { preview.SetExtraction(ExtractDetectorScene(LoadScene(world), ++revision)); };
    QObject::connect(&preview, &RenderGraphPreview::WorldDataReady, &workspace, extract);
    extract();
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.BuildAndPreview() == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(BUILD_WAIT_MILLISECONDS) == true));
    INFO(workspace.GetLastResult().Message.toStdString());
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    const auto edges = [&]() { return preview.GetWorldDataState(QStringLiteral("Main/edges")); };
    const auto corners = [&]() { return preview.GetWorldDataState(QStringLiteral("Main/corners")); };
    const auto waitFor = [&](int32 count) {
        const bool hasDrawn = QTest::qWaitFor(
            [&]() {
                preview.Tick();
                const QImage& image = preview.GetImage();
                if (image.size() != QSize(9, 2) || edges().IsAdmitted == false || corners().IsAdmitted == false ||
                    edges().ActiveCount != count || corners().ActiveCount != count)
                {
                    return false;
                }
                for (int32 row = 0; row < image.height(); ++row)
                {
                    for (int32 column = 0; column < image.width(); ++column)
                    {
                        const bool isBlack = image.pixelColor(column, row) == QColor(Qt::black);
                        if (isBlack != (column >= count))
                        {
                            return false;
                        }
                    }
                }
                return preview.GetPresentedGeneration() > 0;
            },
            DRAW_WAIT_MILLISECONDS);
        INFO(preview.GetStatus().toStdString());
        INFO(edges().Problem.toStdString());
        INFO(corners().Problem.toStdString());
        REQUIRE(hasDrawn == true);
    };
    waitFor(4);
    const QImage apertureImage = preview.GetImage();
    const QString captures = qEnvironmentVariable("LUDUS_WORLD_DATA_SCREENSHOTS");
    if (captures.isEmpty() == false)
    {
        REQUIRE(apertureImage.scaledToWidth(540, Qt::FastTransformation)
                    .save(QDir(captures).filePath(QStringLiteral("aperture-rows.png"))) == true);
    }
    const uint64 generation = preview.GetPresentedGeneration();
    const uint64 edgeVersion = edges().Version;
    const uint64 cornerVersion = corners().Version;
    WorldDataProject invalid = document.GetDraft();
    invalid.Entries.last().Extraction.MaxElements = 1;
    REQUIRE(document.Edit(invalid, "Lower corner limit", error) == true);
    QString screen;
    for (const QJsonValue entity : world.Draft().value("entities"_L1).toArray())
    {
        if (entity.toObject().value("name"_L1).toString() == QStringLiteral("Screen"))
        {
            screen = world.GetEntityKey(entity.toObject());
        }
    }
    REQUIRE(screen.isEmpty() == false);
    REQUIRE(EditComponent(world,
                          screen,
                          GetAnalyticSurfaceComponentId(),
                          {{WORLD_PLANAR_SCREEN, MakeRectangleScreen(true)}},
                          error) == true);
    workspace.SetWorldDataWorld(&data, file.fileName(), {});
    extract();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < HELD_MILLISECONDS)
    {
        QTest::qWait(1);
        preview.Tick();
    }
    CHECK(preview.GetImage() == apertureImage);
    CHECK(edges().Version == edgeVersion);
    CHECK(corners().Version == cornerVersion);
    REQUIRE(document.Undo() == true);
    waitFor(8);
    CHECK(preview.GetPresentedGeneration() == generation);
    CHECK(edges().Version > edgeVersion);
    CHECK(corners().Version > cornerVersion);
    preview.Detach();
}

#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
// Ordinary offscreen shards have no native presentation; the macOS batch runs this with the Cocoa platform.
TEST_CASE("The World viewport sends the edges of a screen together with its scene",
          "[.render-native][editor][world-data][planar-csg]")
{
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("Requires a native rendered World viewport.");
    }
    constexpr int32 CAPACITY = 4;
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QDir(project.path()).canonicalPath();
    const QString package = CopyEdgeGraph(root);
    AddAnalyticQueries(package);
    WorldDataTestWorld authored(QStringLiteral("Analytic Planar Mask"));
    const QString surface = GetAnalyticSurfaceComponentId();
    authored.SetProperty(authored.Left, surface, WORLD_PLANAR_SCREEN, MakeSlitConstruction());
    authored.SetProperty(authored.Right, surface, QStringLiteral("enabled"), false);
    static_cast<void>(authored.Create(QStringLiteral("Cube"), 0));
    const QString path = QDir(root).filePath(QStringLiteral("screen.world.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(QJsonDocument(authored.Document.Draft()).toJson()) > 0);
    file.close();

    // The main window connects the same parts in setupWorldData.
    WorldDataDocument document;
    document.SetProject(root);
    RendererWorkspace renderer({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    WorldWorkspace world;
    renderer.SetWorldData(document);
    WorldDocumentData data(world.Document());
    WorldDocumentScreens screens(data);
    screens.RegisterProviders(*renderer.GetWorldDataHostOrNull());
    const auto followWorld = [&]() {
        renderer.SetWorldDataWorld(world.Document().Loaded() == true ? &data : nullptr,
                                   world.Path(),
                                   world.GetSelectedEntities(),
                                   data.IsShownBy(world.GetRenderPreview().Scene().SourceWorld));
    };
    QObject::connect(&world, &WorldWorkspace::DocumentChanged, &renderer, [&]() {
        data.FollowDocument();
        followWorld();
    });
    QObject::connect(&renderer, &RendererWorkspace::PreviewWorldChanged, &renderer, [&]() {
        data.FollowScene(world.GetRenderPreview().Scene().SourceWorld);
        followWorld();
    });
    world.UseProjectGraph(renderer);
    renderer.SetPreviewSource(&world.GetRenderPreview());
    renderer.EnableWorldRendering();
    renderer.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(WORKSPACE_WIDTH, WORKSPACE_HEIGHT);
    world.show();
    REQUIRE(world.Open(path) == true);
    REQUIRE(world.SelectEntity(authored.Left) == true);

    REQUIRE(renderer.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    renderer.SetLivePreview(false);
    SetBuildTools(renderer, root);
    WorldDataEntry entry = MakeSurfaceEntry();
    entry.Selection.Capacity = CAPACITY;
    entry.Extraction =
    {
        .Provider = QStringLiteral("evaluatedGeometry"),
        .Operation = QStringLiteral("Enumerate Boundaries"),
        .InputDomain = QStringLiteral("Evaluated Geometry"),
        .ElementType = QStringLiteral("Boundary"),
        .MaxElements = CAPACITY,
        .Predicates = {},
    };
    const QString space = QStringLiteral("World");
    entry.Mappings = {
        {QStringLiteral("OriginWorld"), QStringLiteral("element.Origin"), {}, QStringLiteral("m"), space},
        {QStringLiteral("DirectionWorld"), QStringLiteral("element.Direction"), {}, {}, space},
        {QStringLiteral("CoveredDirectionWorld"), QStringLiteral("element.CoveredDirection"), {}, {}, space},
    };
    WorldDataProject declared;
    declared.Entries = {entry};
    QString error;
    REQUIRE(document.Edit(declared, "Add World Data", error) == true);

    RenderGraphPreview& preview = *renderer.GetPreviewOrNull();
    const auto getState = [&]() { return preview.GetWorldDataState(entry.Input); };
    const auto waitFor = [&](const auto& isReady, int32 timeout) {
        const bool hasPassed = QTest::qWaitFor(
            [&]() {
                renderer.ServicePreview();
                return isReady();
            },
            timeout);
        INFO(preview.GetStatus().toStdString());
        INFO(preview.GetDisplayStatus().toStdString());
        INFO(renderer.GetScenePreparationProblem().toStdString());
        INFO(getState().Problem.toStdString());
        CAPTURE(getState().IsAdmitted, getState().ActiveCount, getState().Version);
        REQUIRE(hasPassed == true);
    };
    QSignalSpy finished(&renderer, &RendererWorkspace::JobFinished);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(BUILD_WAIT_MILLISECONDS) == true));
    INFO(renderer.GetLastResult().Message.toStdString());
    REQUIRE(renderer.GetLastResult().IsSuccessful == true);
    waitFor([&]() { return getState().IsAdmitted == true && getState().ActiveCount == CAPACITY; },
            BUILD_WAIT_MILLISECONDS);

    // A typed move reaches the drawn graph with its scene, without a build.
    const uint64 generation = preview.GetPresentedGeneration();
    const uint64 version = getState().Version;
    const uint64 evaluations = screens.GetProvider().GetEvaluationCount();
    QLineEdit* positionOrNull = world.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
    REQUIRE(positionOrNull != nullptr);
    positionOrNull->selectAll();
    QTest::keyClicks(positionOrNull, QStringLiteral("0.25"));
    REQUIRE(world.Apply() == true);
    waitFor([&]() { return getState().Version != version; }, DRAW_WAIT_MILLISECONDS);
    CHECK(getState().ActiveCount == CAPACITY);
    CHECK(screens.GetProvider().GetEvaluationCount() == evaluations);

    // Switching the screen off leaves an empty set, and Undo restores every edge.
    QCheckBox* enabledOrNull = world.findChild<QCheckBox*>(QStringLiteral("worldField:analyticSurface/enabled"));
    REQUIRE(enabledOrNull != nullptr);
    enabledOrNull->click();
    REQUIRE(world.Apply() == true);
    waitFor([&]() { return getState().ActiveCount == 0; }, DRAW_WAIT_MILLISECONDS);
    world.Undo();
    waitFor([&]() { return getState().ActiveCount == CAPACITY; }, DRAW_WAIT_MILLISECONDS);
    CHECK(preview.GetPresentedGeneration() == generation);
    CHECK(getState().Problem.isEmpty() == true);

    // Edits under one lasting failure keep the last complete scene. The repair draws the newest with its edges.
    WorldDataProject broken = document.GetDraft();
    broken.Entries.first().Extraction.MaxElements = 1;
    REQUIRE(document.Edit(broken, "Lower element limit", error) == true);
    const uint64 validVersion = getState().Version;
    const auto settle = [&]() {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < HELD_MILLISECONDS)
        {
            QTest::qWait(1);
            renderer.ServicePreview();
        }
    };
    settle();
    const uint64 heldRevision = preview.GetPresentedRevision();
    for (const QString& x : {QStringLiteral("0.5"), QStringLiteral("0.75")})
    {
        // Undo built the fields again.
        positionOrNull = world.findChild<QLineEdit*>(QStringLiteral("worldField:transform/x"));
        REQUIRE(positionOrNull != nullptr);
        positionOrNull->selectAll();
        QTest::keyClicks(positionOrNull, x);
        REQUIRE(world.Apply() == true);
        settle();
        CHECK(preview.GetPresentedRevision() == heldRevision);
        CHECK(getState().Version == validVersion);
    }
    REQUIRE(document.Undo() == true);
    waitFor([&]() { return getState().Version > validVersion; }, DRAW_WAIT_MILLISECONDS);
    CHECK(preview.GetPresentedRevision() > heldRevision);
    CHECK(getState().ActiveCount == CAPACITY);

    world.StopPreview();
    renderer.SetPreviewSource(nullptr);
}
#    endif
#endif
