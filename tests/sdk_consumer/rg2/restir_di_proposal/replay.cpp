#include "renderer_composite.h"
#include "rooms.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/ray.h>

#include <cstring>
#include <new>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing::rooms;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;
constexpr uint32 WIDTH = ROOM_WIDTH;
constexpr uint32 HEIGHT = ROOM_HEIGHT;
/// First-use software shader work belongs to the cold ray sample, with headroom for sanitizer instrumentation.
constexpr uint64 FIRST_SAMPLE_TIMEOUT_NANOSECONDS = 120 * time::NANOSECONDS_PER_SECOND;
/// Subsequent samples retain the ordinary frame completion bound.
constexpr uint64 FRAME_TIMEOUT_NANOSECONDS = 10 * time::NANOSECONDS_PER_SECOND;
/// Test-only completion polling must leave CPU time for software shader compilation.
constexpr time::Duration COMPLETION_POLL_INTERVAL = time::Milliseconds(1);
struct RhiGuard final
{
    LUDUS_INLINE RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
    LUDUS_INLINE ~RhiGuard() noexcept
    {
        rhi::Shutdown();
    }
};
struct GraphGpuFixture final
{
    RhiGuard Session;
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    explicit GraphGpuFixture(bool shouldEnableGpuTiming = false)
    {
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
        description.EnableGpuTiming = shouldEnableGpuTiming;
        description.Preferred.RayQueries = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface, &failure);
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            FAIL("Ray pipeline acceptance requires a GPU adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
        rhi::RayCapabilities capabilities;
        if (rhi::GetRayCapabilities(Device, capabilities) == rhi::RasterStatus::Unsupported)
        {
            SKIP("[capability-unavailable:inline-ray-queries] Hardware raytracing is unavailable; no software "
                 "traversal is selected");
        }
    }
};
/// Build-tree location of one runtime generation cooked by ludus_compile_render_graph(... RUNTIME_PACKAGE).
struct PackageLocation final
{
    std::string_view Directory; ///< Absolute output directory of the graph.
    std::string_view File;      ///< `<NAME>.lurgrt` inside Directory.
};
/// Read a cooked package file whole.
Array<uint8> ReadPackageBytes(const PackageLocation& location)
{
    filesystem::Directory directory;
    REQUIRE(directory.Open(location.Directory).Succeeded() == true);
    filesystem::File file;
    REQUIRE(directory.OpenRead(location.File, file).Succeeded() == true);
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(static_cast<usize>(file.Size())) == true);
    const filesystem::ReadResult read = file.ReadAt(0, MakeSpan(bytes));
    REQUIRE(read.Outcome.Succeeded() == true);
    REQUIRE(read.BytesRead == bytes.GetSize());
    return bytes;
}
core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const PackageLocation& location)
{
    const Array<uint8> bytes = ReadPackageBytes(location);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}
/// Pixel dimensions of an exported color resource.
struct ExportExtent final
{
    uint32 Width = WIDTH;
    uint32 Height = HEIGHT;
};

/// Render one frame and wait for its completion.
void RenderFrame(renderer::RenderGraph& inoutGraph, const GraphGpuFixture& fixture, ExportExtent extent = {})
{
    // First-use shader work is included in a submitted sample on software adapters.
    // Preserve the ordinary completion bound after that cold sample, including after a scene/camera reset.
    const uint32 submittedSamples = inoutGraph.GetSubmittedRaySamples();
    const uint64 timeoutNanoseconds =
        submittedSamples == 0 ? FIRST_SAMPLE_TIMEOUT_NANOSECONDS : FRAME_TIMEOUT_NANOSECONDS;
    rhi::SubmissionToken completion;
    REQUIRE(inoutGraph.Render(fixture.Surface, extent.Width, extent.Height, completion) == rhi::RasterStatus::Ready);
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus result = rhi::GetStatus(fixture.Device, completion);
    while (result == rhi::RasterStatus::Pending && time::NowTicks() - beginning < timeoutNanoseconds)
    {
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        result = rhi::GetStatus(fixture.Device, completion);
    }
    CAPTURE(submittedSamples, timeoutNanoseconds);
    REQUIRE(result == rhi::RasterStatus::Ready);
}

void ReadAccumulation(const renderer::RenderGraph& graph,
                      const GraphGpuFixture& fixture,
                      uint32 pass,
                      Array<math::Vector4>& outRecords,
                      ExportExtent extent = {})
{
    rhi::BufferHandle buffer;
    REQUIRE(graph.GetAccumulation(pass, buffer) == rhi::RasterStatus::Ready);
    REQUIRE(outRecords.TryResize(usize{extent.Width} * extent.Height * renderer::RENDER_GRAPH_ACCUMULATION_WORDS) ==
            true);
    rhi::LifetimeCapabilities capabilities;
    REQUIRE(rhi::GetLifetimeCapabilities(fixture.Device, capabilities) == rhi::RasterStatus::Ready);
    const usize totalBytes = outRecords.GetSize() * sizeof(math::Vector4);
    for (usize offset = 0; offset < totalBytes; offset += capabilities.TransferBytes)
    {
        const usize bytes = math::Min(capabilities.TransferBytes, totalBytes - offset);
        rhi::ReadbackTicket ticket;
        rhi::RasterStatus status = rhi::RequestBufferReadback(fixture.Device, buffer, offset, bytes, ticket);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FRAME_TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = rhi::GetStatus(fixture.Device, ticket);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(
            rhi::CopyReadback(fixture.Device, ticket, reinterpret_cast<uint8*>(outRecords.GetData()) + offset, bytes) ==
            rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(fixture.Device, ticket) == rhi::RasterStatus::Ready);
    }
    // A failed pixel must never silently lower the measured mean.
    usize failedPixels = 0;
    for (usize word = 1; word < outRecords.GetSize(); word += renderer::RENDER_GRAPH_ACCUMULATION_WORDS)
    {
        failedPixels += static_cast<uint32>(outRecords[word].W) % 2;
    }
    REQUIRE(failedPixels == 0);
}

constexpr PackageLocation VEACH_DEFAULT_PROPOSAL{LUDUS_RG3_VEACH_GUIBAS_MIS_TEMPLATE_DIRECTORY,
                                                 "rg2_veach_guibas_mis_template.lurgrt"};
constexpr uint32 VEACH_GUIBAS_MIS_PASS = 1;
/// A runtime graph initialized for one room, with the package storage its programs borrow.
struct PreparedGraph final
{
    core::UniquePtr<renderer::RenderGraphPackage> Package;
    renderer::RenderGraphPlan Plan;
    renderer::RenderGraphPrograms Programs;
    renderer::RenderGraph Graph;
    ExportExtent Extent;

