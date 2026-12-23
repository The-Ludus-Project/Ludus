// RV4 acceptance in the real main window with an installed SDK: create, edit, build, run, debug, cancel, repair and
// reload a C++ render callback of a clean project. Hidden, because it configures and compiles a project. Run it with
// LUDUS_SETUP_TEST_SDK=<prefix> and, for pictures, LUDUS_CALLBACK_JOURNEY_CAPTURE=<folder>.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_keymap.h"
#include "internal/controller.h"
#include "internal/error_list.h"
#include "internal/main_window.h"
#include "internal/render_callback_dialogs.h"
#include "internal/render_callback_panel.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>

#include <cstdio>

using namespace ludus::editor;

#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
namespace
{
using ludus::foundation::int32;
using ludus::foundation::int64;

constexpr int64 JOURNEY_DEADLINE_MILLISECONDS = 240000;
constexpr int WAIT_STEP_MILLISECONDS = 10;
/// Status bar and Error List updates coalesce for less than this.
constexpr int SETTLE_MILLISECONDS = 400;
constexpr int WINDOW_WIDTH = 1500;
constexpr int WINDOW_HEIGHT = 900;

template <typename Predicate>
[[nodiscard]] bool WaitFor(Predicate&& predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (predicate() == false && timer.elapsed() < JOURNEY_DEADLINE_MILLISECONDS)
    {
        QTest::qWait(WAIT_STEP_MILLISECONDS);
    }
    return predicate();
}

/// Press button in the next message box and keep its text.
void AnswerNext(const QString& button, QString& outText, QObject& inoutContext)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, button, &outText]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            return;
        }
        timer->deleteLater();
        outText = boxOrNull->text() + QLatin1Char('\n') + boxOrNull->informativeText();
        for (QAbstractButton* choice : boxOrNull->buttons())
        {
            if (choice->text().remove(QLatin1Char('&')) == button)
            {
                choice->click();
                return;
            }
        }
        boxOrNull->reject();
    });
    timer->start(WAIT_STEP_MILLISECONDS);
}

/// The window and the parts of it that the author uses.
class Journey final
{
public:
    Journey(EditorController& inoutController, MainWindow& inoutWindow)
        : mController(inoutController), mWindow(inoutWindow), mPanel(inoutWindow.findChild<RenderCallbackPanel*>()),
          mCode(inoutWindow.findChild<CodeEditorArea*>()),
          mCaptures(qEnvironmentVariable("LUDUS_CALLBACK_JOURNEY_CAPTURE"))
    {
        REQUIRE(mPanel != nullptr);
        REQUIRE(mCode != nullptr);
        QObject::connect(&mController,
                         &EditorController::RenderCallbackBuildFinished,
                         &mWindow,
                         [this](const RenderCallbackBuildResult& result) {
                             mResult = result;
                             mIsBuildFinished = true;
                         });
    }

    /// Choose Build & Apply and wait for the build and for the values it leads to.
    void Build()
    {
        Press("renderCallbackBuild");
        REQUIRE(WaitFor([this]() { return mIsBuildFinished; }) == true);
        REQUIRE(WaitFor([this]() {
                    return mPanel->GetPreview().GetState() != RenderCallbackPreviewState::Checking &&
                           mPanel->GetPreview().GetState() != RenderCallbackPreviewState::Running;
                }) == true);
        // The tool process ends shortly after its result.
        REQUIRE(WaitFor([this]() { return mController.CanBuildRenderCallbacks(); }) == true);
        INFO(mResult.Message.toStdString());
        INFO(mResult.Output.toStdString());
        INFO(mPanel->GetStatus().toStdString());
        CHECK(mPanel->GetStatus().isEmpty() == false);
    }

    void Press(const char* name)
    {
        QPushButton* button = mPanel->findChild<QPushButton*>(QString::fromLatin1(name));
        REQUIRE(button != nullptr);
        REQUIRE(WaitFor([button]() { return button->isEnabled(); }) == true);
        mIsBuildFinished = false;
        button->click();
    }

