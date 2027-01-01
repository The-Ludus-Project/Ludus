// Algorithm Library (#3695): bind, copy, break, repair, share and undo a scene query provider through the package
// draft of the shipped compute ray tracing template, with the canvas menu, modal Details and Properties hidden. The
// inventory comes from the same `render-graph providers` command the CLI runs.
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_provider_binding.h"
#include "internal/render_graph_provider_inventory.h"
#include "internal/render_graph_provider_library_window.h"
#include "internal/renderer_workspace.h"
#include "render_graph_proposal_fixture.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <functional>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr QLatin1StringView ROOT_GRAPH{"main.lurender.json"};
constexpr QLatin1StringView LIBRARY{"library.lurender.json"};
constexpr QLatin1StringView MANIFEST{"main.lushader.json"};
constexpr QLatin1StringView LIBRARY_CONFIGURATION{"ComputeRayTracing"};
constexpr QLatin1StringView PRIMARY{"primary"};
constexpr QLatin1StringView SLOT{"SceneTriangles"};
constexpr QLatin1StringView TRIANGLE_LOOP{"Ludus.TriangleLoop"};
constexpr QLatin1StringView COMPUTE_BVH{"Ludus.ComputeBvh"};
/// Reading providers runs Python and the LUSL checker, which a loaded machine starts slowly.
constexpr int32 INVENTORY_DEADLINE_MILLISECONDS = 60000;

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A clean copy of the shipped compute ray tracing package under project/graphs/Main.
QString MakePackage(const QTemporaryDir& project)
{
    const QDir source(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs/compute_ray_tracing"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs/Main"));
    QDirIterator files(source.path(), QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext() == true)
    {
        const QString file = files.next();
        QString name = source.relativeFilePath(file);
        QByteArray bytes = ReadFile(file);
        if (name.endsWith(QStringLiteral(".in")) == true)
        {
            name.chop(QStringLiteral(".in").size());
            bytes.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[\"metal\"]");
        }
        WriteFile(QDir(package).filePath(name), bytes);
    }
    return package;
}

RenderGraphNodeSelection GetPrimary(const QString& configuration = LIBRARY_CONFIGURATION)
{
    return {LIBRARY, configuration, PRIMARY};
}

QueryProviderChoice MakeEngineChoice(const QString& provider, const QString& implementation)
{
    QueryProviderChoice choice;
    choice.SlotId = SLOT;
    choice.Slot = QJsonObject{
        {QStringLiteral("id"), SLOT},
        {QStringLiteral("interface"), QStringLiteral("TriangleQueries")},
        {QStringLiteral("role"), QStringLiteral("SceneTraversal")},
        {QStringLiteral("stage"), QStringLiteral("compute")},
        {QStringLiteral("resources"), QJsonArray{QStringLiteral("Triangles"), QStringLiteral("BvhNodes")}},
        {QStringLiteral("providers"), QJsonArray{}},
    };
    choice.Declaration =
        QJsonObject{{QStringLiteral("id"), provider}, {QStringLiteral("implementation"), implementation}};
    choice.ShouldRemoveOptions = true;
    return choice;
}

QJsonObject GetNode(const RenderGraphDocument& document, const RenderGraphNodeSelection& selection)
{
    const QJsonObject graph = QJsonDocument::fromJson(document.GetDraft(selection.File)).object();
    for (const QJsonValueConstRef configuration : graph.value(QStringLiteral("configurations")).toArray())
    {
        if (configuration.toObject().value(QStringLiteral("id")).toString() != selection.Configuration)
        {
            continue;
        }
        for (const QJsonValueConstRef node : configuration.toObject().value(QStringLiteral("nodes")).toArray())
        {
            if (node.toObject().value(QStringLiteral("id")).toString() == selection.Node)
            {
                return node.toObject();
            }
        }
    }
    return {};
}

QString GetInvocation(const RenderGraphDocument& document,
                      const QString& field,
                      const RenderGraphNodeSelection& selection = GetPrimary())
{
    return GetNode(document, selection).value(QStringLiteral("invocation")).toObject().value(field).toString();
}

QJsonObject GetSlot(const RenderGraphDocument& document)
{
    const QJsonArray slots =
        QJsonDocument::fromJson(document.GetDraft(MANIFEST)).object().value(QStringLiteral("query_slots")).toArray();
    return slots.isEmpty() == true ? QJsonObject{} : slots.at(0).toObject();
}

QMap<QString, QByteArray> GetDrafts(const RenderGraphDocument& document)
{
    QMap<QString, QByteArray> drafts;
    for (const QString& file : document.GetFiles())
    {
        drafts.insert(file, document.GetDraft(file));
    }
    return drafts;
}

/// Run action on the next modal widget, after the current exec() starts its event loop.
void OnNextModal(QObject& inoutContext, const std::function<void(QWidget&)>& action)
{
    QTimer::singleShot(0, &inoutContext, [action]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        REQUIRE(modalOrNull != nullptr);
        action(*modalOrNull);
    });
}

template <typename Widget>
Widget& Find(QWidget& inoutParent, const QString& name)
{
    Widget* widgetOrNull = inoutParent.findChild<Widget*>(name);
    INFO(name.toStdString());
    REQUIRE(widgetOrNull != nullptr);
    return *widgetOrNull;
}

