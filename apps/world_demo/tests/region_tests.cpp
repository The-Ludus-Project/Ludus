#include "region/crossing.h"
#include "region/region_world.h"
#include "region_oracle.h"

#include <catch2/catch_test_macros.hpp>
#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace
{
using namespace ludus::world_demo::region;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;

using Order = StaticArray<usize, TILE_COUNT>;
constexpr StaticArray<Order, 2> ORDERS{{{{0, 1}}, {{1, 0}}}};
constexpr uint16 STREET_END = 25;

/// Run every unit that can run now.
RegionProgress Drain(RegionPlanner& inoutPlanner)
{
    constexpr usize MAX_UNITS = 32;
    for (usize i = 0; i < MAX_UNITS; ++i)
    {
        const RegionProgress progress = inoutPlanner.Step();
        if (progress != RegionProgress::Working)
        {
            return progress;
        }
    }
    FAIL("the planner exceeded its bounded number of units");
    return RegionProgress::Failed;
}

/// Plan with the tiles arriving in an order, all work available for one tile being done before the next arrives.
RegionProgress Stream(RegionPlanner& inoutPlanner, const Crossing& draft, const Order& order)
{
    REQUIRE(inoutPlanner.TryBegin(draft.Input) == GenerationStatus::Success);
    for (const usize tile : order)
    {
        REQUIRE(inoutPlanner.TryArrive(draft.Tiles[tile]) == GenerationStatus::Success);
        if (Drain(inoutPlanner) == RegionProgress::Failed)
        {
            break;
        }
    }
    return inoutPlanner.GetProgress();
}

void Accept(RegionPlanner& inoutPlanner, const Crossing& draft, const Order& order = ORDERS[0])
{
    REQUIRE(Stream(inoutPlanner, draft, order) == RegionProgress::Ready);
    REQUIRE(inoutPlanner.TryPublish(inoutPlanner.GetRevision()) == GenerationStatus::Success);
}

bool AreBytesEqual(BorrowedView<const uint8> left, BorrowedView<const uint8> right)
{
    if (left.GetSize() != right.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

bool HaveEqualProducts(const RegionPlan& left, const RegionPlan& right)
{
    bool isEqual = left.Products.GetSize() == right.Products.GetSize();
    for (usize i = 0; i < left.Products.GetSize() && isEqual == true; ++i)
    {
        isEqual = AreBytesEqual(left.Products[i], right.Products[i]);
    }
    return isEqual;
}

RegionPlan PlanSerial(const Crossing& draft, GenerationStatus expected = GenerationStatus::Success)
{
    RegionPlan plan;
    REQUIRE(TryPlanRegionSerial(draft.Input, draft.Tiles, plan) == expected);
    return plan;
}

/// Pointers to every published parcel, whichever tile owns it.
Array<const RegionLot*> CollectLots(const RegionPlan& plan)
{
    Array<const RegionLot*> lots;
    for (const RegionTile& tile : plan.Tiles)
    {
        for (const RegionLot& lot : tile.Lots)
        {
            REQUIRE(lots.TryAdd(&lot) == true);
        }
    }
    return lots;
}

const RegionLot* FindLot(const RegionPlan& plan, uint16 slot)
{
    for (const RegionTile& tile : plan.Tiles)
    {
        for (const RegionLot& lot : tile.Lots)
        {
            if (lot.Identity.Slot == slot)
            {
                return &lot;
            }
        }
    }
    return nullptr;
}

/// Cost of the published road measured from its cells, or zero when it breaks a rule.
uint32 MeasureRoute(const RegionPlan& plan, const oracle::Grid& grid)
{
    uint32 cost = 0;
    PlanPoint previous = START;
    bool isLegal = plan.Tiles[0].Route.GetFirst() == START && plan.Tiles[1].Route.GetLast() == GOAL;
    bool hasWestStop = false;
    bool hasEastStop = false;
    for (const RegionTile& tile : plan.Tiles)
    {
        for (const PlanPoint point : tile.Route)
        {
            const uint32 distance = static_cast<uint32>((point.X - previous.X) * (point.X - previous.X) +
                                                        (point.Z - previous.Z) * (point.Z - previous.Z));
            isLegal = isLegal == true && grid.IsClosed[oracle::Grid::GetIndex(point.X, point.Z)] == false &&
                      distance <= 1 && point.X / TILE_EDGE == tile.Tile;
            cost += distance == 0 ? 0 : oracle::GetStepCost(previous.X, previous.Z, point.X, point.Z);
            hasWestStop = hasWestStop == true || point == WEST_STOP;
            hasEastStop = hasEastStop == true || point == EAST_STOP;
            previous = point;
        }
    }
    return isLegal == true && hasWestStop == true && hasEastStop == true ? cost : 0;
}

void WalkRoute(RegionWorld& inoutWorld, const RegionTile& tile)
{
    for (const PlanPoint point : tile.Route)
    {
        if (point == START)
        {
            continue;
        }
        REQUIRE(inoutWorld.TryMove(point) == true);
    }
}

/// Every placement of one World exists in the other.
bool HaveEqualPlacements(const RegionWorld& left, const RegionWorld& right)
{
    if (left.GetPlacements().GetSize() != right.GetPlacements().GetSize())
    {
        return false;
    }
    for (const Placement& placement : left.GetPlacements())
    {
        bool isFound = false;
        for (const Placement& candidate : right.GetPlacements())
        {
            isFound = isFound == true || candidate == placement;
        }
        if (isFound == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("A streamed region equals the serial baseline and the enumerated oracle")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    const RegionPlan serial = PlanSerial(draft);
    const oracle::Grid grid = oracle::MakeGrid(draft.Input.Obstacles);
    const oracle::Choice choice = oracle::Enumerate(grid);
    CHECK(choice.Interface == NEAR_CROSSING);
    CHECK(serial.RouteCost == choice.Cost);
    CHECK(MeasureRoute(serial, grid) == choice.Cost);
    CHECK(serial.Tiles[0].ExitInterface == choice.Interface);
    CHECK(serial.Tiles[1].EntryInterface == choice.Interface);
    for (const Order& order : ORDERS)
    {
        MemoryGenerationCacheStore cache(CACHE_LIMITS);
        RegionPlanner planner(cache);
        REQUIRE(Stream(planner, draft, order) == RegionProgress::Ready);
        CHECK(planner.GetPreview().RouteCost == serial.RouteCost);
        CHECK(HaveEqualProducts(planner.GetPreview(), serial) == true);
        CHECK(planner.GetPreview().Work.Reused == 0);
        CHECK(planner.GetPreview().Work.PeakUnitStates < serial.Work.PeakUnitStates);
    }
}

TEST_CASE("Authoring order does not change a region")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    const RegionPlan expected = PlanSerial(draft);
    const RegionInterface first = draft.Interfaces[0];
    draft.Interfaces[0] = draft.Interfaces[1];
    draft.Interfaces[1] = first;
    const PlanPoint from = draft.Input.Street.From;
    draft.Input.Street.From = draft.Input.Street.To;
    draft.Input.Street.To = from;
    RegionPlan plan;
    const StaticArray<RegionStop, TILE_COUNT> stops{{{EAST_JUNCTION, EAST_STOP}, {WEST_JUNCTION, WEST_STOP}}};
    draft.Input.Stops = stops;
    REQUIRE(TryPlanRegionSerial(draft.Input, draft.Tiles, plan) == GenerationStatus::Success);
    CHECK(HaveEqualProducts(plan, expected) == true);
}

TEST_CASE("A local road edit keeps everything outside its segment")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    draft.LockNearCrossing();
    MemoryGenerationCacheStore cache(CACHE_LIMITS);
    RegionPlanner planner(cache);
    Accept(planner, draft);
    RegionPlan before = PlanSerial(draft);
    CHECK(HaveEqualProducts(planner.GetAccepted(), before) == true);

    draft.CloseWestSegment();
    const RegionPlan after = PlanSerial(draft);
    const oracle::Grid grid = oracle::MakeGrid(draft.Input.Obstacles);
    CHECK(MeasureRoute(after, grid) == after.RouteCost);
    CHECK(after.RouteCost == oracle::Add(oracle::MeasureWest(grid, NEAR_ROW), oracle::MeasureEast(grid, NEAR_ROW)));
    CHECK(AreBytesEqual(before.Products[0], after.Products[0]) == false);
    CHECK(AreBytesEqual(before.Products[1], after.Products[1]) == true);
    // The changed segment joins the start to the western junction. The road after the junction is the same.
    const Array<PlanPoint>& oldRoute = before.Tiles[0].Route;
    const Array<PlanPoint>& newRoute = after.Tiles[0].Route;
    usize shared = 0;
    while (shared < oldRoute.GetSize() && shared < newRoute.GetSize() &&
           oldRoute[oldRoute.GetSize() - 1 - shared] == newRoute[newRoute.GetSize() - 1 - shared])
    {
        ++shared;
    }
    usize junction = 0;
    while (oldRoute[junction] != WEST_STOP)
    {
        ++junction;
    }
    CHECK(shared >= oldRoute.GetSize() - junction);
    CHECK(shared < oldRoute.GetSize());
    for (const RegionLot* const lot : CollectLots(before))
    {
        const RegionLot* const otherOrNull = FindLot(after, lot->Identity.Slot);
        REQUIRE(otherOrNull != nullptr);
        CHECK(otherOrNull->Identity == lot->Identity);
        CHECK(otherOrNull->Assignment == lot->Assignment);
    }

    for (const Order& order : ORDERS)
    {
        REQUIRE(Stream(planner, draft, order) == RegionProgress::Ready);
        CHECK(HaveEqualProducts(planner.GetPreview(), after) == true);
        CHECK(HaveEqualProducts(planner.GetAccepted(), before) == true);
    }
    // The first replay ran the west again and reused the east. The second ran nothing.
    CHECK(planner.GetPreview().Work.Executed == 0);
    REQUIRE(planner.TryPublish(planner.GetRevision()) == GenerationStatus::Success);

    draft.SeverWestJunction();
    for (const Order& order : ORDERS)
    {
        REQUIRE(Stream(planner, draft, order) == RegionProgress::Failed);
        const RegionPlan& preview = planner.GetPreview();
        CHECK(preview.Status == GenerationStatus::ConstraintFailed);
        CHECK(preview.Failure == RegionFailure::Corridor);
        CHECK(preview.Location == 0);
        CHECK(preview.Subject == WEST_JUNCTION);
        CHECK(preview.Conflict == WEST_STOP);
        CHECK(planner.TryPublish(planner.GetRevision()) == GenerationStatus::NotReady);
        CHECK(HaveEqualProducts(planner.GetAccepted(), after) == true);
    }
    CHECK(PlanSerial(draft, GenerationStatus::ConstraintFailed).Failure == RegionFailure::Corridor);
}

TEST_CASE("A streamed World matches the serial region in either residency order")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    const RegionPlan plan = PlanSerial(draft);
    const Manifest manifest = MakeManifest(plan);
    StaticArray<RegionWorld, ORDERS.GetSize()> worlds;
    for (usize i = 0; i < ORDERS.GetSize(); ++i)
    {
        RegionWorld& world = worlds[i];
        REQUIRE(world.TryOpen(manifest, START) == true);
        REQUIRE(world.TryLoadTile(plan.Products[ORDERS[i][0]]) == true);
        CHECK(world.TryLoadTile(plan.Products[ORDERS[i][0]]) == false);
        CHECK(world.IsLoaded(static_cast<uint16>(ORDERS[i][1])) == false);
        if (ORDERS[i][0] == 0)
        {
            // The neighbor is absent: the road ends at the crossing.
            WalkRoute(world, plan.Tiles[0]);
            CHECK(world.TryMove(plan.Tiles[1].Route.GetFirst()) == false);
            CHECK(world.GetPlayer() == plan.Tiles[0].Route.GetLast());
        }
        REQUIRE(world.TryLoadTile(plan.Products[ORDERS[i][1]]) == true);
        if (ORDERS[i][0] != 0)
        {
            WalkRoute(world, plan.Tiles[0]);
        }
        WalkRoute(world, plan.Tiles[1]);
        CHECK(world.GetPlayer() == GOAL);
        const Placement* const cornerOrNull = world.FindLot(CORNER_LOT);
        REQUIRE(cornerOrNull != nullptr);
        CHECK(cornerOrNull->Assignment == LANDMARK);
        CHECK(cornerOrNull->Style == LANDMARK_STYLE);
        const Placement* const frontOrNull = world.FindRoad({cornerOrNull->At.X, STREET_ROW});
        REQUIRE(frontOrNull != nullptr);
        CHECK(frontOrNull->IsStreet == true);
    }
    CHECK(HaveEqualPlacements(worlds[0], worlds[1]) == true);
    worlds[0].UnloadTile(0);
    CHECK(worlds[0].IsLoaded(0) == false);
    CHECK(worlds[0].FindRoad(START) == nullptr);
    CHECK(worlds[0].FindLot(CORNER_LOT) != nullptr);
    REQUIRE(worlds[0].TryLoadTile(plan.Products[0]) == true);
    CHECK(HaveEqualPlacements(worlds[0], worlds[1]) == true);

    // A tile of another revision is refused, so two loaded tiles always agree on their crossing.
    draft.CloseNearCrossingFromEast();
    const RegionPlan other = PlanSerial(draft);
    worlds[0].UnloadTile(1);
    CHECK(worlds[0].TryLoadTile(other.Products[1]) == false);
    CHECK(worlds[0].IsLoaded(1) == false);
}

TEST_CASE("Neighbors agree on the only crossing that suits both")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    draft.CloseNearCrossingFromEast();
    const oracle::Grid grid = oracle::MakeGrid(draft.Input.Obstacles);
    const oracle::Choice choice = oracle::Enumerate(grid);
    REQUIRE(choice.Interface == FAR_CROSSING);
    // A cook that commits the west first prefers the near crossing and must withdraw it.
    CHECK(oracle::MeasureWest(grid, NEAR_ROW) < oracle::MeasureWest(grid, FAR_ROW));
    CHECK(choice.WestFirstRetries == 1);
    const RegionPlan serial = PlanSerial(draft);
    CHECK(serial.RouteCost == choice.Cost);
    CHECK(MeasureRoute(serial, grid) == choice.Cost);
    for (const Order& order : ORDERS)
    {
        MemoryGenerationCacheStore cache(CACHE_LIMITS);
        RegionPlanner planner(cache);
        REQUIRE(Stream(planner, draft, order) == RegionProgress::Ready);
        const RegionPlan& preview = planner.GetPreview();
        CHECK(HaveEqualProducts(preview, serial) == true);
        CHECK(preview.Tiles[0].ExitInterface == FAR_CROSSING);
        CHECK(preview.Work.RejectedInterfaces == 1);
        // Two surveys, the agreement, the lots, the assignments and three stages per tile. No tile ran twice.
        constexpr uint32 STAGES = 11;
        CHECK(preview.Work.Executed == STAGES);
    }
}

TEST_CASE("Each step runs one unit when the cache stores nothing")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    MemoryGenerationCacheStore cache(GenerationCacheLimits{0, 0});
    RegionPlanner planner(cache);
    REQUIRE(planner.TryBegin(draft.Input) == GenerationStatus::Success);
    for (const terrain::TerrainTile& tile : draft.Tiles)
    {
        REQUIRE(planner.TryArrive(tile) == GenerationStatus::Success);
    }
    // Only the refinement of a tile has more than one stage: its ports, route and product.
    constexpr usize SINGLE_STAGE_STEPS = 5;
    constexpr usize TILE_STAGES = 3;
    usize steps = 0;
    while (planner.GetProgress() == RegionProgress::Working)
    {
        const usize before = planner.GetTrace().GetRecords().GetSize();
        (void)planner.Step();
        const usize stages = planner.GetTrace().GetRecords().GetSize() - before;
        CHECK(stages == (steps < SINGLE_STAGE_STEPS ? 1 : TILE_STAGES));
        ++steps;
    }
    REQUIRE(planner.GetProgress() == RegionProgress::Ready);
    CHECK(cache.GetEntryCount() == 0);
    CHECK(steps == SINGLE_STAGE_STEPS + TILE_COUNT);
    CHECK(planner.GetPreview().Work.Executed == SINGLE_STAGE_STEPS + TILE_COUNT * TILE_STAGES);
    CHECK(planner.GetPreview().Work.Reused == 0);
    CHECK(HaveEqualProducts(planner.GetPreview(), PlanSerial(draft)) == true);
}

