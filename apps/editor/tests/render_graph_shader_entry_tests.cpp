#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_entries.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr QLatin1StringView GRAPH{"main.lurender.json"};
constexpr QLatin1StringView MANIFEST{"main.lushader.json"};
constexpr QLatin1StringView SOURCE{"shared.slang"};

struct EntryPackage final
{
    QTemporaryDir Directory;
    RenderGraphDocument Document;
    RenderGraphNodeSelection Selection{GRAPH, QStringLiteral("Default"), QStringLiteral("first")};
    QString Error;

    void Write(const QString& file, const QByteArray& bytes) const
    {
        QFile output(Directory.filePath(file));
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(bytes) == bytes.size());
    }

    EntryPackage()
    {
        Write(GRAPH, R"({"version":2,"id":"Main","default":"Default","configurations":[
          {"id":"Default","nodes":[
            {"id":"first","kind":"GraphicsPipeline","shaders":[{"id":"shade","stage":"fragment","program":"Shared"}]},
            {"id":"second","kind":"GraphicsPipeline","shaders":[{"id":"shade","stage":"fragment","program":"Shared"}]}]}]})");
        Write(MANIFEST, R"({"version":1,"profiles":["metal"],"budgets":{"programs":1},"techniques":[],"programs":[
          {"id":"Shared","source":"shared.slang","function":"Main","stage":"fragment","input":"Varying","output":"Color","bindings":[]}]})");
        Write(SOURCE,
              QByteArrayLiteral("// \xc3\xa9 /* float4 Fake(Varying v) {} */\r\n"
                                "float4 Main(Varying value) { return value.Color; }\r\n"
                                "float4 Wrong(float4 value) { return value; }\r\n"
                                "float4 Forward(Varying value);\r\n"
                                "float4\r\nOther(in Varying v) { if (true) { /* } */ } return v.Color; }\r\n"));
        REQUIRE(Document.Load(Directory.path(), GRAPH) == RenderGraphDocumentStatus::Ok);
    }

    RenderGraphNodeStage GetStage() const
    {
        return ListRenderGraphNodeStages(Document, Selection.File, Selection.Configuration, Selection.Node).value(0);
    }

    RenderGraphDocumentStatus Edit(ShaderEntryAction action, const QString& name)
    {
        return Document.EditShaderEntry(Selection, {GetStage(), action, name}, Error);
    }
};
} // namespace

TEST_CASE("entry assignment shares existing programs and preserves other passes through save and history",
          "[editor][render-graph][shader-entry]")
{
    EntryPackage package;
    RenderGraphDocument& document = package.Document;
    const RenderGraphSnapshot before = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    const QString other = QStringLiteral("Other");
    CHECK(ListShaderEntries(document, package.GetStage()).Functions == QStringList{QStringLiteral("Main"), other});
    CHECK(FindRenderGraphEntryFunctionLine(document.GetDraft(SOURCE), other) == 6);
    REQUIRE(package.Edit(ShaderEntryAction::Assign, other) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(SOURCE) == before.Files.value(SOURCE));
    CHECK(package.GetStage().Function == other);
    const QString program = package.GetStage().Program;
    CHECK(program != QStringLiteral("Shared"));
    const QByteArray assigned = document.GetDraft(MANIFEST);
    package.Selection.Node = QStringLiteral("second");
    CHECK(package.GetStage().Program == QStringLiteral("Shared"));
    REQUIRE(package.Edit(ShaderEntryAction::Assign, other) == RenderGraphDocumentStatus::Ok);
    CHECK(package.GetStage().Program == program);
    CHECK(document.GetDraft(MANIFEST) == assigned);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == before);
    REQUIRE(document.Redo() == true);
    package.Selection.Node = QStringLiteral("first");
    const QString added = QStringLiteral("Highlight");
    REQUIRE(package.Edit(ShaderEntryAction::Add, added) == RenderGraphDocumentStatus::Ok);
    CHECK(package.GetStage().Function == added);
    CHECK(document.GetDraft(SOURCE).startsWith(before.Files.value(SOURCE)) == true);
    CHECK(document.GetDraft(SOURCE).contains("float4 Highlight(Varying input)\r\n{") == true);
    const RenderGraphSnapshot after = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(MANIFEST) == assigned);
    CHECK(document.GetDraft(SOURCE) == before.Files.value(SOURCE));
    CHECK(package.GetStage().Function == other);
    REQUIRE(document.Redo() == true);
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == after);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package.Directory.path(), GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.CaptureRecoverySnapshot(RenderGraphSource::Draft) == after);
    REQUIRE(package.Edit(ShaderEntryAction::Delete, other) == RenderGraphDocumentStatus::Ok);
    CHECK(package.GetStage().Function == added);
    CHECK(document.GetDraft(SOURCE).contains("Other(") == false);
    CHECK(document.GetDraft(SOURCE).contains("float4 Wrong(") == true);
    CHECK(document.GetDraft(MANIFEST).contains(program.toUtf8()) == false);
    REQUIRE(document.Undo() == true);
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == after);
    REQUIRE(package.Edit(ShaderEntryAction::Unassign, added) == RenderGraphDocumentStatus::Ok);
    CHECK(package.GetStage().Program.isEmpty() == true);
    CHECK(document.GetDraft(SOURCE) == after.Files.value(SOURCE));
    CHECK(document.GetDraft(MANIFEST) == after.Files.value(MANIFEST));
}

