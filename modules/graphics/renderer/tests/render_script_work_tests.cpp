#include "render_script_expose.h"
#include "renderer_script_sum.h"
#include "renderer_script_writes.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_script_work.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/runtime/render_script_staging/staging.hpp>

#include <bit>
#include <cstring>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;
namespace staging = ludus::runtime::render_script_staging;
using Status = rhi::RasterStatus;

// Not a multiple of the 1,024 elements per first-level workgroup, so the last tile is partial.
constexpr uint32 ELEMENTS = 5003;
constexpr usize TABLE_RECORDS = 8;
constexpr usize TABLE_FIELDS = 2;
constexpr usize RECORD_BYTES = TABLE_FIELDS * staging::WORD_BYTES;
constexpr usize TABLE_BYTES = TABLE_RECORDS * RECORD_BYTES;
constexpr usize INPUT_COUNT = 3;
constexpr usize INPUT_BLOCK_BYTES = staging::MAX_INPUTS * staging::WORD_BYTES;
constexpr usize VIEW_COUNT = 2;
constexpr uint32 EXPOSURE = 1;
constexpr uint32 SAMPLES = 2;
constexpr uint32 AUTO_EXPOSURE = 3;
constexpr uint32 TABLE = 10;
constexpr uint32 SUM = 20;
constexpr uint32 LUMINANCE_FEEDBACK = 30;
constexpr uint32 TABLE_RESOURCE = 1;
constexpr uint32 IMAGE_RESOURCE = 2;
constexpr uint32 SUM_RESOURCE = 3;
constexpr float32 AUTHORED_EXPOSURE = 1;
constexpr float32 AUTHORED_AUTO_EXPOSURE = 1;
constexpr float32 AUTHORED_WEIGHT = 1;
constexpr float64 KEY = 0.18;
constexpr float64 SUM_RELATIVE_TOLERANCE = 1e-5;
constexpr float64 MEAN_RELATIVE_TOLERANCE = 1e-4;
constexpr uint64 TIMEOUT = 30 * time::NANOSECONDS_PER_SECOND;
constexpr usize TIMED_RENDERS = 64;
constexpr usize PARAMETER_WORDS = 4;
constexpr usize CONSUMER_BINDINGS = 5;
constexpr usize CONSUMER_GROUP_SIZE = 64;
constexpr usize PERCENTILE_95 = 95;
constexpr usize PERCENT = 100;

constexpr staging::ValueType TABLE_LAYOUT[] = {staging::ValueType::Float32, staging::ValueType::UInt32};
constexpr uint32 SUM_READS[] = {IMAGE_RESOURCE};

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

struct Record
{
    float32 Weight = 0;
    uint32 Index = 0;
};
static_assert(sizeof(Record) == RECORD_BYTES);

// The authored plan: per-view exposure from the host, sample count, a feedback-driven auto exposure,
// one writable table range and one optional sum branch over the consumer's image.
struct Plan
{
    StaticArray<staging::InputDeclaration, INPUT_COUNT> Inputs{{
        {EXPOSURE,
         staging::ValueType::Float32,
         staging::HostType::Float32,
         staging::Conversion::Exact,
         static_cast<float64>(AUTHORED_EXPOSURE),
         staging::Producer::Host,
         false},
        {SAMPLES,
         staging::ValueType::UInt32,
         staging::HostType::UInt32,
         staging::Conversion::Exact,
         1,
         staging::Producer::Host,
         true},
        {AUTO_EXPOSURE,
         staging::ValueType::Float32,
         staging::HostType::Float64,
         staging::Conversion::RoundToNearest,
         static_cast<float64>(AUTHORED_AUTO_EXPOSURE),
         staging::Producer::Feedback,
         false},
    }};
    StaticArray<staging::RangeDeclaration, 1> Ranges{{
        {TABLE, TABLE_RESOURCE, TABLE_BYTES, 0, TABLE_RECORDS, {TABLE_LAYOUT, TABLE_FIELDS}, true, true},
    }};
    StaticArray<staging::BranchDeclaration, 1> Branches{{{SUM, {SUM_READS, 1}, SUM_RESOURCE}}};
    StaticArray<staging::FeedbackDeclaration, 1> Feedback{{
        {LUMINANCE_FEEDBACK, SUM, AUTO_EXPOSURE, staging::HostType::Float64, staging::ResetPolicy::KeepPrior},
    }};
    [[nodiscard]] staging::PlanDescription Get() const noexcept
    {
        return {{Inputs.GetData(), Inputs.GetSize()},
                {Ranges.GetData(), Ranges.GetSize()},
                {Branches.GetData(), Branches.GetSize()},
                {Feedback.GetData(), Feedback.GetSize()},
                staging::MAX_BATCH_BYTES};
    }
};

