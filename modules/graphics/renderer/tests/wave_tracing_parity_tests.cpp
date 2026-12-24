#include "../src/internal/spectral_sensor.h"
#include "../src/internal/wave_connection.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "../src/internal/wave_fraunhofer_diffraction.h"
#include "../src/internal/wave_scene_queries.h"
#include "wave_diffraction_reference.h"
#include "wave_fft_parity.h"
#include "wave_fft_parity_layout.h"
#include "wave_fft_reference.h"
#include "wave_scalar_parity.h"
#include "wave_tracing_parity.h"
#include "wave_tracing_parity_layout.h"
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/elliptical_cone.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer;
namespace math = ludus::foundation::math;
namespace rhi = ludus::graphics::rhi;
namespace threading = ludus::foundation::threading;
using rhi::RasterStatus;
constexpr uint64 TIMEOUT_NANOSECONDS = 30 * time::NANOSECONDS_PER_SECOND;
constexpr uint64 COLD_GPU_TIMEOUT_NANOSECONDS =
    LUDUS_RENDERER_TEST_COLD_GPU_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration COMPLETION_POLL_INTERVAL = time::Milliseconds(1);
constexpr usize CASE_COUNT = LUDUS_WAVE_PARITY_CASE_COUNT;
constexpr usize WORDS_PER_RECORD = 4;
constexpr usize CASE_WORDS = CASE_COUNT * LUDUS_WAVE_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
constexpr usize RESULT_WORDS = CASE_COUNT * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
constexpr usize CELL_COUNT = usize{LUDUS_WAVE_PARITY_RESOLUTION} * LUDUS_WAVE_PARITY_RESOLUTION;
template <typename Handle>
void WaitReady(rhi::DeviceHandle device,
               Handle handle,
               const char* resourceName = "GPU resource",
               uint64 timeoutNanoseconds = TIMEOUT_NANOSECONDS)
{
    REQUIRE(resourceName != nullptr);
    CAPTURE(resourceName, timeoutNanoseconds);
    const uint64 start = time::NowTicks();
    RasterStatus status = rhi::GetStatus(device, handle);
    while (status == RasterStatus::Pending && time::NowTicks() - start < timeoutNanoseconds)
    {
        REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = rhi::GetStatus(device, handle);
    }
    const uint64 elapsedNanoseconds = time::NowTicks() - start;
    CAPTURE(status, elapsedNanoseconds);
    REQUIRE(status == RasterStatus::Ready);
}

bool IsAccepted(RasterStatus status) noexcept
{
    return status == RasterStatus::Ready || status == RasterStatus::Pending;
}

struct ParityDispatch final
{
    rhi::RasterShaderDescription Shader = ludus::shaders::wave_tracing_parity::Compute();
    usize ResultWords = RESULT_WORDS;
    uint32 Groups = 1;
};

/// The kernel of the cases without scene queries, which compiles far faster than the default one.
ParityDispatch GetScalarParityDispatch() noexcept
{
    return { .Shader = ludus::shaders::wave_scalar_parity::Compute() };
}

/// A parity kernel on its own device, ready for repeated dispatches until rhi::Shutdown. Preparing the kernel takes one
/// to two minutes on lavapipe under ASan and a dispatch well under a second, so a case with several inputs prepares it
/// once.
struct PreparedParityKernel final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rhi::BindingLayoutHandle Layout;
    rhi::ComputePipelineHandle Pipeline;
    usize ResultWords = 0;
    uint32 Groups = 1;
};

/// Create the device and compile the kernel for inputs of up to `caseWordCount` words. Returns false when no GPU
/// adapter is available.
bool PrepareParityKernel(usize caseWordCount, PreparedParityKernel& outKernel, const ParityDispatch& parameters = {})
{
    const usize storageBytes = math::Max(caseWordCount, parameters.ResultWords) * sizeof(uint32);
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.Compute = true;
    description.RequiredProfile.Raster.MinBufferSize = storageBytes;
    description.RequiredProfile.Compute.MinStorageRange = storageBytes;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, { .Width = 8, .Height = 8 }, description, device, surface);
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        return false;
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::RasterShaderHandle shaderHandle;
    rhi::BindingLayoutHandle layout;
    REQUIRE(IsAccepted(rhi::CreateRasterShader(device, parameters.Shader, shaderHandle)) == true);
    REQUIRE(IsAccepted(rhi::CreateBindingLayout(device, parameters.Shader.Bindings, layout)) == true);
    WaitReady(device, shaderHandle, "wave parity shader", COLD_GPU_TIMEOUT_NANOSECONDS);
    WaitReady(device, layout);
    rhi::ComputePipelineHandle pipeline;
    REQUIRE(IsAccepted(rhi::CreateComputePipeline(device, { .Shader = shaderHandle, .Layout = layout }, pipeline)) ==
            true);
    WaitReady(device, pipeline, "wave parity pipeline", COLD_GPU_TIMEOUT_NANOSECONDS);
    outKernel =
    {
        .Device = device,
        .Surface = surface,
        .Layout = layout,
        .Pipeline = pipeline,
        .ResultWords = parameters.ResultWords,
        .Groups = parameters.Groups,
    };
    return true;
}

/// Run the prepared kernel over `caseWords` and read its results back.
void DispatchParityKernel(const PreparedParityKernel& kernel, const Array<uint32>& caseWords, Array<uint32>& outResults)
{
    const rhi::DeviceHandle device = kernel.Device;
    const rhi::SurfaceHandle surface = kernel.Surface;
    const usize caseBytes = caseWords.GetSize() * sizeof(uint32);
    const usize resultBytes = kernel.ResultWords * sizeof(uint32);
    REQUIRE(outResults.TryResize(kernel.ResultWords) == true);
    for (uint32& word : outResults)
    {
        word = 0;
    }
    rhi::BufferHandle cases;
    rhi::BufferHandle results;
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = caseBytes },
                                         {reinterpret_cast<const uint8*>(caseWords.GetData()), caseBytes},
                                         cases)) == true);
    REQUIRE(IsAccepted(rhi::CreateBuffer(device,
                                         { .Role = rhi::BufferRole::Storage, .Size = resultBytes },
                                         {reinterpret_cast<const uint8*>(outResults.GetData()), resultBytes},
                                         results)) == true);
    WaitReady(device, cases);
    WaitReady(device, results);
    constexpr usize BINDING_COUNT = 2;
    const StaticArray<rhi::RasterBindingResource, BINDING_COUNT> resources{{
        { .Binding = 0, .Buffer = cases, .Size = caseBytes },
        { .Binding = 1, .Buffer = results, .Size = resultBytes },
    }};
    rhi::BindingSetHandle set;
    REQUIRE(IsAccepted(rhi::CreateBindingSet(device, kernel.Layout, {resources.GetData(), resources.GetSize()}, set)) ==
            true);
    WaitReady(device, set);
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
        {casesVersion, rhi::GraphAccessMode::StorageReadWrite, 0, caseBytes, rhi::RasterVisibility::Compute},
        {resultsVersion, rhi::GraphAccessMode::StorageReadWrite, 0, resultBytes, rhi::RasterVisibility::Compute},
    }};
    const rhi::ComputeDispatch dispatch
    {
        .Pipeline = kernel.Pipeline,
        .Bindings = set,
        .Groups = {kernel.Groups, 1, 1},
    };
    rhi::GraphPassDescription pass;
    pass.Name = "wave tracing parity";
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
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        executed = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    }
    REQUIRE(executed == RasterStatus::Ready);
    // Report each submission's time, cold for the first, so software-adapter runs show their headroom against the
    // budget.
    const uint64 submitted = time::NowTicks();
    WaitReady(device, completion, "wave parity submission", COLD_GPU_TIMEOUT_NANOSECONDS);
    WARN("wave parity submission took " << static_cast<float64>(time::NowTicks() - submitted) /
                                               static_cast<float64>(time::NANOSECONDS_PER_SECOND)
                                        << " s of " << COLD_GPU_TIMEOUT_NANOSECONDS / time::NANOSECONDS_PER_SECOND
                                        << " s");
    rhi::ReadbackTicket ticket;
    RasterStatus status = rhi::RequestBufferReadback(device, results, 0, resultBytes, ticket);
    const uint64 start = time::NowTicks();
    while (status == RasterStatus::Pending && time::NowTicks() - start < TIMEOUT_NANOSECONDS)
    {
        REQUIRE(rhi::PollLifetime(device) == RasterStatus::Ready);
        threading::SleepFor(COMPLETION_POLL_INTERVAL);
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, reinterpret_cast<uint8*>(outResults.GetData()), resultBytes) ==
            RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == RasterStatus::Ready);
    UNSCOPED_INFO("Validation readback, including copy and polling: " << time::NowTicks() - start << " ns");
}

/// Prepare the kernel and run it once over `caseWords`. Returns false when no GPU adapter is available.
bool RunParityKernel(const Array<uint32>& caseWords, Array<uint32>& outResults, const ParityDispatch& parameters = {})
{
    PreparedParityKernel kernel;
    if (PrepareParityKernel(caseWords.GetSize(), kernel, parameters) == false)
    {
        return false;
    }
    DispatchParityKernel(kernel, caseWords, outResults);
    return true;
}

void WriteFloat(usize index, Array<uint32>& outWords, float64 value)
{
    const float32 narrowed = static_cast<float32>(value);
    std::memcpy(&outWords[index], &narrowed, sizeof(narrowed));
}
float64 ReadFloat(const Array<uint32>& words, usize index)
{
    float32 value = 0;
    std::memcpy(&value, &words[index], sizeof(value));
    return static_cast<float64>(value);
}
} // namespace

TEST_CASE("Scalar wave transport and beam propagation match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-tracing][parity]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base = index * LUDUS_WAVE_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
        WriteFloat(base, words, 0.02 + 0.002 * static_cast<float64>(index));
        WriteFloat(base + 1, words, 0.01);
        WriteFloat(base + 2, words, 0.02);
        WriteFloat(base + 3, words, 0.3);
        WriteFloat(base + 4, words, 0.4);
        words[base + 5] = LUDUS_WAVE_PARITY_RESOLUTION;
        WriteFloat(base + 6, words, 0.02 * static_cast<float64>(index));
        WriteFloat(base + 7, words, -0.01 * static_cast<float64>(index));
        WriteFloat(base + 8, words, 4);
        WriteFloat(base + 9, words, 0.001 * static_cast<float64>(index));
        WriteFloat(base + 10, words, 2);
        for (usize cell = 0; cell < CELL_COUNT; ++cell)
        {
            const usize x = cell % LUDUS_WAVE_PARITY_RESOLUTION;
            const bool isOpen = index % 4 == 0 || (index % 4 == 1 && x < 12) ||
                                (index % 4 == 2 && ((x >= 8 && x < 12) || (x >= 20 && x < 24)));
            WriteFloat(base + LUDUS_WAVE_PARITY_HEADER_RECORDS * WORDS_PER_RECORD + cell,
                       words,
                       isOpen == true ? 1 : 0);
        }
    }
    Array<uint32> results;
    if (RunParityKernel(words, results, GetScalarParityDispatch()) == false)
    {
        SKIP("No native GPU adapter");
    }
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        CAPTURE(index);
        const usize base = index * LUDUS_WAVE_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
        const WaveAperture aperture{ReadFloat(words, base),
                                    ReadFloat(words, base + 1),
                                    ReadFloat(words, base + 2),
                                    ReadFloat(words, base + 3),
                                    ReadFloat(words, base + 4),
                                    LUDUS_WAVE_PARITY_RESOLUTION};
        const math::Vector3d receiverApertureWorld{ReadFloat(words, base + 6),
                                                   ReadFloat(words, base + 7),
                                                   ReadFloat(words, base + 8)};
        Array<float64> transmission;
        REQUIRE(transmission.TryResize(CELL_COUNT) == true);
        for (usize cell = 0; cell < transmission.GetSize(); ++cell)
        {
            transmission[cell] = ReadFloat(words, base + LUDUS_WAVE_PARITY_HEADER_RECORDS * WORDS_PER_RECORD + cell);
        }
        WaveField field;
        REQUIRE(TryEvaluateWaveAperture(aperture,
                                        {transmission.GetData(), transmission.GetSize()},
                                        receiverApertureWorld,
                                        field) == true);
        WaveBeam propagated;
        WaveMoments moments;
        REQUIRE(TryPropagateWaveBeam({aperture.WavelengthWorld,
                                      aperture.SigmaXWorldSquared,
                                      aperture.SigmaYWorldSquared,
                                      ReadFloat(words, base + 9)},
                                     ReadFloat(words, base + 10),
                                     propagated,
                                     moments) == true);
        const usize resultBase = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        CHECK(math::Abs(ReadFloat(results, resultBase) - field.Real) < 1e-5);
        CHECK(math::Abs(ReadFloat(results, resultBase + 1) - field.Imaginary) < 1e-5);
        CHECK(math::Abs(ReadFloat(results, resultBase + 2) -
                        (field.Real * field.Real + field.Imaginary * field.Imaginary)) < 1e-5);
        CHECK(ReadFloat(results, resultBase + 3) == 1);
        CHECK(math::Abs(ReadFloat(results, resultBase + 4) - moments.VarianceXWorldSquared) < 1e-7);
        CHECK(math::Abs(ReadFloat(results, resultBase + 5) - moments.VarianceYWorldSquared) < 1e-7);
        // float32 tau and Metal reciprocal rounding contribute up to three ulps to the covariance.
        CHECK(math::Abs(ReadFloat(results, resultBase + 6) - moments.CovarianceX) < 2e-7);
        CHECK(math::Abs(ReadFloat(results, resultBase + 7) - moments.CovarianceY) < 2e-7);
    }
}

