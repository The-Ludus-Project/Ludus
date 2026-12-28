#include <ludus/foundation/geometry/planar_csg.hpp>

#include "internal/planar_expression.hpp"

#include <ludus/foundation/containers/sort.hpp>

namespace ludus::foundation::geometry
{
namespace
{
using Operation = PlanarOperation;
using State = internal::PlanarState;
using Status = GeometryStatus;
using Visit = internal::PlanarVisit;

struct Event final
{
    float64 U = 0;
    float64 Residual = 0;
    PlanarSource Source{};
};

struct Sweep final
{
    Array<State> States;
    Array<Event> Events;
    PlanarRegion Region;
};

struct Plan final
{
    usize Instances = 0;
    usize Events = 0;

    [[nodiscard]] LUDUS_INLINE usize GetIntervalCapacity() const noexcept
    {
        return Events / 2 + 1;
    }

    [[nodiscard]] LUDUS_INLINE usize GetBytes() const noexcept
    {
        // Every instance has at most two events. The hard ceiling also bounds this sum on 32-bit hosts.
        static_assert(
            static_cast<uint64>(MAX_PLANAR_INSTANCES) *
                (sizeof(State) + sizeof(PlanarInstance) +
                 2 * (sizeof(Event) + sizeof(PlanarBoundary) + sizeof(PlanarSource) + sizeof(PlanarInterval))) <=
            static_cast<uint64>(static_cast<usize>(-1)));
        return Instances * (sizeof(State) + sizeof(PlanarInstance)) +
               Events * (sizeof(Event) + sizeof(PlanarBoundary) + sizeof(PlanarSource)) +
               GetIntervalCapacity() * sizeof(PlanarInterval);
    }
};

[[nodiscard]] Event MakeEvent(math::CompensatedSum coordinate, PlanarSource source) noexcept
{
    const float64 u = coordinate.GetResult();
    // Distinguish real coincidences from a small separation rounded onto the same coordinate.
    coordinate.Add(-u);
    return {u == 0 ? 0 : u, coordinate.GetResult(), source};
}

[[nodiscard]] Status
Report(GeometryDiagnostic* diagnosticOrNull, Status code, const char* property, usize node) noexcept
{
    return internal::ReportPlanar(diagnosticOrNull, code, property, node);
}

// Endpoints along u of regions that never vary along v.
struct LineLeaves final
{
    const PlanarConstruction& Input;
    GeometryDiagnostic* DiagnosticOrNull;
    Sweep* OutputOrNull;
    usize EventCount = 0;

    [[nodiscard]] Status CheckRotation(const PlanarNode& node, usize index) const noexcept
    {
        return node.RotationRadians == 0
                   ? Status::Success
                   : Report(DiagnosticOrNull, Status::UnsupportedRepresentation, "RotationRadians", index);
    }

    [[nodiscard]] static internal::PlanarRepeat GetRepeat(const PlanarNode& /*node*/) noexcept
    {
        return {};
    }