struct RhiSession final
{
    RhiSession() noexcept
    {
        rhi::Shutdown();
    }
    ~RhiSession() noexcept
    {
        rhi::Shutdown();
    }
    RhiSession(const RhiSession&) = delete;
    RhiSession& operator=(const RhiSession&) = delete;
};

template <typename Poll>
void WaitReady(rhi::DeviceHandle device, Poll poll)
{
    const uint64 start = time::NowTicks();
    Status status = poll();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

struct View
{
    rhi::BufferHandle Inputs{};
    rhi::BufferHandle Image{};
    rhi::BindingSetHandle Consumer{};
    renderer::RenderScriptSum Sum;
    renderer::RenderScriptUpload InputUpload;
};

struct RenderResult
{
    rhi::GraphReport Report{};
    bool HasSum = false;
    float32 Sum = 0;
    uint64 CpuNanoseconds = 0;
    float64 GpuNanoseconds = 0;
    usize Readbacks = 0;
    usize Executions = 0;
    bool AreSumPassesCulled = false;
    bool HasWriteToConsumerDependency = false;
    bool HasConsumerToTileDependency = false;
    bool HasTileToResultDependency = false;
};

class Fixture
{
public:
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderScriptPrograms Programs;
    rhi::RasterShaderHandle Shader{};
    rhi::BindingLayoutHandle Layout{};
    rhi::ComputePipelineHandle Pipeline{};
    rhi::BufferHandle Parameters{};
    rhi::BufferHandle Luminance{};
    rhi::BufferHandle Table{};
    renderer::RenderScriptUpload TableUpload;
    StaticArray<View, VIEW_COUNT> Views;
    StaticArray<float32, ELEMENTS> Scene{};

    // A compute-capable device, or SKIP without a Metal adapter.
    void Start()
    {
        rhi::DeviceDescription description;
        description.Required.Compute = true;
        description.EnableGpuTiming = true;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, Device, Surface);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:compute-storage] No Metal adapter");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::SetFrameTarget(Device, Surface, {8, 8, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
        REQUIRE(IsAccepted(Programs.Initialize(Device,
                                               ludus::shaders::renderer_script_writes::Compute(),
                                               ludus::shaders::renderer_script_sum::Compute())) == true);
        WaitReady(Device, [&]() noexcept { return Programs.Poll(); });
        const rhi::RasterShaderDescription expose = ludus::shaders::render_script_expose::Compute();
        REQUIRE(IsAccepted(rhi::CreateBindingLayout(Device, expose.Bindings, Layout)) == true);
        REQUIRE(IsAccepted(rhi::CreateRasterShader(Device, expose, Shader)) == true);
        WaitReady(Device, [&]() noexcept {
            const Status shader = rhi::GetStatus(Device, Shader);
            return shader == Status::Ready ? rhi::GetStatus(Device, Layout) : shader;
        });
        REQUIRE(IsAccepted(rhi::CreateComputePipeline(Device, {Shader, Layout}, Pipeline)) == true);
        WaitReady(Device, [&]() noexcept { return rhi::GetStatus(Device, Pipeline); });

        for (usize i = 0; i < ELEMENTS; ++i)
        {
            // Smooth positive radiance with a few bright texels.
            Scene[i] = 0.25F + static_cast<float32>(i % 97) / 97.F + (i % 1000 == 0 ? 8.F : 0.F);
        }
        const StaticArray<uint32, PARAMETER_WORDS> parameters{{ELEMENTS, 0, 0, 0}};
        StaticArray<Record, TABLE_RECORDS> table{};
        for (Record& record : table)
        {
            record = {AUTHORED_WEIGHT, 0};
        }
        StaticArray<float32, staging::MAX_INPUTS> inputs{};
        inputs[0] = AUTHORED_EXPOSURE;
        inputs[2] = AUTHORED_AUTO_EXPOSURE;
        Parameters = CreateStorage(parameters.GetData(), sizeof(parameters));
        Luminance = CreateStorage(Scene.GetData(), sizeof(Scene));
        Table = CreateStorage(table.GetData(), sizeof(table));
        Array<float32> zeros;
        REQUIRE(zeros.TryResize(ELEMENTS, 0.F) == true);
        for (View& view : Views)
        {
            // The input block starts at the authored values, uint32 sample count included.
            uint32 samples = 1;
            std::memcpy(&inputs[1], &samples, sizeof(samples));
            view.Inputs = CreateStorage(inputs.GetData(), sizeof(inputs));
            view.Image = CreateStorage(zeros.GetData(), ELEMENTS * sizeof(float32));
        }
        for (View& view : Views)
        {
            const StaticArray<rhi::RasterBindingResource, CONSUMER_BINDINGS> resources{{
                {0, Parameters, 0, PARAMETER_WORDS * sizeof(uint32)},
                {1, view.Inputs, 0, INPUT_BLOCK_BYTES},
                {2, Luminance, 0, ELEMENTS * sizeof(float32)},
                {3, Table, 0, TABLE_BYTES},
                {4, view.Image, 0, ELEMENTS * sizeof(float32)},
            }};
            REQUIRE(
                IsAccepted(
                    rhi::CreateBindingSet(Device, Layout, {resources.GetData(), resources.GetSize()}, view.Consumer)) ==
                true);
            WaitReady(Device, [&]() noexcept { return rhi::GetStatus(Device, view.Consumer); });
            REQUIRE(IsAccepted(view.Sum.Initialize(Programs, view.Image, ELEMENTS)) == true);
            WaitReady(Device, [&]() noexcept { return view.Sum.Poll(); });
        }
    }

    void Stop() noexcept
    {
        for (View& view : Views)
        {
            view.Sum.Reset();
            view.InputUpload.Reset();
            static_cast<void>(rhi::Destroy(Device, view.Consumer));
            static_cast<void>(rhi::Destroy(Device, view.Inputs));
            static_cast<void>(rhi::Destroy(Device, view.Image));
        }
        TableUpload.Reset();
        static_cast<void>(rhi::Destroy(Device, Parameters));
        static_cast<void>(rhi::Destroy(Device, Luminance));
        static_cast<void>(rhi::Destroy(Device, Table));
        static_cast<void>(rhi::Destroy(Device, Pipeline));
        static_cast<void>(rhi::Destroy(Device, Layout));
        static_cast<void>(rhi::Destroy(Device, Shader));
        Programs.Reset();
    }

    rhi::BufferHandle CreateStorage(const void* bytes, usize size)
    {
        rhi::BufferHandle buffer;
        REQUIRE(IsAccepted(rhi::CreateBuffer(Device,
                                             {rhi::BufferRole::Storage, size},
                                             {static_cast<const uint8*>(bytes), size},
                                             buffer)) == true);
        WaitReady(Device, [&]() noexcept { return rhi::GetStatus(Device, buffer); });
        return buffer;
    }

    void ReadFloats(rhi::BufferHandle buffer, usize count, float32* outValues)
    {
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestBufferReadback(Device, buffer, 0, count * sizeof(float32), ticket) == Status::Pending);
        WaitReady(Device, [&]() noexcept { return rhi::GetStatus(Device, ticket); });
        REQUIRE(rhi::CopyReadback(Device, ticket, reinterpret_cast<uint8*>(outValues), count * sizeof(float32)) ==
                Status::Ready);
        REQUIRE(rhi::Release(Device, ticket) == Status::Ready);
    }

    // One logical render of one view: optional staged uploads, the consumer and the optional sum,
    // all in one ordered graph and one submission. A null stage is the static control.
    void Render(usize viewIndex, const staging::Stage* stageOrNull, RenderResult& outResult)
    {
        View& view = Views[viewIndex];
        outResult = RenderResult{};
        const uint64 start = time::NowTicks();
        bool hasInputUpload = false;
        bool hasTableUpload = false;
        bool isSumRequested = false;
        if (stageOrNull != nullptr)
        {
            const staging::Stage& stage = *stageOrNull;
            StaticArray<uint32, staging::MAX_INPUTS> words{};
            for (usize i = 0; i < stage.Inputs.GetSize(); ++i)
            {
                words[i] = stage.Inputs[i].Bits;
            }
            if (stage.HasInputChanges == true)
            {
                const renderer::RenderScriptSegment segment{
                    0,
                    {reinterpret_cast<const uint8*>(words.GetData()), stage.Inputs.GetSize() * sizeof(uint32)}};
                REQUIRE(IsAccepted(view.InputUpload.Prepare(Programs, view.Inputs, INPUT_BLOCK_BYTES, {&segment, 1})) ==
                        true);
                hasInputUpload = true;
            }
            StaticArray<renderer::RenderScriptSegment, staging::MAX_RANGES> segments{};
            usize segmentCount = 0;
            for (const staging::StagedRange& range : stage.Ranges)
            {
                REQUIRE(range.Resource == TABLE_RESOURCE);
                segments[segmentCount] = {range.Offset, {stage.Bytes.GetDataOrNull() + range.Data, range.Bytes}};
                ++segmentCount;
            }
            if (segmentCount > 0)
            {
                REQUIRE(
                    IsAccepted(TableUpload.Prepare(Programs, Table, TABLE_BYTES, {segments.GetData(), segmentCount})) ==
                    true);
                hasTableUpload = true;
            }
            for (const uint32 branch : stage.Branches)
            {
                isSumRequested = isSumRequested || branch == SUM;
            }
            if (hasInputUpload == true)
            {
                WaitReady(Device, [&]() noexcept { return view.InputUpload.Poll(); });
            }
            if (hasTableUpload == true)
            {
                WaitReady(Device, [&]() noexcept { return TableUpload.Poll(); });
            }
        }

        rhi::OrderedGraph graph;
        REQUIRE(rhi::CreateOrderedGraph(Device, graph) == Status::Ready);
        rhi::GraphVersion parameters;
        rhi::GraphVersion inputs;
        rhi::GraphVersion luminance;
        rhi::GraphVersion table;
        rhi::GraphVersion image;
        REQUIRE(rhi::ImportGraphBuffer(Device, graph, Parameters, parameters) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(Device, graph, view.Inputs, inputs) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(Device, graph, Luminance, luminance) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(Device, graph, Table, table) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(Device, graph, view.Image, image) == Status::Ready);
        uint32 passCount = 0;
        uint32 inputWritePass = rhi::GRAPH_EXTERNAL_INDEX;
        uint32 tableWritePass = rhi::GRAPH_EXTERNAL_INDEX;
        if (hasInputUpload == true)
        {
            REQUIRE(view.InputUpload.Append(graph, inputs, inputs) == Status::Ready);
            inputWritePass = passCount++;
        }
        if (hasTableUpload == true)
        {
            const rhi::GraphVersion read = table;
            REQUIRE(TableUpload.Append(graph, read, table) == Status::Ready);
            tableWritePass = passCount++;
            // A second producer of the version the first write read is rejected and leaves the graph intact.
            rhi::GraphVersion duplicate;
            CHECK(TableUpload.Append(graph, read, duplicate) == Status::InvalidDescription);
        }
        rhi::GraphVersion exposed;
        REQUIRE(rhi::NextGraphVersion(Device, graph, image, exposed) == Status::Ready);
        const StaticArray<rhi::GraphUse, CONSUMER_BINDINGS> uses{{
            {parameters,
             rhi::GraphAccessMode::StorageRead,
             0,
             PARAMETER_WORDS * sizeof(uint32),
             rhi::RasterVisibility::Compute},
            {inputs, rhi::GraphAccessMode::StorageRead, 0, INPUT_BLOCK_BYTES, rhi::RasterVisibility::Compute},
            {luminance,
             rhi::GraphAccessMode::StorageRead,
             0,
             ELEMENTS * sizeof(float32),
             rhi::RasterVisibility::Compute},
            {table, rhi::GraphAccessMode::StorageRead, 0, TABLE_BYTES, rhi::RasterVisibility::Compute},
            {exposed,
             rhi::GraphAccessMode::StorageReadWrite,
             0,
             ELEMENTS * sizeof(float32),
             rhi::RasterVisibility::Compute},
        }};
        const rhi::ComputeDispatch dispatch{Pipeline,
                                            view.Consumer,
                                            {static_cast<uint32>((ELEMENTS - 1) / CONSUMER_GROUP_SIZE + 1), 1, 1}};
        rhi::GraphPassDescription pass;
        pass.Name = "Expose";
        pass.Dispatch = &dispatch;
        pass.Uses = uses.GetData();
        pass.UseCount = uses.GetSize();
        REQUIRE(rhi::AddGraphPass(Device, graph, pass) == Status::Ready);
        const uint32 consumerPass = passCount++;
        REQUIRE(rhi::AddGraphRoot(Device, graph, exposed, rhi::GraphRoot::Export) == Status::Ready);
        uint32 tilePass = rhi::GRAPH_EXTERNAL_INDEX;
        uint32 resultPass = rhi::GRAPH_EXTERNAL_INDEX;
        if (stageOrNull != nullptr)
        {
            // The branch is always compiled; only a requested render roots its result.
            rhi::GraphVersion result;
            REQUIRE(view.Sum.Append(graph, exposed, result) == Status::Ready);
            tilePass = passCount++;
            resultPass = passCount++;
            if (isSumRequested == true)
            {
                REQUIRE(rhi::AddGraphRoot(Device, graph, result, rhi::GraphRoot::Readback) == Status::Ready);
            }
        }
        REQUIRE(rhi::CompileOrderedGraph(Device, graph, outResult.Report) == Status::Ready);
        for (uint32 i = 0; i < outResult.Report.DependencyCount; ++i)
        {
            rhi::GraphDependency dependency;
            REQUIRE(rhi::GetGraphDependency(Device, graph, i, dependency) == Status::Ready);
            if (dependency.Hazard != rhi::GraphHazard::ReadAfterWrite)
            {
                continue;
            }
            outResult.HasWriteToConsumerDependency =
                outResult.HasWriteToConsumerDependency ||
                ((dependency.Before == tableWritePass || dependency.Before == inputWritePass) &&
                 dependency.After == consumerPass);
            outResult.HasConsumerToTileDependency = outResult.HasConsumerToTileDependency ||
                                                    (dependency.Before == consumerPass && dependency.After == tilePass);
            outResult.HasTileToResultDependency = outResult.HasTileToResultDependency ||
                                                  (dependency.Before == tilePass && dependency.After == resultPass);
        }
        if (tilePass != rhi::GRAPH_EXTERNAL_INDEX)
        {
            rhi::GraphPassDiagnostic tile;
            rhi::GraphPassDiagnostic result;
            REQUIRE(rhi::GetGraphPassDiagnostic(Device, graph, tilePass, tile) == Status::Ready);
            REQUIRE(rhi::GetGraphPassDiagnostic(Device, graph, resultPass, result) == Status::Ready);
            outResult.AreSumPassesCulled = tile.Culled == true && result.Culled == true;
        }
        REQUIRE(rhi::ArmGpuTiming(Device) == Status::Ready);
        rhi::SubmissionToken completion;
        Status executed = rhi::ExecuteOrderedGraph(Device, Surface, graph, completion);
        while (executed == Status::NotReady && time::NowTicks() - start < TIMEOUT)
        {
            executed = rhi::ExecuteOrderedGraph(Device, Surface, graph, completion);
        }
        REQUIRE(executed == Status::Ready);
        ++outResult.Executions;
        outResult.CpuNanoseconds = time::NowTicks() - start;
        WaitReady(Device, [&]() noexcept { return rhi::GetStatus(Device, completion); });
        // Uploads are per render: release their staged words once the submission completed.
        view.InputUpload.Reset();
        TableUpload.Reset();
        rhi::GpuTiming timing;
        WaitReady(Device, [&]() noexcept {
            const Status polled = rhi::GetGpuTiming(Device, timing);
            return polled == Status::Ready && timing.State == rhi::GpuTimingState::Pending ? Status::Pending : polled;
        });
        outResult.GpuNanoseconds = timing.State == rhi::GpuTimingState::Available ? timing.DurationNanoseconds : -1;
        if (isSumRequested == true)
        {
            // The only CPU transfer: one record, after the whole chain completed on the GPU.
            rhi::BufferHandle result;
            REQUIRE(view.Sum.GetResult(result) == Status::Ready);
            ReadFloats(result, 1, &outResult.Sum);
            outResult.HasSum = true;
            ++outResult.Readbacks;
        }
    }

    [[nodiscard]] float64
    SumExpected(float32 exposure, float32 autoExposure, const StaticArray<Record, TABLE_RECORDS>& table) const
    {
        float64 total = 0;
        for (usize i = 0; i < ELEMENTS; ++i)
        {
            total += static_cast<float64>(Scene[i] * exposure * autoExposure * table[i % TABLE_RECORDS].Weight);
        }
        return total;
    }
};

