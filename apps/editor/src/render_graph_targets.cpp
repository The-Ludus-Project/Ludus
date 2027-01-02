#include "internal/render_graph_targets.h"

#include "internal/render_graph_scene_domains.h"

#include <ludus/content/render_graph_format/plan.h>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
namespace format = content::render_graph_format;
namespace renderer = graphics::renderer;
namespace
{
/// Sidecar schema written by render_graph_execution.encode_resource_names.
constexpr int32 NAMES_VERSION = 1;
/// Largest names sidecar read; the viewport admits packages of the same size.
constexpr qsizetype MAXIMUM_NAMES_BYTES = qsizetype{16} * 1024 * 1024;
constexpr int32 HEX_BASE = 16;
constexpr int32 HEX_DIGITS_PER_BYTE = 2;

QString ToHex(BorrowedView<const uint8> bytes)
{
    QString text;
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        text += QStringLiteral("%1").arg(bytes[i], HEX_DIGITS_PER_BYTE, HEX_BASE, QLatin1Char('0'));
    }
    return text;
}

QString DescribeLoad(format::Load load)
{
    switch (load)
    {
        case format::Load::Clear:
            return QStringLiteral("Clear");
        case format::Load::Load:
            return QStringLiteral("Load");
        case format::Load::Discard:
            return QStringLiteral("Discard");
    }
    return QStringLiteral("Unknown");
}

QString DescribeStore(format::Store store)
{
    return store == format::Store::Store ? QStringLiteral("Store") : QStringLiteral("Discard");
}

QString DescribeAspect(const QString& aspect)
{
    return aspect == QStringLiteral("color") ? QStringLiteral("colour") : aspect;
}

/// Admit the sidecar's uniform fields only when they tile the plan's per-draw values in order; a sidecar cooked before
/// they were listed, or one that disagrees with the plan, leaves HasUniformNames false and the texture names intact.
void ReadUniformNames(const QJsonObject& root, RenderGraphTargetCatalogue& inoutCatalogue)
{
    QVector<RenderGraphUniformField> fields;
    uint32 nextOffset = 0;
    for (const QJsonValueConstRef schemaValue : root.value(QStringLiteral("uniforms")).toArray())
    {
        const QJsonObject schema = schemaValue.toObject();
        for (const QJsonValueConstRef fieldValue : schema.value(QStringLiteral("fields")).toArray())
        {
            const QJsonObject object = fieldValue.toObject();
            RenderGraphUniformField field;
            field.Schema = schema.value(QStringLiteral("schema")).toString();
            field.Id = object.value(QStringLiteral("id")).toString();
            const qint64 offset = object.value(QStringLiteral("value_offset")).toInteger(-1);
            const qint64 components = object.value(QStringLiteral("components")).toInteger(0);
            if (field.Schema.isEmpty() == true || field.Id.isEmpty() == true || offset != nextOffset ||
                components < 1 || components > MAX_WORLD_COVERAGE_COMPONENTS)
            {
                return;
            }
            field.ValueOffset = nextOffset;
            field.Components = static_cast<uint32>(components);
            nextOffset += field.Components;
            fields.append(field);
        }
    }
    if (nextOffset != inoutCatalogue.UniformValueCount)
    {
        return;
    }
    inoutCatalogue.UniformFields = fields;
    inoutCatalogue.HasUniformNames = true;
}

/// Check the entire scope list, including names that are hidden behind a leading merged pass.
bool MatchesCookedPasses(const renderer::RenderGraphPlan& plan, const QJsonArray& scopes)
{
    QSet<qint64> assigned;
    for (const QJsonValue& value : scopes)
    {
        const QJsonObject scope = value.toObject();
        const qint64 identity = scope.value(QStringLiteral("scope_identity")).toInteger();
        const QJsonArray operations = scope.value(QStringLiteral("operations")).toArray();
        if (identity <= 0 || static_cast<usize>(identity) > plan.PassNames.GetSize() ||
            assigned.contains(identity) == true || operations.size() != 1)
        {
            return false;
        }
        const BorrowedView<const char> name = plan.PassNames[static_cast<usize>(identity - 1)];
        if (operations.first().toString() !=
            QString::fromUtf8(name.GetDataOrNull(), static_cast<qsizetype>(name.GetSize())))
        {
            return false;
        }
        assigned.insert(identity);
    }
    return true;
}

