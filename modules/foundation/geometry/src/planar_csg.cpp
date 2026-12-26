#include <ludus/foundation/geometry/planar_csg.hpp>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/summation.hpp>

namespace ludus::foundation::geometry
{
namespace
{
using Operation = PlanarOperation;
using Status = GeometryStatus;
constexpr float64 FRAME_DOT_TOLERANCE = 1e-12;

struct Event final
{
    float64 U = 0;
    float64 Residual = 0;
    PlanarSource Source{};
};

struct State final
{
    usize Node = 0;
    usize OccupiedChildren = 0;
    usize ChangeGroup = 0;
    bool IsOccupied = false;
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

[[nodiscard]] Status Report(GeometryDiagnostic* diagnosticOrNull,
                            Status code,
                            const char* property,
                            usize node,
                            usize requested = 0,
                            usize limit = 0) noexcept
{
    if (diagnosticOrNull != nullptr)
    {
        *diagnosticOrNull =
        {
            .Code = code,
            .SourceElement = node,
            .Property = property,
            .RangeStart = static_cast<float64>(requested),
            .RangeEnd = static_cast<float64>(limit),
        };
    }
    return code;
}

[[nodiscard]] Status ValidateTable(const PlanarConstruction& input, GeometryDiagnostic* diagnosticOrNull) noexcept
{
    const PlanarFrame& frame = input.Frame;
    if (math::IsFinite(frame.OriginWorld) == false || math::IsFinite(frame.UWorld) == false ||
        math::IsFinite(frame.VWorld) == false)
    {
        return Report(diagnosticOrNull, Status::NonFiniteInput, "Frame", input.Root);
    }
    if (math::Abs(Dot(frame.UWorld, frame.UWorld) - 1) > FRAME_DOT_TOLERANCE ||
        math::Abs(Dot(frame.VWorld, frame.VWorld) - 1) > FRAME_DOT_TOLERANCE ||
        math::Abs(Dot(frame.UWorld, frame.VWorld)) > FRAME_DOT_TOLERANCE)
    {
        return Report(diagnosticOrNull, Status::DegenerateFrame, "Frame", input.Root);
    }
    if (input.Nodes.IsValid() == false || input.Root >= input.Nodes.GetSize())
    {
        return Report(diagnosticOrNull, Status::InvalidTopology, "Root", input.Root);
    }
    if (input.Nodes.GetSize() > MAX_PLANAR_NODES)
    {
        return Report(diagnosticOrNull,
                      Status::BudgetExceeded,
                      "Nodes",
                      input.Root,
                      input.Nodes.GetSize(),
                      MAX_PLANAR_NODES);
    }
    for (usize i = 0; i < input.Nodes.GetSize(); ++i)
    {
        const PlanarNode& node = input.Nodes[i];
        if (node.Id == 0)
        {
            return Report(diagnosticOrNull, Status::InvalidTopology, "Id", i);
        }
        for (usize j = 0; j < i; ++j)
        {
            if (node.Id == input.Nodes[j].Id)
            {
                return Report(diagnosticOrNull, Status::InvalidTopology, "Id", i);
            }
        }
    }
    return Status::Success;
}

enum class Role : uint8
{
    General,
    Screen,
    Support,
    Cut,
};

[[nodiscard]] bool IsAllowed(Role role, Operation operation) noexcept
{
    switch (role)
    {
        case Role::Screen:
            return operation == Operation::Difference;
        case Role::Support:
            return operation == Operation::Plane;
        case Role::Cut:
            return operation == Operation::Strip || operation == Operation::Union ||
                   operation == Operation::LinearArray;
        case Role::General:
            return true;
    }
    return false;
}

[[nodiscard]] bool ComputeMembership(const PlanarNode& node, const Array<State>& states, usize index) noexcept
{
    const usize occupied = states[index].OccupiedChildren;
    if (node.IsEnabled == false)
    {
        return occupied != 0;
    }
    switch (node.Operation)
    {
        case Operation::Difference:
            return occupied == 1 && states[index + 1].IsOccupied == true;
        case Operation::Intersection:
            return occupied == 2;
        case Operation::Union:
        case Operation::LinearArray:
            return occupied != 0;
        case Operation::Plane:
            return true;
        case Operation::HalfPlane:
            return node.Side == PlanarSide::Negative;
        case Operation::Strip:
            return false;
    }
    return false;
}

[[nodiscard]] Event MakeEvent(math::CompensatedSum coordinate, PlanarSource source) noexcept
{
    const float64 u = coordinate.GetResult();
    // Distinguish real coincidences from a small separation rounded onto the same coordinate.
    coordinate.Add(-u);
    return {u == 0 ? 0 : u, coordinate.GetResult(), source};
}

struct Visit final
{
    usize Node = 0;
    usize Parent = 0;
    usize Copy = 0;
    Role Purpose = Role::General;
    math::CompensatedSum Offset{};
};

// The first walk does not allocate. It checks the same translations and endpoint arithmetic
// as the second walk, bounding even a DAG that doubles its descendants at every level.
struct Expansion final
{
    const PlanarConstruction& Input;
    GeometryDiagnostic* DiagnosticOrNull;
    Sweep* OutputOrNull;
    StaticArray<bool, MAX_PLANAR_NODES> Active{};
    Plan Size{};
    usize Depth = 0;

