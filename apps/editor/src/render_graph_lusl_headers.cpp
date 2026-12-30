#include "internal/render_graph_lusl_headers.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>

#include "internal/render_graph_lusl_record.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

// The browser counterpart of prepare_resource_headers and payload_header in
// scripts/python/ludus_tools/render_graph_language.py and of declared_resource_ports in render_graph_buffers.py, which
// own the generated text; tests/render_graph_lusl_context_tests.cpp compares the two over every shipped package.
namespace ludus::editor
{
namespace
{
using namespace foundation;

const QString BUFFER_TYPE = QStringLiteral("Buffer");

[[nodiscard]] QString ReadText(const QJsonObject& object, QLatin1StringView name)
{
    return object.value(name).toString();
}

[[nodiscard]] QString GetId(const QJsonObject& object)
{
    return ReadText(object, QLatin1StringView("id"));
}

/// The objects of array `name`, in order.
[[nodiscard]] QList<QJsonObject> ReadObjects(const QJsonObject& object, QLatin1StringView name)
{
    QList<QJsonObject> objects;
    for (const QJsonValueConstRef value : object.value(name).toArray())
    {
        objects.append(value.toObject());
    }
    return objects;
}

/// What is known about the record type of a Buffer port.
enum class RecordOrigin : uint8
{
    Words,       ///< A raw buffer, read as words.
    Record,      ///< The Buffer node declares the record.
    OtherGraph,  ///< The buffer comes from another graph of a package that uses record types.
    ProgramText, ///< The record is declared in a program source, which other sources cannot include.
};

/// The shader declaration of a Buffer node.
struct BufferRecord final
{
    RecordOrigin Origin = RecordOrigin::Words;
    QString Source;
    QString Type;
    /// The program reads the native structured buffer rather than a generated view.
    bool IsNative = false;
    /// A host publishes the records, so the view also has the active count.
    bool IsExternal = false;

    [[nodiscard]] bool operator==(const BufferRecord& other) const = default;
};

/// One member of a generated resource struct.
struct ResourceField final
{
    QString Name;
    BufferRecord Record;
    bool IsWritable = false;
    bool IsTexture = false;

    [[nodiscard]] bool operator==(const ResourceField& other) const = default;
};

/// The resources every node gives one program.
struct ProgramResources final
{
    QList<ResourceField> Fields;
    /// Two nodes give the program different ports, so no one struct fits both.
    bool IsAmbiguous = false;
};

/// The shader struct member of port `port`: its name with an upper-case first letter.
[[nodiscard]] QString GetMemberName(const QString& port)
{
    return port.left(1).toUpper() + port.mid(1);
}

/// The sibling graph of manifest `file`, such as `main.lurender.json` of `main.lushader.json`.
[[nodiscard]] QString GetGraphFile(const QString& file)
{
    const QString stem = file.left(file.lastIndexOf(QLatin1Char('.')));
    return stem.left(stem.lastIndexOf(QLatin1Char('.'))) + QStringLiteral(".lurender.json");
}

/// The configurations of `graph` and of every graph its Subgraph nodes import. False, naming the file in outError,
/// when one cannot be read.
[[nodiscard]] bool ReadConfigurations(const QMap<QString, QByteArray>& files,
                                      const QString& graph,
                                      QList<QJsonObject>& outConfigurations,
                                      QString& outError)
{
    outConfigurations.clear();
    QSet<QString> visited;
    QStringList pending{graph};
    while (pending.isEmpty() == false)
    {
        const QString file = pending.takeFirst();
        if (visited.contains(file) == true)
        {
            continue;
        }
        visited.insert(file);
        const QJsonDocument document = QJsonDocument::fromJson(files.value(file));
        if (document.isObject() == false)
        {
            outError = QStringLiteral("its graph %1 is missing or not valid JSON. Repair the graph").arg(file);
            return false;
        }
        for (const QJsonObject& configuration : ReadObjects(document.object(), QLatin1StringView("configurations")))
        {
            outConfigurations.append(configuration);
            for (const QJsonObject& node : ReadObjects(configuration, QLatin1StringView("nodes")))
            {
                if (ReadText(node, QLatin1StringView("kind")) == QStringLiteral("Subgraph"))
                {
                    // Assets are relative to the package, not to the importing graph.
                    pending.append(ReadText(node, QLatin1StringView("asset")));
                }
            }
        }
    }
    return true;
}

/// Reads the ports of one graph configuration.
class ConfigurationReader final
{
public:
    /// `programSources` are the sources of the manifest's programs; `hasRecords` says that a Buffer node of the package
    /// declares a record type.
    ConfigurationReader(const QJsonObject& configuration, const QSet<QString>& programSources, bool hasRecords)
        : mProgramSources(programSources), mHasRecords(hasRecords)
    {
        for (const QJsonObject& node : ReadObjects(configuration, QLatin1StringView("nodes")))
        {
            mNodes.insert(GetId(node), node);
        }
        for (const QJsonObject& edge : ReadObjects(configuration, QLatin1StringView("edges")))
        {
            mOrigins.insert(ReadText(edge, QLatin1StringView("to")), ReadText(edge, QLatin1StringView("from")));
        }
    }

