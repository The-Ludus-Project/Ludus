#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_syntax_service.h"
#include "internal/lusl_language_server.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_lusl_context.h"
#include "internal/render_graph_shader_assistance.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMap>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QUrl>

#include <csignal>

#if defined(Q_OS_LINUX)
#    include <sys/resource.h>
#endif

// LUSL assistance without project tooling, as the browser Editor runs it: contexts built from the draft by
// MakeRenderGraphLuslContext and served in process.
using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr int REPLY_WAIT_MILLISECONDS = 15000;
constexpr int REFERENCE_WAIT_MILLISECONDS = 60000;
const QString MANIFEST = QStringLiteral("main.lushader.json");
const QString SOURCE = QStringLiteral("main_shaders/use.lusl");
const QString HEADER = QStringLiteral("main_shaders/load.luslh");

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// The files of a shipped template package as a project copies it, with its manifests' profiles filled in.
QMap<QString, QByteArray> ReadPackage(const QString& directory)
{
    QMap<QString, QByteArray> files;
    QDirIterator entries(directory, QDir::Files, QDirIterator::Subdirectories);
    while (entries.hasNext() == true)
    {
        const QString path = entries.next();
        QString name = QDir(directory).relativeFilePath(path);
        QByteArray bytes = ReadFile(path);
        if (name.endsWith(QStringLiteral(".in")) == true)
        {
            name.chop(3);
            bytes.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[\"metal\"]");
        }
        files.insert(name, bytes);
    }
    return files;
}

/// Stage `context` below `root` and return the diagnostics the in-process service publishes for `source`.
QJsonArray CheckInProcess(const RenderGraphLuslContext& context, const QString& root, const QString& source)
{
    for (QMap<QString, QByteArray>::const_iterator file = context.Files.cbegin(); file != context.Files.cend(); ++file)
    {
        WriteFile(QDir(root).filePath(file.key()), file.value());
    }
    QString error;
    InProcessLanguageServer* server =
        CreateLuslLanguageServer(QStringList{QStringLiteral("lsp"), QStringLiteral("--root"), root} + context.Arguments,
                                 nullptr,
                                 error);
    INFO(error.toStdString());
    REQUIRE(server != nullptr);
    QJsonArray diagnostics{QStringLiteral("no report")};
    QObject::connect(server, &InProcessLanguageServer::MessageWritten, server, [&diagnostics](const QByteArray& body) {
        const QJsonObject message = QJsonDocument::fromJson(body).object();
        if (message.value(QStringLiteral("method")).toString() == QStringLiteral("textDocument/publishDiagnostics"))
        {
            diagnostics =
                message.value(QStringLiteral("params")).toObject().value(QStringLiteral("diagnostics")).toArray();
        }
    });
    const auto send = [server](const QString& method, const QJsonObject& parameters, bool isRequest) {
        QJsonObject message{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), parameters}};
        if (isRequest == true)
        {
            message.insert(QStringLiteral("id"), 1);
        }
        server->HandleMessage(QJsonDocument(message).toJson(QJsonDocument::Compact));
    };
    send(QStringLiteral("initialize"), {{QStringLiteral("capabilities"), QJsonObject{}}}, true);
    send(QStringLiteral("initialized"), {}, false);
    send(QStringLiteral("textDocument/didOpen"),
         {{QStringLiteral("textDocument"),
           QJsonObject{{QStringLiteral("uri"), QUrl::fromLocalFile(QDir(root).filePath(source)).toString()},
                       {QStringLiteral("languageId"), QStringLiteral("lusl")},
                       {QStringLiteral("version"), 1},
                       {QStringLiteral("text"), QString::fromUtf8(context.Files.value(source))}}}},
         false);
    delete server;
    return diagnostics;
}

QJsonObject MakeProgram(const QString& identity, const QString& source, int isOutput)
{
    return {{QStringLiteral("id"), identity},
            {QStringLiteral("source"), source},
            {QStringLiteral("stage"), QStringLiteral("compute")},
            {QStringLiteral("bindings"), QJsonArray{}},
            {QStringLiteral("configuration_values"), QJsonObject{{QStringLiteral("IS_OUTPUT"), isOutput}}}};
}

