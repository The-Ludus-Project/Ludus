#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::foundation::geometry
{
/// Maximum rectangles after expansion. Every pair of them can intersect.
inline constexpr usize MAX_PLANAR_RECTANGLES = 1024;
/// Largest absolute rectangle or repeat rotation in radians. Larger angles lose the quarter-turn identity.
inline constexpr float64 MAX_PLANAR_ROTATION = 1024;

/// Side of a rectangle in its own axes, before rotation. A quarter turn keeps the identity of every side.
enum class PlanarRectangleSide : uint8
{
    LowerV, ///< At CentreV minus half the height.
    UpperU, ///< At CentreU plus half the width.
    UpperV, ///< At CentreV plus half the height.
    LowerU, ///< At CentreU minus half the width.
};

/// One operand side that generates a surviving segment.
struct PlanarContourSource final
{
    usize Instance = 0; ///< Leaf in Instances. Persist its ID and enclosing modifier IDs and copy numbers.
    PlanarRectangleSide Side = PlanarRectangleSide::LowerV; ///< Side of that leaf.
};

/// Directed straight side of the evaluated region with opaque material on the right, seen from the frame normal.
/// Its domain is the closed range between the two vertices. A segment is never an infinite line.
struct PlanarSegment final
{
    usize Loop = 0;                     ///< Owner in Loops.
    usize BeginVertex = 0;              ///< Start in Vertices. Its outgoing segment is this one.
    usize EndVertex = 0;                ///< End in Vertices. Its incoming segment is this one.
    math::Vector2d Tangent{1, 0};       ///< Unit direction from begin to end in (u, v).
    math::Vector2d OccupiedDirection{}; ///< Unit direction into the opaque region, the tangent turned clockwise.
    usize FirstSource = 0;              ///< First contributor in Sources.
    usize SourceCount = 0;              ///< Consecutive contributors, constant over the whole segment.
};

/// Junction of exactly two segments of one loop.
struct PlanarVertex final
{
    math::Vector2d Position{}; ///< Local (u, v) in metres.
    usize Loop = 0;            ///< Owner in Loops.
    usize IncomingSegment = 0; ///< Segment that ends here.
    usize OutgoingSegment = 0; ///< Segment that starts here.
    /// Whether the contour turns. False where a straight side only changes its contributing operands.
    bool IsCorner = false;
};

/// Closed simple contour. Its segments and starting vertices occupy the same index range.
struct PlanarLoop final
{
    usize FirstSegment = 0; ///< First entry in Segments. The vertex with this index starts it.
    usize SegmentCount = 0; ///< Consecutive segments in traversal order. The last one ends at the first vertex.
    usize CornerCount = 0;  ///< Vertices that turn.
    bool IsOpening = false; ///< Counterclockwise rim of an opening. False for the clockwise outside of a plate.
};

/// Owned evaluation, independent of the source table. Read concurrently only while immutable.
/// Indices are local to this result. Compare elements across results with the key functions.
struct PlanarContours final
{
    PlanarFrame Frame{};                ///< Placement of the local result.
    bool IsOccupiedAtInfinity = false;  ///< Membership outside every loop. Separates an empty from a full plane.
    Array<PlanarLoop> Loops;            ///< Contours in construction order.
    Array<PlanarSegment> Segments;      ///< Segments grouped by loop in traversal order.
    Array<PlanarVertex> Vertices;       ///< One vertex per segment, at its start.
    Array<PlanarContourSource> Sources; ///< Contributors grouped by segment, in expansion order.
    Array<PlanarInstance> Instances;    ///< Root first, then expanded paths in operand and copy order.
    usize CornerCount = 0;              ///< Turning vertices over all loops.
    usize RequiredBytes = 0;            ///< Array payload budget needed to repeat this evaluation.
    usize RequiredWork = 0;             ///< Contour work budget needed to repeat this evaluation.
};

/// Evaluate a construction of planes and rectangles into finite oriented contours without tessellation.
/// Isolated points and zero-area remnants are discarded. Hidden seams emit nothing.
///
/// Rectangles whose sides follow the frame axes use exact coordinate comparisons. Other rotations round their
/// corners, so contact that depends on this rounding gives UnsupportedPrecision instead of a guess. Repeated or
/// duplicated rectangles with equal parameters still coincide exactly. Rotations are quantized to 2^-40 radians. That
/// quantum is part of the rounding bound, and an angle within half of it from a quarter turn is that quarter turn.
///
/// Table, reference, frame and identity failures match TryEvaluatePlanarRegion. Half-planes and strips would leave
/// unbounded sides, disks have curved ones and a strict slit screen needs parallel lines. They all give
/// UnsupportedRepresentation. Two regions that meet only at a point give InvalidTopology with property
/// "PointContact" and its coordinates in RangeStart and RangeEnd. Unusable dimensions give InvalidArgument,
/// NonFiniteInput, OutOfRange or UnsupportedPrecision. BudgetExceeded and OutOfMemory never publish a partial result.
/// @param construction Borrowed only during this call. Supply a nonzero byte budget.
/// @param outContours Replaced only on success. No input borrow survives.
/// @param diagnosticOrNull Optional failure detail including the source index and offending property.
/// For BudgetExceeded, RangeStart and RangeEnd report the requested and allowed quantities. A work request can be a
/// lower bound, because evaluation stops at the limit.
[[nodiscard]] GeometryStatus TryEvaluatePlanarContours(const PlanarConstruction& construction,
                                                       PlanarContours& outContours,
                                                       GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;

/// Test a finite point in metres against the closed occupied region. Exact rim hits are opaque. No allocation.
/// Sides along the frame axes compare exactly. A point within rounding of an oblique side can fall on either side.
[[nodiscard]] bool IsPlanarOccupied(const PlanarContours& contours, math::Vector2d position) noexcept;

/// Finite side placed by the frame. This is geometry only and implies no field evaluation.
struct PlanarSegmentWorld final
{
    math::Vector3d BeginWorld{};             ///< Start in metres.
    math::Vector3d EndWorld{};               ///< End in metres.
    math::Vector3d OccupiedDirectionWorld{}; ///< Unit direction into the opaque region, tangent cross normal.
};

/// Turning vertex placed by the frame. The positive sweep about the normal from first to second spans the opening.
struct PlanarCornerWorld final
{
    math::Vector3d PositionWorld{};        ///< Vertex in metres.
    math::Vector3d FirstDirectionWorld{};  ///< Unit direction along the outgoing segment.
    math::Vector3d SecondDirectionWorld{}; ///< Unit direction back along the incoming segment.
    math::Vector3d NormalWorld{};          ///< Supporting normal, UWorld cross VWorld.
};

/// Place one segment in the world.
/// @pre segment < contours.Segments.GetSize().
[[nodiscard]] PlanarSegmentWorld GetPlanarSegmentWorld(const PlanarContours& contours, usize segment) noexcept;

/// Place one turning vertex in the world.
/// @return False for a straight subdivision, leaving outCorner unchanged.
/// @pre vertex < contours.Vertices.GetSize().
[[nodiscard]] bool
TryGetPlanarCornerWorld(const PlanarContours& contours, usize vertex, PlanarCornerWorld& outCorner) noexcept;

/// Whether two segments have the same construction key: the same contributing sides, preceded and followed by the
/// same contributing sides. A side is identified by its node ID and the ID and copy number of every ancestor.
/// The key survives placement and dimension edits. A split or removed side matches nothing and needs a new selection.
/// Corner keys are unique within a result. Coincident sides that another operand uncovers in turn can repeat a key
/// between straight subdivisions, so treat several matches as unresolved instead of picking the first.
/// @pre Each index is valid in its own result.
[[nodiscard]] bool HasSamePlanarSegmentKey(const PlanarContours& first,
                                           usize firstSegment,
                                           const PlanarContours& second,
                                           usize secondSegment) noexcept;

/// Whether two vertices have the same construction key: the same contributing sides on the incoming and on the
/// outgoing segment.
/// @pre Each index is valid in its own result.
[[nodiscard]] bool HasSamePlanarVertexKey(const PlanarContours& first,
                                          usize firstVertex,
                                          const PlanarContours& second,
                                          usize secondVertex) noexcept;

/// Boundary contributions a consumer implements. Evaluated geometry implies none of them.
struct PlanarConsumer final
{
    bool HasFiniteSides = false; ///< Evaluates a side only between its endpoints, never on its infinite line.
    bool HasCornerTerms = false; ///< Evaluates a separate contribution at turning vertices.
};

/// How much of the boundary a consumer claims to cover.
enum class PlanarCoverage : uint8
{
    Complete,  ///< Every segment and every corner.
    SidesOnly, ///< Every segment, with corner terms deliberately omitted and labelled by the caller.
};

/// Check a consumer against the evaluated boundary before it reads any record.
/// @param contours Evaluated boundary. No borrow survives the call.
/// @param consumer Contributions the caller implements.
/// @param coverage Part of the boundary the caller claims to cover.
/// @param diagnosticOrNull Optional failure detail naming "FiniteSides" or "CornerTerms".
/// @return Success, or UnsupportedRepresentation when the boundary has segments or corners the consumer cannot take.
/// An infinite-line consumer fails for every nonempty boundary. Coverage never substitutes for finite sides.
[[nodiscard]] GeometryStatus CheckPlanarConsumer(const PlanarContours& contours,
                                                 const PlanarConsumer& consumer,
                                                 PlanarCoverage coverage,
                                                 GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;
} // namespace ludus::foundation::geometry