/// Admit the sidecar only when it describes exactly this plan and generation.
bool ReadNames(const renderer::RenderGraphPlan& plan,
               const QString& generation,
               const QByteArray& document,
               RenderGraphTargetCatalogue& inoutCatalogue,
               const QByteArray& runtimeIdentity,
               QString& outProblem)
{
    QJsonParseError error;
    const QJsonDocument parsed = QJsonDocument::fromJson(document, &error);
    const QJsonObject root = parsed.object();
    if (error.error != QJsonParseError::NoError || parsed.isObject() == false)
    {
        outProblem = QStringLiteral("the resource names file is not a JSON object");
        return false;
    }
    if (root.value(QStringLiteral("version")).toInt() != NAMES_VERSION)
    {
        outProblem = QStringLiteral("the resource names file has an unsupported version");
        return false;
    }
    if (root.value(QStringLiteral("generation")).toString() != generation)
    {
        outProblem = QStringLiteral("the resource names file belongs to another generation");
        return false;
    }
    const QByteArray declaredRuntime = root.value(QStringLiteral("runtime_sha256")).toString().toLatin1();
    if (runtimeIdentity.isEmpty() == false && declaredRuntime.isEmpty() == false && declaredRuntime != runtimeIdentity)
    {
        outProblem = QStringLiteral("the resource names file belongs to another runtime configuration");
        return false;
    }
    inoutCatalogue.HasExactRuntimeNames = runtimeIdentity.isEmpty() == false && declaredRuntime == runtimeIdentity;
    const QJsonArray resources = root.value(QStringLiteral("resources")).toArray();
    if (static_cast<usize>(resources.size()) != plan.Resources.GetSize())
    {
        outProblem = QStringLiteral("the resource names file lists a different number of textures");
        return false;
    }
    QSet<QString> seen;
    for (qsizetype i = 0; i < resources.size(); ++i)
    {
        const QJsonObject entry = resources.at(i).toObject();
        const QString name = entry.value(QStringLiteral("name")).toString();
        const QJsonArray extent = entry.value(QStringLiteral("extent")).toArray();
        const format::Resource& resource = plan.Resources[static_cast<usize>(i)];
        const bool isDepth = entry.value(QStringLiteral("type")).toString() == QStringLiteral("DepthTexture");
        if (name.isEmpty() == true || seen.contains(name) == true || extent.size() != 2 ||
            extent.at(0).toInteger() != resource.Width || extent.at(1).toInteger() != resource.Height ||
            isDepth != (resource.Kind == format::Aspect::Depth) ||
            (entry.value(QStringLiteral("type")).toString() == QStringLiteral("Buffer")) !=
                (resource.Kind == format::Aspect::Buffer))
        {
            outProblem = QStringLiteral("the resource names file does not match texture %1").arg(i);
            return false;
        }
        seen.insert(name);
        inoutCatalogue.Targets[i].Name = name;
    }
    for (const QJsonValueConstRef value : root.value(QStringLiteral("operations")).toArray())
    {
        const QJsonObject object = value.toObject();
        RenderGraphOperation operation;
        operation.Id = object.value(QStringLiteral("id")).toString();
        operation.Kind = object.value(QStringLiteral("kind")).toString();
        const QJsonObject attachments = object.value(QStringLiteral("attachments")).toObject();
        // Colour before depth: the order a reader expects on a Raster node.
        for (const QString& aspect : {QStringLiteral("color"), QStringLiteral("depth"), QStringLiteral("texture")})
        {
            const QJsonObject use = attachments.value(aspect).toObject();
            if (use.isEmpty() == false && seen.contains(use.value(QStringLiteral("resource")).toString()) == true)
            {
                operation.Attachments.append({aspect,
                                              use.value(QStringLiteral("resource")).toString(),
                                              use.value(QStringLiteral("load")).toString(),
                                              use.value(QStringLiteral("store")).toString()});
            }
        }
        inoutCatalogue.Operations.append(operation);
    }
    for (const QJsonValueConstRef value : root.value(QStringLiteral("cameras")).toArray())
    {
        const QJsonObject object = value.toObject();
        inoutCatalogue.Cameras.append(
            {object.value(QStringLiteral("id")).toString(), object.value(QStringLiteral("target")).toString()});
    }
    const QJsonObject scene = root.value(QStringLiteral("scene")).toObject();
    inoutCatalogue.SceneNode = scene.value(QStringLiteral("id")).toString();
    for (const QJsonValueConstRef value : scene.value(QStringLiteral("services")).toArray())
    {
        inoutCatalogue.SceneServices.append(
            ReadRenderGraphSceneService(value.toObject().value(QStringLiteral("roles")).toObject()));
    }
    const QJsonValue scopes = root.value(QStringLiteral("gpu_scopes"));
    if (inoutCatalogue.HasExactRuntimeNames == true && scopes.isArray() == true &&
        MatchesCookedPasses(plan, scopes.toArray()) == true)
    {
        inoutCatalogue.TimingPlan = QJsonObject{
            {QStringLiteral("runtime_sha256"), QString::fromLatin1(declaredRuntime)},
            {QStringLiteral("generation"), generation},
            {QStringLiteral("gpu_scopes"), root.value(QStringLiteral("gpu_scopes"))},
            {QStringLiteral("timing_context"), root.value(QStringLiteral("timing_context"))},
        };
    }
    ReadUniformNames(root, inoutCatalogue);
    return true;
}

