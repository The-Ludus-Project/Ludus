#pragma once

#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>

namespace ludus::graphics::renderer
{
/// Evaluate the selected parallel expression once and pack its openings, keeping the evaluated region.
///
/// Use it when visibility and the boundaries of the same evaluation are both needed. A region without boundaries is
/// accepted here: outMask then has no openings, and outRegion.Intervals tells an empty screen (no interval) from a
/// full plane (one interval). TryBuildPlanarMask owns the other conventions and failures.
/// @param construction Borrowed only during this call.
/// @param outMask Replaced only on success.
/// @param outRegion Replaced only on success. Boundary i of the region is boundary i of the mask, and its coordinate
/// rounded to binary32 is the mask's.
/// @param diagnosticOrNull Receives the reason of a failure.
[[nodiscard]] foundation::geometry::GeometryStatus
TryEvaluatePlanarScreen(const foundation::geometry::PlanarConstruction& construction,
                        PlanarMask& outMask,
                        foundation::geometry::PlanarRegion& outRegion,
                        foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;

/// Pack one opaque interval of an evaluated region as a mask that is open everywhere else.
///
/// Use one mask per interval for a region that needs more openings than one mask holds.
/// @param interval Interval with at least one finite end.
/// @return The mask. Check it with content::scene_format::FindPlanarMaskProblem, which rejects an end beyond
/// MAX_PLANAR_MASK_COORDINATE and an interval without ends.
[[nodiscard]] PlanarMask MakePlanarIntervalMask(const foundation::geometry::PlanarInterval& interval) noexcept;

/// Evaluate the selected parallel expression and pack its complement as open intervals in local metres.
/// The caller owns the node table for the call and supplies the geometry work and byte budgets. The frame is
/// validated but never baked into the mask. Apply it once through AnalyticSurface::ShapeToWorld at placement.
/// @return Success replaces outMask. Geometry failures, collapsed binary32 gaps, unsupported constant regions,
/// excessive openings and out-of-range coordinates leave it unchanged. diagnosticOrNull receives the reason.
[[nodiscard]] foundation::geometry::GeometryStatus
TryBuildPlanarMask(const foundation::geometry::PlanarConstruction& construction,
                   PlanarMask& outMask,
                   foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;
/// Evaluate a finite construction once for visibility and element extraction.
/// On success replace both outputs. A constant region has an empty mask and uses IsOccupiedAtInfinity
/// to distinguish a full plane from an empty screen. Failures preserve both outputs and report the
/// geometry diagnostic when requested. The node table is borrowed for this call only.
[[nodiscard]] foundation::geometry::GeometryStatus
TryEvaluateContourScreen(const foundation::geometry::PlanarConstruction& construction,
                         PlanarMask& outMask,
                         foundation::geometry::PlanarContours& outContours,
                         foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;

/// Evaluate a plane/rectangle expression once in local metres, preserving only its directed finite contours.
/// The caller supplies the node storage and evaluation budgets for the call. Apply the supporting frame at placement.
/// Empty, constant, over-capacity or unrepresentable results fail without changing outMask.
[[nodiscard]] foundation::geometry::GeometryStatus
TryBuildContourMask(const foundation::geometry::PlanarConstruction& construction,
                    PlanarMask& outMask,
                    foundation::geometry::GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;
} // namespace ludus::graphics::renderer