TEST_CASE("A boundary without a common crossing is named and keeps the accepted region")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    MemoryGenerationCacheStore cache(CACHE_LIMITS);
    RegionPlanner planner(cache);
    Accept(planner, draft);
    const RegionPlan accepted = PlanSerial(draft);
    draft.CloseNearCrossingFromEast();
    draft.CloseFarCrossingFromWest();
    CHECK(oracle::Enumerate(oracle::MakeGrid(draft.Input.Obstacles)).Interface == 0);
    CHECK(PlanSerial(draft, GenerationStatus::ConstraintFailed).Failure == RegionFailure::Corridor);
    for (const Order& order : ORDERS)
    {
        REQUIRE(Stream(planner, draft, order) == RegionProgress::Failed);
        const RegionPlan& preview = planner.GetPreview();
        CHECK(preview.Failure == RegionFailure::Boundary);
        CHECK(preview.Location == 0);
        CHECK(preview.WestInterfaces[0] == NEAR_CROSSING);
        CHECK(preview.WestInterfaces[1] == 0);
        CHECK(preview.EastInterfaces[0] == FAR_CROSSING);
        CHECK(preview.EastInterfaces[1] == 0);
        CHECK(preview.Tiles.IsEmpty() == true);
        CHECK(HaveEqualProducts(planner.GetAccepted(), accepted) == true);
    }
}