void AddNamedUses(RenderGraphTargetCatalogue& inoutCatalogue)
{
    for (const RenderGraphOperation& operation : inoutCatalogue.Operations)
    {
        for (const RenderGraphAttachmentUse& use : operation.Attachments)
        {
            const qsizetype index = inoutCatalogue.Find(use.Resource);
            if (index < 0)
            {
                continue;
            }
            const QString text =
                operation.Kind == QStringLiteral("Raster")
                    ? QStringLiteral("%1 attachment of %2 (%3 → %4)")
                          .arg(DescribeAspect(use.Aspect), operation.Id, use.Load, use.Store)
                    : QStringLiteral("%1 by %2")
                          .arg(operation.Kind == QStringLiteral("Export") ? QStringLiteral("exported")
                                                                          : QStringLiteral("presented"),
                               operation.Id);
            inoutCatalogue.Targets[index].Uses.append(text);
        }
    }
}

void AddNumericUses(const renderer::RenderGraphPlan& plan, RenderGraphTargetCatalogue& inoutCatalogue)
{
    for (usize p = 0; p < plan.Passes.GetSize(); ++p)
    {
        const format::Pass& pass = plan.Passes[p];
        if (pass.Color != format::ABSENT && pass.Color < plan.Resources.GetSize())
        {
            inoutCatalogue.Targets[static_cast<qsizetype>(pass.Color)].Uses.append(
                QStringLiteral("colour attachment of pass %1 (%2 → %3)")
                    .arg(p)
                    .arg(DescribeLoad(pass.ColorLoad), DescribeStore(pass.ColorStore)));
        }
        if (pass.Depth < plan.Resources.GetSize())
        {
            inoutCatalogue.Targets[static_cast<qsizetype>(pass.Depth)].Uses.append(
                QStringLiteral("depth attachment of pass %1 (%2 → %3)")
                    .arg(p)
                    .arg(DescribeLoad(pass.DepthLoad), DescribeStore(pass.DepthStore)));
        }
    }
    for (RenderGraphTarget& target : inoutCatalogue.Targets)
    {
        if (target.IsExported == true)
        {
            target.Uses.append(QStringLiteral("exported"));
        }
    }
}

