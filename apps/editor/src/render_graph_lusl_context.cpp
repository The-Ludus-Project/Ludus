#include "internal/render_graph_lusl_context.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_graph_lusl_headers.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>

// The browser counterpart of scripts/python/ludus_tools/render_graph_language.py: schema_header, settings_header and
// stage_generated_headers there own the generated text, and
// tests/render_graph_lusl_context_tests.cpp compares the two over every shipped package. render_graph_lusl_headers.cpp
// generates the resource and payload headers.
namespace ludus::editor
{
namespace
{
const QString SDK_DIRECTORY = QStringLiteral("_ludus_ray");
const QString GRAPH_DIRECTORY = QStringLiteral("_ludus_graph");
const QString SCHEMA_HEADER = QStringLiteral("graph_schemas.luslh");
const QString SETTINGS_HEADER = QStringLiteral("graph_settings.luslh");
const QString RESOURCES_HEADER = QStringLiteral("graph_resources.luslh");
const QString PAYLOAD_HEADER = QStringLiteral("graph_payload.luslh");
/// Fields of the RendererStatic schema whose programs draw into a visibility buffer.
constexpr qsizetype VISIBILITY_STATIC_FIELDS = 8;

[[nodiscard]] QString ReadText(const QJsonObject& object, QLatin1StringView name)
{
    return object.value(name).toString();
}

[[nodiscard]] QString GetId(const QJsonObject& object)
{
    return ReadText(object, QLatin1StringView("id"));
}

/// The objects of array `name`, by their `id`.
[[nodiscard]] QMap<QString, QJsonObject> IndexObjects(const QJsonObject& manifest, QLatin1StringView name)
{
    QMap<QString, QJsonObject> objects;
    for (const QJsonValueConstRef value : manifest.value(name).toArray())
    {
        const QJsonObject object = value.toObject();
        objects.insert(GetId(object), object);
    }
    return objects;
}

[[nodiscard]] bool IsRasterStage(const QString& stage)
{
    return stage == QStringLiteral("vertex") || stage == QStringLiteral("fragment");
}

[[nodiscard]] bool IsRayStage(const QString& stage)
{
    return stage == QStringLiteral("ray_generation") || stage == QStringLiteral("miss") ||
           stage == QStringLiteral("closest_hit");
}

/// The LUSL spelling of manifest field type `type`, such as "Float3"; empty for one LUSL programs cannot read.
[[nodiscard]] QString GetFieldType(const QString& type)
{
    struct Family final
    {
        QLatin1StringView Name;
        QLatin1StringView Spelling;
    };
    for (const Family& family : {Family{QLatin1StringView("Float"), QLatin1StringView("float32")},
                                 Family{QLatin1StringView("UInt"), QLatin1StringView("uint32")},
                                 Family{QLatin1StringView("Int"), QLatin1StringView("int32")}})
    {
        if (type.startsWith(family.Name) == false)
        {
            continue;
        }
        const QString size = type.sliced(family.Name.size());
        if (size == QStringLiteral("32"))
        {
            return family.Spelling;
        }
        if (size == QStringLiteral("2") || size == QStringLiteral("3") || size == QStringLiteral("4"))
        {
            return family.Spelling + QLatin1Char('x') + size;
        }
    }
    return {};
}

/// How the generated wrapper of `program` declares `binding`.
[[nodiscard]] QString GetBindingType(const QJsonObject& program, const QJsonObject& binding)
{
    QString schema = ReadText(binding, QLatin1StringView("schema"));
    if (IsRayStage(ReadText(program, QLatin1StringView("stage"))) == false)
    {
        return schema;
    }
    return (ReadText(binding, QLatin1StringView("access")) == QStringLiteral("Read")
                ? QStringLiteral("StructuredBuffer<%1>")
                : QStringLiteral("RWStructuredBuffer<%1>"))
        .arg(schema);
}

/// The programs a forward or deferred scene interface of the manifest's techniques calls.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the programs, then the techniques.
[[nodiscard]] QSet<QString> FindForwardPrograms(const QMap<QString, QJsonObject>& programs,
                                                const QMap<QString, QJsonObject>& techniques)
{
    const QString clusteredForward = QStringLiteral("ClusteredForward");
    const QString clusteredDeferred = QStringLiteral("ClusteredDeferred");
    const QLatin1StringView fragment("fragment");
    QSet<QString> found;
    for (const QJsonObject& technique : techniques)
    {
        const QString profile =
            ReadText(technique.value(QLatin1StringView("scene_interface")).toObject(), QLatin1StringView("profile"));
        if (profile != QStringLiteral("ForwardLit") && profile != clusteredForward && profile != clusteredDeferred)
        {
            continue;
        }
        for (const QLatin1StringView stage : {QLatin1StringView("vertex"), fragment})
        {
            if (technique.contains(stage) == true)
            {
                found.insert(ReadText(technique, stage));
            }
        }
        const QJsonObject depth = techniques.value(QStringLiteral("DefaultStaticOpaque.DepthOnly"));
        if ((profile == clusteredForward || profile == clusteredDeferred) && depth.contains(fragment) == true)
        {
            found.insert(ReadText(depth, fragment));
        }
        const QString lighting = QStringLiteral("DeferredLighting");
        if (profile == clusteredDeferred && programs.contains(lighting) == true)
        {
            found.insert(lighting);
        }
    }
    return found;
}

/// Declarations every program of a forward or deferred scene interface can use.
constexpr const char* FORWARD_DECLARATIONS = R"(
    /// Forward and deferred scene-interface callback types and engine entry helpers.
    struct Input {};
    struct Varying {};
    struct SurfaceSample
    {
        float32x4 BaseColor;
        float32x3 NormalWorld;
        float32x3 ViewDirectionWorld;
        float32 Metallic;
        float32 Roughness;
        float32x3 Emission;
        float32 Alpha;
        float32x3 StrandWorld;
        float32 SkinProfile;
    };
    struct DeferredVarying
    {
        float32x4 PositionClip;
    };
    struct DeferredLightingOutput
    {
        float32x4 Color;
        float32 Depth;
    };
    Varying VertexMain(in Input value);
    float32x4 FragmentMain(in Varying value);
    SurfaceSample SampleMaterial(in Varying value);
    float32x4 ShadeMaterial(in SurfaceSample surface, in Varying value);
    void OpaqueDepthMain(in Varying value);
    DeferredLightingOutput ResolveDeferredLighting(in DeferredVarying value);
)";

/// The schemas and bindings the raster and ray programs of `module` read. outHeader is empty when it has none.
[[nodiscard]] bool
MakeSchemaHeader(const QJsonObject& manifest, const QString& module, QByteArray& outHeader, QString& outError)
{
    const QMap<QString, QJsonObject> programs = IndexObjects(manifest, QLatin1StringView("programs"));
    const QMap<QString, QJsonObject> schemas = IndexObjects(manifest, QLatin1StringView("schemas"));
    const QSet<QString> forwardPrograms =
        FindForwardPrograms(programs, IndexObjects(manifest, QLatin1StringView("techniques")));
    QMap<QString, QJsonObject> used;
    QMap<QString, QString> bindings;
    bool hasRaster = false;
    bool isForward = false;
    for (QMap<QString, QJsonObject>::const_iterator entry = programs.cbegin(); entry != programs.cend(); ++entry)
    {
        const QJsonObject& program = entry.value();
        const QString stage = ReadText(program, QLatin1StringView("stage"));
        const bool isRaster = IsRasterStage(stage);
        if (ReadText(program, QLatin1StringView("source")) != module ||
            (isRaster == false && IsRayStage(stage) == false))
        {
            continue;
        }
        hasRaster = hasRaster == true || isRaster == true;
        isForward = isForward == true || forwardPrograms.contains(entry.key()) == true;
        if (isRaster == true)
        {
            for (const QLatin1StringView side : {QLatin1StringView("input"), QLatin1StringView("output")})
            {
                const QString schema = ReadText(program, side);
                if (schemas.contains(schema) == true)
                {
                    used.insert(schema, schemas.value(schema));
                }
            }
        }
        for (const QJsonValueConstRef value : program.value(QLatin1StringView("bindings")).toArray())
        {
            const QJsonObject binding = value.toObject();
            const QString schema = ReadText(binding, QLatin1StringView("schema"));
            const QString identity = GetId(binding);
            const QString type = GetBindingType(program, binding);
            if (schemas.contains(schema) == false)
            {
                outError = QStringLiteral("Binding '%1' of program '%2' names the missing schema '%3'. Repair the "
                                          "shader manifest, then Retry assistance.")
                               .arg(identity, entry.key(), schema);
                return false;
            }
            used.insert(schema, schemas.value(schema));
            if (bindings.value(identity, type) != type)
            {
                outError = QStringLiteral("Programs of %1 bind '%2' as both %3 and %4. Give the bindings different "
                                          "IDs or the programs different sources.")
                               .arg(module, identity, bindings.value(identity), type);
                return false;
            }
            bindings.insert(identity, type);
        }
    }
    outHeader.clear();
    if (used.isEmpty() == true && bindings.isEmpty() == true && isForward == false)
    {
        return true;
    }
    QString text = QStringLiteral("// Generated by the render-graph build from the manifest schemas; do not edit.\n"
                                  "// docs/modules/tooling/shader-language.md#render-graph-programs\n"
                                  "#pragma once\n\nextern slang\n{\n");
    bool isFirst = true;
    for (QMap<QString, QJsonObject>::const_iterator entry = used.cbegin(); entry != used.cend(); ++entry)
    {
        text += isFirst == true ? QString() : QStringLiteral("\n");
        isFirst = false;
        text += QStringLiteral("    /// The %1 schema %2.\n    struct %2\n    {\n")
                    .arg(ReadText(entry.value(), QLatin1StringView("role")), entry.key());
        for (const QJsonValueConstRef value : entry.value().value(QLatin1StringView("fields")).toArray())
        {
            const QJsonObject field = value.toObject();
            const QString type = ReadText(field, QLatin1StringView("type"));
            const QString spelling = GetFieldType(type);
            if (spelling.isEmpty() == true)
            {
                outError = QStringLiteral("Field %1 of schema %2 has type %3, which LUSL programs cannot read yet.")
                               .arg(GetId(field), entry.key(), type);
                return false;
            }
            text += QStringLiteral("        %1 %2;\n").arg(spelling, GetId(field));
        }
        text += QStringLiteral("    };\n");
    }
    text += bindings.isEmpty() == true ? QString() : QStringLiteral("\n");
    for (QMap<QString, QString>::const_iterator entry = bindings.cbegin(); entry != bindings.cend(); ++entry)
    {
        text += QStringLiteral("    /// Binding %1: %2.\n    %2 %1;\n").arg(entry.key(), entry.value());
    }
    if (hasRaster == true &&
        schemas.value(QStringLiteral("RendererStatic")).value(QLatin1StringView("fields")).toArray().size() ==
            VISIBILITY_STATIC_FIELDS)
    {
        text += QStringLiteral("\n    /// Visibility-buffer encoding helpers injected from visibility_buffer.slang.\n"
                               "    uint32 GetRasterPrimitiveIndex(in float32x2 primitive);\n"
                               "    float32x4 EncodeVisibility(in uint32 instanceIndex, in uint32 primitiveIndex);\n");
    }
    text += isForward == true ? QString::fromLatin1(FORWARD_DECLARATIONS) : QString();
    text += QStringLiteral("};\n");
    outHeader = text.toUtf8();
    return true;
}

/// LUSL declarations of the manifest settings; empty when it declares none.
[[nodiscard]] QByteArray MakeSettingsHeader(const QJsonObject& manifest)
{
    const QJsonArray settings = manifest.value(QLatin1StringView("settings")).toArray();
    if (settings.isEmpty() == true)
    {
        return {};
    }
    QString text = QStringLiteral("// Generated by the render-graph build from manifest settings; do not edit.\n"
                                  "#pragma once\n\nextern slang\n{\n");
    for (const QJsonValueConstRef value : settings)
    {
        const QJsonObject setting = value.toObject();
        const QString type = ReadText(setting, QLatin1StringView("type"));
        text += QStringLiteral("    static const %1 %2;\n")
                    .arg(type == QStringLiteral("Bool") ? QStringLiteral("bool") : GetFieldType(type), GetId(setting));
    }
    text += QStringLiteral("};\n");
    return text.toUtf8();
}

/// The `--define` arguments of `program`'s configuration values, in name order.
[[nodiscard]] QStringList MakeDefines(const QJsonObject& program)
{
    QStringList arguments;
    const QJsonObject values = program.value(QLatin1StringView("configuration_values")).toObject();
    for (QJsonObject::const_iterator entry = values.constBegin(); entry != values.constEnd(); ++entry)
    {
        const QJsonValue value = entry.value();
        const qint64 number = value.isBool() == true ? static_cast<qint64>(value.toBool()) : value.toInteger();
        arguments += {QStringLiteral("--define"), QStringLiteral("%1=%2").arg(entry.key()).arg(number)};
    }
    return arguments;
}

/// Add the SDK's LUSL headers, which the Editor embeds, below SDK_DIRECTORY.
void AddSdkHeaders(QMap<QString, QByteArray>& inoutFiles)
{
    for (const QString& name : {QStringLiteral("foundation_math.luslh"),
                                QStringLiteral("ray_shader.luslh"),
                                QStringLiteral("scene_payload.luslh"),
                                QStringLiteral("scene_shader.luslh"),
                                QStringLiteral("scene_triangle_queries.luslh"),
                                QStringLiteral("triangle_loop_queries.luslh"),
                                QStringLiteral("compute_bvh_queries.luslh"),
                                QStringLiteral("spatial_antialiasing.luslh")})
    {
        QFile header(QStringLiteral(":/lusl-sdk/") + name);
        if (header.open(QIODevice::ReadOnly) == true)
        {
            inoutFiles.insert(SDK_DIRECTORY + QLatin1Char('/') + name, header.readAll());
        }
    }
}

/// Generate the headers below GRAPH_DIRECTORY that `program` can include, by context path. `files` holds the package
/// and the SDK headers, and `provided` names the headers from outside the package that the program includes. False,
/// naming the repair in outError, when one it includes cannot be generated.
[[nodiscard]] bool MakeGeneratedHeaders(const QMap<QString, QByteArray>& files,
                                        const QString& manifestFile,
                                        const QJsonObject& manifest,
                                        const QJsonObject& program,
                                        const QSet<QString>& provided,
                                        QMap<QString, QByteArray>& outHeaders,
                                        QString& outError)
{
    outHeaders.clear();
    const QString module = ReadText(program, QLatin1StringView("source"));
    const auto insert = [&outHeaders](const QString& name, const QByteArray& header) {
        if (header.isEmpty() == false)
        {
            outHeaders.insert(GRAPH_DIRECTORY + QLatin1Char('/') + name, header);
        }
    };
    const auto explain = [&](const QString& name, const QString& reason) {
        outError =
            QStringLiteral("Program '%1' includes %2, but %3. Editing, syntax colors and formatting keep working "
                           "here.")
                .arg(GetId(program), name, reason);
        outHeaders.clear();
        return false;
    };
    QByteArray header;
    if (MakeSchemaHeader(manifest, module, header, outError) == false)
    {
        return false;
    }
    insert(SCHEMA_HEADER, header);
    insert(SETTINGS_HEADER, MakeSettingsHeader(manifest));
    // A program that includes neither of these is unaffected by a graph or payload that cannot supply them.
    QString reason;
    if (provided.contains(RESOURCES_HEADER) == true)
    {
        if (MakeRenderGraphResourcesHeader(files, SDK_DIRECTORY, manifestFile, manifest, module, header, reason) ==
            false)
        {
            return explain(RESOURCES_HEADER, reason);
        }
        insert(RESOURCES_HEADER, header);
    }
    if (provided.contains(PAYLOAD_HEADER) == true)
    {
        if (MakeRenderGraphPayloadHeader(files, manifest, header, reason) == false)
        {
            return explain(PAYLOAD_HEADER, reason);
        }
        insert(PAYLOAD_HEADER, header);
    }
    return true;
}
} // namespace