    /// The members a program of `node` receives: its Buffer ports, then the textures it writes and samples.
    [[nodiscard]] QList<ResourceField> ReadFields(const QJsonObject& node) const
    {
        const QList<QJsonObject> inputs = ReadObjects(node, QLatin1StringView("inputs"));
        const QList<QJsonObject> outputs = ReadObjects(node, QLatin1StringView("outputs"));
        const QString colorTexture = QStringLiteral("ColorTexture");
        QSet<QString> writtenBuffers;
        QSet<QString> colorTargets;
        QList<ResourceField> written;
        for (const QJsonObject& output : outputs)
        {
            const QString target = ReadText(output, QLatin1StringView("target"));
            const QString type = ReadText(output, QLatin1StringView("type"));
            if (type == BUFFER_TYPE)
            {
                writtenBuffers.insert(target);
            }
            if (type == colorTexture)
            {
                colorTargets.insert(target);
            }
            if (ReadText(output, QLatin1StringView("access")) == QStringLiteral("ShaderReadWrite"))
            {
                written.append(makeTexture(target, true));
            }
        }
        QList<ResourceField> fields;
        QList<ResourceField> sampled;
        bool canSample = ReadText(node, QLatin1StringView("kind")) == QStringLiteral("ComputePipeline");
        for (const QJsonObject& input : inputs)
        {
            const QString port = GetId(input);
            const QString type = ReadText(input, QLatin1StringView("type"));
            canSample = canSample == true && type != QStringLiteral("DepthTexture");
            if (type == BUFFER_TYPE)
            {
                ResourceField field;
                field.Name = GetMemberName(port);
                field.Record = findRecord(node, port);
                field.IsWritable = writtenBuffers.contains(port);
                fields.append(field);
            }
            else if (type == colorTexture && colorTargets.contains(port) == false)
            {
                sampled.append(makeTexture(port, false));
            }
        }
        fields.append(written);
        if (canSample == true)
        {
            fields.append(sampled);
        }
        return fields;
    }

private:
    [[nodiscard]] static ResourceField makeTexture(const QString& port, bool isWritable)
    {
        ResourceField field;
        field.Name = GetMemberName(port);
        field.IsWritable = isWritable;
        field.IsTexture = true;
        return field;
    }

    /// Follow the connection of Buffer port `port` to the node that owns the buffer.
    [[nodiscard]] BufferRecord findRecord(const QJsonObject& node, const QString& port) const
    {
        QSet<QString> visited;
        QString endpoint = GetId(node) + QLatin1Char('.') + port;
        while (visited.contains(endpoint) == false && mOrigins.contains(endpoint) == true)
        {
            visited.insert(endpoint);
            const QStringList origin = mOrigins.value(endpoint).split(QLatin1Char('.'));
            const QJsonObject source = mNodes.value(origin.first());
            if (ReadText(source, QLatin1StringView("kind")) == BUFFER_TYPE)
            {
                return readRecord(source);
            }
            // A pass that writes a buffer in place passes on the record of its own input.
            QString input;
            for (const QJsonObject& output : ReadObjects(source, QLatin1StringView("outputs")))
            {
                if (GetId(output) == origin.last() && ReadText(output, QLatin1StringView("type")) == BUFFER_TYPE)
                {
                    input = ReadText(output, QLatin1StringView("target"));
                    break;
                }
            }
            if (input.isEmpty() == true)
            {
                // The graph's own input or a Subgraph output: only the build's plan follows it to its Buffer node.
                BufferRecord record;
                record.Origin = mHasRecords == true ? RecordOrigin::OtherGraph : RecordOrigin::Words;
                return record;
            }
            endpoint = GetId(source) + QLatin1Char('.') + input;
        }
        return {};
    }

