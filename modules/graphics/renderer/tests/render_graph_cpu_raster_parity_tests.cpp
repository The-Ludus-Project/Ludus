// CPU and GPU images of the unchanged visibility-buffer template: identity and depth of one scene, rasterized by the
// renderer on the selected device and by the CPU render-graph executor from the same authored shader sources.
//
// Comparison contract:
//
// * Edge mask. A pixel is masked when its center lies within EDGE_MASK_PIXELS of a projected triangle edge, or of the
//   edge where the near or far plane cuts a triangle. Vulkan admits four subpixel bits, so a device may move a vertex
//   by 1/32 pixel per axis. The CPU moves it by up to 1/512. Their distance is below sqrt(2) * (1/32 + 1/512) = 0.047.
// * Outside the mask the four identity bytes are equal.
// * Inside the mask a different GPU identity names a triangle that reaches the pixel center within EDGE_MASK_PIXELS, or
//   the background where the CPU shows background within one pixel.
// * Where the identities are equal, the depth differs by at most the triangle's screen gradient times EDGE_MASK_PIXELS
//   plus DEPTH_ROUNDING.
//
// Thanks to Khronos, "Vulkan Specification", chapters "Rasterization" and "Required Limits" (subPixelPrecisionBits),
// https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html, for the fixed-point freedom that the mask covers.
#include "../src/internal/visibility_buffer.h"
#include "cpu_graph_capture.h"
#include "graph_frame_timing.h"
#include "render_graph_gpu_fixture.h"
#include "renderer_composite.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/graphics/render_graph_cpu/raster.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstring>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace cpu = ludus::graphics::render_graph_cpu;
namespace cpu_tests = ludus::graphics::render_graph_cpu::tests;
namespace format = ludus::content::render_graph_format;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;

constexpr float64 EDGE_MASK_PIXELS = 1.0 / 16;
/// Absolute depth difference that rounding in two shader compilers may cause, eight binary32 steps below one.
constexpr float64 DEPTH_ROUNDING = 1.0 / 2097152;
/// Largest share of masked pixels for which the comparison still says something about the image.
constexpr float64 MAXIMUM_MASKED_SHARE = 0.15;
constexpr uint32 PIXEL_COUNT = WIDTH * HEIGHT;
constexpr uint32 CORNER_COUNT = 3;
constexpr float32 NEAR_PLANE = 1;
constexpr float32 FAR_PLANE = 12;
constexpr math::Vector3 CAMERA_POSITION_WORLD{0, 1.5F, 5};
constexpr PackageLocation VISIBILITY_PACKAGE{LUDUS_CPU_PARITY_VISIBILITY_DIRECTORY, "cpu_parity_visibility.lurgrt"};

struct GridExtent final
{
    uint32 Columns = 0;
    uint32 Rows = 0;
};

/// Indexed triangles in mesh space.
struct TestMesh final
{
    Array<math::Vector3> Positions;
    Array<uint32> Indices;

    void AddVertex(const math::Vector3& position)
    {
        REQUIRE(Positions.TryAdd(position) == true);
    }
    void AddTriangle(uint32 a, uint32 b, uint32 c)
    {
        for (const uint32 index : {a, b, c})
        {
            REQUIRE(Indices.TryAdd(index) == true);
        }
    }
    /// Add the cells of a vertex grid that was added row by row from firstVertex.
    void AddGrid(uint32 firstVertex, const GridExtent& extent)
    {
        for (uint32 row = 0; row + 1 < extent.Rows; ++row)
        {
            for (uint32 column = 0; column + 1 < extent.Columns; ++column)
            {
                const uint32 corner = firstVertex + row * extent.Columns + column;
                AddTriangle(corner, corner + extent.Columns, corner + 1);
                AddTriangle(corner + 1, corner + extent.Columns, corner + extent.Columns + 1);
            }
        }
    }
};

enum MeshName : uint8
{
    Ground,  ///< Two triangles that the far plane and, on most devices, the guard band cut.
    Terrain, ///< Bumpy grid with shared edges.
    Sphere,  ///< Closed surface with shared edges and hidden back faces.
    Card,    ///< The same rectangle twice, so equal depths meet inside one draw.
    Blade,   ///< Rectangle that crosses the near plane in view.
    MeshCount,
};

struct TestItem final
{
    MeshName Mesh;
    math::Affine3 MeshToWorld;
};

[[nodiscard]] math::Affine3 MakeTransform(const math::Vector3& translation, float32 scale, float32 angleRadians)
{
    const float32 cosine = math::Cos(angleRadians) * scale;
    const float32 sine = math::Sin(angleRadians) * scale;
    math::Affine3 transform;
    transform.Columns[0] = {cosine, 0, -sine};
    transform.Columns[1] = {0, scale, 0};
    transform.Columns[2] = {sine, 0, cosine};
    transform.Translation = translation;
    return transform;
}

/// Scene of both renderers. No surfaces intersect, so an identity changes only at a triangle edge.
struct ParityScene final
{
    TestMesh Meshes[MeshCount];
    Array<TestItem> Items;
    math::Matrix4 WorldToClip;

