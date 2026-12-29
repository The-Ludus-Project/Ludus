#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <ludus/foundation/math/scalar.hpp>

#include <cmath>

// The sphere solution follows Haines, Guenther and Akenine-Moeller, "Precision Improvements for Ray/Sphere
// Intersection", Ray Tracing Gems (2019), chapter 7, https://doi.org/10.1007/978-1-4842-4427-2_7, whose authors we
// thank: the discriminant comes from the ray's closest point and the second root is a quotient. The shader provider
// (scene_analytic.slang) uses the same method in binary32.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
namespace format = content::scene_format;
/// Inverse of a surface's linear map, by rows, in binary64.
struct WorldToShape final
{
    math::Vector3d RowX{};
    math::Vector3d RowY{};
    math::Vector3d RowZ{};
};
math::Vector3d ToDouble(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
bool TryInvertShape(const math::Affine3& shapeToWorld, WorldToShape& outInverse) noexcept
{
    const math::Vector3d x = ToDouble(shapeToWorld.Columns[0]);
    const math::Vector3d y = ToDouble(shapeToWorld.Columns[1]);
    const math::Vector3d z = ToDouble(shapeToWorld.Columns[2]);
    const math::Vector3d yz = math::Cross(y, z);
    const float64 determinant = math::Dot(x, yz);
    if (std::isfinite(determinant) == false || determinant == 0)
    {
        return false;
    }
    const float64 scale = 1 / determinant;
    outInverse.RowX = yz * scale;
    outInverse.RowY = math::Cross(z, x) * scale;
    outInverse.RowZ = math::Cross(x, y) * scale;
    return true;
}
math::Vector3d ToShape(const WorldToShape& inverse, math::Vector3d offsetWorld) noexcept
{
    return {math::Dot(inverse.RowX, offsetWorld),
            math::Dot(inverse.RowY, offsetWorld),
            math::Dot(inverse.RowZ, offsetWorld)};
}
math::Vector3d Normalize(math::Vector3d value) noexcept
{
    return value * (1 / std::sqrt(math::Dot(value, value)));
}
/// The boundaries of a valid screen; a half-plane's one opening is x < 0. Empty for every other surface.
format::PlanarMaskBoundaries GetScreenBoundaries(const AnalyticSurface& surface) noexcept
{
    format::PlanarMaskBoundaries boundaries;
    if (surface.Kind == AnalyticSurfaceKind::HalfPlane)
    {
        boundaries.Count = 1;
        boundaries.IsOpenBelow = true;
    }
    else if (surface.Kind == AnalyticSurfaceKind::PlanarMask)
    {
        boundaries = format::GetPlanarMaskBoundaries(surface.Mask);
    }
    return boundaries;
}
/// Distance in metres from a point to an edge's line.
float64 MeasureEdgeDistance(const AnalyticEdge& edge, math::Vector3d positionWorld) noexcept
{
    const math::Vector3d deltaWorld = positionWorld - edge.PointWorld;
    if (edge.LengthWorld > 0)
    {
        const float64 along = math::Clamp(math::Dot(deltaWorld, edge.TangentWorld), 0.0, edge.LengthWorld);
        return math::Length(deltaWorld - edge.TangentWorld * along);
    }
    const math::Vector3d offsetWorld = math::Cross(deltaWorld, edge.TangentWorld);
    return std::sqrt(math::Dot(offsetWorld, offsetWorld));
}
/// Whether an end of the segment lies on the edge's line. The segment's end is its interval's end plus the margin that
/// the start also leaves out.
bool IsEndpointOnEdge(const AnalyticScreenSegment& segment, const AnalyticEdge& edge) noexcept
{
    const float64 marginWorld = segment.MinDistanceWorld;
    if (MeasureEdgeDistance(edge, segment.OriginWorld) <= marginWorld)
    {
        return true;
    }
    const float64 lengthWorld = segment.MaxDistanceWorld + marginWorld;
    return std::isfinite(lengthWorld) == true &&
           MeasureEdgeDistance(edge, segment.OriginWorld + segment.DirectionWorld * lengthWorld) <= marginWorld;
}
bool IsWithin(float64 distance, float64 minimum, float64 maximum) noexcept
{
    return distance >= minimum && distance <= maximum;
}
// Use the same half-open crossing rule as FoundationGeometry on the published binary32 vertices.
bool IsScreenOpen(const AnalyticSurface& surface, float64 u, float64 v) noexcept
{
    const PlanarMask& mask = surface.Mask;
    if (surface.Kind != AnalyticSurfaceKind::PlanarMask || mask.SegmentCount == 0)
    {
        return format::IsPlanarMaskOpen(GetScreenBoundaries(surface), u);
    }
    bool isOccupied = mask.IsOccupiedAtInfinity;
    for (uint32 index = 0; index < mask.SegmentCount; ++index)
    {
        const format::PlanarMaskSegment& edge = mask.Segments[index];
        const float64 beginU = static_cast<float64>(edge.BeginU);
        const float64 beginV = static_cast<float64>(edge.BeginV);
        const float64 endU = static_cast<float64>(edge.EndU);
        const float64 endV = static_cast<float64>(edge.EndV);
        const float64 side = (endU - beginU) * (v - beginV) - (endV - beginV) * (u - beginU);
        if (side == 0 && (u - beginU) * (u - endU) + (v - beginV) * (v - endV) <= 0)
        {
            return false;
        }
        if ((beginV > v) != (endV > v) && ((endV > beginV) == (side > 0)))
        {
            isOccupied = isOccupied == false;
        }
    }
    return isOccupied == false;
}
/// The nearest root over the interval, in units of the world direction.
bool TryIntersectShape(const AnalyticSurface& surface,
                       math::Vector3d originLocal,
                       math::Vector3d directionLocal,
                       float64 minimum,
                       float64 maximum,
                       float64& outDistance) noexcept
{
    if (surface.Kind != AnalyticSurfaceKind::Sphere)
    {
        if (directionLocal.Z == 0)
        {
            return false;
        }
        const float64 distance = -originLocal.Z / directionLocal.Z;
        if (IsWithin(distance, minimum, maximum) == false ||
            (IsAnalyticScreen(surface) == true && IsScreenOpen(surface,
                                                               originLocal.X + directionLocal.X * distance,
                                                               originLocal.Y + directionLocal.Y * distance) == true))
        {
            return false;
        }
        outDistance = distance;
        return true;
    }
    const float64 quadratic = math::Dot(directionLocal, directionLocal);
    if ((quadratic > 0) == false)
    {
        return false;
    }
    const float64 halfLinear = -math::Dot(originLocal, directionLocal);
    const math::Vector3d closest = originLocal + directionLocal * (halfLinear / quadratic);
    const float64 discriminant = 1 - math::Dot(closest, closest);
    if ((discriminant >= 0) == false)
    {
        return false;
    }
    const float64 root = std::sqrt(quadratic * discriminant);
    const float64 sum = halfLinear + (halfLinear < 0 ? -root : root);
    const float64 originLength = std::sqrt(math::Dot(originLocal, originLocal));
    const float64 constant = (originLength - 1) * (originLength + 1);
    const float64 first = sum == 0 ? 0 : constant / sum;
    const float64 second = sum / quadratic;
    const float64 near = first < second ? first : second;
    const float64 far = first < second ? second : first;
    if (IsWithin(near, minimum, maximum) == true)
    {
        outDistance = near;
        return true;
    }
    if (IsWithin(far, minimum, maximum) == true)
    {
        outDistance = far;
        return true;
    }
    return false;
}
} // namespace
bool IsAnalyticSurfaceValid(const AnalyticSurface& surface) noexcept
{
    math::Matrix3 normalMatrix;
    return surface.SourceId != 0 &&
           (surface.Kind == AnalyticSurfaceKind::Sphere || surface.Kind == AnalyticSurfaceKind::Plane ||
            surface.Kind == AnalyticSurfaceKind::HalfPlane ||
            (surface.Kind == AnalyticSurfaceKind::PlanarMask &&
             format::FindPlanarMaskProblem(surface.Mask).Error == PlanarMaskError::None)) &&
           math::IsFinite(surface.ShapeToWorld) == true &&
           math::TryNormalMatrix(surface.ShapeToWorld, {}, normalMatrix) == math::MathStatus::Success;
}
bool TryTraceAnalyticSurfaces(BorrowedView<const AnalyticSurface> surfaces,
                              math::Vector3d originWorld,
                              math::Vector3d directionWorld,
                              // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): start, then end, of one interval.
                              float64 minimumDistanceWorld,
                              float64 maximumDistanceWorld,
                              AnalyticSurfaceHit& outHit) noexcept
{
    AnalyticSurfaceHit nearest;
    nearest.DistanceWorld = maximumDistanceWorld;
    for (usize index = 0; surfaces.IsValid() == true && index < surfaces.GetSize(); ++index)
    {
        const AnalyticSurface& surface = surfaces[index];
        WorldToShape inverse;
        if (IsAnalyticSurfaceValid(surface) == false || TryInvertShape(surface.ShapeToWorld, inverse) == false)
        {
            continue;
        }
        const math::Vector3d originLocal = ToShape(inverse, originWorld - ToDouble(surface.ShapeToWorld.Translation));
        const math::Vector3d directionLocal = ToShape(inverse, directionWorld);
        float64 distance = 0;
        if (TryIntersectShape(surface,
                              originLocal,
                              directionLocal,
                              minimumDistanceWorld,
                              nearest.DistanceWorld,
                              distance) == false ||
            (nearest.Index != INVALID_ANALYTIC_SURFACE && distance == nearest.DistanceWorld &&
             surface.SourceId >= nearest.SourceId))
        {
            continue;
        }
        math::Vector3d normalLocal = {0, 0, 1};
        if (surface.Kind == AnalyticSurfaceKind::Sphere)
        {
            normalLocal = originLocal + directionLocal * distance;
        }
        // The inverse transpose keeps the front side under a mirroring transform.
        const math::Vector3d normalWorld =
            inverse.RowX * normalLocal.X + inverse.RowY * normalLocal.Y + inverse.RowZ * normalLocal.Z;
        nearest.Index = static_cast<uint32>(index);
        nearest.SourceId = surface.SourceId;
        nearest.DistanceWorld = distance;
        nearest.PositionWorld = originWorld + directionWorld * distance;
        nearest.NormalWorld = normalWorld * (1 / std::sqrt(math::Dot(normalWorld, normalWorld)));
        nearest.IsFrontFace = math::Dot(normalWorld, directionWorld) < 0;
    }
    if (nearest.Index == INVALID_ANALYTIC_SURFACE)
    {
        return false;
    }
    outHit = nearest;
    return true;
}
bool IsAnalyticScreen(const AnalyticSurface& surface) noexcept
{
    return surface.Kind == AnalyticSurfaceKind::HalfPlane || surface.Kind == AnalyticSurfaceKind::PlanarMask;
}
uint32 GetAnalyticEdgeCount(const AnalyticSurface& surface) noexcept
{
    return GetScreenBoundaries(surface).Count;
}
bool TryGetAnalyticEdge(BorrowedView<const AnalyticSurface> surfaces,
                        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): surface, then its edge.
                        uint32 surfaceIndex,
                        uint32 edgeIndex,
                        AnalyticEdge& outEdge) noexcept
{
    if (surfaces.IsValid() == false || surfaceIndex >= surfaces.GetSize() ||
        IsAnalyticSurfaceValid(surfaces[surfaceIndex]) == false)
    {
        return false;
    }
    const AnalyticSurface& surface = surfaces[surfaceIndex];
    const format::PlanarMaskBoundaries boundaries = GetScreenBoundaries(surface);
    if (edgeIndex >= boundaries.Count)
    {
        return false;
    }
    AnalyticEdge edge;
    edge.SourceId = surface.SourceId;
    edge.Index = surfaceIndex;
    edge.BoundaryId = edgeIndex + (boundaries.IsOpenBelow == true ? 1 : 0);
    edge.BoundaryLocal = boundaries.ValuesLocal[edgeIndex];
    const math::Vector3d axisXWorld = ToDouble(surface.ShapeToWorld.Columns[0]);
    edge.PointWorld =
        ToDouble(surface.ShapeToWorld.Translation) + axisXWorld * static_cast<float64>(edge.BoundaryLocal);
    edge.TangentWorld = Normalize(ToDouble(surface.ShapeToWorld.Columns[1]));
    const math::Vector3d acrossWorld =
        Normalize(axisXWorld - edge.TangentWorld * math::Dot(axisXWorld, edge.TangentWorld));
    // The screen is opaque above an opening's upper end and below its lower end.
    const bool isUpperEnd = edge.BoundaryId % format::PLANAR_MASK_OPENING_ENDS != 0;
    edge.OpaqueSideWorld = isUpperEnd == true ? acrossWorld : acrossWorld * -1.0;
    outEdge = edge;
    return true;
}
bool TryGetContourEdge(BorrowedView<const AnalyticSurface> surfaces,
                       uint32 surfaceIndex,
                       uint32 segmentIndex,
                       AnalyticEdge& outEdge) noexcept
{
    if (surfaces.IsValid() == false || surfaceIndex >= surfaces.GetSize())
    {
        return false;
    }
    const AnalyticSurface& surface = surfaces[surfaceIndex];
    if (surface.Kind != AnalyticSurfaceKind::PlanarMask || IsAnalyticSurfaceValid(surface) == false ||
        segmentIndex >= surface.Mask.SegmentCount)
    {
        return false;
    }
    const format::PlanarMaskSegment& side = surface.Mask.Segments[segmentIndex];
    const math::Vector3d u = ToDouble(surface.ShapeToWorld.Columns[0]);
    const math::Vector3d v = ToDouble(surface.ShapeToWorld.Columns[1]);
    const math::Vector3d spanWorld = u * (static_cast<float64>(side.EndU) - static_cast<float64>(side.BeginU)) +
                                     v * (static_cast<float64>(side.EndV) - static_cast<float64>(side.BeginV));
    AnalyticEdge edge;
    edge.Index = surfaceIndex;
    edge.SourceId = surface.SourceId;
    edge.BoundaryId = segmentIndex;
    edge.PointWorld = ToDouble(surface.ShapeToWorld.Translation) + u * static_cast<float64>(side.BeginU) +
                      v * static_cast<float64>(side.BeginV);
    edge.LengthWorld = math::Length(spanWorld);
    edge.TangentWorld = Normalize(spanWorld);
    edge.OpaqueSideWorld = Normalize(math::Cross(edge.TangentWorld, math::Cross(u, v)));
    outEdge = edge;
    return true;
}

