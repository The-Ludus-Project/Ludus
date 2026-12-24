// DXIL container checks used by the facade and the Direct3D 12 backend. Synthetic
// containers follow the DXC part layout, so these cases run on every host; the
// Windows lane exercises real DXC output (d3d12_tests.cpp).

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/dxil_container.h"
#include "internal/raster.h"
#include "internal/shader_features.h"

#include <span>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

using ludus::foundation::Array;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using ludus::graphics::rhi::ShaderStage;
using ludus::graphics::rhi::internal::DXIL_CONTAINER_HEADER_BYTES;
using ludus::graphics::rhi::internal::HasDxilEntry;
using ludus::graphics::rhi::internal::IsDxilContainer;

namespace
{
constexpr uint32 PIXEL_KIND = 0;
constexpr uint32 VERTEX_KIND = 1;
constexpr uint32 COMPUTE_KIND = 5;
constexpr usize COMPUTE_AXIS_COUNT = 3;
using WorkgroupSize = ludus::foundation::StaticArray<uint32, COMPUTE_AXIS_COUNT>;
/// PSV0 runtime info sizes of versions 2 and 3; version 3 adds the entry name.
constexpr uint32 RUNTIME_VERSION2_BYTES = 48;
constexpr uint32 RUNTIME_VERSION3_BYTES = 52;
constexpr usize RUNTIME_STAGE_OFFSET = 24;
constexpr usize RUNTIME_ENTRY_OFFSET = 48;
constexpr usize RUNTIME_THREADS_OFFSET = 36;
/// One resource binding record of PSV0 version 2.
constexpr uint32 RESOURCE_RECORD_BYTES = 24;
constexpr usize CONTAINER_SIZE_OFFSET = 24;

struct ContainerShape final
{
    uint32 ResourceType = 0;
    uint32 ResourceKind = 0;
    uint32 ResourceSpace = 0;
    uint32 ResourceLower = 0;
    uint32 ResourceUpper = 0;
    uint32 ProgramKind = VERTEX_KIND;
    uint32 ValidationKind = VERTEX_KIND;
    std::string_view Entry = "vertexMain";
    uint32 RuntimeBytes = RUNTIME_VERSION3_BYTES;
    WorkgroupSize Threads{};
    bool ShouldTerminateEntry = true;
    bool ShouldDuplicateValidation = false;
    uint32 FeatureFlags = 0;
    bool HasFeaturePart = false;
};

void AppendUint32(Array<uint8>& inoutBytes, uint32 value)
{
    uint8 encoded[sizeof(uint32)]{};
    REQUIRE(ludus::foundation::core::TryWriteLittleEndian(value, encoded) == true);
    inoutBytes.AddRange(encoded);
}

void AppendCode(Array<uint8>& inoutBytes, std::string_view code)
{
    for (const char character : code)
    {
        inoutBytes.Add(static_cast<uint8>(character));
    }
}

void WriteUint32(Array<uint8>& inoutBytes, usize offset, uint32 value)
{
    REQUIRE(ludus::foundation::core::TryWriteLittleEndian(value, {inoutBytes.GetData() + offset, sizeof(uint32)}) ==
            true);
}

Array<uint8> MakeProgramPart(uint32 kind)
{
    Array<uint8> part;
    // Shader model 6.0: kind in the upper half, major and minor in the low byte.
    AppendUint32(part, (kind << 16) | 0x60U);
    AppendUint32(part, 0);
    return part;
}

Array<uint8> MakeValidationPart(const ContainerShape& shape)
{
    Array<uint8> part;
    AppendUint32(part, shape.RuntimeBytes);
    const usize runtime = part.GetSize();
    for (uint32 i = 0; i < shape.RuntimeBytes; ++i)
    {
        part.Add(0);
    }
    part[runtime + RUNTIME_STAGE_OFFSET] = static_cast<uint8>(shape.ValidationKind);
    // The string table starts with an empty string, so the entry name is at offset 1.
    if (shape.RuntimeBytes >= RUNTIME_VERSION3_BYTES)
    {
        WriteUint32(part, runtime + RUNTIME_ENTRY_OFFSET, 1);
        for (usize axis = 0; axis < shape.Threads.GetSize(); ++axis)
        {
            WriteUint32(part, runtime + RUNTIME_THREADS_OFFSET + axis * sizeof(uint32), shape.Threads[axis]);
        }
    }
    AppendUint32(part, 1);
    AppendUint32(part, RESOURCE_RECORD_BYTES);
    AppendUint32(part, shape.ResourceType);
    AppendUint32(part, shape.ResourceSpace);
    AppendUint32(part, shape.ResourceLower);
    AppendUint32(part, shape.ResourceUpper);
    AppendUint32(part, shape.ResourceKind);
    AppendUint32(part, 0);
    Array<uint8> strings;
    strings.Add(0);
    AppendCode(strings, shape.Entry);
    if (shape.ShouldTerminateEntry == true)
    {
        strings.Add(0);
    }
    AppendUint32(part, static_cast<uint32>(strings.GetSize()));
    part.AddRange(ludus::foundation::BorrowedView<const uint8>{strings.GetData(), strings.GetSize()});
    return part;
}

Array<uint8> MakeContainer(const ContainerShape& shape)
{
    Array<uint8> program = MakeProgramPart(shape.ProgramKind);
    Array<uint8> validation = MakeValidationPart(shape);
    const uint32 partCount = (shape.ShouldDuplicateValidation == true || shape.HasFeaturePart == true) ? 3 : 2;
    Array<uint8> bytes;
    AppendCode(bytes, "DXBC");
    for (usize i = 0; i < 16; ++i)
    {
        bytes.Add(0);
    }
    AppendUint32(bytes, 1);
    AppendUint32(bytes, 0);
    AppendUint32(bytes, partCount);
    const usize offsets = bytes.GetSize();
    for (uint32 i = 0; i < partCount; ++i)
    {
        AppendUint32(bytes, 0);
    }
    const auto appendPart = [&bytes, offsets](usize index, std::string_view code, const Array<uint8>& content) {
        WriteUint32(bytes, offsets + index * sizeof(uint32), static_cast<uint32>(bytes.GetSize()));
        AppendCode(bytes, code);
        AppendUint32(bytes, static_cast<uint32>(content.GetSize()));
        bytes.AddRange(ludus::foundation::BorrowedView<const uint8>{content.GetData(), content.GetSize()});
    };
    appendPart(0, "DXIL", program);
    appendPart(1, "PSV0", validation);
    if (shape.ShouldDuplicateValidation == true)
    {
        appendPart(2, "PSV0", validation);
    }
    if (shape.HasFeaturePart == true)
    {
        Array<uint8> features;
        AppendUint32(features, shape.FeatureFlags);
        AppendUint32(features, 0);
        appendPart(2, "SFI0", features);
    }
    WriteUint32(bytes, CONTAINER_SIZE_OFFSET, static_cast<uint32>(bytes.GetSize()));
    return bytes;
}

std::span<const uint8> View(const Array<uint8>& bytes)
{
    return {bytes.GetData(), bytes.GetSize()};
}
} // namespace