    [[nodiscard]] BufferRecord readRecord(const QJsonObject& buffer) const
    {
        const QJsonObject declaration = buffer.value(QLatin1StringView("shader_struct")).toObject();
        BufferRecord record;
        if (declaration.isEmpty() == true)
        {
            return record;
        }
        record.Source = ReadText(declaration, QLatin1StringView("source"));
        record.Type = ReadText(declaration, QLatin1StringView("type"));
        record.IsNative = ReadText(declaration, QLatin1StringView("access")) == QStringLiteral("Structured");
        record.IsExternal = declaration.contains(QLatin1StringView("external_input"));
        record.Origin =
            mProgramSources.contains(record.Source) == true ? RecordOrigin::ProgramText : RecordOrigin::Record;
        return record;
    }

    QMap<QString, QJsonObject> mNodes;
    /// Input endpoint to the output endpoint connected to it, both `node.port`.
    QMap<QString, QString> mOrigins;
    QSet<QString> mProgramSources;
    bool mHasRecords = false;
};

/// Combine another node's use of a program. A record that only one use can resolve types both.
void MergeFields(const QList<ResourceField>& fields, ProgramResources& inoutResources)
{
    if (inoutResources.Fields.size() != fields.size())
    {
        inoutResources.IsAmbiguous = true;
        return;
    }
    for (qsizetype index = 0; index < fields.size(); ++index)
    {
        ResourceField& previous = inoutResources.Fields[index];
        const ResourceField& field = fields.at(index);
        if (previous.Name != field.Name || previous.IsWritable != field.IsWritable ||
            previous.IsTexture != field.IsTexture ||
            (previous.Record != field.Record && previous.Record.Origin == RecordOrigin::Record &&
             field.Record.Origin == RecordOrigin::Record))
        {
            inoutResources.IsAmbiguous = true;
            return;
        }
        if (previous.Record.Origin == RecordOrigin::Words || field.Record.Origin == RecordOrigin::Record)
        {
            previous.Record = field.Record;
        }
    }
}

/// The programs a node can run in the stages that read graph resources, including the ones its options select.
[[nodiscard]] QStringList ListPrograms(const QJsonObject& node)
{
    static const QSet<QString> STAGES{QStringLiteral("compute"),
                                      QStringLiteral("ray_generation"),
                                      QStringLiteral("miss"),
                                      QStringLiteral("closest_hit")};
    QStringList programs;
    for (const QJsonObject& shader : ReadObjects(node, QLatin1StringView("shaders")))
    {
        if (STAGES.contains(ReadText(shader, QLatin1StringView("stage"))) == false)
        {
            continue;
        }
        programs.append(ReadText(shader, QLatin1StringView("program")));
        const QString target = QStringLiteral("shaders.%1.program").arg(GetId(shader));
        for (const QJsonObject& option : ReadObjects(node, QLatin1StringView("options")))
        {
            if (ReadText(option, QLatin1StringView("target")) == target)
            {
                for (const QJsonValueConstRef value : option.value(QLatin1StringView("values")).toArray())
                {
                    programs.append(value.toString());
                }
            }
        }
    }
    return programs;
}

/// The resources of each program that a node of `configurations` runs.
[[nodiscard]] QMap<QString, ProgramResources> ReadProgramResources(const QList<QJsonObject>& configurations,
                                                                   const QSet<QString>& programSources)
{
    bool hasRecords = false;
    for (const QJsonObject& configuration : configurations)
    {
        for (const QJsonObject& node : ReadObjects(configuration, QLatin1StringView("nodes")))
        {
            hasRecords = hasRecords == true || node.contains(QLatin1StringView("shader_struct")) == true;
        }
    }
    QMap<QString, ProgramResources> resources;
    for (const QJsonObject& configuration : configurations)
    {
        const ConfigurationReader reader(configuration, programSources, hasRecords);
        for (const QJsonObject& node : ReadObjects(configuration, QLatin1StringView("nodes")))
        {
            const QStringList programs = ListPrograms(node);
            const QList<ResourceField> fields =
                programs.isEmpty() == true ? QList<ResourceField>() : reader.ReadFields(node);
            if (fields.isEmpty() == true)
            {
                continue;
            }
            for (const QString& program : programs)
            {
                if (resources.contains(program) == true)
                {
                    MergeFields(fields, resources[program]);
                }
                else
                {
                    resources.insert(program, ProgramResources{ .Fields = fields, .IsAmbiguous = false });
                }
            }
        }
    }
    return resources;
}

/// Whether `program`'s function takes its graph resources as a `<Function>Resources` parameter.
[[nodiscard]] bool RequestsResources(const QMap<QString, QByteArray>& files, const QJsonObject& program)
{
    const QLatin1StringView choice("graph_resources");
    if (program.contains(choice) == true)
    {
        return program.value(choice).toBool();
    }
    const QString stage = ReadText(program, QLatin1StringView("stage"));
    const QString output = ReadText(program, QLatin1StringView("output"));
    const bool isGenerator = stage == QStringLiteral("compute") || stage == QStringLiteral("ray_generation");
    const bool isHit = stage == QStringLiteral("miss") || stage == QStringLiteral("closest_hit");
    if ((isGenerator == false || output != QStringLiteral("Radiance")) &&
        (isHit == false || output != QStringLiteral("ScenePayload")))
    {
        return false;
    }
    static const QRegularExpression IGNORED(QStringLiteral(R"(/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*")"),
                                            QRegularExpression::DotMatchesEverythingOption);
    QString text = QString::fromUtf8(files.value(ReadText(program, QLatin1StringView("source"))));
    text.replace(IGNORED, QStringLiteral(" "));
    const QString function = QRegularExpression::escape(ReadText(program, QLatin1StringView("function")));
    const QRegularExpression parameter(
        QStringLiteral(R"(\b%1\s*\([^()]*\b%1Resources\s+[A-Za-z_]\w*\s*\))").arg(function));
    return parameter.match(text).hasMatch();
}

/// Writes the declarations of one generated resources header.
class ResourcesWriter final
{
public:
    /// Declare the resource struct of `function`. False, with a clause in outError, for a record it cannot read.
    [[nodiscard]] bool AddFunction(const QMap<QString, QByteArray>& files,
                                   const QString& sdkDirectory,
                                   const QString& function,
                                   QList<ResourceField> fields,
                                   QString& outError)
    {
        Sort(fields.data(),
             static_cast<usize>(fields.size()),
             [](const ResourceField& left, const ResourceField& right) { return left.Name < right.Name; });
        QStringList members;
        for (const ResourceField& field : fields)
        {
            QString arrays;
            if (field.Record.Origin != RecordOrigin::Words &&
                addRecord(files, sdkDirectory, field, arrays, outError) == false)
            {
                return false;
            }
            members.append(QStringLiteral("%1 %2;").arg(addView(field, arrays), field.Name));
        }
        mResources.append(QStringLiteral("struct %1Resources { %2 };").arg(function, members.join(QLatin1Char(' '))));
        return true;
    }

