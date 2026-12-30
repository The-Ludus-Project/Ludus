#include <ludus/content/procedural/architecture/region_plan.h>

#include "internal/region_lots.h"
#include "internal/region_recipe.h"
#include "internal/region_route.h"

namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;

constexpr uint32 SURVEY_OPERATOR = 0x52475356;      // RGSV
constexpr uint32 AGREEMENT_OPERATOR = 0x52474147;   // RGAG
constexpr uint32 PORTS_OPERATOR = 0x52475054;       // RGPT
constexpr uint32 ROUTE_OPERATOR = 0x52475254;       // RGRT
constexpr uint32 LOTS_OPERATOR = 0x52474C54;        // RGLT
constexpr uint32 ASSIGNMENTS_OPERATOR = 0x52474153; // RGAS
constexpr uint32 COOK_OPERATOR = 0x5247434B;        // RGCK
constexpr uint32 REGION_PLAN_VERSION = 1;
constexpr uint32 REGION_PRODUCT_SCHEMA = 1;

constexpr uint32 AGREEMENT_SCOPE = 1;
constexpr uint32 LOTS_SCOPE = 2;
constexpr uint32 ASSIGNMENTS_SCOPE = 3;
constexpr uint32 FIRST_SURVEY_SCOPE = 16;
constexpr uint32 FIRST_TILE_SCOPE = 32;

constexpr uint32 ONLY_STAGE = 1;
constexpr uint32 PORTS_STAGE = 1;
constexpr uint32 ROUTE_STAGE = 2;
constexpr uint32 COOK_STAGE = 3;

/// Units before the first tile: the agreement, the lots and the assignments.
constexpr usize SHARED_UNITS = 3;
/// A plan evaluates each stage once: a survey, ports, a route and a product per tile, and the shared units.
constexpr usize TRACE_RECORDS = 4 * MAX_REGION_TILES + SHARED_UNITS;

// Copy the agreement's outcome into a plan.
[[nodiscard]] bool ReadAgreement(BorrowedView<const uint8> product,
                                 const internal::RegionBoundaryIds& interfaces,
                                 uint16 edge,
                                 RegionPlan& inoutPlan) noexcept
{
    internal::RegionAgreement agreement;
    if (internal::TryReadRegionAgreement(product, agreement) == false)
    {
        return false;
    }
    inoutPlan.RouteCost = agreement.Cost;
    inoutPlan.Work.RejectedInterfaces = agreement.Rejected;
    inoutPlan.Failure = agreement.Failure;
    if (agreement.Failure == RegionFailure::None)
    {
        return true;
    }
    inoutPlan.Location = agreement.Location;
    if (agreement.Failure == RegionFailure::Corridor)
    {
        inoutPlan.Subject = agreement.StopId;
        inoutPlan.Conflict = {static_cast<uint16>(agreement.Location * edge + agreement.Conflict.X),
                              agreement.Conflict.Z};
        return true;
    }
    const RegionInterfaceIds& ids = interfaces[agreement.Location];
    usize west = 0;
    usize east = 0;
    for (usize i = 0; i < MAX_REGION_INTERFACES; ++i)
    {
        if (((agreement.West >> i) & 1U) != 0)
        {
            inoutPlan.WestInterfaces[west++] = ids[i];
        }
        if (((agreement.East >> i) & 1U) != 0)
        {
            inoutPlan.EastInterfaces[east++] = ids[i];
        }
    }
    return true;
}

[[nodiscard]] bool ReadLots(BorrowedView<const uint8> product, uint32 region, RegionPlan& inoutPlan) noexcept
{
    if (internal::TryReadRegionLots(product, inoutPlan) == false)
    {
        return false;
    }
    for (RegionLot& lot : inoutPlan.Lots)
    {
        lot.Identity.Region = region;
    }
    return true;
}

[[nodiscard]] bool KeepTile(BorrowedView<const uint8> product, RegionPlan& inoutPlan) noexcept
{
    RegionTile tile;
    return TryDecodeRegionTile(product, tile) == true && inoutPlan.Tiles.TryAdd(foundation::Move(tile)) == true &&
           inoutPlan.Products.TryAddInPlace() != nullptr && inoutPlan.Products.GetLast().TryAddRange(product) == true;
}

