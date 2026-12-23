#include "internal/render_graph_shader_usages.h"

#include "internal/render_graph_document.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_shader_entries.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QPair>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QSet>
#include <QStringList>

#include <utility>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Subgraph nesting a preview walk follows before it reports a cycle, like the canvas.
constexpr int32 MAX_PREVIEW_SUBGRAPH_DEPTH = 64;

/// A program registration that compiles the queried source.
struct MatchedProgram final
{
    QString Manifest;
    QString Stage;
    QString Function;
    QString Source;
};

/// Whether `programSource` is `queried` or reaches it through literal includes, so a program
/// registered for it compiles the queried file. Returns false when an include on the way cannot be
/// followed; outIsReached is meaningful either way.
bool FindIncludedSource(const QMap<QString, QByteArray>& files,
                        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): queried target, then program root
                        const QString& queried,
                        const QString& programSource,
                        bool& outIsReached)
{
    outIsReached = false;
    bool isTracked = true;
    QSet<QString> visited;
    QStringList pending{programSource};
    while (pending.isEmpty() == false)
    {
        const QString file = pending.takeLast();
        if (visited.contains(file) == true || files.contains(file) == false)
        {
            continue;
        }
        visited.insert(file);
        if (file == queried)
        {
            outIsReached = true;
            return isTracked;
        }
        QStringList includes;
        isTracked = GetRenderGraphShaderIncludes(files, file, includes) == true && isTracked == true;
        pending.append(includes);
    }
    return isTracked;
}

/// Technique stages in authored manifest order, so Raster rows list vertex before fragment.
const QStringList& GetTechniqueStages()
{
    static const QStringList STAGES{QStringLiteral("vertex"),
                                    QStringLiteral("fragment"),
                                    QStringLiteral("ray_generation"),
                                    QStringLiteral("miss"),
                                    QStringLiteral("closest_hit")};
    return STAGES;
}

QString GetRasterTechnique(const QJsonObject& node)
{
    const QString material = node.value(QStringLiteral("material")).toString();
    const QString mode = node.value(QStringLiteral("mode")).toString();
    // The same mapping as RendererWorkspace::GetSelectedShaderSources and the build's Raster lowering.
    if ((material != QStringLiteral("DefaultOpaque") && material != QStringLiteral("DefaultMasked")) ||
        (mode != QStringLiteral("ColorAndDepth") && mode != QStringLiteral("DepthOnly")))
    {
        return {};
    }
    return (material == QStringLiteral("DefaultMasked") ? QStringLiteral("DefaultStaticMasked.")
                                                        : QStringLiteral("DefaultStaticOpaque.")) +
           mode;
}

/// The programs and techniques the package's manifests register; the first registration of an ID
/// wins, as in the build.
struct ProgramCatalog final
{
    QMap<QString, MatchedProgram> Programs;
    QStringList Order;
    QMap<QString, QJsonObject> Techniques;
};

void AppendNote(QString& inoutMessage, const QString& note)
{
    if (inoutMessage.contains(note) == false)
    {
        inoutMessage += (inoutMessage.isEmpty() == true ? QString() : QStringLiteral(" ")) + note;
    }
}