void WaitForInventory(const RenderGraphProviderLibraryWindow& library)
{
    const bool isCurrent =
        QTest::qWaitFor([&library]() { return library.IsCurrent(); }, INVENTORY_DEADLINE_MILLISECONDS);
    INFO(library.GetStatus().toStdString());
    REQUIRE(isCurrent == true);
}

/// The workspace on a clean project, with Properties hidden and the test SDK's shader helper selected.
struct Fixture final
{
    QTemporaryDir Project;
    QString Package;
    RendererWorkspace Workspace{
        ToolingPaths{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)}};

    explicit Fixture(bool shouldUseProposals = false)
        : Package(shouldUseProposals == true ? ludus::editor::testing::MakeProposalProject(Project)
                                             : MakePackage(Project))
    {
        Workspace.SetProject(Project.path(), 1);
        REQUIRE(Workspace.OpenGraph(QDir(Package).filePath(ROOT_GRAPH)) == true);
        Workspace.SetLivePreview(false);
        RenderGraphBuildSettings settings;
        settings.ShouldOverrideTools = true;
        settings.Tools.Helper = QStringLiteral(LUDUS_EDITOR_TEST_RENDER_GRAPH_HELPER);
        Workspace.SetBuildSettings(settings);
        Workspace.show();
        Find<QWidget>(Workspace, QStringLiteral("renderGraphProperties")).hide();
    }

    /// Select the primary ray pass as the canvas does, inside its library graph.
    void SelectPrimary()
    {
        RenderGraphCanvas& canvas = Workspace.GetCanvas();
        if (canvas.GetFile() != LIBRARY)
        {
            REQUIRE(canvas.ActivateNode(QStringLiteral("transport")) == true);
        }
        canvas.SelectNode(PRIMARY);
        Q_EMIT canvas.NodesSelected({PRIMARY});
        REQUIRE(Workspace.GetSelection().endsWith(QStringLiteral("/primary")) == true);
    }

    /// Open the selected node's keyboard context menu and trigger one action.
    void TriggerMenuAction(const QString& name)
    {
        bool hasAction = false;
        QTimer::singleShot(0, &Workspace, [&hasAction, name]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* actionOrNull = menuOrNull->findChild<QAction*>(name);
            menuOrNull->close();
            REQUIRE(actionOrNull != nullptr);
            CHECK(actionOrNull->isEnabled() == true);
            hasAction = true;
            actionOrNull->trigger();
        });
        QWidget& viewport = *Workspace.GetCanvas().viewport();
        QContextMenuEvent menu(QContextMenuEvent::Keyboard, QPoint(), viewport.mapToGlobal(QPoint()));
        QCoreApplication::sendEvent(&viewport, &menu);
        REQUIRE(hasAction == true);
    }
};
} // namespace

TEST_CASE("Binding a provider is one undoable edit that names the options it removes",
          "[editor][render-graph][provider-library]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QMap<QString, QByteArray> original = GetDrafts(document);
    QueryProviderChoice choice = MakeEngineChoice(QStringLiteral("Loop"), TRIANGLE_LOOP);

    // The pass exposes its traversal, which the shipped configurations override.
    const QStringList removals = document.ListProviderBindingRemovals(GetPrimary(), choice);
    CHECK(removals ==
          QStringList{QStringLiteral("library.lurender.json / ComputeRayTracing / primary: public option Traversal"),
                      QStringLiteral("library.lurender.json / ComputeRayTracing: public option PrimaryTraversal"),
                      QStringLiteral("main.lurender.json / ComputeBvh / transport: PrimaryTraversal = ComputeBvh")});
    choice.ShouldRemoveOptions = false;
    QString error;
    CHECK(document.BindQueryProvider(GetPrimary(), choice, error) == RenderGraphDocumentStatus::Conflict);
    CHECK(error.contains(QStringLiteral("PrimaryTraversal")) == true);
    CHECK(GetDrafts(document) == original);
    CHECK(document.CanUndo() == false);

    choice.ShouldRemoveOptions = true;
    REQUIRE(document.BindQueryProvider(GetPrimary(), choice, error) == RenderGraphDocumentStatus::Ok);
    CHECK(GetInvocation(document, QStringLiteral("traversal")) == QStringLiteral("Provider"));
    CHECK(GetInvocation(document, QStringLiteral("query_slot")) == SLOT);
    CHECK(GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("Loop"));
    CHECK(GetSlot(document).value(QStringLiteral("default")).toString() == QStringLiteral("Loop"));
    // The other pass and its option are untouched.
    CHECK(document.GetDraft(LIBRARY).contains("ShadeTraversal") == true);
    CHECK(document.GetDraft(LIBRARY).contains("PrimaryTraversal") == false);
    CHECK(document.GetDraft(ROOT_GRAPH).contains("PrimaryTraversal") == false);
    const QMap<QString, QByteArray> bound = GetDrafts(document);

    REQUIRE(document.Undo() == true);
    CHECK(GetDrafts(document) == original);
    CHECK(document.CanUndo() == false);
    REQUIRE(document.Redo() == true);
    CHECK(GetDrafts(document) == bound);
    CHECK(document.GetHistoryNodeSelection() == GetPrimary());

    // Binding the same provider again changes nothing and adds no history.
    choice = {};
    choice.SlotId = SLOT;
    choice.Provider = QStringLiteral("Loop");
    REQUIRE(document.BindQueryProvider(GetPrimary(), choice, error) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Undo() == true);
    CHECK(document.CanUndo() == false);
    REQUIRE(document.Redo() == true);

    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetDrafts(reopened) == bound);
}

