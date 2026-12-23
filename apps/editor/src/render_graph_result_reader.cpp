#include "internal/render_graph_result_reader.h"

#include <ludus/foundation/containers/fixed_array.hpp>

#include <QJsonObject>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
constexpr usize WORD_BYTES = 4;
constexpr usize RGBA8_CHANNELS = 4;

[[nodiscard]] renderer::ReadbackElement GetElement(const QString& type) noexcept
{
    if (type == QStringLiteral("Int32"))
    {
        return renderer::ReadbackElement::Int32;
    }
    return type == QStringLiteral("UInt32") ? renderer::ReadbackElement::UInt32 : renderer::ReadbackElement::Float32;
}

[[nodiscard]] bool IsBufferPort(const QJsonObject& port)
{
    return port.value(QStringLiteral("kind")).toString() == QStringLiteral("Buffer");
}

/// Records and fields of a Buffer port.
struct RecordRange final
{
    usize Records = 0;
    usize Fields = 0;
    usize Stride = 0;
    bool IsSummed = false;
};

[[nodiscard]] RecordRange GetRecordRange(const QJsonObject& port)
{
    const QJsonObject layout = port.value(QStringLiteral("layout")).toObject();
    RecordRange range;
    range.Records = static_cast<usize>(qMax(0, port.value(QStringLiteral("count")).toInt()));
    range.Fields = static_cast<usize>(layout.value(QStringLiteral("fields")).toArray().size());
    range.Stride = static_cast<usize>(qMax(0, layout.value(QStringLiteral("stride")).toInt()));
    range.IsSummed = range.Records * range.Fields > renderer::MAX_READBACK_FIELDS;
    return range;
}

using Fields = FixedArray<renderer::ReadbackField, renderer::MAX_READBACK_FIELDS>;

/// Append the values one buffer port delivers. False when the set would exceed a callback's values.
[[nodiscard]] bool
AddBufferFields(const QJsonObject& port, uint32 source, Fields& inoutFields, QVector<float64>& inoutDivisors)
{
    const RecordRange range = GetRecordRange(port);
    const QJsonArray declared =
        port.value(QStringLiteral("layout")).toObject().value(QStringLiteral("fields")).toArray();
    const usize rows = range.IsSummed == true ? 1 : range.Records;
    for (usize record = 0; record < rows; ++record)
    {
        for (qsizetype index = 0; index < declared.size(); ++index)
        {
            const renderer::ReadbackField field =
            {
                .Source = source,
                .Element = GetElement(declared.at(index).toObject().value(QStringLiteral("type")).toString()),
                .Reduction =
                    range.IsSummed == true ? renderer::ReadbackReduction::Sum : renderer::ReadbackReduction::Value,
                .Offset = record * range.Stride + static_cast<usize>(index) * WORD_BYTES,
                .Stride = range.Stride,
                .Count = range.IsSummed == true ? static_cast<uint32>(range.Records) : 1,
            };
            if (inoutFields.TryAdd(field) == false)
            {
                return false;
            }
            inoutDivisors.append(1);
        }
    }
    return true;
}

/// Append the four channel means of an RGBA8 export.
[[nodiscard]] bool AddChannelMeans(uint32 pixels, uint32 source, Fields& inoutFields, QVector<float64>& inoutDivisors)
{
    for (usize channel = 0; channel < RGBA8_CHANNELS; ++channel)
    {
        const renderer::ReadbackField field =
        {
            .Source = source,
            .Element = renderer::ReadbackElement::Unorm8,
            .Reduction = renderer::ReadbackReduction::Sum,
            .Offset = channel,
            .Stride = RGBA8_CHANNELS,
            .Count = pixels,
        };
        if (inoutFields.TryAdd(field) == false)
        {
            return false;
        }
        inoutDivisors.append(static_cast<float64>(pixels));
    }
    return true;
}

[[nodiscard]] QString DescribeResolveFailure(renderer::ReadbackStatus status, const QString& name)
{
    if (status == renderer::ReadbackStatus::Pending)
    {
        return QStringLiteral("%1 has no completed result yet. Run again after the next frame.").arg(name);
    }
    if (status == renderer::ReadbackStatus::Unsupported)
    {
        return QStringLiteral("The live preview cannot read %1. Export RGBA8Unorm, or read a persistent Buffer.")
            .arg(name);
    }
    return QStringLiteral("%1 does not match the graph that is drawing. Build & Preview, then run again.").arg(name);
}

[[nodiscard]] QString DescribeRequestFailure(renderer::ReadbackStatus status)
{
    if (status == renderer::ReadbackStatus::Capacity)
    {
        return QStringLiteral("The transfer budget is in use. Run again, read fewer records, or export a smaller "
                              "texture.");
    }
    if (status == renderer::ReadbackStatus::Unsupported)
    {
        return QStringLiteral("This device cannot copy the requested result. Export RGBA8Unorm, or read a persistent "
                              "Buffer.");
    }
    return QStringLiteral("The copy could not be ordered. Build & Preview, then run again.");
}
} // namespace

QString DescribeRenderGraphResultPort(const QJsonObject& port)
{
    if (IsBufferPort(port) == false)
    {
        return QStringLiteral("mean red, green, blue and alpha");
    }
    const RecordRange range = GetRecordRange(port);
    return range.IsSummed == true ? QStringLiteral("sum of each field over %1 records").arg(range.Records)
           : range.Records == 1   ? QStringLiteral("each field of the first record")
                                  : QStringLiteral("each field of %1 records").arg(range.Records);
}

