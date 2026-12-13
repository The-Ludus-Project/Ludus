#include "internal/d3d12_device.h"
#include "internal/dxil_container.h"
#include "internal/raster.h"
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/raster.h>
#if defined(LUDUS_TEST_DXIL)
#    include "raster.h"
#endif

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace
{
struct ResourceDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    explicit ResourceDevice(rhi::StorageLimits limits = {})
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Storage = limits;
        REQUIRE(rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, Device, Surface) ==
                rhi::DeviceStatus::Ready);
    }
    ~ResourceDevice()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
    }
};
void RequireReady(rhi::DeviceHandle device, rhi::TextureHandle texture)
{
    REQUIRE(rhi::backend::d3d12::WaitForQueue() == true);
    REQUIRE(rhi::GetStatus(device, texture) == rhi::RasterStatus::Ready);
}
} // namespace

TEST_CASE("D4b admits required raster and compute on shader model 6", "[rhi][windows][d3a]")
{
    ResourceDevice owner;
    if (std::getenv("LUDUS_TEST_REQUIRE_WARP") != nullptr)
    {
        rhi::MeasurementAdapter adapter;
        REQUIRE(rhi::GetMeasurementAdapter(owner.Device, adapter) == rhi::RasterStatus::Ready);
        INFO(adapter.Name);
        REQUIRE(adapter.SoftwareKnown == true);
        REQUIRE(adapter.Software == true);
    }
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(owner.Device, information) == rhi::DeviceStatus::Ready);
    CHECK(information.Enabled.PortableRaster == true);
    CHECK(information.Enabled.IndirectRendering == information.Enabled.Compute);
    CHECK(information.Enabled.OrderedRasterGraph == true);
    CHECK(information.Profile.Raster.MaxBufferSize > 0);
    CHECK(information.Profile.Raster.DrawsPerFrame > 0);
    rhi::FormatCapabilities format;
    REQUIRE(rhi::GetFormatCapabilities(owner.Device, rhi::RasterFormat::Rgba8Unorm, format) ==
            rhi::RasterStatus::Ready);
    CHECK(format.Uses.Sampled == true);
    CHECK(format.Uses.ColorAttachment == true);
    CHECK(format.Uses.CopySource == true);
    CHECK(format.Uses.CopyDestination == true);
    REQUIRE(rhi::DestroyDevice(owner.Device) == rhi::DeviceStatus::Ready);
    owner.Surface = {};
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::StartupInfo failure;
    REQUIRE(rhi::CreateDevice({}, {}, description, owner.Device, owner.Surface, &failure) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::DestroyDevice(owner.Device) == rhi::DeviceStatus::Ready);
    owner.Surface = {};
    description.Required.Compute = true;
    description.Required.OrderedRasterGraph = true;
    REQUIRE(rhi::CreateDevice({}, {}, description, owner.Device, owner.Surface, &failure) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::GetDeviceInfo(owner.Device, information) == rhi::DeviceStatus::Ready);
    CHECK(information.Enabled.Compute == true);
    CHECK(information.Enabled.IndirectRendering == true);
    CHECK(information.Profile.Compute.MaxStorageBindings >= 4);
}

TEST_CASE("D6c attachment depth is sampled through a depth view; stencil loads stay unsupported", "[rhi][windows][d6c]")
{
    ResourceDevice owner;
    rhi::FormatCapabilities format;
    REQUIRE(rhi::GetFormatCapabilities(owner.Device, rhi::RasterFormat::Rgba8Unorm, format) ==
            rhi::RasterStatus::Ready);
    CHECK(format.DepthSampled == true);
    CHECK(format.StencilSampled == false);
    const bool hasStencil = GENERATE(false, true);
    if (hasStencil == true && format.StencilAttachment == false)
    {
        return;
    }
    constexpr uint32 EXTENT = 8;
    rhi::TextureDescription description;
    description.Width = EXTENT;
    description.Height = EXTENT;
    description.Attachment = true;
    description.Stencil = hasStencil;
    rhi::TextureHandle texture;
    REQUIRE(rhi::CreateTexture(owner.Device, description, {}, texture) == rhi::RasterStatus::Ready);
    rhi::TextureViewHandle depth;
    REQUIRE(rhi::CreateTextureView(owner.Device, texture, { .Aspect = rhi::TextureAspect::Depth }, depth) ==
            rhi::RasterStatus::Ready);
    rhi::TextureViewHandle stencil;
    CHECK(rhi::CreateTextureView(owner.Device, texture, { .Aspect = rhi::TextureAspect::Stencil }, stencil) !=
          rhi::RasterStatus::Ready);
    CHECK(rhi::Destroy(owner.Device, depth) == rhi::RasterStatus::Ready);
    CHECK(rhi::Destroy(owner.Device, texture) == rhi::RasterStatus::Ready);
}