/// A package whose two programs compile one source with a different configuration.
QMap<QString, QByteArray> MakePackage()
{
    const QJsonObject manifest{
        {QStringLiteral("programs"),
         QJsonArray{MakeProgram(QStringLiteral("Reads"), SOURCE, 0), MakeProgram(QStringLiteral("Writes"), SOURCE, 1)}},
        {QStringLiteral("schemas"), QJsonArray{}},
        {QStringLiteral("techniques"), QJsonArray{}},
        {QStringLiteral("settings"),
         QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("LIMIT")},
                                {QStringLiteral("type"), QStringLiteral("UInt32")}}}}};
    return {
        {QStringLiteral("main.lurender.json"), "{}\n"},
        {MANIFEST, QJsonDocument(manifest).toJson()},
        {HEADER,
         "#pragma once\n#if IS_OUTPUT\nvoid Load(out uint32 outValue)\n{\n    outValue = 1;\n}\n#else\n"
         "void Load(inout uint32 inoutValue)\n{\n    inoutValue = inoutValue + 1;\n}\n#endif\n"},
        {SOURCE,
         "#include \"graph_settings.luslh\"\n#include \"load.luslh\"\n"
         "uint32 Use()\n{\n    uint32 outValue = LIMIT;\n    uint32 inoutValue = LIMIT;\n    Load();\n"
         "    return outValue + inoutValue;\n}\n"},
    };
}

/// Files of the render-graph tests' offscreen package, whose graph RenderGraphDocument loads, with MakePackage's
/// shaders in place of its own.
QString StagePackage(const QTemporaryDir& temporary)
{
    const QDir fixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    const QString package = temporary.filePath(QStringLiteral("package"));
    const QMap<QString, QByteArray> files = MakePackage();
    for (QMap<QString, QByteArray>::const_iterator file = files.cbegin(); file != files.cend(); ++file)
    {
        WriteFile(QDir(package).filePath(file.key()), file.value());
    }
    for (const QString& graph : {QStringLiteral("main.lurender.json"), QStringLiteral("rasterize.lurender.json")})
    {
        WriteFile(QDir(package).filePath(graph), ReadFile(fixture.filePath(graph)));
    }
    return package;
}
} // namespace