    [[nodiscard]] QByteArray GetText() const
    {
        QStringList lines{QStringLiteral("#pragma once")};
        for (const uint32 length : mLengths)
        {
            lines.append(QStringLiteral("static const uint32 %1 = %2;").arg(getLengthName(length)).arg(length));
        }
        lines += {QStringLiteral("extern slang"), QStringLiteral("{")};
        lines += mRecords;
        lines += mViews;
        lines += mResources;
        lines += {QStringLiteral("};"), QString()};
        return lines.join(QLatin1Char('\n')).toUtf8();
    }

private:
    [[nodiscard]] static QString getLengthName(uint32 length)
    {
        return QStringLiteral("LUDUS_GRAPH_REFLECTED_ARRAY_LENGTH_%1").arg(length);
    }

    /// Declare the record of `field`; outArrays receives the view's accessors of its struct arrays.
    [[nodiscard]] bool addRecord(const QMap<QString, QByteArray>& files,
                                 const QString& sdkDirectory,
                                 const ResourceField& field,
                                 QString& outArrays,
                                 QString& outError)
    {
        const BufferRecord& record = field.Record;
        if (record.Origin == RecordOrigin::OtherGraph)
        {
            outError = QStringLiteral("only the native Editor's build can follow Buffer %1 to the record type another "
                                      "graph gives it. Open this project there for LUSL assistance")
                           .arg(field.Name);
            return false;
        }
        if (record.Origin == RecordOrigin::ProgramText)
        {
            outError =
                QStringLiteral("Buffer %1 needs a shared .luslh declaration of %2, not one in program source %3. "
                               "Select that declaration in Buffer sizing")
                    .arg(field.Name, record.Type, record.Source);
            return false;
        }
        if (record.Source.endsWith(GetShaderIncludeSuffix(RenderGraphShaderLanguage::Lusl)) == false)
        {
            outError =
                QStringLiteral("Buffer %1 has record type %2 from the Slang source %3, which only the native "
                               "Editor's build can read. Open this project there for LUSL assistance, or declare "
                               "the record in a .luslh header")
                    .arg(field.Name, record.Type, record.Source);
            return false;
        }
        QList<RenderGraphLuslRecordStruct> structs;
        QString reason;
        if (ReadRenderGraphLuslRecord(files, sdkDirectory, record.Source, record.Type, structs, reason) == false)
        {
            outError = QStringLiteral("%1, the record of Buffer %2, %3").arg(record.Source, field.Name, reason);
            return false;
        }
        for (const RenderGraphLuslRecordStruct& declared : structs)
        {
            const QString text = declareRecord(declared);
            const QString previous = mRecordTexts.value(declared.Name, text);
            if (previous != text)
            {
                outError = QStringLiteral("its Buffers use two different record types named %1. Give them distinct "
                                          "names")
                               .arg(declared.Name);
                return false;
            }
            if (mRecordTexts.contains(declared.Name) == false)
            {
                mRecordTexts.insert(declared.Name, text);
                mRecords.append(text);
            }
        }
        outArrays = declareArrays(structs.last(), field.IsWritable);
        return true;
    }