    ParityScene()
    {
        makeMeshes();
        const math::Affine3 card = MakeTransform({-1.1F, 0.95F, 1.4F}, 0.45F, 0.35F);
        // Two instances with one transform: equal depths also meet between draws.
        for (const TestItem& item : {TestItem{Terrain, MakeTransform({0, 0.02F, 0}, 1, 0)},
                                     TestItem{Sphere, MakeTransform({0.1F, 0.95F, 0.5F}, 0.4F, 0.3F)},
                                     TestItem{Card, card},
                                     TestItem{Card, card},
                                     TestItem{Sphere, MakeTransform({1.3F, 1.2F, -1.5F}, 0.6F, 1.1F)},
                                     TestItem{Blade, MakeTransform({1.0F, 1.6F, 4.0F}, 1, 0)},
                                     TestItem{Ground, MakeTransform({0, -0.4F, 0}, 1, 0.2F)}})
        {
            REQUIRE(Items.TryAdd(item) == true);
        }
        math::Matrix4 worldToView;
        REQUIRE(math::TryLookAt(CAMERA_POSITION_WORLD, {0, 0.6F, 0}, {0, 1, 0}, worldToView) ==
                math::MathStatus::Success);
        // Conventional depth: the near plane maps to zero and the far plane to one.
        constexpr float32 FOCAL_LENGTH = 1.6F;
        math::Matrix4 viewToClip{};
        viewToClip.Columns[0].X = FOCAL_LENGTH * HEIGHT / WIDTH;
        viewToClip.Columns[1].Y = FOCAL_LENGTH;
        viewToClip.Columns[2].Z = -FAR_PLANE / (FAR_PLANE - NEAR_PLANE);
        viewToClip.Columns[2].W = -1;
        viewToClip.Columns[3].Z = -FAR_PLANE * NEAR_PLANE / (FAR_PLANE - NEAR_PLANE);
        viewToClip.Columns[3].W = 0;
        WorldToClip = viewToClip * worldToView;
    }

    [[nodiscard]] math::Matrix4 GetMeshToClip(usize item) const
    {
        const math::Affine3& transform = Items[item].MeshToWorld;
        math::Matrix4 meshToWorld;
        for (uint32 column = 0; column < 3; ++column)
        {
            const math::Vector3& axis = transform.Columns[column];
            meshToWorld.Columns[column] = {axis.X, axis.Y, axis.Z, 0};
        }
        meshToWorld.Columns[3] = {transform.Translation.X, transform.Translation.Y, transform.Translation.Z, 1};
        return WorldToClip * meshToWorld;
    }

private:
    void makeMeshes()
    {
        constexpr float32 GROUND_EXTENT = 2000;
        TestMesh& ground = Meshes[Ground];
        for (const math::Vector2& corner : {math::Vector2{-1, -1}, {1, -1}, {-1, 1}, {1, 1}})
        {
            ground.AddVertex({corner.X * GROUND_EXTENT, 0, corner.Y * GROUND_EXTENT});
        }
        ground.AddGrid(0, {2, 2});

        constexpr uint32 TERRAIN_COLUMNS = 14;
        constexpr uint32 TERRAIN_ROWS = 12;
        for (uint32 row = 0; row < TERRAIN_ROWS; ++row)
        {
            for (uint32 column = 0; column < TERRAIN_COLUMNS; ++column)
            {
                const float32 x = static_cast<float32>(column) * 0.45F - 2.9F;
                const float32 z = static_cast<float32>(row) * 0.55F - 2.7F;
                Meshes[Terrain].AddVertex({x, 0.16F * math::Sin(x * 2.3F) * math::Cos(z * 1.7F), z});
            }
        }
        Meshes[Terrain].AddGrid(0, {TERRAIN_COLUMNS, TERRAIN_ROWS});

        constexpr uint32 MERIDIANS = 10;
        constexpr uint32 PARALLELS = 7;
        for (uint32 row = 0; row < PARALLELS; ++row)
        {
            for (uint32 column = 0; column <= MERIDIANS; ++column)
            {
                // The last column repeats the first one bit for bit, and each pole is one point.
                const float32 longitude = 6.2831853F * static_cast<float32>(column % MERIDIANS) / MERIDIANS;
                const float32 latitude = 3.1415927F * static_cast<float32>(row) / (PARALLELS - 1);
                const bool isPole = row == 0 || row == PARALLELS - 1;
                const float32 radius = isPole == true ? 0.0F : math::Sin(latitude);
                Meshes[Sphere].AddVertex(
                    {radius * math::Cos(longitude), math::Cos(latitude), radius * math::Sin(longitude)});
            }
        }
        Meshes[Sphere].AddGrid(0, {MERIDIANS + 1, PARALLELS});

        TestMesh& card = Meshes[Card];
        for (const math::Vector3& corner : {math::Vector3{-1, 1, 0.3F}, {1, 1, 0.1F}, {-1, -1, -0.2F}, {1, -1, -0.4F}})
        {
            card.AddVertex(corner);
        }
        card.AddGrid(0, {2, 2});
        card.AddGrid(0, {2, 2});

        TestMesh& blade = Meshes[Blade];
        for (const math::Vector3& corner :
             {math::Vector3{-0.75F, 0.1F, 1.2F}, {-0.35F, 0.1F, 1.2F}, {0.1F, -0.1F, -1.4F}, {0.5F, 0.05F, -1.4F}})
        {
            blade.AddVertex(corner);
        }
        blade.AddGrid(0, {2, 2});
    }
};

/// Identity bytes and depth of every pixel.
struct RasterImage final
{
    Array<uint8> Identities;
    Array<float32> Depths;

    [[nodiscard]] uint32 GetIdentity(usize pixel) const
    {
        uint32 word = 0;
        std::memcpy(&word, &Identities[pixel * TEXEL_BYTES], sizeof(word));
        return word;
    }
};

/// Changes to the CPU state that must make the comparison fail.
struct RasterChange final
{
    cpu::CpuDepthCompare DepthCompare = cpu::CpuDepthCompare::Less;
    float32 ShiftPixels = 0;
};

/// Instance stream element, in the attribute layout that RenderOnCpu declares.
struct CpuInstance final
{
    math::Vector4 Rows[4];
    math::Vector4 Color;
    float32 DrawInstance[2];
};