TEST_CASE("In-process LUSL contexts match the project tooling over every shipped package",
          "[editor][render-graph][assistance][lusl-context]")
{
    const QDir packages(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs"));
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    QMap<QString, QMap<QString, QByteArray>> shipped;
    QStringList arguments{QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/lusl_context_reference.py"),
                          QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python")};
    for (const QString& name : packages.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        const QMap<QString, QByteArray> files = ReadPackage(packages.filePath(name));
        shipped.insert(name, files);
        for (const QString& file : files.keys())
        {
            if (file.endsWith(QStringLiteral(".lushader.json")) == true)
            {
                const QString path = temporary.filePath(name + QLatin1Char('/') + file);
                WriteFile(path, files.value(file));
                arguments.append(path);
            }
        }
    }
    QProcess python;
    python.start(QString::fromUtf8(LUDUS_TEST_PYTHON), arguments);
    REQUIRE(python.waitForFinished(REFERENCE_WAIT_MILLISECONDS) == true);
    INFO(python.readAllStandardError().toStdString());
    REQUIRE(python.exitCode() == 0);
    const QJsonObject reference = QJsonDocument::fromJson(python.readAllStandardOutput()).object();

    int32 supportedCount = 0;
    int32 unsupportedCount = 0;
    for (QMap<QString, QMap<QString, QByteArray>>::const_iterator package = shipped.cbegin(); package != shipped.cend();
         ++package)
    {
        for (const QString& manifest : package.value().keys())
        {
            if (manifest.endsWith(QStringLiteral(".lushader.json")) == false)
            {
                continue;
            }
            const QJsonObject expected =
                reference.value(temporary.filePath(package.key() + QLatin1Char('/') + manifest)).toObject();
            const QJsonObject schemas = expected.value(QStringLiteral("schemas")).toObject();
            for (const QString& source : schemas.keys())
            {
                INFO(package.key().toStdString() << '/' << source.toStdString());
                RenderGraphLuslContext context;
                QString error;
                if (MakeRenderGraphLuslContext(package.value(), manifest, source, {}, context, error) == false)
                {
                    // Reflection and the scene payload need the compilers; every other header is generated here.
                    INFO(error.toStdString());
                    CHECK((error.contains(QStringLiteral("graph_resources.luslh")) == true ||
                           error.contains(QStringLiteral("graph_payload.luslh")) == true));
                    CHECK(error.contains(QStringLiteral("native Editor")) == true);
                    CHECK(context.Files.isEmpty() == true);
                    ++unsupportedCount;
                    continue;
                }
                ++supportedCount;
                CHECK(QString::fromUtf8(context.Files.value(QStringLiteral("_ludus_graph/graph_schemas.luslh"))) ==
                      schemas.value(source).toString());
                CHECK(QString::fromUtf8(context.Files.value(QStringLiteral("_ludus_graph/graph_settings.luslh"))) ==
                      expected.value(QStringLiteral("settings")).toString());
                QStringList defines;
                for (const QJsonValueConstRef value :
                     expected.value(QStringLiteral("defines")).toObject().value(context.Selected).toArray())
                {
                    defines.append(value.toString());
                }
                CHECK(context.Arguments.mid(0, defines.size()) == defines);
                CHECK(context.Arguments.count(QStringLiteral("--define")) * 2 == defines.size());
                const QJsonArray diagnostics =
                    CheckInProcess(context, temporary.filePath(QStringLiteral("check/%1").arg(supportedCount)), source);
                INFO(QJsonDocument(diagnostics).toJson().toStdString());
                CHECK(diagnostics.isEmpty() == true);
            }
        }
    }
    INFO("supported " << supportedCount << ", unsupported " << unsupportedCount);
    CHECK(supportedCount > unsupportedCount);
}

TEST_CASE("An in-process LUSL context names the repair for a source it cannot serve",
          "[editor][render-graph][assistance][lusl-context]")
{
    QMap<QString, QByteArray> files = MakePackage();
    RenderGraphLuslContext context;
    QString error;
    REQUIRE(MakeRenderGraphLuslContext(files, MANIFEST, SOURCE, {}, context, error) == true);
    CHECK(context.Selected == QStringLiteral("Reads"));
    REQUIRE(context.Contexts.size() == 2);
    CHECK(context.Files.contains(QStringLiteral("_ludus_ray/scene_shader.luslh")) == true);
    REQUIRE(MakeRenderGraphLuslContext(files, MANIFEST, HEADER, QStringLiteral("Writes"), context, error) == true);
    CHECK(context.Arguments.mid(0, 4) == QStringList{QStringLiteral("--define"),
                                                     QStringLiteral("IS_OUTPUT=1"),
                                                     QStringLiteral("--translation-unit"),
                                                     SOURCE});

    const auto fails = [&](const QString& source, const QString& identity, const QString& repair) {
        error.clear();
        CHECK(MakeRenderGraphLuslContext(files, MANIFEST, source, identity, context, error) == false);
        INFO(error.toStdString());
        CHECK(error.contains(repair) == true);
        CHECK(context.Files.isEmpty() == true);
        CHECK(context.Arguments.isEmpty() == true);
    };
    fails(SOURCE, QStringLiteral("Removed"), QStringLiteral("Choose another shader context"));
    // The programs that do compile the source stay available to choose.
    CHECK(context.Contexts.size() == 2);
    files.insert(QStringLiteral("main_shaders/unused.luslh"), "#pragma once\n");
    fails(QStringLiteral("main_shaders/unused.luslh"), {}, QStringLiteral("Include it from a .lusl program source"));
    files.insert(HEADER, "#include \"graph_resources.luslh\"\n");
    fails(SOURCE, {}, QStringLiteral("native Editor"));
    files.insert(MANIFEST, "{");
    fails(SOURCE, {}, QStringLiteral("not valid JSON"));
    CHECK(context.Contexts.isEmpty() == true);
}

TEST_CASE("A header opens in a program the browser can describe", "[editor][render-graph][assistance][lusl-context]")
{
    // `Early` sorts first and reads the same header, but needs a header only the build generates.
    const QString early = QStringLiteral("main_shaders/early.lusl");
    QMap<QString, QByteArray> files = MakePackage();
    files.insert(early, "#include \"graph_resources.luslh\"\n" + files.value(SOURCE));
    QJsonObject manifest = QJsonDocument::fromJson(files.value(MANIFEST)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject program = programs.at(0).toObject();
    program.insert(QStringLiteral("id"), QStringLiteral("Early"));
    program.insert(QStringLiteral("source"), early);
    programs.append(program);
    manifest.insert(QStringLiteral("programs"), programs);
    files.insert(MANIFEST, QJsonDocument(manifest).toJson());

    RenderGraphLuslContext context;
    QString error;
    REQUIRE(MakeRenderGraphLuslContext(files, MANIFEST, HEADER, {}, context, error) == true);
    CHECK(context.Selected == QStringLiteral("Reads"));
    CHECK(context.Contexts.size() == 3);
    // Choosing it by name explains why it has no assistance, and the others stay in the list.
    CHECK(MakeRenderGraphLuslContext(files, MANIFEST, HEADER, QStringLiteral("Early"), context, error) == false);
    CHECK(error.contains(QStringLiteral("graph_resources.luslh")) == true);
    CHECK(context.Selected == QStringLiteral("Early"));
    CHECK(context.Contexts.size() == 3);
    CHECK(context.Files.isEmpty() == true);
}

TEST_CASE("The browser's assistance completes, colors and follows program contexts without a process",
          "[editor][render-graph][assistance][lusl-context][argument-bindings]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString package = StagePackage(temporary);
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package, QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(graph.GetFiles().contains(SOURCE) == true);
    RenderGraphCodeDocument host(graph);
    host.Bind(SOURCE, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    RenderGraphShaderAssistance assistance(graph, editor, controller, {});
    assistance.SetInProcess(true);
    const auto update = [&]() { assistance.Update(package, 1, MANIFEST, SOURCE, {}); };
    update();
    editor.resize(900, 480);
    editor.show();
    editor.setFocus();
    const QByteArray original = graph.GetDraft(SOURCE);

    QListWidget* popupOrNull = editor.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    const auto complete = [&](const QString& expected) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(static_cast<int32>(editor.toPlainText().indexOf(QStringLiteral("Load(")) + 5));
        editor.setTextCursor(cursor);
        Q_EMIT editor.AssistanceRequested(false);
        INFO(expected.toStdString() << ": " << assistance.GetStatusLabel()->text().toStdString());
        REQUIRE(QTest::qWaitFor(
            [&]() {
                return popupOrNull->isVisible() == true && popupOrNull->item(0)->text().startsWith(expected) == true;
            },
            REPLY_WAIT_MILLISECONDS));
    };
    // The first program declares Load's parameter inout, the second out.
    complete(QStringLiteral("inoutValue <=> inoutValue"));
    CHECK(assistance.GetSelectedContext() == QStringLiteral("Reads"));
    CHECK(editor.GetShaderContextState().IsAvailable == true);
    CHECK(editor.GetShaderContextState().Contexts.size() == 2);
    QTest::keyClick(&editor, Qt::Key_Escape);
    CHECK(graph.GetDraft(SOURCE) == original);
    assistance.SelectContext(QStringLiteral("Writes"));
    complete(QStringLiteral("outValue => outValue"));
    QTest::keyClick(&editor, Qt::Key_Return);
    QByteArray completed = original;
    completed.replace("Load()", "Load(outValue => outValue)");
    CHECK(graph.GetDraft(SOURCE) == completed);
    const auto hasTokens = [&editor]() { return editor.GetSemanticTokens().isEmpty() == false; };
    REQUIRE(QTest::qWaitFor(hasTokens, REPLY_WAIT_MILLISECONDS) == true);
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    CHECK(graph.Undo() == true);
    controller.Synchronize();
    update();
    CHECK(graph.GetDraft(SOURCE) == original);

    // A header edit reaches the service: the call no longer names a function.
    REQUIRE(graph.SetText(HEADER, "#pragma once\n") == RenderGraphDocumentStatus::Ok);
    controller.Synchronize();
    update();
    CHECK(editor.GetSemanticTokens().isEmpty() == true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetAnalysisDiagnosticCount() > 0; }, REPLY_WAIT_MILLISECONDS));

    // A source only the native build can describe keeps its text and says why nothing is offered.
    REQUIRE(graph.SetText(HEADER, "#include \"graph_resources.luslh\"\n") == RenderGraphDocumentStatus::Ok);
    controller.Synchronize();
    update();
    const auto hasReason = [&assistance]() {
        return assistance.GetStatusLabel()->text().contains(QStringLiteral("graph_resources.luslh"));
    };
    REQUIRE(QTest::qWaitFor(hasReason, REPLY_WAIT_MILLISECONDS) == true);
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);
    CHECK(graph.GetDraft(SOURCE) == original);
    CHECK(editor.GetShaderContextState().Contexts.size() == 2);
}

