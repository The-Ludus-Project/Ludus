#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/limits.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

/// @file
/// Analytic surfaces: spheres, unbounded planes and half-planes that scene query interface v2 intersects directly,
/// without triangles. docs/development/render-graph-authoring.md, "Trace analytic spheres and planes", owns their
/// conventions, supported materials and limits.
namespace ludus::graphics::renderer
{
/// Maximum analytic surfaces of one scene, the cooked format's limit. Every query tests each of them, so this is a
/// small list, not a mesh.
inline constexpr foundation::uint32 MAX_ANALYTIC_SURFACES = content::scene_format::MAX_ANALYTIC_SURFACES;
/// AnalyticSurfaceHit::Index of a miss.
inline constexpr foundation::uint32 INVALID_ANALYTIC_SURFACE = ~foundation::uint32{0};
/// Shape of an analytic surface in its local space. Values are the shader's ScenePrimitiveKind tags.
// NOLINTNEXTLINE(performance-enum-size): 32-bit shader tag.
enum class AnalyticSurfaceKind : foundation::uint32
{
    Sphere = LUDUS_SCENE_PRIMITIVE_KIND_SPHERE, ///< The unit sphere around the origin; its outside is the front.
    Plane = LUDUS_SCENE_PRIMITIVE_KIND_PLANE,   ///< The unbounded plane z = 0; its +Z side is the front.
    /// The half x >= 0 of the plane z = 0; its +Z side is the front. Its only edge is the local Y axis, which has no
    /// ends: an opaque knife edge for wave measurements (virtual_detector.hpp).
    HalfPlane = LUDUS_SCENE_PRIMITIVE_KIND_HALF_PLANE,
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
    /// The graph's "Analytic" provider was built before half-planes, so its queries would trace this one as another
    /// shape. Build the graph again.
    StaleProvider,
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
/// True when a surface has a nonzero identity, a known kind and a finite, invertible transform. The material is not
/// checked.
[[nodiscard]] bool IsAnalyticSurfaceValid(const AnalyticSurface& surface) noexcept;
/// Find the nearest intersection over the closed interval [minimumDistanceWorld, maximumDistanceWorld], with the same
/// conventions as the shader provider: a ray parallel to a plane misses it, a ray through a half-plane's edge hits it,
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
} // namespace ludus::graphics::renderer
