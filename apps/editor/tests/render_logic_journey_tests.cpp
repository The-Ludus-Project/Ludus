// Two timed clean-project journeys of issue 3919 on a real device, without handwritten code: an exposure that follows a
// World light, and the sum of a rendered sensor. Every step goes through the forms, menus and keys an author uses, with
// Properties hidden in Rendering. The provider is the real Luau worker when LUDUS_RENDER_SCRIPT_WORKER names it.
// The sensor journey also saves the sum as a baseline and compares later renders with it (issue 3921).
// LUDUS_RESULT_IMAGES=<folder> keeps pictures of those dialogs. LUDUS_SETUP_TEST_SDK=<prefix> creates the project
// against that installed SDK, whose shader helper then builds the graph.
#include "internal/code_editor.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_preview.h"
#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/render_logic_sources.h"
#include "internal/render_preview.h"
#include "internal/render_result_dialogs.h"
#include "internal/render_script_panel.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"
#include "render_script_fixture.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QElapsedTimer>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QScopedPointer>
#include <QTabBar>
#include <QTimer>
#include <cstdio>

namespace ludus::editor
{
#if defined(LUDUS_EDITOR_WORLD_DEMO) && defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;

/// A cold shader build plus pipeline preparation on a loaded host.
constexpr int64 JOURNEY_WAIT_MILLISECONDS = 300000;
/// Longer than the live-build delay, so a queued build starts before the preview counts as settled.
constexpr int64 QUIET_MILLISECONDS = 1000;
constexpr float64 TOLERANCE = 1e-4;
constexpr int32 NARROW_WIDTH = 420;
constexpr int32 DETAILS_PAGE = 2;
constexpr int32 SENSOR_WIDTH = 320;
constexpr int32 SENSOR_HEIGHT = 200;
const QString ROOT = QStringLiteral("main.lurender.json");
const QString CONFIGURATION = QStringLiteral("Default");
const QString TONEMAP = QStringLiteral("tonemap");
/// Its color output is the image that the starter graph exports.
const QString SENSOR = QStringLiteral("antialias");
const QString COLOR_SHADER = QStringLiteral("main_shaders/color.lusl");
const QString LIT_WORLD = QStringLiteral("authoring/rendering.world.json");
/// The starter project's World, its schema and the assets it draws.
const QStringList AUTHORING_FILES{
    QStringLiteral("rendering.world.json"),
    QStringLiteral("world.schema.json"),
    QStringLiteral("render.preview.json"),
    QStringLiteral("cube.mesh.json"),
    QStringLiteral("ludus.png"),
};
const QString LIGHT = QStringLiteral("light");
const QString INTENSITY = QStringLiteral("intensity");

template <typename Widget>
Widget& Find(QWidget& inoutParent, const char* name)
{
    Widget* foundOrNull = inoutParent.findChild<Widget*>(QString::fromLatin1(name));
    INFO(name);
    REQUIRE(foundOrNull != nullptr);
    return *foundOrNull;
}

/// Fill the next form once it is open, then accept it.
template <typename Fill>
void AcceptNextForm(QObject& inoutContext, Fill fill)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, fill]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull == nullptr)
        {
            return;
        }
        timer->stop();
        timer->deleteLater();
        QPushButton& accept = Find<QPushButton>(*dialogOrNull, "renderLogicAccept");
        REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        fill(*dialogOrNull);
        accept.click();
        for (const QLabel* label : dialogOrNull->findChildren<QLabel*>())
        {
            UNSCOPED_INFO(label->text().toStdString());
        }
        if (dialogOrNull->isVisible() == true)
        {
            // Leave no modal behind, so the failure below reports instead of hanging.
            dialogOrNull->reject();
            FAIL("The form refused its input");
        }
    });
    timer->start(1);
}

/// Commit text through the host input method, as composing Korean does.
void Compose(QLineEdit& inoutEdit, const QString& text)
{
    inoutEdit.setFocus();
    inoutEdit.selectAll();
    QInputMethodEvent composing(text.left(1), {});
    QApplication::sendEvent(&inoutEdit, &composing);
    QInputMethodEvent committed;
    committed.setCommitString(text);
    QApplication::sendEvent(&inoutEdit, &committed);
    CHECK(inoutEdit.text() == text);
}

/// Create a project that selects the installed `sdk`, with its setup, first build and tests verified.
void CreateInstalledProject(const ToolingPaths& tooling, const QString& sdk, const QString& destination)
{
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"),
                       QDir(tooling.ToolingRoot).filePath(QStringLiteral("scripts/python")));
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(tooling.PythonPath,
                  {QStringLiteral("-m"),
                   QStringLiteral("ludus_tools"),
                   QStringLiteral("project"),
                   QStringLiteral("create"),
                   destination,
                   QStringLiteral("--name"),
                   QStringLiteral("JourneyGame"),
                   QStringLiteral("--sdk"),
                   sdk,
                   QStringLiteral("--tools"),
                   tooling.ToolingRoot});
    const bool isFinished = process.waitForFinished(static_cast<int>(JOURNEY_WAIT_MILLISECONDS));
    INFO(process.readAll().toStdString());
    REQUIRE(isFinished == true);
    REQUIRE(process.exitCode() == 0);
}

