#include "focus_fixture.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_syntax_service.h"
#include "internal/lusl_language_server.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_lusl_context.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_includes.h"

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
#include <QSet>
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
/// Package name to its files.
using Packages = QMap<QString, QMap<QString, QByteArray>>;
constexpr int REPLY_WAIT_MILLISECONDS = 15000;
constexpr int REFERENCE_WAIT_MILLISECONDS = 60000;
const QString MANIFEST = QStringLiteral("main.lushader.json");
const QString SOURCE = QStringLiteral("main_shaders/use.lusl");
const QString HEADER = QStringLiteral("main_shaders/load.luslh");
const QString GRAPH = QStringLiteral("main.lurender.json");
const QString RECORD = QStringLiteral("main_shaders/record.luslh");
const QString RESOURCES_HEADER = QStringLiteral("graph_resources.luslh");
const QString PAYLOAD_HEADER = QStringLiteral("graph_payload.luslh");
const QString RESOURCES_FILE = QStringLiteral("_ludus_graph/graph_resources.luslh");
const QString PAYLOAD_FILE = QStringLiteral("_ludus_graph/graph_payload.luslh");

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

/// The files of a shipped template or test package as a project copies it, with its manifests' profiles filled in.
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
            for (const char* profiles : {"@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "@RG2_TEST_PROFILES@"})
            {
                bytes.replace(profiles, "[\"metal\"]");
            }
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
         "#pragma once\n#if IS_OUTPUT\nvoid Load(out uint32 written)\n{\n    written = 1;\n}\n#else\n"
         "void Load(inout uint32 updated)\n{\n    updated = updated + 1;\n}\n#endif\n"},
        {SOURCE,
         "#include \"graph_settings.luslh\"\n#include \"load.luslh\"\n"
         "uint32 Use()\n{\n    uint32 written = LIMIT;\n    uint32 updated = LIMIT;\n    Load();\n"
         "    return written + updated;\n}\n"},
    };
}

/// The headers the project tooling generates for each manifest of `packages`, staged below `directory` by package name.
QJsonObject ReadReference(const Packages& packages, const QString& directory)
{
    QStringList arguments{QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/lusl_context_reference.py"),
                          QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python"),
                          QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders")};
    for (Packages::const_iterator package = packages.cbegin(); package != packages.cend(); ++package)
    {
        for (QMap<QString, QByteArray>::const_iterator file = package.value().cbegin(); file != package.value().cend();
             ++file)
        {
            const QString path = QDir(directory).filePath(package.key() + QLatin1Char('/') + file.key());
            WriteFile(path, file.value());
            if (file.key().endsWith(QStringLiteral(".lushader.json")) == true)
            {
                arguments.append(path);
            }
        }
    }
    QProcess python;
    python.start(QString::fromUtf8(LUDUS_TEST_PYTHON), arguments);
    REQUIRE(python.waitForFinished(REFERENCE_WAIT_MILLISECONDS) == true);
    INFO(python.readAllStandardError().toStdString());
    REQUIRE(python.exitCode() == 0);
    return QJsonDocument::fromJson(python.readAllStandardOutput()).object();
}

/// A package whose compute program reads and writes Buffer `items`, which `record` types; empty for raw words.
QMap<QString, QByteArray> MakeResourcePackage(const QJsonObject& record, bool isWritable = true)
{
    QJsonObject buffer{{QStringLiteral("id"), QStringLiteral("store")},
                       {QStringLiteral("kind"), QStringLiteral("Buffer")}};
    if (record.isEmpty() == false)
    {
        buffer.insert(QStringLiteral("shader_struct"), record);
    }
    const QString bufferType = QStringLiteral("Buffer");
    QJsonArray outputs;
    if (isWritable == true)
    {
        outputs.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("items")},
                                   {QStringLiteral("type"), bufferType},
                                   {QStringLiteral("target"), QStringLiteral("items")}});
    }
    const QJsonObject pass{
        {QStringLiteral("id"), QStringLiteral("trace")},
        {QStringLiteral("kind"), QStringLiteral("ComputePipeline")},
        {QStringLiteral("inputs"),
         QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("items")}, {QStringLiteral("type"), bufferType}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("albedo")},
                                {QStringLiteral("type"), QStringLiteral("ColorTexture")}}}},
        {QStringLiteral("outputs"), outputs},
        {QStringLiteral("shaders"),
         QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("compute")},
                                {QStringLiteral("stage"), QStringLiteral("compute")},
                                {QStringLiteral("program"), QStringLiteral("Trace")}}}},
    };
    const QJsonObject configuration{
        {QStringLiteral("id"), QStringLiteral("Default")},
        {QStringLiteral("nodes"), QJsonArray{buffer, pass}},
        {QStringLiteral("edges"),
         QJsonArray{QJsonObject{{QStringLiteral("from"), QStringLiteral("store.buffer")},
                                {QStringLiteral("to"), QStringLiteral("trace.items")}}}},
    };
    const QJsonObject program{
        {QStringLiteral("id"), QStringLiteral("Trace")},
        {QStringLiteral("source"), SOURCE},
        {QStringLiteral("function"), QStringLiteral("Trace")},
        {QStringLiteral("stage"), QStringLiteral("compute")},
        {QStringLiteral("output"), QStringLiteral("Radiance")},
        {QStringLiteral("bindings"), QJsonArray{}},
    };
    return {
        {GRAPH, QJsonDocument(QJsonObject{{QStringLiteral("configurations"), QJsonArray{configuration}}}).toJson()},
        {MANIFEST,
         QJsonDocument(QJsonObject{{QStringLiteral("programs"), QJsonArray{program}},
                                   {QStringLiteral("schemas"), QJsonArray{}},
                                   {QStringLiteral("techniques"), QJsonArray{}}})
             .toJson()},
        {RECORD,
         "#pragma once\nstatic const uint32 EDGES = 4;\nstatic const uint32 ROWS = 2;\nstruct Edge\n{\n    float32x3 "
         "Begin;\n    int32 Next;\n};\n"
         "struct Item\n{\n    Edge Edges[EDGES];\n    float32 Weights[ROWS][EDGES];\n    Edge First;\n};\n"},
        {SOURCE,
         "#include \"graph_resources.luslh\"\nuint32 Trace(in TraceResources resources)\n{\n"
         "    return resources.Items.GetCount();\n}\n"},
    };
}

