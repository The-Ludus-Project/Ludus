#include "internal/render_callback_generation.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

#include <bit>

namespace ludus::editor
{
namespace callbacks = runtime::render_callbacks;
namespace variables = runtime::variables;
using foundation::BorrowedView;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
constexpr qint64 MAX_MANIFEST_BYTES = qint64{4} * 1024 * 1024;
constexpr int MANIFEST_SCHEMA = 1;
constexpr int MANIFEST_FORMAT = 1;
constexpr int HEXADECIMAL = 16;
/// Elements of one collection shown before an ellipsis.
constexpr uint32 MAX_SHOWN_ELEMENTS = 8;
/// Significant digits that separate neighbouring binary32 values in practice.
constexpr int SHOWN_DIGITS = 7;
constexpr uint32 MAX_LAYOUT_DEPTH = 16;

template <typename Element>
[[nodiscard]] BorrowedView<const Element> MakeView(const QList<Element>& list) noexcept
{
    return {list.constData(), static_cast<usize>(list.size())};
}

/// Read a nonnegative integer the manifest writes. False for any other JSON value.
[[nodiscard]] bool ReadNumber(const QJsonValue& value, uint32& outNumber)
{
    const foundation::int64 number = value.toInteger(-1);
    return value.isDouble() == true && foundation::TryIntegerCast(number, outNumber) == true;
}

[[nodiscard]] bool AppendNumbers(const QJsonValue& value, QList<uint32>& inoutNumbers)
{
    if (value.isArray() == false)
    {
        return false;
    }
    for (const QJsonValue& item : value.toArray())
    {
        uint32 number = 0;
        if (ReadNumber(item, number) == false)
        {
            return false;
        }
        inoutNumbers.append(number);
    }
    return true;
}

void AppendHex(const QJsonValue& value, QList<uint8>& inoutBytes)
{
    const QByteArray bytes = QByteArray::fromHex(value.toString().toLatin1());
    for (const char byte : bytes)
    {
        inoutBytes.append(static_cast<uint8>(byte));
    }
}

[[nodiscard]] bool ReadTrigger(const QString& name, variables::Trigger& outTrigger)
{
    // In Trigger order.
    constexpr usize TRIGGER_NAME_COUNT = 6;
    static const QStringList NAMES{QStringLiteral("Activated"),
                                   QStringLiteral("InputsChanged"),
                                   QStringLiteral("HostFrame"),
                                   QStringLiteral("BeforeRender"),
                                   QStringLiteral("Completion"),
                                   QStringLiteral("RunOnce")};
    static_assert(variables::TRIGGER_COUNT == TRIGGER_NAME_COUNT);
    const qsizetype index = NAMES.indexOf(name);
    if (index < 0)
    {
        return false;
    }
    outTrigger = static_cast<variables::Trigger>(index);
    return true;
}

/// Walks one packed value beside its layout nodes. Admitted plans and values keep every read inside both views.
class ValueDescriber final
{
public:
    ValueDescriber(BorrowedView<const callbacks::LayoutNode> nodes, BorrowedView<const uint8> bytes) noexcept
        : mNodes(nodes), mBytes(bytes)
    {
    }