/// Read every manifest in `files`. Unreadable manifests are named in inoutMessage.
ProgramCatalog ReadProgramCatalog(const QMap<QString, QByteArray>& files, QString& inoutMessage)
{
    ProgramCatalog catalog;
    for (QMap<QString, QByteArray>::const_iterator file = files.constBegin(); file != files.constEnd(); ++file)
    {
        if (file.key().endsWith(QStringLiteral(".lushader.json")) == false)
        {
            continue;
        }
        QJsonParseError error{};
        const QJsonDocument manifest = QJsonDocument::fromJson(file.value(), &error);
        if (error.error != QJsonParseError::NoError || manifest.isObject() == false)
        {
            AppendNote(inoutMessage,
                       QStringLiteral("%1 is not valid JSON; its programs are not listed.").arg(file.key()));
            continue;
        }
        for (const QJsonValueConstRef value : manifest.object().value(QStringLiteral("programs")).toArray())
        {
            const QJsonObject program = value.toObject();
            const QString identity = program.value(QStringLiteral("id")).toString();
            const QString source =
                ResolveRenderGraphSourcePath(file.key(), program.value(QStringLiteral("source")).toString());
            if (identity.isEmpty() == true || catalog.Programs.contains(identity) == true ||
                IsRenderGraphShaderSource(source) == false)
            {
                continue;
            }
            catalog.Programs.insert(identity,
                                    {file.key(),
                                     program.value(QStringLiteral("stage")).toString(),
                                     program.value(QStringLiteral("function")).toString(),
                                     source});
            catalog.Order.append(identity);
        }
        for (const QJsonValueConstRef value : manifest.object().value(QStringLiteral("techniques")).toArray())
        {
            const QJsonObject technique = value.toObject();
            const QString identity = technique.value(QStringLiteral("id")).toString();
            if (identity.isEmpty() == false && catalog.Techniques.contains(identity) == false)
            {
                catalog.Techniques.insert(identity, technique);
            }
        }
    }
    return catalog;
}

/// A pipeline shader slot: its authored program, the option that may replace it, and the program
/// the node compiles today (the override, else the option's default, else the authored program,
/// as ResolveRenderGraphPipelineOptions applies them).
struct ShaderSlot final
{
    QString Identity;
    QString Stage;
    QString Authored;
    QString Option;
    QJsonArray Values;
    QString Effective;
};

ShaderSlot ReadShaderSlot(const QJsonObject& node, const QJsonObject& shader)
{
    ShaderSlot slot;
    slot.Identity = shader.value(QStringLiteral("id")).toString();
    slot.Stage = shader.value(QStringLiteral("stage")).toString();
    slot.Authored = shader.value(QStringLiteral("program")).toString();
    slot.Effective = slot.Authored;
    const QString target = QStringLiteral("shaders.") + slot.Identity + QStringLiteral(".program");
    for (const QJsonValueConstRef optionValue : node.value(QStringLiteral("options")).toArray())
    {
        const QJsonObject option = optionValue.toObject();
        if (option.value(QStringLiteral("target")).toString() == target)
        {
            slot.Option = option.value(QStringLiteral("id")).toString();
            slot.Values = option.value(QStringLiteral("values")).toArray();
            const QJsonObject overrides = node.value(QStringLiteral("overrides")).toObject();
            slot.Effective = overrides.contains(slot.Option) == true
                                 ? overrides.value(slot.Option).toString()
                                 : option.value(QStringLiteral("default")).toString();
            break;
        }
    }
    return slot;
}

void FillProgram(const ProgramCatalog& catalog,
                 // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): program ID, then the slot's stage
                 const QString& program,
                 const QString& stage,
                 RenderGraphShaderUse& inoutUse)
{
    const MatchedProgram match = catalog.Programs.value(program);
    inoutUse.Manifest = match.Manifest;
    inoutUse.Program = program;
    inoutUse.Stage = stage.isEmpty() == true ? match.Stage : stage;
    inoutUse.Function = match.Function;
    inoutUse.Source = match.Source;
}

QJsonObject
FindGraphConfiguration(const QMap<QString, QByteArray>& files,
                       // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): graph file, then configuration ID
                       const QString& file,
                       const QString& configuration,
                       bool& outIsGraphReadable)
{
    QJsonParseError error{};
    const QJsonDocument graph = QJsonDocument::fromJson(files.value(file), &error);
    outIsGraphReadable =
        files.contains(file) == true && error.error == QJsonParseError::NoError && graph.isObject() == true;
    for (const QJsonValueConstRef value : graph.object().value(QStringLiteral("configurations")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == configuration)
        {
            return value.toObject();
        }
    }
    return {};
}

QString DescribeMissingProgram(const QString& program, const QString& slot)
{
    return program.isEmpty() == true
               ? QStringLiteral("Slot %1 names no program. In Details > Shaders, assign a program.").arg(slot)
               : QStringLiteral("No package manifest registers program %1. Register it in the manifest, or assign "
                                "a registered program in Details > Shaders.")
                     .arg(program);
}

