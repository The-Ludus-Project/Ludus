#pragma once

#include "graph_frame_fixture.hpp"

#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

namespace ludus::graphics::renderer::frame_tests
{
constexpr uint32 SEED = 0;
constexpr uint32 LEFT = 1;
constexpr uint32 RIGHT = 2;
constexpr uint32 JOIN = 3;
constexpr usize FORK_USES = 8;
constexpr uint32 SECOND_GPU = 2;
constexpr usize FORK_OWNERS = 3;
constexpr uint32 LEFT_WEIGHT = 17;
constexpr uint32 SAMPLES_PER_PIXEL = 1U << 21;

inline bool SeedBranches(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < WIDTH; ++x)
    {
        Write(pass.Slots[0].Write, x, static_cast<uint32>(pass.Frame.Frame + x));
    }
    return true;
}

// Accumulate a power-of-two number of equal, exactly representable exposures.
// The long CPU branch performs independent work without sleeps or a device wait.
inline bool IntegrateExposure(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < WIDTH; ++x)
    {
        const float64 sample = static_cast<float64>(Read<uint32>(pass.Slots[0].Read, x)) / SAMPLES_PER_PIXEL;
        float64 value = 0;
        for (uint32 iteration = 0; iteration < SAMPLES_PER_PIXEL; ++iteration)
        {
            value += sample;
        }
        Write(pass.Slots[1].Write, x, static_cast<uint32>(value));
    }
    return true;
}

inline bool JoinBranches(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < WIDTH; ++x)
    {
        const uint32 first = Read<uint32>(pass.Slots[0].Read, x);
        const uint32 second = Read<uint32>(pass.Slots[1].Read, x);
        const uint32 previous = Read<uint32>(pass.Slots[2].Read, x);
        Write(pass.Slots[3].Write, x, previous + LEFT_WEIGHT * first + second);
    }
    return true;
}

struct ForkFrame final
{
    GraphSchedule Plan;
    Array<GraphTransferBinding> Bindings;
    Array<Array<uint8>> Rows;
    StaticArray<GraphFrameProgram, PASS_COUNT> Programs{{
        { .RunOrNull = SeedBranches },
        { .RunOrNull = IntegrateExposure },
        { .RunOrNull = EncodeImage },
        { .RunOrNull = JoinBranches },
    }};

    void Prepare(const GraphFrameRunner& runner,
                 uint64 epoch,
                 bool canOverlap,
                 BorrowedView<const rhi::DeviceHandle> devices,
                 BorrowedView<const rhi::SurfaceHandle> surfaces,
                 const rhi::RasterShaderDescription& shader)
    {
        REQUIRE(devices.GetSize() == surfaces.GetSize());
        REQUIRE(devices.GetSize() <= 2);
        const bool hasPair = devices.GetSize() == 2;
        const Sha256Digest identity{{static_cast<uint8>(hasPair == true ? 2 : 1)}};
        constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = ~uint32{0} };
        constexpr GraphPassRequirements KERNEL
        {
            .Requirements = PORTABLE,
            .Operation = GraphOperation::Compute,
            .HasCpuArtifact = true,
            .ArtifactMask = ~uint32{0},
            .LaunchSize = {WIDTH, 1, 1},
        };
        StaticArray<GraphPassRequirements, PASS_COUNT> requirements{KERNEL, KERNEL, KERNEL, KERNEL};
        if (hasPair == false)
        {
            requirements[LEFT].Requirements.IsFloat64Required = true;
            requirements[LEFT].ArtifactMask = 0;
        }
        GraphEligibility inventory;
        const GraphExecutorRequest allowed{ .IsCpuAllowed = true, .Devices = devices };
        REQUIRE(DescribeGraphExecutors({identity, PORTABLE, requirements}, allowed, inventory) ==
                GraphEligibilityStatus::Ready);

