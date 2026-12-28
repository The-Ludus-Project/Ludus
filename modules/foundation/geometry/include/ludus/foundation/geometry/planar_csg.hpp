#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::foundation::geometry
{
/// Rigid plane in metres. The right-handed normal is UWorld cross VWorld.
struct PlanarFrame final
{
    math::Vector3d OriginWorld{};   ///< Finite point at local (0, 0).
    math::Vector3d UWorld{1, 0, 0}; ///< Unit direction across the strips.
    math::Vector3d VWorld{0, 1, 0}; ///< Perpendicular unit direction along every infinite line.
};

/// Region or operation in a shared plane.
enum class PlanarOperation : uint8
{
    Plane,        ///< Entire plane.
    HalfPlane,    ///< One side of CentreU.
    Strip,        ///< Between CentreU minus and plus half the width.
    Union,        ///< Either operand.
    Intersection, ///< Both operands.
    Difference,   ///< First operand outside the second.
    LinearArray,  ///< Union of translated instances of the first operand.
    Rectangle,    ///< Finite rectangle about (CentreU, CentreV). Only TryEvaluatePlanarContours accepts it.
    Disk,         ///< Curved region of diameter Width. Saved constructions can name it, no evaluator supports it.
};

/// Direction from a boundary into the occupied region.
enum class PlanarSide : uint8
{
    Negative, ///< Decreasing u.
    Positive, ///< Increasing u.
};

/// Editable node. References are table indices, identities survive table reordering.
/// A disabled modifier passes its first input through. Leaves are always enabled.
struct PlanarNode final
{
    uint64 Id = 0;                                      ///< Unique, nonzero identity of this operand or modifier.
    PlanarOperation Operation = PlanarOperation::Plane; ///< Determines which fields are used.
    usize First = 0;                                    ///< Left operand or array source.
    usize Second = 0;                                   ///< Right operand for binary operations.
    float64 CentreU = 0;                                ///< Strip or rectangle centre, or half-plane edge in metres.
    float64 Width = 0;                                  ///< Positive strip or rectangle width along u in metres.
    PlanarSide Side = PlanarSide::Positive;             ///< Half-plane interior.
    usize Count = 1;                                    ///< Positive array copy count.
    float64 Pitch = 0;                                  ///< Positive centre spacing in metres when Count exceeds one.
    bool IsCentred = true;                              ///< Centre copies on the source, otherwise start there.
    /// Counterclockwise tilt of a rectangle about its centre, or of the repeat direction of an array. Every other
    /// operation accepts only zero. TryEvaluatePlanarRegion accepts only zero for all operations.
    float64 RotationRadians = 0;
    bool IsEnabled = true; ///< Set false to bypass a modifier.
    float64 CentreV = 0;   ///< Rectangle centre along v in metres.
    float64 Height = 0;    ///< Positive rectangle height along v in metres, before rotation.
};

/// Hard recursion bound including the root and leaf.
inline constexpr usize MAX_PLANAR_DEPTH = 32;
/// Maximum editable table size, bounding allocation-free identity checks.
inline constexpr usize MAX_PLANAR_NODES = 256;
/// Safety ceiling on visits after expanding shared subtrees and arrays.
inline constexpr usize MAX_PLANAR_INSTANCES = 65536;
/// Safety ceiling on elementary tests in one contour evaluation. See PlanarConstruction::MaxContourWork.
inline constexpr usize MAX_PLANAR_CONTOUR_WORK = 1U << 26U;

/// Inputs and negotiated limits for one evaluation. The caller retains the table for the call.
struct PlanarConstruction final
{
    PlanarFrame Frame{};                       ///< Shared placement. Rotate the frame to rotate all strips together.
    BorrowedView<const PlanarNode> Nodes;      ///< Editable table. Only the selected root produces geometry.
    usize Root = 0;                            ///< Index in Nodes.
    usize MaxDepth = MAX_PLANAR_DEPTH;         ///< Maximum path length, subject to the recursion bound.
    usize MaxInstances = MAX_PLANAR_INSTANCES; ///< Maximum expanded node visits, subject to the safety ceiling.
    usize MaxBytes = 0; ///< Combined scratch and candidate array payload budget, excluding the previous result.
    bool IsStrictSlitScreen = false; ///< Require plane minus a union of strictly separated strip copies.
    bool ShouldCheckFloat32 = false; ///< Require surviving coordinates to retain finite strict order in binary32.
    /// Maximum rectangle and vertex tests of a contour evaluation, subject to the safety ceiling.
    /// TryEvaluatePlanarRegion ignores it.
    usize MaxContourWork = MAX_PLANAR_CONTOUR_WORK;
};

/// One end of an occupied interval.
struct PlanarEnd final
{
    float64 U = 0;          ///< Coordinate in metres, ignored at infinity.
    bool IsInfinite = true; ///< Negative infinity for a lower end, positive for an upper end.
};

/// Closed opaque interval. Exact boundary hits belong to the occupied region.
struct PlanarInterval final
{
    PlanarEnd Lower{}; ///< Smaller end.
    PlanarEnd Upper{}; ///< Larger end.
};

/// One occurrence in the expanded expression. Follow parents to recover nested modifier and copy identities.
struct PlanarInstance final
{
    uint64 Id = 0;    ///< Stable source node ID.
    usize Parent = 0; ///< Index in Instances. The root at index zero is its own parent.
    usize Copy = 0;   ///< Zero-based copy within the parent array, zero for other parents.
};

/// One generating endpoint of a surviving line.
struct PlanarSource final
{
    usize Instance = 0; ///< Leaf in Instances. Persist its ID and enclosing modifier IDs and copy numbers.
    PlanarSide Side = PlanarSide::Positive; ///< Original interior direction before Boolean operations.
};

/// Infinite line through Frame.OriginWorld + U * Frame.UWorld, parallel to Frame.VWorld.
struct PlanarBoundary final
{
    float64 U = 0;                                  ///< Finite local coordinate in metres.
    PlanarSide OccupiedSide = PlanarSide::Positive; ///< Interior direction of the final region.
    usize FirstSource = 0;                          ///< First contributor in Sources.
    usize SourceCount = 0;                          ///< Consecutive contributing endpoints.
};

/// Owned evaluation, independent of the source table. Read concurrently only while immutable.
struct PlanarRegion final
{
    PlanarFrame Frame{};              ///< Placement of the local result.
    Array<PlanarInterval> Intervals;  ///< Sorted disjoint occupied intervals. Empty means clear everywhere.
    Array<PlanarBoundary> Boundaries; ///< Surviving transitions in increasing u.
    Array<PlanarSource> Sources;      ///< Contributors grouped by transition.
    Array<PlanarInstance> Instances;  ///< Root first, then expanded paths in operand and copy order.
    usize RequiredBytes = 0;          ///< Array payload budget needed to repeat this evaluation.
};

/// Evaluate a regularized parallel construction without tessellation. Simultaneous events are atomic.
/// Non-orthonormal axes give DegenerateFrame. Invalid references, cycles or duplicate IDs give InvalidTopology. Bad
/// dimensions give InvalidArgument or NonFiniteInput. Relative tilt or a non-slit strict expression gives
/// UnsupportedRepresentation. Contact or overlap in strict mode gives InvalidDomain. Unrepresentable coordinates give
/// OutOfRange or UnsupportedPrecision. BudgetExceeded and OutOfMemory never publish a partial result.
/// A rectangle or disk gives UnsupportedRepresentation, because a finite side is not an infinite line.
/// @param construction Borrowed only during this call. Supply a nonzero byte budget.
/// @param outRegion Replaced only on success. No input borrow survives.
/// @param diagnosticOrNull Optional failure detail including the source index and offending property.
/// For BudgetExceeded, RangeStart and RangeEnd report the requested and allowed quantities respectively.
[[nodiscard]] GeometryStatus TryEvaluatePlanarRegion(const PlanarConstruction& construction,
                                                     PlanarRegion& outRegion,
                                                     GeometryDiagnostic* diagnosticOrNull = nullptr) noexcept;

/// Test a finite coordinate in metres against closed occupied intervals. No allocation.
[[nodiscard]] bool IsPlanarOccupied(const PlanarRegion& region, float64 u) noexcept;
} // namespace ludus::foundation::geometry
