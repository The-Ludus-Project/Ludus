#include "cells/residency.h"
#include <iostream>

namespace
{
using namespace ludus::world_demo::cells;
using namespace ludus::foundation;
namespace filesystem = ludus::foundation::filesystem;
constexpr uint32 TICK_RATE = 60;
constexpr uint32 DOOR_TICK = 5;
constexpr uint32 LOOK_AHEAD_TICKS = 3;
constexpr uint32 TURN_TICK = 4;
constexpr uint32 RETURN_TICK = 7;
constexpr uint32 MAX_TICKS = 20;

struct Schedule final
{
    uint32 CollisionDelay;
    bool IsCollisionFirst;
};
struct Trace final
{
    uint32 FirstRequest = 0;
    uint32 EntitiesArrived = 0;
    uint32 CollisionArrived = 0;
    uint32 Ready = 0;
    uint32 Activation = 0;
    uint32 DoorwayWait = 0;
    usize PeakStorage = 0;
    usize PeakBytes = 0;
    usize UnusedBytes = 0;
    bool operator==(const Trace&) const noexcept = default;
};

bool Replay(const filesystem::Provider& pack,
            uint32 cadence,
            Schedule schedule,
            bool hasLookAhead,
            bool hasReversal,
            Trace& outTrace)
{
    Residency world(1);
    Request source{};
    Completion entities{};
    Completion collision{};
    Completion visual{};
    if (world.RequestCell(Cell::First, 1, source) == false ||
        ReadDependency(source, Dependency::Entities, pack, entities) == false || world.Deliver(entities) == false ||
        ReadDependency(source, Dependency::Collision, pack, collision) == false || world.Deliver(collision) == false ||
        ReadDependency(source, Dependency::Visual, pack, visual) == false || world.Deliver(visual) == false ||
        world.CommitTeleport() == false)
    {
        return false;
    }
    SharedPtr<const CellData> renderLease = world.AcquireActive();
    SharedPtr<const CellData> jobLease = renderLease;
    const PlayerRecord* playerOrNull = world.FindPlayer(renderLease->Target);
    if (playerOrNull == nullptr)
    {
        return false;
    }
    const usize sourceBytes = world.GetLiveBytes();
    Request pending{};
    const Completion original = entities;
    Completion cancelled{};
    uint32 requestedAt = 0;
    uint32 tick = 0;
    uint32 phase = 0;
    const uint32 entryTick = hasReversal == true ? RETURN_TICK + LOOK_AHEAD_TICKS : DOOR_TICK;
    // Presentation may observe twice between boundaries, or span several simulation ticks.
    while (tick < MAX_TICKS && outTrace.Activation == 0)
    {
        phase += TICK_RATE;
        while (phase >= cadence && outTrace.Activation == 0)
        {
            phase -= cadence;
            ++tick;
            const bool isReversing = hasReversal == true && tick >= TURN_TICK && tick < RETURN_TICK;
            const uint32 nextDoor = hasReversal == true && tick >= RETURN_TICK ? entryTick : DOOR_TICK;
            const float32 distanceMetres = nextDoor > tick ? static_cast<float32>(nextDoor - tick) : 0;
            const bool shouldRequestNeighbor = ShouldPrepareNeighbor(distanceMetres,
                                                                     isReversing == true ? -1.0F : 1.0F,
                                                                     hasLookAhead == true ? LOOK_AHEAD_TICKS : 0);
            if (shouldRequestNeighbor == false && pending.Generation != 0)
            {
                cancelled = collision;
                outTrace.Ready = 0;
                outTrace.UnusedBytes += entities.Size + collision.Size + visual.Size;
                world.Cancel();
                pending = {};
            }
            if (shouldRequestNeighbor == true && pending.Generation == 0)
            {
                if (world.RequestCell(Cell::Second, 1, pending) == false)
                {
                    return false;
                }
                if (ReadDependency(pending, Dependency::Entities, pack, entities) == false ||
                    ReadDependency(pending, Dependency::Collision, pack, collision) == false ||
                    ((hasReversal == false || tick < TURN_TICK) &&
                     ReadDependency(pending, Dependency::Visual, pack, visual) == false))
                {
                    return false;
                }
                requestedAt = tick;
                if (outTrace.FirstRequest == 0)
                {
                    outTrace.FirstRequest = tick;
                }
                if (cancelled.Identity.Generation != 0 &&
                    (world.Deliver(cancelled) == true || world.CommitTeleport() == true))
                {
                    return false;
                }
            }
            if (pending.Generation == 0)
            {
                continue;
            }
            const uint32 age = tick - requestedAt;
            const uint32 entityDelay = schedule.IsCollisionFirst == true ? schedule.CollisionDelay : 0;
            const uint32 collisionDelay = schedule.IsCollisionFirst == true ? 0 : schedule.CollisionDelay;
            if (age == entityDelay)
            {
                if (world.Deliver(entities) == false)
                {
                    return false;
                }
                outTrace.EntitiesArrived = tick;
            }
            if (age == collisionDelay)
            {
                if (world.Deliver(collision) == false)
                {
                    return false;
                }
                outTrace.CollisionArrived = tick;
            }
            // Camera faces away on reentry. Only the optional visual request observes it.
            if (age == 0 && (hasReversal == false || tick < TURN_TICK) && world.Deliver(visual) == false)
            {
                return false;
            }
            if (world.GetLiveStorageBytes() > outTrace.PeakStorage)
            {
                outTrace.PeakStorage = world.GetLiveStorageBytes();
            }
            if (world.GetLiveBytes() > outTrace.PeakBytes)
            {
                outTrace.PeakBytes = world.GetLiveBytes();
            }
            if (world.IsReady() == true && outTrace.Ready == 0)
            {
                outTrace.Ready = tick;
            }
            if (world.ContainsGuard(Cell::First, renderLease->Guard) == false ||
                world.ContainsGuard(Cell::Second, renderLease->Guard) == true ||
                world.ContainsFloorPoint(Cell::First, renderLease->Floor.Center) == false ||
                world.ContainsFloorPoint(Cell::Second, renderLease->Floor.Center) == true ||
                world.AcquireActive().Get() != renderLease.Get() ||
                world.FindPlayer(renderLease->Target) != playerOrNull || playerOrNull->Membership != Cell::First)
            {
                return false;
            }
            if (tick >= entryTick && world.CommitTeleport() == true)
            {
                outTrace.Activation = tick;
                outTrace.DoorwayWait = tick - entryTick;
            }
        }
        const SharedPtr<const CellData> frame = world.AcquireActive();
        if (frame->Identity.Destination != playerOrNull->Membership || frame->HasCollision == false)
        {
            return false;
        }
    }
    const SharedPtr<const CellData> active = world.AcquireActive();
    if (outTrace.Activation == 0 || active->Identity != pending ||
        world.ContainsGuard(Cell::First, renderLease->Guard) == true ||
        world.ContainsGuard(Cell::Second, active->Guard) == false ||
        world.ContainsFloorPoint(Cell::First, renderLease->Floor.Center) == true ||
        world.ContainsFloorPoint(Cell::Second, active->Floor.Center) == false ||
        world.FindPlayer(active->Target) != playerOrNull || playerOrNull->Transfers != 2 ||
        playerOrNull->Position.X != active->Spawn.X || active->Floor.HalfExtent.X <= 0 ||
        active->Guard.View() != "guard-a" || renderLease->HasVisual == false || jobLease->HasCollision == false)
    {
        return false;
    }
    Request reentry{};
    renderLease.Reset();
    if (world.RequestCell(Cell::First, 1, reentry) == true ||
        world.GetLiveBytes() != active->PayloadBytes + sourceBytes)
    {
        return false;
    }
    jobLease.Reset();
    return world.GetLiveBytes() == active->PayloadBytes && world.RequestCell(Cell::First, 1, reentry) == true &&
           world.Deliver(original) == false;
}
} // namespace

