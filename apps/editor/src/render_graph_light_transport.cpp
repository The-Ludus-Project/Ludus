#include "internal/render_graph_light_transport.h"

#include "internal/render_graph_document.h"

#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
const QString LIGHT_TRANSPORT_FIELD = QStringLiteral("light_transport");
const QString RGB_FIELD = QStringLiteral("rgb");
const QString WAVE_FIELD = QStringLiteral("wave");
} // namespace

RenderGraphLightTransport AssignRenderGraphLightTransport(const RenderGraphLightTransport& current,
                                                          RenderGraphLightTransportMode mode,
                                                          const QString& configuration)
{
    if (configuration.isEmpty() == true)
    {
        return {};
    }
    RenderGraphLightTransport result = current;
    QString& assigned = mode == RenderGraphLightTransportMode::Rgb ? result.Rgb : result.Wave;
    QString& other = mode == RenderGraphLightTransportMode::Rgb ? result.Wave : result.Rgb;
    if (other == configuration)
    {
        other = assigned;
    }
    assigned = configuration;
    return result;
}

RenderGraphLightTransport ReadRenderGraphLightTransport(const QJsonObject& graph)
{
    const QJsonObject transport = graph.value(LIGHT_TRANSPORT_FIELD).toObject();
    return
    {
        .Rgb = transport.value(RGB_FIELD).toString(),
        .Wave = transport.value(WAVE_FIELD).toString(),
    };
}

QStringList ListRenderGraphConfigurations(const QJsonObject& graph)
{
    QStringList identities;
    for (const QJsonValueConstRef value : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonValue identity = value.toObject().value(QStringLiteral("id"));
        if (identity.isString() == true)
        {
            identities.append(identity.toString());
        }
    }
    return identities;
}

bool IsRenderGraphLightTransportUsable(const RenderGraphLightTransport& transport, const QStringList& configurations)
{
    return transport.IsComplete() == true && transport.Rgb != transport.Wave &&
           configurations.contains(transport.Rgb) == true && configurations.contains(transport.Wave) == true;
}

RenderGraphDocumentStatus RenderGraphDocument::SetLightTransport(const QString& file,
                                                                 const RenderGraphLightTransport& transport,
                                                                 QString& outError)
{
    QJsonObject graph;
    if (GetGraph(file, graph) == false)
    {
        outError = QStringLiteral("Open a render graph file before choosing its render modes.");
        return RenderGraphDocumentStatus::NotFound;
    }
    if (transport.IsEmpty() == false)
    {
        const QStringList configurations = ListRenderGraphConfigurations(graph);
        if (transport.IsComplete() == false)
        {
            outError = QStringLiteral("Choose both an RGB and a Wave configuration, or clear both. The World "
                                      "viewport offers Render mode only when both are set.");
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        if (transport.Rgb == transport.Wave)
        {
            outError = QStringLiteral("RGB and Wave both use %1. Choose a different configuration for one of them.")
                           .arg(transport.Rgb);
            return RenderGraphDocumentStatus::InvalidEdit;
        }
        for (const QString& name : {transport.Rgb, transport.Wave})
        {
            if (configurations.contains(name) == false)
            {
                outError = QStringLiteral("%1 has no configuration named %2. Choose one of: %3.")
                               .arg(file, name, configurations.join(QStringLiteral(", ")));
                return RenderGraphDocumentStatus::InvalidEdit;
            }
        }
    }
    const bool hasDeclaration = graph.contains(LIGHT_TRANSPORT_FIELD);
    if ((transport.IsEmpty() == true && hasDeclaration == false) ||
        (hasDeclaration == true && graph.value(LIGHT_TRANSPORT_FIELD).toObject() ==
                                       QJsonObject{{RGB_FIELD, transport.Rgb}, {WAVE_FIELD, transport.Wave}}))
    {
        outError.clear();
        return RenderGraphDocumentStatus::Ok;
    }
    if (transport.IsEmpty() == true)
    {
        graph.remove(LIGHT_TRANSPORT_FIELD);
    }
    else
    {
        graph.insert(LIGHT_TRANSPORT_FIELD, QJsonObject{{RGB_FIELD, transport.Rgb}, {WAVE_FIELD, transport.Wave}});
    }
    RenderGraphSnapshot candidate = mDraft;
    candidate.Files.insert(file, EncodeCanonicalJson(graph));
    const RenderGraphDocumentStatus status =
        commit(candidate, transport.IsEmpty() == true ? "Clear Render Modes" : "Set Render Modes", false);
    if (status == RenderGraphDocumentStatus::Ok)
    {
        mLastMove.clear();
        outError.clear();
    }
    else
    {
        outError = DescribePackageCapacity();
    }
    return status;
}
} // namespace ludus::editor
