// Visual Studio-style editor shell: document well, tool windows, commands and layout
// persistence (docs/development/editor-workspace.md#workspace-layout).

#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_keymap.h"
#include "internal/command_palette.h"
#include "internal/content_world_usages.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/editor_files.h"
#include "internal/editor_icons.h"
#include "internal/error_list.h"
#include "internal/main_window.h"
#include "internal/notice_banner.h"
#include "internal/options_dialog.h"
#include "internal/project_explorer.h"
#include "internal/render_graph_build_settings.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_scene_participation.h"
#include "internal/render_graph_shader_language.h"
#if defined(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)
#    include "internal/render_graph_preview.h"
#    include "internal/rendering_workspace_status.h"
#endif
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/rendering_layouts.h"
#include "internal/status_readiness.h"
#include "internal/theme_preferences.h"
#include "internal/workspace_style.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/world_feature.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsScene>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLatin1StringView>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSize>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStringList>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWindow>

using namespace ludus::editor;
using ludus::foundation::int32;

namespace
{
/// objectNames of every tool window the shell creates.
QStringList GetToolWindows()
{
    return {
        QStringLiteral("projectExplorerDock"),
        QStringLiteral("propertiesDock"),
        QStringLiteral("errorListDock"),
        QStringLiteral("outputDock"),
        QStringLiteral("contentDock"),
        QStringLiteral("renderPreviewDock"),
        QStringLiteral("liveInspectorDock"),
        QStringLiteral("timingDock"),
    };
}
/// objectNames of the command buttons the Renderer document had before its commands
/// moved to the shell's menus and Render Graph toolbar.
QStringList GetRetiredRendererButtons()
{
    return {
        QStringLiteral("renderGraphNew"),
        QStringLiteral("renderGraphOpen"),
        QStringLiteral("renderGraphValidate"),
        QStringLiteral("renderGraphBuild"),
        QStringLiteral("renderGraphBuildPreview"),
        QStringLiteral("renderGraphCook"),
        QStringLiteral("renderGraphLivePreview"),
    };
}
constexpr QLatin1StringView PACKAGE_GRAPH{"renderer/main.lurender.json"};
// Diagnostic rows the default Error List shows without scrolling.
constexpr int32 MIN_VISIBLE_DIAGNOSTIC_ROWS = 2;
/// Alpha of an icon pixel inside a stroke, away from its antialiased edge.
constexpr int32 OPAQUE_ICON_ALPHA = 255;
/// Logical window sizes the toolbars must fit: HD, WXGA+, Full HD and QHD.
constexpr int32 WINDOW_WIDTH_HD = 1280;
constexpr int32 WINDOW_HEIGHT_HD = 720;
constexpr int32 WINDOW_WIDTH_WXGA_PLUS = 1440;
constexpr int32 WINDOW_HEIGHT_WXGA_PLUS = 900;
constexpr int32 WINDOW_WIDTH_FULL_HD = 1920;
constexpr int32 WINDOW_HEIGHT_FULL_HD = 1080;
constexpr int32 WINDOW_WIDTH_QHD = 2560;
constexpr int32 WINDOW_HEIGHT_QHD = 1440;
// The render-graph canvas keeps room for several nodes beside the source tree, and the
// tree keeps room for nested node names.
constexpr int32 MIN_CANVAS_WIDTH_PIXELS = 300;
constexpr int32 MIN_SOURCE_TREE_WIDTH_PIXELS = 150;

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

QString WriteCleanProject(const QTemporaryDir& directory)
{
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    WriteBytes(descriptor, QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    return descriptor;
}

void WriteGraphPackage(const QDir& package)
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    for (const QString& file : {QStringLiteral("main.lurender.json"),
                                QStringLiteral("rasterize.lurender.json"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/geometry.slang")})
    {
        WriteBytes(package.filePath(file), ReadBytes(source.filePath(file)));
    }
    QByteArray manifest = ReadBytes(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteBytes(package.filePath(QStringLiteral("main.lushader.json")), manifest);
}

/// Version-1 project whose source root is the temporary directory, with the RG2 offscreen
/// render-graph package under renderer/.
QString WriteProject(const QTemporaryDir& directory)
{
    WriteGraphPackage(QDir(directory.filePath(QStringLiteral("renderer"))));
    return WriteCleanProject(directory);
}

DocumentWell& Well(const MainWindow& window)
{
    DocumentWell* well = window.findChild<DocumentWell*>();
    REQUIRE(well != nullptr);
    return *well;
}

QDockWidget* Dock(const MainWindow& window, const QString& name)
{
    QDockWidget* dock = window.findChild<QDockWidget*>(name);
    REQUIRE(dock != nullptr);
    return dock;
}

QAction* Action(const MainWindow& window, const QString& name)
{
    QAction* action = window.findChild<QAction*>(name);
    REQUIRE(action != nullptr);
    return action;
}

QWidget* Document(const MainWindow& window, const QString& name)
{
    QWidget* document = window.findChild<QWidget*>(name);
    REQUIRE(document != nullptr);
    return document;
}

void Settle()
{
    // Dock sizes and tab-group geometry apply on the event loop after a layout change.
    QApplication::processEvents();
    QTest::qWait(20);
    QApplication::processEvents();
}

/// Height from which the default opens the project resources in the bottom group (main_window_layout.cpp).
constexpr int32 TALL_WINDOW_PIXELS = 1300;

/// True for the tool windows the default shows in the bottom group: the project resources.
bool IsProjectResource(const QString& name)
{
    return name == QStringLiteral("projectExplorerDock") || name == QStringLiteral("contentDock") ||
           name == QStringLiteral("renderPreviewDock");
}

void CheckDefaultToolWindows(const MainWindow& window)
{
    CHECK(window.centralWidget() == &Well(window));
    // The viewport-first default: Properties open on the right, nothing on the left, and one bottom group whose
    // diagnostics stay closed until needed. Its project resources are open only in a tall window.
    const bool isTallWindow = window.height() >= TALL_WINDOW_PIXELS;
    for (const QString& name : GetToolWindows())
    {
        INFO(name.toStdString());
        const bool isBottom = window.dockWidgetArea(Dock(window, name)) == Qt::BottomDockWidgetArea;
        const bool isOpenResource = IsProjectResource(name) == true && isTallWindow == true;
        CHECK(Dock(window, name)->isHidden() == (isBottom == true && isOpenResource == false));
        CHECK(Dock(window, name)->isFloating() == false);
        CHECK(window.dockWidgetArea(Dock(window, name)) != Qt::LeftDockWidgetArea);
    }
    for (const QString& command : {QStringLiteral("view.output"),
                                   QStringLiteral("view.timing"),
                                   QStringLiteral("view.errorList"),
                                   QStringLiteral("view.renderPreview"),
                                   QStringLiteral("view.content"),
                                   QStringLiteral("view.projectExplorer")})
    {
        Action(window, command)->trigger();
    }
    Settle();
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    QDockWidget* properties = Dock(window, QStringLiteral("propertiesDock"));
    QDockWidget* errors = Dock(window, QStringLiteral("errorListDock"));
    // Properties on the right; the project resources and the diagnostics share one group under the documents.
    CHECK(window.dockWidgetArea(explorer) == Qt::BottomDockWidgetArea);
    CHECK(window.dockWidgetArea(properties) == Qt::RightDockWidgetArea);
    CHECK(window.dockWidgetArea(errors) == Qt::BottomDockWidgetArea);
    CHECK(window.tabifiedDockWidgets(explorer).contains(properties) == false);
    CHECK(window.tabifiedDockWidgets(explorer).contains(Dock(window, QStringLiteral("contentDock"))) == true);
    CHECK(window.tabifiedDockWidgets(explorer).contains(Dock(window, QStringLiteral("renderPreviewDock"))) == true);
    CHECK(window.tabifiedDockWidgets(explorer).contains(errors) == true);
    CHECK(window.tabifiedDockWidgets(properties).contains(Dock(window, QStringLiteral("liveInspectorDock"))) == true);
    CHECK(window.tabifiedDockWidgets(errors).contains(Dock(window, QStringLiteral("outputDock"))) == true);
    CHECK(window.tabifiedDockWidgets(errors).contains(Dock(window, QStringLiteral("timingDock"))) == true);
}

/// Every toolbar command is shown in full: none hidden behind the overflow button and no
/// button narrower than its text needs.
void CheckToolbarsUnclipped(const MainWindow& window)
{
    for (QToolBar* toolbar : window.findChildren<QToolBar*>())
    {
        if (toolbar->isHidden() == true || toolbar->parentWidget() != &window)
        {
            continue;
        }
        INFO(toolbar->objectName().toStdString());
        QToolButton* overflowOrNull = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        CHECK((overflowOrNull == nullptr || overflowOrNull->isVisible() == false));
        for (QAction* action : toolbar->actions())
        {
            // Separators and commands hidden by context (session commands while no game runs) draw nothing.
            if (action->isSeparator() == true || action->isVisible() == false)
            {
                continue;
            }
            QWidget* button = toolbar->widgetForAction(action);
            REQUIRE(button != nullptr);
            INFO(action->iconText().toStdString());
            CHECK(button->isVisible() == true);
            CHECK(button->width() >= button->sizeHint().width());
        }
    }
}

/// Every push button in a widget tree is at least as wide as its text needs.
void CheckButtonsUnclipped(const QWidget& root)
{
    for (QPushButton* button : root.findChildren<QPushButton*>())
    {
        if (button->isVisible() == false)
        {
            continue;
        }
        INFO(button->text().toStdString());
        CHECK(button->width() >= button->sizeHint().width());
    }
}

/// The page the Properties tool window shows.
QWidget* CurrentProperties(const MainWindow& window)
{
    QStackedWidget* stack = window.findChild<QStackedWidget*>(QStringLiteral("propertiesStack"));
    REQUIRE(stack != nullptr);
    REQUIRE(stack->currentWidget() != nullptr);
    return stack->currentWidget();
}

/// True when a visible label in root shows exactly text.
bool ShowsLabel(const QWidget& root, const QString& text)
{
    for (const QLabel* label : root.findChildren<QLabel*>())
    {
        if (label->isVisible() == true && label->text() == text)
        {
            return true;
        }
    }
    return false;
}

// Node renaming exposes the name in an editor and the kind as a separate label.
bool HasVisibleGraphNodeFields(const QWidget& root, const QString& identity, const QString& kind)
{
    const QLineEdit* nameOrNull = root.findChild<QLineEdit*>(QStringLiteral("renderGraphNodeName"));
    return nameOrNull != nullptr && nameOrNull->isVisible() == true && nameOrNull->text() == identity &&
           ShowsLabel(root, kind) == true;
}

/// Click a node on the canvas, as a user selects it.
void ClickNode(RenderGraphCanvas& inoutCanvas, const QString& node)
{
    REQUIRE(inoutCanvas.HasNode(node) == true);
    const QPointF position = inoutCanvas.GetNodePosition(node) + QPointF(20, 10);
    inoutCanvas.centerOn(position);
    QTest::mouseClick(inoutCanvas.viewport(), Qt::LeftButton, Qt::NoModifier, inoutCanvas.mapFromScene(position));
    Settle();
}

void Capture(QWidget& inoutWindow, const QString& name)
{
    // Optional captures are for human review, never a golden-image assertion.
    const QString prefix = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (prefix.isEmpty() == false)
    {
        REQUIRE(inoutWindow.grab().save(prefix + QStringLiteral("-") + name + QStringLiteral(".png")) == true);
    }
}

QString ProjectLayoutFile(const QTemporaryDir& settings)
{
    const QDir projects(QDir(settings.path()).filePath(QStringLiteral("projects")));
    const QStringList files = projects.entryList({QStringLiteral("*.json")}, QDir::Files);
    REQUIRE(files.size() == 1);
    return projects.filePath(files.first());
}

void CloseWindow(MainWindow& inoutWindow)
{
    REQUIRE(inoutWindow.close() == true);
}
} // namespace

TEST_CASE("Shell puts documents in the centre and tool windows around them", "[editor][layout][shell]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    Settle();
    DocumentWell& well = Well(window);
    QWidget* welcome = Document(window, QStringLiteral("projectWelcome"));
    CHECK(well.GetActiveDocumentOrNull() == welcome);
    QPushButton* guideOrNull = welcome->findChild<QPushButton*>(QStringLiteral("welcomeFirstProjectGuide"));
    REQUIRE(guideOrNull != nullptr);
    CHECK(guideOrNull->isVisible() == true);
    CHECK(guideOrNull->isEnabled() == true);
    QPushButton* samples = window.findChild<QPushButton*>(QStringLiteral("welcomeOpenSample"));
    REQUIRE(samples != nullptr);
    CHECK(samples->isVisible() == true);
    REQUIRE(samples->menu() != nullptr);
    CHECK(samples->menu() == window.findChild<QMenu*>(QStringLiteral("openSampleMenu")));
    CHECK(window.findChild<QPushButton*>(QStringLiteral("openRecentProjectButton"))->isHidden() == true);
    CHECK(window.findChild<QPushButton*>(QStringLiteral("removeRecentProjectButton"))->isHidden() == true);
    QDockWidget* lists = Dock(window, QStringLiteral("worldListsDock"));
    CHECK(lists->isHidden() == true);
    Capture(window, QStringLiteral("start"));
    if (qEnvironmentVariableIsSet("LUDUS_EDITOR_LAYOUT_CAPTURE") == true)
    {
        REQUIRE(well.OpenDocument(Document(window, QStringLiteral("configurationWorkspace"))) == true);
        Settle();
        Capture(window, QStringLiteral("configuration"));
        REQUIRE(well.OpenDocument(welcome) == true);
    }
    CheckDefaultToolWindows(window);
    CHECK(well.IsDocumentAvailable(Document(window, QStringLiteral("configurationWorkspace"))) == true);
    CHECK(well.IsDocumentAvailable(window.findChild<WorldWorkspace*>()) == false);

    controller.OpenProject(WriteProject(directory));
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    Settle();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    CHECK(well.GetActiveDocumentOrNull() == world);
    CHECK(lists->isHidden() == false);
    CHECK(well.IsDocumentAvailable(welcome) == false);
    CHECK(well.GetGroupIndex(world) == 0);
    // The World's entity inspector is hosted by Properties, not inside the document.
    QWidget* worldProperties = Document(window, QStringLiteral("worldProperties"));
    CHECK(Dock(window, QStringLiteral("propertiesDock"))->isAncestorOf(worldProperties) == true);
    CHECK(worldProperties->isVisible() == true);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);

    for (const QSize& size : {QSize(1920, 1080), QSize(1280, 800)})
    {
        INFO(size.width());
        window.resize(size);
        Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
        Settle();
        CheckDefaultToolWindows(window);
        CHECK(window.width() == size.width());
        // Documents get most of the window; the two side tool windows keep useful default sizes.
        CHECK(well.width() * 100 >= window.width() * 60);
        CHECK(well.height() * 100 >= window.height() * 55);
        // The bottom group runs under the documents, so the explorer gets their width rather than a side column.
        CHECK(Dock(window, QStringLiteral("projectExplorerDock"))->width() * 100 >= well.width() * 90);
        CHECK(Dock(window, QStringLiteral("propertiesDock"))->width() >= 240);
        // Properties never becomes narrower than the inspector can lay out without clipping.
        CHECK(window.findChild<QStackedWidget*>(QStringLiteral("propertiesStack"))->minimumWidth() ==
              WORLD_PROPERTIES_MINIMUM_WIDTH);
        // The bottom tool windows keep room for several diagnostic rows. Measured on the
        // table, since the dock's own tab bar height differs between platform styles.
        QTableWidget* diagnostics = window.findChild<QTableWidget*>(QStringLiteral("errorListTable"));
        REQUIRE(diagnostics != nullptr);
        CHECK(diagnostics->viewport()->height() >=
              MIN_VISIBLE_DIAGNOSTIC_ROWS * diagnostics->verticalHeader()->defaultSectionSize());
        CheckToolbarsUnclipped(window);
        REQUIRE(well.OpenDocument(world) == true);
        Settle();
        // The default document and the tool windows have room for every command label.
        CheckButtonsUnclipped(*world);
        CheckButtonsUnclipped(*Dock(window, QStringLiteral("propertiesDock")));
        Capture(window, QStringLiteral("world-%1").arg(size.width()));
        REQUIRE(well.OpenDocument(renderer) == true);
        Settle();
        // The render-graph document is a canvas with its source tree; its commands are the
        // shell's, and its inspector and preview are tool windows.
        REQUIRE(renderer->GetDocument().IsLoaded() == true);
        CHECK(renderer->GetCanvas().isVisible() == true);
        CHECK(renderer->GetCanvas().width() > MIN_CANVAS_WIDTH_PIXELS);
        QWidget* tree = renderer->findChild<QWidget*>(QStringLiteral("renderGraphTree"));
        REQUIRE(tree != nullptr);
        CHECK(tree->width() >= MIN_SOURCE_TREE_WIDTH_PIXELS);
        for (const QString& name : GetRetiredRendererButtons())
        {
            INFO(name.toStdString());
            CHECK(window.findChild<QWidget*>(name) == nullptr);
        }
        CheckButtonsUnclipped(*renderer);
        CHECK(CurrentProperties(window)->objectName() == QStringLiteral("renderGraphProperties"));
        CheckButtonsUnclipped(*Dock(window, QStringLiteral("propertiesDock")));
        CheckToolbarsUnclipped(window);
        Capture(window, QStringLiteral("render-graph-%1").arg(size.width()));
        QDockWidget* preview = Dock(window, QStringLiteral("renderPreviewDock"));
        preview->raise();
        Settle();
        CHECK(preview->isAncestorOf(window.findChild<QWidget*>(QStringLiteral("renderGraphPreviewPanel"))) == true);
        CheckButtonsUnclipped(*preview);
        Capture(window, QStringLiteral("render-preview-%1").arg(size.width()));
    }
}

TEST_CASE("World Lists returns after an empty launch and remembers an explicit close", "[editor][layout][shell]")
{
    QTemporaryDir settings;
    QTemporaryDir directory;
    const QString preferences = settings.filePath(QStringLiteral("workspace.json"));
    const QString descriptor = WriteCleanProject(directory);
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    {
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        Settle();
        CloseWindow(window);
    }
    MainWindow reopened(&controller, nullptr, preferences);
    reopened.show();
    Settle();
    QDockWidget* lists = Dock(reopened, QStringLiteral("worldListsDock"));
    CHECK(lists->isHidden() == true);
    controller.OpenProject(descriptor);
    Settle();
    CHECK(lists->isVisible() == true);
    lists->toggleViewAction()->trigger();
    REQUIRE(lists->isHidden() == true);
    REQUIRE(controller.CloseProject() == true);
    controller.OpenProject(descriptor);
    Settle();
    CHECK(lists->isHidden() == true);
}

TEST_CASE("A saved layout does not bring back the Ray Paths window while no capture is under way",
          "[editor][layout][shell][ray-paths]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString preferences = QDir(settings.path()).filePath(QStringLiteral("workspace.json"));
    const QString descriptor = WriteProject(directory);
    const auto rayPathsDock = [](const MainWindow& window) {
        return window.findChild<QDockWidget*>(QStringLiteral("rayPathsDock"));
    };
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        QDockWidget* dock = rayPathsDock(window);
        if (dock == nullptr)
        {
            SKIP("This build has no Ray Paths window.");
        }
        CHECK(dock->isVisible() == false);
        // A session that ended with the window open saves it open.
        window.tabifyDockWidget(Dock(window, QStringLiteral("propertiesDock")), dock);
        dock->show();
        Settle();
        REQUIRE(dock->isVisible() == true);
        CloseWindow(window);
    }
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        REQUIRE(rayPathsDock(window) != nullptr);
        CHECK(rayPathsDock(window)->isVisible() == false);
        CloseWindow(window);
    }
}

TEST_CASE("Tool window tabs keep their icons and drop their text when the dock is too narrow",
          "[editor][layout][shell][truncation]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    Settle();
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    QDockWidget* content = Dock(window, QStringLiteral("contentDock"));
    QDockWidget* preview = Dock(window, QStringLiteral("renderPreviewDock"));
    REQUIRE(explorer->windowIcon().isNull() == false);
    REQUIRE(content->windowIcon().isNull() == false);
    REQUIRE(preview->windowIcon().isNull() == false);
    // A side column the user can narrow: the three resource tool windows tabbed together on the left.
    window.addDockWidget(Qt::LeftDockWidgetArea, explorer);
    window.tabifyDockWidget(explorer, content);
    window.tabifyDockWidget(explorer, preview);
    for (QDockWidget* dock : {explorer, content, preview})
    {
        dock->show();
    }
    explorer->raise();
    Settle();
    QTabBar* tabBarOrNull = nullptr;
    for (QTabBar* candidate : window.findChildren<QTabBar*>())
    {
        if (candidate->parentWidget() == &window && candidate->count() >= 3 && candidate->tabText(0).isEmpty() == false)
        {
            tabBarOrNull = candidate;
        }
    }
    REQUIRE(tabBarOrNull != nullptr);
    CHECK(tabBarOrNull->tabIcon(0).isNull() == false);
    const int iconTabWidth = tabBarOrNull->iconSize().width() + 2 * 8;

    window.resizeDocks({explorer}, {1200}, Qt::Horizontal);
    Settle();
    const int wideTabWidth = tabBarOrNull->tabRect(0).width();
    CHECK(wideTabWidth > iconTabWidth);

    window.resizeDocks({explorer}, {1}, Qt::Horizontal);
    Settle();
    CHECK(tabBarOrNull->width() < 3 * wideTabWidth);
    CHECK(tabBarOrNull->tabRect(0).width() <= iconTabWidth + tabBarOrNull->iconSize().width());
    // Every tab still has its full title as a tooltip, so nothing needs the text to be identified.
    for (int index = 0; index < tabBarOrNull->count(); ++index)
    {
        CHECK(tabBarOrNull->tabToolTip(index) == tabBarOrNull->tabText(index));
    }
}

TEST_CASE("Every tool window has an icon that no other tool window draws", "[editor][layout][shell][icons]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    const QList<QDockWidget*> docks = window.findChildren<QDockWidget*>(Qt::FindDirectChildrenOnly);
    REQUIRE(docks.size() > GetToolWindows().size());
    const QSize size(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE);
    for (int i = 0; i < docks.size(); ++i)
    {
        INFO(docks[i]->objectName().toStdString());
        // One dock without an icon keeps its whole tab bar from dropping its titles when it is narrow.
        CHECK(docks[i]->windowIcon().isNull() == false);
        // Compare drawings: two EditorIcon values can share one file.
        const QImage image = docks[i]->windowIcon().pixmap(size).toImage();
        for (int j = i + 1; j < docks.size(); ++j)
        {
            INFO(docks[j]->objectName().toStdString());
            CHECK(docks[j]->windowIcon().pixmap(size).toImage() != image);
        }
    }
}

TEST_CASE("Window menu shows hides and resets every tool window", "[editor][layout][shell]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    // A tall window: the bottom group is still closed until needed.
    window.resize(1600, 1100);
    window.show();
    Settle();
    QMenu* menu = window.findChild<QMenu*>(QStringLiteral("windowMenu"));
    REQUIRE(menu != nullptr);
    for (const QString& name : GetToolWindows())
    {
        INFO(name.toStdString());
        QDockWidget* dock = Dock(window, name);
        QAction* toggle = dock->toggleViewAction();
        // The bottom group starts closed; every other tool window starts open.
        const bool wasHidden = dock->isHidden();
        CHECK(menu->actions().contains(toggle) == true);
        CHECK(toggle->isChecked() == (wasHidden == false));
        toggle->trigger();
        CHECK(dock->isHidden() == (wasHidden == false));
        toggle->trigger();
        CHECK(dock->isHidden() == wasHidden);
        toggle->trigger();
        dock->setHidden(true);
    }
    // View commands show and focus a tool window instead of toggling it.
    Action(window, QStringLiteral("view.errorList"))->trigger();
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isHidden() == false);
    Dock(window, QStringLiteral("propertiesDock"))->setFloating(true);
    window.addDockWidget(Qt::LeftDockWidgetArea, Dock(window, QStringLiteral("errorListDock")));
    for (QToolBar* toolbar : window.findChildren<QToolBar*>())
    {
        toolbar->hide();
    }
    CHECK(menu->actions().contains(Action(window, QStringLiteral("resetWorkspaceLayout"))) == true);
    Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
    Settle();
    CheckDefaultToolWindows(window);
    for (const QString& name : {QStringLiteral("standardToolbar"), QStringLiteral("gameToolbar")})
    {
        QToolBar* toolbar = window.findChild<QToolBar*>(name);
        REQUIRE(toolbar != nullptr);
        CHECK(toolbar->isHidden() == false);
    }
    // Reset leaves the Start page free of graph and session commands.
    CHECK(window.findChild<QToolBar*>(QStringLiteral("renderGraphToolbar"))->isHidden() == true);
    CHECK(window.findChild<QToolBar*>(QStringLiteral("sessionToolbar"))->isHidden() == true);
}

