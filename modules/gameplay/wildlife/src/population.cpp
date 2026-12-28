#include <ludus/gameplay/wildlife/population.h>

#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/world/action_wake_index.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/gameplay/world/follow_waypoint_action.h>

#include <new>

namespace ludus::gameplay::wildlife
{
using namespace foundation;
using namespace procedural;
namespace
{
constexpr uint32 CHECKPOINT_VERSION = 1;
constexpr float64 ARRIVAL_METRES = 0.000001;

struct Journey final
{
    usize Home = 0;
    uint32 Rank = 0;
    StaticArray<usize, BIOME_SEASON_COUNT> Routes{};
    usize Corridor = HABITAT_NO_INDEX;
    uint64 Step = 0;
    bool IsRetired = false;
    world::EntityId Agent{};
    uint64 NextStep = 0;
    HabitatPoint Target{};
};

bool IsUsable(const HabitatPlan& plan, const HabitatSite& site) noexcept
{
    const usize node = plan.GetLattice().FindNearestNode(site.PositionMetres.XMetres, site.PositionMetres.ZMetres);
    return site.IsConnected == true && site.IsSuitable == true && node != HABITAT_NO_INDEX &&
           plan.GetNodes(site.Species)[node].State == HabitatNodeState::Reachable;
}

bool IsValid(RegionalCalendar calendar, BorrowedView<const PopulationPolicy> policies) noexcept
{
    if (calendar.Seasons.IsValid() == false || calendar.Seasons.GetSize() > MAX_CLIMATE_PROFILE_SEASONS ||
        calendar.StartSeason >= calendar.Seasons.GetSize() || calendar.SeasonTicks == 0 || calendar.LightTicks == 0 ||
        calendar.LightTicks >= calendar.DayTicks || policies.IsValid() == false)
    {
        return false;
    }
    for (const BiomeSeason season : calendar.Seasons)
    {
        if (static_cast<usize>(season) >= BIOME_SEASON_COUNT)
        {
            return false;
        }
    }
    for (const PopulationPolicy& policy : policies)
    {
        if (policy.StepsPerEdge == 0)
        {
            return false;
        }
    }
    return true;
}

bool TryFingerprint(const HabitatPlan& plan,
                    RegionalCalendar calendar,
                    BorrowedView<const PopulationPolicy> policies,
                    GenerationDigest& outDigest) noexcept
{
    GenerationByteWriter writer;
    writer.WriteDigest(plan.GetDigest());
    writer.WriteUInt32(calendar.StartSeason);
    writer.WriteUInt32(calendar.SeasonTicks);
    writer.WriteUInt32(calendar.DayTicks);
    writer.WriteUInt32(calendar.LightTicks);
    writer.WriteUInt32(static_cast<uint32>(calendar.Seasons.GetSize()));
    for (const BiomeSeason season : calendar.Seasons)
    {
        writer.WriteUInt8(static_cast<uint8>(season));
    }
    for (const PopulationPolicy& policy : policies)
    {
        writer.WriteUInt32(policy.StepsPerEdge);
        writer.WriteUInt8(policy.IsNocturnal == true ? 1 : 0);
        for (const uint32 count : policy.Counts)
        {
            writer.WriteUInt32(count);
        }
    }
    outDigest = writer.ComputeDigest();
    return writer.HasFailed() == false;
}

struct Motion final
{
    const Individual& Animal;
    HabitatPoint Target;
    CanTraverse Query;
    void* ContextOrNull;
    bool IsClear = false;
};

world::FollowWaypointMotion CheckStep(void* contextOrNull, const world::FollowWaypointIntent& intent) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    Motion& motion = *static_cast<Motion*>(contextOrNull);
    motion.IsClear = motion.Query(motion.ContextOrNull, motion.Animal, motion.Target);
    const HabitatPoint start = motion.Animal.PositionMetres;
    return
    {
        .PositionWorld =
            motion.IsClear == true ? intent.Target.PositionWorld : math::Vector3d{start.XMetres, 0, start.ZMetres},
        .IsObstructed = motion.IsClear == false,
    };
}
} // namespace