QString DescribeMissingSource(const RenderGraphShaderUse& use)
{
    return QStringLiteral("%1 in %2 names source %3, which is not in the package. Restore the file or correct the "
                          "manifest's source path.")
        .arg(use.Program, use.Manifest, use.Source);
}

class UsageCollector final
{
public:
    UsageCollector(const QMap<QString, QByteArray>& files, RenderGraphShaderUsages& inoutUsages)
        : mFiles(files), mUsages(inoutUsages)
    {
    }

    void Run()
    {
        collectPrograms();
        if (mPrograms.Programs.isEmpty() == true)
        {
            return;
        }
        for (QMap<QString, QByteArray>::const_iterator file = mFiles.constBegin(); file != mFiles.constEnd(); ++file)
        {
            if (file.key().endsWith(QStringLiteral(".lurender.json")) == true)
            {
                collectGraph(file.key(), file.value());
            }
        }
        for (const QString& program : mPrograms.Order)
        {
            if (mUsedPrograms.contains(program) == false)
            {
                RenderGraphShaderUse use;
                use.Kind = RenderGraphShaderUseKind::Registration;
                FillProgram(mPrograms, program, {}, use);
                mUsages.Uses.append(use);
            }
        }
    }

private:
    void collectPrograms()
    {
        const ProgramCatalog catalog = ReadProgramCatalog(mFiles, mUsages.Message);
        mPrograms.Techniques = catalog.Techniques;
        for (const QString& identity : catalog.Order)
        {
            const MatchedProgram program = catalog.Programs.value(identity);
            bool isReached = false;
            if (FindIncludedSource(mFiles, mUsages.Source, program.Source, isReached) == false)
            {
                AppendNote(mUsages.Message,
                           QStringLiteral("Some includes cannot be followed, so uses through them are not listed."));
            }
            if (isReached == true)
            {
                mPrograms.Programs.insert(identity, program);
                mPrograms.Order.append(identity);
            }
        }
    }

    void collectGraph(const QString& file, const QByteArray& bytes)
    {
        QJsonParseError error{};
        const QJsonDocument graph = QJsonDocument::fromJson(bytes, &error);
        if (error.error != QJsonParseError::NoError || graph.isObject() == false)
        {
            AppendNote(mUsages.Message, QStringLiteral("%1 is not valid JSON; its nodes are not listed.").arg(file));
            return;
        }
        for (const QJsonValueConstRef configurationValue :
             graph.object().value(QStringLiteral("configurations")).toArray())
        {
            const QJsonObject configuration = configurationValue.toObject();
            const QString configurationIdentity = configuration.value(QStringLiteral("id")).toString();
            for (const QJsonValueConstRef nodeValue : configuration.value(QStringLiteral("nodes")).toArray())
            {
                const QJsonObject node = nodeValue.toObject();
                RenderGraphShaderUse use;
                use.Graph = file;
                use.Configuration = configurationIdentity;
                use.Node = node.value(QStringLiteral("id")).toString();
                const QString kind = node.value(QStringLiteral("kind")).toString();
                if (IsPipelineNode(kind) == true)
                {
                    collectPipeline(node, use);
                }
                else if (kind == QStringLiteral("Raster"))
                {
                    collectRaster(node, use);
                }
            }
        }
    }

    void collectPipeline(const QJsonObject& node, const RenderGraphShaderUse& base)
    {
        for (const QJsonValueConstRef shaderValue : node.value(QStringLiteral("shaders")).toArray())
        {
            const ShaderSlot slot = ReadShaderSlot(node, shaderValue.toObject());
            if (mPrograms.Programs.contains(slot.Authored) == true)
            {
                RenderGraphShaderUse use = base;
                use.Kind = RenderGraphShaderUseKind::PipelineShader;
                use.Slot = slot.Identity;
                use.IsSelected = slot.Effective == slot.Authored;
                append(use, slot.Authored, slot.Stage);
            }
            for (const QJsonValueConstRef choice : slot.Values)
            {
                const QString program = choice.toString();
                if (program == slot.Authored || mPrograms.Programs.contains(program) == false)
                {
                    continue;
                }
                RenderGraphShaderUse use = base;
                use.Kind = RenderGraphShaderUseKind::PipelineOption;
                use.Slot = slot.Identity;
                use.Variant = slot.Option + QStringLiteral(" = ") + program;
                use.IsSelected = slot.Effective == program;
                append(use, program, slot.Stage);
            }
        }
    }