void AppendUnique(QStringList& inoutNames, const QString& name)
{
    if (name.isEmpty() == false && inoutNames.contains(name) == false)
    {
        inoutNames.append(name);
    }
}
} // namespace

qsizetype RenderGraphTargetCatalogue::Find(const QString& name) const noexcept
{
    for (qsizetype i = 0; i < Targets.size(); ++i)
    {
        if (Targets[i].Name == name)
        {
            return i;
        }
    }
    return -1;
}

QJsonArray GetMergedGpuScopes(const renderer::RenderGraphExecutionReport& report)
{
    QJsonArray groups;
    if (report.Execution != renderer::RenderGraphExecution::MergedOrderedGraph ||
        report.Result != graphics::rhi::RasterStatus::Ready || report.MergedPasses == 0 ||
        report.RasterPasses > format::MAX_PASSES)
    {
        return groups;
    }
    for (uint32 index = 0; index < report.RasterPasses; ++index)
    {
        const renderer::RenderGraphPhysicalPass& physical = report.PhysicalPasses[index];
        if (physical.FirstPass > physical.LastPass || physical.LastPass >= format::MAX_PASSES)
        {
            return {};
        }
        if (physical.FirstPass == physical.LastPass)
        {
            continue;
        }
        QJsonArray group;
        for (uint32 pass = physical.FirstPass; pass <= physical.LastPass; ++pass)
        {
            if (report.PhysicalPassOf[pass] == index)
            {
                group.append(static_cast<qint64>(report.GraphPasses[pass]) + 1);
            }
        }
        groups.append(group);
    }
    return groups;
}

QString GetTargetNamesPath(const QString& runtimePackagePath)
{
    return runtimePackagePath + QStringLiteral(".resources.json");
}

QJsonObject ReadQueryProviders(const QString& runtimePackagePath, const QString& runtimeIdentity)
{
    QFile names(GetTargetNamesPath(runtimePackagePath));
    if (runtimeIdentity.isEmpty() == true || names.open(QIODevice::ReadOnly) == false)
    {
        return {};
    }
    const QJsonObject root = QJsonDocument::fromJson(names.read(MAXIMUM_NAMES_BYTES)).object();
    if (root.value(QStringLiteral("version")).toInt() != NAMES_VERSION ||
        root.value(QStringLiteral("runtime_sha256")).toString() != runtimeIdentity)
    {
        return {};
    }
    return root.value(QStringLiteral("query_collections")).toObject();
}

QString DescribeQueryProviders(const QJsonObject& providers)
{
    const QJsonObject operations = providers.value(QStringLiteral("operations")).toObject();
    QStringList roles;
    for (const QString& role : operations.keys())
    {
        const QJsonObject operation = operations.value(role).toObject();
        QStringList members;
        for (const QJsonValueConstRef member : operation.value(QStringLiteral("providers")).toArray())
        {
            members.append(member.toString());
        }
        roles.append(
            QStringLiteral("%1 %2 (%3)")
                .arg(role, operation.value(QStringLiteral("id")).toString(), members.join(QStringLiteral(", "))));
    }
    return roles.join(QStringLiteral(" · "));
}

