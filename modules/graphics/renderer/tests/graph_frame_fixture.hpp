#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/graph_execution.hpp>
#include <ludus/graphics/renderer/graph_frame.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>
#include <cstring>

namespace ludus::graphics::renderer::frame_tests
{
using namespace foundation;
using Status = GraphFrameStatus;
constexpr uint32 HOST = 0;
constexpr uint32 GPU = 1;
constexpr uint32 VISIBILITY = 0;
constexpr uint32 RESOLVE = 1;
constexpr uint32 OUTPUT = 2;
constexpr uint32 EXPORT = 3;
constexpr uint32 HISTORY = 1;
constexpr uint32 COLOR = 3;
constexpr uint32 WIDTH = 8;
constexpr uint32 RESIZED = 16;
constexpr usize PASS_COUNT = 4;
constexpr usize RESOURCE_COUNT = 4;
constexpr usize USE_COUNT = 7;
constexpr uint64 LIMIT_BYTES = uint64{1024} * 1024;
constexpr uint32 BACK_DEPTH = 5;
constexpr uint32 OPAQUE = 0xff000000U;
constexpr uint32 GRAY = 0x00010101U;
constexpr float64 LOW = 0x1p-40;
constexpr StaticArray<GraphPassIdentity, PASS_COUNT> PASSES{{
    { .Name = {"visibility", 10} },
    { .Name = {"resolve", 7} },
    { .Name = {"image", 5} },
    { .Name = {"export", 6}, .IsOutput = true },
}};
constexpr StaticArray<GraphVersionUse, USE_COUNT> USES{{
    { .Pass = VISIBILITY, .Resource = 0, .Write = 1 },
    { .Pass = RESOLVE, .Resource = 0, .Read = 1 },
    { .Pass = RESOLVE, .Resource = HISTORY, .Read = 0, .Write = 1 },
    { .Pass = RESOLVE, .Resource = 2, .Write = 1 },
    { .Pass = OUTPUT, .Resource = 2, .Read = 1 },
    { .Pass = OUTPUT, .Resource = COLOR, .Write = 1 },
    { .Pass = EXPORT, .Resource = COLOR, .Read = 1 },
}};

template <typename Value>
Value Read(BorrowedView<const uint8> bytes, usize index) noexcept
{
    Value result{};
    std::memcpy(&result, &bytes[index * sizeof(Value)], sizeof(Value));
    return result;
}

template <typename Value>
void Write(BorrowedView<uint8> bytes, usize index, Value value) noexcept
{
    std::memcpy(&bytes[index * sizeof(Value)], &value, sizeof(Value));
}

inline bool TestVisibility(const GraphFramePass& pass) noexcept
{
    const BorrowedView<uint8> output = pass.Slots[0].Write;
    for (usize x = 0; x < output.GetSize() / sizeof(uint32); ++x)
    {
        Write<uint32>(output, x, x + 1 < BACK_DEPTH ? 1 : 2);
    }
    return true;
}

// Each sample retains bits that would disappear if the history were narrowed to float.
inline bool ResolveBinary64(const GraphFramePass& pass) noexcept
{
    const BorrowedView<const GraphFrameSlot> slots = pass.Slots;
    for (usize x = 0; x < slots[0].Read.GetSize() / sizeof(uint32); ++x)
    {
        const float64 previous = Read<float64>(slots[1].Read, x);
        const uint32 surface = Read<uint32>(slots[0].Read, x);
        const float64 sample = 1.0 + static_cast<float64>(surface) * LOW;
        const float64 accumulated = previous + sample;
        const float64 fraction = accumulated - static_cast<float64>(static_cast<uint32>(accumulated));
        Write(slots[2].Write, x, accumulated);
        Write(slots[3].Write, x, static_cast<uint32>(fraction / LOW));
    }
    return true;
}

inline bool EncodeImage(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < pass.Slots[1].Write.GetSize() / sizeof(uint32); ++x)
    {
        Write(pass.Slots[1].Write, x, OPAQUE | Read<uint32>(pass.Slots[0].Read, x) * GRAY);
    }
    return true;
}

inline const GraphPublishedCopy& GetVersion(const GraphFrameRunner& runner, uint32 resource)
{
    const BorrowedView<const GraphPublishedCopy> published = runner.GetPublished();
    usize index = 0;
    while (index < published.GetSize() && published[index].Version.Resource != resource)
    {
        ++index;
    }
    REQUIRE(index < published.GetSize());
    return published[index];
}