TEST_CASE("D6c fragment stages read structured storage buffers and R12b admits fragment storage writes",
          "[rhi][windows][d6c]")
{
    // The deferred lighting resolve reads its mesh-light words and LTC table as structured SRVs
    // from a fragment stage. The portable contract admits that read; R12b also admits fragment
    // storage writes because Direct3D 12 reports HasFragmentStorageWrites.
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    constexpr usize ELEMENT_BYTES = sizeof(uint32) * 4;
    constexpr usize ELEMENT_COUNT = 4;
    constexpr uint32 STORAGE_BINDING = 3;
    StaticArray<uint8, ELEMENT_BYTES * ELEMENT_COUNT> bytes{};
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(device,
                              { .Role = rhi::BufferRole::Storage, .Size = bytes.GetSize() },
                              {bytes.GetData(), bytes.GetSize()},
                              buffer) == rhi::RasterStatus::Ready);
    const rhi::RasterBinding read
    {
        .Binding = STORAGE_BINDING,
        .Kind = rhi::RasterBindingKind::StorageRead,
        .Visibility = rhi::RasterVisibility::Fragment,
        .MinSize = ELEMENT_BYTES,
    };
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(device, {&read, 1}, layout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{ .Binding = STORAGE_BINDING, .Buffer = buffer, .Size = bytes.GetSize() };
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(device, layout, {&resource, 1}, set) == rhi::RasterStatus::Ready);
    rhi::RasterBinding write = read;
    write.Kind = rhi::RasterBindingKind::StorageReadWrite;
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    REQUIRE(information.Profile.RasterStorage.HasFragmentStorageWrites == true);
    rhi::BindingLayoutHandle writeLayout;
    CHECK(rhi::CreateBindingLayout(device, {&write, 1}, writeLayout) == rhi::RasterStatus::Ready);
    CHECK(rhi::Destroy(device, writeLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}

TEST_CASE("D4b structured strides reach the DXIL limit and larger records bind raw views", "[rhi][windows][d4b]")
{
    // Issue 2222: a structured view encodes its record stride, which DXIL bounds; a larger
    // record is declared byte-addressed and bound through raw R32 typeless views instead.
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 8,
                                  .Height = 8,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    constexpr uint32 STORAGE_BINDING = 0;
    rhi::RasterBinding structured
    {
        .Binding = STORAGE_BINDING,
        .Kind = rhi::RasterBindingKind::StorageReadWrite,
        .Visibility = rhi::RasterVisibility::Compute,
        .MinSize = rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES,
    };
    rhi::BindingLayoutHandle structuredLayout;
    REQUIRE(rhi::CreateBindingLayout(device, {&structured, 1}, structuredLayout) == rhi::RasterStatus::Ready);
    // One buffer of two limit-sized records serves a structured writer and reader.
    constexpr usize STRUCTURED_RECORD_COUNT = 2;
    Array<uint8> structuredBytes;
    REQUIRE(structuredBytes.TryResize(rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES * STRUCTURED_RECORD_COUNT) == true);
    rhi::BufferHandle structuredBuffer;
    REQUIRE(rhi::CreateBuffer(device,
                              { .Role = rhi::BufferRole::Storage, .Size = structuredBytes.GetSize() },
                              {structuredBytes.GetData(), structuredBytes.GetSize()},
                              structuredBuffer) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource structuredResource
    {
        .Binding = STORAGE_BINDING,
        .Buffer = structuredBuffer,
        .Size = structuredBytes.GetSize(),
    };
    rhi::BindingSetHandle structuredWriteSet;
    REQUIRE(rhi::CreateBindingSet(device, structuredLayout, {&structuredResource, 1}, structuredWriteSet) ==
            rhi::RasterStatus::Ready);
    structured.Kind = rhi::RasterBindingKind::StorageRead;
    rhi::BindingLayoutHandle structuredReadLayout;
    REQUIRE(rhi::CreateBindingLayout(device, {&structured, 1}, structuredReadLayout) == rhi::RasterStatus::Ready);
    rhi::BindingSetHandle structuredReadSet;
    REQUIRE(rhi::CreateBindingSet(device, structuredReadLayout, {&structuredResource, 1}, structuredReadSet) ==
            rhi::RasterStatus::Ready);
    // A range that splits a record has no structured element count.
    rhi::RasterBindingResource partial = structuredResource;
    partial.Size = structuredBytes.GetSize() - sizeof(uint32);
    rhi::BindingSetHandle rejectedSet;
    CHECK(rhi::CreateBindingSet(device, structuredReadLayout, {&partial, 1}, rejectedSet) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(rhi::GetStatus(device, rejectedSet) == rhi::RasterStatus::InvalidHandle);

    structured.MinSize = rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES + sizeof(uint32);
    rhi::BindingLayoutHandle rejectedLayout;
    CHECK(rhi::CreateBindingLayout(device, {&structured, 1}, rejectedLayout) == rhi::RasterStatus::Unsupported);
    structured.Kind = rhi::RasterBindingKind::StorageReadWrite;
    CHECK(rhi::CreateBindingLayout(device, {&structured, 1}, rejectedLayout) == rhi::RasterStatus::Unsupported);
    CHECK(rhi::GetStatus(device, rejectedLayout) == rhi::RasterStatus::InvalidHandle);

    constexpr usize OVERSIZED_RECORD_BYTES = 9232;
    rhi::RasterBinding write
    {
        .Binding = STORAGE_BINDING,
        .Kind = rhi::RasterBindingKind::StorageReadWrite,
        .Visibility = rhi::RasterVisibility::Compute,
        .MinSize = OVERSIZED_RECORD_BYTES,
        .IsByteAddressed = true,
    };
    rhi::RasterBinding read = write;
    read.Kind = rhi::RasterBindingKind::StorageRead;
    rhi::BindingLayoutHandle writeLayout;
    rhi::BindingLayoutHandle readLayout;
    REQUIRE(rhi::CreateBindingLayout(device, {&write, 1}, writeLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingLayout(device, {&read, 1}, readLayout) == rhi::RasterStatus::Ready);
    StaticArray<uint8, OVERSIZED_RECORD_BYTES> bytes{};
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(device,
                              { .Role = rhi::BufferRole::Storage, .Size = bytes.GetSize() },
                              {bytes.GetData(), bytes.GetSize()},
                              buffer) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{ .Binding = STORAGE_BINDING, .Buffer = buffer, .Size = bytes.GetSize() };
    rhi::BindingSetHandle writeSet;
    rhi::BindingSetHandle readSet;
    REQUIRE(rhi::CreateBindingSet(device, writeLayout, {&resource, 1}, writeSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, readLayout, {&resource, 1}, readSet) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, writeSet) == rhi::RasterStatus::Ready);
    CHECK(rhi::GetStatus(device, readSet) == rhi::RasterStatus::Ready);

    REQUIRE(rhi::Destroy(device, readSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, writeSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, readLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, writeLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, structuredReadSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, structuredWriteSet) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, structuredReadLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, structuredLayout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, structuredBuffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}
TEST_CASE("D3a binding snapshots retain native buffers and descriptors within configured limits", "[rhi][windows][d3a]")
{
    rhi::StorageLimits limits;
    limits.BindingDescriptors = 1;
    limits.DescriptorsPerSet = 1;
    ResourceDevice owner(limits);
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(owner.Device, information) == rhi::DeviceStatus::Ready);
    CHECK(information.Profile.Binding.MaxDescriptorsPerSet == 1);
    constexpr usize UNIFORM_BYTES = 16;
    StaticArray<uint8, UNIFORM_BYTES> bytes{};
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(owner.Device,
                              { .Role = rhi::BufferRole::Uniform, .Size = bytes.GetSize() },
                              {bytes.GetData(), bytes.GetSize()},
                              buffer) == rhi::RasterStatus::Ready);
    const rhi::RasterBinding binding
    {
        .Binding = 0,
        .Kind = rhi::RasterBindingKind::UniformBuffer,
        .MinSize = UNIFORM_BYTES,
    };
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(owner.Device, {&binding, 1}, layout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{ .Binding = 0, .Buffer = buffer, .Size = UNIFORM_BYTES };
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {&resource, 1}, set) == rhi::RasterStatus::Ready);
    rhi::BindingSetHandle rejected;
    CHECK(rhi::CreateBindingSet(owner.Device, layout, {&resource, 1}, rejected) == rhi::RasterStatus::CapacityExceeded);
    REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
    // One owner-wide resource heap and one sampler heap serve every set and outlive them.
    constexpr uint64 OWNER_HEAPS = 2;
    rhi::internal::DescriptorArenaUsage usage;
    REQUIRE(rhi::backend::GetDescriptorArenaUsage(usage) == true);
    CHECK(usage.ReservedDescriptors == 0);
    CHECK(usage.Pools == OWNER_HEAPS);

    // The next snapshot reuses the retired descriptor while the input handles are still live.
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {&resource, 1}, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::GetDescriptorArenaUsage(usage) == true);
    CHECK(usage.ReservedDescriptors == 1);
    CHECK(usage.Pools == OWNER_HEAPS);
    REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::GetDescriptorArenaUsage(usage) == true);
    CHECK(usage.ReservedDescriptors == 0);
}