RenderGraphTargetCatalogue MakeTargetCatalogue(const renderer::RenderGraphPlan& plan,
                                               BorrowedView<const uint8> generationIdentity,
                                               const QByteArray& namesDocument,
                                               const QByteArray& runtimeIdentity)
{
    RenderGraphTargetCatalogue catalogue;
    catalogue.UniformValueCount = plan.Description.UniformValueCount;
    catalogue.HasUniformNames = catalogue.UniformValueCount == 0;
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        const format::Resource& resource = plan.Resources[i];
        RenderGraphTarget target;
        target.Name = QStringLiteral("Resource %1").arg(i);
        target.Resource = static_cast<uint32>(i);
        target.Backing = resource.Backing;
        target.Width = resource.Width;
        target.Height = resource.Height;
        target.Encoding = resource.Encoding;
        target.IsDepth = resource.Kind == format::Aspect::Depth;
        target.IsBuffer = resource.Kind == format::Aspect::Buffer;
        target.IsExported = resource.IsExported == 1;
        target.IsSurface = resource.IsSurface == 1;
        catalogue.Targets.append(target);
    }
    // Resolve the final writer by allocation AND aspect. Private depth shares a colour
    // backing without overwriting colour. A later write through another name does replace it.
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const format::Pass& pass = plan.Passes[index];
        if (pass.Visibility < plan.Resources.GetSize())
        {
            // Packed visibility IDs are data even though the backing is RGBA8.
            catalogue.Targets[pass.Visibility].Transfer = TextureTransfer::Unknown;
        }
        for (RenderGraphTarget& target : catalogue.Targets)
        {
            const uint32 writer = target.IsDepth == true ? pass.Depth : pass.Color;
            if (target.IsBuffer == true || writer >= plan.Resources.GetSize() ||
                plan.Resources[writer].Backing != target.Backing)
            {
                continue;
            }
            target.UnavailableReason.clear();
            if (writer != target.Resource)
            {
                target.UnavailableReason =
                    QStringLiteral("Overwritten by an aliased resource. Select the final writer.");
            }
            else if ((target.IsDepth == true ? pass.DepthStore : pass.ColorStore) == format::Store::Discard)
            {
                target.UnavailableReason =
                    QStringLiteral("Discarded by the final pass. Set Store to Store and rebuild.");
            }
            if (target.IsDepth == true)
            {
                target.Transfer = TextureTransfer::Depth;
            }
            else if (pass.ToneMappingExposure > 0 || pass.Program == format::Technique::MetalFxSpatialPerceptualUpscale)
            {
                target.Transfer = TextureTransfer::Display;
            }
            else if (format::IsImageTechnique(pass.Program) == true)
            {
                target.Transfer = pass.SourceColor < plan.Resources.GetSize()
                                      ? catalogue.Targets.at(pass.SourceColor).Transfer
                                      : TextureTransfer::Unknown;
            }
            else
            {
                target.Transfer = TextureTransfer::Linear;
            }
        }
    }
    if (namesDocument.isEmpty() == false)
    {
        RenderGraphTargetCatalogue named = catalogue;
        QString problem;
        if (ReadNames(plan, ToHex(generationIdentity), namesDocument, named, runtimeIdentity, problem) == true)
        {
            catalogue = named;
            catalogue.HasNames = true;
        }
        else
        {
            catalogue.NamesProblem = problem;
        }
    }
    if (catalogue.HasNames == true)
    {
        AddNamedUses(catalogue);
    }
    else
    {
        AddNumericUses(plan, catalogue);
    }
    for (RenderGraphTarget& target : catalogue.Targets)
    {
        if (target.UnavailableReason.isEmpty() == false)
        {
            target.Uses.append(target.UnavailableReason);
        }
        if (target.Backing != target.Resource && target.Backing < static_cast<uint32>(catalogue.Targets.size()))
        {
            target.Uses.append(
                QStringLiteral("shares the allocation of %1").arg(catalogue.Targets[target.Backing].Name));
        }
        if (target.IsSurface == true)
        {
            target.Uses.append(QStringLiteral("presentation surface"));
        }
    }
    return catalogue;
}

