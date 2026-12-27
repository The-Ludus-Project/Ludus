#include <ludus/graphics/render_graph_cpu/kernel.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>

#include <cstring>

namespace ludus::graphics::render_graph_cpu
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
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
        header.ParameterCount > MAX_CPU_BINDINGS || header.GlobalBytes > MAX_CPU_GLOBAL_BYTES || header.Reserved != 0)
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
    }
    return false;
}

[[nodiscard]] bool IsRecordValid(const CpuParameterRecord& record, uint32 globalBytes) noexcept
{
    const bool hasCount =
        record.Kind == CpuParameterKind::StructuredBuffer || record.Kind == CpuParameterKind::ByteAddressBuffer;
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
    header.Reserved = reader.ReadWord();
    reader.ReadBytes(BorrowedView<uint8>(header.LayoutDigest));
    if (reader.IsOk() == false || IsHeaderValid(header) == false ||
        layout.GetSize() != CPU_LAYOUT_HEADER_BYTES + usize{header.ParameterCount} * CPU_PARAMETER_RECORD_BYTES)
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
    mHeader = header;
    mParameters = parameters;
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