TEST_CASE("Elliptical cone GPU extrema match the independent float64 oracle",
          "[renderer][gpu][reference-compute][elliptical-cone][parity]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    PreparedParityKernel kernel;
    if (PrepareParityKernel(CASE_WORDS, kernel, GetScalarParityDispatch()) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    // Rotate an oblique triangle through the beam footprint, exercising plane and edge extrema,
    // cylindrical and opening envelopes, nonzero origins, clipping and misses.
    for (usize batch = 0; batch < 8; ++batch)
    {
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const usize base = index * LUDUS_WAVE_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
            const float64 angle = static_cast<float64>(batch * CASE_COUNT + index) * 0.37;
            WriteFloat(base, words, 2);
            WriteFloat(base + 1, words, -3);
            WriteFloat(base + 2, words, 1);
            WriteFloat(base + 3, words, batch % 2 == 0 ? 0.2 : 0);
            WriteFloat(base + 4, words, 0);
            WriteFloat(base + 5, words, 0);
            WriteFloat(base + 6, words, 1);
            WriteFloat(base + 7, words, batch % 3 == 0 ? 0 : 0.1);
            WriteFloat(base + 8, words, math::Cos(angle));
            WriteFloat(base + 9, words, math::Sin(angle));
            WriteFloat(base + 10, words, 0);
            words[base + 11] = LUDUS_WAVE_PARITY_CONE_TAG;
            WriteFloat(base + 12, words, batch % 2 == 0 ? 0.25 : 1);
            WriteFloat(base + 13, words, 0.1);
            WriteFloat(base + 14, words, 8);
            const float64 offset = static_cast<float64>(index) * 0.1;
            WriteFloat(base + 16, words, 1.5 + offset);
            WriteFloat(base + 17, words, -4);
            WriteFloat(base + 18, words, 2);
            WriteFloat(base + 20, words, 2.5 + offset);
            WriteFloat(base + 21, words, -4);
            WriteFloat(base + 22, words, 4);
            WriteFloat(base + 24, words, 2 + offset);
            WriteFloat(base + 25, words, -2);
            WriteFloat(base + 26, words, 3);
        }
        Array<uint32> results;
        DispatchParityKernel(kernel, words, results);
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            INFO("batch " << batch << " case " << index);
            const usize base = index * LUDUS_WAVE_PARITY_CASE_RECORDS * WORDS_PER_RECORD;
            const auto readVector = [&](usize position) {
                return math::Vector3d{ReadFloat(words, base + position),
                                      ReadFloat(words, base + position + 1),
                                      ReadFloat(words, base + position + 2)};
            };
            math::EllipticalCone cone;
            cone.OriginWorld = readVector(0);
            cone.RadiusWorld = ReadFloat(words, base + 3);
            cone.DirectionWorld = readVector(4);
            cone.Slope = ReadFloat(words, base + 7);
            cone.AxisXWorld = readVector(8);
            cone.MinorToMajor = ReadFloat(words, base + 12);
            cone.NearWorld = ReadFloat(words, base + 13);
            cone.FarWorld = ReadFloat(words, base + 14);
            const math::ConeTriangle triangle{readVector(16), readVector(20), readVector(24)};
            math::ConeTriangleIntersection intersection;
            REQUIRE(math::TryIntersectEllipticalConeTriangle(cone, triangle, intersection) == true);
            const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
            REQUIRE(ReadFloat(results, destination + 3) == 1);
            REQUIRE((ReadFloat(results, destination + 2) == 1) == intersection.IsHit);
            if (intersection.IsHit == true)
            {
                CHECK(math::Abs(ReadFloat(results, destination) - intersection.NearWorld) < 2e-4);
                CHECK(math::Abs(ReadFloat(results, destination + 1) - intersection.FarWorld) < 2e-4);
                const math::Vector3d barycentric{ReadFloat(results, destination + 4),
                                                 ReadFloat(results, destination + 5),
                                                 ReadFloat(results, destination + 6)};
                const math::Vector3d pointWorld = triangle.FirstWorld * barycentric.X +
                                                  triangle.SecondWorld * barycentric.Y +
                                                  triangle.ThirdWorld * barycentric.Z;
                CHECK(math::Abs(math::Dot(pointWorld - cone.OriginWorld, cone.DirectionWorld) -
                                intersection.NearWorld) < 2e-4);
            }
        }
    }
}

namespace
{
/// Pack the BVH, triangles and leaf order of `scene` after the case cones, as the region fixture reads them.
void PackParityScene(const ludus::graphics::renderer::internal::ReferenceSceneData& scene, Array<uint32>& inoutWords)
{
    const usize nodeFirst = LUDUS_WAVE_PARITY_REGION_CONE_FIRST + CASE_COUNT * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS;
    const usize triangleFirst = nodeFirst + scene.Nodes.GetSize() * 3;
    const usize orderFirst = triangleFirst + scene.Triangles.GetSize() * 3;
    REQUIRE(orderFirst * WORDS_PER_RECORD + scene.Order.GetSize() < CASE_WORDS);
    inoutWords[0] = static_cast<uint32>(nodeFirst);
    inoutWords[1] = static_cast<uint32>(scene.Nodes.GetSize());
    inoutWords[2] = static_cast<uint32>(triangleFirst);
    inoutWords[4] = static_cast<uint32>(orderFirst);
    inoutWords[5] = static_cast<uint32>(scene.Triangles.GetSize());
    const auto writeVector = [&inoutWords](usize position, math::Vector3 value) {
        WriteFloat(position, inoutWords, static_cast<float64>(value.X));
        WriteFloat(position + 1, inoutWords, static_cast<float64>(value.Y));
        WriteFloat(position + 2, inoutWords, static_cast<float64>(value.Z));
    };
    for (usize index = 0; index < scene.Nodes.GetSize(); ++index)
    {
        const ludus::graphics::renderer::internal::ReferenceBvhNode& node = scene.Nodes[index];
        const usize base = (nodeFirst + index * 3) * WORDS_PER_RECORD;
        writeVector(base, node.Bounds.Min);
        writeVector(base + WORDS_PER_RECORD, node.Bounds.Max);
        inoutWords[base + 3] = node.Left;
        inoutWords[base + 7] = node.Right;
        inoutWords[base + 8] = node.First;
        inoutWords[base + 9] = node.Count;
    }
    for (usize index = 0; index < scene.Triangles.GetSize(); ++index)
    {
        for (usize corner = 0; corner < 3; ++corner)
        {
            writeVector((triangleFirst + index * 3 + corner) * WORDS_PER_RECORD,
                        scene.Triangles[index].Positions[corner]);
        }
        inoutWords[orderFirst * WORDS_PER_RECORD + index] = scene.Order[index];
    }
}
/// Compare the interaction regions and connection fields of cones through ten triangle layers with the CPU scene BVH,
/// optionally with a wall grazing the cones' near field.
/// @param wavelengthsWorld Wavelengths of the connections evaluated through those regions.
template <usize WAVELENGTH_COUNT>
void CheckWaveRegionParity(const PreparedParityKernel& kernel,
                           bool hasGrazingWall,
                           const StaticArray<float64, WAVELENGTH_COUNT>& wavelengthsWorld)
{
    namespace internal = ludus::graphics::renderer::internal;
    CAPTURE(hasGrazingWall);
    internal::ReferenceSceneData scene;
    for (uint32 layer = 0; layer < 10; ++layer)
    {
        for (uint32 column = 0; column < 10; ++column)
        {
            internal::ReferenceTriangle triangle;
            const float32 x = static_cast<float32>(column) * 0.3F - 1;
            const float32 z = static_cast<float32>(layer) * 0.2F + 2;
            triangle.Positions[0] = {x, -1, z};
            triangle.Positions[1] = {x + 1, -1, z};
            triangle.Positions[2] = {x, 1, z};
            triangle.Area = 1;
            triangle.GeometricNormal = {0, 0, 1};
            REQUIRE(scene.Triangles.TryAdd(triangle) == true);
        }
    }
    if (hasGrazingWall == true)
    {
        internal::ReferenceTriangle wall;
        wall.Positions[0] = {-0.001F, -1, 0};
        wall.Positions[1] = {-0.001F, 1, 0};
        wall.Positions[2] = {-0.001F, -1, 10};
        wall.Area = 10;
        wall.GeometricNormal = {1, 0, 0};
        REQUIRE(scene.Triangles.TryAdd(wall) == true);
        wall.Positions[0] = {-0.001F, 1, 0};
        wall.Positions[1] = {-0.001F, 1, 10};
        REQUIRE(scene.Triangles.TryAdd(wall) == true);
    }
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    PackParityScene(scene, words);
    words[3] = LUDUS_WAVE_PARITY_REGION_TAG;
    StaticArray<math::EllipticalCone, CASE_COUNT> cones;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        WriteFloat(base, words, static_cast<float64>(index) * 0.17);
        WriteFloat(base + 3, words, 0.2);
        WriteFloat(base + 6, words, 1);
        WriteFloat(base + 7, words, 0.02);
        WriteFloat(base + 8, words, 1);
        WriteFloat(base + 12, words, 0.3);
        WriteFloat(base + 14, words, 10);
        math::EllipticalCone& cone = cones[index];
        cone.OriginWorld.X = ReadFloat(words, base);
        cone.RadiusWorld = ReadFloat(words, base + 3);
        cone.Slope = ReadFloat(words, base + 7);
        cone.MinorToMajor = ReadFloat(words, base + 12);
        cone.FarWorld = ReadFloat(words, base + 14);
    }
    Array<uint32> results;
    DispatchParityKernel(kernel, words, results);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        INFO("region " << index);
        internal::WaveInteractionRegion region;
        REQUIRE(internal::FindWaveInteractionRegion(scene, cones[index], region) == RasterStatus::Ready);
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
        CHECK(results[destination + 2] == region.TriangleCount);
        CHECK(math::Abs(ReadFloat(results, destination) - region.Frustum.NearWorld) < 2e-5);
        CHECK(math::Abs(ReadFloat(results, destination + 1) - region.Frustum.FarWorld) < 2e-5);
        uint32 hash = 0;
        for (uint32 slot = 0; slot < region.TriangleCount; ++slot)
        {
            hash = hash * LUDUS_WAVE_PARITY_REGION_HASH_FACTOR + region.Triangles[slot];
        }
        CHECK(results[destination + 4] == hash);
    }
    // Run the same production connection propagator through these scene regions, including successive masks.
    words[3] = LUDUS_WAVE_PARITY_CONNECTION_TAG;
    for (const float64 wavelengthWorld : wavelengthsWorld)
    {
        CAPTURE(wavelengthWorld);
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const usize base = (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) *
                               WORDS_PER_RECORD;
            WriteFloat(base + 15, words, wavelengthWorld);
        }
        DispatchParityKernel(kernel, words, results);
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            INFO("connection " << index);
            WaveField field;
            const usize base = (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) *
                               WORDS_PER_RECORD;
            REQUIRE(internal::EvaluateWaveConnection(scene,
                                                     cones[index].OriginWorld,
                                                     cones[index].DirectionWorld,
                                                     cones[index].FarWorld,
                                                     ReadFloat(words, base + 15),
                                                     field) == RasterStatus::Ready);
            const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
            REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
            CHECK(math::Abs(ReadFloat(results, destination) - field.Real) < 3e-4);
            CHECK(math::Abs(ReadFloat(results, destination + 1) - field.Imaginary) < 3e-4);
            CHECK(math::Abs(ReadFloat(results, destination + 2) - field.Real * field.Real -
                            field.Imaginary * field.Imaginary) < 3e-4);
        }
    }
}
} // namespace

TEST_CASE("Wave region GPU traversal matches the CPU scene BVH",
          "[renderer][gpu][reference-compute][wave-region][parity]")
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    // One kernel serves both scenes. Catch2 sections would prepare it again for each (batch 50995707165 reached 900 s).
    PreparedParityKernel kernel;
    if (PrepareParityKernel(CASE_WORDS, kernel) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    constexpr float64 LATTICE_WAVELENGTH_WORLD = 0.01;
    constexpr float64 VISIBLE_WAVELENGTH_WORLD = 550e-9;
    CheckWaveRegionParity(kernel, false, StaticArray<float64, 2>{{LATTICE_WAVELENGTH_WORLD, VISIBLE_WAVELENGTH_WORLD}});
    CheckWaveRegionParity(kernel, true, StaticArray<float64, 1>{{LATTICE_WAVELENGTH_WORLD}});
}

namespace
{
} // namespace

