#include "workload.h"

#include <ludus/physics/collision/debug_overlay.h>

namespace ludus::workload
{
namespace
{
using collision::Status;
constexpr uint32 BODIES = 64;
constexpr uint32 SIDE = 8;
constexpr uint32 BURST_INTERVAL = 5;
constexpr float64 STEP_METERS = 1.0 / 128;
static_assert(BODIES <= sizeof(uint64) * 8);
constexpr usize BOX_LINES = 12;
using Handles = StaticArray<collision::ColliderHandle, BODIES>;
using Partners = StaticArray<uint64, BODIES>;
struct Bounds final
{
    Vector3d MinimumWorld;
    Vector3d MaximumWorld;
};
using Boxes = StaticArray<Bounds, BODIES>;

enum class Motion
{
    Coherent,
    Burst,
    Crowded
};

Vector3d MakePosition(Motion motion, uint32 body, uint32 tick) noexcept
{
    // Dyadic coordinates keep the debug box's center/extent round trip exact. The first two spheres touch.
    const uint32 phase = tick / BURST_INTERVAL;
    const uint32 slot = motion == Motion::Burst && body > 1 && phase % 2 == 1 ? BODIES + 1 - body : body;
    const float64 spacing = motion == Motion::Crowded ? 0.125 : 1.0;
    const float64 shift =
        static_cast<float64>(motion == Motion::Burst && phase % 2 == 1 ? SAMPLES - tick : tick) * STEP_METERS;
    return {shift + spacing * (slot % SIDE), spacing * (slot / SIDE), static_cast<float64>((slot / 4) % 2) * 0.25};
}

collision::CollisionFilter MakeFilter(uint32 body) noexcept
{
    return body % 5 == 4 ? collision::CollisionFilter{ .CategoryBits = 2, .CollisionMask = 1 }
                         : collision::CollisionFilter{ .CategoryBits = 1, .CollisionMask = body % 3 == 0 ? 1U : 3U };
}

bool ReadBoxes(const collision::CollisionReadView& view, const Handles& handles, Boxes& outBoxes) noexcept
{
    StaticArray<collision::DebugLine, BOX_LINES * BODIES> lines{};
    collision::DebugLineBuffer buffer({lines.GetData(), lines.GetSize()});
    if (collision::AppendColliderLines(view, {}, false, buffer) != Status::Success ||
        buffer.GetWrittenCount() != lines.GetSize() || buffer.IsComplete() == false)
    {
        return false;
    }
    for (uint32 i = 0; i < BODIES; ++i)
    {
        Vector3d low = lines[i * BOX_LINES].StartWorld;
        Vector3d high = low;
        for (usize j = 0; j < BOX_LINES; ++j)
        {
            const collision::DebugLine& line = lines[i * BOX_LINES + j];
            if (line.Collider != handles[i])
            {
                return false;
            }
            const auto includePoint = [&](Vector3d pointWorld) {
                low = {math::Min(low.X, pointWorld.X), math::Min(low.Y, pointWorld.Y), math::Min(low.Z, pointWorld.Z)};
                high = {math::Max(high.X, pointWorld.X),
                        math::Max(high.Y, pointWorld.Y),
                        math::Max(high.Z, pointWorld.Z)};
            };
            includePoint(line.StartWorld);
            includePoint(line.EndWorld);
        }
        outBoxes[i] = {low, high};
    }
    return true;
}

uint64 MakeBit(uint32 index) noexcept
{
    return uint64{1} << index;
}

Partners FindAllPairs(const Boxes& boxes) noexcept
{
    Partners pairs{};
    for (uint32 i = 0; i < BODIES; ++i)
    {
        const collision::CollisionFilter first = MakeFilter(i);
        for (uint32 j = i + 1; j < BODIES; ++j)
        {
            const collision::CollisionFilter second = MakeFilter(j);
            const Bounds& a = boxes[i];
            const Bounds& b = boxes[j];
            if ((first.CategoryBits & second.CollisionMask) != 0 && (second.CategoryBits & first.CollisionMask) != 0 &&
                a.MinimumWorld.X <= b.MaximumWorld.X && b.MinimumWorld.X <= a.MaximumWorld.X &&
                a.MinimumWorld.Y <= b.MaximumWorld.Y && b.MinimumWorld.Y <= a.MaximumWorld.Y &&
                a.MinimumWorld.Z <= b.MaximumWorld.Z && b.MinimumWorld.Z <= a.MaximumWorld.Z)
            {
                pairs[i] |= MakeBit(j);
                pairs[j] |= MakeBit(i);
            }
        }
    }
    return pairs;
}

// Thanks to Cohen et al., I-COLLIDE, I3D '95 §§4.2, 5.1, https://doi.org/10.1145/199404.199437
// for maintaining sorted endpoints. Retain the X order, test Y and Z directly, and use one bounded bit set per slot.
struct Endpoint final
{
    float64 Coordinate = 0;
    uint32 Slot = 0;
    bool IsEnd = false;
};

bool ComesBefore(Endpoint first, Endpoint second) noexcept
{
    if (first.Coordinate != second.Coordinate)
    {
        return first.Coordinate < second.Coordinate;
    }
    if (first.IsEnd != second.IsEnd)
    {
        return first.IsEnd == false;
    }
    return first.Slot < second.Slot;
}

struct Sweep final
{
    StaticArray<Endpoint, 2 * BODIES> Order{};
    usize Moves = 0;
    usize Comparisons = 0;
    usize PeakActive = 0;

