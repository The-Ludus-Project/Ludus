#include "kernel_bindings.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/graphics/render_graph_cpu/executor.hpp>

#include "shader_abi.hpp"
#include "texel_codec.hpp"

#include <cstring>

namespace ludus::graphics::render_graph_cpu::internal
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;
using ResourceView = CpuResourceStoreAccess::ResourceView;

namespace
{
constexpr usize RAW_BUFFER_WORD_BYTES = 4;
constexpr uint32 NO_SCRATCH = static_cast<uint32>(-1);

[[nodiscard]] bool IsBuffer(CpuParameterKind kind) noexcept
{
    return kind == CpuParameterKind::ConstantBuffer || kind == CpuParameterKind::StructuredBuffer ||
           kind == CpuParameterKind::ByteAddressBuffer;
}

/// Bytes that a buffer binding exposes. A zero extent selects the rest of the buffer.
[[nodiscard]] usize GetBoundBytes(const CpuPassBinding& binding, usize resourceBytes) noexcept
{
    return binding.ByteExtent == 0 ? resourceBytes - binding.ByteOffset : binding.ByteExtent;
}

[[nodiscard]] bool IsBufferRangeValid(const CpuParameterRecord& parameter,
                                      const CpuPassBinding& binding,
                                      const ResourceView& resource) noexcept
{
    if (resource.IsTexture == true || binding.ByteOffset % CPU_BINDING_ALIGNMENT != 0 ||
        binding.ByteOffset >= resource.ByteExtent || binding.ByteExtent > resource.ByteExtent - binding.ByteOffset)
    {
        return false;
    }
    const usize boundBytes = GetBoundBytes(binding, resource.ByteExtent);
    if (parameter.Kind == CpuParameterKind::ConstantBuffer)
    {
        return boundBytes >= parameter.ElementStride;
    }
    const usize unit =
        parameter.Kind == CpuParameterKind::StructuredBuffer ? parameter.ElementStride : RAW_BUFFER_WORD_BYTES;
    return boundBytes % unit == 0;
}

[[nodiscard]] bool IsTextureBindingValid(const CpuParameterRecord& parameter,
                                         const CpuPassBinding& binding,
                                         const ResourceView& resource) noexcept
{
    const CpuTextureFormat format = resource.Texture.Format;
    if (resource.IsTexture == false || binding.ByteOffset != 0 || binding.ByteExtent != 0 ||
        GetComponentType(format) != parameter.Component)
    {
        return false;
    }
    if (parameter.Kind == CpuParameterKind::StorageTexture2D && format == CpuTextureFormat::Depth32Float)
    {
        return false;
    }
    return parameter.Format == CpuTextureFormat::Unknown || parameter.Format == format;
}

[[nodiscard]] bool IsSamplerBindingValid(const CpuPassBinding& binding) noexcept
{
    const CpuSamplerDescription& sampler = binding.Sampler;
    return binding.Resource == CpuResource{} && binding.ReadVersion == CPU_NO_VERSION &&
           binding.WriteVersion == CPU_NO_VERSION && binding.ByteOffset == 0 && binding.ByteExtent == 0 &&
           sampler.Filter <= CpuSamplerFilter::Linear && sampler.MipFilter <= CpuSamplerMipFilter::Linear &&
           sampler.HorizontalAddress <= CpuSamplerAddress::Repeat &&
           sampler.VerticalAddress <= CpuSamplerAddress::Repeat &&
           foundation::math::IsFinite(sampler.MinimumLevel) == true &&
           foundation::math::IsFinite(sampler.MaximumLevel) == true && sampler.MinimumLevel <= sampler.MaximumLevel;
}

[[nodiscard]] CpuGraphStatus ValidateBinding(const CpuResourceStore& store,
                                             const CpuParameterRecord& parameter,
                                             const CpuPassBinding& binding) noexcept
{
    if (parameter.Kind == CpuParameterKind::Sampler)
    {
        return IsSamplerBindingValid(binding) == true ? CpuGraphStatus::Success : CpuGraphStatus::InvalidBinding;
    }
    ResourceView resource;
    if (CpuResourceStoreAccess::FindResource(store, binding.Resource, resource) == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    const bool isWritten = parameter.Access == CpuResourceAccess::ReadWrite;
    const bool hasRequiredVersion =
        isWritten == true ? binding.WriteVersion != CPU_NO_VERSION
                          : binding.ReadVersion != CPU_NO_VERSION && binding.WriteVersion == CPU_NO_VERSION;
    const bool isShapeValid = IsBuffer(parameter.Kind) == true ? IsBufferRangeValid(parameter, binding, resource)
                                                               : IsTextureBindingValid(parameter, binding, resource);
    return hasRequiredVersion == true && isShapeValid == true ? CpuGraphStatus::Success
                                                              : CpuGraphStatus::InvalidBinding;
}
} // namespace

CpuGraphStatus PlanKernelReads(CpuResourceStore& inoutStore,
                               const CpuKernel& kernel,
                               BorrowedView<const CpuPassBinding> bindings,
                               uint32& outFailedBinding) noexcept
{
    outFailedBinding = CPU_NO_INDEX;
    uint32 index = 0;
    for (const CpuParameterRecord& parameter : kernel.GetParameters())
    {
        if (IsCpuStageBuffer(parameter.Kind) == true)
        {
            continue;
        }
        if (index == bindings.GetSize())
        {
            return CpuGraphStatus::InvalidBinding;
        }
        const CpuPassBinding& binding = bindings[index];
        CpuGraphStatus status = ValidateBinding(inoutStore, parameter, binding);
        for (uint32 other = 0; other < index && status == CpuGraphStatus::Success; ++other)
        {
            const bool isWrittenTwice = binding.WriteVersion != CPU_NO_VERSION &&
                                        bindings[other].WriteVersion != CPU_NO_VERSION &&
                                        bindings[other].Resource == binding.Resource;
            status = isWrittenTwice == true ? CpuGraphStatus::InvalidBinding : status;
        }
        if (status == CpuGraphStatus::Success && binding.ReadVersion != CPU_NO_VERSION)
        {
            status = CpuResourceStoreAccess::PlanRead(inoutStore,
                                                      { .Resource = binding.Resource, .Version = binding.ReadVersion });
        }
        if (status != CpuGraphStatus::Success)
        {
            outFailedBinding = index;
            return status;
        }
        ++index;
    }
    return index == bindings.GetSize() ? CpuGraphStatus::Success : CpuGraphStatus::InvalidBinding;
}

CpuGraphStatus PlanKernelWrites(CpuResourceStore& inoutStore,
                                BorrowedView<const CpuPassBinding> bindings,
                                uint32& outFailedBinding) noexcept
{
    outFailedBinding = CPU_NO_INDEX;
    for (uint32 index = 0; index < bindings.GetSize(); ++index)
    {
        const CpuPassBinding& binding = bindings[index];
        if (binding.WriteVersion == CPU_NO_VERSION)
        {
            continue;
        }
        const CpuGraphStatus status = CpuResourceStoreAccess::PlanWrite(inoutStore,
                                                                        {
                                                                            .Resource = binding.Resource,
                                                                            .Version = binding.WriteVersion,
                                                                        });
        if (status != CpuGraphStatus::Success)
        {
            outFailedBinding = index;
            return status;
        }
    }
    return CpuGraphStatus::Success;
}

void EndKernelUses(CpuResourceStore& inoutStore, BorrowedView<const CpuPassBinding> bindings) noexcept
{
    for (const CpuPassBinding& binding : bindings)
    {
        if (binding.ReadVersion != CPU_NO_VERSION)
        {
            CpuResourceStoreAccess::EndUse(inoutStore,
                                           {
                                               .Resource = binding.Resource,
                                               .Version = binding.ReadVersion,
                                           });
        }
        if (binding.WriteVersion != CPU_NO_VERSION)
        {
            CpuResourceStoreAccess::EndUse(inoutStore,
                                           {
                                               .Resource = binding.Resource,
                                               .Version = binding.WriteVersion,
                                           });
        }
    }
}

void StoreGlobalSlot(GlobalBlock& inoutGlobals,
                     const CpuParameterRecord& parameter,
                     const void* address,
                     usize count) noexcept
{
    const ShaderBufferSlot slot{ .DataOrNull = address, .Count = count };
    LUDUS_ASSERT(parameter.GlobalBytes <= sizeof(slot) &&
                 parameter.GlobalOffset + parameter.GlobalBytes <= inoutGlobals.GetSize());
    std::memcpy(inoutGlobals.GetData() + parameter.GlobalOffset, &slot, parameter.GlobalBytes);
}

BoundKernel::BoundKernel(CpuResourceStore& inoutStore) noexcept : mStore(inoutStore)
{
    mScratch.Fill(NO_SCRATCH);
}

BoundKernel::~BoundKernel() noexcept
{
    for (const uint32 scratch : mScratch)
    {
        if (scratch != NO_SCRATCH)
        {
            CpuResourceStoreAccess::ReleaseScratch(mStore, scratch);
        }
    }
}

CpuGraphStatus BoundKernel::Bind(const CpuKernel& kernel,
                                 BorrowedView<const CpuPassBinding> bindings,
                                 uint32& outFailedBinding) noexcept
{
    uint32 index = 0;
    for (const CpuParameterRecord& parameter : kernel.GetParameters())
    {
        if (IsCpuStageBuffer(parameter.Kind) == true)
        {
            continue;
        }
        const CpuGraphStatus status = bindParameter(parameter, bindings[index], index);
        if (status != CpuGraphStatus::Success)
        {
            outFailedBinding = index;
            return status;
        }
        ++index;
    }
    return CpuGraphStatus::Success;
}

void BoundKernel::StoreTextures(const CpuKernel& kernel, BorrowedView<const CpuPassBinding> bindings) noexcept
{
    uint32 index = 0;
    for (const CpuParameterRecord& parameter : kernel.GetParameters())
    {
        if (IsCpuStageBuffer(parameter.Kind) == true)
        {
            continue;
        }
        if (mScratch[index] != NO_SCRATCH)
        {
            const CpuPassBinding& binding = bindings[index];
            ResourceView resource;
            LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(mStore, binding.Resource, resource) == true);
            EncodeStorageTexels(
                resource.Texture,
                parameter.ComponentCount,
                CpuResourceStoreAccess::GetScratch(mStore, mScratch[index]),
                CpuResourceStoreAccess::GetData(mStore,
                                                { .Resource = binding.Resource, .Version = binding.WriteVersion }));
        }
        ++index;
    }
}

