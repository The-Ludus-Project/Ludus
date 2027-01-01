#include "design_tokens.h"
#include "internal/browser_player.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_references_window.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/editor_style.h"
#include "internal/error_list.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/render_graph_shader_target_window.h"
#include "internal/render_graph_shader_usages_window.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/script_workspace.h"
#include "internal/theme_colour.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHelpEvent>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QKeySequence>
#include <QLabel>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QSize>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>

using namespace ludus::editor;

TEST_CASE("Browser players admit only shipped sample identifiers", "[editor][browser-player]")
{
    QTemporaryDir directory;
    const auto descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    CHECK(BrowserPlayer(descriptor).isEmpty());
    QFile metadata(directory.filePath(QStringLiteral("ludus.web.json")));
    for (const auto& id :
         {QStringLiteral("cornell-box"), QStringLiteral("live-edit-game"), QStringLiteral("scripted-game")})
    {
        REQUIRE(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
        metadata.write(
            QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("player"), id}}).toJson());
        metadata.close();
        CHECK(BrowserPlayer(descriptor) == id);
    }
    for (const auto& bytes : {QByteArrayLiteral("{\"version\":1,\"player\":\"../escape\"}"),
                              QByteArrayLiteral("{\"version\":2,\"player\":\"cornell-box\"}"),
                              QByteArrayLiteral("{\"version\":1,\"player\":\"https://example.test\"}"),
                              QByteArrayLiteral("invalid")})
    {
        REQUIRE(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
        metadata.write(bytes);
        metadata.close();
        CHECK(BrowserPlayer(descriptor).isEmpty());
    }
}

namespace
{
QDockWidget* Dock(MainWindow& window, const QString& name)
{
    auto* dock = window.findChild<QDockWidget*>(name);
    REQUIRE(dock != nullptr);
    return dock;
}

void WriteSetting(QFile& file, const QString& key, const QJsonValue& value)
{
    REQUIRE(file.open(QIODevice::ReadOnly));
    auto object = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    object.insert(key, value);
    REQUIRE(file.open(QIODevice::WriteOnly));
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
}

void Reset(MainWindow& window)
{
    auto* action = window.findChild<QAction*>(QStringLiteral("resetWorkspaceLayout"));
    REQUIRE(action != nullptr);
    action->trigger();
    QApplication::processEvents();
}

void CheckDefaultPanels(MainWindow& window)
{
    CHECK(window.findChild<QDockWidget*>(QStringLiteral("recentProjectsDock")) == nullptr);
    CHECK(window.findChild<QDockWidget*>(QStringLiteral("authoringToolsDock")) == nullptr);
    CHECK(window.centralWidget() == window.findChild<DocumentWell*>());
    auto* inspector = Dock(window, QStringLiteral("liveInspectorDock"));
    auto* output = Dock(window, QStringLiteral("outputDock"));
    QDockWidget* errors = Dock(window, QStringLiteral("errorListDock"));
    CHECK(window.dockWidgetArea(inspector) == Qt::RightDockWidgetArea);
    CHECK(window.dockWidgetArea(output) == Qt::BottomDockWidgetArea);
    // The diagnostics start closed at any height, and the project resources below a tall window's height; both are
    // arranged under the documents and open when there is something to show.
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    CHECK(window.dockWidgetArea(explorer) == Qt::BottomDockWidgetArea);
    for (QDockWidget* dock : {output, errors, Dock(window, QStringLiteral("timingDock"))})
    {
        CHECK(dock->isHidden() == true);
        dock->show();
    }
    explorer->show();
    QApplication::processEvents();
    CHECK(window.tabifiedDockWidgets(explorer).contains(errors));
    for (QDockWidget* dock : {inspector, output, errors, Dock(window, QStringLiteral("projectExplorerDock"))})
    {
        CHECK_FALSE(dock->isHidden());
        CHECK_FALSE(dock->isFloating());
    }
    // Runtime panels are background tabs: Live Inspector behind Properties, Timing and
    // Output behind the Error List.
    QDockWidget* timing = Dock(window, QStringLiteral("timingDock"));
    CHECK(window.dockWidgetArea(timing) == Qt::BottomDockWidgetArea);
    CHECK(window.tabifiedDockWidgets(errors).contains(timing));
    CHECK(window.tabifiedDockWidgets(errors).contains(output));
    CHECK(window.tabifiedDockWidgets(inspector).contains(Dock(window, QStringLiteral("propertiesDock"))));
    CHECK_FALSE(timing->isFloating());
}
} // namespace

TEST_CASE("Workspace panels recover without changing project state and share Play actions", "[editor][layout]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.show();
    QApplication::processEvents();
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly));
    const auto bytes = QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json");
    REQUIRE(descriptor.write(bytes) == bytes.size());
    descriptor.close();
    QToolBar* game = window.findChild<QToolBar*>(QStringLiteral("gameToolbar"));
    QToolBar* session = window.findChild<QToolBar*>(QStringLiteral("sessionToolbar"));
    REQUIRE(game != nullptr);
    REQUIRE(session != nullptr);
    for (const auto& name : {QStringLiteral("play.start"), QStringLiteral("play.reload")})
    {
        auto* action = window.findChild<QAction*>(name);
        REQUIRE(action != nullptr);
        // Live Play starts from the game group; Reload Code belongs to the session it reloads.
        CHECK((game->actions().contains(action) || session->actions().contains(action)) == true);
        CHECK_FALSE(action->isEnabled()); // Empty projects cannot launch work.
    }
    controller.OpenProject(descriptor.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    auto draft = controller.State().Draft;
    draft.Name = QStringLiteral("Unsaved name");
    controller.EditDraft(draft);
    REQUIRE(controller.State().Dirty());
    const auto epoch = controller.State().ProjectEpoch;
    auto* inspector = Dock(window, QStringLiteral("liveInspectorDock"));
    inspector->hide();
    inspector->toggleViewAction()->trigger();
    CHECK_FALSE(inspector->isHidden());
    inspector->setFloating(true);
    Dock(window, QStringLiteral("outputDock"))->hide();
    game->hide();
    Reset(window);
    CheckDefaultPanels(window);
    CHECK_FALSE(game->isHidden());
    CHECK(controller.State().ProjectEpoch == epoch);
    CHECK(controller.State().Document == DocumentState::ProjectLoaded);
    CHECK(controller.State().Dirty());
    CHECK(controller.State().Draft.Name == QStringLiteral("Unsaved name"));
    REQUIRE(descriptor.open(QIODevice::ReadOnly));
    CHECK(descriptor.readAll() == bytes);
}

TEST_CASE("Local workspace layout survives restart independently of project documents", "[editor][layout]")
{
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("preferences/workspace.json"));
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    const auto initial = controller.State();
    {
        MainWindow window(&controller, nullptr, path);
        window.show();
        QApplication::processEvents();
        window.addDockWidget(Qt::LeftDockWidgetArea, Dock(window, QStringLiteral("outputDock")));
        Dock(window, QStringLiteral("liveInspectorDock"))->hide();
        window.findChild<QToolBar*>()->hide();
        QAction* pin = window.findChild<QAction*>(QStringLiteral("view.pinGraphToolbar"));
        REQUIRE(pin != nullptr);
        pin->trigger();
        REQUIRE(window.close());
    }
    REQUIRE(QFileInfo::exists(path));
    MainWindow reopened(&controller, nullptr, path);
    reopened.show();
    QApplication::processEvents();
    CHECK(reopened.dockWidgetArea(Dock(reopened, QStringLiteral("outputDock"))) == Qt::LeftDockWidgetArea);
    CHECK(Dock(reopened, QStringLiteral("liveInspectorDock"))->isHidden());
    CHECK(reopened.findChild<QToolBar*>()->isHidden());
    QToolBar* graph = reopened.findChild<QToolBar*>(QStringLiteral("renderGraphToolbar"));
    REQUIRE(graph != nullptr);
    CHECK(graph->isHidden() == false);
    Reset(reopened);
    CHECK(graph->isHidden() == true);
    CHECK(reopened.findChild<QAction*>(QStringLiteral("view.pinGraphToolbar"))->isChecked() == false);
    CheckDefaultPanels(reopened);
    CHECK(controller.State().DescriptorPath == initial.DescriptorPath);
    CHECK(controller.State().Draft == initial.Draft);
    CHECK(controller.State().Saved == initial.Saved);
    CHECK(controller.State().Dirty() == initial.Dirty());
}

TEST_CASE("Invalid or incompatible layout preferences fall back to recoverable defaults", "[editor][layout]")
{
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("workspace.json"));
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    {
        MainWindow window(&controller, nullptr, path);
        window.show();
        Dock(window, QStringLiteral("liveInspectorDock"))->hide();
        REQUIRE(window.close());
    }
    QFile preferences(path);
    SECTION("Newer application layout")
    {
        WriteSetting(preferences, QStringLiteral("version"), 999);
    }
    SECTION("Older single-dock layout")
    {
        WriteSetting(preferences, QStringLiteral("version"), 3);
    }
    SECTION("Layout from before the calm default")
    {
        // Version 5 had Project Explorer on the right and the bottom group open; it resets once.
        WriteSetting(preferences, QStringLiteral("version"), 5);
    }
    SECTION("Different Qt version")
    {
        WriteSetting(preferences, QStringLiteral("qtVersion"), QStringLiteral("0.0.0"));
    }
    SECTION("Invalid state")
    {
        WriteSetting(preferences,
                     QStringLiteral("state"),
                     QString::fromLatin1(QByteArrayLiteral("corrupt").toBase64()));
    }
    SECTION("Invalid geometry")
    {
        WriteSetting(preferences,
                     QStringLiteral("geometry"),
                     QString::fromLatin1(QByteArrayLiteral("corrupt").toBase64()));
    }
    SECTION("Invalid base64")
    {
        WriteSetting(preferences, QStringLiteral("state"), QStringLiteral("!"));
    }
    SECTION("Oversized decoded state")
    {
        WriteSetting(preferences,
                     QStringLiteral("state"),
                     QString::fromLatin1(QByteArray(32 * 1024 + 1, 'x').toBase64()));
    }
    SECTION("Malformed JSON")
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write("{broken") == 7);
    }
    SECTION("Oversized file")
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write(QByteArray(64 * 1024 + 1, 'x')) == 64 * 1024 + 1);
    }
    MainWindow window(&controller, nullptr, path);
    window.show();
    QApplication::processEvents();
    CheckDefaultPanels(window);
    CHECK_FALSE(window.findChild<QToolBar*>()->isHidden());
    REQUIRE(window.close()); // Recovery can replace the invalid preferences.
    CHECK(QFileInfo(path).size() < 65536);
}