TEST_CASE("Random obstacles give the enumerated road in every arrival order")
{
    constexpr usize TRIALS = 150;
    constexpr uint32 MULTIPLIER = 1664525;
    constexpr uint32 INCREMENT = 1013904223;
    constexpr uint32 SHIFT = 16;
    constexpr uint32 FREE_ROWS = TILE_EDGE - STREET_ROW - 1;
    constexpr uint32 LONGEST = 5;
    uint32 state = REGION;
    const auto draw = [&](uint32 count) {
        state = state * MULTIPLIER + INCREMENT;
        return static_cast<uint16>((state >> SHIFT) % count);
    };
    usize feasible = 0;
    usize retries = 0;
    usize costlier = 0;
    for (usize trial = 0; trial < TRIALS; ++trial)
    {
        Crossing draft;
        REQUIRE(draft.Prepare() == true);
        for (usize i = 0; i < Crossing::MAX_OBSTACLES; ++i)
        {
            const PlanPoint at{draw(COLUMNS), static_cast<uint16>(STREET_ROW + 1 + draw(FREE_ROWS))};
            const bool isWide = draw(2) == 0;
            const uint16 limit = static_cast<uint16>(isWide == true ? COLUMNS - at.X : TILE_EDGE - at.Z);
            const uint16 length = static_cast<uint16>(1 + draw(limit < LONGEST ? limit : LONGEST));
            draft.Close({at, isWide == true ? length : uint16{1}, isWide == true ? uint16{1} : length});
        }
        const oracle::Grid grid = oracle::MakeGrid(draft.Input.Obstacles);
        const oracle::Choice choice = oracle::Enumerate(grid);
        const bool isFeasible = choice.Interface != 0;
        const RegionPlan serial =
            PlanSerial(draft, isFeasible == true ? GenerationStatus::Success : GenerationStatus::ConstraintFailed);
        for (const Order& order : ORDERS)
        {
            MemoryGenerationCacheStore cache(CACHE_LIMITS);
            RegionPlanner planner(cache);
            const RegionProgress progress = Stream(planner, draft, order);
            REQUIRE((progress == RegionProgress::Ready) == isFeasible);
            REQUIRE(HaveEqualProducts(planner.GetPreview(), serial) == true);
        }
        retries += choice.WestFirstRetries;
        if (isFeasible == true)
        {
            ++feasible;
            costlier += choice.IsWestFirstCheapest == true ? 0 : 1;
            REQUIRE(serial.RouteCost == choice.Cost);
            REQUIRE(serial.Tiles[0].ExitInterface == choice.Interface);
            REQUIRE(MeasureRoute(serial, grid) == choice.Cost);
        }
    }
    CAPTURE(feasible, retries, costlier);
    CHECK(feasible > TRIALS / 4);
    CHECK(feasible < TRIALS);
    CHECK(retries > 0);
}