TEST_CASE("Tool windows and document groups restore and corrupt layouts fall back", "[editor][layout][shell]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString preferences = QDir(settings.path()).filePath(QStringLiteral("workspace.json"));
    const QString descriptor = WriteProject(directory);
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        DocumentWell& well = Well(window);
        RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
        const QString graph = QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(PACKAGE_GRAPH);
        REQUIRE(window.findChild<ProjectExplorer*>()->ActivateItem(ProjectItemKind::RenderGraph, graph) == true);
        CHECK(well.GetActiveDocumentOrNull() == renderer);
        CHECK(renderer->GetDocument().IsLoaded() == true);
        REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
        CHECK(well.GetGroupCount() == 2);
        CHECK(well.GetGroupIndex(renderer) == 1);
        CHECK(well.GetGroupIndex(window.findChild<WorldWorkspace*>()) == 0);
        window.addDockWidget(Qt::LeftDockWidgetArea, Dock(window, QStringLiteral("errorListDock")));
        Dock(window, QStringLiteral("timingDock"))->hide();
        CloseWindow(window);
    }
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        DocumentWell& well = Well(window);
        CHECK(window.dockWidgetArea(Dock(window, QStringLiteral("errorListDock"))) == Qt::LeftDockWidgetArea);
        CHECK(Dock(window, QStringLiteral("timingDock"))->isHidden() == true);
        CHECK(well.GetGroupCount() == 2);
        CHECK(well.GetSplitOrientation() == Qt::Horizontal);
        CHECK(well.GetGroupIndex(window.findChild<RendererWorkspace*>()) == 1);
        CHECK(well.GetGroupIndex(window.findChild<WorldWorkspace*>()) == 0);
        CloseWindow(window);
    }
    // A corrupt document arrangement keeps the project's default World document; the
    // project's valid tool-window arrangement is still restored.
    const QString projectLayout = ProjectLayoutFile(settings);
    QJsonObject object = QJsonDocument::fromJson(ReadBytes(projectLayout)).object();
    object.insert(QStringLiteral("documents"),
                  QJsonObject{{QStringLiteral("version"), 1},
                              {QStringLiteral("orientation"), QStringLiteral("diagonal")},
                              {QStringLiteral("groups"), QJsonArray{QStringLiteral("rendererWorkspace")}}});
    WriteBytes(projectLayout, QJsonDocument(object).toJson(QJsonDocument::Compact));
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        DocumentWell& well = Well(window);
        CHECK(well.GetGroupCount() == 1);
        CHECK(well.GetActiveDocumentOrNull() == window.findChild<WorldWorkspace*>());
        CHECK(window.dockWidgetArea(Dock(window, QStringLiteral("errorListDock"))) == Qt::LeftDockWidgetArea);
        CloseWindow(window);
    }
    // Layouts saved by an older shell (version 4: no Render Preview tool window) are not restored.
    for (const QString& path : {preferences, ProjectLayoutFile(settings)})
    {
        QJsonObject old = QJsonDocument::fromJson(ReadBytes(path)).object();
        old.insert(QStringLiteral("version"), 4);
        WriteBytes(path, QJsonDocument(old).toJson(QJsonDocument::Compact));
    }
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        DocumentWell& well = Well(window);
        CHECK(well.GetGroupCount() == 1);
        CHECK(well.GetActiveDocumentOrNull() == window.findChild<WorldWorkspace*>());
        CheckDefaultToolWindows(window);
        CloseWindow(window);
    }
}

TEST_CASE("A World object opens its render participation and the panel selects it again",
          "[editor][layout][shell][scene-domains]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH_WXGA_PLUS, WINDOW_HEIGHT_WXGA_PLUS);
    window.show();
    controller.OpenProject(WriteCleanProject(project));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    REQUIRE(world->Create(QFileInfo(project.path()).canonicalFilePath() + QStringLiteral("/objects.world.json")) ==
            true);
    Settle();
    DocumentWell& well = Well(window);
    REQUIRE(well.OpenDocument(world) == true);
    QAction* add = Action(window, QStringLiteral("worldAdd"));
    add->trigger();
    const QString first = world->GetSelectedEntity();
    add->trigger();
    const QString second = world->GetSelectedEntity();
    REQUIRE(first.isEmpty() == false);
    REQUIRE(second.isEmpty() == false);
    REQUIRE(first != second);
    REQUIRE(world->SelectEntity(first) == true);
    Dock(window, QStringLiteral("propertiesDock"))->hide();
    QDockWidget* dock = Dock(window, QStringLiteral("renderPreviewDock"));
    dock->hide();
    QAction* show = world->findChild<QAction*>(QStringLiteral("worldShowRenderParticipation"));
    REQUIRE(show != nullptr);
    REQUIRE(show->isEnabled() == true);
    show->trigger();
    Settle();
    CHECK(dock->isHidden() == false);
    RenderGraphSceneParticipationView* panel = window.findChild<RenderGraphSceneParticipationView*>();
    REQUIRE(panel != nullptr);
    CHECK(panel->GetSnapshot().ObjectId == first);
    CHECK(panel->GetSnapshot().ObjectName.isEmpty() == false);

    REQUIRE(world->SelectEntity(second) == true);
    QPushButton* back = panel->findChild<QPushButton*>(QStringLiteral("renderGraphParticipationShowObject"));
    REQUIRE(back != nullptr);
    back->click();
    CHECK(world->GetSelectedEntity() == first);
    CHECK(well.IsDocumentCurrent(world) == true);
    REQUIRE(world->Save() == true);
    CloseWindow(window);
}

TEST_CASE("Rendering Workspace keeps a single editable package beside its World",
          "[editor][layout][shell][rendering-workspace]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH_WXGA_PLUS, WINDOW_HEIGHT_WXGA_PLUS);
    window.show();
    window.activateWindow();
    QAction* compose = Action(window, QStringLiteral("view.renderingWorkspace"));
    REQUIRE(compose->isEnabled() == false);
    const QString descriptor = WriteCleanProject(project);
    controller.OpenProject(descriptor);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(code != nullptr);
    renderer->SetLivePreview(false);
    REQUIRE(renderer->IsBuiltIn() == true);
    REQUIRE(world->Create(QFileInfo(project.path()).canonicalFilePath() + QStringLiteral("/workspace.world.json")) ==
            true);
    Settle();
    DocumentWell& well = Well(window);
    REQUIRE(well.OpenDocument(world) == true);
    QWidget* worldParent = world->parentWidget();
    REQUIRE(worldParent != nullptr);
    RenderPreview& preview = world->GetRenderPreview();
    RenderGraphDocument& document = renderer->GetDocument();
    const ludus::foundation::uint64 revision = document.GetRevision();
    QSignalSpy jobs(renderer, &RendererWorkspace::JobFinished);
    REQUIRE(compose->isEnabled() == true);
    compose->trigger();
    Settle();
    REQUIRE(well.GetGroupCount() == 3);
    CHECK(well.IsDocumentCurrent(renderer) == true);
    CHECK(well.IsDocumentCurrent(code) == true);
    CHECK(well.IsDocumentCurrent(world) == true);
    CHECK(Dock(window, QStringLiteral("propertiesDock"))->isHidden() == true);
    CHECK(world->parentWidget() == worldParent);
    CHECK(&world->GetRenderPreview() == &preview);
#if defined(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)
    QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    QLabel* caption = viewport->findChild<QLabel*>(QStringLiteral("renderingWorkspaceStatus"));
    REQUIRE(caption != nullptr);
    CHECK(caption->text().contains(QStringLiteral("No graph frame presented")) == true);
    CHECK(caption->text().contains(QStringLiteral("Add an object")) == true);
#endif
    RenderGraphCanvas& canvas = renderer->GetCanvas();
    REQUIRE(canvas.isVisible() == true);
    REQUIRE(world->isVisible() == true);
    CodeDocumentTab* shaderOrNull = code->GetActiveTabOrNull();
    REQUIRE(shaderOrNull != nullptr);
    CodeEditor& editor = shaderOrNull->GetEditor();
    REQUIRE(editor.isVisible() == true);
    QToolButton* tools = shaderOrNull->findChild<QToolButton*>(QStringLiteral("renderingWorkspaceShaderTools"));
    REQUIRE(tools != nullptr);
    REQUIRE(tools->isVisible() == true);
    REQUIRE(tools->menu() != nullptr);
    CHECK(tools->menu()->actions().isEmpty() == false);
    const QString file = shaderOrNull->GetPath();
    REQUIRE(IsRenderGraphShaderSource(file) == true);
    const QByteArray original = document.GetDraft(file);
    REQUIRE(original.isEmpty() == false);
    const QString root = document.GetRootGraph();
    const QByteArray graph = document.GetDraft(root);
    CHECK(document.GetRevision() == revision);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-rendering.png")) == true);
    }

    // Layout changes must not open a second editor, disturb its caret or queue a build.
    editor.moveCursor(QTextCursor::End);
    const int32 end = editor.textCursor().position();
    const QJsonObject arrangement = well.SaveState();
    compose->trigger();
    Settle();
    CHECK(well.SaveState() == arrangement);
    CHECK(code->GetActiveTabOrNull() == shaderOrNull);
    CHECK(editor.textCursor().position() == end);
    window.resize(WINDOW_WIDTH_FULL_HD, WINDOW_HEIGHT_FULL_HD);
    Settle();
    CHECK(&world->GetRenderPreview() == &preview);
    CHECK(renderer->IsJobActive() == false);
    CHECK(jobs.isEmpty() == true);

    canvas.setFocus();
    canvas.BeginDrag({QStringLiteral("scene")});
    canvas.UpdateDrag(QPointF(40, 25));
    canvas.EndDrag();
    const QByteArray moved = document.GetDraft(root);
    REQUIRE(moved != graph);
    editor.setFocus();
    // Insert one comment in a single editing operation. Typed words have separate undo groups.
    editor.insertPlainText(QStringLiteral("// shared draft"));
    const QByteArray edited = document.GetDraft(file);
    REQUIRE(edited != original);
    QAction* undo = Action(window, QStringLiteral("document.undo"));
    QAction* redo = Action(window, QStringLiteral("document.redo"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    CHECK(document.GetDraft(file) == original);
    CHECK(document.GetDraft(root) == moved);
    canvas.setFocus();
    undo->trigger();
    CHECK(document.GetDraft(root) == graph);
    redo->trigger();
    redo->trigger();
    CHECK(document.GetDraft(root) == moved);
    CHECK(document.GetDraft(file) == edited);
    CHECK(editor.toPlainText().toUtf8() == edited);

    QAction* save = Action(window, QStringLiteral("document.save"));
    REQUIRE(well.OpenDocument(world) == true);
    Action(window, QStringLiteral("worldAdd"))->trigger();
    Settle();
    CHECK(save->text() == QStringLiteral("&Save World"));
    save->trigger();
    CHECK(world->Dirty() == false);
    CHECK(document.IsDirty() == true);
    CHECK(renderer->IsBuiltIn() == true);
    REQUIRE(well.OpenDocument(code) == true);
    editor.setFocus();
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    explorer->show();
    explorer->raise();
    explorer->setFocus();
    Settle();
    REQUIRE(window.focusWidget() == explorer);
    CHECK(well.GetActiveDocumentOrNull() == code);
    CHECK(save->text() == QStringLiteral("&Save Render Graph"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    CHECK(document.GetDraft(file) == original);
    redo->trigger();
    CHECK(document.GetDraft(file) == edited);
    save->trigger();
    REQUIRE(document.IsDirty() == false);
    REQUIRE(renderer->IsBuiltIn() == false);
    const QString directory = document.GetPackageRoot();
    CHECK(ReadBytes(QDir(directory).filePath(file)) == edited);
    CHECK(ReadBytes(QDir(directory).filePath(root)) == moved);
    REQUIRE(controller.CloseProject() == true);
    Settle();
    CHECK(compose->isEnabled() == false);
    CHECK(document.IsLoaded() == false);
    controller.OpenProject(descriptor);
    renderer->SetLivePreview(false);
    Settle();
    CHECK(document.GetPackageRoot() == directory);
    CHECK(document.GetDraft(file) == edited);
    CHECK(document.GetDraft(root) == moved);
    CHECK(document.IsDirty() == false);
}

#if defined(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)
TEST_CASE("Graph tabs follow the open package and viewport labels follow the presented package",
          "[editor][shell][render-graph]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    WriteGraphPackage(QDir(project.filePath(QStringLiteral("graphs/Main"))));
    WriteGraphPackage(QDir(project.filePath(QStringLiteral("archive/Main"))));
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    controller.OpenProject(WriteCleanProject(project));
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    renderer->SetLivePreview(false);
    DocumentWell& well = Well(window);
    REQUIRE(well.OpenDocument(renderer) == true);
    QTabWidget* group = well.findChild<QTabWidget*>(QStringLiteral("documentGroup"));
    REQUIRE(group != nullptr);
    REQUIRE(group->indexOf(renderer) >= 0);
    // Drive acceptance without a graphics device. The two packages have identical contents.
    RenderingWorkspaceStatus caption(*renderer, &window);
    caption.show();
    GraphFrameOrigin frame;
    frame.Graph = QStringLiteral("main.lurender.json");
    frame.Configuration = QStringLiteral("Default");
    frame.Output = QStringLiteral("Final");
    frame.InputIdentity = QByteArrayLiteral("same-source");
    const auto openGraph = [&](const QString& path, const QString& label) {
        REQUIRE(renderer->OpenGraph(project.filePath(path)) == true);
        const int32 index = group->indexOf(renderer);
        REQUIRE(index >= 0);
        CHECK(group->tabText(index) == label);
        CHECK(group->tabToolTip(index) == path);
    };
    const auto present = [&](const QString& label) {
        ++frame.Generation;
        frame.ProjectGraphPath = renderer->GetProjectRootGraphPath();
        caption.SetPresentedFrame(frame);
        const QString expected =
            QStringLiteral("Showing G%1 · World r0 · Final · %2 / Default r0").arg(frame.Generation).arg(label);
        REQUIRE(QTest::qWaitFor([&]() { return caption.text().endsWith(expected); }) == true);
        CHECK(caption.toolTip().contains(frame.ProjectGraphPath) == true);
    };
    const QString mainPath = QStringLiteral("graphs/Main/main.lurender.json");
    openGraph(mainPath, QStringLiteral("Main"));
    present(QStringLiteral("Main"));
    openGraph(QStringLiteral("archive/Main/main.lurender.json"), QStringLiteral("archive/Main"));
    CHECK(caption.text().contains(QStringLiteral("Final · Main / Default")) == true);
    CHECK(caption.toolTip().contains(mainPath) == true);
    present(QStringLiteral("archive/Main"));
    CHECK(caption.toolTip().contains(mainPath) == false);
}

TEST_CASE("Rendering Workspace labels only frames taken by the selected World through failure and recovery",
          "[.rendering-workspace-gpu]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    QTemporaryDir project;
    QTemporaryDir settings;
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH_WXGA_PLUS, WINDOW_HEIGHT_WXGA_PLUS);
    window.show();
    window.raise();
    window.activateWindow();
    controller.OpenProject(WriteCleanProject(project));
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(code != nullptr);
    renderer->SetLivePreview(false);
    REQUIRE(world->Create(QFileInfo(project.path()).canonicalFilePath() + QStringLiteral("/render.world.json")) ==
            true);
    Action(window, QStringLiteral("worldCreateCube"))->trigger();
    Action(window, QStringLiteral("worldCreateSun"))->trigger();
    REQUIRE(world->Save() == true);
    world->ResumePreview();
    Action(window, QStringLiteral("view.renderingWorkspace"))->trigger();
    Settle();
    REQUIRE(renderer->GetCanvas().isVisible() == true);
    REQUIRE(code->GetActiveTabOrNull() != nullptr);
    QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    QLabel* caption = viewport->findChild<QLabel*>(QStringLiteral("renderingWorkspaceStatus"));
    REQUIRE(caption != nullptr);
    REQUIRE(caption->isVisible() == true);
    RenderGraphPreview* previewOrNull = renderer->GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        const bool hasFinished = QTest::qWaitFor(
            [&]() {
                renderer->ServicePreview();
                return isReady();
            },
            TIMEOUT_MILLISECONDS);
        INFO(caption->text().toStdString());
        INFO(renderer->GetStatusText().toStdString());
        INFO(renderer->GetRenderProblem().toStdString());
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(hasFinished == true);
    };
    waitFor([&]() { return caption->text().contains(QStringLiteral("Engine default")); });
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-raster.png")) == true);
    }
    // Drive the viewport menu. The selection can change before the image and its caption arrive.
    using ludus::graphics::renderer::DeferredLightingSource;
    QComboBox* targetsOrNull = viewport->findChild<QComboBox*>(QStringLiteral("worldGraphTargets"));
    REQUIRE(targetsOrNull != nullptr);
    const int32 finalIndex = targetsOrNull->currentIndex();
    const int32 directIndex = targetsOrNull->findText(QStringLiteral("Lighting: Direct lights"));
    REQUIRE(finalIndex >= 0);
    REQUIRE(directIndex >= 0);
    targetsOrNull->setCurrentIndex(directIndex);
    waitFor([&]() {
        return previewOrNull->GetPublishedOrigin().LightingSource == DeferredLightingSource::LightingView &&
               caption->text().contains(QStringLiteral("Lighting view hides graph lighting. Choose Final")) == true;
    });
    CHECK(caption->text().contains(QStringLiteral("Presented")) == false);
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-lighting-view.png")) == true);
    }
    targetsOrNull->setCurrentIndex(finalIndex);
    waitFor([&]() {
        return previewOrNull->GetPublishedOrigin().LightingSource == DeferredLightingSource::Package &&
               caption->text().contains(QStringLiteral("Presented")) == true;
    });
    CHECK(caption->text().contains(QStringLiteral("Lighting view hides graph lighting")) == false);
    const ludus::foundation::uint64 generation = previewOrNull->GetPresentedGeneration();
    const ludus::foundation::uint64 revision = previewOrNull->GetPresentedRevision();
    const QString shown = QStringLiteral("Showing G%1 ·").arg(generation);
    REQUIRE(caption->text().contains(shown) == true);
    RenderPreview& camera = world->GetRenderPreview();
    const ludus::foundation::uint64 cameraRevision = camera.GetCameraRevision();
    camera.Orbit(35, 10);
    CHECK(camera.GetCameraRevision() > cameraRevision);
    window.resize(WINDOW_WIDTH_FULL_HD, WINDOW_HEIGHT_FULL_HD);
    waitFor([&]() { return previewOrNull->GetPresentedRevision() > revision; });
    CHECK(renderer->GetLastResult().Request.Request == 0);

    REQUIRE(renderer->CustomizeBuiltIn() == true);
    renderer->SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                .filePath(QStringLiteral("helper")),
                            QStringLiteral(LUDUS_EDITOR_TEST_SLANG));
    // The default targets SPIR-V on Linux, whose build requires the configured validator; Metal needs none.
    const QJsonArray profiles =
        QJsonDocument::fromJson(renderer->GetDocument().GetDraft(QStringLiteral("main.lushader.json")))
            .object()
            .value(QStringLiteral("profiles"))
            .toArray();
    if (profiles.contains(QStringLiteral("spirv")) == true)
    {
        const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
        if (QFileInfo(validator).isExecutable() == false)
        {
            SKIP("The default's SPIR-V profile needs the configured spirv-val");
        }
        RenderGraphBuildSettings buildSettings = renderer->GetBuildSettings();
        buildSettings.Tools.Validator = validator;
        renderer->SetBuildSettings(buildSettings);
    }
    // Route the tone-mapped output directly to Export. Both builds must see this unsaved link.
    RenderGraphDocument& document = renderer->GetDocument();
    const QString root = document.GetRootGraph();
    const QByteArray savedGraph = document.GetSaved(root);
    REQUIRE(renderer->GetCanvas().RequestLink(QStringLiteral("tonemap.color"),
                                              QStringLiteral("output.texture"),
                                              true) == true);
    const QByteArray linked = document.GetDraft(root);
    REQUIRE(linked != savedGraph);
    const QString source = code->GetActiveTabOrNull()->GetPath();
    CodeEditor& editor = code->GetActiveTabOrNull()->GetEditor();
    editor.moveCursor(QTextCursor::End);
    editor.insertPlainText(QStringLiteral("\ninvalid shader syntax\n"));
    REQUIRE(renderer->IsDirty() == true);
    CHECK(caption->text().contains(QStringLiteral("Unsaved")) == true);
    REQUIRE(Well(window).OpenDocument(world) == true);
    QAction* build = Action(window, QStringLiteral("renderGraph.buildPreview"));
    REQUIRE(build->isEnabled() == true);
    build->trigger();
    CHECK(caption->text().contains(QStringLiteral("Building")) == true);
    CHECK(Action(window, QStringLiteral("document.save"))->text() == QStringLiteral("&Save World"));
    CHECK(Dock(window, QStringLiteral("renderPreviewDock"))->visibleRegion().isEmpty() == true);
    waitFor([&]() { return caption->text().contains(QStringLiteral("Preview failed")); });
    REQUIRE(renderer->GetLastResult().IsSuccessful == false);
    REQUIRE(renderer->GetLastResult().Request.ShouldPreview == true);
    CHECK(caption->text().contains(shown) == true);
    CHECK(previewOrNull->GetPresentedGeneration() == generation);
    RenderGraphJobResult failed = renderer->GetLastResult();
    failed.Request.SnapshotDirectory.clear();
    REQUIRE(Well(window).OpenDocument(code) == true);
    editor.setFocus();
    Settle();
    REQUIRE(Well(window).GetActiveDocumentOrNull() == code);
    QAction* undo = Action(window, QStringLiteral("document.undo"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    REQUIRE(document.GetDraft(source) == document.GetSaved(source));
    REQUIRE(document.GetDraft(root) == linked);
    editor.moveCursor(QTextCursor::End);
    editor.insertPlainText(QStringLiteral("\n// Direct tone-mapped output\n"));
    const QByteArray repaired = document.GetDraft(source);
    REQUIRE(repaired != document.GetSaved(source));
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    explorer->show();
    explorer->raise();
    explorer->setFocus();
    Settle();
    REQUIRE(window.focusWidget() == explorer);
    CHECK(Action(window, QStringLiteral("document.save"))->text() == QStringLiteral("&Save Render Graph"));
    bool hasPreparedWithPriorFrame = false;
    QObject observation;
    QObject::connect(previewOrNull, &RenderGraphPreview::Changed, &observation, [&]() {
        if (caption->text().contains(QStringLiteral("Preparing preview")) == true &&
            caption->text().contains(shown) == true)
        {
            hasPreparedWithPriorFrame = true;
        }
    });
    build->trigger();
    waitFor([&]() { return renderer->IsJobActive() == false && renderer->GetLastResult().IsSuccessful == true; });
    CHECK(hasPreparedWithPriorFrame == true);
    waitFor([&]() {
        return caption->text().contains(QStringLiteral(" · Main / ")) && caption->text().contains(shown) == false;
    });
    CHECK(caption->toolTip().contains(QStringLiteral("graphs/Main/main.lurender.json")) == true);
    CHECK(previewOrNull->GetPresentedGeneration() > generation);
    // A caption follows the accepted image, even if the active graph already serves a different view.
    {
        RenderingWorkspaceStatus retained(*renderer, viewport);
        retained.show();
        GraphFrameOrigin frame = previewOrNull->GetPublishedOrigin();
        REQUIRE(frame.Generation != 0);
        frame.LightingSource = DeferredLightingSource::Atmosphere;
        retained.SetPresentedFrame(frame);
        REQUIRE(QTest::qWaitFor([&]() {
                    return retained.text().contains(QStringLiteral("Rebuild the graph to see lighting edits"));
                }) == true);
        CHECK(retained.text().contains(QStringLiteral("Presented")) == false);
        CHECK(retained.text().contains(QStringLiteral(" · Main / ")) == true);
        CHECK(retained.toolTip().contains(QStringLiteral("graphs/Main/main.lurender.json")) == true);
        frame.LightingSource = DeferredLightingSource::Package;
        retained.SetPresentedFrame(frame);
        REQUIRE(QTest::qWaitFor([&]() { return retained.text().contains(QStringLiteral("Atmosphere")) == false; }) ==
                true);
    }
    renderer->AcceptResult(failed);
    CHECK(renderer->GetLastResult().IsSuccessful == true);
    CHECK(caption->text().contains(QStringLiteral("Preview failed")) == false);
    REQUIRE(document.GetSaved(root) == savedGraph);
    REQUIRE(renderer->Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), root) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(root) == linked);
    CHECK(reopened.GetDraft(source) == repaired);
    world->StopPreview();
    CHECK(previewOrNull->IsAttached() == false);
    REQUIRE(controller.CloseProject() == true);
    renderer->AcceptResult(failed);
    CHECK(renderer->GetDocument().IsLoaded() == false);
    CHECK(caption->isVisible() == false);
}

