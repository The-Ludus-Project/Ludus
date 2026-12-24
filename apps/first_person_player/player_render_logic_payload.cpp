#include "player_render_logic_payload.h"

#include <ludus/foundation/base/byte_order.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace callbacks = runtime::render_callbacks;
namespace variables = runtime::variables;
namespace
{
constexpr std::string_view MAGIC = "LURLOGIC";
constexpr uint32 VERSION = 1;
// The cook's limits. Counts are checked before anything is allocated from them.
constexpr uint32 MAX_NODES = 2 * callbacks::MAX_VALUE_BYTES;
constexpr uint32 MAX_WRITES = 64;
constexpr uint32 MAX_READS = variables::MAX_OPERATIONS * 4;
constexpr uint32 MAX_FIELDS = variables::MAX_OPERATIONS * 32;
constexpr uint32 MAX_SCOPES = 16;
constexpr uint32 PROJECT_SCOPE = 0;

/// Bounded little-endian reader. One failed read fails every later one.
class Reader final
{
public:
    explicit Reader(BorrowedView<const uint8> bytes) noexcept : mBytes(bytes) {}

    [[nodiscard]] uint32 ReadWord() noexcept
    {
        uint32 value = 0;
        readInteger(value);
        return value;
    }

    [[nodiscard]] uint64 ReadLongWord() noexcept
    {
        uint64 value = 0;
        readInteger(value);
        return value;
    }

    /// A word that must be below limit, such as an enumerator.
    [[nodiscard]] uint32 ReadBelow(uint32 limit) noexcept
    {
        const uint32 value = ReadWord();
        if (value >= limit)
        {
            mHasFailed = true;
            return 0;
        }
        return value;
    }

    [[nodiscard]] bool ReadFlag() noexcept
    {
        return ReadBelow(2) == 1;
    }

    [[nodiscard]] BorrowedView<const uint8> ReadBytes(usize count) noexcept
    {
        if (mHasFailed == true || mBytes.GetSize() - mOffset < count)
        {
            mHasFailed = true;
            return {};
        }
        const BorrowedView<const uint8> result{mBytes.GetDataOrNull() + mOffset, count};
        mOffset += count;
        return result;
    }

    void ReadDigest(RenderLogicDigest& outDigest) noexcept
    {
        const BorrowedView<const uint8> bytes = ReadBytes(outDigest.GetSize());
        for (usize i = 0; i < bytes.GetSize(); ++i)
        {
            outDigest[i] = bytes[i];
        }
    }

    [[nodiscard]] bool ReadWords(Array<uint32>& outWords, uint32 count) noexcept
    {
        if (outWords.TryResize(count) == false)
        {
            return false;
        }
        for (uint32& word : outWords)
        {
            word = ReadWord();
        }
        return true;
    }

    [[nodiscard]] bool HasFailed() const noexcept
    {
        return mHasFailed;
    }

    [[nodiscard]] bool IsComplete() const noexcept
    {
        return mHasFailed == false && mOffset == mBytes.GetSize();
    }

private:
    template <typename Integer>
    void readInteger(Integer& outValue) noexcept
    {
        const BorrowedView<const uint8> bytes = ReadBytes(sizeof(Integer));
        if (TryReadLittleEndian(bytes, outValue) == false)
        {
            mHasFailed = true;
        }
    }

    BorrowedView<const uint8> mBytes;
    usize mOffset = 0;
    bool mHasFailed = false;
};

/// A row of another table, checked once that table's size is known.
struct Span final
{
    uint32 First = 0;
    uint32 Count = 0;