    [[nodiscard]] QString Describe(uint32 depth = 0)
    {
        if (mNode >= mNodes.GetSize() || depth > MAX_LAYOUT_DEPTH)
        {
            return QStringLiteral("?");
        }
        const callbacks::LayoutNode node = mNodes[mNode];
        ++mNode;
        switch (node.Kind)
        {
            case callbacks::LayoutKind::Boolean:
                return read<uint8>() != 0 ? QStringLiteral("true") : QStringLiteral("false");
            case callbacks::LayoutKind::Int8:
                return QString::number(static_cast<foundation::int8>(read<uint8>()));
            case callbacks::LayoutKind::Int16:
                return QString::number(static_cast<foundation::int16>(read<foundation::uint16>()));
            case callbacks::LayoutKind::Int32:
                return QString::number(static_cast<int32>(read<uint32>()));
            case callbacks::LayoutKind::Int64:
                return QString::number(static_cast<foundation::int64>(read<uint64>()));
            case callbacks::LayoutKind::UInt8:
                return QString::number(read<uint8>());
            case callbacks::LayoutKind::UInt16:
                return QString::number(read<foundation::uint16>());
            case callbacks::LayoutKind::UInt32:
                return QString::number(read<uint32>());
            case callbacks::LayoutKind::UInt64:
                return QString::number(read<uint64>());
            case callbacks::LayoutKind::Float32:
                return QString::number(
                    static_cast<foundation::float64>(std::bit_cast<foundation::float32>(read<uint32>())),
                    'g',
                    SHOWN_DIGITS);
            case callbacks::LayoutKind::Float64:
                return QString::number(std::bit_cast<foundation::float64>(read<uint64>()), 'g', SHOWN_DIGITS);
            case callbacks::LayoutKind::Vector:
                return QStringLiteral("(%1)").arg(describeElements(node.Count, node.Count, depth));
            case callbacks::LayoutKind::Array: {
                const uint32 count = read<uint32>();
                const QString elements = describeElements(node.Count, count, depth);
                const QString size = QStringLiteral("%1 of %2").arg(count).arg(node.Count);
                return elements.isEmpty() == true ? size : QStringLiteral("%1: %2").arg(size, elements);
            }
            case callbacks::LayoutKind::Record: {
                QStringList members;
                for (uint32 index = 0; index < node.Count; ++index)
                {
                    members.append(Describe(depth + 1));
                }
                return QStringLiteral("{%1}").arg(members.join(QStringLiteral(", ")));
            }
        }
        return QStringLiteral("?");
    }

private:
    template <typename Word>
    [[nodiscard]] Word read() noexcept
    {
        Word word{};
        if (mOffset + sizeof(Word) <= mBytes.GetSize())
        {
            static_cast<void>(foundation::TryReadLittleEndian(
                BorrowedView<const uint8>(mBytes.GetDataOrNull() + mOffset, mBytes.GetSize() - mOffset),
                word));
        }
        mOffset += sizeof(Word);
        return word;
    }

    /// Every element is stored, so all of them are visited and only the active ones are shown.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): stored elements, then active ones
    [[nodiscard]] QString describeElements(uint32 capacity, uint32 count, uint32 depth)
    {
        QStringList elements;
        const usize element = mNode;
        for (uint32 index = 0; index < capacity; ++index)
        {
            mNode = element;
            const QString text = Describe(depth + 1);
            if (index < count && index < MAX_SHOWN_ELEMENTS)
            {
                elements.append(text);
            }
        }
        if (count > MAX_SHOWN_ELEMENTS)
        {
            elements.append(QStringLiteral("…"));
        }
        return elements.join(QStringLiteral(", "));
    }

    BorrowedView<const callbacks::LayoutNode> mNodes;
    BorrowedView<const uint8> mBytes;
    usize mNode = 0;
    usize mOffset = 0;
};

[[nodiscard]] QString GetProgramPath(const QString& directory, const QString& name)
{
#if defined(Q_OS_WIN)
    return QDir(directory).filePath(name + QStringLiteral(".exe"));
#else
    return QDir(directory).filePath(name);
#endif
}
} // namespace

foundation::core::UniquePtr<RenderCallbackGeneration> RenderCallbackGeneration::Load(const QString& directory,
                                                                                     QString& outError)
{
    QFile file(QDir(directory).filePath(QStringLiteral("manifest.json")));
    if (file.open(QIODevice::ReadOnly) == false || file.size() > MAX_MANIFEST_BYTES)
    {
        outError = QStringLiteral("The built callbacks are missing. Choose Build & Apply again.");
        return {};
    }
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    if (document.value(QStringLiteral("schema")).toInt() != MANIFEST_SCHEMA ||
        document.value(QStringLiteral("format")).toInt() != MANIFEST_FORMAT)
    {
        outError = QStringLiteral("The project's SDK builds callbacks for another Editor version. Choose Project > Set "
                                  "Up Project and select this Editor's engine.");
        return {};
    }
    RenderCallbackGeneration* created = new RenderCallbackGeneration;
    foundation::core::UniquePtr<RenderCallbackGeneration> generation(created);
    generation->mDirectory = directory;
    if (generation->read(document) == false)
    {
        outError = QStringLiteral("The built callback manifest is malformed. Choose Build & Apply again.");
        return {};
    }
    return generation;
}

