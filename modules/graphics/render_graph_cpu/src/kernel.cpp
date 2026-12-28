#include <ludus/graphics/render_graph_cpu/kernel.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>

#include <cstring>

namespace ludus::graphics::render_graph_cpu
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
/// Element of a fragment kernel's color output, one float4.
constexpr uint32 FRAGMENT_COLOR_BYTES = MAX_CPU_TEXEL_COMPONENTS * static_cast<uint32>(sizeof(float32));

/// Sequential little-endian reader. A failed read latches, so callers check once per record.
class LayoutReader final
{
public:
    explicit LayoutReader(BorrowedView<const uint8> bytes) noexcept : mBytes(bytes) {}

    [[nodiscard]] uint32 ReadWord() noexcept
    {
        uint32 value = 0;
        const BorrowedView<const uint8> source = take(sizeof(value));
        mIsOk = mIsOk == true && foundation::TryReadLittleEndian(source, value) == true;
        return value;
    }
    void ReadBytes(BorrowedView<uint8> outBytes) noexcept
    {
        const BorrowedView<const uint8> source = take(outBytes.GetSize());
        if (mIsOk == true)
        {
            std::memcpy(outBytes.GetDataOrNull(), source.GetDataOrNull(), outBytes.GetSize());
        }
    }
    [[nodiscard]] bool IsOk() const noexcept
    {
        return mIsOk;
    }

private:
    [[nodiscard]] BorrowedView<const uint8> take(usize byteCount) noexcept
    {
        if (mIsOk == false || byteCount > mBytes.GetSize() - mOffset)
        {
            mIsOk = false;
            return {};
        }
        const BorrowedView<const uint8> result(mBytes.GetDataOrNull() + mOffset, byteCount);
        mOffset += byteCount;
        return result;
    }

    BorrowedView<const uint8> mBytes;
    usize mOffset = 0;
    bool mIsOk = true;
};

