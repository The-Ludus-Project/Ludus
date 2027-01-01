#pragma once

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/ray.h>

namespace ludus::graphics::renderer::internal
{
/// How a field spends its rays after a scene revision. FewRays and RotatingSubset trace the rays of one WholeField
/// refresh in DynamicDiffuse::CYCLE_FRAMES equal frames.
enum class ProbeRefresh : foundation::uint8
{
    WholeField,     ///< Every probe traces all its rays before the first draw.
    FewRays,        ///< Every probe traces a few rays per frame and averages them. No probe keeps older lighting.
    RotatingSubset, ///< Some probes trace all their rays per frame. The others keep the previous revision's lighting.
};

/// One candidate's world-space field. Only the committed scene may encode it.
///
/// A budgeted refresh continues in the field of the revision it replaces. The candidate borrows that field and writes
/// nothing until TakeField moves it over at commit, so a superseded candidate leaves it unchanged.
class DynamicDiffuse final
{
public:
    DynamicDiffuse() noexcept = default;
    ~DynamicDiffuse() noexcept;
    DynamicDiffuse(const DynamicDiffuse&) = delete;
    DynamicDiffuse& operator=(const DynamicDiffuse&) = delete;
    /// Frames of a budgeted refresh.
    static constexpr foundation::uint32 CYCLE_FRAMES = 8;

    /// @param previousOrNull Committed field that a budgeted refresh continues in when its grid matches. Otherwise the
    /// refresh starts an empty field of its own with FewRays, because no probe has earlier lighting to keep.
    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device,
                                            const RenderGraphSceneDescription& scene,
                                            ProbeRefresh refresh = ProbeRefresh::WholeField,
                                            const DynamicDiffuse* previousOrNull = nullptr) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Commit a budgeted refresh: move the borrowed field out of the revision that lent it.
    /// @return Ready, also where nothing was borrowed; InvalidState if `inoutPrevious` no longer owns the field.
    [[nodiscard]] rhi::RasterStatus TakeField(DynamicDiffuse& inoutPrevious) noexcept;
    /// Build the next frame of a budgeted refresh. Call it between frames, after TakeField, before each Encode.
    [[nodiscard]] rhi::RasterStatus PrepareFrame() noexcept;
    /// Encode the next refresh frame. Does nothing once the refresh is complete.
    [[nodiscard]] rhi::RasterStatus Encode(rhi::SurfaceHandle surface) noexcept;
    [[nodiscard]] rhi::RasterBindingResource GetField() const noexcept;
    /// Whether frames of the refresh remain to be encoded.
    [[nodiscard]] bool IsRefreshing() const noexcept;

private:
    /// Leading words of the field that describe its probe grid (LUDUS_DDGI_GRID_WORDS).
    static constexpr foundation::usize GRID_WORDS = 3;
    [[nodiscard]] rhi::RasterStatus createBindings() noexcept;
    [[nodiscard]] rhi::RasterStatus compile() noexcept;
    rhi::DeviceHandle mDevice{};
    rhi::RayGeometryHandle mGeometry{};
    rhi::RaySceneHandle mScene{};
    rhi::BufferHandle mInputs{};
    rhi::BufferHandle mField{};
    rhi::RasterShaderHandle mShader{};
    rhi::BindingLayoutHandle mLayout{};
    /// One set per refresh frame. WholeField uses only the first.
    foundation::StaticArray<rhi::BindingSetHandle, CYCLE_FRAMES> mBindings{};
    /// Frame index and mode of every budgeted frame.
    rhi::BufferHandle mSchedule{};
    rhi::ComputePipelineHandle mPipeline{};
    rhi::OrderedGraph mGraph{};
    /// Lower corner, spacing and counts of the probes, without the scene-dependent fourth channels.
    foundation::StaticArray<foundation::math::Vector3, GRID_WORDS> mGrid{};
    foundation::usize mInputBytes = 0;
    foundation::uint32 mFrame = 0;
    foundation::uint32 mFrameCount = 1;
    ProbeRefresh mRefresh = ProbeRefresh::WholeField;
    bool mIsFieldOwner = false;
    bool mIsActive = false;
    bool mHasScene = false;
    bool mHasPipeline = false;
    /// The resources are ready. WholeField has also compiled its only frame.
    bool mIsPrepared = false;
    bool mHasFrame = false;
};
} // namespace ludus::graphics::renderer::internal