[[nodiscard]] RasterImage
RenderOnCpu(const ParityScene& scene, threading::JobSystem* jobSystemOrNull, const RasterChange& change = {})
{
    const cpu_tests::LoadedKernel vertex({"visibility/Geometry", "EvaluateStage"});
    const cpu_tests::LoadedKernel fragment({"visibility/Color", "EvaluateStage"});
    cpu::CpuResourceStore store;
    cpu::CpuGraphExecutor executor;
    REQUIRE(store.Initialize({ .MaxRetainedBytes = 0 }) == cpu::CpuGraphStatus::Success);
    REQUIRE(executor.Initialize() == cpu::CpuGraphStatus::Success);
    Array<CpuInstance> instances;
    for (usize item = 0; item < scene.Items.GetSize(); ++item)
    {
        CpuInstance instance{};
        const math::Matrix4 rows = math::Transpose(scene.GetMeshToClip(item));
        for (uint32 row = 0; row < 4; ++row)
        {
            instance.Rows[row] = rows.Columns[row];
        }
        instance.Rows[0] = instance.Rows[0] + instance.Rows[3] * (2 * change.ShiftPixels / WIDTH);
        instance.Color = {1, 1, 1, 1};
        instance.DrawInstance[0] = static_cast<float32>(item);
        instance.DrawInstance[1] = static_cast<float32>(item);
        REQUIRE(instances.TryAdd(instance) == true);
    }
    const cpu::CpuResourceVersion instanceBuffer = cpu_tests::WriteBuffer(store, instances);
    // The renderer's own expansion supplies each corner with its primitive index.
    cpu::CpuResourceVersion vertexBuffers[MeshCount];
    cpu::CpuResourceVersion indexBuffers[MeshCount];
    for (uint32 mesh = 0; mesh < MeshCount; ++mesh)
    {
        const TestMesh& source = scene.Meshes[mesh];
        Array<renderer::internal::VisibilityVertex> vertices;
        Array<uint32> indices;
        REQUIRE(renderer::internal::ExpandVisibilityGeometry({source.Positions.GetData(), source.Positions.GetSize()},
                                                             {source.Indices.GetData(), source.Indices.GetSize()},
                                                             cpu::DEFAULT_CPU_RETAINED_BYTES,
                                                             vertices,
                                                             indices) == rhi::RasterStatus::Ready);
        vertexBuffers[mesh] = cpu_tests::WriteBuffer(store, vertices);
        indexBuffers[mesh] = cpu_tests::WriteBuffer(store, indices);
    }
    constexpr uint32 ROW_BYTES = sizeof(math::Vector4);
    const cpu::CpuVertexAttribute attributes[] = {
        { .Location = 0, .Stream = 0, .ByteOffset = 0, .ComponentCount = 3 },
        { .Location = 1, .Stream = 1, .ByteOffset = 0, .ComponentCount = 4 },
        { .Location = 2, .Stream = 1, .ByteOffset = ROW_BYTES, .ComponentCount = 4 },
        { .Location = 3, .Stream = 1, .ByteOffset = 2 * ROW_BYTES, .ComponentCount = 4 },
        { .Location = 4, .Stream = 1, .ByteOffset = 3 * ROW_BYTES, .ComponentCount = 4 },
        { .Location = 5, .Stream = 1, .ByteOffset = 4 * ROW_BYTES, .ComponentCount = 4 },
        { .Location = 6, .Stream = 0, .ByteOffset = sizeof(math::Vector3), .ComponentCount = 2 },
        { .Location = 7, .Stream = 1, .ByteOffset = 5 * ROW_BYTES, .ComponentCount = 2 }};
    Array<StaticArray<cpu::CpuVertexStream, 2>> streams;
    REQUIRE(streams.TryResize(scene.Items.GetSize()) == true);
    Array<cpu::CpuRasterDraw> draws;
    for (uint32 item = 0; item < scene.Items.GetSize(); ++item)
    {
        const uint32 mesh = scene.Items[item].Mesh;
        streams[item][0] =
        {
            .Resource = vertexBuffers[mesh].Resource,
            .ReadVersion = 1,
            .Stride = sizeof(renderer::internal::VisibilityVertex),
        };
        streams[item][1] =
        {
            .Resource = instanceBuffer.Resource,
            .ReadVersion = 1,
            .Stride = sizeof(CpuInstance),
            .IsPerInstance = true,
        };
        REQUIRE(draws.TryAdd(
        {
            .VertexOrNull = &vertex.Kernel,
            .FragmentOrNull = &fragment.Kernel,
            .Streams = {streams[item].GetData(), 2},
            .Attributes = attributes,
            .Indices = { .Resource = indexBuffers[mesh].Resource, .ReadVersion = 1 },
            .VertexCount = static_cast<uint32>(scene.Meshes[mesh].Indices.GetSize()),
            .FirstInstance = item,
            .State = { .DepthCompare = change.DepthCompare },
        }) == true);
    }
    cpu::CpuColorAttachment color;
    cpu::CpuRasterPass raster;
    REQUIRE(store.CreateTexture({ .Width = WIDTH, .Height = HEIGHT }, color.Resource) == cpu::CpuGraphStatus::Success);
    REQUIRE(store.CreateTexture({ .Format = format::CpuTextureFormat::Depth32Float, .Width = WIDTH, .Height = HEIGHT },
                                raster.Depth.Resource) == cpu::CpuGraphStatus::Success);
    color.WriteVersion = 1;
    raster.ColorOrNull = &color;
    raster.Depth.WriteVersion = 1;
    raster.Viewport = { .Width = WIDTH, .Height = HEIGHT };
    raster.Draws = {draws.GetData(), draws.GetSize()};
    cpu::CpuPass pass;
    pass.RasterOrNull = &raster;
    const cpu::CpuResourceVersion exports[] = {{color.Resource, 1}, {raster.Depth.Resource, 1}};
    cpu::CpuExecutionReport report;
    REQUIRE(executor.Execute(store,
                             { .Passes = {&pass, 1}, .Exports = exports, .JobSystemOrNull = jobSystemOrNull },
                             report) == cpu::CpuGraphStatus::Success);
    CHECK(report.NonFinitePrimitiveCount == 0);
    return
    {
        .Identities = cpu_tests::ReadVersion<uint8>(store, exports[0], PIXEL_BYTES),
        .Depths = cpu_tests::ReadVersion<float32>(store, exports[1], PIXEL_COUNT),
    };
}