struct Population::State final
{
    const HabitatPlan& Plan;
    FixedArray<BiomeSeason, MAX_CLIMATE_PROFILE_SEASONS> Seasons;
    RegionalCalendar Calendar;
    FixedArray<PopulationPolicy, MAX_HABITAT_SPECIES> Policies;
    GenerationDigest Fingerprint{};
    FixedArray<Individual, MAX_WILDLIFE_MEMBERS> Members;
    StaticArray<Journey, MAX_WILDLIFE_MEMBERS> Journeys{};
    PopulationTrace Trace{};
    usize Cursor = 0;
    world::EntityRegistry Registry;
    world::ActionWakeIndex Index;
    FixedArray<world::FollowWaypointAction, MAX_WILDLIFE_MEMBERS> Actions;

    explicit State(const HabitatPlan& plan) noexcept : Plan(plan) {}

    void SetClock(uint64 tick) noexcept
    {
        const usize offset = static_cast<usize>((tick / Calendar.SeasonTicks) % Seasons.GetSize());
        Trace =
        {
            .Tick = tick,
            .Season = Seasons[(Calendar.StartSeason + offset) % Seasons.GetSize()],
            .IsDay = tick % Calendar.DayTicks < Calendar.LightTicks,
        };
    }

    void BindRoutes(Journey& inoutJourney) const noexcept
    {
        inoutJourney.Routes.Fill(HABITAT_NO_INDEX);
        for (usize i = 0; i < Plan.GetCorridors().GetSize(); ++i)
        {
            const HabitatCorridor& corridor = Plan.GetCorridors()[i];
            if (corridor.FromSite != inoutJourney.Home)
            {
                continue;
            }
            usize& route = inoutJourney.Routes[static_cast<usize>(corridor.Season)];
            if (route == HABITAT_NO_INDEX || Plan.GetCorridors()[route].Status == HabitatCorridorStatus::Unresolved)
            {
                route = i;
            }
        }
    }

    bool TryBuildRoster() noexcept
    {
        for (usize species = 0; species < Policies.GetSize(); ++species)
        {
            uint32 requested = 0;
            for (const BiomeSeason season : Seasons)
            {
                const uint32 count = Policies[species].Counts[static_cast<usize>(season)];
                if (count > requested)
                {
                    requested = count;
                }
            }
            uint32 rank = 0;
            const uint32 limit = Plan.GetSpecies()[species].PopulationLimit;
            for (const HabitatGroup& group : Plan.GetGroups())
            {
                if (group.Species != species || group.PopulationLimit == 0 || rank >= limit || rank >= requested)
                {
                    continue;
                }
                uint32 remaining = group.PopulationLimit;
                for (usize home = 0; home < Plan.GetSites().GetSize() && remaining != 0; ++home)
                {
                    const HabitatSite& site = Plan.GetSites()[home];
                    if (site.Species != species || site.Group != group.Id ||
                        Plan.GetRules()[site.Rule].Kind != HabitatSiteKind::Refuge || IsUsable(Plan, site) == false)
                    {
                        continue;
                    }
                    for (uint32 ordinal = 0;
                         ordinal < site.Capacity && remaining != 0 && rank < limit && rank < requested;
                         ++ordinal)
                    {
                        const usize slot = Members.GetSize();
                        if (Members.TryAdd(
                        {
                            .Id = {site.Key, ordinal},
                            .Species = species,
                            .PositionMetres = site.PositionMetres,
                        }) == false)
                        {
                            return false;
                        }
                        Journey& journey = Journeys[slot];
                        journey.Home = home;
                        journey.Rank = rank++;
                        --remaining;
                        BindRoutes(journey);
                    }
                }
            }
        }
        return true;
    }

    bool TryBindActions() noexcept
    {
        if (Members.IsEmpty() == true)
        {
            return true;
        }
        if (Registry.TryInitialize(static_cast<uint32>(Members.GetSize())) != world::Status::Success ||
            Index.TryInitialize({ .SlotCount = Members.GetSize(), .CompletedTick = Trace.Tick }) !=
                world::Status::Success)
        {
            return false;
        }
        for (usize i = 0; i < Members.GetSize(); ++i)
        {
            if (Registry.TryCreate(Journeys[i].Agent) != world::Status::Success ||
                Actions.TryAddInPlace(Index, i) == nullptr)
            {
                return false;
            }
        }
        return true;
    }

