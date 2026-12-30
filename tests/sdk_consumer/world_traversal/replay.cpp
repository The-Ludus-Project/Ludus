#include "products.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>

#if defined(LUDUS_TRAVERSAL_PLAY)
#    include <ludus/runtime/game_host/host.h>
#    include <string_view>
#endif

namespace ludus::gameplay::world::testing
{
namespace
{
using Result = TraversalStatus;
using Bounds = content::world_cells::WorldCellBounds;
constexpr logging::LogCategory LOG_ROUTE{"WorldTraversal"};
constexpr Bounds WEST{-2, 0, -1, 1};
constexpr Bounds EAST{0, 0, 1, 1};
constexpr Bounds SEAM{-1, 0, 1, 1};
constexpr Bounds LANDING{16, 0, 17, 1};
constexpr Bounds TOO_WIDE{-1, 0, 10, 1};
constexpr uint64 COLLECTED = 42;
constexpr usize LANDING_PAGE = 3;
constexpr usize SAMPLES = 100;
constexpr usize MISS_LIMIT = 32;
constexpr usize FRAME_CAPACITY = SAMPLES * MISS_LIMIT;

enum class Stop
{
    West,
    Seam,
    East,
    Reverse,
    Landing,
    Return
};

struct Replay final
{
    Products Assets{};
    WorldTraversal Stream{};
    TraversalReader Simulation{};
    TraversalReader Renderer{};
    TraversalReader Job{};
    TraversalReader Gpu{};
    EntityId Pickup{};
    EntityId Bridge{};
    EntityId Hero{};
    Stop Destination = Stop::West;
    usize Completed = 0;
    uint64 Started = 0;
    uint64 Previous = 0;
    bool HasTerrain = false;
    uint64 Ticket = 0;
    uint64 PeakLive = 0;
    uint64 PeakRetiring = 0;
    uint64 WorstEntry = 0;
    StaticArray<uint64, FRAME_CAPACITY> Frames{};
    usize FrameCount = 0;
    bool CheckCommit(Result expected) noexcept
    {
        constexpr resources::Config LIMITS_PER_MANAGER{};
        Assets.Manager.Service(LIMITS_PER_MANAGER.Operations + LIMITS_PER_MANAGER.Versions +
                               LIMITS_PER_MANAGER.Transactions);
        const Result outcome = Stream.TryCommit(Ticket);
        if (outcome != expected)
        {
            LUDUS_LOG_ERROR(LOG_ROUTE,
                            "Commit {} expected {} at frame {}",
                            static_cast<uint32>(outcome),
                            static_cast<uint32>(expected),
                            FrameCount);
            return false;
        }
        const TraversalTrace trace = Stream.GetTrace();
        PeakLive = math::Max(PeakLive, trace.LiveBytes);
        PeakRetiring = math::Max(PeakRetiring, trace.RetiringBytes);
        TraversalReader check;
        if (Stream.TryRead(check) == false)
        {
            return Previous == 0 && expected == Result::Pending;
        }
        return check.GetView().Generation == (expected == Result::Success ? Ticket : Previous);
    }

    bool DeliverTerrain() noexcept
    {
        terrain::TerrainPageRequest request;
        const BorrowedView<const uint8> pack = Assets.Field.GetPagePackBytes();
        while (Stream.GetNext(request) == Result::Pending)
        {
            if (request.Offset > pack.GetSize() || request.Bytes > pack.GetSize() - request.Offset ||
                Stream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) != Result::Success)
            {
                return false;
            }
        }
        return Stream.GetNext(request) == Result::Success;
    }

    bool Begin(Bounds player, BorrowedView<const Bounds> views = {}) noexcept
    {
        Started = time::NowTicks();
        if (Stream.TryBegin(player, views, Ticket) != Result::Success)
        {
            return false;
        }
        // Complete the independent foliage jobs in reverse order, before collision arrives.
        const BorrowedView<const usize> pages = Stream.GetPages();
        for (usize i = pages.GetSize(); i != 0; --i)
        {
            if (Stream.TrySupplyFoliage({ .Generation = Ticket, .Ordinal = i - 1 },
                                        Assets.Plants[pages[i - 1]].AsView()) != Result::Success)
            {
                return false;
            }
        }
        HasTerrain = false;
        return CheckCommit(Result::Pending);
    }

    bool Reverse() noexcept
    {
        uint64 withdrawn = 0;
        terrain::TerrainPageRequest late;
        if (Stream.TryBegin(LANDING, {}, withdrawn) != Result::Success || Stream.GetNext(late) != Result::Pending ||
            Stream.TryBegin(EAST, {}, Ticket) != Result::Success || Stream.TrySupply(late, {}) != Result::Stale ||
            Stream.TrySupplyFoliage({ .Generation = withdrawn, .Ordinal = 0 }, Assets.Plants[LANDING_PAGE].AsView()) !=
                Result::Stale ||
            Stream.TryCommit(withdrawn) != Result::Stale)
        {
            return false;
        }
        Stream.Cancel(withdrawn);
        uint64 rejected = withdrawn;
        if (Stream.TryBegin(TOO_WIDE, {}, rejected) != Result::Budget || rejected != withdrawn ||
            Stream.GetPages().GetSize() != 1 || Stream.GetPages()[0] != 1)
        {
            return false;
        }
        Stream.Cancel(Ticket);
        return true;
    }

