#include "internal/render_graph_template_registry.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/profiling/profiling.hpp>

#include "internal/render_graph_availability.h"
#include "internal/render_graph_upscale_node.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>

namespace ludus::editor
{
using namespace foundation;

namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_RENDER_GRAPH_TEMPLATES, "Editor.RenderGraphTemplates");

constexpr int32 CATALOG_VERSION = 1;

// Vocabularies are built on use: parsing runs once per catalog, and namespace-scope Qt containers
// would allocate during static initialization.
QStringList GetRequirements()
{
    return {QStringLiteral("native-ray-tracing"),
            QStringLiteral("hybrid-ray-tracing"),
            QStringLiteral("compute-ray-tracing"),
            QStringLiteral("denoiser"),
            QStringLiteral("metalfx")};
}

QStringList GetEntryFields()
{
    return {QStringLiteral("kind"),
            QStringLiteral("identity"),
            QStringLiteral("algorithm"),
            QStringLiteral("label"),
            QStringLiteral("description"),
            QStringLiteral("category"),
            QStringLiteral("defaultConfiguration"),
            QStringLiteral("requirements"),
            QStringLiteral("keywords"),
            QStringLiteral("isDraft")};
}

bool ReadKind(const QString& text, RenderGraphTemplateKind& outKind)
{
    if (text == QStringLiteral("graph"))
    {
        outKind = RenderGraphTemplateKind::Graph;
        return true;
    }
    if (text == QStringLiteral("snippet"))
    {
        outKind = RenderGraphTemplateKind::Snippet;
        return true;
    }
    if (text == QStringLiteral("node"))
    {
        outKind = RenderGraphTemplateKind::Node;
        return true;
    }
    return false;
}

bool ReadText(const QJsonObject& entry, const QString& field, QString& outText)
{
    const QJsonValue value = entry.value(field);
    if (value.isString() == false || value.toString().trimmed().isEmpty() == true)
    {
        return false;
    }
    outText = value.toString();
    return true;
}

