// Scene compute passes on the CPU (issue 4174): the authored launch, hit and miss callbacks of compiled packages run
// over the renderer's frozen World without a device. Expected values come from the float64 full-scan oracle
// (scene_query_oracle.h) or a closed form, never from another traversal or a GPU.
#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "compiled_kernel.hpp"
#include "environment_sampling_cases.h"
#include "environment_sampling_checks.h"
#include "rg2/restir_di_proposal/rooms.h"
#include "scene_query_case_checks.h"
#include "scene_query_cases.h"
#include "scene_query_oracle.h"
#include "scene_query_scene.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/cpu_graph.hpp>
#include <ludus/graphics/renderer/cpu_ray.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/scene_shader_layout.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <bit>
#include <cstdio>
#include <cstdlib>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::render_graph_cpu;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace testing = ludus::graphics::renderer::testing;
using ludus::graphics::render_graph_cpu::tests::Harness;
using ludus::graphics::render_graph_cpu::tests::LoadedKernel;
using testing::rooms::CornellBox;

constexpr uint32 WORKER_COUNTS[] = {0, 1, 3};
constexpr const char* GRAPH_BUFFER = "LudusPrivateGraphBuffer0";
constexpr usize SCENE_BYTES = usize{16} * 1024 * 1024;
constexpr uint32 WIDTH = testing::rooms::ROOM_WIDTH;
constexpr uint32 HEIGHT = testing::rooms::ROOM_HEIGHT;
constexpr usize PIXEL_COUNT = usize{WIDTH} * HEIGHT;

/// Orthographic view down -Z over [-1, 1] on X and Y, from Z = 4 to Z = -4.
[[nodiscard]] renderer::ViewDescription MakeTopCamera()
{
    constexpr float32 EYE_Z_WORLD = 4;
    constexpr float32 DEPTH_RANGE_WORLD = 8;
    renderer::ViewDescription camera;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {0, 0, EYE_Z_WORLD};
    camera.WorldToClip.Columns[2] = {0, 0, -1 / DEPTH_RANGE_WORLD, 0};
    camera.WorldToClip.Columns[3] = {0, 0, EYE_Z_WORLD / DEPTH_RANGE_WORLD, 1};
    return camera;
}

/// A pass of a package that build_cpu_ray_kernels.py compiled, with the launch its plan records.
struct PackagePass final
{
    LoadedKernel Library;
    uint32 Program = 0;
    uint32 WorkItemCount = 0;

    explicit PackagePass(const char* directory) : Library({directory})
    {
        const char* rootOrNull = std::getenv("LUDUS_CPU_KERNEL_DIRECTORY");
        REQUIRE(rootOrNull != nullptr);
        char path[1024] = {};
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/launch.bin", rootOrNull, directory) <
                static_cast<int>(sizeof(path)));
        std::FILE* fileOrNull = std::fopen(path, "rb");
        REQUIRE(fileOrNull != nullptr);
        StaticArray<uint8, 2 * sizeof(uint32)> bytes{};
        REQUIRE(std::fread(bytes.GetData(), 1, bytes.GetSize(), fileOrNull) == bytes.GetSize());
        REQUIRE(std::fclose(fileOrNull) == 0);
        REQUIRE(TryReadLittleEndian(BorrowedView<const uint8>{bytes.GetData(), sizeof(uint32)}, Program) == true);
        REQUIRE(TryReadLittleEndian(BorrowedView<const uint8>{bytes.GetData() + sizeof(uint32), sizeof(uint32)},
                                    WorkItemCount) == true);
    }
    [[nodiscard]] renderer::CpuRayPassDescription Describe(const renderer::ViewDescription& camera = {}) const
    {
        renderer::CpuRayPassDescription description;
        description.Program = Program;
        description.WorkItemCount = WorkItemCount;
        if (WorkItemCount == 0)
        {
            description.Camera = camera;
            description.Width = WIDTH;
            description.Height = HEIGHT;
        }
        return description;
    }
};

/// One graph buffer whose versions the test chains between passes.
struct GraphBuffer final
{
    CpuResource Resource{};
    uint32 Version = CPU_NO_VERSION;

    GraphBuffer(CpuResourceStore& inoutStore, usize byteExtent)
    {
        REQUIRE(inoutStore.CreateBuffer(byteExtent, Resource) == CpuGraphStatus::Success);
    }
    /// Bind the current contents and the next version, which later passes then read.
    [[nodiscard]] renderer::CpuRayBinding Update()
    {
        const uint32 previous = Version;
        ++Version;
        return
        {
            .NameOrNull = GRAPH_BUFFER,
            .Binding = { .Resource = Resource, .ReadVersion = previous, .WriteVersion = Version },
        };
    }
    [[nodiscard]] CpuResourceVersion Get() const
    {
        return {Resource, Version};
    }
};

/// Run passes in order, keep their outputs and the graph buffer, and commit.
[[nodiscard]] CpuGraphStatus Run(Harness& inoutHarness,
                                 BorrowedView<renderer::CpuRayPass* const> rayPasses,
                                 BorrowedView<const CpuPass> passes,
                                 const GraphBuffer* bufferOrNull = nullptr)
{
    Array<CpuResourceVersion> exports;
    for (const renderer::CpuRayPass* pass : rayPasses)
    {
        for (const CpuResourceVersion& version : pass->GetOutputs())
        {
            REQUIRE(exports.TryAdd(version) == true);
        }
    }
    if (bufferOrNull != nullptr)
    {
        REQUIRE(exports.TryAdd(bufferOrNull->Get()) == true);
    }
    const CpuGraphStatus status = inoutHarness.Run(passes, {exports.GetData(), exports.GetSize()});
    if (status == CpuGraphStatus::Success)
    {
        for (renderer::CpuRayPass* pass : rayPasses)
        {
            REQUIRE(pass->Commit() == CpuGraphStatus::Success);
        }
    }
    return status;
}

