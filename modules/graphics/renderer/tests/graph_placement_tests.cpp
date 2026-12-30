#include "../src/internal/graph_placement.hpp"

#include <ludus/foundation/parsing/json.hpp>
#include <ludus/graphics/renderer/graph_execution.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer
{
namespace
{
using namespace foundation;
using Source = GraphCostSource;
constexpr Sha256Digest IDENTITY{{1}};
constexpr GraphName CONFIGURATION{"main", 4};
constexpr StaticArray<GraphPassIdentity, 2> PASSES{{{ .Name = {"left", 4} }, { .Name = {"right", 5} }}};
constexpr GraphStorageDescription BUFFER{{"buffer", 6}, GraphStorage::Records, 8, 1, 4};
constexpr StaticArray<GraphVersionUse, 2> USES{{
    { .Pass = 0, .Resource = 0, .Write = 1 },
    { .Pass = 1, .Resource = 0, .Read = 1 },
}};
constexpr uint32 FORMAT = GetGraphFormatBit(GraphStorage::Records);
constexpr GraphOwnerLimits LIMIT{ .Generation = 1, .Bytes = 1024, .Uploads = FORMAT, .Readbacks = FORMAT };
constexpr StaticArray<GraphOwnerLimits, 2> LIMITS{LIMIT, LIMIT};
constexpr GraphScheduleRequest REQUEST{ .Frame = {1, 1, 1}, .Owners = LIMITS, .StagingBytes = 1024 };
constexpr GraphTopology CHAIN
{
    .Identity = IDENTITY,
    .Configuration = CONFIGURATION,
    .Passes = PASSES,
    .Resources = {&BUFFER, 1},
    .Uses = USES,
};
constexpr GraphTopology INDEPENDENT{ .Identity = IDENTITY, .Configuration = CONFIGURATION, .Passes = PASSES };

GraphEligibility MakeInventory(usize count = 2) noexcept
{
    GraphEligibility inventory;
    inventory.Identity = IDENTITY;
    inventory.PassCount = count;
    inventory.ExecutorCount = 2;
    inventory.Executors[0].IsCpu = true;
    inventory.Executors[1].Profile.Storage.ResourceBytes = LIMIT.Bytes;
    return inventory;
}

struct Scenario final
{
    StaticArray<GraphPassCosts, 2> Rows{};
    GraphPlacementCosts Costs{};
    GraphPlacementReport Report;
    GraphSchedule Plan;
    GraphScheduleRequest Request = REQUEST;
    GraphEligibility Inventory = MakeInventory();

    Scenario()
    {
        Rows[0][0] = {10, Source::Measured};
        Rows[0][1] = {100, Source::Measured};
        Rows[1][0] = {100, Source::Measured};
        Rows[1][1] = {10, Source::Measured};
        Costs.Identity = IDENTITY;
        Costs.Passes = Rows;
        Costs.Links[0][1] = {5, 1, 1, 3, Source::Measured};
        Costs.Links[1][0] = Costs.Links[0][1];
    }

    bool Select(const GraphTopology& graph = CHAIN)
    {
        return internal::SelectGraphPlacement(graph, Inventory, Request, Costs, Plan, Report);
    }
};

TEST_CASE("Execution controls freeze assignments and keep the last accepted plan on rejection", "[graph-placement]")
{
    constexpr GraphRequirements HOST{ .CanRunOnCpu = true };
    constexpr GraphPassRequirements STAGE{ .Requirements = HOST };
    constexpr StaticArray<GraphPassRequirements, 2> STAGES{STAGE, STAGE};
    const GraphExecutorPlan plan{IDENTITY, HOST, STAGES};
    GraphExecutionRequest request;
    request.Schedule.Frame = REQUEST.Frame;
    request.Schedule.Owners = {&LIMIT, 1};
    GraphSchedule schedule;
    GraphPlacementReport report;
    CHECK(PlanGraphExecution(plan, CHAIN, request, schedule, report) == false);
    request.Allowed.IsCpuAllowed = true;
    REQUIRE(PlanGraphExecution(plan, CHAIN, request, schedule, report) == true);
    REQUIRE(schedule.Copies.GetSize() == 1);
    CHECK(schedule.Copies[0].Route == GraphRoute::Local);
    request.Placement = GraphPlacement::Automatic;
    request.Schedule.CanOverlap = true;
    REQUIRE(PlanGraphExecution(plan, CHAIN, request, schedule, report) == true);
    REQUIRE(report.Selected < report.Trials.GetSize());
    constexpr usize REPORT_BYTES = 4096;
    StaticArray<uint8, REPORT_BYTES> bytes{};
    usize size = 0;
    CHECK(WriteGraphExecution(CHAIN, request, schedule, report, {bytes.GetData(), 1}, size) == false);
    REQUIRE(size == 0);
    REQUIRE(WriteGraphExecution(CHAIN, request, schedule, report, bytes, size) == true);
    parsing::JsonDocument document;
    parsing::ParseError error;
    REQUIRE(document.Read({reinterpret_cast<const char*>(bytes.GetData()), size}, error) == parsing::ParseStatus::Ok);
    const parsing::JsonValue root = document.Root();
    REQUIRE(root.Get("targets").Count() == 1);
    REQUIRE(root.Get("passes").Count() == 2);
    CHECK(root.Get("passes").At(1).Get("waits").Count() == 1);
    CHECK(root.Get("copies").Count() == 1);
    CHECK(root.Get("digest").Count() == SHA256_DIGEST_BYTES);
    const Sha256Digest accepted = schedule.Digest;
    request.Expected = accepted;
    request.Placement = GraphPlacement::Explicit;
    constexpr StaticArray<GraphPin, 2> PINS{{{PASSES[0].Name, 0}, {PASSES[1].Name, 0}}};
    request.Schedule.Pins = PINS;
    REQUIRE(PlanGraphExecution(plan, CHAIN, request, schedule, report) == true);
    request.Schedule.CanOverlap = false;
    CHECK(PlanGraphExecution(plan, CHAIN, request, schedule, report) == false);
    CHECK(report.Failure.Error == GraphPlanError::StaleInventory);
    CHECK(schedule.Digest == accepted);
    CHECK(schedule.CanOverlap == true);
    const GraphPin unavailable{PASSES[0].Name, 1};
    request.Schedule.Pins = {&unavailable, 1};
    CHECK(PlanGraphExecution(plan, CHAIN, request, schedule, report) == false);
    CHECK(report.Failure.Error == GraphPlanError::UnknownPin);
    CHECK(schedule.Digest == accepted);
}

TEST_CASE("Automatic placement compares padded transfers and waits with single-owner controls", "[graph-placement]")
{
    Scenario scenario;
    REQUIRE(scenario.Select() == true);
    REQUIRE(scenario.Report.Trials.GetSize() == 4);
    for (uint32 owner = 0; owner < 2; ++owner)
    {
        const GraphPlacementTrial& control = scenario.Report.Trials[owner];
        CHECK(control.SingleOwner == owner);
        CHECK(control.CriticalPath == 110);
        CHECK(control.TransferBytes == 0);
        CHECK(control.PeakBytes == 32);
    }
    const GraphPlacementTrial& split = scenario.Report.Trials[scenario.Report.Selected];
    CHECK(split.SingleOwner == GRAPH_ABSENT);
    CHECK(split.Transfer == 37);
    CHECK(split.TransferBytes == 32);
    CHECK(split.Synchronization == 3);
    CHECK(split.CriticalPath == 60);
    CHECK(split.Missing == 0);
    const Sha256Digest digest = scenario.Plan.Digest;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Plan.Digest == digest);
    scenario.Costs.Links[0][1].LatencyNanoseconds = 1000;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 0);
    scenario.Costs.Links[0][1].LatencyNanoseconds = 55;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 0);
    scenario.Costs.QueueDelays[0] = 100;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 1);
    CHECK(scenario.Report.Trials[0].QueueWait == 100);
}

