#include "internal/render_graph_configuration_template.h"
#include "internal/render_graph_shader_creation.h"
#include "internal/render_graph_shader_includes.h"

#include <ludus/foundation/base/types.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString VISIBILITY_VARYING = QStringLiteral("VisibilityRasterVarying");
const QString RAY_TECHNIQUE = QStringLiteral("RendererTriangles.RayTracing");

/// One built-in visibility template: its embedded resource identity, the package directory its
/// copied sources use, and the prefix that keeps its ray programs apart from authored ones.
struct VisibilityTemplate final
{
    QString Identity;
    QString Directory;
    QString ProgramPrefix;
    QString Name;
    bool HasSceneInterface = false;
    QString ManifestFile = QStringLiteral("main.lushader.json.in");
    QString LibraryFile = QStringLiteral("library.lurender.json");
};

/// Every visibility template shares this raster producer and its sources.
VisibilityTemplate GetRasterTemplate()
{
    return {QStringLiteral("visibility-buffer"),
            QStringLiteral("visibility_buffer/"),
            QStringLiteral("Visibility"),
            QStringLiteral("Visibility"),
            false};
}

/// A template's directory and program prefix as one import instance names them.
VisibilityTemplate GetInstanceTemplate(VisibilityTemplate selected, const TemplateInstance& instance)
{
    selected.Directory = GetInstanceDirectory(selected.Directory, instance);
    selected.ProgramPrefix = GetInstancePrefix(selected.ProgramPrefix, instance);
    return selected;
}

bool FindVisibilityTemplate(const QString& identity, VisibilityTemplate& outTemplate)
{
    if (identity == QStringLiteral("visibility-buffer"))
    {
        outTemplate = GetRasterTemplate();
        return true;
    }
    if (identity == QStringLiteral("opaque-material-resolve"))
    {
        outTemplate = {GetRasterTemplate().Identity,
                       QStringLiteral("opaque_material_resolve/"),
                       QStringLiteral("Visibility"),
                       QStringLiteral("Opaque material resolve"),
                       true,
                       QStringLiteral("resolve.lushader.json.in"),
                       QStringLiteral("resolve_library.lurender.json")};
        return true;
    }
    if (identity == QStringLiteral("secondary-ray-starter"))
    {
        outTemplate = {GetRasterTemplate().Identity,
                       QStringLiteral("secondary_ray_starter/"),
                       QStringLiteral("Starter"),
                       QStringLiteral("Secondary ray starter"),
                       true,
                       QStringLiteral("starter.lushader.json.in"),
                       QStringLiteral("starter_library.lurender.json")};
        return true;
    }
    if (identity == QStringLiteral("visibility-secondary-rays"))
    {
        outTemplate = {identity,
                       QStringLiteral("visibility_secondary_rays/"),
                       QStringLiteral("VisibilitySecondary"),
                       QStringLiteral("Visibility"),
                       true};
        return true;
    }
    if (identity == QStringLiteral("tiled-vbuffer-nee"))
    {
        outTemplate = {identity,
                       QStringLiteral("tiled_vbuffer_nee/"),
                       QStringLiteral("TiledNee"),
                       QStringLiteral("Tiled vbuffer NEE"),
                       true};
        return true;
    }
    return false;
}

QByteArray ReadVisibilityTemplate(const QString& identity, const QString& file)
{
    QFile source(QStringLiteral(":/render-graph/templates/") + identity + QLatin1Char('/') + file);
    if (source.open(QIODevice::ReadOnly) == false || source.size() > RenderGraphDocument::MAX_FILE_BYTES)
    {
        return {};
    }
    return source.readAll();
}

bool IsRasterProgram(const QString& identity)
{
    return identity == QStringLiteral("Geometry") || identity == QStringLiteral("Color");
}

QString
GetVisibilityProgramName(const QString& identity, const VisibilityTemplate& source, const TemplateInstance& instance)
{
    return (IsRasterProgram(identity) == true ? GetInstanceTemplate(GetRasterTemplate(), instance).ProgramPrefix
                                              : source.ProgramPrefix) +
           identity;
}

