#include "../src/internal/graph_schedule.hpp"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/graph_schedule.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer
{
namespace
{
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

template <usize Size>
constexpr GraphName MakeName(const char (&name)[Size]) noexcept
{
    return {name, Size - 1};
}

constexpr uint32 FORMATS = GetGraphFormatBit(GraphStorage::Depth32Float);
constexpr GraphOwnerLimits OWNER
{
    .Generation = 7,
    .Bytes = 4096,
    .RowAlignment = 16,
    .Uploads = FORMATS,
    .Readbacks = FORMATS,
};
constexpr GraphFrameIdentity FRAME{ .Frame = 9, .Scene = 2, .Settings = 3 };
constexpr foundation::Sha256Digest GRAPH_ID{{1}};
constexpr GraphStorageDescription DEPTH{MakeName("depth"), GraphStorage::Depth32Float, 3, 2, 4};
constexpr GraphStorageDescription LIGHT{MakeName("light"), GraphStorage::Depth32Float, 3, 2, 4};
constexpr GraphPassIdentity FIRST{MakeName("view/visibility")};
constexpr GraphPassIdentity SECOND{MakeName("view/diffraction")};
constexpr GraphPassIdentity LAST{ .Name = MakeName("view/export"), .IsOutput = true };
constexpr usize CHAIN_SIZE = 3;
constexpr usize CHAIN_USES = 4;
constexpr StaticArray<GraphPassIdentity, CHAIN_SIZE> CHAIN{FIRST, SECOND, LAST};
constexpr StaticArray<GraphStorageDescription, 2> RESOURCES{DEPTH, LIGHT};
constexpr StaticArray<GraphVersionUse, CHAIN_USES> USES{{
    { .Pass = 0, .Resource = 0, .Write = 1 },
    { .Pass = 1, .Resource = 0, .Read = 1 },
    { .Pass = 1, .Resource = 1, .Write = 1 },
    { .Pass = 2, .Resource = 1, .Read = 1 },
}};
constexpr GraphTopology TOPOLOGY
{
    .Identity = GRAPH_ID,
    .Configuration = MakeName("Default"),
    .Passes = CHAIN,
    .Resources = RESOURCES,
    .Uses = USES,
};
constexpr StaticArray<GraphOwnerLimits, 2> OWNERS{OWNER, OWNER};
constexpr GraphPin HOST{SECOND.Name, 0};
constexpr GraphScheduleRequest SPLIT
{
    .Frame = FRAME,
    .DefaultOwner = 1,
    .Pins = {&HOST, 1},
    .Owners = OWNERS,
    .StagingBytes = 64,
};

GraphEligibility MakeInventory(const GraphTopology& topology, usize owners = 2) noexcept
{
    GraphEligibility result;
    result.Identity = topology.Identity;
    result.ExecutorCount = owners;
    result.PassCount = topology.Passes.GetSize();
    result.Executors[0].IsCpu = true;
    for (usize index = 1; index < owners; ++index)
    {
        result.Executors[index].Profile.Storage.ResourceBytes = OWNER.Bytes;
    }
    return result;
}

TEST_CASE("Graph preflight preserves single-owner order and inserts only necessary routes", "[graph-schedule]")
{
    const GraphEligibility inventory = MakeInventory(TOPOLOGY);
    GraphSchedule plan;
    GraphPlanFailure failure;
    GraphScheduleRequest request = SPLIT;
    request.Pins = {nullptr, 0};
    for (uint32 owner = 0; owner < inventory.ExecutorCount; ++owner)
    {
        request.DefaultOwner = owner;
        REQUIRE(internal::BuildGraphSchedule(TOPOLOGY, inventory, request, plan, failure) == true);
        REQUIRE(plan.Copies.GetSize() == RESOURCES.GetSize());
        CHECK(plan.Peak.Staging == 0);
        for (const GraphResidentCopy& copy : plan.Copies)
        {
            CHECK(copy.Owner == owner);
            CHECK(copy.Route == GraphRoute::Local);
            CHECK(copy.RowPitch == 16);
            CHECK(copy.LogicalBytes == 24);
        }
        for (usize index = 0; index < CHAIN_SIZE; ++index)
        {
            CHECK(plan.Order[index] == index);
        }
    }

    REQUIRE(internal::BuildGraphSchedule(TOPOLOGY, inventory, SPLIT, plan, failure) == true);
    const foundation::Sha256Digest digest = plan.Digest;
    REQUIRE(internal::BuildGraphSchedule(TOPOLOGY, inventory, SPLIT, plan, failure) == true);
    CHECK(plan.Digest == digest);
    REQUIRE(plan.Copies.GetSize() == 4);
    CHECK(plan.Copies[1].Route == GraphRoute::Readback);
    CHECK(plan.Copies[3].Route == GraphRoute::Upload);
    CHECK(plan.Copies[3].IsRetained == true);
    CHECK(plan.Peak.Staging == 32);
    CHECK(plan.Peak.Owners[1] == 64);
    CHECK(plan.Peak.Owners[0] == 64);

    GraphResidency progress;
    REQUIRE(progress.Begin(plan) == true);
    constexpr GraphCompletion DEVICE{9, 1, 7, 100};
    constexpr GraphCompletion CPU{9, 0, 7, 1};
    CHECK(progress.CompleteTransfer(plan, 1, DEVICE, CPU) == false);
    CHECK(progress.CompletePass(plan, 0, {9, 1, 6, 100}) == false);
    REQUIRE(progress.CompletePass(plan, 0, DEVICE) == true);
    CHECK(progress.IsReady(plan, 1) == false);
    CHECK(progress.CanRelease(plan, 0) == false);
    CHECK(progress.CompleteTransfer(plan, 1, DEVICE, {8, 0, 7, 1}) == false);
    CHECK(progress.CompleteTransfer(plan, 1, {9, 1, 7, 99}, CPU) == false);
    REQUIRE(progress.CompleteTransfer(plan, 1, DEVICE, CPU) == true);
    CHECK(progress.GetProgress(plan, 1).SourceCompletion == 100);
    CHECK(progress.GetProgress(plan, 1).Completion == 1);
    CHECK(progress.CanRelease(plan, 0) == true);
    CHECK(progress.CompleteTransfer(plan, 1, DEVICE, CPU) == false);
    REQUIRE(progress.CompletePass(plan, 1, {9, 0, 7, 2}) == true);
    CHECK(progress.IsReady(plan, 2) == false);
    REQUIRE(progress.CompleteTransfer(plan, 3, {9, 0, 7, 3}, {9, 1, 7, 101}) == true);
    CHECK(progress.CompletePass(plan, 2, DEVICE) == false);
    REQUIRE(progress.CompletePass(plan, 2, {9, 1, 7, 102}) == true);
    CHECK(progress.CanRelease(plan, 3) == false);
}

TEST_CASE("Graph joins protect versions through independent readers and reuse staged copies", "[graph-schedule]")
{
    constexpr usize PASS_COUNT = 4;
    constexpr StaticArray<GraphPassIdentity, PASS_COUNT> BRANCH_PASSES{FIRST,
                                                                       SECOND,
                                                                       {MakeName("branch")},
                                                                       {MakeName("join")}};
    constexpr StaticArray<GraphVersionUse, PASS_COUNT> BRANCH_USES{{
        { .Pass = 0, .Resource = 0, .Write = 1 },
        { .Pass = 1, .Resource = 0, .Read = 1 },
        { .Pass = 2, .Resource = 0, .Read = 1 },
        { .Pass = 3, .Resource = 0, .Write = 2 },
    }};
    constexpr usize OWNER_COUNT = 3;
    constexpr StaticArray<GraphOwnerLimits, OWNER_COUNT> BRANCH_OWNERS{OWNER, OWNER, OWNER};
    const StaticArray<GraphPin, 2> pins{{{SECOND.Name, 2}, {BRANCH_PASSES[2].Name, 2}}};
    const GraphTopology topology
    {
        .Identity = GRAPH_ID,
        .Configuration = MakeName("Default"),
        .Passes = BRANCH_PASSES,
        .Resources = {&DEPTH, 1},
        .Uses = BRANCH_USES,
    };
    const GraphScheduleRequest request
    {
        .Frame = FRAME,
        .DefaultOwner = 1,
        .CanOverlap = true,
        .Pins = pins,
        .Owners = BRANCH_OWNERS,
        .StagingBytes = 64,
    };
    GraphSchedule plan;
    GraphPlanFailure failure;
    REQUIRE(internal::BuildGraphSchedule(topology, MakeInventory(topology, OWNER_COUNT), request, plan, failure) ==
            true);
    REQUIRE(plan.Copies.GetSize() == 3);
    CHECK(plan.Copies[1].Route == GraphRoute::Staged);
    CHECK(plan.Peak.Staging == 64);
    CHECK(plan.Uses[1].Input == plan.Uses[2].Input);
    CHECK(plan.Copies[2].Version == 2);
    CHECK(plan.Passes[3].Waits.IsSet(1) == true);
    CHECK(plan.Passes[3].Waits.IsSet(2) == true);

    GraphResidency progress;
    REQUIRE(progress.Begin(plan) == true);
    REQUIRE(progress.CompletePass(plan, 0, {9, 1, 7, 4}) == true);
    REQUIRE(progress.CompleteTransfer(plan, 1, {9, 1, 7, 5}, {9, 2, 7, 1}) == true);
    CHECK(progress.IsReady(plan, 1) == true);
    REQUIRE(progress.CompletePass(plan, 2, {9, 2, 7, 2}) == true);
    CHECK(progress.CanRelease(plan, 1) == false);
    CHECK(progress.IsReady(plan, 3) == false);
    REQUIRE(progress.CompletePass(plan, 1, {9, 2, 7, 3}) == true);
    CHECK(progress.CanRelease(plan, 1) == true);
    CHECK(progress.IsReady(plan, 3) == true);
}

TEST_CASE("Graph pin, artifact, route, cycle and version failures preserve the last plan", "[graph-schedule]")
{
    GraphTopology topology = TOPOLOGY;
    GraphEligibility inventory = MakeInventory(topology);
    GraphScheduleRequest request = SPLIT;
    GraphSchedule plan;
    GraphPlanFailure failure;
    REQUIRE(internal::BuildGraphSchedule(topology, inventory, request, plan, failure) == true);
    const foundation::Sha256Digest digest = plan.Digest;
    const auto reject = [&](GraphPlanError error) {
        REQUIRE(internal::BuildGraphSchedule(topology, inventory, request, plan, failure) == false);
        CHECK(failure.Error == error);
        CHECK(GetGraphPlanRepair(failure.Error)[0] != '\0');
        CHECK(plan.Digest == digest);
    };
    const GraphPin invalid{MakeName("missing"), 0};
    request.Pins = {&invalid, 1};
    reject(GraphPlanError::UnknownPin);
    request = SPLIT;
    inventory.Executors[1].Profile.Storage.ResourceBytes = 16;
    reject(GraphPlanError::Budget);
    inventory.Executors[1].Profile.Storage.ResourceBytes = OWNER.Bytes;
    inventory.Decisions[1][0] = GraphExclusion::Artifact;
    reject(GraphPlanError::Excluded);
    CHECK(failure.Pass == 1);
    CHECK(failure.Exclusion == GraphExclusion::Artifact);
    inventory.Decisions[1][0] = GraphExclusion::None;
    StaticArray<GraphOwnerLimits, 2> owners = OWNERS;
    owners[1].Readbacks = 0;
    request.Owners = owners;
    reject(GraphPlanError::Route);
    CHECK(failure.Predecessor == 0);
    CHECK(failure.Resource == 0);
    request = SPLIT;
    const GraphOrdering reverse{2, 0};
    topology.Order = {&reverse, 1};
    reject(GraphPlanError::Cycle);
    CHECK(failure.Predecessor != GRAPH_ABSENT);
    topology = TOPOLOGY;
    StaticArray<GraphVersionUse, CHAIN_USES> uses = USES;
    topology.Uses = uses;
    uses[1].Read = 0;
    reject(GraphPlanError::Version);
    uses = USES;
    uses[0].IsStored = false;
    reject(GraphPlanError::Version);
    uses = USES;
    uses[2].Resource = 0;
    reject(GraphPlanError::Version);
    topology = TOPOLOGY;
    StaticArray<GraphPassIdentity, CHAIN_SIZE> passes = CHAIN;
    passes[0].Group = MakeName("fused");
    passes[1].Group = passes[0].Group;
    topology.Passes = passes;
    const StaticArray<GraphPin, 2> pins{{HOST, {passes[0].Group, 1, true}}};
    request.Pins = pins;
    reject(GraphPlanError::ConflictingPin);
    request.Pins = {&pins[1], 1};
    request.DefaultOwner = 0;
    REQUIRE(internal::BuildGraphSchedule(topology, inventory, request, plan, failure) == true);
    CHECK(plan.Passes[0].Owner == 1);
    CHECK(plan.Passes[1].Owner == 1);
    CHECK(plan.Passes[2].Owner == 0);
}

TEST_CASE("Graph admission counts padded rows, live scratch, concurrent transfers and shared heaps", "[graph-schedule]")
{
    GraphTopology topology = TOPOLOGY;
    GraphScheduleRequest request = SPLIT;
    GraphSchedule plan;
    GraphPlanFailure failure;
    StaticArray<GraphOwnerLimits, 2> owners = OWNERS;
    owners[0].Heap = 0;
    owners[1].Heap = 0;
    request.Owners = owners;
    uint64 heap = 4096;
    request.Heaps = {&heap, 1};
    StaticArray<uint64, CHAIN_SIZE> scratch{1, 2, 3};
    request.Scratch = scratch;
    const auto build = [&]() {
        return internal::BuildGraphSchedule(topology, MakeInventory(topology), request, plan, failure);
    };
    REQUIRE(build() == true);
    CHECK(plan.Peak.Heaps[0] == 130);
    CHECK(plan.Peak.Owners[0] == 66);
    heap = 129;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Budget);
    heap = 4096;
    owners[0].Bytes = 65;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Budget);
    owners[0].Bytes = 4096;
    request.CanOverlap = true;
    request.StagingBytes = 63;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Budget);
    request.StagingBytes = 64;
    REQUIRE(build() == true);
    CHECK(plan.Peak.Heaps[0] == 198);
    CHECK(plan.Peak.Staging == 64);
    owners[1].RowAlignment = 3;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Layout);
    owners[1].RowAlignment = 16;
    StaticArray<GraphStorageDescription, 2> resources = RESOURCES;
    topology.Resources = resources;
    resources[0].Width = ~uint64{0};
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Overflow);
    resources[0] = DEPTH;
    resources[0].ElementBytes = 1;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Layout);
    resources[0] = DEPTH;
    resources[0].IsLocal = true;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::LocalOnly);
    resources[0] = DEPTH;
    resources[0].Format = GraphStorage::Opaque;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::LocalOnly);
}

