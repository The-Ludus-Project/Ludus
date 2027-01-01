// Validation harness for #3687. The readback and comparison helpers are adapted from
// modules/graphics/renderer/tests/render_graph_shared_primary_tests.cpp at b20321326.
// Compare both installed packages in one Editor preview and against the CPU mixed-query oracle.

#include "../src/internal/render_graph_ray.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "internal/render_graph_preview.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>

#include "primary_oracle.inc"
#include "renderer_composite.h"
#include "shared_primary_cases.h"
#include "shared_primary_scene.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader_layout.h>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <new>
#include <string>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace testing = ludus::graphics::renderer::testing;
namespace threading = ludus::foundation::threading;

namespace
{
constexpr uint32 WIDTH = SHARED_PRIMARY_WIDTH;
constexpr uint32 HEIGHT = SHARED_PRIMARY_HEIGHT;
constexpr uint64 COLD_TIMEOUT_SECONDS = 120;
constexpr uint64 COLD_TIMEOUT_NANOSECONDS = COLD_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND;
constexpr time::Duration POLL_INTERVAL = time::Milliseconds(1);
constexpr uint32 INVALID_INDEX = ~uint32{0};
constexpr usize VECTOR_WORDS = 4;
constexpr usize RECORD_VECTORS = 4;
constexpr usize RECORD_WORDS = VECTOR_WORDS * RECORD_VECTORS;
constexpr uint32 RESULT_SURFACE = 1;
constexpr uint32 RESULT_FAILURE = 2;
constexpr uint32 ROUTE_RAY_ONLY = 0;

constexpr float64 DISTANCE_TOLERANCE = 5e-4;
constexpr float64 RADIANCE_ABSOLUTE_TOLERANCE = 5e-3;
constexpr float64 RADIANCE_RELATIVE_TOLERANCE = 1e-2;
constexpr float64 MEAN_RELATIVE_TOLERANCE = 1e-2;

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

struct PackageLocation final
{
    std::string_view Directory;
    std::string_view File;
};

core::UniquePtr<renderer::RenderGraphPackage> LoadPackage(const PackageLocation& location)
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
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}

rhi::DeviceHandle OpenDevice(rhi::SurfaceHandle& outSurface, uint32 width = WIDTH, uint32 height = HEIGHT)
{
    rhi::DeviceHandle device{};
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourcesPerGraph = renderer::VISIBILITY_GRAPH_RESOURCE_CAPACITY;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = width, .Height = height }, description, device, outSurface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        FAIL("Shared primary interaction parity requires a GPU adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    return device;
}

struct RecordView final
{
    const uint32* WordsOrNull = nullptr;
    [[nodiscard]] uint32 GetUint(usize vector, usize component) const
    {
        return WordsOrNull[vector * VECTOR_WORDS + component];
    }
    [[nodiscard]] float64 GetFloat(usize vector, usize component) const
    {
        return static_cast<float64>(std::bit_cast<float32>(GetUint(vector, component)));
    }
    [[nodiscard]] math::Vector3d GetVector(usize vector) const
    {
        return {GetFloat(vector, 0), GetFloat(vector, 1), GetFloat(vector, 2)};
    }
};