// Capture an entry source and its literal local include closure: shared helpers such as a
// tiled table header must arrive with the callbacks that include them.
bool CopyVisibilitySources(RenderGraphSnapshot& inoutSnapshot,
                           const VisibilityTemplate& source,
                           const QString& entry,
                           TemplateInstance& inoutInstance,
                           QString& outError)
{
    QStringList pending{entry};
    QSet<QString> visited;
    static const QRegularExpression INCLUDE(QStringLiteral("^\\s*#\\s*include\\s+\"([^\"]+)\""),
                                            QRegularExpression::MultilineOption);
    while (pending.isEmpty() == false)
    {
        const QString relative = QDir::cleanPath(pending.takeFirst());
        if (visited.contains(relative) == true)
        {
            continue;
        }
        visited.insert(relative);
        const QString destination = source.Directory + relative;
        const bool isInside =
            relative.startsWith(QStringLiteral("../")) == false && QDir::isAbsolutePath(relative) == false;
        const QByteArray bytes =
            isInside == true
                ? RenameTemplateIdentifiers(ReadVisibilityTemplate(source.Identity, relative), inoutInstance)
                : QByteArray{};
        if (bytes.isEmpty() == true)
        {
            outError = QStringLiteral("Visibility shader source %1 is unavailable; repair the editor installation.")
                           .arg(relative);
            return false;
        }
        if (InsertTemplateSource(inoutSnapshot, destination, bytes, inoutInstance) == false)
        {
            outError = QStringLiteral("Visibility shader source %1 already has different contents.").arg(destination);
            return false;
        }
        QRegularExpressionMatchIterator includes = INCLUDE.globalMatch(QString::fromUtf8(bytes));
        while (includes.hasNext() == true)
        {
            const QString included = includes.next().captured(1);
            if (IsProvidedRenderGraphLuslHeader(included) == true)
            {
                continue;
            }
            pending.append(QDir(QFileInfo(relative).path()).filePath(included));
        }
    }
    return true;
}

// Choose the varying schema name: an authored VisibilityRasterVarying with other fields is kept,
// and this import names the first VisibilityRasterVarying<k>, k >= 2, that is absent or identical.
void RenameVisibilityVarying(const QJsonArray& schemas, QJsonObject incoming, TemplateInstance& inoutInstance)
{
    for (int32 suffix = 1; suffix <= MAX_TEMPLATE_INSTANCES; ++suffix)
    {
        const QString candidate = suffix == 1 ? VISIBILITY_VARYING : VISIBILITY_VARYING + QString::number(suffix);
        incoming.insert(QStringLiteral("id"), candidate);
        bool isFree = true;
        for (const QJsonValueConstRef existing : schemas)
        {
            if (existing.toObject().value(QStringLiteral("id")) == candidate)
            {
                isFree = existing.toObject() == incoming;
            }
        }
        if (isFree == true)
        {
            if (suffix > 1)
            {
                inoutInstance.Renames.insert(VISIBILITY_VARYING, candidate);
            }
            return;
        }
    }
}

