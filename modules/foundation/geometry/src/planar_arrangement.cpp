#include "internal/planar_arrangement.hpp"

#include "internal/planar_expression.hpp"

#include <ludus/foundation/geometry/planar_contour.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::foundation::geometry::internal
{
namespace
{
using math::Vector2d;

// Quantum of an oblique rotation, shared by every side built from one authored angle.
constexpr float64 TICKS_PER_RADIAN = 0x1p40;
// An eighth of a turn, rounded to nearest by halving a quarter turn in integers.
constexpr int64 EIGHTH_TURN_TICKS = (static_cast<int64>(math::kHalfPi * TICKS_PER_RADIAN) + 1) / 2;
// Displacement of a rotated term per unit of its magnitude, in radians. Rounding to the quantum turns a side by at
// most 2^-41. The reduction by quarter turns, the direction and the corner sums add less than 2^-43 together.
constexpr float64 ROTATION_ERROR_SCALE = 0x1p-40;
// Factor between a summed error bound and the smallest accepted separation.
constexpr float64 SEPARATION_MARGIN = 2;
// A side must exceed its own corner errors by this factor to keep its direction.
constexpr float64 MIN_SIDE_ERRORS = 16;
// Headroom for the extrapolated crossing of nearly parallel sides.
constexpr float64 CROSSING_HEADROOM = 0x1p90;

enum class SideRelation : uint8
{
    Left,
    On,
    Right,
    Unresolved,
};

[[nodiscard]] usize GetTurns(const PlanarShape& shape, usize side) noexcept
{
    return (shape.Rotation.Quarter + side) % SIDE_COUNT;
}

[[nodiscard]] Vector2d GetCorner(const PlanarShape& shape, usize corner) noexcept
{
    return {shape.CornerU[corner].Value, shape.CornerV[corner].Value};
}

// The relation when the point has the larger coordinate is the side of increasing coordinates.
[[nodiscard]] SideRelation
CompareCoordinates(const PlanarCoordinate& point, const PlanarCoordinate& line, bool isLeftIncreasing) noexcept
{
    const SideRelation above = isLeftIncreasing == true ? SideRelation::Left : SideRelation::Right;
    const SideRelation below = isLeftIncreasing == true ? SideRelation::Right : SideRelation::Left;
    const float64 error = point.Error + line.Error;
    if (error == 0)
    {
        if (point.Value != line.Value)
        {
            return point.Value > line.Value ? above : below;
        }
        // Equal rounded values with unequal remainders hide a real separation.
        return point.Residual == line.Residual ? SideRelation::On : SideRelation::Unresolved;
    }
    const float64 difference = point.Value - line.Value;
    if (math::Abs(difference) <= SEPARATION_MARGIN * error)
    {
        return SideRelation::Unresolved;
    }
    return difference > 0 ? above : below;
}

[[nodiscard]] SideRelation RelateToSide(const PlanarShape& shape, usize side, const PlanarPoint& point) noexcept
{
    const PlanarCoordinate& lineU = shape.CornerU[side];
    const PlanarCoordinate& lineV = shape.CornerV[side];
    if (shape.Rotation.Ticks == 0)
    {
        // The interior is up for a side along +u, then rotates with it.
        const usize turns = GetTurns(shape, side);
        return turns % 2 == 0 ? CompareCoordinates(point.V, lineV, turns == 0)
                              : CompareCoordinates(point.U, lineU, turns != 1);
    }
    const Vector2d offset{point.U.Value - lineU.Value, point.V.Value - lineV.Value};
    const float64 distance = Cross(GetSideDirection(shape, side), offset);
    const float64 lever = math::Abs(offset.X) + math::Abs(offset.Y);
    const float64 error = point.U.Error + point.V.Error + 2 * shape.Error + lever * ROTATION_ERROR_SCALE;
    if (math::Abs(distance) <= SEPARATION_MARGIN * error)
    {
        return SideRelation::Unresolved;
    }
    return distance > 0 ? SideRelation::Left : SideRelation::Right;
}

// An axis side fixes one coordinate without arithmetic.
void FixAxisCoordinate(const PlanarShape& shape, usize side, PlanarPoint& inoutPoint) noexcept
{
    if (shape.Rotation.Ticks != 0)
    {
        return;
    }
    if (GetTurns(shape, side) % 2 == 0)
    {
        inoutPoint.V = shape.CornerV[side];
    }
    else
    {
        inoutPoint.U = shape.CornerU[side];
    }
}

[[nodiscard]] PlanarPoint MakeCrossing(const Array<PlanarShape>& shapes, usize firstSide, usize secondSide) noexcept
{
    const PlanarShape& first = shapes[firstSide / SIDE_COUNT];
    const PlanarShape& second = shapes[secondSide / SIDE_COUNT];
    const usize firstLocal = firstSide % SIDE_COUNT;
    const usize secondLocal = secondSide % SIDE_COUNT;
    PlanarPoint point{ .FirstSide = firstSide, .SecondSide = secondSide };
    if (first.Rotation.Ticks != 0 || second.Rotation.Ticks != 0)
    {
        const Vector2d direction = GetSideDirection(first, firstLocal);
        const Vector2d other = GetSideDirection(second, secondLocal);
        const Vector2d start = GetCorner(first, firstLocal);
        const float64 sine = Cross(direction, other);
        const float64 distance = Cross(GetCorner(second, secondLocal) - start, other) / sine;
        const Vector2d position = start + direction * distance;
        // Two displaced lines move their crossing by at most their summed displacement over the sine. The lever
        // term covers the rounding of the directions and of the extrapolation itself.
        const float64 displacement = first.Error + second.Error + math::Abs(distance) * ROTATION_ERROR_SCALE;
        const float64 magnitude = first.Magnitude + second.Magnitude;
        const float64 error = (2 * displacement + magnitude * ROTATION_ERROR_SCALE) / math::Abs(sine);
        point.U = {position.X, 0, error};
        point.V = {position.Y, 0, error};
    }
    FixAxisCoordinate(first, firstLocal, point);
    FixAxisCoordinate(second, secondLocal, point);
    return point;
}

[[nodiscard]] bool AreExtentsDisjoint(const PlanarShape& first, const PlanarShape& second) noexcept
{
    return first.Upper.X < second.Lower.X || second.Upper.X < first.Lower.X || first.Upper.Y < second.Lower.Y ||
           second.Upper.Y < first.Lower.Y;
}
} // namespace

bool TrySplitRotation(float64 radians, PlanarRotation& outRotation) noexcept
{
    if (math::Abs(radians) > MAX_PLANAR_ROTATION)
    {
        return false;
    }
    float64 quarters = math::Floor(radians / math::kHalfPi + 0.5);
    int64 ticks = static_cast<int64>(math::Floor((radians - quarters * math::kHalfPi) * TICKS_PER_RADIAN + 0.5));
    // Both ends of the remainder name the same diagonal. Keep one of them.
    if (ticks >= EIGHTH_TURN_TICKS)
    {
        ticks -= 2 * EIGHTH_TURN_TICKS;
        quarters += 1;
    }
    PlanarRotation rotation;
    const int64 turns = static_cast<int64>(quarters) % static_cast<int64>(SIDE_COUNT);
    rotation.Quarter = static_cast<usize>(turns < 0 ? turns + static_cast<int64>(SIDE_COUNT) : turns);
    rotation.Ticks = ticks;
    if (ticks != 0)
    {
        const float64 angle = static_cast<float64>(ticks) / TICKS_PER_RADIAN;
        rotation.Direction = {math::Cos(angle), math::Sin(angle)};
    }
    outRotation = rotation;
    return true;
}

Vector2d RotateQuarter(Vector2d direction, usize quarters) noexcept
{
    for (usize i = 0; i < quarters; ++i)
    {
        // Adding zero normalizes a negative zero.
        direction = {-direction.Y + 0.0, direction.X};
    }
    return direction;
}

Vector2d GetSideDirection(const PlanarShape& shape, usize side) noexcept
{
    return RotateQuarter(shape.Rotation.Direction, GetTurns(shape, side));
}

PlanarCoordinate MakeCoordinate(math::CompensatedSum sum) noexcept
{
    const float64 value = sum.GetResult();
    sum.Add(-value);
    return {value == 0 ? 0 : value, sum.GetResult(), 0};
}

GeometryStatus PlaceCorners(PlanarShape& inoutShape,
                            const math::CompensatedSum& centreU,
                            const math::CompensatedSum& centreV,
                            const char*& outProperty) noexcept
{
    const float64 halfWidth = inoutShape.Width * 0.5;
    const float64 halfHeight = inoutShape.Height * 0.5;
    if (halfWidth * 2 != inoutShape.Width || halfHeight * 2 != inoutShape.Height)
    {
        outProperty = halfWidth * 2 != inoutShape.Width ? "Width" : "Height";
        return GeometryStatus::UnsupportedPrecision;
    }
    const StaticArray<Vector2d, SIDE_COUNT> offsets{
        {{-halfWidth, -halfHeight}, {halfWidth, -halfHeight}, {halfWidth, halfHeight}, {-halfWidth, halfHeight}}};
    const Vector2d axis = inoutShape.Rotation.Direction;
    for (usize i = 0; i < SIDE_COUNT; ++i)
    {
        const Vector2d turned = RotateQuarter(offsets[i], inoutShape.Rotation.Quarter);
        math::CompensatedSum u = centreU;
        math::CompensatedSum v = centreV;
        if (inoutShape.Rotation.Ticks == 0)
        {
            u.Add(turned.X);
            v.Add(turned.Y);
        }
        else
        {
            u.Add(turned.X * axis.X);
            u.Add(-turned.Y * axis.Y);
            v.Add(turned.X * axis.Y);
            v.Add(turned.Y * axis.X);
        }
        inoutShape.CornerU[i] = MakeCoordinate(u);
        inoutShape.CornerV[i] = MakeCoordinate(v);
        if (math::IsFinite(GetCorner(inoutShape, i)) == false)
        {
            outProperty = "Corner";
            return GeometryStatus::OutOfRange;
        }
    }
    const Vector2d origin = GetCorner(inoutShape, 0);
    if (Dot(GetCorner(inoutShape, 1) - origin, GetSideDirection(inoutShape, 0)) <= 0)
    {
        outProperty = "Width";
        return GeometryStatus::UnsupportedPrecision;
    }
    if (Dot(GetCorner(inoutShape, SIDE_COUNT - 1) - origin, GetSideDirection(inoutShape, 1)) <= 0)
    {
        outProperty = "Height";
        return GeometryStatus::UnsupportedPrecision;
    }
    return GeometryStatus::Success;
}

bool AreSidesParallel(const Array<PlanarShape>& shapes, usize firstSide, usize secondSide) noexcept
{
    const PlanarShape& first = shapes[firstSide / SIDE_COUNT];
    const PlanarShape& second = shapes[secondSide / SIDE_COUNT];
    return first.Rotation.Ticks == second.Rotation.Ticks &&
           GetTurns(first, firstSide % SIDE_COUNT) % 2 == GetTurns(second, secondSide % SIDE_COUNT) % 2;
}

PlanarContact LocatePoint(const Array<PlanarShape>& shapes, usize shape, const PlanarPoint& point) noexcept
{
    uint32 mask = 0;
    bool isUnresolved = false;
    for (usize i = 0; i < SIDE_COUNT; ++i)
    {
        const usize side = shape * SIDE_COUNT + i;
        const SideRelation relation = side == point.FirstSide || side == point.SecondSide
                                          ? SideRelation::On
                                          : RelateToSide(shapes[shape], i, point);
        if (relation == SideRelation::Right)
        {
            // A convex region excludes the point as soon as one side does.
            return {};
        }
        isUnresolved = isUnresolved == true || relation == SideRelation::Unresolved;
        mask |= relation == SideRelation::On ? 1U << i : 0U;
    }
    if (isUnresolved == true)
    {
        return {PlanarContactKind::Unresolved, 0};
    }
    return {mask == 0 ? PlanarContactKind::Inside : PlanarContactKind::OnBoundary, mask};
}

GeometryStatus PlanarArranger::PrepareErrors() noexcept
{
    float64 magnitude = 0;
    for (const PlanarShape& shape : Shapes)
    {
        magnitude = math::Max(magnitude, shape.Magnitude);
    }
    const float64 error = magnitude * ROTATION_ERROR_SCALE;
    for (PlanarShape& shape : Shapes)
    {
        if (shape.IsExact == false)
        {
            if (math::IsFinite(magnitude * CROSSING_HEADROOM) == false)
            {
                return ReportPlanar(DiagnosticOrNull, GeometryStatus::OutOfRange, "Corner", shape.Node);
            }
            if (shape.Width <= MIN_SIDE_ERRORS * error || shape.Height <= MIN_SIDE_ERRORS * error)
            {
                return ReportPlanar(DiagnosticOrNull,
                                    GeometryStatus::UnsupportedPrecision,
                                    shape.Width <= MIN_SIDE_ERRORS * error ? "Width" : "Height",
                                    shape.Node);
            }
            shape.Error = error;
            for (usize i = 0; i < SIDE_COUNT; ++i)
            {
                shape.CornerU[i] = {shape.CornerU[i].Value, 0, error};
                shape.CornerV[i] = {shape.CornerV[i].Value, 0, error};
            }
        }
        shape.Lower = GetCorner(shape, 0);
        shape.Upper = shape.Lower;
        for (usize i = 1; i < SIDE_COUNT; ++i)
        {
            const Vector2d corner = GetCorner(shape, i);
            shape.Lower = {math::Min(shape.Lower.X, corner.X), math::Min(shape.Lower.Y, corner.Y)};
            shape.Upper = {math::Max(shape.Upper.X, corner.X), math::Max(shape.Upper.Y, corner.Y)};
        }
        const float64 padding = MIN_SIDE_ERRORS * shape.Error;
        shape.Lower = {shape.Lower.X - padding, shape.Lower.Y - padding};
        shape.Upper = {shape.Upper.X + padding, shape.Upper.Y + padding};
    }
    return GeometryStatus::Success;
}

GeometryStatus PlanarArranger::Run() noexcept
{
    for (usize first = 0; first < Shapes.GetSize(); ++first)
    {
        GeometryStatus status = addCorners(first);
        if (status == GeometryStatus::Success)
        {
            status = addWork(Shapes.GetSize() - first);
        }
        for (usize second = first + 1; second < Shapes.GetSize() && status == GeometryStatus::Success; ++second)
        {
            if (AreExtentsDisjoint(Shapes[first], Shapes[second]) == false)
            {
                status = addCrossings(first, second);
            }
        }
        if (status != GeometryStatus::Success)
        {
            return status;
        }
    }
    return GeometryStatus::Success;
}

GeometryStatus PlanarArranger::addCorners(usize shape) noexcept
{
    const usize base = shape * SIDE_COUNT;
    for (usize i = 0; i < SIDE_COUNT; ++i)
    {
        const usize outgoing = base + i;
        const usize incoming = base + (i + SIDE_COUNT - 1) % SIDE_COUNT;
        const GeometryStatus status = addPoint({Shapes[shape].CornerU[i],
                                                Shapes[shape].CornerV[i],
                                                math::Min(incoming, outgoing),
                                                math::Max(incoming, outgoing)});
        if (status != GeometryStatus::Success)
        {
            return status;
        }
    }
    return GeometryStatus::Success;
}

GeometryStatus PlanarArranger::addCrossings(usize firstShape, usize secondShape) noexcept
{
    for (usize i = 0; i < SIDE_COUNT * SIDE_COUNT; ++i)
    {
        const usize firstSide = firstShape * SIDE_COUNT + i / SIDE_COUNT;
        const usize secondSide = secondShape * SIDE_COUNT + i % SIDE_COUNT;
        if (AreSidesParallel(Shapes, firstSide, secondSide) == true)
        {
            continue;
        }
        const PlanarPoint point = MakeCrossing(Shapes, firstSide, secondSide);
        const PlanarContact first = LocatePoint(Shapes, firstShape, point);
        const PlanarContact second = LocatePoint(Shapes, secondShape, point);
        if (first.Kind == PlanarContactKind::Outside || second.Kind == PlanarContactKind::Outside)
        {
            continue; // The infinite lines cross beyond a closed side.
        }
        if (first.Kind == PlanarContactKind::Unresolved || second.Kind == PlanarContactKind::Unresolved)
        {
            return reportContact(first.Kind == PlanarContactKind::Unresolved ? firstShape : secondShape, point);
        }
        const GeometryStatus status = addPoint(point);
        if (status != GeometryStatus::Success)
        {
            return status;
        }
    }
    return GeometryStatus::Success;
}

// Several side pairs can name one position. Its key is the least nonparallel pair among all sides through it, so
// every coincident candidate but one is dropped without comparing positions.
GeometryStatus PlanarArranger::addPoint(const PlanarPoint& point) noexcept
{
    const GeometryStatus status = addWork(Shapes.GetSize());
    if (status != GeometryStatus::Success)
    {
        return status;
    }
    const usize none = Shapes.GetSize() * SIDE_COUNT;
    usize first = none;
    usize second = none;
    usize count = 0;
    usize sources = 0;
    for (usize shape = 0; shape < Shapes.GetSize(); ++shape)
    {
        const PlanarContact contact = LocatePoint(Shapes, shape, point);
        if (contact.Kind == PlanarContactKind::Unresolved)
        {
            return reportContact(shape, point);
        }
        for (usize i = 0; i < SIDE_COUNT; ++i)
        {
            if ((contact.SideMask & (1U << i)) == 0)
            {
                continue;
            }
            const usize side = shape * SIDE_COUNT + i;
            if (first == none)
            {
                first = side;
            }
            else if (second == none && AreSidesParallel(Shapes, first, side) == false)
            {
                second = side;
            }
            ++count;
            sources += Shapes[shape].LeafCount;
        }
    }
    if (first != point.FirstSide || second != point.SecondSide)
    {
        return GeometryStatus::Success;
    }
    if (PointsOrNull != nullptr && IncidencesOrNull != nullptr)
    {
        addIncidences(point);
        PointsOrNull->Add(point);
    }
    ++PointCount;
    IncidenceCount += count;
    SourceBound += sources;
    return GeometryStatus::Success;
}

void PlanarArranger::addIncidences(const PlanarPoint& point) noexcept
{
    const Vector2d position{point.U.Value, point.V.Value};
    for (usize shape = 0; shape < Shapes.GetSize(); ++shape)
    {
        const PlanarContact contact = LocatePoint(Shapes, shape, point);
        for (usize i = 0; i < SIDE_COUNT; ++i)
        {
            if ((contact.SideMask & (1U << i)) != 0)
            {
                // An axis direction selects one stored coordinate, which orders the points exactly.
                const Vector2d direction = GetSideDirection(Shapes[shape], i);
                const Vector2d origin = Shapes[shape].Rotation.Ticks == 0 ? Vector2d{} : GetCorner(Shapes[shape], i);
                IncidencesOrNull->Add({shape * SIDE_COUNT + i, PointCount, Dot(position - origin, direction)});
            }
        }
    }
}

GeometryStatus PlanarArranger::addWork(uint64 count) noexcept
{
    Work += count;
    return Work <= WorkLimit ? GeometryStatus::Success
                             : ReportPlanar(DiagnosticOrNull,
                                            GeometryStatus::BudgetExceeded,
                                            "MaxContourWork",
                                            Shapes[0].Node,
                                            static_cast<float64>(Work),
                                            static_cast<float64>(WorkLimit));
}

GeometryStatus PlanarArranger::reportContact(usize shape, const PlanarPoint& point) const noexcept
{
    return ReportPlanar(DiagnosticOrNull,
                        GeometryStatus::UnsupportedPrecision,
                        "Contact",
                        Shapes[shape].Node,
                        point.U.Value,
                        point.V.Value);
}
} // namespace ludus::foundation::geometry::internal
