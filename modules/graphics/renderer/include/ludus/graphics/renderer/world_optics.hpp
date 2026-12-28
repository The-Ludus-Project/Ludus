#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

namespace ludus::graphics::renderer
{
struct RenderGraphSceneDescription;

/// A World query match scoped to a single immutable render scene publication.
struct OpticalIdentity final
{
    foundation::uint64 SourceId = 0;         ///< WorldQueryMember::SourceId in the selected role.
    foundation::uint64 SourceGeneration = 0; ///< Nonzero RenderGraphSceneDescription revision, renewed on changes.
};

/// One infinite boundary. The owner and index are host metadata, separate from the three project shader fields.
struct WorldKnifeEdge final
{
    OpticalIdentity Owner;                               ///< Check both parts before using the index.
    foundation::uint32 Index = INVALID_ANALYTIC_SURFACE; ///< Index in the submitted analytic surface table.
    foundation::math::Vector3 OriginWorld{};             ///< Point on the line in metres.
    foundation::math::Vector3 DirectionWorld{};          ///< Unit tangent along local +Y.
    foundation::math::Vector3 CoveredDirectionWorld{};   ///< Unit vector into the opaque side.
    foundation::math::Vector3 NormalWorld{};             ///< Front normal, independent of the covered side.
};

/// Resolve a unique half-plane by identity. Requires a rigid frame, allowing reversal of local X.
/// Borrows the scene for this call. Missing, stale, ambiguous or invalid inputs preserve outEdge.
[[nodiscard]] bool TryGetWorldKnifeEdge(const RenderGraphSceneDescription& scene,
                                        OpticalIdentity identity,
                                        WorldKnifeEdge& outEdge) noexcept;

/// Resolve the passive measurement plane, independently of lighting. The two axes and centre define its
/// infinite frame, width and height bound sampling only. Returns false without changing outPlane on failure.
[[nodiscard]] bool TryGetWorldSensorPlane(const RenderGraphSceneDescription& scene,
                                          OpticalIdentity identity,
                                          VirtualDetector& outPlane) noexcept;

/// Resolve the single active point light independently of detector placement. WavelengthWorld is in metres,
/// zero for a legacy light with no override. Returns false without changing outSource on failure.
[[nodiscard]] bool TryGetWorldPointSource(const RenderGraphSceneDescription& scene,
                                          OpticalIdentity identity,
                                          DirectLight& outSource) noexcept;

/// Test the analytic part of either leg from a point on an infinite edge to another point, both in metres.
/// The start is constructed from the checked owner and signed distance along the edge. All other surfaces
/// participate over the closed segment. Returns false for a stale owner, invalid data or coplanar leg,
/// preserving outIsBlocked. Mesh visibility remains a separate query.
[[nodiscard]] bool TryTestWorldEdgeLeg(const RenderGraphSceneDescription& scene,
                                       const WorldKnifeEdge& edge,
                                       foundation::float64 alongWorld,
                                       foundation::math::Vector3d otherWorld,
                                       bool& outIsBlocked) noexcept;
} // namespace ludus::graphics::renderer