TEST_CASE("A second provider keeps the passes that relied on the only one", "[editor][render-graph][provider-library]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QString error;
    REQUIRE(document.BindQueryProvider(GetPrimary(), MakeEngineChoice(QStringLiteral("Loop"), TRIANGLE_LOOP), error) ==
            RenderGraphDocumentStatus::Ok);
    // An author may leave the only provider implied.
    QByteArray manifest = document.GetDraft(MANIFEST);
    QJsonObject record = QJsonDocument::fromJson(manifest).object();
    QJsonArray slots = record.value(QStringLiteral("query_slots")).toArray();
    QJsonObject slot = slots.at(0).toObject();
    slot.remove(QStringLiteral("default"));
    slots.replace(0, slot);
    record.insert(QStringLiteral("query_slots"), slots);
    REQUIRE(document.SetText(MANIFEST, EncodeCanonicalJson(record)) == RenderGraphDocumentStatus::Ok);

    const RenderGraphNodeSelection shade{LIBRARY, LIBRARY_CONFIGURATION, QStringLiteral("shade")};
    REQUIRE(document.BindQueryProvider(shade, MakeEngineChoice(QStringLiteral("Bvh"), COMPUTE_BVH), error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(GetSlot(document).value(QStringLiteral("default")).toString() == QStringLiteral("Loop"));
    CHECK(GetSlot(document).value(QStringLiteral("providers")).toArray().size() == 2);
    CHECK(GetInvocation(document, QStringLiteral("query_provider"), shade) == QStringLiteral("Bvh"));

    // A shared default change is its own edit and refuses providers the slot does not declare.
    const uint64 revision = document.GetRevision();
    CHECK(document.SetQuerySlotDefault(SLOT, QStringLiteral("Missing"), error) == RenderGraphDocumentStatus::NotFound);
    CHECK(error.contains(QStringLiteral("does not declare provider 'Missing'")) == true);
    CHECK(document.GetRevision() == revision);
    REQUIRE(document.SetQuerySlotDefault(SLOT, QStringLiteral("Bvh"), error) == RenderGraphDocumentStatus::Ok);
    CHECK(GetSlot(document).value(QStringLiteral("default")).toString() == QStringLiteral("Bvh"));
    REQUIRE(document.Undo() == true);
    CHECK(GetSlot(document).value(QStringLiteral("default")).toString() == QStringLiteral("Loop"));

    // An ID the slot already uses and a vanished node are refused with their repair.
    CHECK(document.BindQueryProvider(shade, MakeEngineChoice(QStringLiteral("Bvh"), COMPUTE_BVH), error) ==
          RenderGraphDocumentStatus::Conflict);
    CHECK(error.contains(QStringLiteral("Choose another provider ID")) == true);
    CHECK(document.BindQueryProvider({LIBRARY, LIBRARY_CONFIGURATION, QStringLiteral("gone")},
                                     MakeEngineChoice(QStringLiteral("Other"), COMPUTE_BVH),
                                     error) == RenderGraphDocumentStatus::NotFound);
}

TEST_CASE("A project provider draft copies its example and follows a file move",
          "[editor][render-graph][provider-library]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QMap<QString, QByteArray> original = GetDrafts(document);
    const QString exampleFile =
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders/triangle_loop_queries.luslh");
    const QByteArray example = ReadFile(exampleFile);
    QueryProviderDraft draft;
    draft.SlotId = SLOT;
    draft.Slot = MakeEngineChoice({}, {}).Slot;
    draft.Provider = QStringLiteral("Mine");
    draft.Type = QStringLiteral("TriangleLoopQueries");
    draft.Source = QStringLiteral("main_shaders/mine_queries.luslh");
    draft.ExampleText = example;
    draft.ExampleType = QStringLiteral("TriangleLoopQueries");
    draft.ExampleId = TRIANGLE_LOOP;
    draft.ExampleRevision = QStringLiteral("0123456789abcdef");
    draft.ExampleDeclaration = QJsonObject{{QStringLiteral("resources"), QJsonArray{QStringLiteral("Triangles")}}};
    draft.ShouldRemoveOptions = true;
    QString error;
    // The same type name would compile the engine's provider and the copy into one kernel.
    CHECK(document.CreateQueryProviderDraft(draft, GetPrimary(), error) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("new struct type name")) == true);
    draft.Type = QStringLiteral("MineQueries");
    draft.Source = QStringLiteral("main_shaders/compute_bvh_queries.luslh");
    CHECK(document.CreateQueryProviderDraft(draft, GetPrimary(), error) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("not an SDK header")) == true);
    draft.Source = QStringLiteral("../outside.luslh");
    CHECK(document.CreateQueryProviderDraft(draft, GetPrimary(), error) != RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == false);
    CHECK(GetDrafts(document) == original);

    draft.Source = QStringLiteral("main_shaders/mine_queries.luslh");
    REQUIRE(document.CreateQueryProviderDraft(draft, GetPrimary(), error) == RenderGraphDocumentStatus::Ok);
    const QByteArray copy = document.GetDraft(draft.Source);
    CHECK(copy.contains("struct MineQueries") == true);
    CHECK(copy.contains("TriangleLoopQueries") == false);
    CHECK(copy.contains("copied from Ludus.TriangleLoop (source revision 0123456789ab)") == true);
    CHECK(ReadFile(exampleFile) == example);
    CHECK(GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("Mine"));

    const QString moved = QStringLiteral("main_shaders/providers/mine_queries.luslh");
    REQUIRE(document.MoveShaderSource(draft.Source, moved, error) == RenderGraphDocumentStatus::Ok);
    CHECK(GetSlot(document)
              .value(QStringLiteral("providers"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("source"))
              .toString() == moved);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Undo() == true);
    CHECK(GetDrafts(document) == original);
}