TEST_CASE("Automatic placement respects overlap, uncertain observations and hard budgets", "[graph-placement]")
{
    Scenario scenario;
    scenario.Request.CanOverlap = true;
    REQUIRE(scenario.Select(INDEPENDENT) == true);
    CHECK(scenario.Report.Trials[scenario.Report.Selected].CriticalPath == 10);
    CHECK(scenario.Report.Trials[0].QueueWait == 10);
    scenario.Request.CanOverlap = false;
    REQUIRE(scenario.Select(INDEPENDENT) == true);
    CHECK(scenario.Report.Trials[scenario.Report.Selected].CriticalPath == 20);
    scenario.Request.StagingBytes = 0;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 0);
    CHECK(scenario.Report.Trials[2].Failure.Error == GraphPlanError::Budget);
    scenario.Request.StagingBytes = REQUEST.StagingBytes;
    scenario.Costs.Links[0][1].Source = Source::Missing;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 0);
    CHECK(scenario.Report.Trials[2].Missing == 1);
    scenario.Rows[0][0].Source = Source::Missing;
    scenario.Rows[0][1].Source = Source::Estimated;
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 1);
    CHECK(scenario.Report.Trials[1].Estimated == 1);
    scenario.Costs = {};
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Selected == 0);
    CHECK(scenario.Report.Trials[0].Missing == 2);
    const Sha256Digest digest = scenario.Plan.Digest;
    StaticArray<GraphOwnerLimits, 2> limits = LIMITS;
    limits[0].Bytes = 1;
    limits[1].Bytes = 1;
    scenario.Request.Owners = limits;
    REQUIRE(scenario.Select() == false);
    CHECK(scenario.Report.Selected == GRAPH_ABSENT);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::Budget);
    CHECK(scenario.Plan.Digest == digest);
}