template <typename T>
[[nodiscard]] Array<T> ReadAll(const CpuResourceStore& store, const CpuResourceVersion& version, usize count)
{
    Array<T> values;
    REQUIRE(values.TryResize(count) == true);
    REQUIRE(store.Read(version, {reinterpret_cast<uint8*>(values.GetData()), count * sizeof(T)}) ==
            CpuGraphStatus::Success);
    return values;
}
[[nodiscard]] Array<math::Vector4> ReadAccumulation(const Harness& harness, const renderer::CpuRayPass& pass)
{
    return ReadAll<math::Vector4>(harness.Store,
                                  pass.GetAccumulation(),
                                  PIXEL_COUNT * renderer::RENDER_GRAPH_ACCUMULATION_WORDS);
}
[[nodiscard]] bool AreBytesEqual(const Array<math::Vector4>& left, const Array<math::Vector4>& right)
{
    return left.GetSize() == right.GetSize() &&
           std::memcmp(left.GetData(), right.GetData(), left.GetSize() * sizeof(math::Vector4)) == 0;
}
[[nodiscard]] uint64 CountFailures(const renderer::CpuRayPass& pass)
{
    renderer::RenderGraphRayFailures failures;
    REQUIRE(pass.ReadFailures(failures) == CpuGraphStatus::Success);
    CAPTURE(failures.MainReason, failures.LuslBoundsLine);
    return failures.TotalPixels;
}

[[nodiscard]] renderer::RenderGraphSceneDescription Describe(const testing::SceneQueryScene& source)
{
    renderer::RenderGraphSceneDescription scene;
    scene.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    scene.Items = {source.Items.GetData(), source.Items.GetSize()};
    scene.Inputs = source.Inputs;
    scene.HasMaterialInterface = true;
    scene.SourceGeneration = testing::SCENE_QUERY_CASE_REVISION;
    return scene;
}
} // namespace

TEST_CASE("CPU scene queries match the independent oracle for both traversals", "[render-graph-cpu][scene-query]")
{
    struct Traversal final
    {
        const char* Cases;
        const char* Resolve;
    };
    const Traversal traversal = GENERATE(Traversal{"scene_query_bvh/cases", "scene_query_bvh/resolve"},
                                         Traversal{"scene_query_loop/cases", "scene_query_loop/resolve"});
    CAPTURE(traversal.Cases);
    const PackagePass casesKernel(traversal.Cases);
    const PackagePass resolveKernel(traversal.Resolve);
    REQUIRE(casesKernel.WorkItemCount == SCENE_QUERY_CASE_COUNT);
    const testing::SceneQueryScene source;
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        renderer::CpuRayScene scene;
        REQUIRE(scene.Prepare(Describe(source), SCENE_BYTES) == rhi::RasterStatus::Ready);
        REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
        renderer::CpuRayPass cases;
        renderer::CpuRayPass resolve;
        REQUIRE(cases.Initialize(harness.Store, scene, casesKernel.Library.Kernel, casesKernel.Describe()) ==
                CpuGraphStatus::Success);
        REQUIRE(resolve.Initialize(harness.Store,
                                   scene,
                                   resolveKernel.Library.Kernel,
                                   resolveKernel.Describe(MakeTopCamera())) == CpuGraphStatus::Success);
        GraphBuffer records(harness.Store, SCENE_QUERY_CASE_COUNT * sizeof(testing::CaseRecord));
        StaticArray<CpuPass, 2> passes{};
        const renderer::CpuRayBinding written = records.Update();
        REQUIRE(cases.Encode({&written, 1}, passes[0]) == CpuGraphStatus::Success);
        const renderer::CpuRayBinding resolved = records.Update();
        REQUIRE(resolve.Encode({&resolved, 1}, passes[1]) == CpuGraphStatus::Success);
        StaticArray<renderer::CpuRayPass*, 2> rayPasses{{&cases, &resolve}};
        REQUIRE(Run(harness, {rayPasses.GetData(), 2}, {passes.GetData(), 2}, &records) == CpuGraphStatus::Success);
        testing::CheckSceneQueryCases(
            ReadAll<testing::CaseRecord>(harness.Store, records.Get(), SCENE_QUERY_CASE_COUNT),
            source,
            true);
        // Every case keeps its failures in its record; the launch itself reports none.
        CHECK(CountFailures(cases) == 0);
        // The second pass turns green only when it read every record that the first pass wrote.
        usize greenCount = 0;
        for (const math::Vector4& color : ReadAll<math::Vector4>(harness.Store, resolve.GetColors(), PIXEL_COUNT))
        {
            greenCount += color.X == 0 && color.Y == 1 && color.Z == 0 ? 1 : 0;
        }
        CHECK(greenCount == PIXEL_COUNT);
        CHECK(CountFailures(resolve) == 0);
    }
}

namespace
{
constexpr usize TRAVERSAL_ITEM_COUNT = 3;
constexpr float32 TRAVERSAL_BLOCK_SCALE = .3F;

/// The Cornell room with two nested copies, the scene of the GPU traversal comparison.
struct TraversalScene final
{
    CornellBox Room;
    StaticArray<renderer::RenderGraphItem, TRAVERSAL_ITEM_COUNT> Items{};

