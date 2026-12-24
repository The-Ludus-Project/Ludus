#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include "../../shaders/renderer_gpu_preview_layout.h"
#include "../../shaders/renderer_reference_layout.h"
#include "../../shaders/wave_connection_layout.h"
#include "../../shaders/wave_scene_layout.h"
#include "reference_data.h"

// CPU twin of scene_edge_hit.slang: checked diffraction points on mesh edges (issue 3941). The twin reads the same
// float32 world corners, graph instances, alpha modes and geometry hierarchy that the renderer packs for the GPU, and
// evaluates the placement check in binary64 with the shader's error bound. Its outcomes, face identities and hierarchy
// cost therefore match the shader's for inputs clear of the check's thresholds. See
// docs/architecture/shared-scene-shader-contract.md, "Construct a checked edge".
namespace ludus::graphics::renderer::internal
{
/// MakeEdgeHit outcomes, numbered as the shader's WaveQuery.
enum class EdgeHitStatus : uint8
{
    Ready = LUDUS_WAVE_QUERY_READY,
    /// Bad input or scene data: a corner or triangle out of range, non-finite or degenerate geometry, a malformed
    /// hierarchy, or a point off the edge line or past an end.
    Invalid = LUDUS_WAVE_QUERY_INVALID,
    /// The hierarchy search exceeded its traversal stack.
    Capacity = LUDUS_WAVE_QUERY_CAPACITY,
    /// Outside this profile: an error interval touching a vertex, three or more faces, a duplicate or flat pair, or an
    /// alpha-masked face.
    Unsupported = LUDUS_WAVE_QUERY_UNSUPPORTED,
};
/// Words of SceneContext.Generation.
inline constexpr usize EDGE_HIT_GENERATION_WORDS = 2;
/// Faces of one edge: one for a knife edge, two for a wedge.
inline constexpr usize EDGE_HIT_MAX_FACES = LUDUS_WAVE_UTD_MAX_EDGE_FACES;
/// The shader's SCENE_INVALID_INDEX: an unused face slot.
inline constexpr uint32 EDGE_HIT_NO_TRIANGLE = LUDUS_GPU_PREVIEW_INVALID_TRIANGLE;
/// Traversal stack entries MakeEdgeHit may hold, as the shader's LUDUS_REFERENCE_STACK_SIZE.
inline constexpr uint32 EDGE_HIT_STACK_CAPACITY = LUDUS_REFERENCE_STACK_SIZE;
/// The shader's SCENE_EDGE_HIT_ERROR_FACTOR: gamma(n) = n u / (1 - n u) for n binary32 roundings of unit roundoff u.
inline constexpr float64 EDGE_HIT_ERROR_FACTOR =
    LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS * LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF /
    (1 - LUDUS_SCENE_EDGE_HIT_ERROR_ROUNDINGS * LUDUS_SCENE_EDGE_HIT_UNIT_ROUNDOFF);
using EdgeHitGeneration = StaticArray<uint32, EDGE_HIT_GENERATION_WORDS>;
using EdgeHitFaces = StaticArray<uint32, EDGE_HIT_MAX_FACES>;

/// CPU twin of the shader's EdgeHit.
struct EdgeHit final
{
    /// The requested point, unchanged.
    math::Vector3 PositionWorld{};
    /// Per-component bound in metres on the distance to the exact edge point.
    math::Vector3d PositionErrorWorld{};
    EdgeHitGeneration Generation{};
    /// Graph instance (ReferenceTriangle::ShaderInstance) of every face.
    uint32 InstanceIndex = 0;
    uint32 SeedTriangleIndex = 0;
    uint32 BeginCorner = 0;
    uint32 EndCorner = 0;
    /// Face triangles in ascending order; the second is EDGE_HIT_NO_TRIANGLE for a knife edge.
    EdgeHitFaces TriangleIndices{{EDGE_HIT_NO_TRIANGLE, EDGE_HIT_NO_TRIANGLE}};
    uint32 FaceCount = 0;
    bool IsValid = false;
};
/// Hierarchy cost of one MakeEdgeHit call.
struct EdgeHitSearchCost final
{
    /// Hierarchy nodes read; never more than the scene's node count.
    uint32 NodeVisits = 0;
    /// Most nodes waiting on the traversal stack at once; never more than the stack capacity.
    uint32 StackPeak = 0;
};
/// One MakeEdgeHit request: the shader call's arguments and the scene generation it reads.
struct EdgeHitRequest final
{
    EdgeHitGeneration Generation{};
    /// Index into ReferenceSceneData::Triangles, which is the shader's packed GetTriangle index.
    uint32 TriangleIndex = 0;
    uint32 BeginCorner = 0;
    uint32 EndCorner = 0;
    math::Vector3 PointWorld{};
    /// Traversal stack capacity in [1, EDGE_HIT_STACK_CAPACITY], as MakeEdgeHitWithCost takes it.
    uint32 StackCapacity = EDGE_HIT_STACK_CAPACITY;
};

/// Check that pointWorld lies on the line through beginWorld and endWorld within its rounding error and strictly
/// inside the segment, clear of both ends (the shader's CheckEdgeHitPlacement). Ready writes the per-component error
/// bound in metres; any other outcome preserves outErrorWorld.
[[nodiscard]] EdgeHitStatus CheckEdgeHitPlacement(math::Vector3 beginWorld,
                                                  math::Vector3 endWorld,
                                                  math::Vector3 pointWorld,
                                                  math::Vector3d& outErrorWorld) noexcept;
/// The shader's ResolveEdgeHit: MakeEdgeHit, which also reports in outHasNeighbor whether a triangle other than the
/// edge's faces, of any instance and alpha mode, comes within the point's error bound plus lineErrorWorld metres of it.
/// A negative lineErrorWorld skips that search, reads the same hierarchy nodes as MakeEdgeHit and reports false.
[[nodiscard]] EdgeHitStatus ResolveEdgeHit(const ReferenceSceneData& scene,
                                           const EdgeHitRequest& request,
                                           float64 lineErrorWorld,
                                           EdgeHit& outEdgeHit,
                                           EdgeHitSearchCost& outCost,
                                           bool& outHasNeighbor) noexcept;
/// The shader's MakeEdgeHitWithCost on the CPU scene. Ready writes outEdgeHit; any other outcome resets it to an empty
/// EdgeHit. outCost receives the hierarchy cost on every outcome.
[[nodiscard]] EdgeHitStatus MakeEdgeHit(const ReferenceSceneData& scene,
                                        const EdgeHitRequest& request,
                                        EdgeHit& outEdgeHit,
                                        EdgeHitSearchCost& outCost) noexcept;
/// The shader's IsEdgeHitCurrent: whether edgeHit is a Ready result of `generation` whose faces still belong to its
/// instance and have both seed corners.
[[nodiscard]] bool
IsEdgeHitCurrent(const ReferenceSceneData& scene, const EdgeHitGeneration& generation, const EdgeHit& edgeHit) noexcept;
} // namespace ludus::graphics::renderer::internal
