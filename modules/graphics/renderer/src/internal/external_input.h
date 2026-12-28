#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/external_input.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/rhi.h>

namespace ludus::graphics::renderer::internal
{
/// Artifact target for the active device, shared by graph and preparation layout checks.
[[nodiscard]] LUDUS_INLINE content::render_graph_format::ShaderTarget GetShaderTarget(rhi::Backend backend) noexcept
{
    switch (backend)
    {
        case rhi::Backend::Metal:
            return content::render_graph_format::ShaderTarget::Metal;
        case rhi::Backend::WebGPU:
            return content::render_graph_format::ShaderTarget::Wgsl;
        case rhi::Backend::WebGL2:
            return content::render_graph_format::ShaderTarget::GlslEs;
        case rhi::Backend::Direct3D12:
            return content::render_graph_format::ShaderTarget::Dxil;
        case rhi::Backend::Vulkan:
            break;
    }
    return content::render_graph_format::ShaderTarget::Spirv;
}
/// Nonzero revision that Publish requires of a graph's empty placeholder; no caller sees it.
inline constexpr foundation::uint64 EMPTY_EXTERNAL_INPUT_REVISION = 1;

/// Text of a stored name without its terminator.
[[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const char> GetTextView(const rhi::GpuDebugName& name) noexcept
{
    foundation::usize size = 0;
    while (size < name.Text.GetSize() && name.Text[size] != '\0')
    {
        ++size;
    }
    return {name.Text.GetData(), size};
}
/// Name without one optional terminator, which a generated layout's string literal carries.
[[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const char>
TrimTerminator(foundation::BorrowedView<const char> name) noexcept
{
    const bool isTerminated = name.IsValid() == true && name.IsEmpty() == false && name[name.GetSize() - 1] == '\0';
    return isTerminated == true ? foundation::BorrowedView<const char>{name.GetDataOrNull(), name.GetSize() - 1} : name;
}
/// Storage and identity of one RenderGraphExternalInput, immutable after Publish. The last owner destroys the buffer;
/// RHI completion delays its physical release past submitted work.
struct ExternalInputPublication final
{
    ExternalInputPublication() noexcept = default;
    ExternalInputPublication(const ExternalInputPublication&) = delete;
    ExternalInputPublication& operator=(const ExternalInputPublication&) = delete;
    ~ExternalInputPublication() noexcept
    {
        static_cast<void>(rhi::Destroy(Device, Buffer));
    }
    rhi::DeviceHandle Device{};
    rhi::BufferHandle Buffer{};
    /// Header and uploaded records, a multiple of RAY_BUFFER_WORD_BYTES.
    foundation::usize Bytes = 0;
    content::render_graph_format::ShaderTarget Target = content::render_graph_format::ShaderTarget::Spirv;
    foundation::StaticArray<foundation::uint8, content::render_graph_format::IDENTITY_BYTES> LayoutDigest{};
    foundation::usize Stride = 0;
    foundation::usize Capacity = 0;
    foundation::usize ActiveCount = 0;
    foundation::uint64 Revision = 0;
    /// RenderGraph::BindEmptyExternalInputs created this empty set because the host has no producer.
    bool IsPlaceholder = false;
};
} // namespace ludus::graphics::renderer::internal
