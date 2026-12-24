#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::rhi
{
/// Immutable native geometry BLAS in the shared resource registry. Copies borrow
/// identity; scenes and pending builds retain the exact incarnation after Destroy.
/// R16b refits and compacted copies publish new incarnations instead of mutating one.
struct RayGeometryHandle final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Private registry access; applications cannot construct resource identities.
    friend struct internal::RasterAccess;
};
/// Native query compute program with the fixed RT0 ray/hit/opacity ABI.
/// This profile uses SPIR-V RayQueryKHR or MSL 2.4 intersection_query; ordinary
/// raster shaders retain their existing target. Dedicated ray pipelines are absent.
struct RayQueryProgram final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Private registry access; applications cannot construct resource identities.
    friend struct internal::RasterAccess;
};
/// Asynchronously submitted query/result version. Read only after Ready; no polling
/// or read operation blocks. Destroy detaches ownership while accepted GPU work lives.
struct RayQueryBatch final
{
private:
    ludus::foundation::uint64 Owner = 0, Generation = 0;
    ludus::foundation::uint32 Slot = 0;
    /// Private registry access; applications cannot construct resource identities.
    friend struct internal::RasterAccess;
};
/// Negotiated engine operations; unavailable fields are zero. Compute support alone
/// does not establish ray support. Browser backends expose an unavailable profile.
struct RayCapabilities final
{
    /// Native immutable triangle BLAS/TLAS builds on an admitted hardware ray device.
    bool StaticTriangles = false;
    /// Nearest accepted hit and early-exit accepted visibility with opacity filtering.
    bool InlineQueries = false;
    /// Native ray stage/function-table execution. Metal requires hardware traversal and function pointers.
    bool RayPipelines = false;
    /// Native procedural AABB builds and mixed compute queries in the Procedural profile.
    bool ProceduralIntersections = false;
    /// R16b native refits of update-enabled geometry and scenes into new incarnations
    /// (UpdateRayGeometry, UpdateRayScene). False for the RT0-only profile.
    bool Updates = false;
    /// R16b compacted copies of compaction-enabled geometry (CompactRayGeometry).
    bool CanCompact = false;
    /// Native vertex-motion BLAS builds and time-dependent compute queries in the TriangleMotion profile.
    bool Motion = false;
    /// Enabled maximum instances per scene, clamped from StorageLimits::RayInstances
    /// by backend/representation limits. Per-scene byte budgets may reject smaller scenes.
    ludus::foundation::uint32 MaxInstances = 0;
    /// Maximum rays per submitted batch; larger jobs must explicitly tile.
    ludus::foundation::uint32 MaxRays = 0;
    /// Enabled native buffer/acceleration-structure/build-scratch range, further bounded by each admission budget.
    /// The packed opacity table has an independent 256 MiB representation bound: UV
    /// offsets count float4 words; scalar alpha offsets stay aligned to four values.
    ludus::foundation::usize MaxBufferBytes = 0;
    /// Maximum AABBs in one procedural BLAS. Zero when the profile is unavailable.
    ludus::foundation::usize MaxProceduralBounds = 0;
    /// Maximum equally spaced position keyframes per motion BLAS. Zero when unavailable.
    ludus::foundation::usize MaxMotionKeyframes = 0;
};
/// Borrowed local triangle-list inputs, copied/consumed before creation returns.
/// Finite positions in meters and optional finite top-left UVs are tightly packed.
/// Nonzero indices form complete nondegenerate triangles. Deformation uses
/// UpdateRayGeometry on geometry created with ShouldAllowUpdate (R16b).
struct RayGeometryDescription final
{
    /// Tightly packed XYZ, three finite float32 values per vertex in [-1000000,1000000] meters.
    const void* Positions = nullptr;
    /// Positive number of positions, representable by uint32.
    ludus::foundation::usize VertexCount = 0;
    /// Local uint32 triangle indices, all below VertexCount.
    const ludus::foundation::uint32* Indices = nullptr;
    /// Positive multiple of three, representable by uint32.
    ludus::foundation::usize IndexCount = 0;
    /// Optional tightly packed finite UV pairs in [-1000000,1000000]; null supplies zero UV.
    const void* Texcoords = nullptr;
    /// Explicit byte budget for resident inputs/BLAS and temporary build scratch.
    /// Zero is invalid. Admission checks actual native requirements before submission.
    ludus::foundation::usize ByteBudget = 0;
    /// Leading triangle count that bypasses opacity filtering even in a masked instance.
    /// Must not exceed IndexCount/3. Zero keeps every triangle eligible for filtering;
    /// a positive prefix and remaining suffix form native opaque/nonopaque ranges in
    /// one BLAS. Public hit Primitive still addresses the full original triangle list.
    /// Requires the matching SDK query shader when querying a partitioned geometry.
    ludus::foundation::uint32 OpaqueTriangleCount = 0;
    /// R16b: build a refittable BLAS for UpdateRayGeometry. Requires RayCapabilities::Updates.
    /// Native builders may trade trace quality and resident bytes for refit support.
    bool ShouldAllowUpdate = false;
    /// R16b: build a BLAS that CompactRayGeometry can copy into a smaller incarnation.
    /// Requires RayCapabilities::CanCompact.
    bool ShouldAllowCompaction = false;
};
/// One conservative geometry-local bounding box in meters. Each minimum is
/// strictly below its maximum. Components are finite and within +/-1000000 meters.
struct RayProceduralBounds final
{
    /// Number of coordinates in a geometry-space corner.
    static constexpr ludus::foundation::usize COORDINATE_COUNT = 3;
    /// Lower XYZ corner of the complete custom primitive.
    ludus::foundation::StaticArray<ludus::foundation::float32, COORDINATE_COUNT> MinimumGeometry{};
    /// Upper XYZ corner of the complete custom primitive.
    ludus::foundation::StaticArray<ludus::foundation::float32, COORDINATE_COUNT> MaximumGeometry{};
};
/// Immutable procedural bounds. The compute shader owns the intersection and any
/// extra primitive data. The native primitive index addresses this view.
struct RayProceduralGeometryDescription final
{
    /// Nonempty bounds, copied during creation, up to MaxProceduralBounds.
    ludus::foundation::BorrowedView<const RayProceduralBounds> Bounds;
    /// Peak byte limit for native bounds, structure and build scratch. Zero is invalid.
    ludus::foundation::usize ByteBudget = 0;
};
/// An indexed triangle list with fixed topology and equally spaced position keys.
/// Vertices interpolate linearly per segment on the normalized shutter [0,1].
/// A triangle with zero area at the query time has no surface to intersect.
struct RayMotionGeometryDescription final
{
    /// Copied key-major packed XYZ scalars in meters, within +/-1000000.
    /// The extent must be exactly KeyframeCount * VertexCount * 3.
    ludus::foundation::BorrowedView<const ludus::foundation::float32> KeyframePositions;
    /// Copied local indices, all below VertexCount. Positive multiple of three.
    ludus::foundation::BorrowedView<const ludus::foundation::uint32> Indices;
    /// Positive number of vertices in every key.
    ludus::foundation::usize VertexCount = 0;
    /// At least two and at most MaxMotionKeyframes.
    ludus::foundation::usize KeyframeCount = 0;
    /// Peak byte limit for native inputs, structure and build scratch. Zero is invalid.
    ludus::foundation::usize ByteBudget = 0;
};
/// Copied instance and opacity contract. Reference filtering uses a declared fixed
/// mip with nearest or bilinear alpha; it never borrows raster derivatives.
struct RayInstanceDescription final
{
    /// Ready exact BLAS; scene ownership retains it after public destruction.
    RayGeometryHandle Geometry{};
    /// Row-major local-to-world 3x4, finite and nonsingular; mirrored transforms work.
    ludus::foundation::float32 Transform[12]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    /// Nonzero ray visibility mask in the low eight bits.
    ludus::foundation::uint32 Mask = 255;
    /// Opacity filtering outside Geometry's opaque prefix; opaque instances ignore the alpha table.
    bool AlphaMasked = false;
    /// Scalar alpha in [0,1], multiplying sampled alpha before threshold comparison.
    ludus::foundation::float32 Opacity = 1;
    /// Threshold in [0,1]; equal opacity survives.
    ludus::foundation::float32 AlphaCutoff = 0.5F;
    /// UV scale XY and offset ZW, finite.
    ludus::foundation::float32 UvTransform[4]{1, 1, 0, 0};
    /// Borrowed initialized scalar alpha texels in [0,1], copied at scene creation.
    /// Null supplies one; otherwise Width*Height records are required.
    const ludus::foundation::float32* Alpha = nullptr;
    /// Fixed-mip physical width; zero only when Alpha is null.
    ludus::foundation::uint32 Width = 0;
    /// Fixed-mip physical height; zero only when Alpha is null.
    ludus::foundation::uint32 Height = 0;
    /// Bilinear fixed-mip opacity filtering; false selects nearest.
    bool LinearFilter = false;
    /// Periodic U addressing; false clamps to edge texels.
    bool RepeatU = false;
    /// Periodic V addressing; false clamps to edge texels.
    bool RepeatV = false;
};
/// Immutable complete declared ray scene, with no camera frustum pruning.
struct RaySceneDescription final
{
    /// Borrowed ordered instances; returned hit indices address this exact order.
    const RayInstanceDescription* Instances = nullptr;
    /// Count up to RayCapabilities::MaxInstances; zero creates an empty scene.
    ludus::foundation::usize Count = 0;
    /// Explicit TLAS/table/scratch budget in bytes, excluding retained BLAS versions.
    ludus::foundation::usize ByteBudget = 0;
    /// R16b: build a refittable TLAS for UpdateRayScene. Requires RayCapabilities::Updates.
    bool ShouldAllowUpdate = false;
    /// Extended profiles require opaque, unpartitioned instances and immutable scenes.
    /// Procedural can mix boxes and static triangles. TriangleMotion can mix moving
    /// and static triangles. Both use static instance transforms. Query extended scenes through reflected compute.
    RaySceneProfile Profile = RaySceneProfile::StaticTriangles;
};
/// R16b compaction request: copy a Ready compaction-enabled BLAS into a new incarnation
/// of its native compacted size.
struct RayCompactionDescription final
{
    /// Ready geometry created with ShouldAllowCompaction. The pending copy retains this
    /// exact incarnation until the copy completes, even after Destroy.
    RayGeometryHandle Source{};
    /// Explicit byte budget for the compacted structure. Zero is invalid; a compacted
    /// size above it returns CapacityExceeded without publishing output.
    ludus::foundation::usize ByteBudget = 0;
};
/// Fixed 48-byte ray ABI; normalized world direction makes distance units meters.
/// Interval is [MinDistance,MaxDistance], finite, nonnegative and ordered.
struct RayInput final
{
    /// Finite world-space XYZ in [-1000000,1000000] meters.
    ludus::foundation::float32 Origin[3]{};
    /// Inclusive minimum distance in meters.
    ludus::foundation::float32 MinDistance = 0;
    /// Finite unit world direction, within 1e-5 squared-length tolerance.
    ludus::foundation::float32 Direction[3]{0, 0, -1};
    /// Inclusive maximum distance in meters.
    ludus::foundation::float32 MaxDistance = 1000000;
    /// Low eight visibility bits, nonzero.
    ludus::foundation::uint32 Mask = 255;
    /// Zero finds nearest accepted hit; one stops at any accepted hit for visibility.
    ludus::foundation::uint32 VisibilityOnly = 0;
    /// One plus the originating instance index. Zero disables source triangle exclusion.
    ludus::foundation::uint32 ExcludedInstancePlusOne = 0;
    /// Geometry-local primitive to reject on that instance only. Must be zero when disabled.
    ludus::foundation::uint32 ExcludedPrimitive = 0;
};
/// Fixed 32-byte result ABI. Misses are zero; visibility hits promise only Hit.
/// Closest hits provide local primitive/instance identities and barycentric weights
/// (1-U-V,U,V), with distance along the original normalized world ray.
struct RayResult final
{
    /// World distance in meters, valid only for a closest hit.
    ludus::foundation::float32 Distance = 0;
    /// Vertex-one barycentric weight.
    ludus::foundation::float32 U = 0;
    /// Vertex-two barycentric weight.
    ludus::foundation::float32 V = 0;
    /// Zero padding, not an application channel.
    ludus::foundation::float32 ReservedFloat = 0;
    /// Geometry-local triangle index.
    ludus::foundation::uint32 Primitive = 0;
    /// Index in the copied RaySceneDescription::Instances array.
    ludus::foundation::uint32 Instance = 0;
    /// One for accepted hit, zero for miss.
    ludus::foundation::uint32 Hit = 0;
    /// Zero padding, not an application channel.
    ludus::foundation::uint32 Reserved = 0;
};
/// Actual native allocation categories for one geometry, scene or batch version.
struct RayAllocation final
{
    /// Resident native structure, input/table and result bytes.
    ludus::foundation::usize ResidentBytes = 0;
    /// Required peak build scratch bytes; released when the build becomes Ready.
    ludus::foundation::usize ScratchBytes = 0;
};
/// Device-wide known ray resource bytes, including detached accepted incarnations.
/// Driver/pipeline objects and allocator backing-page overhead are unavailable,
/// rather than represented as measured zero. No synchronous GPU timing/readback.
struct RayResourceStats final
{
    /// Live/retained native buffer and acceleration-structure resource bytes.
    ludus::foundation::usize ResidentBytes = 0;
    /// Scratch for Pending builds only; Ready builds have released it.
    ludus::foundation::usize BuildScratchBytes = 0;
    /// Subset of ResidentBytes whose public ownership has detached.
    ludus::foundation::usize DetachedBytes = 0;
    /// Owned or retained BLAS incarnations.
    ludus::foundation::uint32 Geometries = 0;
    /// Owned or retained TLAS/table incarnations.
    ludus::foundation::uint32 Scenes = 0;
    /// Owned or retained query/result incarnations.
    ludus::foundation::uint32 Batches = 0;
};
/// Nonblocking collection followed by a device-wide known resource snapshot.
/// Failure preserves output; Unsupported means no negotiated native ray profile.
[[nodiscard]] RasterStatus GetRayResourceStats(DeviceHandle, RayResourceStats&) noexcept;
/// Query negotiated native ray operations without allocating or launching work.
/// Invalid owner preserves output; unavailable backend zeros it and returns Unsupported.
[[nodiscard]] RasterStatus GetRayCapabilities(DeviceHandle, RayCapabilities&) noexcept;
/// Create the fixed query program from the installed RT0 kernel artifact. Stage must
/// be Compute. Vulkan uses SPIR-V RayQueryKHR; Metal uses its cooked MSL 2.4 variant.
/// A Vulkan module requiring unavailable float64 returns Unsupported before dispatch.
/// Owner-thread and between frames only. Failure preserves null output.
/// Copies ShaderDescription::DebugName to the shader and pipeline where supported.
/// Invalid name text returns InvalidDescription before native creation.
[[nodiscard]] RasterStatus CreateRayQueryProgram(DeviceHandle, const ShaderDescription&, RayQueryProgram&) noexcept;
/// Asynchronously build a copied immutable BLAS. Ready/Pending publishes ownership;
/// failure preserves null output. Owner-thread/between-frames only.
[[nodiscard]] RasterStatus CreateRayGeometry(DeviceHandle, const RayGeometryDescription&, RayGeometryHandle&) noexcept;
/// Build a procedural BLAS on a device with ProceduralIntersections. Only
/// Ready/Pending publishes a handle. Owner-thread, between frames.
[[nodiscard]] RasterStatus CreateProceduralRayGeometry(DeviceHandle device,
                                                       const RayProceduralGeometryDescription& description,
                                                       RayGeometryHandle& outGeometry) noexcept;