    // Retain the short segment between an off-grid authored site and its planning sample. An on-grid
    // endpoint already appears in Nodes, so it costs no extra update.
    struct Path final
    {
        const HabitatLattice& Lattice;
        const HabitatRoute& Route;
        HabitatPoint Home;
        HabitatPoint Destination;
        uint32 StepsPerEdge;
        usize FirstNode;
        usize EndNode;

        [[nodiscard]] HabitatPoint GetPoint(usize index) const noexcept
        {
            if (index == 0)
            {
                return Home;
            }
            const usize node = FirstNode + index - 1;
            return node >= EndNode ? Destination : Lattice.GetSamplePosition(Route.Nodes[node]);
        }

        [[nodiscard]] uint64 GetEnd() const noexcept
        {
            return static_cast<uint64>(EndNode - FirstNode + 1) * StepsPerEdge;
        }

        [[nodiscard]] HabitatPoint GetPosition(uint64 step) const noexcept
        {
            const usize index = static_cast<usize>(step / StepsPerEdge);
            const HabitatPoint start = GetPoint(index);
            if (step % StepsPerEdge == 0)
            {
                return start;
            }
            const HabitatPoint end = GetPoint(index + 1);
            const float64 fraction = static_cast<float64>(step % StepsPerEdge) / StepsPerEdge;
            return {start.XMetres + fraction * (end.XMetres - start.XMetres),
                    start.ZMetres + fraction * (end.ZMetres - start.ZMetres)};
        }
    };

    [[nodiscard]] Path GetPath(usize route) const noexcept
    {
        const HabitatCorridor& corridor = Plan.GetCorridors()[route];
        const HabitatPoint home = Plan.GetSites()[corridor.FromSite].PositionMetres;
        const HabitatPoint destination = Plan.GetSites()[corridor.Route.ToSite].PositionMetres;
        const auto isAtNode = [&](HabitatPoint point, usize node) noexcept {
            const HabitatPoint sample = Plan.GetLattice().GetSamplePosition(corridor.Route.Nodes[node]);
            return sample.XMetres == point.XMetres && sample.ZMetres == point.ZMetres;
        };
        const usize count = corridor.Route.Nodes.GetSize();
        const usize first = isAtNode(home, 0) == true ? 1 : 0;
        const usize end = count > first && isAtNode(destination, count - 1) == true ? count - 1 : count;
        return {Plan.GetLattice(),
                corridor.Route,
                home,
                destination,
                Policies[corridor.Species].StepsPerEdge,
                first,
                end};
    }

    [[nodiscard]] bool HasRoom(usize destination) const noexcept
    {
        uint32 occupied = 0;
        for (usize i = 0; i < Members.GetSize(); ++i)
        {
            const Journey& other = Journeys[i];
            if (other.Home == destination ||
                (other.Corridor != HABITAT_NO_INDEX && Plan.GetCorridors()[other.Corridor].Route.ToSite == destination))
            {
                ++occupied;
            }
        }
        return occupied < Plan.GetSites()[destination].Capacity;
    }

    [[nodiscard]] bool IsEligible(usize slot) const noexcept
    {
        const Individual& animal = Members[slot];
        return Journeys[slot].IsRetired == false &&
               Journeys[slot].Rank < Policies[animal.Species].Counts[static_cast<usize>(Trace.Season)];
    }

