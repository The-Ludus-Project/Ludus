#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>

namespace ludus::runtime::render_script_staging
{
namespace
{
using Text = BorrowedView<const char>;
namespace format = content::render_graph_format;

usize GetLength(Text text) noexcept
{
    const usize size = text.GetSize();
    return size != 0 && text[size - 1] == '\0' ? size - 1 : size;
}

bool IsValidText(Text text, bool canBeEmpty) noexcept
{
    if (text.IsValid() == false)
    {
        return false;
    }
    const usize length = GetLength(text);
    for (usize i = 0; i < length; ++i)
    {
        if (text[i] == '\0')
        {
            return false;
        }
    }
    return length != 0 || canBeEmpty == true;
}

bool AreEqual(Text left, Text right) noexcept
{
    const usize size = GetLength(left);
    if (size != GetLength(right))
    {
        return false;
    }
    for (usize i = 0; i < size; ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

Text GetMember(Text name) noexcept
{
    const usize length = GetLength(name);
    usize start = length;
    while (start != 0 && name[start - 1] != '.')
    {
        --start;
    }
    return {name.GetDataOrNull() + start, length - start};
}

bool CanConvert(HostType source, ValueType destination, Conversion conversion) noexcept
{
    if (source == HostType::Float64 && destination == ValueType::Float32)
    {
        return conversion == Conversion::Exact || conversion == Conversion::RoundToNearest;
    }
    return conversion == Conversion::Exact && ((source == HostType::Float32 && destination == ValueType::Float32) ||
                                               (source == HostType::Int32 && destination == ValueType::Int32) ||
                                               (source == HostType::UInt32 && destination == ValueType::UInt32));
}

WorldRecordResult ValidateLayout(const WorldRecordLayout& layout) noexcept
{
    if (layout.Key.Target > format::ShaderTarget::Dxil || layout.Key.Digest == WorldRecordKey{}.Digest ||
        IsValidText(layout.Resource, false) == false || layout.Fields.IsValid() == false ||
        layout.Fields.IsEmpty() == true || layout.Fields.GetSize() > MAX_RECORD_FIELDS)
    {
        return {Status::InvalidPlan, "Regenerate the target layout with 1 to MAX_RECORD_FIELDS members."};
    }
    usize bytes = 0;
    if (layout.Capacity == 0 || layout.Stride == 0 || TryMultiply(layout.Capacity, layout.Stride, bytes) == false ||
        bytes > format::MAX_RAY_BUFFER_BYTES)
    {
        return {Status::Capacity, "Choose a positive record count and stride within the graph buffer byte limit."};
    }
    usize end = 0;
    for (usize i = 0; i < layout.Fields.GetSize(); ++i)
    {
        const WorldRecordField& field = layout.Fields[i];
        if (IsValidText(field.Name, false) == false || field.Lanes == 0 || field.Lanes > MAX_VECTOR_LANES ||
            field.Type > ValueType::UInt32)
        {
            return {Status::InvalidPlan, "Select a named 32-bit scalar or vector member.", i};
        }
        const usize alignment = (field.Lanes > 2 ? MAX_VECTOR_LANES : field.Lanes) * WORD_BYTES;
        if (field.Offset < end || field.Offset % alignment != 0 || layout.Stride % alignment != 0 ||
            TryAdd(field.Offset, field.Lanes * WORD_BYTES, end) == false || end > layout.Stride)
        {
            return {Status::InvalidPlan, "Regenerate aligned, ordered fields without overlap inside the stride.", i};
        }
        for (usize j = 0; j < i; ++j)
        {
            if (AreEqual(layout.Fields[j].Name, field.Name) == true)
            {
                return {Status::InvalidPlan, "Rename the duplicate shader field and rebuild.", i};
            }
        }
    }
    return {};
}
} // namespace

WorldRecordResult WorldRecordPlan::Compile(const WorldRecordLayout& layout,
                                           BorrowedView<const WorldRecordInput> inputs,
                                           BorrowedView<const WorldRecordMapping> mappings) noexcept
{
    const WorldRecordResult validation = ValidateLayout(layout);
    if (validation.Code != Status::Ready)
    {
        return validation;
    }
    if (inputs.IsValid() == false || mappings.IsValid() == false || inputs.GetSize() > MAX_RECORD_FIELDS ||
        mappings.GetSize() > MAX_RECORD_FIELDS)
    {
        return {Status::InvalidPlan, "Supply valid input and mapping lists within MAX_RECORD_FIELDS."};
    }

    WorldRecordPlan candidate;
    candidate.mKey = layout.Key;
    candidate.mCapacity = layout.Capacity;
    candidate.mStride = layout.Stride;
    candidate.mFieldCount = layout.Fields.GetSize();
    for (usize i = 0; i < inputs.GetSize(); ++i)
    {
        const WorldRecordInput& input = inputs[i];
        if (IsValidText(input.Name, false) == false || GetMember(input.Name).IsEmpty() == true ||
            IsValidText(input.Unit, true) == false || IsValidText(input.Space, true) == false || input.Lanes == 0 ||
            input.Lanes > MAX_VECTOR_LANES || input.Type > HostType::UInt32)
        {
            return {Status::InvalidPlan,
                    "Give this input a name, valid unit and space, and a scalar or vector type.",
                    i};
        }
        for (usize j = 0; j < i; ++j)
        {
            if (AreEqual(inputs[j].Name, input.Name) == true)
            {
                return {Status::InvalidPlan, "Qualify this duplicate input name with its source.", i};
            }
        }
        candidate.mRowWidth += input.Lanes;
    }
    StaticArray<const WorldRecordMapping*, MAX_RECORD_FIELDS> overridesOrNull{};
    for (usize i = 0; i < mappings.GetSize(); ++i)
    {
        const WorldRecordMapping& mapping = mappings[i];
        if (IsValidText(mapping.Destination, false) == false || IsValidText(mapping.Source, true) == false ||
            IsValidText(mapping.Unit, true) == false || IsValidText(mapping.Space, true) == false ||
            mapping.Constant.IsValid() == false ||
            (mapping.Constant.IsEmpty() == false && GetLength(mapping.Source) != 0))
        {
            return {Status::InvalidPlan, "Check mapping names and choose only one source or constant.", i};
        }
        usize index = 0;
        while (index < candidate.mFieldCount && AreEqual(mapping.Destination, layout.Fields[index].Name) == false)
        {
            ++index;
        }
        if (index == candidate.mFieldCount || overridesOrNull[index] != nullptr)
        {
            return {Status::InvalidPlan, "Choose an existing unmapped destination for this mapping.", i};
        }
        overridesOrNull[index] = &mapping;
    }
    for (usize i = 0; i < candidate.mFieldCount; ++i)
    {
        const WorldRecordField& field = layout.Fields[i];
        const WorldRecordMapping automatic{ .Destination = field.Name };
        const WorldRecordMapping& mapping = overridesOrNull[i] == nullptr ? automatic : *overridesOrNull[i];
        Assignment& assignment = candidate.mAssignments[i];
        assignment.Offset = field.Offset;
        assignment.Lanes = field.Lanes;
        assignment.Output = field.Type;
        assignment.Convert = mapping.Convert;
        assignment.IsConstant = mapping.Constant.IsEmpty() == false;
        if (assignment.IsConstant == true)
        {
            if (mapping.Constant.GetSize() != field.Lanes)
            {
                return {Status::InvalidPlan, "Supply one typed constant per destination lane.", i};
            }
            assignment.Input = mapping.Constant[0].Type;
            for (usize lane = 0; lane < field.Lanes; ++lane)
            {
                float64 error = 0;
                if (CanConvert(assignment.Input, field.Type, mapping.Convert) == false ||
                    ConvertValue(mapping.Constant[lane],
                                 assignment.Input,
                                 field.Type,
                                 mapping.Convert,
                                 assignment.Words[lane],
                                 error) != Status::Ready)
                {
                    return {Status::InvalidValue,
                            "Use finite constants of the destination type or declare Float64 rounding.",
                            i};
                }
            }
            continue;
        }

        const bool isAutomatic = GetLength(mapping.Source) == 0;
        const WorldRecordInput* matchOrNull = nullptr;
        usize offset = 0;
        for (const WorldRecordInput& input : inputs)
        {
            if (isAutomatic == true ? AreEqual(GetMember(input.Name), field.Name) == true
                                    : AreEqual(input.Name, mapping.Source) == true)
            {
                if (matchOrNull != nullptr)
                {
                    return {Status::InvalidPlan, "Ambiguous field. Map a fully qualified source ID.", i};
                }
                matchOrNull = &input;
                assignment.Source = offset;
            }
            offset += input.Lanes;
        }
        if (matchOrNull == nullptr)
        {
            return {Status::InvalidPlan, "Missing field. Map an existing source ID or supply a constant.", i};
        }
        if (AreEqual(matchOrNull->Unit, mapping.Unit) == false || AreEqual(matchOrNull->Space, mapping.Space) == false)
        {
            return {Status::InvalidPlan, "Convert the source to the destination unit and coordinate space first.", i};
        }
        assignment.Input = matchOrNull->Type;
        if (matchOrNull->Lanes != field.Lanes || CanConvert(assignment.Input, field.Type, mapping.Convert) == false)
        {
            return {Status::InvalidPlan,
                    "Match scalar type and lane count. Only Float64 to Float32 supports rounding.",
                    i};
        }
    }
    *this = candidate;
    return {};
}

WorldRecordResult WorldRecordPlan::Pack(const WorldRecordKey& active,
                                        usize count,
                                        BorrowedView<const HostValue> values,
                                        BorrowedView<uint8> outBytes) const noexcept
{
    if (mCapacity == 0 || active != mKey)
    {
        return {Status::Stale, "Recompile the mapping against the active target layout."};
    }
    usize requiredValues = 0;
    if (count > mCapacity || TryMultiply(count, mRowWidth, requiredValues) == false || outBytes.IsValid() == false ||
        outBytes.GetSize() < count * mStride)
    {
        return {Status::Capacity, "Reduce the row count or increase the declared capacity and output storage."};
    }
    if (values.IsValid() == false || values.GetSize() != requiredValues)
    {
        return {Status::InvalidValue, "Supply all scalar lanes in schema order for every row."};
    }
    // Preflight every conversion before touching storage. The second pass avoids a batch-sized scratch allocation.
    for (bool shouldWrite : StaticArray<bool, 2>{{false, true}})
    {
        if (shouldWrite == true)
        {
            for (usize i = 0; i < count * mStride; ++i)
            {
                outBytes[i] = 0;
            }
        }
        for (usize row = 0; row < count; ++row)
        {
            for (usize i = 0; i < mFieldCount; ++i)
            {
                const Assignment& assignment = mAssignments[i];
                for (usize lane = 0; lane < assignment.Lanes; ++lane)
                {
                    uint32 word = assignment.Words[lane];
                    if (assignment.IsConstant == false)
                    {
                        const HostValue value = values[row * mRowWidth + assignment.Source + lane];
                        float64 error = 0;
                        if (ConvertValue(value, assignment.Input, assignment.Output, assignment.Convert, word, error) !=
                            Status::Ready)
                        {
                            return {Status::InvalidValue,
                                    "Supply finite values of the declared type and range or opt into Float64 rounding.",
                                    i,
                                    row};
                        }
                    }
                    if (shouldWrite == true)
                    {
                        const usize offset = row * mStride + assignment.Offset + lane * WORD_BYTES;
                        LUDUS_REQUIRE(TryWriteLittleEndian(word, {outBytes.GetDataOrNull() + offset, WORD_BYTES}) ==
                                      true);
                    }
                }
            }
        }
    }
    return {};
}
} // namespace ludus::runtime::render_script_staging