TEST_CASE("Automatic placement intersects pins, groups, local storage and executor requirements", "[graph-placement]")
{
    Scenario scenario;
    constexpr GraphName GROUP{"pair", 4};
    constexpr StaticArray<GraphPassIdentity, 2> GROUPED{{{PASSES[0].Name, GROUP}, {PASSES[1].Name, GROUP}}};
    GraphTopology topology = CHAIN;
    topology.Passes = GROUPED;
    constexpr GraphPin PIN{GROUP, 1, true};
    scenario.Request.Pins = {&PIN, 1};
    REQUIRE(scenario.Select(topology) == true);
    REQUIRE(scenario.Report.Trials.GetSize() == 1);
    CHECK(scenario.Report.Trials[0].SingleOwner == 1);
    CHECK(scenario.Select() == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::UnknownPin);
    constexpr StaticArray<GraphPin, 2> CONFLICT{{{PASSES[0].Name, 0}, {PASSES[1].Name, 1}}};
    scenario.Request.Pins = CONFLICT;
    CHECK(scenario.Select(topology) == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::ConflictingPin);
    GraphStorageDescription local = BUFFER;
    local.IsLocal = true;
    topology = CHAIN;
    topology.Resources = {&local, 1};
    CHECK(scenario.Select(topology) == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::LocalOnly);
    scenario.Request.Pins = {nullptr, 0};
    scenario.Inventory.Decisions[0][0] = GraphExclusion::Artifact;
    REQUIRE(scenario.Select(topology) == true);
    CHECK(scenario.Report.Trials[0].SingleOwner == 1);
    scenario.Inventory.Decisions[1][1] = GraphExclusion::Float64;
    CHECK(scenario.Select(topology) == false);
    CHECK(scenario.Report.Failure.Exclusion == GraphExclusion::Float64);
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Plan.Passes[0].Owner == 1);
    CHECK(scenario.Plan.Passes[1].Owner == 0);
}

TEST_CASE("Fan-out pays once for a padded staged replica and imported storage stays local", "[graph-placement]")
{
    Scenario scenario;
    scenario.Inventory.Executors[0].IsCpu = false;
    scenario.Inventory.Executors[0].Profile.Storage.ResourceBytes = LIMIT.Bytes;
    GraphStorageDescription imported = BUFFER;
    imported.IsImported = true;
    GraphTopology graph = CHAIN;
    graph.Resources = {&imported, 1};
    constexpr StaticArray<GraphVersionUse, 2> READS{{
        { .Pass = 0, .Resource = 0, .Read = 0 },
        { .Pass = 1, .Resource = 0, .Read = 0 },
    }};
    graph.Uses = READS;
    GraphInputVersion input{0, 0, LIMIT.Generation, 1, 64, true};
    scenario.Request.Inputs = {&input, 1};
    constexpr StaticArray<GraphPin, 2> PINS{{{PASSES[0].Name, 1}, {PASSES[1].Name, 1}}};
    scenario.Request.Pins = PINS;
    scenario.Request.CanOverlap = true;
    REQUIRE(scenario.Select(graph) == true);
    REQUIRE(scenario.Report.Trials.GetSize() == 1);
    const GraphPlacementTrial& trial = scenario.Report.Trials[0];
    CHECK(trial.TransferBytes == 96);
    CHECK(trial.Transfer == 101);
    CHECK(trial.Synchronization == 3);
    CHECK(trial.CriticalPath == 214);
    imported.IsLocal = true;
    CHECK(scenario.Select(graph) == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::LocalOnly);
    scenario.Request.Pins = {nullptr, 0};
    REQUIRE(scenario.Select(graph) == true);
    CHECK(scenario.Report.Trials[0].SingleOwner == 0);
    input.IsReady = false;
    CHECK(scenario.Select(graph) == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::MissingInput);
}

TEST_CASE("Automatic placement bounds search while retaining both single-owner controls", "[graph-placement]")
{
    constexpr usize COUNT = 8;
    constexpr StaticArray<GraphPassIdentity, COUNT> NAMES{{
        { .Name = {"a", 1} },
        { .Name = {"b", 1} },
        { .Name = {"c", 1} },
        { .Name = {"d", 1} },
        { .Name = {"e", 1} },
        { .Name = {"f", 1} },
        { .Name = {"g", 1} },
        { .Name = {"h", 1} },
    }};
    const GraphTopology graph{ .Identity = IDENTITY, .Configuration = CONFIGURATION, .Passes = NAMES };
    Scenario scenario;
    scenario.Inventory = MakeInventory(COUNT);
    scenario.Costs = {};
    REQUIRE(scenario.Select(graph) == true);
    REQUIRE(scenario.Report.Trials.GetSize() == MAX_GRAPH_PLACEMENTS);
    CHECK(scenario.Report.IsTruncated == true);
    CHECK(scenario.Report.Trials[0].SingleOwner == 0);
    CHECK(scenario.Report.Trials[1].SingleOwner == 1);
    CHECK(scenario.Report.Selected == 0);
}

