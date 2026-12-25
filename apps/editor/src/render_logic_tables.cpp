#include "internal/render_logic_tables.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>

#include <bit>
#include <cmath>

namespace ludus::editor
{
namespace callbacks = runtime::render_callbacks;
namespace variables = runtime::variables;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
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
    for (const QJsonValueConstRef item : value.toArray())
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

/// Pack an integral number of the range of Word. Empty for a fraction or another range.
template <typename Word>
[[nodiscard]] QByteArray PackInteger(float64 number)
{
    foundation::int64 whole = 0;
    if (foundation::TryIntegerCast(static_cast<foundation::int64>(number), whole) == false ||
        static_cast<float64>(whole) != number)
    {
        return {};
    }
    Word word{};
    if (foundation::TryIntegerCast(whole, word) == false)
    {
        return {};
    }
    QByteArray bytes(sizeof(Word), Qt::Uninitialized);
    callbacks::ValueWriter writer({reinterpret_cast<uint8*>(bytes.data()), sizeof(Word)});
    return writer.Transfer(word) == true ? bytes : QByteArray();
}

template <typename Number>
[[nodiscard]] QByteArray PackReal(Number number)
{
    QByteArray bytes(sizeof(Number), Qt::Uninitialized);
    callbacks::ValueWriter writer({reinterpret_cast<uint8*>(bytes.data()), sizeof(Number)});
    return writer.Transfer(number) == true ? bytes : QByteArray();
}

template <typename Word>
[[nodiscard]] bool ReadScalar(BorrowedView<const uint8> value, float64& outNumber)
{
    Word word{};
    callbacks::ValueReader reader(value);
    if (value.GetSize() != sizeof(Word) || reader.Transfer(word) == false)
    {
        return false;
    }
    outNumber = static_cast<float64>(word);
    return true;
}
} // namespace

usize GetLogicScalarBytes(callbacks::LayoutKind kind) noexcept
{
    switch (kind)
    {
        case callbacks::LayoutKind::Boolean:
        case callbacks::LayoutKind::Int8:
        case callbacks::LayoutKind::UInt8:
            return sizeof(uint8);
        case callbacks::LayoutKind::Int16:
        case callbacks::LayoutKind::UInt16:
            return sizeof(foundation::uint16);
        case callbacks::LayoutKind::Int32:
        case callbacks::LayoutKind::UInt32:
        case callbacks::LayoutKind::Float32:
            return sizeof(uint32);
        case callbacks::LayoutKind::Int64:
        case callbacks::LayoutKind::UInt64:
        case callbacks::LayoutKind::Float64:
            return sizeof(uint64);
        default:
            return 0;
    }
}

bool ReadLogicScalar(callbacks::LayoutKind kind, BorrowedView<const uint8> value, float64& outNumber)
{
    switch (kind)
    {
        case callbacks::LayoutKind::Boolean:
            return ReadScalar<bool>(value, outNumber);
        case callbacks::LayoutKind::Int8:
            return ReadScalar<foundation::int8>(value, outNumber);
        case callbacks::LayoutKind::Int16:
            return ReadScalar<foundation::int16>(value, outNumber);
        case callbacks::LayoutKind::Int32:
            return ReadScalar<int32>(value, outNumber);
        case callbacks::LayoutKind::Int64:
            return ReadScalar<foundation::int64>(value, outNumber);
        case callbacks::LayoutKind::UInt8:
            return ReadScalar<uint8>(value, outNumber);
        case callbacks::LayoutKind::UInt16:
            return ReadScalar<foundation::uint16>(value, outNumber);
        case callbacks::LayoutKind::UInt32:
            return ReadScalar<uint32>(value, outNumber);
        case callbacks::LayoutKind::UInt64:
            return ReadScalar<uint64>(value, outNumber);
        case callbacks::LayoutKind::Float32:
            return ReadScalar<float32>(value, outNumber);
        case callbacks::LayoutKind::Float64:
            return ReadScalar<float64>(value, outNumber);
        default:
            return false;
    }
}