    void collectRaster(const QJsonObject& node, const RenderGraphShaderUse& base)
    {
        const QString techniqueIdentity = GetRasterTechnique(node);
        const QJsonObject technique = mPrograms.Techniques.value(techniqueIdentity);
        for (const QString& stage : GetTechniqueStages())
        {
            const QString program = technique.value(stage).toString();
            if (mPrograms.Programs.contains(program) == true)
            {
                RenderGraphShaderUse use = base;
                use.Kind = RenderGraphShaderUseKind::RasterTechnique;
                use.Slot = stage;
                use.Variant = techniqueIdentity;
                append(use, program, stage);
            }
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): program ID, then the slot's stage
    void append(RenderGraphShaderUse& inoutUse, const QString& program, const QString& stage)
    {
        FillProgram(mPrograms, program, stage, inoutUse);
        mUsedPrograms.insert(program);
        mUsages.Uses.append(inoutUse);
    }

    const QMap<QString, QByteArray>& mFiles;
    RenderGraphShaderUsages& mUsages;
    /// Only the programs that compile the queried source, with every technique.
    ProgramCatalog mPrograms;
    QSet<QString> mUsedPrograms;
};

/// Walks one configuration and the Subgraph instances it imports, listing the program each
/// shader slot and Raster stage compiles today.
class PreviewProgramCollector final
{
public:
    PreviewProgramCollector(const QMap<QString, QByteArray>& files, RenderGraphPreviewPrograms& inoutPrograms)
        : mFiles(files), mPrograms(inoutPrograms), mCatalog(ReadProgramCatalog(files, inoutPrograms.Message))
    {
    }

    void Run()
    {
        collectConfiguration(mPrograms.RootFile, mPrograms.Configuration, {}, {}, 0);
    }

private:
    void collectConfiguration(
        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): graph file, configuration, then the instance path
        const QString& file,
        const QString& configuration,
        const QString& instance,
        const QStringList& callers,
        int32 depth)
    {
        const QString key = file + QLatin1Char('#') + configuration;
        if (mVisiting.contains(key) == true || depth >= MAX_PREVIEW_SUBGRAPH_DEPTH)
        {
            AppendNote(mPrograms.Message,
                       mVisiting.contains(key) == true
                           ? QStringLiteral("%1 imports itself through Subgraph nodes; the repeated instance is not "
                                            "listed.")
                                 .arg(key)
                           : QStringLiteral("Subgraph imports nest deeper than %1 levels; the deeper ones are not "
                                            "listed.")
                                 .arg(MAX_PREVIEW_SUBGRAPH_DEPTH));
            return;
        }
        bool isGraphReadable = false;
        const QJsonObject record = FindGraphConfiguration(mFiles, file, configuration, isGraphReadable);
        if (record.isEmpty() == true)
        {
            AppendNote(mPrograms.Message,
                       isGraphReadable == true
                           ? QStringLiteral("%1 has no configuration %2; its programs are not listed.")
                                 .arg(file, configuration)
                           : QStringLiteral("%1 is not a readable graph of this package; its programs are not listed.")
                                 .arg(file));
            return;
        }
        mVisiting.insert(key);
        for (const QJsonValueConstRef nodeValue : record.value(QStringLiteral("nodes")).toArray())
        {
            const QJsonObject node = nodeValue.toObject();
            const QString identity = node.value(QStringLiteral("id")).toString();
            const QString kind = node.value(QStringLiteral("kind")).toString();
            RenderGraphPreviewProgram base;
            base.Instance = instance.isEmpty() == true ? identity : instance + QStringLiteral(" / ") + identity;
            base.Callers = callers;
            base.Use.Graph = file;
            base.Use.Configuration = configuration;
            base.Use.Node = identity;
            if (kind == QStringLiteral("Subgraph"))
            {
                collectConfiguration(node.value(QStringLiteral("asset")).toString(),
                                     node.value(QStringLiteral("configuration")).toString(),
                                     base.Instance,
                                     callers + QStringList{key + QLatin1Char('/') + identity},
                                     depth + 1);
            }
            else if (IsPipelineNode(kind) == true)
            {
                collectPipeline(node, base);
            }
            else if (kind == QStringLiteral("Raster"))
            {
                collectRaster(node, base);
            }
        }
        mVisiting.remove(key);
    }