    [[nodiscard]] Status Expand(Visit visit) noexcept
    {
        const usize index = visit.Node;
        if (index >= Input.Nodes.GetSize() || Active[index] == true)
        {
            return Report(DiagnosticOrNull, Status::InvalidTopology, "Operand", index);
        }
        const usize depthLimit = Input.MaxDepth < MAX_PLANAR_DEPTH ? Input.MaxDepth : MAX_PLANAR_DEPTH;
        const usize instanceLimit =
            Input.MaxInstances < MAX_PLANAR_INSTANCES ? Input.MaxInstances : MAX_PLANAR_INSTANCES;
        if (Depth >= depthLimit)
        {
            return Report(DiagnosticOrNull, Status::BudgetExceeded, "Depth", index, Depth + 1, depthLimit);
        }
        if (Size.Instances >= instanceLimit)
        {
            return Report(DiagnosticOrNull,
                          Status::BudgetExceeded,
                          "Instances",
                          index,
                          Size.Instances + 1,
                          instanceLimit);
        }
        const usize instance = Size.Instances++;
        const PlanarNode& node = Input.Nodes[index];
        if (math::IsFinite(node.RotationRadians) == false)
        {
            return Report(DiagnosticOrNull, Status::NonFiniteInput, "RotationRadians", index);
        }
        if (node.RotationRadians != 0)
        {
            return Report(DiagnosticOrNull, Status::UnsupportedRepresentation, "RotationRadians", index);
        }
        if (node.IsEnabled == true && IsAllowed(visit.Purpose, node.Operation) == false)
        {
            return Report(DiagnosticOrNull, Status::UnsupportedRepresentation, "StrictSlits", index);
        }
        if (OutputOrNull != nullptr)
        {
            OutputOrNull->Region.Instances.Add({node.Id, visit.Parent, visit.Copy});
            OutputOrNull->States.Add({index});
        }
        Active[index] = true;
        ++Depth;
        const Status status = expandOperands(visit, instanceLimit - Size.Instances);
        --Depth;
        Active[index] = false;
        if (status == Status::Success && OutputOrNull != nullptr)
        {
            Array<State>& states = OutputOrNull->States;
            states[instance].IsOccupied = ComputeMembership(node, states, instance);
            if (instance != 0 && states[instance].IsOccupied == true)
            {
                ++states[visit.Parent].OccupiedChildren;
            }
        }
        return status;
    }

private:
    [[nodiscard]] Status expandOperands(const Visit& visit, usize remaining) noexcept
    {
        const usize instance = Size.Instances - 1;
        const PlanarNode& node = Input.Nodes[visit.Node];
        Visit child{node.First, instance, 0, visit.Purpose, visit.Offset};
        switch (node.Operation)
        {
            case Operation::Plane:
            case Operation::HalfPlane:
            case Operation::Strip:
                if (node.IsEnabled == false)
                {
                    return Report(DiagnosticOrNull, Status::InvalidArgument, "IsEnabled", visit.Node);
                }
                return addEndpoints(visit, instance);
            case Operation::LinearArray:
                if (node.IsEnabled == false)
                {
                    return Expand(child);
                }
                return expandArray(child, visit.Node, remaining);
            case Operation::Difference:
            case Operation::Intersection:
            case Operation::Union: {
                if (node.IsEnabled == false)
                {
                    return Expand(child);
                }
                if (visit.Purpose == Role::Screen)
                {
                    child.Purpose = Role::Support;
                }
                const Status status = Expand(child);
                if (status != Status::Success)
                {
                    return status;
                }
                child.Node = node.Second;
                child.Purpose = visit.Purpose == Role::Screen ? Role::Cut : visit.Purpose;
                return Expand(child);
            }
        }
        return Report(DiagnosticOrNull, Status::InvalidArgument, "Operation", visit.Node);
    }

