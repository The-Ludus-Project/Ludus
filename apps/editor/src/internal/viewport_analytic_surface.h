#pragma once

#include "mesh_silhouette.h"
#include "view_unprojection.h"

#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>

#include <QString>

namespace ludus::editor
{
struct RenderScene;
/// Drawn half-length of an infinite screen guide in local units.
inline constexpr foundation::float32 SCREEN_EDGE_LOCAL = 3;

/// The non-mesh surface selected in a ray graph.
struct AnalyticSurfacePick final
{
    QString Id;                      ///< Entity key; empty when no analytic surface was picked.
    foundation::uint64 SourceId = 0; ///< The surface's source identity, kept across save and reopen.
    foundation::math::Vector3d PositionWorld{};
    foundation::math::Vector3d NormalWorld{}; ///< Unit normal of the surface's front side.
    /// Metres from the camera, or from the near plane for an orthographic view.
    foundation::float64 DistanceWorld = 0;
    content::voxel::VoxelRayHit Cell{}; ///< IsHit distinguishes a grid from a sphere or plane.
    /// Miss for anything but a distance field. A failed march still selects its field, whose readout then names the
    /// failure; NormalWorld is zero.
    graphics::renderer::BoundedFieldStatus FieldStatus = graphics::renderer::BoundedFieldStatus::Miss;
    foundation::uint32 FieldSteps = 0; ///< Field evaluations of that march.
};
/// Find the first analytic surface of a scene that a pixel's ray meets, with the renderer's own CPU intersection.
/// @param rayWorld Ray from the near plane; its direction need not be a unit vector.
/// @param maximumParameter Ray parameter, in lengths of rayWorld.Direction, a hit must not exceed; may be infinite. A
/// surface exactly as far as a mesh there wins, because both are drawn at that depth and the mesh has other pixels.
/// @param unprojection Unprojection of the view, which locates its camera for DistanceWorld.
/// @return False without a hit; outPick is then unchanged.
[[nodiscard]] bool TryPickAnalyticSurface(const RenderScene& scene,
                                          const foundation::math::Ray3& rayWorld,
                                          foundation::float64 maximumParameter,
                                          const ViewUnprojection& unprojection,
                                          AnalyticSurfacePick& outPick,
                                          bool areAnalyticsShown = true,
                                          bool areVoxelsShown = false,
                                          bool areFieldsShown = false);
/// Distance, normal and source identity, such as "3.214 m · normal (0.000, 1.000, 0.000) · source 00c1…", with the
/// identity as 16 hexadecimal digits. A distance field adds the steps of its march, or names why the march failed and
/// the property that repairs it.
[[nodiscard]] QString FormatAnalyticSurfaceReadout(const AnalyticSurfacePick& pick);
/// Append the selection outline: three great circles of a sphere, or a plane's square of one Transform unit to each
/// side and its front normal. The square marks the placement; the plane itself has no edge. A half-plane's outline
/// starts at its edge, which runs three units to each side because it has no end.
/// @return False when storage runs out.
[[nodiscard]] bool AppendAnalyticSurfaceOutline(graphics::renderer::AnalyticSurfaceKind kind,
                                                const foundation::math::Affine3& shapeToWorld,
                                                const foundation::math::Matrix4& worldToClip,
                                                foundation::Array<SilhouetteSegment>& inoutSegments);
/// Append a planar mask's selection outline: each edge, three units to each side because it has no end, the two sides
/// of each opaque strip, one unit long where the screen has no end, and the front normal.
/// @param mask Valid openings; an invalid mask appends only the normal.
/// @return False when storage runs out.
[[nodiscard]] bool AppendPlanarMaskOutline(const graphics::renderer::PlanarMask& mask,
                                           const foundation::math::Affine3& shapeToWorld,
                                           const foundation::math::Matrix4& worldToClip,
                                           foundation::Array<SilhouetteSegment>& inoutSegments);
/// Bounds of a planar mask's edges and one unit around them, which framing a selected mask uses.
[[nodiscard]] foundation::math::Aabb3
ComputePlanarMaskOutlineBounds(const graphics::renderer::PlanarMask& mask,
                               const foundation::math::Affine3& shapeToWorld) noexcept;
/// Append the edges of a distance field's local bounds.
/// @return False when storage runs out.
[[nodiscard]] bool AppendFieldOutline(const graphics::renderer::BoundedField& field,
                                      const foundation::math::Affine3& fieldToWorld,
                                      const foundation::math::Matrix4& worldToClip,
                                      foundation::Array<SilhouetteSegment>& inoutSegments);
/// Bounds of a plane's outline square, which framing a selected plane or half-plane uses.
[[nodiscard]] foundation::math::Aabb3 ComputePlaneOutlineBounds(const foundation::math::Affine3& shapeToWorld) noexcept;
} // namespace ludus::editor