    [[nodiscard]] QString declareRecord(const RenderGraphLuslRecordStruct& record)
    {
        QStringList fields;
        for (const RenderGraphLuslRecordField& field : record.Fields)
        {
            QString lengths;
            for (const uint32 length : field.Lengths)
            {
                mLengths.insert(length, length);
                lengths += QStringLiteral("[%1]").arg(getLengthName(length));
            }
            fields.append(QStringLiteral("%1 %2%3;").arg(field.Type, field.Name, lengths));
        }
        return QStringLiteral("struct %1 { %2 };").arg(record.Name, fields.join(QLatin1Char(' ')));
    }

    /// Element accessors of the record's fixed arrays of structs.
    [[nodiscard]] static QString declareArrays(const RenderGraphLuslRecordStruct& record, bool isWritable)
    {
        const QString parameters = QStringLiteral("in uint32 recordIndex, in uint32 elementIndex");
        QString text;
        for (const RenderGraphLuslRecordField& field : record.Fields)
        {
            if (field.IsStruct == false || field.Lengths.size() != 1)
            {
                continue;
            }
            text += QStringLiteral(" %1 Load%2(%3);").arg(field.Type, field.Name, parameters);
            if (isWritable == true)
            {
                text += QStringLiteral(" void Store%1(%2, in %3 element);").arg(field.Name, parameters, field.Type);
            }
        }
        return text;
    }