    TraversalScene()
    {
        const StaticArray<math::Vector3, TRAVERSAL_ITEM_COUNT - 1> offsetsWorld{
            {{-.45F, -.65F, -.2F}, {.4F, -.55F, .25F}}};
        for (usize item = 0; item < TRAVERSAL_ITEM_COUNT; ++item)
        {
            Items[item] = Room.Items[0];
            Items[item].SourceId = item + 1;
            if (item != 0)
            {
                Items[item].MeshToWorld.Columns[0] = {TRAVERSAL_BLOCK_SCALE, 0, 0};
                Items[item].MeshToWorld.Columns[1] = {0, TRAVERSAL_BLOCK_SCALE, 0};
                Items[item].MeshToWorld.Columns[2] = {0, 0, TRAVERSAL_BLOCK_SCALE};
                Items[item].MeshToWorld.Translation = offsetsWorld[item - 1];
            }
        }
    }
    [[nodiscard]] renderer::RenderGraphSceneDescription Describe(usize itemCount) const
    {
        renderer::RenderGraphSceneDescription scene;
        scene.Meshes = {Room.Meshes.GetData(), Room.Meshes.GetSize()};
        scene.Items = {Items.GetData(), itemCount};
        scene.Inputs = Room.Inputs;
        scene.HasMaterialInterface = true;
        scene.SourceGeneration = 1;
        return scene;
    }
};

/// Trace one launch of a traversal_parity configuration and return its accumulation.
[[nodiscard]] Array<math::Vector4>
TraceTraversal(const char* directory, uint32 workerCount, const TraversalScene& source, usize itemCount)
{
    const PackagePass kernel(directory);
    Harness harness(workerCount);
    renderer::CpuRayScene scene;
    REQUIRE(scene.Prepare(source.Describe(itemCount), SCENE_BYTES) == rhi::RasterStatus::Ready);
    REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
    renderer::CpuRayPass trace;
    REQUIRE(trace.Initialize(harness.Store, scene, kernel.Library.Kernel, kernel.Describe(source.Room.Cameras[0])) ==
            CpuGraphStatus::Success);
    CpuPass pass;
    REQUIRE(trace.Encode({}, pass) == CpuGraphStatus::Success);
    renderer::CpuRayPass* rayPass = &trace;
    REQUIRE(Run(harness, {&rayPass, 1}, {&pass, 1}) == CpuGraphStatus::Success);
    CHECK(CountFailures(trace) == 0);
    return ReadAccumulation(harness, trace);
}

/// The fixture's color for one pixel, from the oracle: identities of the camera ray's and the secondary ray's triangle,
/// then the visibility of a fixed direction.
[[nodiscard]] math::Vector3 ComputeTraversalColor(const renderer::internal::ReferenceSceneData& scene, uint32 pixel)
{
    const uint32 x = pixel % WIDTH;
    const uint32 y = pixel / WIDTH;
    constexpr float64 FOCAL_LENGTH = 2.2;
    constexpr float64 SUBPIXEL_X = 0.3125;
    constexpr float64 SUBPIXEL_Y = 0.5625;
    constexpr float64 FAR_DISTANCE_WORLD = 100;
    // Keeps a spawned ray off its own surface without reaching the next one.
    constexpr float64 SPAWN_DISTANCE_WORLD = 1e-4;
    constexpr uint32 IDENTITY_MASK = 255;
    constexpr float32 CHANNEL_MAXIMUM = 255;
    constexpr float32 OCCLUDED_VALUE = 128 / CHANNEL_MAXIMUM;
    const math::Vector3d secondaryDirection{0.267261, 0.534522, 0.801784};
    const math::Vector3d visibilityDirection{-0.301511, 0.301511, 0.904534};
    const auto encode = [](uint32 triangle) {
        return triangle == testing::SCENE_QUERY_ORACLE_NO_TRIANGLE
                   ? 0.0F
                   : static_cast<float32>((triangle + 1) & IDENTITY_MASK) / CHANNEL_MAXIMUM;
    };
    const float64 aspect = static_cast<float64>(WIDTH) / HEIGHT;
    const float64 clipX = (x + SUBPIXEL_X) / WIDTH * 2 - 1;
    const float64 clipY = 1 - (y + SUBPIXEL_Y) / HEIGHT * 2;
    const math::Vector3d towardPixel{clipX * aspect / FOCAL_LENGTH, clipY / FOCAL_LENGTH, -1};
    const math::Vector3d direction = towardPixel * (1 / math::Length(towardPixel));
    const math::Vector3d eye{0, 0, static_cast<float64>(testing::rooms::CORNELL_EYE_Z_WORLD)};
    const StaticArray<uint32, testing::SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> none{
        {testing::SCENE_QUERY_ORACLE_NO_TRIANGLE, testing::SCENE_QUERY_ORACLE_NO_TRIANGLE}};
    const testing::SceneQueryOracleHit primary =
        testing::TraceSceneQueryOracle(scene, {eye, direction, 0, FAR_DISTANCE_WORLD}, none, false);
    if (primary.Triangle == testing::SCENE_QUERY_ORACLE_NO_TRIANGLE)
    {
        return {};
    }
    const StaticArray<uint32, testing::SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> self{
        {primary.Triangle, testing::SCENE_QUERY_ORACLE_NO_TRIANGLE}};
    const math::Vector3d position = eye + direction * primary.DistanceWorld;
    const testing::SceneQueryOracleHit secondary =
        testing::TraceSceneQueryOracle(scene,
                                       {position, secondaryDirection, SPAWN_DISTANCE_WORLD, FAR_DISTANCE_WORLD},
                                       self,
                                       false);
    const testing::SceneQueryOracleHit blocker =
        testing::TraceSceneQueryOracle(scene,
                                       {position, visibilityDirection, SPAWN_DISTANCE_WORLD, FAR_DISTANCE_WORLD},
                                       self,
                                       true);
    return {encode(primary.Triangle),
            encode(secondary.Triangle),
            blocker.Triangle == testing::SCENE_QUERY_ORACLE_NO_TRIANGLE ? 1.0F : OCCLUDED_VALUE};
}
} // namespace

TEST_CASE("CPU traversals agree with the oracle on hits, misses and visibility", "[render-graph-cpu][ray-traversal]")
{
    const TraversalScene source;
    const usize itemCount = GENERATE(usize{0}, TRAVERSAL_ITEM_COUNT);
    CAPTURE(itemCount);
    const Array<math::Vector4> hierarchy = TraceTraversal("traversal_bvh/trace", 0, source, itemCount);
    const Array<math::Vector4> loop = TraceTraversal("traversal_loop/trace", 0, source, itemCount);
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        CHECK(AreBytesEqual(TraceTraversal("traversal_bvh/trace", workerCount, source, itemCount), hierarchy) == true);
    }

    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> oracle;
    REQUIRE(renderer::internal::BuildMaterialGraphRayScene(source.Describe(itemCount), camera, SCENE_BYTES, oracle) ==
            rhi::RasterStatus::Ready);
    usize primaryHits = 0;
    usize secondaryHits = 0;
    usize occluded = 0;
    usize traversalDifferences = 0;
    usize oracleDifferences = 0;
    constexpr float32 CHANNEL_TOLERANCE = 1e-6F;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const usize pixel = (usize{y} * WIDTH + x) * renderer::RENDER_GRAPH_ACCUMULATION_WORDS;
            const math::Vector4& actual = hierarchy[pixel];
            const math::Vector3 expected = ComputeTraversalColor(oracle->Scene, y * WIDTH + x);
            primaryHits += expected.X != 0 ? 1 : 0;
            secondaryHits += expected.Y != 0 ? 1 : 0;
            occluded += expected.X != 0 && expected.Z != 1 ? 1 : 0;
            const math::Vector4& other = loop[pixel];
            traversalDifferences += actual.X != other.X || actual.Y != other.Y || actual.Z != other.Z ? 1 : 0;
            oracleDifferences += math::Abs(actual.X - expected.X) > CHANNEL_TOLERANCE ||
                                         math::Abs(actual.Y - expected.Y) > CHANNEL_TOLERANCE ||
                                         math::Abs(actual.Z - expected.Z) > CHANNEL_TOLERANCE
                                     ? 1
                                     : 0;
        }
    }
    INFO("primary hits=" << primaryHits << ", secondary hits=" << secondaryHits << ", occluded=" << occluded);
    // Watertight and Moller-Trumbore intersection may pick different neighbors where a ray grazes a shared edge.
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    constexpr usize MAX_DIFFERENCES = PIXEL_COUNT / DIFFERING_PIXEL_DIVISOR;
    CHECK(traversalDifferences <= MAX_DIFFERENCES);
    CHECK(oracleDifferences <= MAX_DIFFERENCES);
    if (itemCount == 0)
    {
        CHECK(primaryHits == 0);
        CHECK(oracleDifferences == 0);
        return;
    }
    CHECK(primaryHits > PIXEL_COUNT / 2);
    CHECK(secondaryHits > 0);
    CHECK(occluded > 0);
    CHECK(occluded < primaryHits);
}

