#pragma once

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>

namespace ludus::graphics::renderer::internal
{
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
                                            foundation::uint32 width,
                                            foundation::uint32 height,
                                            ScreenSpaceDiffuse mode) noexcept;
    [[nodiscard]] foundation::uint64 GetAttachmentBytes() const noexcept;

private:
    friend class RenderGraphScreenSpaceGiView;
    enum Stage : foundation::usize
    {
        Resolve,
        Trace,
        Composite,
        StageCount,
    };
    enum Image : foundation::usize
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

    [[nodiscard]] rhi::RasterStatus
    prepareAttachment(Attachment& inoutAttachment, foundation::uint32 width, foundation::uint32 height) noexcept;

    rhi::DeviceHandle mDevice{};
    foundation::StaticArray<Program, StageCount> mPrograms{};
    foundation::StaticArray<Attachment, ImageCount> mAttachments{};
    [[maybe_unused]] rhi::RasterStatus mSetup = rhi::RasterStatus::NotReady;
    [[maybe_unused]] bool mHasPipelines = false;
};

/// Bindings and camera constants of one admitted, immutable view.
class RenderGraphScreenSpaceGiView final
{
public:
    RenderGraphScreenSpaceGiView() noexcept = default;
    ~RenderGraphScreenSpaceGiView() noexcept;
    RenderGraphScreenSpaceGiView(const RenderGraphScreenSpaceGiView&) = delete;
    RenderGraphScreenSpaceGiView& operator=(const RenderGraphScreenSpaceGiView&) = delete;

    [[nodiscard]] rhi::RasterStatus Prepare(const RenderGraphScreenSpaceGi& resources,
                                            const ViewDescription& camera,
                                            const foundation::math::Matrix4& clipToWorld,
                                            foundation::uint32 width,
                                            foundation::uint32 height,
                                            foundation::float32 exposure,
                                            foundation::uint32 toneCurve,
                                            foundation::BorrowedView<const rhi::RasterBindingResource> resolveResources,
                                            rhi::TextureViewHandle normal,
                                            rhi::TextureViewHandle base,
                                            rhi::TextureViewHandle depth) noexcept;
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