TEST_CASE("Generated lots cover the block and reach the street")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    const RegionPlan plan = PlanSerial(draft);
    const Array<const RegionLot*> lots = CollectLots(plan);
    constexpr usize PARCELS = 6;
    REQUIRE(lots.GetSize() == PARCELS);
    CHECK(oracle::IsPartition(lots, FRONTAGE, STREET_END) == true);
    usize interiors = 0;
    for (const RegionLot* const lot : lots)
    {
        interiors += lot->Use == RegionLotUse::Interior ? 1 : 0;
        CHECK((lot->Street == STREET) == (lot->Use == RegionLotUse::Buildable));
    }
    CHECK(interiors == 1);
    // One lot spans the tile boundary. The western tile publishes all of it.
    constexpr uint16 SPANNING = 6 * MAX_BUILDING_AXIS + 14;
    const RegionLot* const spanningOrNull = FindLot(plan, SPANNING);
    REQUIRE(spanningOrNull != nullptr);
    CHECK(spanningOrNull->Cells.GetLast().X >= TILE_EDGE);

    SECTION("An authored partition with the same cells publishes the same bytes")
    {
        draft.SplitByHand(false);
        const RegionPlan sketch = PlanSerial(draft, GenerationStatus::ConstraintFailed);
        CHECK(sketch.Failure == RegionFailure::Overlap);
        CHECK(sketch.Conflict == PlanPoint{18, 2});
        draft.SplitByHand(true);
        CHECK(HaveEqualProducts(PlanSerial(draft), plan) == true);
    }
    SECTION("An authored partition must cover the block")
    {
        draft.SplitByHand(true);
        draft.Input.ManualLots = {draft.ManualLots.GetData() + 1, draft.Input.ManualLots.GetSize() - 1};
        const RegionPlan sketch = PlanSerial(draft, GenerationStatus::ConstraintFailed);
        CHECK(sketch.Failure == RegionFailure::Coverage);
        CHECK(sketch.Conflict == PlanPoint{6, 2});
    }
    SECTION("A lot cannot hide a landlocked part behind another part's frontage")
    {
        draft.SplitByHand(true);
        // Give the arm to the first lot, which it does not touch.
        RegionManualLot& arm = draft.ManualLots[draft.Input.ManualLots.GetSize() - 1];
        arm.Lot = draft.ManualLots[0].Lot;
        const RegionPlan sketch = PlanSerial(draft, GenerationStatus::ConstraintFailed);
        CHECK(sketch.Failure == RegionFailure::Frontage);
        CHECK(sketch.Subject == STREET);
        CHECK(sketch.Conflict == PlanPoint{10, 0});
        CHECK(sketch.Frontage == 0);
    }
    SECTION("A shorter street leaves a landlocked parcel")
    {
        MemoryGenerationCacheStore cache(CACHE_LIMITS);
        RegionPlanner planner(cache);
        Accept(planner, draft);
        draft.ShortenStreet();
        for (const Order& order : ORDERS)
        {
            REQUIRE(Stream(planner, draft, order) == RegionProgress::Failed);
            const RegionPlan& preview = planner.GetPreview();
            constexpr uint16 LANDLOCKED = 2 * MAX_BUILDING_AXIS + 24;
            CHECK(preview.Failure == RegionFailure::Frontage);
            CHECK(preview.Subject == STREET);
            CHECK(preview.Related == LANDLOCKED);
            CHECK(preview.Frontage == 0);
            CHECK(preview.Conflict == PlanPoint{24, 2});
            CHECK(HaveEqualProducts(planner.GetAccepted(), plan) == true);
        }
        // The partition drawn for the longer street fails on the same edge.
        draft.SplitByHand(true);
        CHECK(PlanSerial(draft, GenerationStatus::ConstraintFailed).Failure == RegionFailure::Frontage);
        // Admitting those columns as an interior is the author's repair.
        const StaticArray<PlanArea, 2> widerInteriors{{{{10, 0}, 4, 2}, {{24, 2}, 2, 5}}};
        draft.Input.ManualLots = {};
        draft.Input.Interiors = widerInteriors;
        CHECK(PlanSerial(draft).Failure == RegionFailure::None);
    }
}