QStringList
ResolveCanvasTargets(const RenderGraphTargetCatalogue& catalogue, const QString& graphId, const QString& nodeId)
{
    QStringList names;
    if (catalogue.HasNames == false || nodeId.isEmpty() == true)
    {
        return names;
    }
    const QString prefix = graphId + QLatin1Char('/');
    bool isRootDocument = graphId.contains(QLatin1Char('/')) == true;
    for (const RenderGraphTarget& target : catalogue.Targets)
    {
        isRootDocument = isRootDocument || target.Name.startsWith(prefix) == true;
    }
    // A subgraph document opened on its own matches each instance by its node's last ID segment.
    const auto matches = [&](const QString& expanded) {
        return isRootDocument == true ? expanded == prefix + nodeId
                                      : expanded.endsWith(QLatin1Char('/') + nodeId) == true;
    };
    const auto isInside = [&](const QString& expanded) {
        const QString instance = prefix + nodeId + QLatin1Char('/');
        return isRootDocument == true ? expanded.startsWith(instance) == true
                                      : expanded.contains(QLatin1Char('/') + nodeId + QLatin1Char('/')) == true;
    };
    for (const RenderGraphTarget& target : catalogue.Targets)
    {
        if (target.IsBuffer == false && matches(target.Name) == true)
        {
            AppendUnique(names, target.Name);
        }
    }
    for (const RenderGraphOperation& operation : catalogue.Operations)
    {
        if (matches(operation.Id) == true || isInside(operation.Id) == true)
        {
            for (const RenderGraphAttachmentUse& use : operation.Attachments)
            {
                AppendUnique(names, use.Resource);
            }
        }
    }
    for (const QPair<QString, QString>& camera : catalogue.Cameras)
    {
        if (matches(camera.first) == true)
        {
            AppendUnique(names, camera.second);
        }
    }
    return names;
}

QVector<QString> ListPlanPasses(const RenderGraphTargetCatalogue& catalogue)
{
    // The cooked plan keeps these kinds only, in this order (render_graph_execution.runtime_operations).
    QVector<QString> passes;
    for (const RenderGraphOperation& operation : catalogue.Operations)
    {
        if (operation.Kind == QStringLiteral("Raster") || operation.Kind == QStringLiteral("RayTracing") ||
            operation.Kind == QStringLiteral("Upscale"))
        {
            passes.append(operation.Id);
        }
    }
    return passes;
}

int32 FindPlanPass(const RenderGraphTargetCatalogue& catalogue, const QString& operation)
{
    return static_cast<int32>(ListPlanPasses(catalogue).indexOf(operation));
}

QString DescribeTarget(const RenderGraphTarget& target)
{
    const QString formatName = target.IsDepth == true                                  ? QStringLiteral("Depth32Float")
                               : target.Encoding == format::ColorEncoding::Rgba16Float ? QStringLiteral("RGBA16Float")
                                                                                       : QStringLiteral("RGBA8Unorm");
    QStringList parts{QStringLiteral("%1 × %2").arg(target.Width).arg(target.Height),
                      formatName,
                      QStringLiteral("1 mip, 1 layer")};
    parts += target.Uses;
    if (target.IsExported == false && target.IsSurface == false)
    {
        parts.append(QStringLiteral("transient"));
    }
    return parts.join(QStringLiteral(" · "));
}
bool PackRenderGraphUniforms(const RenderGraphTargetCatalogue& catalogue,
                             const WorldCoverage& coverage,
                             QVector<float32>& outValues,
                             QStringList& outMissing)
{
    outMissing.clear();
    if (catalogue.UniformValueCount == 0)
    {
        outValues.clear();
        return true;
    }
    if (catalogue.HasUniformNames == false)
    {
        return false;
    }
    QVector<float32> values(static_cast<qsizetype>(catalogue.UniformValueCount), 0);
    for (const RenderGraphUniformField& field : catalogue.UniformFields)
    {
        const qsizetype index = FindWorldCoverageValue(catalogue.UniformFields, field, coverage);
        if (index < 0 || coverage.Values[index].Components.size() != static_cast<qsizetype>(field.Components))
        {
            outMissing.append(GetRenderGraphUniformName(field));
            continue;
        }
        for (uint32 component = 0; component < field.Components; ++component)
        {
            values[static_cast<qsizetype>(field.ValueOffset) + static_cast<qsizetype>(component)] =
                coverage.Values[index].Components[static_cast<qsizetype>(component)];
        }
    }
    if (outMissing.isEmpty() == false)
    {
        return false;
    }
    outValues = values;
    return true;
}

} // namespace ludus::editor
