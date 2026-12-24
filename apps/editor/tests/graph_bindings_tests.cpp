// World and scene graph bindings in the Editor (WB2, issue 3882): the binding model and its canvas plan, the
// Project Settings draft against the real project tools, and the Project Settings, World and canvas routes with
// Properties hidden. docs/development/render-graph-authoring.md#bind-a-graph-to-worlds-and-scenes documents the
// workflow these cases follow.
#include "internal/controller.h"
#include "internal/graph_binding_dialog.h"
#include "internal/graph_bindings.h"
#include "internal/graph_bindings_document.h"
#include "internal/graph_bindings_settings.h"
#include "internal/main_window.h"
#include "internal/project_explorer.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_job.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
using foundation::int32;

/// The project tools start Python for every read and save; a loaded CI host still answers well within this.
constexpr int32 TOOL_TIMEOUT_MILLISECONDS = 60000;
constexpr QLatin1StringView MAIN_ROOT{"graphs/Main/main.lurender.json"};
constexpr QLatin1StringView MENU_ROOT{"graphs/Menu/main.lurender.json"};
constexpr QLatin1StringView TITLE_WORLD{"title.world.json"};
constexpr QLatin1StringView ARENA_WORLD{"arena.world.json"};
constexpr QLatin1StringView STUDY_SCENE{"source/study.luscene.json"};
constexpr QLatin1StringView DEFAULT_CONFIGURATION{"Default"};
constexpr QLatin1StringView NIGHT_CONFIGURATION{"Night"};

GraphBindingScope World(QLatin1StringView path)
{
    return GraphBindingScope{ .Kind = GraphBindingTarget::World, .Path = QString(path) };
}