void WaitForGraph(renderer::RenderGraph& inoutGraph, rhi::RasterStatus status)
{
    constexpr uint32 POLL_ATTEMPTS = 60000;
    for (uint32 attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = inoutGraph.Poll();
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

/// Copy an RGBA8 export without a conversion.
[[nodiscard]] Array<uint8> ReadIdentities(rhi::DeviceHandle device, rhi::TextureHandle texture)
{
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(PIXEL_BYTES) == true);
    rhi::ReadbackTicket ticket;
    rhi::RasterStatus status =
        rhi::RequestTextureReadback(device, texture, {0, 0, 0, WIDTH, HEIGHT}, usize{WIDTH} * TEXEL_BYTES, ticket);
    constexpr uint32 POLL_ATTEMPTS = 60000;
    for (uint32 attempt = 0; attempt < POLL_ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
    {
        threading::SleepFor(time::Milliseconds(1));
        status = rhi::GetStatus(device, ticket);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CopyReadback(device, ticket, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(device, ticket) == rhi::RasterStatus::Ready);
    return pixels;
}

/// The scene and camera as the renderer's scene interface takes them. Borrows the scene and itself.
struct SubmittedScene final
{
    StaticArray<renderer::RenderGraphMesh, MeshCount> Meshes{};
    Array<renderer::RenderGraphItem> Items;
    renderer::ViewDescription Camera;
    renderer::SceneShaderMaterial Material;
    uint32 MaterialIndex = 0;

    explicit SubmittedScene(const ParityScene& scene)
    {
        for (uint32 mesh = 0; mesh < MeshCount; ++mesh)
        {
            const TestMesh& source = scene.Meshes[mesh];
            Meshes[mesh].Geometry = {source.Positions.GetData(),
                                     source.Positions.GetSize(),
                                     source.Indices.GetData(),
                                     source.Indices.GetSize()};
            Meshes[mesh].MaterialBindings = {&MaterialIndex, 1};
        }
        REQUIRE(Items.TryResize(scene.Items.GetSize()) == true);
        for (usize item = 0; item < Items.GetSize(); ++item)
        {
            Items[item].MeshIndex = scene.Items[item].Mesh;
            Items[item].SourceId = item + 1;
            Items[item].MeshToWorld = scene.Items[item].MeshToWorld;
        }
        Camera.WorldToClip = scene.WorldToClip;
        Camera.CameraPosition = CAMERA_POSITION_WORLD;
        // Keep the authored draw order, which decides equal depths, instead of the front-to-back order.
        Camera.Reference = true;
    }
    SubmittedScene(const SubmittedScene&) = delete;
    SubmittedScene& operator=(const SubmittedScene&) = delete;

    [[nodiscard]] renderer::SceneShaderInputs MakeInputs() const
    {
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {&Material, 1};
        return inputs;
    }

    [[nodiscard]] renderer::RenderGraphSceneDescription Describe() const
    {
        renderer::RenderGraphSceneDescription description;
        description.Meshes = {Meshes.GetData(), Meshes.GetSize()};
        description.Items = {Items.GetData(), Items.GetSize()};
        description.Inputs = MakeInputs();
        description.HasMaterialInterface = true;
        description.SourceGeneration = 1;
        return description;
    }
};

/// Prepare a cooked template and publish the scene to it. Returns the package, which outlives the plan's use.
[[nodiscard]] core::UniquePtr<renderer::RenderGraphPackage>
PrepareOnGpu(GraphGpuFixture& inoutFixture, const PackageLocation& location, const SubmittedScene& scene, uint32 scale)
{
    core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    renderer::RenderGraph& graph = inoutFixture.Graph;
    WaitForGraph(graph,
                 graph.Initialize(inoutFixture.Device,
                                  package->GetPlan(),
                                  package->GetPrograms(shaders::renderer_composite::Vertex(),
                                                       shaders::renderer_composite::Fragment()),
                                  nullptr,
                                  WIDTH * scale,
                                  HEIGHT * scale));
    const renderer::SceneShaderInputs inputs = scene.MakeInputs();
    renderer::RenderGraphReport report;
    WaitForGraph(graph,
                 graph.Update({scene.Meshes.GetData(), scene.Meshes.GetSize()},
                              {scene.Items.GetData(), scene.Items.GetSize()},
                              {&scene.Camera, 1},
                              1,
                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                              report,
                              &inputs,
                              1));
    return package;
}

/// Render the prepared graph once and read the identity and depth that its first pass wrote.
[[nodiscard]] RasterImage RenderOnGpu(GraphGpuFixture& inoutFixture, const renderer::RenderGraphPlan& plan)
{
    const renderer::RenderGraph& graph = inoutFixture.Graph;
    inoutFixture.Render();
    RasterImage image;
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    REQUIRE(graph.GetExport(plan.Passes[0].Color, texture, aspect) == rhi::RasterStatus::Ready);
    image.Identities = ReadIdentities(inoutFixture.Device, texture);
    REQUIRE(graph.GetExport(plan.Passes[0].Depth, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Depth);
    DepthDisplay depthBits(inoutFixture.Device, shaders::rg2_depth_bits::Vertex(), shaders::rg2_depth_bits::Fragment());
    StaticArray<uint8, PIXEL_BYTES> bits{};
    depthBits.Show(inoutFixture.Surface, texture, bits);
    REQUIRE(image.Depths.TryResize(PIXEL_COUNT) == true);
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        image.Depths[pixel] = ReadDepthBits(bits, pixel % WIDTH, pixel / WIDTH);
    }
    return image;
}

/// Screen position in pixels and depth of a projected point.
struct ScreenPoint final
{
    float64 X = 0;
    float64 Y = 0;
    float64 Depth = 0;
};

struct ClipPoint final
{
    float64 X = 0;
    float64 Y = 0;
    float64 Z = 0;
    float64 W = 0;
};

/// A triangle between the near and far plane, evaluated in binary64 apart from the rasterizer under test.
struct ScreenPolygon final
{
    ScreenPoint Points[5];
    uint32 PointCount = 0;
};

[[nodiscard]] ScreenPolygon ProjectTriangle(const ClipPoint (&corners)[CORNER_COUNT])
{
    ClipPoint points[5] = {corners[0], corners[1], corners[2]};
    uint32 count = CORNER_COUNT;
    for (const bool isFar : {false, true})
    {
        ClipPoint clipped[5];
        uint32 clippedCount = 0;
        for (uint32 index = 0; index < count; ++index)
        {
            const ClipPoint& a = points[index];
            const ClipPoint& b = points[(index + 1) % count];
            const float64 aDistance = isFar == true ? a.W - a.Z : a.Z;
            const float64 bDistance = isFar == true ? b.W - b.Z : b.Z;
            if (aDistance >= 0)
            {
                clipped[clippedCount++] = a;
            }
            if ((aDistance >= 0) != (bDistance >= 0))
            {
                const float64 t = aDistance / (aDistance - bDistance);
                clipped[clippedCount++] = {a.X + t * (b.X - a.X),
                                           a.Y + t * (b.Y - a.Y),
                                           a.Z + t * (b.Z - a.Z),
                                           a.W + t * (b.W - a.W)};
            }
        }
        std::memcpy(points, clipped, sizeof(points));
        count = clippedCount;
    }
    ScreenPolygon polygon;
    polygon.PointCount = count;
    for (uint32 index = 0; index < count; ++index)
    {
        const ClipPoint& point = points[index];
        polygon.Points[index] = {(point.X / point.W * 0.5 + 0.5) * WIDTH,
                                 (0.5 - point.Y / point.W * 0.5) * HEIGHT,
                                 point.Z / point.W};
    }
    return polygon;
}

[[nodiscard]] float64 GetSegmentDistance(const ScreenPoint& a, const ScreenPoint& b, float64 x, float64 y)
{
    const float64 edgeX = b.X - a.X;
    const float64 edgeY = b.Y - a.Y;
    const float64 squaredLength = edgeX * edgeX + edgeY * edgeY;
    const float64 projection =
        squaredLength > 0 ? math::Clamp(((x - a.X) * edgeX + (y - a.Y) * edgeY) / squaredLength, 0.0, 1.0) : 0;
    const float64 deltaX = a.X + projection * edgeX - x;
    const float64 deltaY = a.Y + projection * edgeY - y;
    return math::Sqrt(deltaX * deltaX + deltaY * deltaY);
}

/// Length of the screen gradient of a polygon's depth, in depth per pixel.
[[nodiscard]] float64 GetDepthGradient(const ScreenPolygon& polygon)
{
    // The largest fan triangle defines the plane most accurately.
    float64 largestArea = 0;
    float64 gradient = 0;
    for (uint32 index = 2; index < polygon.PointCount; ++index)
    {
        const ScreenPoint& a = polygon.Points[0];
        const ScreenPoint& b = polygon.Points[index - 1];
        const ScreenPoint& c = polygon.Points[index];
        const float64 area = (b.X - a.X) * (c.Y - a.Y) - (b.Y - a.Y) * (c.X - a.X);
        if (math::Abs(area) > largestArea)
        {
            const float64 depthX = ((b.Depth - a.Depth) * (c.Y - a.Y) - (c.Depth - a.Depth) * (b.Y - a.Y)) / area;
            const float64 depthY = ((c.Depth - a.Depth) * (b.X - a.X) - (b.Depth - a.Depth) * (c.X - a.X)) / area;
            largestArea = math::Abs(area);
            gradient = math::Sqrt(depthX * depthX + depthY * depthY);
        }
    }
    return gradient;
}

/// One projected triangle and the visibility record that names it.
struct ProjectedTriangle final
{
    ScreenPolygon Polygon;
    uint32 Identity = 0;
    float64 DepthGradient = 0;
};

[[nodiscard]] Array<ProjectedTriangle> ProjectScene(const ParityScene& scene)
{
    Array<ProjectedTriangle> triangles;
    for (usize item = 0; item < scene.Items.GetSize(); ++item)
    {
        const TestMesh& mesh = scene.Meshes[scene.Items[item].Mesh];
        const math::Matrix4 meshToClip = scene.GetMeshToClip(item);
        for (usize primitive = 0; primitive < mesh.Indices.GetSize() / CORNER_COUNT; ++primitive)
        {
            ClipPoint corners[CORNER_COUNT];
            for (uint32 corner = 0; corner < CORNER_COUNT; ++corner)
            {
                const math::Vector3& position = mesh.Positions[mesh.Indices[primitive * CORNER_COUNT + corner]];
                const math::Vector4 clip = meshToClip * math::Vector4{position.X, position.Y, position.Z, 1};
                corners[corner] = {static_cast<float64>(clip.X),
                                   static_cast<float64>(clip.Y),
                                   static_cast<float64>(clip.Z),
                                   static_cast<float64>(clip.W)};
            }
            ProjectedTriangle triangle;
            triangle.Polygon = ProjectTriangle(corners);
            triangle.Identity = static_cast<uint32>(primitive) | static_cast<uint32>(item + 1) << 24U;
            triangle.DepthGradient = GetDepthGradient(triangle.Polygon);
            REQUIRE(triangles.TryAdd(triangle) == true);
        }
    }
    return triangles;
}

[[nodiscard]] float64 GetCenterX(uint32 pixel)
{
    const uint32 column = pixel % WIDTH;
    return column + 0.5;
}

[[nodiscard]] float64 GetCenterY(uint32 pixel)
{
    const uint32 row = pixel / WIDTH;
    return row + 0.5;
}

/// Return whether a pixel center lies within EDGE_MASK_PIXELS of a polygon's outline.
[[nodiscard]] bool IsNearOutline(const ScreenPolygon& polygon, uint32 pixel)
{
    bool isNear = false;
    for (uint32 index = 0; index < polygon.PointCount && isNear == false; ++index)
    {
        const ScreenPoint& next = polygon.Points[(index + 1) % polygon.PointCount];
        isNear =
            GetSegmentDistance(polygon.Points[index], next, GetCenterX(pixel), GetCenterY(pixel)) <= EDGE_MASK_PIXELS;
    }
    return isNear;
}

/// Return whether a convex polygon contains a pixel center.
[[nodiscard]] bool IsInsidePolygon(const ScreenPolygon& polygon, uint32 pixel)
{
    uint32 positiveCount = 0;
    uint32 negativeCount = 0;
    for (uint32 index = 0; index < polygon.PointCount; ++index)
    {
        const ScreenPoint& a = polygon.Points[index];
        const ScreenPoint& b = polygon.Points[(index + 1) % polygon.PointCount];
        const float64 side = (b.X - a.X) * (GetCenterY(pixel) - a.Y) - (b.Y - a.Y) * (GetCenterX(pixel) - a.X);
        positiveCount += side > 0 ? 1U : 0U;
        negativeCount += side < 0 ? 1U : 0U;
    }
    return positiveCount == 0 || negativeCount == 0;
}

/// Return whether a masked pixel may show the GPU identity that the CPU image does not show there.
[[nodiscard]] bool IsExplained(const Array<ProjectedTriangle>& triangles,
                               const RasterImage& cpuImage,
                               const RasterImage& gpuImage,
                               uint32 pixel)
{
    const uint32 identity = gpuImage.GetIdentity(pixel);
    for (const ProjectedTriangle& triangle : triangles)
    {
        if (triangle.Identity == identity)
        {
            return IsInsidePolygon(triangle.Polygon, pixel) == true || IsNearOutline(triangle.Polygon, pixel) == true;
        }
    }
    const uint32 x = pixel % WIDTH;
    const uint32 y = pixel / WIDTH;
    bool isBackgroundNear = false;
    for (uint32 row = y == 0 ? 0 : y - 1; row <= y + 1 && row < HEIGHT; ++row)
    {
        for (uint32 column = x == 0 ? 0 : x - 1; column <= x + 1 && column < WIDTH; ++column)
        {
            isBackgroundNear = isBackgroundNear == true || cpuImage.GetIdentity(usize{row} * WIDTH + column) == 0;
        }
    }
    return identity == 0 && isBackgroundNear == true;
}

struct Comparison final
{
    uint32 MaskedCount = 0;              ///< Pixels inside the edge mask.
    uint32 IdentityMismatches = 0;       ///< Different identities outside the mask.
    uint32 MaskedIdentityMismatches = 0; ///< Different identities inside the mask.
    uint32 UnexplainedMasked = 0;        ///< Different identities inside the mask that no nearby triangle explains.
    uint32 DepthMismatches = 0;          ///< Depths outside their tolerance where the identities are equal.
    float64 MaximumDepthError = 0;       ///< Largest depth difference where the identities are equal.
    /// Largest displacement of a surface in pixels that explains its depth difference beyond DEPTH_ROUNDING.
    float64 MaximumDisplacement = 0;
};

[[nodiscard]] Comparison
CompareImages(const Array<ProjectedTriangle>& triangles, const RasterImage& cpuImage, const RasterImage& gpuImage)
{
    Comparison result;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const uint32 identity = cpuImage.GetIdentity(pixel);
        bool isMasked = false;
        float64 depthGradient = 0;
        for (const ProjectedTriangle& triangle : triangles)
        {
            isMasked = isMasked == true || IsNearOutline(triangle.Polygon, pixel) == true;
            depthGradient = triangle.Identity == identity ? triangle.DepthGradient : depthGradient;
        }
        result.MaskedCount += isMasked == true ? 1U : 0U;
        if (gpuImage.GetIdentity(pixel) != identity)
        {
            const bool isExplained = isMasked == true && IsExplained(triangles, cpuImage, gpuImage, pixel) == true;
            result.IdentityMismatches += isMasked == true ? 0U : 1U;
            result.MaskedIdentityMismatches += isMasked == true ? 1U : 0U;
            result.UnexplainedMasked += isMasked == true && isExplained == false ? 1U : 0U;
            continue;
        }
        const float64 depthError =
            math::Abs(static_cast<float64>(cpuImage.Depths[pixel]) - static_cast<float64>(gpuImage.Depths[pixel]));
        result.MaximumDepthError = math::Max(result.MaximumDepthError, depthError);
        result.DepthMismatches += depthError <= depthGradient * EDGE_MASK_PIXELS + DEPTH_ROUNDING ? 0U : 1U;
        if (depthError > DEPTH_ROUNDING && depthGradient > 0)
        {
            result.MaximumDisplacement =
                math::Max(result.MaximumDisplacement, (depthError - DEPTH_ROUNDING) / depthGradient);
        }
    }
    return result;
}

/// Require the documented edge rule and tolerances of a comparison, and print what it measured.
void CheckComparison(const Comparison& comparison, rhi::DeviceHandle device)
{
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    WARN("adapter=" << information.Adapter.Name.GetData() << " pixels=" << PIXEL_COUNT << " masked="
                    << comparison.MaskedCount << " masked_identity_differences=" << comparison.MaskedIdentityMismatches
                    << " unmasked_identity_differences=" << comparison.IdentityMismatches << " depth_failures="
                    << comparison.DepthMismatches << " maximum_depth_error=" << comparison.MaximumDepthError
                    << " maximum_displacement_pixels=" << comparison.MaximumDisplacement);
    CHECK(comparison.MaskedCount <= MAXIMUM_MASKED_SHARE * PIXEL_COUNT);
    CHECK(comparison.IdentityMismatches == 0);
    CHECK(comparison.UnexplainedMasked == 0);
    CHECK(comparison.DepthMismatches == 0);
}

/// Count the pixels that show an item.
[[nodiscard]] uint32 CountItemPixels(const RasterImage& image, uint32 item)
{
    uint32 count = 0;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        count += image.GetIdentity(pixel) >> 24U == item + 1 ? 1U : 0U;
    }
    return count;
}
/// Picture and raster exports of the secondary-ray starter.
struct StarterImage final
{
    Array<uint8> Colors;
    RasterImage Raster;
};

[[nodiscard]] StarterImage ReadStarter(const CpuGraphCapture& capture)
{
    return
    {
        .Colors = capture.Read<uint8>(capture.FindResource("/color")),
        .Raster =
        {
            .Identities = capture.Read<uint8>(capture.FindResource("/visibility")),
            .Depths = capture.Read<float32>(capture.FindResource("/depth")),
        },
    };
}

/// The bytes that the starter's shader stores for a world normal: 0.5 n + 0.5, rounded to eight bits.
[[nodiscard]] uint8 EncodeNormal(float64 component)
{
    return static_cast<uint8>(std::lround((component * 0.5 + 0.5) * 255));
}

/// Largest byte difference of two RGB texels.
[[nodiscard]] uint32 GetColorDifference(const uint8* first, const uint8* second)
{
    uint32 difference = 0;
    for (usize channel = 0; channel < 3; ++channel)
    {
        const uint32 a = first[channel];
        const uint32 b = second[channel];
        difference = math::Max(difference, a > b ? a - b : b - a);
    }
    return difference;
}

/// Difference between a stored color and the flat normal of the triangle that an identity names, computed here from the
/// mesh. The sign of the normal is the scene interface's choice, so the nearer of the two counts.
[[nodiscard]] uint32 GetNormalDifference(const ParityScene& scene, uint32 identity, const uint8* color)
{
    constexpr uint32 PRIMITIVE_MASK = 0xffffff;
    const TestItem& item = scene.Items[(identity >> 24U) - 1];
    const TestMesh& mesh = scene.Meshes[item.Mesh];
    math::Vector3d corners[CORNER_COUNT];
    for (uint32 corner = 0; corner < CORNER_COUNT; ++corner)
    {
        const math::Vector3 position =
            math::TransformPoint(item.MeshToWorld,
                                 mesh.Positions[mesh.Indices[(identity & PRIMITIVE_MASK) * CORNER_COUNT + corner]]);
        corners[corner] = {static_cast<float64>(position.X),
                           static_cast<float64>(position.Y),
                           static_cast<float64>(position.Z)};
    }
    const math::Vector3d normal = math::Cross(corners[1] - corners[0], corners[2] - corners[0]);
    const float64 length = math::Sqrt(math::Dot(normal, normal));
    uint32 difference = 255;
    for (const float64 sign : {1.0, -1.0})
    {
        const float64 scale = sign / length;
        const uint8 expected[3] = {EncodeNormal(normal.X * scale),
                                   EncodeNormal(normal.Y * scale),
                                   EncodeNormal(normal.Z * scale)};
        difference = math::Min(difference, GetColorDifference(color, expected));
    }
    return difference;
}
} // namespace