#if defined(Q_OS_LINUX)
TEST_CASE("A shader context whose staging was cut short is staged whole on retry",
          "[editor][render-graph][assistance][lusl-context]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString package = StagePackage(temporary);
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package, QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    RenderGraphCodeDocument host(graph);
    host.Bind(SOURCE, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
    // The assistance stages below the temporary directory of the moment it is made.
    const QString staging = temporary.filePath(QStringLiteral("staging"));
    REQUIRE(QDir().mkpath(staging) == true);
    const QByteArray previous = qgetenv("TMPDIR");
    REQUIRE(qputenv("TMPDIR", staging.toLocal8Bit()) == true);
    RenderGraphShaderAssistance assistance(graph, editor, controller, {});
    static_cast<void>(previous.isNull() == true ? qunsetenv("TMPDIR") : qputenv("TMPDIR", previous));
    const auto readStaged = [&staging]() {
        QMap<QString, QByteArray> staged;
        QDirIterator entries(staging, QDir::Files, QDirIterator::Subdirectories);
        while (entries.hasNext() == true)
        {
            const QString path = entries.next();
            staged.insert(QFileInfo(path).fileName(), ReadFile(path));
        }
        return staged;
    };
    assistance.SetInProcess(true);
    assistance.Update(package, 1, MANIFEST, SOURCE, {});

    // Writes past the limit fail as they do on a full disk, which cuts the larger SDK headers short.
    constexpr rlim_t STAGED_BYTES = 4096;
    rlimit original{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &original) == 0);
    rlimit limited = original;
    limited.rlim_cur = STAGED_BYTES;
    const sighandler_t handler = std::signal(SIGXFSZ, SIG_IGN);
    const bool isLimited = setrlimit(RLIMIT_FSIZE, &limited) == 0;
    assistance.SelectContext(QStringLiteral("Reads"));
    const bool isRestored = setrlimit(RLIMIT_FSIZE, &original) == 0;
    static_cast<void>(std::signal(SIGXFSZ, handler));
    REQUIRE(isLimited == true);
    REQUIRE(isRestored == true);
    INFO(assistance.GetStatusLabel()->text().toStdString());
    CHECK(assistance.GetStatusLabel()->text().contains(QStringLiteral("Free temporary storage")) == true);
    CHECK(editor.GetShaderContextState().Contexts.size() == 2);
    CHECK(readStaged().isEmpty() == true);

    // The same inputs name the same directory, so a truncated header left there would be read.
    assistance.SelectContext(QStringLiteral("Reads"));
    CHECK(assistance.GetStatusLabel()->text().isEmpty() == true);
    // The service answers again: the fixture's call still lacks its argument.
    const auto isAnalyzed = [&editor]() { return editor.GetAnalysisDiagnosticCount() == 1; };
    REQUIRE(QTest::qWaitFor(isAnalyzed, REPLY_WAIT_MILLISECONDS) == true);
    const QByteArray header = ReadFile(QStringLiteral(":/lusl-sdk/scene_shader.luslh"));
    CHECK(static_cast<rlim_t>(header.size()) > STAGED_BYTES);
    CHECK(readStaged().value(QStringLiteral("scene_shader.luslh")) == header);
}
#endif