GraphBindingScope Scene(QLatin1StringView path)
{
    return GraphBindingScope{ .Kind = GraphBindingTarget::Scene, .Path = QString(path) };
}

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Copy the RG2 offscreen package as a project root package. With shouldAddNight its root also offers a Night
/// configuration, a copy of Default, so a binding can start with a configuration other than the default.
void WritePackage(const QDir& root, const QString& folder, bool shouldAddNight)
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    for (const QString& file : {QStringLiteral("rasterize.lurender.json"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/geometry.slang")})
    {
        WriteBytes(root.filePath(folder + QLatin1Char('/') + file), ReadBytes(source.filePath(file)));
    }
    QByteArray manifest = ReadBytes(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteBytes(root.filePath(folder + QStringLiteral("/main.lushader.json")), manifest);
    QJsonObject graph =
        QJsonDocument::fromJson(ReadBytes(source.filePath(QStringLiteral("main.lurender.json")))).object();
    if (shouldAddNight == true)
    {
        QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        QJsonObject night = configurations.first().toObject();
        night.insert(QStringLiteral("id"), QString(NIGHT_CONFIGURATION));
        configurations.append(night);
        graph.insert(QStringLiteral("configurations"), configurations);
    }
    WriteBytes(root.filePath(folder + QStringLiteral("/main.lurender.json")),
               QJsonDocument(graph).toJson(QJsonDocument::Indented));
}

/// A project with two root packages (Main; Menu with Default and Night), two Worlds and a standalone scene, and
/// no ludus.rendering.json yet. Returns the canonical project root.
QString StageProject(const QTemporaryDir& directory)
{
    const QString rootPath = QFileInfo(directory.path()).canonicalFilePath();
    const QDir root(rootPath);
    WriteBytes(root.filePath(QStringLiteral("ludus.project.json")),
               QByteArrayLiteral(R"json({"version":1,"name":"bindings","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    WritePackage(root, QStringLiteral("graphs/Main"), false);
    WritePackage(root, QStringLiteral("graphs/Menu"), true);
    const QByteArray world =
        ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"));
    WriteBytes(root.filePath(QString(TITLE_WORLD)), world);
    WriteBytes(root.filePath(QString(ARENA_WORLD)), world);
    WriteBytes(
        root.filePath(QString(STUDY_SCENE)),
        ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/diffraction/single-slit.luscene.json")));
    return rootPath;
}

ToolingPaths GetTooling()
{
    return ToolingPaths{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
}

void WaitForIdle(const GraphBindingsDocument& document)
{
    const bool isIdle =
        QTest::qWaitFor([&document]() { return document.IsLoaded() == true && document.IsBusy() == false; },
                        TOOL_TIMEOUT_MILLISECONDS);
    INFO(document.GetMessage().toStdString());
    REQUIRE(isIdle == true);
}

/// Shared {main, menu} starting with main/Default, the shape first setup proposes for the staged project.
GraphBindings MakeSharedBindings()
{
    GraphBindings bindings;
    bindings.IsPresent = true;
    bindings.Graphs = {GraphBindingRoot{ .Key = QStringLiteral("main"), .Path = QString(MAIN_ROOT) },
                       GraphBindingRoot{ .Key = QStringLiteral("menu"), .Path = QString(MENU_ROOT) }};
    bindings.Shared = GraphBindingChoice
    {
        .Allowed = {QStringLiteral("main"), QStringLiteral("menu")},
        .DefaultGraph = QStringLiteral("main"),
        .DefaultConfiguration = QString(DEFAULT_CONFIGURATION),
    };
    return bindings;
}

/// Project facts for the staged project, as describe-bindings reports them.
GraphBindingProject MakeProjectFacts()
{
    GraphBindingProject project;
    project.Roots = {GraphBindingRootInfo
    {
        .Key = GetEngineRasterGraphKey(),
        .Path = {},
        .DefaultConfiguration = GetEngineRasterConfiguration(),
        .Configurations = {GetEngineRasterConfiguration()},
        .Error = {},
    },
                     GraphBindingRootInfo
                     {
                         .Key = QStringLiteral("main"),
                         .Path = QString(MAIN_ROOT),
                         .DefaultConfiguration = QString(DEFAULT_CONFIGURATION),
                         .Configurations = {QString(DEFAULT_CONFIGURATION)},
                         .Error = {},
                     },
                     GraphBindingRootInfo
                     {
                         .Key = QStringLiteral("menu"),
                         .Path = QString(MENU_ROOT),
                         .DefaultConfiguration = QString(DEFAULT_CONFIGURATION),
                         .Configurations = {QString(DEFAULT_CONFIGURATION), QString(NIGHT_CONFIGURATION)},
                         .Error = {},
                     }};
    project.Worlds = {QString(ARENA_WORLD), QString(TITLE_WORLD)};
    project.Scenes = {QString(STUDY_SCENE)};
    project.Proposal = MakeSharedBindings();
    return project;
}

const GraphBindingChange* FindChangeOrNull(const GraphBindingPlan& plan, const GraphBindingScope& scope)
{
    for (const GraphBindingChange& change : plan.Changes)
    {
        if (change.Scope == scope)
        {
            return &change;
        }
    }
    return nullptr;
}

QDir GetProjectDirectory(const GraphBindingsDocument& document)
{
    return QDir(document.GetProjectRoot());
}

QString GetBindingsPath(const GraphBindingsDocument& document)
{
    return GetProjectDirectory(document).filePath(GetGraphBindingsFileName());
}

/// Run one project tools request to completion through the Editor's job and copy its result.
RenderGraphJobResult RunJob(const RenderGraphJobRequest& request)
{
    RenderGraphJob job;
    RenderGraphJobResult result;
    QObject::connect(&job, &RenderGraphJob::Finished, [&result](const RenderGraphJobResult& response) {
        result = response;
    });
    REQUIRE(job.Start(GetTooling(), request) == true);
    REQUIRE(QTest::qWaitFor([&job]() { return job.IsActive() == false; }, TOOL_TIMEOUT_MILLISECONDS) == true);
    return result;
}

/// The bindings the tools resolve for one target: {graph, configuration, allowed}.
QJsonObject Resolve(const QString& projectRoot, const GraphBindingScope& scope)
{
    const RenderGraphJobResult result = RunJob(MakeGraphBindingRequest(projectRoot, scope.Kind, scope.Path));
    INFO(result.Message.toStdString());
    REQUIRE(result.IsSuccessful == true);
    return result.Payload.value(QStringLiteral("bindings")).toObject();
}

QAction* FindAction(const QObject& owner, const QString& name)
{
    QAction* actionOrNull = owner.findChild<QAction*>(name);
    REQUIRE(actionOrNull != nullptr);
    return actionOrNull;
}

template <typename T>
T* FindWidget(const QObject& owner, const QString& name)
{
    T* widgetOrNull = owner.findChild<T*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}

/// The staged project open in a shown main window with Properties hidden, its bindings described.
struct EditorFixture final
{
    QTemporaryDir Project;
    QTemporaryDir Settings;
    QString Root = StageProject(Project);
    EditorController Controller{GetTooling(), nullptr, Settings.filePath(QStringLiteral("recent.json"))};
    MainWindow Window{&Controller, nullptr, Settings.filePath(QStringLiteral("workspace.json"))};

    EditorFixture()
    {
        Window.show();
        Controller.OpenProject(QDir(Root).filePath(QStringLiteral("ludus.project.json")));
        FindWidget<QDockWidget>(Window, QStringLiteral("propertiesDock"))->hide();
        QApplication::processEvents();
        WaitForIdle(GetDocument());
    }

    [[nodiscard]] GraphBindingsDocument& GetDocument() const
    {
        GraphBindingsDocument* documentOrNull = Window.findChild<GraphBindingsDocument*>();
        REQUIRE(documentOrNull != nullptr);
        return *documentOrNull;
    }

    [[nodiscard]] GraphBindingsSettings& GetSettings() const
    {
        GraphBindingsSettings* settingsOrNull = Window.findChild<GraphBindingsSettings*>();
        REQUIRE(settingsOrNull != nullptr);
        return *settingsOrNull;
    }

    [[nodiscard]] RendererWorkspace& GetRenderer() const
    {
        RendererWorkspace* rendererOrNull = Window.findChild<RendererWorkspace*>();
        REQUIRE(rendererOrNull != nullptr);
        return *rendererOrNull;
    }

    [[nodiscard]] WorldWorkspace& GetWorld() const
    {
        WorldWorkspace* worldOrNull = Window.findChild<WorldWorkspace*>();
        REQUIRE(worldOrNull != nullptr);
        return *worldOrNull;
    }

    /// Open the canvas background menu of the shown root graph and choose Bind to World or Scene….
    [[nodiscard]] GraphBindingDialog& OpenBindDialog() const
    {
        RenderGraphCanvas& canvas = GetRenderer().GetCanvas();
        QTimer::singleShot(0, &Window, [this]() {
            QMenu* menuOrNull = GetRenderer().findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
            REQUIRE(menuOrNull != nullptr);
            QAction* bind = FindAction(*menuOrNull, QStringLiteral("renderGraphBindToTargets"));
            REQUIRE(bind->isEnabled() == true);
            menuOrNull->close();
            bind->trigger();
        });
        const QPoint point = canvas.viewport()->rect().bottomRight() - QPoint(20, 20);
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QCoreApplication::sendEvent(canvas.viewport(), &context);
        QApplication::processEvents();
        // A closed dialog deletes itself later; take the one that is open now.
        GraphBindingDialog* dialogOrNull = nullptr;
        for (GraphBindingDialog* candidate : Window.findChildren<GraphBindingDialog*>())
        {
            if (candidate->isVisible() == true)
            {
                dialogOrNull = candidate;
            }
        }
        REQUIRE(dialogOrNull != nullptr);
        return *dialogOrNull;
    }
};
} // namespace

TEST_CASE("Graph binding scopes and documents round-trip", "[editor][world-graph-bindings]")
{
    for (const GraphBindingScope& scope : {GraphBindingScope{}, World(TITLE_WORLD), Scene(STUDY_SCENE)})
    {
        GraphBindingScope parsed;
        REQUIRE(ParseGraphBindingScopeKey(GetGraphBindingScopeKey(scope), parsed) == true);
        CHECK(parsed == scope);
    }
    GraphBindingScope ignored;
    CHECK(ParseGraphBindingScopeKey(QStringLiteral("level:title.world.json"), ignored) == false);

    GraphBindings bindings = MakeSharedBindings();
    QString error;
    REQUIRE(CustomizeGraphBindingTarget(bindings, World(TITLE_WORLD), error) == true);
    REQUIRE(SetDefaultGraphChoice(bindings,
                                  World(TITLE_WORLD),
                                  QStringLiteral("menu"),
                                  QString(NIGHT_CONFIGURATION),
                                  error) == true);
    REQUIRE(AddGraphChoice(bindings, Scene(STUDY_SCENE), GetEngineRasterGraphKey(), {}, error) == false);
    REQUIRE(CustomizeGraphBindingTarget(bindings, Scene(STUDY_SCENE), error) == true);
    REQUIRE(AddGraphChoice(bindings, Scene(STUDY_SCENE), GetEngineRasterGraphKey(), {}, error) == true);
    GraphBindings parsed;
    INFO(error.toStdString());
    REQUIRE(ParseGraphBindings(WriteGraphBindings(bindings), parsed, error) == true);
    CHECK(parsed == bindings);
}

TEST_CASE("Graph binding edits refuse to leave a list without its start, naming the repair",
          "[editor][world-graph-bindings]")
{
    GraphBindings bindings = MakeSharedBindings();
    QString error;
    CHECK(RemoveGraphChoice(bindings, {}, QStringLiteral("main"), error) == false);
    CHECK(error.contains(QStringLiteral("default first")) == true);
    CHECK(RemoveGraphRoot(bindings, QStringLiteral("main"), error) == false);
    CHECK(error.contains(QStringLiteral("Shared choices")) == true);
    // A graph that is no list's start or only choice can go; its root then disappears too.
    REQUIRE(RemoveGraphRoot(bindings, QStringLiteral("menu"), error) == true);
    CHECK(bindings.Shared.Allowed == QStringList{QStringLiteral("main")});
    CHECK(bindings.IsKnownGraph(QStringLiteral("menu")) == false);
    CHECK(RemoveGraphChoice(bindings, {}, QStringLiteral("main"), error) == false);
    // A World row can be retargeted after its file moved, and returns to inheritance.
    REQUIRE(CustomizeGraphBindingTarget(bindings, World(TITLE_WORLD), error) == true);
    REQUIRE(RetargetGraphBinding(bindings, World(TITLE_WORLD), World(ARENA_WORLD), error) == true);
    CHECK(bindings.FindRowOrNull(World(TITLE_WORLD)) == nullptr);
    CHECK(bindings.FindRowOrNull(World(ARENA_WORLD)) != nullptr);
    REQUIRE(UseSharedGraphChoices(bindings, World(ARENA_WORLD), error) == true);
    CHECK(bindings.Targets.isEmpty() == true);
}

TEST_CASE("Making a project-wide graph exclusive lists every target that loses it and keeps unrelated defaults",
          "[editor][world-graph-bindings]")
{
    const GraphBindingProject project = MakeProjectFacts();
    GraphBindings bindings = MakeSharedBindings();
    QString error;
    // The arena keeps its own list with both graphs and Main as its start; making Menu exclusive must not move it.
    REQUIRE(CustomizeGraphBindingTarget(bindings, World(ARENA_WORLD), error) == true);
    const GraphBindingRequest request
    {
        .Key = QStringLiteral("menu"),
        .RootPath = {},
        .Selected = {World(TITLE_WORLD)},
        .IsExclusive = true,
        .ShouldMakeDefault = true,
        .Configuration = QString(NIGHT_CONFIGURATION),
        .Replacements = {},
    };
    const GraphBindingPlan plan = PlanGraphBinding(bindings, project, request);
    INFO(plan.Error.toStdString());
    REQUIRE(plan.CanApply() == true);
    // Shared, the arena row and the inheriting scene lose Menu; the title World gains its own row with it.
    const GraphBindingChange* sharedOrNull = FindChangeOrNull(plan, {});
    const GraphBindingChange* arenaOrNull = FindChangeOrNull(plan, World(ARENA_WORLD));
    const GraphBindingChange* titleOrNull = FindChangeOrNull(plan, World(TITLE_WORLD));
    const GraphBindingChange* sceneOrNull = FindChangeOrNull(plan, Scene(STUDY_SCENE));
    REQUIRE(sharedOrNull != nullptr);
    REQUIRE(arenaOrNull != nullptr);
    REQUIRE(titleOrNull != nullptr);
    REQUIRE(sceneOrNull != nullptr);
    CHECK(sharedOrNull->WasAvailable == true);
    CHECK(sharedOrNull->IsAvailable == false);
    CHECK(sharedOrNull->DefaultBefore == sharedOrNull->DefaultAfter);
    CHECK(arenaOrNull->IsAvailable == false);
    CHECK(arenaOrNull->DefaultBefore == arenaOrNull->DefaultAfter);
    CHECK(sceneOrNull->IsInheritedAfter == true);
    CHECK(sceneOrNull->IsAvailable == false);
    CHECK(titleOrNull->IsInheritedBefore == true);
    CHECK(titleOrNull->IsInheritedAfter == false);
    CHECK(titleOrNull->IsAvailable == true);
    CHECK(titleOrNull->DefaultAfter.contains(NIGHT_CONFIGURATION) == true);
    const GraphBindingRow* titleRowOrNull = plan.Result.FindRowOrNull(World(TITLE_WORLD));
    REQUIRE(titleRowOrNull != nullptr);
    CHECK(titleRowOrNull->Choice.DefaultGraph == QStringLiteral("menu"));
    CHECK(plan.Result.Shared.DefaultGraph == QStringLiteral("main"));
    CHECK(plan.Result.FindRowOrNull(World(ARENA_WORLD))->Choice.DefaultGraph == QStringLiteral("main"));
}

TEST_CASE("Removing a list's starting graph waits for a chosen replacement", "[editor][world-graph-bindings]")
{
    const GraphBindingProject project = MakeProjectFacts();
    GraphBindings bindings = MakeSharedBindings();
    QString error;
    REQUIRE(SetDefaultGraphChoice(bindings, {}, QStringLiteral("menu"), QString(DEFAULT_CONFIGURATION), error) == true);
    GraphBindingRequest request
    {
        .Key = QStringLiteral("menu"),
        .RootPath = {},
        .Selected = {World(TITLE_WORLD)},
        .IsExclusive = true,
        .ShouldMakeDefault = false,
        .Configuration = {},
        .Replacements = {},
    };
    GraphBindingPlan plan = PlanGraphBinding(bindings, project, request);
    CHECK(plan.CanApply() == false);
    REQUIRE(plan.MissingReplacements.size() == 1);
    CHECK(plan.MissingReplacements.first().IsShared() == true);
    // The inheriting arena would lose its start through the shared choices, so the preview flags it too.
    const GraphBindingChange* arenaOrNull = FindChangeOrNull(plan, World(ARENA_WORLD));
    REQUIRE(arenaOrNull != nullptr);
    CHECK(arenaOrNull->IsReplacementNeeded == true);
    request.Replacements = {{GetGraphBindingScopeKey({}), QStringLiteral("main")}};
    plan = PlanGraphBinding(bindings, project, request);
    REQUIRE(plan.CanApply() == true);
    CHECK(plan.Result.Shared.DefaultGraph == QStringLiteral("main"));
    CHECK(plan.Result.Shared.DefaultConfiguration == DEFAULT_CONFIGURATION);
    CHECK(plan.Result.FindRowOrNull(World(TITLE_WORLD))->Choice.DefaultGraph == QStringLiteral("menu"));
}

TEST_CASE("A menu-only graph and a graph shared by two Worlds bind without touching other targets",
          "[editor][world-graph-bindings]")
{
    const GraphBindingProject project = MakeProjectFacts();
    GraphBindings bindings = MakeSharedBindings();
    QString error;
    REQUIRE(RemoveGraphRoot(bindings, QStringLiteral("menu"), error) == true);

    // Menu-only: a new root declared for the title World alone, which starts with it.
    const GraphBindingPlan menuOnly = PlanGraphBinding(bindings,
                                                       project,
                                                       GraphBindingRequest
                                                       {
                                                           .Key = QStringLiteral("menu"),
                                                           .RootPath = QString(MENU_ROOT),
                                                           .Selected = {World(TITLE_WORLD)},
                                                           .IsExclusive = true,
                                                           .ShouldMakeDefault = true,
                                                           .Configuration = {},
                                                           .Replacements = {},
                                                       });
    INFO(menuOnly.Error.toStdString());
    REQUIRE(menuOnly.CanApply() == true);
    CHECK(menuOnly.Result.GetRootPath(QStringLiteral("menu")) == MENU_ROOT);
    CHECK(menuOnly.Result.Shared == bindings.Shared);
    CHECK(menuOnly.Result.GetEffectiveChoice(World(TITLE_WORLD)).DefaultGraph == QStringLiteral("menu"));
    CHECK(menuOnly.Result.GetEffectiveChoice(World(TITLE_WORLD)).DefaultConfiguration == DEFAULT_CONFIGURATION);
    CHECK(menuOnly.Result.GetEffectiveChoice(World(ARENA_WORLD)).Allowed.contains(QStringLiteral("menu")) == false);
    CHECK(FindGraphBindingUses(menuOnly.Result, QStringLiteral("menu"), project.GetTargets()).size() == 1);

    // Shared by two Worlds: both can select it, neither starts with it, the scene keeps the shared choices.
    const GraphBindingPlan twoWorlds = PlanGraphBinding(bindings,
                                                        project,
                                                        GraphBindingRequest
                                                        {
                                                            .Key = QStringLiteral("menu"),
                                                            .RootPath = QString(MENU_ROOT),
                                                            .Selected = {World(TITLE_WORLD), World(ARENA_WORLD)},
                                                            .IsExclusive = false,
                                                            .ShouldMakeDefault = false,
                                                            .Configuration = {},
                                                            .Replacements = {},
                                                        });
    REQUIRE(twoWorlds.CanApply() == true);
    for (const GraphBindingScope& world : {World(TITLE_WORLD), World(ARENA_WORLD)})
    {
        const GraphBindingChoice& choice = twoWorlds.Result.GetEffectiveChoice(world);
        CHECK(choice.Allowed == QStringList{QStringLiteral("main"), QStringLiteral("menu")});
        CHECK(choice.DefaultGraph == QStringLiteral("main"));
    }
    CHECK(twoWorlds.Result.FindRowOrNull(Scene(STUDY_SCENE)) == nullptr);
    CHECK(twoWorlds.Result.Shared == bindings.Shared);
    const QVector<GraphBindingUse> uses =
        FindGraphBindingUses(twoWorlds.Result, QStringLiteral("menu"), project.GetTargets());
    REQUIRE(uses.size() == 2);
    CHECK(uses.first().IsInherited == false);

    // A request without targets is explained instead of applied.
    const GraphBindingPlan empty = PlanGraphBinding(bindings,
                                                    project,
                                                    GraphBindingRequest
                                                    {
                                                        .Key = QStringLiteral("main"),
                                                        .RootPath = {},
                                                        .Selected = {},
                                                        .IsExclusive = false,
                                                        .ShouldMakeDefault = false,
                                                        .Configuration = {},
                                                        .Replacements = {},
                                                    });
    CHECK(empty.CanApply() == false);
    CHECK(empty.Error.isEmpty() == false);
}

TEST_CASE("The bindings draft saves through the project tools and survives external edits and reopen",
          "[editor][world-graph-bindings]")
{
    QTemporaryDir directory;
    const QString root = StageProject(directory);
    GraphBindingsDocument document(GetTooling());
    document.SetProject(root);
    WaitForIdle(document);
    REQUIRE(document.GetUnavailableReason().isEmpty() == true);
    // First setup proposes today's discovery: both packages as shared choices, the legacy start kept.
    CHECK(document.GetSaved().IsPresent == false);
    const GraphBindings& proposal = document.GetProject().Proposal;
    CHECK(proposal.GetRootPath(QStringLiteral("main")) == MAIN_ROOT);
    CHECK(proposal.GetRootPath(QStringLiteral("menu")) == MENU_ROOT);
    CHECK(proposal.Shared.Allowed.contains(proposal.Shared.DefaultGraph) == true);
    CHECK(document.GetProject().Worlds == QStringList{QString(ARENA_WORLD), QString(TITLE_WORLD)});
    CHECK(document.GetProject().Scenes == QStringList{QString(STUDY_SCENE)});
    const GraphBindingRootInfo* menuOrNull = document.GetProject().FindRootOrNull(QStringLiteral("menu"));
    REQUIRE(menuOrNull != nullptr);
    CHECK(menuOrNull->Configurations.contains(NIGHT_CONFIGURATION) == true);

    QString error;
    GraphBindings draft = document.GetEditableDraft();
    REQUIRE(CustomizeGraphBindingTarget(draft, World(TITLE_WORLD), error) == true);
    REQUIRE(
        SetDefaultGraphChoice(draft, World(TITLE_WORLD), QStringLiteral("menu"), QString(NIGHT_CONFIGURATION), error) ==
        true);
    REQUIRE(document.Edit(draft, "Customize Target Bindings", error) == true);
    CHECK(document.IsDirty() == true);
    CHECK(QFileInfo::exists(GetBindingsPath(document)) == false);
    REQUIRE(document.Save() == true);
    WaitForIdle(document);
    INFO(document.GetMessage().toStdString());
    REQUIRE(document.HasFailed() == false);
    CHECK(document.IsDirty() == false);
    CHECK(document.GetSaved() == draft);
    // The runtime resolver reads what the Editor saved.
    const QJsonObject resolved = Resolve(root, World(TITLE_WORLD));
    CHECK(resolved.value(QStringLiteral("graph")).toString() == QStringLiteral("menu"));
    CHECK(resolved.value(QStringLiteral("configuration")).toString() == NIGHT_CONFIGURATION);

    // A clean draft follows an external edit.
    QJsonObject external = WriteGraphBindings(draft);
    QJsonObject shared = external.value(QStringLiteral("shared")).toObject();
    shared.insert(QStringLiteral("default"),
                  QJsonObject{{QStringLiteral("graph"), QStringLiteral("menu")},
                              {QStringLiteral("configuration"), QString(NIGHT_CONFIGURATION)}});
    external.insert(QStringLiteral("shared"), shared);
    WriteBytes(GetBindingsPath(document), QJsonDocument(external).toJson());
    document.CheckForExternalChanges();
    REQUIRE(QTest::qWaitFor([&document]() { return document.GetSaved().Shared.DefaultGraph == QStringLiteral("menu"); },
                            TOOL_TIMEOUT_MILLISECONDS) == true);
    WaitForIdle(document);
    CHECK(document.IsDirty() == false);
    CHECK(document.GetDraft().Shared.DefaultConfiguration == NIGHT_CONFIGURATION);

    // A dirty draft is kept when the file changes; Save refuses until the author replaces the file.
    draft = document.GetDraft();
    REQUIRE(UseSharedGraphChoices(draft, World(TITLE_WORLD), error) == true);
    REQUIRE(document.Edit(draft, "Use Shared Choices", error) == true);
    const QByteArray otherEdit = QJsonDocument(WriteGraphBindings(MakeSharedBindings())).toJson();
    WriteBytes(GetBindingsPath(document), otherEdit);
    document.CheckForExternalChanges();
    REQUIRE(QTest::qWaitFor([&document]() { return document.HasExternalChange() == true; },
                            TOOL_TIMEOUT_MILLISECONDS) == true);
    CHECK(document.GetDraft() == draft);
    CHECK(document.Save() == false);
    CHECK(document.GetMessage().contains(QStringLiteral("changed")) == true);
    CHECK(ReadBytes(GetBindingsPath(document)) == otherEdit);
    // Undo and Redo walk the same draft history.
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD)) != nullptr);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft() == draft);
    const bool hasReplaced = document.SaveAndWait(true);
    INFO(document.GetMessage().toStdString());
    REQUIRE(hasReplaced == true);
    CHECK(document.HasExternalChange() == false);
    CHECK(document.IsDirty() == false);

    // Reopening reads what was saved.
    GraphBindingsDocument reopened(GetTooling());
    reopened.SetProject(root);
    WaitForIdle(reopened);
    CHECK(reopened.GetSaved() == draft);
    CHECK(reopened.GetHistory().CanUndo() == false);
}

TEST_CASE("A rejected bindings save keeps the file and the draft and names the field to repair",
          "[editor][world-graph-bindings]")
{
    QTemporaryDir directory;
    const QString root = StageProject(directory);
    GraphBindingsDocument document(GetTooling());
    document.SetProject(root);
    WaitForIdle(document);
    // Binding edits never rewrite the Worlds they name.
    const QByteArray world = ReadBytes(QDir(root).filePath(QString(TITLE_WORLD)));
    QString error;
    GraphBindings draft = document.GetEditableDraft();
    REQUIRE(CustomizeGraphBindingTarget(draft, World(QLatin1StringView("moved/title.world.json")), error) == true);
    REQUIRE(document.Edit(draft, "Customize Target Bindings", error) == true);
    REQUIRE(document.Save() == true);
    WaitForIdle(document);
    CHECK(document.HasFailed() == true);
    CHECK(document.GetFailedField().startsWith(QStringLiteral("targets[0]")) == true);
    CHECK(document.GetMessage().isEmpty() == false);
    CHECK(QFileInfo::exists(GetBindingsPath(document)) == false);
    CHECK(document.GetDraft() == draft);
    CHECK(document.IsDirty() == true);
    // Retarget repairs the row; the next save succeeds and clears the failure.
    REQUIRE(
        RetargetGraphBinding(draft, World(QLatin1StringView("moved/title.world.json")), World(TITLE_WORLD), error) ==
        true);
    REQUIRE(document.Edit(draft, "Rebind Target", error) == true);
    REQUIRE(document.SaveAndWait() == true);
    CHECK(document.HasFailed() == false);
    CHECK(document.GetSaved() == draft);
    CHECK(ReadBytes(QDir(root).filePath(QString(TITLE_WORLD))) == world);
}

TEST_CASE("Project Settings sets up and edits bindings from the keyboard with Undo, Redo, Discard and Save",
          "[editor][world-graph-bindings][shell]")
{
    EditorFixture editor;
    GraphBindingsDocument& document = editor.GetDocument();
    GraphBindingsSettings& settings = editor.GetSettings();
    editor.Window.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&editor.Window) == true);
    FindAction(editor.Window, QStringLiteral("project.settings"))->trigger();
    QApplication::processEvents();
    REQUIRE(settings.isVisible() == true);
    QPushButton* setUp = FindWidget<QPushButton>(settings, QStringLiteral("graphBindingSetUp"));
    REQUIRE(setUp->isEnabled() == true);
    QTest::mouseClick(setUp, Qt::LeftButton);
    REQUIRE(document.GetDraft().IsPresent == true);
    CHECK(document.GetDraft() == document.GetProject().Proposal);
    CHECK(document.IsDirty() == true);

    // The title World inherits until customized; then its list is its own.
    REQUIRE(settings.SelectScope(World(TITLE_WORLD)) == true);
    QTest::mouseClick(FindWidget<QPushButton>(settings, QStringLiteral("graphBindingCustomize")), Qt::LeftButton);
    REQUIRE(document.GetDraft().FindRowOrNull(World(TITLE_WORLD)) != nullptr);
    const GraphBindingChoice customized = document.GetDraft().FindRowOrNull(World(TITLE_WORLD))->Choice;
    const QString removable =
        customized.Allowed.first() == customized.DefaultGraph ? customized.Allowed.last() : customized.Allowed.first();
    REQUIRE(removable != customized.DefaultGraph);

    // Return moves from the target list to its graphs, Delete removes the selected graph.
    settings.FocusTargets();
    QListWidget* targets = FindWidget<QListWidget>(settings, QStringLiteral("graphBindingTargets"));
    QListWidget* choices = FindWidget<QListWidget>(settings, QStringLiteral("graphBindingChoices"));
    QTest::keyClick(targets, Qt::Key_Return);
    CHECK(choices->hasFocus() == true);
    REQUIRE(settings.SelectChoice(customized.DefaultGraph) == true);
    QTest::keyClick(choices, Qt::Key_Delete);
    CHECK(settings.GetFeedback().contains(QStringLiteral("default")) == true);
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD))->Choice == customized);
    REQUIRE(settings.SelectChoice(removable) == true);
    QTest::keyClick(choices, Qt::Key_Delete);
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD))->Choice.Allowed.contains(removable) == false);

    // Undo and Redo in the Edit menu act on the binding history while focus is in the section.
    REQUIRE(settings.ContainsFocus() == true);
    QAction* undo = FindAction(editor.Window, QStringLiteral("document.undo"));
    QAction* redo = FindAction(editor.Window, QStringLiteral("document.redo"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD))->Choice == customized);
    REQUIRE(redo->isEnabled() == true);
    redo->trigger();
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD))->Choice.Allowed.contains(removable) == false);

    // Save writes the file; a later edit can be discarded back to it.
    QTest::mouseClick(FindWidget<QPushButton>(settings, QStringLiteral("graphBindingSave")), Qt::LeftButton);
    WaitForIdle(document);
    INFO(document.GetMessage().toStdString());
    REQUIRE(document.HasFailed() == false);
    REQUIRE(QFileInfo::exists(GetBindingsPath(document)) == true);
    const GraphBindings saved = document.GetSaved();
    CHECK(saved == document.GetDraft());
    QTest::mouseClick(FindWidget<QPushButton>(settings, QStringLiteral("graphBindingUseShared")), Qt::LeftButton);
    CHECK(document.IsDirty() == true);
    QTest::mouseClick(FindWidget<QPushButton>(settings, QStringLiteral("graphBindingDiscard")), Qt::LeftButton);
    CHECK(document.IsDirty() == false);
    CHECK(document.GetDraft() == saved);
    CHECK(Resolve(editor.Root, World(TITLE_WORLD)).value(QStringLiteral("allowed")).toArray().contains(removable) ==
          false);
}