/// Build a vertex-motion BLAS on a device with Motion. Rebuild to replace keys.
/// Only Ready/Pending publishes a handle. Owner-thread, between frames.
[[nodiscard]] RasterStatus CreateMotionRayGeometry(DeviceHandle device,
                                                   const RayMotionGeometryDescription& description,
                                                   RayGeometryHandle& outGeometry) noexcept;
/// Asynchronously build a TLAS/opacity table. Pending BLAS returns NotReady without
/// publishing output. Ready/Pending retains every exact input version. Between frames.
[[nodiscard]] RasterStatus CreateRayScene(DeviceHandle, const RaySceneDescription&, RaySceneHandle&) noexcept;
/// R16b: asynchronously refit a Ready update-enabled BLAS with new vertex positions into
/// a new incarnation. Description must keep the source topology: equal VertexCount,
/// IndexCount, index values, OpaqueTriangleCount and build options; positions and UVs may
/// change and are validated like CreateRayGeometry. A topology change returns
/// InvalidDescription; rebuild with CreateRayGeometry instead. A Pending source returns
/// NotReady; a source without ShouldAllowUpdate returns InvalidState. The source is never
/// mutated: scenes and batches using it keep their results, and the pending refit retains
/// it until completion. Scenes must be rebuilt (CreateRayScene) to reference the result.
/// Requires RayCapabilities::Updates. Owner-thread/between-frames only; failure
/// preserves null output.
[[nodiscard]] RasterStatus UpdateRayGeometry(DeviceHandle device,
                                             RayGeometryHandle source,
                                             const RayGeometryDescription& description,
                                             RayGeometryHandle& outGeometry) noexcept;
