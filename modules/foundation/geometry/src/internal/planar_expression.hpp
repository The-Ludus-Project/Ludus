#pragma once

// Expansion and membership shared by the planar evaluators. The walk owns reference, cycle, depth, repeat
// and strict-slit checks. A leaf policy owns the shapes, orientations and dimensions its evaluator accepts.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::foundation::geometry::internal
{
/// Membership of one expanded instance on one side of a boundary.
struct PlanarState final
{
    usize Node = 0;
    usize OccupiedChildren = 0;
    usize ChangeGroup = 0;
    bool IsOccupied = false;
};

/// Grammar position checked for a strict slit screen.
enum class PlanarRole : uint8
{
    General,
    Screen,
    Support,
    Cut,
};

/// Repeat direction of an array in screen coordinates. Only exact axis directions keep copies exact.
struct PlanarRepeat final
{
    math::Vector2d Direction{1, 0};
    bool IsExact = true;
};

/// One step of the walk with the accumulated translation of its enclosing copies.
struct PlanarVisit final
{
    usize Node = 0;
    usize Parent = 0;
    usize Copy = 0;
    PlanarRole Purpose = PlanarRole::General;
    math::CompensatedSum OffsetU{};
    math::CompensatedSum OffsetV{};
    float64 Magnitude = 0; ///< Bound on every partial sum of the translation.
    bool IsExact = true;   ///< Whether no translation was rounded by an oblique repeat direction.
};

/// Write an optional diagnostic and return its code. Quantities use RangeStart and RangeEnd.
[[nodiscard]] GeometryStatus ReportPlanar(GeometryDiagnostic* diagnosticOrNull,
                                          GeometryStatus code,
                                          const char* property,
                                          usize node,
                                          float64 requested = 0,
                                          float64 limit = 0) noexcept;

/// Check the frame, root reference, table size and unique nonzero identities.
[[nodiscard]] GeometryStatus ValidatePlanarTable(const PlanarConstruction& input,
                                                 GeometryDiagnostic* diagnosticOrNull) noexcept;

/// Whether a strict slit screen admits the operation in this position.
[[nodiscard]] bool IsAllowedInRole(PlanarRole role, PlanarOperation operation) noexcept;

/// Combine child membership. A leaf returns its value infinitely far along decreasing u.
/// @param isFirstOccupied Membership of the first child, read only by a difference with one occupied child.
[[nodiscard]] bool
ComputePlanarMembership(const PlanarNode& node, usize occupiedChildren, bool isFirstOccupied) noexcept;

/// Read an instance's combined membership from its expanded children. The first child directly follows it.
[[nodiscard]] LUDUS_INLINE bool
ComputePlanarMembership(const PlanarNode& node, const Array<PlanarState>& states, usize index) noexcept
{
    const usize occupied = states[index].OccupiedChildren;
    return ComputePlanarMembership(node, occupied, occupied != 0 && states[index + 1].IsOccupied == true);
}

/// Depth-first walk over the selected expression. The first walk passes no arrays and does not allocate.
/// It checks the same translations and endpoint arithmetic as the second walk, bounding even a DAG that
/// doubles its descendants at every level.
///
/// LeafPolicy provides CheckRotation(node, index), GetRepeat(node) and AddLeaf(visit, instance).
template <typename LeafPolicy>
struct PlanarExpansion final
{
    const PlanarConstruction& Input;
    GeometryDiagnostic* DiagnosticOrNull;
    LeafPolicy& Leaves;
    Array<PlanarInstance>* InstancesOrNull = nullptr;
    Array<PlanarState>* StatesOrNull = nullptr;
    StaticArray<bool, MAX_PLANAR_NODES> Active{};
    usize InstanceCount = 0;
    usize Depth = 0;

    [[nodiscard]] GeometryStatus Expand(const PlanarVisit& visit) noexcept
    {
        const usize index = visit.Node;
        if (index >= Input.Nodes.GetSize() || Active[index] == true)
        {
            return report(GeometryStatus::InvalidTopology, "Operand", index);
        }
        const usize depthLimit = Input.MaxDepth < MAX_PLANAR_DEPTH ? Input.MaxDepth : MAX_PLANAR_DEPTH;
        const usize instanceLimit =
            Input.MaxInstances < MAX_PLANAR_INSTANCES ? Input.MaxInstances : MAX_PLANAR_INSTANCES;
        if (Depth >= depthLimit)
        {
            return report(GeometryStatus::BudgetExceeded, "Depth", index, Depth + 1, depthLimit);
        }
        if (InstanceCount >= instanceLimit)
        {
            return report(GeometryStatus::BudgetExceeded, "Instances", index, InstanceCount + 1, instanceLimit);
        }
        const usize instance = InstanceCount++;
        const PlanarNode& node = Input.Nodes[index];
        if (math::IsFinite(node.RotationRadians) == false)
        {
            return report(GeometryStatus::NonFiniteInput, "RotationRadians", index);
        }
        const GeometryStatus rotation = Leaves.CheckRotation(node, index);
        if (rotation != GeometryStatus::Success)
        {
            return rotation;
        }
        if (node.IsEnabled == true && IsAllowedInRole(visit.Purpose, node.Operation) == false)
        {
            return report(GeometryStatus::UnsupportedRepresentation, "StrictSlits", index);
        }
        if (InstancesOrNull != nullptr && StatesOrNull != nullptr)
        {
            InstancesOrNull->Add({node.Id, visit.Parent, visit.Copy});
            StatesOrNull->Add({index});
        }
        Active[index] = true;
        ++Depth;
        const GeometryStatus status = expandOperands(visit, instanceLimit - InstanceCount);
        --Depth;
        Active[index] = false;
        if (status == GeometryStatus::Success && StatesOrNull != nullptr)
        {
            Array<PlanarState>& states = *StatesOrNull;
            states[instance].IsOccupied = ComputePlanarMembership(node, states, instance);
            if (instance != 0 && states[instance].IsOccupied == true)
            {
                ++states[visit.Parent].OccupiedChildren;
            }
        }
        return status;
    }

private:
    [[nodiscard]] GeometryStatus
    report(GeometryStatus code, const char* property, usize node, usize requested = 0, usize limit = 0) const noexcept
    {
        return ReportPlanar(DiagnosticOrNull,
                            code,
                            property,
                            node,
                            static_cast<float64>(requested),
                            static_cast<float64>(limit));
    }

    [[nodiscard]] GeometryStatus expandOperands(const PlanarVisit& visit, usize remaining) noexcept
    {
        const usize instance = InstanceCount - 1;
        const PlanarNode& node = Input.Nodes[visit.Node];
        PlanarVisit child = visit;
        child.Node = node.First;
        child.Parent = instance;
        child.Copy = 0;
        switch (node.Operation)
        {
            case PlanarOperation::Plane:
            case PlanarOperation::HalfPlane:
            case PlanarOperation::Strip:
            case PlanarOperation::Rectangle:
            case PlanarOperation::Disk:
                if (node.IsEnabled == false)
                {
                    return report(GeometryStatus::InvalidArgument, "IsEnabled", visit.Node);
                }
                return Leaves.AddLeaf(visit, instance);
            case PlanarOperation::LinearArray:
                if (node.IsEnabled == false)
                {
                    return Expand(child);
                }
                return expandArray(child, visit.Node, remaining);
            case PlanarOperation::Difference:
            case PlanarOperation::Intersection:
            case PlanarOperation::Union: {
                if (node.IsEnabled == false)
                {
                    return Expand(child);
                }
                if (visit.Purpose == PlanarRole::Screen)
                {
                    child.Purpose = PlanarRole::Support;
                }
                const GeometryStatus status = Expand(child);
                if (status != GeometryStatus::Success)
                {
                    return status;
                }
                child.Node = node.Second;
                child.Purpose = visit.Purpose == PlanarRole::Screen ? PlanarRole::Cut : visit.Purpose;
                return Expand(child);
            }
        }
        return report(GeometryStatus::InvalidArgument, "Operation", visit.Node);
    }

    [[nodiscard]] GeometryStatus expandArray(PlanarVisit child, usize index, usize remaining) noexcept
    {
        const PlanarNode& node = Input.Nodes[index];
        if (math::IsFinite(node.Pitch) == false)
        {
            return report(GeometryStatus::NonFiniteInput, "Pitch", index);
        }
        if (node.Count == 0 || node.Pitch < 0 || (node.Count > 1 && node.Pitch == 0))
        {
            return report(GeometryStatus::InvalidArgument, "Count/Pitch", index);
        }
        if (node.Count > remaining)
        {
            return report(GeometryStatus::BudgetExceeded, "Count", index, node.Count, remaining);
        }
        const PlanarRepeat repeat = Leaves.GetRepeat(node);
        const math::Vector2d step = repeat.Direction * node.Pitch;
        child.IsExact = child.IsExact == true && (repeat.IsExact == true || node.Count == 1);
        child.Magnitude += node.Pitch * static_cast<float64>(node.Count);
        if (node.IsCentred == true && node.Count > 1)
        {
            if (node.Pitch * 0.5 * 2 != node.Pitch)
            {
                return report(GeometryStatus::UnsupportedPrecision, "Pitch", index);
            }
            // Accumulate the same spacing in both directions so touching copies share an event.
            for (usize i = 1; i < node.Count; ++i)
            {
                child.OffsetU.Add(-step.X * 0.5);
                child.OffsetV.Add(-step.Y * 0.5);
            }
        }
        for (; child.Copy < node.Count; ++child.Copy)
        {
            if (math::IsFinite(child.OffsetU.GetResult()) == false ||
                math::IsFinite(child.OffsetV.GetResult()) == false)
            {
                return report(GeometryStatus::OutOfRange, "Pitch", index);
            }
            const GeometryStatus status = Expand(child);
            if (status != GeometryStatus::Success)
            {
                return status;
            }
            if (child.Copy + 1 < node.Count)
            {
                child.OffsetU.Add(step.X);
                child.OffsetV.Add(step.Y);
            }
        }
        return GeometryStatus::Success;
    }
};
} // namespace ludus::foundation::geometry::internal