namespace
{
constexpr usize QUAD_VERTICES = 4;
constexpr usize QUAD_INDICES = 6;
constexpr usize HIT_RECORD_BYTES = 32;
constexpr uint64 SHADOW_SCENE_REVISION = 2;
constexpr float32 FLOOR_REFLECTANCE = .6F;
constexpr float32 LIGHT_ILLUMINANCE = 3;
constexpr float32 ENVIRONMENT_RADIANCE = .25F;

/// The words of one primary hit record (primary_hit_record.slang).
struct HitRecord final
{
    uint32 TriangleTag = 0; ///< Packed triangle plus one, or zero for a miss.
    float32 DistanceWorld = 0;
    float32 BarycentricU = 0;
    float32 BarycentricV = 0;
    float32 JitterX = 0;
    float32 JitterY = 0;
    uint32 SampleIndex = 0;
    uint32 Flags = 0;
};
static_assert(sizeof(HitRecord) == HIT_RECORD_BYTES);

/// A floor seen from straight above, a blocker over its left quarter and a sun at 45 degrees that throws the blocker's
/// shadow onto the third quarter. The floor ends there, so the last quarter of the image misses.
struct ShadowScene final
{
    StaticArray<math::Vector3, QUAD_VERTICES> FloorPositions{{{-1, -1, 0}, {.5F, -1, 0}, {.5F, 1, 0}, {-1, 1, 0}}};
    StaticArray<math::Vector3, QUAD_VERTICES> BlockerPositions{{{-1, -2, 1}, {-.5F, -2, 1}, {-.5F, 2, 1}, {-1, 2, 1}}};
    StaticArray<uint32, QUAD_INDICES> Indices{{0, 1, 2, 0, 2, 3}};
    uint32 MaterialBinding = 0;
    renderer::SceneShaderMaterial Material;
    StaticArray<renderer::RenderGraphMesh, 2> Meshes{};
    StaticArray<renderer::RenderGraphItem, 2> Items{};
    renderer::DirectLight Sun;
    renderer::ViewDescription Camera = MakeTopCamera();
    renderer::RenderGraphSceneDescription Description;

    ShadowScene()
    {
        Meshes[0].Geometry = {FloorPositions.GetData(), FloorPositions.GetSize(), Indices.GetData(), Indices.GetSize()};
        Meshes[1].Geometry = {BlockerPositions.GetData(),
                              BlockerPositions.GetSize(),
                              Indices.GetData(),
                              Indices.GetSize()};
        for (uint32 item = 0; item < 2; ++item)
        {
            Meshes[item].MaterialBindings = {&MaterialBinding, 1};
            Items[item].SourceId = item + 1;
            Items[item].MeshIndex = item;
        }
        Material.BaseColor = {FLOOR_REFLECTANCE, FLOOR_REFLECTANCE / 2, 0};
        Sun.SourceId = 3;
        Sun.Intensity = LIGHT_ILLUMINANCE;
        Sun.Direction = {1, 0, -1};
        Description.Meshes = {Meshes.GetData(), Meshes.GetSize()};
        Description.Items = {Items.GetData(), Items.GetSize()};
        Description.Inputs.Materials = {&Material, 1};
        Description.Inputs.Lights = {&Sun, 1};
        Description.HasMaterialInterface = true;
        Description.SourceGeneration = SHADOW_SCENE_REVISION;
    }
    ShadowScene(const ShadowScene&) = delete;
    ShadowScene& operator=(const ShadowScene&) = delete;

    /// Outgoing radiance of the lit floor and blocker: BSDF times illuminance times cosine.
    [[nodiscard]] math::Vector3 ComputeLitRadiance() const
    {
        const math::Vector3 normal{0, 0, 1};
        math::Vector3 towardSun;
        REQUIRE(math::TryNormalize(math::Vector3{-1, 0, 1}, towardSun) == math::MathStatus::Success);
        renderer::ReferenceBsdf bsdf;
        bsdf.BaseColor = Material.BaseColor;
        bsdf.Metallic = Material.Metallic;
        bsdf.Roughness = Material.Roughness;
        renderer::ReferenceBsdfEvaluation evaluation;
        REQUIRE(renderer::EvaluateReferenceBsdf(bsdf, normal, normal, towardSun, evaluation) ==
                rhi::RasterStatus::Ready);
        return evaluation.Value * (LIGHT_ILLUMINANCE * towardSun.Z);
    }
};
} // namespace