TEST_CASE("D3D12 binding sets share owner-wide heaps and one descriptor per sampler", "[rhi][windows][d3a]")
{
    // More sampler bindings than one shader-visible sampler heap can hold: each set
    // references its sampler record's descriptor instead of copying it.
    constexpr uint32 SET_COUNT = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE + 1;
    rhi::StorageLimits limits;
    limits.ResourcesPerKind = SET_COUNT;
    limits.BindingDescriptors = SET_COUNT;
    ResourceDevice owner(limits);
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    const rhi::RasterBinding binding
    {
        .Binding = 0,
        .Kind = rhi::RasterBindingKind::Sampler,
    };
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(owner.Device, {&binding, 1}, layout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{ .Binding = 0, .Sampler = sampler };
    Array<rhi::BindingSetHandle> sets;
    REQUIRE(sets.TryResize(SET_COUNT) == true);
    for (rhi::BindingSetHandle& set : sets)
    {
        REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {&resource, 1}, set) == rhi::RasterStatus::Ready);
    }
    constexpr uint64 OWNER_HEAPS = 2;
    rhi::internal::DescriptorArenaUsage usage;
    REQUIRE(rhi::backend::GetDescriptorArenaUsage(usage) == true);
    CHECK(usage.Pools == OWNER_HEAPS);
    CHECK(usage.ReservedDescriptors == SET_COUNT);
    for (rhi::BindingSetHandle& set : sets)
    {
        REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
    }
    REQUIRE(rhi::Destroy(owner.Device, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, sampler) == rhi::RasterStatus::Ready);

    // Live sampler records are bounded by the shader-visible sampler heap.
    Array<rhi::SamplerHandle> samplers;
    REQUIRE(samplers.TryResize(D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE) == true);
    for (rhi::SamplerHandle& created : samplers)
    {
        REQUIRE(rhi::CreateSampler(owner.Device, {}, created) == rhi::RasterStatus::Ready);
    }
    rhi::SamplerHandle rejected;
    CHECK(rhi::CreateSampler(owner.Device, {}, rejected) == rhi::RasterStatus::CapacityExceeded);
    CHECK(rhi::GetStatus(owner.Device, rejected) == rhi::RasterStatus::InvalidHandle);
    for (rhi::SamplerHandle& created : samplers)
    {
        REQUIRE(rhi::Destroy(owner.Device, created) == rhi::RasterStatus::Ready);
    }
}