QJsonObject MakeRecord(const QString& source, const QString& type)
{
    return {{QStringLiteral("source"), source}, {QStringLiteral("type"), type}, {QStringLiteral("count"), 1}};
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
    Packages shipped;
    for (const QString& name : packages.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        shipped.insert(name, ReadPackage(packages.filePath(name)));
    }
    const QJsonObject reference = ReadReference(shipped, temporary.path());

    int32 sourceCount = 0;
    int32 resourcesCount = 0;
    int32 payloadCount = 0;
    for (Packages::const_iterator package = shipped.cbegin(); package != shipped.cend(); ++package)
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
                const bool isDescribed =
                    MakeRenderGraphLuslContext(package.value(), manifest, source, {}, context, error);
                INFO(error.toStdString());
                CHECK(isDescribed == true);
                if (isDescribed == false)
                {
                    continue;
                }
                ++sourceCount;
                const auto read = [&context](const QString& file) {
                    return QString::fromUtf8(context.Files.value(file));
                };
                CHECK(read(QStringLiteral("_ludus_graph/graph_schemas.luslh")) == schemas.value(source).toString());
                CHECK(read(QStringLiteral("_ludus_graph/graph_settings.luslh")) ==
                      expected.value(QStringLiteral("settings")).toString());
                QSet<QString> closure;
                QSet<QString> provided;
                FindRenderGraphShaderClosure(package.value(), source, closure, provided);
                REQUIRE(context.Files.contains(RESOURCES_FILE) == provided.contains(RESOURCES_HEADER));
                if (provided.contains(RESOURCES_HEADER) == true)
                {
                    ++resourcesCount;
                    CHECK(read(RESOURCES_FILE) ==
                          expected.value(QStringLiteral("resources")).toObject().value(source).toString());
                }
                REQUIRE(context.Files.contains(PAYLOAD_FILE) == provided.contains(PAYLOAD_HEADER));
                if (provided.contains(PAYLOAD_HEADER) == true)
                {
                    ++payloadCount;
                    CHECK(read(PAYLOAD_FILE) == expected.value(QStringLiteral("payload")).toString());
                }
                QStringList defines;
                for (const QJsonValueConstRef value :
                     expected.value(QStringLiteral("defines")).toObject().value(context.Selected).toArray())
                {
                    defines.append(value.toString());
                }
                CHECK(context.Arguments.mid(0, defines.size()) == defines);
                CHECK(context.Arguments.count(QStringLiteral("--define")) * 2 == defines.size());
                const QJsonArray diagnostics =
                    CheckInProcess(context, temporary.filePath(QStringLiteral("check/%1").arg(sourceCount)), source);
                INFO(QJsonDocument(diagnostics).toJson().toStdString());
                CHECK(diagnostics.isEmpty() == true);
            }
        }
    }
    INFO("sources " << sourceCount << ", resources " << resourcesCount << ", payloads " << payloadCount);
    CHECK(resourcesCount > 0);
    CHECK(payloadCount > 0);
}