TEST_CASE("Rendering layouts keep the presented World frame and its camera through every switch",
          "[.rendering-workspace-gpu][rw4]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    constexpr int32 ORBIT_DEGREES = 20;
    QTemporaryDir project;
    QTemporaryDir settings;
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH_WXGA_PLUS, WINDOW_HEIGHT_WXGA_PLUS);
    window.show();
    window.raise();
    window.activateWindow();
    controller.OpenProject(WriteCleanProject(project));
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(code != nullptr);
    renderer->SetLivePreview(false);
    REQUIRE(world->Create(QFileInfo(project.path()).canonicalFilePath() + QStringLiteral("/render.world.json")) ==
            true);
    Action(window, QStringLiteral("worldCreateCube"))->trigger();
    Action(window, QStringLiteral("worldCreateSun"))->trigger();
    REQUIRE(world->Save() == true);
    world->ResumePreview();
    Action(window, QStringLiteral("view.renderingWorkspace"))->trigger();
    Settle();
    QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
    REQUIRE(viewport != nullptr);
    QLabel* caption = viewport->findChild<QLabel*>(QStringLiteral("renderingWorkspaceStatus"));
    REQUIRE(caption != nullptr);
    RenderGraphPreview* previewOrNull = renderer->GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    const auto waitFor = [&](const auto& isReady) {
        const bool hasFinished = QTest::qWaitFor(
            [&]() {
                renderer->ServicePreview();
                return isReady();
            },
            TIMEOUT_MILLISECONDS);
        INFO(caption->text().toStdString());
        INFO(renderer->GetRenderProblem().toStdString());
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(hasFinished == true);
    };
    waitFor([&]() { return caption->text().contains(QStringLiteral("Engine default")); });
    // A dirty draft with Live Preview off: no layout switch may build it.
    REQUIRE(renderer->CustomizeBuiltIn() == true);
    REQUIRE(code->GetActiveTabOrNull() != nullptr);
    CodeEditor& editor = code->GetActiveTabOrNull()->GetEditor();
    editor.moveCursor(QTextCursor::End);
    editor.insertPlainText(QStringLiteral("\n// layout switch\n"));
    REQUIRE(renderer->IsDirty() == true);
    const ludus::foundation::uint64 generation = previewOrNull->GetPresentedGeneration();
    QSignalSpy jobs(renderer, &RendererWorkspace::JobFinished);
    RenderPreview& camera = world->GetRenderPreview();
    QWidget* host = world->parentWidget();
    for (const RenderingPreset preset : GetRenderingPresets())
    {
        INFO(QString(GetRenderingPresetInfo(preset).Id).toStdString());
        Action(window, QStringLiteral("view.renderingLayout.") + QString(GetRenderingPresetInfo(preset).Id))->trigger();
        Settle();
        CHECK(world->parentWidget() == host);
        CHECK(&world->GetRenderPreview() == &camera);
        CHECK(renderer->IsDirty() == true);
        CHECK(renderer->IsJobActive() == false);
        // The viewport keeps presenting the same graph generation for the new camera, in the new pane size.
        const ludus::foundation::uint64 revision = previewOrNull->GetPresentedRevision();
        const ludus::foundation::uint64 cameraRevision = camera.GetCameraRevision();
        camera.Orbit(ORBIT_DEGREES, 0);
        CHECK(camera.GetCameraRevision() > cameraRevision);
        waitFor([&]() { return previewOrNull->GetPresentedRevision() > revision; });
        CHECK(previewOrNull->GetPresentedGeneration() == generation);
        CHECK(caption->text().contains(QStringLiteral("Showing G%1").arg(generation)) == true);
    }
    CHECK(jobs.isEmpty() == true);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-rw4-gpu.png")) == true);
    }
    world->StopPreview();
}
#endif

TEST_CASE("Save and Undo follow the active document tab", "[editor][layout][shell][document]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    window.activateWindow();
    controller.OpenProject(WriteProject(directory));
    Settle();
    DocumentWell& well = Well(window);
    QAction* save = Action(window, QStringLiteral("document.save"));
    QAction* undo = Action(window, QStringLiteral("document.undo"));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(well.OpenDocument(Document(window, QStringLiteral("projectSettingsScroll"))) == true);
    CHECK(save->text() == QStringLiteral("&Save Project Settings"));
    REQUIRE(well.OpenDocument(Document(window, QStringLiteral("configurationWorkspace"))) == true);
    CHECK(save->text() == QStringLiteral("&Save Preferences"));
    REQUIRE(well.OpenDocument(renderer) == true);
    CHECK(save->text() == QStringLiteral("&Save Render Graph"));

    // A World edit made through Properties is saved and undone as the World document.
    const QString path = QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/shell.world.json");
    REQUIRE(world->Create(path) == true);
    REQUIRE(well.OpenDocument(world) == true);
    CHECK(save->text() == QStringLiteral("&Save World"));
    QTreeWidget* entitiesOrNull = world->findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(entitiesOrNull != nullptr);
    const int32 before = entitiesOrNull->topLevelItemCount();
    QAction* addOrNull = world->findChild<QAction*>(QStringLiteral("worldAdd"));
    REQUIRE(addOrNull != nullptr);
    addOrNull->trigger();
    Settle();
    CHECK(entitiesOrNull->topLevelItemCount() == before + 1);
    // Focus in the Properties tool window keeps the World as the active document.
    QPushButton* apply = window.findChild<QPushButton*>(QStringLiteral("worldApply"));
    REQUIRE(apply != nullptr);
    apply->setFocus();
    Settle();
    CHECK(well.GetActiveDocumentOrNull() == world);
    CHECK(save->text() == QStringLiteral("&Save World"));
    // With the World and the Render Graph in separate groups, the active group decides.
    REQUIRE(well.OpenDocument(renderer) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    CHECK(save->text() == QStringLiteral("&Save Render Graph"));
    REQUIRE(well.OpenDocument(world) == true);
    entitiesOrNull->setFocus();
    Settle();
    CHECK(save->text() == QStringLiteral("&Save World"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    CHECK(entitiesOrNull->topLevelItemCount() == before);
    save->trigger();
    CHECK(world->Dirty() == false);
}

TEST_CASE("Destroying the window stops World previews before deleting the Render Graph they borrow",
          "[editor][layout][shell][document]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    QStringList destroyed;
    {
        MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
        window.show();
        window.activateWindow();
        controller.OpenProject(WriteProject(directory));
        Settle();
        DocumentWell& well = Well(window);
        WorldWorkspace* world = window.findChild<WorldWorkspace*>();
        RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
        REQUIRE(world != nullptr);
        REQUIRE(renderer != nullptr);
        const QString path = QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/teardown.world.json");
        REQUIRE(world->Create(path) == true);
        REQUIRE(well.OpenDocument(world) == true);
        REQUIRE(well.OpenDocument(renderer) == true);
        REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
        REQUIRE(well.OpenDocument(world) == true);
        QAction* addOrNull = world->findChild<QAction*>(QStringLiteral("worldAdd"));
        REQUIRE(addOrNull != nullptr);
        addOrNull->trigger();
        Settle();
        Action(window, QStringLiteral("document.save"))->trigger();
        REQUIRE(world->Dirty() == false);
        // Only an admitted device resets its frames, which notifies the graph views, on stop.
        constexpr int32 DEVICE_TIMEOUT_MILLISECONDS = 30000;
        REQUIRE(QTest::qWaitFor([world]() { return world->GetRenderPreview().HasDevice(); },
                                DEVICE_TIMEOUT_MILLISECONDS) == true);
        // The World's viewport graph views read the Renderer while their device stops. Record
        // which document the well deletes first; the order exercised is the one that faulted.
        QObject::connect(renderer, &QObject::destroyed, [&destroyed]() {
            destroyed.append(QStringLiteral("renderer"));
        });
        QObject::connect(world, &QObject::destroyed, [&destroyed]() { destroyed.append(QStringLiteral("world")); });
        // No close event: closeEvent stops the previews itself, so only destruction is exercised.
    }
    CHECK(destroyed == QStringList{QStringLiteral("renderer"), QStringLiteral("world")});
}

TEST_CASE("Project Explorer opens a World as text with its references checked",
          "[editor][shell][project-explorer][references]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString descriptor = WriteProject(directory);
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const QString world = root.filePath(QStringLiteral("level.world.json"));
    WriteBytes(world,
               QByteArrayLiteral(R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [)"
                                 R"({"id": "a", "name": "A", "components": {}, "scene": {"mesh": "mesh/quad", )"
                                 R"("material": "material/brick", "parent": "missing"}}]})"));
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    Settle();
    ProjectExplorer* explorer = window.findChild<ProjectExplorer*>();
    REQUIRE(explorer != nullptr);
    QTreeWidget* tree = explorer->findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* levelOrNull = nullptr;
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        if ((*iterator)->text(0).startsWith(QStringLiteral("level")) == true)
        {
            levelOrNull = *iterator;
            break;
        }
    }
    REQUIRE(levelOrNull != nullptr);
    tree->setCurrentItem(levelOrNull);
    const QPoint position = tree->visualItemRect(levelOrNull).center();
    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, position, tree->viewport()->mapToGlobal(position));
    QApplication::sendEvent(tree->viewport(), &menuEvent);
    const QPointer<QMenu> menuOrNull = tree->findChild<QMenu*>(QStringLiteral("projectExplorerContextMenu"));
    REQUIRE(menuOrNull.isNull() == false);
    QAction* openAsText = menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerOpenAsText"));
    REQUIRE(openAsText != nullptr);
    openAsText->trigger();
    menuOrNull->close();

    // The World opens in a code tab with its references attached and checked.
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(code != nullptr);
    CodeDocumentTab* tabOrNull = code->GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CHECK(QFileInfo(tabOrNull->GetPath()).canonicalFilePath() == world);
    CHECK(tabOrNull->findChild<QObject*>(QStringLiteral("worldReferences")) != nullptr);
    CodeEditor& editor = tabOrNull->GetEditor();
    bool hasParentProblem = false;
    for (int32 index = 0; index < editor.GetAnalysisDiagnosticCount(); ++index)
    {
        hasParentProblem =
            hasParentProblem == true || editor.GetAnalysisDiagnostic(index).Message.startsWith(
                                            QStringLiteral("\"missing\" is not an entity in this World.")) == true;
    }
    CHECK(hasParentProblem == true);

    // Used By on the material lists this World in the Used By tool window, in front of shader results.
    QAction* usedBy = editor.findChild<QAction*>(QStringLiteral("codeEditor.worldUsedBy"));
    REQUIRE(usedBy != nullptr);
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("material/brick"))) + 1);
    editor.setTextCursor(cursor);
    usedBy->trigger();
    Settle();
    QDockWidget* usedByDock = window.findChild<QDockWidget*>(QStringLiteral("shaderUsagesDock"));
    REQUIRE(usedByDock != nullptr);
    CHECK(usedByDock->isVisible() == true);
    QStackedWidget* pages = usedByDock->findChild<QStackedWidget*>(QStringLiteral("usedByPages"));
    REQUIRE(pages != nullptr);
    ContentWorldUsagesWindow* usages = window.findChild<ContentWorldUsagesWindow*>();
    REQUIRE(usages != nullptr);
    CHECK(pages->currentWidget() == usages);
    REQUIRE(usages->GetResultCount() == 1);
    CHECK(usages->GetUsages().Uses.at(0).WorldName == QStringLiteral("level.world.json"));
    CHECK(usages->GetUsages().Uses.at(0).Field == QStringLiteral("scene/material"));
}

TEST_CASE("Project Tags opens from the Project menu and stops for a World with unsaved text",
          "[editor][shell][world-tag-changes]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString descriptor = WriteProject(directory);
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const QString path = root.filePath(QStringLiteral("level.world.json"));
    const QByteArray bytes(R"({"schema": "ludus.world.default.v1", "version": 1, "entities": [)"
                           R"({"id": "a", "name": "A", "components": {"Stage.Marker": {}}}]})");
    WriteBytes(path, bytes);
    WriteBytes(root.filePath(QStringLiteral("authoring/world.tags.json")),
               QByteArrayLiteral(R"({"version":1,"tags":["Stage.Marker"]})"));
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    Settle();
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(code != nullptr);
    REQUIRE(code->OpenFile(path, false) == true);
    CodeDocumentTab* tabOrNull = code->GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    tabOrNull->GetEditor().insertPlainText(QStringLiteral(" "));
    REQUIRE(tabOrNull->IsDirty() == true);

    Action(window, QStringLiteral("projectTagsAction"))->trigger();
    const QPointer<QDialog> dialogOrNull = window.findChild<QDialog*>(QStringLiteral("projectTags"));
    REQUIRE(dialogOrNull.isNull() == false);
    QTreeWidget* listOrNull = dialogOrNull->findChild<QTreeWidget*>(QStringLiteral("projectTagList"));
    QPushButton* deleteOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("projectTagDelete"));
    QLabel* messageOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("projectTagMessage"));
    REQUIRE(listOrNull != nullptr);
    REQUIRE(deleteOrNull != nullptr);
    REQUIRE(messageOrNull != nullptr);
    REQUIRE(listOrNull->topLevelItemCount() == 1);
    listOrNull->setCurrentItem(listOrNull->topLevelItem(0));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return world->IsSceneBusy() == false; }) == true);
    deleteOrNull->click();
    CHECK(messageOrNull->text().contains(QStringLiteral("level.world.json has unsaved text edits")) == true);
    CHECK(dialogOrNull->findChild<QPushButton*>(QStringLiteral("projectTagDeleteConfirm")) == nullptr);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll() == bytes);
    dialogOrNull->close();
}