QByteArray PackLogicScalar(callbacks::LayoutKind kind, float64 number)
{
    // Every integer up to this magnitude converts to int64 and back exactly.
    constexpr float64 MAX_EXACT_INTEGER = 9007199254740992.0;
    if (std::isfinite(number) == false)
    {
        return {};
    }
    if (kind == callbacks::LayoutKind::Float32)
    {
        const float32 narrowed = static_cast<float32>(number);
        return std::isfinite(narrowed) == true ? PackReal(narrowed) : QByteArray();
    }
    if (kind == callbacks::LayoutKind::Float64)
    {
        return PackReal(number);
    }
    if (std::abs(number) > MAX_EXACT_INTEGER)
    {
        return {};
    }
    switch (kind)
    {
        case callbacks::LayoutKind::Boolean:
            return PackReal(number != 0);
        case callbacks::LayoutKind::Int8:
            return PackInteger<foundation::int8>(number);
        case callbacks::LayoutKind::Int16:
            return PackInteger<foundation::int16>(number);
        case callbacks::LayoutKind::Int32:
            return PackInteger<int32>(number);
        case callbacks::LayoutKind::Int64:
            return PackInteger<foundation::int64>(number);
        case callbacks::LayoutKind::UInt8:
            return PackInteger<uint8>(number);
        case callbacks::LayoutKind::UInt16:
            return PackInteger<foundation::uint16>(number);
        case callbacks::LayoutKind::UInt32:
            return PackInteger<uint32>(number);
        case callbacks::LayoutKind::UInt64:
            return PackInteger<uint64>(number);
        default:
            return {};
    }
}

bool RenderLogicTables::readSlot(const QJsonObject& row)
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
    for (const QJsonValueConstRef value : row.value(QStringLiteral("nodes")).toArray())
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
    if (const QJsonArray carry = row.value(QStringLiteral("carry")).toArray(); carry.isEmpty() == false)
    {
        if (ReadNumber(carry.at(0), slot.CarryFrom) == false)
        {
            return false;
        }
        slot.ShouldResetOnMissingCarry = carry.at(1).toBool();
    }
    mSlots.append(slot);
    return true;
}

bool RenderLogicTables::readOperation(const QJsonObject& row)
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
    // Written graph inputs follow the variables, in the order of their channels.
    for (const QJsonValueConstRef value : row.value(QStringLiteral("writes")).toArray())
    {
        uint32 slot = 0;
        isValid = ReadNumber(value.toObject().value(QStringLiteral("slot")), slot) == true && isValid == true;
        mSlotReferences.append(slot);
    }
    plan.OutputCount =
        static_cast<uint32>(mSlotReferences.size()) - plan.FirstSlot - plan.InputCount - plan.PreviousCount;
    if (isValid == false || ReadTrigger(row.value(QStringLiteral("trigger")).toString(), schedule.When) == false)
    {
        return false;
    }
    mSchedule.append(schedule);
    mPlans.append(plan);
    return true;
}

bool RenderLogicTables::Read(const QJsonObject& document)
{
    if (AppendNumbers(document.value(QStringLiteral("channel_slots")), mChannelSlots) == false)
    {
        return false;
    }
    for (const QJsonValueConstRef value : document.value(QStringLiteral("slots")).toArray())
    {
        if (readSlot(value.toObject()) == false)
        {
            return false;
        }
    }
    for (const QJsonValueConstRef value : document.value(QStringLiteral("operations")).toArray())
    {
        if (readOperation(value.toObject()) == false)
        {
            return false;
        }
    }
    mDependentStart.append(0);
    for (const QJsonValueConstRef value : document.value(QStringLiteral("dependents")).toArray())
    {
        if (AppendNumbers(value, mDependents) == false)
        {
            return false;
        }
        mDependentStart.append(static_cast<uint32>(mDependents.size()));
    }
    return true;
}

callbacks::SessionPlan RenderLogicTables::GetPlan() const noexcept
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

QString RenderLogicTables::DescribeValue(int32 slot, BorrowedView<const uint8> value) const
{
    if (slot < 0 || slot >= mSlots.size() || value.GetSize() != mSlots.at(slot).Bytes)
    {
        return {};
    }
    const callbacks::SlotPlan& plan = mSlots.at(slot);
    return ValueDescriber({mNodes.constData() + plan.FirstNode, plan.NodeCount}, value).Describe();
}

bool RenderLogicTables::GetScalarKind(int32 slot, callbacks::LayoutKind& outKind) const noexcept
{
    if (slot < 0 || slot >= mSlots.size() || mSlots.at(slot).NodeCount != 1)
    {
        return false;
    }
    outKind = mNodes.at(mSlots.at(slot).FirstNode).Kind;
    return true;
}
} // namespace ludus::editor