staging::Status Commit(staging::Stager& inoutStager, uint32 view, uint32 render, staging::Stage& outStage)
{
    const staging::Status begun = inoutStager.Begin(view, render);
    return begun == staging::Status::Ready ? inoutStager.Commit(outStage) : begun;
}

float32 GetInput(const staging::Stage& stage, uint32 input)
{
    for (const staging::StagedInput& staged : stage.Inputs)
    {
        if (staged.Input == input)
        {
            float32 value = 0;
            std::memcpy(&value, &staged.Bits, sizeof(value));
            return value;
        }
    }
    FAIL("missing input");
    return 0;
}

// Number of elements whose float32 bits differ; the comparisons below are bitwise, not by value.
usize CountDifferentBits(const Array<float32>& left, const Array<float32>& right)
{
    REQUIRE(left.GetSize() == right.GetSize());
    usize differing = 0;
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        differing += std::bit_cast<uint32>(left[i]) == std::bit_cast<uint32>(right[i]) ? 0 : 1;
    }
    return differing;
}

struct Percentiles
{
    float64 Median = 0;
    float64 Upper = 0;
};

Percentiles GetPercentiles(Array<float64>& inoutValues)
{
    REQUIRE(inoutValues.IsEmpty() == false);
    Sort(inoutValues.GetData(), inoutValues.GetSize(), [](float64 left, float64 right) noexcept {
        return left < right;
    });
    return {inoutValues[inoutValues.GetSize() / 2], inoutValues[(inoutValues.GetSize() - 1) * PERCENTILE_95 / PERCENT]};
}
} // namespace