TEST_CASE("DXIL container header requires the code and its exact size", "[rhi][dxil]")
{
    Array<uint8> bytes = MakeContainer({});
    CHECK(IsDxilContainer(View(bytes)) == true);
    CHECK(IsDxilContainer(View(bytes).first(DXIL_CONTAINER_HEADER_BYTES - 1)) == false);
    CHECK(IsDxilContainer(View(bytes).first(bytes.GetSize() - 1)) == false);
    CHECK(IsDxilContainer({}) == false);
    bytes[0] = 'S';
    CHECK(IsDxilContainer(View(bytes)) == false);
}

TEST_CASE("DXIL container entry matches the program kind and PSV0 entry", "[rhi][dxil]")
{
    const Array<uint8> vertex = MakeContainer({});
    CHECK(HasDxilEntry(View(vertex), ShaderStage::Vertex, "vertexMain") == true);
    CHECK(HasDxilEntry(View(vertex), ShaderStage::Fragment, "vertexMain") == false);
    CHECK(HasDxilEntry(View(vertex), ShaderStage::Vertex, "missing") == false);
    CHECK(HasDxilEntry(View(vertex), ShaderStage::Vertex, "vertex") == false);
    const Array<uint8> fragment = MakeContainer(
    {
        .ProgramKind = PIXEL_KIND,
        .ValidationKind = PIXEL_KIND,
        .Entry = "fragmentMain",
    });
    CHECK(HasDxilEntry(View(fragment), ShaderStage::Fragment, "fragmentMain") == true);
    // The program header and PSV0 must agree on the stage.
    const Array<uint8> mixed = MakeContainer({ .ProgramKind = VERTEX_KIND, .ValidationKind = PIXEL_KIND });
    CHECK(HasDxilEntry(View(mixed), ShaderStage::Vertex, "vertexMain") == false);
    CHECK(HasDxilEntry(View(mixed), ShaderStage::Fragment, "vertexMain") == false);
}

