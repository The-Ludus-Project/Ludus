#pragma once

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/executor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

namespace ludus::graphics::render_graph_cpu::tests
{
using namespace content::render_graph_format;
using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Hand-written kernels call this where Slang's bound checks would record a failure.
inline thread_local uint32 tAccessFailures = 0;

inline uint32 TakeTestFailures()
{
    const uint32 failures = tAccessFailures;
    tAccessFailures = 0;
    return failures;
}

/// Workgroups of a dispatch or invocations of a group, along each axis.
struct GroupExtent final
{
    uint32 X = 1;
    uint32 Y = 1;
    uint32 Z = 1;
};

/// Serializes the layout of a hand-written kernel in the builder's format.
class LayoutWriter final
{
public:
    CpuLayoutHeader Header;
    Array<CpuParameterRecord> Parameters;
    Array<CpuStageFieldRecord> Fields;

    LayoutWriter()
    {
        Header.PointerBytes = sizeof(void*);
        std::memset(Header.LayoutDigest, 0x5A, IDENTITY_BYTES);
    }

    LayoutWriter& SetGroupSize(const GroupExtent& size)
    {
        Header.GroupSize[0] = size.X;
        Header.GroupSize[1] = size.Y;
        Header.GroupSize[2] = size.Z;
        return *this;
    }

    LayoutWriter& AddBuffer(const char* name, CpuParameterKind kind, CpuResourceAccess access, uint32 stride)
    {
        CpuParameterRecord record;
        record.Kind = kind;
        record.Access = access;
        record.GlobalBytes = kind == CpuParameterKind::ConstantBuffer ? sizeof(void*) : 2 * sizeof(void*);
        record.ElementStride = stride;
        return add(name, record);
    }

    LayoutWriter& AddTexture(const char* name,
                             CpuParameterKind kind,
                             CpuComponentType component,
                             uint32 componentCount,
                             CpuTextureFormat format = CpuTextureFormat::Unknown)
    {
        CpuParameterRecord record;
        record.Kind = kind;
        record.Access =
            kind == CpuParameterKind::StorageTexture2D ? CpuResourceAccess::ReadWrite : CpuResourceAccess::Read;
        record.GlobalBytes = sizeof(void*);
        record.Component = component;
        record.ComponentCount = componentCount;
        record.Format = format;
        return add(name, record);
    }

    LayoutWriter& SetStage(CpuStage stage)
    {
        Header.Stage = stage;
        return *this;
    }

    LayoutWriter& AddField(const CpuStageFieldRecord& field)
    {
        REQUIRE(Fields.TryAdd(field) == true);
        ++Header.FieldCount;
        return *this;
    }

    LayoutWriter& AddSampler(const char* name)
    {
        CpuParameterRecord record;
        record.Kind = CpuParameterKind::Sampler;
        record.GlobalBytes = sizeof(void*);
        return add(name, record);
    }

    [[nodiscard]] Array<uint8> Encode() const
    {
        Array<uint8> bytes;
        const uint32 headerWords[] = {Header.Magic,
                                      Header.Version,
                                      Header.AdapterVersion,
                                      Header.PointerBytes,
                                      Header.ParameterCount,
                                      Header.GlobalBytes,
                                      Header.GroupSize[0],
                                      Header.GroupSize[1],
                                      Header.GroupSize[2],
                                      static_cast<uint32>(Header.Stage),
                                      Header.FieldCount};
        appendWords(bytes, headerWords);
        appendBytes(bytes, Header.LayoutDigest);
        for (const CpuParameterRecord& record : Parameters)
        {
            const uint32 words[] = {static_cast<uint32>(record.Kind),
                                    static_cast<uint32>(record.Access),
                                    record.GlobalOffset,
                                    record.GlobalBytes,
                                    record.ElementStride,
                                    static_cast<uint32>(record.Component),
                                    record.ComponentCount,
                                    static_cast<uint32>(record.Format)};
            appendWords(bytes, words);
            appendBytes(bytes, record.Name);
        }
        for (const CpuStageFieldRecord& field : Fields)
        {
            const uint32 words[] = {static_cast<uint32>(field.Direction),
                                    static_cast<uint32>(field.Interpolation),
                                    field.Location,
                                    field.ByteOffset,
                                    field.ComponentCount};
            appendWords(bytes, words);
        }
        return bytes;
    }