namespace
{
/// One sweep of point-source edge connections: receivers on the wall z = -1 at y = 0, from FirstReceiverX in steps of
/// StepX.
struct EdgeConnectionSweep final
{
    math::Vector3d SourceWorld{};
    float64 FirstReceiverX = 0;
    float64 StepX = 0;
    float64 WavelengthWorld = 0;
    /// Hold the receiver and scale the declared wavelength of 550 nm light across 380-780 nm, as a spectral path's
    /// connections do (ReferenceOpticalSpectrum::Visible).
    bool IsSpectral = false;
};
/// The CPU oracle's and the GPU's fields for each case of a sweep, and the float32 receivers both evaluated.
struct EdgeConnectionFields final
{
    StaticArray<WaveField, CASE_COUNT> Cpu{};
    StaticArray<WaveField, CASE_COUNT> Gpu{};
    StaticArray<math::Vector3d, CASE_COUNT> ReceiversWorld{};
};
/// Run `sweep` through the GPU fixture in the mode `tag` names (UTD or Fraunhofer connections) and evaluate the CPU
/// oracle of the same operator on the same float32 inputs.
void RunEdgeConnectionSweep(const PreparedParityKernel& kernel,
                            const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                            uint32 tag,
                            const EdgeConnectionSweep& sweep,
                            EdgeConnectionFields& outFields)
{
    namespace internal = ludus::graphics::renderer::internal;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    PackParityScene(scene, words);
    words[3] = tag;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const math::Vector3d receiverWorld{sweep.FirstReceiverX + sweep.StepX * static_cast<float64>(index), 0, -1};
        const math::Vector3d deltaWorld = receiverWorld - sweep.SourceWorld;
        const float64 distanceWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        WriteFloat(base, words, sweep.SourceWorld.X);
        WriteFloat(base + 1, words, sweep.SourceWorld.Y);
        WriteFloat(base + 2, words, sweep.SourceWorld.Z);
        WriteFloat(base + 4, words, deltaWorld.X / distanceWorld);
        WriteFloat(base + 5, words, deltaWorld.Y / distanceWorld);
        WriteFloat(base + 6, words, deltaWorld.Z / distanceWorld);
        WriteFloat(base + 12, words, 1);
        WriteFloat(base + 14, words, distanceWorld);
        const float64 visibleNanometers =
            LUDUS_SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS +
            (LUDUS_SPECTRUM_WAVELENGTH_MAXIMUM_NANOMETERS - LUDUS_SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS) *
                static_cast<float64>(index) / static_cast<float64>(CASE_COUNT - 1);
        WriteFloat(base + 15,
                   words,
                   sweep.IsSpectral == true
                       ? sweep.WavelengthWorld * visibleNanometers / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS
                       : sweep.WavelengthWorld);
    }
    Array<uint32> results;
    DispatchParityKernel(kernel, words, results);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        const math::Vector3d originWorld{ReadFloat(words, base),
                                         ReadFloat(words, base + 1),
                                         ReadFloat(words, base + 2)};
        const math::Vector3d directionWorld{ReadFloat(words, base + 4),
                                            ReadFloat(words, base + 5),
                                            ReadFloat(words, base + 6)};
        const float64 distanceWorld = ReadFloat(words, base + 14);
        const math::Vector3d receiverWorld = originWorld + directionWorld * distanceWorld;
        WaveField field;
        using EdgeConnectionEvaluator = decltype(&internal::EvaluateUtdConnectionToReceiver);
        const EdgeConnectionEvaluator evaluate = tag == LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG
                                                     ? internal::EvaluateFraunhoferConnectionToReceiver
                                                     : internal::EvaluateUtdConnectionToReceiver;
        REQUIRE(evaluate(scene,
                         originWorld,
                         receiverWorld,
                         directionWorld,
                         distanceWorld,
                         ReadFloat(words, base + 15),
                         field) == RasterStatus::Ready);
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        INFO("connection " << index);
        REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
        outFields.Cpu[index] = field;
        outFields.Gpu[index] = {ReadFloat(results, destination), ReadFloat(results, destination + 1)};
        outFields.ReceiversWorld[index] = receiverWorld;
    }
}
enum class EdgeConnectionScene : uint8
{
    DesignWavelengthDoubleSlit,
    VisibleWavelengthKnifeEdge,
    SlitAcrossVisibleSpectrum,
    EdgesEitherSideOfEnvelopeCone,
    DesignWavelengthWedge,
    Count,
};
/// Run one scene's edge-connection sweep through the GPU fixture in the mode `tag` names and compare it with the CPU
/// oracle of the same operator.
void CheckEdgeConnectionScene(const PreparedParityKernel& kernel, uint32 tag, EdgeConnectionScene fixture)
{
    namespace internal = ludus::graphics::renderer::internal;
    CAPTURE(static_cast<uint32>(fixture));
    // The double-slit scene's screen (two 4 cm openings 20 cm apart) and a right-angle wedge beside it. Receivers
    // sweep the wall at z = -1 through the slit fringes, a lit slit image and the wedge's shadow boundary.
    internal::ReferenceSceneData scene;
    const auto addTriangle = [&scene](math::Vector3 first, math::Vector3 second, math::Vector3 third) {
        internal::ReferenceTriangle triangle;
        triangle.Positions[0] = first;
        triangle.Positions[1] = second;
        triangle.Positions[2] = third;
        triangle.Area = 1;
        triangle.GeometricNormal = {0, 0, 1};
        REQUIRE(scene.Triangles.TryAdd(triangle) == true);
    };
    constexpr float32 HALF_HEIGHT_WORLD = 2;
    const auto addRectangleAtDepth = [&addTriangle](float32 left, float32 right, float32 z) {
        addTriangle({left, -HALF_HEIGHT_WORLD, z}, {right, -HALF_HEIGHT_WORLD, z}, {right, HALF_HEIGHT_WORLD, z});
        addTriangle({left, -HALF_HEIGHT_WORLD, z}, {right, HALF_HEIGHT_WORLD, z}, {left, HALF_HEIGHT_WORLD, z});
    };
    const auto addRectangle = [&addRectangleAtDepth](float32 left, float32 right) {
        addRectangleAtDepth(left, right, 0);
    };
    float64 wavelengthWorld = 0.005;
    math::Vector3d sourceWorld{0, 0, 0.5};
    float64 receiverFirstX = -0.35;
    float64 receiverStepX = 0.7 / static_cast<float64>(CASE_COUNT - 1);
    bool isSpectralSweep = false;
    if (fixture == EdgeConnectionScene::DesignWavelengthDoubleSlit)
    {
        addRectangle(-2, -0.12F);
        addRectangle(-0.08F, 0.08F);
        addRectangle(0.12F, 2);
    }
    if (fixture == EdgeConnectionScene::VisibleWavelengthKnifeEdge)
    {
        // At 550 nm the envelope spans about a millimetre, so receivers straddle the edge's shadow boundary.
        addRectangle(-2, 0);
        wavelengthWorld = 550e-9;
        receiverFirstX = -0.002;
        receiverStepX = 0.004 / static_cast<float64>(CASE_COUNT - 1);
    }
    if (fixture == EdgeConnectionScene::SlitAcrossVisibleSpectrum)
    {
        addRectangle(-2, -0.05F);
        addRectangle(0.05F, 2);
        isSpectralSweep = true;
        receiverFirstX = 0.12;
        receiverStepX = 0;
    }
    if (fixture == EdgeConnectionScene::EdgesEitherSideOfEnvelopeCone)
    {
        // The envelope cone grows from 10.4 cm at the source to 20.7 cm at the receiver (wave_edge_diffraction_tests,
        // [wave-cone]). The edge 0.165 m off the axis near the receiver is inside it and diffracts; the edge 0.135 m
        // off the axis near the source is outside it, although the old 14.7 cm cylinder held both.
        addRectangleAtDepth(0.165F, 2, -0.7F);
        addRectangleAtDepth(-2, -0.135F, 0.2F);
        receiverFirstX = -0.02;
        receiverStepX = 0.04 / static_cast<float64>(CASE_COUNT - 1);
    }
    if (fixture == EdgeConnectionScene::DesignWavelengthWedge)
    {
        // Faces along -z and -x from the +y edge; the source at (-0.5, 0, 0.5) puts the shadow boundary at x = 1.
        addTriangle({0, -HALF_HEIGHT_WORLD, 0}, {0, HALF_HEIGHT_WORLD, 0}, {0, -HALF_HEIGHT_WORLD, -1});
        addTriangle({0, -HALF_HEIGHT_WORLD, 0}, {-1, -HALF_HEIGHT_WORLD, 0}, {0, HALF_HEIGHT_WORLD, 0});
        sourceWorld = {-0.5, 0, 0.5};
        receiverFirstX = 0.8;
        receiverStepX = 0.4 / static_cast<float64>(CASE_COUNT - 1);
    }
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    EdgeConnectionFields fields;
    RunEdgeConnectionSweep(kernel,
                           scene,
                           tag,
                           {
                               .SourceWorld = sourceWorld,
                               .FirstReceiverX = receiverFirstX,
                               .StepX = receiverStepX,
                               .WavelengthWorld = wavelengthWorld,
                               .IsSpectral = isSpectralSweep,
                           },
                           fields);
    // float32 GPU geometry and phases against the float64 oracle on the same float32 inputs. On an Apple M5 the
    // largest component differences were 2.3e-6 at 5 mm and 6.7e-5 at 550 nm, where phases span more cycles.
    constexpr float64 FIELD_TOLERANCE = 5e-4;
    usize diffractingCount = 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const WaveField field = fields.Cpu[index];
        const WaveField gpu = fields.Gpu[index];
        INFO("connection " << index << " cpu " << field.Real << "," << field.Imaginary << " gpu " << gpu.Real << ","
                           << gpu.Imaginary);
        CHECK(math::Abs(gpu.Real - field.Real) < FIELD_TOLERANCE);
        CHECK(math::Abs(gpu.Imaginary - field.Imaginary) < FIELD_TOLERANCE);
        // Every sweep crosses diffracted fields; a GPU that dropped the edges would return only 0 or 1.
        if (field.Imaginary != 0)
        {
            ++diffractingCount;
        }
    }
    CHECK(diffractingCount > CASE_COUNT / 2);
}
/// Check every edge-connection scene with one prepared kernel. Catch2 sections would prepare it again for each scene.
void CheckEdgeConnectionParity(uint32 tag)
{
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    PreparedParityKernel kernel;
    if (PrepareParityKernel(CASE_WORDS, kernel) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    for (uint8 index = 0; index < static_cast<uint8>(EdgeConnectionScene::Count); ++index)
    {
        CheckEdgeConnectionScene(kernel, tag, static_cast<EdgeConnectionScene>(index));
    }
}
} // namespace

TEST_CASE("UTD edge diffraction GPU connections match the CPU oracle",
          "[renderer][gpu][reference-compute][wave-utd][parity]")
{
    CheckEdgeConnectionParity(LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG);
}

TEST_CASE("Fraunhofer edge diffraction GPU connections match the CPU oracle",
          "[renderer][gpu][reference-compute][wave-fraunhofer][parity]")
{
    CheckEdgeConnectionParity(LUDUS_WAVE_PARITY_FRAUNHOFER_CONNECTION_TAG);
}

namespace
{
/// Operator of a relayed chain case; the values of WaveConnectionOperator in wave_relay.slang.
enum class ChainOperator : uint8
{
    AngularSpectrum = 0,
    UtdEdgeDiffraction = 1,
    FraunhoferEdgeDiffraction = 2,
    UtdMultipleEdgeDiffraction = 3,
};
/// A relayed chain sweep: a base chain of up to three legs, shifted along `stepWorld` for each case.
struct ChainSweep final
{
    StaticArray<math::Vector3d, 4> VerticesWorld{};
    StaticArray<float64, 3> RefractiveIndices{1, 1, 1};
    uint32 LegCount = 0;
    uint32 ReflectionMask = 0;
    math::Vector3d FirstShiftWorld{};
    math::Vector3d StepWorld{};
};
/// Run a relayed chain sweep through the GPU fixture and compare each case with the CPU oracle.
void CheckChainParity(const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                      const ChainSweep& sweep,
                      ChainOperator connectionOperator,
                      float64 wavelengthWorld)
{
    namespace internal = ludus::graphics::renderer::internal;
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    PackParityScene(scene, words);
    words[3] = LUDUS_WAVE_PARITY_CHAIN_TAG;
    const usize settings = LUDUS_WAVE_PARITY_CHAIN_RECORD * WORDS_PER_RECORD;
    WriteFloat(settings, words, wavelengthWorld);
    words[settings + 1] = static_cast<uint32>(connectionOperator);
    words[settings + 2] = sweep.LegCount;
    words[settings + 3] = sweep.ReflectionMask;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const math::Vector3d shiftWorld = sweep.FirstShiftWorld + sweep.StepWorld * static_cast<float64>(index);
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        for (usize vertex = 0; vertex <= sweep.LegCount; ++vertex)
        {
            const math::Vector3d positionWorld = sweep.VerticesWorld[vertex] + shiftWorld;
            const usize record = base + vertex * WORDS_PER_RECORD;
            WriteFloat(record, words, positionWorld.X);
            WriteFloat(record + 1, words, positionWorld.Y);
            WriteFloat(record + 2, words, positionWorld.Z);
            WriteFloat(record + 3, words, vertex < sweep.LegCount ? sweep.RefractiveIndices[vertex] : 1);
        }
    }
    Array<uint32> results;
    if (RunParityKernel(words, results) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    // float32 GPU geometry and phases against the float64 oracle on the same float32 inputs, as for straight
    // connections.
    constexpr float64 FIELD_TOLERANCE = 5e-4;
    usize diffractingCount = 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        internal::WaveConnectionChain chain;
        for (usize leg = 0; leg < sweep.LegCount; ++leg)
        {
            const usize begin = base + leg * WORDS_PER_RECORD;
            const usize end = begin + WORDS_PER_RECORD;
            REQUIRE(internal::TryAppendWaveConnectionLeg(
                        chain,
                        {ReadFloat(words, begin), ReadFloat(words, begin + 1), ReadFloat(words, begin + 2)},
                        {ReadFloat(words, end), ReadFloat(words, end + 1), ReadFloat(words, end + 2)},
                        ReadFloat(words, begin + 3),
                        (sweep.ReflectionMask & (1U << leg)) != 0) == true);
        }
        WaveField field;
        const float64 wavelength = ReadFloat(words, settings);
        RasterStatus status = RasterStatus::Failed;
        switch (connectionOperator)
        {
            case ChainOperator::AngularSpectrum:
                status = internal::EvaluateWaveChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::UtdEdgeDiffraction:
                status = internal::EvaluateUtdChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::FraunhoferEdgeDiffraction:
                status = internal::EvaluateFraunhoferChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::UtdMultipleEdgeDiffraction:
                status = internal::EvaluateUtdMultipleEdgeChainConnection(scene, chain, wavelength, field);
                break;
        }
        REQUIRE(status == RasterStatus::Ready);
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        const float64 gpuReal = ReadFloat(results, destination);
        const float64 gpuImaginary = ReadFloat(results, destination + 1);
        INFO("chain " << index << " cpu " << field.Real << "," << field.Imaginary << " gpu " << gpuReal << ","
                      << gpuImaginary);
        REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
        CHECK(math::Abs(gpuReal - field.Real) < FIELD_TOLERANCE);
        CHECK(math::Abs(gpuImaginary - field.Imaginary) < FIELD_TOLERANCE);
        if (connectionOperator == ChainOperator::UtdMultipleEdgeDiffraction)
        {
            // Chained fields behind several screens fall to about 1e-3 of the unobstructed field, so they are also
            // compared relative to their size: float32 solves, curvatures and phases against the float64 oracle.
            constexpr float64 RELATIVE_TOLERANCE = 2e-3;
            constexpr float64 ABSOLUTE_FLOOR = 2e-6;
            const float64 magnitude = math::Sqrt(field.Real * field.Real + field.Imaginary * field.Imaginary);
            const float64 realError = gpuReal - field.Real;
            const float64 imaginaryError = gpuImaginary - field.Imaginary;
            CHECK(math::Sqrt(realError * realError + imaginaryError * imaginaryError) <
                  RELATIVE_TOLERANCE * magnitude + ABSOLUTE_FLOOR);
        }
        if (field.Imaginary != 0)
        {
            ++diffractingCount;
        }
    }
    // A GPU that dropped the relayed edges or masks would return only the ballistic 0 or 1.
    CHECK(diffractingCount > CASE_COUNT / 2);
}
void AddParityTriangle(ludus::graphics::renderer::internal::ReferenceSceneData& inoutScene,
                       math::Vector3d first,
                       math::Vector3d second,
                       math::Vector3d third)
{
    ludus::graphics::renderer::internal::ReferenceTriangle triangle;
    const auto narrow = [](math::Vector3d value) {
        return math::Vector3{static_cast<float32>(value.X),
                             static_cast<float32>(value.Y),
                             static_cast<float32>(value.Z)};
    };
    triangle.Positions[0] = narrow(first);
    triangle.Positions[1] = narrow(second);
    triangle.Positions[2] = narrow(third);
    triangle.Area = 1;
    triangle.GeometricNormal = {0, 0, 1};
    REQUIRE(inoutScene.Triangles.TryAdd(triangle) == true);
}