// Cut the road over the whole strip into the ports and route products of one tile. Advances the state cursor.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the tile, then the cursors it advances.
[[nodiscard]] GenerationStatus CutRoute(BorrowedView<const internal::RouteTile> tiles,
                                        usize tile,
                                        BorrowedView<const internal::RouteState> states,
                                        usize& inoutState,
                                        uint8& inoutPort,
                                        GenerationByteWriter& outPorts,
                                        GenerationByteWriter& outRoute) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const usize first = inoutState;
    while (inoutState < states.GetSize() && states[inoutState].Tile == tile)
    {
        ++inoutState;
    }
    if (first == inoutState)
    {
        return GenerationStatus::InvalidInput;
    }
    uint8 exit = 0;
    while (exit < tiles[tile].ExitCount && tiles[tile].Exits[exit] != states[inoutState - 1].At)
    {
        ++exit;
    }
    outPorts.WriteUInt8(inoutPort);
    outPorts.WriteUInt8(exit);
    inoutPort = exit;
    outRoute.WriteUInt16(static_cast<uint16>(inoutState - first));
    for (usize i = first; i < inoutState; ++i)
    {
        outRoute.WriteUInt16(states[i].At.X);
        outRoute.WriteUInt16(states[i].At.Z);
    }
    outRoute.WriteUInt32(0);
    return outPorts.HasFailed() == true || outRoute.HasFailed() == true ? GenerationStatus::OutOfMemory
                                                                        : GenerationStatus::Success;
}