    [[nodiscard]] bool IsInside(usize size) const noexcept
    {
        return uint64{First} + Count <= size;
    }
};

/// Table references of one operation, resolved after every table was read.
struct OperationSpans final
{
    Span Program;
    Span Writes;
    Span Reads;
    Span Fields;
    Span Id;
    Span Source;
};

[[nodiscard]] Span ReadSpan(Reader& inoutReader) noexcept
{
    Span span;
    span.First = inoutReader.ReadWord();
    span.Count = inoutReader.ReadWord();
    return span;
}

template <typename Element>
[[nodiscard]] BorrowedView<const Element> GetRange(const Array<Element>& table, Span span) noexcept
{
    return {table.GetData() + span.First, span.Count};
}

[[nodiscard]] std::string_view GetText(BorrowedView<const uint8> strings, Span span) noexcept
{
    return span.Count == 0
               ? std::string_view{}
               : std::string_view{reinterpret_cast<const char*>(strings.GetDataOrNull() + span.First), span.Count};
}

struct Counts final
{
    uint32 Slots = 0;
    uint32 Nodes = 0;
    uint32 Defaults = 0;
    uint32 Bounds = 0;
    uint32 Channels = 0;
    uint32 References = 0;
    uint32 Dependents = 0;
    uint32 SlotReferences = 0;
    uint32 Operations = 0;
    uint32 Writes = 0;
    uint32 Reads = 0;
    uint32 Fields = 0;
    uint32 Strings = 0;
    uint32 Bytecode = 0;

    [[nodiscard]] bool IsAdmitted() const noexcept
    {
        return Slots <= callbacks::MAX_SLOTS && Nodes <= MAX_NODES && Defaults <= callbacks::MAX_VALUE_BYTES &&
               Bounds <= 2 * callbacks::MAX_VALUE_BYTES && Channels != 0 && Channels <= variables::MAX_CHANNELS &&
               References <= variables::MAX_REFERENCES && Dependents <= variables::MAX_REFERENCES &&
               SlotReferences <= variables::MAX_REFERENCES && Operations != 0 &&
               Operations <= variables::MAX_OPERATIONS && Writes <= MAX_WRITES && Reads <= MAX_READS &&
               Fields <= MAX_FIELDS && Strings <= MAX_RENDER_LOGIC_BYTES && Bytecode <= MAX_RENDER_LOGIC_BYTES;
    }
};
} // namespace

std::string_view DescribeRenderLogicStatus(RenderLogicStatus status) noexcept
{
    switch (status)
    {
        case RenderLogicStatus::Ready:
            return "Ready";
        case RenderLogicStatus::Damaged:
            return "Damaged";
        case RenderLogicStatus::UnsupportedVersion:
            return "UnsupportedVersion";
        case RenderLogicStatus::Stale:
            return "Stale";
        case RenderLogicStatus::MissingProvider:
            return "MissingProvider";
        case RenderLogicStatus::StaleProvider:
            return "StaleProvider";
        case RenderLogicStatus::Capacity:
            return "Capacity";
        case RenderLogicStatus::Failed:
            return "Failed";
    }
    return "Unknown";
}

RenderLogicStatus RenderLogicPayload::Decode(Array<uint8>&& bytes) noexcept
{
    *this = RenderLogicPayload{};
    mBytes = Move(bytes);
    const RenderLogicStatus status = decode();
    if (status != RenderLogicStatus::Ready)
    {
        *this = RenderLogicPayload{};
    }
    return status;
}