    bool RejectReplacement() noexcept
    {
        if (Stream.TryBegin(WEST, {}, Ticket) != Result::Success ||
            Stream.TrySupplyFoliage({ .Generation = Ticket, .Ordinal = 0 }, Assets.Stale.AsView()) != Result::Foliage ||
            Stream.TrySupplyFoliage({ .Generation = Ticket, .Ordinal = 0 }, Assets.Floating.AsView()) !=
                Result::Success ||
            DeliverTerrain() == false || CheckCommit(Result::Foliage) == false)
        {
            return false;
        }
        Stream.Cancel(Ticket);
        return true;
    }

    bool Depart() noexcept
    {
        switch (Destination)
        {
            case Stop::West:
                return Begin(WEST, {&EAST, 1});
            case Stop::Seam:
                return Begin(SEAM);
            case Stop::East:
                return Begin(EAST, {&WEST, 1});
            case Stop::Reverse:
                return Begin(WEST);
            case Stop::Landing:
                return Begin(LANDING);
            case Stop::Return:
                return Begin(WEST);
        }
        return false;
    }

    bool Arrive() noexcept
    {
        TraversalReader current;
        if (Stream.TryRead(current) == false)
        {
            return false;
        }
        const TraversalView view = current.GetView();
        if (view.CollisionOrNull == nullptr || view.Objects.GetSize() != (Destination == Stop::Landing ? 1 : 3))
        {
            return false;
        }
        switch (Destination)
        {
            case Stop::West:
                Bridge = view.Objects[0].Entity;
                Pickup = view.Objects[1].Entity;
                Hero = view.Objects[2].Entity;
                Destination = Stop::Seam;
                return view.Foliage.GetSize() == 2 && view.Terrain.GetSize() == 2 &&
                       view.CollisionOrNull->GetMeshOrNull(0) != nullptr &&
                       view.CollisionOrNull->GetMeshOrNull(1) == nullptr && view.Resources.GetSize() == 1 &&
                       Assets.HasLeases(1) == true && view.Objects[0].Object == 0 && view.Objects[1].Object == 1 &&
                       view.Objects[2].Object == 2 && Stream.TrySave(Pickup, COLLECTED) == true;
            case Stop::Seam:
                Destination = Stop::East;
                return view.Objects[0].Entity == Bridge && view.Objects[1].Entity == Pickup &&
                       view.Objects[1].Mutation == COLLECTED && view.CollisionOrNull->GetMeshOrNull(0) != nullptr &&
                       view.CollisionOrNull->GetMeshOrNull(1) != nullptr;
            case Stop::East:
                Destination = Stop::Reverse;
                return view.Objects[0].Entity == Bridge && view.Objects[1].IsPhysical == false &&
                       view.Objects[1].Entity.World == 0 && Stream.TrySave(Pickup, 0) == false;
            case Stop::Reverse:
                Destination = Stop::Landing;
                return view.Objects[0].Entity == Bridge && view.Objects[1].Entity != Pickup &&
                       view.Objects[1].Mutation == COLLECTED && view.CollisionOrNull->GetMeshOrNull(0) != nullptr &&
                       Stream.TryRead(Renderer) == true && Stream.TryRead(Gpu) == true && Stream.TryRead(Job) == true &&
                       Stream.TryRead(Simulation) == true;
            case Stop::Landing:
                Destination = Stop::Return;
                Simulation.Release();
                Job.Release();
                Renderer.Release();
                Stream.Collect();
                return Gpu.GetView().CollisionOrNull->GetMeshOrNull(0) != nullptr &&
                       Gpu.GetView().Foliage[0].GetPlacementCount() == 1 && Assets.HasLeases(1) == true &&
                       Stream.GetTrace().RetiringBytes != 0 && view.Objects[0].Entity == Hero &&
                       view.CollisionOrNull->GetMeshOrNull(LANDING_PAGE) != nullptr &&
                       view.CollisionOrNull->GetMeshOrNull(1) == nullptr && view.Resources.IsEmpty() == true;
            case Stop::Return:
                Destination = Stop::West;
                ++Completed;
                return view.Objects[1].Entity != Pickup && view.Objects[1].Mutation == COLLECTED &&
                       view.Objects[2].Entity == Hero && view.Foliage.GetSize() == 1 &&
                       view.Foliage[0].GetPlacementCount() == 1 && Assets.HasLeases(1) == true;
        }
        return false;
    }

