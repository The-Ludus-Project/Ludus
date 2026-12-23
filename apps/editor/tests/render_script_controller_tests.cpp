// The live side of render scripts (RS5, issue 3894): real endpoint checks and scheduling over a recorded preview.
#include "internal/render_graph_live_build.h"
#include "internal/render_script_operations.h"
#include "render_script_fixture.h"

#include <QSignalSpy>

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString DRIVER = QStringLiteral("map_exposure");
const QString METER = QStringLiteral("map_color");
const QString CONFIGURATION = QStringLiteral("Default");

RenderScriptCandidate FindCandidate(const RenderScriptController& controller, const QString& port, bool isWrite)
{
    for (const RenderScriptCandidate& candidate : controller.GetCandidates())
    {
        if (candidate.Producer == QStringLiteral("Main/map") && candidate.Port == port && candidate.IsWrite == isWrite)
        {
            return candidate;
        }
    }
    FAIL("The graph offers no such endpoint");
    return {};
}

/// The Main graph drawn by a recorded preview for World A.
struct LiveProject final
{
    QTemporaryDir Folder;
    RenderGraphDocument Document;
    RecordingPreview Preview;
    RenderScriptContext Context;
    uint64 Serial = 0;

    LiveProject()
    {
        WriteGraphProject(QDir(Folder.path()));
        REQUIRE(Document.Load(Folder.filePath(QStringLiteral("graphs/Main")), ROOT_FILE) ==
                RenderGraphDocumentStatus::Ok);
        REQUIRE(Document.SetScriptProject(Folder.path()) == RenderGraphDocumentStatus::Ok);
        Context.ProjectRoot = Folder.path();
        Context.Graph = QStringLiteral("menu");
        Context.Root = ROOT_PATH;
        Context.Configuration = CONFIGURATION;
        Context.Target = {GraphBindingTarget::World, WORLD_A};
        Context.IsDrawing = true;
    }

    void Add(RenderScriptController& inoutController,
             const QString& id,
             const QString& port,
             bool isWrite,
             const QString& trigger,
             const QByteArray& body)
    {
        inoutController.RequestCandidates();
        const bool hasCandidates = QTest::qWaitFor([&inoutController]() { return inoutController.HasCandidates(); },
                                                   CHECK_TIMEOUT_MILLISECONDS);
        INFO(inoutController.GetProblem().toStdString());
        REQUIRE(hasCandidates == true);
        const RenderScriptCandidate candidate = FindCandidate(inoutController, port, isWrite);
        RenderScriptAttachment attachment;
        attachment.Id = id;
        attachment.Source = QStringLiteral("scripts/render/%1.luau").arg(id);
        attachment.Graph = Context.Graph;
        attachment.Root = Context.Root;
        attachment.Configuration = CONFIGURATION;
        attachment.Targets = {{GraphBindingTarget::World, WORLD_A}};
        attachment.Ports = {MakeRenderScriptPort(candidate, id + QStringLiteral("_port"), trigger)};
        RenderGraphSnapshot snapshot = Document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
        QString error;
        const bool isAdded = AddRenderScript(snapshot, ROOT_FILE, attachment, body, error);
        INFO(error.toStdString());
        REQUIRE(isAdded == true);
        REQUIRE(Document.CommitScripts(snapshot, "Add Render Script") == RenderGraphDocumentStatus::Ok);
        inoutController.Refresh();
    }

    /// Replace a callback's draft as the code editor does.
    void Type(RenderScriptController& inoutController, const QString& id, const QString& text)
    {
        QString error;
        const QString path = QStringLiteral("scripts/render/%1.luau").arg(id);
        ScriptCodeDocument* hostOrNull =
            inoutController.GetSources().OpenOrNull(path, Document.GetScripts().NewSources.value(path), error);
        REQUIRE(hostOrNull != nullptr);
        hostOrNull->SetDraft(text.toUtf8());
        inoutController.GetSources().NotifyEdited(path);
    }

    [[nodiscard]] RenderGraphCompletedRender Complete(uint64 revision, uint64 generation = 1)
    {
        RenderGraphCompletedRender completed;
        completed.Serial = ++Serial;
        completed.Generation = generation;
        completed.Revision = revision;
        completed.Samples = 1;
        return completed;
    }
};

[[nodiscard]] float64 GetValue(const RenderScriptController& controller)
{
    const RenderScriptValue* valueOrNull =
        controller.FindValueOrNull(QStringLiteral("Main/map"), QStringLiteral("exposure"));
    return valueOrNull == nullptr ? 0.0 : valueOrNull->Value;
}
} // namespace