bool MergeVisibilitySchemas(QJsonObject& inoutManifest,
                            const QJsonObject& source,
                            TemplateInstance& inoutInstance,
                            QString& outError)
{
    QJsonArray schemas = inoutManifest.value(QStringLiteral("schemas")).toArray();
    for (const QJsonValueConstRef value : source.value(QStringLiteral("schemas")).toArray())
    {
        QJsonObject incoming = value.toObject();
        const bool isVertex = incoming.value(QStringLiteral("id")) == QStringLiteral("RendererStatic");
        if (isVertex == false)
        {
            RenameVisibilityVarying(schemas, incoming, inoutInstance);
            incoming.insert(QStringLiteral("id"), inoutInstance.Renames.value(VISIBILITY_VARYING, VISIBILITY_VARYING));
        }
        bool hasSchema = false;
        for (qsizetype index = 0; index < schemas.size(); ++index)
        {
            QJsonObject existing = schemas.at(index).toObject();
            if (existing.value(QStringLiteral("id")) != incoming.value(QStringLiteral("id")))
            {
                continue;
            }
            hasSchema = true;
            if (existing.value(QStringLiteral("role")) != incoming.value(QStringLiteral("role")))
            {
                outError = QStringLiteral("Schema %1 has an incompatible role. Repair it in the shader manifest.")
                               .arg(incoming.value(QStringLiteral("id")).toString());
                return false;
            }
            if (isVertex == true)
            {
                const QJsonArray expected = incoming.value(QStringLiteral("fields")).toArray();
                QJsonArray fields = existing.value(QStringLiteral("fields")).toArray();
                constexpr qsizetype IDENTITY_ATTRIBUTE_COUNT = 2;
                const qsizetype originalCount = expected.size() - IDENTITY_ATTRIBUTE_COUNT;
                if (fields.size() != originalCount && fields.size() != expected.size())
                {
                    outError = QStringLiteral(
                        "RendererStatic needs the standard geometry fields with optional visibility IDs. "
                        "Repair RendererStatic.fields in the shader manifest.");
                    return false;
                }
                for (qsizetype field = 0; field < fields.size(); ++field)
                {
                    if (fields.at(field) != expected.at(field))
                    {
                        outError = QStringLiteral("RendererStatic field %1 differs from the visibility input layout. "
                                                  "Repair that field in the shader manifest.")
                                       .arg(field);
                        return false;
                    }
                }
                for (qsizetype field = fields.size(); field < expected.size(); ++field)
                {
                    fields.append(expected.at(field));
                }
                existing.insert(QStringLiteral("fields"), fields);
                schemas.replace(index, existing);
            }
            else if (existing != incoming)
            {
                outError = QStringLiteral("VisibilityRasterVarying and its numbered alternatives up to %1 already "
                                          "have different fields. Delete varying schemas this package no longer "
                                          "uses from the shader manifest and apply again.")
                               .arg(MAX_TEMPLATE_INSTANCES);
                return false;
            }
        }
        if (hasSchema == false)
        {
            schemas.append(incoming);
        }
    }
    inoutManifest.insert(QStringLiteral("schemas"), schemas);
    return true;
}

bool MergeVisibilityPrograms(RenderGraphSnapshot& inoutSnapshot,
                             QJsonObject& inoutManifest,
                             const QJsonObject& source,
                             const VisibilityTemplate& selected,
                             TemplateInstance& inoutInstance,
                             QString& outError,
                             RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull)
{
    QJsonArray programs = inoutManifest.value(QStringLiteral("programs")).toArray();
    for (const QJsonValueConstRef value : source.value(QStringLiteral("programs")).toArray())
    {
        QJsonObject incoming = value.toObject();
        const QString identity = incoming.value(QStringLiteral("id")).toString();
        if (identity == QStringLiteral("Depth"))
        {
            continue;
        }
        const VisibilityTemplate owner =
            IsRasterProgram(identity) == true ? GetInstanceTemplate(GetRasterTemplate(), inoutInstance) : selected;
        QString relative = incoming.value(QStringLiteral("source")).toString();
        if (IsRasterProgram(identity) == true)
        {
            // Every visibility template shares visibility_buffer's raster producer; read its source path from the
            // shared producer manifest so Slang ray templates keep sharing LUSL raster sources during wave 3.
            QByteArray rasterManifestBytes = ReadVisibilityTemplate(owner.Identity, owner.ManifestFile);
            rasterManifestBytes.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[]");
            const QJsonObject rasterManifest = QJsonDocument::fromJson(rasterManifestBytes).object();
            for (const QJsonValueConstRef rasterEntry : rasterManifest.value(QStringLiteral("programs")).toArray())
            {
                const QJsonObject rasterProgram = rasterEntry.toObject();
                if (rasterProgram.value(QStringLiteral("id")).toString() == identity)
                {
                    relative = rasterProgram.value(QStringLiteral("source")).toString();
                    break;
                }
            }
        }
        if (CopyVisibilitySources(inoutSnapshot, owner, relative, inoutInstance, outError) == false)
        {
            return false;
        }
        incoming.insert(QStringLiteral("id"), GetVisibilityProgramName(identity, selected, inoutInstance));
        incoming.insert(QStringLiteral("source"), owner.Directory + relative);
        for (const QString& field : {QStringLiteral("input"), QStringLiteral("output")})
        {
            const QString schema = incoming.value(field).toString();
            if (inoutInstance.Renames.contains(schema) == true)
            {
                incoming.insert(field, inoutInstance.Renames.value(schema));
            }
        }
        if (InsertTemplateProgram(programs, incoming, inoutInstance) == false)
        {
            outError = QStringLiteral("Shader program %1 already has a different definition.")
                           .arg(incoming.value(QStringLiteral("id")).toString());
            return false;
        }
    }
    if (EnsureTemplateProgramBudget(inoutManifest,
                                    static_cast<int32>(programs.size()),
                                    selected.Name,
                                    outError,
                                    inoutBudgetOrNull) == false)
    {
        return false;
    }
    inoutManifest.insert(QStringLiteral("programs"), programs);
    return true;
}

