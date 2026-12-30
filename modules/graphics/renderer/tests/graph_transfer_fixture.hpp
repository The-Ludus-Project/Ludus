#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/graph_transfer.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::transfer_tests
{
using namespace foundation;
inline constexpr uint32 HOST = 0;
inline constexpr uint32 FIRST = 1;
inline constexpr uint32 SECOND = 2;
inline constexpr uint32 SOURCE = 0;
inline constexpr uint32 REPLICA = 1;
inline constexpr usize PASS_COUNT = 3;
inline constexpr GraphFrameIdentity FRAME{41, 12, 7};
inline constexpr usize SLICE_BYTES = 256;
inline constexpr usize ROW_COUNT = 3;
inline constexpr usize DEPTH_WIDTH = 3;
inline constexpr GraphStorageDescription DEPTH{{"depth", 5},
                                               GraphStorage::Depth32Float,
                                               DEPTH_WIDTH,
                                               ROW_COUNT,
                                               sizeof(float32)};
using Bindings = StaticArray<GraphTransferBinding, 2>;
struct Route final
{
    uint32 From = HOST;
    uint32 To = FIRST;
};

inline void PlanTransfer(BorrowedView<const rhi::DeviceHandle> devices,
                         const GraphStorageDescription& resource,
                         Route route,
                         GraphSchedule& outPlan,
                         bool canOverlap = true)
{
    constexpr Sha256Digest IDENTITY{{1}};
    constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = ~uint32{0} };
    constexpr GraphPassRequirements OPERATION{ .Requirements = PORTABLE };
    constexpr StaticArray<GraphPassRequirements, PASS_COUNT> REQUIREMENTS{OPERATION, OPERATION, OPERATION};
    GraphEligibility inventory;
    REQUIRE(DescribeGraphExecutors({IDENTITY, PORTABLE, REQUIREMENTS},
                                   { .IsCpuAllowed = true, .Devices = devices },
                                   inventory) == GraphEligibilityStatus::Ready);
    constexpr StaticArray<GraphPassIdentity, PASS_COUNT> PASSES{{
        { .Name = {"producer", 8} },
        { .Name = {"first", 5} },
        { .Name = {"second", 6} },
    }};
    constexpr StaticArray<GraphVersionUse, PASS_COUNT> USES{{
        { .Pass = 0, .Resource = 0, .Write = 1 },
        { .Pass = 1, .Resource = 0, .Read = 1 },
        { .Pass = 2, .Resource = 0, .Read = 1 },
    }};
    const GraphTopology topology
    {
        .Identity = IDENTITY,
        .Configuration = {"Default", 7},
        .Passes = PASSES,
        .Resources = {&resource, 1},
        .Uses = USES,
    };
    constexpr uint64 LIMIT = uint64{16} * 1024 * 1024;
    StaticArray<GraphOwnerLimits, MAX_GRAPH_EXECUTORS> owners{};
    for (usize index = 0; index < inventory.ExecutorCount; ++index)
    {
        owners[index] =
        {
            .Generation = index + 1,
            .Bytes = LIMIT,
            .RowAlignment = uint64{8} << index,
            .Uploads = GetGraphFormatBit(resource.Format),
            .Readbacks = GetGraphFormatBit(resource.Format),
        };
    }
    const GraphPin pin{PASSES[0].Name, route.From};
    const GraphScheduleRequest request
    {
        .Frame = FRAME,
        .DefaultOwner = route.To,
        .CanOverlap = canOverlap,
        .Pins = {&pin, 1},
        .Owners = {owners.GetData(), inventory.ExecutorCount},
        .StagingBytes = LIMIT,
    };
    GraphPlanFailure failure;
    REQUIRE(PlanGraphSchedule(topology, inventory, request, outPlan, failure) == true);
    REQUIRE(outPlan.Copies.GetSize() == (route.From == route.To ? 1 : 2));
    REQUIRE(outPlan.Uses[1].Input == outPlan.Uses[2].Input);
}

inline GraphCompletion ObservePass(const GraphSchedule& plan, const GraphTransferQueue& queue, uint32 pass)
{
    const uint32 owner = plan.Passes[pass].Owner;
    return {plan.Frame.Frame, owner, plan.Generations[owner], queue.GetLastOrdinal(owner) + 1};
}
} // namespace ludus::graphics::renderer::transfer_tests
