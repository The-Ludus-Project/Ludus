#pragma once

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
struct ViewDescription;

namespace internal
{
struct ClearGlassExtent final
{
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
};

/// Immutable screen-colour target and pipelines shared by the deferred views of one extent.
class ClearGlassTarget final
{
public:
    ClearGlassTarget() noexcept = default;
    ~ClearGlassTarget() noexcept;
    ClearGlassTarget(const ClearGlassTarget&) = delete;
    ClearGlassTarget& operator=(const ClearGlassTarget&) = delete;

    [[nodiscard]] rhi::RasterStatus
    Prepare(rhi::DeviceHandle device,
            ClearGlassExtent extent,
            rhi::RasterPipelineDescription lighting,
            foundation::BorrowedView<const rhi::RasterVertexStream> geometryStreams,
            foundation::BorrowedView<const rhi::RasterVertexAttribute> geometryAttributes) noexcept;
    [[nodiscard]] rhi::TextureHandle GetColor() const noexcept;
    [[nodiscard]] rhi::RasterPipelineHandle GetLighting() const noexcept;
    [[nodiscard]] rhi::RasterPipelineHandle GetBackground() const noexcept;
    [[nodiscard]] rhi::RasterPipelineHandle GetGlass(bool isReverseDepth) const noexcept;
    [[nodiscard]] rhi::RasterStatus Bind(rhi::BufferHandle parameters,
                                         rhi::TextureViewHandle opaqueDepth,
                                         rhi::BindingSetHandle& outBindings) const noexcept;
    /// Logical bytes of one RGBA16F color and its RHI-owned Depth32Float attachment.
    [[nodiscard]] foundation::uint64 GetAttachmentBytes() const noexcept;
    /// Whether Prepare failed. It then returns the same failure on every call.
    [[nodiscard]] bool HasFailed() const noexcept;

private:
    rhi::DeviceHandle mDevice{};
    rhi::RasterShaderHandle mBackgroundVertex{};
    rhi::RasterShaderHandle mBackgroundFragment{};
    rhi::RasterShaderHandle mGlassVertex{};
    rhi::RasterShaderHandle mGlassFragment{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::RasterPipelineHandle mLighting{};
    rhi::RasterPipelineHandle mBackground{};
    rhi::RasterPipelineHandle mGlass{};
    rhi::RasterPipelineHandle mReverseGlass{};
    rhi::TextureHandle mColor{};
    rhi::TextureViewHandle mSampledColor{};
    foundation::uint64 mAttachmentBytes = 0;
    // Only shader-enabled preparation uses these fields. Keep the layout shared with renderer tests.
    [[maybe_unused]] rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
    [[maybe_unused]] bool mHasViewAndPipelines = false;
};

[[nodiscard]] bool CanRenderClearGlass(rhi::DeviceHandle device) noexcept;

/// Make the pass's immutable camera, extent, tone mapping and reflection parameters.
[[nodiscard]] rhi::RasterStatus CreateClearGlassParameters(rhi::DeviceHandle device,
                                                           const ViewDescription& camera,
                                                           const foundation::math::Matrix4& clipToWorld,
                                                           ClearGlassExtent extent,
                                                           foundation::float32 exposure,
                                                           foundation::uint32 curve,
                                                           foundation::math::Vector3 reflectionRadiance,
                                                           rhi::BufferHandle& outParameters) noexcept;
} // namespace internal
} // namespace ludus::graphics::renderer