bool RenderCallbackGeneration::readSlot(const QJsonObject& row)
{
    callbacks::SlotPlan slot;
    bool isContractValid = false;
    slot.Contract = row.value(QStringLiteral("contract")).toString().toULongLong(&isContractValid, HEXADECIMAL);
    slot.FirstNode = static_cast<uint32>(mNodes.size());
    slot.HasDefault = row.value(QStringLiteral("has_default")).toBool();
    slot.BoundsOffset = static_cast<uint32>(mBounds.size());
    AppendHex(row.value(QStringLiteral("default")), mDefaults);
    AppendHex(row.value(QStringLiteral("bounds")), mBounds);
    slot.HasBounds = static_cast<uint32>(mBounds.size()) != slot.BoundsOffset;
    for (const QJsonValue& value : row.value(QStringLiteral("nodes")).toArray())
    {
        const QJsonArray pair = value.toArray();
        uint32 kind = 0;
        callbacks::LayoutNode node;
        if (ReadNumber(pair.at(0), kind) == false || kind > static_cast<uint32>(callbacks::LayoutKind::Record) ||
            ReadNumber(pair.at(1), node.Count) == false)
        {
            return false;
        }
        node.Kind = static_cast<callbacks::LayoutKind>(kind);
        mNodes.append(node);
    }
    slot.NodeCount = static_cast<uint32>(mNodes.size()) - slot.FirstNode;
    if (isContractValid == false || ReadNumber(row.value(QStringLiteral("offset")), slot.Offset) == false ||
        ReadNumber(row.value(QStringLiteral("bytes")), slot.Bytes) == false)
    {
        return false;
    }
    mSlots.append(slot);
    mVariables.append(
    {
        .Id = row.value(QStringLiteral("id")).toString(),
        .Owner = row.value(QStringLiteral("owner")).toString(),
        .Scope = row.value(QStringLiteral("scope")).toString(),
        .Line = row.value(QStringLiteral("line")).toInt(),
    });
    return true;
}

bool RenderCallbackGeneration::readOperation(const QJsonObject& row)
{
    static const QString INPUTS = QStringLiteral("inputs");
    static const QString PREVIOUS = QStringLiteral("previous");
    static const QString OUTPUTS = QStringLiteral("outputs");
    // Both tables keep an operation's current reads, prior reads and outputs together, as the generated registry does.
    const QJsonObject channels = row.value(QStringLiteral("channels")).toObject();
    variables::Operation schedule;
    schedule.FirstInput = static_cast<uint32>(mChannelReferences.size());
    bool isValid = AppendNumbers(channels.value(INPUTS), mChannelReferences);
    schedule.FirstPrevious = static_cast<uint32>(mChannelReferences.size());
    isValid = AppendNumbers(channels.value(PREVIOUS), mChannelReferences) == true && isValid == true;
    schedule.FirstOutput = static_cast<uint32>(mChannelReferences.size());
    isValid = AppendNumbers(channels.value(OUTPUTS), mChannelReferences) == true && isValid == true;
    schedule.InputCount = schedule.FirstPrevious - schedule.FirstInput;
    schedule.PreviousCount = schedule.FirstOutput - schedule.FirstPrevious;
    schedule.OutputCount = static_cast<uint32>(mChannelReferences.size()) - schedule.FirstOutput;

    callbacks::OperationPlan plan;
    plan.FirstSlot = static_cast<uint32>(mSlotReferences.size());
    isValid = AppendNumbers(row.value(INPUTS), mSlotReferences) == true && isValid == true;
    plan.InputCount = static_cast<uint32>(mSlotReferences.size()) - plan.FirstSlot;
    isValid = AppendNumbers(row.value(PREVIOUS), mSlotReferences) == true && isValid == true;
    plan.PreviousCount = static_cast<uint32>(mSlotReferences.size()) - plan.FirstSlot - plan.InputCount;
    isValid = AppendNumbers(row.value(OUTPUTS), mSlotReferences) == true && isValid == true;
    plan.OutputCount =
        static_cast<uint32>(mSlotReferences.size()) - plan.FirstSlot - plan.InputCount - plan.PreviousCount;
    if (isValid == false || ReadTrigger(row.value(QStringLiteral("trigger")).toString(), schedule.When) == false)
    {
        return false;
    }
    mSchedule.append(schedule);
    mPlans.append(plan);
    mOperations.append(
    {
        .Id = row.value(QStringLiteral("id")).toString(),
        .Source = row.value(QStringLiteral("source")).toString(),
        .Line = row.value(QStringLiteral("line")).toInt(1),
        .IsNative = row.value(QStringLiteral("native")).toBool(),
    });
    return true;
}