RenderLogicStatus RenderLogicPayload::decode() noexcept
{
    Reader reader({mBytes.GetData(), mBytes.GetSize()});
    const BorrowedView<const uint8> magic = reader.ReadBytes(MAGIC.size());
    const uint32 version = reader.ReadWord();
    if (reader.HasFailed() == true ||
        std::string_view{reinterpret_cast<const char*>(magic.GetDataOrNull()), magic.GetSize()} != MAGIC ||
        version != VERSION)
    {
        return RenderLogicStatus::UnsupportedVersion;
    }
    mIsShipping = reader.ReadFlag();
    RenderLogicDigest plan;
    reader.ReadDigest(plan);
    reader.ReadDigest(mRegistry);
    reader.ReadDigest(mArtifact);
    reader.ReadDigest(mScriptProfile);
    const Counts counts =
    {
        .Slots = reader.ReadWord(),
        .Nodes = reader.ReadWord(),
        .Defaults = reader.ReadWord(),
        .Bounds = reader.ReadWord(),
        .Channels = reader.ReadWord(),
        .References = reader.ReadWord(),
        .Dependents = reader.ReadWord(),
        .SlotReferences = reader.ReadWord(),
        .Operations = reader.ReadWord(),
        .Writes = reader.ReadWord(),
        .Reads = reader.ReadWord(),
        .Fields = reader.ReadWord(),
        .Strings = reader.ReadWord(),
        .Bytecode = reader.ReadWord(),
    };
    if (reader.HasFailed() == true || counts.IsAdmitted() == false)
    {
        return RenderLogicStatus::Damaged;
    }
    StaticArray<Span, callbacks::MAX_SLOTS> names{};
    StaticArray<OperationSpans, variables::MAX_OPERATIONS> spans{};
    if (mSlots.TryResize(counts.Slots) == false || mSlotNames.TryResize(counts.Slots) == false ||
        mNodes.TryResize(counts.Nodes) == false || mChannelSlots.TryResize(counts.Channels) == false ||
        mChangeMasks.TryResize(counts.Channels) == false || mSchedule.TryResize(counts.Operations) == false ||
        mOperationPlans.TryResize(counts.Operations) == false || mOperations.TryResize(counts.Operations) == false ||
        mWrites.TryResize(counts.Writes) == false || mReads.TryResize(counts.Reads) == false ||
        mFields.TryResize(counts.Fields) == false)
    {
        return RenderLogicStatus::Capacity;
    }
    for (uint32 i = 0; i < counts.Slots; ++i)
    {
        callbacks::SlotPlan& slot = mSlots[i];
        slot.Contract = reader.ReadLongWord();
        slot.Offset = reader.ReadWord();
        slot.Bytes = reader.ReadWord();
        slot.FirstNode = reader.ReadWord();
        slot.NodeCount = reader.ReadWord();
        slot.HasDefault = reader.ReadFlag();
        slot.HasBounds = reader.ReadFlag();
        slot.BoundsOffset = reader.ReadWord();
        if (reader.ReadBelow(MAX_SCOPES) == PROJECT_SCOPE)
        {
            mProjectSlots |= uint64{1} << i;
        }
        slot.CarryFrom = reader.ReadWord();
        slot.ShouldResetOnMissingCarry = reader.ReadFlag();
        names[i] = ReadSpan(reader);
    }
    for (callbacks::LayoutNode& node : mNodes)
    {
        node.Kind = static_cast<callbacks::LayoutKind>(reader.ReadBelow(callbacks::LAYOUT_KIND_COUNT));
        node.Count = reader.ReadWord();
    }
    for (uint32 i = 0; i < counts.Channels; ++i)
    {
        mChannelSlots[i] = reader.ReadWord();
        mChangeMasks[i] = reader.ReadWord();
    }
    if (reader.ReadWords(mReferences, counts.References) == false ||
        reader.ReadWords(mDependentStart, counts.Channels + 1) == false ||
        reader.ReadWords(mDependents, counts.Dependents) == false ||
        reader.ReadWords(mSlotReferences, counts.SlotReferences) == false)
    {
        return RenderLogicStatus::Capacity;
    }
    for (uint32 i = 0; i < counts.Operations; ++i)
    {
        variables::Operation& schedule = mSchedule[i];
        schedule.When = static_cast<variables::Trigger>(reader.ReadBelow(variables::TRIGGER_COUNT));
        schedule.FirstInput = reader.ReadWord();
        schedule.InputCount = reader.ReadWord();
        schedule.FirstPrevious = reader.ReadWord();
        schedule.PreviousCount = reader.ReadWord();
        schedule.FirstOutput = reader.ReadWord();
        schedule.OutputCount = reader.ReadWord();
        callbacks::OperationPlan& operationPlan = mOperationPlans[i];
        operationPlan.FirstSlot = reader.ReadWord();
        operationPlan.InputCount = reader.ReadWord();
        operationPlan.PreviousCount = reader.ReadWord();
        operationPlan.OutputCount = reader.ReadWord();
        RenderLogicOperation& operation = mOperations[i];
        constexpr uint32 PROVIDER_COUNT = static_cast<uint32>(RenderLogicProvider::Native) + 1;
        constexpr uint32 CADENCE_COUNT = static_cast<uint32>(RenderLogicCadence::OnDemand) + 1;
        operation.Provider = static_cast<RenderLogicProvider>(reader.ReadBelow(PROVIDER_COUNT));
        operation.IsDevelopment = reader.ReadFlag();
        operation.Cadence = static_cast<RenderLogicCadence>(reader.ReadBelow(CADENCE_COUNT));
        operation.Interval = reader.ReadWord();
        spans[i].Program = ReadSpan(reader);
        spans[i].Writes = ReadSpan(reader);
        spans[i].Reads = ReadSpan(reader);
        spans[i].Fields = ReadSpan(reader);
        spans[i].Id = ReadSpan(reader);
        spans[i].Source = ReadSpan(reader);
        const bool isCompletion = schedule.When == variables::Trigger::Completion;
        const bool isScript = operation.Provider == RenderLogicProvider::Luau;
        if (operation.Interval == 0 || isCompletion == (operation.Cadence == RenderLogicCadence::Phase) ||
            isScript == (spans[i].Program.Count == 0) || (mIsShipping == true && operation.IsDevelopment == true) ||
            (isCompletion == false && spans[i].Reads.Count != 0))
        {
            return RenderLogicStatus::Damaged;
        }
    }
    for (RenderLogicWrite& write : mWrites)
    {
        write.Slot = reader.ReadBelow(counts.Slots);
        write.Pass = reader.ReadWord();
        write.Input = static_cast<RenderLogicInput>(reader.ReadBelow(2));
    }
    for (RenderLogicRead& read : mReads)
    {
        read.Source = static_cast<RenderLogicSource>(reader.ReadBelow(2));
        read.Resource = reader.ReadWord();
        read.Offset = reader.ReadWord();
        read.Size = reader.ReadWord();
        read.Width = reader.ReadWord();
        read.Height = reader.ReadWord();
    }
    for (RenderLogicField& field : mFields)
    {
        constexpr uint32 ELEMENT_COUNT = static_cast<uint32>(RenderLogicElement::Unorm8) + 1;
        field.Source = reader.ReadWord();
        field.Element = static_cast<RenderLogicElement>(reader.ReadBelow(ELEMENT_COUNT));
        field.IsSum = reader.ReadFlag();
        field.Offset = reader.ReadWord();
        field.Stride = reader.ReadWord();
        field.Count = reader.ReadWord();
        field.Divisor = reader.ReadWord();
        if (field.Count == 0 || field.Divisor == 0)
        {
            return RenderLogicStatus::Damaged;
        }
    }
    mDefaults = reader.ReadBytes(counts.Defaults);
    mBounds = reader.ReadBytes(counts.Bounds);
    const BorrowedView<const uint8> strings = reader.ReadBytes(counts.Strings);
    const BorrowedView<const uint8> bytecode = reader.ReadBytes(counts.Bytecode);
    if (reader.IsComplete() == false)
    {
        return RenderLogicStatus::Damaged;
    }
    for (uint32 i = 0; i < counts.Slots; ++i)
    {
        if (names[i].IsInside(strings.GetSize()) == false)
        {
            return RenderLogicStatus::Damaged;
        }
        mSlotNames[i] = GetText(strings, names[i]);
    }
    for (const RenderLogicWrite& write : mWrites)
    {
        const callbacks::SlotPlan& slot = mSlots[write.Slot];
        const callbacks::LayoutKind expected =
            write.Input == RenderLogicInput::Exposure ? callbacks::LayoutKind::Float32 : callbacks::LayoutKind::UInt32;
        if (slot.NodeCount != 1 || slot.FirstNode >= counts.Nodes || mNodes[slot.FirstNode].Kind != expected ||
            slot.HasDefault == false || slot.HasBounds == false)
        {
            return RenderLogicStatus::Damaged;
        }
    }
    for (uint32 i = 0; i < counts.Operations; ++i)
    {
        const OperationSpans& span = spans[i];
        if (span.Program.IsInside(bytecode.GetSize()) == false || span.Writes.IsInside(counts.Writes) == false ||
            span.Reads.IsInside(counts.Reads) == false || span.Fields.IsInside(counts.Fields) == false ||
            span.Id.IsInside(strings.GetSize()) == false || span.Source.IsInside(strings.GetSize()) == false ||
            span.Writes.Count > mOperationPlans[i].OutputCount || (span.Reads.Count == 0) != (span.Fields.Count == 0))
        {
            return RenderLogicStatus::Damaged;
        }
        RenderLogicOperation& operation = mOperations[i];
        operation.Id = GetText(strings, span.Id);
        operation.Source = GetText(strings, span.Source);
        operation.Bytecode = {bytecode.GetDataOrNull() + span.Program.First, span.Program.Count};
        operation.Writes = GetRange(mWrites, span.Writes);
        operation.Reads = GetRange(mReads, span.Reads);
        operation.Fields = GetRange(mFields, span.Fields);
        for (const RenderLogicField& field : operation.Fields)
        {
            if (field.Source >= operation.Reads.GetSize())
            {
                return RenderLogicStatus::Damaged;
            }
        }
    }
    return RenderLogicStatus::Ready;
}