TEST_CASE("The CPU raster pass matches the GPU identity and depth of the visibility template",
          "[render-graph][render-graph-cpu][gpu][visibility-buffer][cpu-parity][raster]")
{
    GraphGpuFixture fixture;
    const ParityScene scene;
    const SubmittedScene submitted(scene);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        PrepareOnGpu(fixture, VISIBILITY_PACKAGE, submitted, 1);
    REQUIRE(package->GetPlan().Passes.GetSize() == 1);
    const RasterImage gpuImage = RenderOnGpu(fixture, package->GetPlan());
    const RasterImage cpuImage = RenderOnCpu(scene, nullptr);
    const Array<ProjectedTriangle> triangles = ProjectScene(scene);
    const Comparison comparison = CompareImages(triangles, cpuImage, gpuImage);

    // The scene exercises each case that the comparison claims.
    for (const uint32 item : {0U, 1U, 2U, 4U, 5U, 6U})
    {
        CAPTURE(item);
        CHECK(CountItemPixels(cpuImage, item) > 20);
    }
    // The first of two coincident draws, and the first copy inside it, wins every equal depth.
    CHECK(CountItemPixels(cpuImage, 3) == 0);
    CHECK(CountItemPixels(gpuImage, 3) == 0);

    CheckComparison(comparison, fixture.Device);

    // Workers do not change a byte.
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 3 }) == threading::JobStatus::Ok);
    const RasterImage parallelImage = RenderOnCpu(scene, &jobs);
    CHECK(cpu_tests::AreEqual(parallelImage.Identities, cpuImage.Identities) == true);
    CHECK(cpu_tests::AreEqual(parallelImage.Depths, cpuImage.Depths) == true);

    // The bounds detect a wrong tie rule and a quarter-pixel displacement.
    const RasterImage wrongTies = RenderOnCpu(scene, nullptr, { .DepthCompare = cpu::CpuDepthCompare::LessEqual });
    CHECK(CompareImages(triangles, wrongTies, gpuImage).IdentityMismatches > 0);
    const RasterImage shifted = RenderOnCpu(scene, nullptr, { .ShiftPixels = 0.25F });
    CHECK(CompareImages(triangles, shifted, gpuImage).IdentityMismatches > 0);
}