bool MergeVisibilitySceneInterface(RenderGraphSnapshot& inoutSnapshot,
                                   QJsonObject& inoutManifest,
                                   const QJsonObject& source,
                                   const VisibilityTemplate& selected,
                                   TemplateInstance& inoutInstance,
                                   QString& outError)
{
    const QJsonObject sourceTechnique = source.value(QStringLiteral("techniques")).toArray().last().toObject();
    const QJsonObject defaults = sourceTechnique.value(QStringLiteral("scene_interface")).toObject();
    QJsonArray techniques = inoutManifest.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques.at(index).toObject();
        if (technique.value(QStringLiteral("id")) != RAY_TECHNIQUE)
        {
            continue;
        }
        QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
        if (interface.contains(QStringLiteral("version")) == true &&
            interface.value(QStringLiteral("version")).toInt() != 1)
        {
            outError =
                QStringLiteral("The ray scene interface has an unsupported version. Use scene interface version 1.");
            return false;
        }
        // The template's hit and miss callbacks write ScenePayload.Radiance through the engine's default payload, so
        // a shared authored payload must keep that field. A compute-only template never reads the payload.
        const bool hasRayCallbacks = sourceTechnique.contains(QStringLiteral("closest_hit")) == true ||
                                     sourceTechnique.contains(QStringLiteral("miss")) == true;
        if (hasRayCallbacks == true)
        {
            const QString payloadFile = interface.value(QStringLiteral("payload")).toString();
            QByteArray payload;
            if (payloadFile.isEmpty() == true)
            {
                QFile defaultPayload(QStringLiteral(":/shader-api/scene_payload.slang"));
                if (defaultPayload.open(QIODevice::ReadOnly) == true)
                {
                    payload = defaultPayload.readAll();
                }
            }
            else
            {
                payload = inoutSnapshot.Files.value(payloadFile);
            }
            // Accept comments, whitespace and custom payload fields; the compiler owns full grammar validation.
            QString declaration = QString::fromUtf8(payload);
            static const QRegularExpression COMMENTS(QStringLiteral("/\\*[\\s\\S]*?\\*/|//[^\\r\\n]*"));
            declaration.remove(COMMENTS);
            static const QRegularExpression PAYLOAD(QStringLiteral("struct\\s+ScenePayload\\s*\\{([^{}]*)\\}\\s*;"));
            static const QRegularExpression RADIANCE(QStringLiteral("\\bfloat3\\s+Radiance\\s*;"));
            const QRegularExpressionMatch match = PAYLOAD.match(declaration);
            if (match.hasMatch() == false || RADIANCE.match(match.captured(1)).hasMatch() == false)
            {
                outError = QStringLiteral("Shared ray payload %1 needs a float3 Radiance field in ScenePayload. "
                                          "Add that field while retaining existing fields and retry.")
                               .arg(payloadFile);
                return false;
            }
        }
        if (interface.contains(QStringLiteral("version")) == false)
        {
            interface.insert(QStringLiteral("version"), defaults.value(QStringLiteral("version")));
        }
        // Budgets are per-invocation maxima shared by every ray pass: raise them to what this
        // template's callbacks issue, and keep larger authored budgets.
        for (const QString& field : {QStringLiteral("surface_queries"), QStringLiteral("visibility_queries")})
        {
            if (interface.contains(field) == false || interface.value(field).toInt() < defaults.value(field).toInt())
            {
                interface.insert(field, defaults.value(field));
            }
        }
        interface.insert(QStringLiteral("visibility_buffer"), true);
        technique.insert(QStringLiteral("scene_interface"), interface);
        techniques.replace(index, technique);
        inoutManifest.insert(QStringLiteral("techniques"), techniques);
        return true;
    }
    QJsonObject technique = sourceTechnique;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        if (technique.contains(stage) == true)
        {
            technique.insert(stage,
                             GetVisibilityProgramName(technique.value(stage).toString(), selected, inoutInstance));
        }
    }
    QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
    const QString relative = interface.value(QStringLiteral("payload")).toString();
    if (relative.isEmpty() == false)
    {
        const QString destination = selected.Directory + relative;
        const QByteArray payload = ReadVisibilityTemplate(selected.Identity, relative);
        if (payload.isEmpty() == true)
        {
            outError = QStringLiteral("Visibility payload source %1 is unavailable; repair the editor installation.")
                           .arg(relative);
            return false;
        }
        if (InsertTemplateSource(inoutSnapshot, destination, payload, inoutInstance) == false)
        {
            outError =
                QStringLiteral("Shared visibility payload source %1 already has different contents.").arg(destination);
            return false;
        }
        interface.insert(QStringLiteral("payload"), destination);
    }
    technique.insert(QStringLiteral("scene_interface"), interface);
    techniques.append(technique);
    inoutManifest.insert(QStringLiteral("techniques"), techniques);
    return true;
}