TEST_CASE("D3a resource exhaustion preserves outputs and permits reuse", "[rhi][windows][d3a]")
{
    rhi::StorageLimits limits;
    limits.ResourcesPerKind = 1;
    ResourceDevice owner(limits);
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateSampler(owner.Device, {}, sampler) == rhi::RasterStatus::Ready);
    rhi::SamplerHandle rejected;
    CHECK(rhi::CreateSampler(owner.Device, {}, rejected) == rhi::RasterStatus::CapacityExceeded);
    CHECK(rhi::GetStatus(owner.Device, rejected) == rhi::RasterStatus::InvalidHandle);
    REQUIRE(rhi::Destroy(owner.Device, sampler) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateSampler(owner.Device, {}, rejected) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, rejected) == rhi::RasterStatus::Ready);
    rhi::RasterBinding binding
    {
        .Kind = rhi::RasterBindingKind::UniformBuffer,
        .MinSize = 16,
        .HasDynamicOffset = true,
    };
    rhi::BindingLayoutHandle layout;
    CHECK(rhi::CreateBindingLayout(owner.Device, {&binding, 1}, layout) == rhi::RasterStatus::Unsupported);
    binding.HasDynamicOffset = false;
    binding.Count = 2;
    CHECK(rhi::CreateBindingLayout(owner.Device, {&binding, 1}, layout) == rhi::RasterStatus::Unsupported);
}

