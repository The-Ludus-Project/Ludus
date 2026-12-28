#pragma once

// Intersections of coplanar rectangle sides. The arrangement decides every incidence once and stores it by
// construction identity, so later stages never compare positions to find neighbours.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::foundation::geometry::internal
{
/// Sides of one rectangle. Side s runs counterclockwise from corner s to corner s + 1.
inline constexpr usize SIDE_COUNT = 4;

/// Rotation split into exact quarter turns and a remainder within an eighth of a turn.
struct PlanarRotation final
{
    usize Quarter = 0;              ///< Counterclockwise quarter turns, below SIDE_COUNT.
    int64 Ticks = 0;                ///< Remainder in units of 2^-40 radians. Zero keeps the axes exact.
    math::Vector2d Direction{1, 0}; ///< Unit direction of the remainder.

    [[nodiscard]] friend constexpr bool operator==(const PlanarRotation&, const PlanarRotation&) = default;
};

/// One coordinate. With zero Error the exact value is Value + Residual.
struct PlanarCoordinate final
{
    float64 Value = 0;
    float64 Residual = 0;
    float64 Error = 0; ///< Bound on the distance from the exact coordinate.

    [[nodiscard]] friend constexpr bool operator==(const PlanarCoordinate&, const PlanarCoordinate&) = default;
};

/// Placement of one distinct rectangle.
struct PlanarShape final
{
    PlanarCoordinate CentreU{};
    PlanarCoordinate CentreV{};
    float64 Width = 0;
    float64 Height = 0;
    PlanarRotation Rotation{};
    bool IsExact = true;   ///< Axis-aligned without a rounded translation.
    float64 Magnitude = 0; ///< Bound on every term added to form a corner.
    float64 Error = 0;     ///< Corner error, zero when exact.
    usize Node = 0;        ///< Construction node, for diagnostics.
    usize LeafCount = 1;   ///< Expanded leaves with this placement.
    StaticArray<PlanarCoordinate, SIDE_COUNT> CornerU{};
    StaticArray<PlanarCoordinate, SIDE_COUNT> CornerV{};
    math::Vector2d Lower{};
    math::Vector2d Upper{};
    bool IsLeft = false;  ///< Membership left of the span being classified.
    bool IsRight = false; ///< Membership right of the span being classified.
};

/// Corner or crossing, defined by two nonparallel sides. Side identities are shape * SIDE_COUNT + side.
struct PlanarPoint final
{
    PlanarCoordinate U{};
    PlanarCoordinate V{};
    usize FirstSide = 0;
    usize SecondSide = 0;
};

/// A point on a closed side, ordered along the side's direction.
struct PlanarIncidence final
{
    usize Side = 0;
    usize Point = 0;
    float64 Parameter = 0;
};

/// Position of a point relative to a closed rectangle.
enum class PlanarContactKind : uint8
{
    Outside,
    Inside,     ///< In the open interior.
    OnBoundary, ///< On the sides in the mask.
    Unresolved, ///< Within the rounding error of a side.
};

/// Classification with one bit per touched side.
struct PlanarContact final
{
    PlanarContactKind Kind = PlanarContactKind::Outside;
    uint32 SideMask = 0;
};

/// Split a finite rotation. False when its magnitude is unsupported.
[[nodiscard]] bool TrySplitRotation(float64 radians, PlanarRotation& outRotation) noexcept;

/// Exact rotation of a direction by whole quarter turns.
[[nodiscard]] math::Vector2d RotateQuarter(math::Vector2d direction, usize quarters) noexcept;

/// Unit direction of a side. Axis directions are exact.
[[nodiscard]] math::Vector2d GetSideDirection(const PlanarShape& shape, usize side) noexcept;

/// Round a sum and keep the remainder.
[[nodiscard]] PlanarCoordinate MakeCoordinate(math::CompensatedSum sum) noexcept;

/// Place the corners about a centre. Dimensions are finite and positive.
/// @return Success, OutOfRange or UnsupportedPrecision, with the offending property.
[[nodiscard]] GeometryStatus PlaceCorners(PlanarShape& inoutShape,
                                          const math::CompensatedSum& centreU,
                                          const math::CompensatedSum& centreV,
                                          const char*& outProperty) noexcept;

/// Whether two sides have the same construction direction up to sign.
[[nodiscard]] bool AreSidesParallel(const Array<PlanarShape>& shapes, usize firstSide, usize secondSide) noexcept;

/// Classify a point against one rectangle.
[[nodiscard]] PlanarContact
LocatePoint(const Array<PlanarShape>& shapes, usize shape, const PlanarPoint& point) noexcept;

/// Enumerates every distinct corner and crossing once. The first pass passes no arrays and does not allocate.
struct PlanarArranger final
{
    Array<PlanarShape>& Shapes;
    usize WorkLimit = 0;
    GeometryDiagnostic* DiagnosticOrNull = nullptr;
    Array<PlanarPoint>* PointsOrNull = nullptr;
    Array<PlanarIncidence>* IncidencesOrNull = nullptr;
    usize PointCount = 0;
    usize IncidenceCount = 0;
    usize SourceBound = 0; ///< Contributing leaves summed over incidences.
    uint64 Work = 0;

    /// Bound the corner errors from the common coordinate magnitude, then the extents. Call once before Run.
    [[nodiscard]] GeometryStatus PrepareErrors() noexcept;

    /// Count or emit points and incidences.
    [[nodiscard]] GeometryStatus Run() noexcept;

private:
    [[nodiscard]] GeometryStatus addCorners(usize shape) noexcept;
    [[nodiscard]] GeometryStatus addCrossings(usize firstShape, usize secondShape) noexcept;
    [[nodiscard]] GeometryStatus addPoint(const PlanarPoint& point) noexcept;
    [[nodiscard]] GeometryStatus addWork(uint64 count) noexcept;
    [[nodiscard]] GeometryStatus reportContact(usize shape, const PlanarPoint& point) const noexcept;
    void addIncidences(const PlanarPoint& point) noexcept;
};
} // namespace ludus::foundation::geometry::internal