Array<uint32> ReadBufferBySlot(rhi::DeviceHandle device,
                               const renderer::RenderGraph& graph,
                               const renderer::RenderGraphPlan& plan,
                               bool shouldReadCases,
                               usize words)
{
    uint32 resource = INVALID_INDEX;
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        if (plan.Passes[i].Program == ludus::content::render_graph_format::Technique::RayTracing)
        {
            resource = shouldReadCases == true ? plan.Passes[i].Buffer1 : plan.Passes[i].Buffer0;
        }
    }
    REQUIRE(resource != INVALID_INDEX);
    rhi::BufferHandle buffer;
    usize bufferBytes = 0;
    REQUIRE(graph.GetPersistentBuffer(resource, buffer, bufferBytes) == rhi::RasterStatus::Ready);
    const usize readBytes = words * sizeof(uint32);
    REQUIRE(bufferBytes >= readBytes);
    Array<uint32> result;
    REQUIRE(result.TryResize(words) == true);
    constexpr usize READBACK_CHUNK_BYTES = 65536;
    uint8* destination = reinterpret_cast<uint8*>(result.GetData());
    for (usize offset = 0; offset < readBytes; offset += READBACK_CHUNK_BYTES)
    {
        const usize chunkBytes = std::min(READBACK_CHUNK_BYTES, readBytes - offset);
        rhi::ReadbackTicket ticket;
        rhi::RasterStatus status = rhi::RequestBufferReadback(device, buffer, offset, chunkBytes, ticket);
        const uint64 beginning = time::NowTicks();
        while (status == rhi::RasterStatus::Pending && time::NowTicks() - beginning < COLD_TIMEOUT_NANOSECONDS)
        {
            threading::SleepFor(POLL_INTERVAL);
            status = rhi::GetStatus(device, ticket);
        }
        CAPTURE(offset, chunkBytes, readBytes, static_cast<uint32>(status));
        REQUIRE(status == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(device, ticket, destination + offset, chunkBytes) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    }
    return result;
}

struct RouteOutput final
{
    Array<uint32> Paths;
    Array<uint32> Cases;
    float64 InitializeMilliseconds = 0;
    float64 FrameMilliseconds = 0;
    float64 SteadyStateRenderMilliseconds = 0;
};

struct ParitySummary final
{
    uint32 ComparedPixels = 0;
    uint32 FirstHitMatches = 0;
    uint32 FirstHitMismatches = 0;
    uint32 ContinuationMismatches = 0;
    uint32 RadianceMismatches = 0;
    uint32 DirectLightMismatches = 0;
    float64 MaxDistanceError = 0;
    math::Vector3d RayOnlyMean{};
    math::Vector3d HybridMean{};
};

ParitySummary CompareRoutes(const RouteOutput& rayOnly, const RouteOutput& hybrid, uint32 pixelCount)
{
    ParitySummary summary;
    summary.ComparedPixels = pixelCount;
    for (uint32 pixel = 0; pixel < pixelCount; ++pixel)
    {
        const RecordView control{rayOnly.Paths.GetData() + static_cast<usize>(pixel) * RECORD_WORDS};
        const RecordView candidate{hybrid.Paths.GetData() + static_cast<usize>(pixel) * RECORD_WORDS};
        REQUIRE(control.GetUint(3, 2) == candidate.GetUint(3, 2));
        REQUIRE(control.GetUint(3, 3) == SHARED_PRIMARY_NO_FAILURE);
        REQUIRE(candidate.GetUint(3, 3) == SHARED_PRIMARY_NO_FAILURE);

        const math::Vector3d controlRadiance = control.GetVector(0);
        const math::Vector3d hybridRadiance = candidate.GetVector(0);
        summary.RayOnlyMean = summary.RayOnlyMean + controlRadiance;
        summary.HybridMean = summary.HybridMean + hybridRadiance;

        const uint32 controlStatus = control.GetUint(2, 3);
        const uint32 hybridStatus = candidate.GetUint(2, 3);
        const uint32 controlSource = control.GetUint(2, 1);
        const uint32 hybridSource = candidate.GetUint(2, 1);
        const float64 controlDistance = control.GetFloat(2, 2);
        const float64 hybridDistance = candidate.GetFloat(2, 2);
        const bool isSameFirstHit =
            controlStatus == hybridStatus && controlSource == hybridSource &&
            (controlStatus != RESULT_SURFACE ||
             std::abs(controlDistance - hybridDistance) <= DISTANCE_TOLERANCE * std::max(1.0, controlDistance));
        if (isSameFirstHit == true)
        {
            summary.FirstHitMatches += 1;
            if (controlStatus == RESULT_SURFACE)
            {
                summary.MaxDistanceError =
                    std::max(summary.MaxDistanceError, std::abs(controlDistance - hybridDistance));
            }
            const bool isSameContinuation = control.GetUint(3, 0) == candidate.GetUint(3, 0) &&
                                            std::abs(control.GetFloat(3, 1) - candidate.GetFloat(3, 1)) <=
                                                DISTANCE_TOLERANCE * std::max(1.0, control.GetFloat(3, 1));
            if (isSameContinuation == false)
            {
                summary.ContinuationMismatches += 1;
            }
        }
        else
        {
            summary.FirstHitMismatches += 1;
        }

        const math::Vector3d directDelta = control.GetVector(1) - candidate.GetVector(1);
        const float64 maxDirectDelta =
            std::max({std::abs(directDelta.X), std::abs(directDelta.Y), std::abs(directDelta.Z)});
        const math::Vector3d controlDirect = control.GetVector(1);
        const float64 directScale =
            std::max({1.0, std::abs(controlDirect.X), std::abs(controlDirect.Y), std::abs(controlDirect.Z)});
        if (isSameFirstHit == true &&
            maxDirectDelta > std::max(RADIANCE_ABSOLUTE_TOLERANCE, RADIANCE_RELATIVE_TOLERANCE * directScale))
        {
            summary.DirectLightMismatches += 1;
        }

        const math::Vector3d radianceDelta = controlRadiance - hybridRadiance;
        const float64 maxRadianceDelta =
            std::max({std::abs(radianceDelta.X), std::abs(radianceDelta.Y), std::abs(radianceDelta.Z)});
        const float64 radianceScale =
            std::max({1.0, std::abs(controlRadiance.X), std::abs(controlRadiance.Y), std::abs(controlRadiance.Z)});
        if (isSameFirstHit == true &&
            maxRadianceDelta > std::max(RADIANCE_ABSOLUTE_TOLERANCE, RADIANCE_RELATIVE_TOLERANCE * radianceScale))
        {
            summary.RadianceMismatches += 1;
        }
    }
    const float64 inverseCount = 1.0 / static_cast<float64>(pixelCount);
    summary.RayOnlyMean = summary.RayOnlyMean * inverseCount;
    summary.HybridMean = summary.HybridMean * inverseCount;
    return summary;
}