constexpr float64 RELAY_FIXTURE_EXTENT_WORLD = 2;
constexpr float64 RELAY_PLATE_INDEX = 1.5;
constexpr float64 RELAY_PLATE_THICKNESS_WORLD = 1;

void CheckRelayedWaveOperators(const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                               const ChainSweep& sweep)
{
    constexpr float64 EDGE_WAVELENGTH_WORLD = 0.005;
    constexpr float64 LATTICE_WAVELENGTH_WORLD = 0.01;
    CheckChainParity(scene, sweep, ChainOperator::UtdEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    CheckChainParity(scene, sweep, ChainOperator::FraunhoferEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    CheckChainParity(scene, sweep, ChainOperator::AngularSpectrum, LATTICE_WAVELENGTH_WORLD);
    // Each leg holds one edge, so the multiple-edge operator relays the single-edge field.
    CheckChainParity(scene, sweep, ChainOperator::UtdMultipleEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
}

struct TiltedParityPlate final
{
    math::Vector3d EntryWorld;
    math::Vector3d ExitWorld;
    math::Vector3d GlassDirectionWorld;
    float64 RefractedCosine;
};

TiltedParityPlate MakeTiltedParityPlate()
{
    // Oblique refraction in the tilted plate magnifies the beam in the plane of incidence.
    constexpr float64 TILT_RADIANS = 1;
    constexpr float64 ENTRY_DISTANCE_WORLD = 0.4;
    const float64 refractedSine = math::Sin(TILT_RADIANS) / RELAY_PLATE_INDEX;
    const float64 refractedCosine = math::Sqrt(1 - refractedSine * refractedSine);
    const float64 turn = TILT_RADIANS - math::Atan2(refractedSine, refractedCosine);
    const math::Vector3d glassDirectionWorld{math::Sin(turn), 0, math::Cos(turn)};
    const math::Vector3d entryWorld{0, 0, ENTRY_DISTANCE_WORLD};
    return
    {
        .EntryWorld = entryWorld,
        .ExitWorld = entryWorld + glassDirectionWorld * (RELAY_PLATE_THICKNESS_WORLD / refractedCosine),
        .GlassDirectionWorld = glassDirectionWorld,
        .RefractedCosine = refractedCosine,
    };
}

struct ParityRectangle final
{
    math::Vector3d NearWorld;
    math::Vector3d NormalWorld;
    math::Vector3d TangentWorld;
};

void AddParityRectangle(ludus::graphics::renderer::internal::ReferenceSceneData& inoutScene,
                        const ParityRectangle& rectangle)
{
    const math::Vector3d extentWorld = rectangle.TangentWorld * RELAY_FIXTURE_EXTENT_WORLD;
    const math::Vector3d farWorld = rectangle.NearWorld + rectangle.NormalWorld * RELAY_FIXTURE_EXTENT_WORLD;
    AddParityTriangle(inoutScene, rectangle.NearWorld - extentWorld, farWorld - extentWorld, farWorld + extentWorld);
    AddParityTriangle(inoutScene,
                      rectangle.NearWorld - extentWorld,
                      farWorld + extentWorld,
                      rectangle.NearWorld + extentWorld);
}

ChainSweep MakeTiltedPlateSweep(const TiltedParityPlate& plate, math::Vector3d edgeNormalWorld)
{
    constexpr float64 RECEIVER_DISTANCE_WORLD = 0.8;
    constexpr float64 FIRST_EDGE_SHIFT_WORLD = -0.04;
    constexpr float64 EDGE_SHIFT_STEP_WORLD = 0.006;
    ChainSweep sweep;
    sweep.VerticesWorld = {{{0, 0, 0},
                            plate.EntryWorld,
                            plate.ExitWorld,
                            plate.ExitWorld + math::Vector3d{0, 0, RECEIVER_DISTANCE_WORLD}}};
    sweep.RefractiveIndices = {{1, RELAY_PLATE_INDEX, 1}};
    sweep.LegCount = 3;
    sweep.FirstShiftWorld = edgeNormalWorld * FIRST_EDGE_SHIFT_WORLD;
    sweep.StepWorld = edgeNormalWorld * EDGE_SHIFT_STEP_WORLD;
    return sweep;
}
} // namespace

TEST_CASE("Relayed wave connections through a mirrored slit match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-relay][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 FAR_WORLD = RELAY_FIXTURE_EXTENT_WORLD;
    internal::ReferenceSceneData scene;
    // The light shines along +z onto a mirror at z = 2 that turns it to +x (wave_relay_tests.cpp). A screen at
    // z = 1 covers x >= 0.05; one at x = 1 covers world z <= 1.95, x <= -0.05 once unfolded.
    AddParityTriangle(scene, {0.05, -FAR_WORLD, 1}, {FAR_WORLD, -FAR_WORLD, 1}, {FAR_WORLD, FAR_WORLD, 1});
    AddParityTriangle(scene, {0.05, -FAR_WORLD, 1}, {FAR_WORLD, FAR_WORLD, 1}, {0.05, FAR_WORLD, 1});
    AddParityTriangle(scene, {1, -FAR_WORLD, 0}, {1, FAR_WORLD, 0}, {1, FAR_WORLD, 1.95});
    AddParityTriangle(scene, {1, -FAR_WORLD, 0}, {1, FAR_WORLD, 1.95}, {1, -FAR_WORLD, 1.95});
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    ChainSweep sweep;
    sweep.VerticesWorld = {{{0, 0, 0}, {0, 0, 2}, {2, 0, 2}}};
    sweep.LegCount = 2;
    sweep.ReflectionMask = 2;
    // Shifts along x move the first edge across the first leg; shifts along z move the second edge across the
    // reflected leg. Shifts along y slide along both edges.
    sweep.FirstShiftWorld = {-0.03, 0.1, -0.03};
    sweep.StepWorld = {0.004, -0.01, 0.004};
    CheckRelayedWaveOperators(scene, sweep);
}

TEST_CASE("Relayed wave connections through a knife edge inside glass match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-relay][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 FAR_WORLD = RELAY_FIXTURE_EXTENT_WORLD;
    internal::ReferenceSceneData scene;
    AddParityTriangle(scene, {0.02, -FAR_WORLD, 1.5}, {FAR_WORLD, -FAR_WORLD, 1.5}, {FAR_WORLD, FAR_WORLD, 1.5});
    AddParityTriangle(scene, {0.02, -FAR_WORLD, 1.5}, {FAR_WORLD, FAR_WORLD, 1.5}, {0.02, FAR_WORLD, 1.5});
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    ChainSweep sweep;
    sweep.VerticesWorld = {{{0, 0, 0}, {0, 0, 0.5}, {0, 0, 2.5}, {0, 0, 3}}};
    sweep.RefractiveIndices = {{1, RELAY_PLATE_INDEX, 1}};
    sweep.LegCount = 3;
    sweep.FirstShiftWorld = {-0.03, 0, 0};
    sweep.StepWorld = {0.008, 0, 0};
    CheckRelayedWaveOperators(scene, sweep);
}

TEST_CASE("Relayed wave connections behind a tilted glass plate match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-relay][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 EDGE_TILT_RADIANS = math::kPi / 6;
    constexpr float64 EDGE_DISTANCE_WORLD = 0.2;
    const TiltedParityPlate plate = MakeTiltedParityPlate();
    // An oblique edge exercises the sheared distance parameter and the shifted stationary point.
    const math::Vector3d normalWorld{math::Cos(EDGE_TILT_RADIANS), math::Sin(EDGE_TILT_RADIANS), 0};
    internal::ReferenceSceneData scene;
    AddParityRectangle(scene,
                       {
                           .NearWorld = plate.ExitWorld + math::Vector3d{0, 0, EDGE_DISTANCE_WORLD},
                           .NormalWorld = normalWorld,
                           .TangentWorld = {-normalWorld.Y, normalWorld.X, 0},
                       });
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    CheckRelayedWaveOperators(scene, MakeTiltedPlateSweep(plate, normalWorld));
}

TEST_CASE("Relayed wave connections inside a tilted glass plate match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-relay][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    const TiltedParityPlate plate = MakeTiltedParityPlate();
    // Halfway through the glass, across the plane of incidence: the leg's frame is magnified by m there.
    const math::Vector3d normalWorld{plate.GlassDirectionWorld.Z, 0, -plate.GlassDirectionWorld.X};
    internal::ReferenceSceneData scene;
    AddParityRectangle(
        scene,
        {
            .NearWorld = plate.EntryWorld +
                         plate.GlassDirectionWorld * (0.5 * RELAY_PLATE_THICKNESS_WORLD / plate.RefractedCosine),
            .NormalWorld = normalWorld,
            .TangentWorld = {0, 1, 0},
        });
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    CheckRelayedWaveOperators(scene, MakeTiltedPlateSweep(plate, normalWorld));
}

TEST_CASE("Multiple-edge UTD connections match the CPU oracle on GPU",
          "[renderer][gpu][reference-compute][wave-utd-multiple][parity]")
{
    // Knife-edge screens across z covering heights below their edges (wave_multiple_diffraction_tests.cpp), at the
    // 5 mm design wavelength. Shifting the source and receiver together along y moves the connection from the double
    // shadow, where only chains reach the receiver, into the lit region; shifts along x slide along the edges.
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 EDGE_WAVELENGTH_WORLD = 0.005;
    constexpr float64 FAR_WORLD = 2;
    internal::ReferenceSceneData scene;
    ChainSweep sweep;
    const auto addScreen = [&scene](float64 depthWorld, float64 edgeWorld) {
        AddParityTriangle(scene,
                          {-FAR_WORLD, -FAR_WORLD, depthWorld},
                          {FAR_WORLD, -FAR_WORLD, depthWorld},
                          {FAR_WORLD, edgeWorld, depthWorld});
        AddParityTriangle(scene,
                          {-FAR_WORLD, -FAR_WORLD, depthWorld},
                          {FAR_WORLD, edgeWorld, depthWorld},
                          {-FAR_WORLD, edgeWorld, depthWorld});
    };
    SECTION("Two knife edges")
    {
        addScreen(1, 0.15);
        addScreen(2, 0.15);
        REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
        sweep.VerticesWorld = {{{0, 0, 0}, {0, 0, 3}}};
        sweep.LegCount = 1;
        sweep.FirstShiftWorld = {0.01, 0.005, 0};
        sweep.StepWorld = {-0.0015, 0.0193, 0};
        CheckChainParity(scene, sweep, ChainOperator::UtdMultipleEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    }
    SECTION("Three knife edges")
    {
        addScreen(1, 0.13);
        addScreen(2, 0.18);
        addScreen(3, 0.13);
        REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
        sweep.VerticesWorld = {{{0, 0, 0}, {0, 0, 4}}};
        sweep.LegCount = 1;
        sweep.FirstShiftWorld = {0.01, -0.02, 0};
        sweep.StepWorld = {-0.0015, 0.0171, 0};
        CheckChainParity(scene, sweep, ChainOperator::UtdMultipleEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    }
}

namespace
{
/// A distant-connection sweep: receivers along `stepWorld` from firstReceiverWorld, lit from the unit direction
/// towardLightWorld, directly or through a mirror event below each receiver at mirrorZWorld.
struct DistantSweep final
{
    math::Vector3d FirstReceiverWorld{};
    math::Vector3d StepWorld{};
    math::Vector3d TowardLightWorld{0, 0, 1};
    bool HasMirror = false;
    float64 MirrorZWorld = 0;
};
/// Run a distant-connection sweep through the GPU fixture, which builds each chain from the light's virtual source
/// plane itself, and evaluate the CPU oracle's chain from the same float32 inputs. The fields reuse
/// EdgeConnectionFields. Returns false when no GPU adapter is available.
bool RunDistantSweep(const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                     const DistantSweep& sweep,
                     ChainOperator connectionOperator,
                     float64 wavelengthWorld,
                     EdgeConnectionFields& outFields)
{
    namespace internal = ludus::graphics::renderer::internal;
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    PackParityScene(scene, words);
    words[3] = LUDUS_WAVE_PARITY_DISTANT_TAG;
    const usize settings = LUDUS_WAVE_PARITY_CHAIN_RECORD * WORDS_PER_RECORD;
    WriteFloat(settings, words, wavelengthWorld);
    words[settings + 1] = static_cast<uint32>(connectionOperator);
    words[settings + 2] = sweep.HasMirror == true ? 1 : 0;
    const float64 towardLength = math::Sqrt(math::Dot(sweep.TowardLightWorld, sweep.TowardLightWorld));
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const math::Vector3d receiverWorld = sweep.FirstReceiverWorld + sweep.StepWorld * static_cast<float64>(index);
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        WriteFloat(base, words, receiverWorld.X);
        WriteFloat(base + 1, words, receiverWorld.Y);
        WriteFloat(base + 2, words, receiverWorld.Z);
        WriteFloat(base + WORDS_PER_RECORD, words, sweep.TowardLightWorld.X / towardLength);
        WriteFloat(base + WORDS_PER_RECORD + 1, words, sweep.TowardLightWorld.Y / towardLength);
        WriteFloat(base + WORDS_PER_RECORD + 2, words, sweep.TowardLightWorld.Z / towardLength);
        WriteFloat(base + 2 * WORDS_PER_RECORD, words, receiverWorld.X);
        WriteFloat(base + 2 * WORDS_PER_RECORD + 1, words, receiverWorld.Y);
        WriteFloat(base + 2 * WORDS_PER_RECORD + 2, words, sweep.MirrorZWorld);
    }
    Array<uint32> results;
    if (RunParityKernel(words, results) == false)
    {
        return false;
    }
    const auto readVector = [&words](usize first) {
        return math::Vector3d{ReadFloat(words, first), ReadFloat(words, first + 1), ReadFloat(words, first + 2)};
    };
    const auto narrow = [](math::Vector3d value) {
        return math::Vector3{static_cast<float32>(value.X),
                             static_cast<float32>(value.Y),
                             static_cast<float32>(value.Z)};
    };
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        const math::Vector3d receiverWorld = readVector(base);
        const math::Vector3d towardWorld = readVector(base + WORDS_PER_RECORD);
        const float64 wavelength = ReadFloat(words, settings);
        internal::WaveConnectionChain chain;
        if (sweep.HasMirror == true)
        {
            internal::ReferenceOpticalRelay relay;
            internal::BeginWaveRelay(relay, narrow(receiverWorld));
            internal::AppendWaveRelayEvent(relay,
                                           false,
                                           1.5F,
                                           false,
                                           true,
                                           narrow(readVector(base + 2 * WORDS_PER_RECORD)));
            REQUIRE(internal::TryMakeDistantWaveRelayChain(scene, relay, towardWorld, wavelength, chain) == true);
        }
        else
        {
            REQUIRE(internal::TryMakeDistantWaveConnectionChain(scene, receiverWorld, towardWorld, wavelength, chain) ==
                    true);
        }
        WaveField field;
        RasterStatus status = RasterStatus::Failed;
        switch (connectionOperator)
        {
            case ChainOperator::AngularSpectrum:
                status = internal::EvaluateWaveChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::UtdEdgeDiffraction:
                status = internal::EvaluateUtdChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::FraunhoferEdgeDiffraction:
                status = internal::EvaluateFraunhoferChainConnection(scene, chain, wavelength, field);
                break;
            case ChainOperator::UtdMultipleEdgeDiffraction:
                status = internal::EvaluateUtdMultipleEdgeChainConnection(scene, chain, wavelength, field);
                break;
        }
        REQUIRE(status == RasterStatus::Ready);
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        const float64 gpuReal = ReadFloat(results, destination);
        const float64 gpuImaginary = ReadFloat(results, destination + 1);
        INFO("distant " << index << " operator " << static_cast<uint32>(connectionOperator) << " cpu " << field.Real
                        << "," << field.Imaginary << " gpu " << gpuReal << "," << gpuImaginary);
        REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
        outFields.Cpu[index] = field;
        outFields.Gpu[index] = {gpuReal, gpuImaginary};
        outFields.ReceiversWorld[index] = receiverWorld;
    }
    return true;
}
/// Run a distant-connection sweep and compare each GPU case with the CPU oracle.
void CheckDistantParity(const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                        const DistantSweep& sweep,
                        ChainOperator connectionOperator,
                        float64 wavelengthWorld)
{
    EdgeConnectionFields fields;
    if (RunDistantSweep(scene, sweep, connectionOperator, wavelengthWorld, fields) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    // float32 GPU geometry and phases against the float64 oracle on the same float32 inputs, as for finite sources.
    constexpr float64 FIELD_TOLERANCE = 5e-4;
    usize diffractingCount = 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const WaveField field = fields.Cpu[index];
        const WaveField gpu = fields.Gpu[index];
        INFO("distant " << index << " operator " << static_cast<uint32>(connectionOperator) << " cpu " << field.Real
                        << "," << field.Imaginary << " gpu " << gpu.Real << "," << gpu.Imaginary);
        CHECK(math::Abs(gpu.Real - field.Real) < FIELD_TOLERANCE);
        CHECK(math::Abs(gpu.Imaginary - field.Imaginary) < FIELD_TOLERANCE);
        if (field.Imaginary != 0)
        {
            ++diffractingCount;
        }
    }
    // A GPU that dropped the diffracted fields would return only the ballistic 0 or 1.
    CHECK(diffractingCount > CASE_COUNT / 2);
}

constexpr float64 DISTANT_FIXTURE_EXTENT_WORLD = 2;
constexpr float64 DISTANT_SLIT_HALF_WIDTH_WORLD = 0.05;

/// Compare the GPU fields of every distant-connection operator with the CPU oracle for one scene. Each scene is its own
/// TEST_CASE so that CTest gives it its own deadline: the four scenes together exceeded 900 s under ASan on lavapipe
/// (batch 47590499428).
void CheckDistantWaveOperators(const ludus::graphics::renderer::internal::ReferenceSceneData& scene,
                               const DistantSweep& sweep)
{
    constexpr float64 EDGE_WAVELENGTH_WORLD = 0.005;
    constexpr float64 LATTICE_WAVELENGTH_WORLD = 0.01;
    CheckDistantParity(scene, sweep, ChainOperator::UtdEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    CheckDistantParity(scene, sweep, ChainOperator::FraunhoferEdgeDiffraction, EDGE_WAVELENGTH_WORLD);
    CheckDistantParity(scene, sweep, ChainOperator::AngularSpectrum, LATTICE_WAVELENGTH_WORLD);
}

/// The 10 cm slit of wave_distant_source_tests.cpp at z = 0, and its sweep of receivers 1 m below.
void AddDistantSlit(ludus::graphics::renderer::internal::ReferenceSceneData& inoutScene, DistantSweep& outSweep)
{
    constexpr float64 FAR_WORLD = DISTANT_FIXTURE_EXTENT_WORLD;
    constexpr float64 HALF_WIDTH_WORLD = DISTANT_SLIT_HALF_WIDTH_WORLD;
    AddParityTriangle(inoutScene,
                      {-FAR_WORLD, -FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, -FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, FAR_WORLD, 0});
    AddParityTriangle(inoutScene,
                      {-FAR_WORLD, -FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, FAR_WORLD, 0},
                      {-FAR_WORLD, FAR_WORLD, 0});
    AddParityTriangle(inoutScene,
                      {HALF_WIDTH_WORLD, -FAR_WORLD, 0},
                      {FAR_WORLD, -FAR_WORLD, 0},
                      {FAR_WORLD, FAR_WORLD, 0});
    AddParityTriangle(inoutScene,
                      {HALF_WIDTH_WORLD, -FAR_WORLD, 0},
                      {FAR_WORLD, FAR_WORLD, 0},
                      {HALF_WIDTH_WORLD, FAR_WORLD, 0});
    REQUIRE(ludus::graphics::renderer::internal::BuildReferenceBvh(inoutScene) == RasterStatus::Ready);
    outSweep.FirstReceiverWorld = {-0.2, 0.01, -1};
    outSweep.StepWorld = {0.026, 0, 0};
}
} // namespace

TEST_CASE("Distant wave connections match the CPU oracle on GPU: an oblique directional light through a slit",
          "[renderer][gpu][reference-compute][wave-distant][parity]")
{
    ludus::graphics::renderer::internal::ReferenceSceneData scene;
    DistantSweep sweep;
    AddDistantSlit(scene, sweep);
    // The light is tilted off the axis so that the plane wave meets the edges obliquely.
    sweep.TowardLightWorld = {0.06, 0.03, 1};
    CheckDistantWaveOperators(scene, sweep);
}

TEST_CASE("Distant wave connections match the CPU oracle on GPU: a directional light straight through a slit",
          "[renderer][gpu][reference-compute][wave-distant][parity]")
{
    ludus::graphics::renderer::internal::ReferenceSceneData scene;
    DistantSweep sweep;
    AddDistantSlit(scene, sweep);
    CheckDistantWaveOperators(scene, sweep);
}

TEST_CASE("Distant wave connections match the CPU oracle on GPU: a light along the axis through a slit onto a wall",
          "[renderer][gpu][reference-compute][wave-distant][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 FAR_WORLD = DISTANT_FIXTURE_EXTENT_WORLD;
    constexpr float64 HALF_WIDTH_WORLD = DISTANT_SLIT_HALF_WIDTH_WORLD;
    constexpr float64 WALL_Z_WORLD = 1;
    internal::ReferenceSceneData scene;
    DistantSweep sweep;
    // The reference capture's slit (reference_compute_tests.cpp, [wave-distant]): the light shines along +z, so the
    // plane wave meets the edges exactly perpendicularly and one edge's angle has a cosine of -0. Metal's atan2
    // put that source on the wrong side of the edge before MeasureWaveAngleAbout resolved quarter turns itself.
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, 0},
                      {-FAR_WORLD, FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, FAR_WORLD, 0});
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, FAR_WORLD, 0},
                      {-HALF_WIDTH_WORLD, -FAR_WORLD, 0});
    AddParityTriangle(scene,
                      {HALF_WIDTH_WORLD, -FAR_WORLD, 0},
                      {HALF_WIDTH_WORLD, FAR_WORLD, 0},
                      {FAR_WORLD, FAR_WORLD, 0});
    AddParityTriangle(scene, {HALF_WIDTH_WORLD, -FAR_WORLD, 0}, {FAR_WORLD, FAR_WORLD, 0}, {FAR_WORLD, -FAR_WORLD, 0});
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, WALL_Z_WORLD},
                      {-FAR_WORLD, FAR_WORLD, WALL_Z_WORLD},
                      {FAR_WORLD, FAR_WORLD, WALL_Z_WORLD});
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, WALL_Z_WORLD},
                      {FAR_WORLD, FAR_WORLD, WALL_Z_WORLD},
                      {FAR_WORLD, -FAR_WORLD, WALL_Z_WORLD});
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    sweep.FirstReceiverWorld = {-0.2, 0.01, 0.9999};
    sweep.StepWorld = {0.026, 0, 0};
    sweep.TowardLightWorld = {0, 0, -1};
    CheckDistantWaveOperators(scene, sweep);
}