    [[nodiscard]] Status expandArray(Visit child, usize index, usize remaining) noexcept
    {
        const PlanarNode& node = Input.Nodes[index];
        if (math::IsFinite(node.Pitch) == false)
        {
            return Report(DiagnosticOrNull, Status::NonFiniteInput, "Pitch", index);
        }
        if (node.Count == 0 || node.Pitch < 0 || (node.Count > 1 && node.Pitch == 0))
        {
            return Report(DiagnosticOrNull, Status::InvalidArgument, "Count/Pitch", index);
        }
        if (node.Count > remaining)
        {
            return Report(DiagnosticOrNull, Status::BudgetExceeded, "Count", index, node.Count, remaining);
        }
        if (node.IsCentred == true && node.Count > 1)
        {
            const float64 half = node.Pitch * 0.5;
            if (half * 2 != node.Pitch)
            {
                return Report(DiagnosticOrNull, Status::UnsupportedPrecision, "Pitch", index);
            }
            // Accumulate the same spacing in both directions so touching copies share an event.
            for (usize i = 1; i < node.Count; ++i)
            {
                child.Offset.Add(-half);
            }
        }
        for (; child.Copy < node.Count; ++child.Copy)
        {
            if (math::IsFinite(child.Offset.GetResult()) == false)
            {
                return Report(DiagnosticOrNull, Status::OutOfRange, "Pitch", index);
            }
            const Status status = Expand(child);
            if (status != Status::Success)
            {
                return status;
            }
            if (child.Copy + 1 < node.Count)
            {
                child.Offset.Add(node.Pitch);
            }
        }
        return Status::Success;
    }

    [[nodiscard]] Status addEndpoints(const Visit& visit, usize instance) noexcept
    {
        const PlanarNode& node = Input.Nodes[visit.Node];
        if (node.Operation == Operation::Plane)
        {
            return Status::Success;
        }
        if (math::IsFinite(node.CentreU) == false)
        {
            return Report(DiagnosticOrNull, Status::NonFiniteInput, "CentreU", visit.Node);
        }
        math::CompensatedSum centre = visit.Offset;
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

    void addEvent(const Event& event) noexcept
    {
        ++Size.Events;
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
        if (ComputeMembership(input.Nodes[parent.Node], inoutSweep.States, instance) == parent.IsOccupied)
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
    Status status = ValidateTable(construction, diagnosticOrNull);
    if (status != Status::Success)
    {
        return status;
    }
    const Visit root
    {
        .Node = construction.Root,
        .Purpose = construction.IsStrictSlitScreen == true ? Role::Screen : Role::General,
    };
    Expansion preflight{construction, diagnosticOrNull, nullptr};
    status = preflight.Expand(root);
    if (status != Status::Success)
    {
        return status;
    }
    const Plan& plan = preflight.Size;
    if (plan.GetBytes() > construction.MaxBytes)
    {
        return Report(diagnosticOrNull,
                      Status::BudgetExceeded,
                      "MaxBytes",
                      construction.Root,
                      plan.GetBytes(),
                      construction.MaxBytes);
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
    Expansion expansion{construction, diagnosticOrNull, &sweep};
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
