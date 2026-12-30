#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
/// Rows of one mesh-to-clip matrix.
inline constexpr usize MOTION_CLIP_ROW_COUNT = 4;
/// Per-object vertex stream of renderer_motion.lusl, attributes 1 to 9.
struct MotionInstance final
{
    StaticArray<math::Vector4, MOTION_CLIP_ROW_COUNT> Rows{};
    StaticArray<math::Vector4, MOTION_CLIP_ROW_COUNT> PreviousRows{};
    /// X is one when the object has a usable history.
    math::Vector4 History{};
};
/// Shaders and pipelines of the motion pass for one Renderer: rigid and optional skinned vertex stages, each with
/// conventional and reverse-Z depth, into RGBA16F. Owner-thread only; resource creation is polled, never awaited.
class MotionPass final
{
public:
    /// Validate and create the shaders. A null skinned stage leaves skinned draws unsupported.
    /// @param skinLayout Layout of SkinPoseTable's motion bindings; read only with a skinned stage.
    [[nodiscard]] rhi::RasterStatus Initialize(rhi::DeviceHandle device,
                                               uint32 vertexStride,
                                               const rhi::RasterShaderDescription& rigidVertex,
                                               const rhi::RasterShaderDescription* skinnedVertexOrNull,
                                               const rhi::RasterShaderDescription& fragment,
                                               rhi::BindingLayoutHandle skinLayout,
                                               bool hasCompute) noexcept;
    /// Advance pipeline creation. NotReady before Initialize.
    [[nodiscard]] rhi::RasterStatus Poll(rhi::DeviceHandle device) noexcept;
    /// Whether Initialize accepted a skinned vertex stage.
    [[nodiscard]] bool HasSkinning() const noexcept;
    /// Pipeline of a Ready pass.
    [[nodiscard]] rhi::RasterPipelineHandle GetPipeline(bool isSkinned, bool isReverse) const noexcept;
    /// Empty binding snapshot of the rigid stage.
    [[nodiscard]] rhi::BindingSetHandle GetRigidBindings() const noexcept;
    /// Destroy every resource and return to the uninitialized state.
    void Clear(rhi::DeviceHandle device) noexcept;

private:
    /// Rigid conventional, rigid reverse-Z, skinned conventional, skinned reverse-Z.
    static constexpr usize PIPELINE_COUNT = 4;
    rhi::RasterStatus mSetup = rhi::RasterStatus::NotReady;
    uint32 mVertexStride = 0;
    usize mPhase = 0;
    bool mHasSkinning = false;
    rhi::RasterShaderHandle mRigidVertex{};
    rhi::RasterShaderHandle mSkinnedVertex{};
    rhi::RasterShaderHandle mFragment{};
    rhi::BindingLayoutHandle mRigidLayout{};
    rhi::BindingLayoutHandle mSkinLayout{};
    rhi::BindingSetHandle mRigidBindings{};
    bool mHasRigidBindings = false;
    StaticArray<rhi::RasterPipelineHandle, PIPELINE_COUNT> mPipelines{};
};
} // namespace ludus::graphics::renderer::internal