TEST_CASE("D3a uploads complete padded mip chains and retains sampled dependencies", "[rhi][windows][d3a]")
{
    ResourceDevice owner;
    const rhi::TextureDimension dimension = GENERATE(rhi::TextureDimension::D2,
                                                     rhi::TextureDimension::D2Array,
                                                     rhi::TextureDimension::Cube,
                                                     rhi::TextureDimension::D3);
    const rhi::RasterFormat format = GENERATE(rhi::RasterFormat::Rgba8Unorm,
                                              rhi::RasterFormat::Rgba8Srgb,
                                              rhi::RasterFormat::R8Unorm,
                                              rhi::RasterFormat::Rg8Unorm,
                                              rhi::RasterFormat::Rgba16Float,
                                              rhi::RasterFormat::Bc1RgbaUnorm,
                                              rhi::RasterFormat::Bc3RgbaUnorm,
                                              rhi::RasterFormat::Bc5RgUnorm);
    rhi::FormatCapabilities capabilities;
    if (rhi::GetFormatCapabilities(owner.Device, format, capabilities) == rhi::RasterStatus::Unsupported)
    {
        return;
    }
    if (dimension == rhi::TextureDimension::D3 && capabilities.MaxDimension3D == 0)
    {
        return;
    }
    constexpr usize MIP_COUNT = 2;
    rhi::TextureDescription description;
    description.Width = 8;
    description.Height = 8;
    description.Format = format;
    description.Dimension = dimension;
    description.DepthOrLayers = dimension == rhi::TextureDimension::Cube ? 6
                                : dimension == rhi::TextureDimension::D2 ? 1
                                                                         : 2;
    description.MipLevels = MIP_COUNT;
    StaticArray<rhi::TextureMipUpload, MIP_COUNT> mips{};
    usize total = 0;
    for (uint32 mip = 0; mip < MIP_COUNT; ++mip)
    {
        const usize rows = rhi::internal::TextureBlockRows(format, description.Height >> mip);
        const usize rowBytes = rhi::internal::TextureBlockRows(format, description.Width >> mip) *
                               rhi::internal::TextureBlockBytes(format);
        mips[mip] = { .Offset = total, .RowPitch = rowBytes + 16 };
        total += mips[mip].RowPitch * rows * rhi::internal::TextureSlices(description, mip);
    }
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(total) == true);
    for (usize index = 0; index < total; ++index)
    {
        bytes[index] = static_cast<uint8>(index);
    }
    rhi::TextureHandle texture;
    REQUIRE(rhi::CreateTexture(owner.Device,
                               description,
                               {
                                   .Bytes = {bytes.GetData(), bytes.GetSize()},
                                   .Mips = {mips.GetData(), mips.GetSize()},
                               },
                               texture) == rhi::RasterStatus::Pending);
    RequireReady(owner.Device, texture);
    rhi::TextureViewHandle view;
    REQUIRE(rhi::CreateTextureView(owner.Device, texture, view) == rhi::RasterStatus::Ready);
    rhi::SamplerHandle sampler;
    REQUIRE(rhi::CreateSampler(owner.Device,
                               { .Filter = rhi::RasterFilter::Linear, .MipFilter = rhi::RasterMipFilter::Linear },
                               sampler) == rhi::RasterStatus::Ready);
    constexpr usize BINDING_COUNT = 2;
    const StaticArray<rhi::RasterBinding, BINDING_COUNT> bindings{{
        { .Binding = 1, .Kind = rhi::internal::TextureBindingType(dimension) },
        { .Binding = 2, .Kind = rhi::RasterBindingKind::Sampler },
    }};
    const StaticArray<rhi::RasterBindingResource, BINDING_COUNT> resources{{
        { .Binding = 1, .Texture = view },
        { .Binding = 2, .Sampler = sampler },
    }};
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(owner.Device, {bindings.GetData(), bindings.GetSize()}, layout) ==
            rhi::RasterStatus::Ready);
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(owner.Device, layout, {resources.GetData(), resources.GetSize()}, set) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, texture) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, view) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, sampler) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetStatus(owner.Device, set) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, set) == rhi::RasterStatus::Ready);
}