TEST_CASE("Project Explorer keeps a graph folder in place while a companion Code tab is open",
          "[editor][shell][project-explorer]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const QString notes = root.filePath(QStringLiteral("renderer/notes.txt"));
    WriteBytes(notes, "keep this");
    CodeEditorArea* codeOrNull = window.findChild<CodeEditorArea*>();
    ProjectExplorer* explorerOrNull = window.findChild<ProjectExplorer*>();
    REQUIRE(codeOrNull != nullptr);
    REQUIRE(explorerOrNull != nullptr);
    REQUIRE(codeOrNull->OpenFile(notes, false) == true);
    QString message;
    QTimer::singleShot(0, &window, [&message]() {
        QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            message = dialogOrNull->text();
            dialogOrNull->reject();
        }
    });
    Q_EMIT explorerOrNull->RemoveRequested(ProjectItemKind::RenderGraph, {root.filePath(PACKAGE_GRAPH)}, true);
    CHECK(message.contains(QStringLiteral("Close Code tabs")) == true);
    CHECK(ReadBytes(notes) == "keep this");
    CHECK(root.exists(QStringLiteral(".ludus-trash")) == false);
}

TEST_CASE("Project Explorer can remove all files of a loaded render graph package", "[editor][shell][project-explorer]")
{
    const bool shouldRemoveFolder = GENERATE(false, true);
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const QString graph = root.filePath(PACKAGE_GRAPH);
    const QString subgraph = root.filePath(QStringLiteral("renderer/rasterize.lurender.json"));
    const QString shader = root.filePath(QStringLiteral("renderer/main_shaders/geometry.slang"));
    const QByteArray saved = ReadBytes(graph);
    const QByteArray draft = saved + '\n';
    const QByteArray savedSubgraph = ReadBytes(subgraph);
    ProjectExplorer* explorer = window.findChild<ProjectExplorer*>();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(explorer != nullptr);
    REQUIRE(renderer != nullptr);
    REQUIRE(explorer->ActivateItem(ProjectItemKind::RenderGraph, graph) == true);
    REQUIRE(renderer->GetDocument().SetText(QStringLiteral("main.lurender.json"), draft) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer->IsDirty() == true);
    // Hiding the tab leaves the same package loaded, as in the reported workflow.
    Well(window).CloseDocument(renderer);
    CHECK(renderer->GetDocument().IsBuiltIn() == false);

    QTreeWidget* tree = explorer->findChild<QTreeWidget*>(QStringLiteral("projectExplorerTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* graphsOrNull = nullptr;
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        if ((*iterator)->text(0) == QStringLiteral("Render Graphs"))
        {
            graphsOrNull = *iterator;
            break;
        }
    }
    REQUIRE(graphsOrNull != nullptr);
    REQUIRE(graphsOrNull->childCount() == 1);
    QTreeWidgetItem* folder = graphsOrNull->child(0);
    REQUIRE(folder->text(0) == QStringLiteral("renderer"));
    REQUIRE(folder->childCount() == 2);
    QTreeWidgetItem* target = shouldRemoveFolder == true ? folder : folder->child(1);
    folder->setExpanded(shouldRemoveFolder == false);
    tree->setCurrentItem(target);
    if (shouldRemoveFolder == false)
    {
        folder->child(0)->setSelected(true);
    }
    REQUIRE(tree->selectedItems().size() == (shouldRemoveFolder == true ? 1 : 2));
    const QPoint position = tree->visualItemRect(target).center();
    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, position, tree->viewport()->mapToGlobal(position));
    QApplication::sendEvent(tree->viewport(), &menuEvent);
    const QPointer<QMenu> menuOrNull = tree->findChild<QMenu*>(QStringLiteral("projectExplorerContextMenu"));
    REQUIRE(menuOrNull.isNull() == false);
    QAction* removeFolderOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemoveGraphFolder"));
    REQUIRE((removeFolderOrNull != nullptr) == shouldRemoveFolder);
    QAction* remove = shouldRemoveFolder == true
                          ? removeFolderOrNull
                          : menuOrNull->findChild<QAction*>(QStringLiteral("projectExplorerRemove"));
    REQUIRE(remove != nullptr);
    REQUIRE(remove->isEnabled() == true);
    bool hasCancelDefault = false;
    QString question;
    QTimer::singleShot(0, &window, [&hasCancelDefault, &question]() {
        QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            question = dialogOrNull->text();
            hasCancelDefault = dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel);
            dialogOrNull->reject();
        }
    });
    remove->trigger();
    CHECK(hasCancelDefault == true);
    if (shouldRemoveFolder == true)
    {
        CHECK(question.contains(QStringLiteral("entire folder renderer")) == true);
    }
    if (menuOrNull.isNull() == false)
    {
        menuOrNull->close();
    }
    CHECK(ReadBytes(graph) == saved);
    CHECK(ReadBytes(subgraph) == savedSubgraph);
    CHECK(renderer->GetDocument().GetDraft(QStringLiteral("main.lurender.json")) == draft);

    // Activate the Delete binding directly so the test can run without window-system focus.
    QAction* deleteActionOrNull = nullptr;
    for (QAction* action : tree->actions())
    {
        if (action->shortcut() == QKeySequence(Qt::Key_Delete))
        {
            deleteActionOrNull = action;
            break;
        }
    }
    REQUIRE(deleteActionOrNull != nullptr);
    bool hasSaveAndRemove = false;
    // A failed move reports in a second dialog. Close it and report its text instead of waiting for the timeout.
    QString followUp;
    QTimer followUpTimer;
    followUpTimer.setSingleShot(true);
    QObject::connect(&followUpTimer, &QTimer::timeout, &window, [&followUp]() {
        QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            followUp = dialogOrNull->text();
            dialogOrNull->reject();
        }
    });
    QTimer::singleShot(0, &window, [&hasSaveAndRemove, &followUpTimer]() {
        QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            for (QAbstractButton* button : dialogOrNull->buttons())
            {
                if (button->text() == QStringLiteral("Save and Remove"))
                {
                    hasSaveAndRemove = true;
                    followUpTimer.start(0);
                    button->click();
                    return;
                }
            }
            dialogOrNull->reject();
        }
    });
    if (shouldRemoveFolder == true)
    {
        QContextMenuEvent retry(QContextMenuEvent::Mouse, position, tree->viewport()->mapToGlobal(position));
        QApplication::sendEvent(tree->viewport(), &retry);
        Action(window, QStringLiteral("projectExplorerRemoveGraphFolder"))->trigger();
    }
    else
    {
        deleteActionOrNull->trigger();
    }
    followUpTimer.stop();
    REQUIRE(hasSaveAndRemove == true);
    CHECK(followUp.isEmpty() == true);
    CHECK(explorer->GetFiles(ProjectItemKind::RenderGraph).isEmpty() == true);
    CHECK(QFileInfo::exists(graph) == false);
    CHECK(QFileInfo::exists(subgraph) == false);
    CHECK(QFileInfo::exists(shader) == (shouldRemoveFolder == false));
    CHECK(root.exists(QStringLiteral("renderer")) == (shouldRemoveFolder == false));
    REQUIRE(renderer->IsBuiltIn() == true);
    REQUIRE(renderer->Save() == true);
    CHECK(QFileInfo::exists(graph) == false);
    const QDir trash(root.filePath(QStringLiteral(".ludus-trash")));
    const QStringList folders = trash.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    REQUIRE(folders.size() == 1);
    const QDir recovery(trash.filePath(folders.first()));
    CHECK(ReadBytes(recovery.filePath(PACKAGE_GRAPH)) == draft);
    CHECK(recovery.exists(QStringLiteral("renderer/main_shaders/geometry.slang")) == shouldRemoveFolder);
    CHECK(ReadBytes(recovery.filePath(QStringLiteral("renderer/rasterize.lurender.json"))) == savedSubgraph);

    bool hasPreview = false;
    QTimer::singleShot(0, &window, [&hasPreview, &followUpTimer]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QListWidget* filesOrNull = dialogOrNull->findChild<QListWidget*>(QStringLiteral("projectRemovalFiles"));
        QPushButton* restoreOrNull = dialogOrNull->findChild<QPushButton*>(QStringLiteral("restoreProjectFiles"));
        if (filesOrNull == nullptr || restoreOrNull == nullptr || restoreOrNull->isEnabled() == false)
        {
            dialogOrNull->close();
            return;
        }
        hasPreview = filesOrNull->findItems(PACKAGE_GRAPH, Qt::MatchExactly).size() == 1;
        followUpTimer.start(0);
        restoreOrNull->click();
    });
    Q_EMIT explorer->ActionRequested(ProjectItemAction::Restore, ProjectItemKind::Folder, {});
    followUpTimer.stop();
    REQUIRE(hasPreview == true);
    CHECK(followUp.isEmpty() == true);
    CHECK(ReadBytes(graph) == draft);
    CHECK(ReadBytes(subgraph) == savedSubgraph);
    CHECK(QFileInfo::exists(shader) == true);
    CHECK(explorer->GetFiles(ProjectItemKind::RenderGraph).size() == 2);
    CHECK(recovery.exists() == false);
}

TEST_CASE("Project Explorer opens documents and Error List navigates to graph nodes and lines",
          "[editor][layout][shell][render-graph]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    DocumentWell& well = Well(window);
    ProjectExplorer* explorer = window.findChild<ProjectExplorer*>();
    REQUIRE(explorer != nullptr);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    CHECK(explorer->GetFiles(ProjectItemKind::RenderGraph).contains(QDir(root).filePath(PACKAGE_GRAPH)) == true);
    CHECK(explorer->GetFiles(ProjectItemKind::Shader)
              .contains(QDir(root).filePath(QStringLiteral("renderer/main_shaders/geometry.slang"))) == true);
    REQUIRE(explorer->ActivateItem(ProjectItemKind::ProjectSettings, {}) == true);
    CHECK(well.GetActiveDocumentOrNull() == Document(window, QStringLiteral("projectSettingsScroll")));

    // A shader opens the render-graph package that owns it.
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(explorer->ActivateItem(ProjectItemKind::Shader,
                                   QDir(root).filePath(QStringLiteral("renderer/main_shaders/geometry.slang"))) ==
            true);
    CodeEditorArea* code = window.findChild<CodeEditorArea*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(code != nullptr);
    CHECK(well.GetActiveDocumentOrNull() == code);
    REQUIRE(renderer->GetDocument().IsLoaded() == true);
    CHECK(renderer->GetDocument().GetRootGraph() == QStringLiteral("main.lurender.json"));
    CHECK(Action(window, QStringLiteral("renderGraph.validate"))->isEnabled() == true);

    // A mapped graph error and a shader diagnostic, as the shared CLI reports them.
    RenderGraphJobResult result;
    result.Request.ProjectEpoch = controller.State().ProjectEpoch;
    result.Request.Action = QStringLiteral("build");
    result.IsSuccessful = false;
    result.Code = QStringLiteral("RenderGraphInitialization");
    result.Message = QStringLiteral("depth_load Load reads an uninitialized target");
    result.Location = QJsonObject{{QStringLiteral("source"), QStringLiteral("rasterize.lurender.json")},
                                  {QStringLiteral("configuration"), QStringLiteral("ColorAndDepth")},
                                  {QStringLiteral("node"), QStringLiteral("draw")}};
    result.Diagnostics =
        QJsonArray{QJsonObject{{QStringLiteral("severity"), QStringLiteral("warning")},
                               {QStringLiteral("message"), QStringLiteral("implicit truncation")},
                               {QStringLiteral("program"), QStringLiteral("Geometry")},
                               {QStringLiteral("target"), QStringLiteral("metal")},
                               {QStringLiteral("location"),
                                QJsonObject{{QStringLiteral("source"), QStringLiteral("main_shaders/geometry.slang")},
                                            {QStringLiteral("line"), 3}}}}};
    REQUIRE(well.OpenDocument(window.findChild<WorldWorkspace*>()) == true);
    renderer->AcceptResult(result);
    ErrorList* errors = window.findChild<ErrorList*>();
    REQUIRE(errors != nullptr);
    REQUIRE(errors->GetEntries().size() == 2);
    CHECK(errors->GetCount(ErrorListSeverity::Error) == 1);
    CHECK(errors->GetCount(ErrorListSeverity::Warning) == 1);
    CHECK(errors->GetEntries().at(1).Origin == QStringLiteral("Shader"));
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == true);
    REQUIRE(errors->ActivateVisibleRow(0) == true);
    CHECK(well.GetActiveDocumentOrNull() == renderer);
    CHECK(renderer->GetSelection() == QStringLiteral("rasterize.lurender.json#ColorAndDepth/draw"));
    REQUIRE(errors->ActivateVisibleRow(1) == true);
    CHECK(renderer->GetSourceFile() == QStringLiteral("main_shaders/geometry.slang"));
    CHECK(renderer->GetSourceLine() == 3);
    CHECK(well.GetActiveDocumentOrNull() == code);
    // Severity filters hide rows without discarding them.
    QToolButton* warnings = window.findChild<QToolButton*>(QStringLiteral("errorListWarnings"));
    REQUIRE(warnings != nullptr);
    warnings->click();
    CHECK(errors->GetVisibleCount() == 1);
    warnings->click();
    CHECK(errors->GetVisibleCount() == 2);

    // The viewport's build-failure chip opens the list at the error without navigating away.
    Dock(window, QStringLiteral("errorListDock"))->hide();
    renderer->RequestErrorList();
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == true);
    const QTableWidget* table = errors->findChild<QTableWidget*>();
    REQUIRE(table != nullptr);
    REQUIRE(table->selectionModel()->selectedRows().size() == 1);
    CHECK(table->selectionModel()->selectedRows().first().row() == 0);

    // Build diagnostics select their Output line; render-graph rows are kept.
    const QString output = QStringLiteral("[1/2] Building CXX object game.o\n"
                                          "src/game.cpp:12:5: error: use of undeclared identifier 'x'\n"
                                          "CMake Warning at CMakeLists.txt:7 (message):\n"
                                          "  unused variable\n");
    QPlainTextEdit* text = window.findChild<QPlainTextEdit*>(QStringLiteral("workspaceOutput"));
    REQUIRE(text != nullptr);
    text->setPlainText(output);
    const QList<ErrorListEntry> build = ParseBuildErrorEntries(output);
    REQUIRE(build.size() == 2);
    CHECK(build.at(0).File == QStringLiteral("src/game.cpp"));
    CHECK(build.at(0).Severity == ErrorListSeverity::Error);
    CHECK(build.at(0).SourceIndex == 1);
    CHECK(build.at(1).File == QStringLiteral("CMakeLists.txt"));
    CHECK(build.at(1).Severity == ErrorListSeverity::Warning);
    CHECK(build.at(1).Description == QStringLiteral("unused variable"));
    errors->ReplaceEntries(ErrorListProducer::Build, build);
    CHECK(errors->GetEntries().size() == 4);
    REQUIRE(errors->ActivateVisibleRow(2) == true);
    CHECK(Dock(window, QStringLiteral("outputDock"))->isVisible() == true);
    CHECK(text->textCursor().block().blockNumber() == 1);

    QToolButton* buildButton = window.findChild<QToolButton*>(QStringLiteral("renderGraphBuildButton"));
    QPushButton* api = code->findChild<QPushButton*>(QStringLiteral("renderGraphShaderApiToggle"));
    QComboBox* files = code->findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPushButton* returnToGraph = code->findChild<QPushButton*>(QStringLiteral("renderGraphReturnFromCode"));
    REQUIRE(buildButton != nullptr);
    REQUIRE(api != nullptr);
    REQUIRE(files != nullptr);
    REQUIRE(returnToGraph != nullptr);
    CHECK(buildButton->isVisible() == true);
    CHECK(buildButton->defaultAction() == Action(window, QStringLiteral("renderGraph.build")));
    REQUIRE(api->isEnabled() == true);
    api->setChecked(true);
    QWidget* reference = code->findChild<QWidget*>(QStringLiteral("renderGraphSourceInterface"));
    REQUIRE(reference != nullptr);
    CHECK(reference->isVisible() == true);

    const QString graphFile = QStringLiteral("rasterize.lurender.json");
    const int32 graphIndex = files->findText(graphFile);
    REQUIRE(graphIndex >= 0);
    files->setCurrentIndex(graphIndex);
    Q_EMIT files->activated(graphIndex);
    CodeDocumentTab* json = code->GetActiveTabOrNull();
    REQUIRE(json != nullptr);
    CHECK(json->GetPath() == graphFile);
    CHECK(json->IsReadOnly() == false);
    CHECK(api->isEnabled() == false);
    CHECK(buildButton->isVisible() == true);
    const QString nodeSelection = renderer->GetSelection();
    REQUIRE(renderer->SelectNode(graphFile, QStringLiteral("ColorAndDepth"), {}) == true);
    returnToGraph->click();
    CHECK(well.GetActiveDocumentOrNull() == renderer);
    CHECK(renderer->GetSelection() == nodeSelection);
}

TEST_CASE("Document well refuses malformed arrangements and keeps closed views alive", "[editor][layout][shell]")
{
    DocumentWell well;
    QWidget* first = new QWidget;
    first->setObjectName(QStringLiteral("first"));
    QWidget* second = new QWidget;
    second->setObjectName(QStringLiteral("second"));
    well.AddDocument(first, QStringLiteral("First"));
    well.AddDocument(second, QStringLiteral("Second"));
    well.resize(800, 600);
    well.show();
    CHECK(well.GetActiveDocumentOrNull() == nullptr);
    REQUIRE(well.OpenDocument(first) == true);
    CHECK(well.CanSplit(Qt::Horizontal) == false); // One document cannot leave its only group.
    REQUIRE(well.OpenDocument(second) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Vertical) == true);
    CHECK(well.CanSplit(Qt::Vertical) == false); // The new group holds only one document.
    const QJsonObject saved = well.SaveState();
    well.CloseDocument(second);
    CHECK(well.GetGroupCount() == 1);
    CHECK(second->parent() != nullptr);
    CHECK(well.IsDocumentOpen(second) == false);
    for (const QJsonObject& malformed : {
             QJsonObject{},
             QJsonObject{{QStringLiteral("version"), 2}},
             QJsonObject{{QStringLiteral("version"), 1},
                         {QStringLiteral("orientation"), QStringLiteral("horizontal")},
                         {QStringLiteral("groups"), QJsonArray{1, 2, 3, 4, 5}}},
         })
    {
        CHECK(well.RestoreState(malformed) == false);
        CHECK(well.GetGroupCount() == 1);
        CHECK(well.IsDocumentOpen(first) == true);
    }
    REQUIRE(well.RestoreState(saved) == true);
    CHECK(well.GetGroupCount() == 2);
    CHECK(well.GetSplitOrientation() == Qt::Vertical);
    CHECK(well.GetGroupIndex(second) == 1);
    well.SetDocumentAvailable(second, false);
    CHECK(well.IsDocumentOpen(second) == false);
    CHECK(well.OpenDocument(second) == false);
    well.MergeGroups();
    CHECK(well.GetGroupCount() == 1);
}

namespace
{
QWidget* MakeDocument(const QString& name)
{
    QWidget* document = new QWidget;
    document->setObjectName(name);
    return document;
}

QStringList GetSavedDocumentNames(const QJsonObject& state)
{
    QStringList names;
    for (const QJsonValueConstRef group : state.value(QStringLiteral("groups")).toArray())
    {
        for (const QJsonValueConstRef name : group.toObject().value(QStringLiteral("documents")).toArray())
        {
            names.append(name.toString());
        }
        names.append(group.toObject().value(QStringLiteral("current")).toString());
    }
    return names;
}
} // namespace

TEST_CASE("Document well hides ordinary views and asks owners to close owner-closed views", "[editor][layout][shell]")
{
    DocumentWell well;
    QWidget* hidden = MakeDocument(QStringLiteral("hidden"));
    QWidget* owned = MakeDocument(QStringLiteral("owned"));
    well.AddDocument(hidden, QStringLiteral("Hidden"));
    well.AddDocument(owned, QStringLiteral("Owned"), DocumentCloseMode::OwnerCloses);
    well.resize(800, 600);
    well.show();
    CHECK(well.IsDocumentOwnerClosed(hidden) == false);
    CHECK(well.IsDocumentOwnerClosed(owned) == true);
    QSignalSpy requests(&well, &DocumentWell::CloseRequested);
    REQUIRE(well.OpenDocument(hidden) == true);
    REQUIRE(well.OpenDocument(owned) == true);

    // An ordinary view hides without asking; an ignored request keeps the owned view open.
    well.CloseDocument(hidden);
    CHECK(well.IsDocumentOpen(hidden) == false);
    CHECK(requests.isEmpty() == true);
    well.CloseDocument(owned);
    REQUIRE(requests.size() == 1);
    CHECK(requests.at(0).at(0).value<QWidget*>() == owned);
    CHECK(well.IsDocumentOpen(owned) == true);
    CHECK(well.GetActiveDocumentOrNull() == owned);

    // The tab close button and Close All route through the same request.
    QTabWidget* group = well.findChild<QTabWidget*>(QStringLiteral("documentGroup"));
    REQUIRE(group != nullptr);
    Q_EMIT group->tabCloseRequested(group->indexOf(owned));
    CHECK(requests.size() == 2);
    REQUIRE(well.OpenDocument(hidden) == true);
    well.CloseAllDocuments();
    CHECK(well.IsDocumentOpen(hidden) == false);
    CHECK(requests.size() == 3);
    CHECK(well.IsDocumentOpen(owned) == true);

    // Unavailability is not a user close, so the owned view hides without a request.
    well.SetDocumentAvailable(owned, false);
    CHECK(well.IsDocumentOpen(owned) == false);
    CHECK(requests.size() == 3);
    // Closing a view that is not open asks nothing.
    well.CloseDocument(owned);
    CHECK(requests.size() == 3);
}