bool RenderCallbackGeneration::read(const QJsonObject& document)
{
    mDigest = document.value(QStringLiteral("digest")).toString().toLatin1();
    if (static_cast<usize>(mDigest.size()) != callbacks::DIGEST_BYTES ||
        AppendNumbers(document.value(QStringLiteral("channel_slots")), mChannelSlots) == false)
    {
        return false;
    }
    for (const QJsonValue& value : document.value(QStringLiteral("slots")).toArray())
    {
        if (readSlot(value.toObject()) == false)
        {
            return false;
        }
    }
    for (const QJsonValue& value : document.value(QStringLiteral("operations")).toArray())
    {
        if (readOperation(value.toObject()) == false)
        {
            return false;
        }
    }
    mDependentStart.append(0);
    for (const QJsonValue& value : document.value(QStringLiteral("dependents")).toArray())
    {
        if (AppendNumbers(value, mDependents) == false)
        {
            return false;
        }
        mDependentStart.append(static_cast<uint32>(mDependents.size()));
    }
    for (const QJsonValue& value : document.value(QStringLiteral("references")).toArray())
    {
        const QJsonObject row = value.toObject();
        mReferences.append(
        {
            .File = row.value(QStringLiteral("file")).toString(),
            .Line = row.value(QStringLiteral("line")).toInt(),
            .Id = row.value(QStringLiteral("id")).toString(),
            .IsOperation = row.value(QStringLiteral("kind")).toString() == QStringLiteral("operation"),
        });
    }
    return true;
}

callbacks::SessionPlan RenderCallbackGeneration::GetPlan() const noexcept
{
    callbacks::SessionPlan plan;
    plan.Schedule.Operations = MakeView(mSchedule);
    plan.Schedule.References = MakeView(mChannelReferences);
    plan.Schedule.DependentStart = MakeView(mDependentStart);
    plan.Schedule.Dependents = MakeView(mDependents);
    plan.Schedule.ChannelCount = static_cast<uint32>(mChannelSlots.size());
    plan.Slots = MakeView(mSlots);
    plan.Operations = MakeView(mPlans);
    plan.SlotReferences = MakeView(mSlotReferences);
    plan.ChannelSlots = MakeView(mChannelSlots);
    plan.Nodes = MakeView(mNodes);
    plan.Defaults = MakeView(mDefaults);
    plan.Bounds = MakeView(mBounds);
    return plan;
}

int32 RenderCallbackGeneration::FindVariable(const QString& id) const
{
    for (qsizetype index = 0; index < mVariables.size(); ++index)
    {
        if (mVariables.at(index).Id == id)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

int32 RenderCallbackGeneration::FindOperation(const QString& id) const
{
    for (qsizetype index = 0; index < mOperations.size(); ++index)
    {
        if (mOperations.at(index).Id == id)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

const RenderCallbackReference* RenderCallbackGeneration::FindReferenceOrNull(const QString& file, int32 line) const
{
    const RenderCallbackReference* bestOrNull = nullptr;
    for (const RenderCallbackReference& reference : mReferences)
    {
        if (reference.File == file && reference.Line <= line &&
            (bestOrNull == nullptr || reference.Line > bestOrNull->Line))
        {
            bestOrNull = &reference;
        }
    }
    return bestOrNull;
}

QString RenderCallbackGeneration::DescribeValue(int32 variable, BorrowedView<const uint8> value) const
{
    if (variable < 0 || variable >= mSlots.size() || value.GetSize() != mSlots.at(variable).Bytes)
    {
        return {};
    }
    const callbacks::SlotPlan& slot = mSlots.at(variable);
    return ValueDescriber({mNodes.constData() + slot.FirstNode, slot.NodeCount}, value).Describe();
}

QString RenderCallbackGeneration::GetWorkerPath() const
{
    return GetProgramPath(mDirectory, QStringLiteral("worker"));
}

QString RenderCallbackGeneration::GetReplayPath() const
{
    return GetProgramPath(mDirectory, QStringLiteral("replay"));
}
} // namespace ludus::editor