TEST_CASE("DXIL container rejects malformed or ambiguous parts", "[rhi][dxil]")
{
    const Array<uint8> withoutEntryName = MakeContainer({ .RuntimeBytes = RUNTIME_VERSION2_BYTES });
    CHECK(HasDxilEntry(View(withoutEntryName), ShaderStage::Vertex, "vertexMain") == false);
    const Array<uint8> unterminated = MakeContainer({ .ShouldTerminateEntry = false });
    CHECK(HasDxilEntry(View(unterminated), ShaderStage::Vertex, "vertexMain") == false);
    const Array<uint8> duplicated = MakeContainer({ .ShouldDuplicateValidation = true });
    CHECK(HasDxilEntry(View(duplicated), ShaderStage::Vertex, "vertexMain") == false);
    // A part offset outside the container is rejected before any read.
    Array<uint8> outside = MakeContainer({});
    WriteUint32(outside, DXIL_CONTAINER_HEADER_BYTES, static_cast<uint32>(outside.GetSize()));
    CHECK(HasDxilEntry(View(outside), ShaderStage::Vertex, "vertexMain") == false);
    // So is a part whose recorded size runs past the container.
    Array<uint8> oversized = MakeContainer({});
    uint32 programOffset = 0;
    REQUIRE(ludus::foundation::core::TryReadLittleEndian(
                {oversized.GetData() + DXIL_CONTAINER_HEADER_BYTES, sizeof(uint32)},
                programOffset) == true);
    WriteUint32(oversized, programOffset + sizeof(uint32), static_cast<uint32>(oversized.GetSize()));
    CHECK(HasDxilEntry(View(oversized), ShaderStage::Vertex, "vertexMain") == false);
    // And a part count larger than the offset table can hold.
    Array<uint8> counted = MakeContainer({});
    WriteUint32(counted, DXIL_CONTAINER_HEADER_BYTES - sizeof(uint32), 0xFFFFFFFFU);
    CHECK(HasDxilEntry(View(counted), ShaderStage::Vertex, "vertexMain") == false);
}

TEST_CASE("DXIL scalar raster bindings match the complete PSV table", "[rhi][dxil]")
{
    namespace rhi = ludus::graphics::rhi;
    ContainerShape shape;
    shape.ResourceType = 2;
    shape.ResourceKind = 13;
    shape.ResourceLower = 3;
    shape.ResourceUpper = 3;
    rhi::internal::RasterLayout layout;
    layout.Count = 1;
    layout.DescriptorCount = 1;
    layout.Entries[0] = { .Binding = 3, .Kind = rhi::RasterBindingKind::UniformBuffer, .MinSize = 16 };
    const auto matches = [&](const ContainerShape& candidate) {
        const Array<uint8> bytes = MakeContainer(candidate);
        return rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout);
    };
    CHECK(matches(shape) == true);
    // D6c: the owned deferred/clustered ABIs bind slots a stage does not read.
    layout.Count = 2;
    layout.Entries[1] = { .Binding = 4, .Kind = rhi::RasterBindingKind::Texture2D };
    CHECK(matches(shape) == true);
    layout.Count = 1;
    SECTION("wrong register space")
    {
        shape.ResourceSpace = 1;
    }
    SECTION("wrong category")
    {
        shape.ResourceType = 3;
    }
    SECTION("wrong dimension")
    {
        shape.ResourceKind = 2;
    }
    SECTION("wrong slot")
    {
        shape.ResourceLower = 2;
        shape.ResourceUpper = 2;
    }
    SECTION("descriptor array")
    {
        shape.ResourceUpper = 4;
    }
    SECTION("extra native binding")
    {
        layout.Count = 0;
    }
    SECTION("runtime array")
    {
        layout.Entries[0].IsRuntimeSized = true;
    }
    CHECK(matches(shape) == false);
}