    void collectPipeline(const QJsonObject& node, const RenderGraphPreviewProgram& base)
    {
        for (const QJsonValueConstRef shaderValue : node.value(QStringLiteral("shaders")).toArray())
        {
            const ShaderSlot slot = ReadShaderSlot(node, shaderValue.toObject());
            RenderGraphPreviewProgram program = base;
            program.Use.Kind = slot.Effective == slot.Authored ? RenderGraphShaderUseKind::PipelineShader
                                                               : RenderGraphShaderUseKind::PipelineOption;
            program.Use.Slot = slot.Identity;
            if (slot.Option.isEmpty() == false)
            {
                program.Use.Variant = slot.Option + QStringLiteral(" = ") + slot.Effective;
            }
            append(program, slot.Effective, slot.Stage);
        }
    }

    void collectRaster(const QJsonObject& node, const RenderGraphPreviewProgram& base)
    {
        const QString techniqueIdentity = GetRasterTechnique(node);
        if (techniqueIdentity.isEmpty() == false && mCatalog.Techniques.contains(techniqueIdentity) == false)
        {
            // The engine's own technique: it runs, but has no package source.
            ++mPrograms.EngineProgramCount;
            RenderGraphPreviewProgram engine = base;
            engine.Use.Kind = RenderGraphShaderUseKind::RasterTechnique;
            engine.Use.Variant = techniqueIdentity;
            engine.Problem = QStringLiteral("Runs the engine's own %1 technique, which has no package source. "
                                            "Register the technique in the package manifest to edit it.")
                                 .arg(techniqueIdentity);
            mPrograms.UnavailablePrograms.append(engine);
            return;
        }
        const QJsonObject technique = mCatalog.Techniques.value(techniqueIdentity);
        for (const QString& stage : GetTechniqueStages())
        {
            const QString program = technique.value(stage).toString();
            if (program.isEmpty() == false)
            {
                RenderGraphPreviewProgram raster = base;
                raster.Use.Kind = RenderGraphShaderUseKind::RasterTechnique;
                raster.Use.Slot = stage;
                raster.Use.Variant = techniqueIdentity;
                append(raster, program, stage);
            }
        }
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): program ID, then the slot's stage
    void append(RenderGraphPreviewProgram& inoutProgram, const QString& program, const QString& stage)
    {
        if (mCatalog.Programs.contains(program) == false)
        {
            // Engine programs (the default Raster techniques) and unregistered IDs have no package source.
            if (program.isEmpty() == false)
            {
                ++mPrograms.EngineProgramCount;
            }
            inoutProgram.Use.Program = program;
            inoutProgram.Use.Stage = stage;
            inoutProgram.Problem = DescribeMissingProgram(program, inoutProgram.Use.Slot);
            mPrograms.UnavailablePrograms.append(inoutProgram);
            return;
        }
        FillProgram(mCatalog, program, stage, inoutProgram.Use);
        if (mFiles.contains(inoutProgram.Use.Source) == false)
        {
            inoutProgram.Problem = DescribeMissingSource(inoutProgram.Use);
        }
        mPrograms.Programs.append(inoutProgram);
    }

    const QMap<QString, QByteArray>& mFiles;
    RenderGraphPreviewPrograms& mPrograms;
    ProgramCatalog mCatalog;
    QSet<QString> mVisiting;
};
} // namespace

