#include "internal/declaration.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/runtime/render_callbacks/value_codec.hpp>

namespace ludus::runtime::world_data::internal
{
namespace
{
using content::identity_records::WorldQueryMember;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using render_callbacks::ValueReader;
using render_callbacks::ValueWriter;
using render_script_staging::ValueType;
using render_script_staging::WorldRecordInput;

constexpr usize COUNT_BYTES = sizeof(uint32);
constexpr usize ELEMENT_BYTES = 2 * sizeof(uint32); // source row and stable local ID

[[nodiscard]] usize GetWidth(const WorldRecordInput& field) noexcept
{
    if (field.Lanes == 0 || field.Lanes > render_script_staging::MAX_VECTOR_LANES || field.Type > HostType::UInt32 ||
        field.Name.IsValid() == false || field.Name.IsEmpty() == true)
    {
        return 0;
    }
    return field.Lanes * (field.Type == HostType::Float64 ? sizeof(float64) : sizeof(uint32));
}

[[nodiscard]] bool WriteLane(ValueWriter& inoutWriter, HostType type, HostValue value) noexcept
{
    if (type == HostType::Float64)
    {
        return value.Type == type && inoutWriter.Transfer(value.Number) == true;
    }
    const ValueType target = type == HostType::Float32 ? ValueType::Float32
                             : type == HostType::Int32 ? ValueType::Int32
                                                       : ValueType::UInt32;
    uint32 word = 0;
    float64 error = 0;
    return render_script_staging::ConvertValue(value,
                                               type,
                                               target,
                                               render_script_staging::Conversion::Exact,
                                               word,
                                               error) == render_script_staging::Status::Ready &&
           inoutWriter.Transfer(word) == true;
}

template <typename Scalar>
[[nodiscard]] bool ReadNumber(ValueReader& inoutReader, float64& outNumber) noexcept
{
    Scalar number{};
    if (inoutReader.Transfer(number) == false)
    {
        return false;
    }
    outNumber = static_cast<float64>(number);
    return true;
}

[[nodiscard]] bool ReadLane(ValueReader& inoutReader, HostType type, HostValue& outLane) noexcept
{
    outLane.Type = type;
    switch (type)
    {
        case HostType::Float64:
            return inoutReader.Transfer(outLane.Number);
        case HostType::Float32:
            return ReadNumber<float32>(inoutReader, outLane.Number);
        case HostType::Int32:
            return ReadNumber<int32>(inoutReader, outLane.Number);
        case HostType::UInt32:
            return ReadNumber<uint32>(inoutReader, outLane.Number);
    }
    return false;
}

struct Element final
{
    WorldQueryMember Member;
    usize Offset = 0;
};

[[nodiscard]] bool ReadIdentity(ValueReader& inoutReader,
                                BorrowedView<const WorldQueryMember> sources,
                                WorldQueryMember& outMember) noexcept
{
    uint32 source = 0;
    uint32 local = 0;
    if (inoutReader.Transfer(source) == false || inoutReader.Transfer(local) == false || source >= sources.GetSize())
    {
        return false;
    }
    outMember = sources[source];
    ResourceId& key = outMember.Key;
    constexpr usize DIGITS = sizeof(local) * 2;
    constexpr uint32 BITS_PER_DIGIT = 4;
    constexpr uint32 MASK = (1U << BITS_PER_DIGIT) - 1;
    if (key.Length > content::MAX_RESOURCE_ID_BYTES - DIGITS - 1)
    {
        return false;
    }
    key.Data[key.Length++] = '#';
    for (usize i = DIGITS; i > 0; --i)
    {
        key.Data[key.Length + i - 1] = "0123456789abcdef"[local & MASK];
        local >>= BITS_PER_DIGIT;
    }
    key.Length += DIGITS;
    key.Data[key.Length] = '\0';
    return true;
}
} // namespace

WorldDataStatus CompileProducer(const WorldDataProducer& producer,
                                usize selected,
                                usize capacity,
                                ProducerPlan& outPlan,
                                WorldDataError& outError) noexcept
{
    using render_callbacks::MAX_VALUE_BYTES;
    outPlan.IsCollection = producer.Mode == ExtractionMode::Collection;
    if (producer.Mode > ExtractionMode::Collection || producer.Digest.size() != outPlan.Digest.GetSize() ||
        producer.Outputs.IsValid() == false || producer.Outputs.IsEmpty() == true ||
        producer.Outputs.GetSize() > render_script_staging::MAX_RECORD_FIELDS || selected > producer.InputCapacity ||
        producer.OutputCapacity == 0 || producer.OutputCapacity > capacity ||
        (outPlan.IsCollection == false && producer.InputCapacity != producer.OutputCapacity))
    {
        return Fail(outError,
                    WorldDataStatus::InvalidPlan,
                    "Regenerate the producer for this selection, output capacity and record schema");
    }
    for (usize i = 0; i < producer.Digest.size(); ++i)
    {
        outPlan.Digest[i] = static_cast<uint8>(producer.Digest[i]);
    }
    usize inputStride = 0;
    for (const WorldDataColumn& column : producer.Columns)
    {
        const usize bytes = GetWidth(column.Input);
        if (bytes == 0)
        {
            return Fail(outError, WorldDataStatus::InvalidPlan, "Declare named scalar or vector World reads");
        }
        inputStride += bytes;
    }
    usize outputStride = outPlan.IsCollection == true ? ELEMENT_BYTES : 0;
    for (const WorldRecordInput& field : producer.Outputs)
    {
        const usize bytes = GetWidth(field);
        if (bytes == 0)
        {
            return Fail(outError, WorldDataStatus::InvalidPlan, "Declare named scalar or vector producer outputs");
        }
        outputStride += bytes;
        for (usize lane = 0; lane < field.Lanes; ++lane)
        {
            outPlan.Types[outPlan.OutputWidth++] = field.Type;
        }
    }
    constexpr usize PREFIX = render_callbacks::DIGEST_BYTES + COUNT_BYTES;
    if (producer.InputCapacity > (MAX_VALUE_BYTES - PREFIX) / inputStride ||
        producer.OutputCapacity > (MAX_VALUE_BYTES - COUNT_BYTES) / outputStride)
    {
        return Fail(outError,
                    WorldDataStatus::Limit,
                    "Reduce producer columns or capacities to fit each callback frame");
    }
    outPlan.InputCapacity = producer.InputCapacity;
    outPlan.OutputCapacity = producer.OutputCapacity;
    outPlan.InputBytes = PREFIX + inputStride * producer.InputCapacity;
    outPlan.OutputBytes = COUNT_BYTES + outputStride * producer.OutputCapacity;
    return WorldDataStatus::Ready;
}

WorldDataStatus Declaration::EncodeSnapshot(Array<uint8>& outBytes) noexcept
{
    const ProducerPlan& plan = mDefinition.Producer;
    outBytes.Clear();
    if (outBytes.TryResize(plan.InputBytes) == false)
    {
        return failMemory();
    }
    ValueWriter writer(outBytes);
    const usize count = Work.Rows.GetSize();
    if (count > plan.InputCapacity || writer.Transfer(plan.Digest) == false ||
        writer.Transfer(static_cast<uint32>(count)) == false)
    {
        return Fail(Error, WorldDataStatus::Limit, "Reduce the selection to the generated snapshot capacity");
    }
    for (usize row = 0; row < count; ++row)
    {
        for (usize i = 0; i < mDefinition.ColumnCount; ++i)
        {
            const Column& column = mDefinition.Columns[i];
            for (usize lane = 0; lane < column.Lanes; ++lane)
            {
                const HostValue value = Work.Values[row * mDefinition.RowWidth + column.FirstLane + lane];
                if (WriteLane(writer, column.Type, value) == false)
                {
                    return Fail(Error, WorldDataStatus::InvalidValue, "Supply finite World reads of the declared type");
                }
            }
        }
    }
    return WorldDataStatus::Ready;
}

WorldDataStatus Declaration::FinishProducer(const render_callbacks::Status& status,
                                            BorrowedView<const uint8> outputs) noexcept
{
    if (status.Code != render_callbacks::Outcome::Ready)
    {
        const std::string_view message = status.Message.GetView();
        return Fail(Error,
                    WorldDataStatus::InvalidValue,
                    message.empty() == true ? "Repair the project producer and retry extraction" : message);
    }
    const ProducerPlan& plan = mDefinition.Producer;
    ValueReader reader(outputs);
    uint32 count = 0;
    if (outputs.GetSize() != plan.OutputBytes || reader.Transfer(count) == false || count > plan.OutputCapacity ||
        (plan.IsCollection == false && count != Work.Rows.GetSize()))
    {
        return Fail(Error, WorldDataStatus::InvalidValue, "Return the declared number and type of World Data records");
    }
    const usize stride = (plan.OutputBytes - COUNT_BYTES) / plan.OutputCapacity;
    const Index& index = getCandidateIndex();
    Array<Element> elements;
    if (plan.IsCollection == true)
    {
        if (elements.TryResize(count) == false || Work.CollectionMembers.TryResize(count) == false ||
            Work.Staged.TryResize(count * mDefinition.Stride) == false)
        {
            return failMemory();
        }
        usize offset = COUNT_BYTES;
        for (Element& element : elements)
        {
            ValueReader identity({outputs.GetDataOrNull() + offset, ELEMENT_BYTES});
            if (ReadIdentity(identity, index.Selection.Members, element.Member) == false)
            {
                return Fail(Error,
                            WorldDataStatus::InvalidValue,
                            "Emit a selected row and leave nine bytes in its key for the element suffix");
            }
            element.Offset = offset + ELEMENT_BYTES;
            offset += stride;
        }
        foundation::Sort(elements.GetData(), count, [](const Element& left, const Element& right) noexcept {
            return left.Member.Key.View() < right.Member.Key.View();
        });
        for (usize i = 0; i < count; ++i)
        {
            Work.CollectionMembers[i] = elements[i].Member;
            if (i != 0 && Work.CollectionMembers[i].Key.View() == Work.CollectionMembers[i - 1].Key.View())
            {
                return Fail(Error,
                            WorldDataStatus::InvalidValue,
                            "Emit a unique local ID per source",
                            Work.CollectionMembers[i].Key.View());
            }
        }
        Work.Rows.Clear();
        if (planSelectedRows(true) == false)
        {
            return failMemory();
        }
    }
    if (Work.Values.TryResize(count * plan.OutputWidth) == false)
    {
        return failMemory();
    }
    for (usize row = 0; row < count; ++row)
    {
        const usize offset = plan.IsCollection == true ? elements[row].Offset : COUNT_BYTES + row * stride;
        ValueReader values(
            {outputs.GetDataOrNull() + offset, stride - (plan.IsCollection == true ? ELEMENT_BYTES : 0)});
        for (usize lane = 0; lane < plan.OutputWidth; ++lane)
        {
            if (ReadLane(values, plan.Types[lane], Work.Values[row * plan.OutputWidth + lane]) == false)
            {
                return Fail(Error, WorldDataStatus::InvalidValue, "Emit finite values of the declared output types");
            }
        }
    }
    return Pack();
}
} // namespace ludus::runtime::world_data::internal