TEST_CASE("A World's Render Graphs menu customizes and restores its bindings and keeps its World draft",
          "[editor][world-graph-bindings][shell]")
{
    EditorFixture editor;
    GraphBindingsDocument& document = editor.GetDocument();
    WorldWorkspace& world = editor.GetWorld();
    REQUIRE(world.Open(QDir(editor.Root).filePath(QString(TITLE_WORLD))) == true);
    REQUIRE(world.Dirty() == false);
    FindAction(editor.Window, QStringLiteral("worldCreateCube"))->trigger();
    REQUIRE(world.Dirty() == true);
    // Without a file, customizing sets bindings up from today's discovery in the same undoable edit.
    FindAction(editor.Window, QStringLiteral("worldCustomizeGraphBindings"))->trigger();
    REQUIRE(document.GetDraft().IsPresent == true);
    REQUIRE(document.GetDraft().FindRowOrNull(World(TITLE_WORLD)) != nullptr);
    CHECK(document.GetHistory().Revision() > 0);
    CHECK(editor.GetSettings().GetSelectedScope() == World(TITLE_WORLD));
    CHECK(editor.GetSettings().isVisible() == true);
    CHECK(world.Dirty() == true);
    FindAction(editor.Window, QStringLiteral("worldUseSharedGraphChoices"))->trigger();
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD)) == nullptr);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft().FindRowOrNull(World(TITLE_WORLD)) != nullptr);
    CHECK(world.Dirty() == true);
}