TEST_CASE("Invalid or overflowing placement evidence never wraps to a winning time", "[graph-placement]")
{
    Scenario scenario;
    scenario.Costs.Passes = {nullptr, 2};
    CHECK(scenario.Select() == false);
    scenario.Costs.Passes = scenario.Rows;
    scenario.Costs.Identity = {};
    CHECK(scenario.Select() == false);
    scenario.Costs.Identity = IDENTITY;
    scenario.Rows[0][0].Nanoseconds = ~uint64{0};
    REQUIRE(scenario.Select() == true);
    CHECK(scenario.Report.Trials[0].Failure.Error == GraphPlanError::Overflow);
    CHECK(scenario.Report.Selected == 1);
    scenario.Rows[0][1].Nanoseconds = ~uint64{0};
    REQUIRE(scenario.Select() == false);
    CHECK(scenario.Report.Failure.Error == GraphPlanError::Overflow);
}

TEST_CASE("Recorded pass costs preserve unavailable and group-only evidence", "[graph-placement]")
{
    rhi::GpuPassTiming sample;
    sample.Scope.Identity = 7;
    sample.Timing.DurationNanoseconds = 123.25;
    CHECK(GetGraphPassCost(sample, 7).Source == Source::Missing);
    sample.Timing.State = rhi::GpuTimingState::Available;
    CHECK(GetGraphPassCost(sample, 7).Nanoseconds == 124);
    CHECK(GetGraphPassCost(sample, 7).Source == Source::Measured);
    CHECK(GetGraphPassCost(sample, 8).Source == Source::Missing);
    sample.Scope.LogicalPassCount = 2;
    CHECK(GetGraphPassCost(sample, 7).Source == Source::Missing);
    sample.Scope.LogicalPassCount = 1;
    sample.Timing.DurationNanoseconds = 0x1p64;
    CHECK(GetGraphPassCost(sample, 7).Source == Source::Missing);
}

TEST_CASE("A frozen automatic plan revalidates each frame without reselecting", "[graph-placement]")
{
    GraphEligibility inventory = MakeInventory();
    inventory.ExecutorCount = 1;
    GraphScheduleRequest request = REQUEST;
    GraphOwnerLimits owner = LIMIT;
    request.Owners = {&owner, 1};
    GraphSchedule plan;
    GraphPlacementReport report;
    REQUIRE(PlanAutomaticGraphSchedule(INDEPENDENT, inventory, request, {}, plan, report) == true);
    CHECK(plan.Copies.IsEmpty() == true);
    const Sha256Digest original = plan.Digest;
    GraphPlanFailure failure;
    ++request.Frame.Frame;
    REQUIRE(ReplayGraphSchedule(INDEPENDENT, inventory, request, plan, failure) == true);
    CHECK(plan.Frame == request.Frame);
    CHECK(plan.Digest != original);
    const Sha256Digest accepted = plan.Digest;
    ++owner.Generation;
    CHECK(ReplayGraphSchedule(INDEPENDENT, inventory, request, plan, failure) == false);
    CHECK(failure.Error == GraphPlanError::StaleInventory);
    --owner.Generation;
    inventory.Executors[0].Enabled.HasShaderFloat64 = true;
    CHECK(ReplayGraphSchedule(INDEPENDENT, inventory, request, plan, failure) == false);
    CHECK(failure.Error == GraphPlanError::StaleInventory);
    inventory.Executors[0].Enabled.HasShaderFloat64 = false;
    constexpr GraphOrdering REVERSE{1, 0};
    GraphTopology reordered = INDEPENDENT;
    reordered.Order = {&REVERSE, 1};
    CHECK(ReplayGraphSchedule(reordered, inventory, request, plan, failure) == false);
    CHECK(failure.Error == GraphPlanError::InvalidPlan);
    constexpr StaticArray<uint64, 2> SCRATCH{2048, 0};
    request.Scratch = SCRATCH;
    CHECK(ReplayGraphSchedule(INDEPENDENT, inventory, request, plan, failure) == false);
    CHECK(failure.Error == GraphPlanError::Budget);
    inventory.Identity = {};
    CHECK(PlanAutomaticGraphSchedule(INDEPENDENT, inventory, request, {}, plan, report) == false);
    CHECK(report.Failure.Error == GraphPlanError::StaleInventory);
    CHECK(plan.Digest == accepted);
}
} // namespace
} // namespace ludus::graphics::renderer
