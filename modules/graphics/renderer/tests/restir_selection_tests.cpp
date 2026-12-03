#include "restir_selection.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/prepared_categorical.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>
#include <limits>

#include <catch2/catch_test_macros.hpp>

// Native execution of the production batched emitter selector against known weights.
namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using rhi::RasterStatus;

constexpr uint64 TIMEOUT_NANOSECONDS = 10 * time::NANOSECONDS_PER_SECOND;
constexpr uint64 PREPARATION_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
// Per-request readback limit; well below the default 256 KiB transfer profile.
constexpr usize READBACK_CHUNK_BYTES = usize{64} * 1024;

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle, uint64 timeout = TIMEOUT_NANOSECONDS)
{
    const uint64 start = time::NowTicks();
    RasterStatus status = rhi::GetStatus(device, handle);
    while (status == RasterStatus::Pending && time::NowTicks() - start < timeout)
    {
        REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
        status = rhi::GetStatus(device, handle);
        threading::YieldThread();
    }
    REQUIRE(status == RasterStatus::Ready);
}

bool IsAccepted(RasterStatus status) noexcept
{
    return status == RasterStatus::Ready || status == RasterStatus::Pending;
}

float32 DecodeProbability(uint32 word) noexcept
{
    float32 probability = 0;
    std::memcpy(&probability, &word, sizeof(probability));
    return probability;
}

} // namespace

