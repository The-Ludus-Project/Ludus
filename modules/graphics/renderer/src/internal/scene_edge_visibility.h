#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include "reference_data.h"
#include "scene_edge_hit.h"

// CPU twin of scene_edge_visibility.slang: the numerical segment and the triangle exclusions of each leg between a
// checked mesh edge point and a light or a sensor hit (issue 3942). The contact analysis runs in binary64 on the
// float32 corners and position errors that the renderer packs for the GPU, with the shader's error bounds, so both
// admit the same legs clear of the thresholds. A CPU trace of the segment then classifies the leg. See
// docs/architecture/shared-scene-shader-contract.md, "Edge visibility for diffraction".
namespace ludus::graphics::renderer::internal
{
/// Why a leg can or cannot be traced: Ready, or the failure reason the shader latches (LUDUS_SCENE_FAILURE_*).
enum class EdgeVisibilityStatus : uint8
{
    Ready,
    /// An EdgeHit that MakeEdgeHit never published, or a receiver or light triangle out of range.
    InvalidArgument = LUDUS_SCENE_FAILURE_INVALID_ARGUMENT,
    /// The hierarchy search that checks the edge exceeded its traversal stack.
    Traversal = LUDUS_SCENE_FAILURE_TRAVERSAL,
    /// Endpoints that give no finite unit ray, or a leg that grazes a face, collapses, or starts where another surface
    /// touches the edge point.
    InvalidRay = LUDUS_SCENE_FAILURE_INVALID_RAY,
    /// A stale, edited or incomplete EdgeHit.
    HitRecord = LUDUS_SCENE_FAILURE_HIT_RECORD,
};
/// The endpoint fields of an IncidentLightSample or LightSample that a visibility query reads.
struct EdgeVisibilityLight final
{
    /// Sampled position of a finite light, in world metres.
    math::Vector3 PositionWorld{};
    /// Unit direction toward an infinite light. A finite light does not read it.
    math::Vector3 DirectionWorld{};
    /// Packed triangle of a mesh emitter's sample, or EDGE_HIT_NO_TRIANGLE.
    uint32 TriangleIndex = EDGE_HIT_NO_TRIANGLE;
    bool HasFiniteEndpoint = false;
};
/// The SurfaceHit fields that TestVisibilityToEdge reads.
struct EdgeVisibilityReceiver final
{
    math::Vector3 PositionWorld{};
    uint32 TriangleIndex = EDGE_HIT_NO_TRIANGLE;
};
/// One ray to trace for a leg, over [0, MaximumDistanceWorld] metres.
struct EdgeVisibilitySegment final
{
    math::Vector3 OriginWorld{};
    /// Unit direction.
    math::Vector3d DirectionWorld{};
    float64 MaximumDistanceWorld = 0;
    /// The edge's faces, proved to touch the segment only at the edge point.
    EdgeHitFaces ExcludedTriangles{{EDGE_HIT_NO_TRIANGLE, EDGE_HIT_NO_TRIANGLE}};
};

/// Bound in metres on how far from the edge point a line in unit directionWorld can still touch the face with these
/// corners, or a negative value when the line grazes the face too closely to bound it (the shader's
/// BoundEdgeFaceContact). The corners must span a triangle; contactRadiusWorld bounds the line's distance from the
/// edge at the edge point.
[[nodiscard]] float64 BoundEdgeFaceContact(math::Vector3 beginWorld,
                                           math::Vector3 endWorld,
                                           math::Vector3 oppositeWorld,
                                           math::Vector3d directionWorld,
                                           float64 contactRadiusWorld) noexcept;
/// The segment that TestVisibility traces from an edge point to a light sample. Ready writes outSegment; any other
/// status preserves it.
[[nodiscard]] EdgeVisibilityStatus MakeEdgeLightSegment(const ReferenceSceneData& scene,
                                                        const EdgeHitGeneration& generation,
                                                        const EdgeHit& receiver,
                                                        const EdgeVisibilityLight& light,
                                                        EdgeVisibilitySegment& outSegment) noexcept;
/// The segment that TestVisibilityToEdge traces from a surface hit to an edge point. Ready writes outSegment; any other
/// status preserves it.
[[nodiscard]] EdgeVisibilityStatus MakeEdgeReceiverSegment(const ReferenceSceneData& scene,
                                                           const EdgeHitGeneration& generation,
                                                           const EdgeVisibilityReceiver& receiver,
                                                           const EdgeHit& edge,
                                                           EdgeVisibilitySegment& outSegment) noexcept;
} // namespace ludus::graphics::renderer::internal