TEST_CASE("Document well removes owner-closed views while active or split", "[editor][layout][shell]")
{
    DocumentWell well;
    QWidget* first = MakeDocument(QStringLiteral("first"));
    QWidget* second = MakeDocument(QStringLiteral("second"));
    QWidget* third = MakeDocument(QStringLiteral("third"));
    well.AddDocument(first, QStringLiteral("First"));
    well.AddDocument(second, QStringLiteral("Second"), DocumentCloseMode::OwnerCloses);
    well.AddDocument(third, QStringLiteral("Third"), DocumentCloseMode::OwnerCloses);
    well.resize(800, 600);
    well.show();
    QSignalSpy active(&well, &DocumentWell::ActiveDocumentChanged);
    // Owners close on request; removing during Close All must not reach a deleted view.
    QObject::connect(&well, &DocumentWell::CloseRequested, &well, [&well](QWidget* document) {
        REQUIRE(well.RemoveDocument(document) == true);
        CHECK(document->parent() == nullptr);
        CHECK(document->isVisible() == false);
        delete document;
    });

    // Removing the active view publishes its replacement and hands the view back.
    REQUIRE(well.OpenDocument(first) == true);
    REQUIRE(well.OpenDocument(second) == true);
    REQUIRE(well.GetActiveDocumentOrNull() == second);
    const QJsonObject withSecond = well.SaveState();
    CHECK(GetSavedDocumentNames(withSecond).contains(QStringLiteral("second")) == true);
    active.clear();
    well.CloseDocument(second);
    CHECK(well.GetDocuments() == QList<QWidget*>{first, third});
    CHECK(well.GetActiveDocumentOrNull() == first);
    REQUIRE(active.isEmpty() == false);
    CHECK(active.last().at(0).value<QWidget*>() == first);
    CHECK(GetSavedDocumentNames(well.SaveState()).contains(QStringLiteral("second")) == false);
    // A saved arrangement naming the removed view restores without it.
    REQUIRE(well.RestoreState(withSecond) == true);
    CHECK(well.GetDocuments() == QList<QWidget*>{first, third});
    CHECK(well.IsDocumentOpen(first) == true);
    CHECK(GetSavedDocumentNames(well.SaveState()).contains(QStringLiteral("second")) == false);

    // Removing the only view of a split group removes that group.
    REQUIRE(well.OpenDocument(third) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    REQUIRE(well.GetGroupCount() == 2);
    REQUIRE(well.GetGroupIndex(third) == 1);
    well.CloseAllDocuments();
    CHECK(well.GetGroupCount() == 1);
    CHECK(well.GetDocuments() == QList<QWidget*>{first});
    CHECK(well.GetActiveDocumentOrNull() == nullptr);
    CHECK(GetSavedDocumentNames(well.SaveState()).contains(QStringLiteral("third")) == false);

    // Removing a closed or unknown view changes nothing.
    QWidget unknown;
    CHECK(well.RemoveDocument(&unknown) == false);
    CHECK(well.RemoveDocument(first) == true);
    CHECK(well.GetDocuments().isEmpty() == true);
    delete first;
}

TEST_CASE("Window Close Document and Close All ask owners of owner-closed documents", "[editor][layout][shell]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    Settle();
    DocumentWell& well = Well(window);
    QWidget* welcome = Document(window, QStringLiteral("projectWelcome"));
    QWidget* owned = MakeDocument(QStringLiteral("ownedDocument"));
    well.AddDocument(owned, QStringLiteral("Owned"), DocumentCloseMode::OwnerCloses);
    QSignalSpy requests(&well, &DocumentWell::CloseRequested);
    REQUIRE(well.OpenDocument(owned) == true);

    Action(window, QStringLiteral("window.closeDocument"))->trigger();
    REQUIRE(requests.size() == 1);
    CHECK(requests.at(0).at(0).value<QWidget*>() == owned);
    CHECK(well.IsDocumentOpen(owned) == true);
    REQUIRE(well.OpenDocument(welcome) == true);
    Action(window, QStringLiteral("window.closeAllDocuments"))->trigger();
    CHECK(requests.size() == 2);
    CHECK(well.IsDocumentOpen(welcome) == false);
    CHECK(well.IsDocumentOpen(owned) == true);
    REQUIRE(well.RemoveDocument(owned) == true);
    delete owned;
    CHECK(well.GetActiveDocumentOrNull() == nullptr);
}

TEST_CASE("Properties follows the render-graph canvas selection", "[editor][layout][shell][render-graph]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.resize(1280, 800);
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(WriteProject(directory));
    Settle();
    DocumentWell& well = Well(window);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    const QString graph = QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(PACKAGE_GRAPH);
    REQUIRE(window.findChild<ProjectExplorer*>()->ActivateItem(ProjectItemKind::RenderGraph, graph) == true);
    REQUIRE(well.GetActiveDocumentOrNull() == renderer);
    Settle();
    QWidget* properties = CurrentProperties(window);
    CHECK(properties->objectName() == QStringLiteral("renderGraphProperties"));
    CHECK(properties->isVisible() == true);
    CHECK(Dock(window, QStringLiteral("propertiesDock"))->isAncestorOf(properties) == true);

    // A node clicked on the canvas is the node Properties shows and edits.
    RenderGraphCanvas& canvas = renderer->GetCanvas();
    ClickNode(canvas, QStringLiteral("color"));
    CHECK(renderer->GetSelection() == QStringLiteral("main.lurender.json#Default/color"));
    CHECK(HasVisibleGraphNodeFields(*properties, QStringLiteral("color"), QStringLiteral("Target")) == true);
    QComboBox* format = properties->findChild<QComboBox*>(QStringLiteral("renderGraphField_format"));
    REQUIRE(format != nullptr);
    CHECK(format->isVisible() == true);
    ClickNode(canvas, QStringLiteral("camera"));
    CHECK(HasVisibleGraphNodeFields(*properties, QStringLiteral("camera"), QStringLiteral("Camera")) == true);
    CHECK(HasVisibleGraphNodeFields(*properties, QStringLiteral("color"), QStringLiteral("Target")) == false);
    QComboBox* role = properties->findChild<QComboBox*>(QStringLiteral("renderGraphField_role"));
    REQUIRE(role != nullptr);
    const int32 other = role->currentIndex() == 0 ? 1 : 0;
    role->setCurrentIndex(other);
    Q_EMIT role->activated(other);
    Settle();
    CHECK(renderer->IsDirty() == true);
    CHECK(renderer->CanUndo() == true);

    // Another document shows its own page; returning keeps the canvas selection.
    REQUIRE(well.OpenDocument(window.findChild<WorldWorkspace*>()) == true);
    Settle();
    CHECK(CurrentProperties(window)->objectName() == QStringLiteral("worldProperties"));
    REQUIRE(well.OpenDocument(renderer) == true);
    Settle();
    CHECK(CurrentProperties(window) == properties);
    CHECK(HasVisibleGraphNodeFields(*properties, QStringLiteral("camera"), QStringLiteral("Camera")) == true);
    // Error List navigation selects the authored node, which Properties then shows.
    REQUIRE(renderer->SelectNode(QStringLiteral("rasterize.lurender.json"),
                                 QStringLiteral("ColorAndDepth"),
                                 QStringLiteral("draw")) == true);
    Settle();
    CHECK(HasVisibleGraphNodeFields(*properties, QStringLiteral("draw"), QStringLiteral("Raster")) == true);
}

TEST_CASE("Live Preview and Cancel are shell commands over the Renderer document",
          "[editor][layout][shell][render-graph]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    QAction* live = Action(window, QStringLiteral("renderGraph.livePreview"));
    QAction* cancel = Action(window, QStringLiteral("renderGraph.cancel"));
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    // Without a project nothing is open, so the toggle stays off.
    CHECK(live->isEnabled() == false);
    renderer->SetLivePreview(true);
    CHECK(renderer->IsLivePreviewEnabled() == false);

    controller.OpenProject(WriteProject(directory));
    Settle();
    REQUIRE(renderer->GetDocument().IsLoaded() == true);
    CHECK(live->isEnabled() == true);
    CHECK(cancel->isEnabled() == false);
    // Native World rendering starts live automatically; the command can pause and resume it.
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    CHECK(renderer->IsLivePreviewEnabled() == true);
    CHECK(live->isChecked() == true);
    live->trigger();
    CHECK(renderer->IsLivePreviewEnabled() == false);
#endif
    live->trigger();
    CHECK(renderer->IsLivePreviewEnabled() == true);
    CHECK(live->isChecked() == true);
    // Cancel (from any caller) turns Live Preview off, and the toggle follows.
    renderer->CancelJob();
    CHECK(renderer->IsLivePreviewEnabled() == false);
    CHECK(live->isChecked() == false);
    renderer->SetLivePreview(true);
    CHECK(live->isChecked() == true);
    live->trigger();
    CHECK(renderer->IsLivePreviewEnabled() == false);
    CHECK(live->isChecked() == false);
}

TEST_CASE("General options apply keyboard shortcuts only on acceptance", "[editor][shell][options]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.show();
    Settle();
    QAction* command = Action(window, QStringLiteral("tools.commandPalette"));
    const QKeySequence original = command->shortcut();
    const CodeKeymapProfile previous = CodeKeymap().GetActiveProfile();
    const CodeKeymapProfile next =
        previous == CodeKeymapProfile::Ludus ? CodeKeymapProfile::VsCode : CodeKeymapProfile::Ludus;
    const ThemePreferences saved = GetSavedThemePreferences();
    const auto changeProfile = [&window, next, saved]() {
        Action(window, QStringLiteral("tools.options"))->trigger();
        Settle();
        OptionsDialog* dialog = window.findChild<OptionsDialog*>();
        REQUIRE(dialog != nullptr);
        QComboBox* profiles = dialog->findChild<QComboBox*>(QStringLiteral("optionsKeymap"));
        REQUIRE(profiles != nullptr);
        profiles->setCurrentIndex(profiles->findData(static_cast<int>(next)));
        QCheckBox* contrast = dialog->findChild<QCheckBox*>(QStringLiteral("optionsHighContrast"));
        QCheckBox* motion = dialog->findChild<QCheckBox*>(QStringLiteral("optionsReduceMotion"));
        REQUIRE(contrast != nullptr);
        REQUIRE(motion != nullptr);
        CHECK(contrast->isChecked() == saved.IsHighContrast);
        CHECK(motion->isChecked() == saved.IsReducedMotion);
        contrast->click();
        motion->click();
        return dialog;
    };
    changeProfile()->reject();
    Settle();
    CHECK(GetSavedThemePreferences().IsHighContrast == saved.IsHighContrast);
    CHECK(GetSavedThemePreferences().IsReducedMotion == saved.IsReducedMotion);
    CHECK(command->shortcut() == original);
    CHECK(CodeKeymap().GetActiveProfile() == previous);
    changeProfile()->accept();
    Settle();
    CHECK(command->shortcut() != original);
    CHECK(CodeKeymap().GetActiveProfile() == next);
    CHECK(command->toolTip().contains(command->shortcut().toString(QKeySequence::NativeText)) == true);
    CHECK(GetSavedThemePreferences().IsHighContrast != saved.IsHighContrast);
    CHECK(GetSavedThemePreferences().IsReducedMotion != saved.IsReducedMotion);
    Capture(window, QStringLiteral("appearance"));
    SaveThemePreferences(saved);
    UpdateWorkspaceStyle(&window);
    CodeKeymap().SetActiveProfile(previous);
}

TEST_CASE("Render Graph Cancel button shows only when available and receives its own clicks",
          "[editor][layout][shell][render-graph]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    QAction* live = Action(window, QStringLiteral("renderGraph.livePreview"));
    QAction* cancel = Action(window, QStringLiteral("renderGraph.cancel"));
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(renderer->GetDocument().IsLoaded() == true);
    constexpr int32 WINDOW_WIDTH = 1470;
    constexpr int32 WINDOW_HEIGHT = 850;
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    REQUIRE(Well(window).OpenDocument(renderer) == true);
    Settle();
    QToolBar* toolbarOrNull = window.findChild<QToolBar*>(QStringLiteral("renderGraphToolbar"));
    REQUIRE(toolbarOrNull != nullptr);
    QToolButton* cancelButtonOrNull = window.findChild<QToolButton*>(QStringLiteral("renderGraphCancelButton"));
    REQUIRE(cancelButtonOrNull != nullptr);
    QToolButton* liveButtonOrNull = qobject_cast<QToolButton*>(toolbarOrNull->widgetForAction(live));
    REQUIRE(liveButtonOrNull != nullptr);
    QWindow* handleOrNull = window.windowHandle();
    REQUIRE(handleOrNull != nullptr);

    bool isInMenu = false;
    for (const QMenu* menu : window.findChildren<QMenu*>())
    {
        if (menu->actions().contains(cancel) == true)
        {
            isInMenu = true;
        }
    }
    CHECK(isInMenu == true);
    CHECK(cancelButtonOrNull->defaultAction() == cancel);
    CHECK(cancelButtonOrNull->isVisible() == false);
    CHECK(cancel->isVisible() == true);
    CHECK(cancel->shortcut().isEmpty() == false);

    renderer->SetLivePreview(true);
    REQUIRE(renderer->IsLivePreviewEnabled() == true);
    cancel->setEnabled(true);
    Settle();
    CHECK(cancel->isEnabled() == true);
    CHECK(toolbarOrNull->isVisible() == true);
    REQUIRE(cancelButtonOrNull->isVisible() == true);
    CHECK(cancelButtonOrNull->accessibleName() == QStringLiteral("Cancel Render Graph Job"));
    CHECK(cancelButtonOrNull->toolTip().startsWith(QStringLiteral("Cancel Render Graph Job")) == true);

    // Click through the window so that the widget under the pointer receives the click.
    const QPoint cancelCentre = cancelButtonOrNull->mapTo(&window, cancelButtonOrNull->rect().center());
    const QPoint liveCentre = liveButtonOrNull->mapTo(&window, liveButtonOrNull->rect().center());
    REQUIRE(window.childAt(cancelCentre) == cancelButtonOrNull);
    REQUIRE(window.childAt(liveCentre) == liveButtonOrNull);
    const QSignalSpy cancelled(cancel, &QAction::triggered);
    const QSignalSpy liveTriggered(live, &QAction::triggered);
    QTest::mouseClick(handleOrNull, Qt::LeftButton, Qt::NoModifier, cancelCentre);
    Settle();
    CHECK(cancelled.size() == 1);
    CHECK(liveTriggered.isEmpty() == true);
    // The Cancel command itself stops Live Preview, and the idle command hides its button.
    CHECK(renderer->IsLivePreviewEnabled() == false);
    CHECK(live->isChecked() == false);
    CHECK(cancel->isEnabled() == false);
    CHECK(cancelButtonOrNull->isVisible() == false);
    CHECK(cancel->isVisible() == true);

    // Live Preview still receives its own click after Cancel hides.
    const QPoint remainingCentre = liveButtonOrNull->mapTo(&window, liveButtonOrNull->rect().center());
    REQUIRE(window.childAt(remainingCentre) == liveButtonOrNull);
    QTest::mouseClick(handleOrNull, Qt::LeftButton, Qt::NoModifier, remainingCentre);
    Settle();
    CHECK(liveTriggered.size() == 1);
    CHECK(cancelled.size() == 1);
    CHECK(renderer->IsLivePreviewEnabled() == true);
    CHECK(live->isChecked() == true);
}

TEST_CASE("Tools Options round-trips the render-graph build settings", "[editor][layout][shell][render-graph]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    QMenu* tools = window.findChild<QMenu*>(QStringLiteral("toolsMenu"));
    REQUIRE(tools != nullptr);
    QAction* options = Action(window, QStringLiteral("tools.options"));
    CHECK(tools->actions().contains(options) == true);
    // The worker socket is an editor preference; it is left as it is.
    RenderGraphBuildSettings initial = renderer->GetBuildSettings();
    initial.ShouldOverrideTools = true;
    initial.Tools = RenderGraphBuildTools
    {
        .Helper = QStringLiteral("/tools/helper"),
        .Compiler = QStringLiteral("/tools/slangc"),
        .Validator = QStringLiteral("/tools/spirv-val"),
        .SpirvCross = {},
    };
    renderer->SetBuildSettings(initial);

    const auto openOptions = [&window, options]() {
        options->trigger();
        Settle();
        OptionsDialog* dialog = window.findChild<OptionsDialog*>();
        REQUIRE(dialog != nullptr);
        CHECK(dialog->isVisible() == true);
        return dialog;
    };
    OptionsDialog* dialog = openOptions();
    CHECK(dialog->GetBuildSettings() == initial);
    QListWidget* pages = dialog->findChild<QListWidget*>(QStringLiteral("optionsPages"));
    REQUIRE(pages != nullptr);
    CHECK(pages->currentItem()->text() == QStringLiteral("General"));
    Capture(*dialog, QStringLiteral("general"));
    pages->setCurrentRow(1);
    Capture(*dialog, QStringLiteral("shader-tools"));
    QLineEdit* compiler = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphCompiler"));
    REQUIRE(compiler != nullptr);
    CHECK(compiler->text() == QStringLiteral("/tools/slangc"));
    CHECK(compiler->isEnabled() == true);
    compiler->setText(QStringLiteral("  /tools/other-slangc "));
    dialog->accept();
    Settle();
    RenderGraphBuildSettings expected = initial;
    expected.Tools.Compiler = QStringLiteral("/tools/other-slangc");
    CHECK(renderer->GetBuildSettings() == expected);

    // An incomplete override is refused in place; Cancel changes nothing.
    dialog = openOptions();
    dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphCompiler"))->clear();
    dialog->accept();
    CHECK(dialog->isVisible() == true);
    QLabel* problem = dialog->findChild<QLabel*>(QStringLiteral("optionsProblem"));
    REQUIRE(problem != nullptr);
    CHECK(problem->text().isEmpty() == false);
    CHECK(problem->isVisible() == true);
    CHECK(dialog->focusWidget() == dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphCompiler")));
    dialog->reject();
    Settle();
    CHECK(renderer->GetBuildSettings() == expected);

    // Turning the override off keeps the paths for later and builds use the project's SDK.
    dialog = openOptions();
    QCheckBox* overrideTools = dialog->findChild<QCheckBox*>(QStringLiteral("renderGraphOverrideTools"));
    REQUIRE(overrideTools != nullptr);
    dialog->findChild<QListWidget*>(QStringLiteral("optionsPages"))->setCurrentRow(1);
    overrideTools->setChecked(false);
    compiler = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphCompiler"));
    CHECK(compiler->isEnabled() == false);
    CHECK(compiler->isVisible() == false);
    CHECK(dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphWorkerSocket"))->isVisible() == true);
    Settle();
    Capture(*dialog, QStringLiteral("automatic-tools"));
    overrideTools->setChecked(true);
    CHECK(compiler->isVisible() == true);
    CHECK(compiler->text() == expected.Tools.Compiler);
    overrideTools->setChecked(false);
    dialog->accept();
    Settle();
    CHECK(renderer->GetBuildSettings().ShouldOverrideTools == false);
    CHECK(renderer->GetBuildSettings().Tools == expected.Tools);
    CHECK(window.findChild<OptionsDialog*>() == nullptr);
}

TEST_CASE("Every Open Sample copy offers repair with a matching preset", "[editor][setup][samples]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QMenu* menuOrNull = window.findChild<QMenu*>(QStringLiteral("openSampleMenu"));
    REQUIRE(menuOrNull != nullptr);
    REQUIRE(menuOrNull->actions().isEmpty() == false);
    for (const QAction* action : menuOrNull->actions())
    {
        INFO(action->text().toStdString());
        QString descriptor;
        REQUIRE(CopyEditorSample(action->text(), descriptor, directory.path()) == true);
        const QDir root = QFileInfo(descriptor).absoluteDir();
        REQUIRE(QFile::exists(root.filePath(QStringLiteral("ludus.lock.json"))) == true);
        controller.OpenProject(descriptor);
        REQUIRE(controller.State().DescriptorPath == descriptor);
        REQUIRE(controller.Caps().CanProjectSetup == true);
        const QJsonObject presets =
            QJsonDocument::fromJson(ReadBytes(root.filePath(QStringLiteral("CMakePresets.json")))).object();
        bool hasPreset = false;
        const QJsonArray entries = presets.value(QStringLiteral("configurePresets")).toArray();
        for (const QJsonValue& entry : entries)
        {
            if (entry.toObject().value(QStringLiteral("name")).toString() == controller.State().Saved.Preset)
            {
                hasPreset = true;
                break;
            }
        }
        CHECK(hasPreset == true);
    }
}

TEST_CASE("Open offers a safe update before enabling project repair", "[editor][setup][project-update]")
{
    constexpr int32 TIMEOUT_MILLISECONDS = 30000;
    QTemporaryDir directory;
    const QString descriptor = WriteCleanProject(directory);
    const QString lock = directory.filePath(QStringLiteral("ludus.lock.json"));
    const QByteArray original = ReadBytes(descriptor);
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON),
                               QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py")),
                               root};
    EditorController controller(tooling, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    QMessageBox* dialogOrNull = nullptr;
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("projectUpdateDialog"));
                    return dialogOrNull != nullptr && dialogOrNull->isVisible() == true;
                },
                TIMEOUT_MILLISECONDS) == true);
    CHECK(dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel));
    CHECK(dialogOrNull->informativeText().contains(QStringLiteral("ludus.project.json")) == true);
    CHECK(dialogOrNull->informativeText().contains(QStringLiteral("ludus.lock.json")) == true);
    CHECK(ReadBytes(descriptor) == original);
    CHECK(QFile::exists(lock) == false);
    QAction* repairOrNull = window.findChild<QAction*>(QStringLiteral("setupProjectAction"));
    REQUIRE(repairOrNull != nullptr);
    CHECK(repairOrNull->isEnabled() == false);
    SECTION("Cancel keeps the original project")
    {
        dialogOrNull->defaultButton()->click();
        Settle();
        CHECK(ReadBytes(descriptor) == original);
        CHECK(QFile::exists(lock) == false);
        CHECK(controller.State().Saved.Version == 1);
    }
    SECTION("Update reloads the saved version and enables repair even with no local setup")
    {
        for (QAbstractButton* button : dialogOrNull->buttons())
        {
            if (dialogOrNull->buttonRole(button) == QMessageBox::AcceptRole)
            {
                button->click();
                break;
            }
        }
        REQUIRE(QTest::qWaitFor(
                    [&]() {
                        return controller.State().Saved.Version == 2 && controller.Caps().CanProjectSetup == true &&
                               repairOrNull->isEnabled() == true && controller.State().SetupProblem.isEmpty() == false;
                    },
                    TIMEOUT_MILLISECONDS) == true);
        CHECK(controller.State().Dirty() == false);
        CHECK(controller.State().SavedDigest.isEmpty() == false);
        CHECK(controller.State().Saved.Target == QStringLiteral("app"));
        CHECK(QFile::exists(lock) == true);
        CHECK(ReadBytes(descriptor) != original);
        CHECK(QFile::exists(directory.filePath(QStringLiteral("CMakeUserPresets.json"))) == false);
    }
}