    /// @param room A scene fixture exposing Meshes, Items, Cameras and Inputs, such as CornellBox.
    /// @param revision Scene and camera revision; a different revision reseeds sampling.
    /// @param extent The render size of the graph's view-relative resources; the surface keeps the fixture's size.
    template <typename Room>
    PreparedGraph(const GraphGpuFixture& fixture,
                  const PackageLocation& location,
                  const Room& room,
                  uint64 revision,
                  ExportExtent extent = {})
        : Package(LoadPackage(location)), Plan(Package->GetPlan()),
          Programs(
              Package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment())),
          Extent(extent)
    {
        wait(Graph.Initialize(fixture.Device, Plan, Programs, nullptr, Extent.Width, Extent.Height));
        Update(room, revision);
    }
    PreparedGraph(const PreparedGraph&) = delete;
    PreparedGraph& operator=(const PreparedGraph&) = delete;

    /// Publish the room under a scene and camera revision, which restarts accumulation; a different revision reseeds
    /// sampling.
    template <typename Room>
    void Update(const Room& room, uint64 revision)
    {
        renderer::RenderGraphReport report;
        const rhi::RasterStatus updated = Graph.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                                       {room.Items.GetData(), room.Items.GetSize()},
                                                       {room.Cameras.GetData(), room.Cameras.GetSize()},
                                                       revision,
                                                       renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                       report,
                                                       &room.Inputs,
                                                       revision);
        // A rejected scene names the byte ceiling it exceeded (renderer::SceneMemoryBudget).
        INFO("scene budget " << static_cast<uint32>(report.SceneDiagnostics.ExceededBudget) << " required "
                             << report.SceneDiagnostics.RequiredBytes << " available "
                             << report.SceneDiagnostics.AvailableBytes);
        wait(updated);
    }

private:
    void wait(rhi::RasterStatus initial)
    {
        rhi::RasterStatus status = initial;
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = Graph.Poll();
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
};

void ReadContinuationMean(const PreparedGraph& graph,
                          const GraphGpuFixture& fixture,
                          uint32 frameCount,
                          Array<math::Vector3>& outPixels)
{
    Array<math::Vector4> records;
    ReadAccumulation(graph.Graph, fixture, VEACH_GUIBAS_MIS_PASS, records, graph.Extent);
    REQUIRE(outPixels.TryResize(usize{graph.Extent.Width} * graph.Extent.Height) == true);
    for (usize pixel = 0; pixel < outPixels.GetSize(); ++pixel)
    {
        const math::Vector4& sum = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        const float32 reciprocal = 1.0F / static_cast<float32>(frameCount);
        outPixels[pixel] = {sum.X * reciprocal, sum.Y * reciprocal, sum.Z * reciprocal};
    }
}

// ReSTIR DI initial candidate proposals. Thanks to Benedikt Bitterli, Chris Wyman, Matt Pharr, Peter Shirley,
// Aaron Lefohn and Wojciech Jarosz, "Spatiotemporal reservoir resampling for real-time ray tracing with dynamic
// direct lighting", ACM Transactions on Graphics 39(4), 2020, section 3.1, https://doi.org/10.1145/3386569.3392481 :
// a RIS candidate's weight is its target over its source density, and the reservoir's multiplier is the weight sum
// over the candidate count times the selected target. The oracle packages replace the template's target with a
// constant per emitter patch and its last pass with a readout (tests/sdk_consumer/rg2/restir_di_proposal), so each
// outcome of two candidates has one known multiplier.
constexpr PackageLocation RESTIR_AUTHORED_ORACLE{LUDUS_RG3_RESTIR_DI_AUTHORED_ORACLE_DIRECTORY,
                                                 "rg2_restir_di_authored_oracle.lurgrt"};
constexpr PackageLocation RESTIR_AUTHORED_EMPTY{LUDUS_RG3_RESTIR_DI_AUTHORED_EMPTY_DIRECTORY,
                                                "rg2_restir_di_authored_empty.lurgrt"};
constexpr PackageLocation RESTIR_INITIAL_ONLY{LUDUS_RG3_RESTIR_DI_INITIAL_ONLY_DIRECTORY,
                                              "rg2_restir_di_initial_only.lurgrt"};
constexpr PackageLocation RESTIR_AUTHORED_POWER{LUDUS_RG3_RESTIR_DI_AUTHORED_POWER_DIRECTORY,
                                                "rg2_restir_di_authored_power.lurgrt"};
/// The template's third pass: spatial reuse and shading, or the oracle packages' readout.
constexpr uint32 RESTIR_SHADE_PASS = 2;
/// The oracle packages' Initial candidates setting.
constexpr uint32 ORACLE_CANDIDATE_COUNT = 2;
/// Standard errors allowed between a measured frequency or mean and its expectation.
constexpr float64 ORACLE_STANDARD_ERRORS = 5;

/// A wall that fills the view, in front of square emitter patches of areas 1, 4 and 9 world units squared. Patch k
/// has its own emissive material, so it is scene emitter k - 1. The oracle target is 1, 3 and 2 on the three
/// patches. The mesh borrows this object's arrays, so it is neither copied nor moved.
struct EmitterPatchRoom final
{
    static constexpr usize MAXIMUM_PATCH_COUNT = 3;
    static constexpr usize QUAD_COUNT = MAXIMUM_PATCH_COUNT + 1;
    StaticArray<math::Vector3, QUAD_COUNT * MANY_EMITTER_QUAD_CORNERS> Positions{};
    StaticArray<uint32, QUAD_COUNT * MANY_EMITTER_QUAD_INDICES> Indices{};
    StaticArray<uint32, QUAD_COUNT * 2> Slots{};
    StaticArray<uint32, QUAD_COUNT> Bindings{};
    StaticArray<renderer::SceneShaderMaterial, QUAD_COUNT> Materials{};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    renderer::SceneShaderInputs Inputs;