    /// Declare the view of `field` once and return its type.
    [[nodiscard]] QString addView(const ResourceField& field, const QString& arrays)
    {
        const QString access = field.IsWritable == true ? QStringLiteral("Writable") : QStringLiteral("ReadOnly");
        if (field.IsTexture == true)
        {
            const QString view = QStringLiteral("Graph%1TextureView").arg(access);
            declareView(view,
                        QStringLiteral("uint32x2 GetDimensions(); float32x4 Load(in uint32x2 positionPixel);%1")
                            .arg(field.IsWritable == true
                                     ? QStringLiteral(" void Store(in uint32x2 positionPixel, in float32x4 value);")
                                     : QString()));
            return view;
        }
        const bool isRecord = field.Record.Origin == RecordOrigin::Record;
        if (isRecord == true && field.Record.IsNative == true)
        {
            return QStringLiteral("%1StructuredBuffer<%2>")
                .arg(field.IsWritable == true ? QStringLiteral("RW") : QString(), field.Record.Type);
        }
        const QString element = isRecord == true ? field.Record.Type : QStringLiteral("uint32x4");
        const bool isExternal = isRecord == true && field.Record.IsExternal == true;
        const QString view = isExternal == true ? QStringLiteral("GraphExternal%1View").arg(element)
                             : isRecord == true ? QStringLiteral("Graph%1%2View").arg(access, element)
                                                : QStringLiteral("Graph%1BufferWordsView").arg(access);
        // Writable word buffers support atomics and SDK helpers taking a buffer handle.
        QString text = isRecord == false && field.IsWritable == true
                           ? QStringLiteral("RWStructuredBuffer<uint32x4> Words; ")
                           : QString();
        text += QStringLiteral("uint32 GetCount(); %1 Load(in uint32 index);").arg(element);
        if (field.IsWritable == true)
        {
            text += QStringLiteral(" void Store(in uint32 index, in %1 record);").arg(element);
        }
        if (isRecord == true)
        {
            if (isExternal == true)
            {
                text += QStringLiteral(" uint32 GetActiveCount(); bool HasProvider();");
            }
            text += QStringLiteral(" uint32 GetByteSize(); uint32 LoadWord(in uint32 byteOffset);");
            if (field.IsWritable == true)
            {
                text += QStringLiteral(" void StoreWord(in uint32 byteOffset, in uint32 word);");
            }
        }
        declareView(view, text + arrays);
        return view;
    }

    void declareView(const QString& view, const QString& members)
    {
        const QString text = QStringLiteral("struct %1 { %2 };").arg(view, members);
        if (mViews.contains(text) == false)
        {
            mViews.append(text);
        }
    }