TEST_CASE("The unchanged secondary-ray starter shows the scene's normals on the CPU",
          "[render-graph][render-graph-cpu][visibility-buffer][cpu-parity][host]")
{
    const ParityScene scene;
    const SubmittedScene submitted(scene);
    CpuGraphCapture capture("starter");
    capture.Prepare(submitted.Describe(), submitted.Camera);
    capture.Execute();
    const StarterImage image = ReadStarter(capture);
    uint32 surfacePixels = 0;
    uint32 maximumNormalDifference = 0;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const uint32 identity = image.Raster.GetIdentity(pixel);
        if (identity != 0)
        {
            ++surfacePixels;
            maximumNormalDifference =
                math::Max(maximumNormalDifference,
                          GetNormalDifference(scene, identity, &image.Colors[usize{pixel} * TEXEL_BYTES]));
        }
    }
    WARN("surface_pixels=" << surfacePixels << " maximum_normal_difference=" << maximumNormalDifference);
    CHECK(surfacePixels > PIXEL_COUNT / 2);
    CHECK(maximumNormalDifference <= 1);
    OutputDigest identities;
    identities.Add(image.Raster.Identities);
    identities.Report("starter identities");
    OutputDigest depths;
    depths.Add(image.Raster.Depths);
    depths.Report("starter depths");
    OutputDigest colors;
    colors.Add(image.Colors);
    colors.Report("starter colors");

    // One host reproduces every byte, for any number of workers and in every frame.
    threading::JobSystem jobs;
    REQUIRE(jobs.Initialize({ .WorkerCount = 3 }) == threading::JobStatus::Ok);
    capture.Execute(&jobs);
    const StarterImage parallelImage = ReadStarter(capture);
    CHECK(cpu_tests::AreEqual(parallelImage.Colors, image.Colors) == true);
    CHECK(cpu_tests::AreEqual(parallelImage.Raster.Identities, image.Raster.Identities) == true);
    CHECK(cpu_tests::AreEqual(parallelImage.Raster.Depths, image.Raster.Depths) == true);
}