    Partners Find(const Boxes& boxes) noexcept
    {
        for (Endpoint& endpoint : Order)
        {
            const Bounds& box = boxes[endpoint.Slot];
            endpoint.Coordinate = endpoint.IsEnd == true ? box.MaximumWorld.X : box.MinimumWorld.X;
        }
        for (usize i = 1; i < Order.GetSize(); ++i)
        {
            const Endpoint key = Order[i];
            usize j = i;
            while (j > 0)
            {
                ++Comparisons;
                if (ComesBefore(key, Order[j - 1]) == false)
                {
                    break;
                }
                Order[j] = Order[j - 1];
                --j;
                ++Moves;
            }
            Order[j] = key;
        }
        Partners found{};
        StaticArray<uint32, BODIES> active{};
        usize count = 0;
        for (const Endpoint& endpoint : Order)
        {
            const uint32 i = endpoint.Slot;
            if (endpoint.IsEnd == true)
            {
                for (usize k = 0; k < count; ++k)
                {
                    if (active[k] == i)
                    {
                        active[k] = active[--count];
                        break;
                    }
                }
                continue;
            }
            const Bounds& a = boxes[i];
            for (usize k = 0; k < count; ++k)
            {
                const uint32 j = active[k];
                const Bounds& b = boxes[j];
                if (a.MaximumWorld.Y < b.MinimumWorld.Y || a.MinimumWorld.Y > b.MaximumWorld.Y ||
                    a.MaximumWorld.Z < b.MinimumWorld.Z || a.MinimumWorld.Z > b.MaximumWorld.Z ||
                    collision::ShouldCollide(MakeFilter(i), MakeFilter(j)) == false)
                {
                    continue;
                }
                found[i] |= MakeBit(j);
                found[j] |= MakeBit(i);
            }
            active[count++] = i;
            PeakActive = math::Max(PeakActive, count);
        }
        return found;
    }
};

bool FindTreePairs(const collision::CollisionReadView& view, const Handles& handles, Partners& outPairs) noexcept
{
    outPairs = {};
    Handles candidates{};
    for (uint32 i = 0; i < BODIES; ++i)
    {
        collision::ContactCandidateResult result;
        if (view.FindContactCandidates({ .Collider = handles[i], .MarginMeters = 0 },
                                       {candidates.GetData(), BODIES},
                                       result) != Status::Success ||
            result.IsComplete == false || result.CandidateCount != result.WrittenCount)
        {
            return false;
        }
        for (usize j = 0; j < result.WrittenCount; ++j)
        {
            const uint32 slot = candidates[j].Slot;
            if (slot >= BODIES || candidates[j] != handles[slot] || (outPairs[i] & MakeBit(slot)) != 0)
            {
                return false;
            }
            outPairs[i] |= MakeBit(slot);
        }
    }
    return true;
}

struct Work final
{
    usize Candidates = 0;
    usize Points = 0;
    bool HasTouch = false;
};

bool Generate(const collision::CollisionReadView& view,
              const Handles& handles,
              const Partners& pairs,
              Work& inoutWork) noexcept
{
    for (uint32 i = 0; i < BODIES; ++i)
    {
        for (uint32 j = i + 1; j < BODIES; ++j)
        {
            if ((pairs[i] & MakeBit(j)) == 0)
            {
                continue;
            }
            collision::ContactPairContacts contacts;
            if (view.GenerateContacts(handles[i],
                                      handles[j],
                                      {
                                          .ContactOffsetMeters = 0,
                                      },
                                      contacts) != Status::Success)
            {
                return false;
            }
            ++inoutWork.Candidates;
            inoutWork.Points += contacts.PointCount;
            if (i == 0 && j == 1 && contacts.PointCount == 1 && contacts.Points[0].SeparationMeters == 0)
            {
                inoutWork.HasTouch = true;
            }
        }
    }
    return true;
}

bool RunMotion(Motion motion, const char* name) noexcept
{
    collision::GeometryStore store;
    collision::ShapeHandle shape;
    collision::CollisionWorld world;
    Handles handles{};
    Sweep sweep;
    if (store.TryInitialize({ .MaxShapes = 1 }) != Status::Success ||
        store.TryAddPrimitive(collision::MakeSphereShape(0.5), shape) != Status::Success ||
        world.TryInitialize(store, { .MaxColliders = BODIES }) != Status::Success)
    {
        return false;
    }
    for (uint32 i = 0; i < BODIES; ++i)
    {
        if (world.TryCreateCollider(
                { .Shape = shape, .Pose = { .PositionWorld = MakePosition(motion, i, 0) }, .Filter = MakeFilter(i) },
                handles[i]) != Status::Success ||
            handles[i].Slot != i)
        {
            return false;
        }
        sweep.Order[2 * i] = { .Slot = i };
        sweep.Order[2 * i + 1] = { .Slot = i, .IsEnd = true };
    }
    collision::ColliderHandle extra;
    if (world.TryCreateCollider({ .Shape = shape }, extra) != Status::CapacityExceeded)
    {
        return false;
    }
    Distribution update;
    Distribution hierarchy;
    Distribution sorting;
    Distribution narrow;
    Distribution treeStep;
    Distribution sweepStep;
    Work treeWork;
    Work sweepWork;
    const AllocationStatistics before = ReadMemory();
    for (uint32 tick = 0; tick < SAMPLES; ++tick)
    {
        const uint64 start = NowTicks();
        for (uint32 i = 0; i < BODIES; ++i)
        {
            if (world.TrySetColliderPose(handles[i], { .PositionWorld = MakePosition(motion, i, tick) }) !=
                Status::Success)
            {
                return false;
            }
        }
        collision::CollisionReadView view;
        if (world.TryAcquireReadView(view) != Status::Success)
        {
            return false;
        }
        const uint64 moved = NowTicks();
        Partners tree{};
        if (FindTreePairs(view, handles, tree) == false)
        {
            return false;
        }
        const uint64 queried = NowTicks();
        if (Generate(view, handles, tree, treeWork) == false)
        {
            return false;
        }
        const uint64 finished = NowTicks();
        Boxes boxes{};
        if (ReadBoxes(view, handles, boxes) == false)
        {
            return false;
        }
        const uint64 beginSweep = NowTicks();
        const Partners sorted = sweep.Find(boxes);
        const uint64 sortedAt = NowTicks();
        if (Generate(view, handles, sorted, sweepWork) == false)
        {
            return false;
        }
        const uint64 endSweep = NowTicks();
        update.Nanoseconds[tick] = moved - start;
        hierarchy.Nanoseconds[tick] = queried - moved;
        sorting.Nanoseconds[tick] = sortedAt - beginSweep;
        narrow.Nanoseconds[tick] = finished - queried;
        treeStep.Nanoseconds[tick] = finished - start;
        sweepStep.Nanoseconds[tick] = moved - start + (endSweep - beginSweep);
        const Partners reference = FindAllPairs(boxes);
        for (uint32 i = 0; i < BODIES; ++i)
        {
            if (reference[i] != tree[i] || reference[i] != sorted[i])
            {
                return false;
            }
        }
        collision::ContactCandidateResult shortRead;
        if (view.FindContactCandidates(
                {
                    .Collider = handles[0],
                    .MarginMeters = 0,
                },
                {},
                shortRead) != Status::Success ||
            shortRead.IsComplete == true || shortRead.WrittenCount != 0 || shortRead.CandidateCount == 0)
        {
            return false;
        }
    }
    std::cout << "P5 motion=" << name << " slots=" << BODIES << " pairs=" << treeWork.Candidates
              << " points=" << treeWork.Points << " shifts=" << sweep.Moves << " comparisons=" << sweep.Comparisons
              << " peak_active=" << sweep.PeakActive
              << " sweep_bytes=" << sizeof(Sweep) + sizeof(Partners) + sizeof(uint32) * BODIES
              << " tree_buffer_bytes=" << sizeof(Handles) + sizeof(Partners);
    update.Print("update");
    hierarchy.Print("tree");
    sorting.Print("sweep");
    narrow.Print("narrow");
    treeStep.Print("tree_step");
    sweepStep.Print("sweep_step");
    std::cout << '\n';
    return (motion != Motion::Crowded || sweep.PeakActive == BODIES) && HasNoGrowth(before) == true &&
           treeWork.Candidates == sweepWork.Candidates && treeWork.Points == sweepWork.Points &&
           (motion == Motion::Crowded || (treeWork.HasTouch == true && sweepWork.HasTouch == true));
}
} // namespace

bool CheckMotion() noexcept
{
    return RunMotion(Motion::Coherent, "coherent") == true && RunMotion(Motion::Burst, "burst") == true &&
           RunMotion(Motion::Crowded, "crowded") == true;
}
} // namespace ludus::workload