/// Validate one entry. The caller supplies the entry's position for messages.
bool ReadEntry(const QJsonObject& entry, const QString& where, RenderGraphTemplate& outTemplate, QString& outError)
{
    for (const QString& field : entry.keys())
    {
        if (GetEntryFields().contains(field) == false)
        {
            outError = QStringLiteral("%1 has an unknown field '%2'.").arg(where, field);
            return false;
        }
    }
    RenderGraphTemplate result;
    QString kind;
    if (ReadText(entry, QStringLiteral("kind"), kind) == false || ReadKind(kind, result.Kind) == false)
    {
        outError = QStringLiteral("%1 needs a kind of graph, snippet or node.").arg(where);
        return false;
    }
    const bool isNode = result.Kind == RenderGraphTemplateKind::Node;
    // Graph and snippet identities are tooling template names; node identities are authored node kinds.
    const QRegularExpression identityPattern(isNode == true ? QStringLiteral("\\A[A-Z][A-Za-z0-9]{0,62}\\z")
                                                            : QStringLiteral("\\A[a-z][a-z0-9-]{0,62}\\z"));
    if (ReadText(entry, QStringLiteral("identity"), result.Identity) == false ||
        identityPattern.match(result.Identity).hasMatch() == false)
    {
        outError = isNode == true
                       ? QStringLiteral("%1 needs an identity naming a node kind, such as ToneMap.").arg(where)
                       : QStringLiteral("%1 needs a lowercase identity of letters, digits and '-'.").arg(where);
        return false;
    }
    const QString name = QStringLiteral("%1 '%2'").arg(where, result.Identity);
    if (ReadText(entry, QStringLiteral("category"), result.Category) == false ||
        GetRenderGraphTemplateCategories(result.Kind).contains(result.Category) == false)
    {
        outError = QStringLiteral("%1 needs a category from: %2.")
                       .arg(name, GetRenderGraphTemplateCategories(result.Kind).join(QStringLiteral(", ")));
        return false;
    }
    if (entry.contains(QStringLiteral("requirements")) == true)
    {
        const QJsonValue requirements = entry.value(QStringLiteral("requirements"));
        if (requirements.isArray() == false)
        {
            outError = QStringLiteral("%1 requirements must be an array.").arg(name);
            return false;
        }
        for (const QJsonValueConstRef requirement : requirements.toArray())
        {
            const QString text = requirement.toString();
            if (GetRequirements().contains(text) == false || result.Requirements.contains(text) == true)
            {
                outError = QStringLiteral("%1 requirements must be distinct values from: %2.")
                               .arg(name, GetRequirements().join(QStringLiteral(", ")));
                return false;
            }
            result.Requirements.append(text);
        }
    }
    if (entry.contains(QStringLiteral("keywords")) == true)
    {
        const QJsonValue keywords = entry.value(QStringLiteral("keywords"));
        if (keywords.isArray() == false)
        {
            outError = QStringLiteral("%1 keywords must be an array.").arg(name);
            return false;
        }
        for (const QJsonValueConstRef keyword : keywords.toArray())
        {
            const QString text = keyword.toString();
            if (text.trimmed().isEmpty() == true || text != text.toLower() || result.Keywords.contains(text) == true)
            {
                outError = QStringLiteral("%1 keywords must be distinct, non-empty lowercase strings.").arg(name);
                return false;
            }
            result.Keywords.append(text);
        }
    }
    if (isNode == false)
    {
        if (ReadText(entry, QStringLiteral("label"), result.Label) == false ||
            ReadText(entry, QStringLiteral("description"), result.Description) == false)
        {
            outError = QStringLiteral("%1 needs a label and a description.").arg(name);
            return false;
        }
        if (entry.contains(QStringLiteral("algorithm")) == true || entry.contains(QStringLiteral("isDraft")) == true)
        {
            outError = QStringLiteral("%1: only Upscale nodes take an algorithm or isDraft.").arg(name);
            return false;
        }
        const bool isSnippet = result.Kind == RenderGraphTemplateKind::Snippet;
        const QRegularExpression configurationPattern(QStringLiteral("\\A[A-Za-z][A-Za-z0-9_-]{0,62}\\z"));
        if (isSnippet == true &&
            (ReadText(entry, QStringLiteral("defaultConfiguration"), result.DefaultConfiguration) == false ||
             configurationPattern.match(result.DefaultConfiguration).hasMatch() == false))
        {
            outError = QStringLiteral("%1 needs a defaultConfiguration beginning with a letter, followed by "
                                      "letters, digits, '_' or '-'.")
                           .arg(name);
            return false;
        }
        if (isSnippet == false && entry.contains(QStringLiteral("defaultConfiguration")) == true)
        {
            outError = QStringLiteral("%1: only snippets take a defaultConfiguration.").arg(name);
            return false;
        }
        outTemplate = Move(result);
        return true;
    }
    if (entry.contains(QStringLiteral("label")) == true ||
        entry.contains(QStringLiteral("defaultConfiguration")) == true)
    {
        outError =
            QStringLiteral("%1: nodes are labelled by their kind and take no label or defaultConfiguration.").arg(name);
        return false;
    }
    if (entry.contains(QStringLiteral("description")) == true &&
        ReadText(entry, QStringLiteral("description"), result.Description) == false)
    {
        outError = QStringLiteral("%1 description must be non-empty text.").arg(name);
        return false;
    }
    const bool isUpscale = result.Identity == QStringLiteral("Upscale");
    if (isUpscale == false)
    {
        if (entry.contains(QStringLiteral("algorithm")) == true || entry.contains(QStringLiteral("isDraft")) == true)
        {
            outError = QStringLiteral("%1: only Upscale nodes take an algorithm or isDraft.").arg(name);
            return false;
        }
        result.Label = result.Identity;
        outTemplate = Move(result);
        return true;
    }
    if (ReadText(entry, QStringLiteral("algorithm"), result.Algorithm) == false ||
        GetUpscaleAlgorithms().contains(result.Algorithm) == false)
    {
        outError = QStringLiteral("%1 needs an algorithm from: %2.")
                       .arg(name, GetUpscaleAlgorithms().join(QStringLiteral(", ")));
        return false;
    }
    if (entry.contains(QStringLiteral("isDraft")) == true)
    {
        if (entry.value(QStringLiteral("isDraft")).isBool() == false)
        {
            outError = QStringLiteral("%1 isDraft must be true or false.").arg(name);
            return false;
        }
        result.IsDraft = entry.value(QStringLiteral("isDraft")).toBool();
    }
    result.Label = (result.IsDraft == true ? QStringLiteral("Upscale — %1 (draft)") : QStringLiteral("Upscale — %1"))
                       .arg(GetUpscaleLabel(result.Algorithm));
    outTemplate = Move(result);
    return true;
}
} // namespace