/// R16b: asynchronously refit a Ready update-enabled TLAS into a new incarnation.
/// Description must keep the source topology: equal Count and ShouldAllowUpdate, and
/// each instance must name the same geometry incarnation with the same AlphaMasked
/// choice. Transforms, masks and opacity parameters/tables may change and are validated
/// like CreateRayScene. A topology change returns InvalidDescription; rebuild with
/// CreateRayScene, which is also required after a geometry refit or compaction. Pending
/// source or geometry returns NotReady; a source without ShouldAllowUpdate returns
/// InvalidState. The source keeps serving its accepted batches and graph reads; the
/// pending refit retains it until completion. Requires RayCapabilities::Updates.
/// Owner-thread/between-frames only; failure preserves null output.
[[nodiscard]] RasterStatus UpdateRayScene(DeviceHandle device,
                                          RaySceneHandle source,
                                          const RaySceneDescription& description,
                                          RaySceneHandle& outScene) noexcept;
/// R16b: asynchronously copy a Ready compaction-enabled BLAS into a new incarnation of
/// its native compacted size. The result keeps the source triangle identities and
/// opacity ranges, cannot itself be refit or compacted again, and owns no vertex/index
/// inputs. Destroying the source afterwards retires it once the copy and every scene or
/// batch using it complete. A Pending source returns NotReady; a source without
/// ShouldAllowCompaction returns InvalidState. Requires RayCapabilities::CanCompact.
/// Owner-thread/between-frames only; failure preserves null output.
[[nodiscard]] RasterStatus CompactRayGeometry(DeviceHandle device,
                                              const RayCompactionDescription& description,
                                              RayGeometryHandle& outGeometry) noexcept;