TEST_CASE("Hardware RT passes name the repair instead of binding a provider",
          "[editor][render-graph][provider-library]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    RenderGraphSnapshot snapshot;
    snapshot.Files = GetDrafts(document);
    QJsonObject graph = QJsonDocument::fromJson(snapshot.Files.value(LIBRARY)).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    configuration.remove(QStringLiteral("options"));
    configuration.insert(
        QStringLiteral("nodes"),
        QJsonArray{QJsonObject{
            {QStringLiteral("id"), PRIMARY},
            {QStringLiteral("kind"), QStringLiteral("RayTracingPipeline")},
            {QStringLiteral("invocation"), QJsonObject{{QStringLiteral("type"), QStringLiteral("RayTracing")}}}}});
    configurations.replace(0, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    snapshot.Files.insert(LIBRARY, EncodeCanonicalJson(graph));
    const QMap<QString, QByteArray> before = snapshot.Files;
    QString error;
    CHECK(BindQueryProvider(snapshot,
                            MANIFEST,
                            GetPrimary(),
                            MakeEngineChoice(QStringLiteral("Loop"), TRIANGLE_LOOP),
                            error) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("Set Invocation type to Compute pipeline")) == true);
    CHECK(snapshot.Files == before);

    // A use that already selects Compute through a public option keeps it when the option goes.
    snapshot.Files.remove(ROOT_GRAPH); // Its overrides name the options removed above.
    configuration.insert(
        QStringLiteral("nodes"),
        QJsonArray{QJsonObject{
            {QStringLiteral("id"), PRIMARY},
            {QStringLiteral("kind"), QStringLiteral("RayTracingPipeline")},
            {QStringLiteral("invocation"), QJsonObject{{QStringLiteral("type"), QStringLiteral("RayTracing")}}},
            {QStringLiteral("options"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("id"), QStringLiteral("Execution")},
                 {QStringLiteral("label"), QStringLiteral("Execution")},
                 {QStringLiteral("type"), QStringLiteral("Enum")},
                 {QStringLiteral("default"), QStringLiteral("RayTracing")},
                 {QStringLiteral("target"), QStringLiteral("invocation.type")},
                 {QStringLiteral("values"), QJsonArray{QStringLiteral("RayTracing"), QStringLiteral("Compute")}}}}},
            {QStringLiteral("overrides"), QJsonObject{{QStringLiteral("Execution"), QStringLiteral("Compute")}}}}});
    configurations.replace(0, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    snapshot.Files.insert(LIBRARY, EncodeCanonicalJson(graph));
    const RenderGraphDocumentStatus status = BindQueryProvider(snapshot,
                                                               MANIFEST,
                                                               GetPrimary(),
                                                               MakeEngineChoice(QStringLiteral("Loop"), TRIANGLE_LOOP),
                                                               error);
    INFO(error.toStdString());
    REQUIRE(status == RenderGraphDocumentStatus::Ok);
    CHECK(snapshot.Files.value(LIBRARY).contains("\"type\": \"Compute\"") == true);
    CHECK(snapshot.Files.value(LIBRARY).contains("Execution") == false);
}