TEST_CASE("DXIL PSV resource kinds distinguish sampled dimensions and samplers", "[rhi][dxil]")
{
    namespace rhi = ludus::graphics::rhi;
    constexpr usize KIND_COUNT = 6;
    const ludus::foundation::StaticArray<rhi::RasterBindingKind, KIND_COUNT> kinds{
        rhi::RasterBindingKind::Texture2D,
        rhi::RasterBindingKind::TextureDepth2D,
        rhi::RasterBindingKind::Texture2DArray,
        rhi::RasterBindingKind::TextureCube,
        rhi::RasterBindingKind::Texture3D,
        rhi::RasterBindingKind::Sampler};
    // A depth aspect reaches DXIL as Texture2D<float>, so it shares the Texture2D resource kind.
    const ludus::foundation::StaticArray<uint32, KIND_COUNT> nativeKinds{2, 2, 7, 5, 4, 14};
    for (usize index = 0; index < nativeKinds.GetSize(); ++index)
    {
        ContainerShape shape;
        shape.ResourceType = kinds[index] == rhi::RasterBindingKind::Sampler ? 1 : 3;
        shape.ResourceKind = nativeKinds[index];
        const Array<uint8> bytes = MakeContainer(shape);
        rhi::internal::RasterLayout layout;
        layout.Count = 1;
        layout.DescriptorCount = 1;
        layout.Entries[0].Kind = kinds[index];
        CHECK(rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout) == true);
        layout.Entries[0].Kind = rhi::RasterBindingKind::StorageRead;
        CHECK(rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout) == false);
    }
}

TEST_CASE("DXIL PSV validates compute workgroups and structured access", "[rhi][dxil]")
{
    namespace rhi = ludus::graphics::rhi;
    ContainerShape shape;
    shape.ProgramKind = COMPUTE_KIND;
    shape.ValidationKind = COMPUTE_KIND;
    shape.Entry = "ComputeMain";
    shape.Threads = {8, 4, 2};
    shape.ResourceType = 8;
    shape.ResourceKind = 12;
    Array<uint8> bytes = MakeContainer(shape);
    CHECK(HasDxilEntry(ludus::foundation::MakeSpan(bytes), ShaderStage::Compute, "ComputeMain") == true);
    CHECK(rhi::internal::HasDxilWorkgroupSize(ludus::foundation::MakeSpan(bytes),
                                              ludus::foundation::MakeSpan(shape.Threads)) == true);
    const WorkgroupSize wrongThreads{4, 8, 2};
    CHECK(rhi::internal::HasDxilWorkgroupSize(ludus::foundation::MakeSpan(bytes),
                                              ludus::foundation::MakeSpan(wrongThreads)) == false);
    CHECK(rhi::internal::HasDxilWorkgroupSize(ludus::foundation::MakeSpan(bytes), {}) == false);

    rhi::internal::RasterLayout layout;
    layout.Count = 1;
    layout.DescriptorCount = 1;
    layout.Entries[0] =
    {
        .Kind = rhi::RasterBindingKind::StorageReadWrite,
        .Visibility = rhi::RasterVisibility::Compute,
        .MinSize = sizeof(uint32),
    };
    CHECK(rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout) == true);
    layout.Entries[0].Kind = rhi::RasterBindingKind::StorageRead;
    CHECK(rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout) == false);
    shape.ResourceType = 5;
    bytes = MakeContainer(shape);
    CHECK(rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout) == true);
    shape.ValidationKind = VERTEX_KIND;
    bytes = MakeContainer(shape);
    CHECK(rhi::internal::HasDxilWorkgroupSize(ludus::foundation::MakeSpan(bytes),
                                              ludus::foundation::MakeSpan(shape.Threads)) == false);
}