TEST_CASE("The graph canvas binds its root to a World and a scene with Properties hidden",
          "[editor][world-graph-bindings][shell]")
{
    EditorFixture editor;
    GraphBindingsDocument& document = editor.GetDocument();
    RendererWorkspace& renderer = editor.GetRenderer();
    REQUIRE(renderer.OpenGraph(QDir(editor.Root).filePath(QString(MENU_ROOT))) == true);
    // Opening a graph with World rendering on turns Live Preview on, and the build it cancelled still reports later.
    // A finishing build rewrites the status line, so stop live builds and let the last one report before binding.
    renderer.SetLivePreview(false);
    REQUIRE(QTest::qWaitFor([&renderer]() { return renderer.IsBuildPending() == false; }, TOOL_TIMEOUT_MILLISECONDS) ==
            true);
    const bool wasGraphDirty = renderer.IsDirty();

    // Cancel leaves the draft alone.
    GraphBindingDialog& cancelled = editor.OpenBindDialog();
    cancelled.SetSelected({World(TITLE_WORLD)});
    cancelled.reject();
    QApplication::processEvents();
    CHECK(document.GetDraft().IsPresent == false);
    CHECK(document.IsDirty() == false);

    // Menu becomes exclusive to the title World and the scene, starting with Night. Shared lose it, so the
    // arena, which inherits, loses it too, and the preview lists all of them before anything changes.
    GraphBindingDialog& dialog = editor.OpenBindDialog();
    CHECK(dialog.GetKey() == QStringLiteral("menu"));
    dialog.SetSelected({World(TITLE_WORLD), Scene(STUDY_SCENE)});
    dialog.SetExclusive(true);
    dialog.SetMakeDefault(true, QString(NIGHT_CONFIGURATION));
    const GraphBindingPlan& plan = dialog.GetPlan();
    REQUIRE(FindChangeOrNull(plan, {}) != nullptr);
    REQUIRE(FindChangeOrNull(plan, World(ARENA_WORLD)) != nullptr);
    CHECK(FindChangeOrNull(plan, World(ARENA_WORLD))->IsAvailable == false);
    QListWidget* preview = FindWidget<QListWidget>(dialog, QStringLiteral("graphBindingDialogPreview"));
    CHECK(preview->count() >= plan.Changes.size());
    if (plan.MissingReplacements.isEmpty() == false)
    {
        // The shared choices started with Menu: Apply is refused in the dialog until a replacement is chosen.
        CHECK(dialog.Apply() == false);
        CHECK(dialog.GetError().isEmpty() == false);
        CHECK(dialog.isVisible() == true);
        CHECK(document.GetDraft().IsPresent == false);
        REQUIRE(dialog.SetReplacement({}, QStringLiteral("main")) == true);
    }
    REQUIRE(dialog.Apply() == true);
    QApplication::processEvents();
    const GraphBindings& draft = document.GetDraft();
    REQUIRE(draft.IsPresent == true);
    CHECK(draft.Shared.Allowed.contains(QStringLiteral("menu")) == false);
    for (const GraphBindingScope& target : {World(TITLE_WORLD), Scene(STUDY_SCENE)})
    {
        const GraphBindingRow* rowOrNull = draft.FindRowOrNull(target);
        REQUIRE(rowOrNull != nullptr);
        CHECK(rowOrNull->Choice.DefaultGraph == QStringLiteral("menu"));
        CHECK(rowOrNull->Choice.DefaultConfiguration == NIGHT_CONFIGURATION);
    }
    CHECK(draft.GetEffectiveChoice(World(ARENA_WORLD)).Allowed.contains(QStringLiteral("menu")) == false);
    CHECK(renderer.IsDirty() == wasGraphDirty);
    CHECK(renderer.GetStatusText().contains(QStringLiteral("Bound menu")) == true);

    // The bound configuration cannot be renamed or deleted while a list starts with it.
    // Opening the graph starts a validation job; configuration edits wait for it.
    REQUIRE(QTest::qWaitFor([&renderer]() { return renderer.CanCreateSubgraph() == true; },
                            TOOL_TIMEOUT_MILLISECONDS) == true);
    renderer.SetConfiguration(QString(NIGHT_CONFIGURATION));
    REQUIRE(renderer.SelectNode(QStringLiteral("main.lurender.json"), QString(NIGHT_CONFIGURATION), {}) == true);
    CHECK(renderer.RemoveSelectedConfiguration() == false);
    INFO(renderer.GetStatusText().toStdString());
    CHECK(renderer.GetStatusText().contains(QStringLiteral("starting configuration of these graph bindings")) == true);
    CHECK(renderer.GetStatusText().contains(QStringLiteral("World title.world.json")) == true);
    CHECK(renderer.GetStatusText().contains(QStringLiteral("Scene source/study.luscene.json")) == true);
    CHECK(renderer.RenameSelectedConfiguration(QStringLiteral("Dusk")) == false);
    CHECK(renderer.GetStatusText().contains(QStringLiteral("starting configuration of these graph bindings")) == true);
    CHECK(renderer.GetConfigurations().contains(NIGHT_CONFIGURATION) == true);
    CHECK(renderer.IsDirty() == wasGraphDirty);

    // One Undo removes the whole binding.
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft().IsPresent == false);
}