TEST_CASE("Missing rendering tools offer project repair directly above the viewport", "[editor][setup][shader-setup]")
{
    QTemporaryDir directory;
    const QString descriptor = WriteProject(directory);
    WriteBytes(descriptor,
               ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/fixtures/valid_v2_cmake.json")));
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    Settle();
    RendererWorkspace* rendererOrNull = window.findChild<RendererWorkspace*>();
    REQUIRE(rendererOrNull != nullptr);
    REQUIRE(rendererOrNull->OpenGraph(QDir(directory.path()).filePath(PACKAGE_GRAPH)) == true);
    RenderGraphJobResult result;
    result.Request.ProjectEpoch = controller.State().ProjectEpoch;
    result.Request.Action = QStringLiteral("build");
    result.Code = QStringLiteral("MissingTools");
    result.Message =
        QStringLiteral("Rendering tools need preparation. Choose Repair setup to prepare them automatically.");
    rendererOrNull->AcceptResult(result);
    Settle();
    QToolBar* noticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QPushButton* repairOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QLabel* headlineOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    QLabel* detailOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetail"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(headlineOrNull != nullptr);
    REQUIRE(detailOrNull != nullptr);
    CHECK(controller.State().SetupProblem == result.Message);
    CHECK(noticeOrNull->isVisible() == true);
    // The tool's own instruction ("Choose Repair setup ...") is not repeated beside the Repair button: the headline is
    // its first sentence and the line says what repair does, once.
    CHECK(headlineOrNull->text() == QStringLiteral("Rendering tools need preparation."));
    CHECK(detailOrNull->text() ==
          QStringLiteral("Repair the project to prepare its build settings and tools, then build and run it."));
    CHECK(detailOrNull->text().contains(QStringLiteral("Choose")) == false);
    REQUIRE(repairOrNull->isEnabled() == true);
    repairOrNull->click();
    QDialog* dialogOrNull = window.findChild<QDialog*>(QStringLiteral("projectSetupDialog"));
    REQUIRE(dialogOrNull != nullptr);
    CHECK(dialogOrNull->isVisible() == true);
    dialogOrNull->reject();
}

TEST_CASE("The setup notice is one dismissible line and the status bar keeps one line", "[editor][setup][layout]")
{
    QTemporaryDir directory;
    const QString descriptor = WriteProject(directory);
    WriteBytes(descriptor,
               ReadBytes(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/fixtures/valid_v2_cmake.json")));
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    Settle();
    QToolBar* noticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QLabel* textOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    QToolButton* dismissOrNull = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
    QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(textOrNull != nullptr);
    REQUIRE(dismissOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    QToolButton* readinessOrNull = window.findChild<QToolButton*>(QStringLiteral("projectReadiness"));
    REQUIRE(readinessOrNull != nullptr);
    controller.ReportProjectSetupProblem(QStringLiteral("Rendering tools need preparation.\nslangc was not found."));
    Settle();
    CHECK(noticeOrNull->isVisible() == true);
    CHECK(textOrNull->text().contains(QLatin1Char('\n')) == false);
    CHECK(textOrNull->text().contains(QStringLiteral("Rendering tools need preparation.")) == true);
    CHECK(textOrNull->toolTip().contains(QStringLiteral("slangc was not found.")) == true);
    CHECK(noticeOrNull->height() <=
          2 * window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"))->sizeHint().height());
    // Editor activity and project readiness are separate items: the status line never carries a setup phrase, so it
    // cannot say "Ready" and "Setup needs repair" in one breath, and the readiness item says the second on its own.
    CHECK(statusOrNull->text().contains(QLatin1Char('\n')) == false);
    CHECK(statusOrNull->text().contains(QStringLiteral("Rendering tools need preparation.")) == false);
    CHECK(statusOrNull->text().contains(QStringLiteral("Setup")) == false);
    CHECK(readinessOrNull->isVisible() == true);
    CHECK(readinessOrNull->text() == QStringLiteral("Setup needs repair"));
    CHECK(window.statusBar()->isAncestorOf(readinessOrNull) == true);
    CHECK(window.statusBar()->isAncestorOf(statusOrNull) == true);
    CHECK(readinessOrNull->geometry().left() > statusOrNull->geometry().left());
    CHECK(readinessOrNull->toolTip().contains(QStringLiteral("Rendering tools need preparation.")) == true);

    // Dismissing the notice leaves the readiness item, and selecting it brings the notice back with its details.
    dismissOrNull->click();
    CHECK(noticeOrNull->isVisible() == false);
    CHECK(Action(window, QStringLiteral("checkSetupAction"))->isVisible() == true);
    CHECK(statusOrNull->text().contains(QStringLiteral("Setup")) == false);
    CHECK(readinessOrNull->isVisible() == true);
    CHECK(readinessOrNull->text() == QStringLiteral("Setup needs repair"));
    readinessOrNull->click();
    Settle();
    CHECK(noticeOrNull->isVisible() == true);
    CHECK(window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetails"))->isVisible() == true);
    CHECK(window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetails"))
              ->text()
              .contains(QStringLiteral("slangc was not found.")) == true);
    dismissOrNull->click();
    Settle();
    CHECK(noticeOrNull->isVisible() == false);
    // The same problem stays dismissed; a different one is shown again.
    controller.ReportProjectSetupProblem(QStringLiteral("Rendering tools need preparation.\nslangc was not found."));
    Settle();
    CHECK(noticeOrNull->isVisible() == false);
    controller.ReportProjectSetupProblem(QStringLiteral("SDK or tool inputs changed; run repair"));
    Settle();
    CHECK(noticeOrNull->isVisible() == true);
}

TEST_CASE("Remove Unused Shaders is available in Edit and on the canvas with Properties hidden",
          "[editor][render-graph][shader-cleanup][shell]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString descriptor = WriteProject(directory);
    const QString manifestPath = QDir(directory.path()).filePath(QStringLiteral("renderer/main.lushader.json"));
    QJsonObject manifest = QJsonDocument::fromJson(ReadBytes(manifestPath)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject unused = programs.first().toObject();
    unused.insert(QStringLiteral("id"), QStringLiteral("UnusedProgram"));
    unused.insert(QStringLiteral("source"), QStringLiteral("unused_exclusive.slang"));
    programs.append(unused);
    manifest.insert(QStringLiteral("programs"), programs);
    WriteBytes(manifestPath, EncodeCanonicalJson(manifest));
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("renderer/unused_exclusive.slang"));
    WriteBytes(sourcePath, QByteArrayLiteral("// authored source\n"));
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    QAction* cleanup = Action(window, QStringLiteral("renderGraph.removeUnusedShaders"));
    CHECK(cleanup->isEnabled() == false);
    controller.OpenProject(descriptor);
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(renderer->OpenGraph(QDir(directory.path()).filePath(QStringLiteral("renderer/main.lurender.json"))) ==
            true);
    renderer->SetLivePreview(false);
    static_cast<void>(Well(window).OpenDocument(renderer));
    window.show();
    Dock(window, QStringLiteral("propertiesDock"))->hide();
    Settle();
    REQUIRE(cleanup->isEnabled() == true);
    bool hasMenuCommand = false;
    for (QAction* menuAction : window.menuBar()->actions())
    {
        if (menuAction->menu() != nullptr && menuAction->menu()->title() == QStringLiteral("&Edit"))
        {
            hasMenuCommand = menuAction->menu()->actions().contains(cleanup);
        }
    }
    CHECK(hasMenuCommand == true);
    const QByteArray original = renderer->GetDocument().GetDraft(QStringLiteral("main.lushader.json"));
    SECTION("Edit command")
    {
        cleanup->trigger();
    }
    SECTION("canvas context menu")
    {
        bool hasCanvasCommand = false;
        QTimer::singleShot(0, &window, [&hasCanvasCommand]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menuOrNull == nullptr)
            {
                return;
            }
            QAction* cleanupOrNull =
                menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRemoveUnusedShadersAction"));
            if (cleanupOrNull != nullptr)
            {
                hasCanvasCommand = cleanupOrNull->isEnabled();
                cleanupOrNull->trigger();
            }
            menuOrNull->close();
        });
        RenderGraphCanvas& canvas = renderer->GetCanvas();
        canvas.centerOn(canvas.scene()->itemsBoundingRect().bottomRight() + QPointF(100, 100));
        const QPoint position = canvas.viewport()->rect().center();
        QContextMenuEvent event(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
        QCoreApplication::sendEvent(canvas.viewport(), &event);
        CHECK(hasCanvasCommand == true);
    }
    CHECK(renderer->GetDocument().GetDraft(QStringLiteral("main.lushader.json")).contains("UnusedProgram") == false);
    CHECK(renderer->GetDocument().GetFiles().contains(QStringLiteral("unused_exclusive.slang")) == false);
    CHECK(QFileInfo::exists(sourcePath) == true);
    renderer->Undo();
    CHECK(renderer->GetDocument().GetDraft(QStringLiteral("main.lushader.json")) == original);
    CHECK(renderer->GetDocument().GetFiles().contains(QStringLiteral("unused_exclusive.slang")) == true);
    renderer->Redo();
    REQUIRE(renderer->Save() == true);
    CHECK(QFileInfo::exists(sourcePath) == false);
}

TEST_CASE("Project Settings saves rendering edits and routes their undo to the graph", "[editor][shell][resolution]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    window.activateWindow();
    const QString descriptor = WriteProject(directory);
    const QByteArray descriptorBefore = ReadBytes(descriptor);
    controller.OpenProject(descriptor);
    Settle();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(renderer->OpenGraph(QDir(directory.path()).filePath(QStringLiteral("renderer/main.lurender.json"))) ==
            true);
    renderer->SetLivePreview(false);
    REQUIRE(Well(window).OpenDocument(Document(window, QStringLiteral("projectSettingsScroll"))) == true);
    Dock(window, QStringLiteral("propertiesDock"))->hide();
    QPushButton* enable = window.findChild<QPushButton*>(QStringLiteral("projectEnableResolution"));
    QSpinBox* width = window.findChild<QSpinBox*>(QStringLiteral("projectOutputWidth"));
    QPushButton* save = window.findChild<QPushButton*>(QStringLiteral("projectSaveSettings"));
    REQUIRE(enable != nullptr);
    REQUIRE(width != nullptr);
    REQUIRE(save != nullptr);
    enable->click();
    width->setValue(1920);
    width->setFocus();
    Settle();
    QAction* undo = Action(window, QStringLiteral("document.undo"));
    REQUIRE(undo->isEnabled() == true);
    undo->trigger();
    CHECK(width->value() == 96);
    QAction* redo = Action(window, QStringLiteral("document.redo"));
    REQUIRE(redo->isEnabled() == true);
    redo->trigger();
    CHECK(width->value() == 1920);
    REQUIRE(save->isEnabled() == true);
    // Keyboard Save must commit a spin box's pending text even without focus loss.
    QLineEdit* input = width->findChild<QLineEdit*>();
    REQUIRE(input != nullptr);
    input->setText(QStringLiteral("2560"));
    Action(window, QStringLiteral("document.save"))->trigger();
    CHECK(renderer->IsDirty() == false);
    CHECK(width->value() == 2560);
    CHECK(ReadBytes(descriptor) == descriptorBefore);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(QDir(directory.path()).filePath(QStringLiteral("renderer")),
                          QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    QJsonObject graph;
    REQUIRE(reopened.GetGraph(QStringLiteral("main.lurender.json"), graph) == true);
    CHECK(QJsonDocument(graph).toJson().contains("2560") == true);
    REQUIRE(controller.CloseProject() == true);
}

TEST_CASE("Document switching follows open tab order across groups", "[editor][shell][document-switch]")
{
    DocumentWell well;
    CHECK(well.ActivateAdjacentDocument(true) == false);
    CHECK(well.ActivateAdjacentDocument(false) == false);
    QWidget* first = new QWidget;
    first->setObjectName(QStringLiteral("first"));
    QWidget* second = new QWidget;
    second->setObjectName(QStringLiteral("second"));
    QWidget* third = new QWidget;
    third->setObjectName(QStringLiteral("third"));
    well.AddDocument(first, QStringLiteral("First"));
    well.AddDocument(second, QStringLiteral("Second"));
    well.AddDocument(third, QStringLiteral("Third"));
    REQUIRE(well.OpenDocument(first) == true);
    REQUIRE(well.ActivateAdjacentDocument(false) == true);
    CHECK(well.GetActiveDocumentOrNull() == first);
    CHECK(well.IsDocumentOpen(second) == false);
    REQUIRE(well.OpenDocument(second) == true);
    REQUIRE(well.OpenDocument(third) == true);
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    REQUIRE(well.ActivateAdjacentDocument(true) == true);
    CHECK(well.GetActiveDocumentOrNull() == first);
    REQUIRE(well.ActivateAdjacentDocument(true) == true);
    CHECK(well.GetActiveDocumentOrNull() == second);
    REQUIRE(well.ActivateAdjacentDocument(true) == true);
    CHECK(well.GetActiveDocumentOrNull() == third);
    REQUIRE(well.ActivateAdjacentDocument(false) == true);
    CHECK(well.GetActiveDocumentOrNull() == second);
    REQUIRE(well.ActivateAdjacentDocument(false) == true);
    REQUIRE(well.ActivateAdjacentDocument(false) == true);
    CHECK(well.GetActiveDocumentOrNull() == third);
    well.CloseDocument(second);
    well.SetDocumentAvailable(third, false);
    REQUIRE(well.ActivateAdjacentDocument(true) == true);
    CHECK(well.GetActiveDocumentOrNull() == first);
    CHECK(well.IsDocumentOpen(second) == false);
    CHECK(well.IsDocumentOpen(third) == false);
}

TEST_CASE("Document shortcuts switch from text editors and tool windows", "[editor][shell][document-switch]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    DocumentWell& well = Well(window);
    well.CloseAllDocuments();
    CodeEditor* first = new CodeEditor;
    first->setObjectName(QStringLiteral("switchFirst"));
    QLineEdit* second = new QLineEdit;
    second->setObjectName(QStringLiteral("switchSecond"));
    well.AddDocument(first, QStringLiteral("First"));
    well.AddDocument(second, QStringLiteral("Second"));
    REQUIRE(well.OpenDocument(first) == true);
    REQUIRE(well.OpenDocument(second) == true);
    window.show();
    window.activateWindow();
    Settle();
    REQUIRE(well.OpenDocument(first) == true);
    QAction* next = Action(window, QStringLiteral("window.nextDocument"));
    QAction* previous = Action(window, QStringLiteral("window.previousDocument"));
#if defined(Q_OS_MACOS)
    constexpr Qt::KeyboardModifier SWITCH_MODIFIER = Qt::MetaModifier;
#else
    constexpr Qt::KeyboardModifier SWITCH_MODIFIER = Qt::AltModifier;
#endif
    CHECK(next->shortcut() == QKeySequence(SWITCH_MODIFIER | Qt::Key_Tab));
    CHECK(previous->shortcut() == QKeySequence(SWITCH_MODIFIER | Qt::ShiftModifier | Qt::Key_Tab));
    QTest::keyClick(first, Qt::Key_Tab, SWITCH_MODIFIER);
    CHECK(well.GetActiveDocumentOrNull() == second);
    CHECK(QApplication::focusWidget() == second);
    QTest::keyClick(second, Qt::Key_Tab, SWITCH_MODIFIER | Qt::ShiftModifier);
    CHECK(well.GetActiveDocumentOrNull() == first);
    CHECK(QApplication::focusWidget() == first);
    REQUIRE(well.SplitActiveDocument(Qt::Horizontal) == true);
    QTest::keyClick(first, Qt::Key_Tab, SWITCH_MODIFIER);
    CHECK(well.GetActiveDocumentOrNull() == second);
    QDockWidget* tool = new QDockWidget(&window);
    QLineEdit* toolField = new QLineEdit(tool);
    tool->setWidget(toolField);
    window.addDockWidget(Qt::RightDockWidgetArea, tool);
    tool->show();
    tool->raise();
    toolField->setFocus();
    Settle();
    REQUIRE(QApplication::focusWidget() == toolField);
    QTest::keyClick(toolField, Qt::Key_Tab, SWITCH_MODIFIER | Qt::ShiftModifier);
    CHECK(well.GetActiveDocumentOrNull() == first);
    CHECK(QApplication::focusWidget() == first);
    CHECK(first->toPlainText().isEmpty() == true);
    CHECK(second->text().isEmpty() == true);
    well.CloseAllDocuments();
    next->trigger();
    previous->trigger();
    CHECK(well.GetActiveDocumentOrNull() == nullptr);
}

TEST_CASE("The reopen shortcut restores workspace tabs and their drafts in close order",
          "[editor][shell][reopen-document]")
{
    QTemporaryDir directory;
    EditorController controller(ToolingPaths{}, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    DocumentWell& well = Well(window);
    QLineEdit* first = new QLineEdit;
    first->setObjectName(QStringLiteral("reopenFirst"));
    first->setText(QStringLiteral("unsaved draft"));
    QWidget* second = new QWidget;
    second->setObjectName(QStringLiteral("reopenSecond"));
    well.AddDocument(first, QStringLiteral("First"));
    well.AddDocument(second, QStringLiteral("Second"));
    REQUIRE(well.OpenDocument(first) == true);
    REQUIRE(well.OpenDocument(second) == true);
    window.show();
    window.activateWindow();
    Settle();
    QAction* reopen = Action(window, QStringLiteral("window.reopenClosedDocument"));
    CHECK(reopen->isEnabled() == false);
    QTabWidget* group = well.findChild<QTabWidget*>(QStringLiteral("documentGroup"));
    REQUIRE(group != nullptr);
    Q_EMIT group->tabCloseRequested(group->indexOf(first));
    Action(window, QStringLiteral("window.closeDocument"))->trigger();
    REQUIRE(reopen->isEnabled() == true);
    QTest::keyClick(&window, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    CHECK(well.GetActiveDocumentOrNull() == second);
    QTest::keyClick(second, Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier);
    CHECK(well.GetActiveDocumentOrNull() == first);
    CHECK(QApplication::focusWidget() == first);
    CHECK(first->text() == QStringLiteral("unsaved draft"));
    CHECK(reopen->isEnabled() == false);
}

TEST_CASE("Reopening skips unavailable, removed and manually reopened workspace tabs",
          "[editor][shell][reopen-document]")
{
    DocumentWell well;
    QWidget* document = new QWidget;
    document->setObjectName(QStringLiteral("reopenDocument"));
    well.AddDocument(document, QStringLiteral("Document"));
    REQUIRE(well.OpenDocument(document) == true);
    well.CloseDocument(document);
    REQUIRE(well.OpenDocument(document) == true);
    CHECK(well.ReopenClosedDocument() == false);
    well.CloseDocument(document);
    well.SetDocumentAvailable(document, false);
    well.SetDocumentAvailable(document, true);
    CHECK(well.ReopenClosedDocument() == false);
    REQUIRE(well.OpenDocument(document) == true);
    well.CloseDocument(document);
    REQUIRE(well.RemoveDocument(document) == true);
    delete document;
    CHECK(well.ReopenClosedDocument() == false);
}

TEST_CASE("graph focus restores the active document and panel choices and resolved diagnostics release canvas space",
          "[editor][layout][shell][render-graph][usability]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.resize(1280, 900);
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(WriteProject(directory));
    Settle();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    ErrorList* errors = window.findChild<ErrorList*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(errors != nullptr);
    const QString graph = QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(PACKAGE_GRAPH);
    REQUIRE(renderer->OpenGraph(graph) == true);
    renderer->SetLivePreview(false);
    const ErrorListEntry problem
    {
        .Severity = ErrorListSeverity::Warning,
        .Producer = ErrorListProducer::Build,
        .Code = QStringLiteral("TestWarning"),
        .Description = QStringLiteral("An outstanding build warning"),
        .File = {},
        .Location = {},
        .Origin = QStringLiteral("Build"),
        .SourceIndex = 0,
        .Details = {},
        .Backends = {},
        .Count = 1,
    };
    errors->ReplaceEntries(ErrorListProducer::Build, {problem});
    REQUIRE(Well(window).OpenDocument(renderer) == true);
    Settle();
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == true);
    REQUIRE(renderer->SelectNode(QStringLiteral("main.lurender.json"),
                                 QStringLiteral("Default"),
                                 QStringLiteral("color")) == true);
    const QString selection = renderer->GetSelection();
    const QByteArray draft = renderer->GetDocument().GetDraft(QStringLiteral("main.lurender.json"));
    QScrollArea* inspector = qobject_cast<QScrollArea*>(CurrentProperties(window));
    REQUIRE(inspector != nullptr);
    Settle();
    CHECK(inspector->horizontalScrollBar()->maximum() == 0);
    const int32 height = renderer->GetCanvas().height();
    QTabWidget* views = renderer->findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(views != nullptr);
    // Focus from a non-Source view maximizes the canvas; Focus Source keeps the Source view instead
    // (workspace_layout_tests.cpp, "Source focus uses shell layout restoration ...").
    int32 plan = -1;
    for (int32 index = 0; index < views->count(); ++index)
    {
        plan = views->tabText(index) == QStringLiteral("Plan") ? index : plan;
    }
    REQUIRE(plan >= 0);
    views->setCurrentIndex(plan);
    QAction* focus = Action(window, QStringLiteral("view.focusViewport"));
    focus->trigger();
    Settle();
    CHECK(Well(window).GetActiveDocumentOrNull() == renderer);
    CHECK(views->currentWidget() == &renderer->GetCanvas());
    CHECK(renderer->GetCanvas().height() > height);
    CHECK(renderer->findChild<QPushButton*>(QStringLiteral("renderGraphToggleSources"))->isVisible() == false);
    CHECK(Dock(window, QStringLiteral("propertiesDock"))->isVisible() == false);
    focus->trigger();
    Settle();
    CHECK(views->currentIndex() == plan);
    views->setCurrentWidget(&renderer->GetCanvas());
    CHECK(Well(window).GetActiveDocumentOrNull() == renderer);
    CHECK(Dock(window, QStringLiteral("propertiesDock"))->isVisible() == true);
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == true);
    CHECK(renderer->GetSelection() == selection);
    CHECK(renderer->GetDocument().GetDraft(QStringLiteral("main.lurender.json")) == draft);
    errors->ReplaceEntries(ErrorListProducer::Build, {});
    REQUIRE(Well(window).OpenDocument(window.findChild<WorldWorkspace*>()) == true);
    REQUIRE(Well(window).OpenDocument(renderer) == true);
    Settle();
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == false);
    CHECK(renderer->GetCanvas().height() > height);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_GRAPH_USABILITY_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(window.grab().save(capture + QStringLiteral("-workspace.png")) == true);
    }
    errors->ReplaceEntries(ErrorListProducer::Build, {problem});
    Settle();
    CHECK(Dock(window, QStringLiteral("errorListDock"))->isVisible() == true);
    errors->ReplaceEntries(ErrorListProducer::Build, {});
    QDockWidget* output = Dock(window, QStringLiteral("outputDock"));
    output->show();
    output->raise();
    Settle();
    REQUIRE(Well(window).OpenDocument(window.findChild<WorldWorkspace*>()) == true);
    REQUIRE(Well(window).OpenDocument(renderer) == true);
    Settle();
    CHECK(output->visibleRegion().isEmpty() == false);
}

TEST_CASE("Every toolbar command has an icon, primary ones beside the label, and every explorer row has an icon",
          "[editor][layout][shell][icons]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    QToolBar* game = window.findChild<QToolBar*>(QStringLiteral("gameToolbar"));
    QToolBar* standard = window.findChild<QToolBar*>(QStringLiteral("standardToolbar"));
    REQUIRE(game != nullptr);
    REQUIRE(standard != nullptr);
    const auto checkButton = [](QToolBar* toolbar, const QString& label, Qt::ToolButtonStyle style) {
        QAction* foundOrNull = nullptr;
        for (QAction* action : toolbar->actions())
        {
            if (action->iconText() == label)
            {
                foundOrNull = action;
            }
        }
        INFO(label.toStdString());
        REQUIRE(foundOrNull != nullptr);
        QToolButton* button = qobject_cast<QToolButton*>(toolbar->widgetForAction(foundOrNull));
        REQUIRE(button != nullptr);
        CHECK(foundOrNull->icon().isNull() == false);
        CHECK(button->toolButtonStyle() == style);
        // An icon without a label still says what it is, and what key does it.
        CHECK(foundOrNull->toolTip().isEmpty() == false);
    };
    QToolBar* session = window.findChild<QToolBar*>(QStringLiteral("sessionToolbar"));
    REQUIRE(session != nullptr);
    // Commands that start something or choose a destination carry their label...
#if defined(Q_OS_MACOS)
    // A project without a custom game plays its Starting World with the built-in player on macOS.
    const QString playLabel = QStringLiteral("Play");
#else
    const QString playLabel = QStringLiteral("Live Play");
#endif
    for (const QString& label : {playLabel, QStringLiteral("Stop")})
    {
        checkButton(game, label, Qt::ToolButtonTextBesideIcon);
    }
    checkButton(session, QStringLiteral("Reload Code"), Qt::ToolButtonTextBesideIcon);
    // Build Game is a split button whose menu lists Build and Launch and Debug, each with its icon.
    QToolButton* gameBuild = game->findChild<QToolButton*>(QStringLiteral("gameBuildButton"));
    REQUIRE(gameBuild != nullptr);
    CHECK(gameBuild->toolButtonStyle() == Qt::ToolButtonTextBesideIcon);
    REQUIRE(gameBuild->menu() != nullptr);
    for (const QAction* action : gameBuild->menu()->actions())
    {
        INFO(action->iconText().toStdString());
        CHECK((action->isSeparator() == true || action->icon().isNull() == false) == true);
    }
    for (const char* label : {"Open", "Save"})
    {
        checkButton(standard, QString::fromLatin1(label), Qt::ToolButtonTextBesideIcon);
    }
    // ...and the peers in a run of symmetric commands are icon-only.
    for (const char* label : {"Pause", "Resume"})
    {
        checkButton(game, QString::fromLatin1(label), Qt::ToolButtonIconOnly);
    }
    for (const char* label : {"Step", "Fast-forward"})
    {
        checkButton(session, QString::fromLatin1(label), Qt::ToolButtonIconOnly);
    }
    for (const char* label : {"Undo", "Redo"})
    {
        checkButton(standard, QString::fromLatin1(label), Qt::ToolButtonIconOnly);
    }
    QTreeWidget* tree = window.findChild<ProjectExplorer*>()->findChild<QTreeWidget*>();
    REQUIRE(tree != nullptr);
    int rowCount = 0;
    for (QTreeWidgetItemIterator iterator(tree); *iterator != nullptr; ++iterator)
    {
        CHECK((*iterator)->icon(0).isNull() == false);
        ++rowCount;
    }
    CHECK(rowCount > 0);
}

TEST_CASE("Graph tools follow the document unless pinned and session commands wait for Play",
          "[editor][layout][shell][toolbars]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    QToolBar* standard = window.findChild<QToolBar*>(QStringLiteral("standardToolbar"));
    QToolBar* game = window.findChild<QToolBar*>(QStringLiteral("gameToolbar"));
    QToolBar* strip = window.findChild<QToolBar*>(QStringLiteral("renderGraphToolbar"));
    QToolBar* session = window.findChild<QToolBar*>(QStringLiteral("sessionToolbar"));
    REQUIRE(standard != nullptr);
    REQUIRE(game != nullptr);
    REQUIRE(strip != nullptr);
    REQUIRE(session != nullptr);
    const auto labels = [](const QToolBar* toolbar) {
        QStringList names;
        for (const QAction* action : toolbar->actions())
        {
            names.append(action->isSeparator() ? QStringLiteral("|") : action->iconText());
        }
        return names;
    };
#if defined(Q_OS_MACOS)
    // A project without a custom game plays its Starting World with the built-in player on macOS.
    const QString playLabel = QStringLiteral("Play");
    const QString playHint = QStringLiteral("Starting World");
    const QString launchHint = QStringLiteral("wait for its window to open");
#else
    const QString playLabel = QStringLiteral("Live Play");
    const QString playHint = QStringLiteral("reload");
    const QString launchHint = QStringLiteral("own program");
#endif
    // History is its own group, after File.
    CHECK(labels(standard) == QStringList{QStringLiteral("Open"),
                                          QStringLiteral("Save"),
                                          QStringLiteral("|"),
                                          QStringLiteral("Undo"),
                                          QStringLiteral("Redo"),
                                          QStringLiteral("|"),
                                          QStringLiteral("Find Command")});
    QAction* findCommand = Action(window, QStringLiteral("tools.commandPalette"));
    QToolButton* search = qobject_cast<QToolButton*>(standard->widgetForAction(findCommand));
    REQUIRE(search != nullptr);
    search->click();
    Settle();
    CommandPalette* palette = window.findChild<CommandPalette*>();
    REQUIRE(palette != nullptr);
    QLineEdit* query = palette->findChild<QLineEdit*>(QStringLiteral("commandPaletteSearch"));
    REQUIRE(query != nullptr);
    query->setText(QStringLiteral("shader"));
    Settle();
    CHECK(palette->GetShownIndices().isEmpty() == false);
    Capture(*palette, QStringLiteral("command-search"));
    palette->reject();
    Settle();
    // The Play group comes first: Play, then Pause and Resume (one shows at a time) and Stop. The Build group
    // follows as one split button whose arrow lists the other ways to build and start the game. Every verb is
    // distinct: nothing else in the row is called Build or Run, and the render graph's build is Compile Shaders.
    QToolButton* gameBuild = game->findChild<QToolButton*>(QStringLiteral("gameBuildButton"));
    REQUIRE(gameBuild != nullptr);
    CHECK(labels(game) == QStringList{playLabel,
                                      QStringLiteral("Pause"),
                                      QStringLiteral("Resume"),
                                      QStringLiteral("Stop"),
                                      QStringLiteral("|"),
                                      QString()});
    CHECK(game->widgetForAction(game->actions().constLast()) == gameBuild);
    QAction* buildGame = Action(window, QStringLiteral("buildGameAction"));
    QAction* launch = Action(window, QStringLiteral("buildLaunchAction"));
    QAction* debug = Action(window, QStringLiteral("buildDebugAction"));
    CHECK(gameBuild->defaultAction() == buildGame);
    CHECK(gameBuild->text() == QStringLiteral("Build Game"));
    CHECK(gameBuild->popupMode() == QToolButton::MenuButtonPopup);
    REQUIRE(gameBuild->menu() != nullptr);
    const QList<QAction*> buildChoices = gameBuild->menu()->actions();
    CHECK(buildChoices.contains(buildGame) == true);
    CHECK(buildChoices.contains(launch) == true);
    CHECK(buildChoices.contains(debug) == true);
    CHECK(launch->iconText() == QStringLiteral("Launch"));
    CHECK(Action(window, QStringLiteral("renderGraph.build"))->iconText() == QStringLiteral("Compile Shaders"));
    // Play is the one command drawn in the accent, so it reads first; Stop and the rest keep the button text.
    const QSize iconSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE);
    const QAction* play = Action(window, QStringLiteral("play.start"));
    const QColor accent = QApplication::palette().color(QPalette::Active, QPalette::Link);
    const auto hasColour = [&iconSize](const QAction* action, const QColor& colour) {
        const QImage image = action->icon().pixmap(iconSize, QIcon::Normal).toImage();
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                if (qAlpha(image.pixel(x, y)) == OPAQUE_ICON_ALPHA && QColor::fromRgb(image.pixel(x, y)) == colour)
                {
                    return true;
                }
            }
        }
        return false;
    };
    CHECK(hasColour(play, accent) == true);
    CHECK(hasColour(Action(window, QStringLiteral("play.pause")), accent) == false);
    // Each says what it does, so the two ways of playing are told apart before either is tried.
    for (QAction* action : game->actions())
    {
        INFO(action->iconText().toStdString());
        CHECK((action->isSeparator() == true || game->widgetForAction(action) == gameBuild ||
               action->toolTip() != action->iconText()) == true);
    }
    for (const QAction* action : buildChoices)
    {
        INFO(action->iconText().toStdString());
        CHECK((action->isSeparator() == true || action->toolTip() != action->iconText()) == true);
    }
    // Outside a session Pause holds the place, disabled, and Resume is hidden; the row does not change when a
    // session starts or pauses.
    const QAction* pause = Action(window, QStringLiteral("play.pause"));
    const QAction* resume = Action(window, QStringLiteral("play.resume"));
    CHECK(pause->isVisible() == true);
    CHECK(pause->isEnabled() == false);
    CHECK(resume->isVisible() == false);
    CHECK(Action(window, QStringLiteral("play.start"))->toolTip().contains(playHint) == true);
    CHECK(Action(window, QStringLiteral("buildLaunchAction"))->toolTip().contains(launchHint) == true);
    // No game is running: the session group, and every command in it, is hidden. It is the last toolbar, so its
    // appearing moves nothing else.
    CHECK(session->isHidden() == true);
    CHECK(labels(session) ==
          QStringList{QStringLiteral("Step"), QStringLiteral("Fast-forward"), QStringLiteral("Reload Code")});
    for (const QAction* action : session->actions())
    {
        CHECK(action->isVisible() == false);
    }
    const QAction* fastForward = Action(window, QStringLiteral("playFastForward"));
    CHECK(fastForward->isVisible() == false);
    CHECK(fastForward->isEnabled() == false);
    CHECK(strip->isHidden() == true);
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(Well(window).OpenDocument(world) == true);
    Settle();
    const QPoint standardPosition = standard->pos();
    const QPoint gamePosition = game->pos();
    REQUIRE(Well(window).OpenDocument(renderer) == true);
    Settle();
    CHECK(standard->pos() == standardPosition);
    CHECK(game->pos() == gamePosition);
    CHECK(strip->isHidden() == false);
    // Every strip command carries an icon beside its label; Compile Shaders and Build & Preview are one split
    // button, and Live Preview is a checkable toggle of its own.
    QAction* validate = Action(window, QStringLiteral("renderGraph.validate"));
    QAction* build = Action(window, QStringLiteral("renderGraph.build"));
    QAction* buildPreview = Action(window, QStringLiteral("renderGraph.buildPreview"));
    QAction* livePreview = Action(window, QStringLiteral("renderGraph.livePreview"));
    QAction* cancelGraph = Action(window, QStringLiteral("renderGraph.cancel"));
    for (const QAction* action : {validate, build, buildPreview, livePreview, cancelGraph})
    {
        CHECK(action->icon().isNull() == false);
    }
    QToolButton* buildButton = strip->findChild<QToolButton*>(QStringLiteral("renderGraphBuildButton"));
    REQUIRE(buildButton != nullptr);
    CHECK(buildButton->defaultAction() == build);
    CHECK(buildButton->popupMode() == QToolButton::MenuButtonPopup);
    REQUIRE(buildButton->menu() != nullptr);
    CHECK(buildButton->menu()->actions() == QList<QAction*>{build, buildPreview});
    CHECK(strip->actions().contains(buildPreview) == false);
    CHECK(strip->widgetForAction(validate) != nullptr);
    CHECK(strip->actions().contains(livePreview) == true);
    CHECK(livePreview->isCheckable() == true);
    CHECK(qobject_cast<QToolButton*>(strip->widgetForAction(livePreview))->toolButtonStyle() ==
          Qt::ToolButtonTextBesideIcon);
    REQUIRE(Well(window).OpenDocument(world) == true);
    Settle();
    CHECK(strip->isHidden() == true);
    QAction* pin = Action(window, QStringLiteral("view.pinGraphToolbar"));
    pin->trigger();
    Settle();
    CHECK(strip->isHidden() == false);
    strip->hide();
    Settle();
    CHECK(strip->isHidden() == false);
    for (const QAction* action : window.menuBar()->actions())
    {
        if (action->menu() != nullptr && action->text().remove(QLatin1Char('&')) == QStringLiteral("View"))
        {
            for (const QAction* entry : action->menu()->actions())
            {
                if (entry->menu() != nullptr && entry->text().remove(QLatin1Char('&')) == QStringLiteral("Toolbars"))
                {
                    CHECK(entry->menu()->actions().contains(pin) == true);
                    CHECK(entry->menu()->actions().contains(strip->toggleViewAction()) == false);
                    CHECK(entry->menu()->actions().contains(session->toggleViewAction()) == false);
                    CHECK(entry->menu()->actions().contains(game->toggleViewAction()) == true);
                }
            }
        }
    }
}

TEST_CASE("The global toolbars keep every command whole and apart from 1280x720 to 2560x1440",
          "[editor][layout][shell][toolbars]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    REQUIRE(Well(window).OpenDocument(world) == true);
    Action(window, QStringLiteral("view.pinGraphToolbar"))->trigger();
    const QString screenshotDirectory = qEnvironmentVariable("LUDUS_SHELL_TOOLBAR_SCREENSHOT_DIRECTORY");
    for (const QSize& size : {QSize(WINDOW_WIDTH_HD, WINDOW_HEIGHT_HD),
                              QSize(WINDOW_WIDTH_WXGA_PLUS, WINDOW_HEIGHT_WXGA_PLUS),
                              QSize(WINDOW_WIDTH_FULL_HD, WINDOW_HEIGHT_FULL_HD),
                              QSize(WINDOW_WIDTH_QHD, WINDOW_HEIGHT_QHD)})
    {
        INFO("window " << size.width() << "x" << size.height());
        // Windows holds a resizable window within the desktop, which is smaller than these sizes on a CI runner.
        window.setFixedSize(size);
        Settle();
        REQUIRE(window.size() == size);
        if (screenshotDirectory.isEmpty() == false)
        {
            REQUIRE(QDir().mkpath(screenshotDirectory) == true);
            const QRect band(0, 0, window.width(), window.centralWidget()->geometry().top());
            CHECK(window.grab(band).save(
                      QDir(screenshotDirectory)
                          .filePath(QStringLiteral("shell-toolbars-%1x%2.png").arg(size.width()).arg(size.height()))) ==
                  true);
        }
        QString row = QStringLiteral("window is %1 wide;").arg(window.width());
        for (const QToolBar* toolbar : window.findChildren<QToolBar*>(Qt::FindDirectChildrenOnly))
        {
            if (toolbar->isVisible() == true)
            {
                row += QStringLiteral(" %1 at %2,%3 is %4 wide and wants %5;")
                           .arg(toolbar->objectName())
                           .arg(toolbar->x())
                           .arg(toolbar->y())
                           .arg(toolbar->width())
                           .arg(toolbar->sizeHint().width());
            }
        }
        INFO(row.toStdString());
        QList<QRect> placed;
        for (const char* name : {"standardToolbar", "gameToolbar", "renderGraphToolbar", "sessionToolbar"})
        {
            QToolBar* toolbar = window.findChild<QToolBar*>(QString::fromLatin1(name));
            REQUIRE(toolbar != nullptr);
            if (toolbar->isVisible() == false)
            {
                continue;
            }
            INFO(toolbar->objectName().toStdString());
            // Every command fits: none waits behind the toolbar's overflow chevron.
            const QToolButton* chevronOrNull =
                toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
            CHECK((chevronOrNull == nullptr || chevronOrNull->isVisible() == false) == true);
            for (QAction* action : toolbar->actions())
            {
                QWidget* widgetOrNull = action->isSeparator() == true ? nullptr : toolbar->widgetForAction(action);
                if (widgetOrNull == nullptr || widgetOrNull->isVisible() == false)
                {
                    continue;
                }
                INFO(action->iconText().toStdString());
                const QRect rect(widgetOrNull->mapTo(&window, QPoint()), widgetOrNull->size());
                CHECK(window.rect().contains(rect) == true);
                CHECK(widgetOrNull->width() >= widgetOrNull->sizeHint().width());
                for (const QRect& other : placed)
                {
                    CHECK(rect.intersects(other) == false);
                }
                placed.append(rect);
            }
        }
        CHECK(placed.isEmpty() == false);
    }
}

TEST_CASE("Routing opens ordinary text files as code tabs and package shaders through their render graph",
          "[editor][layout][shell][code-editor]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    const QString descriptor = WriteProject(directory);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    // A standalone script with no owning render-graph package.
    const QString script = QDir(root).filePath(QStringLiteral("scripts/door.luau"));
    WriteBytes(script, QByteArrayLiteral("local function Open() end\nreturn Open\n"));
    controller.OpenProject(descriptor);
    Settle();

    DocumentWell& well = Well(window);
    CodeEditorArea* codeArea = window.findChild<CodeEditorArea*>();
    REQUIRE(codeArea != nullptr);
    // The Code document needs a loaded project, like the other project documents.
    CHECK(well.IsDocumentAvailable(codeArea) == true);

    ProjectExplorer* explorer = window.findChild<ProjectExplorer*>();
    REQUIRE(explorer != nullptr);
    REQUIRE(explorer->ActivateItem(ProjectItemKind::Scripts, script) == true);
    Settle();
    // The script opened as a code tab in the Code document, not externally.
    CHECK(well.GetActiveDocumentOrNull() == codeArea);
    CHECK(codeArea->GetTabCount() == 1);
    REQUIRE(codeArea->GetActiveTabOrNull() != nullptr);
    CHECK(codeArea->GetActiveTabOrNull()->GetPath() == script);
    // A single-click open is a preview tab (CE01).
    CHECK(codeArea->GetActiveTabOrNull()->IsPreview() == true);

    // A package-owned shader opens in Code through the render graph that owns it:
    // its tab edits the package draft, named relative to the package root.
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    REQUIRE(renderer != nullptr);
    REQUIRE(explorer->ActivateItem(ProjectItemKind::Shader,
                                   QDir(root).filePath(QStringLiteral("renderer/main_shaders/geometry.slang"))) ==
            true);
    Settle();
    CHECK(well.GetActiveDocumentOrNull() == codeArea);
    REQUIRE(renderer->GetDocument().IsLoaded() == true);
    CHECK(renderer->IsGraphCodeActive() == true);
    REQUIRE(codeArea->GetActiveTabOrNull() != nullptr);
    CHECK(codeArea->GetActiveTabOrNull()->GetPath() == QStringLiteral("main_shaders/geometry.slang"));
}

TEST_CASE("A shader file without a render graph formats in the main editor",
          "[editor][shell][code-editor][format-selection]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    const QString descriptor = WriteProject(directory);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString shader = QDir(root).filePath(QStringLiteral("shaders/water.lusl"));
    WriteBytes(shader, QByteArrayLiteral("void F()\n{\na=1;\nb=2;\n}\n"));
    WriteBytes(QDir(root).filePath(QStringLiteral(".lusl-format")), QByteArrayLiteral("IndentWidth: 2\n"));
    controller.OpenProject(descriptor);
    Settle();
    CodeEditorArea* codeArea = window.findChild<CodeEditorArea*>();
    REQUIRE(codeArea != nullptr);
    REQUIRE(codeArea->OpenFile(shader, false) == true);
    Settle();
    CodeDocumentTab* tab = codeArea->GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CodeEditor& editor = tab->GetEditor();
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("b=2"))));
    editor.setTextCursor(cursor);
    QAction* format = editor.findChild<QAction*>(QStringLiteral("codeEditorFormatSelection"));
    REQUIRE(format != nullptr);
    REQUIRE(format->isEnabled() == true);
    format->trigger();
    CHECK(editor.toPlainText() == QStringLiteral("void F()\n{\na=1;\n  b = 2;\n}\n"));
    CHECK(window.statusBar()->currentMessage().contains(QStringLiteral("Statement formatted")) == true);
    editor.Undo();
    CHECK(editor.toPlainText() == QStringLiteral("void F()\n{\na=1;\nb=2;\n}\n"));
}

