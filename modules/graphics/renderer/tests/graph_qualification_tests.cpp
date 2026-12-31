#include "graph_aperture.h"
#include "graph_frame_fixture.hpp"
#include "graph_output.h"
#include "graph_ray.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>

namespace ludus::graphics::renderer::frame_tests
{
namespace
{
// Same two coherent sources as the single-device optical_path control.
// Rays carry exact transverse squared distances in receiver spacings.
constexpr uint32 RECEIVERS = 64;
constexpr uint32 LEFT_SOURCE = 16;
constexpr uint32 RIGHT_SOURCE = 48;
constexpr float64 SPACING_WORLD = 1.0 / 4096;
constexpr float64 DISTANCE_WORLD = 64;
constexpr float64 WAVELENGTH_WORLD = 550e-9;
constexpr float64 POWER_TOLERANCE = 1e-6;
constexpr float64 CHANNEL_MAXIMUM = 255;
constexpr usize FRAME_COUNT = 4;
constexpr uint32 SECOND_GPU = 2;
constexpr usize DEVICE_COUNT = 2;
constexpr usize OWNER_COUNT = 3;
constexpr uint32 APERTURE = 0;
constexpr uint32 LEFT_RAY = 1;
constexpr uint32 RIGHT_RAY = 2;
constexpr uint32 DIFFRACTION = 3;
constexpr uint32 IMAGE = 4;
constexpr uint32 READBACK = 5;
constexpr usize OPERATIONS = 6;
constexpr uint32 RIGHT_DISTANCE = 3;
constexpr uint32 INTENSITY = 5;
constexpr uint32 ACCUMULATION = 4;
constexpr uint32 FINAL_IMAGE = 6;
constexpr usize RECORDS = 7;
constexpr usize EDGES = 13;

struct Sample final
{
    uint32 Left;
    uint32 Right;
    float64 Power;
    float64 Sum;
};
static_assert(sizeof(Sample) == 2 * sizeof(uint32) + 2 * sizeof(float64));

bool PlaceSources(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < RECEIVERS; ++x)
    {
        Write(pass.Slots[0].Write, x, LEFT_SOURCE);
        Write(pass.Slots[1].Write, x, RIGHT_SOURCE);
    }
    return true;
}

bool TraceRay(const GraphFramePass& pass) noexcept
{
    for (uint32 x = 0; x < RECEIVERS; ++x)
    {
        const uint32 source = Read<uint32>(pass.Slots[0].Read, x);
        const uint32 offset = x < source ? source - x : x - source;
        Write(pass.Slots[1].Write, x, offset * offset);
    }
    return true;
}

float64 ComputeLength(uint32 squaredOffset) noexcept
{
    return math::Sqrt(DISTANCE_WORLD * DISTANCE_WORLD + squaredOffset * SPACING_WORLD * SPACING_WORLD);
}

float64 ComputePower(float64 differenceWorld) noexcept
{
    const float64 amplitude = math::Cos(math::kPi * differenceWorld / WAVELENGTH_WORLD);
    return amplitude * amplitude;
}

bool CombineRays(const GraphFramePass& pass) noexcept
{
    for (usize x = 0; x < RECEIVERS; ++x)
    {
        const uint32 left = Read<uint32>(pass.Slots[0].Read, x);
        const uint32 right = Read<uint32>(pass.Slots[1].Read, x);
        const float64 power = ComputePower(ComputeLength(left) - ComputeLength(right));
        const float64 sum = Read<Sample>(pass.Slots[2].Read, x).Sum + power;
        Write(pass.Slots[3].Write, x, Sample{left, right, power, sum});
        Write(pass.Slots[4].Write,
              x,
              static_cast<uint32>(CHANNEL_MAXIMUM * sum / static_cast<float64>(pass.Frame.Frame)));
    }
    return true;
}

constexpr StaticArray<GraphPassIdentity, OPERATIONS> NAMES{{
    { .Name = {"aperture", 8} },
    { .Name = {"left", 4} },
    { .Name = {"right", 5} },
    { .Name = {"diffraction", 11} },
    { .Name = {"image", 5} },
    { .Name = {"readback", 8}, .IsOutput = true },
}};
constexpr StaticArray<GraphStorageDescription, RECORDS> STORAGE{{
    {{"first", 5}, GraphStorage::Records, RECEIVERS, 1, sizeof(uint32)},
    {{"second", 6}, GraphStorage::Records, RECEIVERS, 1, sizeof(uint32)},
    {{"leftRay", 7}, GraphStorage::Records, RECEIVERS, 1, sizeof(uint32)},
    {{"rightRay", 8}, GraphStorage::Records, RECEIVERS, 1, sizeof(uint32)},
    {
        .Name = {"sum", 3},
        .Format = GraphStorage::Records,
        .Width = RECEIVERS,
        .ElementBytes = sizeof(Sample),
        .IsHistory = true,
    },
    {{"intensity", 9}, GraphStorage::Records, RECEIVERS, 1, sizeof(uint32)},
    {{"color", 5}, GraphStorage::Rgba8, RECEIVERS, 1, sizeof(uint32)},
}};
constexpr StaticArray<GraphVersionUse, EDGES> LINKS{{
    { .Pass = APERTURE, .Resource = 0, .Write = 1 },
    { .Pass = APERTURE, .Resource = 1, .Write = 1 },
    { .Pass = LEFT_RAY, .Resource = 0, .Read = 1 },
    { .Pass = LEFT_RAY, .Resource = 2, .Write = 1 },
    { .Pass = RIGHT_RAY, .Resource = 1, .Read = 1 },
    { .Pass = RIGHT_RAY, .Resource = RIGHT_DISTANCE, .Write = 1 },
    { .Pass = DIFFRACTION, .Resource = 2, .Read = 1 },
    { .Pass = DIFFRACTION, .Resource = RIGHT_DISTANCE, .Read = 1 },
    { .Pass = DIFFRACTION, .Resource = ACCUMULATION, .Read = 0, .Write = 1 },
    { .Pass = DIFFRACTION, .Resource = INTENSITY, .Write = 1 },
    { .Pass = IMAGE, .Resource = INTENSITY, .Read = 1 },
    { .Pass = IMAGE, .Resource = FINAL_IMAGE, .Write = 1 },
    { .Pass = READBACK, .Resource = FINAL_IMAGE, .Read = 1 },
}};

struct Setup final
{
    StaticArray<rhi::DeviceHandle, DEVICE_COUNT> Devices{};
    StaticArray<rhi::SurfaceHandle, DEVICE_COUNT> Surfaces{};
    rhi::RasterShaderDescription Aperture = shaders::graph_aperture::Compute();
    rhi::RasterShaderDescription Ray = shaders::graph_ray::Compute();
    rhi::RasterShaderDescription Output = shaders::graph_output::Compute();
};

struct OpticalFrame final
{
    GraphSchedule Plan;
    Array<GraphTransferBinding> Bindings;
    Array<Array<uint8>> Rows;
    StaticArray<GraphFrameProgram, OPERATIONS> Programs{{
        { .RunOrNull = PlaceSources },
        { .RunOrNull = TraceRay },
        { .RunOrNull = TraceRay },
        { .RunOrNull = CombineRays },
        { .RunOrNull = EncodeImage },
        {},
    }};
};

void PrepareOptics(const Setup& setup,
                   const GraphFrameRunner& runner,
                   usize count,
                   uint64 epoch,
                   bool canOverlap,
                   OpticalFrame& outFrame)
{
    constexpr GraphRequirements PORTABLE{ .CanRunOnCpu = true, .TargetMask = ~uint32{0} };
    constexpr GraphPassRequirements KERNEL
    {
        .Requirements = PORTABLE,
        .Operation = GraphOperation::Compute,
        .HasCpuArtifact = true,
        .ArtifactMask = ~uint32{0},
        .LaunchSize = {RECEIVERS, 1, 1},
    };
    StaticArray<GraphPassRequirements, OPERATIONS> requirements{KERNEL,
                                                                KERNEL,
                                                                KERNEL,
                                                                KERNEL,
                                                                KERNEL,
                                                                { .Requirements = PORTABLE }};
    requirements[DIFFRACTION].Requirements.IsFloat64Required = true;
    requirements[DIFFRACTION].ArtifactMask = 0;
    const GraphTopology topology
    {
        .Identity = {{RECEIVERS}},
        .Configuration = {"Optics", 6},
        .Passes = NAMES,
        .Resources = STORAGE,
        .Uses = LINKS,
    };
    GraphEligibility inventory;
    const GraphExecutorRequest allowed{ .IsCpuAllowed = true, .Devices = {setup.Devices.GetData(), count} };
    REQUIRE(DescribeGraphExecutors({topology.Identity, PORTABLE, requirements}, allowed, inventory) ==
            GraphEligibilityStatus::Ready);
    constexpr uint32 FORMATS = GetGraphFormatBit(GraphStorage::Records) | GetGraphFormatBit(GraphStorage::Rgba8);
    constexpr GraphOwnerLimits LIMITS
    {
        .Generation = 1,
        .Bytes = LIMIT_BYTES,
        .Uploads = FORMATS,
        .Readbacks = FORMATS,
    };
    constexpr StaticArray<GraphOwnerLimits, OWNER_COUNT> OWNERS{LIMITS, LIMITS, LIMITS};
    constexpr usize ASSIGNMENTS = 4;
    constexpr StaticArray<GraphPin, ASSIGNMENTS> PINS{{
        {NAMES[APERTURE].Name, GPU},
        {NAMES[LEFT_RAY].Name, GPU},
        {NAMES[IMAGE].Name, GPU},
        {NAMES[RIGHT_RAY].Name, SECOND_GPU},
    }};
    GraphScheduleRequest request
    {
        .Frame = {epoch, 1, 1, epoch == 1},
        .DefaultOwner = HOST,
        .CanOverlap = canOverlap,
        .Owners = {OWNERS.GetData(), inventory.ExecutorCount},
        .StagingBytes = LIMIT_BYTES,
    };
    GraphInputVersion previous;
    if (epoch > 1)
    {
        previous = GetVersion(runner, ACCUMULATION).DescribeInput();
        request.Inputs = {&previous, 1};
    }
    GraphPlanFailure failure;
    GraphSchedule& plan = outFrame.Plan;
    for (uint32 owner = GPU; owner <= count; ++owner)
    {
        const GraphPin rejected{NAMES[DIFFRACTION].Name, owner};
        request.Pins = {&rejected, 1};
        REQUIRE(PlanGraphSchedule(topology, inventory, request, plan, failure) == false);
        REQUIRE(failure.Error == GraphPlanError::Excluded);
        REQUIRE(failure.Pass == DIFFRACTION);
        const GraphExecutor& executor = inventory.Executors[owner];
        CHECK(failure.Exclusion ==
              (executor.Enabled.HasShaderFloat64 == true ? GraphExclusion::Artifact : GraphExclusion::Float64));
    }
    // The second ray stays on the CPU until another GPU owner is explicitly allowed.
    constexpr StaticArray<usize, OWNER_COUNT> PIN_COUNTS{0, ASSIGNMENTS - 1, ASSIGNMENTS};
    request.Pins = {PINS.GetData(), PIN_COUNTS[count]};
    REQUIRE(PlanGraphSchedule(topology, inventory, request, plan, failure) == true);
    const Sha256Digest digest = plan.Digest;
    REQUIRE(ReplayGraphSchedule(topology, inventory, request, plan, failure) == true);
    REQUIRE(plan.Digest == digest);
    const uint32 primary = count == 0 ? HOST : GPU;
    REQUIRE(plan.Passes[APERTURE].Owner == primary);
    REQUIRE(plan.Passes[LEFT_RAY].Owner == primary);
    REQUIRE(plan.Passes[RIGHT_RAY].Owner == (count == DEVICE_COUNT ? SECOND_GPU : HOST));
    REQUIRE(plan.Passes[DIFFRACTION].Owner == HOST);
    REQUIRE(plan.Passes[IMAGE].Owner == primary);
    REQUIRE(plan.Passes[READBACK].Owner == HOST);
    for (uint32 pass : plan.Order)
    {
        const uint32 owner = plan.Passes[pass].Owner;
        if (owner == HOST)
        {
            continue;
        }
        outFrame.Programs[pass] =
        {
            .ComputeOrNull = pass == IMAGE      ? &setup.Output
                             : pass == APERTURE ? &setup.Aperture
                                                : &setup.Ray,
            .Groups = {RECEIVERS, 1, 1},
            .Surface = setup.Surfaces[owner - 1],
            .Target = { .Width = RECEIVERS, .Height = 1, .ShouldPresentToSurface = false },
        };
    }
    PrepareFrameStorage(runner, plan, outFrame.Bindings, outFrame.Rows);
}

struct Snapshot final
{
    StaticArray<Sample, RECEIVERS> History{};
    StaticArray<uint32, RECEIVERS> Pixels{};
};

Snapshot CheckOptics(const GraphFrameRunner& runner)
{
    const BorrowedView<const uint8> history = GetVersion(runner, ACCUMULATION).Binding.Host;
    const BorrowedView<const uint8> pixels = GetVersion(runner, FINAL_IMAGE).Binding.Host;
    Snapshot snapshot;
    REQUIRE(history.GetSize() == sizeof(snapshot.History));
    REQUIRE(pixels.GetSize() == sizeof(snapshot.Pixels));
    std::memcpy(snapshot.History.GetData(), history.GetDataOrNull(), history.GetSize());
    std::memcpy(snapshot.Pixels.GetData(), pixels.GetDataOrNull(), pixels.GetSize());
    float64 worstNarrowing = 0;
    float64 worstError = 0;
    for (uint32 x = 0; x < RECEIVERS; ++x)
    {
        const Sample& sample = snapshot.History[x];
        const float64 left = static_cast<float64>(x) - LEFT_SOURCE;
        const float64 right = static_cast<float64>(x) - RIGHT_SOURCE;
        REQUIRE(sample.Left == left * left);
        REQUIRE(sample.Right == right * right);
        const float64 first = ComputeLength(sample.Left);
        const float64 second = ComputeLength(sample.Right);
        // Rationalize the difference to avoid subtracting nearly equal lengths.
        const float64 difference = (left - right) * (left + right) * SPACING_WORLD * SPACING_WORLD / (first + second);
        const float64 expected = 0.5 + 0.5 * math::Cos(math::kTau * difference / WAVELENGTH_WORLD);
        const float64 error = math::Abs(sample.Power - expected);
        REQUIRE(error <= POWER_TOLERANCE);
        worstError = math::Max(worstError, error);
        const float32 difference32 = static_cast<float32>(first) - static_cast<float32>(second);
        const float64 narrowed = ComputePower(static_cast<float64>(difference32));
        worstNarrowing = math::Max(worstNarrowing, math::Abs(narrowed - expected));
        float64 sum = 0;
        for (uint64 frame = 0; frame < runner.GetCommittedFrame().Frame; ++frame)
        {
            sum += sample.Power;
        }
        REQUIRE(sample.Sum == sum);
        const uint32 channel =
            static_cast<uint32>(CHANNEL_MAXIMUM * sum / static_cast<float64>(runner.GetCommittedFrame().Frame));
        REQUIRE(snapshot.Pixels[x] == (OPAQUE | channel * GRAY));
    }
    REQUIRE(worstNarrowing > 0.5);
    SUCCEED("power error=" << worstError << " narrowed error=" << worstNarrowing);
    return snapshot;
}

void CompareSnapshots(const Snapshot& reference, const Snapshot& actual)
{
    REQUIRE(std::memcmp(reference.History.GetData(), actual.History.GetData(), sizeof(reference.History)) == 0);
    REQUIRE(reference.Pixels == actual.Pixels);
}

void ReportFrame(const GraphFrameRunner& runner, const GraphSchedule& plan, uint64 elapsed)
{
    const BorrowedView<const GraphFrameInterval> intervals = runner.GetIntervals();
    REQUIRE(intervals.GetSize() == OPERATIONS);
    StaticArray<uint64, OPERATIONS> duration{};
    for (usize pass = 0; pass < READBACK; ++pass)
    {
        REQUIRE(intervals[pass].StartNanoseconds > 0);
        REQUIRE(intervals[pass].EndNanoseconds >= intervals[pass].StartNanoseconds);
        duration[pass] = intervals[pass].EndNanoseconds - intervals[pass].StartNanoseconds;
    }
    const GraphFrameInterval& left = intervals[LEFT_RAY];
    const GraphFrameInterval& right = intervals[RIGHT_RAY];
    const uint64 start =
        left.StartNanoseconds > right.StartNanoseconds ? left.StartNanoseconds : right.StartNanoseconds;
    const uint64 end = left.EndNanoseconds < right.EndNanoseconds ? left.EndNanoseconds : right.EndNanoseconds;
    const uint64 overlap = end > start ? end - start : 0;
    if (plan.CanOverlap == false)
    {
        REQUIRE(overlap == 0);
    }
    REQUIRE(intervals[DIFFRACTION].StartNanoseconds >= left.EndNanoseconds);
    REQUIRE(intervals[DIFFRACTION].StartNanoseconds >= right.EndNanoseconds);
    const GraphFrameReport report = runner.GetReport();
    const GraphTransferReport& transfers = report.Transfers;
    const uint64 longestRay = duration[LEFT_RAY] > duration[RIGHT_RAY] ? duration[LEFT_RAY] : duration[RIGHT_RAY];
    const uint64 rays = plan.CanOverlap == true ? longestRay : duration[LEFT_RAY] + duration[RIGHT_RAY];
    const uint64 critical = duration[APERTURE] + rays + duration[DIFFRACTION] + duration[IMAGE];
    REQUIRE(critical <= elapsed);
    const usize count = plan.Inventory.ExecutorCount - 1;
    constexpr uint64 ROW = RECEIVERS * sizeof(uint32);
    constexpr uint64 SINGLE_COPIES = 4;
    constexpr uint64 DUAL_COPIES = 5;
    constexpr StaticArray<uint64, OWNER_COUNT> COPIES{0, SINGLE_COPIES, DUAL_COPIES};
    const uint64 copies = COPIES[count];
    REQUIRE(transfers.LogicalBytes == copies * ROW);
    REQUIRE(transfers.StagedBytes == (copies + (count == 2 ? 1 : 0)) * ROW);
    // One upload for intensity plus the bridge upload only with two GPU owners.
    REQUIRE(transfers.Uploads == count);
    REQUIRE(transfers.Readbacks == transfers.StagedBytes / ROW - count);
    SUCCEED("optics owners=" << count << " concurrent=" << plan.CanOverlap << " frame=" << plan.Frame.Frame
                             << " wall=" << elapsed << " critical=" << critical << " aperture=" << duration[APERTURE]
                             << " left=" << duration[LEFT_RAY] << " right=" << duration[RIGHT_RAY] << " join="
                             << duration[DIFFRACTION] << " image=" << duration[IMAGE] << " overlap=" << overlap
                             << " logical=" << transfers.LogicalBytes << " staged=" << transfers.StagedBytes
                             << " host=" << plan.Peak.Owners[HOST] << " first=" << plan.Peak.Owners[GPU]
                             << " second=" << plan.Peak.Owners[SECOND_GPU] << " staging=" << plan.Peak.Staging);
}

using Series = StaticArray<Snapshot, FRAME_COUNT>;

Series RunOptics(const Setup& setup, usize count, bool canOverlap)
{
    // Double buffer host publications so each attempt keeps the last committed version alive.
    StaticArray<OpticalFrame, 2> frames;
    GraphFrameRunner runner;
    Series series;
    for (usize index = 0; index <= FRAME_COUNT; ++index)
    {
        const bool shouldCancel = index == FRAME_COUNT;
        const uint64 epoch = index + 1;
        CAPTURE(count, canOverlap, epoch);
        OpticalFrame& frame = frames[index % frames.GetSize()];
        frame = OpticalFrame{};
        PrepareOptics(setup, runner, count, epoch, canOverlap, frame);
        const GraphSchedule& plan = frame.Plan;
        if (epoch == 1 && count == 2)
        {
            const GraphAdapterRelation relation =
                CompareGraphAdapters(plan.Inventory.Executors[GPU], plan.Inventory.Executors[SECOND_GPU]);
            SUCCEED("Adapter relation " << static_cast<uint32>(relation));
        }
        time::Deadline deadline;
        constexpr uint64 TIMEOUT_SECONDS = LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS;
        REQUIRE(deadline.Arm(time::Now(), time::Seconds(TIMEOUT_SECONDS)) == time::TimeStatus::Ok);
        const uint64 start = time::NowTicks();
        Status status = runner.Begin(plan, frame.Programs, {frame.Bindings.GetData(), frame.Bindings.GetSize()});
        while (status == Status::Pending && deadline.IsExpired(time::Now()) == false)
        {
            const GraphFrameReport before = runner.GetReport();
            if (shouldCancel == true && (count == 0 || before.Submissions > 0))
            {
                break;
            }
            status = runner.Poll(plan.Frame);
            // Yield while waiting on asynchronous work, never between ready host passes.
            const GraphFrameReport after = runner.GetReport();
            if (status == Status::Pending && before.Completed == after.Completed &&
                before.Submissions == after.Submissions && before.Transfers.StagedBytes == after.Transfers.StagedBytes)
            {
                threading::YieldThread();
            }
        }
        const uint64 elapsed = time::NowTicks() - start;
        if (shouldCancel == true)
        {
            REQUIRE(status == Status::Pending);
            const uint64 cancelStart = time::NowTicks();
            status = runner.Cancel();
            while (status == Status::Draining && deadline.IsExpired(time::Now()) == false)
            {
                threading::YieldThread();
                status = runner.Poll(plan.Frame);
            }
            const uint64 drain = time::NowTicks() - cancelStart;
            REQUIRE(status == Status::Cancelled);
            REQUIRE(runner.GetCommittedFrame().Frame == FRAME_COUNT);
            CompareSnapshots(series.GetLast(), CheckOptics(runner));
            SUCCEED("cancel owners=" << count << " concurrent=" << canOverlap
                                     << " submissions=" << runner.GetReport().Submissions << " drain=" << drain);
        }
        else
        {
            CAPTURE(runner.GetReport().Pass, runner.GetReport().DeviceStatus, runner.GetReport().Transfers.Status);
            REQUIRE(status == Status::Committed);
            ReportFrame(runner, plan, elapsed);
            series[index] = CheckOptics(runner);
        }
        // Only host output and history survive this frame.
        for (usize copy = 0; copy < plan.Copies.GetSize(); ++copy)
        {
            const uint32 owner = plan.Copies[copy].Owner;
            if (owner != HOST)
            {
                REQUIRE(rhi::Destroy(setup.Devices[owner - 1], frame.Bindings[copy].Buffer) ==
                        rhi::RasterStatus::Ready);
            }
        }
    }
    for (usize index = 0; index < count; ++index)
    {
        rhi::StorageUsage usage;
        REQUIRE(rhi::GetStorageUsage(setup.Devices[index], usage) == rhi::RasterStatus::Ready);
        SUCCEED("storage owners=" << count << " concurrent=" << canOverlap << " device=" << index << " peakHost="
                                  << usage.PeakHostBytes << " peakResources=" << usage.PeakResourceBytes);
    }
    return series;
}

TEST_CASE("Fixed optical fork matches the CPU across admitted GPU owners",
          "[graph-qualification][reference-compute][gpu]")
{
    rhi::Shutdown();
    Setup setup;
    const Series host = RunOptics(setup, 0, false);
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    for (usize count = 1; count <= setup.Devices.GetSize(); ++count)
    {
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status = rhi::CreateDevice({},
                                                           { .Width = RECEIVERS, .Height = 1 },
                                                           description,
                                                           setup.Devices[count - 1],
                                                           setup.Surfaces[count - 1],
                                                           &failure);
        if (count == 1 && status != rhi::DeviceStatus::Ready &&
            (failure.Error == rhi::StartupError::AdapterUnavailable ||
             failure.Error == rhi::StartupError::InstanceUnavailable))
        {
            SKIP("[capability-unavailable:optical-graph] No native adapter");
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
        rhi::DeviceInfo info;
        REQUIRE(rhi::GetDeviceInfo(setup.Devices[count - 1], info) == rhi::DeviceStatus::Ready);
        if (count == 1)
        {
            // Preserve the selected backend's default on a single-adapter or software host.
            rhi::AdapterCatalog catalog;
            REQUIRE(rhi::GetAdapterCatalog(catalog) == rhi::AdapterStatus::Ready);
            SUCCEED("Reported adapters " << catalog.ReportedCount);
            for (usize index = 0; index < catalog.Count; ++index)
            {
                const rhi::AdapterInfo& adapter = catalog.Adapters[index];
                if (adapter.HasBackendBaseline == true &&
                    (adapter.Kind == rhi::AdapterKind::Discrete || adapter.Kind == rhi::AdapterKind::Integrated) &&
                    adapter.Identity.Bytes != info.Adapter.Identity.Bytes)
                {
                    description.Adapter = adapter.Identity;
                    break;
                }
            }
        }
        else if (description.Adapter.IsAutomatic() == false)
        {
            REQUIRE(info.Adapter.Identity == description.Adapter);
        }
        REQUIRE(info.Enabled.Compute == true);
        const rhi::DeviceFeatures& features = info.Enabled;
        SUCCEED(
            "owner=" << count << " name=" << info.Adapter.Name.GetData()
                     << " kind=" << static_cast<uint32>(info.Adapter.Kind)
                     << " backend=" << static_cast<uint32>(info.Adapter.Identity.Api) << " bytes="
                     << Catch::StringMaker<decltype(info.Adapter.Identity.Bytes)>::convert(info.Adapter.Identity.Bytes)
                     << " driver=" << info.Adapter.Identity.DriverId << " compute=" << features.Compute
                     << " binary64=" << features.HasShaderFloat64 << " ordered=" << features.OrderedRasterGraph
                     << " async=" << features.HasAsyncComputeQueue << " queries=" << features.RayQueries);
        const Series serial = RunOptics(setup, count, false);
        const Series concurrent = RunOptics(setup, count, true);
        for (usize index = 0; index < FRAME_COUNT; ++index)
        {
            CompareSnapshots(host[index], serial[index]);
            CompareSnapshots(serial[index], concurrent[index]);
        }
    }
    for (rhi::DeviceHandle& device : setup.Devices)
    {
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    }
    rhi::Shutdown();
}
} // namespace
} // namespace ludus::graphics::renderer::frame_tests