    /// Array lengths in ascending order, each mapped to itself.
    QMap<uint32, uint32> mLengths;
    /// Record name to its declaration.
    QMap<QString, QString> mRecordTexts;
    QStringList mRecords;
    QStringList mViews;
    QStringList mResources;
};

/// The LUSL spelling of payload field type `type`, which a Slang payload source spells as `float3` or `uint`.
[[nodiscard]] QString GetPayloadType(const QString& type)
{
    static const QRegularExpression SLANG_TYPE(QStringLiteral("^(float|uint|int)((?:[234](?:x[234])?)?)$"));
    const QRegularExpressionMatch match = SLANG_TYPE.match(type);
    const bool isFloat = match.captured(1) == QStringLiteral("float");
    const QString size = match.captured(2);
    if (match.hasMatch() == false || (isFloat == false && size.contains(QLatin1Char('x')) == true))
    {
        return type;
    }
    return match.captured(1) + QStringLiteral("32") + (size.isEmpty() == true ? QString() : QLatin1Char('x') + size);
}
} // namespace

bool MakeRenderGraphResourcesHeader(const QMap<QString, QByteArray>& files,
                                    const QString& sdkDirectory,
                                    const QString& manifestFile,
                                    const QJsonObject& manifest,
                                    const QString& module,
                                    QByteArray& outHeader,
                                    QString& outError)
{
    outHeader.clear();
    QSet<QString> sources;
    QList<QJsonObject> programs;
    for (const QJsonObject& program : ReadObjects(manifest, QLatin1StringView("programs")))
    {
        const QString source = ReadText(program, QLatin1StringView("source"));
        sources.insert(source);
        if (source == module && RequestsResources(files, program) == true)
        {
            programs.append(program);
        }
    }
    if (programs.isEmpty() == true)
    {
        outError = QStringLiteral("no function of %1 that a program runs has a final <Function>Resources parameter, "
                                  "which that header declares. Use Shader API → Add Resource Access")
                       .arg(module);
        return false;
    }
    QList<QJsonObject> configurations;
    if (ReadConfigurations(files, GetGraphFile(manifestFile), configurations, outError) == false)
    {
        return false;
    }
    const QMap<QString, ProgramResources> resources = ReadProgramResources(configurations, sources);
    QStringList functions;
    QMap<QString, ProgramResources> functionResources;
    for (const QJsonObject& program : programs)
    {
        const QString function = ReadText(program, QLatin1StringView("function"));
        if (functions.contains(function) == false)
        {
            functions.append(function);
        }
        const QString identity = GetId(program);
        if (resources.contains(identity) == false)
        {
            continue;
        }
        const ProgramResources& candidate = resources[identity];
        ProgramResources& selected = functionResources[function];
        if (candidate.IsAmbiguous == true ||
            (selected.Fields.isEmpty() == false && selected.Fields != candidate.Fields))
        {
            outError =
                QStringLiteral("graph nodes give %1 different ports. Use matching ports, or another function for "
                               "one of them")
                    .arg(function);
            return false;
        }
        selected = candidate;
    }
    ResourcesWriter writer;
    for (const QString& function : functions)
    {
        if (writer.AddFunction(files, sdkDirectory, function, functionResources.value(function).Fields, outError) ==
            false)
        {
            return false;
        }
    }
    outHeader = writer.GetText();
    return true;
}

bool MakeRenderGraphPayloadHeader(const QMap<QString, QByteArray>& files,
                                  const QJsonObject& manifest,
                                  QByteArray& outHeader,
                                  QString& outError)
{
    outHeader.clear();
    QString payload;
    for (const QJsonObject& technique : ReadObjects(manifest, QLatin1StringView("techniques")))
    {
        if (GetId(technique) == QStringLiteral("RendererTriangles.RayTracing"))
        {
            payload = ReadText(technique.value(QLatin1StringView("scene_interface")).toObject(),
                               QLatin1StringView("payload"));
        }
    }
    if (payload.isEmpty() == true)
    {
        outError = QStringLiteral("the manifest names no scene_interface.payload for "
                                  "RendererTriangles.RayTracing. Add the payload source there");
        return false;
    }
    static const QRegularExpression COMMENT(QStringLiteral(R"(/\*.*?\*/|//[^\n]*)"),
                                            QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression DIRECTIVE(QStringLiteral(R"(^\s*#\s*(?:pragma|line|include)\b[^\n]*$)"),
                                              QRegularExpression::MultilineOption);
    static const QRegularExpression PAYLOAD(QStringLiteral(R"(struct\s+ScenePayload\s*\{([^{}]*)\}\s*;)"));
    static const QRegularExpression FIELD(
        QStringLiteral(R"(^([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*(?:\s*\[\s*[0-9]+\s*\])?)$)"));
    QString text = QString::fromUtf8(files.value(payload));
    text.remove(COMMENT);
    text.remove(DIRECTIVE);
    const QRegularExpressionMatch match = PAYLOAD.match(text);
    if (match.hasMatch() == false)
    {
        outError =
            QStringLiteral("payload source %1 declares no flat struct ScenePayload. Declare it there").arg(payload);
        return false;
    }
    QString header = QStringLiteral("// Generated by the render-graph build from the authored scene payload; do not "
                                    "edit.\n#pragma once\n#include \"scene_shader.luslh\"\n\nextern slang\n{\n"
                                    "    struct ScenePayload\n    {\n");
    for (const QString& part : match.captured(1).split(QLatin1Char(';')))
    {
        const QString declaration = part.trimmed();
        if (declaration.isEmpty() == true)
        {
            continue;
        }
        const QRegularExpressionMatch field = FIELD.match(declaration);
        if (field.hasMatch() == false)
        {
            outError = QStringLiteral("ScenePayload in %1 has the unsupported field \"%2\". Use plain fields and "
                                      "arrays with a literal length")
                           .arg(payload, declaration.simplified());
            return false;
        }
        header += QStringLiteral("        %1 %2;\n").arg(GetPayloadType(field.captured(1)), field.captured(2));
    }
    header += QStringLiteral("    };\n"
                             "    SceneQuery TraceAndShade(in SceneContext scene, inout RayQueryContext queries, "
                             "in Ray ray, inout ScenePayload payload);\n"
                             "    SceneQuery LoadVisibilityAndShade(in SceneContext scene, inout RayQueryContext "
                             "queries, in RayLaunch launch, inout ScenePayload payload);\n};\n");
    outHeader = header.toUtf8();
    return true;
}
} // namespace ludus::editor