TEST_CASE("Distant wave connections match the CPU oracle on GPU: the environment through a mirror past a knife edge",
          "[renderer][gpu][reference-compute][wave-distant][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 FAR_WORLD = DISTANT_FIXTURE_EXTENT_WORLD;
    constexpr float64 KNIFE_Z_WORLD = 0.5;
    internal::ReferenceSceneData scene;
    DistantSweep sweep;
    // A mirror at z = 0 and a knife edge at z = 0.5 over x < 0; receivers at z = 0.25 see the light reflected.
    AddParityTriangle(scene, {-FAR_WORLD, -FAR_WORLD, 0}, {FAR_WORLD, -FAR_WORLD, 0}, {FAR_WORLD, FAR_WORLD, 0});
    AddParityTriangle(scene, {-FAR_WORLD, -FAR_WORLD, 0}, {FAR_WORLD, FAR_WORLD, 0}, {-FAR_WORLD, FAR_WORLD, 0});
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, KNIFE_Z_WORLD},
                      {0, -FAR_WORLD, KNIFE_Z_WORLD},
                      {0, FAR_WORLD, KNIFE_Z_WORLD});
    AddParityTriangle(scene,
                      {-FAR_WORLD, -FAR_WORLD, KNIFE_Z_WORLD},
                      {0, FAR_WORLD, KNIFE_Z_WORLD},
                      {-FAR_WORLD, FAR_WORLD, KNIFE_Z_WORLD});
    REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    sweep.FirstReceiverWorld = {-0.05, 0, 0.25};
    sweep.StepWorld = {0.008, 0, 0};
    sweep.HasMirror = true;
    CheckDistantWaveOperators(scene, sweep);
}