TEST_CASE("Script writes reach their consumer and a requested sum stays on the GPU until one record",
          "[renderer][gpu][render-scripts]")
{
    const RhiSession session;
    Fixture fixture;
    fixture.Start();
    staging::Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), 1) == staging::Status::Ready);

    // Render 1 of view 1: per-view exposure, a table update and a requested sum in one graph.
    StaticArray<Record, TABLE_RECORDS> table{};
    for (usize i = 0; i < TABLE_RECORDS; ++i)
    {
        table[i] = {0.5F + 0.125F * static_cast<float32>(i), static_cast<uint32>(i)};
    }
    staging::Stage stage;
    REQUIRE(stager.Begin(1, 1) == staging::Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {staging::HostType::Float32, 2}, 1) == staging::Status::Ready);
    REQUIRE(stager.WriteRange(TABLE, 0, {reinterpret_cast<const uint8*>(table.GetData()), sizeof(table)}, 0) ==
            staging::Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == staging::Status::Ready);
    REQUIRE(stager.Commit(stage) == staging::Status::Ready);
    RenderResult first;
    fixture.Render(0, &stage, first);
    CHECK(first.Report.ComputePasses == 5);
    CHECK(first.HasWriteToConsumerDependency == true);
    CHECK(first.HasConsumerToTileDependency == true);
    CHECK(first.HasTileToResultDependency == true);
    CHECK(first.AreSumPassesCulled == false);
    CHECK(first.Executions == 1);
    CHECK(first.Readbacks == 1);
    REQUIRE(first.HasSum == true);
    const float64 expectedFirst = fixture.SumExpected(2, AUTHORED_AUTO_EXPOSURE, table);
    CHECK(math::Abs(static_cast<float64>(first.Sum) - expectedFirst) <= SUM_RELATIVE_TOLERANCE * expectedFirst);
    Array<float32> image;
    REQUIRE(image.TryResize(ELEMENTS, 0.F) == true);
    fixture.ReadFloats(fixture.Views[0].Image, ELEMENTS, image.GetData());
    usize mismatches = 0;
    for (usize i = 0; i < ELEMENTS; ++i)
    {
        const float32 expected = fixture.Scene[i] * 2.F * AUTHORED_AUTO_EXPOSURE * table[i % TABLE_RECORDS].Weight;
        mismatches += image[i] == expected ? 0 : 1;
    }
    CHECK(mismatches == 0);

    // View 2 renders the same frame with its own exposure and the shared table version.
    REQUIRE(stager.Begin(2, 1) == staging::Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {staging::HostType::Float32, 0.5}, 1) == staging::Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == staging::Status::Ready);
    REQUIRE(stager.Commit(stage) == staging::Status::Ready);
    RenderResult other;
    fixture.Render(1, &stage, other);
    REQUIRE(other.HasSum == true);
    const float64 expectedOther = fixture.SumExpected(0.5F, AUTHORED_AUTO_EXPOSURE, table);
    CHECK(math::Abs(static_cast<float64>(other.Sum) - expectedOther) <= SUM_RELATIVE_TOLERANCE * expectedOther);

    // Render 2 is admitted while render 1's summary is still on its way: it keeps the prior value.
    REQUIRE(Commit(stager, 1, 2, stage) == staging::Status::Ready);
    CHECK(GetInput(stage, AUTO_EXPOSURE) == AUTHORED_AUTO_EXPOSURE);
    CHECK(stage.Ranges.IsEmpty() == true);
    RenderResult pending;
    fixture.Render(0, &stage, pending);
    CHECK(pending.Report.ComputePasses == 1);
    CHECK(pending.AreSumPassesCulled == true);
    CHECK(pending.Readbacks == 0);

    // The completed summary of render 1 drives render 3 of the same view only.
    const float64 mean = static_cast<float64>(first.Sum) / ELEMENTS;
    const float64 autoExposure = KEY / mean;
    REQUIRE(stager.PublishFeedback(1, 1, LUMINANCE_FEEDBACK, {staging::HostType::Float64, autoExposure}) ==
            staging::Status::Ready);
    REQUIRE(stager.Begin(1, 3) == staging::Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == staging::Status::Ready);
    REQUIRE(stager.Commit(stage) == staging::Status::Ready);
    const float32 delivered = GetInput(stage, AUTO_EXPOSURE);
    CHECK(delivered == static_cast<float32>(autoExposure));
    CHECK(stage.ShouldResetSamples == false);
    RenderResult third;
    fixture.Render(0, &stage, third);
    CHECK(third.Report.ComputePasses == 4);
    REQUIRE(third.HasSum == true);
    const float64 expectedThird = fixture.SumExpected(2, delivered, table);
    CHECK(math::Abs(static_cast<float64>(third.Sum) - expectedThird) <= SUM_RELATIVE_TOLERANCE * expectedThird);
    // The adapted image has the requested mean luminance.
    CHECK(math::Abs(static_cast<float64>(third.Sum) / ELEMENTS - KEY) <= MEAN_RELATIVE_TOLERANCE * KEY);
    // A late or out-of-order result for the same view is rejected.
    CHECK(stager.PublishFeedback(1, 1, LUMINANCE_FEEDBACK, {staging::HostType::Float64, 1}) == staging::Status::Stale);
    REQUIRE(Commit(stager, 2, 2, stage) == staging::Status::Ready);
    CHECK(GetInput(stage, AUTO_EXPOSURE) == AUTHORED_AUTO_EXPOSURE);
    fixture.Stop();
}

