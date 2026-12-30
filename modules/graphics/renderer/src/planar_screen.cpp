#include <ludus/graphics/renderer/planar_screen.hpp>

#include <ludus/content/scene_format/planar_mask.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/geometry/status.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace format = content::scene_format;

namespace
{
using Status = geometry::GeometryStatus;

[[nodiscard]] Status Reject(geometry::GeometryDiagnostic* diagnosticOrNull,
                            const geometry::GeometryDiagnostic& diagnostic) noexcept
{
    if (diagnosticOrNull != nullptr)
    {
        *diagnosticOrNull = diagnostic;
    }
    return diagnostic.Code;
}
} // namespace

geometry::GeometryStatus TryEvaluatePlanarScreen(const geometry::PlanarConstruction& construction,
                                                 PlanarMask& outMask,
                                                 geometry::PlanarRegion& outRegion,
                                                 geometry::GeometryDiagnostic* diagnosticOrNull) noexcept
{
    geometry::PlanarConstruction input = construction;
    input.ShouldCheckFloat32 = true;
    geometry::PlanarRegion region;
    const Status status = geometry::TryEvaluatePlanarRegion(input, region, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    const auto reject = [&](Status reason, const char* property, float64 requested = 0, float64 limit = 0) noexcept {
        return Reject(diagnosticOrNull,
                      {
                          .Code = reason,
                          .SourceElement = input.Root,
                          .Property = property,
                          .RangeStart = requested,
                          .RangeEnd = limit,
                      });
    };
    if (region.Boundaries.IsEmpty() == true)
    {
        outMask = {};
        outRegion = Move(region);
        return Status::Success;
    }

    // A transition into opaque material closes an opening. If the first transition closes one, it began at -infinity.
    const bool isOpenBelow = region.Boundaries[0].OccupiedSide == geometry::PlanarSide::Positive;
    const bool isOpenAbove =
        region.Boundaries[region.Boundaries.GetSize() - 1].OccupiedSide == geometry::PlanarSide::Negative;
    const usize endCount =
        region.Boundaries.GetSize() + (isOpenBelow == true ? 1U : 0U) + (isOpenAbove == true ? 1U : 0U);
    const usize count = endCount / format::PLANAR_MASK_OPENING_ENDS;
    if (count > MAX_PLANAR_MASK_OPENINGS)
    {
        return reject(Status::CapacityExceeded, "Openings", static_cast<float64>(count), MAX_PLANAR_MASK_OPENINGS);
    }
    PlanarMask candidate;
    candidate.OpeningCount = static_cast<uint32>(count);
    candidate.Flags = (isOpenBelow == true ? format::PLANAR_MASK_OPEN_BELOW : 0U) |
                      (isOpenAbove == true ? format::PLANAR_MASK_OPEN_ABOVE : 0U);
    constexpr float64 COORDINATE_LIMIT = static_cast<float64>(format::MAX_PLANAR_MASK_COORDINATE);
    uint32 opening = 0;
    for (const geometry::PlanarBoundary& boundary : region.Boundaries)
    {
        if (boundary.U < -COORDINATE_LIMIT || boundary.U > COORDINATE_LIMIT)
        {
            return reject(Status::OutOfRange, "Coordinate", boundary.U, COORDINATE_LIMIT);
        }
        if (boundary.OccupiedSide == geometry::PlanarSide::Negative)
        {
            candidate.Openings[opening].BeginLocal = static_cast<float32>(boundary.U);
        }
        else
        {
            candidate.Openings[opening].EndLocal = static_cast<float32>(boundary.U);
            ++opening;
        }
    }
    if (format::FindPlanarMaskProblem(candidate).Error != PlanarMaskError::None)
    {
        return reject(Status::UnsupportedPrecision, "Openings");
    }
    outMask = candidate;
    outRegion = Move(region);
    return Status::Success;
}

PlanarMask MakePlanarIntervalMask(const geometry::PlanarInterval& interval) noexcept
{
    PlanarMask mask;
    if (interval.Lower.IsInfinite == false)
    {
        mask.Flags |= format::PLANAR_MASK_OPEN_BELOW;
        mask.Openings[mask.OpeningCount++].EndLocal = static_cast<float32>(interval.Lower.U);
    }
    if (interval.Upper.IsInfinite == false)
    {
        mask.Flags |= format::PLANAR_MASK_OPEN_ABOVE;
        mask.Openings[mask.OpeningCount++].BeginLocal = static_cast<float32>(interval.Upper.U);
    }
    return mask;
}

geometry::GeometryStatus TryBuildPlanarMask(const geometry::PlanarConstruction& construction,
                                            PlanarMask& outMask,
                                            geometry::GeometryDiagnostic* diagnosticOrNull) noexcept
{
    PlanarMask mask;
    geometry::PlanarRegion region;
    const Status status = TryEvaluatePlanarScreen(construction, mask, region, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    if (region.Boundaries.IsEmpty() == true)
    {
        return Reject(diagnosticOrNull,
                      {
                          .Code = Status::UnsupportedRepresentation,
                          .SourceElement = construction.Root,
                          .Property = region.Intervals.IsEmpty() == true ? "EmptyScreen" : "FullPlane",
                      });
    }
    outMask = mask;
    return Status::Success;
}

geometry::GeometryStatus TryEvaluateContourScreen(const geometry::PlanarConstruction& construction,
                                                  PlanarMask& outMask,
                                                  geometry::PlanarContours& outContours,
                                                  geometry::GeometryDiagnostic* diagnosticOrNull) noexcept
{
    geometry::PlanarConstruction input = construction;
    input.ShouldCheckFloat32 = true;
    geometry::PlanarContours contours;
    const Status status = geometry::TryEvaluatePlanarContours(input, contours, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    const usize count = contours.Segments.GetSize();
    const auto reject = [&](Status reason, const char* property) noexcept {
        return Reject(diagnosticOrNull,
                      {
                          .Code = reason,
                          .SourceElement = input.Root,
                          .Property = property,
                          .RangeStart = static_cast<float64>(count),
                          .RangeEnd = format::MAX_PLANAR_SEGMENTS,
                      });
    };
    if (count == 0)
    {
        outMask = {};
        outContours = Move(contours);
        return Status::Success;
    }
    if (count > format::MAX_PLANAR_SEGMENTS)
    {
        return reject(Status::CapacityExceeded, "Segments");
    }
    PlanarMask candidate;
    candidate.IsOccupiedAtInfinity = contours.IsOccupiedAtInfinity;
    for (const geometry::PlanarSegment& edge : contours.Segments)
    {
        const math::Vector2d begin = contours.Vertices[edge.BeginVertex].Position;
        const math::Vector2d end = contours.Vertices[edge.EndVertex].Position;
        candidate.Segments[candidate.SegmentCount++] = {static_cast<float32>(begin.X),
                                                        static_cast<float32>(begin.Y),
                                                        static_cast<float32>(end.X),
                                                        static_cast<float32>(end.Y)};
    }
    if (format::FindPlanarMaskProblem(candidate).Error != PlanarMaskError::None)
    {
        return reject(Status::OutOfRange, "Coordinate");
    }
    outContours = Move(contours);
    outMask = candidate;
    return Status::Success;
}

geometry::GeometryStatus TryBuildContourMask(const geometry::PlanarConstruction& construction,
                                             PlanarMask& outMask,
                                             geometry::GeometryDiagnostic* diagnosticOrNull) noexcept
{
    geometry::PlanarContours contours;
    PlanarMask candidate;
    const Status status = TryEvaluateContourScreen(construction, candidate, contours, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    if (contours.Segments.IsEmpty() == true)
    {
        return Reject(diagnosticOrNull,
                      {
                          .Code = Status::UnsupportedRepresentation,
                          .SourceElement = construction.Root,
                          .Property = contours.IsOccupiedAtInfinity == true ? "FullPlane" : "EmptyScreen",
                          .RangeEnd = format::MAX_PLANAR_SEGMENTS,
                      });
    }
    outMask = candidate;
    return Status::Success;
}
} // namespace ludus::graphics::renderer