callbacks::SessionPlan RenderLogicPayload::GetPlan() const noexcept
{
    return
    {
        .Schedule =
        {
            .Operations = {mSchedule.GetData(), mSchedule.GetSize()},
            .References = {mReferences.GetData(), mReferences.GetSize()},
            .DependentStart = {mDependentStart.GetData(), mDependentStart.GetSize()},
            .Dependents = {mDependents.GetData(), mDependents.GetSize()},
            .ChannelCount = static_cast<uint32>(mChannelSlots.GetSize()),
        },
        .Slots = {mSlots.GetData(), mSlots.GetSize()},
        .Operations = {mOperationPlans.GetData(), mOperationPlans.GetSize()},
        .SlotReferences = {mSlotReferences.GetData(), mSlotReferences.GetSize()},
        .ChannelSlots = {mChannelSlots.GetData(), mChannelSlots.GetSize()},
        .Nodes = {mNodes.GetData(), mNodes.GetSize()},
        .Defaults = mDefaults,
        .Bounds = mBounds,
    };
}

BorrowedView<const RenderLogicOperation> RenderLogicPayload::GetOperations() const noexcept
{
    return {mOperations.GetData(), mOperations.GetSize()};
}

BorrowedView<const RenderLogicWrite> RenderLogicPayload::GetWrites() const noexcept
{
    return {mWrites.GetData(), mWrites.GetSize()};
}

BorrowedView<const uint32> RenderLogicPayload::GetChangeMasks() const noexcept
{
    return {mChangeMasks.GetData(), mChangeMasks.GetSize()};
}

uint64 RenderLogicPayload::GetProjectSlots() const noexcept
{
    return mProjectSlots;
}

std::string_view RenderLogicPayload::GetSlotName(uint32 slot) const noexcept
{
    return slot < mSlotNames.GetSize() ? mSlotNames[slot] : std::string_view{};
}

bool RenderLogicPayload::IsShipping() const noexcept
{
    return mIsShipping;
}

const RenderLogicDigest& RenderLogicPayload::GetArtifact() const noexcept
{
    return mArtifact;
}

const RenderLogicDigest& RenderLogicPayload::GetRegistry() const noexcept
{
    return mRegistry;
}

const RenderLogicDigest& RenderLogicPayload::GetScriptProfile() const noexcept
{
    return mScriptProfile;
}
} // namespace ludus::first_person
