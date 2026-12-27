#include "raster_pass.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include "kernel_bindings.hpp"
#include "store_access.hpp"
#include "texel_codec.hpp"
#include "triangle_setup.hpp"

namespace ludus::graphics::render_graph_cpu::internal
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
using ResourceView = CpuResourceStoreAccess::ResourceView;

namespace
{
constexpr usize ATTRIBUTE_ALIGNMENT = sizeof(float32);
/// One past the largest vertex, index or instance number.
constexpr uint64 ELEMENT_LIMIT = uint64{static_cast<uint32>(-1)} + 1U;

[[nodiscard]] CpuGraphStatus
FindAttachment(const CpuResourceStore& store, CpuResource resource, ResourceView& outView) noexcept
{
    if (CpuResourceStoreAccess::FindResource(store, resource, outView) == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    return outView.IsTexture == true && outView.Texture.LevelCount == 1 ? CpuGraphStatus::Success
                                                                        : CpuGraphStatus::InvalidBinding;
}

[[nodiscard]] bool IsColorAttachmentValid(const CpuColorAttachment& color,
                                          const CpuTextureDescription& texture,
                                          const CpuTextureDescription& depth) noexcept
{
    for (const float32 component : color.ClearColor)
    {
        if (foundation::math::IsFinite(component) == false)
        {
            return false;
        }
    }
    return color.WriteVersion != CPU_NO_VERSION && texture.Format != CpuTextureFormat::Depth32Float &&
           GetComponentType(texture.Format) == CpuComponentType::Float32 && texture.Width == depth.Width &&
           texture.Height == depth.Height;
}

[[nodiscard]] bool IsViewportValid(const CpuRectangle& viewport, const CpuTextureDescription& target) noexcept
{
    return viewport.Width != 0 && viewport.Height != 0 && viewport.X < target.Width && viewport.Y < target.Height &&
           viewport.Width <= target.Width - viewport.X && viewport.Height <= target.Height - viewport.Y;
}

[[nodiscard]] CpuGraphStatus ValidateTargets(const CpuResourceStore& store, const CpuRasterPass& pass) noexcept
{
    const CpuDepthAttachment& depth = pass.Depth;
    ResourceView depthView;
    CpuGraphStatus status = FindAttachment(store, depth.Resource, depthView);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    // The negated comparison also rejects NaN.
    if (depthView.Texture.Format != CpuTextureFormat::Depth32Float ||
        (depth.ReadVersion == CPU_NO_VERSION && depth.WriteVersion == CPU_NO_VERSION) ||
        (depth.ClearDepth >= 0 && depth.ClearDepth <= 1) == false)
    {
        return CpuGraphStatus::InvalidBinding;
    }
    if (pass.ColorOrNull != nullptr)
    {
        ResourceView colorView;
        status = FindAttachment(store, pass.ColorOrNull->Resource, colorView);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
        if (IsColorAttachmentValid(*pass.ColorOrNull, colorView.Texture, depthView.Texture) == false)
        {
            return CpuGraphStatus::InvalidBinding;
        }
    }
    return IsViewportValid(pass.Viewport, depthView.Texture) == true ? CpuGraphStatus::Success
                                                                     : CpuGraphStatus::InvalidDispatch;
}

[[nodiscard]] bool IsStateValid(const CpuRasterState& state) noexcept
{
    return state.Cull <= CpuCullMode::Front && state.Front <= CpuFrontFace::Clockwise &&
           state.DepthCompare <= CpuDepthCompare::Always && state.Blend <= CpuBlendMode::Premultiplied;
}

/// Require a vertex output with the same location, components and interpolation for every fragment input.
[[nodiscard]] bool AreStagesLinked(const CpuKernel& vertex, const CpuKernel& fragment) noexcept
{
    for (const CpuStageFieldRecord& input : fragment.GetStageFields())
    {
        bool isProvided = false;
        for (const CpuStageFieldRecord& output : vertex.GetStageFields())
        {
            isProvided = isProvided == true ||
                         (output.Direction == CpuStageDirection::Output && output.Location == input.Location &&
                          output.ComponentCount == input.ComponentCount && output.Interpolation == input.Interpolation);
        }
        if (isProvided == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool HasStageOutput(const CpuKernel& kernel) noexcept
{
    for (const CpuParameterRecord& parameter : kernel.GetParameters())
    {
        if (parameter.Kind == CpuParameterKind::StageOutput)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] CpuGraphStatus ValidateKernels(const CpuRasterPass& pass, const CpuRasterDraw& draw) noexcept
{
    if (draw.VertexOrNull == nullptr || draw.FragmentOrNull == nullptr || draw.VertexBindings.IsValid() == false ||
        draw.FragmentBindings.IsValid() == false || draw.Streams.IsValid() == false ||
        draw.Attributes.IsValid() == false || IsStateValid(draw.State) == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    if (draw.VertexOrNull->IsPrepared() == false || draw.FragmentOrNull->IsPrepared() == false)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (draw.VertexOrNull->GetHeader().Stage != CpuStage::Vertex ||
        draw.FragmentOrNull->GetHeader().Stage != CpuStage::Fragment ||
        AreStagesLinked(*draw.VertexOrNull, *draw.FragmentOrNull) == false ||
        (pass.ColorOrNull != nullptr && HasStageOutput(*draw.FragmentOrNull) == false))
    {
        return CpuGraphStatus::IncompatibleKernel;
    }
    return draw.State.ShouldWriteDepth == true && pass.Depth.WriteVersion == CPU_NO_VERSION
               ? CpuGraphStatus::InvalidBinding
               : CpuGraphStatus::Success;
}

/// Find a buffer and lease the version that a draw reads from it.
[[nodiscard]] CpuGraphStatus PlanBufferRead(CpuResourceStore& inoutStore,
                                            CpuResourceVersion version,
                                            usize byteOffset,
                                            usize& outByteExtent) noexcept
{
    ResourceView view;
    if (CpuResourceStoreAccess::FindResource(inoutStore, version.Resource, view) == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    if (view.IsTexture == true || version.Version == CPU_NO_VERSION || byteOffset >= view.ByteExtent)
    {
        return CpuGraphStatus::InvalidBinding;
    }
    outByteExtent = view.ByteExtent - byteOffset;
    return CpuResourceStoreAccess::PlanRead(inoutStore, version);
}

[[nodiscard]] bool IsAttributeValid(const CpuRasterDraw& draw, const CpuVertexAttribute& attribute) noexcept
{
    if (attribute.Stream >= draw.Streams.GetSize() || attribute.ByteOffset % ATTRIBUTE_ALIGNMENT != 0)
    {
        return false;
    }
    const uint64 end = uint64{attribute.ByteOffset} + uint64{attribute.ComponentCount} * sizeof(float32);
    return end <= draw.Streams[attribute.Stream].Stride;
}

/// Require exactly one source with the declared component count for every vertex kernel input.
[[nodiscard]] bool AreAttributesValid(const CpuRasterDraw& draw) noexcept
{
    usize inputCount = 0;
    for (const CpuStageFieldRecord& field : draw.VertexOrNull->GetStageFields())
    {
        if (field.Direction != CpuStageDirection::Input)
        {
            continue;
        }
        ++inputCount;
        uint32 sourceCount = 0;
        for (const CpuVertexAttribute& attribute : draw.Attributes)
        {
            if (attribute.Location == field.Location)
            {
                sourceCount += attribute.ComponentCount == field.ComponentCount ? 1U : 2U;
            }
        }
        if (sourceCount != 1)
        {
            return false;
        }
    }
    for (const CpuVertexAttribute& attribute : draw.Attributes)
    {
        if (IsAttributeValid(draw, attribute) == false)
        {
            return false;
        }
    }
    return inputCount == draw.Attributes.GetSize();
}

[[nodiscard]] CpuGraphStatus PlanStreams(CpuResourceStore& inoutStore, const CpuRasterDraw& draw) noexcept
{
    if (draw.Streams.GetSize() > MAX_CPU_VERTEX_STREAMS)
    {
        return CpuGraphStatus::InvalidBinding;
    }
    for (const CpuVertexStream& stream : draw.Streams)
    {
        if (stream.ByteOffset % ATTRIBUTE_ALIGNMENT != 0 || stream.Stride == 0 ||
            stream.Stride % ATTRIBUTE_ALIGNMENT != 0)
        {
            return CpuGraphStatus::InvalidBinding;
        }
        usize byteExtent = 0;
        const CpuGraphStatus status = PlanBufferRead(inoutStore,
                                                     { .Resource = stream.Resource, .Version = stream.ReadVersion },
                                                     stream.ByteOffset,
                                                     byteExtent);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    return AreAttributesValid(draw) == true ? CpuGraphStatus::Success : CpuGraphStatus::InvalidBinding;
}

[[nodiscard]] CpuGraphStatus PlanIndices(CpuResourceStore& inoutStore, const CpuRasterDraw& draw) noexcept
{
    const uint64 elementEnd = uint64{draw.FirstVertex} + draw.VertexCount;
    if (draw.VertexCount % TRIANGLE_VERTEX_COUNT != 0 || elementEnd > ELEMENT_LIMIT ||
        uint64{draw.FirstInstance} + draw.InstanceCount > ELEMENT_LIMIT)
    {
        return CpuGraphStatus::InvalidDispatch;
    }
    if (draw.Indices.Resource == CpuResource{})
    {
        return draw.BaseVertex == 0 ? CpuGraphStatus::Success : CpuGraphStatus::InvalidDispatch;
    }
    if (draw.Indices.Format > CpuIndexFormat::Uint32)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    const usize indexBytes =
        draw.Indices.Format == CpuIndexFormat::Uint32 ? sizeof(uint32) : sizeof(foundation::uint16);
    if (draw.Indices.ByteOffset % indexBytes != 0)
    {
        return CpuGraphStatus::InvalidBinding;
    }
    usize byteExtent = 0;
    const CpuGraphStatus status =
        PlanBufferRead(inoutStore,
                       { .Resource = draw.Indices.Resource, .Version = draw.Indices.ReadVersion },
                       draw.Indices.ByteOffset,
                       byteExtent);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    return elementEnd <= byteExtent / indexBytes ? CpuGraphStatus::Success : CpuGraphStatus::InvalidBinding;
}

[[nodiscard]] CpuGraphStatus PlanDraw(CpuResourceStore& inoutStore,
                                      const CpuRasterPass& pass,
                                      const CpuRasterDraw& draw,
                                      uint32& outFailedBinding) noexcept
{
    CpuGraphStatus status = ValidateKernels(pass, draw);
    if (status == CpuGraphStatus::Success)
    {
        status = PlanIndices(inoutStore, draw);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = PlanStreams(inoutStore, draw);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = PlanKernelReads(inoutStore, *draw.VertexOrNull, draw.VertexBindings, outFailedBinding);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = PlanKernelReads(inoutStore, *draw.FragmentOrNull, draw.FragmentBindings, outFailedBinding);
        outFailedBinding += outFailedBinding == CPU_NO_INDEX ? 0U : static_cast<uint32>(draw.VertexBindings.GetSize());
    }
    return status;
}

/// Lease an attachment's loaded contents.
[[nodiscard]] CpuGraphStatus PlanLoad(CpuResourceStore& inoutStore, CpuResource resource, uint32 readVersion) noexcept
{
    return readVersion == CPU_NO_VERSION
               ? CpuGraphStatus::Success
               : CpuResourceStoreAccess::PlanRead(inoutStore, { .Resource = resource, .Version = readVersion });
}
} // namespace

CpuGraphStatus PlanRasterPass(CpuResourceStore& inoutStore,
                              const CpuRasterPass& pass,
                              uint64 maximumPrimitiveCount,
                              CpuExecutionReport& inoutReport) noexcept
{
    if (pass.Draws.IsValid() == false)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    CpuGraphStatus status = ValidateTargets(inoutStore, pass);
    uint64 primitiveCount = 0;
    for (uint32 index = 0; index < pass.Draws.GetSize() && status == CpuGraphStatus::Success; ++index)
    {
        const CpuRasterDraw& draw = pass.Draws[index];
        status = PlanDraw(inoutStore, pass, draw, inoutReport.FailedBinding);
        if (status == CpuGraphStatus::Success)
        {
            const uint64 drawPrimitiveCount = uint64{draw.VertexCount / TRIANGLE_VERTEX_COUNT} * draw.InstanceCount;
            const bool isAdded = foundation::TryAdd(primitiveCount, drawPrimitiveCount, primitiveCount);
            status = isAdded == true && primitiveCount <= maximumPrimitiveCount ? CpuGraphStatus::Success
                                                                                : CpuGraphStatus::BudgetExceeded;
        }
        inoutReport.FailedDraw = status == CpuGraphStatus::Success ? CPU_NO_INDEX : index;
    }
    // Reads come first, so a draw cannot read a version that its own pass writes.
    if (status == CpuGraphStatus::Success && pass.ColorOrNull != nullptr)
    {
        status = PlanLoad(inoutStore, pass.ColorOrNull->Resource, pass.ColorOrNull->ReadVersion);
    }
    if (status == CpuGraphStatus::Success)
    {
        status = PlanLoad(inoutStore, pass.Depth.Resource, pass.Depth.ReadVersion);
    }
    if (status == CpuGraphStatus::Success && pass.ColorOrNull != nullptr)
    {
        status = CpuResourceStoreAccess::PlanWrite(
            inoutStore,
            { .Resource = pass.ColorOrNull->Resource, .Version = pass.ColorOrNull->WriteVersion });
    }
    if (status == CpuGraphStatus::Success && pass.Depth.WriteVersion != CPU_NO_VERSION)
    {
        status =
            CpuResourceStoreAccess::PlanWrite(inoutStore,
                                              { .Resource = pass.Depth.Resource, .Version = pass.Depth.WriteVersion });
    }
    return status;
}
} // namespace ludus::graphics::render_graph_cpu::internal
