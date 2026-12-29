#pragma once

#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>

namespace ludus::graphics::renderer
{
/// Evaluate the selected parallel expression and pack its complement as open intervals in local metres.
/// The caller owns the node table for the call and supplies the geometry work and byte budgets. The frame is
/// validated but never baked into the mask. Apply it once through AnalyticSurface::ShapeToWorld at placement.
/// @return Success replaces outMask. Geometry failures, collapsed binary32 gaps, unsupported constant regions,
/// excessive openings and out-of-range coordinates leave it unchanged. diagnosticOrNull receives the reason.
[[nodiscard]] foundation::geometry::GeometryStatus
TryBuildPlanarMask(const foundation::geometry::PlanarConstruction& construction,
                   PlanarMask& outMask,
                   foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;
} // namespace ludus::graphics::renderer