void RenameVisibilityPrograms(QJsonObject& inoutRecord,
                              const VisibilityTemplate& selected,
                              const TemplateInstance& instance)
{
    QJsonArray nodes = inoutRecord.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        QJsonArray shaders = node.value(QStringLiteral("shaders")).toArray();
        for (qsizetype shader = 0; shader < shaders.size(); ++shader)
        {
            QJsonObject entry = shaders.at(shader).toObject();
            entry.insert(
                QStringLiteral("program"),
                GetVisibilityProgramName(entry.value(QStringLiteral("program")).toString(), selected, instance));
            shaders.replace(shader, entry);
        }
        if (shaders.isEmpty() == false)
        {
            node.insert(QStringLiteral("shaders"), shaders);
            nodes.replace(index, node);
        }
    }
    inoutRecord.insert(QStringLiteral("nodes"), nodes);
}

// Keep the producer as an editable Subgraph. Its shader assignments and library file belong
// to the same numbered import as the resolve when an authored program or source collides.
bool ImportVisibilityProducer(RenderGraphSnapshot& inoutSnapshot,
                              QJsonObject& inoutRecord,
                              TemplateInstance& inoutInstance,
                              QString& outError)
{
    const VisibilityTemplate producer = GetInstanceTemplate(GetRasterTemplate(), inoutInstance);
    QJsonObject library =
        QJsonDocument::fromJson(ReadVisibilityTemplate(producer.Identity, producer.LibraryFile)).object();
    QJsonArray configurations = library.value(QStringLiteral("configurations")).toArray();
    if (configurations.size() != 1)
    {
        outError =
            QStringLiteral("The visibility producer is missing. Repair the editor installation and apply again.");
        return false;
    }
    QJsonObject configuration = configurations.first().toObject();
    RenameVisibilityPrograms(configuration, producer, inoutInstance);
    configurations.replace(0, configuration);
    library.insert(QStringLiteral("configurations"), configurations);
    const QString destination = producer.Directory + producer.LibraryFile;
    if (InsertTemplateSource(inoutSnapshot, destination, EncodeCanonicalJson(library), inoutInstance) == false)
    {
        outError = QStringLiteral("The visibility producer %1 already has different contents.").arg(destination);
        return false;
    }
    QJsonArray nodes = inoutRecord.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(QStringLiteral("kind")) == QStringLiteral("Subgraph") &&
            node.value(QStringLiteral("asset")) == producer.LibraryFile)
        {
            node.insert(QStringLiteral("asset"), destination);
            nodes.replace(index, node);
        }
    }
    inoutRecord.insert(QStringLiteral("nodes"), nodes);
    return true;
}
} // namespace