    void Trigger(const char* name)
    {
        QAction* action = mPanel->findChild<QAction*>(QString::fromLatin1(name));
        REQUIRE(action != nullptr);
        REQUIRE(WaitFor([action]() { return action->isEnabled(); }) == true);
        action->trigger();
    }

    /// Type into the open source as an author does, leaving it unsaved.
    void Replace(const QString& before, const QString& after)
    {
        CodeEditor& editor = mCode->GetActiveTabOrNull()->GetEditor();
        const qsizetype start = editor.toPlainText().indexOf(before);
        INFO(before.toStdString());
        REQUIRE(start >= 0);
        QTextCursor cursor(editor.document());
        cursor.setPosition(static_cast<int>(start));
        cursor.setPosition(static_cast<int>(start + before.size()), QTextCursor::KeepAnchor);
        cursor.insertText(after);
    }

    [[nodiscard]] QString GetAverage() const
    {
        return mPanel->GetPreview().DescribeValue(QStringLiteral("meter_average"));
    }

    void Capture(const QString& name) const
    {
        if (mCaptures.isEmpty() == false)
        {
            QTest::qWait(SETTLE_MILLISECONDS);
            REQUIRE(QDir().mkpath(mCaptures) == true);
            REQUIRE(mWindow.grab().save(QDir(mCaptures).filePath(name + QStringLiteral(".png"))) == true);
        }
    }

    void Report(const char* name) const
    {
        static_cast<void>(std::fprintf(stderr,
                                       "%s: configure %d ms, build %d ms\n",
                                       name,
                                       mResult.Build.ConfigureMilliseconds,
                                       mResult.Build.BuildMilliseconds));
    }

    [[nodiscard]] RenderCallbackPanel& GetPanel() const
    {
        return *mPanel;
    }
    [[nodiscard]] CodeEditorArea& GetCode() const
    {
        return *mCode;
    }
    [[nodiscard]] const RenderCallbackBuildResult& GetResult() const
    {
        return mResult;
    }

private:
    EditorController& mController;
    MainWindow& mWindow;
    RenderCallbackPanel* mPanel;
    CodeEditorArea* mCode;
    QString mCaptures;
    RenderCallbackBuildResult mResult;
    bool mIsBuildFinished = false;
};

void RunTool(const ToolingPaths& paths, const QStringList& arguments, const QByteArray& input)
{
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"),
                       QDir(paths.ToolingRoot).filePath(QStringLiteral("scripts/python")));
    process.setProcessEnvironment(environment);
    process.start(paths.PythonPath, QStringList{QStringLiteral("-m"), QStringLiteral("ludus_tools")} + arguments);
    REQUIRE(process.waitForStarted() == true);
    process.write(input);
    process.closeWriteChannel();
    REQUIRE(process.waitForFinished(static_cast<int>(JOURNEY_DEADLINE_MILLISECONDS)) == true);
    INFO(process.readAllStandardError().toStdString());
    REQUIRE(process.exitCode() == 0);
}

/// Error List rows of one producer, as the window shows them.
[[nodiscard]] int32 CountEntries(const RenderCallbackPanel& panel)
{
    return static_cast<int32>(panel.GetEntries().size());
}
} // namespace

