// Editor model of render variables and events (RV3, issue 3919): coherent edits, repairs and generated callbacks.
#include "internal/render_graph_variables.h"
#include "internal/render_logic_catalog.h"
#include "render_script_fixture.h"

namespace ludus::editor
{
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString CONFIGURATION = QStringLiteral("Default");

[[nodiscard]] RenderVariable MakeVariable(const QString& id, const QString& scope = QStringLiteral("Target"))
{
    RenderVariable variable;
    variable.Id = id;
    variable.Namespace = QStringLiteral("Project");
    variable.Name = id;
    variable.Scope = scope;
    return variable;
}

[[nodiscard]] RenderEvent MakeEvent(const QString& id, const QString& cadence = QStringLiteral("InputsChanged"))
{
    RenderEvent event;
    event.Attachment.Id = id;
    event.Attachment.Source = QStringLiteral("scripts/render/%1.luau").arg(id);
    event.Attachment.Graph = QStringLiteral("menu");
    event.Attachment.Root = ROOT_PATH;
    event.Attachment.Configuration = CONFIGURATION;
    event.Attachment.Targets = {{GraphBindingTarget::World, WORLD_A}};
    event.Attachment.Cadence = cadence;
    event.Attachment.HasVariableBindings = true;
    return event;
}

struct DocumentFixture final
{
    QTemporaryDir Folder;
    RenderGraphDocument Document;
    RenderGraphSnapshot Draft;
    QString Error;

    DocumentFixture()
    {
        WriteGraphProject(QDir(Folder.path()));
        REQUIRE(Document.Load(Folder.filePath(QStringLiteral("graphs/Main")), ROOT_FILE) ==
                RenderGraphDocumentStatus::Ok);
        REQUIRE(Document.SetScriptProject(Folder.path()) == RenderGraphDocumentStatus::Ok);
        Draft = Document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    }

    void Add(const RenderVariable& variable)
    {
        const bool isAdded = AddRenderVariable(Draft.Scripts, variable, Error);
        INFO(Error.toStdString());
        REQUIRE(isAdded == true);
    }
    void Add(RenderEvent event, const QVector<RenderEventBinding>& bindings)
    {
        event.Bindings = bindings;
        const bool isAdded = AddRenderEvent(Draft, ROOT_FILE, event, "--!strict\n", Error);
        INFO(Error.toStdString());
        REQUIRE(isAdded == true);
    }
    [[nodiscard]] RenderVariable GetVariable(const QString& id)
    {
        for (const RenderVariable& variable : Read().first)
        {
            if (variable.Id == id)
            {
                return variable;
            }
        }
        FAIL("No such variable");
        return {};
    }
    [[nodiscard]] RenderEvent GetEvent(const QString& id)
    {
        for (const RenderEvent& event : Read().second)
        {
            if (event.Attachment.Id == id)
            {
                return event;
            }
        }
        FAIL("No such event");
        return {};
    }
    [[nodiscard]] QPair<QVector<RenderVariable>, QVector<RenderEvent>> Read()
    {
        QPair<QVector<RenderVariable>, QVector<RenderEvent>> read;
        const bool isRead = ParseRenderVariables(Draft.Scripts, read.first, read.second, Error);
        INFO(Error.toStdString());
        REQUIRE(isRead == true);
        return read;
    }
};
} // namespace