TEST_CASE("Save saves the active code tab", "[editor][shell][code-editor]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    const QString descriptor = WriteProject(directory);
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString script = QDir(root).filePath(QStringLiteral("scripts/door.luau"));
    WriteBytes(script, QByteArrayLiteral("return 1\n"));
    controller.OpenProject(descriptor);
    Settle();

    ProjectExplorer* explorer = window.findChild<ProjectExplorer*>();
    REQUIRE(explorer != nullptr);
    REQUIRE(explorer->ActivateItem(ProjectItemKind::Scripts, script) == true);
    Settle();
    CodeEditorArea* codeArea = window.findChild<CodeEditorArea*>();
    REQUIRE(codeArea != nullptr);
    CodeDocumentTab* tab = codeArea->GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    tab->GetEditor().setFocus();
    QTest::keyClick(&tab->GetEditor(), Qt::Key_X);
    Settle();
    REQUIRE(tab->IsDirty() == true);

    QAction* save = Action(window, QStringLiteral("document.save"));
    CHECK(save->text() == QStringLiteral("&Save File"));
    REQUIRE(save->isEnabled() == true);
    save->trigger();
    Settle();
    CHECK(tab->IsDirty() == false);
    CHECK(ReadBytes(script) == QByteArrayLiteral("xreturn 1\n"));
}