namespace
{
/// Records of ShadowScene that differ from the documented random address of their pixel, sample and dimension, or from
/// the triangle and distance that this jittered orthographic ray meets.
[[nodiscard]] usize CountWrongRecords(const Array<HitRecord>& records, uint32 sampleIndex)
{
    constexpr float32 DISTANCE_TOLERANCE = 1e-5F;
    // Eye at Z = 4 above the blocker at Z = 1 and the floor at Z = 0.
    constexpr float32 BLOCKER_DISTANCE_WORLD = 3;
    constexpr float32 FLOOR_DISTANCE_WORLD = 4;
    constexpr uint32 BLOCKER_END = WIDTH / 4;
    constexpr uint32 FLOOR_END = WIDTH / 4 * 3;
    math::RandomKey key;
    REQUIRE(math::TryMakeRandomKey(SHADOW_SCENE_REVISION, renderer::internal::REFERENCE_RANDOM_DOMAIN, key) ==
            math::MathStatus::Success);
    usize wrongCount = 0;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const HitRecord& record = records[pixel];
        const uint32 x = pixel % WIDTH;
        const uint32 y = pixel / WIDTH;
        const float32 jitterX = math::SampleFloat01(key, { .Scope = pixel, .Event = sampleIndex, .Dimension = 0 });
        const float32 jitterY = math::SampleFloat01(key, { .Scope = pixel, .Event = sampleIndex, .Dimension = 1 });
        const float32 positionY = 1 - (static_cast<float32>(y) + jitterY) / HEIGHT * 2;
        const float32 columnCount = WIDTH;
        const float32 positionX = (static_cast<float32>(x) + jitterX) / columnCount * 2 - 1;
        // Each quad is the triangles (0, 1, 2) and (0, 2, 3), split by its corner 0 to corner 2 diagonal.
        uint32 triangleTag = 0;
        float32 distance = 0;
        if (x < BLOCKER_END)
        {
            const bool isLower = (positionY + 2) / 4 < (positionX + 1) * 2;
            triangleTag = isLower == true ? 3 : 4;
            distance = BLOCKER_DISTANCE_WORLD;
        }
        else if (x < FLOOR_END)
        {
            const bool isLower = (positionY + 1) / 2 < (positionX + 1) / 1.5F;
            triangleTag = isLower == true ? 1 : 2;
            distance = FLOOR_DISTANCE_WORLD;
        }
        const bool isRight = record.SampleIndex == sampleIndex && record.JitterX == jitterX &&
                             record.JitterY == jitterY && record.TriangleTag == triangleTag &&
                             (triangleTag == 0 || math::Abs(record.DistanceWorld - distance) <= DISTANCE_TOLERANCE);
        wrongCount += isRight == true ? 0 : 1;
    }
    return wrongCount;
}
} // namespace

TEST_CASE("CPU ray passes carry hit records between passes and accumulate samples", "[render-graph-cpu][multi-pass]")
{
    const PackagePass primaryKernel("compute_ray_tracing/primary");
    const PackagePass shadeKernel("compute_ray_tracing/shade");
    // Both passes share one linked kernel library, whose callbacks the program index selects.
    CHECK(primaryKernel.Program != shadeKernel.Program);
    const ShadowScene source;
    const math::Vector3 lit = source.ComputeLitRadiance();
    REQUIRE(lit.X > 0);
    constexpr uint32 SAMPLE_COUNT = 4;
    Array<math::Vector4> reference;
    for (const uint32 workerCount : WORKER_COUNTS)
    {
        CAPTURE(workerCount);
        Harness harness(workerCount);
        renderer::CpuRayScene scene;
        REQUIRE(scene.Prepare(source.Description, SCENE_BYTES) == rhi::RasterStatus::Ready);
        REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
        renderer::CpuRayPass primary;
        renderer::CpuRayPass shade;
        renderer::CpuRayPassDescription shadeDescription = shadeKernel.Describe(source.Camera);
        shadeDescription.AccumulationSamples = SAMPLE_COUNT;
        REQUIRE(primary.Initialize(harness.Store,
                                   scene,
                                   primaryKernel.Library.Kernel,
                                   primaryKernel.Describe(source.Camera)) == CpuGraphStatus::Success);
        REQUIRE(shade.Initialize(harness.Store, scene, shadeKernel.Library.Kernel, shadeDescription) ==
                CpuGraphStatus::Success);
        GraphBuffer hits(harness.Store, PIXEL_COUNT * HIT_RECORD_BYTES);
        // One dispatch past the limit leaves the converged history unchanged.
        for (uint32 frame = 0; frame <= SAMPLE_COUNT; ++frame)
        {
            StaticArray<CpuPass, 2> passes{};
            const renderer::CpuRayBinding written = hits.Update();
            REQUIRE(primary.Encode({&written, 1}, passes[0]) == CpuGraphStatus::Success);
            const renderer::CpuRayBinding shaded = hits.Update();
            REQUIRE(shade.Encode({&shaded, 1}, passes[1]) == CpuGraphStatus::Success);
            StaticArray<renderer::CpuRayPass*, 2> rayPasses{{&primary, &shade}};
            REQUIRE(Run(harness, {rayPasses.GetData(), 2}, {passes.GetData(), 2}, &hits) == CpuGraphStatus::Success);
            CAPTURE(frame);
            CHECK(CountWrongRecords(ReadAll<HitRecord>(harness.Store, hits.Get(), PIXEL_COUNT), frame) == 0);
        }
        CHECK(CountFailures(primary) == 0);
        CHECK(CountFailures(shade) == 0);
        Array<math::Vector4> accumulation = ReadAccumulation(harness, shade);
        constexpr float32 RADIANCE_TOLERANCE = 1e-5F;
        usize wrongCount = 0;
        for (uint32 y = 0; y < HEIGHT; ++y)
        {
            for (uint32 x = 0; x < WIDTH; ++x)
            {
                const math::Vector4& sum =
                    accumulation[(usize{y} * WIDTH + x) * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
                // Blocker top, open floor, shadowed floor and miss, each a quarter of the row.
                const math::Vector3 expected = x < WIDTH / 2 ? lit : math::Vector3{};
                const bool isRight = std::bit_cast<uint32>(sum.W) == SAMPLE_COUNT &&
                                     math::Abs(sum.X / SAMPLE_COUNT - expected.X) <= RADIANCE_TOLERANCE &&
                                     math::Abs(sum.Y / SAMPLE_COUNT - expected.Y) <= RADIANCE_TOLERANCE &&
                                     math::Abs(sum.Z / SAMPLE_COUNT - expected.Z) <= RADIANCE_TOLERANCE;
                wrongCount += isRight == true ? 0 : 1;
            }
        }
        CHECK(wrongCount == 0);
        if (workerCount == 0)
        {
            reference = Move(accumulation);
        }
        else
        {
            CHECK(AreBytesEqual(accumulation, reference) == true);
        }
    }
}

TEST_CASE("The CPU miss callback reads the frozen environment", "[render-graph-cpu][multi-pass]")
{
    const PackagePass primaryKernel("compute_ray_tracing/primary");
    const PackagePass shadeKernel("compute_ray_tracing/shade");
    ShadowScene source;
    source.Description.Inputs.Environment = {ENVIRONMENT_RADIANCE, ENVIRONMENT_RADIANCE * 2, 1};
    Harness harness(1);
    renderer::CpuRayScene scene;
    REQUIRE(scene.Prepare(source.Description, SCENE_BYTES) == rhi::RasterStatus::Ready);
    REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
    renderer::CpuRayPass primary;
    renderer::CpuRayPass shade;
    REQUIRE(
        primary.Initialize(harness.Store, scene, primaryKernel.Library.Kernel, primaryKernel.Describe(source.Camera)) ==
        CpuGraphStatus::Success);
    REQUIRE(shade.Initialize(harness.Store, scene, shadeKernel.Library.Kernel, shadeKernel.Describe(source.Camera)) ==
            CpuGraphStatus::Success);
    GraphBuffer hits(harness.Store, PIXEL_COUNT * HIT_RECORD_BYTES);
    StaticArray<CpuPass, 2> passes{};
    const renderer::CpuRayBinding written = hits.Update();
    REQUIRE(primary.Encode({&written, 1}, passes[0]) == CpuGraphStatus::Success);
    const renderer::CpuRayBinding shaded = hits.Update();
    REQUIRE(shade.Encode({&shaded, 1}, passes[1]) == CpuGraphStatus::Success);
    StaticArray<renderer::CpuRayPass*, 2> rayPasses{{&primary, &shade}};
    REQUIRE(Run(harness, {rayPasses.GetData(), 2}, {passes.GetData(), 2}, &hits) == CpuGraphStatus::Success);
    const Array<math::Vector4> accumulation = ReadAccumulation(harness, shade);
    constexpr uint32 MISS_COLUMN = WIDTH / 4 * 3;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = MISS_COLUMN; x < WIDTH; ++x)
        {
            const math::Vector4& sample =
                accumulation[(usize{y} * WIDTH + x) * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
            REQUIRE(sample.X == ENVIRONMENT_RADIANCE);
            REQUIRE(sample.Y == ENVIRONMENT_RADIANCE * 2);
            REQUIRE(sample.Z == 1);
        }
    }
}

