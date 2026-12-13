#include "../src/internal/wave_polarization.h"
#include "wave_polarization_parity.h"
#include "wave_polarization_parity_layout.h"
#include "wave_rayleigh_reference.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>

// GPU parity of the volume phase matrices of polarimetric wave tracing (WavePhaseModel in wave_polarization.slang)
// with their CPU twin (src/wave_polarization.cpp) and the induced-dipole reference (wave_rayleigh_reference.h). The
// kernel scatters a camera measurement through one Rayleigh or depolarizing event on the GPU; every geometry of
// MakeRayleighCases runs with and without a camera analyzer.
namespace
{
using namespace ludus::foundation;
namespace internal = ludus::graphics::renderer::internal;
namespace testing = ludus::graphics::renderer::testing;
namespace rhi = ludus::graphics::rhi;
using internal::WavePhaseModel;
using rhi::RasterStatus;

constexpr uint64 TIMEOUT_NANOSECONDS = 30 * time::NANOSECONDS_PER_SECOND;
constexpr usize CASE_COUNT = LUDUS_WAVE_POLARIZATION_PARITY_CASE_COUNT;
constexpr usize WORDS_PER_RECORD = 4;
constexpr usize CASE_WORDS = CASE_COUNT * LUDUS_WAVE_POLARIZATION_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
constexpr usize RESULT_WORDS = CASE_COUNT * LUDUS_WAVE_POLARIZATION_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
constexpr usize CASE_BYTES = CASE_WORDS * sizeof(uint32);
constexpr usize RESULT_BYTES = RESULT_WORDS * sizeof(uint32);
constexpr usize ANALYZER_VARIANTS = 2;
constexpr usize MODEL_COUNT = 2;
static_assert(CASE_COUNT == testing::RAYLEIGH_CASE_COUNT * ANALYZER_VARIANTS * MODEL_COUNT,
              "Every geometry runs with and without an analyzer, for both phase models");
static_assert(CASE_COUNT % LUDUS_WAVE_POLARIZATION_PARITY_GROUP_SIZE == 0, "Cases fill whole groups");

/// One kernel case: a geometry, a phase model and whether the camera has an analyzer.
struct ParityCase final
{
    testing::RayleighCase Geometry{};
    WavePhaseModel Model = WavePhaseModel::Rayleigh;
    bool HasAnalyzer = false;
};

StaticArray<ParityCase, CASE_COUNT> MakeCases()
{
    const StaticArray<testing::RayleighCase, testing::RAYLEIGH_CASE_COUNT> geometries = testing::MakeRayleighCases();
    StaticArray<ParityCase, CASE_COUNT> result{};
    usize index = 0;
    for (const WavePhaseModel model : {WavePhaseModel::Rayleigh, WavePhaseModel::Depolarizing})
    {
        for (const bool hasAnalyzer : {false, true})
        {
            for (const testing::RayleighCase& geometry : geometries)
            {
                result[index] = {geometry, model, hasAnalyzer};
                ++index;
            }
        }
    }
    return result;
}

uint32 GetBits(float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

void WriteRecord(Array<uint32>& inoutWords, usize caseIndex, usize record, math::Vector3 value, uint32 word)
{
    const usize base = (caseIndex * LUDUS_WAVE_POLARIZATION_PARITY_CASE_RECORDS + record) * WORDS_PER_RECORD;
    inoutWords[base] = GetBits(value.X);
    inoutWords[base + 1] = GetBits(value.Y);
    inoutWords[base + 2] = GetBits(value.Z);
    inoutWords[base + 3] = word;
}

Array<uint32> EncodeCases(const StaticArray<ParityCase, CASE_COUNT>& cases)
{
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const testing::RayleighCase& geometry = cases[index].Geometry;
        WriteRecord(words, index, 0, geometry.IncidentWorld, static_cast<uint32>(cases[index].Model));
        WriteRecord(words, index, 1, geometry.ScatteredWorld, cases[index].HasAnalyzer == true ? 1 : 0);
        WriteRecord(words, index, 2, geometry.AnalyzerAxisWorld, 0);
        WriteRecord(words, index, 3, geometry.LightAxisWorld, 0);
    }
    return words;
}

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle)
{
    const uint64 start = time::NowTicks();
    RasterStatus status = rhi::GetStatus(device, handle);
    while (status == RasterStatus::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == RasterStatus::Ready);
}

bool IsAccepted(RasterStatus status) noexcept
{
    return status == RasterStatus::Ready || status == RasterStatus::Pending;
}