TEST_CASE("Variables and events keep their grants and bindings coherent", "[editor][render-logic]")
{
    DocumentFixture fixture;
    CHECK(fixture.Read().first.isEmpty() == true);
    fixture.Add(MakeVariable(QStringLiteral("Base")));
    fixture.Add(MakeVariable(QStringLiteral("Exposure")));
    CHECK(QJsonDocument::fromJson(fixture.Draft.Scripts.Metadata).object().value(QStringLiteral("version")).toInt() ==
          2);
    CHECK(AddRenderVariable(fixture.Draft.Scripts, MakeVariable(QStringLiteral("Base")), fixture.Error) == false);

    fixture.Add(MakeEvent(QStringLiteral("scale")),
                {{QStringLiteral("Base"), RenderVariableAccess::Read},
                 {QStringLiteral("Exposure"), RenderVariableAccess::Write}});
    CHECK(fixture.GetVariable(QStringLiteral("Base")).Readers == QStringList{QStringLiteral("scale")});
    CHECK(fixture.GetVariable(QStringLiteral("Exposure")).Writer == QStringLiteral("scale"));

    // A changed unit follows into the bindings; the ID, readers and writer stay.
    RenderVariable renamed = fixture.GetVariable(QStringLiteral("Exposure"));
    renamed.Name = QStringLiteral("노출");
    renamed.Unit = QStringLiteral("EV");
    REQUIRE(ReplaceRenderVariable(fixture.Draft.Scripts, renamed, fixture.Error) == true);
    CHECK(fixture.GetVariable(QStringLiteral("Exposure")) == renamed);
    CHECK(QString::fromUtf8(fixture.Draft.Scripts.Metadata).count(QStringLiteral("\"EV\"")) == 2);

    // A second writer is refused unless the author chose to replace the first.
    fixture.Add(MakeEvent(QStringLiteral("other")), {{QStringLiteral("Base"), RenderVariableAccess::Read}});
    CHECK(SetRenderVariableAccess(fixture.Draft.Scripts,
                                  QStringLiteral("Exposure"),
                                  QStringLiteral("other"),
                                  RenderVariableAccess::Write,
                                  false,
                                  fixture.Error) == false);
    CHECK(fixture.Error.contains(QStringLiteral("scale")) == true);
    REQUIRE(SetRenderVariableAccess(fixture.Draft.Scripts,
                                    QStringLiteral("Exposure"),
                                    QStringLiteral("other"),
                                    RenderVariableAccess::Write,
                                    true,
                                    fixture.Error) == true);
    CHECK(fixture.GetVariable(QStringLiteral("Exposure")).Writer == QStringLiteral("other"));
    CHECK(fixture.GetEvent(QStringLiteral("scale")).GetVariables(RenderVariableAccess::Write).isEmpty() == true);

    // Removing the writer keeps the variable usable; removing a variable takes its connections along.
    REQUIRE(RemoveRenderEvent(fixture.Draft, ROOT_FILE, QStringLiteral("other"), fixture.Error) == true);
    const RenderVariable orphan = fixture.GetVariable(QStringLiteral("Exposure"));
    CHECK(orphan.Writer.isEmpty() == true);
    CHECK(orphan.Default.isNull() == false);
    CHECK(DescribeRenderVariableRemoval(fixture.Draft.Scripts, QStringLiteral("Base"))
              .contains(QStringLiteral("scale")) == true);
    REQUIRE(RemoveRenderVariable(fixture.Draft.Scripts, QStringLiteral("Base"), fixture.Error) == true);
    CHECK(fixture.GetEvent(QStringLiteral("scale")).Bindings.isEmpty() == true);
}

TEST_CASE("Editing variables keeps an unreadable or unknown sidecar as it is", "[editor][render-logic]")
{
    DocumentFixture fixture;
    fixture.Draft.Scripts.IsPresent = true;
    fixture.Draft.Scripts.Metadata = "not json";
    CHECK(AddRenderVariable(fixture.Draft.Scripts, MakeVariable(QStringLiteral("Base")), fixture.Error) == false);
    CHECK(fixture.Error.isEmpty() == false);
    CHECK(fixture.Draft.Scripts.Metadata == "not json");
}

TEST_CASE("Repairs settle the problems the project tools name", "[editor][render-logic]")
{
    DocumentFixture fixture;
    fixture.Add(MakeVariable(QStringLiteral("Meter")));
    fixture.Add(MakeEvent(QStringLiteral("adapt"), QStringLiteral("BeforeRender")),
                {{QStringLiteral("Meter"), RenderVariableAccess::Read}});
    const QJsonObject problem{{QStringLiteral("action"), QStringLiteral("UsePrevious")},
                              {QStringLiteral("kind"), QStringLiteral("variable")},
                              {QStringLiteral("subject"), QStringLiteral("Meter")},
                              {QStringLiteral("related"), QStringLiteral("adapt")}};
    CHECK(DescribeRenderLogicRepair(fixture.Draft.Scripts, problem).contains(QStringLiteral("Meter")) == true);
    REQUIRE(RepairRenderLogic(fixture.Draft.Scripts, problem, fixture.Error) == true);
    CHECK(fixture.GetEvent(QStringLiteral("adapt")).GetVariables(RenderVariableAccess::Previous) ==
          QStringList{QStringLiteral("Meter")});
    // An unknown repair changes nothing.
    const QByteArray before = fixture.Draft.Scripts.Metadata;
    CHECK(RepairRenderLogic(fixture.Draft.Scripts,
                            {{QStringLiteral("action"), QStringLiteral("Rebind")}},
                            fixture.Error) == false);
    CHECK(fixture.Draft.Scripts.Metadata == before);
}