        constexpr StaticArray<GraphPassIdentity, PASS_COUNT> NAMES{{
            { .Name = {"seed", 4} },
            { .Name = {"left", 4} },
            { .Name = {"right", 5} },
            { .Name = {"join", 4} },
        }};
        constexpr StaticArray<GraphStorageDescription, RESOURCE_COUNT> RESOURCES{{
            {{"input", 5}, GraphStorage::Records, WIDTH, 1, sizeof(uint32)},
            {{"first", 5}, GraphStorage::Records, WIDTH, 1, sizeof(uint32)},
            {{"second", 6}, GraphStorage::Records, WIDTH, 1, sizeof(uint32)},
            {
                .Name = {"history", 7},
                .Format = GraphStorage::Records,
                .Width = WIDTH,
                .ElementBytes = sizeof(uint32),
                .IsHistory = true,
            },
        }};
        constexpr StaticArray<GraphVersionUse, FORK_USES> EDGES{{
            { .Pass = SEED, .Resource = SEED, .Write = 1 },
            { .Pass = LEFT, .Resource = SEED, .Read = 1 },
            { .Pass = LEFT, .Resource = LEFT, .Write = 1 },
            { .Pass = RIGHT, .Resource = SEED, .Read = 1 },
            { .Pass = RIGHT, .Resource = RIGHT, .Write = 1 },
            { .Pass = JOIN, .Resource = LEFT, .Read = 1 },
            { .Pass = JOIN, .Resource = RIGHT, .Read = 1 },
            { .Pass = JOIN, .Resource = JOIN, .Read = 0, .Write = 1 },
        }};
        const GraphTopology topology
        {
            .Identity = identity,
            .Configuration = {"Fork", 4},
            .Passes = NAMES,
            .Resources = RESOURCES,
            .Uses = EDGES,
        };
        constexpr uint32 FORMAT = GetGraphFormatBit(GraphStorage::Records);
        constexpr GraphOwnerLimits LIMITS
        {
            .Generation = 1,
            .Bytes = LIMIT_BYTES,
            .Uploads = FORMAT,
            .Readbacks = FORMAT,
        };
        constexpr StaticArray<GraphOwnerLimits, FORK_OWNERS> OWNERS{LIMITS, LIMITS, LIMITS};
        const StaticArray<GraphPin, 2> pins{
            {{NAMES[RIGHT].Name, hasPair == true ? SECOND_GPU : GPU}, {NAMES[LEFT].Name, GPU}}};
        GraphScheduleRequest request
        {
            .Frame = {epoch, 1, 1, runner.GetPublished().IsEmpty()},
            .DefaultOwner = HOST,
            .CanOverlap = canOverlap,
            .Pins = {pins.GetData(), devices.GetSize()},
            .Owners = {OWNERS.GetData(), inventory.ExecutorCount},
            .StagingBytes = LIMIT_BYTES,
        };
        GraphInputVersion input;
        if (request.Frame.ShouldResetHistory == false)
        {
            input = GetVersion(runner, JOIN).DescribeInput();
            request.Inputs = {&input, 1};
        }
        GraphPlanFailure failure;
        REQUIRE(PlanGraphSchedule(topology, inventory, request, Plan, failure) == true);
        for (const GraphPin& pin : request.Pins)
        {
            const uint32 index = pin.Owner == GPU && hasPair == true ? LEFT : RIGHT;
            Programs[index] =
            {
                .ComputeOrNull = &shader,
                .Groups = {WIDTH, 1, 1},
                .Surface = surfaces[pin.Owner - 1],
                .Target = { .Width = WIDTH, .Height = 1, .ShouldPresentToSurface = false },
            };
        }
        PrepareFrameStorage(runner, Plan, Bindings, Rows);
    }

    Status Begin(GraphFrameRunner& inoutRunner) const noexcept
    {
        return inoutRunner.Begin(Plan, Programs, {Bindings.GetData(), Bindings.GetSize()});
    }
};
} // namespace ludus::graphics::renderer::frame_tests