TEST_CASE("D3a shutdown safely drains destroyed pending creation uploads", "[rhi][windows][d3a]")
{
    constexpr usize TEXEL_BYTES = 4;
    StaticArray<uint8, TEXEL_BYTES> bytes{};
    for (usize iteration = 0; iteration < 8; ++iteration)
    {
        ResourceDevice owner;
        rhi::TextureHandle texture;
        REQUIRE(rhi::CreateTexture(owner.Device,
                                   { .Width = 1, .Height = 1 },
                                   { .Bytes = {bytes.GetData(), bytes.GetSize()}, .RowPitch = TEXEL_BYTES },
                                   texture) == rhi::RasterStatus::Pending);
        REQUIRE(rhi::Destroy(owner.Device, texture) == rhi::RasterStatus::Ready);
    }
}
#if defined(LUDUS_TEST_DXIL)
TEST_CASE("D3a creates raster DXIL stages and rejects incompatible reflected bindings", "[rhi][windows][d3a][dxil]")
{
    ResourceDevice owner;
    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    REQUIRE(rhi::CreateRasterShader(owner.Device, ludus::shaders::raster::Vertex(), vertex) ==
            rhi::RasterStatus::Ready);
    rhi::RasterShaderDescription description = ludus::shaders::raster::Fragment();
    REQUIRE(rhi::CreateRasterShader(owner.Device, description, fragment) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, vertex) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, fragment) == rhi::RasterStatus::Ready);
    description.Bindings = {};
    description.UniformMembers = {};
    CHECK(rhi::CreateRasterShader(owner.Device, description, fragment) == rhi::RasterStatus::InvalidDescription);
    CHECK(rhi::GetStatus(owner.Device, fragment) == rhi::RasterStatus::InvalidHandle);
}
#endif

TEST_CASE("D3a failed staging admission releases resource budget and preserves output", "[rhi][windows][d3a]")
{
    constexpr usize LOGICAL_BYTES = 8;
    rhi::StorageLimits limits;
    limits.ResourceBytes = LOGICAL_BYTES + D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
    ResourceDevice owner(limits);
    StaticArray<uint8, LOGICAL_BYTES> bytes{};
    rhi::TextureHandle texture;
    CHECK(rhi::CreateTexture(owner.Device,
                             { .Width = 1, .Height = 2 },
                             { .Bytes = {bytes.GetData(), bytes.GetSize()}, .RowPitch = 4 },
                             texture) == rhi::RasterStatus::CapacityExceeded);
    CHECK(rhi::GetStatus(owner.Device, texture) == rhi::RasterStatus::InvalidHandle);
    rhi::BufferHandle buffer;
    REQUIRE(rhi::CreateBuffer(owner.Device,
                              { .Role = rhi::BufferRole::Vertex, .Size = LOGICAL_BYTES },
                              {bytes.GetData(), bytes.GetSize()},
                              buffer) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, buffer) == rhi::RasterStatus::Ready);
}