struct Journey final
{
    QString Sdk = qEnvironmentVariable("LUDUS_SETUP_TEST_SDK");
    QScopedPointer<StandInProvider> StandInOrNull;
    ToolingPaths Tooling;
    QTemporaryDir Folder;
    QDir Project;
    QScopedPointer<RendererWorkspace> Renderer;
    QScopedPointer<WorldWorkspace> World;
    QElapsedTimer Clock;
    QString Light;
    int32 JobCount = 0;

    Journey() : Tooling(GetRealTooling()), Project(QFileInfo(Folder.path()).canonicalFilePath())
    {
        REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
        if (qEnvironmentVariableIsEmpty("LUDUS_RENDER_SCRIPT_WORKER") == true)
        {
            StandInOrNull.reset(new StandInProvider());
            Tooling = StandInOrNull->GetTooling();
        }
        std::fprintf(stdout, "Provider: %s\n", StandInOrNull.isNull() == true ? "Luau worker" : "stand-in");
        if (Sdk.isEmpty() == false)
        {
            Project.setPath(Project.filePath(QStringLiteral("JourneyGame")));
            CreateInstalledProject(GetRealTooling(), Sdk, Project.path());
        }
        std::fprintf(stdout, "Shader helper: %s\n", Sdk.isEmpty() == true ? "build tree" : "installed SDK");
        for (const QString& name : AUTHORING_FILES)
        {
            WriteFixture(
                Project.filePath(QStringLiteral("authoring/") + name),
                ReadFixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/examples/live-edit-game/authoring/") + name));
        }
        Clock.start();
        Renderer.reset(new RendererWorkspace(Tooling));
        World.reset(new WorldWorkspace(Tooling, nullptr));
        RendererWorkspace* renderer = Renderer.get();
        WorldWorkspace* world = World.get();
        renderer->SetProject(Project.path(), 1);
        if (Sdk.isEmpty() == true)
        {
            renderer->SetBuildTools(QDir(QFileInfo(QStringLiteral(LUDUS_EDITOR_RENDER_GRAPH_FIXTURE)).absolutePath())
                                        .filePath(QStringLiteral("helper")),
                                    QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc"));
        }
        world->UseProjectGraph(*renderer);
        QObject::connect(world, &WorldWorkspace::RenderPreviewChanged, renderer, [renderer, world]() {
            renderer->SetPreviewSource(&world->GetRenderPreview());
        });
        renderer->SetPreviewSource(&world->GetRenderPreview());
        renderer->EnableWorldRendering();
        world->SetProject(Project.path(), 1);
        world->resize(1000, 700);
        world->show();
        renderer->resize(1200, 800);
        renderer->show();
        std::fprintf(stdout, "Device pixel ratio: %.2f\n", renderer->devicePixelRatioF());
        QObject::connect(renderer, &RendererWorkspace::JobFinished, renderer, [this]() { ++JobCount; });
    }
    ~Journey()
    {
        World->StopPreview();
        Renderer->SetPreviewSource(nullptr);
    }
    Journey(const Journey&) = delete;
    Journey& operator=(const Journey&) = delete;

    void Mark(const char* step) const
    {
        std::fprintf(stdout, "%-52s %6.1f s\n", step, static_cast<float64>(Clock.elapsed()) / 1000.0);
    }
    template <typename Ready>
    [[nodiscard]] bool WaitFor(const Ready& isReady)
    {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < JOURNEY_WAIT_MILLISECONDS)
        {
            QTest::qWait(1);
            Renderer->ServicePreview();
        }
        const bool isDone = isReady();
        if (isDone == false)
        {
            UNSCOPED_INFO("status: " << Renderer->GetStatusText().toStdString());
            UNSCOPED_INFO("problem: " << GetScripts().GetProblem().toStdString());
            UNSCOPED_INFO("draft: " << QJsonDocument(GetLogic().GetDraftProblem()).toJson().toStdString());
            const RenderScriptValue* valueOrNull =
                GetScripts().FindValueOrNull(QStringLiteral("Main/tonemap"), QStringLiteral("exposure"));
            UNSCOPED_INFO("exposure supplied: " << (valueOrNull != nullptr) << ", " << GetExposure());
            for (const RenderLogicValue& value : GetLogic().GetVariables())
            {
                UNSCOPED_INFO(value.Id.toStdString()
                              << " = " << value.Text.toStdString() << " by " << value.Writer.toStdString() << ": "
                              << value.Reason.toStdString() << " " << value.Problem.toStdString());
            }
            for (const RenderLogicReport& report : GetLogic().GetEvents())
            {
                UNSCOPED_INFO(report.Id.toStdString()
                              << ": " << DescribeRenderLogicState(report.State).toStdString() << " "
                              << report.Message.toStdString() << " runs " << report.Runs);
            }
        }
        return isDone;
    }
    [[nodiscard]] RenderScriptController& GetScripts()
    {
        return Renderer->GetRenderScripts();
    }
    [[nodiscard]] RenderLogicSession& GetLogic()
    {
        return GetScripts().GetLogic();
    }
    [[nodiscard]] RenderLogicPanel& GetPanel()
    {
        return Find<RenderLogicPanel>(*Renderer, "renderLogicPanel");
    }
    [[nodiscard]] RenderGraphPreview& GetGraph()
    {
        return *Renderer->GetPreviewOrNull();
    }
    [[nodiscard]] bool Settle()
    {
        QElapsedTimer quiet;
        quiet.start();
        return WaitFor([this, &quiet]() {
            if (Renderer->IsJobActive() == true || GetGraph().HasPendingWork() == true ||
                GetScripts().IsChecking() == true || GetLogic().IsPreparingDraft() == true)
            {
                quiet.restart();
            }
            return quiet.elapsed() >= QUIET_MILLISECONDS;
        });
    }
    [[nodiscard]] float64 GetNumber(const QString& variable)
    {
        return GetLogic().GetVariable(variable).Text.toDouble();
    }
    [[nodiscard]] float64 GetExposure()
    {
        const RenderScriptValue* valueOrNull =
            GetScripts().FindValueOrNull(QStringLiteral("Main/tonemap"), QStringLiteral("exposure"));
        return valueOrNull == nullptr ? 0.0 : valueOrNull->Value;
    }
    [[nodiscard]] bool WaitForExposure(float64 value)
    {
        return WaitFor([this, value]() { return qAbs(GetExposure() - value) < TOLERANCE; });
    }

    /// A new graph from the shipped raster starter draws the World.
    void DrawTemplate()
    {
        REQUIRE(Renderer->CreateGraph(QStringLiteral("Main"), QStringLiteral("raster")) == true);
        REQUIRE(WaitFor([this]() {
                    return Renderer->IsJobActive() == false && Renderer->IsUsingDefaultRenderer() == false;
                }) == true);
        REQUIRE(World->Open(Project.filePath(LIT_WORLD)) == true);
        World->ResumePreview();
        WaitForGraph();
        // An installed project resolved its shader tools from its own SDK selection.
        CHECK(QFileInfo(Renderer->GetResolvedSdk()).canonicalFilePath() == QFileInfo(Sdk).canonicalFilePath());
        Find<QWidget>(*Renderer, "renderGraphProperties").hide();
        for (const QJsonObject& entity : GetRenderLogicEntities(World->Document().Draft()))
        {
            for (const RenderLogicEntityField& field : GetRenderLogicEntityFields(entity))
            {
                if (Light.isEmpty() == true && field.Component == LIGHT && field.Field == INTENSITY)
                {
                    Light = GetRenderLogicEntityKey(entity);
                }
            }
        }
        if (Light.isEmpty() == true)
        {
            // The starter World has no light, so give its camera one that faces the cube, as an author would.
            Light = GetRenderLogicEntityKey(GetRenderLogicEntities(World->Document().Draft()).last());
            REQUIRE(World->SelectEntity(Light) == true);
            QAction* attachOrNull = World->window()->findChild<QAction*>(QStringLiteral("worldAttach:light"));
            REQUIRE(attachOrNull != nullptr);
            attachOrNull->trigger();
        }
        REQUIRE(World->SelectEntity(Light) == true);
        REQUIRE(Settle() == true);
        Mark("Template draws the World");
    }
    void WaitForGraph()
    {
        const bool isDrawing = WaitFor([this]() {
            return Renderer->GetLastResult().IsSuccessful == true && Renderer->GetPreviewOrNull() != nullptr &&
                   GetGraph().HasGpuFrame() == true &&
                   GetGraph().GetActivePackagePath() == Renderer->GetRuntimePackagePath() &&
                   GetScripts().GetContext().IsDrawing == true;
        });
        INFO(Renderer->GetRenderProblem().toStdString());
        REQUIRE(isDrawing == true);
    }
    [[nodiscard]] QLineEdit& GetIntensityField()
    {
        REQUIRE(World->SelectEntity(Light) == true);
        QLineEdit* fieldOrNull =
            World->window()->findChild<QLineEdit*>(QStringLiteral("worldField:%1/%2").arg(LIGHT, INTENSITY));
        REQUIRE(fieldOrNull != nullptr);
        return *fieldOrNull;
    }
    /// Type a light intensity in World and apply it.
    void SetIntensity(float64 value)
    {
        QLineEdit& field = GetIntensityField();
        field.setFocus();
        field.selectAll();
        QTest::keyClicks(&field, QString::number(value));
        Find<QPushButton>(*World->window(), "worldApply").click();
        REQUIRE(GetIntensityField().text().toDouble() == value);
    }
    /// Choose an action from the popup that open shows.
    template <typename Open>
    void ChooseFromMenu(const QString& action, const Open& open)
    {
        bool hasChosen = false;
        QTimer::singleShot(0, Renderer.get(), [action, &hasChosen]() {
            QMenu* menuOrNull = nullptr;
            REQUIRE(QTest::qWaitFor([&menuOrNull]() {
                        menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                        return menuOrNull != nullptr;
                    }) == true);
            QAction* actionOrNull = menuOrNull->findChild<QAction*>(action);
            INFO(action.toStdString());
            REQUIRE(actionOrNull != nullptr);
            REQUIRE(actionOrNull->isEnabled() == true);
            menuOrNull->close();
            actionOrNull->trigger();
            hasChosen = true;
        });
        open();
        REQUIRE(WaitFor([&hasChosen]() { return hasChosen; }) == true);
    }
    /// The menu key on the selected node, so the canvas needs no pointer.
    void ChooseOnNode(const QString& node, const QString& action)
    {
        REQUIRE(Renderer->SelectNode(ROOT, CONFIGURATION, node) == true);
        GetScripts().RequestCandidates();
        REQUIRE(WaitFor([this]() { return GetScripts().HasCandidates(); }) == true);
        ChooseFromMenu(action, [this]() {
            RenderGraphCanvas& canvas = Renderer->GetCanvas();
            QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(), canvas.mapToGlobal(QPoint()));
            QApplication::sendEvent(canvas.viewport(), &event);
        });
    }
    void AddEvent(const QString& operation, const QStringList& reads, const QString& name)
    {
        AcceptNextForm(*Renderer, [operation, reads, name](QDialog& inoutDialog) {
            QComboBox& operations = Find<QComboBox>(inoutDialog, "renderEventOperation");
            operations.setCurrentIndex(operations.findData(operation));
            QListWidget& list = Find<QListWidget>(inoutDialog, "renderEventReads");
            for (int32 row = 0; row < list.count(); ++row)
            {
                const bool isRead = reads.contains(list.item(row)->data(Qt::UserRole).toString());
                list.item(row)->setCheckState(isRead == true ? Qt::Checked : Qt::Unchecked);
            }
            Find<QLineEdit>(inoutDialog, "renderEventName").setText(name);
        });
        Find<QPushButton>(GetPanel(), "renderLogicNewEvent").click();
    }
};

