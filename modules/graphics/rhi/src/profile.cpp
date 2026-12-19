#include <ludus/foundation/containers/static_array.hpp>

#include "internal/owner.h"
#include "internal/profile.h"
#include "internal/raster.h"
#include "internal/storage.h"

namespace ludus::graphics::rhi::internal
{
using namespace foundation;
namespace
{
bool Any(const TextureUses& uses) noexcept
{
    return uses.Sampled || uses.Filterable || uses.ColorAttachment || uses.Blendable || uses.Storage ||
           uses.CopySource || uses.CopyDestination;
}
} // namespace
bool ValidProfileRequirements(const DeviceProfileRequirements& requirements) noexcept
{
    if (requirements.FormatCount > RASTER_FORMAT_COUNT)
    {
        return false;
    }
    for (uint32 i = 0; i < requirements.FormatCount; ++i)
    {
        const FormatRequirement& entry = requirements.Formats[i];
        if (static_cast<uint8>(entry.Format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm) ||
            Any(entry.Uses) == false ||
            (entry.RequiresUnalignedBlockExtents == true &&
             (CompressedTexture(entry.Format) == false || entry.Uses.Sampled == false)) ||
            static_cast<uint8>(entry.Dimension) > static_cast<uint8>(TextureDimension::D3) ||
            ((entry.Uses.ColorAttachment || entry.Uses.Blendable) && entry.Dimension == TextureDimension::D3) ||
            (entry.Dimension == TextureDimension::D2 && entry.MinDepthOrLayers > 1) ||
            (entry.Dimension == TextureDimension::Cube && entry.MinDepthOrLayers > 6) || entry.MinMipLevels == 0 ||
            entry.SampleCount == 0 || entry.SampleCount > 64 || (entry.SampleCount & (entry.SampleCount - 1)) != 0 ||
            (entry.SampleCount != 1 && entry.Uses.ColorAttachment == false && entry.Uses.Blendable == false))
        {
            return false;
        }
        for (uint32 j = 0; j < i; ++j)
        {
            if (entry.Format == requirements.Formats[j].Format)
            {
                return false;
            }
        }
    }
    return true;
}
bool NeedsRaster(const DeviceProfileRequirements& requirements) noexcept
{
    const RasterRequirements& r = requirements.Raster;
    return requirements.FormatCount != 0 || r.MinBufferSize != 0 || r.MinTextureDimension2D != 0 ||
           r.MaxUniformOffsetAlignment != 0 || r.MinUniformRange != 0 || r.MinResourcesPerKind != 0 ||
           r.MinDrawsPerFrame != 0 || r.MinBindings != 0 || r.MinVertexBuffers != 0 || r.MinVertexAttributes != 0 ||
           r.MinVertexStride != 0 || r.MinColorAttachments != 0 || r.MinTextureLayers != 0 ||
           r.MinTextureUploadBytes != 0 || r.MinUniformBindings != 0 || r.MinTextureBindings != 0 ||
           r.MinSamplerBindings != 0 || r.MinUniformBindingsPerSet != 0 || r.MinSamplerBindingsPerSet != 0;
}
bool NeedsCompute(const DeviceProfileRequirements& requirements) noexcept
{
    const ComputeRequirements& c = requirements.Compute;
    if (c.MinStorageRange != 0 || c.MaxStorageOffsetAlignment != 0 || c.MinWorkgroupInvocations != 0 ||
        c.MinStorageBindings != 0)
    {
        return true;
    }
    for (usize i = 0; i < 3; ++i)
    {
        if (c.MinWorkgroupSize[i] != 0 || c.MinDispatch[i] != 0)
        {
            return true;
        }
    }
    return false;
}
ProfileDiagnostic CheckProfile(const DeviceProfileRequirements& requirements, const DeviceProfile& profile) noexcept
{
    if (requirements.Raster.MinBufferSize != 0 && requirements.Raster.MinBufferSize > profile.Raster.MaxBufferSize)
    {
        return
        {
            .Requirement = ProfileRequirement::BufferSize,
            .Requested = requirements.Raster.MinBufferSize,
            .Available = profile.Raster.MaxBufferSize,
        };
    }
    if (requirements.Raster.MinTextureDimension2D != 0 &&
        requirements.Raster.MinTextureDimension2D > profile.Raster.MaxTextureDimension2D)
    {
        return
        {
            .Requirement = ProfileRequirement::TextureDimension,
            .Requested = requirements.Raster.MinTextureDimension2D,
            .Available = profile.Raster.MaxTextureDimension2D,
        };
    }
    if (requirements.Raster.MaxUniformOffsetAlignment != 0 &&
        (profile.Raster.UniformOffsetAlignment == 0 ||
         profile.Raster.UniformOffsetAlignment > requirements.Raster.MaxUniformOffsetAlignment))
    {
        return
        {
            .Requirement = ProfileRequirement::UniformAlignment,
            .Requested = requirements.Raster.MaxUniformOffsetAlignment,
            .Available = profile.Raster.UniformOffsetAlignment,
        };
    }
    if (requirements.Raster.MinUniformRange != 0 &&
        requirements.Raster.MinUniformRange > profile.Raster.MaxUniformRange)
    {
        return
        {
            .Requirement = ProfileRequirement::UniformRange,
            .Requested = requirements.Raster.MinUniformRange,
            .Available = profile.Raster.MaxUniformRange,
        };
    }
    if (requirements.Raster.MinResourcesPerKind != 0 &&
        requirements.Raster.MinResourcesPerKind > profile.Raster.ResourcesPerKind)
    {
        return
        {
            .Requirement = ProfileRequirement::ResourceCount,
            .Requested = requirements.Raster.MinResourcesPerKind,
            .Available = profile.Raster.ResourcesPerKind,
        };
    }
    if (requirements.Raster.MinDrawsPerFrame != 0 &&
        requirements.Raster.MinDrawsPerFrame > profile.Raster.DrawsPerFrame)
    {
        return
        {
            .Requirement = ProfileRequirement::DrawCount,
            .Requested = requirements.Raster.MinDrawsPerFrame,
            .Available = profile.Raster.DrawsPerFrame,
        };
    }
    if (requirements.Raster.MinBindings != 0 && requirements.Raster.MinBindings > profile.Interface.MaxBindings)
    {
        return
        {
            .Requirement = ProfileRequirement::BindingCount,
            .Requested = requirements.Raster.MinBindings,
            .Available = profile.Interface.MaxBindings,
        };
    }
    if (requirements.Raster.MinVertexBuffers != 0 &&
        requirements.Raster.MinVertexBuffers > profile.Interface.MaxVertexBuffers)
    {
        return
        {
            .Requirement = ProfileRequirement::VertexBufferCount,
            .Requested = requirements.Raster.MinVertexBuffers,
            .Available = profile.Interface.MaxVertexBuffers,
        };
    }
    if (requirements.Raster.MinVertexAttributes != 0 &&
        requirements.Raster.MinVertexAttributes > profile.Interface.MaxVertexAttributes)
    {
        return
        {
            .Requirement = ProfileRequirement::VertexAttributeCount,
            .Requested = requirements.Raster.MinVertexAttributes,
            .Available = profile.Interface.MaxVertexAttributes,
        };
    }
    if (requirements.Raster.MinVertexStride != 0 &&
        requirements.Raster.MinVertexStride > profile.Interface.MaxVertexStride)
    {
        return
        {
            .Requirement = ProfileRequirement::VertexStride,
            .Requested = requirements.Raster.MinVertexStride,
            .Available = profile.Interface.MaxVertexStride,
        };
    }
    if (requirements.Raster.MinColorAttachments != 0 &&
        requirements.Raster.MinColorAttachments > profile.Interface.MaxColorAttachments)
    {
        return
        {
            .Requirement = ProfileRequirement::ColorAttachmentCount,
            .Requested = requirements.Raster.MinColorAttachments,
            .Available = profile.Interface.MaxColorAttachments,
        };
    }
    if (requirements.Raster.MinTextureLayers != 0 &&
        requirements.Raster.MinTextureLayers > profile.Interface.MaxTextureLayers)
    {
        return
        {
            .Requirement = ProfileRequirement::TextureLayerCount,
            .Requested = requirements.Raster.MinTextureLayers,
            .Available = profile.Interface.MaxTextureLayers,
        };
    }
    if (requirements.Raster.MinTextureUploadBytes > profile.Raster.MaxTextureUploadBytes)
    {
        return
        {
            .Requirement = ProfileRequirement::TextureUploadBytes,
            .Requested = requirements.Raster.MinTextureUploadBytes,
            .Available = profile.Raster.MaxTextureUploadBytes,
        };
    }
    if (requirements.Raster.MinUniformBindings > profile.Binding.MaxUniformBuffersPerStage)
    {
        return
        {
            .Requirement = ProfileRequirement::UniformBindings,
            .Requested = requirements.Raster.MinUniformBindings,
            .Available = profile.Binding.MaxUniformBuffersPerStage,
        };
    }
    if (requirements.Raster.MinTextureBindings > profile.Binding.MaxSampledTexturesPerStage)
    {
        return
        {
            .Requirement = ProfileRequirement::TextureBindings,
            .Requested = requirements.Raster.MinTextureBindings,
            .Available = profile.Binding.MaxSampledTexturesPerStage,
        };
    }
    if (requirements.Raster.MinSamplerBindings > profile.Binding.MaxSamplersPerStage)
    {
        return
        {
            .Requirement = ProfileRequirement::SamplerBindings,
            .Requested = requirements.Raster.MinSamplerBindings,
            .Available = profile.Binding.MaxSamplersPerStage,
        };
    }
    if (requirements.Raster.MinUniformBindingsPerSet > profile.Binding.MaxUniformBuffersPerSet)
    {
        return
        {
            .Requirement = ProfileRequirement::UniformBindingsPerSet,
            .Requested = requirements.Raster.MinUniformBindingsPerSet,
            .Available = profile.Binding.MaxUniformBuffersPerSet,
        };
    }
    if (requirements.Raster.MinSamplerBindingsPerSet > profile.Binding.MaxSamplersPerSet)
    {
        return
        {
            .Requirement = ProfileRequirement::SamplerBindingsPerSet,
            .Requested = requirements.Raster.MinSamplerBindingsPerSet,
            .Available = profile.Binding.MaxSamplersPerSet,
        };
    }
    if (requirements.Compute.MinStorageRange != 0 &&
        requirements.Compute.MinStorageRange > profile.Compute.MaxStorageRange)
    {
        return
        {
            .Requirement = ProfileRequirement::StorageRange,
            .Requested = requirements.Compute.MinStorageRange,
            .Available = profile.Compute.MaxStorageRange,
        };
    }
    if (requirements.Compute.MaxStorageOffsetAlignment != 0 &&
        (profile.Compute.StorageOffsetAlignment == 0 ||
         profile.Compute.StorageOffsetAlignment > requirements.Compute.MaxStorageOffsetAlignment))
    {
        return
        {
            .Requirement = ProfileRequirement::StorageAlignment,
            .Requested = requirements.Compute.MaxStorageOffsetAlignment,
            .Available = profile.Compute.StorageOffsetAlignment,
        };
    }
    for (usize i = 0; i < 3; ++i)
    {
        if (requirements.Compute.MinWorkgroupSize[i] > profile.Compute.MaxWorkgroupSize[i])
        {
            return
            {
                .Requirement = ProfileRequirement::WorkgroupSize,
                .Axis = static_cast<uint32>(i),
                .Requested = requirements.Compute.MinWorkgroupSize[i],
                .Available = profile.Compute.MaxWorkgroupSize[i],
            };
        }
    }
    if (requirements.Compute.MinWorkgroupInvocations > profile.Compute.MaxWorkgroupInvocations)
    {
        return
        {
            .Requirement = ProfileRequirement::WorkgroupInvocations,
            .Requested = requirements.Compute.MinWorkgroupInvocations,
            .Available = profile.Compute.MaxWorkgroupInvocations,
        };
    }
    for (usize i = 0; i < 3; ++i)
    {
        if (requirements.Compute.MinDispatch[i] > profile.Compute.MaxDispatch[i])
        {
            return
            {
                .Requirement = ProfileRequirement::DispatchCount,
                .Axis = static_cast<uint32>(i),
                .Requested = requirements.Compute.MinDispatch[i],
                .Available = profile.Compute.MaxDispatch[i],
            };
        }
    }
    if (requirements.Compute.MinStorageBindings > profile.Compute.MaxStorageBindings)
    {
        return
        {
            .Requirement = ProfileRequirement::StorageBindings,
            .Requested = requirements.Compute.MinStorageBindings,
            .Available = profile.Compute.MaxStorageBindings,
        };
    }
    for (uint32 i = 0; i < requirements.FormatCount; ++i)
    {
        const FormatRequirement& request = requirements.Formats[i];
        const FormatCapabilities& format = profile.Formats[static_cast<usize>(request.Format)];
        if (request.RequiresUnalignedBlockExtents == true && format.HasUnalignedBlockExtents == false)
        {
            return
            {
                .Requirement = ProfileRequirement::UnalignedBlockExtents,
                .Format = request.Format,
                .Requested = 1,
            };
        }
        if (request.Uses.Sampled && format.Uses.Sampled == false)
        {
            return { .Requirement = ProfileRequirement::Sampled, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.Filterable && format.Uses.Filterable == false)
        {
            return { .Requirement = ProfileRequirement::Filterable, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.ColorAttachment && format.Uses.ColorAttachment == false)
        {
            return { .Requirement = ProfileRequirement::ColorAttachment, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.Blendable && format.Uses.Blendable == false)
        {
            return { .Requirement = ProfileRequirement::Blendable, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.Storage && format.Uses.Storage == false)
        {
            return { .Requirement = ProfileRequirement::Storage, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.CopySource &&
            (format.Uses.CopySource == false || request.Dimension != TextureDimension::D2 || request.SampleCount != 1))
        {
            return { .Requirement = ProfileRequirement::CopySource, .Format = request.Format, .Requested = 1 };
        }
        if (request.Uses.CopyDestination && (format.Uses.CopyDestination == false ||
                                             request.Dimension != TextureDimension::D2 || request.SampleCount != 1))
        {
            return { .Requirement = ProfileRequirement::CopyDestination, .Format = request.Format, .Requested = 1 };
        }
        if (request.PartialViews && format.PartialViews == false)
        {
            return { .Requirement = ProfileRequirement::PartialViews, .Format = request.Format, .Requested = 1 };
        }
        if (request.AttachmentViews && format.AttachmentViews == false)
        {
            return { .Requirement = ProfileRequirement::AttachmentViews, .Format = request.Format, .Requested = 1 };
        }
        if (request.DepthSampled && format.DepthSampled == false)
        {
            return { .Requirement = ProfileRequirement::DepthSampled, .Format = request.Format, .Requested = 1 };
        }
        if (request.StencilAttachment && format.StencilAttachment == false)
        {
            return { .Requirement = ProfileRequirement::StencilAttachment, .Format = request.Format, .Requested = 1 };
        }
        if (request.StencilSampled && format.StencilSampled == false)
        {
            return { .Requirement = ProfileRequirement::StencilSampled, .Format = request.Format, .Requested = 1 };
        }
        const auto sampledLayers = request.Dimension == TextureDimension::D3 ? format.MaxDimension3D
                                   : request.Dimension == TextureDimension::Cube
                                       ? (format.MaxCubeDimension != 0 ? 6U : 0U)
                                       : format.MaxArrayLayers;
        const auto layers =
            (request.Uses.ColorAttachment || request.Uses.Blendable) && format.MaxAttachmentLayers < sampledLayers
                ? format.MaxAttachmentLayers
                : sampledLayers;
        if (request.MinDepthOrLayers > layers)
        {
            return
            {
                .Requirement = ProfileRequirement::TextureLayerCount,
                .Format = request.Format,
                .Requested = request.MinDepthOrLayers,
                .Available = layers,
            };
        }
        const bool sampled = request.Uses.Sampled || request.Uses.Filterable;
        const bool attachment = request.Uses.ColorAttachment || request.Uses.Blendable;
        const uint32 sampledDimension = request.Dimension == TextureDimension::D3     ? format.MaxDimension3D
                                        : request.Dimension == TextureDimension::Cube ? format.MaxCubeDimension
                                        : request.Dimension == TextureDimension::D2Array && format.MaxArrayLayers < 2
                                            ? 0U
                                            : format.MaxSampledDimension2D;
        if (sampled && sampledDimension == 0)
        {
            return { .Requirement = ProfileRequirement::FormatDimension, .Format = request.Format, .Requested = 1 };
        }
        uint32 dimension = sampled ? sampledDimension : format.MaxAttachmentDimension2D;
        const auto attachmentDimension = request.Dimension == TextureDimension::Cube ? format.MaxAttachmentCubeDimension
                                                                                     : format.MaxAttachmentDimension2D;
        if (attachment && attachmentDimension == 0)
        {
            return { .Requirement = ProfileRequirement::FormatDimension, .Format = request.Format, .Requested = 1 };
        }
        if (attachment && attachmentDimension < dimension)
        {
            dimension = attachmentDimension;
        }
        if (request.MinDimension2D > dimension)
        {
            return
            {
                .Requirement = ProfileRequirement::FormatDimension,
                .Format = request.Format,
                .Requested = request.MinDimension2D,
                .Available = dimension,
            };
        }
        uint32 extentMips = 1;
        for (uint32 extent = sampledDimension; extent > 1; extent >>= 1U)
        {
            ++extentMips;
        }
        const uint32 sampledMips = format.MaxMipLevels < extentMips ? format.MaxMipLevels : extentMips;
        const uint32 mips = request.SampleCount > 1                                     ? 1
                            : attachment && format.MaxAttachmentMipLevels < sampledMips ? format.MaxAttachmentMipLevels
                                                                                        : sampledMips;
        if (request.MinMipLevels > mips)
        {
            return
            {
                .Requirement = ProfileRequirement::MipCount,
                .Format = request.Format,
                .Requested = request.MinMipLevels,
                .Available = mips,
            };
        }
        const auto sampleCounts =
            request.Dimension != TextureDimension::D2 || sampled || request.DepthSampled || request.StencilSampled
                ? format.SampleCounts & 1U
                : format.SampleCounts;
        if (attachment && (sampleCounts & request.SampleCount) == 0)
        {
            return
            {
                .Requirement = ProfileRequirement::SampleCount,
                .Format = request.Format,
                .Requested = request.SampleCount,
                .Available = sampleCounts,
            };
        }
    }
    return {};
}
foundation::usize GetResourceSizeLimit(foundation::uint64 nativeBytes) noexcept
{
    const foundation::uint64 hostMaximum = ~foundation::usize{0};
    return static_cast<foundation::usize>(nativeBytes < hostMaximum ? nativeBytes : hostMaximum);
}
DeviceProfile QueryDeviceProfile() noexcept
{
    DeviceProfile result;
    result.Raster = backend::RasterLimits();
    result.Storage = CurrentStorageLimits();
    if (result.Raster.ResourcesPerKind > result.Storage.ResourcesPerKind)
    {
        result.Raster.ResourcesPerKind = result.Storage.ResourcesPerKind;
    }
    if (result.Raster.DrawsPerFrame > result.Storage.DrawsPerFrame)
    {
        result.Raster.DrawsPerFrame = result.Storage.DrawsPerFrame;
    }
    if (result.Raster.MaxUniformRange < 16384)
    {
        return {};
    }
    result.Binding = backend::BindingLimits();
    result.Interface = {result.Binding.MaxBindings,
                        2,
                        result.Raster.MaxVertexAttributes,
                        backend::RasterVertexStrideLimit(),
                        backend::RasterColorAttachmentLimit(),
                        1};
    result.Compute = backend::ComputeLimits();
    result.RasterStorage = backend::RasterStorageLimits();
    // R12a commands extend the R4 indirect path, so they exist only with compute storage.
    result.Indirect = result.Compute.MaxStorageRange != 0 ? backend::IndirectLimits() : IndirectCapabilities{};
    result.Queues = backend::QueueLimits();
    // An asynchronous compute queue serves ordered compute graphs only.
    if (result.Compute.MaxStorageRange == 0)
    {
        result.Queues.AsyncComputeTopology = QueueTopology::Unavailable;
        result.Queues.AsyncCompute = {};
    }
    const bool hasStorageTextures =
        result.RasterStorage.MaxFragmentStorageTextures != 0 || result.RasterStorage.MaxComputeStorageTextures != 0;
    for (usize i = 0; i < RASTER_FORMAT_COUNT; ++i)
    {
        result.Formats[i] = backend::FormatLimits(static_cast<RasterFormat>(i));
        result.Formats[i].Uses.Storage = hasStorageTextures == true && result.Formats[i].Uses.Sampled == true &&
                                         IsStorageTextureFormat(static_cast<RasterFormat>(i)) == true;
        if (result.Formats[i].MaxArrayLayers > result.Interface.MaxTextureLayers)
        {
            result.Interface.MaxTextureLayers = result.Formats[i].MaxArrayLayers;
        }
    }
    result.Raster.HdrColor = result.Formats[static_cast<usize>(RasterFormat::Rgba16Float)].Uses.Blendable;
    return result;
}
FormatCapabilities PortableFormatLimits(RasterFormat format, const RasterCapabilities& limits) noexcept
{
    if (limits.MaxUniformRange < 16384 || limits.MaxTextureDimension2D == 0 ||
        static_cast<uint8>(format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm))
    {
        return {};
    }
    const bool hdr = format == RasterFormat::Rgba16Float;
    const bool attachment =
        CompressedTexture(format) == false &&
        ((hdr && limits.HdrColor) || format == RasterFormat::Rgba8Unorm || format == RasterFormat::Rgba8Srgb);
    uint32 levels = 1;
    for (uint32 extent = limits.MaxTextureDimension2D; extent > 1; extent /= 2)
    {
        ++levels;
    }
    return
    {
        .Uses =
        {
            .Sampled = true,
            .Filterable = true,
            .ColorAttachment = attachment,
            .Blendable = attachment,
            .CopySource = format == RasterFormat::Rgba8Unorm,
            .CopyDestination = format == RasterFormat::Rgba8Unorm,
        },
        .MaxSampledDimension2D = limits.MaxTextureDimension2D,
        .MaxAttachmentDimension2D = attachment ? limits.MaxTextureDimension2D : 0,
        .MaxMipLevels = levels < 16 ? levels : 16,
        .SampleCounts = attachment ? 1U : 0U,
        .MaxArrayLayers = 1,
    };
}
} // namespace ludus::graphics::rhi::internal

namespace ludus::graphics::rhi::internal
{
namespace
{
/// Copied optional binding requests, storage limits and storage accounting of one owner (R14c).
struct ProfileState final
{
    bool IsBindlessRequested = false;
    bool IsBindlessRequired = false;
    bool IsRuntimeTextureArrayRequested = false;
    bool IsRuntimeTextureArrayRequired = false;
    bool IsAsyncComputeQueueRequested = false;
    StorageLimits Limits;
    StorageUsage Usage;
    RasterStatus Failure = RasterStatus::CapacityExceeded;
#if defined(LUDUS_RHI_TEST_STORAGE)
    bool ShouldFailAllocation = false;
#endif
};
foundation::StaticArray<ProfileState, MAX_DEVICE_OWNERS> gProfileStates{};
/// The requests and storage accounting of the bound owner slot.
ProfileState& GetProfileState() noexcept
{
    return gProfileStates[GetBoundOwnerSlot()];
}
} // namespace
bool IsBindlessRequested() noexcept
{
    return GetProfileState().IsBindlessRequested;
}
bool IsBindlessRequired() noexcept
{
    return GetProfileState().IsBindlessRequired;
}
void SetBindlessRequest(bool isRequested, bool isRequired) noexcept
{
    GetProfileState().IsBindlessRequested = isRequested;
    GetProfileState().IsBindlessRequired = isRequired;
}
const StorageLimits& CurrentStorageLimits() noexcept
{
    return GetProfileState().Limits;
}
bool IsRuntimeTextureArrayRequested() noexcept
{
    return GetProfileState().IsRuntimeTextureArrayRequested;
}
bool IsRuntimeTextureArrayRequired() noexcept
{
    return GetProfileState().IsRuntimeTextureArrayRequired;
}
void SetRuntimeTextureArrayRequest(bool isRequested, bool isRequired) noexcept
{
    GetProfileState().IsRuntimeTextureArrayRequested = isRequested;
    GetProfileState().IsRuntimeTextureArrayRequired = isRequired;
}
bool IsAsyncComputeQueueRequested() noexcept
{
    return GetProfileState().IsAsyncComputeQueueRequested;
}
void SetAsyncComputeQueueRequest(bool isRequested) noexcept
{
    GetProfileState().IsAsyncComputeQueueRequested = isRequested;
}
bool ValidStorageLimits(const StorageLimits& limits) noexcept
{
    constexpr foundation::uint32 invalid = ~foundation::uint32{0};
    const foundation::uint32 counts[]{limits.ResourcesPerKind,
                                      limits.BindingDescriptors,
                                      limits.DescriptorsPerSet,
                                      limits.RayResourcesPerKind,
                                      limits.RayInstances,
                                      limits.DrawsPerFrame,
                                      limits.Batches,
                                      limits.DrawsPerPlan,
                                      limits.Graphs,
                                      limits.ResourcesPerGraph,
                                      limits.PassesPerGraph,
                                      limits.DependenciesPerGraph,
                                      limits.TransientTextures,
                                      limits.RasterPassStates,
                                      limits.Submissions};
    for (const auto count : counts)
    {
        if (count == 0 || count == invalid)
        {
            return false;
        }
    }
    return limits.HostBytes != 0 && limits.ResourceBytes != 0 && limits.TransferSlices > 0 &&
           limits.TransferSlices <= 4 && limits.TransferBytes >= 256 &&
           limits.TransferBytes <= foundation::usize{256} * 1024 && limits.TransferBytes % 4 == 0;
}
bool ConfigureStorage(const StorageLimits& limits) noexcept
{
    if (ValidStorageLimits(limits) == false || limits.HostBytes < GetProfileState().Usage.HostBytes ||
        limits.ResourceBytes < GetProfileState().Usage.ResourceBytes)
    {
        return false;
    }
    GetProfileState().Limits = limits;
    return true;
}
RasterStatus StorageFailure() noexcept
{
    return GetProfileState().Failure;
}
bool ReserveHostStorage(foundation::usize bytes) noexcept
{
#if defined(LUDUS_RHI_TEST_STORAGE)
    if (GetProfileState().ShouldFailAllocation)
    {
        GetProfileState().ShouldFailAllocation = false;
        GetProfileState().Failure = RasterStatus::OutOfMemory;
        return false;
    }
#endif
    GetProfileState().Failure = FrameOpen() ? RasterStatus::InvalidState : RasterStatus::CapacityExceeded;
    if (FrameOpen() || bytes > GetProfileState().Limits.HostBytes - GetProfileState().Usage.HostBytes)
    {
        return false;
    }
    GetProfileState().Usage.HostBytes += bytes;
    if (GetProfileState().Usage.HostBytes > GetProfileState().Usage.PeakHostBytes)
    {
        GetProfileState().Usage.PeakHostBytes = GetProfileState().Usage.HostBytes;
    }
    return true;
}
void ReleaseHostStorage(foundation::usize bytes) noexcept
{
    GetProfileState().Usage.HostBytes -= bytes;
}
void StorageAllocationFailed() noexcept
{
    GetProfileState().Failure = RasterStatus::OutOfMemory;
}
void StorageCapacityFailed() noexcept
{
    GetProfileState().Failure = RasterStatus::CapacityExceeded;
}
#if defined(LUDUS_RHI_TEST_STORAGE)
void FailNextStorageAllocation() noexcept
{
    GetProfileState().ShouldFailAllocation = true;
}
#endif
bool ReserveResourceStorage(foundation::uint64 bytes) noexcept
{
    GetProfileState().Failure = RasterStatus::CapacityExceeded;
    if (bytes > GetProfileState().Limits.ResourceBytes - GetProfileState().Usage.ResourceBytes)
    {
        return false;
    }
    GetProfileState().Usage.ResourceBytes += bytes;
    if (GetProfileState().Usage.ResourceBytes > GetProfileState().Usage.PeakResourceBytes)
    {
        GetProfileState().Usage.PeakResourceBytes = GetProfileState().Usage.ResourceBytes;
    }
    return true;
}
void ReleaseResourceStorage(foundation::uint64 bytes) noexcept
{
    GetProfileState().Usage.ResourceBytes -= bytes;
}
StorageUsage CurrentStorageUsage() noexcept
{
    return GetProfileState().Usage;
}
} // namespace ludus::graphics::rhi::internal
