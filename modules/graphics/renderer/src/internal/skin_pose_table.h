#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/skinning.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
/// GPU record of one vertex's influences: LUDUS_SKIN_INFLUENCE_WORDS four-word elements (skinning_layout.h).
struct SkinInfluenceRecord final
{
    StaticArray<uint32, MAX_SKIN_INFLUENCES> Entries{};
    StaticArray<float32, MAX_SKIN_INFLUENCES> Weights{};
};
/// Share raster weight admission and normalization with posed ray geometry.
[[nodiscard]] bool
TryNormalizeInfluence(const SkinInfluence& influence, uint32 paletteSize, SkinInfluence& outNormalized) noexcept;
/// Validate and encode mesh influences and bound each palette entry's vertices.
/// @param outBounds One bind-mesh box per palette entry around the vertices it moves; inverted for an unused entry.
/// @return InvalidDescription for a bad size, entry or weight, OutOfMemory when storage cannot grow. Outputs are
/// unspecified on failure.
[[nodiscard]] rhi::RasterStatus EncodeSkinInfluences(BorrowedView<const SkinInfluence> influences,
                                                     BorrowedView<const math::Vector3> positionsBind,
                                                     uint32 paletteSize,
                                                     Array<SkinInfluenceRecord>& outRecords,
                                                     Array<math::Aabb3>& outBounds) noexcept;
/// Conservative mesh-space bounds of a posed mesh. Every skinned vertex is a convex combination of its entries'
/// transforms of the vertex, so it lies inside the union of the entries' transformed boxes.
/// @return False for a nonfinite palette or result; output preserved.
[[nodiscard]] bool TryComputeSkinnedBounds(BorrowedView<const math::Affine3> palette,
                                           BorrowedView<const math::Aabb3> entryBounds,
                                           math::Aabb3& outBounds) noexcept;
