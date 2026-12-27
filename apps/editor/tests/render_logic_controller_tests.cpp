// Live variables and events (RV3, issue 3919): what runs, what is reused, and what a failed edit, a replay or another
// target leaves alone. The project tools, scheduler and Editor session are the real ones.
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_variables.h"
#include "internal/render_logic_catalog.h"
#include "render_script_fixture.h"

#include <QGuiApplication>

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString CONFIGURATION = QStringLiteral("Default");
const QString SUN = QStringLiteral("sun");
const QString BASE = QStringLiteral("Base");
const QString GAIN = QStringLiteral("Gain");
const QString EXPOSURE = QStringLiteral("Exposure");
const QString POWER = QStringLiteral("Power");
const QString SCALE = QStringLiteral("scale_light");
const QString SUPPLY = QStringLiteral("supply_exposure");
const QString METER = QStringLiteral("sum_sensor");

[[nodiscard]] QJsonObject MakeWorld(float64 intensity, float64 height = 1)
{
    const QJsonObject sun{
        {QStringLiteral("id"), SUN},
        {QStringLiteral("name"), QStringLiteral("Sun")},
        {QStringLiteral("components"),
         QJsonObject{{QStringLiteral("light"), QJsonObject{{QStringLiteral("intensity"), intensity}}},
                     {QStringLiteral("transform"), QJsonObject{{QStringLiteral("y"), height}}}}},
    };
    return {{QStringLiteral("version"), 1}, {QStringLiteral("entities"), QJsonArray{sun}}};
}

struct LogicProject final
{
    StandInProvider Provider;
    QTemporaryDir Folder;
    RenderGraphDocument Document;
    RecordingPreview Preview;
    RenderScriptContext Context;
    RenderScriptController Controller{Provider.GetTooling(), Document, Preview};
    uint64 Serial = 0;