    explicit EmitterPatchRoom(usize patchCount)
    {
        REQUIRE(patchCount <= MAXIMUM_PATCH_COUNT);
        const usize quadCount = patchCount + 1;
        constexpr float32 WALL_HALF_SIDE_WORLD = 4;
        for (usize quad = 0; quad < quadCount; ++quad)
        {
            // Quad zero is the wall at z = 0. Patch k has side k and lies k world units behind the wall.
            const float32 halfSide = quad == 0 ? WALL_HALF_SIDE_WORLD : static_cast<float32>(quad) / 2;
            const float32 depth = -static_cast<float32>(quad);
            const usize first = quad * MANY_EMITTER_QUAD_CORNERS;
            Positions[first] = {-halfSide, -halfSide, depth};
            Positions[first + 1] = {halfSide, -halfSide, depth};
            Positions[first + 2] = {halfSide, halfSide, depth};
            Positions[first + 3] = {-halfSide, halfSide, depth};
            WriteQuad(quad, static_cast<uint32>(quad), Indices.GetData(), Slots.GetData());
            Bindings[quad] = static_cast<uint32>(quad);
            if (quad == 0)
            {
                Materials[quad].BaseColor = {.8F, .8F, .8F};
            }
            else
            {
                Materials[quad].Emission = {4, 4, 4};
                Materials[quad].IsEmissionTwoSided = true;
            }
        }
        Meshes[0].Geometry = {Positions.GetData(),
                              quadCount * MANY_EMITTER_QUAD_CORNERS,
                              Indices.GetData(),
                              quadCount * MANY_EMITTER_QUAD_INDICES};
        Meshes[0].MaterialSlots = {Slots.GetData(), quadCount * 2};
        Meshes[0].MaterialBindings = {Bindings.GetData(), quadCount};
        Items[0].SourceId = 1;
        Inputs.Materials = {Materials.GetData(), quadCount};
        const CornellBox cornell;
        Cameras[0] = cornell.Cameras[0];
    }
    EmitterPatchRoom(const EmitterPatchRoom&) = delete;
    EmitterPatchRoom& operator=(const EmitterPatchRoom&) = delete;
};

/// One pixel of the oracle packages' readout pass (initial_readout.lusl).
struct ReservoirReadout final
{
    float32 Target = 0;        ///< Target density at the selected point; zero for an empty reservoir.
    float32 Weight = 0;        ///< The reservoir's multiplier W.
    uint32 CandidateCount = 0; ///< The reservoir's candidate count M.
};

/// Render one frame of an oracle package and read every pixel's reservoir. Fails on a latched shader failure.
void RenderReservoirReadout(renderer::RenderGraph& inoutGraph,
                            const GraphGpuFixture& fixture,
                            Array<ReservoirReadout>& outReadouts,
                            uint32 expectedFrames = 1)
{
    RenderFrame(inoutGraph, fixture);
    Array<math::Vector4> records;
    ReadAccumulation(inoutGraph, fixture, RESTIR_SHADE_PASS, records);
    const usize pixelCount = usize{WIDTH} * HEIGHT;
    REQUIRE(outReadouts.TryResize(pixelCount) == true);
    usize unexpectedCounts = 0;
    for (usize pixel = 0; pixel < pixelCount; ++pixel)
    {
        const math::Vector4& sample = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        uint32 sampleCount = 0;
        std::memcpy(&sampleCount, &sample.W, sizeof(sampleCount));
        // Sample-only passes overwrite RGB but advance the random sample index every frame.
        unexpectedCounts += sampleCount == expectedFrames ? 0 : 1;
        outReadouts[pixel] =
        {
            .Target = sample.X,
            .Weight = sample.Y,
            .CandidateCount = static_cast<uint32>(sample.Z),
        };
    }
    REQUIRE(unexpectedCounts == 0);
}

/// True when value is expected up to the binary32 rounding of the reservoir's few operations.
bool IsOracleValue(float32 value, float64 expected)
{
    constexpr float64 RELATIVE_TOLERANCE = 1.0e-5;
    return math::Abs(static_cast<float64>(value) - expected) <= RELATIVE_TOLERANCE * expected;
}

/// Check a measured count of independent pixel outcomes against its probability.
void CheckOracleFrequency(usize count, usize total, float64 probability)
{
    const float64 measured = static_cast<float64>(count) / static_cast<float64>(total);
    const float64 standardError = math::Sqrt(probability * (1 - probability) / static_cast<float64>(total));
    CAPTURE(count, total, probability, measured, standardError);
    CHECK(math::Abs(measured - probability) <= ORACLE_STANDARD_ERRORS * standardError);
}
} // namespace

TEST_CASE("One forced draw from each emitter uses the joint area PDF", "[initial-proposal][gpu]")
{
    const GraphGpuFixture fixture;
    const EmitterPatchRoom room(2);
    constexpr PackageLocation FIXED{LUDUS_RG3_RESTIR_DI_FIXED_PAIR_DIRECTORY, "rg2_restir_di_fixed_pair.lurgrt"};
    PreparedGraph graph(fixture, FIXED, room, 1);
    Array<ReservoirReadout> readouts;
    RenderReservoirReadout(graph.Graph, fixture, readouts);
    usize selectedB = 0;
    for (const ReservoirReadout& result : readouts)
    {
        REQUIRE(result.CandidateCount == ORACLE_CANDIDATE_COUNT);
        REQUIRE((result.Target == 1 || result.Target == 3));
        REQUIRE(IsOracleValue(result.Weight, result.Target == 1 ? 10 : 10.0 / 3.0) == true);
        selectedB += result.Target == 3 ? 1 : 0;
    }
    CheckOracleFrequency(selectedB, readouts.GetSize(), .8);
}

TEST_CASE("A nonempty table cannot silently omit an emitter", "[initial-proposal][gpu]")
{
    const GraphGpuFixture fixture;
    const EmitterPatchRoom room(2);
    constexpr PackageLocation PARTIAL{LUDUS_RG3_RESTIR_DI_UNSUPPORTED_DIRECTORY, "rg2_restir_di_unsupported.lurgrt"};
    PreparedGraph graph(fixture, PARTIAL, room, 1);
    RenderFrame(graph.Graph, fixture);
    renderer::RenderGraphRayFailures failures;
    const uint64 beginning = time::NowTicks();
    rhi::RasterStatus status = graph.Graph.PollRayFailures(0, failures);
    while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < FRAME_TIMEOUT_NANOSECONDS)
    {
        threading::YieldThread();
        status = graph.Graph.PollRayFailures(0, failures);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    constexpr uint32 INVALID_WEIGHT = static_cast<uint32>(renderer::RenderGraphFailureReason::InvalidWeight);
    REQUIRE(failures.Pixels[INVALID_WEIGHT] == WIDTH * HEIGHT);
}