[[nodiscard]] GenerationStatus JoinGround(const RegionInput& input,
                                          BorrowedView<const terrain::TerrainTile> tiles,
                                          Array<Array<uint8>>& inoutParameters,
                                          RegionPlan& inoutPlan) noexcept
{
    if (tiles.IsValid() == false || tiles.GetSize() != input.TileCount)
    {
        return GenerationStatus::InvalidInput;
    }
    StaticArray<terrain::TerrainTileDescription, MAX_REGION_TILES> descriptions{};
    for (usize i = 0; i < input.TileCount; ++i)
    {
        const terrain::TerrainTileDescription expected = internal::GetExpectedTile(input, i);
        const terrain::TerrainTile* tileOrNull = nullptr;
        for (const terrain::TerrainTile& candidate : tiles)
        {
            const terrain::TerrainTileAddress address = candidate.GetDescription().Address;
            if (candidate.IsEmpty() == false && address.X == expected.Address.X && address.Z == expected.Address.Z)
            {
                tileOrNull = &candidate;
            }
        }
        if (tileOrNull == nullptr)
        {
            return GenerationStatus::InvalidInput;
        }
        descriptions[i] = tileOrNull->GetDescription();
        if (internal::IsExpectedTile(expected, descriptions[i]) == false)
        {
            inoutPlan.Failure = RegionFailure::Terrain;
            inoutPlan.Location = static_cast<uint16>(i);
            return GenerationStatus::ConstraintFailed;
        }
        if (internal::TryAppendRegionGround(*tileOrNull, inoutParameters[internal::GetRoadParameters(i)]) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        uint16 row = 0;
        if (i != 0 && internal::AreRegionGroundsJoined(descriptions[i - 1],
                                                       inoutParameters[internal::GetRoadParameters(i - 1)],
                                                       descriptions[i],
                                                       inoutParameters[internal::GetRoadParameters(i)],
                                                       row) == false)
        {
            inoutPlan.Failure = RegionFailure::Terrain;
            inoutPlan.Location = static_cast<uint16>(i);
            inoutPlan.Conflict = {static_cast<uint16>(i * input.CellsPerSide), row};
            return GenerationStatus::ConstraintFailed;
        }
    }
    return GenerationStatus::Success;
}

[[nodiscard]] GenerationStatus
SolveSerial(const RegionInput& input, BorrowedView<const terrain::TerrainTile> tiles, RegionPlan& inoutPlan) noexcept
{
    Array<Array<uint8>> parameters;
    internal::RegionBoundaryIds interfaces;
    GenerationStatus status = internal::TryEncodeRegion(input, parameters, interfaces);
    if (status == GenerationStatus::Success)
    {
        status = JoinGround(input, tiles, parameters, inoutPlan);
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const usize count = input.TileCount;
    Array<internal::RouteTile> strip;
    if (strip.TryResize(count) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < count; ++i)
    {
        status = internal::TryReadRouteTile(parameters[internal::GetRoadParameters(i)], strip[i]);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
    }
    const uint64 budget = uint64{input.SearchBudget} * count;
    constexpr uint32 MAXIMUM = ~uint32{0};
    internal::RouteField field;
    status = field.TrySolve(strip,
                            strip[count - 1].Exits[0],
                            budget > MAXIMUM ? MAXIMUM : static_cast<uint32>(budget),
                            inoutPlan.Work.SettledStates);
    inoutPlan.Work.PeakUnitStates = inoutPlan.Work.SettledStates;
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const internal::RouteState start = field.Enter(0, strip[0].Entries[0]);
    if (field.GetKey(start) == internal::REGION_KEY_UNREACHABLE)
    {
        inoutPlan.Failure = RegionFailure::Corridor;
        return GenerationStatus::ConstraintFailed;
    }
    inoutPlan.RouteCost = static_cast<uint32>(field.GetKey(start) >> internal::REGION_KEY_SHIFT);
    Array<internal::RouteState> states;
    if (field.TryWalk(start, states) == false)
    {
        return GenerationStatus::OutOfMemory;
    }

    GenerationByteWriter lots;
    status = internal::SplitRegionBlock(parameters[internal::GetLotParameters(count)], lots);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (ReadLots(lots.GetBytes(), input.Region, inoutPlan) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (inoutPlan.Failure != RegionFailure::None)
    {
        return GenerationStatus::ConstraintFailed;
    }
    GenerationByteWriter assignments;
    status = internal::ResolveRegionAssignments(parameters[internal::GetAssignmentParameters(count)],
                                                lots.GetBytes(),
                                                assignments);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (internal::TryReadRegionResolutions(assignments.GetBytes(), inoutPlan) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (inoutPlan.Failure != RegionFailure::None)
    {
        return GenerationStatus::ConstraintFailed;
    }

    usize state = 0;
    uint8 port = 0;
    for (usize i = 0; i < count; ++i)
    {
        GenerationByteWriter ports;
        GenerationByteWriter route;
        GenerationByteWriter product;
        status = CutRoute(strip, i, states, state, port, ports, route);
        if (status == GenerationStatus::Success)
        {
            constexpr usize INPUTS = 4;
            const StaticArray<BorrowedView<const uint8>, INPUTS> inputs{
                {ports.GetBytes(), route.GetBytes(), lots.GetBytes(), assignments.GetBytes()}};
            status = internal::CookRegionTile(parameters[internal::GetCookParameters(count, i)],
                                              {inputs.GetData(), INPUTS},
                                              product);
        }
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (KeepTile(product.GetBytes(), inoutPlan) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    return GenerationStatus::Success;
}
} // namespace

GenerationStatus TryPlanRegionSerial(const RegionInput& input,
                                     BorrowedView<const terrain::TerrainTile> tiles,
                                     RegionPlan& outPlan) noexcept
{
    outPlan = {};
    outPlan.Status = SolveSerial(input, tiles, outPlan);
    return outPlan.Status;
}

GenerationStatus RegionPlanner::StageKernel::TryExecute(const GenerationStage& stage,
                                                        GenerationInputProducts inputs,
                                                        GenerationByteWriter& outProduct) noexcept
{
    switch (stage.Operator)
    {
        case SURVEY_OPERATOR:
            return internal::SurveyRegionTile(stage.Parameters, outProduct);
        case AGREEMENT_OPERATOR:
            return internal::AgreeOnRegionInterfaces(inputs, outProduct);
        case PORTS_OPERATOR:
            return internal::SelectRegionPorts(stage.Parameters, inputs[0], outProduct);
        case ROUTE_OPERATOR:
            return internal::RouteRegionTile(stage.Parameters, inputs[0], outProduct);
        case LOTS_OPERATOR:
            return internal::SplitRegionBlock(stage.Parameters, outProduct);
        case ASSIGNMENTS_OPERATOR:
            return internal::ResolveRegionAssignments(stage.Parameters, inputs[0], outProduct);
        case COOK_OPERATOR:
            return internal::CookRegionTile(stage.Parameters, inputs, outProduct);
        default:
            return GenerationStatus::InvalidInput;
    }
}

bool RegionPlanner::StageKernel::IsValidProduct(const GenerationStage& stage,
                                                GenerationInputProducts inputs,
                                                BorrowedView<const uint8> product) noexcept
{
    RegionPlan plan;
    RegionTile tile;
    internal::RegionAgreement agreement;
    constexpr usize PORT_BYTES = 2;
    switch (stage.Operator)
    {
        case SURVEY_OPERATOR:
            return internal::IsRegionSurveyValid(stage.Parameters, product);
        case AGREEMENT_OPERATOR:
            return internal::TryReadRegionAgreement(product, agreement) == true &&
                   agreement.TileCount == inputs.GetSize();
        case PORTS_OPERATOR:
            return product.GetSize() == PORT_BYTES;
        case ROUTE_OPERATOR:
            return internal::IsRegionRouteValid(stage.Parameters, inputs[0], product);
        case LOTS_OPERATOR:
            return internal::TryReadRegionLots(product, plan);
        case ASSIGNMENTS_OPERATOR:
            return internal::TryReadRegionResolutions(product, plan);
        case COOK_OPERATOR:
            return TryDecodeRegionTile(product, tile);
        default:
            return false;
    }
}

RegionPlanner::RegionPlanner(GenerationCacheStore& inoutCache) noexcept
    : mCoordinator(inoutCache), mTrace(TRACE_RECORDS)
{
}

GenerationStatus RegionPlanner::TryBegin(const RegionInput& input) noexcept
{
    Discard();
    GenerationStatus status = internal::TryEncodeRegion(input, mParameters, mInterfaces);
    if (status == GenerationStatus::Success && mGrounds.TryResize(input.TileCount) == false)
    {
        status = GenerationStatus::OutOfMemory;
    }
    if (status != GenerationStatus::Success)
    {
        mGrounds.Clear();
        mPreview.Status = status;
        return status;
    }
    for (usize i = 0; i < mGrounds.GetSize(); ++i)
    {
        mGrounds[i].Description = internal::GetExpectedTile(input, i);
    }
    mRegion = input.Region;
    return status;
}

GenerationStatus RegionPlanner::TryArrive(const terrain::TerrainTile& tile) noexcept
{
    const RegionProgress progress = GetProgress();
    if (progress != RegionProgress::Working && progress != RegionProgress::Waiting)
    {
        return GenerationStatus::NotReady;
    }
    const terrain::TerrainTileDescription description = tile.GetDescription();
    usize index = 0;
    while (index < mGrounds.GetSize() && (mGrounds[index].Description.Address.X != description.Address.X ||
                                          mGrounds[index].Description.Address.Z != description.Address.Z))
    {
        ++index;
    }
    if (tile.IsEmpty() == true || index == mGrounds.GetSize() || mGrounds[index].HasArrived == true)
    {
        return GenerationStatus::InvalidInput;
    }
    Ground& ground = mGrounds[index];
    const auto reject = [&](usize location, PlanPoint conflict) noexcept {
        mPreview.Failure = RegionFailure::Terrain;
        mPreview.Location = static_cast<uint16>(location);
        mPreview.Conflict = conflict;
        (void)fail(GenerationStatus::ConstraintFailed);
        return GenerationStatus::ConstraintFailed;
    };
    if (internal::IsExpectedTile(ground.Description, description) == false)
    {
        return reject(index, {});
    }
    if (internal::TryAppendRegionGround(tile, mParameters[internal::GetRoadParameters(index)]) == false)
    {
        (void)fail(GenerationStatus::OutOfMemory);
        return GenerationStatus::OutOfMemory;
    }
    ground.Description = description;
    ground.HasArrived = true;
    for (usize east = index == 0 ? 1 : index; east <= index + 1 && east < mGrounds.GetSize(); ++east)
    {
        uint16 row = 0;
        if (mGrounds[east - 1].HasArrived == true && mGrounds[east].HasArrived == true &&
            internal::AreRegionGroundsJoined(mGrounds[east - 1].Description,
                                             mParameters[internal::GetRoadParameters(east - 1)],
                                             mGrounds[east].Description,
                                             mParameters[internal::GetRoadParameters(east)],
                                             row) == false)
        {
            return reject(east, {static_cast<uint16>(east * description.CellsPerSide), row});
        }
    }
    return GenerationStatus::Success;
}

RegionProgress RegionPlanner::Step() noexcept
{
    const RegionProgress progress = GetProgress();
    if (progress != RegionProgress::Working)
    {
        return progress;
    }
    for (usize i = 0; i < mGrounds.GetSize(); ++i)
    {
        if (mGrounds[i].HasArrived == true && mGrounds[i].IsSurveyed == false)
        {
            const GenerationStatus status = trySurvey(i);
            return status == GenerationStatus::Success ? GetProgress() : fail(status);
        }
    }
    GenerationStatus status = mHasPlan == true ? GenerationStatus::Success : tryBuildPlan();
    if (status == GenerationStatus::Success)
    {
        status = tryRunUnit();
    }
    return status == GenerationStatus::Success ? GetProgress() : fail(status);
}

GenerationStatus RegionPlanner::TryPublish(uint64 revision) noexcept
{
    if (revision != mRevision)
    {
        return GenerationStatus::StaleCandidate;
    }
    if (GetProgress() != RegionProgress::Ready)
    {
        return GenerationStatus::NotReady;
    }
    const GenerationStatus status = mCoordinator.TryPublish(mCandidate);
    if (status == GenerationStatus::Success)
    {
        mAccepted = foundation::Move(mPreview);
        mPreview = {};
        mGrounds.Clear();
    }
    return status;
}

void RegionPlanner::Discard() noexcept
{
    ++mRevision;
    mCoordinator.Reject(mCandidate);
    mTrace.Clear();
    mStages.Clear();
    mGrounds.Clear();
    mParameters.Clear();
    mPreview = {};
    mUnit = 0;
    mHasPlan = false;
}

RegionProgress RegionPlanner::GetProgress() const noexcept
{
    if (mPreview.Status != GenerationStatus::NotReady)
    {
        return mPreview.Status == GenerationStatus::Success ? RegionProgress::Ready : RegionProgress::Failed;
    }
    if (mGrounds.IsEmpty() == true)
    {
        return RegionProgress::Idle;
    }
    bool hasAll = true;
    for (const Ground& ground : mGrounds)
    {
        if (ground.HasArrived == true && ground.IsSurveyed == false)
        {
            return RegionProgress::Working;
        }
        hasAll = hasAll == true && ground.HasArrived == true;
    }
    return hasAll == true ? RegionProgress::Working : RegionProgress::Waiting;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as in GenerationStage.
GenerationStatus RegionPlanner::tryAddStage(uint32 scope,
                                            uint32 stage,
                                            uint32 operation,
                                            BorrowedView<const uint8> parameters,
                                            BorrowedView<const usize> inputs) noexcept
{
    GenerationStage* const stageOrNull = mStages.TryAddInPlace();
    if (stageOrNull == nullptr || stageOrNull->Parameters.TryAddRange(parameters) == false ||
        stageOrNull->Inputs.TryAddRange(inputs) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    stageOrNull->Scope = scope;
    stageOrNull->Stage = stage;
    stageOrNull->Operator = operation;
    stageOrNull->OperatorVersion = REGION_PLAN_VERSION;
    stageOrNull->Schema = operation == COOK_OPERATOR ? plan_format::REGION_TILE_SCHEMA : REGION_PRODUCT_SCHEMA;
    stageOrNull->KernelOrNull = &mKernel;
    return GenerationStatus::Success;
}

// The survey is a plan of its own, so it can run while other tiles are absent. The tile keeps the product for the full
// plan, because the cache may refuse to store it.
GenerationStatus RegionPlanner::trySurvey(usize tile) noexcept
{
    const uint32 scope = FIRST_SURVEY_SCOPE + static_cast<uint32>(tile);
    mStages.Clear();
    GenerationStatus status =
        tryAddStage(scope, ONLY_STAGE, SURVEY_OPERATOR, mParameters[internal::GetRoadParameters(tile)], {});
    if (status == GenerationStatus::Success)
    {
        status = mCoordinator.TryBeginCandidate(mStages, mCandidate);
    }
    if (status == GenerationStatus::Success)
    {
        const usize firstRecord = mTrace.GetRecords().GetSize();
        status = mCoordinator.TryRequestScope(mStages, scope, mTrace, mCandidate);
        countWork(firstRecord);
    }
    if (status == GenerationStatus::Success)
    {
        mGrounds[tile].Survey = foundation::Move(mCandidate.Products[0]);
        mGrounds[tile].IsSurveyed = true;
    }
    return status;
}

GenerationStatus RegionPlanner::tryBuildPlan() noexcept
{
    const usize count = mGrounds.GetSize();
    StaticArray<usize, MAX_REGION_TILES> surveys{};
    const usize agreement = count;
    const usize lots = agreement + 1;
    const usize assignments = lots + 1;
    mStages.Clear();
    GenerationStatus status = GenerationStatus::Success;
    const auto add = [&](uint32 scope,
                         uint32 stage,
                         uint32 operation,
                         BorrowedView<const uint8> parameters,
                         BorrowedView<const usize> inputs) noexcept {
        if (status == GenerationStatus::Success)
        {
            status = tryAddStage(scope, stage, operation, parameters, inputs);
        }
    };
    for (usize i = 0; i < count; ++i)
    {
        surveys[i] = i;
        add(FIRST_SURVEY_SCOPE + static_cast<uint32>(i),
            ONLY_STAGE,
            SURVEY_OPERATOR,
            mParameters[internal::GetRoadParameters(i)],
            {});
    }
    add(AGREEMENT_SCOPE, ONLY_STAGE, AGREEMENT_OPERATOR, {}, {surveys.GetData(), count});
    add(LOTS_SCOPE, ONLY_STAGE, LOTS_OPERATOR, mParameters[internal::GetLotParameters(count)], {});
    add(ASSIGNMENTS_SCOPE,
        ONLY_STAGE,
        ASSIGNMENTS_OPERATOR,
        mParameters[internal::GetAssignmentParameters(count)],
        {&lots, 1});
    for (usize i = 0; i < count; ++i)
    {
        const uint32 scope = FIRST_TILE_SCOPE + static_cast<uint32>(i);
        const usize ports = mStages.GetSize();
        constexpr usize COOK_INPUTS = 4;
        const StaticArray<usize, COOK_INPUTS> inputs{{ports, ports + 1, lots, assignments}};
        GenerationByteWriter tile;
        tile.WriteUInt16(static_cast<uint16>(i));
        if (tile.HasFailed() == true)
        {
            return GenerationStatus::OutOfMemory;
        }
        add(scope, PORTS_STAGE, PORTS_OPERATOR, tile.GetBytes(), {&agreement, 1});
        add(scope, ROUTE_STAGE, ROUTE_OPERATOR, mParameters[internal::GetRoadParameters(i)], {&ports, 1});
        add(scope,
            COOK_STAGE,
            COOK_OPERATOR,
            mParameters[internal::GetCookParameters(count, i)],
            {inputs.GetData(), COOK_INPUTS});
    }
    if (status == GenerationStatus::Success)
    {
        status = mCoordinator.TryBeginCandidate(mStages, mCandidate);
    }
    mHasPlan = status == GenerationStatus::Success;
    // A survey has no inputs, so its key and bytes are the same in both plans.
    for (usize i = 0; i < count && mHasPlan == true; ++i)
    {
        mCandidate.Products[i] = foundation::Move(mGrounds[i].Survey);
    }
    return status;
}

GenerationStatus RegionPlanner::tryRunUnit() noexcept
{
    const StaticArray<uint32, SHARED_UNITS> shared{{AGREEMENT_SCOPE, LOTS_SCOPE, ASSIGNMENTS_SCOPE}};
    const uint32 scope =
        mUnit < SHARED_UNITS ? shared[mUnit] : FIRST_TILE_SCOPE + static_cast<uint32>(mUnit - SHARED_UNITS);
    const usize firstRecord = mTrace.GetRecords().GetSize();
    GenerationStatus status = mCoordinator.TryRequestScope(mStages, scope, mTrace, mCandidate);
    countWork(firstRecord);
    if (status == GenerationStatus::Success)
    {
        status = tryReadUnit(mUnit);
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    ++mUnit;
    if (mUnit == SHARED_UNITS + mGrounds.GetSize())
    {
        mPreview.Status = GenerationStatus::Success;
    }
    return status;
}

GenerationStatus RegionPlanner::tryReadUnit(usize unit) noexcept
{
    const usize count = mGrounds.GetSize();
    bool isRead = false;
    if (unit == 0)
    {
        const uint16 edge = static_cast<uint16>(mGrounds[0].Description.CellsPerSide);
        isRead = ReadAgreement(mCandidate.Products[count].Bytes, mInterfaces, edge, mPreview);
    }
    else if (unit == 1)
    {
        isRead = ReadLots(mCandidate.Products[count + unit].Bytes, mRegion, mPreview);
    }
    else if (unit < SHARED_UNITS)
    {
        isRead = internal::TryReadRegionResolutions(mCandidate.Products[count + unit].Bytes, mPreview);
    }
    else
    {
        const uint32 scope = FIRST_TILE_SCOPE + static_cast<uint32>(unit - SHARED_UNITS);
        const GenerationProduct* const productOrNull = mCandidate.FindProduct(scope, COOK_STAGE);
        isRead = productOrNull != nullptr && KeepTile(productOrNull->Bytes, mPreview) == true;
    }
    if (isRead == false)
    {
        // Every product was validated, so only an allocation can fail here.
        return GenerationStatus::OutOfMemory;
    }
    return mPreview.Failure == RegionFailure::None ? GenerationStatus::Success : GenerationStatus::ConstraintFailed;
}

void RegionPlanner::countWork(usize firstRecord) noexcept
{
    const BorrowedView<const GenerationStageRecord> records = mTrace.GetRecords();
    uint32 settled = 0;
    for (usize i = firstRecord; i < records.GetSize(); ++i)
    {
        const GenerationStageRecord& record = records[i];
        if (record.Outcome == GenerationStageOutcome::CacheHit)
        {
            ++mPreview.Work.Reused;
            continue;
        }
        ++mPreview.Work.Executed;
        const bool isSurvey = record.Scope >= FIRST_SURVEY_SCOPE && record.Scope < FIRST_TILE_SCOPE;
        const bool isRoute = record.Scope >= FIRST_TILE_SCOPE && record.Stage == ROUTE_STAGE;
        const GenerationProduct* const productOrNull = mCandidate.FindProduct(record.Scope, record.Stage);
        if ((isSurvey == true || isRoute == true) && productOrNull != nullptr)
        {
            settled += internal::ReadSettledStates(productOrNull->Bytes);
        }
    }
    mPreview.Work.SettledStates += settled;
    mPreview.Work.PeakUnitStates = settled > mPreview.Work.PeakUnitStates ? settled : mPreview.Work.PeakUnitStates;
}

RegionProgress RegionPlanner::fail(GenerationStatus status) noexcept
{
    mCoordinator.Reject(mCandidate);
    mPreview.Status = status;
    return RegionProgress::Failed;
}
} // namespace ludus::content::procedural
