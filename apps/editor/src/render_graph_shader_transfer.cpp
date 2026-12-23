#include "internal/render_graph_shader_transfer.h"

#include <ludus/foundation/base/core.h>

#include "internal/render_graph_configuration_template.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>

// Cross-package node paste (issue 3950). Programs stay shared references inside one package; a
// paste into another package brings the programs, sources and declarations the pasted nodes use,
// and never replaces authored content: colliding names get numbered copies, as template imports do
// (render_graph_configuration_template.h, TemplateInstance).
namespace ludus::editor
{
using namespace foundation;
namespace
{
const QString PROGRAMS = QStringLiteral("programs");
const QString SCHEMAS = QStringLiteral("schemas");
const QString SETTINGS = QStringLiteral("settings");
const QString SOURCES = QStringLiteral("sources");
const QString IDENTITY = QStringLiteral("id");
const QString SOURCE = QStringLiteral("source");
const QString SHADER_STRUCT = QStringLiteral("shader_struct");
const QString WARMUP_SETTING = QStringLiteral("capture_warmup_setting");
const QString PASTE_NAME = QStringLiteral("This paste");

bool IsProgramOption(const QJsonObject& option)
{
    const QString target = option.value(QStringLiteral("target")).toString();
    return target.startsWith(QStringLiteral("shaders.")) == true && target.endsWith(QStringLiteral(".program")) == true;
}

// The program IDs a pipeline node names: shader slots, program option values/defaults and overrides.
QStringList GetProgramReferences(const QJsonObject& node)
{
    QStringList programs;
    if (IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == false)
    {
        return programs;
    }
    const auto add = [&programs](const QJsonValue& value) {
        const QString program = value.toString();
        if (program.isEmpty() == false && programs.contains(program) == false)
        {
            programs.append(program);
        }
    };
    for (const QJsonValueConstRef shader : node.value(QStringLiteral("shaders")).toArray())
    {
        add(shader.toObject().value(QStringLiteral("program")));
    }
    const QJsonObject overrides = node.value(QStringLiteral("overrides")).toObject();
    for (const QJsonValueConstRef value : node.value(QStringLiteral("options")).toArray())
    {
        const QJsonObject option = value.toObject();
        if (IsProgramOption(option) == true)
        {
            add(option.value(QStringLiteral("default")));
            for (const QJsonValueConstRef choice : option.value(QStringLiteral("values")).toArray())
            {
                add(choice);
            }
            add(overrides.value(option.value(IDENTITY).toString()));
        }
    }
    return programs;
}

QJsonValue RenameValue(const QJsonValue& value, const QMap<QString, QString>& renames)
{
    return value.isString() == true && renames.contains(value.toString()) == true
               ? QJsonValue(renames.value(value.toString()))
               : value;
}

// Point a pipeline node's program references at renamed programs; other fields are kept.
QJsonObject RenameProgramReferences(QJsonObject node, const QMap<QString, QString>& renames)
{
    if (renames.isEmpty() == true || IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == false)
    {
        return node;
    }
    QJsonArray shaders = node.value(QStringLiteral("shaders")).toArray();
    for (qsizetype i = 0; i < shaders.size(); ++i)
    {
        QJsonObject shader = shaders.at(i).toObject();
        shader.insert(QStringLiteral("program"), RenameValue(shader.value(QStringLiteral("program")), renames));
        shaders.replace(i, shader);
    }
    node.insert(QStringLiteral("shaders"), shaders);
    if (node.contains(QStringLiteral("options")) == false)
    {
        return node;
    }
    QJsonObject overrides = node.value(QStringLiteral("overrides")).toObject();
    QJsonArray options = node.value(QStringLiteral("options")).toArray();
    for (qsizetype i = 0; i < options.size(); ++i)
    {
        QJsonObject option = options.at(i).toObject();
        if (IsProgramOption(option) == false)
        {
            continue;
        }
        option.insert(QStringLiteral("default"), RenameValue(option.value(QStringLiteral("default")), renames));
        QJsonArray values = option.value(QStringLiteral("values")).toArray();
        for (qsizetype j = 0; j < values.size(); ++j)
        {
            values.replace(j, RenameValue(values.at(j), renames));
        }
        option.insert(QStringLiteral("values"), values);
        options.replace(i, option);
        const QString identity = option.value(IDENTITY).toString();
        if (overrides.contains(identity) == true)
        {
            overrides.insert(identity, RenameValue(overrides.value(identity), renames));
        }
    }
    node.insert(QStringLiteral("options"), options);
    if (node.contains(QStringLiteral("overrides")) == true)
    {
        node.insert(QStringLiteral("overrides"), overrides);
    }
    return node;
}

QString GetStructSource(const QJsonObject& node)
{
    const QString source = node.value(SHADER_STRUCT).toObject().value(SOURCE).toString();
    return source.isEmpty() == true ? QString() : QDir::cleanPath(source);
}

// Express a package-relative path relative to the manifest's directory, as manifest sources are written.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the manifest file, then the source it names
QString GetManifestRelativePath(const QString& manifest, const QString& path)
{
    const QString directory = QFileInfo(manifest).path();
    if (directory == QStringLiteral(".") || directory.isEmpty() == true)
    {
        return path;
    }
    return QDir(QLatin1Char('/') + directory).relativeFilePath(QLatin1Char('/') + path);
}

// The numbered alternative of a source path: "dir/file_n.slang".
QString GetNumberedPath(const QString& path, int32 number)
{
    const QString suffix = QLatin1Char('.') + QFileInfo(path).suffix();
    return path.chopped(suffix.size()) + QStringLiteral("_%1").arg(number) + suffix;
}

// Replace the last path component of an include name, keeping how it was written relative to its owner.
QString RenameIncludeName(const QString& name, const QString& destination)
{
    const qsizetype slash = name.lastIndexOf(QLatin1Char('/'));
    return name.left(slash + 1) + QFileInfo(destination).fileName();
}

QJsonObject FindRecord(const QJsonArray& records, const QString& identity)
{
    for (const QJsonValueConstRef value : records)
    {
        if (value.toObject().value(IDENTITY).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject WithoutValue(QJsonObject setting)
{
    setting.remove(QStringLiteral("value"));
    return setting;
}

// Rewrite the include directives of one imported source whose targets were imported under new names.
QByteArray
RenameIncludes(const QMap<QString, QByteArray>& files, const QString& file, const QMap<QString, QString>& destinations)
{
    QString text = QString::fromUtf8(files.value(file));
    for (const RenderGraphShaderInclude& include : ListRenderGraphShaderIncludes(files, file))
    {
        const QString destination = destinations.value(include.File, include.File);
        if (include.Kind != RenderGraphShaderIncludeKind::Package || destination == include.File)
        {
            continue;
        }
        const QRegularExpression directive(
            QStringLiteral("((?:#[ \\t]*include|\\bextern[ \\t\\r\\n]+slang)[ \\t\\r\\n]*\")"
                           "%1\"")
                .arg(QRegularExpression::escape(include.Name)));
        text.replace(directive,
                     QStringLiteral("\\1") + RenameIncludeName(include.Name, destination) + QLatin1Char('"'));
    }
    return text.toUtf8();
}

// Choose destination paths for imported sources: a path holding identical bytes is shared, and a
// path holding different bytes moves the import to the first free or identical "_n" alternative.
// Renaming a file changes the include directives of the files that name it, so every pass chooses
// again from the original name until the choice is stable; a repeated paste then shares its copies.
bool ChooseSourcePaths(const RenderGraphSnapshot& snapshot,
                       const QMap<QString, QByteArray>& incoming,
                       QMap<QString, QString>& outDestinations,
                       QMap<QString, QByteArray>& outBytes,
                       QString& outError)
{
    QMap<QString, QString> destinations;
    for (QMap<QString, QByteArray>::const_iterator file = incoming.constBegin(); file != incoming.constEnd(); ++file)
    {
        destinations.insert(file.key(), file.key());
    }
    // Each pass that changes a choice is bounded by the candidates, so a stable choice exists well
    // within one pass per candidate; more passes mean the choices keep displacing each other.
    const qsizetype maximumPasses = incoming.size() * MAX_TEMPLATE_INSTANCES + 1;
    for (qsizetype pass = 0; pass < maximumPasses; ++pass)
    {
        QMap<QString, QByteArray> bytes;
        for (QMap<QString, QByteArray>::const_iterator file = incoming.constBegin(); file != incoming.constEnd();
             ++file)
        {
            bytes.insert(file.key(), RenameIncludes(incoming, file.key(), destinations));
        }
        bool isChanged = false;
        for (QMap<QString, QByteArray>::const_iterator file = incoming.constBegin(); file != incoming.constEnd();
             ++file)
        {
            const QByteArray content = bytes.value(file.key());
            QString chosen;
            for (int32 number = 1; number <= MAX_TEMPLATE_INSTANCES && chosen.isEmpty() == true; ++number)
            {
                const QString candidate = number == 1 ? file.key() : GetNumberedPath(file.key(), number);
                bool isClaimed = false;
                for (QMap<QString, QString>::const_iterator other = destinations.constBegin();
                     other != destinations.constEnd();
                     ++other)
                {
                    isClaimed = isClaimed || (other.key() != file.key() && other.value() == candidate);
                }
                if (isClaimed == false &&
                    (snapshot.Files.contains(candidate) == false || snapshot.Files.value(candidate) == content))
                {
                    chosen = candidate;
                }
            }
            if (chosen.isEmpty() == true)
            {
                outError = QStringLiteral("Shader source '%1' and its numbered alternatives up to '%2' already exist "
                                          "in this package with different contents. Rename or delete the unused "
                                          "copies, then paste again. The draft was preserved.")
                               .arg(file.key(), GetNumberedPath(file.key(), MAX_TEMPLATE_INSTANCES));
                return false;
            }
            if (chosen != destinations.value(file.key()))
            {
                destinations.insert(file.key(), chosen);
                isChanged = true;
            }
        }
        if (isChanged == false)
        {
            outDestinations = Move(destinations);
            outBytes = Move(bytes);
            return true;
        }
    }
    outError = QStringLiteral("The copied shader sources include each other in a way that has no consistent set of "
                              "free names in this package. Rename or delete unused shader copies, then paste again. "
                              "The draft was preserved.");
    return false;
}

// Merge transferred schemas: identical ones are shared, missing ones are added and different ones
// take the first free "<id>n" name, recorded in inoutInstance.Renames.
bool MergeSchemas(QJsonObject& inoutManifest,
                  const QJsonArray& transferred,
                  TemplateInstance& inoutInstance,
                  RenderGraphShaderImport& inoutImport,
                  QString& outError)
{
    QJsonArray schemas = inoutManifest.value(SCHEMAS).toArray();
    for (const QJsonValueConstRef value : transferred)
    {
        QJsonObject schema = value.toObject();
        const QString identity = schema.value(IDENTITY).toString();
        QString chosen;
        for (int32 number = 1; number <= MAX_TEMPLATE_INSTANCES && chosen.isEmpty() == true; ++number)
        {
            const QString candidate = number == 1 ? identity : identity + QString::number(number);
            schema.insert(IDENTITY, candidate);
            const QJsonObject existing = FindRecord(schemas, candidate);
            if (existing.isEmpty() == true)
            {
                schemas.append(schema);
                inoutImport.Declarations.append(candidate);
                chosen = candidate;
            }
            else if (existing == schema)
            {
                chosen = candidate;
            }
        }
        if (chosen.isEmpty() == true)
        {
            outError = QStringLiteral("Schema '%1' and its numbered alternatives up to '%1%2' already have different "
                                      "definitions in this package. Rename or delete the unused schemas in the shader "
                                      "manifest, then paste again. The draft was preserved.")
                           .arg(identity)
                           .arg(MAX_TEMPLATE_INSTANCES);
            return false;
        }
        if (chosen != identity)
        {
            inoutInstance.Renames.insert(identity, chosen);
            inoutImport.Renamed.append(identity + QStringLiteral(" → ") + chosen);
        }
    }
    if (schemas != inoutManifest.value(SCHEMAS).toArray())
    {
        inoutManifest.insert(SCHEMAS, schemas);
    }
    return true;
}

// Merge transferred program records: identical ones are shared, missing ones are added and
// different ones take the first free "<id>n" name, recorded in inoutRenames.
bool MergePrograms(QJsonObject& inoutManifest,
                   const QJsonArray& transferred,
                   const QString& manifest,
                   const QMap<QString, QString>& destinations,
                   const TemplateInstance& instance,
                   QMap<QString, QString>& inoutRenames,
                   RenderGraphShaderImport& inoutImport,
                   QString& outError)
{
    QJsonArray programs = inoutManifest.value(PROGRAMS).toArray();
    for (const QJsonValueConstRef value : transferred)
    {
        QJsonObject program = value.toObject();
        const QString identity = program.value(IDENTITY).toString();
        const QString source = program.value(SOURCE).toString();
        program.insert(SOURCE, GetManifestRelativePath(manifest, destinations.value(source, source)));
        for (const QString& field : {QStringLiteral("input"), QStringLiteral("output")})
        {
            program.insert(field, RenameValue(program.value(field), instance.Renames));
        }
        if (program.contains(WARMUP_SETTING) == true)
        {
            program.insert(WARMUP_SETTING, RenameValue(program.value(WARMUP_SETTING), instance.Renames));
        }
        QString chosen;
        for (int32 number = 1; number <= MAX_TEMPLATE_INSTANCES && chosen.isEmpty() == true; ++number)
        {
            const QString candidate = number == 1 ? identity : identity + QString::number(number);
            program.insert(IDENTITY, candidate);
            const QJsonObject existing = FindRecord(programs, candidate);
            if (existing.isEmpty() == true)
            {
                programs.append(program);
                inoutImport.Programs.append(candidate);
                chosen = candidate;
            }
            else if (existing == program)
            {
                chosen = candidate;
            }
        }
        if (chosen.isEmpty() == true)
        {
            outError = QStringLiteral("Shader program '%1' and its numbered alternatives up to '%1%2' already have "
                                      "different definitions in this package. Right-click the canvas and choose "
                                      "Remove Unused Shaders, then paste again. The draft was preserved.")
                           .arg(identity)
                           .arg(MAX_TEMPLATE_INSTANCES);
            return false;
        }
        if (chosen != identity)
        {
            inoutRenames.insert(identity, chosen);
            inoutImport.Renamed.append(identity + QStringLiteral(" → ") + chosen);
        }
    }
    if (programs != inoutManifest.value(PROGRAMS).toArray())
    {
        inoutManifest.insert(PROGRAMS, programs);
    }
    return true;
}

bool DecodeSources(const QJsonObject& transfer, QMap<QString, QByteArray>& outSources)
{
    const QJsonObject sources = transfer.value(SOURCES).toObject();
    if (static_cast<usize>(sources.size()) > RenderGraphDocument::MAX_FILES)
    {
        return false;
    }
    for (QJsonObject::const_iterator source = sources.constBegin(); source != sources.constEnd(); ++source)
    {
        const QByteArray::FromBase64Result decoded =
            QByteArray::fromBase64Encoding(source.value().toString().toLatin1(),
                                           QByteArray::AbortOnBase64DecodingErrors);
        if (IsRecoverySourcePath(source.key()) == false || IsRenderGraphShaderSource(source.key()) == false ||
            source.value().isString() == false || decoded.decodingStatus != QByteArray::Base64DecodingStatus::Ok ||
            decoded.decoded.size() > RenderGraphDocument::MAX_FILE_BYTES)
        {
            return false;
        }
        outSources.insert(source.key(), decoded.decoded);
    }
    return true;
}
} // namespace

QJsonObject
CaptureRenderGraphShaderTransfer(const RenderGraphSnapshot& snapshot, const QString& manifest, const QJsonArray& nodes)
{
    QStringList references;
    QStringList pending;
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        for (const QString& program : GetProgramReferences(node))
        {
            if (references.contains(program) == false)
            {
                references.append(program);
            }
        }
        const QString structSource = GetStructSource(node);
        if (structSource.isEmpty() == false)
        {
            pending.append(structSource);
        }
    }
    if (references.isEmpty() == true && pending.isEmpty() == true)
    {
        return {};
    }
    const QJsonObject definitions = QJsonDocument::fromJson(snapshot.Files.value(manifest)).object();
    const QJsonArray manifestPrograms = definitions.value(PROGRAMS).toArray();
    QJsonArray programs;
    QStringList schemaReferences;
    QStringList settingReferences;
    for (const QString& reference : references)
    {
        QJsonObject program = FindRecord(manifestPrograms, reference);
        if (program.isEmpty() == true)
        {
            continue;
        }
        const QString source = ResolveRenderGraphSourcePath(manifest, program.value(SOURCE).toString());
        program.insert(SOURCE, source);
        programs.append(program);
        pending.append(source);
        schemaReferences.append(program.value(QStringLiteral("input")).toString());
        schemaReferences.append(program.value(QStringLiteral("output")).toString());
        settingReferences.append(program.value(WARMUP_SETTING).toString());
    }
    QJsonObject sources;
    QString text;
    while (pending.isEmpty() == false)
    {
        const QString file = pending.takeFirst();
        if (sources.contains(file) == true || snapshot.Files.contains(file) == false ||
            IsRenderGraphShaderSource(file) == false)
        {
            continue;
        }
        const QByteArray bytes = snapshot.Files.value(file);
        sources.insert(file, QString::fromLatin1(bytes.toBase64()));
        text += QString::fromUtf8(bytes) + QLatin1Char('\n');
        for (const RenderGraphShaderInclude& include : ListRenderGraphShaderIncludes(snapshot.Files, file))
        {
            if (include.Kind == RenderGraphShaderIncludeKind::Package)
            {
                pending.append(include.File);
            }
        }
    }
    QJsonArray schemas;
    for (const QJsonValueConstRef value : definitions.value(SCHEMAS).toArray())
    {
        if (schemaReferences.contains(value.toObject().value(IDENTITY).toString()) == true)
        {
            schemas.append(value);
        }
    }
    // Graph settings reach shaders as identifiers; a whole-word mention in a captured source is a use.
    QJsonArray settings;
    for (const QJsonValueConstRef value : definitions.value(SETTINGS).toArray())
    {
        const QString identity = value.toObject().value(IDENTITY).toString();
        const QRegularExpression word(QStringLiteral("\\b%1\\b").arg(QRegularExpression::escape(identity)));
        if (identity.isEmpty() == false &&
            (settingReferences.contains(identity) == true || word.match(text).hasMatch() == true))
        {
            settings.append(value);
        }
    }
    return QJsonObject{{PROGRAMS, programs}, {SCHEMAS, schemas}, {SETTINGS, settings}, {SOURCES, sources}};
}

RenderGraphDocumentStatus ImportRenderGraphShaderTransfer(RenderGraphSnapshot& inoutSnapshot,
                                                          const QString& manifest,
                                                          const QJsonObject& transfer,
                                                          QJsonArray& inoutNodes,
                                                          RenderGraphShaderImport& outImport,
                                                          QString& outError,
                                                          RenderGraphTemplateBudgetIncrease* inoutBudgetOrNull)
{
    if (transfer.isEmpty() == true)
    {
        outImport = {};
        return RenderGraphDocumentStatus::Ok;
    }
    QMap<QString, QByteArray> incoming;
    if (DecodeSources(transfer, incoming) == false)
    {
        outError = QStringLiteral("The clipboard does not contain a valid render-graph node group.");
        return RenderGraphDocumentStatus::InvalidEdit;
    }
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(inoutSnapshot.Files.value(manifest), &parse);
    if (inoutSnapshot.Files.contains(manifest) == false || parse.error != QJsonParseError::NoError ||
        document.isObject() == false)
    {
        outError = QStringLiteral("Paste imports the copied shader programs into this package's shader manifest %1, "
                                  "which is missing or not valid JSON. Open %1 from the Graph sources tree and repair "
                                  "it, or Undo the edit that removed it, then paste again. The draft was preserved.")
                       .arg(manifest);
        return RenderGraphDocumentStatus::Malformed;
    }
    QJsonObject definitions = document.object();
    RenderGraphShaderImport report;
    TemplateInstance instance;
    if (MergeSchemas(definitions, transfer.value(SCHEMAS).toArray(), instance, report, outError) == false)
    {
        return RenderGraphDocumentStatus::Conflict;
    }
    const QJsonArray settings = RenameTemplateSettings(definitions, transfer.value(SETTINGS).toArray(), instance);
    const QJsonArray existingSettings = definitions.value(SETTINGS).toArray();
    for (const QJsonValueConstRef value : settings)
    {
        const QJsonObject setting = value.toObject();
        const QString identity = setting.value(IDENTITY).toString();
        const QJsonObject existing = FindRecord(existingSettings, identity);
        if (existing.isEmpty() == true)
        {
            report.Declarations.append(identity);
        }
        else if (WithoutValue(existing) != WithoutValue(setting))
        {
            outError = QStringLiteral("Graph setting '%1' and its numbered alternatives up to '%1_%2' already have "
                                      "different definitions in this package. Delete settings this package no longer "
                                      "needs from the shader manifest, then paste again. The draft was preserved.")
                           .arg(identity)
                           .arg(MAX_TEMPLATE_INSTANCES);
            return RenderGraphDocumentStatus::Conflict;
        }
    }
    for (QMap<QString, QString>::const_iterator rename = instance.Renames.constBegin();
         rename != instance.Renames.constEnd();
         ++rename)
    {
        if (FindRecord(transfer.value(SETTINGS).toArray(), rename.key()).isEmpty() == false)
        {
            report.Renamed.append(rename.key() + QStringLiteral(" → ") + rename.value());
        }
    }
    for (QMap<QString, QByteArray>::iterator source = incoming.begin(); source != incoming.end(); ++source)
    {
        source.value() = RenameTemplateIdentifiers(source.value(), instance);
    }
    QMap<QString, QString> destinations;
    QMap<QString, QByteArray> bytes;
    if (ChooseSourcePaths(inoutSnapshot, incoming, destinations, bytes, outError) == false)
    {
        return RenderGraphDocumentStatus::Conflict;
    }
    RenderGraphSnapshot candidate = inoutSnapshot;
    for (QMap<QString, QString>::const_iterator file = destinations.constBegin(); file != destinations.constEnd();
         ++file)
    {
        if (candidate.Files.contains(file.value()) == false)
        {
            candidate.Files.insert(file.value(), bytes.value(file.key()));
            report.Sources.append(file.value());
        }
        if (file.value() != file.key())
        {
            report.Renamed.append(file.key() + QStringLiteral(" → ") + file.value());
        }
    }
    QMap<QString, QString> programRenames;
    if (MergePrograms(definitions,
                      transfer.value(PROGRAMS).toArray(),
                      manifest,
                      destinations,
                      instance,
                      programRenames,
                      report,
                      outError) == false)
    {
        return RenderGraphDocumentStatus::Conflict;
    }
    if (report.Programs.isEmpty() == false &&
        EnsureTemplateProgramBudget(definitions,
                                    static_cast<int32>(definitions.value(PROGRAMS).toArray().size()),
                                    PASTE_NAME,
                                    outError,
                                    inoutBudgetOrNull) == false)
    {
        return RenderGraphDocumentStatus::Capacity;
    }
    const RenderGraphDocumentStatus settingsStatus =
        settings.isEmpty() == true
            ? RenderGraphDocumentStatus::Ok
            : MergeTemplateSettings(candidate, definitions, settings, PASTE_NAME, outError, inoutBudgetOrNull);
    if (settingsStatus != RenderGraphDocumentStatus::Ok)
    {
        return settingsStatus;
    }
    QJsonArray nodes;
    for (const QJsonValueConstRef value : inoutNodes)
    {
        QJsonObject node = RenameProgramReferences(value.toObject(), programRenames);
        const QString structSource = GetStructSource(node);
        if (destinations.contains(structSource) == true && destinations.value(structSource) != structSource)
        {
            QJsonObject record = node.value(SHADER_STRUCT).toObject();
            record.insert(SOURCE, destinations.value(structSource));
            node.insert(SHADER_STRUCT, record);
        }
        nodes.append(node);
    }
    if (definitions != document.object())
    {
        candidate.Files.insert(manifest, EncodeCanonicalJson(definitions));
    }
    inoutSnapshot = Move(candidate);
    inoutNodes = Move(nodes);
    outImport = Move(report);
    return RenderGraphDocumentStatus::Ok;
}
} // namespace ludus::editor