TEST_CASE("The viewport's World features link opens the Error List on that warning", "[editor][shell][world-features]")
{
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.show();
    Settle();
    ErrorList* list = window.findChild<ErrorList*>();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    QDockWidget* dock = Dock(window, QStringLiteral("errorListDock"));
    REQUIRE(list != nullptr);
    REQUIRE(renderer != nullptr);
    REQUIRE(dock != nullptr);
    ErrorListEntry error;
    error.Severity = ErrorListSeverity::Error;
    error.Producer = ErrorListProducer::Build;
    error.Code = QStringLiteral("BuildError");
    error.Description = QStringLiteral("main.cpp:1: error: broken");
    list->ReplaceEntries(ErrorListProducer::Build, {error});
    list->ReplaceEntries(
        ErrorListProducer::RenderPreview,
        MakeRenderGraphFeatureWarningEntries(QStringLiteral("World features not rendered: Aerial perspective."),
                                             QStringLiteral("main.lurender.json")));
    dock->hide();
    renderer->RequestErrorListEntry(QString::fromLatin1(ludus::graphics::renderer::WORLD_FEATURE_WARNING_CODE));
    Settle();
    CHECK(dock->isVisible() == true);
    QTableWidget* table = list->findChild<QTableWidget*>();
    REQUIRE(table != nullptr);
    const QModelIndexList rows = table->selectionModel()->selectedRows();
    REQUIRE(rows.size() == 1);
    // The warning, not the first error, is the selected row.
    const int entry = table->item(rows.first().row(), 0)->data(Qt::UserRole).toInt();
    CHECK(list->GetEntries().at(entry).Code ==
          QString::fromLatin1(ludus::graphics::renderer::WORLD_FEATURE_WARNING_CODE));
}

TEST_CASE("Help opens Report a Problem before a project is loaded", "[editor][shell][problem-report]")
{
    EditorController controller({});
    MainWindow window(&controller);
    QAction* actionOrNull = window.findChild<QAction*>(QStringLiteral("help.reportProblem"));
    REQUIRE(actionOrNull != nullptr);
    REQUIRE(actionOrNull->isEnabled());
    bool wasOpened = false;
    QTimer::singleShot(0, &window, [&]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            wasOpened = dialogOrNull->objectName() == QStringLiteral("problemReportDialog");
            dialogOrNull->reject();
        }
    });
    actionOrNull->trigger();
    CHECK(wasOpened);
}

namespace
{
/// The World viewport's share of a window at a common logical size, in percent, under the default layout.
struct ViewportShareSample final
{
    QSize WindowSize;
    int32 MinimumPercent;
    bool IsResourcesOpen;
};
constexpr int32 PERCENT = 100;
// Measured on the offscreen Fusion style, before (Project Explorer docked left) and after the viewport-first default:
// 1280 x 720 30.6% -> 43.2%, 1440 x 900 32.4% -> 49.8%, 1920 x 1080 34.2% -> 56.1%, 2560 x 1440 41.9% -> 52.9% with
// the project resources open. The minimums leave room for other platform styles' toolbar and tab heights.
constexpr int32 SMALL_WINDOW_VIEWPORT_PERCENT = 40;
constexpr int32 MEDIUM_WINDOW_VIEWPORT_PERCENT = 45;
constexpr int32 LARGE_WINDOW_VIEWPORT_PERCENT = 50;
/// Width the restored Project Explorer had in the earlier arrangement; restoring may round it by a few pixels.
constexpr int32 SAVED_EXPLORER_WIDTH = 300;
constexpr int32 RESTORED_WIDTH_TOLERANCE = 8;

/// A shell hosted in a plain widget, so a runner's small display does not clamp the requested logical size.
struct HostedShell final
{
    QTemporaryDir Directory;
    QTemporaryDir Settings;
    QWidget Host;
    EditorController Controller{ToolingPaths{}, nullptr, QDir(Settings.path()).filePath(QStringLiteral("recent.json"))};
    MainWindow Window{&Controller, nullptr, QDir(Settings.path()).filePath(QStringLiteral("workspace.json"))};
};
} // namespace

TEST_CASE("The default layout gives the World viewport most of the window at common sizes",
          "[editor][layout][shell][world]")
{
    const QList<ViewportShareSample> samples{
        {QSize(1280, 720), SMALL_WINDOW_VIEWPORT_PERCENT, false},
        {QSize(1440, 900), MEDIUM_WINDOW_VIEWPORT_PERCENT, false},
        {QSize(1920, 1080), LARGE_WINDOW_VIEWPORT_PERCENT, false},
        {QSize(2560, 1440), LARGE_WINDOW_VIEWPORT_PERCENT, true},
    };
    for (const ViewportShareSample& sample : samples)
    {
        INFO("window " << sample.WindowSize.width() << "x" << sample.WindowSize.height());
        HostedShell shell;
        MainWindow& window = shell.Window;
        window.setParent(&shell.Host, Qt::Widget);
        shell.Host.show();
        window.resize(sample.WindowSize);
        window.show();
        shell.Controller.OpenProject(WriteProject(shell.Directory));
        REQUIRE(shell.Controller.State().Document == DocumentState::ProjectLoaded);
        Settle();
        Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
        Settle();
        REQUIRE(window.size() == sample.WindowSize);
        WorldWorkspace* world = window.findChild<WorldWorkspace*>();
        REQUIRE(world != nullptr);
        const QString root = QFileInfo(shell.Directory.path()).canonicalFilePath();
        REQUIRE(world->Create(root + QStringLiteral("/share.world.json")) == true);
        REQUIRE(Well(window).OpenDocument(world) == true);
        Settle();
        QWidget* viewport = world->findChild<QWidget*>(QStringLiteral("worldViewport"));
        REQUIRE(viewport != nullptr);
        REQUIRE(viewport->isVisible() == true);
        const ludus::foundation::int64 viewportArea =
            static_cast<ludus::foundation::int64>(viewport->width()) * viewport->height();
        const ludus::foundation::int64 windowArea =
            static_cast<ludus::foundation::int64>(window.width()) * window.height();
        INFO("viewport " << viewport->width() << "x" << viewport->height() << ", "
                         << viewportArea * PERCENT / windowArea << "%");
        CHECK(viewportArea * PERCENT >= windowArea * sample.MinimumPercent);
        // Nothing docks beside the World's own hierarchy, so the viewport starts right after it.
        for (const QString& name : GetToolWindows())
        {
            INFO(name.toStdString());
            CHECK(window.dockWidgetArea(Dock(window, name)) != Qt::LeftDockWidgetArea);
        }
        // Only a tall window opens the project resources under the documents; the command says whether they show.
        CHECK(Dock(window, QStringLiteral("projectExplorerDock"))->isHidden() == (sample.IsResourcesOpen == false));
        CHECK(Action(window, QStringLiteral("view.bottomPanel"))->isChecked() == sample.IsResourcesOpen);
        Capture(window, QStringLiteral("viewport-share-%1").arg(sample.WindowSize.width()));
    }
}

TEST_CASE("A saved layout is restored as the user left it rather than replaced by the new default",
          "[editor][layout][shell]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    const QString preferences = QDir(settings.path()).filePath(QStringLiteral("workspace.json"));
    const QString descriptor = WriteProject(directory);
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        // The arrangement an earlier editor saved: Project Explorer, with Content, in a column on the left.
        QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
        QDockWidget* content = Dock(window, QStringLiteral("contentDock"));
        window.addDockWidget(Qt::LeftDockWidgetArea, explorer);
        window.tabifyDockWidget(explorer, content);
        explorer->show();
        content->show();
        explorer->raise();
        window.resizeDocks({explorer}, {SAVED_EXPLORER_WIDTH}, Qt::Horizontal);
        Settle();
        CloseWindow(window);
    }
    const QByteArray saved = ReadBytes(preferences);
    {
        EditorController controller(ToolingPaths{},
                                    nullptr,
                                    QDir(settings.path()).filePath(QStringLiteral("recent.json")));
        MainWindow window(&controller, nullptr, preferences);
        window.show();
        controller.OpenProject(descriptor);
        Settle();
        QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
        CHECK(window.dockWidgetArea(explorer) == Qt::LeftDockWidgetArea);
        CHECK(explorer->isHidden() == false);
        CHECK(qAbs(explorer->width() - SAVED_EXPLORER_WIDTH) <= RESTORED_WIDTH_TOLERANCE);
        CHECK(window.tabifiedDockWidgets(explorer).contains(Dock(window, QStringLiteral("contentDock"))) == true);
        // Opening the editor neither rewrites nor discards the saved layout.
        CHECK(ReadBytes(preferences) == saved);
        // Reset Window Layout is the explicit way to take the viewport-first default.
        Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
        Settle();
        CHECK(window.dockWidgetArea(explorer) == Qt::BottomDockWidgetArea);
        CloseWindow(window);
    }
}

TEST_CASE("View Bottom Panel collapses the bottom tool windows and brings back the same tabs",
          "[editor][layout][shell]")
{
    QTemporaryDir directory;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, QDir(settings.path()).filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("workspace.json")));
    window.resize(1600, 1100);
    window.show();
    controller.OpenProject(WriteProject(directory));
    Settle();
    Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
    Settle();
    QAction* toggle = Action(window, QStringLiteral("view.bottomPanel"));
    CHECK(toggle->isCheckable() == true);
    CHECK(toggle->shortcut() == QKeySequence(QStringLiteral("Ctrl+J")));
    // The same command sits in the status bar, so the collapsed panel is one click away.
    QToolButton* button = window.findChild<QToolButton*>(QStringLiteral("bottomPanelToggle"));
    REQUIRE(button != nullptr);
    CHECK(button->defaultAction() == toggle);
    CHECK(button->isVisible() == true);
    QDockWidget* explorer = Dock(window, QStringLiteral("projectExplorerDock"));
    QDockWidget* content = Dock(window, QStringLiteral("contentDock"));
    QDockWidget* output = Dock(window, QStringLiteral("outputDock"));
    QDockWidget* properties = Dock(window, QStringLiteral("propertiesDock"));
    // This window is not tall enough to start with the bottom group open.
    CHECK(explorer->isHidden() == true);
    CHECK(toggle->isChecked() == false);

    // Nothing was collapsed by the command, so it opens the project resources with Project Explorer in front.
    toggle->trigger();
    Settle();
    CHECK(explorer->isHidden() == false);
    CHECK(content->isHidden() == false);
    CHECK(explorer->visibleRegion().isEmpty() == false);
    CHECK(toggle->isChecked() == true);

    // Output joins the group and Content is in front when the panel collapses.
    Action(window, QStringLiteral("view.output"))->trigger();
    content->raise();
    Settle();
    toggle->trigger();
    Settle();
    for (const QString& name : GetToolWindows())
    {
        INFO(name.toStdString());
        if (window.dockWidgetArea(Dock(window, name)) == Qt::BottomDockWidgetArea)
        {
            CHECK(Dock(window, name)->isHidden() == true);
        }
    }
    CHECK(properties->isHidden() == false);
    CHECK(toggle->isChecked() == false);

    // Opening it again brings back the same tabs, with the same one in front.
    toggle->trigger();
    Settle();
    for (QDockWidget* dock : {explorer, content, output})
    {
        INFO(dock->objectName().toStdString());
        CHECK(dock->isHidden() == false);
    }
    CHECK(content->visibleRegion().isEmpty() == false);
    CHECK(toggle->isChecked() == true);

    // Closing the bottom tool windows from their title bars unchecks the command too.
    for (QDockWidget* dock : {explorer, content, output, Dock(window, QStringLiteral("renderPreviewDock"))})
    {
        dock->close();
    }
    Settle();
    CHECK(toggle->isChecked() == false);
    // A floating tool window is not part of the bottom panel.
    output->setFloating(true);
    output->show();
    Settle();
    CHECK(toggle->isChecked() == false);
}

TEST_CASE("The World lists sit in their own tool window under Properties and leave the hierarchy to the entities",
          "[editor][layout][shell][world]")
{
    HostedShell shell;
    MainWindow& window = shell.Window;
    window.setParent(&shell.Host, Qt::Widget);
    shell.Host.show();
    window.resize(1920, 1080);
    window.show();
    shell.Controller.OpenProject(WriteProject(shell.Directory));
    Settle();
    Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
    Settle();
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    REQUIRE(world != nullptr);
    const QString root = QFileInfo(shell.Directory.path()).canonicalFilePath();
    REQUIRE(world->Create(root + QStringLiteral("/lists.world.json")) == true);
    REQUIRE(Well(window).OpenDocument(world) == true);
    Settle();
    QDockWidget* lists = Dock(window, QStringLiteral("worldListsDock"));
    QDockWidget* properties = Dock(window, QStringLiteral("propertiesDock"));
    QTabWidget* tabs = window.findChild<QTabWidget*>(QStringLiteral("worldSidebarLists"));
    REQUIRE(tabs != nullptr);
    CHECK(lists->isAncestorOf(tabs) == true);
    CHECK(lists->isHidden() == false);
    CHECK(lists->isFloating() == false);
    CHECK(window.dockWidgetArea(lists) == Qt::RightDockWidgetArea);
    CHECK(window.tabifiedDockWidgets(properties).contains(lists) == false);
    // Under Properties, sharing the right column's width.
    CHECK(lists->geometry().top() >= properties->geometry().bottom());
    CHECK(qAbs(lists->width() - properties->width()) <= RESTORED_WIDTH_TOLERANCE);
    // The hierarchy column holds the entity list alone, for its whole height.
    QWidget* hierarchy = world->findChild<QWidget*>(QStringLiteral("worldHierarchy"));
    QTreeWidget* entities = world->findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    REQUIRE(hierarchy != nullptr);
    REQUIRE(entities != nullptr);
    CHECK(hierarchy->isAncestorOf(tabs) == false);
    const QRect entitiesInHierarchy(entities->mapTo(hierarchy, QPoint(0, 0)), entities->size());
    INFO("entities bottom " << entitiesInHierarchy.bottom() << ", hierarchy height " << hierarchy->height());
    CHECK(hierarchy->height() - entitiesInHierarchy.bottom() <= design::SPACING_LARGE * 2);
    // The Window menu lists the tool window, and Reset Window Layout brings it back under Properties.
    QMenu* menu = window.findChild<QMenu*>(QStringLiteral("windowMenu"));
    REQUIRE(menu != nullptr);
    CHECK(menu->actions().contains(lists->toggleViewAction()) == true);
    lists->setFloating(true);
    Settle();
    Action(window, QStringLiteral("resetWorkspaceLayout"))->trigger();
    Settle();
    CHECK(lists->isFloating() == false);
    CHECK(window.dockWidgetArea(lists) == Qt::RightDockWidgetArea);
    CHECK(lists->geometry().top() >= properties->geometry().bottom());
    // "Show in Materials" brings the lists forward when they were closed.
    lists->hide();
    Settle();
    QToolButton* reveal = world->findChild<QToolButton*>(QStringLiteral("worldRevealMaterial"));
    if (reveal != nullptr && reveal->isVisible() == true)
    {
        reveal->click();
        Settle();
        CHECK(lists->isHidden() == false);
    }
}