    bool Advance() noexcept
    {
        if (Ticket == 0)
        {
            if (Destination == Stop::Reverse && (Reverse() == false || RejectReplacement() == false))
            {
                return false;
            }
            return Depart();
        }
        if (HasTerrain == false && DeliverTerrain() == false)
        {
            return false;
        }
        HasTerrain = true;
        if (Assets.IsReady == false)
        {
            const bool isPending = CheckCommit(Result::Pending);
            Assets.IsReady = true;
            return isPending;
        }
        if (Destination == Stop::Return)
        {
            TraversalReader held;
            if (Stream.TryRead(held) == false || CheckCommit(Result::Budget) == false || Assets.HasLeases(2) == false)
            {
                return false;
            }
            Gpu.Release();
            Stream.Collect();
            if (Assets.HasLeases(1) == false || Stream.GetTrace().RetiringBytes != 0)
            {
                return false;
            }
        }
        if (CheckCommit(Result::Success) == false || Arrive() == false)
        {
            return false;
        }
        WorstEntry = math::Max(WorstEntry, time::NowTicks() - Started);
        Previous = Ticket;
        Ticket = 0;
        return true;
    }

    bool CheckAdmission() noexcept
    {
        // A short byte budget may fit the terrain reservation while rejecting the paired tile.
        WorldTraversal probe;
        uint64 generation = 0;
        terrain::TerrainPageRequest range;
        if (probe.TryInitialize(Assets.Source, LIMITS) != Result::Success ||
            probe.TryBegin(LANDING, {}, generation) != Result::Success || probe.GetNext(range) != Result::Pending)
        {
            return false;
        }
        WorldTraversal limited;
        TraversalBudget budget = LIMITS;
        budget.Bytes = range.Bytes;
        TraversalReader empty;
        return limited.TryInitialize(Assets.Source, budget) == Result::Success &&
               limited.TryBegin(LANDING, {}, generation) == Result::Success &&
               limited.TrySupplyFoliage({ .Generation = generation, .Ordinal = 0 },
                                        Assets.Plants[LANDING_PAGE].AsView()) == Result::Budget &&
               limited.GetTrace().PendingBytes == range.Bytes && limited.TryCommit(generation) == Result::Pending &&
               limited.TryRead(empty) == false;
    }

    bool Step() noexcept
    {
        if (Completed == SAMPLES)
        {
            return true;
        }
        if (FrameCount == 0 && (Assets.TryCook() == false || CheckAdmission() == false ||
                                Stream.TryInitialize(Assets.Source, LIMITS) != Result::Success))
        {
            return false;
        }
        const uint64 start = time::NowTicks();
        if (FrameCount == Frames.GetSize() || Advance() == false)
        {
            LUDUS_LOG_ERROR(LOG_ROUTE, "Route {} failed at frame {}", Completed, FrameCount);
            return false;
        }
        Frames[FrameCount++] = time::NowTicks() - start;
        return Completed != SAMPLES || Report() == true;
    }

    bool Report() noexcept
    {
        Sort(Frames.GetData(), FrameCount, [](uint64 left, uint64 right) noexcept { return left < right; });
        constexpr usize PERCENT = 100;
        const usize p99 = FrameCount - 1 - FrameCount / PERCENT;
        LUDUS_LOG_INFO(
            LOG_ROUTE,
            "OW3 routes {} ticks {} max safe entry ns {} peak live bytes {} peak retiring bytes {} cancellations {}",
            SAMPLES,
            FrameCount,
            WorstEntry,
            PeakLive,
            PeakRetiring,
            Stream.GetTrace().Cancelled);
        LUDUS_LOG_INFO(LOG_ROUTE, "OW3 CPU frame p99 ns {} worst ns {}", Frames[p99], Frames[FrameCount - 1]);
        LUDUS_LOG_INFO(LOG_ROUTE,
                       "OW3 peak container bytes {}",
                       GetAllocationStatistics(GetContainerAllocationDomain()).PeakRequestedBytes);
        constexpr usize CANCELS_PER_ROUTE = 3;
        return Stream.GetTrace().Cancelled == SAMPLES * CANCELS_PER_ROUTE;
    }
};

Status AdvanceRoute(void* context, TickInput) noexcept
{
    return static_cast<Replay*>(context)->Step() == true ? Status::Success : Status::InvalidConfiguration;
}

bool RunReplay(Replay& inoutRoute) noexcept
{
    TickDriver driver;
    driver.SetMode(TickMode::Paused);
    while (inoutRoute.Completed < SAMPLES)
    {
        if (driver.Step({AdvanceRoute, &inoutRoute}) != Status::Success)
        {
            return false;
        }
    }
    return true;
}
} // namespace
} // namespace ludus::gameplay::world::testing

int main(int argumentCount, const char* const* arguments)
{
    using namespace ludus::foundation::logging;
    using namespace ludus::gameplay::world::testing;
    Replay route;
#if defined(LUDUS_TRAVERSAL_PLAY)
    if (argumentCount > 1 && (argumentCount != 2 || std::string_view{arguments[1]} != "--headless"))
    {
        const auto advance = [](void* context) noexcept { return static_cast<Replay*>(context)->Step(); };
        return ludus::runtime::game_host::RunWorldMain(argumentCount, arguments, {advance, &route});
    }
#else
    static_cast<void>(argumentCount);
    static_cast<void>(arguments);
#endif
    static_cast<void>(LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const bool hasPassed = RunReplay(route);
    static_cast<void>(LogSystem::Shutdown());
    return hasPassed == true ? 0 : 1;
}
