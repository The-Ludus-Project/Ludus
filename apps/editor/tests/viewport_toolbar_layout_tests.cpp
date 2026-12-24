#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/editor_style.h"
#include "internal/orientation_widget.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_debug_text.h"
#include "internal/viewport_overlay_layout.h"
#include "internal/world_graph_view.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/logging/debug_text.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QMenu>
#include <QObject>
#include <QPixmap>
#include <QRect>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

constexpr int32 VIEWPORT_HEIGHT = 480;
constexpr int32 SETTLE_MILLISECONDS = 50;
/// From a World document in a 2560x1440 window, through one in a 1920x1080 window, down to one squeezed beside
/// docked panels.
constexpr int32 WIDEST_WIDTH = 2400;
constexpr int32 WIDE_WIDTH = 1800;
constexpr int32 ROOMY_WIDTH = 1400;
constexpr int32 MEDIUM_WIDTH = 900;
constexpr int32 COMPACT_WIDTH = 640;
constexpr int32 NARROW_WIDTH = 420;
constexpr int32 NARROWEST_WIDTH = 300;
/// From the left edge of a menu row to a point just inside its state box, where the box is filled and the tick is not:
/// the row's padding, the box's edge and two more pixels.
constexpr int32 STATE_BOX_EDGE = 1;
constexpr int32 STATE_BOX_INSET = 2;
constexpr int32 STATE_BOX_SAMPLE_OFFSET = design::SPACING_SMALL + STATE_BOX_EDGE + STATE_BOX_INSET;
/// Columns at the menu's right edge, and rows at a row's top and bottom, that may hold its frame, not an item.
constexpr int32 MENU_FRAME_MARGIN = 3;
constexpr int32 WIDTHS[] =
    {WIDEST_WIDTH, WIDE_WIDTH, ROOMY_WIDTH, MEDIUM_WIDTH, COMPACT_WIDTH, NARROW_WIDTH, NARROWEST_WIDTH};

/// Rectangle of @p control in toolbar coordinates.
QRect GetToolbarRect(const QToolBar& toolbar, const QWidget& control)
{
    return QRect(control.mapTo(&toolbar, QPoint()), control.size());
}

/// Controls a reader sees on the toolbar row: buttons and combo boxes, including those inside a
/// grouped container, skipping anything hidden or moved behind the overflow chevron.
QList<QWidget*> GetShownControls(const QToolBar& toolbar)
{
    QList<QWidget*> controls;
    for (QAction* action : toolbar.actions())
    {
        QWidget* widgetOrNull = action->isSeparator() == true ? nullptr : toolbar.widgetForAction(action);
        if (widgetOrNull == nullptr || widgetOrNull->isVisible() == false)
        {
            continue;
        }
        if (qobject_cast<QComboBox*>(widgetOrNull) != nullptr ||
            qobject_cast<QAbstractButton*>(widgetOrNull) != nullptr)
        {
            controls.append(widgetOrNull);
            continue;
        }
        for (QWidget* child : widgetOrNull->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
        {
            if (child->isVisible() == true)
            {
                controls.append(child);
            }
        }
    }
    return controls;
}

/// Every control on the row sits inside the toolbar, shows a non-empty label at its full width,
/// and none overlaps another.
void CheckToolbarRow(const QToolBar& toolbar)
{
    const QList<QWidget*> controls = GetShownControls(toolbar);
    CHECK(controls.isEmpty() == false);
    for (int32 i = 0; i < controls.size(); ++i)
    {
        const QWidget& control = *controls[i];
        INFO(control.objectName().toStdString());
        const QRect rect = GetToolbarRect(toolbar, control);
        CHECK(toolbar.rect().contains(rect) == true);
        if (const QComboBox* comboBox = qobject_cast<const QComboBox*>(&control); comboBox != nullptr)
        {
            INFO(comboBox->currentText().toStdString());
            CHECK(comboBox->currentText().isEmpty() == false);
            CHECK(control.width() >= ComputeComboBoxWidth(*comboBox, comboBox->currentText()));
        }
        else if (const QAbstractButton* button = qobject_cast<const QAbstractButton*>(&control); button != nullptr)
        {
            INFO(button->text().toStdString());
            CHECK((button->text().isEmpty() == false || button->icon().isNull() == false));
            CHECK(control.width() >= control.sizeHint().width());
        }
        for (int32 j = i + 1; j < controls.size(); ++j)
        {
            INFO("overlaps " << controls[j]->objectName().toStdString());
            CHECK(rect.intersects(GetToolbarRect(toolbar, *controls[j])) == false);
        }
    }
}

bool IsOnRow(const QToolBar& toolbar, const char* objectName)
{
    const QWidget* controlOrNull = toolbar.findChild<QWidget*>(QString::fromLatin1(objectName));
    return controlOrNull != nullptr && controlOrNull->isVisible() == true &&
           toolbar.rect().contains(GetToolbarRect(toolbar, *controlOrNull)) == true;
}

/// Labels of @p menu in order, with a section heading in brackets and a separator as "|".
QStringList GetMenuLabels(const QMenu& menu)
{
    QStringList labels;
    for (const QAction* action : menu.actions())
    {
        if (action->isSeparator() == true)
        {
            labels.append(action->text().isEmpty() == true ? QStringLiteral("|")
                                                           : QStringLiteral("[%1]").arg(action->text()));
            continue;
        }
        labels.append(action->text());
    }
    return labels;
}
} // namespace