    [[nodiscard]] CpuKernel MakeKernel(CpuKernelFunction function) const
    {
        CpuKernel kernel;
        const Array<uint8> bytes = Encode();
        REQUIRE(kernel.Prepare({bytes.GetData(), bytes.GetSize()},
                               { .MainOrNull = function, .TakeAccessFailuresOrNull = TakeTestFailures }) ==
                CpuGraphStatus::Success);
        return kernel;
    }

private:
    LayoutWriter& add(const char* name, CpuParameterRecord& inoutRecord)
    {
        inoutRecord.GlobalOffset = Header.GlobalBytes;
        std::memcpy(inoutRecord.Name, name, std::strlen(name));
        Header.GlobalBytes += inoutRecord.GlobalBytes;
        ++Header.ParameterCount;
        REQUIRE(Parameters.TryAdd(inoutRecord) == true);
        return *this;
    }

    static void appendWords(Array<uint8>& inoutBytes, BorrowedView<const uint32> words)
    {
        for (const uint32 word : words)
        {
            uint8 encoded[sizeof(uint32)] = {};
            REQUIRE(foundation::TryWriteLittleEndian(word, BorrowedView<uint8>(encoded)) == true);
            appendBytes(inoutBytes, encoded);
        }
    }

    static void appendBytes(Array<uint8>& inoutBytes, BorrowedView<const uint8> source)
    {
        for (const uint8 byte : source)
        {
            REQUIRE(inoutBytes.TryAdd(byte) == true);
        }
    }
};

/// Build a pass whose dispatch record matches its kernel.
[[nodiscard]] inline CpuPass
MakePass(const CpuKernel& kernel, BorrowedView<const CpuPassBinding> bindings, const GroupExtent& groups)
{
    CpuPass pass;
    pass.KernelOrNull = &kernel;
    pass.Dispatch.Groups.End[0] = groups.X;
    pass.Dispatch.Groups.End[1] = groups.Y;
    pass.Dispatch.Groups.End[2] = groups.Z;
    pass.Dispatch.BindingCount = static_cast<uint32>(bindings.GetSize());
    std::memcpy(pass.Dispatch.LayoutDigest, kernel.GetHeader().LayoutDigest, IDENTITY_BYTES);
    pass.Bindings = bindings;
    return pass;
}

template <typename ElementType>
[[nodiscard]] BorrowedView<const uint8> AsBytes(const Array<ElementType>& values)
{
    return {reinterpret_cast<const uint8*>(values.GetData()), values.GetSize() * sizeof(ElementType)};
}

template <typename ElementType>
[[nodiscard]] Array<ElementType> ReadVersion(const CpuResourceStore& store, CpuResourceVersion version, usize count)
{
    Array<ElementType> values;
    REQUIRE(values.TryResize(count) == true);
    REQUIRE(store.Read(version, {reinterpret_cast<uint8*>(values.GetData()), count * sizeof(ElementType)}) ==
            CpuGraphStatus::Success);
    return values;
}

template <typename ElementType>
[[nodiscard]] bool AreEqual(const Array<ElementType>& left, const Array<ElementType>& right)
{
    return left.GetSize() == right.GetSize() &&
           std::memcmp(left.GetData(), right.GetData(), left.GetSize() * sizeof(ElementType)) == 0;
}

/// Create a buffer and publish its first version.
template <typename ElementType>
[[nodiscard]] CpuResourceVersion WriteBuffer(CpuResourceStore& inoutStore, const Array<ElementType>& values)
{
    CpuResource resource;
    REQUIRE(inoutStore.CreateBuffer(values.GetSize() * sizeof(ElementType), resource) == CpuGraphStatus::Success);
    CpuResourceVersion version;
    REQUIRE(inoutStore.Write(resource, AsBytes(values), version) == CpuGraphStatus::Success);
    return version;
}

[[nodiscard]] inline CpuResource MakeBuffer(CpuResourceStore& inoutStore, usize byteExtent)
{
    CpuResource resource;
    REQUIRE(inoutStore.CreateBuffer(byteExtent, resource) == CpuGraphStatus::Success);
    return resource;
}

/// Global slot of a structured or raw buffer as a kernel sees it.
template <typename ElementType>
struct BufferSlot final
{
    ElementType* Data;
    usize Count;
};
} // namespace ludus::graphics::render_graph_cpu::tests
