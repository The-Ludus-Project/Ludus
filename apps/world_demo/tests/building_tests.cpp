#include "building/building_world.h"
#include "building/courtyard.h"

#include <catch2/catch_test_macros.hpp>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/terrain/terrain_lod.h>

#include <string_view>

namespace
{
using namespace ludus::world_demo::building;
using ludus::foundation::StaticArray;
constexpr StaticArray<std::string_view, ROWS> MASK{{
    "0000000110000000",
    "2222222222222222",
    "2222222222222222",
    "0033330000444444",
    "0033330000444444",
    "3333330000444444",
    "5555555555555566",
    "5555555555555566",
}};

void Accept(BuildingSession& inoutSession, const Courtyard& draft)
{
    REQUIRE(inoutSession.Stage(draft.Input) == GenerationStatus::Success);
    REQUIRE(inoutSession.Publish(inoutSession.GetRevision()) == GenerationStatus::Success);
}

void CheckMask(const BuildingSession& session)
{
    for (uint16 z = 0; z < ROWS; ++z)
    {
        for (uint16 x = 0; x < COLUMNS; ++x)
        {
            const PlanCell* cellOrNull = session.GetPreview().Find({x, z});
            REQUIRE(cellOrNull != nullptr);
            const uint16 expected = static_cast<uint16>(MASK[z][x] - '0');
            CHECK(cellOrNull->Room == expected);
            CHECK(cellOrNull->Page.X == (x < 8 ? -1 : 0));
            CHECK(cellOrNull->Page.Z == 0);
            const Placement* floorOrNull = session.GetActive().FindFloor({x, z});
            if (expected == 0)
            {
                CHECK(floorOrNull == nullptr);
                continue;
            }
            REQUIRE(floorOrNull != nullptr);
            CHECK(floorOrNull->Room == expected);
            CHECK(floorOrNull->Shape.Identity.Slot == z * MAX_BUILDING_AXIS + x);
            CHECK(floorOrNull->Shape.Module == cellOrNull->Module);
        }
    }
}

// Independent two-layer graph over the six room labels, with no terrain, port or cell queries.
bool CanReachExit(uint16 switchRoom, bool canOpen)
{
    constexpr usize STATES = 12;
    constexpr usize OPEN = 6;
    constexpr StaticArray<uint16, OPEN> LINKS{{0b000010, 0b001101, 0b010010, 0b010010, 0b001100, 0}};
    StaticArray<bool, STATES> reached{};
    reached[0] = true;
    for (usize pass = 0; pass < STATES; ++pass)
    {
        for (usize state = 0; state < STATES; ++state)
        {
            if (reached[state] == false)
            {
                continue;
            }
            const usize room = state % OPEN;
            for (usize other = 0; other < OPEN; ++other)
            {
                if (((LINKS[room] >> other) & 1) != 0)
                {
                    reached[state - room + other] = true;
                }
            }
            if (room + 1 == switchRoom && canOpen == true)
            {
                reached[OPEN + room] = true;
            }
            if (state == OPEN + 4)
            {
                reached[OPEN + 5] = true;
            }
        }
    }
    return reached[OPEN + 5];
}

TEST_CASE("Courtyard mask, signed terrain ownership and cooked World survive reversed page evaluation")
{
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    CheckMask(session);
    const GenerationDigest original = ComputeGenerationDigest(session.GetProduct());
    REQUIRE(draft.Prepare(true) == true);
    Accept(session, draft);
    CheckMask(session);
    CHECK(ComputeGenerationDigest(session.GetProduct()) == original);
    CHECK(session.GetPreview().Reused == 4);
    BuildingWorld world;
    REQUIRE(world.TryLoad(session.GetProduct()) == true);
    for (usize i = 1; i < draft.Input.Sketch.GetSize(); ++i)
    {
        world.Interact(world.Player == CONTROL);
        REQUIRE(world.TryMove(draft.Input.Sketch[i]) == true);
    }
    CHECK(world.Player == GOAL);
    world.Player = {4, 2};
    CHECK(world.TryMove({4, 3}) == false);
    world.Player = {8, 0};
    CHECK(world.TryMove({8, 1}) == false);
    REQUIRE(draft.Prepare(false, true) == true);
    CHECK(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Failure == PlanFailure::Terrain);
    REQUIRE(draft.Prepare() == true);
    draft.Input.Tiles = {draft.Tiles.GetData(), 1};
    CHECK(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(ComputeGenerationDigest(session.GetProduct()) == original);
}

TEST_CASE("Clearance evidence, locked entrance and combined budgets gate World publication")
{
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    const uint64 token = session.GetActive().Registry.GetWorld();
    const usize count = session.GetActive().Placements.GetValues().GetSize();
    const usize bytes = session.GetProduct().GetSize();
    REQUIRE(session.Stage(draft.Input) == GenerationStatus::Success);
    const uint64 stale = session.GetRevision();
    draft.Doors[1].HasEvidence = false;
    draft.Input.Obstacles = {&OBSTRUCTION, 1};
    REQUIRE(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Subject == ENTRANCE);
    CHECK(session.GetPreview().Conflict == OBSTRUCTION.Start);
    CHECK(session.GetPreview().Checks[0] == Clearance::Blocked);
    CHECK(session.GetPreview().Checks[1] == Clearance::Pending);
    CHECK(session.Publish(stale) == GenerationStatus::StaleCandidate);
    CHECK(session.Publish(session.GetRevision()) == GenerationStatus::NotReady);
    draft.Input.Obstacles = {};
    CHECK(session.Stage(draft.Input) == GenerationStatus::NotReady);
    draft.Doors[1].HasEvidence = true;
    draft.Rooms[0].Area.Width = 1;
    CHECK(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Subject == ENTRANCE);
    draft.Rooms[0].Area.Width = 2;
    draft.Input.Exclusions = {&OBSTRUCTION, 1};
    CHECK(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Failure == PlanFailure::Occupancy);
    REQUIRE(draft.Prepare() == true);
    draft.Input.SearchBudget = 1;
    CHECK(session.Stage(draft.Input) == GenerationStatus::SearchExhausted);
    REQUIRE(draft.Prepare() == true);
    CHECK(session.Stage(draft.Input, {2 * count - 1, 2 * bytes}) == GenerationStatus::CapacityExceeded);
    CHECK(session.Stage(draft.Input, {2 * count, 2 * bytes - 1}) == GenerationStatus::CapacityExceeded);
    CHECK(session.GetActive().Registry.GetWorld() == token);
    REQUIRE(session.Stage(draft.Input, {2 * count, 2 * bytes}) == GenerationStatus::Success);
    CHECK(session.Publish(stale) == GenerationStatus::StaleCandidate);
    REQUIRE(session.Publish(session.GetRevision()) == GenerationStatus::Success);
    CHECK(session.GetActive().Registry.GetWorld() != token);
    CHECK(session.Publish(session.GetRevision()) == GenerationStatus::NotReady);
}

TEST_CASE("Action reachability agrees with the fixture graph and changed scripts retain the shell")
{
    for (usize order = 0; order < 2; ++order)
    {
        Courtyard draft;
        BuildingSession session;
        REQUIRE(draft.Prepare(order != 0) == true);
        Accept(session, draft);
        BuildingWorld previous;
        REQUIRE(previous.TryLoad(session.GetProduct()) == true);
        const uint64 token = session.GetActive().Registry.GetWorld();
        for (uint32 edit = 0; edit < 3; ++edit)
        {
            const bool isLocked = edit == 0;
            draft.Input.Action.At = isLocked == true ? GOAL : CONTROL;
            draft.Input.Action.Revision = edit + 2;
            draft.Input.Action.CanUnlock = edit != 1;
            const uint16 room = isLocked == true ? EXIT_ROOM : SOUTH;
            const bool isPossible = CanReachExit(room, draft.Input.Action.CanUnlock);
            CHECK((session.Stage(draft.Input) == GenerationStatus::Success) == isPossible);
            if (isPossible == false)
            {
                CHECK(session.GetPreview().Failure == PlanFailure::Action);
                CHECK(session.GetPreview().Subject == SWITCH);
                CHECK(session.GetPreview().Related == room);
                CHECK(session.GetActive().Registry.GetWorld() == token);
                CHECK(session.GetActive().Action.Revision == 1);
                continue;
            }
            REQUIRE(session.Publish(session.GetRevision()) == GenerationStatus::Success);
            CHECK(session.GetActive().Action.Revision == 4);
            REQUIRE(session.GetActive().Placements.GetValues().GetSize() == previous.Placements.GetValues().GetSize());
            for (usize i = 0; i < previous.Placements.GetValues().GetSize(); ++i)
            {
                CHECK(session.GetActive().Placements.GetValues()[i] == previous.Placements.GetValues()[i]);
            }
        }
    }
}

TEST_CASE("Entrance lock admits variation, rejects infeasible sketches and preserves the accepted draft")
{
    Courtyard draft;
    BuildingSession first;
    BuildingSession second;
    REQUIRE(draft.Prepare() == true);
    Accept(first, draft);
    draft.Input.Seed = 23;
    Accept(second, draft);
    REQUIRE(*first.GetActive().FindFloor(START) == *second.GetActive().FindFloor(START));
    usize changed = 0;
    for (usize i = 0; i < first.GetPreview().Cells.GetSize(); ++i)
    {
        const PlanCell& a = first.GetPreview().Cells[i];
        const PlanCell& b = second.GetPreview().Cells[i];
        CHECK(a.IsReserved == b.IsReserved);
        if (a.Module != b.Module)
        {
            ++changed;
        }
    }
    CHECK(changed > 0);
    const StaticArray<PlanPoint, 3> broken{{START, {8, 1}, GOAL}};
    draft.Input.Sketch = broken;
    CHECK(second.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(second.GetPreview().Failure == PlanFailure::Route);
    CHECK(second.GetPreview().Conflict == OBSTRUCTION.Start);
    CHECK(second.GetActive().FindFloor(GOAL) != nullptr);
}

TEST_CASE("Facades cover both intended spans, select stable upper slots and invalidate only changed branches")
{
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    const StaticArray<uint16, 8> ids{{0, 1, 32, 33, 64, 65, 96, 97}};
    const StaticArray<uint16, 4> starts{{0, 3, 9, 12}};
    REQUIRE(session.GetPreview().Slots.GetSize() == ids.GetSize());
    for (usize i = 0; i < ids.GetSize(); ++i)
    {
        const FacadeSlot& slot = session.GetPreview().Slots[i];
        CHECK(slot.Identity.Slot == ids[i]);
        CHECK(slot.Start.X == starts[i % 4]);
        CHECK(slot.Width == (i % 2 == 0 ? 3 : 4));
        CHECK(slot.Sill == (i == 5 || i == 6 ? SILL : 0));
        CHECK(slot.Floor == i / 4);
    }
    const GenerationDigest initial = ComputeGenerationDigest(session.GetProduct());
    draft.Input.Facade.SharedWindow = 60;
    REQUIRE(session.Stage(draft.Input) == GenerationStatus::Success);
    CHECK(session.GetPreview().Reused == 2);
    for (usize i = 0; i < ids.GetSize(); ++i)
    {
        CHECK(session.GetPreview().Slots[i].Identity.Slot == ids[i]);
        CHECK(session.GetPreview().Slots[i].Module == (i < 4 ? 60 : WINDOW));
    }
    session.Discard();
    CHECK(ComputeGenerationDigest(session.GetProduct()) == initial);
    for (usize edit = 0; edit < 4; ++edit)
    {
        if (edit == 1)
        {
            draft.Input.Facade.UpperBays = 1U << 20U;
        }
        if (edit == 2)
        {
            draft.Input.Context = {&NEIGHBOR, 1};
        }
        if (edit == 3)
        {
            draft.Input.Facade.RightWidth = 4;
        }
        Accept(session, draft);
        BuildingSession clean;
        Accept(clean, draft);
        CHECK(ComputeGenerationDigest(session.GetProduct()) == ComputeGenerationDigest(clean.GetProduct()));
        if (edit >= 1)
        {
            for (const FacadeSlot& slot : session.GetPreview().Slots)
            {
                CHECK(slot.Sill == 0);
            }
        }
        if (edit >= 2)
        {
            CHECK(session.GetPreview().Slots[0].Module == WALL);
            CHECK(session.GetPreview().Slots[1].Module == SCREEN);
            CHECK(session.GetPreview().Slots[2].Module == 60);
            CHECK(session.GetPreview().Reused == 2);
        }
        REQUIRE(session.GetActive().FindFloor(START) != nullptr);
    }
    draft.Input.Facade.RightWidth = 8;
    CHECK(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Failure == PlanFailure::Facade);
}
} // namespace

namespace
{
TEST_CASE("A reachable goal cannot excuse a missing direct link or a forbidden shortcut")
{
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    const GenerationDigest admitted = ComputeGenerationDigest(session.GetProduct());
    draft.Doors[1] = DOORS.GetLast();
    draft.Input.Doors = {draft.Doors.GetData(), DOOR_COUNT - 1};
    REQUIRE(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Failure == PlanFailure::Adjacency);
    CHECK(session.GetPreview().Subject == HALL);
    CHECK(session.GetPreview().Related == WEST);
    draft.Input.Relations = {};
    CHECK(session.Stage(draft.Input) == GenerationStatus::Success);
    draft.Doors = DOORS;
    REQUIRE(draft.Prepare() == true);
    draft.AddShortcut();
    REQUIRE(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
    CHECK(session.GetPreview().Failure == PlanFailure::Adjacency);
    CHECK(session.GetPreview().Subject == HALL);
    CHECK(session.GetPreview().Related == SOUTH);
    CHECK(ComputeGenerationDigest(session.GetProduct()) == admitted);
}

TEST_CASE("Retiling the same sketch across distinct X and Z boundaries preserves the cooked walk")
{
    constexpr uint32 EDGE = 4;
    constexpr uint32 AXIS = EDGE + 1;
    constexpr usize SAMPLES = static_cast<usize>(AXIS) * AXIS;
    constexpr usize PAGES = ROWS * COLUMNS / (EDGE * EDGE);
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    const GenerationDigest admitted = ComputeGenerationDigest(session.GetProduct());
    StaticArray<terrain::TerrainTile, PAGES> tiles;
    constexpr StaticArray<ludus::foundation::float32, SAMPLES> FLAT{};
    for (usize order = 0; order < 2; ++order)
    {
        for (usize i = 0; i < PAGES; ++i)
        {
            const usize page = order == 0 ? i : PAGES - i - 1;
            const terrain::TerrainTileDescription description
            {
                .Revision = 1,
                .Address = {static_cast<ludus::foundation::int64>(page % 4) - 2,
                            static_cast<ludus::foundation::int64>(page / 4)},
                .CellsPerSide = EDGE,
            };
            REQUIRE(terrain::TryCookTerrainTile(description, {AXIS, AXIS}, FLAT, 0, 0, tiles[i]) ==
                    terrain::TerrainTileStatus::Success);
        }
        draft.Input.Context = {};
        draft.Input.Tiles = tiles;
        Accept(session, draft);
        CHECK(ComputeGenerationDigest(session.GetProduct()) == admitted);
        CHECK(session.GetPreview().Find(START)->Page.X == -1);
        CHECK(session.GetPreview().Find({10, 4})->Page.Z == 1);
        CHECK(session.GetPreview().Find(GOAL)->Page.X == 1);

        // The projection covers columns 0..4 across the -2/-1 seam. Shortening it
        // to 0..2 clears the second bay while leaving the two right branches intact.
        constexpr PlanArea REDUCED{{0, 1}, 3, 1};
        for (const PlanArea lot : {NEIGHBOR, REDUCED})
        {
            draft.Input.Context = {&lot, 1};
            Accept(session, draft);
            BuildingSession clean;
            Accept(clean, draft);
            CHECK(ComputeGenerationDigest(session.GetProduct()) == ComputeGenerationDigest(clean.GetProduct()));
            CHECK(session.GetPreview().Reused == (order == 0 ? 2 : 4));
            constexpr StaticArray<uint16, 8> EXPECTED_SLOTS{{0, 1, 32, 33, 64, 65, 96, 97}};
            REQUIRE(session.GetPreview().Slots.GetSize() == EXPECTED_SLOTS.GetSize());
            for (usize index = 0; index < EXPECTED_SLOTS.GetSize(); ++index)
            {
                const FacadeSlot& slot = session.GetPreview().Slots[index];
                const uint16 expected =
                    slot.Start.X == 0 ? WALL : (slot.Start.X == 3 && lot.Width == 5 ? SCREEN : WINDOW);
                CHECK(slot.Module == expected);
                CHECK(slot.Identity.Slot == EXPECTED_SLOTS[index]);
            }
        }
        draft.Input.Context = {};
    }
}

// Learn directed opening types from a miniature example. No pairwise permission
// requires that a route actually uses that pair.
struct Neighbor final
{
    uint16 From;
    uint16 To;
    bool IsEast;
    bool operator==(const Neighbor&) const noexcept = default;
};

Neighbor ReadPair(const PlanDoor& door)
{
    return {static_cast<uint16>(MASK[door.From.Z][door.From.X] - '0'),
            static_cast<uint16>(MASK[door.To.Z][door.To.X] - '0'),
            door.From.X < door.To.X};
}

TEST_CASE("A locally admissible learned catalog can still strand the switch")
{
    constexpr StaticArray<Neighbor, DOOR_COUNT> MANUAL{
        {{1, 2, false}, {2, 3, false}, {2, 4, false}, {3, 5, false}, {4, 5, false}, {5, 6, true}}};
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    const GenerationDigest admitted = ComputeGenerationDigest(session.GetProduct());
    for (usize cut = 0; cut < 2; ++cut)
    {
        ludus::foundation::FixedArray<Neighbor, DOOR_COUNT> learned;
        for (const PlanDoor& example : DOORS)
        {
            const Neighbor pair = ReadPair(example);
            if (cut != 0 && pair.To == SOUTH)
            {
                continue;
            }
            REQUIRE(learned.TryAdd(pair) == true);
        }
        ludus::foundation::FixedArray<PlanDoor, DOOR_COUNT> openings;
        for (usize i = 0; i < DOOR_COUNT; ++i)
        {
            const Neighbor pair = ReadPair(draft.Doors[i]);
            REQUIRE(pair == MANUAL[i]);
            for (const Neighbor& rule : learned)
            {
                if (rule == pair)
                {
                    REQUIRE(openings.TryAdd(draft.Doors[i]) == true);
                    break;
                }
            }
        }
        draft.ApplyExample(cut == 0);
        REQUIRE(draft.Input.Doors.GetSize() == openings.GetSize());
        for (usize i = 0; i < openings.GetSize(); ++i)
        {
            CHECK(draft.Input.Doors[i].Id == openings[i].Id);
        }
        for (usize repeat = 0; repeat < 2; ++repeat)
        {
            if (cut == 0)
            {
                Accept(session, draft);
                CHECK(ComputeGenerationDigest(session.GetProduct()) == admitted);
            }
            else
            {
                REQUIRE(session.Stage(draft.Input) == GenerationStatus::ConstraintFailed);
                CHECK(session.GetPreview().Failure == PlanFailure::Action);
                CHECK(session.GetPreview().Subject == SWITCH);
                CHECK(session.GetPreview().Related == SOUTH);
                CHECK(ComputeGenerationDigest(session.GetProduct()) == admitted);
            }
        }
    }
}

// The east wing must join the upper and lower corridors. Its local north and south
// ports are at column zero. Enumerate translations on the small authored lattice.
struct Search final
{
    uint32 Origins = 0;
    usize Probes = 0;
    uint64 Nanoseconds = 0;
};

Search FindWing(uint16 north, uint16 south, bool shouldIntersect)
{
    namespace time = ludus::foundation::time;
    const time::Timestamp start = time::Now();
    constexpr uint16 WING_WIDTH = 6;
    constexpr uint16 MAX_X = COLUMNS - WING_WIDTH;
    Search result;
    const uint32 legal = (1U << north) & (1U << south);
    for (uint16 x = 0; x <= MAX_X; ++x)
    {
        if (shouldIntersect == true && ((legal >> x) & 1U) == 0)
        {
            continue;
        }
        ++result.Probes;
        if (x != north || x != south)
        {
            continue;
        }
        bool isFree = true;
        for (uint16 z = 3; z <= 5; ++z)
        {
            for (uint16 column = x; column < x + WING_WIDTH; ++column)
            {
                if (MASK[z][column] != '4')
                {
                    isFree = false;
                }
            }
        }
        if (isFree == true)
        {
            result.Origins |= 1U << x;
        }
    }
    result.Nanoseconds = time::Now().Nanoseconds - start.Nanoseconds;
    return result;
}

TEST_CASE("The courtyard loop closes only on the one unobstructed pair of authored ports")
{
    for (uint16 offset = 0; offset < 2; ++offset)
    {
        const uint16 port = static_cast<uint16>(10 - offset);
        const Search exhaustive = FindWing(port, port, false);
        const Search intersected = FindWing(port, port, true);
        CAPTURE(exhaustive.Probes, intersected.Probes, exhaustive.Nanoseconds, intersected.Nanoseconds);
        CHECK(exhaustive.Origins == (offset == 0 ? 1U << 10U : 0));
        CHECK(intersected.Origins == exhaustive.Origins);
        CHECK(intersected.Probes < exhaustive.Probes);
        for (usize order = 0; order < 2; ++order)
        {
            Courtyard draft;
            BuildingSession session;
            REQUIRE(draft.Prepare(order != 0) == true);
            Accept(session, draft);
            if (offset != 0)
            {
                draft.MoveLoopPorts();
            }
            CHECK((session.Stage(draft.Input) == GenerationStatus::Success) == (intersected.Origins != 0));
            if (offset != 0)
            {
                CHECK(session.GetPreview().Failure == PlanFailure::Door);
                CHECK(session.GetPreview().Checks[2] == Clearance::Blocked);
                CHECK(session.GetPreview().Checks[4] == Clearance::Blocked);
                CHECK(session.GetActive().FindFloor(GOAL) != nullptr);
            }
        }
    }
}
} // namespace

namespace
{
TEST_CASE("Mixed terrain grid cuts retain every seam vertex supporting the courtyard")
{
    namespace graphics = ludus::graphics::terrain;
    using ludus::foundation::float32;
    constexpr uint32 AXIS = TILE_EDGE + 1;
    constexpr usize SAMPLES = static_cast<usize>(AXIS) * AXIS;
    constexpr usize LIMIT = static_cast<usize>(TILE_EDGE) * TILE_EDGE * 6;
    constexpr StaticArray<uint32, 2> STRIDES{{2, 4}};
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    for (const uint32 west : STRIDES)
    {
        for (const uint32 east : STRIDES)
        {
            for (const terrain::TerrainTile& page : draft.Tiles)
            {
                const bool isWest = page.GetDescription().Address.X < 0;
                StaticArray<ludus::foundation::math::Vector3, SAMPLES> positions{};
                for (uint32 z = 0; z < AXIS; ++z)
                {
                    for (uint32 x = 0; x < AXIS; ++x)
                    {
                        const float32 offset = isWest == true ? -static_cast<float32>(TILE_EDGE) : 0;
                        positions[z * AXIS + x] = {offset + static_cast<float32>(x), 0, static_cast<float32>(z)};
                    }
                }
                ludus::foundation::Array<uint32> indices;
                ludus::foundation::float64 error = 0;
                REQUIRE(graphics::TryAppendTerrainGridCut(positions,
                                                          TILE_EDGE,
                                                          graphics::TerrainGridDiagonal::MinimumToMaximum,
                                                          isWest == true ? west : east,
                                                          indices,
                                                          LIMIT,
                                                          error) == graphics::TerrainRenderStatus::Success);
                StaticArray<bool, AXIS> found{};
                for (const uint32 vertex : indices)
                {
                    REQUIRE(vertex < SAMPLES);
                    if (positions[vertex].X == 0)
                    {
                        found[vertex / AXIS] = true;
                    }
                }
                for (const bool hasVertex : found)
                {
                    REQUIRE(hasVertex == true);
                }
            }
            REQUIRE(session.GetActive().FindFloor({7, 1}) != nullptr);
            REQUIRE(session.GetActive().FindFloor({8, 1}) != nullptr);
        }
    }
}

TEST_CASE("Truncated and damaged products preserve the last loaded registry")
{
    Courtyard draft;
    BuildingSession session;
    REQUIRE(draft.Prepare() == true);
    Accept(session, draft);
    BuildingWorld world;
    REQUIRE(world.TryLoad(session.GetProduct()) == true);
    const uint64 token = world.Registry.GetWorld();
    ludus::foundation::Array<uint8> bytes;
    REQUIRE(bytes.TryAddRange(session.GetProduct()) == true);
    CHECK(world.TryLoad({bytes.GetData(), bytes.GetSize() - 1}) == false);
    bytes.GetLast() ^= 1;
    CHECK(world.TryLoad(bytes.AsView()) == false);
    CHECK(world.Registry.GetWorld() == token);
    CHECK(world.TryMove({7, 1}) == true);
}
} // namespace