namespace
{
QMap<QString, QByteArray> GetDraftFiles(const RenderGraphDocument& document)
{
    QMap<QString, QByteArray> files;
    for (const QString& file : document.GetFiles())
    {
        files.insert(file, document.GetDraft(file));
    }
    return files;
}

/// Whether `prefix`, the text before a function name on its line, ends with a return type, so the
/// name is declared there rather than called.
bool IsDeclarationPrefix(const QString& prefix)
{
    static const QRegularExpression TYPE(QStringLiteral("(?:^|[\\s\\]])([A-Za-z_][A-Za-z0-9_]*)(?:<[^<>]*>)?\\s*$"));
    static const QStringList STATEMENTS{QStringLiteral("return"),
                                        QStringLiteral("else"),
                                        QStringLiteral("case"),
                                        QStringLiteral("do"),
                                        QStringLiteral("new")};
    const QRegularExpressionMatch match = TYPE.match(prefix);
    return match.hasMatch() == true && STATEMENTS.contains(match.captured(1)) == false;
}
} // namespace

RenderGraphShaderUsages FindRenderGraphShaderUsages(const RenderGraphDocument& document, const QString& source)
{
    RenderGraphShaderUsages usages;
    usages.PackageRoot = document.GetPackageRoot();
    usages.Source = source;
    usages.Revision = document.GetRevision();
    const QMap<QString, QByteArray> files = GetDraftFiles(document);
    if (files.contains(source) == false)
    {
        usages.Message = QStringLiteral("%1 is not part of this render-graph package.").arg(source);
        return usages;
    }
    UsageCollector(files, usages).Run();
    return usages;
}

bool IsRenderGraphShaderUseCurrent(const RenderGraphDocument& document,
                                   const RenderGraphShaderUsages& usages,
                                   const RenderGraphShaderUse& use)
{
    if (usages.PackageRoot != document.GetPackageRoot() || usages.Uses.contains(use) == false)
    {
        return false;
    }
    if (usages.Revision == document.GetRevision())
    {
        return true;
    }
    return FindRenderGraphShaderUsages(document, usages.Source).Uses.contains(use);
}

QString DescribeRenderGraphShaderUse(const RenderGraphShaderUse& use)
{
    const QString program = QStringLiteral("%1 (%2%3)")
                                .arg(use.Program,
                                     use.Stage.isEmpty() == true ? QStringLiteral("no stage") : use.Stage,
                                     use.Function.isEmpty() == true ? QString() : QStringLiteral(", ") + use.Function);
    switch (use.Kind)
    {
        case RenderGraphShaderUseKind::PipelineShader:
            return QStringLiteral("%1 / %2 · slot %3 · %4%5")
                .arg(use.Configuration,
                     use.Node,
                     use.Slot,
                     program,
                     use.IsSelected == true ? QString() : QStringLiteral(" · not selected by its option"));
        case RenderGraphShaderUseKind::PipelineOption:
            return QStringLiteral("%1 / %2 · slot %3 · variant %4 · %5%6")
                .arg(use.Configuration,
                     use.Node,
                     use.Slot,
                     use.Variant,
                     program,
                     use.IsSelected == true ? QStringLiteral(" · selected") : QString());
        case RenderGraphShaderUseKind::RasterTechnique:
            return QStringLiteral("%1 / %2 · technique %3 · %4").arg(use.Configuration, use.Node, use.Variant, program);
        case RenderGraphShaderUseKind::Registration:
            break;
    }
    return QStringLiteral("%1 · registered in %2, used by no graph node").arg(program, use.Manifest);
}

RenderGraphPreviewPrograms FindRenderGraphPreviewPrograms(const RenderGraphDocument& document,
                                                          const QString& rootFile,
                                                          const QString& configuration)
{
    RenderGraphPreviewPrograms programs;
    programs.PackageRoot = document.GetPackageRoot();
    programs.RootFile = rootFile;
    programs.Configuration = configuration;
    programs.Revision = document.GetRevision();
    const QMap<QString, QByteArray> files = GetDraftFiles(document);
    PreviewProgramCollector(files, programs).Run();
    return programs;
}

