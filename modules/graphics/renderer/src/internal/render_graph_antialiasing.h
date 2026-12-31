#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::rhi
{
struct RasterPassDescription;
}

namespace ludus::graphics::renderer::internal
{
/// Fixed properties of one filtered image.
struct AntialiasingDescription final
{
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    /// Longer edge search and stronger blend; false selects the Fast mode.
    bool IsBalanced = false;
    /// The image holds sRGB codes; false for the linear output of a pass without a ToneMap.
    bool IsDisplayEncoded = false;
};
/// The Antialias stage fused into a clustered deferred pass (renderer_antialiasing.lusl): the private RGBA8 image with
/// depth that the pass draws in place of the graph output, and the fullscreen filter that writes the output from it.
/// Shared by the deferred views of one extent; owns no camera data.
class RenderGraphAntialiasing final
{
public:
    RenderGraphAntialiasing() noexcept = default;
    ~RenderGraphAntialiasing() noexcept;
    RenderGraphAntialiasing(const RenderGraphAntialiasing&) = delete;
    RenderGraphAntialiasing& operator=(const RenderGraphAntialiasing&) = delete;

    /// Create the resources on first use, then poll them. Later calls ignore the description.
    /// @return Unsupported, on every call, in builds without the renderer's built-in shaders.
    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device,
                                            const AntialiasingDescription& description) noexcept;
    /// The image the pass draws; null before Prepare.
    [[nodiscard]] rhi::TextureHandle GetImage() const noexcept;
    /// Filter the drawn image into output's attachment and copy its depth there.
    /// @param fullscreenVertices Clip-space quad of four Float4 vertices.
    /// @param fullscreenIndices Six Index32 indices of that quad.
    /// @param output Graph output; its color and depth are replaced and stored.
    /// @pre Prepare returned Ready and the frame stored the image's color and depth.
    [[nodiscard]] rhi::RasterStatus Draw(const rhi::RasterVertexSlice& fullscreenVertices,
                                         rhi::BufferHandle fullscreenIndices,
                                         const rhi::RasterPassDescription& output) noexcept;
    /// Logical bytes of the RGBA8 image and its RHI-owned Depth32Float; zero until Prepare allocates them.
    [[nodiscard]] foundation::uint64 GetAttachmentBytes() const noexcept;
    /// Whether Prepare failed. It then returns the same failure on every call.
    [[nodiscard]] bool HasFailed() const noexcept;

private:
    [[nodiscard]] rhi::RasterStatus create(const AntialiasingDescription& description) noexcept;
    [[nodiscard]] rhi::RasterStatus createViewsAndPipeline() noexcept;
    rhi::DeviceHandle mDevice{};
    rhi::RasterShaderHandle mVertex{};
    rhi::RasterShaderHandle mFragment{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::RasterPipelineHandle mPipeline{};
    rhi::BufferHandle mSettings{};
    rhi::TextureHandle mImage{};
    rhi::TextureViewHandle mSampledColor{};
    rhi::TextureViewHandle mSampledDepth{};
    rhi::BindingSetHandle mBindings{};
    rhi::GpuScopeDescription mScope{};
    foundation::uint64 mAttachmentBytes = 0;
    // Only shader-enabled preparation uses these fields. Keep the layout shared with renderer tests.
    [[maybe_unused]] rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
    [[maybe_unused]] bool mHasViewsAndPipeline = false;
    [[maybe_unused]] bool mHasBindings = false;
};
} // namespace ludus::graphics::renderer::internal
