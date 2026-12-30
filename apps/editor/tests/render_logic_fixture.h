#pragma once

// A project graph with live variables and events over a preview that only counts renders (issue 3919).

#include "internal/render_graph_variables.h"
#include "internal/render_logic_catalog.h"
#include "render_script_fixture.h"

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace render_script_tests
{
using namespace foundation;
inline const QString CONFIGURATION = QStringLiteral("Default");
inline const QString SUN = QStringLiteral("sun");
inline const QString BASE = QStringLiteral("Base");
inline const QString GAIN = QStringLiteral("Gain");
inline const QString EXPOSURE = QStringLiteral("Exposure");
inline const QString POWER = QStringLiteral("Power");
inline const QString SCALE = QStringLiteral("scale_light");
inline const QString SUPPLY = QStringLiteral("supply_exposure");
inline const QString METER = QStringLiteral("sum_sensor");

[[nodiscard]] inline QJsonObject MakeWorld(float64 intensity, float64 height = 1)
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
} // namespace render_script_tests
#endif
} // namespace ludus::editor