TEST_CASE("The Editor cooks bound graph choices through the project tools and keeps the last good package",
          "[editor][world-graph-bindings]")
{
    // WB4 (issue 3884): Engine Raster choices cook without shader tools, so the job runs on every host.
    QTemporaryDir directory;
    const QString root = StageProject(directory);
    const QByteArray document = QByteArrayLiteral(R"json({"version":1,
"graphs":{"main":"graphs/Main/main.lurender.json","menu":"graphs/Menu/main.lurender.json"},
"shared":{"allowed":["engine:raster"],"default":{"graph":"engine:raster","configuration":"Default"}},
"targets":[{"world":"title.world.json","allowed":["menu"],"default":{"graph":"menu","configuration":"Night"}}]})json");
    const RenderGraphJobResult saved = RunJob(MakeGraphBindingSaveRequest(root, document));
    INFO(saved.Message.toStdString());
    REQUIRE(saved.IsSuccessful == true);

    QTemporaryDir output;
    const QString cooked = QDir(output.path()).filePath(QStringLiteral("bound"));
    const RenderGraphJobResult result = RunJob(MakeGraphBindingCookRequest(root, cooked, {QString(ARENA_WORLD)}, {}));
    INFO(result.Message.toStdString());
    REQUIRE(result.IsSuccessful == true);
    const QJsonObject report = result.Payload.value(QStringLiteral("bound_graphs")).toObject();
    CHECK(report.value(QStringLiteral("scope")).toString() == QStringLiteral("targets"));
    CHECK(report.value(QStringLiteral("graphs")).toArray() == QJsonArray{GetEngineRasterGraphKey()});
    CHECK(report.value(QStringLiteral("artifacts")).toInt() == 0);
    CHECK(report.value(QStringLiteral("binding")).toObject().value(QStringLiteral("source")).toString() ==
          QStringLiteral("file"));
    const QString pointer = QDir(cooked).filePath(QStringLiteral("current.json"));
    const QByteArray published = ReadBytes(pointer);

    // Menu is bound only to the title World: the arena may not select it, and the package is unchanged.
    const RenderGraphJobResult denied = RunJob(MakeGraphBindingCookRequest(root,
                                                                           cooked,
                                                                           {QString(ARENA_WORLD)},
                                                                           {},
                                                                           QStringLiteral("menu"),
                                                                           QString(DEFAULT_CONFIGURATION)));
    CHECK(denied.IsSuccessful == false);
    CHECK(denied.Code == QStringLiteral("RenderGraphBinding"));
    CHECK(denied.Message.contains(QStringLiteral("'menu' is unavailable")) == true);
    const RenderGraphJobResult mixed = RunJob(MakeGraphBindingCookRequest(root,
                                                                          cooked,
                                                                          {QString(ARENA_WORLD), QString(TITLE_WORLD)},
                                                                          {},
                                                                          GetEngineRasterGraphKey()));
    CHECK(mixed.Code == QStringLiteral("RenderGraphBindingCookMixed"));
    CHECK(ReadBytes(pointer) == published);
}