    bool NeedsUpdate(usize slot) noexcept
    {
        Individual& animal = Members[slot];
        Journey& journey = Journeys[slot];
        if (IsEligible(slot) == false)
        {
            animal.IsPresent = false;
            animal.IsBlocked = false;
            return false;
        }
        const usize route = journey.Routes[static_cast<usize>(Trace.Season)];
        if (animal.IsPresent == false)
        {
            return journey.Step != 0 ||
                   IsHabitatSeasonIncluded(Plan.GetRules()[Plan.GetSites()[journey.Home].Rule].Seasons, Trace.Season);
        }
        if (Policies[animal.Species].IsNocturnal == Trace.IsDay)
        {
            return false;
        }
        if (journey.Step != 0 && journey.Corridor != route)
        {
            journey.NextStep = journey.Step - 1;
            return true;
        }
        if (route == HABITAT_NO_INDEX)
        {
            animal.IsBlocked = false;
            return false;
        }
        const HabitatCorridor& corridor = Plan.GetCorridors()[route];
        if (corridor.Status == HabitatCorridorStatus::Unresolved)
        {
            animal.IsBlocked = true;
            return false;
        }
        const HabitatSite& site = Plan.GetSites()[corridor.Route.ToSite];
        if (IsUsable(Plan, site) == false ||
            IsHabitatSeasonIncluded(Plan.GetRules()[site.Rule].Seasons, Trace.Season) == false ||
            (journey.Step == 0 && HasRoom(corridor.Route.ToSite) == false))
        {
            animal.IsBlocked = true;
            return false;
        }
        journey.NextStep = journey.Step + 1;
        return journey.Step < GetPath(route).GetEnd();
    }

    bool Advance(usize budget, CanTraverse query, void* contextOrNull) noexcept
    {
        if (Members.IsEmpty() == true)
        {
            return true;
        }
        const usize first = Cursor;
        for (usize offset = 0; offset < Members.GetSize(); ++offset)
        {
            const usize slot = (first + offset) % Members.GetSize();
            if (NeedsUpdate(slot) == false)
            {
                continue;
            }
            if (Trace.Updated == budget)
            {
                ++Trace.Deferred;
                continue;
            }
            ++Trace.Updated;
            Cursor = (slot + 1) % Members.GetSize();
            Individual& animal = Members[slot];
            if (animal.IsPresent == false)
            {
                animal.IsPresent = query(contextOrNull, animal, animal.PositionMetres);
                animal.IsBlocked = animal.IsPresent == false;
                continue;
            }
            Journey& journey = Journeys[slot];
            if (journey.Step == 0)
            {
                journey.Corridor = journey.Routes[static_cast<usize>(Trace.Season)];
            }
            journey.Target = GetPath(journey.Corridor).GetPosition(journey.NextStep);
            const world::FollowWaypoint point{journey.Agent, {journey.Target.XMetres, 0, journey.Target.ZMetres}};
            const world::FollowWaypointRoute step
            {
                .Agent = journey.Agent,
                .Route = journey.Agent,
                .Arrival = journey.Agent,
                .Waypoints = {&point, 1},
                .ArrivalDistance = ARRIVAL_METRES,
                .BlockedTickLimit = 1,
            };
            if (Actions[slot].Prepare(Registry, step, Trace.Tick) != world::Status::Success)
            {
                return false;
            }
        }
        BorrowedView<const world::ActionWake> wakes;
        if (Index.Capture(Trace.Tick, wakes) != world::Status::Success)
        {
            return false;
        }
        for (const world::ActionWake& wake : wakes)
        {
            const usize slot = wake.Ticket.Slot;
            Individual& animal = Members[slot];
            Journey& journey = Journeys[slot];
            Motion motion{animal, journey.Target, query, contextOrNull};
            world::FollowWaypointProgress result;
            if (Actions[slot].Dispatch(Registry, wake, CheckStep, &motion) == false ||
                Actions[slot].TakeCompletion(Registry, result) == false ||
                result.Outcome == world::FollowWaypointOutcome::Failed)
            {
                return false;
            }
            animal.IsBlocked = motion.IsClear == false;
            if (motion.IsClear == true && result.Outcome == world::FollowWaypointOutcome::Arrived)
            {
                journey.Step = journey.NextStep;
                animal.PositionMetres = journey.Target;
            }
            if (journey.Step == 0)
            {
                journey.Corridor = HABITAT_NO_INDEX;
            }
        }
        for (Individual& animal : Members)
        {
            animal.IsActive = animal.IsPresent == true && Policies[animal.Species].IsNocturnal != Trace.IsDay;
            Trace.Active += animal.IsActive == true ? 1 : 0;
        }
        return true;
    }
};