TEST_CASE("Viewport toolbar keeps every label whole and apart at every width", "[editor][viewport][toolbar][layout]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.ShowObjectTools();
    viewport.SetTerrainActions();
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.SetProject(project.path(), 1);
    // A selected terrain shows its editing command on the row, as in the default World.
    viewport.GetEditTerrainAction().setVisible(true);
    viewport.resize(ROOMY_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    QToolBar* toolbar = viewport.findChild<QToolBar*>(QStringLiteral("viewportControls"));
    REQUIRE(toolbar != nullptr);
    if (viewport.findChild<QComboBox*>(QStringLiteral("worldGraphTargets")) == nullptr)
    {
        SKIP("This build has no native project graph preview");
    }
    QAction* exposure = viewport.findChild<QAction*>(QStringLiteral("viewportExposureAction"));
    QAction* workLight = viewport.findChild<QAction*>(QStringLiteral("viewportWorkLightAction"));
    QAction* rendering = viewport.findChild<QAction*>(QStringLiteral("viewportRenderingAction"));
    REQUIRE(exposure != nullptr);
    REQUIRE(workLight != nullptr);
    REQUIRE(rendering != nullptr);
    // Exposure and Work Light are rendering settings: they live in the Rendering menu, not on the row.
    CHECK(toolbar->actions().contains(exposure) == false);
    CHECK(toolbar->actions().contains(workLight) == false);
    CHECK(toolbar->actions().contains(rendering) == true);
    CHECK(workLight->isChecked() == false);
    const QString screenshotDirectory = qEnvironmentVariable("LUDUS_VIEWPORT_TOOLBAR_SCREENSHOT_DIRECTORY");
    for (const int32 width : WIDTHS)
    {
        INFO("width " << width);
        viewport.resize(width, VIEWPORT_HEIGHT);
        QTest::qWait(SETTLE_MILLISECONDS);
        if (screenshotDirectory.isEmpty() == false)
        {
            REQUIRE(QDir().mkpath(screenshotDirectory) == true);
            const QRect band(0, 0, width, toolbar->geometry().bottom() + 1);
            CHECK(viewport.grab(band).save(
                      QDir(screenshotDirectory).filePath(QStringLiteral("toolbar-%1.png").arg(width))) == true);
        }
        CheckToolbarRow(*toolbar);
        if (width == NARROW_WIDTH)
        {
            // The chevron opens a menu of the commands that did not fit, so none becomes unreachable.
            QToolButton* chevron = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
            REQUIRE(chevron != nullptr);
            QMenu* menu = chevron->menu();
            REQUIRE(menu != nullptr);
            const QSignalSpy menuShown(menu, &QMenu::aboutToShow);
            QStringList overflowTexts;
            QTimer closeMenu;
            closeMenu.setSingleShot(true);
            QObject::connect(&closeMenu, &QTimer::timeout, menu, [menu, &overflowTexts, &screenshotDirectory, width]() {
                for (const QAction* action : menu->actions())
                {
                    overflowTexts.append(action->text());
                }
                if (screenshotDirectory.isEmpty() == false)
                {
                    const QString path =
                        QDir(screenshotDirectory).filePath(QStringLiteral("toolbar-%1-overflow-open.png").arg(width));
                    CHECK(menu->grab().save(path) == true);
                }
                menu->close();
            });
            closeMenu.start(SETTLE_MILLISECONDS);
            chevron->showMenu();
            REQUIRE(menuShown.size() == 1);
            INFO(overflowTexts.join(QStringLiteral(", ")).toStdString());
            for (QAction* action : toolbar->actions())
            {
                const QWidget* widgetOrNull = toolbar->widgetForAction(action);
                if (action->isSeparator() == false && action->isVisible() == true && widgetOrNull != nullptr &&
                    qobject_cast<const QToolButton*>(widgetOrNull) != nullptr && widgetOrNull->isVisible() == false)
                {
                    INFO(action->text().toStdString());
                    CHECK(overflowTexts.contains(action->text()) == true);
                }
            }
            CHECK(overflowTexts.contains(QStringLiteral("Navigation help")) == true);
            CHECK(overflowTexts.contains(QStringLiteral("Rendering")) == true);
        }
        if (width >= ROOMY_WIDTH)
        {
            // With room to spare, the editing controls are all one click away: what the viewport shows, its size,
            // projection and view menu, the object tool, framing and the rendering settings.
            for (const char* name : {"worldGraphTargets",
                                     "viewportSize",
                                     "viewportView",
                                     "viewportObjectTool",
                                     "viewportFrameAll",
                                     "viewportRendering"})
            {
                INFO(name);
                CHECK(IsOnRow(*toolbar, name) == true);
            }
            const QToolButton* chevronOrNull =
                toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
            CHECK((chevronOrNull == nullptr || chevronOrNull->isVisible() == false) == true);
        }
        // The choice of what the viewport shows stays on the row longest.
        CHECK(IsOnRow(*toolbar, "worldGraphTargets") == true);
    }
    // Narrowest: help and diagnostics wait behind the chevron so the output choice and size stay readable.
    const QToolButton* chevron = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
    REQUIRE(chevron != nullptr);
    CHECK(chevron->isVisible() == true);
    CHECK(IsOnRow(*toolbar, "viewportNavigationHint") == false);
    CHECK(IsOnRow(*toolbar, "viewportSize") == true);
    // The configuration menu appears only when there is a choice to make, and explains itself.
    const QComboBox* configurations = viewport.findChild<QComboBox*>(QStringLiteral("worldGraphConfigurations"));
    REQUIRE(configurations != nullptr);
    CHECK(configurations->isVisibleTo(&viewport) == (configurations->count() > 1));
    CHECK(configurations->toolTip().isEmpty() == false);
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("Debug text visibility is independent of Stats and shader status", "[editor][viewport][debug-text]")
{
    RenderPreview preview;
    PreviewViewport viewport(&preview, static_cast<QWidget*>(nullptr), false);
    QAction* showOrNull = viewport.findChild<QAction*>(QStringLiteral("viewportShowDebugText"));
    REQUIRE(showOrNull != nullptr);
    REQUIRE(showOrNull->isChecked());
    const QString status = viewport.GetShaderStatusText();
    ViewportDebugText& display = viewport.GetDebugText();
    display.Begin({ .Session = 1, .View = 1 });
    ludus::foundation::logging::DebugTextSink producer;
    REQUIRE(producer.Print("Door opened"));
    REQUIRE(producer.Watch("door", "Door", { .Number = 1 }, "m"));
    for (const ludus::foundation::logging::DebugUpdate& update : producer.GetUpdates())
    {
        display.Accept(update);
    }
    showOrNull->trigger();
    CHECK(display.HasPendingRefresh() == false);
    showOrNull->trigger();
    CHECK(display.GetProject().contains(QStringLiteral("Door: 1 m")));
    CHECK(display.GetEvents() == QStringLiteral("Door opened"));
    CHECK(preview.IsStatisticsVisible() == false);
    CHECK(viewport.GetStatisticsText().isEmpty());
    CHECK(viewport.GetShaderStatusText() == status);
    CHECK(preview.HasGpuProfilingPending() == false);
    CHECK(preview.GetStatistics().CpuMilliseconds.GetCount() == 0);
    display.End();
    CHECK(display.HasPendingRefresh() == false);
}
#endif

TEST_CASE("The Rendering menu gathers the renderer settings and trials with their ticks",
          "[editor][viewport][toolbar][layout]")
{
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    QToolButton* button = viewport.findChild<QToolButton*>(QStringLiteral("viewportRendering"));
    QMenu* menu = viewport.findChild<QMenu*>(QStringLiteral("viewportRenderingMenu"));
    QAction* forceRaster = viewport.findChild<QAction*>(QStringLiteral("viewportForceRasterAction"));
    REQUIRE(button != nullptr);
    REQUIRE(menu != nullptr);
    REQUIRE(forceRaster != nullptr);
    QAction* rendering = viewport.findChild<QAction*>(QStringLiteral("viewportRenderingAction"));
    REQUIRE(rendering != nullptr);
    // A labelled drop-down: it reads as a menu of settings, not as one switch.
    CHECK(button->text() == QStringLiteral("Rendering"));
    CHECK(button->popupMode() == QToolButton::InstantPopup);
    // The menu hangs off the command; the toolbar button opens it on click.
    CHECK(rendering->menu() == menu);
    CHECK(menu->property(MENU_STATE_COLUMN_PROPERTY).toBool() == true);
    CHECK(menu->toolTipsVisible() == true);
    // Without a project graph the menu holds the renderer fallback alone.
    CHECK(menu->actions().contains(forceRaster) == true);
    viewport.UseProjectGraph(workspace);
    if (viewport.findChild<QAction*>(QStringLiteral("viewportClearGlassAction")) == nullptr)
    {
        SKIP("This build has no native project graph preview");
    }
    QStringList labels{QStringLiteral("Exposure"),
                       QStringLiteral("Work Light"),
                       QStringLiteral("[Trial features]"),
                       QStringLiteral("Screen-space GI (trial)"),
                       QStringLiteral("DDGI (trial)"),
                       QStringLiteral("Glass refraction (trial)"),
                       QStringLiteral("|"),
                       QStringLiteral("Force raster (local diagnostic)")};
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The RG4b recording switches follow the renderer fallback.
    labels << QStringLiteral("Ordered graph") << QStringLiteral("Merge passes") << QStringLiteral("Debug text")
           << QStringLiteral("World Graph");
#endif
    CHECK(GetMenuLabels(*menu) == labels);
    // Every switch keeps its own tooltip, so a hovered row says what it does as its old button did.
    for (const QAction* action : menu->actions())
    {
        if (action->isSeparator() == false)
        {
            INFO(action->text().toStdString());
            CHECK(action->toolTip().isEmpty() == false);
            CHECK(action->toolTip() != action->text());
        }
    }
    // The tick follows the preview, and the Rendering tooltip names what is on, since the switches are off the row.
    CHECK(forceRaster->isChecked() == false);
    CHECK(button->toolTip().contains(QStringLiteral("On:")) == false);
    source.SetForceRaster(true);
    CHECK(forceRaster->isChecked() == true);
    CHECK(button->toolTip().contains(QStringLiteral("On: Force raster")) == true);
    QAction* workLight = viewport.findChild<QAction*>(QStringLiteral("viewportWorkLightAction"));
    REQUIRE(workLight != nullptr);
    if (workLight->isEnabled() == true)
    {
        workLight->trigger();
        CHECK(workLight->isChecked() == true);
        CHECK(button->toolTip().contains(QStringLiteral("Work Light")) == true);
    }
    source.SetForceRaster(false);
    CHECK(forceRaster->isChecked() == false);
    // The base tooltip names Force raster too, so check the "On:" summary instead.
    CHECK(button->toolTip().contains(QStringLiteral("On:")) == false);
}

TEST_CASE("The World viewport switches between geometric RGB and single-wavelength wave transport",
          "[editor][render-graph][wave-ray-tracing]")
{
#if defined(Q_OS_WIN)
    SKIP("The comparison graph requires Metal or Vulkan and the Windows picker targets DXIL.");
#endif
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({QStringLiteral(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QComboBox* choicesOrNull = viewport.findChild<QComboBox*>(QStringLiteral("worldGraphConfigurations"));
    if (choicesOrNull == nullptr)
    {
        SKIP("This build has no native project graph preview");
    }
    constexpr int32 CREATE_TIMEOUT_MILLISECONDS = 60000;
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    CHECK(choicesOrNull->accessibleName() == QStringLiteral("Render graph configuration"));
    REQUIRE(workspace.CreateGraph(QStringLiteral("Transport"), QStringLiteral("wave-ray-tracing")) == true);
    REQUIRE(finished.wait(CREATE_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(workspace.GetStatusText().startsWith(QStringLiteral("Created ")) == true);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString root = document.GetRootGraph();
    const QString rootPath = QDir(document.GetPackageRoot()).filePath(root);
    QByteArray graph = document.GetSaved(root);
    graph.replace(R"("GeometricRgb")", R"("StudioLighting")");
    graph.replace(R"("SingleWavelengthWave")", R"("DiffractedLighting")");
    QFile sourceFile(rootPath);
    REQUIRE(sourceFile.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(sourceFile.write(graph) == graph.size());
    sourceFile.close();
    REQUIRE(workspace.ReloadSourcesFromDisk() == true);
    QComboBox& choices = *choicesOrNull;
    REQUIRE(choices.accessibleName() == QStringLiteral("Render mode"));
    CHECK(choices.count() == 2);
    CHECK(choices.currentText() == QStringLiteral("RGB"));
    const int32 wave = choices.findText(QStringLiteral("Wave"));
    REQUIRE(wave >= 0);
    choices.setCurrentIndex(wave);
    CHECK(workspace.GetConfiguration() == QStringLiteral("DiffractedLighting"));
    CHECK(choices.currentText() == QStringLiteral("Wave"));
    const int32 geometric = choices.findText(QStringLiteral("RGB"));
    REQUIRE(geometric >= 0);
    choices.setCurrentIndex(geometric);
    CHECK(workspace.GetConfiguration() == QStringLiteral("StudioLighting"));
    QString error;
    REQUIRE(document.RemoveConfiguration(root, QStringLiteral("DiffractedLighting"), error) ==
            RenderGraphDocumentStatus::Ok);
    QJsonObject updated;
    REQUIRE(document.GetGraph(root, updated) == true);
    CHECK(updated.contains(QStringLiteral("light_transport")) == false);
    workspace.Undo();
    REQUIRE(document.GetGraph(root, updated) == true);
    CHECK(updated.value(QStringLiteral("light_transport")).toObject().value(QStringLiteral("wave")) ==
          QStringLiteral("DiffractedLighting"));
    CHECK(choices.accessibleName() == QStringLiteral("Render mode"));
    // Authoring the modes in the Renderer workspace updates the menu live.
    REQUIRE(workspace.SelectNode(root, QStringLiteral("StudioLighting"), {}) == true);
    REQUIRE(workspace.SetLightTransport({}) == true);
    CHECK(choices.accessibleName() == QStringLiteral("Render graph configuration"));
    CHECK(choices.findText(QStringLiteral("Wave")) < 0);
    REQUIRE(workspace.SetLightTransport(
                { .Rgb = QStringLiteral("DiffractedLighting"), .Wave = QStringLiteral("StudioLighting") }) == true);
    CHECK(choices.accessibleName() == QStringLiteral("Render mode"));
    CHECK(choices.itemData(choices.findText(QStringLiteral("Wave"))).toString() == QStringLiteral("StudioLighting"));
}

TEST_CASE("A fitted combo box grows and shrinks with its current choice", "[editor][viewport][toolbar][layout]")
{
    const QString shortChoice = QStringLiteral("Final output");
    const QString longChoice = QStringLiteral("Debug: Light count per cluster");
    QComboBox comboBox;
    comboBox.addItems({shortChoice, longChoice});
    FitComboBoxToCurrentText(comboBox);
    const int32 shortWidth = ComputeComboBoxWidth(comboBox, shortChoice);
    CHECK(comboBox.minimumWidth() == shortWidth);
    comboBox.setCurrentIndex(1);
    CHECK(comboBox.minimumWidth() == ComputeComboBoxWidth(comboBox, longChoice));
    CHECK(comboBox.minimumWidth() > shortWidth);
    // Fitting again keeps one connection: returning to the short choice still follows it.
    FitComboBoxToCurrentText(comboBox);
    comboBox.setCurrentIndex(0);
    CHECK(comboBox.minimumWidth() == shortWidth);
}

TEST_CASE("The viewport overflow menu stays inside the viewport and clear of the axis gizmo",
          "[editor][viewport][toolbar][layout]")
{
    QWidget viewport;
    viewport.setGeometry(100, 100, 420, 480);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    QMenu menu(&viewport);
    for (const QString& label : {QStringLiteral("Edit Terrain..."),
                                 QStringLiteral("Frame all"),
                                 QStringLiteral("Exposure"),
                                 QStringLiteral("Work Light"),
                                 QStringLiteral("Force raster"),
                                 QStringLiteral("Stats"),
                                 QStringLiteral("Reference..."),
                                 QStringLiteral("Navigation help")})
    {
        menu.addAction(label);
    }
    const QRect buttonGlobal(viewport.mapToGlobal(QPoint(viewport.width() - 24, 0)), QSize(24, 24));
    const QRect frame(0, 24, viewport.width(), viewport.height() - 24);
    const QRect gizmo =
        GetOrientationWidgetRect(static_cast<qreal>(frame.width())).toRect().translated(frame.topLeft());
    const QRect gizmoGlobal(viewport.mapToGlobal(gizmo.topLeft()), gizmo.size());
    PlaceViewportOverflowMenu(menu, viewport, buttonGlobal, gizmoGlobal);
    const QRect bounds(viewport.mapToGlobal(QPoint()), viewport.size());
    const QRect menuGlobal(menu.pos(), menu.sizeHint());
    CHECK(bounds.contains(menuGlobal) == true);
    CHECK(menuGlobal.intersects(gizmoGlobal) == false);
}

TEST_CASE("A narrow viewport toolbar overflow menu stays inside the viewport", "[editor][viewport][toolbar][layout]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.SetTerrainActions();
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&source);
    workspace.SetProject(project.path(), 1);
    viewport.GetEditTerrainAction().setVisible(true);
    viewport.resize(NARROW_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    QToolBar* toolbar = viewport.findChild<QToolBar*>(QStringLiteral("viewportControls"));
    REQUIRE(toolbar != nullptr);
    QToolButton* chevron = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
    REQUIRE(chevron != nullptr);
    REQUIRE(chevron->isVisible() == true);
    QMenu* menu = chevron->menu();
    REQUIRE(menu != nullptr);
    const QSignalSpy menuShown(menu, &QMenu::aboutToShow);
    QRect menuGlobal;
    QTimer closeMenu;
    closeMenu.setSingleShot(true);
    QObject::connect(&closeMenu, &QTimer::timeout, menu, [menu, &menuGlobal]() {
        menuGlobal = QRect(menu->mapToGlobal(QPoint()), menu->size());
        menu->close();
    });
    closeMenu.start(SETTLE_MILLISECONDS);
    chevron->showMenu();
    REQUIRE(menuShown.size() == 1);
    const QRect bounds(viewport.mapToGlobal(QPoint()), viewport.size());
    CHECK(bounds.contains(menuGlobal) == true);
    CHECK(menuGlobal.intersects(viewport.GetOrientationWidgetGlobalRect()) == false);
}

TEST_CASE("The viewport overflow menu shows whether each switch is on", "[editor][viewport][toolbar][layout]")
{
    InstallEditorStyle();
    QApplication::setPalette(MakeEditorPalette(QApplication::palette(), true, false));
    GetEditorStyleOrNull()->Refresh();
    const QColor accent = QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::AccentPrimary, true, false));
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.SetTerrainActions();
    viewport.UseProjectGraph(workspace);
    viewport.GetEditTerrainAction().setVisible(true);
    viewport.resize(NARROW_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    // The state comes from the preview, not from the menu: turning a switch on elsewhere is what the menu shows.
    source.SetStatisticsVisible(true);
    source.SetForceRaster(true);
    QToolBar* toolbar = viewport.findChild<QToolBar*>(QStringLiteral("viewportControls"));
    REQUIRE(toolbar != nullptr);
    QToolButton* chevron = toolbar->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
    REQUIRE(chevron != nullptr);
    REQUIRE(chevron->isVisible() == true);
    QMenu* menu = chevron->menu();
    REQUIRE(menu != nullptr);
    QAction* statistics = viewport.findChild<QAction*>(QStringLiteral("viewportStatisticsAction"));
    REQUIRE(statistics != nullptr);
    CHECK(statistics->isChecked() == true);
    const QSignalSpy menuShown(menu, &QMenu::aboutToShow);
    QStringList failures;
    int32 checkedRows = 0;
    int32 uncheckedRows = 0;
    QTimer inspect;
    inspect.setSingleShot(true);
    QObject::connect(&inspect, &QTimer::timeout, menu, [&]() {
        const QImage image = menu->grab().toImage().convertToFormat(QImage::Format_ARGB32);
        const qreal ratio = static_cast<qreal>(image.width()) / static_cast<qreal>(menu->width());
        for (QAction* action : menu->actions())
        {
            if (action->isCheckable() == false || action->isVisible() == false)
            {
                continue;
            }
            // Just inside the left edge of the state box, where the fill is and the tick is not.
            const QRect row = menu->actionGeometry(action);
            const QPoint sample(row.left() + STATE_BOX_SAMPLE_OFFSET, row.center().y());
            const QColor pixel = image.pixelColor(
                QPoint(static_cast<int32>(sample.x() * ratio), static_cast<int32>(sample.y() * ratio)));
            const bool isFilled = pixel.rgb() == accent.rgb();
            if (isFilled != action->isChecked())
            {
                failures.append(action->text());
            }
            (action->isChecked() == true ? checkedRows : uncheckedRows) += 1;
        }
        menu->close();
    });
    inspect.start(SETTLE_MILLISECONDS);
    chevron->showMenu();
    REQUIRE(menuShown.size() == 1);
    INFO(failures.join(QStringLiteral(", ")).toStdString());
    CHECK(failures.isEmpty() == true);
    CHECK(checkedRows >= 1);
    CHECK(menu->property(MENU_STATE_COLUMN_PROPERTY).toBool() == true);
    // Force raster and the other renderer switches moved into the Rendering menu, so the overflow menu may hold only
    // Stats, which is on. The Rendering menu itself must show both a switch that is on and one that is off.
    QMenu* renderingMenu = viewport.findChild<QMenu*>(QStringLiteral("viewportRenderingMenu"));
    REQUIRE(renderingMenu != nullptr);
    const QSignalSpy renderingShown(renderingMenu, &QMenu::aboutToShow);
    QTimer inspectRendering;
    inspectRendering.setSingleShot(true);
    QObject::connect(&inspectRendering, &QTimer::timeout, renderingMenu, [&]() {
        const QImage image = renderingMenu->grab().toImage().convertToFormat(QImage::Format_ARGB32);
        const qreal ratio = static_cast<qreal>(image.width()) / static_cast<qreal>(renderingMenu->width());
        for (QAction* action : renderingMenu->actions())
        {
            if (action->isCheckable() == false || action->isVisible() == false)
            {
                continue;
            }
            const QRect row = renderingMenu->actionGeometry(action);
            const QPoint sample(row.left() + STATE_BOX_SAMPLE_OFFSET, row.center().y());
            const QColor pixel = image.pixelColor(
                QPoint(static_cast<int32>(sample.x() * ratio), static_cast<int32>(sample.y() * ratio)));
            if ((pixel.rgb() == accent.rgb()) != action->isChecked())
            {
                failures.append(action->text());
            }
            (action->isChecked() == true ? checkedRows : uncheckedRows) += 1;
        }
        renderingMenu->close();
    });
    inspectRendering.start(SETTLE_MILLISECONDS);
    renderingMenu->popup(viewport.mapToGlobal(QPoint(0, 0)));
    // Let the inspection timer run before checking what it counted.
    QTest::qWait(SETTLE_MILLISECONDS * 3);
    CHECK(renderingShown.size() == 1);
    INFO(failures.join(QStringLiteral(", ")).toStdString());
    CHECK(failures.isEmpty() == true);
    CHECK(checkedRows >= 1);
    CHECK(uncheckedRows >= 1);
    // A hovered item says what it does, as its toolbar button does.
    CHECK(menu->toolTipsVisible() == true);
}

TEST_CASE("The viewport overflow menu names Glass refraction and says what it does",
          "[editor][viewport][toolbar][layout]")
{
    RendererWorkspace workspace({});
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.UseProjectGraph(workspace);
    QAction* glass = viewport.findChild<QAction*>(QStringLiteral("viewportClearGlassAction"));
    if (glass == nullptr)
    {
        SKIP("This build has no native project graph preview");
    }
    CHECK(glass->text() == QStringLiteral("Glass refraction (trial)"));
    CHECK(glass->toolTip().contains(QStringLiteral("refraction")) == true);
    CHECK(glass->toolTip().contains(QStringLiteral("opaque")) == true);
}

TEST_CASE("A menu with a state column lines labels up whether or not an item has an icon",
          "[editor][viewport][toolbar][layout]")
{
    InstallEditorStyle();
    QApplication::setPalette(MakeEditorPalette(QApplication::palette(), true, false));
    QMenu menu;
    menu.setProperty(MENU_STATE_COLUMN_PROPERTY, true);
    const QString label = QStringLiteral("MMMMMMMMMMMMMMMMMMMM");
    menu.addAction(label)->setCheckable(true);
    menu.addAction(GetEditorIcon(EditorIcon::ReferenceRender), label);
    menu.addAction(label);
    menu.popup(QPoint(0, 0));
    QTest::qWait(SETTLE_MILLISECONDS);
    const QImage image = menu.grab().toImage().convertToFormat(QImage::Format_ARGB32);
    const QList<QAction*> actions = menu.actions();
    REQUIRE(actions.size() == 3);
    const QRect first = menu.actionGeometry(actions[0]);
    CHECK(menu.actionGeometry(actions[1]).height() == first.height());
    CHECK(menu.actionGeometry(actions[2]).height() == first.height());
    // The same long label ends at the same place in every row only if it starts at the same place, so the last
    // column that holds any ink of the label is the same in every row, whether or not the row has an icon or a switch.
    const auto labelEnd = [&](QAction* action) {
        const QRect row = menu.actionGeometry(action);
        const QColor background = image.pixelColor(image.width() - 1 - MENU_FRAME_MARGIN, row.center().y());
        for (int32 x = image.width() - 1 - MENU_FRAME_MARGIN; x >= 0; --x)
        {
            for (int32 y = row.top() + MENU_FRAME_MARGIN; y <= row.bottom() - MENU_FRAME_MARGIN; ++y)
            {
                if (image.pixelColor(x, y) != background)
                {
                    return x;
                }
            }
        }
        return -1;
    };
    CHECK(labelEnd(actions[0]) > 0);
    CHECK(labelEnd(actions[1]) == labelEnd(actions[0]));
    CHECK(labelEnd(actions[2]) == labelEnd(actions[0]));
    menu.close();
}

TEST_CASE("The viewport toolbar names Frame selection and hides Maximize until a host offers it",
          "[editor][viewport][toolbar][layout]")
{
    RenderPreview source;
    PreviewViewport viewport(&source, static_cast<QWidget*>(nullptr), false);
    viewport.resize(ROOMY_WIDTH, VIEWPORT_HEIGHT);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    QToolButton* frameAll = viewport.findChild<QToolButton*>(QStringLiteral("viewportFrameAll"));
    QToolButton* frameSelection = viewport.findChild<QToolButton*>(QStringLiteral("viewportFrameSelection"));
    QToolButton* focus = viewport.findChild<QToolButton*>(QStringLiteral("viewportFocusViewport"));
    REQUIRE(frameAll != nullptr);
    REQUIRE(frameSelection != nullptr);
    REQUIRE(focus != nullptr);
    // Frame selection sits beside Frame all, with its own icon, and says which key does the same.
    CHECK(frameSelection->isVisible() == true);
    CHECK(frameSelection->icon().isNull() == false);
    CHECK(frameSelection->toolTip().contains(QStringLiteral("(F)")) == true);
    CHECK(frameSelection->accessibleName().isEmpty() == false);
    CHECK(frameSelection->geometry().left() > frameAll->geometry().right());
    CHECK(frameAll->icon().cacheKey() != frameSelection->icon().cacheKey());
    // Nothing is selected, so pressing it explains itself instead of silently doing nothing, and never throws.
    frameSelection->click();
    // Maximize is offered by the World workspace only.
    CHECK(focus->isVisible() == false);
    viewport.SetFocusViewportAvailable(true);
    QTest::qWait(SETTLE_MILLISECONDS);
    CHECK(focus->isVisible() == true);
    QSignalSpy requested(&viewport, &PreviewViewport::FocusViewportRequested);
    focus->click();
    CHECK(requested.count() == 1);
    // Asking does not change the button; the host does, once the layout has changed.
    CHECK(focus->toolTip().startsWith(QStringLiteral("Maximize viewport")) == true);
    viewport.SetViewportFocused(true);
    CHECK(focus->toolTip().startsWith(QStringLiteral("Restore panels")) == true);
    viewport.SetViewportFocused(false);
    CHECK(focus->toolTip().startsWith(QStringLiteral("Maximize viewport")) == true);
}

TEST_CASE("The viewport overflow menu stays clear of every overlay, not only the axis gizmo",
          "[editor][viewport][toolbar][layout]")
{
    QWidget viewport;
    viewport.setGeometry(100, 100, 420, 480);
    viewport.show();
    QTest::qWait(SETTLE_MILLISECONDS);
    QMenu menu(&viewport);
    for (const QString& label : {QStringLiteral("Edit Terrain..."),
                                 QStringLiteral("Frame all"),
                                 QStringLiteral("Frame selection"),
                                 QStringLiteral("Exposure"),
                                 QStringLiteral("Work Light"),
                                 QStringLiteral("Force raster"),
                                 QStringLiteral("Stats"),
                                 QStringLiteral("Reference..."),
                                 QStringLiteral("Navigation help")})
    {
        menu.addAction(label);
    }
    const QRect buttonGlobal(viewport.mapToGlobal(QPoint(viewport.width() - 24, 0)), QSize(24, 24));
    const QRect frame(0, 24, viewport.width(), viewport.height() - 24);
    const QRect gizmo =
        GetOrientationWidgetRect(static_cast<qreal>(frame.width())).toRect().translated(frame.topLeft());
    const QRect statistics(
        frame.topLeft() + QPoint(static_cast<int>(VIEWPORT_OVERLAY_MARGIN), static_cast<int>(VIEWPORT_OVERLAY_MARGIN)),
        QSize(menu.sizeHint().width(), 24));
    const QRect message(QPoint(frame.left() + 40, frame.bottom() - 60), QSize(300, 28));
    const QList<QRect> obstacles = {QRect(viewport.mapToGlobal(gizmo.topLeft()), gizmo.size()),
                                    QRect(viewport.mapToGlobal(statistics.topLeft()), statistics.size()),
                                    QRect(viewport.mapToGlobal(message.topLeft()), message.size())};
    PlaceViewportOverflowMenu(menu, viewport, buttonGlobal, obstacles);
    const QRect bounds(viewport.mapToGlobal(QPoint()), viewport.size());
    const QRect menuGlobal(menu.pos(), menu.sizeHint());
    CHECK(bounds.contains(menuGlobal) == true);
    for (const QRect& obstacle : obstacles)
    {
        INFO(obstacle.x() << "," << obstacle.y() << " " << obstacle.width() << "x" << obstacle.height());
        CHECK(menuGlobal.intersects(obstacle) == false);
    }
    // With nothing in the way the menu keeps its usual place, below the chevron and right-aligned.
    PlaceViewportOverflowMenu(menu, viewport, buttonGlobal, QList<QRect>{});
    CHECK(menu.pos().y() == buttonGlobal.bottom() + 1);
    CHECK(menu.pos().x() + menu.sizeHint().width() - 1 == bounds.right());
}