bool MakeRenderGraphLuslContext(const QMap<QString, QByteArray>& files,
                                const QString& manifest,
                                const QString& source,
                                const QString& context,
                                RenderGraphLuslContext& outContext,
                                QString& outError)
{
    outContext = {};
    const QJsonDocument document = QJsonDocument::fromJson(files.value(manifest));
    if (document.isObject() == false)
    {
        outError =
            QStringLiteral("The shader manifest %1 is missing or not valid JSON. Repair it, then Retry assistance.")
                .arg(manifest);
        return false;
    }
    const QJsonObject root = document.object();
    QMap<QString, QByteArray> available = files;
    AddSdkHeaders(available);
    const QMap<QString, QJsonObject> programs = IndexObjects(root, QLatin1StringView("programs"));
    RenderGraphLuslContext result;
    QSet<QString> closure;
    QMap<QString, QByteArray> headers;
    QString reason;
    QJsonObject selected;
    bool isDescribed = false;
    for (QMap<QString, QJsonObject>::const_iterator entry = programs.cbegin(); entry != programs.cend(); ++entry)
    {
        const QString module = ReadText(entry.value(), QLatin1StringView("source"));
        QSet<QString> candidate;
        QSet<QString> provided;
        FindRenderGraphShaderClosure(files, module, candidate, provided);
        if (IsLuslShaderSource(module) == false || candidate.contains(source) == false)
        {
            continue;
        }
        result.Contexts.append(QJsonObject{
            {QStringLiteral("id"), entry.key()},
            {QStringLiteral("stage"), ReadText(entry.value(), QLatin1StringView("stage"))},
            {QStringLiteral("programs"), QJsonArray{entry.key()}},
        });
        // Without a choice, take the first program whose headers can be generated.
        if (context.isEmpty() == true ? isDescribed == true : entry.key() != context)
        {
            continue;
        }
        QMap<QString, QByteArray> candidateHeaders;
        QString candidateReason;
        isDescribed =
            MakeGeneratedHeaders(available, manifest, root, entry.value(), provided, candidateHeaders, candidateReason);
        if (isDescribed == true || selected.isEmpty() == true)
        {
            selected = entry.value();
            closure = candidate;
            headers = candidateHeaders;
            reason = candidateReason;
        }
    }
    if (result.Contexts.isEmpty() == true)
    {
        outError = source.endsWith(GetShaderIncludeSuffix(RenderGraphShaderLanguage::Lusl)) == true
                       ? QStringLiteral("No shader program includes this header. Include it from a .lusl program "
                                        "source, then Retry assistance.")
                       : QStringLiteral("No shader program uses this source. Assign it to a node of the graph, then "
                                        "Retry assistance.");
        return false;
    }
    outContext.Contexts = result.Contexts;
    outContext.Selected = context.isEmpty() == true ? GetId(selected) : context;
    if (selected.isEmpty() == true)
    {
        outError =
            QStringLiteral("Program '%1' no longer compiles this source. Choose another shader context.").arg(context);
        return false;
    }
    if (isDescribed == false)
    {
        outError = foundation::Move(reason);
        return false;
    }
    for (const QString& file : closure)
    {
        result.Files.insert(file, files.value(file));
    }
    AddSdkHeaders(result.Files);
    result.Files.insert(headers);
    result.Selected = GetId(selected);
    result.Arguments = MakeDefines(selected);
    const QString module = ReadText(selected, QLatin1StringView("source"));
    if (source != module)
    {
        result.Arguments += {QStringLiteral("--translation-unit"), module};
    }
    result.Arguments += {QStringLiteral("--include-directory"), SDK_DIRECTORY};
    if (headers.isEmpty() == false)
    {
        result.Arguments += {QStringLiteral("--include-directory"), GRAPH_DIRECTORY};
    }
    outContext = foundation::Move(result);
    return true;
}

QMap<QString, QByteArray> GetGeneratedHeaders(const RenderGraphLuslContext& context)
{
    QMap<QString, QByteArray> headers;
    for (const QString& name : {SCHEMA_HEADER, SETTINGS_HEADER, RESOURCES_HEADER, PAYLOAD_HEADER})
    {
        const QString path = GRAPH_DIRECTORY + QLatin1Char('/') + name;
        if (context.Files.contains(path) == true)
        {
            headers.insert(path, context.Files.value(path));
        }
    }
    return headers;
}
} // namespace ludus::editor