TEST_CASE("ReSTIR DI weights authored emitter candidates by their joint area density",
          "[render-graph][gpu][restir][initial-proposal][template]")
{
    // Patches A and B have areas 1 and 4 and target densities 1 and 3, so the target integrates to 13. The authored
    // table selects them with masses 1/4 and 3/4 and the points are uniform, so the joint area densities are 1/4 and
    // 3/16 and the candidate weights are 4 and 16. A provider that reported the selection mass alone would weight
    // both candidates 4.
    GraphGpuFixture fixture;
    const EmitterPatchRoom room(2);
    PreparedGraph graph(fixture, RESTIR_AUTHORED_ORACLE, room, 1);
    constexpr float64 MASS_A = .25;
    constexpr float64 MASS_B = .75;
    constexpr float64 WEIGHT_A = 4;
    constexpr float64 WEIGHT_B = 16;
    constexpr float64 TARGET_A = 1;
    constexpr float64 TARGET_B = 3;
    // The selected patch and multiplier of each candidate pair: W = weight sum / (M target).
    struct Outcome final
    {
        float64 Target = 0;
        float64 Weight = 0;
        float64 Probability = 0;
        usize Count = 0;
    };
    constexpr usize OUTCOME_COUNT = 4;
    constexpr usize MIXED_SELECTS_A = 1;
    constexpr usize MIXED_SELECTS_B = 2;
    constexpr float64 MIXED_PROBABILITY = 2 * MASS_A * MASS_B;
    constexpr float64 MIXED_SUM = WEIGHT_A + WEIGHT_B;
    StaticArray<Outcome, OUTCOME_COUNT> outcomes{{
        {
            .Target = TARGET_A,
            .Weight = 2 * WEIGHT_A / (ORACLE_CANDIDATE_COUNT * TARGET_A),
            .Probability = MASS_A * MASS_A,
        },
        {
            .Target = TARGET_A,
            .Weight = MIXED_SUM / (ORACLE_CANDIDATE_COUNT * TARGET_A),
            .Probability = MIXED_PROBABILITY * WEIGHT_A / MIXED_SUM,
        },
        {
            .Target = TARGET_B,
            .Weight = MIXED_SUM / (ORACLE_CANDIDATE_COUNT * TARGET_B),
            .Probability = MIXED_PROBABILITY * WEIGHT_B / MIXED_SUM,
        },
        {
            .Target = TARGET_B,
            .Weight = 2 * WEIGHT_B / (ORACLE_CANDIDATE_COUNT * TARGET_B),
            .Probability = MASS_B * MASS_B,
        },
    }};
    // One draw from each patch: selection probabilities 1/5 and 4/5, and multiplier 10/3 when B wins.
    REQUIRE(IsOracleValue(static_cast<float32>(outcomes[MIXED_SELECTS_B].Weight), 10.0 / 3.0) == true);
    constexpr uint64 SEED_COUNT = 8;
    usize total = 0;
    usize unknown = 0;
    float64 estimateSum = 0;
    Array<ReservoirReadout> readouts;
    for (uint64 seed = 1; seed <= SEED_COUNT; ++seed)
    {
        // A new scene revision reseeds sampling and rejects the previous revision's history, so the first frame
        // holds initial candidates alone.
        graph.Update(room, seed);
        RenderReservoirReadout(graph.Graph, fixture, readouts);
        for (const ReservoirReadout& readout : readouts)
        {
            REQUIRE(readout.CandidateCount == ORACLE_CANDIDATE_COUNT);
            bool isKnown = false;
            for (Outcome& outcome : outcomes)
            {
                if (IsOracleValue(readout.Target, outcome.Target) == true &&
                    IsOracleValue(readout.Weight, outcome.Weight) == true)
                {
                    ++outcome.Count;
                    isKnown = true;
                }
            }
            unknown += isKnown == true ? 0 : 1;
            estimateSum += static_cast<float64>(readout.Target) * static_cast<float64>(readout.Weight);
        }
        total += readouts.GetSize();
    }
    REQUIRE(unknown == 0);
    for (const Outcome& outcome : outcomes)
    {
        CheckOracleFrequency(outcome.Count, total, outcome.Probability);
    }
    const usize mixed = outcomes[MIXED_SELECTS_A].Count + outcomes[MIXED_SELECTS_B].Count;
    REQUIRE(mixed > 0);
    CheckOracleFrequency(outcomes[MIXED_SELECTS_B].Count, mixed, WEIGHT_B / MIXED_SUM);
    // The estimate of the target's integral, target times W, is the mean candidate weight: 4 with mass 1/4 and 16
    // with mass 3/4, variance 27 per candidate.
    constexpr float64 INTEGRAL = 13;
    constexpr float64 CANDIDATE_VARIANCE = 27;
    const float64 mean = estimateSum / static_cast<float64>(total);
    const float64 standardError =
        math::Sqrt(CANDIDATE_VARIANCE / (ORACLE_CANDIDATE_COUNT * static_cast<float64>(total)));
    CAPTURE(mean, standardError);
    CHECK(math::Abs(mean - INTEGRAL) <= ORACLE_STANDARD_ERRORS * standardError);
    WARN("Two patch mean=" << mean << " standard error=" << standardError
                           << " mixed B=" << outcomes[MIXED_SELECTS_B].Count << "/" << mixed);
    // Reuse starts on the second frame of a revision.
    RenderReservoirReadout(graph.Graph, fixture, readouts, 2);
    for (const ReservoirReadout& readout : readouts)
    {
        REQUIRE(readout.CandidateCount == 2 * ORACLE_CANDIDATE_COUNT);
    }
}