    [[nodiscard]] Status AddLeaf(const Visit& visit, usize instance) noexcept
    {
        const PlanarNode& node = Input.Nodes[visit.Node];
        if (node.Operation == Operation::Plane)
        {
            return Status::Success;
        }
        if (node.Operation == Operation::Rectangle || node.Operation == Operation::Disk)
        {
            return Report(DiagnosticOrNull, Status::UnsupportedRepresentation, "FiniteOperand", visit.Node);
        }
        if (math::IsFinite(node.CentreU) == false)
        {
            return Report(DiagnosticOrNull, Status::NonFiniteInput, "CentreU", visit.Node);
        }
        math::CompensatedSum centre = visit.OffsetU;
        centre.Add(node.CentreU);
        if (math::IsFinite(centre.GetResult()) == false)
        {
            return Report(DiagnosticOrNull, Status::OutOfRange, "CentreU", visit.Node);
        }
        if (node.Operation == Operation::HalfPlane)
        {
            if (node.Side != PlanarSide::Negative && node.Side != PlanarSide::Positive)
            {
                return Report(DiagnosticOrNull, Status::InvalidArgument, "Side", visit.Node);
            }
            addEvent(MakeEvent(centre, {instance, node.Side}));
            return Status::Success;
        }
        if (math::IsFinite(node.Width) == false || node.Width <= 0)
        {
            return Report(DiagnosticOrNull,
                          math::IsFinite(node.Width) == true ? Status::InvalidArgument : Status::NonFiniteInput,
                          "Width",
                          visit.Node);
        }
        const float64 half = node.Width * 0.5;
        math::CompensatedSum lower = centre;
        lower.Add(-half);
        centre.Add(half);
        const Event first = MakeEvent(lower, {instance, PlanarSide::Positive});
        const Event last = MakeEvent(centre, {instance, PlanarSide::Negative});
        if (math::IsFinite(first.U) == false || math::IsFinite(last.U) == false)
        {
            return Report(DiagnosticOrNull, Status::OutOfRange, "Width", visit.Node);
        }
        if (half * 2 != node.Width || first.U >= last.U)
        {
            return Report(DiagnosticOrNull, Status::UnsupportedPrecision, "Width", visit.Node);
        }
        addEvent(first);
        addEvent(last);
        return Status::Success;
    }

private:
    void addEvent(const Event& event) noexcept
    {
        ++EventCount;
        if (OutputOrNull != nullptr)
        {
            OutputOrNull->Events.Add(event);
        }
    }
};

[[nodiscard]] Status
CheckEvents(const Sweep& sweep, const PlanarConstruction& input, GeometryDiagnostic* diagnosticOrNull) noexcept
{
    for (usize i = 0; i < sweep.Events.GetSize(); ++i)
    {
        const Event& event = sweep.Events[i];
        const usize index = sweep.States[event.Source.Instance].Node;
        const bool isTie = i != 0 && event.U == sweep.Events[i - 1].U;
        if (isTie == true && event.Residual != sweep.Events[i - 1].Residual)
        {
            return Report(diagnosticOrNull, Status::UnsupportedPrecision, "Endpoint", index);
        }
        // A sorted sequence of disjoint finite strips alternates starts and ends, without ties.
        const PlanarSide expected = i % 2 == 0 ? PlanarSide::Positive : PlanarSide::Negative;
        if (input.IsStrictSlitScreen == true && (isTie == true || event.Source.Side != expected))
        {
            return Report(diagnosticOrNull, Status::InvalidDomain, "SlitGap", index);
        }
    }
    return Status::Success;
}

// A leaf toggles once. Propagate changes only until an ancestor's value stays fixed.
// Toggling twice in one group cancels the change marker, including for hidden seams.
void Toggle(Sweep& inoutSweep, const PlanarConstruction& input, PlanarSource source, usize group) noexcept
{
    usize instance = source.Instance;
    for (;;)
    {
        State& state = inoutSweep.States[instance];
        state.IsOccupied = state.IsOccupied == false;
        state.ChangeGroup = state.ChangeGroup == group ? 0 : group;
        if (instance == 0)
        {
            return;
        }
        instance = inoutSweep.Region.Instances[instance].Parent;
        State& parent = inoutSweep.States[instance];
        if (state.IsOccupied == true)
        {
            ++parent.OccupiedChildren;
        }
        else
        {
            --parent.OccupiedChildren;
        }
        if (internal::ComputePlanarMembership(input.Nodes[parent.Node], inoutSweep.States, instance) ==
            parent.IsOccupied)
        {
            return;
        }
    }
}

[[nodiscard]] bool HasChangedPath(const Sweep& sweep, usize instance, usize group) noexcept
{
    while (instance != 0)
    {
        if (sweep.States[instance].ChangeGroup != group)
        {
            return false;
        }
        instance = sweep.Region.Instances[instance].Parent;
    }
    return true;
}

[[nodiscard]] Status
Reduce(Sweep& inoutSweep, const PlanarConstruction& input, GeometryDiagnostic* diagnosticOrNull) noexcept
{
    Array<Event>& events = inoutSweep.Events;
    Sort(events.GetData(), events.GetSize(), [](const Event& left, const Event& right) noexcept {
        return left.U < right.U || (left.U == right.U && left.Source.Instance < right.Source.Instance);
    });
    const Status status = CheckEvents(inoutSweep, input, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    PlanarRegion& region = inoutSweep.Region;
    const State& root = inoutSweep.States[0];
    PlanarEnd lower{};
    float32 previous = 0;
    for (usize first = 0; first < events.GetSize();)
    {
        const float64 u = events[first].U;
        const usize group = first + 1;
        usize end = first;
        do
        {
            Toggle(inoutSweep, input, events[end].Source, group);
            ++end;
        } while (end < events.GetSize() && events[end].U == u);
        if (root.ChangeGroup == group)
        {
            if (input.ShouldCheckFloat32 == true)
            {
                float32 packed = 0;
                if (math::TryConvertToFloat32(u, packed) == false ||
                    (region.Boundaries.IsEmpty() == false && packed <= previous))
                {
                    return Report(diagnosticOrNull, Status::UnsupportedPrecision, "Float32", input.Root);
                }
                previous = packed;
            }
            const usize start = region.Sources.GetSize();
            for (usize i = first; i < end; ++i)
            {
                if (HasChangedPath(inoutSweep, events[i].Source.Instance, group) == true)
                {
                    region.Sources.Add(events[i].Source);
                }
            }
            const PlanarSide side = root.IsOccupied == true ? PlanarSide::Positive : PlanarSide::Negative;
            region.Boundaries.Add({u, side, start, region.Sources.GetSize() - start});
            if (root.IsOccupied == true)
            {
                lower = {u, false};
            }
            else
            {
                region.Intervals.Add({lower, {u, false}});
            }
        }
        first = end;
    }
    if (root.IsOccupied == true)
    {
        region.Intervals.Add({lower, {}});
    }
    return Status::Success;
}
} // namespace

GeometryStatus TryEvaluatePlanarRegion(const PlanarConstruction& construction,
                                       PlanarRegion& outRegion,
                                       GeometryDiagnostic* diagnosticOrNull) noexcept
{
    Status status = internal::ValidatePlanarTable(construction, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    const Visit root
    {
        .Node = construction.Root,
        .Purpose =
            construction.IsStrictSlitScreen == true ? internal::PlanarRole::Screen : internal::PlanarRole::General,
    };
    LineLeaves counter{construction, diagnosticOrNull, nullptr};
    internal::PlanarExpansion<LineLeaves> preflight{construction, diagnosticOrNull, counter};
    status = preflight.Expand(root);
    if (status != Status::Success)
    {
        return status;
    }
    const Plan plan{preflight.InstanceCount, counter.EventCount};
    if (plan.GetBytes() > construction.MaxBytes)
    {
        return internal::ReportPlanar(diagnosticOrNull,
                                      Status::BudgetExceeded,
                                      "MaxBytes",
                                      construction.Root,
                                      static_cast<float64>(plan.GetBytes()),
                                      static_cast<float64>(construction.MaxBytes));
    }
    Sweep sweep;
    PlanarRegion& candidate = sweep.Region;
    if (sweep.States.TryEnsureCapacity(plan.Instances) == false ||
        sweep.Events.TryEnsureCapacity(plan.Events) == false ||
        candidate.Instances.TryEnsureCapacity(plan.Instances) == false ||
        candidate.Intervals.TryEnsureCapacity(plan.GetIntervalCapacity()) == false ||
        candidate.Boundaries.TryEnsureCapacity(plan.Events) == false ||
        candidate.Sources.TryEnsureCapacity(plan.Events) == false)
    {
        return Report(diagnosticOrNull, Status::OutOfMemory, "Storage", construction.Root);
    }
    LineLeaves leaves{construction, diagnosticOrNull, &sweep};
    internal::PlanarExpansion<LineLeaves> expansion{construction,
                                                    diagnosticOrNull,
                                                    leaves,
                                                    &candidate.Instances,
                                                    &sweep.States};
    status = expansion.Expand(root);
    if (status != Status::Success)
    {
        return status;
    }
    status = Reduce(sweep, construction, diagnosticOrNull);
    if (status == Status::Success)
    {
        candidate.Frame = construction.Frame;
        candidate.RequiredBytes = plan.GetBytes();
        outRegion = Move(candidate);
    }
    return status;
}

bool IsPlanarOccupied(const PlanarRegion& region, float64 u) noexcept
{
    usize first = 0;
    usize end = region.Intervals.GetSize();
    while (first < end)
    {
        const usize middle = first + (end - first) / 2;
        const PlanarInterval& interval = region.Intervals[middle];
        if (interval.Upper.IsInfinite == false && interval.Upper.U < u)
        {
            first = middle + 1;
        }
        else
        {
            end = middle;
        }
    }
    return first < region.Intervals.GetSize() &&
           (region.Intervals[first].Lower.IsInfinite == true || region.Intervals[first].Lower.U <= u);
}
} // namespace ludus::foundation::geometry