[[nodiscard]] bool IsHeaderValid(const CpuLayoutHeader& header) noexcept
{
    if (header.Magic != CPU_LAYOUT_MAGIC || header.Version != CPU_LAYOUT_VERSION ||
        header.AdapterVersion != CPU_ADAPTER_VERSION || header.PointerBytes != sizeof(void*) ||
        header.ParameterCount > MAX_CPU_BINDINGS || header.GlobalBytes > MAX_CPU_GLOBAL_BYTES ||
        header.FieldCount > MAX_CPU_STAGE_FIELDS)
    {
        return false;
    }
    for (uint32 axis = 0; axis < CPU_GROUP_RANGE_DIMENSIONS; ++axis)
    {
        if (header.GroupSize[axis] == 0)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsTextureShapeValid(const CpuParameterRecord& record) noexcept
{
    const bool isComponentKnown =
        record.Component == CpuComponentType::Float32 || record.Component == CpuComponentType::Uint32;
    return record.ElementStride == 0 && isComponentKnown == true && record.ComponentCount >= 1 &&
           record.ComponentCount <= MAX_CPU_TEXEL_COMPONENTS && record.Format <= CpuTextureFormat::Rgba32Uint;
}

[[nodiscard]] bool IsStageStrideValid(const CpuParameterRecord& record) noexcept
{
    return record.ElementStride != 0 && record.ElementStride % sizeof(float32) == 0 &&
           record.ElementStride <= MAX_CPU_STAGE_STRIDE;
}

[[nodiscard]] bool IsShapeValid(const CpuParameterRecord& record) noexcept
{
    const bool hasTexel = record.Component != CpuComponentType::None || record.ComponentCount != 0 ||
                          record.Format != CpuTextureFormat::Unknown;
    const bool isBufferAccess =
        record.Access == CpuResourceAccess::Read || record.Access == CpuResourceAccess::ReadWrite;
    switch (record.Kind)
    {
        case CpuParameterKind::ConstantBuffer:
            return record.Access == CpuResourceAccess::Constant && record.ElementStride != 0 && hasTexel == false;
        case CpuParameterKind::StructuredBuffer:
            return isBufferAccess == true && record.ElementStride != 0 && hasTexel == false;
        case CpuParameterKind::ByteAddressBuffer:
            return isBufferAccess == true && record.ElementStride == 1 && hasTexel == false;
        case CpuParameterKind::Texture2D:
            return record.Access == CpuResourceAccess::Read && IsTextureShapeValid(record) == true;
        case CpuParameterKind::StorageTexture2D:
            return record.Access == CpuResourceAccess::ReadWrite && IsTextureShapeValid(record) == true;
        case CpuParameterKind::Sampler:
            return record.Access == CpuResourceAccess::Read && record.ElementStride == 0 && hasTexel == false;
        case CpuParameterKind::StageInput:
            return record.Access == CpuResourceAccess::Read && IsStageStrideValid(record) == true && hasTexel == false;
        case CpuParameterKind::StageOutput:
            return record.Access == CpuResourceAccess::ReadWrite && IsStageStrideValid(record) == true &&
                   hasTexel == false;
        case CpuParameterKind::StageCoverage:
            return record.Access == CpuResourceAccess::ReadWrite && record.ElementStride == sizeof(uint32) &&
                   hasTexel == false;
    }
    return false;
}

[[nodiscard]] bool IsRecordValid(const CpuParameterRecord& record, uint32 globalBytes) noexcept
{
    const bool hasCount = record.Kind == CpuParameterKind::StructuredBuffer ||
                          record.Kind == CpuParameterKind::ByteAddressBuffer || IsCpuStageBuffer(record.Kind) == true;
    const uint32 expectedBytes = hasCount == true ? 2 * sizeof(void*) : sizeof(void*);
    return IsShapeValid(record) == true && record.GlobalBytes == expectedBytes &&
           record.GlobalOffset % sizeof(void*) == 0 &&
           uint64{record.GlobalOffset} + record.GlobalBytes <= uint64{globalBytes} && record.Name[0] != 0 &&
           record.Name[CPU_PARAMETER_NAME_BYTES - 1] == 0;
}

[[nodiscard]] bool AreSlotsDisjoint(const CpuParameterRecord& left, const CpuParameterRecord& right) noexcept
{
    return left.GlobalOffset + left.GlobalBytes <= right.GlobalOffset ||
           right.GlobalOffset + right.GlobalBytes <= left.GlobalOffset;
}

/// Element strides of the stage buffers that a kernel declares; zero for an absent one.
struct StageStrides final
{
    uint32 Input = 0;
    uint32 Output = 0;
    uint32 Coverage = 0;
};

/// Check the stage buffers against the stage. Raster stages also cannot write any other resource, because fragments
/// of one draw run in no particular order.
[[nodiscard]] bool TryGetStageStrides(const CpuLayoutHeader& header,
                                      BorrowedView<const CpuParameterRecord> parameters,
                                      StageStrides& outStrides) noexcept
{
    StageStrides strides;
    for (const CpuParameterRecord& parameter : parameters)
    {
        const bool isStageBuffer = IsCpuStageBuffer(parameter.Kind);
        if (header.Stage == CpuStage::Compute)
        {
            if (isStageBuffer == true)
            {
                return false;
            }
            continue;
        }
        if (isStageBuffer == false)
        {
            if (parameter.Access == CpuResourceAccess::ReadWrite)
            {
                return false;
            }
            continue;
        }
        uint32& stride = parameter.Kind == CpuParameterKind::StageInput    ? strides.Input
                         : parameter.Kind == CpuParameterKind::StageOutput ? strides.Output
                                                                           : strides.Coverage;
        if (stride != 0)
        {
            return false;
        }
        stride = parameter.ElementStride;
    }
    outStrides = strides;
    switch (header.Stage)
    {
        case CpuStage::Compute:
            return header.FieldCount == 0;
        case CpuStage::Vertex:
            return strides.Input != 0 && strides.Output != 0 && strides.Coverage == 0;
        case CpuStage::Fragment:
            return strides.Input != 0 && strides.Coverage != 0 &&
                   (strides.Output == 0 || strides.Output == FRAGMENT_COLOR_BYTES);
    }
    return false;
}

[[nodiscard]] bool IsFieldValid(const CpuStageFieldRecord& field, CpuStage stage, const StageStrides& strides) noexcept
{
    const bool isInput = field.Direction == CpuStageDirection::Input;
    if (isInput == false && (field.Direction != CpuStageDirection::Output || stage != CpuStage::Vertex))
    {
        return false;
    }
    const bool isAttribute = isInput == true && stage == CpuStage::Vertex;
    const bool isInterpolationValid = isAttribute == true ? field.Interpolation == CpuInterpolation::None
                                                          : field.Interpolation != CpuInterpolation::None &&
                                                                field.Interpolation <= CpuInterpolation::Position;
    const uint32 stride = isInput == true ? strides.Input : strides.Output;
    const bool isPosition = field.Interpolation == CpuInterpolation::Position;
    return isInterpolationValid == true && field.ComponentCount >= 1 &&
           field.ComponentCount <= MAX_CPU_TEXEL_COMPONENTS &&
           (isPosition == false || (field.ComponentCount == MAX_CPU_TEXEL_COMPONENTS && field.Location == 0)) &&
           field.Location < MAX_CPU_STAGE_LOCATIONS && field.ByteOffset % sizeof(float32) == 0 &&
           uint64{field.ByteOffset} + uint64{field.ComponentCount} * sizeof(float32) <= stride;
}

[[nodiscard]] bool AreFieldsDistinct(const CpuStageFieldRecord& left, const CpuStageFieldRecord& right) noexcept
{
    if (left.Direction != right.Direction)
    {
        // The executor reads inputs before outputs.
        return left.Direction == CpuStageDirection::Input;
    }
    const uint32 leftEnd = left.ByteOffset + left.ComponentCount * static_cast<uint32>(sizeof(float32));
    const uint32 rightEnd = right.ByteOffset + right.ComponentCount * static_cast<uint32>(sizeof(float32));
    const bool isLeftPosition = left.Interpolation == CpuInterpolation::Position;
    const bool isRightPosition = right.Interpolation == CpuInterpolation::Position;
    const bool isLocationShared =
        isLeftPosition == isRightPosition && (isLeftPosition == true || left.Location == right.Location);
    return isLocationShared == false && (leftEnd <= right.ByteOffset || rightEnd <= left.ByteOffset);
}
} // namespace

CpuGraphStatus CpuKernel::Prepare(BorrowedView<const uint8> layout, const CpuKernelEntryPoints& entryPoints) noexcept
{
    if (layout.IsValid() == false || entryPoints.MainOrNull == nullptr ||
        entryPoints.TakeAccessFailuresOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    LayoutReader reader(layout);
    CpuLayoutHeader header;
    header.Magic = reader.ReadWord();
    header.Version = reader.ReadWord();
    header.AdapterVersion = reader.ReadWord();
    header.PointerBytes = reader.ReadWord();
    header.ParameterCount = reader.ReadWord();
    header.GlobalBytes = reader.ReadWord();
    for (uint32& extent : header.GroupSize)
    {
        extent = reader.ReadWord();
    }
    // TryGetStageStrides range-checks the stage before it is used.
    header.Stage = static_cast<CpuStage>(reader.ReadWord());
    header.FieldCount = reader.ReadWord();
    reader.ReadBytes(BorrowedView<uint8>(header.LayoutDigest));
    if (reader.IsOk() == false || IsHeaderValid(header) == false ||
        layout.GetSize() != CPU_LAYOUT_HEADER_BYTES + usize{header.ParameterCount} * CPU_PARAMETER_RECORD_BYTES +
                                usize{header.FieldCount} * CPU_STAGE_FIELD_RECORD_BYTES)
    {
        return CpuGraphStatus::InvalidLayout;
    }
    ParameterArray parameters{};
    for (uint32 index = 0; index < header.ParameterCount; ++index)
    {
        CpuParameterRecord& record = parameters[index];
        // Every enumeration is range-checked by IsRecordValid before it is used.
        record.Kind = static_cast<CpuParameterKind>(reader.ReadWord());
        record.Access = static_cast<CpuResourceAccess>(reader.ReadWord());
        record.GlobalOffset = reader.ReadWord();
        record.GlobalBytes = reader.ReadWord();
        record.ElementStride = reader.ReadWord();
        record.Component = static_cast<CpuComponentType>(reader.ReadWord());
        record.ComponentCount = reader.ReadWord();
        record.Format = static_cast<CpuTextureFormat>(reader.ReadWord());
        reader.ReadBytes(BorrowedView<uint8>(record.Name));
        if (reader.IsOk() == false || IsRecordValid(record, header.GlobalBytes) == false)
        {
            return CpuGraphStatus::InvalidLayout;
        }
        for (uint32 previous = 0; previous < index; ++previous)
        {
            if (AreSlotsDisjoint(parameters[previous], record) == false)
            {
                return CpuGraphStatus::InvalidLayout;
            }
        }
    }
    StageStrides strides;
    if (TryGetStageStrides(header, {parameters.GetData(), header.ParameterCount}, strides) == false)
    {
        return CpuGraphStatus::InvalidLayout;
    }
    FieldArray fields{};
    bool hasOutputPosition = false;
    for (uint32 index = 0; index < header.FieldCount; ++index)
    {
        CpuStageFieldRecord& field = fields[index];
        // Every enumeration is range-checked by IsFieldValid before it is used.
        field.Direction = static_cast<CpuStageDirection>(reader.ReadWord());
        field.Interpolation = static_cast<CpuInterpolation>(reader.ReadWord());
        field.Location = reader.ReadWord();
        field.ByteOffset = reader.ReadWord();
        field.ComponentCount = reader.ReadWord();
        if (reader.IsOk() == false || IsFieldValid(field, header.Stage, strides) == false)
        {
            return CpuGraphStatus::InvalidLayout;
        }
        for (uint32 previous = 0; previous < index; ++previous)
        {
            if (AreFieldsDistinct(fields[previous], field) == false)
            {
                return CpuGraphStatus::InvalidLayout;
            }
        }
        hasOutputPosition = hasOutputPosition == true || (field.Direction == CpuStageDirection::Output &&
                                                          field.Interpolation == CpuInterpolation::Position);
    }
    if (header.Stage == CpuStage::Vertex && hasOutputPosition == false)
    {
        return CpuGraphStatus::InvalidLayout;
    }
    mHeader = header;
    mParameters = parameters;
    mFields = fields;
    mEntryPoints = entryPoints;
    return CpuGraphStatus::Success;
}

bool CpuKernel::IsPrepared() const noexcept
{
    return mEntryPoints.MainOrNull != nullptr;
}

const CpuLayoutHeader& CpuKernel::GetHeader() const noexcept
{
    return mHeader;
}

BorrowedView<const CpuParameterRecord> CpuKernel::GetParameters() const noexcept
{
    return {mParameters.GetData(), mHeader.ParameterCount};
}

BorrowedView<const CpuStageFieldRecord> CpuKernel::GetStageFields() const noexcept
{
    return {mFields.GetData(), mHeader.FieldCount};
}

bool CpuKernel::FindParameter(const char* name, uint32& outIndex) const noexcept
{
    LUDUS_ASSERT(name != nullptr);
    for (uint32 index = 0; index < mHeader.ParameterCount; ++index)
    {
        // Prepare verified that the stored name ends with a zero byte.
        const uint8* storedName = mParameters[index].Name;
        usize offset = 0;
        while (storedName[offset] != 0 && storedName[offset] == static_cast<uint8>(name[offset]))
        {
            ++offset;
        }
        if (storedName[offset] == 0 && name[offset] == '\0')
        {
            outIndex = index;
            return true;
        }
    }
    return false;
}

const CpuKernelEntryPoints& CpuKernel::GetEntryPoints() const noexcept
{
    return mEntryPoints;
}
} // namespace ludus::graphics::render_graph_cpu