TEST_CASE("A script body edit reruns the callback without a graph edit or shader build", "[editor][render-scripts]")
{
    const StandInProvider provider;
    LiveProject project;
    RenderScriptController controller(provider.GetTooling(), project.Document, project.Preview);
    controller.SetContext(project.Context);
    CHECK(controller.GetCheckCount() == 0);
    project.Add(controller,
                DRIVER,
                QStringLiteral("exposure"),
                true,
                QStringLiteral("BeforeRender"),
                "--!strict\napi.WriteFloat32(1, 2)\n");
    controller.PrepareRender(++project.Preview.Revision, 1);
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Live) == true);
    CHECK(GetValue(controller) == 2.0);
    REQUIRE(project.Preview.Values.isEmpty() == false);
    CHECK(project.Preview.Values.last().first().Pass.isEmpty() == false);

    const QByteArray build = ComputeRenderGraphBuildIdentity(project.Document, CONFIGURATION, RenderGraphSource::Draft);
    const uint64 revision = project.Document.GetRevision();
    const uint32 checks = controller.GetCheckCount();
    project.Type(controller, DRIVER, QStringLiteral("--!strict\napi.WriteFloat32(1, 3)\n"));
    REQUIRE(QTest::qWaitFor([&controller]() { return GetValue(controller) == 3.0; }, CHECK_TIMEOUT_MILLISECONDS) ==
            true);
    // The preview reran with the new value; neither the graph nor what its shaders are built from changed.
    CHECK(controller.GetCheckCount() == checks + 1);
    CHECK(project.Document.GetRevision() == revision);
    CHECK(ComputeRenderGraphBuildIdentity(project.Document, CONFIGURATION, RenderGraphSource::Draft) == build);
    CHECK(QFileInfo::exists(project.Folder.filePath(QStringLiteral("scripts"))) == false);

    // A broken body names its line and keeps the accepted version drawing; the next good one replaces it.
    project.Type(controller, DRIVER, QStringLiteral("--!strict\nbroken\n"));
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Problem) == true);
    const RenderScriptRow broken = FindRow(controller, DRIVER);
    REQUIRE(broken.Sites.size() == 1);
    CHECK(broken.Sites.first().Line == 2);
    CHECK(broken.Action == QStringLiteral("GoToCode"));
    CHECK(GetValue(controller) == 3.0);
    project.Type(controller, DRIVER, QStringLiteral("--!strict\napi.WriteFloat32(1, 4)\n"));
    REQUIRE(QTest::qWaitFor([&controller]() { return GetValue(controller) == 4.0; }, CHECK_TIMEOUT_MILLISECONDS) ==
            true);

    // An exposure the graph cannot use is refused with its range, and the authored value draws.
    project.Type(controller, DRIVER, QStringLiteral("--!strict\napi.WriteFloat32(1, 1000)\n"));
    REQUIRE(QTest::qWaitFor(
                [&controller]() { return FindRow(controller, DRIVER).Report.Message.contains(QStringLiteral("1000")); },
                CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(GetValue(controller) == 0.0);
}

TEST_CASE("C++ variable callbacks stay with the Logic window", "[editor][render-scripts]")
{
    LiveProject project;
    const QJsonObject native{
        {QStringLiteral("id"), QStringLiteral("meter")},
        {QStringLiteral("source"), QStringLiteral("render/callbacks/meter.cpp")},
        {QStringLiteral("targets"), QJsonArray{QJsonObject{{QStringLiteral("world"), WORLD_A}}}},
        {QStringLiteral("graph"), project.Context.Graph},
        {QStringLiteral("root"), project.Context.Root},
        {QStringLiteral("configuration"), CONFIGURATION},
        {QStringLiteral("ports"), QJsonArray{}},
        {QStringLiteral("cadence"), QStringLiteral("HostFrame")},
        {QStringLiteral("bindings"), QJsonArray{}},
    };
    const QByteArray sidecar = QJsonDocument(QJsonObject{
                                                 {QStringLiteral("version"), 2},
                                                 {QStringLiteral("variables"), QJsonArray{}},
                                                 {QStringLiteral("attachments"), QJsonArray{native}},
                                             })
                                   .toJson();
    WriteFixture(project.Folder.filePath(GetRenderScriptsFileName()), sidecar);
    REQUIRE(project.Document.SetScriptProject(project.Folder.path()) == RenderGraphDocumentStatus::Ok);
    RenderScriptController controller(ToolingPaths{}, project.Document, project.Preview);
    controller.SetContext(project.Context);
    controller.Refresh();
    // Scripts neither reports it as broken nor drops it from the document.
    CHECK(controller.GetProblem().isEmpty() == true);
    CHECK(controller.GetRows().isEmpty() == true);
    CHECK(project.Document.GetScripts().Metadata.contains("meter.cpp") == true);
}

TEST_CASE("A saved script body runs from its file, not from the text it was added with", "[editor][render-scripts]")
{
    const StandInProvider provider;
    LiveProject project;
    RenderScriptController controller(provider.GetTooling(), project.Document, project.Preview);
    controller.SetContext(project.Context);
    project.Add(controller,
                DRIVER,
                QStringLiteral("exposure"),
                true,
                QStringLiteral("Activated"),
                "--!strict\napi.WriteFloat32(1, 2)\n");
    project.Type(controller, DRIVER, QStringLiteral("--!strict\napi.WriteFloat32(1, 3)\n"));
    QStringList files;
    REQUIRE(project.Document.Save(files) == RenderGraphDocumentStatus::Ok);
    QString error;
    REQUIRE(controller.GetSources().Save(error) == true);
    REQUIRE(controller.GetSources().IsDirty() == false);

    // A new activation checks the script again, now with nothing unsaved.
    const uint32 checks = controller.GetCheckCount();
    controller.RestartTarget();
    REQUIRE(QTest::qWaitFor([&controller, checks]() { return controller.GetCheckCount() > checks; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.IsChecking() == false; }, CHECK_TIMEOUT_MILLISECONDS) ==
            true);
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Live) == true);
    CHECK(GetValue(controller) == 3.0);
}