TEST_CASE("Clean and unrequested renders match the static control and dispatch no script work",
          "[renderer][gpu][render-scripts]")
{
    const RhiSession session;
    Fixture fixture;
    fixture.Start();
    staging::Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), 1) == staging::Status::Ready);
    Array<float32> control;
    Array<float32> scripted;
    REQUIRE(control.TryResize(ELEMENTS, 0.F) == true);
    REQUIRE(scripted.TryResize(ELEMENTS, 0.F) == true);

    // The static control: the same consumer reading the authored inputs, without staging or a branch.
    RenderResult result;
    fixture.Render(0, nullptr, result);
    CHECK(result.Report.ComputePasses == 1);
    fixture.ReadFloats(fixture.Views[0].Image, ELEMENTS, control.GetData());

    // A script that stages the authored values produces the same bits.
    staging::Stage stage;
    StaticArray<Record, TABLE_RECORDS> authored{};
    for (Record& record : authored)
    {
        record = {AUTHORED_WEIGHT, 0};
    }
    REQUIRE(stager.Begin(1, 1) == staging::Status::Ready);
    REQUIRE(stager.WriteRange(TABLE, 0, {reinterpret_cast<const uint8*>(authored.GetData()), sizeof(authored)}, 0) ==
            staging::Status::Ready);
    REQUIRE(stager.Commit(stage) == staging::Status::Ready);
    fixture.Render(0, &stage, result);
    CHECK(result.Report.ComputePasses == 2);
    fixture.ReadFloats(fixture.Views[0].Image, ELEMENTS, scripted.GetData());
    CHECK(CountDifferentBits(control, scripted) == 0);

    // A rejected batch changes nothing on the GPU: no upload, no partial write.
    REQUIRE(stager.Begin(1, 2) == staging::Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {staging::HostType::Float32, 3}, 1) == staging::Status::Ready);
    CHECK(stager.WriteRange(TABLE,
                            TABLE_RECORDS,
                            {reinterpret_cast<const uint8*>(authored.GetData()), RECORD_BYTES},
                            1) == staging::Status::InvalidValue);
    CHECK(stager.Commit(stage) == staging::Status::InvalidValue);
    REQUIRE(Commit(stager, 1, 3, stage) == staging::Status::Ready);
    CHECK(stage.HasInputChanges == false);
    fixture.Render(0, &stage, result);
    fixture.ReadFloats(fixture.Views[0].Image, ELEMENTS, scripted.GetData());
    CHECK(CountDifferentBits(control, scripted) == 0);

    // A diagnostic-only request keeps samples and writes nothing but the branch's private result.
    REQUIRE(stager.Begin(1, 4) == staging::Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == staging::Status::Ready);
    REQUIRE(stager.Commit(stage) == staging::Status::Ready);
    CHECK(stage.ShouldResetSamples == false);
    CHECK(stage.Ranges.IsEmpty() == true);
    CHECK(stage.HasInputChanges == false);
    fixture.Render(0, &stage, result);
    CHECK(result.Report.ComputePasses == 3);
    fixture.ReadFloats(fixture.Views[0].Image, ELEMENTS, scripted.GetData());
    CHECK(CountDifferentBits(control, scripted) == 0);

    // Timed comparison: static control, clean scripted renders, and scripted renders with the sum.
    Array<float64> controlCpu;
    Array<float64> controlGpu;
    Array<float64> cleanCpu;
    Array<float64> cleanGpu;
    Array<float64> branchCpu;
    Array<float64> branchGpu;
    uint32 render = 5;
    usize cleanDispatches = 0;
    usize culledBranches = 0;
    usize readbacks = 0;
    for (usize i = 0; i < TIMED_RENDERS; ++i)
    {
        fixture.Render(0, nullptr, result);
        REQUIRE(controlCpu.TryAdd(static_cast<float64>(result.CpuNanoseconds)) == true);
        REQUIRE(controlGpu.TryAdd(result.GpuNanoseconds) == true);

        const uint64 start = time::NowTicks();
        REQUIRE(Commit(stager, 1, render, stage) == staging::Status::Ready);
        const uint64 staged = time::NowTicks() - start;
        ++render;
        fixture.Render(0, &stage, result);
        cleanDispatches += result.Report.ComputePasses;
        culledBranches += result.AreSumPassesCulled == true ? 1 : 0;
        readbacks += result.Readbacks;
        REQUIRE(cleanCpu.TryAdd(static_cast<float64>(result.CpuNanoseconds + staged)) == true);
        REQUIRE(cleanGpu.TryAdd(result.GpuNanoseconds) == true);

        REQUIRE(stager.Begin(1, render) == staging::Status::Ready);
        REQUIRE(stager.RequestBranch(SUM) == staging::Status::Ready);
        REQUIRE(stager.Commit(stage) == staging::Status::Ready);
        ++render;
        fixture.Render(0, &stage, result);
        REQUIRE(branchCpu.TryAdd(static_cast<float64>(result.CpuNanoseconds)) == true);
        REQUIRE(branchGpu.TryAdd(result.GpuNanoseconds) == true);
        readbacks += result.Readbacks;
    }
    // Clean renders dispatch exactly the static control's single consumer pass and cull the branch.
    CHECK(cleanDispatches == TIMED_RENDERS);
    CHECK(culledBranches == TIMED_RENDERS);
    CHECK(readbacks == TIMED_RENDERS);
    CHECK(stager.GetReport().CleanRenders >= TIMED_RENDERS);
    const Percentiles staticCpu = GetPercentiles(controlCpu);
    const Percentiles scriptedCpu = GetPercentiles(cleanCpu);
    const Percentiles summedCpu = GetPercentiles(branchCpu);
    const Percentiles staticGpu = GetPercentiles(controlGpu);
    const Percentiles scriptedGpu = GetPercentiles(cleanGpu);
    const Percentiles summedGpu = GetPercentiles(branchGpu);
    WARN("owner-thread microseconds p50/p95 (stage, build, compile, submit): static "
         << staticCpu.Median / 1e3 << "/" << staticCpu.Upper / 1e3 << ", clean script " << scriptedCpu.Median / 1e3
         << "/" << scriptedCpu.Upper / 1e3 << ", script with sum " << summedCpu.Median / 1e3 << "/"
         << summedCpu.Upper / 1e3);
    WARN("GPU frame microseconds p50/p95 (negative = unavailable): static "
         << staticGpu.Median / 1e3 << "/" << staticGpu.Upper / 1e3 << ", clean script " << scriptedGpu.Median / 1e3
         << "/" << scriptedGpu.Upper / 1e3 << ", script with sum " << summedGpu.Median / 1e3 << "/"
         << summedGpu.Upper / 1e3);
    fixture.Stop();
}