GlobalBlock& BoundKernel::GetGlobals() noexcept
{
    return mGlobals;
}

CpuGraphStatus
BoundKernel::bindParameter(const CpuParameterRecord& parameter, const CpuPassBinding& binding, uint32 index) noexcept
{
    if (parameter.Kind == CpuParameterKind::Sampler)
    {
        StoreGlobalSlot(mGlobals, parameter, &binding.Sampler);
        return CpuGraphStatus::Success;
    }
    CpuResourceVersion version{ .Resource = binding.Resource, .Version = binding.ReadVersion };
    if (parameter.Access == CpuResourceAccess::ReadWrite)
    {
        version.Version = binding.WriteVersion;
        const CpuGraphStatus status = CpuResourceStoreAccess::BeginWrite(mStore, version, binding.ReadVersion);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    ResourceView resource;
    LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(mStore, binding.Resource, resource) == true);
    uint8* data = CpuResourceStoreAccess::GetData(mStore, version);
    if (parameter.Kind == CpuParameterKind::StorageTexture2D)
    {
        return bindStorageTexture(parameter, resource, data, index);
    }
    if (parameter.Kind == CpuParameterKind::Texture2D)
    {
        mSampledTextures[index].Bind(resource.Texture, data);
        // The kernel receives the interface address, not the address of the implementing view.
        StoreGlobalSlot(mGlobals, parameter, static_cast<const ShaderTexture*>(&mSampledTextures[index]));
        return CpuGraphStatus::Success;
    }
    data += binding.ByteOffset;
    if (parameter.Kind == CpuParameterKind::ConstantBuffer)
    {
        StoreGlobalSlot(mGlobals, parameter, data);
        return CpuGraphStatus::Success;
    }
    const usize boundBytes = GetBoundBytes(binding, resource.ByteExtent);
    StoreGlobalSlot(mGlobals, parameter, data, boundBytes / parameter.ElementStride);
    return CpuGraphStatus::Success;
}

CpuGraphStatus BoundKernel::bindStorageTexture(const CpuParameterRecord& parameter,
                                               const ResourceView& resource,
                                               const uint8* encoded,
                                               uint32 index) noexcept
{
    const CpuTextureDescription& texture = resource.Texture;
    usize scratchBytes = usize{texture.Width} * texture.Height;
    if (foundation::TryMultiply(scratchBytes, usize{parameter.ComponentCount} * sizeof(uint32), scratchBytes) == false)
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    const CpuGraphStatus status = CpuResourceStoreAccess::AcquireScratch(mStore, scratchBytes, mScratch[index]);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    uint8* texels = CpuResourceStoreAccess::GetScratch(mStore, mScratch[index]);
    DecodeStorageTexels(texture, parameter.ComponentCount, encoded, texels);
    mStorageTextures[index].Bind(texture, parameter.ComponentCount, texels);
    StoreGlobalSlot(mGlobals, parameter, static_cast<const ShaderTexture*>(&mStorageTextures[index]));
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::render_graph_cpu::internal
