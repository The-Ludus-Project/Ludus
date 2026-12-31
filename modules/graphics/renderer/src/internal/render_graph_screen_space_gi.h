#pragma once

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

namespace ludus::graphics::renderer::internal
{
/// Width and height of a screen-space diffuse attachment in pixels.
struct ScreenSpaceGiExtent final
{
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
};

/// Immutable extent and reusable fullscreen resources shared by camera generations.
class RenderGraphScreenSpaceGi final
{
public:
    RenderGraphScreenSpaceGi() noexcept = default;
    ~RenderGraphScreenSpaceGi() noexcept;
    RenderGraphScreenSpaceGi(const RenderGraphScreenSpaceGi&) = delete;
    RenderGraphScreenSpaceGi& operator=(const RenderGraphScreenSpaceGi&) = delete;

    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device,
                                            rhi::RasterShaderHandle vertex,
                                            ScreenSpaceGiExtent extent,
                                            ScreenSpaceDiffuse mode) noexcept;
    [[nodiscard]] foundation::uint64 GetAttachmentBytes() const noexcept;
    /// Whether creating the programs failed. Prepare then returns the same failure on every call.
    [[nodiscard]] bool HasFailed() const noexcept;

private:
    friend class RenderGraphScreenSpaceGiView;
    enum Stage : foundation::uint8
    {
        Resolve,
        Trace,
        Composite,
        StageCount,
    };
    enum Image : foundation::uint8
    {
        Radiance,
        Sender,
        HalfTrace,
        FullTrace,
        ImageCount,
    };
    struct Program final
    {
        rhi::RasterShaderHandle Shader{};
        rhi::BindingLayoutHandle Layout{};
        rhi::RasterPipelineHandle Pipeline{};
        foundation::BorrowedView<const rhi::RasterBinding> Bindings;
        rhi::GpuScopeDescription Scope{};
    };
    struct Attachment final
    {
        rhi::TextureHandle Texture{};
        rhi::TextureViewHandle Sampled{};
        rhi::TextureViewHandle Color{};
        foundation::uint64 Bytes = 0;
        bool HasViews = false;
    };

    [[nodiscard]] rhi::RasterStatus prepareAttachment(Attachment& inoutAttachment, ScreenSpaceGiExtent extent) noexcept;

    rhi::DeviceHandle mDevice{};
    foundation::StaticArray<Program, StageCount> mPrograms{};
    foundation::StaticArray<Attachment, ImageCount> mAttachments{};
    [[maybe_unused]] rhi::RasterStatus mSetup = rhi::RasterStatus::NotReady;
    [[maybe_unused]] bool mHasPipelines = false;
    bool mIsDynamic = false;
};

/// Bindings and camera constants of one admitted, immutable view.
class RenderGraphScreenSpaceGiView final
{
public:
    RenderGraphScreenSpaceGiView() noexcept = default;
    ~RenderGraphScreenSpaceGiView() noexcept;
    RenderGraphScreenSpaceGiView(const RenderGraphScreenSpaceGiView&) = delete;
    RenderGraphScreenSpaceGiView& operator=(const RenderGraphScreenSpaceGiView&) = delete;

    struct Inputs final
    {
        foundation::math::Matrix4 ClipToWorld;
        ScreenSpaceGiExtent Extent;
        foundation::float32 Exposure = 0;
        foundation::uint32 ToneCurve = 0;
        foundation::BorrowedView<const rhi::RasterBindingResource> ResolveResources;
        rhi::TextureViewHandle Normal{};
        rhi::TextureViewHandle Base{};
        rhi::TextureViewHandle Depth{};
        rhi::RasterBindingResource DynamicProbes{};
    };

    [[nodiscard]] rhi::RasterStatus
    Prepare(const RenderGraphScreenSpaceGi& resources, const ViewDescription& camera, const Inputs& inputs) noexcept;
    [[nodiscard]] rhi::RasterStatus Draw(const rhi::RasterVertexSlice& vertices,
                                         rhi::BufferHandle indices,
                                         const rhi::RasterPassDescription& output) const noexcept;

private:
    using Targets = RenderGraphScreenSpaceGi;
    const Targets* mTargetsOrNull = nullptr;
    rhi::BufferHandle mParameters{};
    foundation::StaticArray<rhi::BindingSetHandle, Targets::StageCount> mBindings{};
    Targets::Image mTraceImage = Targets::HalfTrace;
    [[maybe_unused]] bool mHasBindings = false;
    rhi::RasterStatus mStatus = rhi::RasterStatus::NotReady;
};
} // namespace ludus::graphics::renderer::internal