void CheckMeanAgreement(const math::Vector3d& rayOnlyMean, const math::Vector3d& hybridMean)
{
    const auto checkChannel = [](float64 control, float64 candidate) {
        const float64 tolerance = std::max(RADIANCE_ABSOLUTE_TOLERANCE, MEAN_RELATIVE_TOLERANCE * std::abs(control));
        CHECK(std::abs(candidate - control) <= tolerance);
    };
    checkChannel(rayOnlyMean.X, hybridMean.X);
    checkChannel(rayOnlyMean.Y, hybridMean.Y);
    checkChannel(rayOnlyMean.Z, hybridMean.Z);
}
} // namespace

#include "internal/render_graph_extraction.h"
TEST_CASE("Editor changes only the first-hit route for a matched sensor sample", "[verify-shared-primary]")
{
    RhiGuard guard;
    rhi::SurfaceHandle surface;
    const rhi::DeviceHandle device = OpenDevice(surface);
    const testing::SharedPrimaryScene scene;
    const renderer::ViewDescription camera =
        testing::SharedPrimaryScene::MakePerspectiveView({0.0F, -4.0F, 1.5F}, {0.0F, 2.0F, 1.5F}, WIDTH, HEIGHT);
    const QString root = qEnvironmentVariable("LUDUS_PRIMARY_EVIDENCE");
    const QByteArray rayDirectory =
        (root +
         QStringLiteral("/installed/ludus-graphs/ludus_sdk_scene_shader_contract_consumer/rg2_shared_primary_ray_only"))
            .toUtf8();
    const QByteArray hybridDirectory =
        (root +
         QStringLiteral("/installed/ludus-graphs/ludus_sdk_scene_shader_contract_consumer/rg2_shared_primary_hybrid"))
            .toUtf8();
    const PackageLocation control{rayDirectory.constData(), "rg2_shared_primary_ray_only.lurgrt"};
    const PackageLocation candidate{hybridDirectory.constData(), "rg2_shared_primary_hybrid.lurgrt"};
    const core::UniquePtr<renderer::RenderGraphPackage> ray = LoadPackage(control);
    const core::UniquePtr<renderer::RenderGraphPackage> hybrid = LoadPackage(candidate);
    ludus::editor::RenderGraphPreview preview(ray->GetInterfaceIdentity(),
                                              shaders::renderer_composite::Vertex(),
                                              shaders::renderer_composite::Fragment());
    REQUIRE(preview.AdmitNamedUniforms(ray->GetVertexInterfaceIdentity()) == true);
    REQUIRE(preview.Attach(device, surface) == true);
    preview.SetReferenceSize({WIDTH, HEIGHT});
    constexpr uint64 SCENE_REVISION = 1;
    uint64 captureIndex = 0;
    const auto present = [&](const PackageLocation& location,
                             const renderer::RenderGraphPackage& package,
                             bool hasCases) {
        ludus::editor::RenderGraphExtraction extraction;
        extraction.ShaderInputs = scene.Inputs;
        extraction.View = camera;
        // Switching the graph does not change the World. The scene revision seeds the transport paths.
        extraction.Revision = SCENE_REVISION;
        extraction.ContentRevision = SCENE_REVISION;
        for (const renderer::RenderGraphMesh& mesh : scene.Meshes)
        {
            extraction.Meshes.append(mesh);
        }
        for (renderer::RenderGraphItem item : scene.Items)
        {
            ludus::editor::PreviewObject object;
            object.Id = QString::number(item.SourceId);
            object.Mesh = static_cast<int32>(item.MeshIndex);
            object.Transform = item.MeshToWorld;
            if (item.Coverage == renderer::RenderGraphMaterial::Masked)
            {
                object.Coverage.Mode = ludus::editor::WorldCoverageMode::Masked;
            }
            REQUIRE(item.Uniforms.GetSize() == 1);
            object.Coverage.Values = {{QStringLiteral("Mask.Threshold"), {item.Uniforms[0]}}};
            extraction.Scene.Objects.append(object);
            if (package.GetPlan().Description.UniformValueCount == 0)
            {
                item.Uniforms = {};
                item.Coverage = renderer::RenderGraphMaterial::Opaque;
            }
            extraction.Items.append(item);
        }
        for (const renderer::SceneShaderMaterial& material : scene.Materials)
        {
            extraction.Materials.append(material);
        }
        for (const renderer::AnalyticSurface& screen : scene.Surfaces)
        {
            extraction.AnalyticSurfaces.append(screen);
        }
        extraction.Lights.append(scene.Sun);
        const QString path = QString::fromStdString(std::string(location.Directory) + "/" + std::string(location.File));
        const uint64 generation = preview.GetPresentedGeneration();
        preview.SetExtraction(extraction);
        const ludus::editor::RenderGraphPreviewLoad load = preview.Load(path);
        INFO(preview.GetStatus().toStdString());
        REQUIRE(load == ludus::editor::RenderGraphPreviewLoad::Staged);
        constexpr int64 TIMEOUT_MILLISECONDS = 240000;
        QElapsedTimer timer;
        timer.start();
        while ((preview.GetPresentedGeneration() <= generation || preview.GetPresentedRevision() != SCENE_REVISION) &&
               preview.GetReport().Candidate != renderer::RenderGraphCandidateState::Failed &&
               preview.WasExtractionRejected(SCENE_REVISION) == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QCoreApplication::processEvents();
            preview.Tick();
            QThread::msleep(1);
        }
        INFO(preview.GetStatus().toStdString());
        INFO(preview.GetDisplayStatus().toStdString());
        REQUIRE(preview.GetPresentedRevision() == SCENE_REVISION);
        REQUIRE(preview.GetPresentedGeneration() > generation);
        renderer::ViewDescription shown;
        REQUIRE(preview.TryGetPresentedView(shown) == true);
        REQUIRE(shown.WorldToClip == camera.WorldToClip);
        const renderer::RenderGraph* graphOrNull = preview.GetPresentedGraphOrNull();
        REQUIRE(graphOrNull != nullptr);
        const QImage& image = preview.GetImage();
        REQUIRE(image.size() == QSize(WIDTH, HEIGHT));
        ++captureIndex;
        REQUIRE(image.save(root + QStringLiteral("/route-%1.png").arg(captureIndex)) == true);
        RouteOutput output;
        output.Paths =
            ReadBufferBySlot(device, *graphOrNull, package.GetPlan(), false, SHARED_PRIMARY_PIXEL_COUNT * RECORD_WORDS);
        if (hasCases == true)
        {
            output.Cases = ReadBufferBySlot(device,
                                            *graphOrNull,
                                            package.GetPlan(),
                                            true,
                                            SHARED_PRIMARY_CASE_COUNT * RECORD_WORDS);
        }
        return output;
    };
    const RouteOutput first = present(control, *ray, false);
    const RouteOutput second = present(candidate, *hybrid, true);
    const RouteOutput last = present(control, *ray, false);
    const RecordView mirror{second.Cases.GetData() + SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN * RECORD_WORDS};
    CHECK(mirror.GetUint(0, 0) == RESULT_SURFACE);
    CHECK(mirror.GetUint(0, 1) == LUDUS_SCENE_PRIMITIVE_KIND_SPHERE);
    CHECK(mirror.GetUint(3, 3) == SHARED_PRIMARY_SOURCE_OFFSCREEN);
    const RecordView lens{second.Cases.GetData() + SHARED_PRIMARY_CASE_THIN_LENS_ROUTE * RECORD_WORDS};
    CHECK(lens.GetUint(0, 0) == RESULT_FAILURE);
    CHECK(lens.GetUint(0, 3) == LUDUS_SCENE_FAILURE_INVALID_ARGUMENT);
    CHECK(lens.GetUint(3, 0) == ROUTE_RAY_ONLY);
    std::printf("Offscreen mirror source %u, lens mismatch reason %u, selected route %u\n",
                mirror.GetUint(3, 3),
                lens.GetUint(0, 3),
                lens.GetUint(3, 0));
    const auto compare = [&](const RouteOutput& reference) {
        const ParitySummary result = CompareRoutes(reference, second, SHARED_PRIMARY_PIXEL_COUNT);
        std::printf("Compared %u, mismatches first %u continuation %u direct %u radiance %u, max distance %.9g m\n",
                    result.ComparedPixels,
                    result.FirstHitMismatches,
                    result.ContinuationMismatches,
                    result.DirectLightMismatches,
                    result.RadianceMismatches,
                    result.MaxDistanceError);
        CHECK(result.FirstHitMismatches == 0);
        CHECK(result.ContinuationMismatches == 0);
        CHECK(result.RadianceMismatches == 0);
        CHECK(result.DirectLightMismatches == 0);
        CheckMeanAgreement(result.RayOnlyMean, result.HybridMean);
    };
    compare(first);
    compare(last);
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {scene.Meshes.GetData(), scene.Meshes.GetSize()};
    description.Items = {scene.Items.GetData(), scene.Items.GetSize()};
    description.Inputs = scene.Inputs;
    description.SourceGeneration = SCENE_REVISION;
    description.HasMaterialInterface = true;
    renderer::ViewDescription admitted = camera;
    for (math::Vector4& column : admitted.WorldToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    admitted.Depth = renderer::DepthConvention::Conventional;
    renderer::ReferenceCaptureDescription sensor;
    REQUIRE(renderer::internal::TryMakeGraphRayCapture(admitted, {WIDTH, HEIGHT}, sensor) == true);
    sensor.Seed = SCENE_REVISION;
    constexpr usize CPU_SCENE_BYTES = usize{1024} * 1024;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(description, sensor, CPU_SCENE_BYTES, job) ==
            rhi::RasterStatus::Ready);
    const testing::MixedPathStream stream{job->Key, 0};
    const auto compareCpu = [&](const RouteOutput& route) {
        uint32 missedHits = 0;
        uint32 diverged = 0;
        uint32 outliers = 0;
        uint32 directOutliers = 0;
        float64 maximumRadianceError = 0;
        float64 maximumDirectError = 0;
        float64 maximumDistanceError = 0;
        math::Vector3d cpuSum{};
        math::Vector3d gpuSum{};
        for (uint32 index = 0; index < SHARED_PRIMARY_PIXEL_COUNT; ++index)
        {
            const RecordView record{route.Paths.GetData() + index * RECORD_WORDS};
            REQUIRE(record.GetUint(3, 2) == static_cast<uint32>(stream.Key.Value));
            renderer::internal::ReferencePath path;
            path.Pixel = index;
            rhi::RayInput input;
            REQUIRE(renderer::internal::GenerateReferencePrimary(*job, path, input) == rhi::RasterStatus::Ready);
            const auto convert = [](const float32* values) {
                return math::Vector3d{static_cast<float64>(values[0]),
                                      static_cast<float64>(values[1]),
                                      static_cast<float64>(values[2])};
            };
            const testing::SceneQueryOracleRay ray{convert(input.Origin),
                                                   convert(input.Direction),
                                                   static_cast<float64>(input.MinDistance),
                                                   static_cast<float64>(input.MaxDistance)};
            const testing::MixedQueryOracleHit hit = testing::TraceMixedQueryOracle(job->Scene,
                                                                                    scene,
                                                                                    ray,
                                                                                    false,
                                                                                    LUDUS_SCENE_PRIMITIVE_KIND_NONE,
                                                                                    ~uint32{0});
            const float64 difference = std::abs(hit.DistanceWorld - record.GetFloat(2, 2));
            if (hit.SourceId != record.GetUint(2, 1) ||
                (hit.Kind == LUDUS_SCENE_PRIMITIVE_KIND_NONE) != (record.GetUint(2, 3) != RESULT_SURFACE) ||
                difference > DISTANCE_TOLERANCE * std::max(1.0, hit.DistanceWorld))
            {
                ++missedHits;
            }
            maximumDistanceError = std::max(maximumDistanceError, difference);
            const testing::MixedPathOracleSample sample =
                testing::TraceMixedPathOracle(job->Scene, scene, index, stream, ray);
            REQUIRE(sample.IsValid == true);
            cpuSum = cpuSum + sample.Radiance;
            const math::Vector3d gpu = record.GetVector(0);
            gpuSum = gpuSum + gpu;
            if (sample.Vertices[1] != record.GetUint(3, 0))
            {
                ++diverged;
            }
            const auto isClose = [](float64 expected, float64 actual) {
                return std::abs(expected - actual) <=
                       std::max(RADIANCE_ABSOLUTE_TOLERANCE,
                                RADIANCE_RELATIVE_TOLERANCE * std::max(1.0, std::abs(expected)));
            };
            const math::Vector3d direct = record.GetVector(1);
            const auto peakError = [](math::Vector3d delta) {
                return std::max({std::abs(delta.X), std::abs(delta.Y), std::abs(delta.Z)});
            };
            maximumRadianceError = std::max(maximumRadianceError, peakError(sample.Radiance - gpu));
            maximumDirectError = std::max(maximumDirectError, peakError(sample.DirectLight - direct));
            if (isClose(sample.DirectLight.X, direct.X) == false || isClose(sample.DirectLight.Y, direct.Y) == false ||
                isClose(sample.DirectLight.Z, direct.Z) == false)
            {
                ++directOutliers;
            }
            if (isClose(sample.Radiance.X, gpu.X) == false || isClose(sample.Radiance.Y, gpu.Y) == false ||
                isClose(sample.Radiance.Z, gpu.Z) == false)
            {
                ++outliers;
            }
        }
        const math::Vector3d cpuMean = cpuSum * (1.0 / SHARED_PRIMARY_PIXEL_COUNT);
        const math::Vector3d gpuMean = gpuSum * (1.0 / SHARED_PRIMARY_PIXEL_COUNT);
        std::printf("CPU comparison first %u continuation %u radiance %u max distance %.9g m\n",
                    missedHits,
                    diverged,
                    outliers,
                    maximumDistanceError);
        std::printf("Mean linear CPU %.9g %.9g %.9g GPU %.9g %.9g %.9g\n",
                    cpuMean.X,
                    cpuMean.Y,
                    cpuMean.Z,
                    gpuMean.X,
                    gpuMean.Y,
                    gpuMean.Z);
        std::printf("Direct mismatches %u, maximum absolute channel error direct %.9g radiance %.9g\n",
                    directOutliers,
                    maximumDirectError,
                    maximumRadianceError);
        CHECK(directOutliers == 0);
        CHECK(missedHits == 0);
        CHECK(diverged == 0);
        CHECK(outliers == 0);
        CheckMeanAgreement(cpuMean, gpuMean);
    };
    compareCpu(first);
    compareCpu(second);
}