TEST_CASE("DXIL PSV separates raw byte-address storage from structured storage", "[rhi][dxil]")
{
    namespace rhi = ludus::graphics::rhi;
    // PSVResourceType and PSVResourceKind values of DxilPipelineStateValidation.h.
    constexpr uint32 RAW_SRV_TYPE = 4;
    constexpr uint32 STRUCTURED_SRV_TYPE = 5;
    constexpr uint32 RAW_UAV_TYPE = 7;
    constexpr uint32 STRUCTURED_UAV_TYPE = 8;
    constexpr uint32 RAW_BUFFER_KIND = 11;
    constexpr uint32 STRUCTURED_BUFFER_KIND = 12;
    // A record above the DXIL structured stride limit, which only a raw view can address.
    constexpr usize OVERSIZED_RECORD_BYTES = 9232;
    REQUIRE(OVERSIZED_RECORD_BYTES > rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES);
    struct StorageCase final
    {
        rhi::RasterBindingKind Kind = rhi::RasterBindingKind::StorageRead;
        uint32 RawType = 0;
        uint32 StructuredType = 0;
    };
    constexpr usize CASE_COUNT = 2;
    const ludus::foundation::StaticArray<StorageCase, CASE_COUNT> cases{{
        {rhi::RasterBindingKind::StorageRead, RAW_SRV_TYPE, STRUCTURED_SRV_TYPE},
        {rhi::RasterBindingKind::StorageReadWrite, RAW_UAV_TYPE, STRUCTURED_UAV_TYPE},
    }};
    for (const StorageCase& storage : cases)
    {
        ContainerShape shape;
        shape.ProgramKind = COMPUTE_KIND;
        shape.ValidationKind = COMPUTE_KIND;
        shape.Entry = "ComputeMain";
        rhi::internal::RasterLayout layout;
        layout.Count = 1;
        layout.DescriptorCount = 1;
        layout.Entries[0] =
        {
            .Kind = storage.Kind,
            .Visibility = rhi::RasterVisibility::Compute,
            .MinSize = OVERSIZED_RECORD_BYTES,
            .IsByteAddressed = true,
        };
        const auto matches = [&](uint32 type, uint32 kind) {
            shape.ResourceType = type;
            shape.ResourceKind = kind;
            const Array<uint8> bytes = MakeContainer(shape);
            return rhi::internal::HasDxilBindings(ludus::foundation::MakeSpan(bytes), layout);
        };
        CHECK(matches(storage.RawType, RAW_BUFFER_KIND) == true);
        CHECK(matches(storage.StructuredType, STRUCTURED_BUFFER_KIND) == false);
        CHECK(matches(storage.RawType, STRUCTURED_BUFFER_KIND) == false);
        CHECK(matches(storage.StructuredType, RAW_BUFFER_KIND) == false);
        // A raw view of the other access never satisfies the binding.
        const uint32 otherRawType = storage.RawType == RAW_SRV_TYPE ? RAW_UAV_TYPE : RAW_SRV_TYPE;
        CHECK(matches(otherRawType, RAW_BUFFER_KIND) == false);

        layout.Entries[0].IsByteAddressed = false;
        layout.Entries[0].MinSize = rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES;
        CHECK(matches(storage.StructuredType, STRUCTURED_BUFFER_KIND) == true);
        CHECK(matches(storage.RawType, RAW_BUFFER_KIND) == false);
    }
}