TEST_CASE("Every admissible frontage gives a verified partition")
{
    constexpr uint16 WIDEST = 20;
    for (uint16 frontage = 1; frontage <= WIDEST; ++frontage)
    {
        Crossing draft;
        REQUIRE(draft.Prepare() == true);
        draft.Input.Rule.MinimumFrontage = frontage;
        draft.Input.Assignments = {};
        const RegionPlan plan = PlanSerial(draft);
        CAPTURE(frontage);
        CHECK(oracle::IsPartition(CollectLots(plan), frontage, STREET_END) == true);
    }
}

TEST_CASE("A landmark follows its anchor when parcels are renamed")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    MemoryGenerationCacheStore cache(CACHE_LIMITS);
    RegionPlanner planner(cache);
    Accept(planner, draft);
    const RegionPlan before = PlanSerial(draft);
    REQUIRE(FindLot(before, CORNER_LOT) != nullptr);
    CHECK(FindLot(before, CORNER_LOT)->Style == LANDMARK_STYLE);

    SECTION("The selector finds the renamed lot in both arrival orders")
    {
        draft.Input.Rule.MinimumFrontage = WIDE_FRONTAGE;
        const RegionPlan after = PlanSerial(draft);
        CHECK(FindLot(after, CORNER_LOT) == nullptr);
        for (const Order& order : ORDERS)
        {
            REQUIRE(Stream(planner, draft, order) == RegionProgress::Ready);
            CHECK(HaveEqualProducts(planner.GetPreview(), after) == true);
            REQUIRE(planner.GetPreview().Resolutions.GetSize() == 1);
            const RegionResolution& resolution = planner.GetPreview().Resolutions[0];
            CHECK(resolution.Lot == WIDE_CORNER_LOT);
            CHECK(resolution.Candidates == 1);
            CHECK(resolution.Comparisons == 5);
        }
        REQUIRE(planner.TryPublish(planner.GetRevision()) == GenerationStatus::Success);
        RegionWorld world;
        REQUIRE(world.TryOpen(MakeManifest(planner.GetAccepted()), START) == true);
        REQUIRE(world.TryLoadTile(planner.GetAccepted().Products[1]) == true);
        REQUIRE(world.FindLot(WIDE_CORNER_LOT) != nullptr);
        CHECK(world.FindLot(WIDE_CORNER_LOT)->Assignment == LANDMARK);
    }
    SECTION("An explicit lot equals the selector until its lot is gone")
    {
        draft.BindLot(CORNER_LOT);
        CHECK(HaveEqualProducts(PlanSerial(draft), before) == true);
        draft.Input.Rule.MinimumFrontage = WIDE_FRONTAGE;
        REQUIRE(Stream(planner, draft, ORDERS[1]) == RegionProgress::Failed);
        CHECK(planner.GetPreview().Failure == RegionFailure::AnchorMissing);
        CHECK(planner.GetPreview().Subject == LANDMARK_ANCHOR);
        CHECK(planner.GetPreview().Related == LANDMARK);
        CHECK(HaveEqualProducts(planner.GetAccepted(), before) == true);
    }
    SECTION("Two equal candidates are reported, not chosen by distance")
    {
        draft.Input.Rule.MinimumFrontage = 2;
        draft.Assignment.MinimumFrontage = 1;
        for (const Order& order : ORDERS)
        {
            REQUIRE(Stream(planner, draft, order) == RegionProgress::Failed);
            CHECK(planner.GetPreview().Failure == RegionFailure::AnchorAmbiguous);
            CHECK(planner.GetPreview().Subject == LANDMARK_ANCHOR);
            REQUIRE(planner.GetPreview().Resolutions.GetSize() == 1);
            CHECK(planner.GetPreview().Resolutions[0].Candidates == 2);
            CHECK(planner.GetPreview().Resolutions[0].Lot != planner.GetPreview().Resolutions[0].Other);
            CHECK(HaveEqualProducts(planner.GetAccepted(), before) == true);
        }
    }
    SECTION("No candidate is reported instead of the nearest lot")
    {
        draft.Input.Rule.MinimumFrontage = 2;
        REQUIRE(Stream(planner, draft, ORDERS[0]) == RegionProgress::Failed);
        CHECK(planner.GetPreview().Failure == RegionFailure::AnchorMissing);
        CHECK(planner.GetPreview().Resolutions[0].Candidates == 0);
        CHECK(HaveEqualProducts(planner.GetAccepted(), before) == true);
    }
    SECTION("Two landmarks cannot take one lot")
    {
        StaticArray<RegionAssignment, 2> assignments{{draft.Assignment, draft.Assignment}};
        ++assignments[1].Id;
        draft.Input.Assignments = assignments;
        const RegionPlan plan = PlanSerial(draft, GenerationStatus::ConstraintFailed);
        CHECK(plan.Failure == RegionFailure::AnchorContested);
        CHECK(plan.Related == LANDMARK + 1);
    }
}