TEST_CASE("World A to B to A starts a new activation and drops the results of the old one", "[editor][render-scripts]")
{
    const StandInProvider provider;
    LiveProject project;
    RenderScriptController controller(provider.GetTooling(), project.Document, project.Preview);
    controller.SetContext(project.Context);
    project.Add(controller,
                METER,
                QStringLiteral("color"),
                false,
                QStringLiteral("OnDemand"),
                "--!strict\napi.Report(event.Results[1])\n");
    const uint64 first = ++project.Preview.Revision;
    controller.PrepareRender(first, 1);
    REQUIRE(WaitForState(controller, METER, RenderScriptState::Pending) == true);
    QString error;
    REQUIRE(QTest::qWaitFor([&controller, &error]() { return controller.Run(METER, error); },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    const RenderGraphCompletedRender completedA = project.Complete(first);
    controller.OfferResults(completedA);
    REQUIRE(project.Preview.Reads.size() == 1);

    RenderScriptContext other = project.Context;
    other.Target.Path = WORLD_B;
    controller.SetContext(other);
    CHECK(project.Preview.CancelledReads == project.Preview.Reads);
    REQUIRE(WaitForState(controller, METER, RenderScriptState::Inactive) == true);
    CHECK(FindRow(controller, METER).IsEligible == false);
    CHECK(controller.Run(METER, error) == false);
    CHECK(error.isEmpty() == false);

    controller.SetContext(project.Context);
    const uint64 second = ++project.Preview.Revision;
    controller.PrepareRender(second, 1);
    REQUIRE(WaitForState(controller, METER, RenderScriptState::Pending) == true);
    // The copy ordered before the switch arrives now, and changes nothing.
    controller.AcceptResults(
        { .Request = project.Preview.Reads.first(), .Producer = completedA, .Values = {9.0}, .Problem = {} });
    CHECK(FindRow(controller, METER).Report.Runs == 0);

    REQUIRE(QTest::qWaitFor([&controller, &error]() { return controller.Run(METER, error); },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    const RenderGraphCompletedRender completed = project.Complete(second);
    controller.OfferResults(completed);
    REQUIRE(project.Preview.Reads.size() == 2);
    controller.AcceptResults(
        { .Request = project.Preview.Reads.last(), .Producer = completed, .Values = {0.25}, .Problem = {} });
    REQUIRE(QTest::qWaitFor([&controller]() { return FindRow(controller, METER).Report.Runs == 1; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    const RenderScriptRow row = FindRow(controller, METER);
    CHECK(row.Report.Values == QVector<float64>{0.25});
    CHECK(row.Report.Reports == QVector<float64>{0.25});
    CHECK(row.Report.Producer.Revision == second);
}

TEST_CASE("A failing callback suspends only itself, and a shader rebuild keeps the live values",
          "[editor][render-scripts]")
{
    const StandInProvider provider;
    LiveProject project;
    RenderScriptController controller(provider.GetTooling(), project.Document, project.Preview);
    controller.SetContext(project.Context);
    project.Add(controller,
                DRIVER,
                QStringLiteral("exposure"),
                true,
                QStringLiteral("BeforeRender"),
                "--!strict\napi.WriteFloat32(1, 2)\n");
    controller.PrepareRender(++project.Preview.Revision, 1);
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Live) == true);

    // A replacement generation starts with the values; a shader that fails never activates one, so nothing changes.
    const qsizetype renders = project.Preview.Values.size();
    controller.AcceptGeneration(2);
    REQUIRE(project.Preview.Values.size() == renders + 1);
    CHECK(project.Preview.Values.last().first().Value == 2.0);
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Live) == true);

    project.Type(controller, DRIVER, QStringLiteral("--!strict\nerror(\"no\")\n"));
    REQUIRE(WaitForState(controller, DRIVER, RenderScriptState::Suspended) == true);
    CHECK(FindRow(controller, DRIVER).Report.Message.isEmpty() == false);
    CHECK(GetValue(controller) == 2.0);

    controller.SetBypassed(DRIVER, true);
    CHECK(GetValue(controller) == 0.0);
    CHECK(project.Preview.Values.last().isEmpty() == true);
}

TEST_CASE("Without the script provider authoring works and names its setup", "[editor][render-scripts]")
{
    const StandInProvider provider(false);
    LiveProject project;
    RenderScriptController controller(provider.GetTooling(), project.Document, project.Preview);
    controller.SetContext(project.Context);
    project.Add(controller,
                DRIVER,
                QStringLiteral("exposure"),
                true,
                QStringLiteral("BeforeRender"),
                "--!strict\napi.WriteFloat32(1, 2)\n");
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.GetSetupCommands().isEmpty() == false; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(controller.GetSetupCommands().first().contains(QStringLiteral("script-provider bootstrap")) == true);
    CHECK(controller.GetSetupMessage().isEmpty() == false);
    CHECK(GetValue(controller) == 0.0);
    CHECK(FindRow(controller, DRIVER).IsEligible == true);
}

TEST_CASE("An external edit of a callback draft is a conflict until the author chooses", "[editor][render-scripts]")
{
    const QTemporaryDir project;
    const QString path = QStringLiteral("scripts/render/hold.luau");
    WriteFixture(project.filePath(path), "first");
    RenderScriptSources sources;
    sources.SetProject(project.path());
    QString error;
    ScriptCodeDocument* hostOrNull = sources.OpenOrNull(path, {}, error);
    REQUIRE(hostOrNull != nullptr);

    // A clean draft follows the file.
    WriteFixture(project.filePath(path), "second");
    CHECK(sources.RefreshFromDisk() == true);
    CHECK(hostOrNull->GetDraft() == "second");

    hostOrNull->SetDraft("mine second");
    CHECK(sources.IsDirty() == true);
    CHECK(sources.GetDrafts().value(path) == QStringLiteral("mine second"));
    WriteFixture(project.filePath(path), "theirs");
    CHECK(sources.RefreshFromDisk() == true);
    CHECK(sources.HasConflict(path) == true);
    CHECK(sources.Save(error) == false);
    CHECK(error.contains(QStringLiteral("Keep My Version")) == true);
    CHECK(ReadFixture(project.filePath(path)) == "theirs");
    CHECK(hostOrNull->GetDraft() == "mine second");
    SECTION("Keep My Version")
    {
        REQUIRE(sources.SaveOver(path, error) == true);
        CHECK(ReadFixture(project.filePath(path)) == "mine second");
    }
    SECTION("Reload File")
    {
        REQUIRE(sources.Reload(path, error) == true);
        CHECK(hostOrNull->GetDraft() == "theirs");
    }
    CHECK(sources.HasConflict(path) == false);
    CHECK(sources.IsDirty() == false);
}

TEST_CASE("The draft of an undone Add is neither unsaved work nor written", "[editor][render-scripts]")
{
    const QTemporaryDir project;
    const QString path = QStringLiteral("scripts/render/hold.luau");
    RenderScriptSources sources;
    sources.SetProject(project.path());
    sources.SetAttached({path});
    QString error;
    ScriptCodeDocument* hostOrNull = sources.OpenOrNull(path, "template", error);
    REQUIRE(hostOrNull != nullptr);
    hostOrNull->SetDraft("mine template");
    CHECK(sources.IsDirty() == true);
    sources.SetAttached({});
    CHECK(sources.IsDirty() == false);
    REQUIRE(sources.Save(error) == true);
    CHECK(QFileInfo::exists(project.filePath(path)) == false);
    // Redo brings the same text back; adding another script under the name starts from its own template.
    CHECK(sources.OpenOrNull(path, "template", error)->GetDraft() == "mine template");
    CHECK(sources.OpenOrNull(path, "other", error)->GetDraft() == "other");
}
#endif
} // namespace ludus::editor