Population::Population() noexcept = default;
Population::~Population() noexcept = default;

bool Population::TryStart(const HabitatPlan& plan,
                          RegionalCalendar calendar,
                          BorrowedView<const PopulationPolicy> policies,
                          uint64 completedTick) noexcept
{
    if (policies.GetSize() != plan.GetSpecies().GetSize() || IsValid(calendar, policies) == false)
    {
        return false;
    }
    UniquePtr<State> candidate;
    candidate.Reset(new (std::nothrow) State(plan));
    if (candidate.Get() == nullptr || candidate->Seasons.TryAddRange(calendar.Seasons) == false ||
        candidate->Policies.TryAddRange(policies) == false ||
        TryFingerprint(plan, calendar, policies, candidate->Fingerprint) == false)
    {
        return false;
    }
    calendar.Seasons = candidate->Seasons.AsView();
    candidate->Calendar = calendar;
    candidate->SetClock(completedTick);
    if (candidate->TryBuildRoster() == false || candidate->TryBindActions() == false)
    {
        return false;
    }
    mStateOrNull = Move(candidate);
    return true;
}

bool Population::TryAdvance(PopulationTick input, CanTraverse canTraverseOrNull, void* contextOrNull) noexcept
{
    if (mStateOrNull.Get() == nullptr || canTraverseOrNull == nullptr || input.Tick == 0 ||
        input.Tick - 1 != mStateOrNull->Trace.Tick)
    {
        return false;
    }
    mStateOrNull->SetClock(input.Tick);
    return mStateOrNull->Advance(input.Budget, canTraverseOrNull, contextOrNull);
}

PopulationTrace Population::GetTrace() const noexcept
{
    return mStateOrNull.Get() == nullptr ? PopulationTrace{} : mStateOrNull->Trace;
}

usize Population::GetReservedBytes() const noexcept
{
    return sizeof(Population) +
           (mStateOrNull.Get() == nullptr
                ? 0
                : sizeof(State) + mStateOrNull->Registry.GetReservedBytes() + mStateOrNull->Index.GetReservedBytes());
}

BorrowedView<const Individual> Population::GetMembers() const noexcept
{
    return mStateOrNull.Get() == nullptr ? BorrowedView<const Individual>{} : mStateOrNull->Members.AsView();
}

bool Population::TrySetRetired(IndividualId id, bool isRetired) noexcept
{
    for (usize i = 0; i < GetMembers().GetSize(); ++i)
    {
        Individual& animal = mStateOrNull->Members[i];
        if (animal.Id == id)
        {
            mStateOrNull->Journeys[i].IsRetired = isRetired;
            if (isRetired == true)
            {
                mStateOrNull->Trace.Active -= animal.IsActive == true ? 1 : 0;
                animal.IsPresent = false;
                animal.IsActive = false;
                animal.IsBlocked = false;
            }
            return true;
        }
    }
    return false;
}

bool Population::TryClaimEncounter(IndividualId id) noexcept
{
    if (mStateOrNull.Get() != nullptr)
    {
        for (Individual& animal : mStateOrNull->Members)
        {
            if (animal.Id == id && animal.IsPresent == true && animal.HasEncounter == false)
            {
                animal.HasEncounter = true;
                return true;
            }
        }
    }
    return false;
}

bool Population::TrySave(GenerationByteWriter& outBytes) const noexcept
{
    if (mStateOrNull.Get() == nullptr)
    {
        return false;
    }
    const State& state = *mStateOrNull;
    GenerationByteWriter writer;
    writer.WriteUInt32(CHECKPOINT_VERSION);
    writer.WriteDigest(state.Fingerprint);
    writer.WriteUInt64(state.Trace.Tick);
    writer.WriteUInt32(static_cast<uint32>(state.Cursor));
    writer.WriteUInt32(static_cast<uint32>(state.Trace.Updated));
    writer.WriteUInt32(static_cast<uint32>(state.Trace.Deferred));
    for (usize i = 0; i < state.Members.GetSize(); ++i)
    {
        const Individual& animal = state.Members[i];
        const Journey& journey = state.Journeys[i];
        writer.WriteUInt64(animal.Id.Refuge);
        writer.WriteUInt32(animal.Id.Ordinal);
        writer.WriteUInt64(journey.Step);
        if (journey.Step != 0)
        {
            writer.WriteUInt32(static_cast<uint32>(journey.Corridor));
        }
        writer.WriteUInt8(journey.IsRetired == true ? 1 : 0);
        writer.WriteUInt8(animal.IsPresent == true ? 1 : 0);
        writer.WriteUInt8(animal.IsBlocked == true ? 1 : 0);
        writer.WriteUInt8(animal.HasEncounter == true ? 1 : 0);
    }
    writer.WriteDigest(writer.ComputeDigest());
    if (writer.HasFailed() == true)
    {
        return false;
    }
    outBytes = Move(writer);
    return true;
}