TEST_CASE("A planner waits for absent ground without changing the accepted region")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    MemoryGenerationCacheStore cache(CACHE_LIMITS);
    RegionPlanner planner(cache);
    CHECK(planner.Step() == RegionProgress::Idle);
    CHECK(planner.TryArrive(draft.Tiles[0]) == GenerationStatus::NotReady);
    REQUIRE(planner.TryBegin(draft.Input) == GenerationStatus::Success);
    CHECK(planner.Step() == RegionProgress::Waiting);
    REQUIRE(planner.TryArrive(draft.Tiles[1]) == GenerationStatus::Success);
    CHECK(planner.TryArrive(draft.Tiles[1]) == GenerationStatus::InvalidInput);
    CHECK(planner.GetProgress() == RegionProgress::Working);
    CHECK(planner.Step() == RegionProgress::Waiting);
    CHECK(planner.GetPreview().Work.Executed == 1);
    CHECK(planner.TryPublish(planner.GetRevision()) == GenerationStatus::NotReady);
    REQUIRE(planner.TryArrive(draft.Tiles[0]) == GenerationStatus::Success);
    REQUIRE(Drain(planner) == RegionProgress::Ready);
    const uint64 inspected = planner.GetRevision();
    REQUIRE(planner.TryBegin(draft.Input) == GenerationStatus::Success);
    CHECK(planner.TryPublish(inspected) == GenerationStatus::StaleCandidate);
    CHECK(planner.GetAccepted().Tiles.IsEmpty() == true);
    planner.Discard();
    CHECK(planner.GetProgress() == RegionProgress::Idle);
}