TEST_CASE("A ready-made event names its operation until its header line is removed", "[editor][render-logic]")
{
    RenderEvent event = MakeEvent(QStringLiteral("ratio"));
    event.Bindings = {{QStringLiteral("B"), RenderVariableAccess::Read},
                      {QStringLiteral("A"), RenderVariableAccess::Read},
                      {QStringLiteral("Ratio"), RenderVariableAccess::Write}};
    const QByteArray divide = MakeRenderLogicSource(QStringLiteral("Divide"),
                                                    event,
                                                    {QStringLiteral("B"), QStringLiteral("A")},
                                                    {QStringLiteral("Float32")});
    // Inputs are numbered by ID, whatever the operand order is.
    CHECK(divide.contains("local value = event.Inputs[2]") == true);
    CHECK(divide.contains("local divisor = event.Inputs[1]") == true);
    CHECK(ReadRenderLogicOperation(divide) == QStringLiteral("Divide"));
    CHECK(ReadRenderLogicOperation(QByteArray(divide).append("-- tuned\n")) == QStringLiteral("Divide"));
    CHECK(ReadRenderLogicOperation(QByteArray(divide).replace("-- ludus-operation: Divide\n", "")).isEmpty() == true);
    CHECK(MakeRenderLogicSource(QStringLiteral("Divide"), event, {QStringLiteral("B")}, {QStringLiteral("Float32")})
              .isEmpty() == true);
    CHECK(MakeRenderLogicSource(QStringLiteral("Unknown"), event, {}, {}).isEmpty() == true);
    // A pair takes no third operand, and says what to use instead.
    CHECK(DescribeRenderLogicConnection(divide, event, RenderVariableAccess::Read).isEmpty() == false);
    for (const RenderLogicOperation& operation : GetRenderLogicOperations())
    {
        INFO(operation.Id.toStdString());
        CHECK(operation.Label.isEmpty() == false);
        CHECK(operation.Description.isEmpty() == false);
        CHECK(FindRenderLogicOperationOrNull(operation.Id) == &operation);
    }
}

TEST_CASE("A callback follows its connections, and a lost input cannot read another one", "[editor][render-logic]")
{
    const QStringList before{QStringLiteral("A"), QStringLiteral("C")};
    const QStringList after{QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
    const QByteArray source = "--!strict\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[2])\n";
    const QStringList outputs{QStringLiteral("Out")};
    const QByteArray grown = RenumberRenderLogicSource(source, before, after, outputs, outputs);
    CHECK(grown == "--!strict\napi.WriteFloat32(1, event.Inputs[1] * event.Inputs[3])\n");
    CHECK(RenumberRenderLogicSource(grown, after, before, outputs, outputs) == source);
    const QByteArray lost = RenumberRenderLogicSource(source, before, {QStringLiteral("C")}, outputs, outputs);
    CHECK(lost.contains("event.Inputs[1] * event.Inputs[1]") == false);
    CHECK(lost.contains("event.Inputs[1])") == true);
    CHECK(lost.contains("A") == true);
}

TEST_CASE("Watched sources have a channel and a readable name", "[editor][render-logic]")
{
    const QString event = QStringLiteral("adapt");
    const QJsonObject field =
        MakeRenderEventFieldWatch(QStringLiteral("sun"), QStringLiteral("light"), QStringLiteral("intensity"));
    CHECK(GetRenderEventWatchChannels(event, field) == QStringList{QStringLiteral("entity:sun:light.intensity")});
    CHECK(DescribeRenderEventWatch(field, {}).contains(QStringLiteral("intensity")) == true);
    CHECK(GetRenderEventWatchChannels(event, MakeRenderEventSettingWatch(QStringLiteral("radius"))) ==
          QStringList{QStringLiteral("setting:adapt.radius")});
    CHECK(GetRenderEventWatchChannels(event, MakeRenderEventHostWatch(QStringLiteral("Camera"))) ==
          QStringList{QStringLiteral("host:Camera")});
    CHECK(GetRenderEventWatchChannels(
              event,
              MakeRenderEventCollectionWatch(QStringLiteral("AnyLight"), {QStringLiteral("Membership")})) ==
          QStringList{QStringLiteral("collection:AnyLight:Membership")});
    CHECK(GetRenderVariableBytes(QStringLiteral("Float32")) == 4);
    for (const QString& scope : GetRenderVariableScopes())
    {
        INFO(scope.toStdString());
        CHECK(GetRenderVariableScopeLabel(scope).isEmpty() == false);
        CHECK(DescribeRenderVariableScope(scope).isEmpty() == false);
    }
}
} // namespace ludus::editor
