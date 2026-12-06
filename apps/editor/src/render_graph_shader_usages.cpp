#include "internal/render_graph_shader_usages.h"

#include "internal/render_graph_document.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_shader_includes.h"
#include "internal/render_graph_shader_language.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QStringList>

namespace ludus::editor
{
using namespace foundation;
namespace
{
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
        if (mPrograms.isEmpty() == true)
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
        for (const QString& program : mProgramOrder)
        {
            if (mUsedPrograms.contains(program) == false)
            {
                const MatchedProgram match = mPrograms.value(program);
                RenderGraphShaderUse use;
                use.Kind = RenderGraphShaderUseKind::Registration;
                use.Manifest = match.Manifest;
                use.Program = program;
                use.Stage = match.Stage;
                use.Function = match.Function;
                use.Source = match.Source;
                mUsages.Uses.append(use);
            }
        }
    }

private:
    void note(const QString& message)
    {
        if (mUsages.Message.contains(message) == false)
        {
            mUsages.Message += (mUsages.Message.isEmpty() == true ? QString() : QStringLiteral(" ")) + message;
        }
    }

    void collectPrograms()
    {
        for (QMap<QString, QByteArray>::const_iterator file = mFiles.constBegin(); file != mFiles.constEnd(); ++file)
        {
            if (file.key().endsWith(QStringLiteral(".lushader.json")) == false)
            {
                continue;
            }
            QJsonParseError error{};
            const QJsonDocument manifest = QJsonDocument::fromJson(file.value(), &error);
            if (error.error != QJsonParseError::NoError || manifest.isObject() == false)
            {
                note(QStringLiteral("%1 is not valid JSON; its programs are not listed.").arg(file.key()));
                continue;
            }
            for (const QJsonValueConstRef value : manifest.object().value(QStringLiteral("programs")).toArray())
            {
                const QJsonObject program = value.toObject();
                const QString identity = program.value(QStringLiteral("id")).toString();
                const QString source =
                    ResolveRenderGraphSourcePath(file.key(), program.value(QStringLiteral("source")).toString());
                bool isReached = false;
                if (identity.isEmpty() == true || mPrograms.contains(identity) == true ||
                    IsRenderGraphShaderSource(source) == false)
                {
                    continue;
                }
                if (FindIncludedSource(mFiles, mUsages.Source, source, isReached) == false)
                {
                    note(QStringLiteral("Some includes cannot be followed, so uses through them are not listed."));
                }
                if (isReached == true)
                {
                    mPrograms.insert(identity,
                                     {file.key(),
                                      program.value(QStringLiteral("stage")).toString(),
                                      program.value(QStringLiteral("function")).toString(),
                                      source});
                    mProgramOrder.append(identity);
                }
            }
            for (const QJsonValueConstRef value : manifest.object().value(QStringLiteral("techniques")).toArray())
            {
                const QJsonObject technique = value.toObject();
                const QString identity = technique.value(QStringLiteral("id")).toString();
                if (identity.isEmpty() == false && mTechniques.contains(identity) == false)
                {
                    mTechniques.insert(identity, technique);
                }
            }
        }
    }

    void collectGraph(const QString& file, const QByteArray& bytes)
    {
        QJsonParseError error{};
        const QJsonDocument graph = QJsonDocument::fromJson(bytes, &error);
        if (error.error != QJsonParseError::NoError || graph.isObject() == false)
        {
            note(QStringLiteral("%1 is not valid JSON; its nodes are not listed.").arg(file));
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
        const QJsonObject overrides = node.value(QStringLiteral("overrides")).toObject();
        const QJsonArray options = node.value(QStringLiteral("options")).toArray();
        for (const QJsonValueConstRef shaderValue : node.value(QStringLiteral("shaders")).toArray())
        {
            const QJsonObject shader = shaderValue.toObject();
            const QString slot = shader.value(QStringLiteral("id")).toString();
            const QString authored = shader.value(QStringLiteral("program")).toString();
            const QString stage = shader.value(QStringLiteral("stage")).toString();
            const QString target = QStringLiteral("shaders.") + slot + QStringLiteral(".program");
            QJsonObject slotOption;
            for (const QJsonValueConstRef optionValue : options)
            {
                if (optionValue.toObject().value(QStringLiteral("target")).toString() == target)
                {
                    slotOption = optionValue.toObject();
                    break;
                }
            }
            const QString optionIdentity = slotOption.value(QStringLiteral("id")).toString();
            const bool hasOption = slotOption.isEmpty() == false;
            // The program the node compiles today: the override, else the option's default, else
            // the authored program (as ResolveRenderGraphPipelineOptions applies them).
            const QString effective = hasOption == false ? authored
                                      : overrides.contains(optionIdentity) == true
                                          ? overrides.value(optionIdentity).toString()
                                          : slotOption.value(QStringLiteral("default")).toString();
            if (mPrograms.contains(authored) == true)
            {
                RenderGraphShaderUse use = base;
                use.Kind = RenderGraphShaderUseKind::PipelineShader;
                use.Slot = slot;
                use.IsSelected = effective == authored;
                append(use, authored, stage);
            }
            for (const QJsonValueConstRef choice : slotOption.value(QStringLiteral("values")).toArray())
            {
                const QString program = choice.toString();
                if (program == authored || mPrograms.contains(program) == false)
                {
                    continue;
                }
                RenderGraphShaderUse use = base;
                use.Kind = RenderGraphShaderUseKind::PipelineOption;
                use.Slot = slot;
                use.Variant = optionIdentity + QStringLiteral(" = ") + program;
                use.IsSelected = effective == program;
                append(use, program, stage);
            }
        }
    }

    void collectRaster(const QJsonObject& node, const RenderGraphShaderUse& base)
    {
        const QString techniqueIdentity = GetRasterTechnique(node);
        const QJsonObject technique = mTechniques.value(techniqueIdentity);
        for (const QString& stage : GetTechniqueStages())
        {
            const QString program = technique.value(stage).toString();
            if (mPrograms.contains(program) == true)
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
        const MatchedProgram match = mPrograms.value(program);
        inoutUse.Manifest = match.Manifest;
        inoutUse.Program = program;
        inoutUse.Stage = stage.isEmpty() == true ? match.Stage : stage;
        inoutUse.Function = match.Function;
        inoutUse.Source = match.Source;
        mUsedPrograms.insert(program);
        mUsages.Uses.append(inoutUse);
    }

    const QMap<QString, QByteArray>& mFiles;
    RenderGraphShaderUsages& mUsages;
    QMap<QString, MatchedProgram> mPrograms;
    QStringList mProgramOrder;
    QMap<QString, QJsonObject> mTechniques;
    QSet<QString> mUsedPrograms;
};
} // namespace

RenderGraphShaderUsages FindRenderGraphShaderUsages(const RenderGraphDocument& document, const QString& source)
{
    RenderGraphShaderUsages usages;
    usages.PackageRoot = document.GetPackageRoot();
    usages.Source = source;
    usages.Revision = document.GetRevision();
    QMap<QString, QByteArray> files;
    for (const QString& file : document.GetFiles())
    {
        files.insert(file, document.GetDraft(file));
    }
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
} // namespace ludus::editor