/// Run the parity kernel once over the encoded cases. Returns false without a native GPU adapter.
bool RunParityKernel(const Array<uint32>& caseWords, Array<uint32>& outResults)
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.RequiredProfile.Raster.MinBufferSize = RESULT_BYTES;
    description.RequiredProfile.Compute.MinStorageRange = RESULT_BYTES;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        return false;
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    REQUIRE(outResults.TryResize(RESULT_WORDS, uint32{0}) == true);
    rhi::BufferHandle cases;
    rhi::BufferHandle results;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = CASE_BYTES },
                                         {reinterpret_cast<const uint8*>(caseWords.GetData()), CASE_BYTES},
                                         cases)) == true);
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = RESULT_BYTES },
                                         {reinterpret_cast<const uint8*>(outResults.GetData()), RESULT_BYTES},
                                         results)) == true);
    const rhi::RasterShaderDescription shader = ludus::shaders::wave_polarization_parity::Compute();
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, shader.Bindings, layout)) == true);
    WaitReady(device, cases);
    WaitReady(device, results);
    WaitReady(device, shaderHandle);
    WaitReady(device, layout);
    constexpr usize BINDING_COUNT = 2;
    const StaticArray<rhi::RasterBindingResource, BINDING_COUNT> resources{{
        { .Binding = LUDUS_WAVE_POLARIZATION_PARITY_CASES_BINDING, .Buffer = cases, .Size = CASE_BYTES },
        { .Binding = LUDUS_WAVE_POLARIZATION_PARITY_RESULTS_BINDING, .Buffer = results, .Size = RESULT_BYTES },
    }};
    rhi::BindingSetHandle set;
    rhi::ComputePipelineHandle pipeline;
    REQUIRE(IsAccepted(rhi::CreateBindingSet(device, layout, {resources.GetData(), resources.GetSize()}, set)) == true);
    REQUIRE(IsAccepted(rhi::CreateComputePipeline(device, { .Shader = shaderHandle, .Layout = layout }, pipeline)) ==
            true);
    WaitReady(device, set);
    WaitReady(device, pipeline);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(device, graph) == RasterStatus::Ready);
    rhi::GraphVersion casesOriginal;
    rhi::GraphVersion casesVersion;
    rhi::GraphVersion resultsOriginal;
    rhi::GraphVersion resultsVersion;
    REQUIRE(rhi::ImportGraphBuffer(device, graph, cases, casesOriginal) == RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, casesOriginal, casesVersion) == RasterStatus::Ready);
    REQUIRE(rhi::ImportGraphBuffer(device, graph, results, resultsOriginal) == RasterStatus::Ready);
    REQUIRE(rhi::NextGraphVersion(device, graph, resultsOriginal, resultsVersion) == RasterStatus::Ready);
    const StaticArray<rhi::GraphUse, BINDING_COUNT> uses{{
        {casesVersion, rhi::GraphAccessMode::StorageReadWrite, 0, CASE_BYTES, rhi::RasterVisibility::Compute},
        {resultsVersion, rhi::GraphAccessMode::StorageReadWrite, 0, RESULT_BYTES, rhi::RasterVisibility::Compute},
    }};
    const rhi::ComputeDispatch dispatch
    {
        .Pipeline = pipeline,
        .Bindings = set,
        .Groups = {static_cast<uint32>(CASE_COUNT / LUDUS_WAVE_POLARIZATION_PARITY_GROUP_SIZE), 1, 1},
    };
    rhi::GraphPassDescription pass;
    pass.Name = "wave polarization parity";
    pass.Uses = uses.GetData();
    pass.UseCount = static_cast<uint32>(uses.GetSize());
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
    rhi::ReadbackTicket ticket;
    RasterStatus status = rhi::RequestBufferReadback(device, results, 0, RESULT_BYTES, ticket);
    const uint64 start = time::NowTicks();
    while (status == RasterStatus::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outResults.GetData()), RESULT_BYTES) ==
            RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
    return true;
}

float32 ReadResult(const Array<uint32>& results, usize caseIndex, usize record, usize word)
{
    float32 value = 0;
    std::memcpy(
        &value,
        &results[(caseIndex * LUDUS_WAVE_POLARIZATION_PARITY_RESULT_RECORDS + record) * WORDS_PER_RECORD + word],
        sizeof(value));
    return value;
}

math::Vector4 ReadRecord(const Array<uint32>& results, usize caseIndex, usize record)
{
    return {ReadResult(results, caseIndex, record, 0),
            ReadResult(results, caseIndex, record, 1),
            ReadResult(results, caseIndex, record, 2),
            ReadResult(results, caseIndex, record, 3)};
}

bool AreNear(math::Vector4 first, math::Vector4 second, float32 tolerance) noexcept
{
    return math::Abs(first.X - second.X) <= tolerance && math::Abs(first.Y - second.Y) <= tolerance &&
           math::Abs(first.Z - second.Z) <= tolerance && math::Abs(first.W - second.W) <= tolerance;
}
} // namespace