TEST_CASE("Rejected providers keep their dependency path and compilation stays apart from measurement",
          "[editor][render-graph][provider-library]")
{
    const QJsonObject inventory = QJsonDocument::fromJson(R"({
  "slots": [{"id": "Scene", "is_declared": true, "providers": ["Loop", "Heavy"], "profiles": ["metal"]}],
  "implementations": [
    {"id": "Main.Scene.Heavy", "package": "Main", "is_read_only": false, "resources": ["Triangles"],
     "profiles": ["metal"], "declarations": [{"slot": "Scene", "provider": "Heavy", "is_default": false}],
     "compatibility": [{"slot": "Scene", "provider": "Heavy", "is_compatible": false, "requirement": "resource",
                        "path": "Scene.Heavy -> Material.Table", "message": "reads BvhNodes. Add BvhNodes.",
                        "state": "NotRun"}], "compiled": [], "measured": [], "callers": []},
    {"id": "Ludus.TriangleLoop", "package": "Ludus", "is_read_only": true, "resources": ["Triangles"],
     "profiles": ["metal"], "declarations": [{"slot": "Scene", "provider": "Loop", "is_default": true}],
     "compatibility": [{"slot": "Scene", "provider": "Loop", "is_compatible": true, "requirement": "", "path": "",
                        "message": "", "state": "Passed"}],
     "compiled": [{"generation": "abcdef0123456789", "profiles": ["metal"], "is_current": true}], "measured": [],
     "callers": [{"root_configuration": "A", "instance": "Main/trace"},
                 {"root_configuration": "B", "instance": "Main/trace"}]}],
  "callers": [{"source": "main.lurender.json", "configuration": "A", "node": "trace", "slot": "Scene",
               "provider": "", "is_bindable": true, "message": "",
               "instances": [{"root_configuration": "A", "instance": "Main/trace", "slot": "Scene",
                              "provider": "Loop", "implementation": "Ludus.TriangleLoop", "choice": ""}]}]})")
                                      .object();
    const QList<QueryProviderCaller> callers = ListQueryProviderCallers(inventory);
    REQUIRE(callers.size() == 1);
    const QList<QueryProviderRow> rows = ListQueryProviderRows(inventory, &callers.at(0));
    REQUIRE(rows.size() == 2);
    CHECK(rows.at(0).Id == TRIANGLE_LOOP);
    CHECK(rows.at(0).IsBound == true);
    CHECK(DescribeQueryProviderEvidence(rows.at(0)) == QStringLiteral("Compiled: metal · Measured: no evidence"));
    CHECK(ListQueryProviderUses(rows.at(0)).size() == 2);
    CHECK(ListQuerySlotDefaultUses(inventory, QStringLiteral("Scene")) == QStringList{QStringLiteral("A: Main/trace")});
    CHECK(rows.at(1).IsCompatible == false);
    CHECK(DescribeQueryProviderState(rows.at(1)) == QStringLiteral("Missing resource"));
    const QString details = DescribeQueryProvider(rows.at(1));
    CHECK(details.contains(QStringLiteral("Dependency path: Scene.Heavy -> Material.Table")) == true);
    CHECK(details.contains(QStringLiteral("Add BvhNodes")) == true);
}