TEST_CASE("CPU SampleLight draws the environment by the CPU distribution", "[render-graph-cpu][environment-sampling]")
{
    const testing::SampledEnvironment kind = GENERATE(testing::SampledEnvironment::Map,
                                                      testing::SampledEnvironment::BlackMap,
                                                      testing::SampledEnvironment::Constant);
    CAPTURE(static_cast<uint32>(kind));
    const PackagePass casesKernel("environment_sampling/cases");
    REQUIRE(casesKernel.WorkItemCount == ENVIRONMENT_SAMPLING_CASE_COUNT);
    const testing::EnvironmentSamplingScene source(kind);
    renderer::RenderGraphSceneDescription description;
    description.Meshes = {source.Meshes.GetData(), source.Meshes.GetSize()};
    description.Items = {source.Items.GetData(), source.Items.GetSize()};
    description.Inputs = source.Inputs;
    description.HasMaterialInterface = true;
    description.SourceGeneration = 1;
    Harness harness(1);
    renderer::CpuRayScene scene;
    REQUIRE(scene.Prepare(description, SCENE_BYTES) == rhi::RasterStatus::Ready);
    REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
    renderer::CpuRayPass cases;
    REQUIRE(cases.Initialize(harness.Store, scene, casesKernel.Library.Kernel, casesKernel.Describe()) ==
            CpuGraphStatus::Success);
    GraphBuffer records(harness.Store, ENVIRONMENT_SAMPLING_CASE_COUNT * sizeof(testing::EnvironmentSamplingRecord));
    CpuPass pass;
    const renderer::CpuRayBinding written = records.Update();
    REQUIRE(cases.Encode({&written, 1}, pass) == CpuGraphStatus::Success);
    renderer::CpuRayPass* rayPass = &cases;
    REQUIRE(Run(harness, {&rayPass, 1}, {&pass, 1}, &records) == CpuGraphStatus::Success);
    CHECK(CountFailures(cases) == 0);
    testing::CheckEnvironmentSamplingRecords(
        ReadAll<testing::EnvironmentSamplingRecord>(harness.Store, records.Get(), ENVIRONMENT_SAMPLING_CASE_COUNT),
        source);
}