bool RenderGraphResultReader::Request(rhi::DeviceHandle device,
                                      const renderer::RenderGraph& graph,
                                      const RenderGraphTargetCatalogue& catalogue,
                                      const RenderGraphCompletedRender& producer,
                                      uint64 request,
                                      const QJsonArray& ports,
                                      QString& outProblem)
{
    if (mIsInitialized == false)
    {
        mIsInitialized = mReadback.Initialize(device) == renderer::ReadbackStatus::Ready;
    }
    if (mIsInitialized == false)
    {
        outProblem = QStringLiteral("The graphics device is not ready. Restore the preview, then run again.");
        return false;
    }
    FixedArray<renderer::ReadbackSource, renderer::MAX_READBACK_SOURCES> sources;
    Fields fields;
    Pending pending;
    pending.Request = request;
    pending.Producer = producer;
    for (const QJsonValueConstRef value : ports)
    {
        const QJsonObject port = value.toObject();
        const QString name = port.value(QStringLiteral("resource")).toString();
        const qsizetype index = catalogue.Find(name);
        if (index < 0)
        {
            outProblem = DescribeResolveFailure(renderer::ReadbackStatus::InvalidRequest, name);
            return false;
        }
        const RenderGraphTarget& target = catalogue.Targets.at(index);
        renderer::GraphReadbackSelection selection;
        selection.Index = target.Resource;
        bool isAdded = false;
        const uint32 source = static_cast<uint32>(sources.GetSize());
        if (IsBufferPort(port) == true)
        {
            const RecordRange range = GetRecordRange(port);
            selection.Kind = renderer::GraphReadbackKind::PersistentBuffer;
            selection.Offset = static_cast<usize>(qMax(0, port.value(QStringLiteral("offset")).toInt()));
            selection.Size = range.Records * range.Stride;
            isAdded = AddBufferFields(port, source, fields, pending.Divisors);
        }
        else
        {
            selection.Kind = renderer::GraphReadbackKind::Export;
            selection.Region = { .Width = target.Width, .Height = target.Height };
            isAdded = AddChannelMeans(target.Width * target.Height, source, fields, pending.Divisors);
        }
        renderer::ReadbackSource resolved;
        const renderer::ReadbackStatus status = renderer::ResolveGraphReadback(graph, selection, resolved);
        if (status != renderer::ReadbackStatus::Ready)
        {
            outProblem = DescribeResolveFailure(status, name);
            return false;
        }
        if (isAdded == false || sources.TryAdd(resolved) == false)
        {
            outProblem = QStringLiteral("One callback receives at most %1 values from %2 endpoints. Read fewer records "
                                        "or split the script.")
                             .arg(renderer::MAX_READBACK_FIELDS)
                             .arg(renderer::MAX_READBACK_SOURCES);
            return false;
        }
    }
    const renderer::ReadbackRequest copy =
    {
        .Identity =
        {
            .Owner = request,
            .View = 1,
            .Revision = static_cast<uint32>(producer.Revision),
            .Sample = producer.Samples,
            .Request = static_cast<uint32>(request),
        },
        .Sources = {sources.GetData(), sources.GetSize()},
        .Fields = {fields.GetData(), fields.GetSize()},
    };
    const renderer::ReadbackStatus status = mReadback.Request(copy);
    if (status != renderer::ReadbackStatus::Pending)
    {
        outProblem = DescribeRequestFailure(status);
        return false;
    }
    mPending.append(pending);
    return true;
}

void RenderGraphResultReader::Cancel(uint64 request) noexcept
{
    static_cast<void>(mReadback.Cancel(request));
    for (qsizetype index = 0; index < mPending.size(); ++index)
    {
        if (mPending.at(index).Request == request)
        {
            mPending.removeAt(index);
            return;
        }
    }
}

bool RenderGraphResultReader::Poll(RenderGraphResultValues& outValues)
{
    if (mPending.isEmpty() == true)
    {
        return false;
    }
    renderer::ReadbackResult result;
    const renderer::ReadbackStatus status = mReadback.Poll(result);
    if (status == renderer::ReadbackStatus::Pending || status == renderer::ReadbackStatus::Idle)
    {
        return false;
    }
    for (qsizetype index = 0; index < mPending.size(); ++index)
    {
        if (mPending.at(index).Request != result.Identity.Owner)
        {
            continue;
        }
        const Pending pending = mPending.takeAt(index);
        outValues = {};
        outValues.Request = pending.Request;
        outValues.Producer = pending.Producer;
        for (usize value = 0; status == renderer::ReadbackStatus::Ready && value < result.Values.GetSize(); ++value)
        {
            outValues.Values.append(result.Values[value] / pending.Divisors.at(static_cast<qsizetype>(value)));
        }
        if (status != renderer::ReadbackStatus::Ready)
        {
            outValues.Problem = QStringLiteral("The result copy failed on the graphics device. Run again; if it "
                                               "repeats, restore the preview.");
        }
        return true;
    }
    return false;
}

void RenderGraphResultReader::Reset() noexcept
{
    mReadback.Reset();
    mPending.clear();
    mIsInitialized = false;
}
} // namespace ludus::editor