TEST_CASE("A clean project binds, copies, breaks and repairs a provider with Properties hidden",
          "[editor][render-graph][provider-library]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphDocument& document = workspace.GetDocument();
    fixture.SelectPrimary();
    const QMap<QString, QByteArray> original = GetDrafts(document);

    // The canvas menu opens the chooser for the selected pass. Enter in the list binds after the confirmation.
    bool hasBound = false;
    const auto bindFromChooser = [&](QWidget& inoutChooser) {
        CHECK(inoutChooser.objectName() == QStringLiteral("renderGraphProviderChooser"));
        RenderGraphProviderLibraryWindow& library =
            Find<RenderGraphProviderLibraryWindow>(inoutChooser, QStringLiteral("renderGraphProviderLibrary"));
        WaitForInventory(library);
        CHECK(library.GetInventory().value(QStringLiteral("sdk")).toObject().value(QStringLiteral("is_available")) ==
              true);
        REQUIRE(library.SelectProvider(COMPUTE_BVH) == true);
        const QString details =
            Find<QPlainTextEdit>(library, QStringLiteral("renderGraphProviderDetails")).toPlainText();
        CHECK(details.contains(QStringLiteral("Owner: Ludus (installed SDK, read-only)")) == true);
        CHECK(details.contains(QStringLiteral("Compiled: not in the current build")) == true);
        CHECK(details.contains(QStringLiteral("Targets: metal")) == true);
        QTreeWidget& tree = Find<QTreeWidget>(library, QStringLiteral("renderGraphProviderTree"));

        // Cancel is the default and leaves the draft.
        OnNextModal(library, [](QWidget& inoutConfirmation) {
            CHECK(inoutConfirmation.objectName() == QStringLiteral("renderGraphProviderBindConfirmation"));
            const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(&inoutConfirmation);
            REQUIRE(boxOrNull != nullptr);
            CHECK(boxOrNull->informativeText().contains(QStringLiteral("PrimaryTraversal = ComputeBvh")) == true);
            CHECK(boxOrNull->informativeText().contains(QStringLiteral("2 passes share this node")) == true);
            QTest::keyClick(&inoutConfirmation, Qt::Key_Return);
        });
        CHECK(library.BindCurrent() == false);
        CHECK(GetDrafts(document) == original);

        OnNextModal(library, [](QWidget& inoutConfirmation) {
            Find<QPushButton>(inoutConfirmation, QStringLiteral("renderGraphProviderBindConfirmationApply")).click();
        });
        tree.setFocus();
        QTest::keyClick(&tree, Qt::Key_Return);
        INFO(library.GetStatus().toStdString());
        hasBound = GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("ComputeBvh");
        inoutChooser.close();
    };
    QTimer::singleShot(0, &workspace, [&]() {
        // The menu closes, then its action opens the chooser modally.
        QTimer::singleShot(0, &workspace, [&]() {
            QWidget* chooserOrNull = QApplication::activeModalWidget();
            REQUIRE(chooserOrNull != nullptr);
            bindFromChooser(*chooserOrNull);
        });
    });
    fixture.TriggerMenuAction(QStringLiteral("renderGraphChooseProviderAction"));
    REQUIRE(hasBound == true);
    const QMap<QString, QByteArray> bound = GetDrafts(document);
    workspace.Undo();
    CHECK(GetDrafts(document) == original);
    workspace.Redo();
    CHECK(GetDrafts(document) == bound);

    // The tool window copies the example into the project and binds the copy.
    RenderGraphProviderLibraryWindow library;
    workspace.SetProviderLibraryWindow(&library);
    library.show();
    WaitForInventory(library);
    REQUIRE(library.SelectProvider(TRIANGLE_LOOP) == true);
    OnNextModal(library, [&library](QWidget& inoutDialog) {
        CHECK(inoutDialog.objectName() == QStringLiteral("renderGraphProviderDraftDialog"));
        QLineEdit& type = Find<QLineEdit>(inoutDialog, QStringLiteral("renderGraphProviderDraftType"));
        const QString name = type.text();
        type.setText(QStringLiteral("9 bad"));
        const auto apply = [](QWidget& inoutConfirmation) {
            Find<QPushButton>(inoutConfirmation, QStringLiteral("renderGraphProviderBindConfirmationApply")).click();
        };
        OnNextModal(library, apply);
        Find<QPushButton>(inoutDialog, QStringLiteral("renderGraphProviderDraftCreate")).click();
        // The refusal stays beside the fields and keeps what was typed.
        CHECK(Find<QLabel>(inoutDialog, QStringLiteral("renderGraphProviderDraftError"))
                  .text()
                  .contains(QStringLiteral("struct type name")) == true);
        CHECK(type.text() == QStringLiteral("9 bad"));
        type.setText(name);
        OnNextModal(library, apply);
        Find<QPushButton>(inoutDialog, QStringLiteral("renderGraphProviderDraftCreate")).click();
    });
    REQUIRE(library.PromptProjectDraft() == true);
    const QString copy = QStringLiteral("main_shaders/my_triangle_loop_queries.luslh");
    REQUIRE(document.GetFiles().contains(copy) == true);
    CHECK(GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("MyTriangleLoop"));
    WaitForInventory(library);
    const QString copyId = QStringLiteral("ComputeRayTracing.SceneTriangles.MyTriangleLoop");
    REQUIRE(library.SelectProvider(copyId) == true);
    CHECK(library.SelectProvider(COMPUTE_BVH) == true);

    // Break the binding in modal Details, read the cause in the library, then repair it in Details.
    const auto setProvider = [&](const QString& provider) {
        QTimer::singleShot(0, &workspace, [&, provider]() {
            QTimer::singleShot(0, &workspace, [&, provider]() {
                QWidget* detailsOrNull = QApplication::activeModalWidget();
                REQUIRE(detailsOrNull != nullptr);
                QLineEdit& field = Find<QLineEdit>(*detailsOrNull, QStringLiteral("renderGraphQueryProvider"));
                field.setText(provider);
                Q_EMIT field.editingFinished();
                detailsOrNull->close();
            });
        });
        fixture.TriggerMenuAction(QStringLiteral("renderGraphEditNodeAction"));
    };
    fixture.SelectPrimary();
    setProvider(QStringLiteral("Gone"));
    CHECK(GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("Gone"));
    WaitForInventory(library);
    const QLabel& summary = Find<QLabel>(library, QStringLiteral("renderGraphProviderSummary"));
    INFO(summary.text().toStdString());
    CHECK(summary.text().contains(QStringLiteral("cannot resolve SceneTriangles")) == true);
    setProvider(QStringLiteral("MyTriangleLoop"));
    WaitForInventory(library);
    CHECK(summary.isHidden() == true);
    workspace.Undo();
    CHECK(GetInvocation(document, QStringLiteral("query_provider")) == QStringLiteral("Gone"));
    workspace.Redo();

    // Bind the revision explicitly in a second configuration; the first keeps its own choice.
    QString error;
    REQUIRE(document.DuplicateConfiguration(LIBRARY, LIBRARY_CONFIGURATION, QStringLiteral("Second"), error) ==
            RenderGraphDocumentStatus::Ok);
    QueryProviderChoice second;
    second.SlotId = SLOT;
    second.Provider = QStringLiteral("ComputeBvh");
    REQUIRE(document.BindQueryProvider(GetPrimary(), second, error) == RenderGraphDocumentStatus::Ok);
    second.Provider = QStringLiteral("MyTriangleLoop");
    REQUIRE(document.BindQueryProvider(GetPrimary(QStringLiteral("Second")), second, error) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(fixture.Package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetInvocation(reopened, QStringLiteral("query_provider")) == QStringLiteral("ComputeBvh"));
    CHECK(GetInvocation(reopened, QStringLiteral("query_provider"), GetPrimary(QStringLiteral("Second"))) ==
          QStringLiteral("MyTriangleLoop"));
    workspace.SetProviderLibraryWindow(nullptr);
}

TEST_CASE("The library refuses edits to a list the draft has outgrown", "[editor][render-graph][provider-library]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphDocument& document = workspace.GetDocument();
    fixture.SelectPrimary();
    RenderGraphProviderLibraryWindow library;
    workspace.SetProviderLibraryWindow(&library);
    library.show();
    WaitForInventory(library);
    library.hide();
    REQUIRE(library.SelectProvider(TRIANGLE_LOOP) == true);
    QString error;
    REQUIRE(document.BindQueryProvider(GetPrimary(), MakeEngineChoice(QStringLiteral("Loop"), TRIANGLE_LOOP), error) ==
            RenderGraphDocumentStatus::Ok);
    const QMap<QString, QByteArray> changed = GetDrafts(document);
    CHECK(library.IsCurrent() == false);
    CHECK(library.BindCurrent() == false);
    CHECK(library.GetStatus().contains(QStringLiteral("choose Refresh")) == true);
    CHECK(GetDrafts(document) == changed);
    // Rows stay inspectable, and Refresh makes them current again.
    CHECK(library.CopyCurrentId() == true);
    library.Refresh();
    WaitForInventory(library);
    CHECK(library.CopyCurrentId() == true);
    workspace.SetProviderLibraryWindow(nullptr);
}

TEST_CASE("An unmatched provider search explains itself beside the library summary",
          "[editor][render-graph][provider-library][empty-search]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphProviderLibraryWindow library;
    workspace.SetProviderLibraryWindow(&library);
    library.show();
    WaitForInventory(library);
    QLineEdit& filter = Find<QLineEdit>(library, QStringLiteral("renderGraphProviderFilter"));
    const QLabel& summary = Find<QLabel>(library, QStringLiteral("renderGraphProviderSummary"));
    const QLabel& noMatches = Find<QLabel>(library, QStringLiteral("renderGraphProviderNoMatches"));
    const QString summaryText = summary.text();
    const bool isSummaryVisible = summary.isVisible();
    CHECK(noMatches.isVisible() == false);

    filter.setText(QStringLiteral(" <b>absent</b> "));
    CHECK(library.SelectProvider(TRIANGLE_LOOP) == false);
    CHECK(noMatches.isVisible() == true);
    CHECK(noMatches.textFormat() == Qt::PlainText);
    CHECK(noMatches.text() ==
          QStringLiteral("No providers match “<b>absent</b>”. Clear the search to show every provider."));
    CHECK(summary.text() == summaryText);
    CHECK(summary.isVisible() == isSummaryVisible);

    filter.setText(TRIANGLE_LOOP);
    CHECK(library.SelectProvider(TRIANGLE_LOOP) == true);
    CHECK(noMatches.isVisible() == false);
    filter.setText(QStringLiteral("absent"));
    CHECK(noMatches.isVisible() == true);
    filter.clear();
    CHECK(noMatches.isVisible() == false);
    workspace.SetProviderLibraryWindow(nullptr);
}

TEST_CASE("Sampling choices repair a nested call from canvas and modal Details with Properties hidden",
          "[editor][render-graph][provider-library][operation-library]")
{
    Fixture fixture(true);
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphDocument& document = workspace.GetDocument();
    const QString graph = QStringLiteral("transport.lurender.json");
    const QString configuration = QStringLiteral("Uniform");
    const QString node = QStringLiteral("trace");
    const QString implementation = QStringLiteral("ProposalStudy.Bounce.Cosine");
    const QString binding = QStringLiteral("EstimateUniform / Bounce / receiver / Analytic");
    const QMap<QString, QByteArray> original = GetDrafts(document);
    REQUIRE(workspace.SelectNode(graph, configuration, node) == true);

    const auto choose = [&](QWidget& inoutChooser, bool isRepair) {
        RenderGraphProviderLibraryWindow& library =
            Find<RenderGraphProviderLibraryWindow>(inoutChooser, QStringLiteral("renderGraphProviderLibrary"));
        WaitForInventory(library);
        const QLabel& summary = Find<QLabel>(library, QStringLiteral("renderGraphProviderSummary"));
        INFO(summary.text().toStdString());
        if (isRepair == true)
        {
            CHECK(summary.text().contains(QStringLiteral("Gone")) == true);
            CHECK(summary.text().contains(QStringLiteral("Select one of")) == true);
            REQUIRE(library.SelectProvider(QStringLiteral("ProposalStudy.Project.Delegate"),
                                           QStringLiteral("EstimateUniform / Project / receiver / Analytic")) == true);
            CHECK(library.BindCurrent() == false);
            CHECK(library.GetStatus().contains(QStringLiteral("Gone")) == true);
        }
        else
        {
            REQUIRE(library.SelectProvider(QStringLiteral("ProposalStudy.Bounce.Uniform"), binding) == true);
            OnNextModal(library, [](QWidget& inoutConfirmation) {
                const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(&inoutConfirmation);
                REQUIRE(boxOrNull != nullptr);
                CHECK(boxOrNull->informativeText().contains(QStringLiteral("EstimateUniform")) == true);
                CHECK(boxOrNull->informativeText().contains(QStringLiteral("EstimateCosine")) == true);
                QTest::keyClick(&inoutConfirmation, Qt::Key_Return);
            });
            CHECK(library.OpenCurrentSource() == false);
        }
        QLineEdit& filter = Find<QLineEdit>(library, QStringLiteral("renderGraphProviderFilter"));
        filter.setFocus();
        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("Bounce.Cosine"));
        QCoreApplication::sendEvent(&filter, &commit);
        CHECK(filter.text() == QStringLiteral("Bounce.Cosine"));
        REQUIRE(library.SelectProvider(implementation, binding) == true);
        const QString details =
            Find<QPlainTextEdit>(library, QStringLiteral("renderGraphProviderDetails")).toPlainText();
        CHECK(details.contains(QStringLiteral("EstimateUniform")) == true);
        CHECK(details.contains(QStringLiteral("ProposalStudy.Project.Delegate -> ProposalStudy.Bounce.Cosine")) ==
              true);
        CHECK(details.contains(QStringLiteral("ProposalStudy/trace/trace")) == true);
        CHECK(details.contains(QStringLiteral("SolidAngle")) == true);
        CHECK(details.contains(QStringLiteral("main_shaders/cosine.luslh")) == true);
        const QMap<QString, QByteArray> before = GetDrafts(document);
        OnNextModal(library, [](QWidget& inoutConfirmation) {
            const QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(&inoutConfirmation);
            REQUIRE(boxOrNull != nullptr);
            CHECK(boxOrNull->text().contains(QStringLiteral("EstimateUniform")) == true);
            CHECK(boxOrNull->informativeText().contains(QStringLiteral("ProposalStudy/trace/trace")) == true);
            QTest::keyClick(&inoutConfirmation, Qt::Key_Return);
        });
        CHECK(library.BindCurrent() == false);
        CHECK(GetDrafts(document) == before);
        OnNextModal(library, [](QWidget& inoutConfirmation) {
            Find<QPushButton>(inoutConfirmation, QStringLiteral("renderGraphProviderBindConfirmationApply")).click();
        });
        QTreeWidget& tree = Find<QTreeWidget>(library, QStringLiteral("renderGraphProviderTree"));
        tree.setFocus();
        QTest::keyClick(&tree, Qt::Key_Return);
        INFO(library.GetStatus().toStdString());
        REQUIRE(GetDrafts(document) != before);
        library.Refresh();
        WaitForInventory(library);
        CHECK(summary.isHidden() == true);
        inoutChooser.close();
    };
    QTimer::singleShot(0, &workspace, [&]() {
        OnNextModal(workspace, [&](QWidget& inoutChooser) { choose(inoutChooser, false); });
    });
    fixture.TriggerMenuAction(QStringLiteral("renderGraphChooseProviderAction"));
    const QMap<QString, QByteArray> bound = GetDrafts(document);
    CHECK(bound.value(graph) == original.value(graph));
    workspace.Undo();
    CHECK(GetDrafts(document) == original);
    workspace.Redo();
    CHECK(GetDrafts(document) == bound);

    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(MANIFEST)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject program = programs.at(0).toObject();
    QJsonObject operation = program.value(QStringLiteral("operation")).toObject();
    QJsonArray selections = operation.value(QStringLiteral("selections")).toArray();
    REQUIRE(selections.size() == 1);
    QJsonObject selection = selections.at(0).toObject();
    CHECK(selection.value(QStringLiteral("class")).toString() == QStringLiteral("Analytic"));
    CHECK(selection.value(QStringLiteral("provider")).toString() == QStringLiteral("Cosine"));
    selection.insert(QStringLiteral("provider"), QStringLiteral("Gone"));
    selections.replace(0, selection);
    operation.insert(QStringLiteral("selections"), selections);
    program.insert(QStringLiteral("operation"), operation);
    programs.replace(0, program);
    manifest.insert(QStringLiteral("programs"), programs);
    REQUIRE(document.SetText(MANIFEST, QJsonDocument(manifest).toJson()) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(graph, configuration, node) == true);
    QTimer::singleShot(0, &workspace, [&]() {
        OnNextModal(workspace, [&](QWidget& inoutDetails) {
            OnNextModal(inoutDetails, [&](QWidget& inoutChooser) { choose(inoutChooser, true); });
            Find<QPushButton>(inoutDetails, QStringLiteral("renderGraphChooseProvider")).click();
            inoutDetails.close();
        });
    });
    fixture.TriggerMenuAction(QStringLiteral("renderGraphEditNodeAction"));
    CHECK(GetDrafts(document) == bound);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(fixture.Package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetDrafts(reopened) == bound);
}