TEST_CASE("ReSTIR DI authored emitter weights keep support for emitters beyond the authored table",
          "[render-graph][gpu][restir][initial-proposal][template]")
{
    // A third patch, C, of area 9 and target density 2 has no authored weight. The provider's fallback weight gives
    // the masses 1/5, 3/5 and 1/5, joint area densities 1/5, 3/20 and 1/45 and candidate weights 5, 20 and 90. The
    // target integrates to 1 + 12 + 18 = 31 only if C keeps its support.
    GraphGpuFixture fixture;
    const EmitterPatchRoom room(3);
    PreparedGraph graph(fixture, RESTIR_AUTHORED_ORACLE, room, 1);
    constexpr StaticArray<float64, EmitterPatchRoom::MAXIMUM_PATCH_COUNT> MASSES{{.2, .6, .2}};
    constexpr StaticArray<float64, EmitterPatchRoom::MAXIMUM_PATCH_COUNT> WEIGHTS{{5, 20, 90}};
    constexpr usize PATCH_C = 2;
    constexpr float64 TARGET_C = 2;
    float64 integral = 0;
    float64 secondMoment = 0;
    float64 selectsC = 0;
    for (usize first = 0; first < MASSES.GetSize(); ++first)
    {
        integral += MASSES[first] * WEIGHTS[first];
        secondMoment += MASSES[first] * WEIGHTS[first] * WEIGHTS[first];
        for (usize second = 0; second < MASSES.GetSize(); ++second)
        {
            const float64 selected =
                (first == PATCH_C ? WEIGHTS[first] : 0) + (second == PATCH_C ? WEIGHTS[second] : 0);
            selectsC += MASSES[first] * MASSES[second] * selected / (WEIGHTS[first] + WEIGHTS[second]);
        }
    }
    constexpr float64 INTEGRAL = 31;
    REQUIRE(math::Abs(integral - INTEGRAL) <= 1.0e-12);
    constexpr uint64 SEED_COUNT = 8;
    usize total = 0;
    usize selectedC = 0;
    float64 estimateSum = 0;
    Array<ReservoirReadout> readouts;
    for (uint64 seed = 1; seed <= SEED_COUNT; ++seed)
    {
        graph.Update(room, seed);
        RenderReservoirReadout(graph.Graph, fixture, readouts);
        for (const ReservoirReadout& readout : readouts)
        {
            REQUIRE(readout.CandidateCount == ORACLE_CANDIDATE_COUNT);
            selectedC += IsOracleValue(readout.Target, TARGET_C) == true ? 1 : 0;
            estimateSum += static_cast<float64>(readout.Target) * static_cast<float64>(readout.Weight);
        }
        total += readouts.GetSize();
    }
    CheckOracleFrequency(selectedC, total, selectsC);
    const float64 mean = estimateSum / static_cast<float64>(total);
    const float64 standardError =
        math::Sqrt((secondMoment - integral * integral) / (ORACLE_CANDIDATE_COUNT * static_cast<float64>(total)));
    CAPTURE(mean, standardError);
    CHECK(math::Abs(mean - INTEGRAL) <= ORACLE_STANDARD_ERRORS * standardError);
}

namespace
{
/// The patches are behind the wall, so both orientation factors clamp to the same floor.
/// A side-s patch at depth s has two triangle centers at (+/-s/6, -/+s/6, -s).
/// Its radius is less than s. Only the areas and squared distances affect the ratio.
float64 ComputePatchWeight(float64 x, float64 y, float64 side)
{
    const float64 offset = side / 6;
    const float64 squared = x * x + y * y + side * side + 2 * offset * offset;
    const float64 cross = 2 * offset * (x - y);
    return side * side * (1 / (squared - cross) + 1 / (squared + cross));
}

void CheckStandardProposal(const EmitterPatchRoom& room, const Array<ReservoirReadout>& readouts)
{
    const math::Matrix4& projection = room.Cameras[0].WorldToClip;
    float64 expectedMixed = 0;
    usize mixed = 0;
    for (usize pixel = 0; pixel < readouts.GetSize(); ++pixel)
    {
        const usize row = pixel / WIDTH;
        const float64 x = (2 * (static_cast<float64>(pixel % WIDTH) + .5) / WIDTH - 1) * CORNELL_EYE_Z_WORLD /
                          projection.Columns[0].X;
        const float64 y =
            (1 - 2 * (static_cast<float64>(row) + .5) / HEIGHT) * CORNELL_EYE_Z_WORLD / projection.Columns[1].Y;
        const float64 a = ComputePatchWeight(x, y, 1);
        const float64 b = ComputePatchWeight(x, y, 2);
        const float64 massA = a / (a + b);
        const float64 massB = 1 - massA;
        const float64 weightA = 1 / massA;
        const float64 weightB = 12 / massB;
        const ReservoirReadout& value = readouts[pixel];
        REQUIRE(value.CandidateCount == ORACLE_CANDIDATE_COUNT);
        REQUIRE((value.Target == 1 || value.Target == 3));
        const float32 estimate = value.Target * value.Weight;
        const bool isMixed = IsOracleValue(estimate, (weightA + weightB) / 2);
        CAPTURE(pixel, estimate, weightA, weightB);
        REQUIRE((isMixed == true || IsOracleValue(estimate, value.Target == 1 ? weightA : weightB) == true));
        mixed += isMixed == true ? 1 : 0;
        expectedMixed += 2 * massA * massB;
    }
    CheckOracleFrequency(mixed, readouts.GetSize(), expectedMixed / static_cast<float64>(readouts.GetSize()));
}
} // namespace