/// Slot and non-wrapping generation of one live pose.
struct SkinPoseIdentity final
{
    usize Slot = 0;
    uint64 Generation = 0;
};
/// The mesh incarnation a pose was created for, with the data its creation reads.
struct SkinPoseMesh final
{
    usize Slot = 0;
    uint64 Generation = 0;
    rhi::BufferHandle Influences{};
    usize InfluenceBytes = 0;
    BorrowedView<const math::Aabb3> EntryBounds;
    rhi::BufferHandle Vertices{};
    usize VertexBytes = 0;
    SkinPoseIdentity Previous{};
    bool HasPrevious = false;
};
/// Private bounded registry of immutable skin poses for one Renderer, following UniformSetTable: owned poses are
/// detached by the Renderer, snapshot references keep a detached pose alive, and RHI retains submitted GPU uses
/// through completion. Owner-thread only. Upload scratch grows to the largest palette or computed vertex stream.
class SkinPoseTable final
{
public:
    /// Select computed vertices before admitting the first mesh or motion program.
    [[nodiscard]] rhi::RasterStatus InitializeCompute(rhi::DeviceHandle device,
                                                      const rhi::RasterShaderDescription& kernel) noexcept;
    [[nodiscard]] rhi::RasterStatus PollCompute(rhi::DeviceHandle device) noexcept;
    [[nodiscard]] bool HasCompute() const noexcept;
    [[nodiscard]] rhi::RasterStatus
    Encode(rhi::DeviceHandle device, rhi::SurfaceHandle surface, SkinPoseIdentity identity) noexcept;
    /// An unencoded pose deliberately returns an invalid buffer, never the bind geometry.
    [[nodiscard]] rhi::BufferHandle GetVertices(usize slot) const noexcept;
    /// Reserve records once; failure preserves an empty table.
    [[nodiscard]] bool Reserve(usize capacity) noexcept;
    /// Host bytes requested by Reserve.
    [[nodiscard]] static usize GetHostBytes(usize capacity) noexcept;
    /// Prepare raster palettes or a computed output and motion history for the given mesh.
    /// Ready/Pending publishes outIdentity.
    [[nodiscard]] rhi::RasterStatus Create(rhi::DeviceHandle device,
                                           const SkinPoseMesh& mesh,
                                           const SkinPoseDescription& description,
                                           SkinPoseIdentity& outIdentity) noexcept;
    /// Poll buffer and binding creation without blocking.
    [[nodiscard]] rhi::RasterStatus GetStatus(rhi::DeviceHandle device, usize slot, uint64 generation) noexcept;
    /// Whether slot/generation names a live owned pose.
    [[nodiscard]] bool IsOwned(usize slot, uint64 generation) const noexcept;
    /// Whether the pose was created for this mesh incarnation.
    [[nodiscard]] bool IsForMesh(usize slot, usize meshSlot, uint64 meshGeneration) const noexcept;
    /// Add one snapshot reference to a live pose.
    void Retain(usize slot) noexcept;
    /// Remove one snapshot reference; destroys a detached unreferenced pose.
    void Unretain(rhi::DeviceHandle device, usize slot) noexcept;
    /// Detach public ownership; earlier snapshot references keep the pose alive.
    void Detach(rhi::DeviceHandle device, usize slot) noexcept;
    /// Mesh-space bounds of the current pose.
    [[nodiscard]] const math::Aabb3& GetBounds(usize slot) const noexcept;
    /// Whether the pose carries a previous palette.
    [[nodiscard]] bool HasHistory(usize slot) const noexcept;
    /// Current palette buffer and its size, for a material's vertex-stage bindings.
    [[nodiscard]] rhi::BufferHandle GetPalette(usize slot, usize& outBytes) const noexcept;
    /// Influence, current and previous palette bindings of the motion pass.
    [[nodiscard]] rhi::BindingSetHandle GetMotionBindings(usize slot) const noexcept;
    /// Layout of GetMotionBindings, created with the first pose.
    [[nodiscard]] rhi::RasterStatus GetMotionLayout(rhi::DeviceHandle device,
                                                    rhi::BindingLayoutHandle& outLayout) noexcept;
    /// Destroy every pose regardless of references; used when the Renderer resets.
    void Clear(rhi::DeviceHandle device) noexcept;

private:
    struct Record final
    {
        uint64 Generation = 1;
        uint32 References = 0;
        bool IsUsed = false;
        bool IsOwned = false;
        bool HasBindings = false;
        bool HasHistory = false;
        rhi::RasterStatus Setup = rhi::RasterStatus::Pending;
        usize MeshSlot = 0;
        uint64 MeshGeneration = 0;
        rhi::BufferHandle Influences{};
        usize InfluenceBytes = 0;
        usize PaletteBytes = 0;
        rhi::BufferHandle Palette{};
        rhi::BufferHandle PreviousPalette{};
        rhi::BindingSetHandle MotionBindings{};
        math::Aabb3 Bounds;
        rhi::BufferHandle BindVertices{};
        rhi::BufferHandle Output{};
        usize VertexBytes = 0;
        rhi::BindingSetHandle ComputeBindings{};
        rhi::OrderedGraph Graph{};
        bool HasComputeBindings = false;
        bool IsEncoded = false;
    };
    [[nodiscard]] rhi::RasterStatus uploadPalette(rhi::DeviceHandle device,
                                                  BorrowedView<const math::Affine3> palette,
                                                  rhi::BufferHandle& outBuffer) noexcept;
    void dropIfUnused(rhi::DeviceHandle device, usize slot) noexcept;
    [[nodiscard]] rhi::RasterStatus
    prepareOutput(rhi::DeviceHandle device, const SkinPoseMesh& mesh, Record& inoutRecord) noexcept;
    [[nodiscard]] rhi::RasterStatus
    bindHistory(rhi::DeviceHandle device, rhi::BufferHandle previous, Record& inoutRecord) noexcept;
    [[nodiscard]] rhi::RasterStatus pollOutput(rhi::DeviceHandle device, Record& inoutRecord) noexcept;
    rhi::RasterShaderHandle mKernel{};
    rhi::BindingLayoutHandle mComputeLayout{};
    rhi::ComputePipelineHandle mPipeline{};
    rhi::RasterStatus mComputeStatus = rhi::RasterStatus::NotReady;
    bool mHasPipeline = false;
    Array<Record> mRecords;
    Array<math::Vector4> mStaging;
    rhi::BindingLayoutHandle mMotionLayout{};
    bool mHasMotionLayout = false;
};
} // namespace ludus::graphics::renderer::internal