namespace
{
/// Binary32 rounding of a connection's power beside the square of its rounded field.
constexpr float64 CONNECTION_POWER_ROUNDOFF = 1e-5;
/// Relative error of a binary32 GPU distance (a few units in the last place of length()). The free-space field's
/// absolute phase 2 pi r / wavelength inherits it times the number of wavelengths, unlike the relative fields, whose
/// phases come from path differences.
constexpr float64 FREE_SPACE_DISTANCE_ROUNDOFF = 1e-6;
float64 MeasureParityFieldDistance(WaveField first, WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}
/// One synthetic UTD edge under a point source or a plane wave, and the receivers of each GPU case.
struct EdgeFieldSweep final
{
    ludus::graphics::renderer::internal::UtdEdge Edge{};
    bool IsPlaneWave = false;
    /// The point source, or the plane wave's unit propagation direction.
    math::Vector3d IncidenceWorld{};
    StaticArray<math::Vector3d, CASE_COUNT> ReceiversWorld{};
    /// Whether each receiver sees the source directly: the geometric-optics term of its WaveConnectionField.
    StaticArray<bool, CASE_COUNT> AreDirectlyVisible{};
    float64 WavelengthWorld = 0;
};
/// Evaluate the edge's diffracted field for each receiver on the GPU (EvaluateUtdIncidentEdgeField) and with the CPU
/// oracle on the same float32 inputs. outFields.ReceiversWorld holds those float32 receivers; outIncidenceWorld the
/// float32 incidence. outConnections holds each receiver's WaveConnectionField (the direct term plus the edge rebuilt
/// by TryMakeUtdEdge from triangle corners), on the GPU and with the CPU twins. Returns false when no GPU adapter is
/// available.
bool RunEdgeFieldSweep(const EdgeFieldSweep& sweep,
                       EdgeConnectionFields& outFields,
                       EdgeConnectionFields& outConnections,
                       math::Vector3d& outIncidenceWorld)
{
    namespace internal = ludus::graphics::renderer::internal;
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    const auto writeVector = [&words](usize first, math::Vector3d value) {
        WriteFloat(first, words, value.X);
        WriteFloat(first + 1, words, value.Y);
        WriteFloat(first + 2, words, value.Z);
    };
    const auto readVector = [&words](usize first) {
        return math::Vector3d{ReadFloat(words, first), ReadFloat(words, first + 1), ReadFloat(words, first + 2)};
    };
    words[3] = LUDUS_WAVE_PARITY_UTD_EDGE_TAG;
    writeVector(0, sweep.Edge.FaceCount > 1 ? sweep.Edge.FaceDirectionsWorld[1] : math::Vector3d{});
    writeVector(WORDS_PER_RECORD, sweep.Edge.BeginWorld);
    words[WORDS_PER_RECORD + 3] = sweep.Edge.FaceCount;
    writeVector(2 * WORDS_PER_RECORD, sweep.Edge.EndWorld);
    WriteFloat(2 * WORDS_PER_RECORD + 3, words, sweep.WavelengthWorld);
    writeVector(3 * WORDS_PER_RECORD, sweep.Edge.FaceDirectionsWorld[0]);
    words[3 * WORDS_PER_RECORD + 3] = sweep.IsPlaneWave == true ? 1 : 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        writeVector(base, sweep.IncidenceWorld);
        writeVector(base + WORDS_PER_RECORD, sweep.ReceiversWorld[index]);
        words[base + WORDS_PER_RECORD + 3] = sweep.AreDirectlyVisible[index] == true ? 1 : 0;
    }
    Array<uint32> results;
    if (RunParityKernel(words, results) == false)
    {
        return false;
    }
    internal::UtdEdge edge;
    edge.BeginWorld = readVector(WORDS_PER_RECORD);
    edge.EndWorld = readVector(2 * WORDS_PER_RECORD);
    edge.FaceDirectionsWorld[0] = readVector(3 * WORDS_PER_RECORD);
    edge.FaceDirectionsWorld[1] = readVector(0);
    edge.FaceCount = sweep.Edge.FaceCount;
    const float64 wavelengthWorld = ReadFloat(words, 2 * WORDS_PER_RECORD + 3);
    outIncidenceWorld = readVector(LUDUS_WAVE_PARITY_REGION_CONE_FIRST * WORDS_PER_RECORD);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        const math::Vector3d receiverWorld = readVector(base + WORDS_PER_RECORD);
        const internal::UtdEdgeField field =
            sweep.IsPlaneWave == true
                ? internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                          { .PropagationWorld = outIncidenceWorld },
                                                          receiverWorld,
                                                          wavelengthWorld)
                : internal::EvaluateUtdEdgeField(edge, outIncidenceWorld, receiverWorld, wavelengthWorld);
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        INFO("edge field " << index);
        REQUIRE(results[destination + 3] == LUDUS_WAVE_QUERY_READY);
        REQUIRE(field.IsDiffracting == true);
        REQUIRE(results[destination + 2] == 1);
        outFields.Cpu[index] = field.Field;
        outFields.Gpu[index] = {ReadFloat(results, destination), ReadFloat(results, destination + 1)};
        outFields.ReceiversWorld[index] = receiverWorld;
        // The public authoring path: the edge from triangle corners, then the direct term plus its diffracted field.
        const math::Vector3d alongWorld =
            edge.BeginWorld + (edge.EndWorld - edge.BeginWorld) * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_ALONG;
        internal::UtdEdge rebuilt;
        REQUIRE(internal::TryMakeUtdEdge(
                    edge.BeginWorld,
                    edge.EndWorld,
                    alongWorld + edge.FaceDirectionsWorld[0] * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_OFFSET,
                    alongWorld + edge.FaceDirectionsWorld[1] * LUDUS_WAVE_PARITY_UTD_EDGE_OPPOSITE_OFFSET,
                    edge.FaceCount,
                    rebuilt) == true);
        internal::WaveConnectionField connection =
            sweep.IsPlaneWave == true ? internal::BeginDistantWaveConnectionField(outIncidenceWorld,
                                                                                  receiverWorld,
                                                                                  wavelengthWorld,
                                                                                  sweep.AreDirectlyVisible[index])
                                      : internal::BeginWaveConnectionField(outIncidenceWorld,
                                                                           receiverWorld,
                                                                           wavelengthWorld,
                                                                           sweep.AreDirectlyVisible[index]);
        REQUIRE(internal::AddUtdEdgeToWaveConnectionField(connection, rebuilt) == true);
        const usize connectionDestination = destination + WORDS_PER_RECORD;
        const WaveField gpuConnection{ReadFloat(results, connectionDestination),
                                      ReadFloat(results, connectionDestination + 1)};
        const float64 gpuPower = ReadFloat(results, connectionDestination + 2);
        REQUIRE(results[connectionDestination + 3] == connection.DiffractingEdgeCount);
        CHECK(math::Abs(gpuPower - (gpuConnection.Real * gpuConnection.Real +
                                    gpuConnection.Imaginary * gpuConnection.Imaginary)) < CONNECTION_POWER_ROUNDOFF);
        if (sweep.IsPlaneWave == false)
        {
            // The reference of every relative field: exp(-i k r) / r, within the binary32 parity bound per unit
            // amplitude.
            const WaveField freeSpace =
                internal::EvaluateWaveFreeSpaceField(outIncidenceWorld, receiverWorld, wavelengthWorld);
            const usize freeSpaceDestination = destination + 2 * WORDS_PER_RECORD;
            const WaveField gpuFreeSpace{ReadFloat(results, freeSpaceDestination),
                                         ReadFloat(results, freeSpaceDestination + 1)};
            const WaveField gpuFreeSpaceDoubleFloat{ReadFloat(results, freeSpaceDestination + 2),
                                                    ReadFloat(results, freeSpaceDestination + 3)};
            const math::Vector3d offsetWorld = receiverWorld - outIncidenceWorld;
            const float64 distanceWorld = math::Sqrt(math::Dot(offsetWorld, offsetWorld));
            const float64 tolerance =
                FREE_SPACE_DISTANCE_ROUNDOFF * (1 + 2 * math::kPi * distanceWorld / wavelengthWorld);
            CHECK(MeasureParityFieldDistance(freeSpace, gpuFreeSpace) * distanceWorld < tolerance);
            constexpr float64 DOUBLE_FLOAT_FREE_SPACE_TOLERANCE = 1e-6;
            CHECK(MeasureParityFieldDistance(freeSpace, gpuFreeSpaceDoubleFloat) * distanceWorld <
                  DOUBLE_FLOAT_FREE_SPACE_TOLERANCE);
        }
        outConnections.Cpu[index] = connection.Field;
        outConnections.Gpu[index] = gpuConnection;
        outConnections.ReceiversWorld[index] = receiverWorld;
    }
    return true;
}
/// Angle of pointWorld about the fixtures' +y edge from face 0 along -x (wave_test::MakeEdgeArcDirection).
float64 MeasureEdgeArcAngle(math::Vector3d pointWorld)
{
    const float64 angle = math::Atan2(pointWorld.Z, -pointWorld.X);
    return angle < 0 ? angle + 2 * math::kPi : angle;
}
float64 MeasureIncidentBallistic(float64 sourceAngle, float64 receiverAngle)
{
    return math::Abs(receiverAngle - sourceAngle) < math::kPi ? 1.0 : 0.0;
}
/// The analytic validation's GPU budget, the parity tolerance of the CPU oracle comparisons: binary32 geometry and
/// phases. The CPU oracle evaluates the same float32 inputs in binary64 and meets the references within
/// ANALYTIC_CPU_TOLERANCE, the quadrature accuracy of the references.
constexpr float64 ANALYTIC_GPU_TOLERANCE = 5e-4;
constexpr float64 ANALYTIC_CPU_TOLERANCE = 1e-7;
constexpr float64 DESIGN_WAVELENGTH_WORLD = 0.005;
constexpr float64 RIGHT_ANGLE_WEDGE_INDEX = 1.5;
/// Check every case's CPU and GPU total fields (the ballistic field plus fields.Cpu/Gpu) against `expected`, and
/// return the largest GPU difference.
float64 CheckAnalyticFields(const EdgeConnectionFields& fields,
                            const StaticArray<float64, CASE_COUNT>& ballistic,
                            const StaticArray<WaveField, CASE_COUNT>& expected,
                            float64 cpuTolerance)
{
    float64 largest = 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const WaveField cpu{ballistic[index] + fields.Cpu[index].Real, fields.Cpu[index].Imaginary};
        const WaveField gpu{ballistic[index] + fields.Gpu[index].Real, fields.Gpu[index].Imaginary};
        INFO("case " << index << " expected " << expected[index].Real << "," << expected[index].Imaginary << " cpu "
                     << cpu.Real << "," << cpu.Imaginary << " gpu " << gpu.Real << "," << gpu.Imaginary);
        CHECK(MeasureParityFieldDistance(cpu, expected[index]) < cpuTolerance);
        const float64 difference = MeasureParityFieldDistance(gpu, expected[index]);
        CHECK(difference < ANALYTIC_GPU_TOLERANCE);
        largest = math::Max(largest, difference);
    }
    return largest;
}
} // namespace

TEST_CASE("UTD edge fields match analytic diffraction references on GPU",
          "[renderer][gpu][reference-compute][wave-utd][wave-analytic][parity]")
{
    // The coefficient-level comparisons of wave_edge_diffraction_tests.cpp ([wave-analytic]) on the GPU: Sommerfeld's
    // half-plane, and Kouyoumjian and Pathak's conducting right-angle wedge as the mean of its soft and hard fields,
    // including both shadow boundaries, and the wedge's exact eigenfunction series.
    namespace internal = ludus::graphics::renderer::internal;
    const float64 wavenumber = 2 * math::kPi / DESIGN_WAVELENGTH_WORLD;
    const float64 rhoWorld = 10 * DESIGN_WAVELENGTH_WORLD;
    EdgeFieldSweep sweep;
    sweep.Edge.BeginWorld = {0, -1, 0};
    sweep.Edge.EndWorld = {0, 1, 0};
    sweep.WavelengthWorld = DESIGN_WAVELENGTH_WORLD;
    enum class Reference : uint8
    {
        Sommerfeld,
        PointSourceWedge,
        PlaneWaveWedge,
    };
    Reference reference = Reference::Sommerfeld;
    // Receivers at the centres of CASE_COUNT equal steps of `span` radians from face 0, ten wavelengths from the edge.
    const auto placeOnArc = [&sweep, rhoWorld](float64 span) {
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const float64 angle = (static_cast<float64>(index) + 0.5) * span / CASE_COUNT;
            sweep.ReceiversWorld[index] = wave_test::MakeEdgeArcDirection(angle) * rhoWorld;
        }
    };
    const auto makeHalfPlane = [&sweep, &placeOnArc](float64 sourceAngle, float64 edgeAngle) {
        sweep.Edge.FaceDirectionsWorld[0] = {-1, 0, 0};
        sweep.Edge.FaceCount = 1;
        sweep.IsPlaneWave = true;
        sweep.IncidenceWorld = wave_test::MakeEdgeArcDirection(sourceAngle) * -math::Sin(edgeAngle) +
                               math::Vector3d{0, math::Cos(edgeAngle), 0};
        placeOnArc(2 * math::kPi);
    };
    const auto makeWedge = [&sweep]() {
        sweep.Edge.FaceDirectionsWorld[0] = {0, 0, -1};
        sweep.Edge.FaceDirectionsWorld[1] = {-1, 0, 0};
        sweep.Edge.FaceCount = 2;
    };
    constexpr float64 WEDGE_SOURCE_ANGLE = math::kPi / 4;
    SECTION("A half-plane under the knife-edge fixture's plane wave")
    {
        makeHalfPlane(math::kPi / 2, math::kPi / 2);
    }
    SECTION("A half-plane under a plane wave oblique to the screen and the edge")
    {
        makeHalfPlane(math::kPi / 3, math::kPi / 3);
    }
    SECTION("The right-angle-wedge fixture's point source across both shadow boundaries")
    {
        // Twelve receivers on the 0.5 m arc across the exterior, and pairs 1e-4 rad either side of the reflection
        // (3 pi/4) and incident (5 pi/4) boundaries.
        makeWedge();
        reference = Reference::PointSourceWedge;
        sweep.IncidenceWorld = {-0.5, 0, 0.5};
        constexpr float64 ARC_WORLD = 0.5;
        constexpr usize SPREAD_COUNT = 12;
        constexpr float64 BOUNDARY_OFFSET_RADIANS = 1e-4;
        for (usize index = 0; index < SPREAD_COUNT; ++index)
        {
            const float64 angle =
                (static_cast<float64>(index) + 0.5) * RIGHT_ANGLE_WEDGE_INDEX * math::kPi / SPREAD_COUNT;
            sweep.ReceiversWorld[index] = wave_test::MakeEdgeArcDirection(angle) * ARC_WORLD;
        }
        const StaticArray<float64, 4> boundaryAngles{{
            math::kPi - WEDGE_SOURCE_ANGLE - BOUNDARY_OFFSET_RADIANS,
            math::kPi - WEDGE_SOURCE_ANGLE + BOUNDARY_OFFSET_RADIANS,
            math::kPi + WEDGE_SOURCE_ANGLE - BOUNDARY_OFFSET_RADIANS,
            math::kPi + WEDGE_SOURCE_ANGLE + BOUNDARY_OFFSET_RADIANS,
        }};
        for (usize index = 0; index < boundaryAngles.GetSize(); ++index)
        {
            sweep.ReceiversWorld[SPREAD_COUNT + index] =
                wave_test::MakeEdgeArcDirection(boundaryAngles[index]) * ARC_WORLD;
        }
    }
    SECTION("The right-angle wedge under a plane wave at ten wavelengths")
    {
        makeWedge();
        reference = Reference::PlaneWaveWedge;
        sweep.IsPlaneWave = true;
        sweep.IncidenceWorld = wave_test::MakeEdgeArcDirection(WEDGE_SOURCE_ANGLE) * -1.0;
        placeOnArc(RIGHT_ANGLE_WEDGE_INDEX * math::kPi);
    }
    // The direct connection's visibility: the source and the receiver lie less than a half turn apart about the edge.
    const float64 sweepSourceAngle =
        MeasureEdgeArcAngle(sweep.IsPlaneWave == true ? sweep.IncidenceWorld * -1.0 : sweep.IncidenceWorld);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        sweep.AreDirectlyVisible[index] =
            MeasureIncidentBallistic(sweepSourceAngle, MeasureEdgeArcAngle(sweep.ReceiversWorld[index])) > 0;
    }
    EdgeConnectionFields fields;
    EdgeConnectionFields connections;
    math::Vector3d incidenceWorld;
    if (RunEdgeFieldSweep(sweep, fields, connections, incidenceWorld) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    StaticArray<float64, CASE_COUNT> ballistic{};
    StaticArray<WaveField, CASE_COUNT> expected{};
    // The plane wave's direction towards its source, and its angle to the edge.
    const math::Vector3d towardWorld = incidenceWorld * -1.0;
    const float64 sineEdgeAngle = math::Sqrt(towardWorld.X * towardWorld.X + towardWorld.Z * towardWorld.Z);
    const float64 sourceAngle = MeasureEdgeArcAngle(sweep.IsPlaneWave == true ? towardWorld : incidenceWorld);
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const math::Vector3d receiverWorld = fields.ReceiversWorld[index];
        const float64 angle = MeasureEdgeArcAngle(receiverWorld);
        const float64 radius = math::Sqrt(receiverWorld.X * receiverWorld.X + receiverWorld.Z * receiverWorld.Z);
        ballistic[index] = MeasureIncidentBallistic(sourceAngle, angle);
        switch (reference)
        {
            case Reference::Sommerfeld:
                expected[index] = wave_test::AverageConductingFields(
                    wave_test::EvaluateSommerfeldHalfPlane(sourceAngle, angle, wavenumber * radius * sineEdgeAngle));
                break;
            case Reference::PointSourceWedge:
                expected[index] = wave_test::AverageConductingFields(wave_test::EvaluateKouyoumjianPathakWedge(
                    wave_test::MakeRightAngleWedgePointObservation(incidenceWorld, receiverWorld, wavenumber)));
                break;
            case Reference::PlaneWaveWedge:
                expected[index] = wave_test::AverageConductingFields(wave_test::EvaluateKouyoumjianPathakWedge(
                    wave_test::MakePlaneWaveWedgeObservation(RIGHT_ANGLE_WEDGE_INDEX,
                                                             sourceAngle,
                                                             angle,
                                                             wavenumber * radius)));
                break;
        }
    }
    const float64 largest = CheckAnalyticFields(fields, ballistic, expected, ANALYTIC_CPU_TOLERANCE);
    // WaveConnectionField's direct term plus the TryMakeUtdEdge edge meets the same references: the direct and UTD
    // fields share one normalization, so their sum squared once is the diffracted power.
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        INFO("connection " << index);
        CHECK(ballistic[index] == (sweep.AreDirectlyVisible[index] == true ? 1.0 : 0.0));
        CHECK(MeasureParityFieldDistance(connections.Cpu[index], expected[index]) < ANALYTIC_CPU_TOLERANCE);
        CHECK(MeasureParityFieldDistance(connections.Gpu[index], expected[index]) < ANALYTIC_GPU_TOLERANCE);
    }
    if (reference == Reference::PlaneWaveWedge)
    {
        // The GPU against the exact series: the CPU bound at ten wavelengths plus the binary32 budget.
        constexpr float64 SERIES_TOLERANCE = 3e-4 + ANALYTIC_GPU_TOLERANCE;
        const wave_test::ConductingWedgeSeries series =
            wave_test::MakeConductingWedgeSeries(RIGHT_ANGLE_WEDGE_INDEX, wavenumber * rhoWorld);
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const WaveField gpu{ballistic[index] + fields.Gpu[index].Real, fields.Gpu[index].Imaginary};
            const WaveField exact = wave_test::AverageConductingFields(
                wave_test::EvaluateConductingWedgeSeries(series,
                                                         sourceAngle,
                                                         MeasureEdgeArcAngle(fields.ReceiversWorld[index])));
            CHECK(MeasureParityFieldDistance(gpu, exact) < SERIES_TOLERANCE);
        }
    }
    WARN("largest GPU field difference from the analytic reference: " << largest);
}