TEST_CASE("CPU ray passes report failed pixels and recover from failed plans", "[render-graph-cpu][failure]")
{
    const PackagePass shadeKernel("compute_ray_tracing/shade");
    const ShadowScene source;
    Harness harness(1);
    renderer::CpuRayScene scene;
    REQUIRE(scene.Prepare(source.Description, SCENE_BYTES) == rhi::RasterStatus::Ready);
    REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
    renderer::CpuRayPass shade;
    REQUIRE(shade.Initialize(harness.Store, scene, shadeKernel.Library.Kernel, shadeKernel.Describe(source.Camera)) ==
            CpuGraphStatus::Success);
    renderer::RenderGraphRayFailures failures;
    CHECK(shade.ReadFailures(failures) == CpuGraphStatus::NotInitialized);
    CHECK(shade.GetColors().Version == CPU_NO_VERSION);
    renderer::CpuRayPass* rayPass = &shade;

    SECTION("hit records of another sample")
    {
        // Zeroed records are valid misses of sample 0. Without a primary pass, sample 1 finds them stale, so every
        // pixel reports why instead of showing the environment.
        GraphBuffer hits(harness.Store, PIXEL_COUNT * HIT_RECORD_BYTES);
        for (const usize failedCount : {usize{0}, PIXEL_COUNT})
        {
            CAPTURE(failedCount);
            const renderer::CpuRayBinding binding = hits.Update();
            CpuPass pass;
            REQUIRE(shade.Encode({&binding, 1}, pass) == CpuGraphStatus::Success);
            REQUIRE(Run(harness, {&rayPass, 1}, {&pass, 1}, &hits) == CpuGraphStatus::Success);
            REQUIRE(shade.ReadFailures(failures) == CpuGraphStatus::Success);
            CHECK(failures.TotalPixels == failedCount);
        }
        CHECK(failures.MainReason == LUDUS_SCENE_FAILURE_STORED_RECORD);
        CHECK(failures.Pixels[LUDUS_SCENE_FAILURE_STORED_RECORD] == PIXEL_COUNT);
        const Array<math::Vector4> colors = ReadAll<math::Vector4>(harness.Store, shade.GetColors(), PIXEL_COUNT);
        CHECK(colors[0].X == 1);
        CHECK(colors[0].Y == 0);
        CHECK(colors[0].Z == 1);
    }
    SECTION("a hit buffer smaller than the image")
    {
        // The shader checks the unbound buffer's placeholder and reports the reason for each pixel.
        CpuPass pass;
        REQUIRE(shade.Encode({}, pass) == CpuGraphStatus::Success);
        REQUIRE(Run(harness, {&rayPass, 1}, {&pass, 1}) == CpuGraphStatus::Success);
        REQUIRE(shade.ReadFailures(failures) == CpuGraphStatus::Success);
        CHECK(failures.TotalPixels == PIXEL_COUNT);
        CHECK(failures.MainReason == LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
    }
    SECTION("an access outside a graph buffer")
    {
        // The case kernel stores every record without its buffer: the plan fails and publishes nothing.
        const PackagePass casesKernel("scene_query_bvh/cases");
        renderer::CpuRayPass cases;
        REQUIRE(cases.Initialize(harness.Store, scene, casesKernel.Library.Kernel, casesKernel.Describe()) ==
                CpuGraphStatus::Success);
        renderer::CpuRayPass* casesPass = &cases;
        CpuPass pass;
        REQUIRE(cases.Encode({}, pass) == CpuGraphStatus::Success);
        CHECK(Run(harness, {&casesPass, 1}, {&pass, 1}) == CpuGraphStatus::AccessViolation);
        CHECK(cases.Commit() == CpuGraphStatus::InvalidVersion);
        CHECK(cases.ReadFailures(failures) == CpuGraphStatus::NotInitialized);
        // The same pass runs from its unchanged history once the buffer is bound.
        GraphBuffer records(harness.Store, SCENE_QUERY_CASE_COUNT * sizeof(testing::CaseRecord));
        const renderer::CpuRayBinding binding = records.Update();
        REQUIRE(cases.Encode({&binding, 1}, pass) == CpuGraphStatus::Success);
        REQUIRE(Run(harness, {&casesPass, 1}, {&pass, 1}, &records) == CpuGraphStatus::Success);
        CHECK(cases.ReadFailures(failures) == CpuGraphStatus::Success);
    }
    SECTION("rejected bindings")
    {
        CpuPass pass;
        for (const char* name : {"missingBuffer", "colors", "sceneWords", "Parameters"})
        {
            CAPTURE(name);
            const renderer::CpuRayBinding binding{ .NameOrNull = name };
            CHECK(shade.Encode({&binding, 1}, pass) == CpuGraphStatus::InvalidBinding);
            CHECK(shade.GetFailedParameterOrNull() == name);
            CHECK(shade.GetOutputs().IsEmpty() == true);
        }
        const StaticArray<renderer::CpuRayBinding, 2> repeated{
            {{ .NameOrNull = GRAPH_BUFFER }, { .NameOrNull = GRAPH_BUFFER }}};
        CHECK(shade.Encode({repeated.GetData(), 2}, pass) == CpuGraphStatus::InvalidBinding);
        CHECK(pass.KernelOrNull == nullptr);
    }
}

TEST_CASE("CPU ray scenes and passes reject what the GPU path rejects", "[render-graph-cpu][failure]")
{
    const PackagePass shadeKernel("compute_ray_tracing/shade");
    const ShadowScene source;
    Harness harness(0);
    renderer::CpuRayScene scene;
    CHECK(scene.Publish(harness.Store) == CpuGraphStatus::NotInitialized);
    CHECK(scene.Prepare(source.Description, 1) == rhi::RasterStatus::CapacityExceeded);
    renderer::RenderGraphSceneDescription broken = source.Description;
    broken.SceneData = 0;
    CHECK(scene.Prepare(broken, SCENE_BYTES) == rhi::RasterStatus::InvalidDescription);
    // A rejected scene stays empty and can be prepared again.
    REQUIRE(scene.Prepare(source.Description, SCENE_BYTES) == rhi::RasterStatus::Ready);
    CHECK(scene.Prepare(source.Description, SCENE_BYTES) == rhi::RasterStatus::InvalidState);

    const CpuKernel& kernel = shadeKernel.Library.Kernel;
    const renderer::CpuRayPassDescription valid = shadeKernel.Describe(source.Camera);
    renderer::CpuRayPass pass;
    CHECK(pass.Initialize(harness.Store, scene, kernel, valid) == CpuGraphStatus::NotInitialized);
    REQUIRE(scene.Publish(harness.Store) == CpuGraphStatus::Success);
    CHECK(scene.Publish(harness.Store) == CpuGraphStatus::AlreadyInitialized);
    CHECK(pass.Initialize(harness.Store, scene, CpuKernel{}, valid) == CpuGraphStatus::NotInitialized);

    const CpuResourceStoreSnapshot before = harness.Store.GetSnapshot();
    const auto reject = [&](auto change) {
        renderer::CpuRayPassDescription description = valid;
        change(description);
        CHECK(pass.Initialize(harness.Store, scene, kernel, description) == CpuGraphStatus::InvalidArgument);
    };
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.Width = 0; });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.Width = ~uint32{0}; });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.WorkItemCount = 1; });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.Program = renderer::MAX_CPU_RAY_PROGRAMS; });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.AccumulationSamples = ~uint32{0}; });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.ToneMappingExposure = -1; });
    reject([](renderer::CpuRayPassDescription& inoutValue) {
        inoutValue.Camera.Depth = renderer::DepthConvention::ReverseZ;
    });
    reject([](renderer::CpuRayPassDescription& inoutValue) { inoutValue.Camera.WorldToClip.Columns[0] = {}; });
    CpuResourceStore other;
    REQUIRE(other.Initialize() == CpuGraphStatus::Success);
    CHECK(pass.Initialize(other, scene, kernel, valid) == CpuGraphStatus::InvalidArgument);
    // Rejected passes leave no resource behind.
    CHECK(harness.Store.GetSnapshot().LiveVersionCount == before.LiveVersionCount);
    REQUIRE(pass.Initialize(harness.Store, scene, kernel, valid) == CpuGraphStatus::Success);
    CHECK(pass.Initialize(harness.Store, scene, kernel, valid) == CpuGraphStatus::AlreadyInitialized);
}