TEST_CASE("Ground that does not belong to the region is refused")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    MemoryGenerationCacheStore cache(CACHE_LIMITS);
    RegionPlanner planner(cache);
    constexpr usize SAMPLES = static_cast<usize>(TILE_EDGE + 1) * (TILE_EDGE + 1);
    StaticArray<ludus::foundation::float32, SAMPLES> heights{};
    constexpr terrain::TerrainFieldGrid GRID{ .Columns = TILE_EDGE + 1, .Rows = TILE_EDGE + 1 };
    terrain::TerrainTileDescription description = draft.Tiles[1].GetDescription();
    terrain::TerrainTile tile;

    SECTION("Another revision")
    {
        ++description.Revision;
        REQUIRE(terrain::TryCookTerrainTile(description, GRID, heights, 0, 0, tile) ==
                terrain::TerrainTileStatus::Success);
    }
    SECTION("Another height on the shared edge")
    {
        heights[0] = 1;
        REQUIRE(terrain::TryCookTerrainTile(description, GRID, heights, 0, 0, tile) ==
                terrain::TerrainTileStatus::Success);
    }
    for (usize first = 0; first < 2; ++first)
    {
        REQUIRE(planner.TryBegin(draft.Input) == GenerationStatus::Success);
        const StaticArray<const terrain::TerrainTile*, 2> tiles{
            {first == 0 ? &draft.Tiles[0] : &tile, first == 0 ? &tile : &draft.Tiles[0]}};
        const GenerationStatus status = planner.TryArrive(*tiles[0]);
        const GenerationStatus last = status == GenerationStatus::Success ? planner.TryArrive(*tiles[1]) : status;
        CHECK(last == GenerationStatus::ConstraintFailed);
        CHECK(planner.GetProgress() == RegionProgress::Failed);
        CHECK(planner.GetPreview().Failure == RegionFailure::Terrain);
        CHECK(planner.GetPreview().Location == 1);
    }
}