/// Keep a picture of a dialog for a review when LUDUS_RESULT_IMAGES names a folder.
void KeepImage(QWidget& inoutDialog, const QString& name)
{
    const QString folder = qEnvironmentVariable("LUDUS_RESULT_IMAGES");
    if (folder.isEmpty() == false)
    {
        CHECK(inoutDialog.grab().save(QDir(folder).filePath(name + QStringLiteral(".png"))) == true);
    }
}

/// Run act on the next dialog of a type once it is open.
template <typename Dialog, typename Act>
void ActOnNextDialog(QObject& inoutContext, Act act)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, act]() {
        Dialog* dialogOrNull = qobject_cast<Dialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            timer->stop();
            timer->deleteLater();
            act(*dialogOrNull);
        }
    });
    timer->start(1);
}

/// Save the selected value, which this deterministic render computes without noise.
void SaveBaseline(Journey& inoutJourney, const QString& name)
{
    ActOnNextDialog<RenderResultSaveDialog>(*inoutJourney.Renderer, [name](RenderResultSaveDialog& inoutDialog) {
        QPushButton& accept = Find<QPushButton>(inoutDialog, "renderBaselineAccept");
        CHECK(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        Find<QLineEdit>(inoutDialog, "renderBaselineName").setText(name);
        KeepImage(inoutDialog, QStringLiteral("save-unknown"));
        QComboBox& uncertainty = Find<QComboBox>(inoutDialog, "renderBaselineUncertainty");
        uncertainty.setCurrentIndex(uncertainty.findData(QStringLiteral("Exact")));
        Q_EMIT uncertainty.activated(uncertainty.currentIndex());
        KeepImage(inoutDialog, QStringLiteral("save"));
        accept.click();
        CHECK(QTest::qWaitFor([&inoutDialog]() { return inoutDialog.isVisible() == false; },
                              CHECK_TIMEOUT_MILLISECONDS) == true);
        UNSCOPED_INFO(Find<QLabel>(inoutDialog, "renderBaselineError").text().toStdString());
        inoutDialog.reject();
    });
    Find<QPushButton>(inoutJourney.GetPanel(), "renderLogicSave").click();
    INFO(Find<QLabel>(inoutJourney.GetPanel(), "renderLogicStatus").text().toStdString());
    REQUIRE(QDir(inoutJourney.Project.filePath(QStringLiteral("render-baselines"))).isEmpty() == false);
}

/// Compare the live value with the first baseline and return the verdict.
[[nodiscard]] QString CompareBaseline(Journey& inoutJourney, const char* image, bool shouldAllowMethodChange)
{
    QString verdict;
    ActOnNextDialog<RenderResultCompareDialog>(
        *inoutJourney.Renderer,
        [&verdict, image, shouldAllowMethodChange](RenderResultCompareDialog& inoutDialog) {
            const auto hasReport = [&inoutDialog]() { return inoutDialog.GetReport().isEmpty() == false; };
            CHECK(QTest::qWaitFor(hasReport, CHECK_TIMEOUT_MILLISECONDS) == true);
            if (shouldAllowMethodChange == true)
            {
                Find<QCheckBox>(inoutDialog, "renderBaselineMethod").click();
                CHECK(QTest::qWaitFor(hasReport, CHECK_TIMEOUT_MILLISECONDS) == true);
            }
            verdict = Find<QLabel>(inoutDialog, "renderBaselineVerdict").text();
            UNSCOPED_INFO(Find<QLabel>(inoutDialog, "renderBaselineMessage").text().toStdString());
            KeepImage(inoutDialog, QString::fromLatin1(image));
            inoutDialog.reject();
        });
    Find<QPushButton>(inoutJourney.GetPanel(), "renderLogicCompare").click();
    return verdict;
}
} // namespace