inline void PrepareFrameStorage(const GraphFrameRunner& runner,
                                const GraphSchedule& plan,
                                Array<GraphTransferBinding>& outBindings,
                                Array<Array<uint8>>& outRows)
{
    REQUIRE(outBindings.TryResize(plan.Copies.GetSize()) == true);
    REQUIRE(outRows.TryResize(plan.Copies.GetSize()) == true);
    for (usize index = 0; index < plan.Copies.GetSize(); ++index)
    {
        const GraphResidentCopy& copy = plan.Copies[index];
        GraphTransferBinding& binding = outBindings[index];
        binding.Generation = copy.Generation;
        if (copy.IsPriorHistory == true)
        {
            binding = GetVersion(runner, copy.Resource).Binding;
            continue;
        }
        Array<uint8>& bytes = outRows[index];
        REQUIRE(bytes.TryResize(static_cast<usize>(copy.Bytes), 0xcd) == true);
        if (plan.Inventory.Executors[copy.Owner].IsCpu == true)
        {
            binding.Host = {bytes.GetData(), bytes.GetSize()};
            continue;
        }
        rhi::RasterStatus status = rhi::CreateBuffer(plan.Inventory.Executors[copy.Owner].Device,
                                                     {rhi::BufferRole::Storage, bytes.GetSize()},
                                                     {bytes.GetData(), bytes.GetSize()},
                                                     binding.Buffer);
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
}

struct PlacementProbe final
{
    GraphPlacementCosts Costs{};
    GraphPlacementReport Report;
};

struct Frame final
{
    GraphSchedule Plan;
    Array<Array<uint8>> Rows;
    Array<GraphTransferBinding> Bindings;
    StaticArray<GraphFrameProgram, PASS_COUNT> Programs{{
        { .RunOrNull = TestVisibility },
        { .RunOrNull = ResolveBinary64 },
        { .RunOrNull = EncodeImage },
        {},
    }};

    void Prepare(const GraphFrameRunner& runner,
                 uint64 epoch,
                 bool shouldReset,
                 uint32 width = WIDTH,
                 rhi::DeviceHandle device = {},
                 uint64 revisionOverride = 0,
                 PlacementProbe* probeOrNull = nullptr)
    {
        const bool hasDevice = device != rhi::DeviceHandle{};
        Sha256Digest identity{};
        identity.Bytes[0] = static_cast<uint8>(width);
        constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = ~uint32{0} };
        constexpr GraphPassRequirements COMPUTE
        {
            .Requirements = PORTABLE,
            .Operation = GraphOperation::Compute,
            .HasCpuArtifact = true,
            .ArtifactMask = ~uint32{0},
        };
        StaticArray<GraphPassRequirements, PASS_COUNT> requirements{COMPUTE,
                                                                    COMPUTE,
                                                                    COMPUTE,
                                                                    { .Requirements = PORTABLE }};
        for (GraphPassRequirements& requirement : requirements)
        {
            requirement.LaunchSize[0] = width;
        }
        requirements[RESOLVE].Requirements.IsFloat64Required = true;
        requirements[RESOLVE].ArtifactMask = 0;
        GraphEligibility inventory;
        GraphExecutorRequest allowed{ .IsCpuAllowed = true };
        if (hasDevice == true)
        {
            allowed.Devices = {&device, 1};
        }
        REQUIRE(DescribeGraphExecutors({identity, PORTABLE, requirements}, allowed, inventory) ==
                GraphEligibilityStatus::Ready);
        const StaticArray<GraphStorageDescription, RESOURCE_COUNT> resources{{
            {{"visible", 7}, GraphStorage::Records, width, 1, sizeof(uint32)},
            {
                .Name = {"history", 7},
                .Format = GraphStorage::Records,
                .Width = width,
                .ElementBytes = sizeof(float64),
                .IsHistory = true,
            },
            {{"intensity", 9}, GraphStorage::Records, width, 1, sizeof(uint32)},
            {{"image", 5}, GraphStorage::Rgba8, width, 1, sizeof(uint32)},
        }};
        const GraphTopology topology
        {
            .Identity = identity,
            .Configuration = {"Default", 7},
            .Passes = PASSES,
            .Resources = resources,
            .Uses = USES,
        };
        constexpr uint32 FORMATS = GetGraphFormatBit(GraphStorage::Records) | GetGraphFormatBit(GraphStorage::Rgba8);
        constexpr StaticArray<GraphOwnerLimits, 2> OWNERS{{
            { .Generation = 1, .Bytes = LIMIT_BYTES, .Uploads = FORMATS, .Readbacks = FORMATS },
            { .Generation = 2, .Bytes = LIMIT_BYTES, .Uploads = FORMATS, .Readbacks = FORMATS },
        }};
        constexpr StaticArray<GraphPin, 2> PINS{{{PASSES[VISIBILITY].Name, GPU}, {PASSES[OUTPUT].Name, GPU}}};
        GraphScheduleRequest request
        {
            .Frame = {epoch, 1, 1, shouldReset},
            .DefaultOwner = HOST,
            .Owners = {OWNERS.GetData(), inventory.ExecutorCount},
            .StagingBytes = LIMIT_BYTES,
        };
        if (hasDevice == true)
        {
            request.Pins = PINS;
        }
        GraphInputVersion input;
        if (runner.GetPublished().IsEmpty() == false)
        {
            const GraphPublishedCopy& prior = GetVersion(runner, HISTORY);
            if (prior.Version.Width == width)
            {
                input = prior.DescribeInput();
                if (revisionOverride != 0)
                {
                    input.Revision = revisionOverride;
                }
                request.Inputs = {&input, 1};
            }
        }
        GraphPlanFailure failure;
        if (probeOrNull == nullptr)
        {
            REQUIRE(PlanGraphSchedule(topology, inventory, request, Plan, failure) == true);
        }
        else
        {
            // Keep the external host readback fixed while both compute kernels are movable.
            const GraphPin hostExport{PASSES[EXPORT].Name, HOST};
            request.Pins = {&hostExport, 1};
            const GraphExecutionRequest execution
            {
                .Placement = GraphPlacement::Automatic,
                .Allowed = allowed,
                .Schedule = request,
                .Costs = probeOrNull->Costs,
            };
            REQUIRE(PlanGraphExecution({identity, PORTABLE, requirements},
                                       topology,
                                       execution,
                                       Plan,
                                       probeOrNull->Report) == true);
            constexpr usize REPORT_BYTES = 8192;
            StaticArray<uint8, REPORT_BYTES> bytes{};
            usize size = 0;
            REQUIRE(WriteGraphExecution(topology, execution, Plan, probeOrNull->Report, bytes, size) == true);
            CHECK(size > 0);
            const Sha256Digest selected = Plan.Digest;
            REQUIRE(ReplayGraphSchedule(topology, inventory, request, Plan, failure) == true);
            CHECK(Plan.Digest == selected);
            const GraphPin changed{PASSES[VISIBILITY].Name, Plan.Passes[VISIBILITY].Owner == HOST ? GPU : HOST};
            request.Pins = {&changed, 1};
            CHECK(ReplayGraphSchedule(topology, inventory, request, Plan, failure) == false);
            CHECK(failure.Error == GraphPlanError::ConflictingPin);
            CHECK(Plan.Digest == selected);
        }
        PrepareFrameStorage(runner, Plan, Bindings, Rows);
    }

    Status Begin(GraphFrameRunner& inoutRunner) const noexcept
    {
        return inoutRunner.Begin(Plan, Programs, {Bindings.GetData(), Bindings.GetSize()});
    }
};