TEST_CASE("Volume phase matrices of polarimetric wave tracing match their CPU twin on the GPU",
          "[renderer][gpu][wave-polarization][parity]")
{
    rhi::Shutdown();
    struct RhiLifetime final
    {
        LUDUS_INLINE ~RhiLifetime() noexcept
        {
            rhi::Shutdown();
        }
    };
    const RhiLifetime lifetime;
    const StaticArray<ParityCase, CASE_COUNT> cases = MakeCases();
    const Array<uint32> words = EncodeCases(cases);
    Array<uint32> results;
    if (RunParityKernel(words, results) == false)
    {
        SKIP("No native GPU adapter.");
    }
    // Metal compiles with fast math: the GPU's binary32 division and square root may differ from the correctly
    // rounded C++ result by a few units in the last place. Every value is at most a few units in magnitude.
    constexpr float32 TWIN_TOLERANCE = 1e-5F;
    // The dipole reference is binary64; the transport rounds every input and operation to binary32.
    constexpr float64 REFERENCE_TOLERANCE = 1e-5;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const ParityCase& parityCase = cases[index];
        const testing::RayleighCase& geometry = parityCase.Geometry;
        INFO("case " << index << ", model " << static_cast<uint32>(parityCase.Model) << ", analyzer "
                     << parityCase.HasAnalyzer);
        internal::WavePolarization state = internal::MakeWaveSensorPolarization(geometry.ScatteredWorld,
                                                                                geometry.AnalyzerAxisWorld,
                                                                                parityCase.HasAnalyzer);
        const float32 cosine = math::Clamp(math::Dot(geometry.IncidentWorld, geometry.ScatteredWorld), -1.0F, 1.0F);
        internal::ScatterWavePhasePolarization(state, geometry.IncidentWorld, parityCase.Model);
        const math::Vector4 covector = ReadRecord(results, index, 0);
        const math::Vector4 axis = ReadRecord(results, index, 1);
        const math::Vector4 propagation = ReadRecord(results, index, 2);
        INFO("covector CPU " << state.Covector.X << ' ' << state.Covector.Y << ' ' << state.Covector.Z << ' '
                             << state.Covector.W << ", GPU " << covector.X << ' ' << covector.Y << ' ' << covector.Z
                             << ' ' << covector.W);
        CHECK(AreNear(covector, state.Covector, TWIN_TOLERANCE) == true);
        CHECK(AreNear(axis, {state.AxisWorld.X, state.AxisWorld.Y, state.AxisWorld.Z, axis.W}, TWIN_TOLERANCE) == true);
        CHECK(propagation.X == state.PropagationWorld.X);
        CHECK(propagation.Y == state.PropagationWorld.Y);
        CHECK(propagation.Z == state.PropagationWorld.Z);
        const float32 phase = internal::EvaluateWavePhase(parityCase.Model, cosine);
        CHECK(math::Abs(axis.W - phase) <= TWIN_TOLERANCE * phase);
        CHECK(AreNear(ReadRecord(results, index, 3),
                      internal::MakeWavePhaseMueller(parityCase.Model, cosine),
                      TWIN_TOLERANCE) == true);
        const float32 unpolarized = propagation.W;
        const float32 polarized = ReadResult(results, index, 4, 0);
        CHECK(math::Abs(unpolarized - internal::MeasureWaveUnpolarized(state)) <= TWIN_TOLERANCE);
        CHECK(math::Abs(polarized - internal::MeasureWaveLinearPolarizer(state, geometry.LightAxisWorld)) <=
              TWIN_TOLERANCE);
        if (parityCase.Model == WavePhaseModel::Depolarizing)
        {
            // The depolarizer keeps the unpolarized reading and reads half of it through any light polarizer.
            CHECK(covector.Y == 0);
            CHECK(covector.Z == 0);
            CHECK(covector.W == 0);
            CHECK(math::Abs(polarized - 0.5F * unpolarized) <= TWIN_TOLERANCE);
            continue;
        }
        const testing::RayleighReadings expected = testing::MeasureRayleighDipole(geometry);
        const float64 expectedUnpolarized = parityCase.HasAnalyzer == true ? expected.Analyzer : expected.Unpolarized;
        const float64 expectedPolarized = parityCase.HasAnalyzer == true ? expected.Both : expected.LightPolarizer;
        INFO("dipole " << expectedUnpolarized << ' ' << expectedPolarized << ", GPU " << unpolarized << ' '
                       << polarized);
        CHECK(math::Abs(static_cast<float64>(unpolarized) - expectedUnpolarized) <= REFERENCE_TOLERANCE);
        CHECK(math::Abs(static_cast<float64>(polarized) - expectedPolarized) <= REFERENCE_TOLERANCE);
    }
}