/// Submit a bounded immutable ray batch between frames. Copies every ray; retains
/// program/scene until completion. Count must be positive and within negotiated limits.
/// Pending dependencies return NotReady; other failures preserve null output.
[[nodiscard]] RasterStatus SubmitRayQueries(DeviceHandle,
                                            RayQueryProgram,
                                            RaySceneHandle,
                                            const RayInput* rays,
                                            ludus::foundation::usize count,
                                            RayQueryBatch&) noexcept;
/// Nonblocking poll of a BLAS build; stale/foreign identity returns InvalidHandle.
[[nodiscard]] RasterStatus GetStatus(DeviceHandle, RayGeometryHandle) noexcept;
/// Nonblocking poll of a TLAS build; stale/foreign identity returns InvalidHandle.
[[nodiscard]] RasterStatus GetStatus(DeviceHandle, RaySceneHandle) noexcept;
/// Query program readiness; stale/foreign identity returns InvalidHandle.
[[nodiscard]] RasterStatus GetStatus(DeviceHandle, RayQueryProgram) noexcept;
/// Nonblocking poll of an accepted query batch; failure still requires Destroy.
[[nodiscard]] RasterStatus GetStatus(DeviceHandle, RayQueryBatch) noexcept;
/// Copy completed query results into exactly Count records. NotReady/failure
/// preserves output; no mapping/wait occurs until the native completion is ready.
[[nodiscard]] RasterStatus
ReadRayResults(DeviceHandle, RayQueryBatch, RayResult*, ludus::foundation::usize count) noexcept;
/// Query native geometry byte categories; invalid identity preserves output.
[[nodiscard]] RasterStatus GetRayAllocation(DeviceHandle, RayGeometryHandle, RayAllocation&) noexcept;
/// Query native scene byte categories; invalid identity preserves output.
[[nodiscard]] RasterStatus GetRayAllocation(DeviceHandle, RaySceneHandle, RayAllocation&) noexcept;
/// Query native batch byte categories; invalid identity preserves output.
[[nodiscard]] RasterStatus GetRayAllocation(DeviceHandle, RayQueryBatch, RayAllocation&) noexcept;
/// Detach geometry ownership between frames. Scenes/builds retain accepted uses.
/// Invalid identity preserves handle; success clears it.
[[nodiscard]] RasterStatus Destroy(DeviceHandle, RayGeometryHandle&) noexcept;
/// Detach scene ownership between frames; pending batches keep the scene alive.
/// Invalid identity preserves handle; success clears it.
[[nodiscard]] RasterStatus Destroy(DeviceHandle, RaySceneHandle&) noexcept;
/// Detach program ownership between frames; pending batches retain its pipeline.
/// Invalid identity preserves handle; success clears it.
[[nodiscard]] RasterStatus Destroy(DeviceHandle, RayQueryProgram&) noexcept;
/// Detach batch ownership between frames; pending GPU work retires on completion.
/// Invalid identity preserves handle; success clears it. Does not cancel submitted rays.
[[nodiscard]] RasterStatus Destroy(DeviceHandle, RayQueryBatch&) noexcept;
} // namespace ludus::graphics::rhi