TEST_CASE("Batched emitter selection preserves PMFs, independent draws and shared weight evaluation",
          "[renderer][gpu][restir-selection][reference-compute]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    constexpr usize INVOCATION_COUNT = 5120;
    constexpr usize CANDIDATE_COUNT = 8;
    constexpr usize RECORDS_PER_INVOCATION = CANDIDATE_COUNT + 2;
    constexpr usize SCENARIO_COUNT = 8;
    constexpr usize WORDS_PER_RECORD = 4;
    constexpr usize RESULT_BYTES = INVOCATION_COUNT * RECORDS_PER_INVOCATION * WORDS_PER_RECORD * sizeof(uint32);
    constexpr usize GROUP_WIDTH = 64;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.RequiredProfile.Compute.MinStorageRange = RESULT_BYTES;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
#if !defined(LUDUS_REQUIRE_CATEGORICAL_GPU)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No native GPU adapter");
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(RESULT_BYTES, uint8{0}) == true);
    rhi::BufferHandle results;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = RESULT_BYTES },
                                         {bytes.GetData(), bytes.GetSize()},
                                         results)) == true);
    constexpr usize UPLOAD_COUNT = 2;
    constexpr float32 LEAST = std::numeric_limits<float32>::denorm_min();
    constexpr float32 MOST = std::numeric_limits<float32>::max();
    const float32 sparseWeights[] = {0, 1, 3, 0, 7};
    const float32 wideWeights[] = {LEAST, MOST, 0, MOST, LEAST};
    StaticArray<math::PreparedCategoricalTable, UPLOAD_COUNT> uploadTables;
    REQUIRE(math::TryPrepareCategorical(sparseWeights, uploadTables[0]) == math::MathStatus::Success);
    REQUIRE(math::TryPrepareCategorical(wideWeights, uploadTables[1]) == math::MathStatus::Success);
    const BorrowedView<const uint8> uploadBytes{reinterpret_cast<const uint8*>(uploadTables.GetData()),
                                                sizeof(math::PreparedCategoricalTable) * UPLOAD_COUNT};
    rhi::BufferHandle uploaded;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = uploadBytes.GetSize() },
                                         uploadBytes,
                                         uploaded)) == true);
    const rhi::RasterShaderDescription shader = ludus::shaders::restir_selection::Compute();
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
    WaitReady(device, results);
    WaitReady(device, uploaded);
    WaitReady(device, shaderHandle, PREPARATION_TIMEOUT_NANOSECONDS);
    WaitReady(device, layout);
    const rhi::RasterBindingResource resources[] = {
        { .Binding = 0, .Buffer = results, .Size = RESULT_BYTES },
        { .Binding = 1, .Buffer = uploaded, .Size = uploadBytes.GetSize() },
    };
    rhi::BindingSetHandle set;
    rhi::ComputePipelineHandle pipeline;
    REQUIRE(IsAccepted(rhi::CreateBindingSet(device, layout, resources, set)) == true);
    REQUIRE(IsAccepted(rhi::CreateComputePipeline(device, { .Shader = shaderHandle, .Layout = layout }, pipeline)) ==
            true);
    WaitReady(device, set);
    WaitReady(device, pipeline, PREPARATION_TIMEOUT_NANOSECONDS);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    rhi::GraphVersion original;
    rhi::GraphVersion version;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, results, original) == RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, original, version) == RasterStatus::Ready);
    rhi::GraphVersion uploadVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, uploaded, uploadVersion) == RasterStatus::Ready);
    const rhi::GraphUse uses[] = {
        {version, rhi::GraphAccessMode::StorageReadWrite, 0, RESULT_BYTES, rhi::RasterVisibility::Compute},
        {uploadVersion, rhi::GraphAccessMode::StorageRead, 0, uploadBytes.GetSize(), rhi::RasterVisibility::Compute},
    };
    const rhi::ComputeDispatch dispatch
    {
        .Pipeline = pipeline,
        .Bindings = set,
        .Groups = {INVOCATION_COUNT / GROUP_WIDTH, 1, 1},
    };
    rhi::GraphPassDescription pass;
    pass.Name = "batched emitter sampling";
    pass.Uses = uses;
    pass.UseCount = 2;
    pass.SideEffect = true;
    pass.Dispatch = &dispatch;
    REQUIRE(rhi::AddGraphPass(device, graph, pass) == RasterStatus::Ready);
    rhi::GraphReport graphReport;
    REQUIRE(rhi::CompileOrderedGraph(device, graph, graphReport) == RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, {16, 16, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    rhi::SubmissionToken completion;
    RasterStatus executed = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    const uint64 beginning = time::NowTicks();
    while (executed == RasterStatus::NotReady && time::NowTicks() - beginning < TIMEOUT_NANOSECONDS)
    {
        executed = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    }
    REQUIRE(executed == RasterStatus::Ready);
    WaitReady(device, completion);
    for (usize offset = 0; offset < RESULT_BYTES; offset += READBACK_CHUNK_BYTES)
    {
        const usize size = RESULT_BYTES - offset < READBACK_CHUNK_BYTES ? RESULT_BYTES - offset : READBACK_CHUNK_BYTES;
        rhi::ReadbackTicket ticket;
        RasterStatus status = rhi::RequestBufferReadback(device, results, offset, size, ticket);
        const uint64 start = time::NowTicks();
        while (status == RasterStatus::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
            status = rhi::GetStatus(device, ticket);
        }
        REQUIRE(status == RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, bytes.GetData() + offset, size) == RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
    }
    constexpr usize EMITTER_COUNT = 5;
    constexpr usize COMPARED_PATH_COUNT = 2;
    constexpr usize DRAWS_PER_PATH = INVOCATION_COUNT / SCENARIO_COUNT * CANDIDATE_COUNT;
    constexpr float32 PMF_TOLERANCE = 2e-6F;
    constexpr float32 TICKET_MASS = 1.0F / LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;
    StaticArray<StaticArray<uint32, EMITTER_COUNT>, COMPARED_PATH_COUNT> histograms{};
    StaticArray<uint32, COMPARED_PATH_COUNT> firstPairMatches{};
    StaticArray<float64, COMPARED_PATH_COUNT> estimates{};
    StaticArray<uint32, EMITTER_COUNT> wideHistogram{};
    StaticArray<uint32, EMITTER_COUNT> subnormalHistogram{};
    for (usize invocation = 0; invocation < INVOCATION_COUNT; ++invocation)
    {
        StaticArray<uint32, WORDS_PER_RECORD> summary{};
        const usize base = invocation * RECORDS_PER_INVOCATION * WORDS_PER_RECORD * sizeof(uint32);
        std::memcpy(summary.GetData(), bytes.GetData() + base, sizeof(summary));
        const usize scenario = invocation % SCENARIO_COUNT;
        const bool hasSamples = scenario == 0 || scenario == 4 || scenario == 5 || scenario == 6;
        const bool hasFailure = scenario == 2 || scenario == 3 || scenario == 7;
        REQUIRE(summary[0] == (hasSamples == true ? 1 : 0));
        REQUIRE(summary[1] == (hasFailure == true ? 1 : 0));
        // Geometric weight evaluation runs once per emitter, regardless of candidate count.
        REQUIRE(summary[3] == (scenario == 4 ? 17 : EMITTER_COUNT));
        REQUIRE(summary[2] == (hasSamples == false ? 0 : (scenario == 4 ? 3 : 1) * CANDIDATE_COUNT));

        const math::PreparedCategoricalTable& uploadedTable = uploadTables[invocation % UPLOAD_COUNT];
        uint32 firstEmitter = 0;
        for (usize candidate = 0; candidate < CANDIDATE_COUNT; ++candidate)
        {
            StaticArray<uint32, WORDS_PER_RECORD> selection{};
            std::memcpy(selection.GetData(),
                        bytes.GetData() + base + (candidate + 1) * sizeof(selection),
                        sizeof(selection));
            constexpr uint32 TICKET_STRIDE = 104729;
            const uint32 sampleIndex = static_cast<uint32>(invocation * CANDIDATE_COUNT + candidate);
            const uint32 ticket = candidate == 0 ? 0
                                  : candidate == 1
                                      ? LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT - 1
                                      : (sampleIndex * TICKET_STRIDE) % LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT;
            uint32 expectedIndex = 0;
            REQUIRE(uploadedTable.TrySelect(ticket, expectedIndex));
            REQUIRE(selection[2] == expectedIndex);
            CHECK(DecodeProbability(selection[3]) == uploadedTable.EvaluatePmf(expectedIndex));

            if (hasSamples == false)
            {
                continue;
            }
            const uint32 emitter = selection[0];
            REQUIRE(emitter < EMITTER_COUNT);
            const float32 probability = DecodeProbability(selection[1]);
            if (scenario == 5)
            {
                ++wideHistogram[emitter];
                REQUIRE(emitter != 2);
                const float32 expected = emitter == 1 || emitter == 3 ? 0.5F : TICKET_MASS;
                CHECK(math::Abs(probability - expected) < PMF_TOLERANCE);
                continue;
            }
            if (scenario == 6)
            {
                ++subnormalHistogram[emitter];
                REQUIRE(emitter < 2);
                CHECK(math::Abs(probability - static_cast<float32>(emitter + 1) / 3) < PMF_TOLERANCE);
                continue;
            }
            REQUIRE(sparseWeights[emitter] > 0);
            CHECK(math::Abs(probability - sparseWeights[emitter] / 11) < PMF_TOLERANCE);
            const usize path = scenario == 0 ? 0 : 1;
            if (candidate == 0)
            {
                firstEmitter = emitter;
            }
            if (candidate == 1 && emitter == firstEmitter)
            {
                ++firstPairMatches[path];
            }
            ++histograms[path][emitter];
            // Raw discrete contribution for the selected emitter, pre-visibility.
            const float64 contribution = emitter == 1 ? 2 : emitter == 2 ? 5 : 9;
            estimates[path] += contribution / static_cast<float64>(probability);
        }

        StaticArray<uint32, WORDS_PER_RECORD> validation{};
        std::memcpy(validation.GetData(),
                    bytes.GetData() + base + (RECORDS_PER_INVOCATION - 1) * sizeof(validation),
                    sizeof(validation));
        if (scenario == 5)
        {
            CHECK(validation[0] == 0);
            CHECK(DecodeProbability(validation[1]) == TICKET_MASS);
            CHECK(math::Abs(DecodeProbability(validation[2]) - 0.5F) < PMF_TOLERANCE);
            CHECK(DecodeProbability(validation[3]) == TICKET_MASS);
        }
        else if (scenario == 6)
        {
            CHECK(validation[0] == 0);
            CHECK(math::Abs(DecodeProbability(validation[1]) - 1.0F / 3) < PMF_TOLERANCE);
            CHECK(math::Abs(DecodeProbability(validation[2]) - 2.0F / 3) < PMF_TOLERANCE);
            CHECK(DecodeProbability(validation[3]) == 0);
        }
        else if (scenario == 7)
        {
            CHECK(validation[0] == 2);
            CHECK(validation[1] == 1);
            CHECK(validation[2] == LUDUS_PREPARED_CATEGORICAL_CAPACITY);
            CHECK(validation[3] == 1);
        }
    }
    constexpr float32 EXPECTED_PAIR_MATCHES = static_cast<float32>(INVOCATION_COUNT / SCENARIO_COUNT) * 59.0F / 121.0F;
    for (usize path = 0; path < COMPARED_PATH_COUNT; ++path)
    {
        // Independent selections agree with probability sum(p_i^2) = (1+9+49)/121.
        CHECK(math::Abs(static_cast<float32>(firstPairMatches[path]) - EXPECTED_PAIR_MATCHES) < 80);
        for (usize emitter : {usize{1}, usize{2}, usize{4}})
        {
            const float32 expected = static_cast<float32>(DRAWS_PER_PATH) * sparseWeights[emitter] / 11;
            CHECK(math::Abs(static_cast<float32>(histograms[path][emitter]) - expected) < 220);
        }
        CHECK(math::Abs(estimates[path] / DRAWS_PER_PATH - 16) < 0.25);
    }
    CHECK(wideHistogram[0] <= 1);
    CHECK(wideHistogram[2] == 0);
    CHECK(wideHistogram[4] <= 1);
    for (usize emitter : {usize{1}, usize{3}})
    {
        CHECK(math::Abs(static_cast<float32>(wideHistogram[emitter]) - 0.5F * DRAWS_PER_PATH) < 220);
    }
    for (usize emitter : {usize{0}, usize{1}})
    {
        const float32 expected = static_cast<float32>((emitter + 1) * DRAWS_PER_PATH) / 3;
        CHECK(math::Abs(static_cast<float32>(subnormalHistogram[emitter]) - expected) < 220);
    }
}