bool IsRenderGraphPreviewProgramCurrent(const RenderGraphDocument& document,
                                        const RenderGraphPreviewPrograms& programs,
                                        const RenderGraphPreviewProgram& program)
{
    if (programs.PackageRoot != document.GetPackageRoot() || programs.Programs.contains(program) == false)
    {
        return false;
    }
    if (programs.Revision == document.GetRevision())
    {
        return true;
    }
    return FindRenderGraphPreviewPrograms(document, programs.RootFile, programs.Configuration)
        .Programs.contains(program);
}

QString DescribeRenderGraphPreviewProgram(const RenderGraphPreviewProgram& program)
{
    const RenderGraphShaderUse& use = program.Use;
    QString slot;
    switch (use.Kind)
    {
        case RenderGraphShaderUseKind::PipelineShader:
        case RenderGraphShaderUseKind::PipelineOption:
            slot = use.Variant.isEmpty() == true ? QStringLiteral("slot %1").arg(use.Slot)
                                                 : QStringLiteral("slot %1 · variant %2").arg(use.Slot, use.Variant);
            break;
        case RenderGraphShaderUseKind::RasterTechnique:
            slot = QStringLiteral("technique %1").arg(use.Variant);
            break;
        case RenderGraphShaderUseKind::Registration:
            break;
    }
    return QStringLiteral("%1 · %2 · %3 (%4, %5) · %6")
        .arg(program.Instance,
             slot,
             use.Program,
             use.Stage.isEmpty() == true ? QStringLiteral("no stage") : use.Stage,
             use.Function.isEmpty() == true ? QStringLiteral("no entry function") : use.Function,
             use.Source);
}

QString GetRenderGraphStageLabel(const QString& stage)
{
    static const QList<QPair<QString, QString>> LABELS{
        {QStringLiteral("ray_generation"), QStringLiteral("Generate")},
        {QStringLiteral("miss"), QStringLiteral("Miss")},
        {QStringLiteral("closest_hit"), QStringLiteral("Closest")},
        {QStringLiteral("any_hit"), QStringLiteral("Any Hit")},
        {QStringLiteral("intersection"), QStringLiteral("Intersection")},
        {QStringLiteral("callable"), QStringLiteral("Callable")},
        {QStringLiteral("vertex"), QStringLiteral("Vertex")},
        {QStringLiteral("fragment"), QStringLiteral("Fragment")},
        {QStringLiteral("compute"), QStringLiteral("Compute")},
    };
    for (const QPair<QString, QString>& label : LABELS)
    {
        if (label.first == stage)
        {
            return label.second;
        }
    }
    return stage;
}