TEST_CASE("DXIL vertex input semantics are bounded and preserve failed outputs", "[rhi][dxil]")
{
    using ludus::graphics::rhi::internal::DxilVertexInput;
    using ludus::graphics::rhi::internal::ReadDxilVertexInput;
    // One ISG1 signature element, followed by its semantic string.
    Array<uint8> bytes;
    AppendCode(bytes, "DXBC");
    for (usize index = 0; index < 16; ++index)
    {
        bytes.Add(0);
    }
    AppendUint32(bytes, 1);
    AppendUint32(bytes, 0);
    AppendUint32(bytes, 1);
    AppendUint32(bytes, 36);
    AppendCode(bytes, "ISG1");
    AppendUint32(bytes, 49);
    AppendUint32(bytes, 1);  // count
    AppendUint32(bytes, 8);  // record offset
    AppendUint32(bytes, 0);  // stream
    AppendUint32(bytes, 40); // name offset
    AppendUint32(bytes, 7);  // semantic index (not the native register)
    AppendUint32(bytes, 0);  // user semantic
    AppendUint32(bytes, 3);  // Float32 component type
    AppendUint32(bytes, 2);  // native register
    AppendUint32(bytes, 15); // mask
    AppendUint32(bytes, 0);  // precision
    AppendCode(bytes, "TEXCOORD");
    bytes.Add(0);
    WriteUint32(bytes, CONTAINER_SIZE_OFFSET, static_cast<uint32>(bytes.GetSize()));
    DxilVertexInput input;
    REQUIRE(ReadDxilVertexInput(View(bytes), 2, input) == true);
    CHECK(std::string_view(input.NameOrNull) == "TEXCOORD");
    CHECK(input.Index == 7);
    const char* original = input.NameOrNull;
    uint32 location = 2;
    SECTION("Missing register")
    {
        location = 1;
    }
    SECTION("Unterminated name")
    {
        bytes[bytes.GetSize() - 1] = 'x';
    }
    SECTION("Name points into the record")
    {
        WriteUint32(bytes, 56, 8);
    }
    SECTION("Name lies beyond the part")
    {
        WriteUint32(bytes, 56, 49);
    }
    SECTION("Count exceeds payload")
    {
        WriteUint32(bytes, 44, 2);
    }
    SECTION("Truncated part")
    {
        WriteUint32(bytes, 40, 100);
    }
    SECTION("Record overlaps signature header")
    {
        WriteUint32(bytes, 48, 0);
    }
    SECTION("Built-in input cannot become vertex data")
    {
        WriteUint32(bytes, 64, 1);
    }
    SECTION("Wrong signature part")
    {
        bytes[36] = 'O';
    }
    CHECK(ReadDxilVertexInput(View(bytes), location, input) == false);
    CHECK(input.NameOrNull == original);
    CHECK(input.Index == 7);
}

TEST_CASE("DXIL feature admission reads both doubles flags and rejects missing feature data",
          "[rhi][dxil][shader-float64]")
{
    namespace rhi = ludus::graphics::rhi;
    rhi::StartupInfo startup;
    startup.SelectedBackend = rhi::Backend::Direct3D12;
    rhi::ShaderDescription shader;
    const Array<uint8> missing = MakeContainer({});
    shader.Dxil = missing;
    CHECK(rhi::internal::CheckShaderFeatures(shader, startup) == rhi::RasterStatus::InvalidDescription);
    constexpr usize FLAG_COUNT = 5;
    constexpr ludus::foundation::StaticArray<uint32, FLAG_COUNT> FLAGS{0, 1, 0x20, 0x21, 0x8000};
    for (uint32 flags : FLAGS)
    {
        const Array<uint8> bytes = MakeContainer({ .FeatureFlags = flags, .HasFeaturePart = true });
        shader.Dxil = bytes;
        startup.Capabilities.HasShaderFloat64 = false;
        const rhi::RasterStatus expected =
            flags == 0 || flags == 0x8000 ? rhi::RasterStatus::Ready : rhi::RasterStatus::Unsupported;
        CHECK(rhi::internal::CheckShaderFeatures(shader, startup) == expected);
        startup.Capabilities.HasShaderFloat64 = true;
        CHECK(rhi::internal::CheckShaderFeatures(shader, startup) == rhi::RasterStatus::Ready);
    }
}