TEST_CASE("A CPU graph publishes a single frame including Buffer records and accumulation, even across reset")
{
    using ludus::content::render_graph_format::CpuTextureFormat;
    const PackagePass primary("compute_ray_tracing/primary");
    const PackagePass shade("compute_ray_tracing/shade");
    const ShadowScene source;
    constexpr usize RECORD_BYTES = PIXEL_COUNT * HIT_RECORD_BYTES;
    const renderer::CpuGraphResource resources[] = {
        { .BufferBytes = RECORD_BYTES, .Initial = {} },
        { .Texture = {CpuTextureFormat::Rgba32Float, WIDTH, HEIGHT}, .IsExported = true, .Initial = {} },
        { .Texture = {CpuTextureFormat::Rgba32Float, WIDTH, HEIGHT}, .Initial = {} },
    };
    const renderer::CpuGraphBinding binding{GRAPH_BUFFER, 0, true};
    renderer::CpuGraphOperation operations[] = {
        {
            .Color = 2,
            .ComputeOrNull = &primary.Library.Kernel,
            .Launch = primary.Describe(source.Camera),
            .Bindings = {&binding, 1},
        },
        {
            .Color = 1,
            .ComputeOrNull = &shade.Library.Kernel,
            .Launch = shade.Describe(source.Camera),
            .Bindings = {&binding, 1},
        },
    };
    operations[1].Launch.AccumulationSamples = 4;
    renderer::CpuRenderGraph graph;
    REQUIRE(graph.Prepare(source.Description, source.Camera, resources, operations) == CpuGraphStatus::Success);
    CpuExecutionReport report;
    Array<uint8> color;
    Array<HitRecord> records;
    Array<math::Vector4> history;
    REQUIRE(color.TryResize(PIXEL_COUNT * sizeof(math::Vector4)) == true);
    REQUIRE(records.TryResize(PIXEL_COUNT) == true);
    REQUIRE(history.TryResize(PIXEL_COUNT * renderer::RENDER_GRAPH_ACCUMULATION_WORDS) == true);
    const BorrowedView<uint8> recordBytes{reinterpret_cast<uint8*>(records.GetData()), RECORD_BYTES};
    const BorrowedView<uint8> historyBytes{reinterpret_cast<uint8*>(history.GetData()),
                                           history.GetSize() * sizeof(math::Vector4)};
    const BorrowedView<uint8> colorBytes{color.GetData(), color.GetSize()};
    CHECK(graph.ReadOutput(1, colorBytes) == CpuGraphStatus::NotInitialized);
    const auto checkFrame = [&](uint32 frame) {
        CHECK(graph.GetFrameCount() == frame);
        REQUIRE(graph.ReadAccumulation(1, historyBytes) == CpuGraphStatus::Success);
        CHECK(std::bit_cast<uint32>(history[0].W) == frame);
        REQUIRE(graph.ReadOutput(0, recordBytes) == CpuGraphStatus::Success);
        CHECK(CountWrongRecords(records, frame - 1) == 0);
        REQUIRE(graph.ReadOutput(1, colorBytes) == CpuGraphStatus::Success);
        CHECK(graph.ReadOutput(2, colorBytes) == CpuGraphStatus::InvalidResource);
    };
    REQUIRE(graph.Execute({}, report) == CpuGraphStatus::Success);
    checkFrame(1);
    REQUIRE(graph.Execute({}, report) == CpuGraphStatus::Success);
    checkFrame(2);
    const CpuResourceStoreSnapshot steady = graph.GetStorage();
    const Array<uint8> previous = [&]() {
        Array<uint8> copy;
        REQUIRE(copy.TryResize(color.GetSize()) == true);
        std::memcpy(copy.GetData(), color.GetData(), color.GetSize());
        return copy;
    }();
    uint32 progress = 0;
    const renderer::CpuGraphFrame cancelled
    {
        .ShouldReset = true,
        .Progress = {[](void* context, const CpuExecutionReport& current, uint32 total) noexcept {
                         if (total == 4 && current.CompletedPassCount == *static_cast<uint32*>(context) + 1)
                         {
                             *static_cast<uint32*>(context) = current.CompletedPassCount;
                         }
                     },
                     &progress},
        .Cancellation = {[](void* context) noexcept { return *static_cast<uint32*>(context) == 4; }, &progress},
    };
    REQUIRE(graph.Execute(cancelled, report) == CpuGraphStatus::Cancelled);
    CHECK(progress == 4);
    checkFrame(2);
    CHECK(std::memcmp(previous.GetData(), color.GetData(), color.GetSize()) == 0);
    CHECK(graph.GetStorage().LiveBytes == steady.LiveBytes);
    CHECK(graph.Prepare(source.Description, source.Camera, resources, operations, { .MaxBytes = 1 }) !=
          CpuGraphStatus::Success);
    checkFrame(2);
    for (uint32 cycle = 0; cycle < 8; ++cycle)
    {
        for (uint32 frame = 1; frame <= 4; ++frame)
        {
            REQUIRE(graph.Execute({ .ShouldReset = frame == 1 }, report) == CpuGraphStatus::Success);
            checkFrame(frame);
            CHECK(graph.GetStorage().LiveVersionCount == steady.LiveVersionCount);
            CHECK(graph.GetStorage().LiveBytes == steady.LiveBytes);
            CHECK(graph.GetStorage().PeakLiveBytes == steady.PeakLiveBytes);
        }
    }

    // The primary uses the complete scene. The shade pass omits Lights, so the lit half becomes dark.
    namespace format = ludus::content::render_graph_format;
    CHECK(history[0].X > 0);
    operations[1].SceneData = format::SCENE_DATA_GEOMETRY | format::SCENE_DATA_MATERIALS;
    REQUIRE(graph.Prepare(source.Description, source.Camera, resources, operations) == CpuGraphStatus::Success);
    REQUIRE(graph.Execute({}, report) == CpuGraphStatus::Success);
    checkFrame(1);
    CHECK(history[0].X == 0);
    operations[1].SceneData = format::SCENE_DATA_LIGHTS;
    CHECK(graph.Prepare(source.Description, source.Camera, resources, operations) == CpuGraphStatus::InvalidArgument);
    checkFrame(1);
}