// File and configuration identify distinct authored records.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
RenderGraphDocumentStatus PrepareVisibilityConfiguration(RenderGraphSnapshot& inoutSnapshot,
                                                         const QString& rootGraph,
                                                         const QString& file,
                                                         const QString& configuration,
                                                         const QString& templateIdentity,
                                                         QString& outError,
                                                         RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull,
                                                         TemplateInstance* inoutInstanceOrNull)
{
    VisibilityTemplate selected;
    if (FindVisibilityTemplate(templateIdentity, selected) == false)
    {
        outError = QStringLiteral("Select a built-in configuration template.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    TemplateInstance localInstance;
    TemplateInstance& instance = inoutInstanceOrNull != nullptr ? *inoutInstanceOrNull : localInstance;
    selected = GetInstanceTemplate(selected, instance);
    instance.Directory = selected.Directory;
    instance.ProgramPrefix = selected.ProgramPrefix;
    QJsonObject graph = QJsonDocument::fromJson(inoutSnapshot.Files.value(file)).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    static const QRegularExpression IDENTIFIER(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,62}\\z"));
    if (graph.isEmpty() == true || IDENTIFIER.match(configuration).hasMatch() == false)
    {
        outError = QStringLiteral("Choose a valid configuration name in an open graph.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    qsizetype destinationIndex = -1;
    for (qsizetype index = 0; index < configurations.size(); ++index)
    {
        const QJsonObject record = configurations.at(index).toObject();
        if (record.value(QStringLiteral("id")) != configuration)
        {
            continue;
        }
        destinationIndex = index;
        for (const QString& field :
             {QStringLiteral("nodes"), QStringLiteral("edges"), QStringLiteral("inputs"), QStringLiteral("outputs")})
        {
            if (record.value(field).toArray().isEmpty() == false)
            {
                outError = QStringLiteral("Select a new or empty configuration. Existing contents are preserved.");
                return RenderGraphDocumentStatus::InvalidEdit;
            }
        }
    }
    if (destinationIndex < 0 && configurations.size() >= RenderGraphDocument::MAX_CONFIGURATIONS)
    {
        outError = DescribeConfigurationCapacity(selected.Name, file);
        return RenderGraphDocumentStatus::Capacity;
    }
    const QString manifestFile =
        rootGraph.chopped(QStringLiteral(".lurender.json").size()) + QStringLiteral(".lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(inoutSnapshot.Files.value(manifestFile)).object();
    const QJsonArray profiles = manifest.value(QStringLiteral("profiles")).toArray();
    if (manifest.isEmpty() == true || profiles.isEmpty() == true ||
        (selected.HasSceneInterface == true && profiles.contains(QStringLiteral("metal")) == false &&
         profiles.contains(QStringLiteral("spirv")) == false))
    {
        outError = QStringLiteral(
            "Select a Renderer manifest. For scene shading, add a Metal or Vulkan profile and apply again.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QByteArray bytes = ReadVisibilityTemplate(selected.Identity, selected.ManifestFile);
    bytes.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", QJsonDocument(profiles).toJson(QJsonDocument::Compact));
    const QJsonObject source = QJsonDocument::fromJson(bytes).object();
    const QJsonArray records = QJsonDocument::fromJson(ReadVisibilityTemplate(selected.Identity, selected.LibraryFile))
                                   .object()
                                   .value(QStringLiteral("configurations"))
                                   .toArray();
    if (source.isEmpty() == true || records.isEmpty() == true ||
        UpgradeDefaultTemplateBudgets(manifest, source) == false)
    {
        outError = QStringLiteral("Visibility template resources are unavailable; repair the editor installation.");
        return RenderGraphDocumentStatus::NotFound;
    }
    if (MergeVisibilitySchemas(manifest, source, instance, outError) == false ||
        MergeVisibilityPrograms(inoutSnapshot, manifest, source, selected, instance, outError, inoutBudgetOrNull) ==
            false ||
        (selected.HasSceneInterface == true &&
         MergeVisibilitySceneInterface(inoutSnapshot, manifest, source, selected, instance, outError) == false))
    {
        AppendDraftPreserved(outError);
        return RenderGraphDocumentStatus::Conflict;
    }
    QJsonObject record = records.first().toObject();
    record.insert(QStringLiteral("id"), configuration);
    RenameVisibilityPrograms(record, selected, instance);
    if ((templateIdentity == QStringLiteral("opaque-material-resolve") ||
         templateIdentity == QStringLiteral("secondary-ray-starter")) &&
        ImportVisibilityProducer(inoutSnapshot, record, instance, outError) == false)
    {
        return RenderGraphDocumentStatus::Conflict;
    }
    if (destinationIndex < 0)
    {
        configurations.append(record);
    }
    else
    {
        configurations.replace(destinationIndex, record);
    }
    graph.insert(QStringLiteral("version"), 2);
    graph.insert(QStringLiteral("configurations"), configurations);
    inoutSnapshot.Files.insert(file, EncodeCanonicalJson(graph));
    inoutSnapshot.Files.insert(manifestFile, EncodeCanonicalJson(manifest));
    return PrepareRenderGraphTechniques(inoutSnapshot, rootGraph, outError);
}
} // namespace ludus::editor