TEST_CASE("Removing a bound World or graph package is blocked with the binding repair",
          "[editor][world-graph-bindings][shell]")
{
    EditorFixture editor;
    GraphBindingsDocument& document = editor.GetDocument();
    GraphBindings draft = document.GetEditableDraft();
    QString error;
    REQUIRE(CustomizeGraphBindingTarget(draft, World(TITLE_WORLD), error) == true);
    REQUIRE(document.Edit(draft, "Customize Target Bindings", error) == true);
    REQUIRE(document.SaveAndWait() == true);
    ProjectExplorer* explorerOrNull = editor.Window.findChild<ProjectExplorer*>();
    REQUIRE(explorerOrNull != nullptr);
    const QDir root(editor.Root);
    const auto removeAndRead = [&editor, explorerOrNull](ProjectItemKind kind, const QString& path) {
        QString message;
        bool isCancelDefault = false;
        QTimer::singleShot(0, &editor.Window, [&message, &isCancelDefault]() {
            QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (dialogOrNull != nullptr)
            {
                message = dialogOrNull->informativeText();
                isCancelDefault = dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel);
                dialogOrNull->reject();
            }
        });
        Q_EMIT explorerOrNull->RemoveRequested(kind, {path}, false);
        CHECK(isCancelDefault == true);
        return message;
    };
    const QString world = removeAndRead(ProjectItemKind::World, root.filePath(QString(TITLE_WORLD)));
    CHECK(world.contains(QStringLiteral("World title.world.json")) == true);
    CHECK(world.contains(QStringLiteral("Use Shared Choices")) == true);
    CHECK(QFileInfo::exists(root.filePath(QString(TITLE_WORLD))) == true);
    const QString graph = removeAndRead(ProjectItemKind::RenderGraph, root.filePath(QString(MENU_ROOT)));
    CHECK(graph.contains(QString(MENU_ROOT)) == true);
    CHECK(QFileInfo::exists(root.filePath(QString(MENU_ROOT))) == true);
    CHECK(root.exists(QStringLiteral(".ludus-trash")) == false);
}