TEST_CASE("Clean project: an exposure follows a World light without handwritten code", "[.render-logic-journey]")
{
    Journey journey;
    journey.DrawTemplate();
    RendererWorkspace& renderer = *journey.Renderer;
    RenderLogicSession& logic = journey.GetLogic();
    journey.SetIntensity(2);
    REQUIRE(journey.Settle() == true);

    // 1. Create a variable from the light's field with its context menu.
    AcceptNextForm(renderer, [](QDialog& inoutDialog) {
        Find<QLineEdit>(inoutDialog, "renderVariableName").setText(QStringLiteral("Lamp"));
        CHECK(Find<QLabel>(inoutDialog, "renderVariableSummary").text().contains(QStringLiteral("4 bytes")) == true);
    });
    bool hasChosen = false;
    QTimer::singleShot(0, &renderer, [&journey, &hasChosen]() {
        QLineEdit& field = journey.GetIntensityField();
        QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(1, 1), field.mapToGlobal(QPoint(1, 1)));
        QApplication::sendEvent(&field, &event);
        // This menu does not block, and a locked host closes it at once, so use it as soon as it opens.
        QMenu& menu = Find<QMenu>(field, "worldFieldMenu");
        QAction* createOrNull = menu.findChild<QAction*>(QStringLiteral("worldCreateRenderVariable"));
        REQUIRE(createOrNull != nullptr);
        REQUIRE(createOrNull->isEnabled() == true);
        menu.close();
        createOrNull->trigger();
        hasChosen = true;
    });
    REQUIRE(journey.WaitFor([&hasChosen]() { return hasChosen; }) == true);
    journey.Mark("Variable follows the light");

    // 2. A gain, named through the host input method.
    RenderLogicPanel& panel = journey.GetPanel();
    REQUIRE(panel.isVisible() == true);
    AcceptNextForm(renderer, [](QDialog& inoutDialog) {
        Compose(Find<QLineEdit>(inoutDialog, "renderVariableName"), QStringLiteral("노출 보정"));
        Find<QLineEdit>(inoutDialog, "renderVariableDefault").setText(QStringLiteral("0.5"));
    });
    Find<QPushButton>(panel, "renderLogicNewVariable").click();
    const QString gain = panel.GetSelected();
    REQUIRE(gain.isEmpty() == false);

    // 3. Supply the exposure from a new variable, then multiply into it.
    AcceptNextForm(renderer, [](QDialog& inoutDialog) {
        Find<QLineEdit>(inoutDialog, "renderEventNewName").setText(QStringLiteral("Exposure"));
    });
    journey.ChooseOnNode(TONEMAP, QStringLiteral("renderLogicBind:exposure"));
    AcceptNextForm(renderer, [&gain](QDialog& inoutDialog) {
        QComboBox& operations = Find<QComboBox>(inoutDialog, "renderEventOperation");
        operations.setCurrentIndex(operations.findData(QStringLiteral("Multiply")));
        QListWidget& list = Find<QListWidget>(inoutDialog, "renderEventReads");
        for (int32 row = 0; row < list.count(); ++row)
        {
            const QString id = list.item(row)->data(Qt::UserRole).toString();
            list.item(row)->setCheckState(id == QStringLiteral("Lamp") || id == gain ? Qt::Checked : Qt::Unchecked);
        }
        QComboBox& output = Find<QComboBox>(inoutDialog, "renderEventOutput");
        output.setCurrentIndex(output.findData(QStringLiteral("Exposure")));
        Find<QLineEdit>(inoutDialog, "renderEventName").setText(QStringLiteral("scale_light"));
    });
    Find<QPushButton>(panel, "renderLogicNewEvent").click();
    REQUIRE(journey.WaitForExposure(1) == true);
    journey.Mark("Exposure is live");
    REQUIRE(journey.Settle() == true);
    CHECK(renderer.GetLastResult().IsSuccessful == true);

    // 4. The light changes: the exposure follows and says why. A camera move reuses the result.
    const uint64 generation = journey.GetGraph().GetPresentedGeneration();
    const int32 builds = journey.JobCount;
    journey.SetIntensity(4);
    REQUIRE(journey.WaitForExposure(2) == true);
    CHECK(logic.GetEvent(QStringLiteral("scale_light")).Reason.contains(QStringLiteral("intensity")) == true);
    REQUIRE(journey.Settle() == true);
    const uint64 runs = logic.GetEvent(QStringLiteral("scale_light")).Runs;
    const uint64 reused = logic.GetEvent(QStringLiteral("scale_light")).Reused;
    journey.World->GetRenderPreview().Orbit(20, 0);
    REQUIRE(journey.WaitFor(
                [&logic, reused]() { return logic.GetEvent(QStringLiteral("scale_light")).Reused > reused; }) == true);
    CHECK(logic.GetEvent(QStringLiteral("scale_light")).Runs == runs);
    CHECK(logic.GetEvent(QStringLiteral("scale_light")).SkipReason.contains(QStringLiteral("Camera")) == true);
    journey.Mark("Light and camera edits checked");

    // 5. A label edit with F2 and a body edit in Scripts rebuild no shader.
    panel.Show(gain, false);
    AcceptNextForm(renderer, [](QDialog& inoutDialog) {
        Find<QLineEdit>(inoutDialog, "renderVariableName").setText(QStringLiteral("Artist gain"));
    });
    QTest::keyClick(&Find<RenderLogicTree>(panel, "renderVariables"), Qt::Key_F2);
    REQUIRE(journey.Settle() == true);
    renderer.Undo();
    CHECK(Find<QLabel>(panel, "renderLogicTitle").text().contains(QStringLiteral("노출 보정")) == true);
    renderer.Redo();
    renderer.ShowScriptsView(QStringLiteral("scale_light"));
    RenderScriptPanel& scripts = Find<RenderScriptPanel>(renderer, "renderScriptsPanel");
    const auto type = [&scripts](const QByteArray& text) {
        CodeEditor& editor = scripts.GetEditor();
        editor.selectAll();
        editor.insertPlainText(QString::fromUtf8(text));
    };
    QElapsedTimer latency;
    latency.start();
    type("--!strict\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[2] * 2)\n");
    REQUIRE(journey.WaitForExposure(4) == true);
    std::fprintf(stdout, "Body edit to live value: %lld ms\n", static_cast<long long>(latency.elapsed()));
    REQUIRE(journey.Settle() == true);
    CHECK(journey.JobCount == builds);
    CHECK(journey.GetGraph().GetPresentedGeneration() == generation);
    std::fprintf(stdout,
                 "Shader builds for a label and a body edit: %d\n",
                 static_cast<int>(journey.JobCount - builds));

    // 6. A body that does not compile, and a failed shader build, keep the accepted value.
    type("--!strict\nlocal broken = \n");
    REQUIRE(journey.WaitFor([&journey]() {
        return journey.GetScripts().GetEventRow(QStringLiteral("scale_light")).Action == QStringLiteral("GoToCode");
    }) == true);
    CHECK(journey.GetExposure() == 4.0);
    type("--!strict\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[2] * 2)\n");
    const QByteArray shader = renderer.GetDocument().GetDraft(COLOR_SHADER);
    REQUIRE(renderer.GetDocument().SetText(COLOR_SHADER, shader + "\nnot a shader\n") == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE(journey.WaitFor([&journey, &renderer, builds]() {
        return journey.JobCount > builds && renderer.IsJobActive() == false;
    }) == true);
    CHECK(renderer.GetLastResult().IsSuccessful == false);
    journey.SetIntensity(1);
    REQUIRE(journey.WaitForExposure(1) == true);
    REQUIRE(renderer.GetDocument().SetText(COLOR_SHADER, shader) == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE(journey.WaitFor([&renderer]() {
        return renderer.IsJobActive() == false && renderer.GetLastResult().IsSuccessful == true;
    }) == true);
    journey.Mark("Failed build recovered");

    // 7. Save, an edit conflict, and reopen.
    REQUIRE(renderer.Save() == true);
    const QString source = journey.Project.filePath(QStringLiteral("scripts/render/scale_light.luau"));
    type("--!strict\n-- mine\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[2])\n");
    REQUIRE(journey.Settle() == true);
    WriteFixture(source, "--!strict\n-- theirs\napi.WriteFloat32(1, 1)\n");
    // The author comes back from the other program, which also covers a file event that a busy system dropped.
    Q_EMIT qGuiApp->applicationStateChanged(Qt::ApplicationActive);
    REQUIRE(journey.WaitFor([&journey]() {
        return journey.GetScripts().GetSources().HasConflict(QStringLiteral("scripts/render/scale_light.luau"));
    }) == true);
    CHECK(renderer.Save() == false);
    CHECK(ReadFixture(source).contains("theirs") == true);
    QString error;
    REQUIRE(journey.GetScripts().GetSources().SaveOver(QStringLiteral("scripts/render/scale_light.luau"), error) ==
            true);
    REQUIRE(renderer.Save() == true);
    CHECK(ReadFixture(source).contains("mine") == true);
    REQUIRE(journey.WaitForExposure(0.5) == true);
    REQUIRE(renderer.OpenGraph(journey.Project.filePath(ROOT_PATH)) == true);
    REQUIRE(journey.WaitForExposure(0.5) == true);
    journey.Mark("Saved, conflict settled and reopened");

    // 8. A narrow view keeps the selection; an idle view does nothing.
    panel.Show(QStringLiteral("scale_light"), true);
    renderer.ShowVariablesView(QStringLiteral("scale_light"), true);
    RenderLogicPanel narrow(renderer.GetRenderLogicActions());
    narrow.resize(NARROW_WIDTH, renderer.height());
    narrow.show();
    narrow.Show(QStringLiteral("scale_light"), true);
    CHECK(Find<QTabBar>(narrow, "renderLogicPages").currentIndex() == DETAILS_PAGE);
    CHECK(Find<QLabel>(narrow, "renderLogicTitle").text() == QStringLiteral("scale_light"));
    narrow.close();
    REQUIRE(journey.Settle() == true);
    const uint64 evaluations = logic.GetEvaluationCount();
    const uint64 frame = journey.GetGraph().GetDisplayFrames().GetLatestSerial();
    QElapsedTimer idle;
    idle.start();
    REQUIRE(journey.WaitFor([&idle]() { return idle.elapsed() >= 2 * QUIET_MILLISECONDS; }) == true);
    CHECK(logic.GetEvaluationCount() == evaluations);
    CHECK(journey.GetGraph().GetDisplayFrames().GetLatestSerial() == frame);
    std::fprintf(stdout,
                 "Idle for %lld ms: %llu events, %llu frames\n",
                 static_cast<long long>(idle.elapsed()),
                 static_cast<unsigned long long>(logic.GetEvaluationCount() - evaluations),
                 static_cast<unsigned long long>(journey.GetGraph().GetDisplayFrames().GetLatestSerial() - frame));
    journey.Mark("Journey complete");
}

TEST_CASE("Clean project: a rendered sensor is summed, logged and replayed without handwritten code",
          "[.render-logic-journey]")
{
    Journey journey;
    journey.DrawTemplate();
    RendererWorkspace& renderer = *journey.Renderer;
    RenderLogicSession& logic = journey.GetLogic();
    journey.SetIntensity(1);

    // A sensor has a fixed size, so give the graph's targets one instead of the window's.
    QJsonObject root = QJsonDocument::fromJson(renderer.GetDocument().GetDraft(ROOT)).object();
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject record = configurations.at(0).toObject();
    QJsonArray nodes;
    QStringList removed;
    for (const QJsonValueConstRef value : record.value(QStringLiteral("nodes")).toArray())
    {
        QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("kind")) == QStringLiteral("Target"))
        {
            node.insert(QStringLiteral("extent"), QJsonArray{SENSOR_WIDTH, SENSOR_HEIGHT});
        }
        if (node.value(QStringLiteral("kind")).toString().endsWith(QStringLiteral("Size")) == false)
        {
            nodes.append(node);
        }
        else
        {
            removed.append(node.value(QStringLiteral("id")).toString());
        }
    }
    QJsonArray edges;
    for (const QJsonValueConstRef value : record.value(QStringLiteral("edges")).toArray())
    {
        const QJsonObject edge = value.toObject();
        const auto isRemoved = [&edge, &removed](const QString& end) {
            return removed.contains(edge.value(end).toString().section(QLatin1Char('.'), 0, 0));
        };
        if (isRemoved(QStringLiteral("from")) == false && isRemoved(QStringLiteral("to")) == false)
        {
            edges.append(value.toObject());
        }
    }
    record.insert(QStringLiteral("nodes"), nodes);
    record.insert(QStringLiteral("edges"), edges);
    configurations.replace(0, record);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(renderer.GetDocument().SetText(ROOT, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
    REQUIRE(renderer.BuildAndPreview() == true);
    REQUIRE(journey.Settle() == true);
    INFO(renderer.GetStatusText().toStdString());
    REQUIRE(renderer.GetLastResult().IsSuccessful == true);
    journey.WaitForGraph();
    journey.Mark("Sensor graph draws");

    // 1. Sum the sensor when its image completes, from the canvas.
    AcceptNextForm(renderer, [](QDialog& inoutDialog) {
        CHECK(Find<QComboBox>(inoutDialog, "renderEventOperation").currentData().toString() == QStringLiteral("Sum"));
        Compose(Find<QLineEdit>(inoutDialog, "renderEventNewName"), QStringLiteral("센서 합"));
        Find<QLineEdit>(inoutDialog, "renderEventName").setText(QStringLiteral("sum_sensor"));
    });
    journey.ChooseOnNode(SENSOR, QStringLiteral("renderLogicBind:color"));
    QVector<RenderVariable> variables;
    QVector<RenderEvent> events;
    QString error;
    REQUIRE(renderer.GetRenderLogicActions().ReadDraft(variables, events, error) == true);
    REQUIRE(variables.size() == 1);
    const QString sensor = variables.first().Id;
    REQUIRE(journey.WaitFor([&journey, &sensor]() { return journey.GetNumber(sensor) > 0; }) == true);
    journey.Mark("Sensor sum is live");
    REQUIRE(journey.Settle() == true);
    const RenderLogicReport measured = logic.GetEvent(QStringLiteral("sum_sensor"));
    float64 total = 0;
    for (const float64 value : measured.Results)
    {
        total += value;
    }
    CHECK(measured.Results.size() == 4);
    CHECK(qAbs(total - journey.GetNumber(sensor)) < TOLERANCE);
    CHECK(measured.Source.Frame != 0);
    std::fprintf(stdout,
                 "Sensor sum %.4f, %u bytes, %.2f ms\n",
                 journey.GetNumber(sensor),
                 static_cast<unsigned>(measured.Bytes),
                 measured.LatencyMilliseconds);

    // 2. Log it without another copy, then make the scene brighter.
    renderer.ShowVariablesView(sensor, false);
    journey.AddEvent(QStringLiteral("Log"), {sensor}, QStringLiteral("log_sensor"));
    REQUIRE(journey.Settle() == true);
    const int32 builds = journey.JobCount;
    const float64 before = journey.GetNumber(sensor);
    journey.SetIntensity(3);
    REQUIRE(journey.WaitFor([&journey, &sensor, before]() { return journey.GetNumber(sensor) > before; }) == true);
    REQUIRE(journey.WaitFor([&logic]() { return logic.GetEvent(QStringLiteral("log_sensor")).Log.size() >= 2; }) ==
            true);
    REQUIRE(journey.Settle() == true);
    CHECK(journey.JobCount == builds);
    CHECK(logic.GetEvent(QStringLiteral("log_sensor")).Log.last().Values.size() == 1);
    CHECK(qAbs(logic.GetEvent(QStringLiteral("log_sensor")).Log.last().Values.first() - journey.GetNumber(sensor)) <
          TOLERANCE);
    journey.Mark("Logged and followed the light");

    // 3. Replay the frozen sensor values, then return to live. No frame is drawn.
    RenderLogicPanel& panel = journey.GetPanel();
    panel.Show(QStringLiteral("sum_sensor"), true);
    const uint64 frame = journey.GetGraph().GetDisplayFrames().GetLatestSerial();
    const uint64 version = logic.GetVariable(sensor).Version;
    Find<QPushButton>(panel, "renderLogicReplayLast").click();
    REQUIRE(journey.WaitFor([&logic]() {
        return logic.GetReplay().Id.isEmpty() == false && logic.GetReplay().IsRunning == false;
    }) == true);
    CHECK(logic.GetReplay().Outputs.size() == 1);
    CHECK(qAbs(logic.GetReplay().Outputs.first() - journey.GetNumber(sensor)) < TOLERANCE);
    CHECK(Find<QLabel>(panel, "renderLogicReplay").text().contains(QStringLiteral("sum_sensor")) == true);
    CHECK(logic.GetVariable(sensor).Version == version);
    CHECK(journey.GetGraph().GetDisplayFrames().GetLatestSerial() == frame);
    Find<QPushButton>(panel, "renderLogicReturnToLive").click();
    CHECK(logic.GetReplay().Id.isEmpty() == true);

    // 4. Undo, redo, save and reopen.
    renderer.Undo();
    REQUIRE(renderer.GetRenderLogicActions().ReadDraft(variables, events, error) == true);
    CHECK(events.size() == 1);
    renderer.Redo();
    REQUIRE(renderer.Save() == true);
    REQUIRE(renderer.OpenGraph(journey.Project.filePath(ROOT_PATH)) == true);
    REQUIRE(renderer.GetRenderLogicActions().ReadDraft(variables, events, error) == true);
    CHECK(events.size() == 2);
    REQUIRE(journey.WaitFor([&journey, &sensor]() { return journey.GetNumber(sensor) > 0; }) == true);

    // 5. An idle view reads nothing back.
    REQUIRE(journey.Settle() == true);
    const uint64 evaluations = logic.GetEvaluationCount();
    QElapsedTimer idle;
    idle.start();
    REQUIRE(journey.WaitFor([&idle]() { return idle.elapsed() >= 2 * QUIET_MILLISECONDS; }) == true);
    CHECK(logic.GetEvaluationCount() == evaluations);
    journey.Mark("Idle view checked");

    // 6. Keep the sum as a baseline, and compare the unchanged render with it. Neither draws.
    renderer.ShowVariablesView(sensor, false);
    const uint64 kept = journey.GetGraph().GetDisplayFrames().GetLatestSerial();
    SaveBaseline(journey, QStringLiteral("Accepted sensor"));
    journey.Mark("Baseline saved");
    CHECK(CompareBaseline(journey, "matching", false) == QStringLiteral("Passed"));
    CHECK(journey.GetGraph().GetDisplayFrames().GetLatestSerial() == kept);
    journey.Mark("Matching render compared");

    // 7. An event that adds five percent is another method, and its energy bias fails once the method is allowed.
    const QString path = events.first().Attachment.Id == QStringLiteral("sum_sensor") ? events.first().Attachment.Source
                                                                                      : events.last().Attachment.Source;
    const float64 accepted = journey.GetNumber(sensor);
    ScriptCodeDocument* codeOrNull = journey.GetScripts().GetSources().OpenOrNull(path, {}, error);
    REQUIRE(codeOrNull != nullptr);
    const QByteArray original = codeOrNull->GetDraft();
    QByteArray biased = original;
    biased.replace("api.WriteFloat32(1, ", "api.WriteFloat32(1, 1.05 * ");
    REQUIRE(biased != original);
    codeOrNull->SetDraft(biased);
    journey.GetScripts().GetSources().NotifyEdited(path);
    REQUIRE(journey.WaitFor([&journey, &sensor, accepted]() { return journey.GetNumber(sensor) > accepted * 1.04; }) ==
            true);
    REQUIRE(journey.Settle() == true);
    CHECK(CompareBaseline(journey, "method", false) == QStringLiteral("Not comparable"));
    CHECK(CompareBaseline(journey, "bias", true) == QStringLiteral("Failed"));
    codeOrNull->SetDraft(original);
    journey.GetScripts().GetSources().NotifyEdited(path);
    REQUIRE(journey.WaitFor([&journey, &sensor, accepted]() {
        return qAbs(journey.GetNumber(sensor) - accepted) < TOLERANCE;
    }) == true);
    REQUIRE(journey.Settle() == true);
    journey.Mark("Energy bias rejected");

    // 8. Another light is another problem, whatever the author allows.
    SaveBaseline(journey, QStringLiteral("Second sensor"));
    journey.SetIntensity(2);
    REQUIRE(journey.WaitFor([&journey, &sensor, accepted]() { return journey.GetNumber(sensor) < accepted; }) == true);
    REQUIRE(journey.Settle() == true);
    CHECK(CompareBaseline(journey, "light", true) == QStringLiteral("Not comparable"));
    journey.Mark("Changed light refused");

    // 9. The records compare without the Editor after the project moved.
    const QString moved = journey.Folder.filePath(QStringLiteral("Moved"));
    REQUIRE(QDir().mkpath(moved) == true);
    REQUIRE(QFile::rename(journey.Project.filePath(QStringLiteral("render-baselines")),
                          QDir(moved).filePath(QStringLiteral("render-baselines"))) == true);
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"),
                       QDir(GetRealTooling().ToolingRoot).filePath(QStringLiteral("scripts/python")));
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(GetRealTooling().PythonPath,
                  {QStringLiteral("-m"),
                   QStringLiteral("ludus_tools"),
                   QStringLiteral("render-graph"),
                   QStringLiteral("compare-results"),
                   QDir(moved).filePath(QStringLiteral("render-baselines/accepted-sensor.json")),
                   QDir(moved).filePath(QStringLiteral("render-baselines/second-sensor.json")),
                   QStringLiteral("--check")});
    REQUIRE(process.waitForFinished(static_cast<int>(JOURNEY_WAIT_MILLISECONDS)) == true);
    const QByteArray report = process.readAll();
    INFO(report.toStdString());
    CHECK(process.exitCode() == 0);
    CHECK(report.contains("Passed") == true);
    journey.Mark("Journey complete");
}
#endif
} // namespace ludus::editor