bool IsAnalyticScreenSegmentBlocked(BorrowedView<const AnalyticSurface> surfaces,
                                    const AnalyticScreenSegment& segment,
                                    const AnalyticEdge* ownedOrNull) noexcept
{
    const bool isOwnerExcluded = ownedOrNull != nullptr && IsEndpointOnEdge(segment, *ownedOrNull) == true;
    for (usize index = 0; surfaces.IsValid() == true && index < surfaces.GetSize(); ++index)
    {
        AnalyticSurfaceHit unusedHit;
        if (IsAnalyticScreen(surfaces[index]) == true &&
            (isOwnerExcluded == false || ownedOrNull->Index != index ||
             ownedOrNull->SourceId != surfaces[index].SourceId) &&
            segment.MaxDistanceWorld >= segment.MinDistanceWorld &&
            TryTraceAnalyticSurfaces({&surfaces[index], 1},
                                     segment.OriginWorld,
                                     segment.DirectionWorld,
                                     segment.MinDistanceWorld,
                                     segment.MaxDistanceWorld,
                                     unusedHit) == true)
        {
            return true;
        }
    }
    return false;
}
const char* DescribePlanarMaskError(PlanarMaskError error) noexcept
{
    switch (error)
    {
        case PlanarMaskError::None:
            return "The mask is valid.";
        case PlanarMaskError::InvalidContour:
            return "Provide closed loops of nonzero segments in order, without interval openings.";
        case PlanarMaskError::OpeningCount:
            return "A mask has one or two openings. Set the count to 1 or 2.";
        case PlanarMaskError::Coordinate:
            return "Every end of an opening must be a finite number within 1,000,000 units of the mask's origin.";
        case PlanarMaskError::Inverted:
            return "An opening's end must be greater than its beginning. Swap them or widen the opening.";
        case PlanarMaskError::Overlapping:
            return "The openings overlap or are out of order. List them along local X, and begin each one after the "
                   "one before it ends.";
        case PlanarMaskError::Touching:
            return "Two openings touch, so no opaque strip separates them. Leave a gap, or use one wider opening.";
        case PlanarMaskError::NoBoundary:
            return "An opening without ends leaves no screen. Give it a beginning or an end.";
    }
    return "Unknown planar mask error.";
}
} // namespace ludus::graphics::renderer