TEST_CASE("entry edits refuse shared registrations, ambiguous source and invalid names atomically",
          "[editor][render-graph][shader-entry]")
{
    EntryPackage package;
    RenderGraphDocument& document = package.Document;
    QString function = QStringLiteral("Other");
    ShaderEntryAction action = ShaderEntryAction::Delete;
    SECTION("a second pipeline")
    {
        function = QStringLiteral("Main");
    }
    SECTION("a caller")
    {
        REQUIRE(document.SetText(SOURCE, document.GetDraft(SOURCE) + "float4 Caller(Varying v) { return Other(v); }") ==
                RenderGraphDocumentStatus::Ok);
    }
    SECTION("overloads")
    {
        REQUIRE(document.SetText(SOURCE, document.GetDraft(SOURCE) + "float4 Other(float4 v) { return v; }") ==
                RenderGraphDocumentStatus::Ok);
    }
    SECTION("another manifest")
    {
        package.Write(
            QStringLiteral("sibling.lushader.json"),
            R"({"version":1,"programs":[{"id":"Alias","source":"shared.slang","function":"Other","stage":"fragment"}],"techniques":[]})");
        REQUIRE(document.Load(package.Directory.path(), GRAPH) == RenderGraphDocumentStatus::Ok);
    }
    SECTION("an unreadable graph")
    {
        package.Write(QStringLiteral("inactive.lurender.json"), QByteArrayLiteral("{}"));
        REQUIRE(document.Load(package.Directory.path(), GRAPH) == RenderGraphDocumentStatus::Ok);
    }
    SECTION("wrong signature")
    {
        function = QStringLiteral("Wrong");
        action = ShaderEntryAction::Assign;
    }
    SECTION("duplicate")
    {
        action = ShaderEntryAction::Add;
    }
    SECTION("reserved")
    {
        action = ShaderEntryAction::Add;
        function = QStringLiteral("rgEntry");
    }
    const RenderGraphSnapshot before = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    const uint64 revision = document.GetRevision();
    CHECK(package.Edit(action, function) != RenderGraphDocumentStatus::Ok);
    CHECK(package.Error.isEmpty() == false);
    CHECK(document.GetRevision() == revision);
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == before);
}

TEST_CASE("scene resource types follow the new LUSL entry name without duplicating includes",
          "[editor][render-graph][shader-entry]")
{
    const QJsonObject program =
        QJsonDocument::fromJson(
            R"({"stage":"compute","source":"pass.lusl","function":"First","input":"RayLaunch","output":"Radiance"})")
            .object();
    QByteArray bytes = QByteArrayLiteral("#include \"graph_resources.luslh\"\n"
                                         "float32x3 First(in SceneContext s, in RayLaunch l, inout RayQueryContext q, "
                                         "in FirstResources r) { return float32x3(0); }\n");
    ShaderEntryEdit edit;
    edit.Action = ShaderEntryAction::Add;
    edit.Function = QStringLiteral("Second");
    QString error;
    REQUIRE(PrepareShaderEntrySource(bytes, program, edit, error) == true);
    CHECK(bytes.count("#include") == 1);
    CHECK(bytes.contains("in SecondResources resources") == true);
    CHECK(ListShaderEntries(bytes, program).Functions ==
          QStringList{QStringLiteral("First"), QStringLiteral("Second")});
}

TEST_CASE("deleting the selected entry unassigns just its row and keeps independent definitions",
          "[editor][render-graph][shader-entry]")
{
    EntryPackage package;
    RenderGraphDocument& document = package.Document;
    package.Write(QStringLiteral("independent.slang"),
                  QByteArrayLiteral("float4 Other(Varying value) { return value.Color; }"));
    REQUIRE(document.Load(package.Directory.path(), GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString other = QStringLiteral("Other");
    REQUIRE(package.Edit(ShaderEntryAction::Assign, other) == RenderGraphDocumentStatus::Ok);
    const RenderGraphSnapshot before = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    REQUIRE(package.Edit(ShaderEntryAction::Delete, other) == RenderGraphDocumentStatus::Ok);
    CHECK(package.GetStage().Program.isEmpty() == true);
    CHECK(document.GetDraft(SOURCE).contains("Other(") == false);
    CHECK(document.GetDraft(SOURCE).contains("float4 Main(") == true);
    CHECK(document.GetDraft(QStringLiteral("independent.slang")) ==
          before.Files.value(QStringLiteral("independent.slang")));
    REQUIRE(document.Undo() == true);
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == before);
}

TEST_CASE("generic compute entry editing preserves annotations and refuses incomplete definitions",
          "[editor][render-graph][shader-entry]")
{
    const QJsonObject program =
        QJsonDocument::fromJson(
            R"({"stage":"compute","source":"pass.lusl","function":"ShaderMain","input":"","output":""})")
            .object();
    QByteArray bytes = QByteArrayLiteral("[stage(compute), threads(1, 1, 1)]\nvoid ShaderMain() { }\n");
    const QByteArray original = bytes;
    ShaderEntryEdit edit;
    edit.Action = ShaderEntryAction::Add;
    edit.Function = QStringLiteral("SecondKernel");
    QString error;
    REQUIRE(PrepareShaderEntrySource(bytes, program, edit, error) == true);
    CHECK(bytes.contains("[stage(compute), threads(1, 1, 1)]\nvoid SecondKernel()") == true);
    CHECK(ListShaderEntries(bytes, program).Functions.size() == 2);
    edit.Action = ShaderEntryAction::Delete;
    REQUIRE(PrepareShaderEntrySource(bytes, program, edit, error) == true);
    CHECK(bytes.trimmed() == original.trimmed());
    bytes.append("/* unfinished");
    const QByteArray unfinished = bytes;
    edit.Action = ShaderEntryAction::Add;
    CHECK(PrepareShaderEntrySource(bytes, program, edit, error) == false);
    CHECK(bytes == unfinished);
}