TEST_CASE("Published query collections list their reducer and exact members separately from draft choices",
          "[editor][render-graph][provider-library][operation-library]")
{
    const QJsonObject inventory = QJsonDocument::fromJson(R"({
        "package":"Study","published_generation":"generation1",
        "query_collections":{"operations":{"blocker":{"id":"Visibility","reducer":"AnyBlocker",
            "providers":["Analytic","Field"],"empty":"Miss"}},
            "members":{"Analytic":{"implementation":"Ludus.SceneQuery.Analytic"},
                       "Field":{"implementation":"Ludus.SceneQuery.Field"}},
            "callers":[{"program":"Trace","configuration":"Main","caller":"Main/trace","kernels":{"metal":["key1"]}}]}})")
                                      .object();
    const QList<QueryProviderRow> rows = ListQueryProviderRows(inventory, nullptr);
    REQUIRE(rows.size() == 1);
    CHECK(rows.first().IsCollection == true);
    const QString details = DescribeQueryProvider(rows.first());
    CHECK(details.contains(QStringLiteral("AnyBlocker")) == true);
    CHECK(details.contains(QStringLiteral("Ludus.SceneQuery.Analytic")) == true);
    CHECK(details.contains(QStringLiteral("Ludus.SceneQuery.Field")) == true);
    CHECK(details.contains(QStringLiteral("generation1")) == true);
    CHECK(details.contains(QStringLiteral("Main/trace")) == true);
    CHECK(details.contains(QStringLiteral("metal: key1")) == true);
}
