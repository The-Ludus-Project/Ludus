#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/planar_mask.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

/// @file
/// Analytic surfaces: spheres, unbounded planes, half-planes and planar masks that scene query interface v2 intersects
/// directly, without triangles. docs/development/render-graph-scene-shaders.md, "Trace analytic spheres and planes",
/// owns their conventions, supported materials and limits, and "Read a planar mask in a graph" the diffraction edges.
namespace ludus::graphics::renderer
{
/// Maximum analytic surfaces of one scene, the cooked format's limit. Every query tests each of them, so this is a
/// small list, not a mesh.
inline constexpr foundation::uint32 MAX_ANALYTIC_SURFACES = content::scene_format::MAX_ANALYTIC_SURFACES;
/// AnalyticSurfaceHit::Index of a miss.
inline constexpr foundation::uint32 INVALID_ANALYTIC_SURFACE = ~foundation::uint32{0};
/// Openings of a PlanarMask surface, shared with authoring and cooked scenes.
using PlanarMask = content::scene_format::PlanarMask;
/// One opening of a PlanarMask.
using PlanarMaskOpening = content::scene_format::PlanarMaskOpening;
/// Why a PlanarMask was refused.
using PlanarMaskError = content::scene_format::PlanarMaskError;
/// Most openings of one PlanarMask.
inline constexpr foundation::uint32 MAX_PLANAR_MASK_OPENINGS = content::scene_format::MAX_PLANAR_MASK_OPENINGS;
/// Most diffraction edges of one analytic surface.
inline constexpr foundation::uint32 MAX_ANALYTIC_EDGES = content::scene_format::MAX_PLANAR_MASK_BOUNDARIES;
/// Shape of an analytic surface in its local space. Values are the shader's ScenePrimitiveKind tags.
// NOLINTNEXTLINE(performance-enum-size): 32-bit shader tag.
enum class AnalyticSurfaceKind : foundation::uint32
{
    Sphere = LUDUS_SCENE_PRIMITIVE_KIND_SPHERE, ///< The unit sphere around the origin; its outside is the front.
    Plane = LUDUS_SCENE_PRIMITIVE_KIND_PLANE,   ///< The unbounded plane z = 0; its +Z side is the front.
    /// The half x >= 0 of the plane z = 0; its +Z side is the front. Its only edge is the local Y axis, which has no
    /// ends: an opaque knife edge for wave measurements (virtual_detector.hpp).
    HalfPlane = LUDUS_SCENE_PRIMITIVE_KIND_HALF_PLANE,
    /// AnalyticSurface::Mask selects the occupied region of z = 0. The +Z side is the front.
    PlanarMask = LUDUS_SCENE_PRIMITIVE_KIND_PLANAR_MASK,
};
/// One analytic surface of a scene. SceneShaderInputs::AnalyticSurfaces borrows a table of these.
struct AnalyticSurface final
{
    /// Stable nonzero identity of the source instance, as RenderGraphItem::SourceId.
    foundation::uint64 SourceId = 0;
    AnalyticSurfaceKind Kind = AnalyticSurfaceKind::Sphere; ///< Local shape.
    /// Finite, invertible map from local space to world metres. A sphere's radius is part of its scale. Uneven and
    /// mirroring maps are valid and keep the same front side.
    foundation::math::Affine3 ShapeToWorld{};
    /// Index into SceneShaderInputs::Materials, or DEFAULT_SCENE_MATERIAL for the neutral material.
    foundation::uint32 MaterialIndex = ~foundation::uint32{0};
    /// Interval openings or finite contours in local XY. Ignored for other shapes.
    // Keep partial aggregate callers warning-clean when this optional field is omitted.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    PlanarMask Mask{};
};
/// Why a scene's analytic surfaces were refused. SceneShaderDiagnostics::ErrorSourceId names the surface.
enum class AnalyticSurfaceError : foundation::uint8
{
    None,                ///< Every analytic surface was accepted, or the scene has none.
    Capacity,            ///< The scene has more than MAX_ANALYTIC_SURFACES; no single surface is named.
    Shape,               ///< Zero SourceId, unknown Kind, or a transform that is not finite and invertible.
    MissingMaterial,     ///< MaterialIndex is outside the table, or that material is invalid.
    UnsupportedMaterial, ///< The material has a texture, alpha mask or emission, which analytic surfaces lack.
    /// The graph traces rays but its package does not declare the "Analytic" scene query provider, so its closest-hit
    /// and visibility queries would pass through the surface.
    MissingProvider,
    /// The graph's "Analytic" provider was built before half-planes or planar masks, so its queries would trace this
    /// one as another shape. Build the graph again.
    StaleProvider,
    /// The surface's Mask is invalid; SceneShaderDiagnostics::MaskError and ErrorOpening say why and where.
    Mask,
};
/// The nearest intersection of a ray with analytic surfaces, computed on the CPU in binary64.
struct AnalyticSurfaceHit final
{
    foundation::uint32 Index = INVALID_ANALYTIC_SURFACE; ///< Surface table index.
    foundation::uint64 SourceId = 0;                     ///< Identity of that surface.
    foundation::float64 DistanceWorld = 0;               ///< Distance along the unit direction in metres.
    foundation::math::Vector3d PositionWorld{};          ///< Hit position in metres.
    foundation::math::Vector3d NormalWorld{};            ///< Unit normal of the front side, whichever side was hit.
    bool IsFrontFace = false;                            ///< The ray arrived from the front side.
};
/// One analytic screen edge. A contour side is finite and cannot drive an infinite-line estimator.
struct AnalyticEdge final
{
    foundation::uint64 SourceId = 0;                     ///< Identity of the surface.
    foundation::uint32 Index = INVALID_ANALYTIC_SURFACE; ///< Surface table index.
    /// Identity of the edge within its surface: 2 * opening + end, with end 0 for the opening's lower and 1 for its
    /// upper end. A half-plane has boundary 1. Contours use the zero-based side index.
    foundation::uint32 BoundaryId = 0;
    foundation::float64 LengthWorld = 0;          ///< Positive for a contour side, zero for an unbounded edge.
    foundation::float32 BoundaryLocal = 0;        ///< Local x of the edge.
    foundation::math::Vector3d PointWorld{};      ///< First endpoint or point at local y = 0, in metres.
    foundation::math::Vector3d TangentWorld{};    ///< Unit direction toward the next vertex or along local +Y.
    foundation::math::Vector3d OpaqueSideWorld{}; ///< Unit direction in the screen from the edge into its opaque side.
};
/// A straight segment, tested over the closed interval [MinDistanceWorld, MaxDistanceWorld] from OriginWorld.
struct AnalyticScreenSegment final
{
    foundation::math::Vector3d OriginWorld{};    ///< Finite start in metres.
    foundation::math::Vector3d DirectionWorld{}; ///< Unit direction.
    foundation::float64 MinDistanceWorld = 0;    ///< Nonnegative margin left out at the start, in metres.
    foundation::float64 MaxDistanceWorld = 0;    ///< End of the tested interval in metres; may be infinite.
};
/// True when a surface has a nonzero identity, a known kind, a finite, invertible transform and, for a PlanarMask,
/// valid openings. The material is not checked.
[[nodiscard]] bool IsAnalyticSurfaceValid(const AnalyticSurface& surface) noexcept;
/// Find the nearest intersection over the closed interval [minimumDistanceWorld, maximumDistanceWorld], with the same
/// conventions as the shader provider: a ray parallel to a plane misses it, a ray through a screen's edge hits it,
/// a ray may hit a sphere from inside, and equal distances resolve to the smaller SourceId, then the smaller index.
/// Tools use it to pick surfaces.
/// @param surfaces Surfaces to test; invalid ones are skipped. Borrowed for the call.
/// @param originWorld Finite ray origin in metres.
/// @param directionWorld Unit ray direction.
/// @param minimumDistanceWorld Finite, nonnegative start of the interval in metres.
/// @param maximumDistanceWorld End of the interval in metres; may be infinite.
/// @param outHit Receives the hit; unchanged on a miss.
/// @return True for a hit.
[[nodiscard]] bool TryTraceAnalyticSurfaces(foundation::BorrowedView<const AnalyticSurface> surfaces,
                                            foundation::math::Vector3d originWorld,
                                            foundation::math::Vector3d directionWorld,
                                            foundation::float64 minimumDistanceWorld,
                                            foundation::float64 maximumDistanceWorld,
                                            AnalyticSurfaceHit& outHit) noexcept;
/// Whether a surface is a screen, whose edges diffract: a HalfPlane or a PlanarMask.
[[nodiscard]] bool IsAnalyticScreen(const AnalyticSurface& surface) noexcept;
/// Number of edges of a valid screen, at most MAX_ANALYTIC_EDGES; zero for every other surface.
[[nodiscard]] foundation::uint32 GetAnalyticEdgeCount(const AnalyticSurface& surface) noexcept;
/// Read one edge of a screen, in ascending local x: the CPU mirror of GetSceneScreenEdge (scene_analytic.slang).
/// @param surfaces Surface table, borrowed for the call.
/// @param surfaceIndex Index into the table.
/// @param edgeIndex Edge below GetAnalyticEdgeCount of that surface.
/// @param outEdge Receives the edge; unchanged on failure.
/// @return False for an index out of range or an invalid surface.
[[nodiscard]] bool TryGetAnalyticEdge(foundation::BorrowedView<const AnalyticSurface> surfaces,
                                      foundation::uint32 surfaceIndex,
                                      foundation::uint32 edgeIndex,
                                      AnalyticEdge& outEdge) noexcept;
/// Location of a directed side in a borrowed analytic surface table.
struct ContourEdgeIndex final
{
    foundation::uint32 SurfaceIndex = INVALID_ANALYTIC_SURFACE; ///< Row of the owning screen.
    foundation::uint32 SegmentIndex = 0; ///< Zero-based side within that screen's evaluated mask.
};
/// Retrieve a directed side for endpoint ownership. PointWorld is the beginning and LengthWorld bounds the tangent.
/// The surface table is borrowed for the call. Invalid indices, surfaces and unbounded edges leave outEdge unchanged.
[[nodiscard]] bool TryGetContourEdge(foundation::BorrowedView<const AnalyticSurface> surfaces,
                                     ContourEdgeIndex index,
                                     AnalyticEdge& outEdge) noexcept;
/// Whether an opaque part of a screen crosses a segment: the CPU mirror of IsSceneScreenSegmentBlocked
/// (scene_analytic.slang). Spheres and planes are not screens and do not count.
///
/// A leg to a diffraction edge starts or ends on the screen that owns it. Pass that edge as ownedOrNull: its screen is
/// then ignored, but only when an end of the segment lies on the edge within MinDistanceWorld, because a line
/// through a point of a plane meets the plane nowhere else. Any other segment is tested against the whole screen, and
/// every other screen always counts.
/// @param surfaces Surfaces to test; invalid ones are skipped. Borrowed for the call.
/// @param segment Segment to test.
/// @param ownedOrNull Edge that an end of the segment lies on, or null for a segment between two free points.
[[nodiscard]] bool IsAnalyticScreenSegmentBlocked(foundation::BorrowedView<const AnalyticSurface> surfaces,
                                                  const AnalyticScreenSegment& segment,
                                                  const AnalyticEdge* ownedOrNull = nullptr) noexcept;
/// Short English explanation of a refused mask and its repair. Never empty; storage is static.
[[nodiscard]] const char* DescribePlanarMaskError(PlanarMaskError error) noexcept;
} // namespace ludus::graphics::renderer