TEST_CASE("UTD scene connections match analytic diffraction references on GPU",
          "[renderer][gpu][reference-compute][wave-utd][wave-analytic][parity]")
{
    // Whole connections through the knife-edge, right-angle-wedge and double-slit fixtures' geometry on the GPU: the
    // traced ballistic field, edge admission and coherent edge sums against the analytic references.
    namespace internal = ludus::graphics::renderer::internal;
    constexpr float64 FAR_WORLD = 2;
    constexpr float64 WEDGE_DEPTH_WORLD = 3;
    internal::ReferenceSceneData scene;
    const auto addHalfPlane = [&scene]() {
        AddParityTriangle(scene, {-FAR_WORLD, -FAR_WORLD, 0}, {0, -FAR_WORLD, 0}, {0, FAR_WORLD, 0});
        AddParityTriangle(scene, {-FAR_WORLD, -FAR_WORLD, 0}, {0, FAR_WORLD, 0}, {-FAR_WORLD, FAR_WORLD, 0});
        REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
    };
    const auto checkKnifeEdge = [&scene](float64 wavelengthWorld, float64 halfWidthWorld) {
        // A unit plane wave along -z (matched illumination) and receivers on the wall z = -1 either side of the
        // shadow boundary x = 0, never on it.
        DistantSweep sweep;
        sweep.FirstReceiverWorld = {-halfWidthWorld, 0, -1};
        sweep.StepWorld = {2 * halfWidthWorld / static_cast<float64>(CASE_COUNT - 1), 0, 0};
        EdgeConnectionFields fields;
        if (RunDistantSweep(scene, sweep, ChainOperator::UtdEdgeDiffraction, wavelengthWorld, fields) == false)
        {
            SKIP("GPU adapter unavailable");
        }
        StaticArray<float64, CASE_COUNT> ballistic{};
        StaticArray<WaveField, CASE_COUNT> expected{};
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const math::Vector3d receiverWorld = fields.ReceiversWorld[index];
            const float64 radius = math::Sqrt(receiverWorld.X * receiverWorld.X + receiverWorld.Z * receiverWorld.Z);
            expected[index] = wave_test::AverageConductingFields(
                wave_test::EvaluateSommerfeldHalfPlane(math::kPi / 2,
                                                       MeasureEdgeArcAngle(receiverWorld),
                                                       2 * math::kPi / wavelengthWorld * radius));
        }
        // The scene connections already include their traced ballistic fields.
        WARN("largest GPU knife-edge difference at "
             << wavelengthWorld << " m: " << CheckAnalyticFields(fields, ballistic, expected, ANALYTIC_CPU_TOLERANCE));
    };
    SECTION("The knife edge at the design wavelength")
    {
        addHalfPlane();
        checkKnifeEdge(DESIGN_WAVELENGTH_WORLD, 0.1);
    }
    SECTION("The knife edge at 550 nm")
    {
        addHalfPlane();
        checkKnifeEdge(550e-9, 0.002);
    }
    SECTION("The right-angle wedge across its incident shadow boundary")
    {
        // Faces 3 m deep along -x (the top face) and -z from the +y edge; a plane wave from (-1, 0, 1) and the wall
        // z = -1 across the incident shadow boundary at x = 1, as in the fixture.
        AddParityTriangle(scene, {0, -FAR_WORLD, 0}, {-WEDGE_DEPTH_WORLD, -FAR_WORLD, 0}, {0, FAR_WORLD, 0});
        AddParityTriangle(scene,
                          {-WEDGE_DEPTH_WORLD, -FAR_WORLD, 0},
                          {-WEDGE_DEPTH_WORLD, FAR_WORLD, 0},
                          {0, FAR_WORLD, 0});
        AddParityTriangle(scene, {0, -FAR_WORLD, 0}, {0, FAR_WORLD, 0}, {0, -FAR_WORLD, -WEDGE_DEPTH_WORLD});
        AddParityTriangle(scene,
                          {0, FAR_WORLD, 0},
                          {0, FAR_WORLD, -WEDGE_DEPTH_WORLD},
                          {0, -FAR_WORLD, -WEDGE_DEPTH_WORLD});
        REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
        DistantSweep sweep;
        sweep.FirstReceiverWorld = {0.8, 0, -1};
        sweep.StepWorld = {0.4 / static_cast<float64>(CASE_COUNT - 1), 0, 0};
        sweep.TowardLightWorld = {-1, 0, 1};
        EdgeConnectionFields fields;
        if (RunDistantSweep(scene, sweep, ChainOperator::UtdEdgeDiffraction, DESIGN_WAVELENGTH_WORLD, fields) == false)
        {
            SKIP("GPU adapter unavailable");
        }
        const float64 wavenumber = 2 * math::kPi / DESIGN_WAVELENGTH_WORLD;
        StaticArray<float64, CASE_COUNT> ballistic{};
        StaticArray<WaveField, CASE_COUNT> expected{};
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const math::Vector3d receiverWorld = fields.ReceiversWorld[index];
            const float64 radius = math::Sqrt(receiverWorld.X * receiverWorld.X + receiverWorld.Z * receiverWorld.Z);
            expected[index] = wave_test::AverageConductingFields(wave_test::EvaluateKouyoumjianPathakWedge(
                wave_test::MakePlaneWaveWedgeObservation(RIGHT_ANGLE_WEDGE_INDEX,
                                                         math::kPi / 4,
                                                         MeasureEdgeArcAngle(receiverWorld),
                                                         wavenumber * radius)));
        }
        WARN("largest GPU wedge difference: "
             << CheckAnalyticFields(fields, ballistic, expected, ANALYTIC_CPU_TOLERANCE));
    }
    SECTION("The double slit's fringe profile")
    {
        // The double-slit fixture's point source and two 4 cm openings with centres 20 cm apart; receivers within two
        // fringes (25 mm) of the axis, symmetric about it. Each opening's Fresnel-Kirchhoff field is summed before
        // squaring, as the four edges' UTD fields are. The 0.01 power bound is the CPU fixture's.
        constexpr float32 OPENING_INNER_WORLD = 0.08F;
        constexpr float32 OPENING_OUTER_WORLD = 0.12F;
        const auto addRectangle = [&scene](float64 left, float64 right) {
            AddParityTriangle(scene, {left, -FAR_WORLD, 0}, {right, -FAR_WORLD, 0}, {right, FAR_WORLD, 0});
            AddParityTriangle(scene, {left, -FAR_WORLD, 0}, {right, FAR_WORLD, 0}, {left, FAR_WORLD, 0});
        };
        const float64 innerWorld = static_cast<float64>(OPENING_INNER_WORLD);
        const float64 outerWorld = static_cast<float64>(OPENING_OUTER_WORLD);
        addRectangle(-FAR_WORLD, -outerWorld);
        addRectangle(-innerWorld, innerWorld);
        addRectangle(outerWorld, FAR_WORLD);
        REQUIRE(internal::BuildReferenceBvh(scene) == RasterStatus::Ready);
        constexpr float64 HALF_WIDTH_WORLD = 0.05;
        EdgeConnectionFields fields;
        rhi::Shutdown();
        struct Guard
        {
            ~Guard()
            {
                rhi::Shutdown();
            }
        } guard;
        PreparedParityKernel kernel;
        if (PrepareParityKernel(CASE_WORDS, kernel) == false)
        {
            SKIP("GPU adapter unavailable");
        }
        RunEdgeConnectionSweep(kernel,
                               scene,
                               LUDUS_WAVE_PARITY_UTD_CONNECTION_TAG,
                               {
                                   .SourceWorld = {0, 0, 0.5},
                                   .FirstReceiverX = -HALF_WIDTH_WORLD,
                                   .StepX = 2 * HALF_WIDTH_WORLD / static_cast<float64>(CASE_COUNT - 1),
                                   .WavelengthWorld = DESIGN_WAVELENGTH_WORLD,
                                   .IsSpectral = false,
                               },
                               fields);
        constexpr float64 SOURCE_TO_SCREEN_WORLD = 0.5;
        constexpr float64 SCREEN_TO_RECEIVER_WORLD = 1;
        constexpr float64 PATTERN_TOLERANCE = 0.01;
        constexpr float64 GPU_SYMMETRY_TOLERANCE = 1e-4;
        constexpr float64 CPU_SYMMETRY_TOLERANCE = 1e-9;
        const auto measurePower = [](WaveField field) {
            return field.Real * field.Real + field.Imaginary * field.Imaginary;
        };
        float64 largestPattern = 0;
        for (usize index = 0; index < CASE_COUNT; ++index)
        {
            const float64 receiverX = fields.ReceiversWorld[index].X;
            const float64 lineX =
                receiverX * SOURCE_TO_SCREEN_WORLD / (SOURCE_TO_SCREEN_WORLD + SCREEN_TO_RECEIVER_WORLD);
            // Fresnel number of an edge at x along the straight line's two path lengths.
            const auto fresnelNumber = [lineX, receiverX](float64 edgeWorld) {
                const float64 sourceToScreen =
                    math::Sqrt(lineX * lineX + SOURCE_TO_SCREEN_WORLD * SOURCE_TO_SCREEN_WORLD);
                const float64 offset = receiverX - lineX;
                const float64 screenToReceiver =
                    math::Sqrt(offset * offset + SCREEN_TO_RECEIVER_WORLD * SCREEN_TO_RECEIVER_WORLD);
                return (edgeWorld - lineX) * math::Sqrt(2 * (sourceToScreen + screenToReceiver) /
                                                        (DESIGN_WAVELENGTH_WORLD * sourceToScreen * screenToReceiver));
            };
            const auto opening = [&fresnelNumber](float64 lowWorld, float64 highWorld) {
                const WaveField low = wave_test::EvaluateFresnelEdge(fresnelNumber(lowWorld));
                const WaveField high = wave_test::EvaluateFresnelEdge(fresnelNumber(highWorld));
                return WaveField{low.Real - high.Real, low.Imaginary - high.Imaginary};
            };
            const WaveField left = opening(-outerWorld, -innerWorld);
            const WaveField right = opening(innerWorld, outerWorld);
            const float64 expected = measurePower({left.Real + right.Real, left.Imaginary + right.Imaginary});
            const float64 cpu = measurePower(fields.Cpu[index]);
            const float64 gpu = measurePower(fields.Gpu[index]);
            INFO("receiver " << receiverX << " expected " << expected << " cpu " << cpu << " gpu " << gpu);
            CHECK(math::Abs(cpu - expected) < PATTERN_TOLERANCE);
            CHECK(math::Abs(gpu - expected) < PATTERN_TOLERANCE);
            largestPattern = math::Max(largestPattern, math::Abs(gpu - expected));
            // The profile is symmetric about the axis: receivers index and CASE_COUNT - 1 - index mirror each other.
            const usize mirror = CASE_COUNT - 1 - index;
            CHECK(math::Abs(cpu - measurePower(fields.Cpu[mirror])) < CPU_SYMMETRY_TOLERANCE);
            CHECK(math::Abs(gpu - measurePower(fields.Gpu[mirror])) < GPU_SYMMETRY_TOLERANCE);
        }
        WARN("largest GPU double-slit power difference from Fresnel-Kirchhoff: " << largestPattern);
    }
}