TEST_CASE("Abandoning an unclosed window does not publish a new layout", "[editor][layout]")
{
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("workspace.json"));
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    {
        MainWindow window(&controller, nullptr, path);
        Dock(window, QStringLiteral("outputDock"))->hide();
    }
    CHECK_FALSE(QFileInfo::exists(path));
}

TEST_CASE("Authoring areas remain reachable at smaller workspace sizes", "[editor][layout]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.show();
    QApplication::processEvents();
    DocumentWell* well = window.findChild<DocumentWell*>();
    REQUIRE(well != nullptr);
    auto* project = window.findChild<QScrollArea*>(QStringLiteral("projectSettingsScroll"));
    auto* audio = window.findChild<QScrollArea*>(QStringLiteral("audioWorkspaceScroll"));
    REQUIRE(project != nullptr);
    REQUIRE(audio != nullptr);
    CHECK(well->GetDocuments().contains(project));
    CHECK(well->GetDocuments().contains(audio));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly));
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    controller.OpenProject(descriptor.fileName());
    REQUIRE(well->OpenDocument(project) == true);
    auto* inspector = window.findChild<QScrollArea*>(QStringLiteral("liveInspectorScroll"));
    REQUIRE(inspector != nullptr);
    // Optional captures are for human review, never a golden-image assertion.
    const auto captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    for (const auto& size : {QSize(1100, 760), QSize(900, 640), QSize(800, 640)})
    {
        window.resize(size);
        QApplication::processEvents();
        CHECK(window.width() <= size.width());
        CHECK(window.height() <= size.height());
        CHECK(project->viewport()->width() > 100);
        CHECK(project->viewport()->height() > 100);
        Dock(window, QStringLiteral("liveInspectorDock"))->raise();
        QApplication::processEvents();
        CHECK(inspector->viewport()->width() > 100);
        CHECK(inspector->viewport()->height() > 100);
        if (captures.isEmpty() == false)
        {
            REQUIRE(window.grab().save(captures + QStringLiteral("-%1.png").arg(size.width())));
        }
    }
    REQUIRE(well->OpenDocument(audio) == true);
    QApplication::processEvents();
    CHECK(audio->isVisible());
    CHECK(audio->viewport()->width() > 100);
    CHECK(audio->viewport()->height() > 100);
    if (captures.isEmpty() == false)
    {
        REQUIRE(window.grab().save(captures + QStringLiteral("-audio.png")));
    }
}

TEST_CASE("Layout save failure does not prevent normal close or alter documents", "[editor][layout]")
{
    QTemporaryDir directory;
    const auto blocker = directory.filePath(QStringLiteral("not-a-directory"));
    QFile file(blocker);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.close();
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    const auto initial = controller.State();
    const auto preferences = blocker + QStringLiteral("/workspace.json");
    MainWindow window(&controller, nullptr, preferences);
    window.show();
    REQUIRE(window.close());
    CHECK_FALSE(QFileInfo::exists(preferences));
    CHECK(controller.State().DescriptorPath == initial.DescriptorPath);
    CHECK(controller.State().Draft == initial.Draft);
    CHECK(controller.State().Saved == initial.Saved);
}