TEST_CASE("A World whose bound graph cannot play offers its bindings and, where allowed, one Engine Raster run",
          "[editor][world-graph-bindings][shell]")
{
    EditorFixture editor;
    // Title allows Engine Raster beside Main; Arena inherits the shared choices, which do not.
    GraphBindings bindings = MakeSharedBindings();
    bindings.Targets = {GraphBindingRow
    {
        .Target = World(TITLE_WORLD),
        .Choice =
            GraphBindingChoice
            {
                .Allowed = {QStringLiteral("main"), GetEngineRasterGraphKey()},
                .DefaultGraph = QStringLiteral("main"),
                .DefaultConfiguration = QString(DEFAULT_CONFIGURATION),
            },
    }};
    WriteBytes(QDir(editor.Root).filePath(GetGraphBindingsFileName()),
               QJsonDocument(WriteGraphBindings(bindings)).toJson());
    editor.Controller.OpenProject(QDir(editor.Root).filePath(QStringLiteral("ludus.project.json")));
    QApplication::processEvents();
    WaitForIdle(editor.GetDocument());
    REQUIRE(editor.GetDocument().GetSaved() == bindings);

    // The dialog opened last is the one this report shows; earlier ones delete themselves when closed.
    const auto report = [&editor](const QString& world, const QString& graph) -> QMessageBox& {
        Q_EMIT editor.Controller.WorldGraphUnavailable(
            world,
            graph,
            QStringLiteral("[bound-graph:Unavailable] main#Default has no metal runtime."));
        QApplication::processEvents();
        QMessageBox* dialogOrNull = nullptr;
        for (QMessageBox* candidate :
             editor.Window.findChildren<QMessageBox*>(QStringLiteral("worldGraphUnavailableDialog")))
        {
            if (candidate->isVisible() == true)
            {
                dialogOrNull = candidate;
            }
        }
        REQUIRE(dialogOrNull != nullptr);
        return *dialogOrNull;
    };

    QMessageBox& title = report(QString(TITLE_WORLD), QStringLiteral("main"));
    CHECK(title.defaultButton() == title.button(QMessageBox::Cancel));
    CHECK(title.informativeText().contains(QStringLiteral("no metal runtime")) == true);
    CHECK(title.findChild<QPushButton*>(QStringLiteral("playOnceWithRasterButton")) != nullptr);
    title.button(QMessageBox::Cancel)->click();
    QApplication::processEvents();

    // Engine Raster itself was refused, or the World does not allow it: no one-run substitute is offered.
    const auto requireNoRaster = [&report](const QString& world, const QString& graph, const QString& reason) {
        QMessageBox& dialog = report(world, graph);
        CHECK(dialog.findChild<QPushButton*>(QStringLiteral("playOnceWithRasterButton")) == nullptr);
        CHECK(dialog.informativeText().contains(reason) == true);
        dialog.button(QMessageBox::Cancel)->click();
        QApplication::processEvents();
    };
    requireNoRaster(QString(TITLE_WORLD), GetEngineRasterGraphKey(), QStringLiteral("itself could not start"));
    requireNoRaster(QString(ARENA_WORLD), QStringLiteral("main"), QStringLiteral("cannot substitute"));

    // The repair opens the World's own bindings where the author acted, with Properties hidden.
    QMessageBox& repair = report(QString(TITLE_WORLD), QStringLiteral("main"));
    FindWidget<QPushButton>(repair, QStringLiteral("openGraphBindingsButton"))->click();
    QApplication::processEvents();
    CHECK(editor.GetSettings().isVisible() == true);
    CHECK(editor.GetSettings().GetSelectedScope() == World(TITLE_WORLD));
    CHECK(editor.GetDocument().GetSaved() == bindings);
}
} // namespace ludus::editor