TEST_CASE("Uploads copy their bytes and reject duplicate or out-of-range writers", "[renderer][gpu][render-scripts]")
{
    const RhiSession session;
    Fixture fixture;
    fixture.Start();
    StaticArray<uint32, 2> words{{1, 2}};
    const StaticArray<renderer::RenderScriptSegment, 2> overlapping{{
        {0, {reinterpret_cast<const uint8*>(words.GetData()), sizeof(words)}},
        {sizeof(uint32), {reinterpret_cast<const uint8*>(words.GetData()), sizeof(uint32)}},
    }};
    renderer::RenderScriptUpload upload;
    CHECK(
        upload.Prepare(fixture.Programs, fixture.Table, TABLE_BYTES, {overlapping.GetData(), overlapping.GetSize()}) ==
        Status::InvalidDescription);
    const renderer::RenderScriptSegment outside{TABLE_BYTES,
                                                {reinterpret_cast<const uint8*>(words.GetData()), sizeof(uint32)}};
    CHECK(upload.Prepare(fixture.Programs, fixture.Table, TABLE_BYTES, {&outside, 1}) == Status::InvalidDescription);
    const renderer::RenderScriptSegment misaligned{2,
                                                   {reinterpret_cast<const uint8*>(words.GetData()), sizeof(uint32)}};
    CHECK(upload.Prepare(fixture.Programs, fixture.Table, TABLE_BYTES, {&misaligned, 1}) == Status::InvalidDescription);
    CHECK(upload.GetStagedBytes() == 0);
    renderer::RenderScriptSum sum;
    CHECK(sum.Initialize(fixture.Programs,
                         fixture.Luminance,
                         renderer::RENDER_SCRIPT_SUM_ELEMENTS_PER_GROUP * renderer::RENDER_SCRIPT_SUM_MAX_GROUPS + 1) ==
          Status::CapacityExceeded);
    fixture.Stop();
}