int main(int count, char** arguments)
{
    filesystem::ProviderHandle directory;
    filesystem::ProviderHandle pack;
    if (count != 2 || filesystem::CreateDirectoryProvider(arguments[1], directory).Succeeded() == false ||
        filesystem::CreatePackProvider(directory, "world-cells.lupak", {}, pack).Succeeded() == false)
    {
        std::cerr << "Pass the build directory containing world-cells.lupak. Rebuild ludus_world_cell_replay to cook "
                     "the rooms.\n";
        return 1;
    }
    for (const Schedule schedule : {Schedule{1, false}, Schedule{1, true}, Schedule{4, false}})
    {
        for (const bool hasLookAhead : {false, true})
        {
            for (const bool hasReversal : {false, true})
            {
                Trace slow{};
                Trace fast{};
                const uint32 entry = hasReversal == true ? RETURN_TICK + LOOK_AHEAD_TICKS : DOOR_TICK;
                const uint32 lead = hasLookAhead == true ? LOOK_AHEAD_TICKS : 0;
                const uint32 ready = entry - lead + schedule.CollisionDelay;
                const uint32 expectedActivation = ready > entry ? ready : entry;
                if (Replay(*pack.Get(), 30, schedule, hasLookAhead, hasReversal, slow) == false ||
                    Replay(*pack.Get(), 144, schedule, hasLookAhead, hasReversal, fast) == false || slow != fast ||
                    slow.PeakStorage != 2 * sizeof(CellData) || slow.Activation != expectedActivation ||
                    slow.Ready != ready ||
                    slow.FirstRequest != (hasReversal == true && hasLookAhead == false ? entry : DOOR_TICK - lead) ||
                    (slow.UnusedBytes > 0) != (hasLookAhead == true && hasReversal == true))
                {
                    std::cerr << "Cell replay failed: delay=" << schedule.CollisionDelay
                              << " lookahead=" << hasLookAhead << " reversal=" << hasReversal << " ready=" << slow.Ready
                              << " activation=" << slow.Activation << '\n';
                    return 1;
                }
                std::cout << "delay=" << schedule.CollisionDelay << " collision-first=" << schedule.IsCollisionFirst
                          << " lookahead=" << hasLookAhead << " reversal=" << hasReversal
                          << " request=" << slow.FirstRequest << " entities=" << slow.EntitiesArrived
                          << " collision=" << slow.CollisionArrived << " ready=" << slow.Ready
                          << " activation=" << slow.Activation << " wait=" << slow.DoorwayWait
                          << " queries-visible=" << slow.Activation << " peak-payload=" << slow.PeakBytes
                          << " peak-cell-storage=" << slow.PeakStorage << " unused-payload=" << slow.UnusedBytes
                          << '\n';
            }
        }
    }
    return 0;
}