bool Population::TryRestore(BorrowedView<const uint8> bytes) noexcept
{
    GenerationByteReader reader(bytes);
    if (mStateOrNull.Get() == nullptr || reader.ReadUInt32() != CHECKPOINT_VERSION ||
        reader.ReadDigest() != mStateOrNull->Fingerprint)
    {
        return false;
    }
    Population candidate;
    if (candidate.TryStart(mStateOrNull->Plan,
                           mStateOrNull->Calendar,
                           mStateOrNull->Policies.AsView(),
                           reader.ReadUInt64()) == false)
    {
        return false;
    }
    State& state = *candidate.mStateOrNull;
    state.Cursor = reader.ReadUInt32();
    state.Trace.Updated = reader.ReadUInt32();
    state.Trace.Deferred = reader.ReadUInt32();
    if ((state.Cursor != 0 && state.Cursor >= state.Members.GetSize()) ||
        state.Trace.Updated > state.Members.GetSize() ||
        state.Trace.Deferred > state.Members.GetSize() - state.Trace.Updated)
    {
        return false;
    }
    for (usize i = 0; i < state.Members.GetSize(); ++i)
    {
        Individual& animal = state.Members[i];
        Journey& journey = state.Journeys[i];
        if (animal.Id.Refuge != reader.ReadUInt64() || animal.Id.Ordinal != reader.ReadUInt32())
        {
            return false;
        }
        journey.Step = reader.ReadUInt64();
        if (journey.Step != 0)
        {
            const usize route = reader.ReadUInt32();
            if (route >= state.Plan.GetCorridors().GetSize())
            {
                return false;
            }
            const HabitatCorridor& corridor = state.Plan.GetCorridors()[route];
            if (corridor.Status == HabitatCorridorStatus::Unresolved ||
                journey.Routes[static_cast<usize>(corridor.Season)] != route ||
                journey.Step > state.GetPath(route).GetEnd() || state.HasRoom(corridor.Route.ToSite) == false)
            {
                return false;
            }
            journey.Corridor = route;
            animal.PositionMetres = state.GetPath(route).GetPosition(journey.Step);
        }
        const uint8 retired = reader.ReadUInt8();
        const uint8 present = reader.ReadUInt8();
        const uint8 blocked = reader.ReadUInt8();
        const uint8 encounter = reader.ReadUInt8();
        journey.IsRetired = retired == 1;
        if (retired > 1 || present > 1 || blocked > 1 || encounter > 1 ||
            (present == 1 && state.IsEligible(i) == false))
        {
            return false;
        }
        animal.IsPresent = present == 1;
        animal.IsBlocked = blocked == 1;
        animal.HasEncounter = encounter == 1;
        animal.IsActive = animal.IsPresent == true && state.Policies[animal.Species].IsNocturnal != state.Trace.IsDay;
        state.Trace.Active += animal.IsActive == true ? 1 : 0;
    }
    if (reader.GetRemainingSize() != GENERATION_DIGEST_BYTES ||
        reader.ReadDigest() !=
            ComputeGenerationDigest({bytes.GetDataOrNull(), bytes.GetSize() - GENERATION_DIGEST_BYTES}) ||
        reader.IsAtEnd() == false)
    {
        return false;
    }
    mStateOrNull = Move(candidate.mStateOrNull);
    return true;
}
} // namespace ludus::gameplay::wildlife