TEST_CASE("Graph aliases require disjoint lifetimes under the selected execution policy", "[graph-schedule]")
{
    GraphTopology topology = TOPOLOGY;
    const StaticArray<uint32, 2> aliases{1, 1};
    GraphScheduleRequest request{ .Frame = FRAME, .DefaultOwner = 0, .Owners = OWNERS, .Aliases = aliases };
    GraphSchedule plan;
    GraphPlanFailure failure;
    const auto build = [&]() {
        return internal::BuildGraphSchedule(topology, MakeInventory(topology), request, plan, failure);
    };
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Alias);
    const StaticArray<GraphVersionUse, 2> writes{USES[0], USES[2]};
    topology.Uses = writes;
    REQUIRE(build() == true);
    CHECK(plan.Peak.Owners[0] == 32);
    request.CanOverlap = true;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Alias);
    const GraphOrdering edge{0, 1};
    topology.Order = {&edge, 1};
    REQUIRE(build() == true);
    CHECK(plan.Peak.Owners[0] == 32);
}

TEST_CASE("Graph history stays committed through reset and stale inputs cannot publish", "[graph-schedule]")
{
    GraphStorageDescription history = DEPTH;
    history.IsHistory = true;
    const GraphVersionUse update{0, 0, 0, 1};
    const GraphTopology topology
    {
        .Identity = GRAPH_ID,
        .Configuration = MakeName("Default"),
        .Passes = {&FIRST, 1},
        .Resources = {&history, 1},
        .Uses = {&update, 1},
    };
    GraphEligibility inventory = MakeInventory(topology, 1);
    GraphInputVersion previous{0, 0, 7, 5, 16, true};
    GraphScheduleRequest request{ .Frame = FRAME, .DefaultOwner = 0, .Owners = {&OWNER, 1}, .Inputs = {&previous, 1} };
    GraphSchedule plan;
    GraphPlanFailure failure;
    const auto build = [&]() { return PlanGraphSchedule(topology, inventory, request, plan, failure); };
    REQUIRE(build() == true);
    REQUIRE(plan.Copies.GetSize() == 2);
    CHECK(plan.Copies[0].IsPriorHistory == true);
    CHECK(plan.Copies[1].IsRetained == true);
    previous.Generation = 6;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::MissingInput);
    previous.Generation = 7;
    previous.IsReady = false;
    CHECK(build() == false);
    previous.IsReady = true;
    previous.RowPitch = 12;
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::Layout);
    previous.RowPitch = 16;
    request.Frame.ShouldResetHistory = true;
    REQUIRE(build() == true);
    REQUIRE(plan.Copies.GetSize() == 3);
    CHECK(plan.Peak.Owners[0] == 96);
    CHECK(plan.Uses[0].Input != 0);
    CHECK(plan.Copies[0].Revision == 5);
    GraphResidency progress;
    REQUIRE(progress.Begin(plan) == true);
    CHECK(progress.CanPublish(plan, request.Frame) == false);
    REQUIRE(progress.CompletePass(plan, 0, {9, 0, 7, 1}) == true);
    CHECK(progress.CanRelease(plan, 0) == false);
    CHECK(progress.CanRelease(plan, 2) == false);
    CHECK(progress.CanPublish(plan, FRAME) == false);
    CHECK(progress.CanPublish(plan, request.Frame) == true);
    inventory.Identity = {};
    CHECK(build() == false);
    CHECK(failure.Error == GraphPlanError::StaleInventory);
    CHECK(progress.CanPublish(plan, request.Frame) == true);
}
} // namespace
} // namespace ludus::graphics::renderer