TEST_CASE("Malformed inputs and exhausted budgets are explicit")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    RegionPlan plan;
    const auto check = [&](GenerationStatus expected) {
        CHECK(TryPlanRegionSerial(draft.Input, draft.Tiles, plan) == expected);
        MemoryGenerationCacheStore cache(CACHE_LIMITS);
        RegionPlanner planner(cache);
        CHECK(planner.TryBegin(draft.Input) == expected);
        CHECK(planner.GetProgress() == RegionProgress::Failed);
    };
    SECTION("Duplicate crossing")
    {
        draft.Interfaces[1].Id = draft.Interfaces[0].Id;
        check(GenerationStatus::InvalidInput);
    }
    SECTION("Two locked crossings")
    {
        draft.Interfaces[0].IsLocked = true;
        draft.Interfaces[1].IsLocked = true;
        check(GenerationStatus::InvalidInput);
    }
    SECTION("No crossing")
    {
        draft.Input.Interfaces = {};
        check(GenerationStatus::InvalidInput);
    }
    SECTION("Too many tiles")
    {
        draft.Input.TileCount = MAX_REGION_TILES + 1;
        check(GenerationStatus::CapacityExceeded);
    }
    SECTION("Anchor off the street")
    {
        const RegionAnchor anchor{LANDMARK_ANCHOR, GOAL};
        draft.Input.Anchors = {&anchor, 1};
        check(GenerationStatus::InvalidInput);
    }
    SECTION("An obstacle on the street")
    {
        draft.Close({WEST_STOP});
        check(GenerationStatus::InvalidInput);
    }
    SECTION("Search budget")
    {
        constexpr uint32 SMALL_BUDGET = 40;
        draft.Input.SearchBudget = SMALL_BUDGET;
        CHECK(TryPlanRegionSerial(draft.Input, draft.Tiles, plan) == GenerationStatus::SearchExhausted);
        CHECK(plan.Work.SettledStates == SMALL_BUDGET * TILE_COUNT);
        MemoryGenerationCacheStore cache(CACHE_LIMITS);
        RegionPlanner planner(cache);
        CHECK(Stream(planner, draft, ORDERS[0]) == RegionProgress::Failed);
        CHECK(planner.GetPreview().Status == GenerationStatus::SearchExhausted);
    }
}

TEST_CASE("Damaged tiles and manifests are refused")
{
    Crossing draft;
    REQUIRE(draft.Prepare() == true);
    RegionPlan plan = PlanSerial(draft);
    Array<uint8> manifestBytes;
    REQUIRE(TryWriteManifest(MakeManifest(plan), manifestBytes) == true);
    Array<uint8>& tileBytes = plan.Products[0];
    constexpr usize STRIDE = 7;
    for (usize i = 0; i < tileBytes.GetSize(); i += STRIDE)
    {
        tileBytes[i] = static_cast<uint8>(tileBytes[i] ^ 1U);
        RegionTile tile;
        CHECK(TryDecodeRegionTile(tileBytes, tile) == false);
        tileBytes[i] = static_cast<uint8>(tileBytes[i] ^ 1U);
        CHECK(TryDecodeRegionTile({tileBytes.GetData(), i}, tile) == false);
    }
    for (usize i = 0; i < manifestBytes.GetSize(); i += STRIDE)
    {
        manifestBytes[i] = static_cast<uint8>(manifestBytes[i] ^ 1U);
        Manifest manifest;
        CHECK(TryReadManifest(manifestBytes, manifest) == false);
        manifestBytes[i] = static_cast<uint8>(manifestBytes[i] ^ 1U);
    }
}