TEST_CASE("A replaced ReSTIR DI proposal table starts without the previous table's candidates",
          "[render-graph][gpu][restir][initial-proposal][template]")
{
    GraphGpuFixture fixture;
    const EmitterPatchRoom room(2);
    Array<ReservoirReadout> readouts;
    // Switch packages on a live device without changing the scene or camera revision. A scene reset
    // would mask stale reservoir history even if a table-only edit failed to invalidate it.
    renderer::RenderGraphActivation activation;
    const auto activate = [&](const PackageLocation& location) -> renderer::RenderGraph& {
        core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
        const uint64 previous = activation.GetReport().ActiveGeneration;
        if (previous == 0)
        {
            REQUIRE(activation.Initialize(fixture.Device,
                                          package->GetInterfaceIdentity(),
                                          shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
            REQUIRE(activation.Resize(WIDTH, HEIGHT) == rhi::RasterStatus::Ready);
        }
        const rhi::RasterStatus staged = activation.Stage(Move(package));
        REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
        const uint64 beginning = time::NowTicks();
        while (time::NowTicks() - beginning < FIRST_SAMPLE_TIMEOUT_NANOSECONDS)
        {
            static_cast<void>(activation.Poll());
            const renderer::RenderGraphActivationReport report = activation.GetReport();
            REQUIRE(report.Candidate != renderer::RenderGraphCandidateState::Failed);
            renderer::RenderGraph* activeOrNull = activation.GetActiveOrNull();
            if (previous != 0)
            {
                REQUIRE(activeOrNull != nullptr);
            }
            if (report.ActiveGeneration != previous && activeOrNull != nullptr &&
                activeOrNull->GetDrawableSceneRevision() == 1)
            {
                return *activeOrNull;
            }
            if (report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate ||
                (report.ActiveGeneration != previous && activeOrNull != nullptr))
            {
                renderer::RenderGraphReport update;
                const rhi::RasterStatus status =
                    activation.Update({room.Meshes.GetData(), room.Meshes.GetSize()},
                                      {room.Items.GetData(), room.Items.GetSize()},
                                      {room.Cameras.GetData(), room.Cameras.GetSize()},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      update,
                                      &room.Inputs,
                                      1);
                REQUIRE((status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending ||
                         status == rhi::RasterStatus::NotReady));
            }
            threading::SleepFor(COMPLETION_POLL_INTERVAL);
        }
        FAIL("Timed out activating the replacement proposal");
        LUDUS_UNREACHABLE();
    };
    {
        constexpr PackageLocation STANDARD{LUDUS_RG3_RESTIR_DI_STANDARD_ORACLE_DIRECTORY,
                                           "rg2_restir_di_standard_oracle.lurgrt"};
        RenderReservoirReadout(activate(STANDARD), fixture, readouts);
        CheckStandardProposal(room, readouts);
    }
    {
        renderer::RenderGraph& previous = activate(RESTIR_AUTHORED_ORACLE);
        constexpr uint32 HISTORY_FRAMES = 3;
        for (uint32 frame = 1; frame <= HISTORY_FRAMES; ++frame)
        {
            RenderReservoirReadout(previous, fixture, readouts, frame);
            for (const ReservoirReadout& readout : readouts)
            {
                REQUIRE(readout.CandidateCount == frame * ORACLE_CANDIDATE_COUNT);
            }
        }
    }
    constexpr PackageLocation REVISED{LUDUS_RG3_RESTIR_DI_AUTHORED_REVISED_DIRECTORY,
                                      "rg2_restir_di_authored_revised.lurgrt"};
    RenderReservoirReadout(activate(REVISED), fixture, readouts);
    // Reversed masses 3/4 and 1/4 produce weights 4/3 and 48. Each M=2 pixel must be
    // AA, AB or BB from the new table. No candidate may survive from the previous M=6.
    usize bothA = 0;
    usize bothB = 0;
    for (const ReservoirReadout& value : readouts)
    {
        REQUIRE(value.CandidateCount == ORACLE_CANDIDATE_COUNT);
        const float32 estimate = value.Target * value.Weight;
        const bool isBothA = IsOracleValue(estimate, 4.0 / 3.0);
        const bool isBothB = IsOracleValue(estimate, 48);
        REQUIRE((isBothA == true || isBothB == true || IsOracleValue(estimate, 74.0 / 3.0) == true));
        bothA += isBothA == true ? 1 : 0;
        bothB += isBothB == true ? 1 : 0;
    }
    CheckOracleFrequency(bothA, readouts.GetSize(), .75 * .75);
    CheckOracleFrequency(bothB, readouts.GetSize(), .25 * .25);
    // The package with a changed table is another generation. Its all-zero table is an empty proposal: the first
    // frame holds no candidate, neither drawn from the previous table nor carried over in a reservoir, and the
    // empty proposal latches no failure.
    renderer::RenderGraph& replacement = activate(RESTIR_AUTHORED_EMPTY);
    constexpr uint32 EMPTY_FRAMES = 2;
    for (uint32 frame = 0; frame < EMPTY_FRAMES; ++frame)
    {
        RenderReservoirReadout(replacement, fixture, readouts, frame + 1);
        for (const ReservoirReadout& readout : readouts)
        {
            REQUIRE(readout.CandidateCount == 0);
            REQUIRE(readout.Weight == 0);
            REQUIRE(readout.Target == 0);
        }
    }
}

namespace
{
usize ReadResidentRayBytes(const GraphGpuFixture& fixture)
{
    rhi::RayResourceStats statistics;
    REQUIRE(rhi::GetRayResourceStats(fixture.Device, statistics) == rhi::RasterStatus::Ready);
    REQUIRE(statistics.ResidentBytes > 0);
    return statistics.ResidentBytes;
}

/// One run of a ReSTIR DI package with reuse disabled: the mean of its frames and what they cost.
struct InitialProposalRun final
{
    uint32 Frames = 0;
    float64 GpuNanoseconds = 0;        ///< The graph's three kernels over all frames.
    float64 InitialGpuNanoseconds = 0; ///< The initial pass alone: camera ray, proposal preparation and draws.
    uint64 SetupNanoseconds = 0;
    usize ResidentRayBytes = 0;
    uint64 ResourceBytes = 0; ///< The device's logical resource bytes while the graph is live.
};

struct FrameBudget final
{
    uint32 MaximumFrames = 0;
    float64 GpuNanoseconds = 0; ///< Zero requests a fixed number of frames.
};

/// Stop at the first whole frame reaching the GPU budget or the frame limit, whichever comes first.
InitialProposalRun RenderTimedInitialProposal(const GraphGpuFixture& fixture,
                                              const PackageLocation& location,
                                              const ManyEmitterRoom& room,
                                              uint64 seed,
                                              FrameBudget budget,
                                              Array<math::Vector3>& outPixels)
{
    const uint64 beginning = time::NowTicks();
    PreparedGraph graph(fixture, location, room, seed);
    InitialProposalRun result;
    result.SetupNanoseconds = time::NowTicks() - beginning;
    rhi::StorageUsage usage;
    REQUIRE(rhi::GetStorageUsage(fixture.Device, usage) == rhi::RasterStatus::Ready);
    result.ResourceBytes = usage.ResourceBytes;
    result.ResidentRayBytes = ReadResidentRayBytes(fixture);
    const usize pixelCount = usize{graph.Extent.Width} * graph.Extent.Height;
    Array<math::Vector3d> sums;
    REQUIRE(sums.TryResize(pixelCount) == true);
    Array<math::Vector4> records;
    for (uint32 frame = 0; frame < budget.MaximumFrames; ++frame)
    {
        REQUIRE(rhi::ArmGpuPassTimings(fixture.Device) == rhi::RasterStatus::Ready);
        RenderFrame(graph.Graph, fixture);
        rhi::GpuPassTimings timings;
        REQUIRE(rhi::GetGpuPassTimings(fixture.Device, timings) == rhi::RasterStatus::Ready);
        REQUIRE(timings.State == rhi::GpuTimingState::Available);
        usize kernel = 0;
        for (usize index = 0; index < timings.Count; ++index)
        {
            const rhi::GpuPassTiming& pass = timings.Passes[index];
            if (pass.Kind == rhi::GpuPassKind::Compute)
            {
                REQUIRE(pass.Timing.State == rhi::GpuTimingState::Available);
                result.GpuNanoseconds += pass.Timing.DurationNanoseconds;
                result.InitialGpuNanoseconds += kernel == 0 ? pass.Timing.DurationNanoseconds : 0;
                ++kernel;
            }
        }
        REQUIRE(kernel == graph.Plan.Passes.GetSize());
        ReadAccumulation(graph.Graph, fixture, RESTIR_SHADE_PASS, records, graph.Extent);
        for (usize pixel = 0; pixel < pixelCount; ++pixel)
        {
            const math::Vector4& sample = records[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
            sums[pixel] = sums[pixel] + math::Vector3d{sample.X, sample.Y, sample.Z};
        }
        ++result.Frames;
        if (budget.GpuNanoseconds > 0 && result.GpuNanoseconds >= budget.GpuNanoseconds)
        {
            break;
        }
    }
    REQUIRE(outPixels.TryResize(pixelCount) == true);
    for (usize pixel = 0; pixel < pixelCount; ++pixel)
    {
        const math::Vector3d mean = sums[pixel] * (1 / static_cast<float64>(result.Frames));
        outPixels[pixel] = {static_cast<float32>(mean.X), static_cast<float32>(mean.Y), static_cast<float32>(mean.Z)};
    }
    REQUIRE(result.GpuNanoseconds > 0);
    return result;
}

void ReportInitialProposalError(std::string_view proposal,
                                std::string_view budget,
                                uint64 seed,
                                const InitialProposalRun& run,
                                const Array<math::Vector3>& pixels,
                                const Array<math::Vector3>& reference,
                                Array<float64>& inoutMeans)
{
    REQUIRE(pixels.GetSize() == reference.GetSize());
    float64 sum = 0;
    float64 squaredError = 0;
    for (usize pixel = 0; pixel < pixels.GetSize(); ++pixel)
    {
        const math::Vector3 value = pixels[pixel];
        const math::Vector3 error = value - reference[pixel];
        sum += static_cast<float64>(value.X) + static_cast<float64>(value.Y) + static_cast<float64>(value.Z);
        squaredError += static_cast<float64>(math::Dot(error, error));
    }
    constexpr float64 CHANNELS = 3;
    const float64 count = static_cast<float64>(pixels.GetSize()) * CHANNELS;
    REQUIRE(inoutMeans.TryAdd(sum / count) == true);
    WARN(proposal << ' ' << budget << " seed=" << seed << " spp=" << run.Frames << " GPU ns=" << run.GpuNanoseconds
                  << " setup ns=" << run.SetupNanoseconds << " initial pass GPU ns=" << run.InitialGpuNanoseconds
                  << " ray bytes=" << run.ResidentRayBytes << " resource bytes=" << run.ResourceBytes
                  << " linear mean=" << sum / count << " RGB RMSE=" << math::Sqrt(squaredError / count));
}
} // namespace

TEST_CASE("Measure ReSTIR DI initial candidate proposals against converged direct lighting",
          "[.initial-proposal-benchmark]")
{
    // Sixteen emitters whose power spans a factor of 64. The reference is the Veach-Guibas template's MIS output,
    // a different estimator of the same direct lighting with its own light and BSDF proposals. Both ReSTIR DI
    // packages disable temporal and spatial reuse, so each frame is one unbiased RIS estimate per pixel.
    const GraphGpuFixture fixture(true);
    const ManyEmitterRoom room;
    constexpr uint32 REFERENCE_FRAMES = 4096;
    constexpr uint32 REFERENCE_BATCHES = 4;
    constexpr uint32 BATCH_FRAMES = REFERENCE_FRAMES / REFERENCE_BATCHES;
    constexpr uint64 REFERENCE_SEED = 211900;
    Array<math::Vector3> reference;
    REQUIRE(reference.TryResize(usize{WIDTH} * HEIGHT) == true);
    float64 referenceMean = 0;
    float64 referenceSumSquared = 0;
    {
        PreparedGraph graph(fixture, VEACH_DEFAULT_PROPOSAL, room, REFERENCE_SEED);
        for (uint32 batch = 1; batch <= REFERENCE_BATCHES; ++batch)
        {
            for (uint32 frame = 0; frame < BATCH_FRAMES; ++frame)
            {
                RenderFrame(graph.Graph, fixture);
            }
            Array<math::Vector3> cumulative;
            ReadContinuationMean(graph, fixture, batch * BATCH_FRAMES, cumulative);
            float64 sum = 0;
            for (usize pixel = 0; pixel < cumulative.GetSize(); ++pixel)
            {
                const math::Vector3 value = cumulative[pixel] * static_cast<float32>(batch) -
                                            reference[pixel] * static_cast<float32>(batch - 1);
                sum += static_cast<float64>(value.X) + value.Y + value.Z;
                reference[pixel] = cumulative[pixel];
            }
            const float64 mean = sum / (3 * static_cast<float64>(reference.GetSize()));
            const float64 difference = mean - referenceMean;
            referenceMean += difference / batch;
            referenceSumSquared += difference * (mean - referenceMean);
        }
    }
    const float64 referenceVariance = referenceSumSquared / (REFERENCE_BATCHES * (REFERENCE_BATCHES - 1));
    WARN("reference spp=" << REFERENCE_FRAMES << " linear mean=" << referenceMean
                          << " standard error=" << math::Sqrt(referenceVariance));

    constexpr usize SEED_COUNT = 4;
    constexpr StaticArray<uint64, SEED_COUNT> SEEDS{{211901, 211902, 211903, 211904}};
    constexpr uint32 FRAME_COUNT = 64;
    constexpr uint32 MAXIMUM_MATCHED_FRAMES = 512;
    Array<float64> defaultMeans;
    Array<float64> authoredMeans;
    Array<float64> matchedMeans;
    for (uint64 seed : SEEDS)
    {
        Array<math::Vector3> pixels;
        const InitialProposalRun defaultRun = RenderTimedInitialProposal(fixture,
                                                                         RESTIR_INITIAL_ONLY,
                                                                         room,
                                                                         seed,
                                                                         { .MaximumFrames = FRAME_COUNT },
                                                                         pixels);
        ReportInitialProposalError("default", "equal samples/time", seed, defaultRun, pixels, reference, defaultMeans);
        const InitialProposalRun authoredRun = RenderTimedInitialProposal(fixture,
                                                                          RESTIR_AUTHORED_POWER,
                                                                          room,
                                                                          seed,
                                                                          { .MaximumFrames = FRAME_COUNT },
                                                                          pixels);
        ReportInitialProposalError("authored", "equal samples", seed, authoredRun, pixels, reference, authoredMeans);
        const FrameBudget matchedBudget =
        {
            .MaximumFrames = MAXIMUM_MATCHED_FRAMES,
            .GpuNanoseconds = defaultRun.GpuNanoseconds,
        };
        const InitialProposalRun matchedRun =
            RenderTimedInitialProposal(fixture, RESTIR_AUTHORED_POWER, room, seed, matchedBudget, pixels);
        REQUIRE(matchedRun.GpuNanoseconds >= defaultRun.GpuNanoseconds);
        ReportInitialProposalError("authored", "equal time", seed, matchedRun, pixels, reference, matchedMeans);
    }

    for (const Array<float64>* means : {&defaultMeans, &authoredMeans, &matchedMeans})
    {
        float64 mean = 0;
        for (float64 value : *means)
        {
            mean += value / static_cast<float64>(SEEDS.GetSize());
        }
        float64 sumSquared = 0;
        for (float64 value : *means)
        {
            const float64 difference = value - mean;
            sumSquared += difference * difference;
        }
        const float64 degreesOfFreedom = static_cast<float64>(SEEDS.GetSize() * (SEEDS.GetSize() - 1));
        const float64 standardError = math::Sqrt(sumSquared / degreesOfFreedom);
        const float64 combinedError = math::Sqrt(standardError * standardError + referenceVariance);
        CHECK(math::Abs(mean - referenceMean) <= ORACLE_STANDARD_ERRORS * combinedError);
        WARN("Across-seed linear mean=" << mean << " variance=" << sumSquared / (SEED_COUNT - 1)
                                        << " standard error=" << standardError);
    }
}

namespace
{
constexpr uint64 CELL_REVISION = 211901;
constexpr PackageLocation CELL_READOUT{LUDUS_RG3_RESTIR_DI_CELL_READOUT_DIRECTORY, "rg2_restir_di_cell_readout.lurgrt"};
constexpr PackageLocation CELLS{LUDUS_RG3_RESTIR_DI_CELLS_DIRECTORY, "rg2_restir_di_cells.lurgrt"};
constexpr usize BRIGHT_TILE = MANY_EMITTER_FIRST_LIGHT + 9;
constexpr usize CENTER_PIXEL = usize{HEIGHT / 2} * WIDTH + WIDTH / 2;

void MoveReceiver(ManyEmitterRoom& inoutRoom, float32 cameraXWorld)
{
    renderer::ViewDescription& camera = inoutRoom.Cameras[0];
    camera.CameraPosition.X = cameraXWorld;
    camera.WorldToClip.Columns[3].X = -cameraXWorld * camera.WorldToClip.Columns[0].X;
}

void CheckCellProbabilities(PreparedGraph& inoutGraph, const GraphGpuFixture& fixture, math::Vector3 expected)
{
    RenderFrame(inoutGraph.Graph, fixture);
    Array<math::Vector4> records;
    ReadAccumulation(inoutGraph.Graph, fixture, RESTIR_SHADE_PASS, records);
    const math::Vector4& sample = records[CENTER_PIXEL * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
    CAPTURE(sample.X, sample.Y, sample.Z);
    REQUIRE(IsOracleValue(sample.X, expected.X) == true);
    REQUIRE(IsOracleValue(sample.Y, expected.Y) == true);
    REQUIRE(IsOracleValue(sample.Z, expected.Z) == true);
}
} // namespace

TEST_CASE("World cells combine duplicate entries and reject obsolete emitter indices",
          "[initial-proposal][world-cell][gpu]")
{
    // Move the central back-wall hit across x=-0.2. Tile 9 lies on that boundary.
    // With sixteen base votes and four entries worth four votes each, the denominator is 32.
    GraphGpuFixture fixture;
    ManyEmitterRoom room;
    MoveReceiver(room, -.3F);
    PreparedGraph left(fixture, CELL_READOUT, room, CELL_REVISION);
    CheckCellProbabilities(left, fixture, {9.F / 32, 5.F / 32, 1.F / 32});
    left.Update(room, CELL_REVISION + 1);
    CheckCellProbabilities(left, fixture, {1.F / 16, 1.F / 16, 1.F / 16});
    room.Materials[BRIGHT_TILE].Emission = {};
    left.Update(room, CELL_REVISION + 2);
    CheckCellProbabilities(left, fixture, {1.F / 15, 1.F / 15, 1.F / 15});
}

TEST_CASE("Frozen adjacent cell and missing cell have the specified support", "[initial-proposal][world-cell][gpu]")
{
    GraphGpuFixture fixture;
    ManyEmitterRoom room;
    {
        MoveReceiver(room, -.1F);
        PreparedGraph right(fixture, CELL_READOUT, room, CELL_REVISION);
        CheckCellProbabilities(right, fixture, {1.F / 32, 9.F / 32, 1.F / 32});
    }
    MoveReceiver(room, .4F);
    PreparedGraph missing(fixture, CELL_READOUT, room, CELL_REVISION);
    CheckCellProbabilities(missing, fixture, {1.F / 16, 1.F / 16, 1.F / 16});
}

TEST_CASE("Measure the frozen cell proposal at the boundary and after light removal", "[.cell-benchmark]")
{
    const GraphGpuFixture fixture;
    ManyEmitterRoom room;
    constexpr usize FRAME_COUNT = 128;
    const auto measure = [&](PreparedGraph& inoutGraph, std::string_view label, uint64 beginning) {
        const uint64 setup = time::NowTicks() - beginning;
        rhi::StorageUsage usage;
        REQUIRE(rhi::GetStorageUsage(fixture.Device, usage) == rhi::RasterStatus::Ready);
        const usize residentRayBytes = ReadResidentRayBytes(fixture);
        Array<math::Vector4> records;
        float64 mean = 0;
        float64 sumSquared = 0;
        for (usize frame = 1; frame <= FRAME_COUNT; ++frame)
        {
            RenderFrame(inoutGraph.Graph, fixture);
            ReadAccumulation(inoutGraph.Graph, fixture, RESTIR_SHADE_PASS, records);
            const math::Vector4& sample = records[CENTER_PIXEL * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
            const float64 value = (static_cast<float64>(sample.X) + sample.Y + sample.Z) / 3;
            const float64 difference = value - mean;
            mean += difference / static_cast<float64>(frame);
            sumSquared += difference * (value - mean);
        }
        REQUIRE(mean > 0);
        WARN(label << " mean=" << mean << " variance=" << sumSquared / (FRAME_COUNT - 1) << " setup ns=" << setup
                   << " ray bytes=" << residentRayBytes << " resource bytes=" << usage.ResourceBytes);
    };
    MoveReceiver(room, -.3F);
    {
        const uint64 beginning = time::NowTicks();
        PreparedGraph left(fixture, CELLS, room, CELL_REVISION);
        measure(left, "left", beginning);
    }
    MoveReceiver(room, -.1F);
    const uint64 beginning = time::NowTicks();
    PreparedGraph right(fixture, CELLS, room, CELL_REVISION);
    measure(right, "right", beginning);
    room.Materials[BRIGHT_TILE].Emission = {};
    const uint64 rebuild = time::NowTicks();
    right.Update(room, CELL_REVISION + 1);
    measure(right, "removed", rebuild);
}