TEST_CASE("The spectral camera reads white and uplifted colours back", "[renderer][wave-spectral]")
{
    namespace internal = ludus::graphics::renderer::internal;
    // Midpoint quadrature of the sensor over the range: a unit equal-energy spectrum reads white, and the uplift of
    // an in-gamut colour reads that colour, within the fit's 0.001 nm normalization and the quadrature's error.
    constexpr usize QUADRATURE_STEPS = 4000;
    constexpr float64 ROUND_TRIP_TOLERANCE = 1e-3;
    constexpr usize COLOUR_COUNT = 3;
    const StaticArray<math::Vector3, COLOUR_COUNT> colours{{{1, 1, 1}, {0.6F, 0.4F, 0.3F}, {0.2F, 0.5F, 0.7F}}};
    for (const math::Vector3 colour : colours)
    {
        CAPTURE(colour.X, colour.Y, colour.Z);
        math::Vector3d white{};
        math::Vector3d uplifted{};
        const float64 step = static_cast<float64>(internal::SPECTRUM_WAVELENGTH_RANGE_NANOMETERS) /
                             static_cast<float64>(QUADRATURE_STEPS);
        for (usize index = 0; index < QUADRATURE_STEPS; ++index)
        {
            const float32 wavelength =
                static_cast<float32>(static_cast<float64>(internal::SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS) +
                                     (static_cast<float64>(index) + 0.5) * step);
            const math::Vector3 sensitivity = internal::EvaluateSensorSensitivity(wavelength);
            CHECK(sensitivity.X >= 0);
            CHECK(sensitivity.Y >= 0);
            CHECK(sensitivity.Z >= 0);
            const float64 value = static_cast<float64>(internal::EvaluateUpliftedSpectrum(colour, wavelength));
            white = white + math::Vector3d{static_cast<float64>(sensitivity.X),
                                           static_cast<float64>(sensitivity.Y),
                                           static_cast<float64>(sensitivity.Z)} *
                                step;
            uplifted = uplifted + math::Vector3d{static_cast<float64>(sensitivity.X),
                                                 static_cast<float64>(sensitivity.Y),
                                                 static_cast<float64>(sensitivity.Z)} *
                                      (value * step);
        }
        CHECK(math::Abs(white.X - 1) < ROUND_TRIP_TOLERANCE);
        CHECK(math::Abs(white.Y - 1) < ROUND_TRIP_TOLERANCE);
        CHECK(math::Abs(white.Z - 1) < ROUND_TRIP_TOLERANCE);
        CHECK(math::Abs(uplifted.X - static_cast<float64>(colour.X)) < ROUND_TRIP_TOLERANCE);
        CHECK(math::Abs(uplifted.Y - static_cast<float64>(colour.Y)) < ROUND_TRIP_TOLERANCE);
        CHECK(math::Abs(uplifted.Z - static_cast<float64>(colour.Z)) < ROUND_TRIP_TOLERANCE);
    }
    // ConvertSpectralRadiance is the one-sample estimate of that integral for a uniformly drawn wavelength.
    constexpr float32 PROBE_NANOMETERS = 600;
    constexpr float32 PROBE_RADIANCE = 2;
    const math::Vector3 converted = internal::ConvertSpectralRadiance(PROBE_RADIANCE, PROBE_NANOMETERS);
    const math::Vector3 expected = internal::EvaluateSensorSensitivity(PROBE_NANOMETERS) *
                                   (PROBE_RADIANCE * internal::SPECTRUM_WAVELENGTH_RANGE_NANOMETERS);
    CHECK(converted.X == expected.X);
    CHECK(converted.Y == expected.Y);
    CHECK(converted.Z == expected.Z);
}

TEST_CASE("The spectral camera matches its CPU twin on GPU",
          "[renderer][gpu][reference-compute][wave-spectral][parity]")
{
    namespace internal = ludus::graphics::renderer::internal;
    rhi::Shutdown();
    struct Guard
    {
        ~Guard()
        {
            rhi::Shutdown();
        }
    } guard;
    // Wavelengths across the range, including both sides of the uplift's band edges, with colours whose band values
    // are positive and clamped.
    const StaticArray<float32, CASE_COUNT> wavelengths{
        {380, 410, 437, 459, 489.99F, 490, 530.9F, 555, 568.8F, 579.99F, 580, 599.8F, 650, 700, 750, 779.99F}};
    Array<uint32> words;
    REQUIRE(words.TryResize(CASE_WORDS, uint32{0}) == true);
    words[3] = LUDUS_WAVE_PARITY_SPECTRUM_TAG;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base = (1 + index) * WORDS_PER_RECORD;
        WriteFloat(base, words, static_cast<float64>(wavelengths[index]));
        WriteFloat(base + 1, words, static_cast<float64>(index) / static_cast<float64>(CASE_COUNT));
        WriteFloat(base + 2, words, index % 2 == 0 ? 0.5 : 0.02);
        WriteFloat(base + 3, words, index % 3 == 0 ? 0.9 : 0.1);
    }
    Array<uint32> results;
    if (RunParityKernel(words, results, GetScalarParityDispatch()) == false)
    {
        SKIP("GPU adapter unavailable");
    }
    // float32 exp on the GPU against the CPU twin's float64 exp of the same float32 argument.
    constexpr float64 RELATIVE_TOLERANCE = 1e-5;
    const auto checkClose = [](float64 gpu, float64 cpu) {
        CHECK(math::Abs(gpu - cpu) <= RELATIVE_TOLERANCE * (math::Abs(cpu) + RELATIVE_TOLERANCE));
    };
    usize clampedCount = 0;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize base = (1 + index) * WORDS_PER_RECORD;
        const float32 wavelength = static_cast<float32>(ReadFloat(words, base));
        const math::Vector3 colour{static_cast<float32>(ReadFloat(words, base + 1)),
                                   static_cast<float32>(ReadFloat(words, base + 2)),
                                   static_cast<float32>(ReadFloat(words, base + 3))};
        INFO("case " << index << " at " << wavelength << " nm");
        const usize destination = index * LUDUS_WAVE_PARITY_RESULT_RECORDS * WORDS_PER_RECORD;
        const math::Vector3 sensitivity = internal::EvaluateSensorSensitivity(wavelength);
        const math::Vector3 xyz = internal::EvaluateCieXyz1931(wavelength);
        const float32 uplifted = internal::EvaluateUpliftedSpectrum(colour, wavelength);
        checkClose(ReadFloat(results, destination), static_cast<float64>(sensitivity.X));
        checkClose(ReadFloat(results, destination + 1), static_cast<float64>(sensitivity.Y));
        checkClose(ReadFloat(results, destination + 2), static_cast<float64>(sensitivity.Z));
        checkClose(ReadFloat(results, destination + 3), static_cast<float64>(uplifted));
        checkClose(ReadFloat(results, destination + 4), static_cast<float64>(xyz.X));
        checkClose(ReadFloat(results, destination + 5), static_cast<float64>(xyz.Y));
        checkClose(ReadFloat(results, destination + 6), static_cast<float64>(xyz.Z));
        checkClose(ReadFloat(results, destination + 7),
                   static_cast<float64>(internal::SampleWavelengthNanometers(colour.X)));
        checkClose(ReadFloat(results, destination + 2 * WORDS_PER_RECORD),
                   internal::ScaleWaveWavelengthWorld(LUDUS_WAVE_PARITY_SPECTRUM_DESIGN_WAVELENGTH_WORLD,
                                                      static_cast<float64>(wavelength)));
        if (uplifted == 0)
        {
            ++clampedCount;
        }
    }
    CHECK(clampedCount > 0);
}

TEST_CASE("GPU optical FFT matches the independent binary64 DFT", "[renderer][gpu][reference-compute][wave-fft]")
{
    using namespace ludus::graphics::renderer::test;
    static_assert(static_cast<usize>(WaveFftOperation::Forward) == LUDUS_WAVE_FFT_FORWARD);
    static_assert(static_cast<usize>(WaveFftOperation::Identity) == LUDUS_WAVE_FFT_IDENTITY);
    static_assert(static_cast<usize>(WaveFftOperation::Propagate) == LUDUS_WAVE_FFT_PROPAGATE);
    static_assert(static_cast<usize>(WaveFftOperation::Compose) == LUDUS_WAVE_FFT_COMPOSE);
    static_assert(FFT_OPERATION_COUNT == LUDUS_WAVE_FFT_OPERATION_COUNT);
    constexpr usize WORK_ITEMS = FFT_FIXTURE_COUNT * FFT_OPERATION_COUNT;
    constexpr usize INPUT_WORDS = (LUDUS_WAVE_FFT_SETTINGS_RECORDS + FFT_FIXTURE_COUNT * GRID_CELLS) * WORDS_PER_RECORD;
    constexpr usize OUTPUT_WORDS = WORK_ITEMS * GRID_CELLS * WORDS_PER_RECORD;
    rhi::Shutdown();
    struct Session
    {
        ~Session()
        {
            rhi::Shutdown();
        }
    } session;
    Array<uint32> input;
    REQUIRE(input.TryResize(INPUT_WORDS, uint32{0}) == true);
    WriteFloat(0, input, FIRST_DISTANCE_WORLD);
    WriteFloat(1, input, SECOND_DISTANCE_WORLD);
    WriteFloat(2, input, WAVELENGTH_WORLD);
    WriteFloat(3, input, HALF_WIDTH_WORLD);
    StaticArray<ComplexGrid, FFT_FIXTURE_COUNT> fixtures;
    for (usize index = 0; index < FFT_FIXTURE_COUNT; ++index)
    {
        fixtures[index] = MakeFftInput(static_cast<WaveFftFixture>(index));
        for (usize cell = 0; cell < GRID_CELLS; ++cell)
        {
            const usize offset = (LUDUS_WAVE_FFT_SETTINGS_RECORDS + index * GRID_CELLS + cell) * WORDS_PER_RECORD;
            WriteFloat(offset, input, fixtures[index][cell].real());
            WriteFloat(offset + 1, input, fixtures[index][cell].imag());
        }
    }
    Array<uint32> output;
    if (RunParityKernel(input,
                        output,
                        {
                            .Shader = ludus::shaders::wave_fft_parity::Compute(),
                            .ResultWords = OUTPUT_WORDS,
                            .Groups = static_cast<uint32>(WORK_ITEMS),
                        }) == false)
    {
        SKIP("No native GPU adapter");
    }
    for (usize index = 0; index < FFT_FIXTURE_COUNT; ++index)
    {
        FftGrids actual;
        for (usize operation = 0; operation < FFT_OPERATION_COUNT; ++operation)
        {
            for (usize cell = 0; cell < GRID_CELLS; ++cell)
            {
                const usize offset = ((index * FFT_OPERATION_COUNT + operation) * GRID_CELLS + cell) * WORDS_PER_RECORD;
                actual[operation][cell] = {ReadFloat(output, offset), ReadFloat(output, offset + 1)};
            }
        }
        const WaveFftFixture fixture = static_cast<WaveFftFixture>(index);
        CheckFftGrids(fixture, fixtures[index], actual, GPU_FFT_TOLERANCE);
        if (fixture == WaveFftFixture::ModeX || fixture == WaveFftFixture::TwoModes ||
            fixture == WaveFftFixture::NearNull || fixture == WaveFftFixture::Constructive)
        {
            const ComplexGrid direct =
                PropagateDirect(fixtures[index], { .DistanceWorld = FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD });
            const usize propagated = static_cast<usize>(WaveFftOperation::Propagate);
            const float64 phaseFloor = ComputePhaseFloor(fixtures[index]);
            WriteFftReplayGrid("CPU", fixture, direct, ComputeCpuFftGrids(fixtures[index])[propagated], phaseFloor);
            WriteFftReplayGrid("GPU", fixture, direct, actual[propagated], phaseFloor);
        }
    }
}

TEST_CASE("GPU optical connection matches direct DFT through an asymmetric aperture",
          "[renderer][gpu][reference-compute][wave-fft]")
{
    using namespace ludus::graphics::renderer::test;
    rhi::Shutdown();
    struct Session
    {
        ~Session()
        {
            rhi::Shutdown();
        }
    } session;
    internal::ReferenceSceneData scene;
    MakeAsymmetricAperture(scene);
    Array<uint32> input;
    REQUIRE(input.TryResize(CASE_WORDS, uint32{0}) == true);
    PackParityScene(scene, input);
    input[3] = LUDUS_WAVE_PARITY_CONNECTION_TAG;
    constexpr usize DIRECTION_Z_WORD = WORDS_PER_RECORD + 2;
    constexpr usize FAR_DISTANCE_WORD = 3 * WORDS_PER_RECORD + 2;
    constexpr usize WAVELENGTH_WORD = FAR_DISTANCE_WORD + 1;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize offset =
            (LUDUS_WAVE_PARITY_REGION_CONE_FIRST + index * LUDUS_WAVE_PARITY_REGION_CONE_RECORDS) * WORDS_PER_RECORD;
        WriteFloat(offset + DIRECTION_Z_WORD, input, 1);
        WriteFloat(offset + FAR_DISTANCE_WORD, input, APERTURE_DISTANCE_WORLD);
        WriteFloat(offset + WAVELENGTH_WORD, input, WAVELENGTH_WORLD);
    }
    Array<uint32> output;
    if (RunParityKernel(input, output) == false)
    {
        SKIP("No native GPU adapter");
    }
    const ComplexField expected = ComputeDirectApertureField();
    REQUIRE(output[3] == LUDUS_WAVE_QUERY_READY);
    const float64 realError = ReadFloat(output, 0) - expected.real();
    const float64 imaginaryError = ReadFloat(output, 1) - expected.imag();
    const float64 powerError = ReadFloat(output, 2) - std::norm(expected);
    CAPTURE(realError, imaginaryError, powerError);
    CHECK(math::Abs(realError) <= GPU_APERTURE_COMPONENT_BUDGET);
    CHECK(math::Abs(imaginaryError) <= GPU_APERTURE_COMPONENT_BUDGET);
    CHECK(math::Abs(powerError) <= GPU_APERTURE_POWER_BUDGET);
}