QStringList GetRenderGraphTemplateCategories(RenderGraphTemplateKind kind)
{
    if (kind == RenderGraphTemplateKind::Graph)
    {
        return {QStringLiteral("raster"), QStringLiteral("ray-traced"), QStringLiteral("hybrid")};
    }
    return {QStringLiteral("scene"),
            QStringLiteral("resources"),
            QStringLiteral("passes"),
            QStringLiteral("visibility"),
            QStringLiteral("lighting"),
            QStringLiteral("simulation"),
            QStringLiteral("post-processing"),
            QStringLiteral("upscaling"),
            QStringLiteral("output"),
            QStringLiteral("structure")};
}

QString GetRenderGraphTemplateCategoryLabel(const QString& category)
{
    const QStringList categories{QStringLiteral("raster"),
                                 QStringLiteral("ray-traced"),
                                 QStringLiteral("hybrid"),
                                 QStringLiteral("scene"),
                                 QStringLiteral("resources"),
                                 QStringLiteral("passes"),
                                 QStringLiteral("visibility"),
                                 QStringLiteral("lighting"),
                                 QStringLiteral("simulation"),
                                 QStringLiteral("post-processing"),
                                 QStringLiteral("upscaling"),
                                 QStringLiteral("output"),
                                 QStringLiteral("structure")};
    const QStringList labels{QStringLiteral("Raster"),
                             QStringLiteral("Ray traced"),
                             QStringLiteral("Hybrid"),
                             QStringLiteral("Scene & view"),
                             QStringLiteral("Resources"),
                             QStringLiteral("Passes"),
                             QStringLiteral("Visibility"),
                             QStringLiteral("Lighting"),
                             QStringLiteral("Simulation"),
                             QStringLiteral("Post-processing"),
                             QStringLiteral("Upscaling"),
                             QStringLiteral("Output"),
                             QStringLiteral("Structure")};
    const qsizetype index = categories.indexOf(category);
    return index < 0 ? QString{} : labels.at(index);
}

QString GetRenderGraphTemplateRequirementLabel(const QString& requirement)
{
    if (requirement == QStringLiteral("hybrid-ray-tracing"))
    {
        return QStringLiteral("Direct3D 12 compute or native ray queries");
    }
    if (requirement == QStringLiteral("native-ray-tracing"))
    {
        return QStringLiteral("Native ray tracing");
    }
    if (requirement == QStringLiteral("compute-ray-tracing"))
    {
        return QStringLiteral("Metal or Vulkan compute");
    }
    if (requirement == QStringLiteral("denoiser"))
    {
        return QStringLiteral("OIDN denoiser");
    }
    if (requirement == QStringLiteral("metalfx"))
    {
        return QStringLiteral("MetalFX");
    }
    return {};
}

QHash<QString, QString> GetUnavailableTemplateRequirements(const RenderGraphDeviceProfile& profile,
                                                           const QString& denoiserWarning)
{
    QHash<QString, QString> messages;
    if (denoiserWarning.isEmpty() == false)
    {
        messages.insert(QStringLiteral("denoiser"), denoiserWarning);
    }
    if (profile.Kind == RenderGraphDeviceKind::Unknown)
    {
        return messages;
    }
    if (profile.HasNativeRayQueries == false)
    {
        messages.insert(
            QStringLiteral("native-ray-tracing"),
            QStringLiteral("Native ray queries are unavailable here. Preview on a GPU with hardware ray tracing."));
    }
    // The browser profile is known before the adapter and its compute limits are available.
    if (profile.HasCompute == false &&
        (profile.Kind != RenderGraphDeviceKind::Browser || profile.DeviceName.isEmpty() == false))
    {
        messages.insert(
            QStringLiteral("compute-ray-tracing"),
            QStringLiteral(
                "GPU compute with storage buffers is unavailable here. Preview on a GPU with compute support."));
    }
    return messages;
}

QString GetTemplateRequirementWarning(const RenderGraphTemplate& entry, const QHash<QString, QString>& messages)
{
    for (const QString& requirement : entry.Requirements)
    {
        const QString message = messages.value(requirement);
        if (message.isEmpty() == false)
        {
            return message;
        }
    }
    return {};
}