TEST_CASE("In-process Buffer records match shader reflection", "[editor][render-graph][assistance][lusl-context]")
{
    if (qEnvironmentVariableIsSet("LUDUS_TEST_SLANG") == false || qEnvironmentVariableIsSet("LUDUS_LUSLC") == false)
    {
        SKIP("Set LUDUS_TEST_SLANG and LUDUS_LUSLC to reflect Buffer records.");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    Packages packages;
    for (const QString& name : {QStringLiteral("browser_fallback"), QStringLiteral("native_edge_table")})
    {
        const QMap<QString, QByteArray> files =
            ReadPackage(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/") + name);
        packages.insert(name, files);
        // The same records through generated views rather than the native structured buffer.
        QMap<QString, QByteArray> packed = files;
        packed[GRAPH].replace("\"Structured\"", "\"PackedWords\"");
        REQUIRE(packed.value(GRAPH) != files.value(GRAPH));
        packages.insert(name + QStringLiteral("_packed"), packed);
    }
    const QJsonObject reference = ReadReference(packages, temporary.path());
    for (Packages::const_iterator package = packages.cbegin(); package != packages.cend(); ++package)
    {
        const QJsonObject resources = reference.value(temporary.filePath(package.key() + QLatin1Char('/') + MANIFEST))
                                          .toObject()
                                          .value(QStringLiteral("resources"))
                                          .toObject();
        REQUIRE(resources.isEmpty() == false);
        for (const QString& source : resources.keys())
        {
            INFO(package.key().toStdString() << '/' << source.toStdString());
            RenderGraphLuslContext context;
            QString error;
            const bool isDescribed = MakeRenderGraphLuslContext(package.value(), MANIFEST, source, {}, context, error);
            INFO(error.toStdString());
            REQUIRE(isDescribed == true);
            CHECK(QString::fromUtf8(context.Files.value(RESOURCES_FILE)) == resources.value(source).toString());
        }
    }
}

TEST_CASE("In-process graph resources declare words, textures and records",
          "[editor][render-graph][assistance][lusl-context]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    RenderGraphLuslContext context;
    QString error;
    REQUIRE(MakeRenderGraphLuslContext(MakeResourcePackage({}), MANIFEST, SOURCE, {}, context, error) == true);
    CHECK(context.Files.value(RESOURCES_FILE).toStdString() ==
          "#pragma once\nextern slang\n{\n"
          "struct GraphReadOnlyTextureView { uint32x2 GetDimensions(); float32x4 Load(in uint32x2 positionPixel); };\n"
          "struct GraphWritableBufferWordsView { RWStructuredBuffer<uint32x4> Words; uint32 GetCount(); uint32x4 "
          "Load(in uint32 index); void Store(in uint32 index, in uint32x4 record); };\n"
          "struct TraceResources { GraphReadOnlyTextureView Albedo; GraphWritableBufferWordsView Items; };\n};\n");
    CHECK(CheckInProcess(context, temporary.filePath(QStringLiteral("words")), SOURCE).isEmpty() == true);

    const QJsonObject record = MakeRecord(RECORD, QStringLiteral("Item"));
    REQUIRE(MakeRenderGraphLuslContext(MakeResourcePackage(record), MANIFEST, SOURCE, {}, context, error) == true);
    CHECK(context.Files.value(RESOURCES_FILE).toStdString() ==
          "#pragma once\nstatic const uint32 LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_2 = 2;\n"
          "static const uint32 LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_4 = 4;\nextern slang\n{\n"
          "struct Edge { float32x3 Begin; int32 Next; };\n"
          "struct Item { Edge Edges[LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_4]; float32 "
          "Weights[LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_2][LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_4]; Edge First; };\n"
          "struct GraphReadOnlyTextureView { uint32x2 GetDimensions(); float32x4 Load(in uint32x2 positionPixel); };\n"
          "struct GraphWritableItemView { uint32 GetCount(); Item Load(in uint32 index); void Store(in uint32 index, "
          "in Item record); uint32 GetByteSize(); uint32 LoadWord(in uint32 byteOffset); void StoreWord(in uint32 "
          "byteOffset, in uint32 word); Edge LoadEdges(in uint32 recordIndex, in uint32 elementIndex); void "
          "StoreEdges(in uint32 recordIndex, in uint32 elementIndex, in Edge element); };\n"
          "struct TraceResources { GraphReadOnlyTextureView Albedo; GraphWritableItemView Items; };\n};\n");
    CHECK(CheckInProcess(context, temporary.filePath(QStringLiteral("records")), SOURCE).isEmpty() == true);

    // A host-published record has the active count, the provider state and no store.
    QJsonObject external = record;
    external.insert(QStringLiteral("world_data"), true);
    external.insert(QStringLiteral("external_input"), QJsonObject{{QStringLiteral("version"), 1}});
    REQUIRE(MakeRenderGraphLuslContext(MakeResourcePackage(external, false), MANIFEST, SOURCE, {}, context, error) ==
            true);
    const QString resources = QString::fromUtf8(context.Files.value(RESOURCES_FILE));
    CHECK(resources.contains(QStringLiteral(
              "struct GraphExternalItemView { uint32 GetCount(); Item Load(in uint32 index); uint32 GetActiveCount(); "
              "bool HasProvider(); uint32 GetByteSize(); uint32 LoadWord(in uint32 byteOffset);")) == true);
    CHECK(resources.contains(QStringLiteral("GraphExternalItemView Items;")) == true);
    CHECK(resources.contains(QStringLiteral("Store")) == false);
    CHECK(CheckInProcess(context, temporary.filePath(QStringLiteral("external")), SOURCE).isEmpty() == true);
}

TEST_CASE("In-process graph resources explain what a draft cannot supply",
          "[editor][render-graph][assistance][lusl-context]")
{
    const auto fails = [](const QMap<QString, QByteArray>& files, const QString& reason) {
        RenderGraphLuslContext context;
        QString error;
        CHECK(MakeRenderGraphLuslContext(files, MANIFEST, SOURCE, {}, context, error) == false);
        INFO(error.toStdString());
        CHECK(error.contains(RESOURCES_HEADER) == true);
        CHECK(error.contains(reason) == true);
        CHECK(context.Files.isEmpty() == true);
        CHECK(context.Contexts.size() == 1);
    };
    const QString item = QStringLiteral("Item");
    const QString slang = QStringLiteral("main_shaders/record.slang");
    QMap<QString, QByteArray> files = MakeResourcePackage(MakeRecord(slang, item));
    files.insert(slang, "struct Item { float Weight; };\n");
    fails(files, QStringLiteral("native Editor's build"));

    files = MakeResourcePackage(MakeRecord(RECORD, QStringLiteral("Absent")));
    fails(files, QStringLiteral("declares no struct Absent"));
    files = MakeResourcePackage(MakeRecord(RECORD, item));
    files.insert(RECORD, "struct Item\n{\n    bool IsLast;\n};\n");
    fails(files, QStringLiteral("Item.IsLast"));
    files.insert(RECORD, "struct Item\n{\n    Missing Value;\n};\n");
    fails(files, QStringLiteral("does not check"));
    files.remove(RECORD);
    fails(files, QStringLiteral("is missing"));
    files = MakeResourcePackage(MakeRecord(SOURCE, item));
    fails(files, QStringLiteral("not one in program source"));

    // The buffer enters through the graph's own input, so another graph chooses its record.
    files = MakeResourcePackage(MakeRecord(RECORD, item));
    files[GRAPH].replace("store.buffer", "input.items");
    fails(files, QStringLiteral("another graph"));
    // Without any record type in the package, it can only hold words.
    files = MakeResourcePackage({});
    files[GRAPH].replace("store.buffer", "input.items");
    RenderGraphLuslContext context;
    QString error;
    CHECK(MakeRenderGraphLuslContext(files, MANIFEST, SOURCE, {}, context, error) == true);

    files.insert(GRAPH, "{");
    fails(files, QStringLiteral("not valid JSON"));
    files = MakeResourcePackage({});
    files[SOURCE].replace("in TraceResources resources", "");
    fails(files, QStringLiteral("Add Resource Access"));
    files[SOURCE].replace(RESOURCES_HEADER.toUtf8(), PAYLOAD_HEADER.toUtf8());
    error.clear();
    CHECK(MakeRenderGraphLuslContext(files, MANIFEST, SOURCE, {}, context, error) == false);
    CHECK(error.contains(QStringLiteral("scene_interface.payload")) == true);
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
    fails(SOURCE, {}, QStringLiteral("graph_resources.luslh"));
    files.insert(MANIFEST, "{");
    fails(SOURCE, {}, QStringLiteral("not valid JSON"));
    CHECK(context.Contexts.isEmpty() == true);
}

TEST_CASE("A header opens in a program the browser can describe", "[editor][render-graph][assistance][lusl-context]")
{
    // `Early` sorts first and reads the same header, but includes resources that none of its functions take.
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
        ludus::editor::tests::SettleFocus(editor);
        Q_EMIT editor.AssistanceRequested(false);
        INFO(expected.toStdString() << ": " << assistance.GetStatusLabel()->text().toStdString());
        REQUIRE(QTest::qWaitFor(
            [&]() {
                return popupOrNull->isVisible() == true && popupOrNull->item(0)->text().startsWith(expected) == true;
            },
            REPLY_WAIT_MILLISECONDS));
    };
    // The first program declares Load's parameter inout, the second out.
    complete(QStringLiteral("updated <=> updated"));
    CHECK(assistance.GetSelectedContext() == QStringLiteral("Reads"));
    CHECK(editor.GetShaderContextState().IsAvailable == true);
    CHECK(editor.GetShaderContextState().Contexts.size() == 2);
    QTest::keyClick(&editor, Qt::Key_Escape);
    CHECK(graph.GetDraft(SOURCE) == original);
    assistance.SelectContext(QStringLiteral("Writes"));
    complete(QStringLiteral("written => written"));
    QTest::keyClick(&editor, Qt::Key_Return);
    QByteArray completed = original;
    completed.replace("Load()", "Load(written => written)");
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

    // A source whose headers cannot be generated keeps its text and says why nothing is offered.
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

TEST_CASE("An edit outside the source regenerates the browser's shader context headers",
          "[editor][render-graph][assistance][lusl-context][rw3]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString package = StagePackage(temporary);
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package, GRAPH) == RenderGraphDocumentStatus::Ok);
    QByteArray source = graph.GetDraft(SOURCE);
    source.replace("Load()", "Load(updated <=> updated)");
    REQUIRE(graph.SetText(SOURCE, source) == RenderGraphDocumentStatus::Ok);
    RenderGraphCodeDocument host(graph);
    host.Bind(SOURCE, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Lusl);
#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    // Exercise a linked temporary parent even on hosts without macOS's /var alias.
    const QString staging = temporary.filePath(QStringLiteral("staging"));
    const QString alias = temporary.filePath(QStringLiteral("linked"));
    REQUIRE(QDir().mkpath(staging) == true);
    REQUIRE(QFile::link(staging, alias) == true);
    const QByteArray previous = qgetenv("TMPDIR");
    REQUIRE(qputenv("TMPDIR", alias.toLocal8Bit()) == true);
#endif
    RenderGraphShaderAssistance assistance(graph, editor, controller, {});
#if defined(Q_OS_LINUX) || defined(Q_OS_MACOS)
    REQUIRE((previous.isNull() == true ? qunsetenv("TMPDIR") : qputenv("TMPDIR", previous)) == true);
#endif
    assistance.SetInProcess(true);
    const auto update = [&]() { assistance.Update(package, 1, MANIFEST, SOURCE, {}); };
    update();
    assistance.SelectContext(QStringLiteral("Reads"));
    const auto hasTokens = [&editor]() { return editor.GetSemanticTokens().isEmpty() == false; };
    REQUIRE(QTest::qWaitFor(hasTokens, REPLY_WAIT_MILLISECONDS) == true);
    CHECK(editor.GetAnalysisDiagnosticCount() == 0);

    // The source reads setting LIMIT, which graph_settings.luslh no longer declares.
    QByteArray manifest = graph.GetDraft(MANIFEST);
    manifest.replace("LIMIT", "CEILING");
    REQUIRE(graph.SetText(MANIFEST, manifest) == RenderGraphDocumentStatus::Ok);
    update();
    const auto hasFindings = [&]() { return editor.GetAnalysisDiagnosticCount() > 0; };
    CHECK(QTest::qWaitFor(hasFindings, REPLY_WAIT_MILLISECONDS) == true);
    REQUIRE(graph.Undo() == true);
    update();
    const auto isRepaired = [&]() { return hasTokens() == true && editor.GetAnalysisDiagnosticCount() == 0; };
    CHECK(QTest::qWaitFor(isRepaired, REPLY_WAIT_MILLISECONDS) == true);
    CHECK(assistance.GetSelectedContext() == QStringLiteral("Reads"));

    // An edit that leaves the headers without a source says so and withdraws the old results.
    REQUIRE(graph.SetText(MANIFEST, "{") == RenderGraphDocumentStatus::Ok);
    update();
    const auto hasReason = [&assistance]() {
        return assistance.GetStatusLabel()->text().contains(QStringLiteral("not valid JSON"));
    };
    CHECK(QTest::qWaitFor(hasReason, REPLY_WAIT_MILLISECONDS) == true);
    CHECK(hasTokens() == false);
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