TEST_CASE("World stays visible beside tool windows and receives focused document actions", "[editor][layout]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    window.show();
    window.activateWindow();
    controller.OpenProject(descriptor.fileName());
    QApplication::processEvents();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    DocumentWell* well = window.findChild<DocumentWell*>();
    QAction* save = window.findChild<QAction*>(QStringLiteral("document.save"));
    REQUIRE(world != nullptr);
    REQUIRE(well != nullptr);
    REQUIRE(save != nullptr);
    CHECK(well->GetActiveDocumentOrNull() == world);
    CHECK(world->isVisible() == true);
    CHECK(world->width() > Dock(window, QStringLiteral("projectExplorerDock"))->width());
    // The explorer shares the bottom group under the documents rather than a column beside the World.
    CHECK(window.dockWidgetArea(Dock(window, QStringLiteral("projectExplorerDock"))) == Qt::BottomDockWidgetArea);
    REQUIRE(world->Create(QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/layout.world.json")) ==
            true);
    for (const QSize& size : {QSize(1400, 900), QSize(1100, 760), QSize(900, 640)})
    {
        window.resize(size);
        // Raising each tool window tab never hides the World document.
        for (QDockWidget* dock : window.findChildren<QDockWidget*>())
        {
            dock->raise();
            QApplication::processEvents();
            INFO(dock->objectName().toStdString() << " raised at " << size.width() << "x" << size.height()
                                                  << "; World is " << world->width() << "x" << world->height());
            CHECK(world->isVisible() == true);
            CHECK(world->width() > 400);
            CHECK(world->height() > 300);
            CHECK(window.width() <= size.width());
            CHECK(window.height() <= size.height());
        }
    }
    REQUIRE(well->OpenDocument(window.findChild<QWidget*>(QStringLiteral("projectSettingsScroll"))) == true);
    CHECK(save->text() == QStringLiteral("&Save Project Settings"));
    REQUIRE(well->OpenDocument(world) == true);
    QApplication::processEvents();
    CHECK(save->text() == QStringLiteral("&Save World"));
    Dock(window, QStringLiteral("projectExplorerDock"))->hide();
    QApplication::processEvents();
    CHECK(world->isVisible() == true);
    Reset(window);
    CHECK(world->isVisible() == true);
}

TEST_CASE("Focus Viewport hides chrome around the World viewport and restores the arrangement exactly",
          "[editor][layout][focus-viewport]")
{
    QTemporaryDir directory;
    const QString preferences = directory.filePath(QStringLiteral("workspace.json"));
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    {
        MainWindow window(&controller, nullptr, preferences);
        window.resize(1470, 920);
        window.show();
        controller.OpenProject(descriptor.fileName());
        REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
        QApplication::processEvents();
        DocumentWell& well = window.GetDocumentWell();
        WorldWorkspace* world = window.findChild<WorldWorkspace*>();
        QWidget* project = window.findChild<QWidget*>(QStringLiteral("projectSettingsScroll"));
        REQUIRE(world != nullptr);
        REQUIRE(project != nullptr);
        REQUIRE(well.OpenDocument(project) == true);
        // A personal arrangement: one tool window moved, one opened, one closed, one toolbar hidden.
        window.addDockWidget(Qt::LeftDockWidgetArea, Dock(window, QStringLiteral("outputDock")));
        Dock(window, QStringLiteral("projectExplorerDock"))->show();
        Dock(window, QStringLiteral("liveInspectorDock"))->hide();
        window.findChild<QToolBar*>(QStringLiteral("gameToolbar"))->hide();
        QApplication::processEvents();

        QAction* focus = window.findChild<QAction*>(QStringLiteral("view.focusViewport"));
        REQUIRE(focus != nullptr);
        CHECK(focus->isCheckable() == true);
        CHECK(focus->shortcut() == QKeySequence(QStringLiteral("Shift+Alt+Return")));
        QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
        REQUIRE(viewport != nullptr);
        QWidget* viewportParent = viewport->parentWidget();
        focus->trigger();
        QApplication::processEvents();
        CHECK(focus->isChecked() == true);
        CHECK(well.GetActiveDocumentOrNull() == world);
        for (QDockWidget* dock : window.findChildren<QDockWidget*>())
        {
            INFO(dock->objectName().toStdString());
            CHECK(dock->isHidden() == true);
        }
        for (QToolBar* toolbar : window.findChildren<QToolBar*>(Qt::FindDirectChildrenOnly))
        {
            INFO(toolbar->objectName().toStdString());
            CHECK(toolbar->isHidden() == true);
        }
        CHECK(world->IsChromeVisible() == false);
        CHECK(world->findChild<QWidget*>(QStringLiteral("worldHeader"))->isHidden() == true);
        CHECK(world->findChild<QWidget*>(QStringLiteral("worldHierarchy"))->isHidden() == true);
        CHECK(world->findChild<QWidget*>(QStringLiteral("worldStatus"))->isHidden() == true);
        // The native viewport is neither hidden nor moved; it takes most of the window.
        CHECK(viewport->isHidden() == false);
        CHECK(viewport->parentWidget() == viewportParent);
        CHECK(viewport->height() * 100 >= window.height() * 75);
        CHECK(viewport->width() * 100 >= window.width() * 90);

        // Closing while focused persists the arrangement Focus Viewport returns to.
        // Preview and content workers can finish asynchronously; closeEvent retries
        // after they retire, and only then publishes the saved arrangement.
        static_cast<void>(window.close());
        REQUIRE(QTest::qWaitFor([&window]() { return window.isVisible() == false; }) == true);
    }
    MainWindow window(&controller, nullptr, preferences);
    window.show();
    QApplication::processEvents();
    CHECK(window.dockWidgetArea(Dock(window, QStringLiteral("outputDock"))) == Qt::LeftDockWidgetArea);
    CHECK(Dock(window, QStringLiteral("liveInspectorDock"))->isHidden() == true);
    CHECK(Dock(window, QStringLiteral("projectExplorerDock"))->isHidden() == false);
    CHECK(window.findChild<QToolBar*>(QStringLiteral("gameToolbar"))->isHidden() == true);
    CHECK(window.findChild<QToolBar*>(QStringLiteral("standardToolbar"))->isHidden() == false);

    // Leaving Focus Viewport returns the exact dock state and the previously active document.
    DocumentWell& well = window.GetDocumentWell();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    QWidget* project = window.findChild<QWidget*>(QStringLiteral("projectSettingsScroll"));
    REQUIRE(well.OpenDocument(project) == true);
    QApplication::processEvents();
    const QByteArray before = window.saveState();
    QAction* focus = window.findChild<QAction*>(QStringLiteral("view.focusViewport"));
    focus->trigger();
    QApplication::processEvents();
    CHECK(Dock(window, QStringLiteral("projectExplorerDock"))->isHidden() == true);
    focus->trigger();
    QApplication::processEvents();
    CHECK(focus->isChecked() == false);
    CHECK(window.saveState() == before);
    CHECK(world->IsChromeVisible() == true);
    CHECK(world->findChild<QWidget*>(QStringLiteral("worldHeader"))->isHidden() == false);
    CHECK(world->findChild<QWidget*>(QStringLiteral("worldHierarchy"))->isHidden() == false);
    CHECK(well.GetActiveDocumentOrNull() == project);

    // Reset Window Layout also leaves Focus Viewport.
    focus->trigger();
    Reset(window);
    CHECK(focus->isChecked() == false);
    CheckDefaultPanels(window);
    CHECK(world->IsChromeVisible() == true);
}

TEST_CASE("Find in Files has its own name and shortcut and opens the Search window", "[editor][layout][find-in-files]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    Reset(window);
    QAction* findOrNull = window.findChild<QAction*>(QStringLiteral("viewSearchToolWindow"));
    REQUIRE(findOrNull != nullptr);
    // The command palette lists a command by this name.
    CHECK(findOrNull->text().remove(QLatin1Char('&')) == QStringLiteral("Find in Files"));
    CHECK(findOrNull->shortcut() == QKeySequence(QStringLiteral("Ctrl+Shift+F")));
    for (const QAction* action : window.findChildren<QAction*>())
    {
        CHECK((action == findOrNull || action->shortcuts().contains(findOrNull->shortcut()) == false));
    }
    findOrNull->trigger();
    CHECK(Dock(window, QStringLiteral("searchDock"))->isHidden() == false);
}

TEST_CASE("A Find References result opens the References tool window", "[editor][layout][code-navigation]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    Reset(window);
    QDockWidget* references = Dock(window, QStringLiteral("referencesDock"));
    CHECK(references->isHidden() == true);
    CHECK(window.findChild<QAction*>(QStringLiteral("viewReferencesToolWindow")) != nullptr);
    CodeReferencesWindow* listOrNull = window.findChild<CodeReferencesWindow*>();
    REQUIRE(listOrNull != nullptr);
    CodeEditor editor;
    editor.setPlainText(QStringLiteral("float Value();\n"));
    listOrNull->Show(editor.GetNavigation(),
                     {
                         .Symbol = QStringLiteral("Value"),
                         .Targets = {{QStringLiteral("Value"), {}, editor.toPlainText(), 6, 11, false}},
                         .Message = {},
                     });
    QApplication::processEvents();
    CHECK(references->isHidden() == false);
    CHECK(window.dockWidgetArea(references) == Qt::BottomDockWidgetArea);
    CHECK(listOrNull->GetSummary() == QStringLiteral("1 reference to 'Value'"));
}

TEST_CASE("The Used By tool window starts closed and is reachable from the View menu",
          "[editor][layout][code-navigation]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    Reset(window);
    QDockWidget* usages = Dock(window, QStringLiteral("shaderUsagesDock"));
    CHECK(usages->isHidden() == true);
    CHECK(window.findChild<RenderGraphShaderUsagesWindow*>() != nullptr);
    QAction* view = window.findChild<QAction*>(QStringLiteral("viewShaderUsagesToolWindow"));
    REQUIRE(view != nullptr);
    view->trigger();
    QApplication::processEvents();
    CHECK(usages->isHidden() == false);
    CHECK(window.dockWidgetArea(usages) == Qt::BottomDockWidgetArea);
}

TEST_CASE("The Target Code tool window starts closed and is reachable from the View menu",
          "[editor][layout][code-navigation]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    Reset(window);
    QDockWidget* target = Dock(window, QStringLiteral("shaderTargetDock"));
    CHECK(target->isHidden() == true);
    CHECK(window.findChild<RenderGraphShaderTargetWindow*>() != nullptr);
    QAction* view = window.findChild<QAction*>(QStringLiteral("viewShaderTargetToolWindow"));
    REQUIRE(view != nullptr);
    view->trigger();
    QApplication::processEvents();
    CHECK(target->isHidden() == false);
    CHECK(window.dockWidgetArea(target) == Qt::BottomDockWidgetArea);
}

TEST_CASE("The bottom tool windows start closed until a problem is reported", "[editor][layout][error-list]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    Reset(window);
    QDockWidget* errors = Dock(window, QStringLiteral("errorListDock"));
    for (const QString& name : {QStringLiteral("errorListDock"),
                                QStringLiteral("searchDock"),
                                QStringLiteral("referencesDock"),
                                QStringLiteral("shaderUsagesDock"),
                                QStringLiteral("shaderTargetDock"),
                                QStringLiteral("algorithmLibraryDock"),
                                QStringLiteral("outputDock"),
                                QStringLiteral("timingDock"),
                                QStringLiteral("profilingDock")})
    {
        INFO(name.toStdString());
        CHECK(Dock(window, name)->isHidden() == true);
    }
    ErrorList* list = window.findChild<ErrorList*>();
    REQUIRE(list != nullptr);
    ErrorListEntry message;
    message.Severity = ErrorListSeverity::Message;
    message.Producer = ErrorListProducer::Build;
    message.Description = QStringLiteral("Build finished.");
    list->ReplaceEntries(ErrorListProducer::Build, {message});
    QApplication::processEvents();
    CHECK(errors->isHidden() == true);

    // Focus Viewport stays in place; the status bar announces the problem instead.
    QAction* focus = window.findChild<QAction*>(QStringLiteral("view.focusViewport"));
    REQUIRE(focus != nullptr);
    focus->trigger();
    ErrorListEntry warning = message;
    warning.Severity = ErrorListSeverity::Warning;
    warning.Description = QStringLiteral("unused variable");
    list->ReplaceEntries(ErrorListProducer::Build, {warning});
    QApplication::processEvents();
    CHECK(errors->isHidden() == true);
    CHECK(window.statusBar()->currentMessage().contains(QStringLiteral("Error List")) == true);
    focus->trigger();
    QApplication::processEvents();
    CHECK(errors->isHidden() == true);

    ErrorListEntry error = warning;
    error.Severity = ErrorListSeverity::Error;
    list->ReplaceEntries(ErrorListProducer::Build, {error});
    QApplication::processEvents();
    CHECK(errors->isHidden() == false);
    CHECK(window.dockWidgetArea(errors) == Qt::BottomDockWidgetArea);
    CHECK(errors->height() <= window.height() / 3);

    // A taller window starts the same way: closed, with the problems waiting behind the status bar.
    list->ReplaceEntries(ErrorListProducer::Build, {});
    window.resize(1600, 1100);
    Reset(window);
    QApplication::processEvents();
    CHECK(errors->isHidden() == true);
}

TEST_CASE("The World viewport keeps most of a MacBook Air-sized editor window", "[editor][layout][world]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QWidget layoutHost;
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    // Test layout at the requested logical size even on runners with a
    // smaller display. The window manager clamps native top-level windows.
    window.setParent(&layoutHost, Qt::Widget);
    layoutHost.show();
    // A 13-inch MacBook Air's default scale: about 1470 x 920 points for a maximized window.
    window.resize(1470, 920);
    window.show();
    controller.OpenProject(descriptor.fileName());
    QApplication::processEvents();
    Reset(window);
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    REQUIRE(world->Create(QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/air.world.json")) == true);
    REQUIRE(window.GetDocumentWell().OpenDocument(world) == true);
    QApplication::processEvents();
    QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    REQUIRE(viewport->isVisible() == true);
    INFO("window " << window.width() << "x" << window.height() << ", viewport " << viewport->width() << "x"
                   << viewport->height());
    // Before these limits the viewport had about 135 of 950 pixels of height.
    CHECK(viewport->height() * 100 >= window.height() * 55);
    CHECK(viewport->width() * 100 >= window.width() * 40);
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (captures.isEmpty() == false)
    {
        REQUIRE(window.grab().save(captures + QStringLiteral("-macbook-air.png")));
    }
}

TEST_CASE("Source focus uses shell layout restoration without switching to the graph canvas",
          "[editor][layout][source-focus]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    controller.OpenProject(descriptor.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    renderer->SetLivePreview(false);
    REQUIRE(window.GetDocumentWell().OpenDocument(renderer) == true);
    REQUIRE(renderer->ShowSourceView() == true);
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(code != nullptr);
    CodeDocumentTab* tab = code->GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor* source = &tab->GetEditor();
    QPushButton* button = code->findChild<QPushButton*>(QStringLiteral("renderGraphFocusSource"));
    REQUIRE(button != nullptr);
    window.resize(1470, 920);
    window.show();
    QApplication::processEvents();
    const QByteArray before = window.saveState();
    const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (captures.isEmpty() == false)
    {
        REQUIRE(window.grab().save(captures + QStringLiteral("-source.png")) == true);
    }
    QAction* focus = window.findChild<QAction*>(QStringLiteral("view.focusViewport"));
    REQUIRE(focus != nullptr);
    button->click();
    QApplication::processEvents();
    CHECK(focus->isChecked() == true);
    CHECK(window.GetDocumentWell().GetActiveDocumentOrNull() == code);
    CHECK(source->isVisible() == true);
    CHECK(Dock(window, QStringLiteral("projectExplorerDock"))->isHidden() == true);
    if (captures.isEmpty() == false)
    {
        REQUIRE(window.grab().save(captures + QStringLiteral("-source-focused.png")) == true);
    }
    button->click();
    QApplication::processEvents();
    CHECK(focus->isChecked() == false);
    CHECK(window.GetDocumentWell().GetActiveDocumentOrNull() == code);
    CHECK(window.saveState() == before);
}

TEST_CASE("Code and Viewport reuses the World and keeps both surfaces stable while focus changes",
          "[editor][layout][code-viewport]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QAction* actionOrNull = window.findChild<QAction*>(QStringLiteral("view.codeAndViewport"));
    REQUIRE(actionOrNull != nullptr);
    CHECK(actionOrNull->isEnabled() == false);
    controller.OpenProject(descriptor.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    RendererWorkspace* rendererOrNull = window.findChild<RendererWorkspace*>();
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    REQUIRE(rendererOrNull != nullptr);
    REQUIRE(worldOrNull != nullptr);
    rendererOrNull->SetLivePreview(false);
    QPushButton* outlineOrNull = rendererOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphToggleSources"));
    REQUIRE(outlineOrNull != nullptr);
    outlineOrNull->setChecked(true);
    QWidget* worldParent = worldOrNull->parentWidget();
    REQUIRE(worldParent != nullptr);
    const RenderPreview* preview = &worldOrNull->GetRenderPreview();
    window.resize(1470, 920);
    window.show();
    REQUIRE(actionOrNull->isEnabled() == true);
    actionOrNull->trigger();
    QApplication::processEvents();
    DocumentWell& well = window.GetDocumentWell();
    CHECK(well.GetGroupCount() == 2);
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(code != nullptr);
    CHECK(well.IsDocumentCurrent(code) == true);
    CHECK(well.IsDocumentCurrent(worldOrNull) == true);
    CHECK(worldOrNull->parentWidget() == worldParent);
    CHECK(worldOrNull->IsChromeVisible() == false);
    CHECK(&worldOrNull->GetRenderPreview() == preview);
    CodeDocumentTab* tab = code->GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor* source = &tab->GetEditor();
    REQUIRE(source->isVisible() == true);
    REQUIRE(worldOrNull->isVisible() == true);
    CHECK(window.statusBar()->isVisible() == true);
    QToolBar* stripOrNull = window.findChild<QToolBar*>(QStringLiteral("renderGraphToolbar"));
    REQUIRE(stripOrNull != nullptr);
    CHECK(stripOrNull->isHidden() == false);
    const QRect bounds = well.geometry();
    const QSize sourceSize = source->size();
    REQUIRE(well.OpenDocument(worldOrNull) == true);
    QApplication::processEvents();
    CHECK(well.geometry() == bounds);
    CHECK(source->size() == sourceSize);
    CHECK(stripOrNull->isHidden() == false);
    REQUIRE(well.OpenDocument(code) == true);
    QApplication::processEvents();
    CHECK(well.geometry() == bounds);
    const QJsonObject arrangement = well.SaveState();
    actionOrNull->trigger();
    QApplication::processEvents();
    CHECK(well.SaveState() == arrangement);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-code-viewport.png")) == true);
    }
    CHECK(outlineOrNull->isChecked() == true);
    well.MergeGroups();
    REQUIRE(well.OpenDocument(worldOrNull) == true);
    QApplication::processEvents();
    CHECK(worldOrNull->IsChromeVisible() == true);
    CHECK(&worldOrNull->GetRenderPreview() == preview);
}

TEST_CASE("A project's paired Source selection and divider restore together", "[editor][layout][code-viewport]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    const QString settings = directory.filePath(QStringLiteral("workspace.json"));
    QJsonObject sourceState;
    QJsonObject documents;
    {
        MainWindow window(&controller, nullptr, settings);
        controller.OpenProject(descriptor.fileName());
        RendererWorkspace* rendererOrNull = window.findChild<RendererWorkspace*>();
        REQUIRE(rendererOrNull != nullptr);
        rendererOrNull->SetLivePreview(false);
        window.resize(1470, 920);
        window.show();
        QAction* actionOrNull = window.findChild<QAction*>(QStringLiteral("view.codeAndViewport"));
        REQUIRE(actionOrNull != nullptr);
        actionOrNull->trigger();
        const QStringList files = rendererOrNull->GetDocument().GetFiles();
        for (const QString& file : files)
        {
            if (file.endsWith(QStringLiteral(".slang")) == true)
            {
                REQUIRE(rendererOrNull->OpenGraphSource(file) == true);
                break;
            }
        }
        QSplitter* splitterOrNull =
            window.GetDocumentWell().findChild<QSplitter*>(QStringLiteral("documentGroupSplitter"));
        REQUIRE(splitterOrNull != nullptr);
        splitterOrNull->setSizes({450, 900});
        QApplication::processEvents();
        sourceState = rendererOrNull->GetSourceViewState();
        documents = window.GetDocumentWell().SaveState();
        static_cast<void>(window.close());
        REQUIRE(QTest::qWaitFor([&window]() { return window.isVisible() == false; }) == true);
    }
    MainWindow reopened(&controller, nullptr, settings);
    reopened.show();
    QApplication::processEvents();
    RendererWorkspace* rendererOrNull = reopened.findChild<RendererWorkspace*>();
    WorldWorkspace* worldOrNull = reopened.findChild<WorldWorkspace*>();
    REQUIRE(rendererOrNull != nullptr);
    REQUIRE(worldOrNull != nullptr);
    rendererOrNull->SetLivePreview(false);
    CHECK(rendererOrNull->GetSourceViewState() == sourceState);
    CodeEditorArea* code = reopened.findChild<CodeEditorArea*>();
    REQUIRE(code != nullptr);
    CHECK(reopened.GetDocumentWell().IsDocumentCurrent(code) == true);
    CHECK(reopened.GetDocumentWell().IsDocumentCurrent(worldOrNull) == true);
    CHECK(reopened.GetDocumentWell().SaveState().value(QStringLiteral("groups")) ==
          documents.value(QStringLiteral("groups")));
    // Arrangements store proportions (version 2 "split" ratios), not the previous window's pixel counts.
    const auto getRatios = [](const QJsonObject& state) {
        return state.value(QStringLiteral("split")).toObject().value(QStringLiteral("ratios")).toArray();
    };
    const QJsonArray savedRatios = getRatios(documents);
    const QJsonArray restoredRatios = getRatios(reopened.GetDocumentWell().SaveState());
    REQUIRE(savedRatios.size() == 2);
    REQUIRE(restoredRatios.size() == 2);
    // Qt clamps a reopened window to its screen: preserve the ratio within about one pixel of the restored width.
    const ludus::foundation::float64 difference = restoredRatios.at(0).toDouble() - savedRatios.at(0).toDouble();
    const ludus::foundation::float64 tolerance = 2.0 / reopened.GetDocumentWell().width();
    CHECK(difference >= -tolerance);
    CHECK(difference <= tolerance);
}

TEST_CASE("World session restoration retains the normal splitter while companion chrome is hidden",
          "[editor][layout][code-viewport]")
{
    WorldWorkspace world(ToolingPaths{}, nullptr);
    world.resize(1200, 800);
    world.show();
    QApplication::processEvents();
    QSplitter* splitterOrNull = world.findChild<QSplitter*>(QStringLiteral("worldSplitter"));
    REQUIRE(splitterOrNull != nullptr);
    splitterOrNull->setSizes({200, 600, 200});
    const QJsonObject first = world.Session();
    splitterOrNull->setSizes({350, 500, 300});
    REQUIRE(world.Session().value(QStringLiteral("splitter")) != first.value(QStringLiteral("splitter")));
    world.SetChromeVisible(false);
    world.RestoreSession(first);
    CHECK(world.IsChromeVisible() == false);
    CHECK(world.Session().value(QStringLiteral("splitter")) == first.value(QStringLiteral("splitter")));
    world.SetChromeVisible(true);
    CHECK(world.IsChromeVisible() == true);
    INFO(QJsonDocument(first).toJson().toStdString());
    INFO(QJsonDocument(world.Session()).toJson().toStdString());
    CHECK(world.Session().value(QStringLiteral("boundCamera")) == first.value(QStringLiteral("boundCamera")));
    CHECK(world.Session().value(QStringLiteral("sceneCamera")) == first.value(QStringLiteral("sceneCamera")));
}

TEST_CASE("The Error List shows severity as an icon and hides an empty Code column", "[editor][layout][error-list]")
{
    ErrorList list;
    ErrorListEntry message;
    message.Severity = ErrorListSeverity::Message;
    message.Producer = ErrorListProducer::Build;
    message.Description = QStringLiteral("Build finished.");
    ErrorListEntry warning = message;
    warning.Severity = ErrorListSeverity::Warning;
    warning.Description = QStringLiteral("unused variable");
    warning.File = QStringLiteral("game.cpp");
    ErrorListEntry error = warning;
    error.Severity = ErrorListSeverity::Error;
    error.Description = QStringLiteral("use of undeclared identifier");
    list.ReplaceEntries(ErrorListProducer::Build, {message, warning, error});
    list.resize(900, 220);
    list.show();
    QApplication::processEvents();
    QTableWidget* tableOrNull = list.findChild<QTableWidget*>(QStringLiteral("errorListTable"));
    REQUIRE(tableOrNull != nullptr);
    constexpr int CODE_COLUMN = 1;
    CHECK(tableOrNull->isColumnHidden(CODE_COLUMN) == true);
    REQUIRE(tableOrNull->rowCount() == 3);
    const QStringList names{QStringLiteral("Message"), QStringLiteral("Warning"), QStringLiteral("Error")};
    for (int row = 0; row < tableOrNull->rowCount(); ++row)
    {
        const QTableWidgetItem* severityOrNull = tableOrNull->item(row, 0);
        REQUIRE(severityOrNull != nullptr);
        CHECK(severityOrNull->text().isEmpty() == true);
        CHECK(severityOrNull->icon().isNull() == false);
        CHECK(severityOrNull->toolTip() == names.at(row));
        CHECK(severityOrNull->data(Qt::AccessibleTextRole).toString() == names.at(row));
    }
    CHECK(tableOrNull->columnWidth(0) < tableOrNull->fontMetrics().horizontalAdvance(QStringLiteral("Message")));

    error.Code = QStringLiteral("RenderGraphPreviewFailed");
    list.ReplaceEntries(ErrorListProducer::Build, {error});
    QApplication::processEvents();
    CHECK(tableOrNull->isColumnHidden(CODE_COLUMN) == false);
    REQUIRE(tableOrNull->rowCount() == 1);
    CHECK(tableOrNull->item(0, CODE_COLUMN)->text() == QStringLiteral("RenderGraphPreviewFailed"));
}

TEST_CASE("Error List rows colour errors and warnings in every appearance", "[editor][layout][error-list]")
{
    // Large enough for every drawing to hold a pixel its stroke covers completely.
    constexpr int SAMPLE_SIZE = 96;
    constexpr int OPAQUE_ALPHA = 255;
    const auto getInk = [](const QTableWidget& table, int row, QIcon::Mode mode) {
        const QTableWidgetItem* itemOrNull = table.item(row, 0);
        REQUIRE(itemOrNull != nullptr);
        const QImage image = itemOrNull->icon().pixmap(QSize(SAMPLE_SIZE, SAMPLE_SIZE), 1.0, mode).toImage();
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                if (qAlpha(image.pixel(x, y)) == OPAQUE_ALPHA)
                {
                    return QColor::fromRgb(image.pixel(x, y));
                }
            }
        }
        return QColor();
    };
    /// Puts the application's palette back, also when a check ends the case early.
    struct PaletteRestorer final
    {
        QPalette Original = QApplication::palette();
        ~PaletteRestorer()
        {
            QApplication::setPalette(Original);
        }
    };
    const PaletteRestorer restorer;

    ErrorListEntry message;
    message.Severity = ErrorListSeverity::Message;
    message.Producer = ErrorListProducer::Build;
    message.Description = QStringLiteral("Build finished.");
    ErrorListEntry warning = message;
    warning.Severity = ErrorListSeverity::Warning;
    ErrorListEntry error = message;
    error.Severity = ErrorListSeverity::Error;
    ErrorList list;
    list.ReplaceEntries(ErrorListProducer::Build, {message, warning, error});
    const QTableWidget* tableOrNull = list.findChild<QTableWidget*>(QStringLiteral("errorListTable"));
    REQUIRE(tableOrNull != nullptr);
    REQUIRE(tableOrNull->rowCount() == 3);
    // The rows stay as they are while the appearance changes, as when the system switches to dark.
    for (const bool isDark : {true, false})
    {
        QApplication::setPalette(MakeEditorPalette(restorer.Original, isDark, false));
        CAPTURE(isDark);
        for (const QIcon::Mode mode : {QIcon::Normal, QIcon::Selected})
        {
            CHECK(getInk(*tableOrNull, 0, mode) ==
                  QApplication::palette().color(QPalette::Active, QPalette::ButtonText));
            CHECK(getInk(*tableOrNull, 1, mode) == GetThemeQColour(design::ThemeColour::StatusWarning));
            CHECK(getInk(*tableOrNull, 2, mode) == GetThemeQColour(design::ThemeColour::StatusDanger));
        }
    }
}

TEST_CASE("The Project Explorer opens under the documents across their width on a MacBook Air", "[editor][layout]")
{
    // The explorer used to take a side column of about 280 px beside the World's own hierarchy. It now shares the
    // bottom group under the documents, so it gets their width and the World viewport keeps the column.
    constexpr int WINDOW_WIDTH = 1470;
    constexpr int WINDOW_HEIGHT = 920;
    constexpr int DOCUMENT_SHARE_PERCENT = 75;
    constexpr int EXPLORER_SHARE_PERCENT = 90;
    constexpr int PERCENT = 100;
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QWidget layoutHost;
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    // A child of a host keeps the requested size where a runner's small display would clamp a native window.
    window.setParent(&layoutHost, Qt::Widget);
    layoutHost.show();
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    window.show();
    QApplication::processEvents();
    REQUIRE(window.width() == WINDOW_WIDTH);
    Reset(window);
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    const QDockWidget* properties = Dock(window, QStringLiteral("propertiesDock"));
    // A window this short starts with the bottom group collapsed; View > Project Explorer opens it.
    CHECK(explorer->isHidden() == true);
    QAction* view = window.findChild<QAction*>(QStringLiteral("view.projectExplorer"));
    REQUIRE(view != nullptr);
    view->trigger();
    QApplication::processEvents();
    const DocumentWell* well = window.findChild<DocumentWell*>();
    REQUIRE(well != nullptr);
    INFO("explorer " << explorer->width() << ", documents " << well->width() << ", properties " << properties->width());
    CHECK(window.dockWidgetArea(explorer) == Qt::BottomDockWidgetArea);
    CHECK(explorer->isHidden() == false);
    CHECK(explorer->width() * PERCENT >= well->width() * EXPLORER_SHARE_PERCENT);
    CHECK((window.width() - properties->width()) * PERCENT >= window.width() * DOCUMENT_SHARE_PERCENT);
}

namespace
{
/// Widths of a document strip that holds three tabs: roomy, a little short, and far too short for their titles.
constexpr ludus::foundation::int32 ROOMY_STRIP_WIDTH = 700;
constexpr ludus::foundation::int32 SHORT_STRIP_WIDTH = 340;
constexpr ludus::foundation::int32 CROWDED_STRIP_WIDTH = 260;
constexpr ludus::foundation::int32 STRIP_HEIGHT = 160;
/// Longest Qt takes to take a hidden tool tip off the screen.
constexpr ludus::foundation::int32 TOOL_TIP_CLOSE_MILLISECONDS = 2000;
/// Letters of a title a tab always keeps (document_well.cpp), and the room its ellipsis and close button need.
constexpr ludus::foundation::int32 TAB_KEPT_CHARACTERS = 8;

/// The tool tip window Qt shows, or nullptr when no tool tip is open.
QWidget* FindToolTipWindowOrNull()
{
    for (QWidget* window : QApplication::topLevelWidgets())
    {
        if (window->isVisible() == true &&
            QString::fromLatin1(window->metaObject()->className()) == QStringLiteral("QTipLabel"))
        {
            return window;
        }
    }
    return nullptr;
}
} // namespace

TEST_CASE("Crowded document tabs shorten their titles with an ellipsis and keep a readable minimum",
          "[editor][layout][document-tabs]")
{
    DocumentWell well;
    const QStringList titles{QStringLiteral("Project Settings"),
                             QStringLiteral("opening.world.json"),
                             QStringLiteral("Scripts")};
    QList<QWidget*> documents;
    for (const QString& title : titles)
    {
        QWidget* document = new QWidget;
        document->setObjectName(QStringLiteral("document:") + title);
        well.AddDocument(document, title, DocumentCloseMode::OwnerCloses);
        documents.append(document);
    }
    well.setFixedHeight(STRIP_HEIGHT);
    ludus::foundation::int32 roomyFirstWidth = 0;
    for (const ludus::foundation::int32 width : {ROOMY_STRIP_WIDTH, SHORT_STRIP_WIDTH, CROWDED_STRIP_WIDTH})
    {
        INFO("Strip width " << width);
        well.setFixedWidth(width);
        well.show();
        for (QWidget* document : documents)
        {
            REQUIRE(well.OpenDocument(document) == true);
        }
        QApplication::processEvents();
        QTabWidget* groupOrNull = well.findChild<QTabWidget*>(QStringLiteral("documentGroup"));
        REQUIRE(groupOrNull != nullptr);
        QTabBar* barOrNull = groupOrNull->tabBar();
        // Titles are shortened with an ellipsis, never cut off by the strip's edge.
        CHECK(barOrNull->elideMode() == Qt::ElideRight);
        const QFontMetrics metrics(barOrNull->font());
        ludus::foundation::int32 totalWidth = 0;
        for (ludus::foundation::int32 index = 0; index < groupOrNull->count(); ++index)
        {
            INFO(titles.at(index).toStdString());
            const QRect rect = barOrNull->tabRect(index);
            totalWidth += rect.width();
            // Every tab stays wide enough for the start of its title and a close button.
            const ludus::foundation::int32 minimum =
                metrics.horizontalAdvance(titles.at(index).left(TAB_KEPT_CHARACTERS));
            CHECK(rect.width() > minimum);
            CHECK(barOrNull->tabText(index) == titles.at(index));
            CHECK(barOrNull->tabToolTip(index) == titles.at(index));
        }
        if (width == ROOMY_STRIP_WIDTH)
        {
            // Room for everything: nothing is shortened and nothing scrolls.
            CHECK(totalWidth <= barOrNull->width());
            roomyFirstWidth = barOrNull->tabRect(0).width();
            CHECK(roomyFirstWidth > metrics.horizontalAdvance(titles.at(0)));
        }
        if (width == SHORT_STRIP_WIDTH)
        {
            // The tabs shrink together to fit before the strip would scroll.
            CHECK(totalWidth <= barOrNull->width());
            CHECK(barOrNull->tabRect(0).width() < roomyFirstWidth);
        }
    }
}

TEST_CASE("A document tab's tool tip opens below the strip and covers no tab", "[editor][layout][document-tabs]")
{
    DocumentWell well;
    const QStringList titles{QStringLiteral("Project Settings"),
                             QStringLiteral("opening.world.json"),
                             QStringLiteral("Scripts")};
    QList<QWidget*> documents;
    for (const QString& title : titles)
    {
        QWidget* document = new QWidget;
        document->setObjectName(QStringLiteral("document:") + title);
        well.AddDocument(document, title, DocumentCloseMode::OwnerCloses);
        documents.append(document);
    }
    well.setFixedSize(SHORT_STRIP_WIDTH, STRIP_HEIGHT);
    well.show();
    for (QWidget* document : documents)
    {
        REQUIRE(well.OpenDocument(document) == true);
    }
    QApplication::processEvents();
    QTabWidget* groupOrNull = well.findChild<QTabWidget*>(QStringLiteral("documentGroup"));
    REQUIRE(groupOrNull != nullptr);
    QTabBar* barOrNull = groupOrNull->tabBar();
    const QRect tab = barOrNull->tabRect(1);
    const QPoint inside = tab.center();
    QHelpEvent help(QEvent::ToolTip, inside, barOrNull->mapToGlobal(inside));
    QApplication::sendEvent(barOrNull, &help);
    QWidget* tipOrNull = FindToolTipWindowOrNull();
    REQUIRE(tipOrNull != nullptr);
    // The tip starts at the tab's left edge and below the strip, so neighbouring tabs stay readable.
    CHECK(tipOrNull->geometry().top() >= barOrNull->mapToGlobal(QPoint(0, barOrNull->height())).y());
    CHECK(tipOrNull->geometry().left() >= barOrNull->mapToGlobal(QPoint(tab.left(), 0)).x() - 1);
    // A pointer over no tab shows no tip.
    QToolTip::hideText();
    QHelpEvent none(QEvent::ToolTip, QPoint(inside.x(), barOrNull->height() + 1), QPoint());
    REQUIRE(barOrNull->tabAt(none.pos()) < 0);
    QApplication::sendEvent(barOrNull, &none);
    // Qt fades a hidden tip out, so it closes shortly after, not at once.
    CHECK(QTest::qWaitFor([]() { return FindToolTipWindowOrNull() == nullptr; }, TOOL_TIP_CLOSE_MILLISECONDS) == true);
}

TEST_CASE("The Play notice stays a compact strip and never pushes the docks, at narrow and MacBook Air sizes",
          "[editor][layout][play]")
{
    // A MacBook at its default window, a MacBook Air maximized, and a narrow window.
    constexpr int NARROW_WIDTH = 640;
    constexpr int MACBOOK_WIDTH = 1024;
    constexpr int MACBOOK_HEIGHT = 666;
    constexpr int MACBOOK_AIR_WIDTH = 1470;
    constexpr int MACBOOK_AIR_HEIGHT = 920;
    // The strip reads in about two lines on a wide window; a narrow one wraps the same words onto more.
    constexpr int WIDE_LINE_LIMIT = 2;
    constexpr int NARROW_LINE_LIMIT = 5;
    // The notice may never take more than this share of the window's height.
    constexpr int MAXIMUM_HEIGHT_PERCENT = 25;
    constexpr int PERCENT = 100;
    constexpr int NOTICE_SETTLE_MILLISECONDS = 1000;
    const QString longNote = QStringLiteral("Engine Raster leaves out ray-traced lighting, refraction and volumes. "
                                            "Use Raster for Play to see the World as the game draws it.");
    struct Size
    {
        int Width;
        int Height;
        int LineLimit;
    };
    for (const Size size : {Size{NARROW_WIDTH, MACBOOK_HEIGHT, NARROW_LINE_LIMIT},
                            Size{MACBOOK_WIDTH, MACBOOK_HEIGHT, WIDE_LINE_LIMIT + 1},
                            Size{MACBOOK_AIR_WIDTH, MACBOOK_AIR_HEIGHT, WIDE_LINE_LIMIT}})
    {
        QTemporaryDir directory;
        EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
        QWidget layoutHost;
        MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
        QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
        REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
        descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
        descriptor.close();
        window.setParent(&layoutHost, Qt::Widget);
        layoutHost.show();
        window.resize(size.Width, size.Height);
        window.show();
        controller.OpenProject(descriptor.fileName());
        QApplication::processEvents();
        Reset(window);
        WorldWorkspace* world = window.findChild<WorldWorkspace*>();
        REQUIRE(world != nullptr);
        REQUIRE(world->Create(QFileInfo(directory.path()).canonicalFilePath() +
                              QStringLiteral("/opening.world.json")) == true);
        REQUIRE(window.GetDocumentWell().OpenDocument(world) == true);
        QApplication::processEvents();
        PlayProgressNotice* notice = window.findChild<PlayProgressNotice*>();
        REQUIRE(notice != nullptr);
        QLabel* text = notice->findChild<QLabel*>(QStringLiteral("playProgressText"));
        QLabel* note = notice->findChild<QLabel*>(QStringLiteral("playProgressNote"));
        QPushButton* stop = notice->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
        REQUIRE(text != nullptr);
        REQUIRE(note != nullptr);
        REQUIRE(stop != nullptr);
        const int worldHeightBefore = world->height();
        const int lineHeight = QFontMetrics(text->font()).lineSpacing();
        REQUIRE(worldHeightBefore > 0);
        for (const PlayProgressStage stage : {PlayProgressStage::WaitingForFirstFrame, PlayProgressStage::Controllable})
        {
            for (const bool hasNote : {false, true})
            {
                notice->ShowStage(stage, QStringLiteral("opening"), QStringLiteral("spawn"), true);
                notice->SetNote(hasNote == true ? longNote : QString());
                QApplication::processEvents();
                QApplication::processEvents();
                // The wrapped labels reach their final height through a few posted layout requests (toolbar, then
                // window); how many passes that takes depends on which tool windows are open, so wait for it.
                static_cast<void>(
                    QTest::qWaitFor([notice]() { return notice->height() == notice->sizeHint().height(); },
                                    NOTICE_SETTLE_MILLISECONDS));
                INFO("window " << size.Width << "x" << size.Height << ", stage " << int(stage) << ", note " << hasNote
                               << ", notice " << notice->width() << "x" << notice->height() << ", world "
                               << world->width() << "x" << world->height());
                REQUIRE(notice->isVisible() == true);
                // The strip is its text's lines, the larger of that and its button, and the toolbar's padding.
                const int lines = size.LineLimit + (hasNote == true ? size.LineLimit : 0);
                const int padding = 2 * design::SPACING_LARGE;
                CHECK(notice->height() <= qMax(lines * lineHeight, stop->sizeHint().height()) + padding);
                CHECK(notice->height() * PERCENT <= window.height() * MAXIMUM_HEIGHT_PERCENT);
                // The text is fully shown: its label is as tall as the words need at its width, and the Stop or
                // Cancel button sits inside the strip at its right edge.
                CHECK(text->height() >= text->heightForWidth(text->width()));
                CHECK(stop->geometry().right() <= notice->width());
                CHECK(stop->isVisible() == true);
                // The docks give up only the strip's own height, never more.
                CHECK(worldHeightBefore - world->height() <= notice->height() + design::SPACING_LARGE);
            }
        }
        notice->ShowStage(PlayProgressStage::Hidden, QStringLiteral("opening"), QStringLiteral("spawn"), true);
        QApplication::processEvents();
        CHECK(world->height() >= worldHeightBefore - design::SPACING_LARGE);
    }
}

TEST_CASE("The Play notice stays compact with Output open, setup notice shown, sky controls and restart",
          "[editor][layout][play]")
{
    constexpr int NARROW_WIDTH = 640;
    constexpr int MACBOOK_WIDTH = 1024;
    constexpr int MACBOOK_HEIGHT = 666;
    constexpr int MACBOOK_AIR_WIDTH = 1470;
    constexpr int MACBOOK_AIR_HEIGHT = 920;
    constexpr int WIDE_LINE_LIMIT = 2;
    constexpr int NARROW_LINE_LIMIT = 6;
    constexpr int MAXIMUM_HEIGHT_PERCENT = 25;
    constexpr int PERCENT = 100;
    constexpr int NOTICE_SETTLE_MILLISECONDS = 1000;
    constexpr int MINIMUM_USABLE_WORLD_HEIGHT = 120;
    struct WindowSpec final
    {
        int Width;
        int Height;
        int LineLimit;
    };
    const QString longNote = QStringLiteral("Engine Raster leaves out ray-traced lighting, refraction and volumes. "
                                            "Use Raster for Play to see the World as the game draws it.");
    for (const WindowSpec spec : {WindowSpec{NARROW_WIDTH, MACBOOK_HEIGHT, NARROW_LINE_LIMIT},
                                  WindowSpec{MACBOOK_WIDTH, MACBOOK_HEIGHT, WIDE_LINE_LIMIT + 1},
                                  WindowSpec{MACBOOK_AIR_WIDTH, MACBOOK_AIR_HEIGHT, WIDE_LINE_LIMIT}})
    {
        QTemporaryDir directory;
        EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
        QWidget layoutHost;
        MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
        QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
        REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
        descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
        descriptor.close();
        window.setParent(&layoutHost, Qt::Widget);
        layoutHost.show();
        window.resize(spec.Width, spec.Height);
        window.show();
        controller.OpenProject(descriptor.fileName());
        QApplication::processEvents();
        Reset(window);
        WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
        QDockWidget* outputDockOrNull = window.findChild<QDockWidget*>(QStringLiteral("outputDock"));
        QToolBar* setupNoticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
        QToolButton* setupDismissOrNull = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
        PlayProgressNotice* noticeOrNull = window.findChild<PlayProgressNotice*>();
        REQUIRE(worldOrNull != nullptr);
        REQUIRE(outputDockOrNull != nullptr);
        REQUIRE(setupNoticeOrNull != nullptr);
        REQUIRE(setupDismissOrNull != nullptr);
        REQUIRE(noticeOrNull != nullptr);
        REQUIRE(worldOrNull->Create(QFileInfo(directory.path()).canonicalFilePath() +
                                    QStringLiteral("/opening.world.json")) == true);
        REQUIRE(window.GetDocumentWell().OpenDocument(worldOrNull) == true);
        QWidget* viewportOrNull = worldOrNull->findChild<QWidget*>(QStringLiteral("worldViewport"));
        QLabel* textOrNull = noticeOrNull->findChild<QLabel*>(QStringLiteral("playProgressText"));
        QPushButton* stopOrNull = noticeOrNull->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
        QWidget* skyControlsOrNull = noticeOrNull->findChild<QWidget*>(QStringLiteral("playSkyControls"));
        REQUIRE(viewportOrNull != nullptr);
        REQUIRE(textOrNull != nullptr);
        REQUIRE(stopOrNull != nullptr);
        REQUIRE(skyControlsOrNull != nullptr);

        // Open the Output dock so the central document has less vertical space, matching the reported setup.
        outputDockOrNull->show();
        QApplication::processEvents();
        const int lineHeight = QFontMetrics(textOrNull->font()).lineSpacing();
        const auto settleNotice = [noticeOrNull]() {
            QApplication::processEvents();
            QApplication::processEvents();
            static_cast<void>(QTest::qWaitFor(
                [noticeOrNull]() { return noticeOrNull->height() == noticeOrNull->sizeHint().height(); },
                NOTICE_SETTLE_MILLISECONDS));
        };
        const auto checkLayout = [&](bool hasSky, bool hasNote, bool hasSetupNotice, const char* phase) {
            INFO("window " << spec.Width << "x" << spec.Height << ", phase " << phase << ", sky " << hasSky << ", note "
                           << hasNote << ", setup " << hasSetupNotice << ", notice " << noticeOrNull->width() << "x"
                           << noticeOrNull->height() << ", sizeHint " << noticeOrNull->sizeHint().width() << "x"
                           << noticeOrNull->sizeHint().height() << ", text " << textOrNull->width() << "x"
                           << textOrNull->height() << ", skyControls " << skyControlsOrNull->width() << "x"
                           << skyControlsOrNull->height() << ", world " << worldOrNull->width() << "x"
                           << worldOrNull->height() << ", viewport " << viewportOrNull->width() << "x"
                           << viewportOrNull->height() << ", window " << window.width() << "x" << window.height());
            REQUIRE(noticeOrNull->isVisible() == true);
            REQUIRE(setupNoticeOrNull->isVisible() == hasSetupNotice);
            const int lines = spec.LineLimit + (hasNote == true ? spec.LineLimit : 0);
            const int skyHeight = hasSky == true ? skyControlsOrNull->sizeHint().height() : 0;
            const int padding = 2 * design::SPACING_LARGE;
            const int expectedMax = qMax(lines * lineHeight, stopOrNull->sizeHint().height()) + skyHeight + padding;
            CHECK(noticeOrNull->height() <= expectedMax);
            CHECK(noticeOrNull->height() * PERCENT <= window.height() * MAXIMUM_HEIGHT_PERCENT);
            CHECK(textOrNull->height() >= textOrNull->heightForWidth(textOrNull->width()));
            CHECK(stopOrNull->isVisible() == true);
            CHECK(stopOrNull->geometry().right() <= noticeOrNull->width());
            const QRect stopInWindow(stopOrNull->mapTo(&window, QPoint(0, 0)), stopOrNull->size());
            CHECK(window.rect().contains(stopInWindow) == true);
            const QRect worldInWindow(worldOrNull->mapTo(&window, QPoint(0, 0)), worldOrNull->size());
            // At the 640x666 floor with Output, the setup banner, a Raster note and sky controls all open at once,
            // only ~97 px remain for the document; MacBook sizes keep a full usable World area.
            if (spec.Width >= MACBOOK_WIDTH)
            {
                CHECK(worldOrNull->height() >= MINIMUM_USABLE_WORLD_HEIGHT);
            }
            CHECK(worldOrNull->height() > 0);
            CHECK(window.rect().contains(worldInWindow) == true);
            if (viewportOrNull->isVisible() == true)
            {
                const QRect viewportInWindow(viewportOrNull->mapTo(&window, QPoint(0, 0)), viewportOrNull->size());
                CHECK(viewportOrNull->height() > 0);
                CHECK(window.rect().contains(viewportInWindow) == true);
            }
        };

        for (const bool hasSetupNotice : {true, false})
        {
            if (hasSetupNotice == true)
            {
                controller.ReportProjectSetupProblem(
                    QStringLiteral("Rendering tools need preparation.\nslangc was not found."));
                QApplication::processEvents();
                REQUIRE(setupNoticeOrNull->isVisible() == true);
            }
            else
            {
                setupDismissOrNull->click();
                QApplication::processEvents();
                REQUIRE(setupNoticeOrNull->isVisible() == false);
            }
            const int worldHeightBefore = worldOrNull->height();
            REQUIRE(worldHeightBefore > 0);
            if (spec.Width >= MACBOOK_WIDTH)
            {
                REQUIRE(worldHeightBefore >= MINIMUM_USABLE_WORLD_HEIGHT);
            }
            for (const bool hasSky : {false, true})
            {
                for (const char* cycle : {"first", "restart"})
                {
                    if (hasSky == true)
                    {
                        CHECK(noticeOrNull->BeginSessionControls(true).isEmpty() == false);
                    }
                    noticeOrNull->ShowStage(PlayProgressStage::WaitingForFirstFrame,
                                            QStringLiteral("opening"),
                                            QStringLiteral("spawn"),
                                            true);
                    noticeOrNull->SetNote(longNote);
                    settleNotice();
                    checkLayout(false, true, hasSetupNotice, cycle);
                    CHECK(worldHeightBefore - worldOrNull->height() <= noticeOrNull->height() + design::SPACING_LARGE);

                    noticeOrNull->ShowStage(PlayProgressStage::Controllable,
                                            QStringLiteral("opening"),
                                            QStringLiteral("spawn"),
                                            true);
                    settleNotice();
                    checkLayout(hasSky, true, hasSetupNotice, cycle);
                    CHECK(worldHeightBefore - worldOrNull->height() <= noticeOrNull->height() + design::SPACING_LARGE);

                    noticeOrNull->ShowStage(PlayProgressStage::Hidden,
                                            QStringLiteral("opening"),
                                            QStringLiteral("spawn"),
                                            true);
                    noticeOrNull->SetNote(QString());
                    QApplication::processEvents();
                    CHECK(noticeOrNull->isVisible() == false);
                    CHECK(worldOrNull->height() >= worldHeightBefore - design::SPACING_LARGE);
                }
            }
        }
    }
}

TEST_CASE("First Play in the viewport keeps the Play notice compact from World and Scripts tabs on macOS",
          "[editor][layout][play][.play-native]")
{
#if !defined(Q_OS_MACOS) || !defined(LUDUS_FIRST_PERSON_PLAYER) || !defined(LUDUS_EDITOR_EXECUTABLE)
    SKIP("Needs macOS, the Metal first-person player and the editor executable.");
#else
    constexpr int MACBOOK_WIDTH = 1024;
    constexpr int MACBOOK_HEIGHT = 666;
    constexpr int PROJECT_WAIT_MILLISECONDS = 30'000;
    constexpr int PLAY_WAIT_MILLISECONDS = 120'000;
    constexpr int MAXIMUM_NOTICE_HEIGHT_PERCENT = 25;
    constexpr int PERCENT = 100;
    constexpr int MINIMUM_USABLE_WORLD_HEIGHT = 120;
    constexpr int POLL_MILLISECONDS = 20;
    constexpr int SETTLE_POLLS = 5;
    constexpr int NOTICE_SETTLE_MILLISECONDS = 1000;
    constexpr qsizetype OUTPUT_SHOWN_CHARACTERS = 2000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    const QString worldPath = QDir(root).filePath(QStringLiteral("first-play.world.json"));
    {
        QFile file(descriptor);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        file.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
        file.close();
    }
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        worldPath) == true);
    REQUIRE(QFile::setPermissions(worldPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner) == true);
    QString startError;
    REQUIRE(WritePlayStartSettings(root,
                                   {
                                       .World = QStringLiteral("first-play.world.json"),
                                       .Controller = PlayController::FirstPerson,
                                       .Spawn = QStringLiteral("entrance"),
                                       .Renderer = PlayRenderer::Raster,
                                   },
                                   startError) == true);
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.BuiltInPlayerPath = QStringLiteral(LUDUS_FIRST_PERSON_PLAYER);
    tooling.EditorExecutablePath = QStringLiteral(LUDUS_EDITOR_EXECUTABLE);
    QTemporaryDir settings;
    REQUIRE(settings.isValid() == true);
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(MACBOOK_WIDTH, MACBOOK_HEIGHT);
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(descriptor);
    QAction* playOrNull = window.findChild<QAction*>(QStringLiteral("play.start"));
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    ScriptWorkspace* scriptsOrNull = window.findChild<ScriptWorkspace*>();
    PlayProgressNotice* noticeOrNull = window.findChild<PlayProgressNotice*>();
    QDockWidget* outputDockOrNull = window.findChild<QDockWidget*>(QStringLiteral("outputDock"));
    QToolBar* setupNoticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QToolButton* setupDismissOrNull = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
    REQUIRE(playOrNull != nullptr);
    REQUIRE(worldOrNull != nullptr);
    REQUIRE(scriptsOrNull != nullptr);
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(outputDockOrNull != nullptr);
    REQUIRE(setupNoticeOrNull != nullptr);
    REQUIRE(setupDismissOrNull != nullptr);
    QPushButton* stopOrNull = noticeOrNull->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
    QLabel* textOrNull = noticeOrNull->findChild<QLabel*>(QStringLiteral("playProgressText"));
    REQUIRE(stopOrNull != nullptr);
    REQUIRE(textOrNull != nullptr);
    REQUIRE(QTest::qWaitFor(
                [&controller, playOrNull]() {
                    return playOrNull->isEnabled() == true && controller.State().OperationPhase == Phase::Idle &&
                           controller.State().Result.Kind != Outcome::None;
                },
                PROJECT_WAIT_MILLISECONDS) == true);
    REQUIRE(worldOrNull->Open(worldPath) == true);
    REQUIRE(QTest::qWaitFor([worldOrNull]() { return worldOrNull->IsPlayViewportReady() == true; },
                            PLAY_WAIT_MILLISECONDS) == true);
    worldOrNull->SetPlayMode(PlayMode::InViewport);
    QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(statusOrNull != nullptr);

    const auto checkNoticeAndViewport = [&](const char* scenario, const char* phase) {
        QApplication::processEvents();
        static_cast<void>(
            QTest::qWaitFor([noticeOrNull]() { return noticeOrNull->height() == noticeOrNull->sizeHint().height(); },
                            NOTICE_SETTLE_MILLISECONDS));
        QWidget* viewportOrNull = worldOrNull->findChild<QWidget*>(QStringLiteral("worldViewport"));
        INFO("scenario " << scenario << ", phase " << phase << ", window " << window.width() << "x" << window.height()
                         << ", notice " << noticeOrNull->width() << "x" << noticeOrNull->height() << ", sizeHint "
                         << noticeOrNull->sizeHint().width() << "x" << noticeOrNull->sizeHint().height() << ", text "
                         << textOrNull->width() << "x" << textOrNull->height() << ", world " << worldOrNull->width()
                         << "x" << worldOrNull->height() << ", worldVisible " << worldOrNull->isVisible()
                         << ", viewport " << (viewportOrNull != nullptr ? viewportOrNull->width() : -1) << "x"
                         << (viewportOrNull != nullptr ? viewportOrNull->height() : -1));
        CHECK(noticeOrNull->height() * PERCENT <= window.height() * MAXIMUM_NOTICE_HEIGHT_PERCENT);
        CHECK(textOrNull->height() >= textOrNull->heightForWidth(textOrNull->width()));
        CHECK(stopOrNull->isVisible() == true);
        const QRect stopInWindow(stopOrNull->mapTo(&window, QPoint(0, 0)), stopOrNull->size());
        CHECK(window.rect().contains(stopInWindow) == true);
        if (worldOrNull->isVisible() == true)
        {
            CHECK(worldOrNull->height() >= MINIMUM_USABLE_WORLD_HEIGHT);
        }
        if (viewportOrNull != nullptr && viewportOrNull->isVisible() == true)
        {
            const QRect viewportInWindow(viewportOrNull->mapTo(&window, QPoint(0, 0)), viewportOrNull->size());
            CHECK(viewportOrNull->height() > 0);
            CHECK(window.rect().contains(viewportInWindow) == true);
        }
    };

    const auto runPlayCase = [&](const char* scenario,
                                 bool shouldStartFromScripts,
                                 bool shouldShowOutput,
                                 bool shouldShowSetupNotice) {
        if (shouldShowOutput == true)
        {
            outputDockOrNull->show();
        }
        else
        {
            outputDockOrNull->hide();
        }
        if (shouldShowSetupNotice == true)
        {
            controller.ReportProjectSetupProblem(
                QStringLiteral("Rendering tools need preparation.\nslangc was not found."));
        }
        else
        {
            setupDismissOrNull->click();
        }
        REQUIRE(window.GetDocumentWell().OpenDocument(worldOrNull) == true);
        REQUIRE(QTest::qWaitFor(
                    [&controller, playOrNull, worldOrNull]() {
                        return controller.State().OperationPhase == Phase::Idle && playOrNull->isEnabled() == true &&
                               worldOrNull->IsPlayViewportReady() == true;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
        QApplication::processEvents();
        const int worldHeightBefore = worldOrNull->height();
        if (shouldStartFromScripts == true)
        {
            REQUIRE(window.GetDocumentWell().OpenDocument(scriptsOrNull) == true);
            QApplication::processEvents();
        }
        playOrNull->trigger();
        QElapsedTimer timer;
        timer.start();
        bool hasSeenPreparation = false;
        while (noticeOrNull->GetStage() != PlayProgressStage::Controllable && timer.elapsed() < PLAY_WAIT_MILLISECONDS)
        {
            const PlayProgressStage stage = noticeOrNull->GetStage();
            if (stage != PlayProgressStage::Hidden && stage != PlayProgressStage::Controllable)
            {
                if (hasSeenPreparation == false)
                {
                    hasSeenPreparation = true;
                    checkNoticeAndViewport(scenario, "preparation");
                }
            }
            if (hasSeenPreparation == true && stage == PlayProgressStage::Hidden)
            {
                break;
            }
            QTest::qWait(POLL_MILLISECONDS);
        }
        INFO("Scenario: " << scenario << "\nPlay status: " << controller.PlayState().Message.toStdString()
                          << "\nStatus bar: " << statusOrNull->text().toStdString()
                          << "\nLast result: " << controller.State().Result.Message.toStdString() << "\nOutput ends:\n"
                          << controller.Log().Text().right(OUTPUT_SHOWN_CHARACTERS).toStdString());
        REQUIRE(noticeOrNull->GetStage() == PlayProgressStage::Controllable);
        QTest::qWait(POLL_MILLISECONDS * SETTLE_POLLS);
        checkNoticeAndViewport(scenario, "controllable");
        if (shouldStartFromScripts == true)
        {
            REQUIRE(window.GetDocumentWell().OpenDocument(worldOrNull) == true);
            QApplication::processEvents();
            checkNoticeAndViewport(scenario, "controllable-world-tab");
        }
        stopOrNull->click();
        REQUIRE(QTest::qWaitFor(
                    [&controller, noticeOrNull]() {
                        return controller.State().OperationPhase == Phase::Idle &&
                               noticeOrNull->GetStage() == PlayProgressStage::Hidden;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
        QApplication::processEvents();
        CHECK(noticeOrNull->isVisible() == false);
        if (shouldStartFromScripts == false)
        {
            CHECK(worldOrNull->height() >= worldHeightBefore - design::SPACING_LARGE);
        }
        else
        {
            REQUIRE(window.GetDocumentWell().OpenDocument(worldOrNull) == true);
            QApplication::processEvents();
            CHECK(worldOrNull->height() >= worldHeightBefore - design::SPACING_LARGE);
        }
    };

    runPlayCase("world-setup-dismissed", false, false, false);
    runPlayCase("world-setup-dismissed-restart", false, false, false);
    runPlayCase("scripts-tab", true, false, false);
    runPlayCase("world-output-open", false, true, false);
    runPlayCase("world-setup-visible", false, false, true);
    worldOrNull->StopPreview();
#endif
}

TEST_CASE("The viewport toolbar maximizes the World viewport and its button brings the panels back",
          "[editor][layout][focus-viewport]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    QFile descriptor(directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(descriptor.open(QIODevice::WriteOnly) == true);
    descriptor.write(QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    descriptor.close();
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    const QSize macBookAir(1470, 920);
    window.resize(macBookAir);
    window.show();
    controller.OpenProject(descriptor.fileName());
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    QApplication::processEvents();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    QWidget* viewportWidget = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewportWidget != nullptr);
    QToolButton* button = viewportWidget->findChild<QToolButton*>(QStringLiteral("viewportFocusViewport"));
    REQUIRE(button != nullptr);
    QAction* focus = window.findChild<QAction*>(QStringLiteral("view.focusViewport"));
    REQUIRE(focus != nullptr);
    REQUIRE(focus->isChecked() == false);
    // A desktop platform shrinks a window larger than its screen after show, and a hosted Windows runner has a
    // 1024-pixel desktop. There the viewport row overflows before Maximize and its overflow menu offers it, so the
    // on-row check needs the MacBook Air width; the button still works, and shows once the panels are hidden.
    if (window.size() == macBookAir)
    {
        CHECK(button->isVisibleTo(viewportWidget) == true);
    }
    CHECK(button->toolTip().startsWith(QStringLiteral("Maximize viewport")) == true);
    CHECK(button->toolTip().contains(QStringLiteral("Shift+Alt+Return")) == true);
    const QIcon maximize = button->icon();
    button->click();
    QApplication::processEvents();
    CHECK(focus->isChecked() == true);
    CHECK(world->IsChromeVisible() == false);
    // The way back is on screen: the same button, now saying what it does.
    CHECK(button->isVisibleTo(viewportWidget) == true);
    CHECK(button->toolTip().startsWith(QStringLiteral("Restore panels")) == true);
    CHECK(button->icon().cacheKey() != maximize.cacheKey());
    button->click();
    QApplication::processEvents();
    CHECK(focus->isChecked() == false);
    CHECK(world->IsChromeVisible() == true);
    CHECK(button->toolTip().startsWith(QStringLiteral("Maximize viewport")) == true);
    // The shortcut and the menu change the same state, and the button follows them.
    focus->trigger();
    QApplication::processEvents();
    CHECK(button->toolTip().startsWith(QStringLiteral("Restore panels")) == true);
    focus->trigger();
    QApplication::processEvents();
    CHECK(button->toolTip().startsWith(QStringLiteral("Maximize viewport")) == true);
}