    LogicProject()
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
        Controller.SetContext(Context);
        Controller.SetSources(MakeWorld(2), {});
        Controller.RequestCandidates();
        REQUIRE(QTest::qWaitFor([this]() { return Controller.HasCandidates(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
    }

    [[nodiscard]] RenderLogicSession& GetLogic()
    {
        return Controller.GetLogic();
    }
    [[nodiscard]] RenderVariable MakeVariable(const QString& id) const
    {
        RenderVariable variable;
        variable.Id = id;
        variable.Namespace = QStringLiteral("Project");
        variable.Name = id;
        return variable;
    }
    /// Make one candidate edit of the sidecar as the actions do.
    template <typename Edit>
    void Change(const Edit& edit)
    {
        RenderGraphSnapshot draft = Document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
        QString error;
        const bool isEdited = edit(draft, error);
        INFO(error.toStdString());
        REQUIRE(isEdited == true);
        REQUIRE(Document.CommitScripts(draft, "Edit") == RenderGraphDocumentStatus::Ok);
        Controller.Refresh();
    }
    void AddEvent(const QString& id,
                  const QString& operation,
                  const QVector<RenderEventBinding>& bindings,
                  const QString& cadence,
                  const QString& port = {})
    {
        RenderEvent event;
        event.Attachment.Id = id;
        event.Attachment.Source = QStringLiteral("scripts/render/%1.luau").arg(id);
        event.Attachment.Graph = Context.Graph;
        event.Attachment.Root = Context.Root;
        event.Attachment.Configuration = CONFIGURATION;
        event.Attachment.Targets = {Context.Target};
        event.Attachment.HasVariableBindings = true;
        event.Bindings = bindings;
        if (port.isEmpty() == true)
        {
            event.Attachment.Cadence = cadence;
        }
        for (const RenderScriptCandidate& candidate : Controller.GetCandidates())
        {
            if (port.isEmpty() == false && candidate.Producer == QStringLiteral("Main/map") && candidate.Port == port)
            {
                event.Attachment.Ports = {MakeRenderScriptPort(candidate, id + QStringLiteral("_port"), cadence)};
            }
        }
        REQUIRE(event.Attachment.Ports.isEmpty() == port.isEmpty());
        const QByteArray source = MakeRenderLogicSource(operation, event, {}, {QStringLiteral("Float32")});
        REQUIRE(source.isEmpty() == false);
        Change([&event, &source](RenderGraphSnapshot& inoutDraft, QString& outError) {
            return AddRenderEvent(inoutDraft, ROOT_FILE, event, source, outError);
        });
    }
    void AddVariable(const RenderVariable& variable)
    {
        Change([&variable](RenderGraphSnapshot& inoutDraft, QString& outError) {
            return AddRenderVariable(inoutDraft.Scripts, variable, outError);
        });
    }
    /// Base follows the Sun; Exposure = Base * Gain; Exposure supplies the ToneMap.
    void AddExposureDriver()
    {
        RenderVariable base = MakeVariable(BASE);
        base.Field =
        {
            .Variable = BASE,
            .Entity = SUN,
            .Component = QStringLiteral("light"),
            .Field = QStringLiteral("intensity"),
        };
        AddVariable(base);
        RenderVariable gain = MakeVariable(GAIN);
        gain.Default = 0.5;
        AddVariable(gain);
        AddVariable(MakeVariable(EXPOSURE));
        AddEvent(SCALE,
                 QStringLiteral("Multiply"),
                 {{BASE, RenderVariableAccess::Read},
                  {GAIN, RenderVariableAccess::Read},
                  {EXPOSURE, RenderVariableAccess::Write}},
                 QStringLiteral("InputsChanged"));
        AddEvent(SUPPLY,
                 QStringLiteral("Supply"),
                 {{EXPOSURE, RenderVariableAccess::Read}},
                 QStringLiteral("BeforeRender"),
                 QStringLiteral("exposure"));
        Render(QStringLiteral("Camera moved"));
        REQUIRE(WaitForValue(1) == true);
    }
    void Render(const QString& cause, bool hasMovedCamera = false)
    {
        Controller.PrepareRender(++Preview.Revision, 1, cause, hasMovedCamera);
    }
    [[nodiscard]] float64 GetValue() const
    {
        const RenderScriptValue* valueOrNull =
            Controller.FindValueOrNull(QStringLiteral("Main/map"), QStringLiteral("exposure"));
        return valueOrNull == nullptr ? 0.0 : valueOrNull->Value;
    }
    [[nodiscard]] bool WaitForValue(float64 value)
    {
        const bool isReached =
            QTest::qWaitFor([this, value]() { return GetValue() == value; }, CHECK_TIMEOUT_MILLISECONDS);
        UNSCOPED_INFO("value " << GetValue() << ", problem " << Controller.GetProblem().toStdString() << ", draft "
                               << QJsonDocument(GetLogic().GetDraftProblem()).toJson().toStdString());
        for (const RenderLogicReport& report : GetLogic().GetEvents())
        {
            UNSCOPED_INFO(report.Id.toStdString() << ": " << DescribeRenderLogicState(report.State).toStdString() << " "
                                                  << report.Message.toStdString() << " runs " << report.Runs);
        }
        return isReached;
    }
    void Type(const QString& id, const QByteArray& text)
    {
        QString error;
        const QString path = QStringLiteral("scripts/render/%1.luau").arg(id);
        ScriptCodeDocument* hostOrNull =
            Controller.GetSources().OpenOrNull(path, Document.GetScripts().NewSources.value(path), error);
        REQUIRE(hostOrNull != nullptr);
        hostOrNull->SetDraft(text);
        Controller.GetSources().NotifyEdited(path);
    }
    void WaitForCheck(uint32 previous)
    {
        REQUIRE(QTest::qWaitFor(
                    [this, previous]() {
                        return Controller.GetCheckCount() > previous && Controller.IsChecking() == false &&
                               GetLogic().IsPreparingDraft() == false;
                    },
                    CHECK_TIMEOUT_MILLISECONDS) == true);
    }
    void Complete(uint64 revision, const QVector<float64>& values, uint64 generation = 1)
    {
        RenderGraphCompletedRender completed;
        completed.Serial = ++Serial;
        completed.Generation = generation;
        completed.Revision = revision;
        completed.Samples = 1;
        const qsizetype reads = Preview.Reads.size();
        Controller.OfferResults(completed);
        REQUIRE(Preview.Reads.size() == reads + 1);
        Controller.AcceptResults(
            { .Request = Preview.Reads.last(), .Producer = completed, .Values = values, .Problem = {} });
    }
};
} // namespace

TEST_CASE("An exposure driver without handwritten code follows its light and nothing else", "[editor][render-logic]")
{
    LogicProject project;
    project.AddExposureDriver();
    RenderLogicSession& logic = project.GetLogic();
    const RenderLogicValue exposure = logic.GetVariable(EXPOSURE);
    CHECK(exposure.State == RenderLogicState::Current);
    CHECK(exposure.Writer == SCALE);
    CHECK(exposure.Bytes == 4);
    CHECK(exposure.Source.Frame != 0);
    CHECK(logic.GetEvent(SCALE).Inputs == QVector<float64>{2, 0.5});
    CHECK(logic.GetEvent(SCALE).LatencyMilliseconds >= 0);
    CHECK(logic.GetEvent(SCALE).Bytes == 12);

    // The light changes: its cause reaches the event, the variable and the render.
    project.Controller.SetSources(MakeWorld(6), {});
    project.Render(QStringLiteral("World changed"));
    REQUIRE(project.WaitForValue(3) == true);
    CHECK(logic.GetEvent(SCALE).Reason.contains(QStringLiteral("Sun")) == true);
    CHECK(logic.GetVariable(BASE).Text == QStringLiteral("6"));

    // Moving the camera or the light's place changes no input, so the last result is reused and says why.
    const uint64 runs = logic.GetEvent(SCALE).Runs;
    const uint64 reused = logic.GetEvent(SCALE).Reused;
    project.Render(QStringLiteral("Camera moved"), true);
    project.Controller.SetSources(MakeWorld(6, 5), {});
    project.Render(QStringLiteral("World changed"));
    REQUIRE(QTest::qWaitFor([&logic, reused]() { return logic.GetEvent(SCALE).Reused >= reused + 2; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(logic.GetEvent(SCALE).Runs == runs);
    CHECK(logic.GetEvent(SCALE).SkipReason.isEmpty() == false);
    CHECK(project.GetValue() == 3.0);
}

TEST_CASE("Label and body edits build no shaders, and an idle preview runs nothing", "[editor][render-logic]")
{
    LogicProject project;
    project.AddExposureDriver();
    RenderLogicSession& logic = project.GetLogic();
    const QByteArray build = ComputeRenderGraphBuildIdentity(project.Document, CONFIGURATION, RenderGraphSource::Draft);
    const uint32 plans = logic.GetPlanCount();
    const uint64 evaluations = logic.GetEvaluationCount();
    const qsizetype renders = project.Preview.Values.size();

    // A label: no build, no new plan, no evaluation, no render.
    uint32 checks = project.Controller.GetCheckCount();
    project.Change([&project](RenderGraphSnapshot& inoutDraft, QString& outError) {
        RenderVariable renamed = project.MakeVariable(GAIN);
        QVector<RenderVariable> variables;
        QVector<RenderEvent> events;
        REQUIRE(ParseRenderVariables(inoutDraft.Scripts, variables, events, outError) == true);
        for (const RenderVariable& variable : variables)
        {
            renamed = variable.Id == GAIN ? variable : renamed;
        }
        renamed.Name = QStringLiteral("Artist gain");
        return ReplaceRenderVariable(inoutDraft.Scripts, renamed, outError);
    });
    project.WaitForCheck(checks);
    CHECK(logic.GetPlanCount() == plans);
    CHECK(logic.GetEvaluationCount() == evaluations);
    CHECK(project.Preview.Values.size() == renders);

    // A body: the callback runs again and the value follows, still without a build.
    checks = project.Controller.GetCheckCount();
    project.Type(SCALE, "--!strict\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[2] * 4)\n");
    project.WaitForCheck(checks);
    REQUIRE(project.WaitForValue(4) == true);
    CHECK(ComputeRenderGraphBuildIdentity(project.Document, CONFIGURATION, RenderGraphSource::Draft) == build);

    // Nothing continues by itself.
    const uint64 settled = logic.GetEvaluationCount();
    const qsizetype settledRenders = project.Preview.Values.size();
    const int32 wakes = project.Preview.WakeCount;
    constexpr int32 IDLE_MILLISECONDS = 500;
    QTest::qWait(IDLE_MILLISECONDS);
    CHECK(logic.GetEvaluationCount() == settled);
    CHECK(project.Preview.Values.size() == settledRenders);
    CHECK(project.Preview.WakeCount == wakes);
}

TEST_CASE("A rejected draft keeps the live version and offers its repair", "[editor][render-logic]")
{
    LogicProject project;
    project.AddExposureDriver();
    RenderLogicSession& logic = project.GetLogic();
    const uint32 plans = logic.GetPlanCount();
    uint32 checks = project.Controller.GetCheckCount();
    // A body that does not compile names its line on the event.
    project.Type(SCALE, "--!strict\nbroken\n");
    project.WaitForCheck(checks);
    CHECK(project.Controller.GetEventRow(SCALE).Action == QStringLiteral("GoToCode"));
    CHECK(project.Controller.GetEventRow(SCALE).Sites.size() == 1);
    CHECK(logic.GetPlanCount() == plans);
    CHECK(logic.HasPlan() == true);
    CHECK(project.GetValue() == 1.0);
    checks = project.Controller.GetCheckCount();
    project.Type(SCALE, "--!strict\napi.WriteFloat32(1, event.Inputs[1])\n");
    project.WaitForCheck(checks);
    REQUIRE(project.WaitForValue(2) == true);

    // A failing run keeps the accepted value; Run after the repair clears it.
    project.Type(SCALE, "--!strict\nerror('no')\n");
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.GetEvent(SCALE).State == RenderLogicState::Failed; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(logic.GetEvent(SCALE).Message.isEmpty() == false);
    CHECK(project.GetValue() == 2.0);
}

TEST_CASE("A sensor sum is published for its render, and a replay changes nothing", "[editor][render-logic]")
{
    LogicProject project;
    RenderVariable power = project.MakeVariable(POWER);
    power.Unit = QStringLiteral("W");
    project.AddVariable(power);
    project.AddEvent(METER,
                     QStringLiteral("Sum"),
                     {{POWER, RenderVariableAccess::Write}},
                     QStringLiteral("EveryRender"),
                     QStringLiteral("color"));
    RenderLogicSession& logic = project.GetLogic();
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.HasPlan(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
    project.Render(QStringLiteral("Camera moved"));
    const uint64 first = project.Preview.Revision;
    project.Complete(first, {1, 2, 4});
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.GetVariable(POWER).Text == QStringLiteral("7"); },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    CHECK(logic.GetVariable(POWER).Source.Revision == first);
    CHECK(logic.GetEvent(METER).Results == QVector<float64>{1, 2, 4});

    // Replay evaluates the frozen results; the live value, its version and the render count stay.
    const uint64 version = logic.GetVariable(POWER).Version;
    const uint64 runs = logic.GetEvent(METER).Runs;
    const qsizetype renders = project.Preview.Values.size();
    REQUIRE(logic.Replay(METER) == true);
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.GetReplay().IsRunning == false; }, CHECK_TIMEOUT_MILLISECONDS) ==
            true);
    CHECK(logic.GetReplay().Message.toStdString() == "");
    CHECK(logic.GetReplay().Outputs == QVector<float64>{7});
    CHECK(logic.GetReplay().Source.Revision == first);
    CHECK(logic.GetVariable(POWER).Version == version);
    CHECK(logic.GetEvent(METER).Runs == runs);
    CHECK(project.Preview.Values.size() == renders);
    logic.ReturnToLive();
    CHECK(logic.GetReplay().Id.isEmpty() == true);

    // Another World starts without the old one's result.
    RenderScriptContext other = project.Context;
    other.Target.Path = WORLD_B;
    project.Controller.SetContext(other);
    CHECK(logic.GetVariable(POWER).Text != QStringLiteral("7"));
}

TEST_CASE("Coming back to the Editor finds a callback that was edited elsewhere", "[editor][render-logic]")
{
    LogicProject project;
    project.AddExposureDriver();
    const QString path = QStringLiteral("scripts/render/%1.luau").arg(SCALE);
    project.Type(SCALE, "--!strict\n-- mine\napi.WriteFloat32(1, event.Inputs[1])\n");
    WriteFixture(project.Folder.filePath(path), "--!strict\n-- theirs\napi.WriteFloat32(1, 1)\n");
    CHECK(project.Controller.GetSources().HasConflict(path) == false);
    // No file event is delivered before the check, as when the system drops it.
    Q_EMIT qGuiApp->applicationStateChanged(Qt::ApplicationActive);
    CHECK(project.Controller.GetSources().HasConflict(path) == true);
    CHECK(project.Controller.GetSources().FindOrNull(path)->GetDraft().contains("mine") == true);
}

TEST_CASE("The first event of an idle rebuilt graph reads the image that is already shown", "[editor][render-logic]")
{
    LogicProject project;
    // The graph has no scripts yet when it draws, is rebuilt and draws again.
    project.Render(QStringLiteral("World changed"));
    constexpr uint64 REBUILT_GENERATION = 2;
    project.Controller.AcceptGeneration(REBUILT_GENERATION);
    const uint64 shown = project.Preview.Revision;
    project.AddVariable(project.MakeVariable(POWER));
    project.AddEvent(METER,
                     QStringLiteral("Sum"),
                     {{POWER, RenderVariableAccess::Write}},
                     QStringLiteral("EveryRender"),
                     QStringLiteral("color"));
    RenderLogicSession& logic = project.GetLogic();
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.HasPlan(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
    project.Complete(shown, {1, 2, 4}, REBUILT_GENERATION);
    REQUIRE(QTest::qWaitFor([&logic]() { return logic.GetVariable(POWER).Text == QStringLiteral("7"); },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
}
#endif
} // namespace ludus::editor