QList<RenderGraphNodeStage> ListRenderGraphNodeStages(const RenderGraphDocument& document,
                                                      const QString& file,
                                                      const QString& configuration,
                                                      const QString& node)
{
    if (document.IsLoaded() == false)
    {
        return {};
    }
    const QMap<QString, QByteArray> files = GetDraftFiles(document);
    bool isGraphReadable = false;
    const QJsonObject record = FindGraphConfiguration(files, file, configuration, isGraphReadable);
    QJsonObject authored;
    for (const QJsonValueConstRef value : record.value(QStringLiteral("nodes")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == node)
        {
            authored = value.toObject();
            break;
        }
    }
    QString message;
    // A sibling root can register the same ID for a different function. Stage navigation and the
    // pipeline inspector must follow the manifest used to build this root, including in subgraphs.
    const QString manifest = GetRenderGraphManifestFile(document.GetRootGraph());
    const ProgramCatalog catalog = ReadProgramCatalog({{manifest, files.value(manifest)}}, message);
    QList<RenderGraphNodeStage> stages;
    const auto append = [&catalog, &files, &stages](RenderGraphNodeStage& inoutStage) {
        if (inoutStage.Program.isEmpty() == true || catalog.Programs.contains(inoutStage.Program) == false)
        {
            inoutStage.Problem = DescribeMissingProgram(inoutStage.Program, inoutStage.Slot);
        }
        else
        {
            RenderGraphShaderUse use;
            FillProgram(catalog, inoutStage.Program, inoutStage.Stage, use);
            inoutStage.Stage = use.Stage;
            inoutStage.Manifest = use.Manifest;
            inoutStage.Function = use.Function;
            inoutStage.Source = use.Source;
            if (files.contains(use.Source) == false)
            {
                inoutStage.Problem = DescribeMissingSource(use);
            }
        }
        const QString label = GetRenderGraphStageLabel(inoutStage.Stage);
        int32 repeat = 1;
        for (const RenderGraphNodeStage& previous : std::as_const(stages))
        {
            repeat += previous.Stage == inoutStage.Stage ? 1 : 0;
        }
        inoutStage.Label = repeat == 1 ? label : QStringLiteral("%1 %2").arg(label).arg(repeat);
        stages.append(inoutStage);
    };
    const QString kind = authored.value(QStringLiteral("kind")).toString();
    if (IsPipelineNode(kind) == true)
    {
        for (const QJsonValueConstRef shaderValue : authored.value(QStringLiteral("shaders")).toArray())
        {
            const ShaderSlot slot = ReadShaderSlot(authored, shaderValue.toObject());
            RenderGraphNodeStage stage;
            stage.Slot = slot.Identity;
            stage.Stage = slot.Stage;
            stage.Program = slot.Effective;
            if (slot.Option.isEmpty() == false)
            {
                stage.Variant = slot.Option + QStringLiteral(" = ") + slot.Effective;
            }
            append(stage);
        }
    }
    else if (kind == QStringLiteral("Raster"))
    {
        const QString technique = GetRasterTechnique(authored);
        const QJsonObject techniqueRecord = catalog.Techniques.value(technique);
        for (const QString& techniqueStage : GetTechniqueStages())
        {
            const QString program = techniqueRecord.value(techniqueStage).toString();
            if (program.isEmpty() == false)
            {
                RenderGraphNodeStage stage;
                stage.Slot = techniqueStage;
                stage.Stage = techniqueStage;
                stage.Program = program;
                stage.Variant = technique;
                append(stage);
            }
        }
    }
    return stages;
}

QList<RenderGraphProgramEntry> ListRenderGraphPrograms(const RenderGraphDocument& document, QString& outMessage)
{
    outMessage.clear();
    const ProgramCatalog catalog = ReadProgramCatalog(GetDraftFiles(document), outMessage);
    QList<RenderGraphProgramEntry> programs;
    for (const QString& identity : catalog.Order)
    {
        const MatchedProgram program = catalog.Programs.value(identity);
        programs.append({identity, program.Manifest, program.Stage, program.Function, program.Source});
    }
    return programs;
}

int32 FindRenderGraphEntryFunctionLine(const QByteArray& source, const QString& function)
{
    if (function.isEmpty() == true)
    {
        return 0;
    }
    const int32 definition = FindShaderDefinitionLine(source, function);
    if (definition > 0)
    {
        return definition;
    }
    // Keep best-effort navigation for prototypes and incomplete sources.
    const QRegularExpression name(QStringLiteral("\\b%1\\s*\\(").arg(QRegularExpression::escape(function)));
    const QStringList lines = QString::fromUtf8(source).split(QLatin1Char('\n'));
    int32 declaration = 0;
    for (qsizetype i = 0; i < lines.size(); ++i)
    {
        const QString line = lines.at(i).section(QStringLiteral("//"), 0, 0);
        const QRegularExpressionMatch match = name.match(line);
        if (match.hasMatch() == false || IsDeclarationPrefix(line.left(match.capturedStart())) == false)
        {
            continue;
        }
        const int32 number = static_cast<int32>(i + 1);
        // A prototype ends its line with a semicolon; prefer the definition when there is one.
        if (line.trimmed().endsWith(QLatin1Char(';')) == false)
        {
            return number;
        }
        declaration = declaration == 0 ? number : declaration;
    }
    return declaration;
}
} // namespace ludus::editor