struct ExpectedFrame final
{
    uint64 Epoch = 0;
    uint32 Samples = 0;
    uint32 Width = WIDTH;
};

inline void CheckResult(const GraphFrameRunner& runner, ExpectedFrame expected)
{
    REQUIRE(runner.GetCommittedFrame().Frame == expected.Epoch);
    REQUIRE(runner.GetPublished().GetSize() == 2);
    const GraphPublishedCopy& history = GetVersion(runner, HISTORY);
    const GraphPublishedCopy& image = GetVersion(runner, COLOR);
    CHECK(history.Version.Revision == expected.Epoch);
    CHECK(image.Version.Revision == expected.Epoch);
    CHECK(history.Version.Width == expected.Width);
    CHECK(image.Version.Width == expected.Width);
    for (uint32 x = 0; x < expected.Width; ++x)
    {
        const uint32 intensity = (x + 1 < BACK_DEPTH ? 1U : 2U) * expected.Samples;
        CHECK(Read<uint32>(image.Binding.Host, x) == (OPAQUE | intensity * GRAY));
        CHECK(Read<float64>(history.Binding.Host, x) ==
              static_cast<float64>(expected.Samples) + static_cast<float64>(intensity) * LOW);
    }
}
} // namespace ludus::graphics::renderer::frame_tests