bool RenderGraphTemplateRegistry::Parse(const QByteArray& source,
                                        RenderGraphTemplateRegistry& outRegistry,
                                        QString& outError)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(source, &parseError);
    if (parseError.error != QJsonParseError::NoError || document.isObject() == false)
    {
        outError = QStringLiteral("The template catalog is not a JSON object: %1.").arg(parseError.errorString());
        return false;
    }
    const QJsonObject root = document.object();
    for (const QString& field : root.keys())
    {
        if (field != QStringLiteral("version") && field != QStringLiteral("templates"))
        {
            outError = QStringLiteral("The template catalog has an unknown field '%1'.").arg(field);
            return false;
        }
    }
    if (root.value(QStringLiteral("version")).isDouble() == false ||
        root.value(QStringLiteral("version")).toDouble() != static_cast<float64>(CATALOG_VERSION))
    {
        outError = QStringLiteral("The template catalog must declare version %1.").arg(CATALOG_VERSION);
        return false;
    }
    if (root.value(QStringLiteral("templates")).isArray() == false)
    {
        outError = QStringLiteral("The template catalog needs a templates array.");
        return false;
    }
    RenderGraphTemplateRegistry result;
    const QJsonArray entries = root.value(QStringLiteral("templates")).toArray();
    for (qsizetype i = 0; i < entries.size(); ++i)
    {
        const QString where = QStringLiteral("Template %1").arg(i + 1);
        if (entries.at(i).isObject() == false)
        {
            outError = QStringLiteral("%1 must be an object.").arg(where);
            return false;
        }
        RenderGraphTemplate entry;
        if (ReadEntry(entries.at(i).toObject(), where, entry, outError) == false)
        {
            return false;
        }
        for (const RenderGraphTemplate& existing : result.mTemplates)
        {
            const bool isSameEntry = existing.Kind == entry.Kind && existing.Identity == entry.Identity &&
                                     existing.Algorithm == entry.Algorithm;
            const bool isSameConfiguration = entry.Kind == RenderGraphTemplateKind::Snippet &&
                                             existing.Kind == RenderGraphTemplateKind::Snippet &&
                                             existing.DefaultConfiguration == entry.DefaultConfiguration;
            if (isSameEntry == true || isSameConfiguration == true)
            {
                outError = QStringLiteral("%1 '%2' repeats an earlier entry.").arg(where, entry.Identity);
                return false;
            }
        }
        result.mTemplates.append(entry);
    }
    outRegistry = Move(result);
    outError.clear();
    return true;
}

const RenderGraphTemplateRegistry& RenderGraphTemplateRegistry::GetBuiltIn()
{
    static const RenderGraphTemplateRegistry BUILT_IN_REGISTRY = []() {
        // Thanks to Wimmer et al., Initialize Once, Start Fast: Application Initialization at Build Time
        // (OOPSLA 2019, section 1, https://doi.org/10.1145/3360610). Measure the one-time, build-known
        // work before considering generation of a catalog. Qt still reads and validates the resource here.
        LUDUS_PROFILE_SCOPE(EditorBuiltInRenderGraphCatalog);
        RenderGraphTemplateRegistry loaded;
        QFile file(QStringLiteral(":/render-graph/render_graph_templates.json"));
        QString error;
        if (file.open(QIODevice::ReadOnly) == false || Parse(file.readAll(), loaded, error) == false)
        {
            LUDUS_LOG_TEXT(LOG_RENDER_GRAPH_TEMPLATES,
                           Error,
                           "the built-in render graph template catalog is missing or invalid; no templates offered");
        }
        return loaded;
    }();
    return BUILT_IN_REGISTRY;
}

QVector<RenderGraphTemplate> RenderGraphTemplateRegistry::GetTemplates(RenderGraphTemplateKind kind) const
{
    QVector<RenderGraphTemplate> result;
    for (const RenderGraphTemplate& entry : mTemplates)
    {
        if (entry.Kind == kind)
        {
            result.append(entry);
        }
    }
    return result;
}

bool RenderGraphTemplateRegistry::HasTemplate(RenderGraphTemplateKind kind, const QString& identity) const
{
    for (const RenderGraphTemplate& entry : mTemplates)
    {
        if (entry.Kind == kind && entry.Identity == identity)
        {
            return true;
        }
    }
    return false;
}

bool RenderGraphTemplateRegistry::IsEmpty() const noexcept
{
    return mTemplates.isEmpty();
}
} // namespace ludus::editor