// The Direct3D 12 profile cannot cook this graph: its scene compute reads no visibility buffer.
#if defined(LUDUS_CPU_PARITY_STARTER_DIRECTORY)
namespace
{
constexpr PackageLocation STARTER_PACKAGE{LUDUS_CPU_PARITY_STARTER_DIRECTORY, "cpu_parity_starter.lurgrt"};
/// The timed view has this many times the compared view's width and height.
constexpr uint32 TIMED_VIEW_SCALE = 10;
} // namespace

TEST_CASE("The unchanged secondary-ray starter matches between the CPU and the GPU",
          "[render-graph][render-graph-cpu][gpu][visibility-buffer][cpu-parity][starter]")
{
    GraphGpuFixture fixture;
    const ParityScene scene;
    const SubmittedScene submitted(scene);
    const core::UniquePtr<renderer::RenderGraphPackage> package = PrepareOnGpu(fixture, STARTER_PACKAGE, submitted, 1);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.Passes.GetSize() == 2);
    StarterImage gpuImage;
    gpuImage.Raster = RenderOnGpu(fixture, plan);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    REQUIRE(fixture.Graph.GetExport(plan.Passes[1].Color, texture, aspect) == rhi::RasterStatus::Ready);
    gpuImage.Colors = ReadIdentities(fixture.Device, texture);

    CpuGraphCapture capture("starter");
    capture.Prepare(submitted.Describe(), submitted.Camera);
    capture.Execute();
    const StarterImage cpuImage = ReadStarter(capture);

    // Raw intermediates first: the ray pass reads the identity and depth that this compares.
    CheckComparison(CompareImages(ProjectScene(scene), cpuImage.Raster, gpuImage.Raster), fixture.Device);
    uint32 maximumColorDifference = 0;
    for (uint32 pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        if (cpuImage.Raster.GetIdentity(pixel) == gpuImage.Raster.GetIdentity(pixel))
        {
            maximumColorDifference = math::Max(maximumColorDifference,
                                               GetColorDifference(&cpuImage.Colors[usize{pixel} * TEXEL_BYTES],
                                                                  &gpuImage.Colors[usize{pixel} * TEXEL_BYTES]));
        }
    }
    WARN("maximum_color_difference=" << maximumColorDifference);
    // Two shader compilers may round an eight-bit color to neighbouring values.
    CHECK(maximumColorDifference <= 1);
}

TEST_CASE("Measure the secondary-ray starter on the CPU and the GPU", "[.][cpu-timing]")
{
    GraphGpuFixture fixture({}, { .Width = WIDTH, .Height = HEIGHT }, true);
    const ParityScene scene;
    const SubmittedScene submitted(scene);
    const core::UniquePtr<renderer::RenderGraphPackage> package =
        PrepareOnGpu(fixture, STARTER_PACKAGE, submitted, TIMED_VIEW_SCALE);
    const float64 gpuMilliseconds = MeasureGpuFrames(fixture.Device, [&fixture] {
        rhi::SubmissionToken completion;
        REQUIRE(fixture.Graph.Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
        WaitForSubmission(fixture.Device, completion);
    });
    CpuGraphCapture capture("starter", { .Width = WIDTH * TIMED_VIEW_SCALE, .Height = HEIGHT * TIMED_VIEW_SCALE });
    capture.Prepare(submitted.Describe(), submitted.Camera);
    ReportFrameTimes("starter 960x640", fixture.Device, gpuMilliseconds, capture);
}
#endif