TEST_CASE("The editor creates, builds, debugs, repairs and reloads a C++ render callback", "[.render-callback-journey]")
{
    const QString sdk = qEnvironmentVariable("LUDUS_SETUP_TEST_SDK");
    REQUIRE(sdk.isEmpty() == false);
    CodeKeymap().SetActiveProfile(CodeKeymapProfile::Ludus);
    const QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    ToolingPaths paths;
    paths.PythonPath = QDir(root).filePath(QStringLiteral("out/host-tools/venv/bin/python"));
    paths.AdapterPath = QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py"));
    paths.ToolingRoot = root;
    EditorController controller(paths, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);

    // A clean project, created by the Editor and verified against the installed SDK.
    const QString project = QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/Callback Game");
    ProjectCreationOptions creation;
    creation.Destination = project;
    creation.Name = QStringLiteral("CallbackGame");
    creation.Sdk = sdk;
    controller.CreateProject(creation);
    REQUIRE(WaitFor([&]() {
                return controller.State().Result.Kind != Outcome::None && controller.Caps().CanCloseImmediately == true;
            }) == true);
    INFO(controller.JobDetails().toStdString());
    REQUIRE(controller.State().Result.Kind == Outcome::Success);

    // Its World and bound graph come from the operations behind New World, New Render Graph and Project Settings.
    REQUIRE(QFile::copy(root + QStringLiteral("/tests/fixtures/first_play/first-play.world.json"),
                        project + QStringLiteral("/main.world.json")) == true);
    REQUIRE(QDir(project).mkpath(QStringLiteral("graphs")) == true);
    RunTool(paths,
            {QStringLiteral("render-graph"), QStringLiteral("new"), project + QStringLiteral("/graphs/main")},
            {});
    RunTool(paths,
            {QStringLiteral("render-graph"), QStringLiteral("save-bindings"), QStringLiteral("--project=") + project},
            QByteArrayLiteral("{\"version\":1,\"graphs\":{\"main\":\"graphs/main/main.lurender.json\"},\"targets\":[],"
                              "\"shared\":{\"allowed\":[\"main\"],\"default\":{\"graph\":\"main\","
                              "\"configuration\":\"Default\"}}}"));

    // Everything from here on uses the window.
    Journey journey(controller, window);
    window.findChild<QAction*>(QStringLiteral("view.logic"))->trigger();
    REQUIRE(window.findChild<QDockWidget*>(QStringLiteral("renderCallbacksDock"))->isVisible() == true);
    journey.Trigger("renderCallback.refresh");
    REQUIRE(WaitFor([&journey]() {
                return journey.GetPanel().GetStatus().contains(QStringLiteral("Choose New C++ Callback")) == true;
            }) == true);
    journey.Press("renderCallbackNew");
    RenderCallbackDialog* dialog = journey.GetPanel().findChild<RenderCallbackDialog*>();
    REQUIRE(dialog != nullptr);
    dialog->findChild<QLineEdit*>(QStringLiteral("renderCallbackId"))->setText(QStringLiteral("meter"));
    journey.Capture(QStringLiteral("1-new-callback"));
    dialog->Submit();
    const QString source = project + QStringLiteral("/render/callbacks/meter.cpp");
    REQUIRE(WaitFor([&]() {
                const CodeDocumentTab* tabOrNull = journey.GetCode().GetActiveTabOrNull();
                return tabOrNull != nullptr && tabOrNull->GetPath() == source;
            }) == true);

    // Cold build, first result and trace. Trust is asked once.
    QString question;
    AnswerNext(QStringLiteral("Trust and Build"), question, window);
    journey.Build();
    CHECK(question.contains(QStringLiteral("trust")) == true);
    INFO(journey.GetPanel().GetStatus().toStdString());
    REQUIRE(journey.GetAverage() == QStringLiteral("4.5"));
    CHECK(journey.GetResult().Build.IsCold == true);
    CHECK(journey.GetPanel().GetPreview().GetTrace().isEmpty() == false);
    journey.Report("cold");
    journey.Capture(QStringLiteral("2-first-result"));

    // An unsaved edit is saved, compiled alone and applied. Values with an unchanged declaration stay.
    const QString result = QStringLiteral("static_cast<ludus::foundation::float32>(result)");
    const QString doubled = QStringLiteral("static_cast<ludus::foundation::float32>(result * 2.0)");
    journey.Replace(result, doubled);
    CHECK(journey.GetCode().HasDirtyBuffers() == true);
    journey.Build();
    CHECK(journey.GetCode().HasDirtyBuffers() == false);
    CHECK(journey.GetAverage() == QStringLiteral("9"));
    CHECK(journey.GetResult().Build.IsCold == false);
    CHECK(journey.GetPanel().GetStatus().contains(QStringLiteral("Kept")) == true);
    CHECK(journey.GetPanel().GetStatus().contains(QStringLiteral("Reset")) == false);
    journey.Report("incremental");
    journey.Build();
    CHECK(journey.GetResult().Build.IsReused == true);
    journey.Report("unchanged");

    // A compile error keeps the last build and leads to its own source line.
    journey.Replace(QStringLiteral("return Succeed();"), QStringLiteral("return Succed();"));
    journey.Build();
    CHECK(journey.GetResult().Code == ResultCode::BuildFailed);
    CHECK(journey.GetAverage() == QStringLiteral("9"));
    REQUIRE(CountEntries(journey.GetPanel()) > 0);
    CHECK(journey.GetPanel().GetEntries().first().File == QStringLiteral("render/callbacks/meter.cpp"));
    journey.GetPanel().ActivateEntry(0);
    CodeEditor& editor = journey.GetCode().GetActiveTabOrNull()->GetEditor();
    CHECK(editor.textCursor().block().text().contains(QStringLiteral("Succed")) == true);
    journey.Capture(QStringLiteral("3-compile-error"));

    // Cancel leaves the values as they were. The repaired source builds afterwards.
    journey.Replace(QStringLiteral("return Succed();"), QStringLiteral("return  Succeed();"));
    QTimer cancelTimer;
    QObject::connect(&cancelTimer, &QTimer::timeout, &window, [&journey, &cancelTimer]() {
        QPushButton* cancel = journey.GetPanel().findChild<QPushButton*>(QStringLiteral("renderCallbackCancel"));
        if (cancel->isEnabled() == true)
        {
            cancelTimer.stop();
            cancel->click();
        }
    });
    cancelTimer.start(0);
    journey.Build();
    CHECK(journey.GetResult().IsCancelled == true);
    CHECK(journey.GetAverage() == QStringLiteral("9"));
    journey.Build();
    INFO(journey.GetPanel().GetStatus().toStdString());
    CHECK(journey.GetResult().IsSuccessful == true);
    CHECK(CountEntries(journey.GetPanel()) == 0);
    QTest::qWait(SETTLE_MILLISECONDS);
    CHECK(window.findChild<ErrorList*>()->GetCount(ErrorListSeverity::Error) == 0);

    // A crash while the candidate evaluates never reaches the Editor or replaces the accepted build.
    journey.Replace(QStringLiteral("return  Succeed();"), QStringLiteral("__builtin_trap();"));
    journey.Build();
    CHECK(journey.GetAverage() == QStringLiteral("9"));
    CHECK(journey.GetPanel().GetStatus().contains(QStringLiteral("last accepted build stays active")) == true);
    journey.Capture(QStringLiteral("4-crash-kept-result"));

    // A reported failure is a status with a source line, and its previous output stays visible.
    journey.Replace(QStringLiteral("__builtin_trap();"),
                    QStringLiteral("return Fail(Outcome::InvalidInput, \"The scale is not calibrated.\");"));
    journey.Build();
    REQUIRE(CountEntries(journey.GetPanel()) == 1);
    CHECK(journey.GetPanel().GetEntries().first().Description.contains(QStringLiteral("not calibrated")) == true);
    CHECK(journey.GetPanel().GetEntries().first().File.endsWith(QStringLiteral("meter.cpp")) == true);
    journey.Capture(QStringLiteral("5-structured-failure"));
    journey.Replace(QStringLiteral("return Fail(Outcome::InvalidInput, \"The scale is not calibrated.\");"),
                    QStringLiteral("return Succeed();"));
    journey.Build();
    CHECK(journey.GetAverage() == QStringLiteral("9"));

    // The same callbacks, registered statically as a player does, produce the same bytes.
    QSignalSpy checked(&journey.GetPanel().GetPreview(), &RenderCallbackPreview::PlayerPathChecked);
    journey.Trigger("renderCallback.checkPlayer");
    REQUIRE(WaitFor([&checked]() { return checked.isEmpty() == false; }) == true);
    INFO(checked.first().at(1).toString().toStdString());
    CHECK(checked.first().at(0).toBool() == true);
    journey.Capture(QStringLiteral("6-player-comparison"));

    // Another unit is another contract. The edit names the value that it resets and waits for consent.
    REQUIRE(journey.GetPanel().SelectItem(QStringLiteral("meter_scale")) == true);
    journey.Trigger("renderCallback.edit");
    RenderVariableDialog* variable = journey.GetPanel().findChild<RenderVariableDialog*>();
    REQUIRE(variable != nullptr);
    variable->findChild<QLineEdit*>(QStringLiteral("renderVariableUnit"))->setText(QStringLiteral("EV"));
    variable->findChild<QLineEdit*>(QStringLiteral("renderVariableDefault"))->setText(QStringLiteral("2"));
    question.clear();
    AnswerNext(QStringLiteral("Change Declarations"), question, window);
    variable->Submit();
    REQUIRE(WaitFor([&question]() { return question.isEmpty() == false; }) == true);
    CHECK(question.contains(QStringLiteral("meter_scale")) == true);
    REQUIRE(WaitFor([&]() {
                return journey.GetPanel().GetStatus().contains(QStringLiteral("Choose Build & Apply")) == true;
            }) == true);
    journey.Build();
    CHECK(journey.GetPanel().GetStatus().contains(QStringLiteral("Reset meter_scale")) == true);
    CHECK(journey.GetAverage() == QStringLiteral("18"));
    journey.Capture(QStringLiteral("7-intentional-reset"));

    // A generated line leads to its owner.
    const QString view = project + QStringLiteral("/.ludus/render-callbacks/") + controller.State().Saved.Preset +
                         QStringLiteral("/generated/include/ludus_render/meter.hpp");
    REQUIRE(QFileInfo::exists(view) == true);
    QFile header(view);
    REQUIRE(header.open(QIODevice::ReadOnly) == true);
    const QStringList lines = QString::fromUtf8(header.readAll()).split(QLatin1Char('\n'));
    const int32 line =
        static_cast<int32>(lines.indexOf(QStringLiteral("[[nodiscard]] Status Evaluate(const Inputs& inputs,"))) + 1;
    REQUIRE(line > 0);
    CHECK(journey.GetPanel().OpenGeneratedReference(view, line) == true);
    CHECK(journey.GetCode().GetActiveTabOrNull()->GetPath() == source);

    // Reopening reads declarations only. The next build reuses the published programs.
    const QString descriptor = controller.State().DescriptorPath;
    REQUIRE(controller.CloseProject() == true);
    CHECK(journey.GetPanel().GetPreview().GetState() == RenderCallbackPreviewState::Empty);
    controller.OpenProject(descriptor);
    REQUIRE(WaitFor([&]() {
                return controller.State().Document == DocumentState::ProjectLoaded &&
                       controller.CanBuildRenderCallbacks() == true;
            }) == true);
    REQUIRE(WaitFor([&]() { return journey.GetPanel().SelectItem(QStringLiteral("meter")); }) == true);
    CHECK(journey.GetPanel().GetPreview().GetState() == RenderCallbackPreviewState::Empty);
    journey.Build();
    CHECK(journey.GetResult().Build.IsReused == true);
    CHECK(journey.GetAverage() == QStringLiteral("18"));
    journey.Report("reopened");
    journey.Capture(QStringLiteral("8-reopened"));
}
#endif
