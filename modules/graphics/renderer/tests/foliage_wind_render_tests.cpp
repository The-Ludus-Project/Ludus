#include "foliage_fixture.h"
#include "renderer_clustered_authored.h"
#include "renderer_clustered_authored_depth.h"
#include "renderer_clustered_authored_foliage_wind.h"
#include "renderer_clustered_authored_foliage_wind_depth.h"
#include "renderer_clustered_authored_foliage_wind_shadow.h"
#include "renderer_clustered_authored_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_material.h"
#include "renderer_material_foliage_wind.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdio>
#include <cstdlib>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/foliage_wind.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace rr = ludus::graphics::renderer;
namespace shaders = ludus::shaders;
using Status = rhi::RasterStatus;
using Image = Array<uint8>;

constexpr uint32 SIZE = 192;
constexpr uint32 SHADOW_SIZE = 256;
constexpr usize CHANNELS = 4;
constexpr uint64 TIMEOUT = 60 * time::NANOSECONDS_PER_SECOND;
constexpr uint32 OBJECT_CAPACITY = 32;
constexpr usize RIBBON_SEGMENTS = 10;
constexpr usize RIBBON_VERTICES = (RIBBON_SEGMENTS + 1) * 2;
constexpr usize RIBBON_INDICES = RIBBON_SEGMENTS * 6;
constexpr float32 RIBBON_HALF_WIDTH = 0.28F;
constexpr float32 GROUND_HALF_EXTENT = 1.5F;
constexpr float32 GROUND_Y_OFFSET = -0.02F;
constexpr float32 DEFAULT_LIGHT_INTENSITY = 3.0F;
constexpr float32 AMBIENT_IRRADIANCE = 0.12F;
constexpr float32 VERTICAL_FOV_RADIANS = 0.8F;
constexpr float32 NEAR_METRES = 0.1F;
constexpr float32 FAR_METRES = 50.0F;
constexpr uint8 FULL_BYTE = 255;
constexpr uint8 NEUTRAL_NORMAL_BYTE = 128;

bool IsAccepted(Status status)
{
    return status == Status::Ready || status == Status::Pending;
}

template <typename Poll>
void Wait(rhi::DeviceHandle device, Status status, const Poll& poll)
{
    INFO("status=" << static_cast<int>(status));
    REQUIRE(IsAccepted(status) == true);
    const uint64 start = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        REQUIRE(rhi::PollLifetime(device) == Status::Ready);
        status = poll();
    }
    REQUIRE(status == Status::Ready);
}

void WritePpmIfRequested(const char* name, const Image& pixels, uint32 width, uint32 height)
{
    const char* dirOrNull = std::getenv("LUDUS_FOLIAGE_WIND_CAPTURE_DIR");
    if (dirOrNull == nullptr || dirOrNull[0] == '\0')
    {
        return;
    }
    char path[512]{};
    static_cast<void>(std::snprintf(path, sizeof(path), "%s/%s.ppm", dirOrNull, name));
    std::FILE* fileOrNull = std::fopen(path, "wb");
    if (fileOrNull == nullptr)
    {
        return;
    }
    static_cast<void>(std::fprintf(fileOrNull, "P6\n%u %u\n255\n", width, height));
    for (usize i = 0; i < static_cast<usize>(width) * height; ++i)
    {
        static_cast<void>(std::fwrite(pixels.GetData() + i * CHANNELS, 1, 3, fileOrNull));
    }
    static_cast<void>(std::fclose(fileOrNull));
}

usize CountDifferentPixels(const Image& first, const Image& second)
{
    usize count = 0;
    for (usize i = 0; i < first.GetSize(); i += CHANNELS)
    {
        if (first[i] != second[i] || first[i + 1] != second[i + 1] || first[i + 2] != second[i + 2])
        {
            ++count;
        }
    }
    return count;
}

usize CountNonBlackPixels(const Image& pixels)
{
    usize count = 0;
    for (usize i = 0; i < pixels.GetSize(); i += CHANNELS)
    {
        if (pixels[i] != 0 || pixels[i + 1] != 0 || pixels[i + 2] != 0)
        {
            ++count;
        }
    }
    return count;
}

float64 ComputeMeanLuminance(const Image& pixels)
{
    float64 sum = 0.0;
    usize litCount = 0;
    for (usize i = 0; i < pixels.GetSize(); i += CHANNELS)
    {
        if (pixels[i] != 0 || pixels[i + 1] != 0 || pixels[i + 2] != 0)
        {
            sum += 0.2126 * pixels[i] + 0.7152 * pixels[i + 1] + 0.0722 * pixels[i + 2];
            ++litCount;
        }
    }
    return litCount == 0 ? 0.0 : sum / static_cast<float64>(litCount);
}

rr::FoliageWindDescription MakeActiveWind(float32 windX = 15.0F, float32 windZ = 0.0F, float32 timeSeconds = 0.4F)
{
    rr::FoliageWindDescription wind;
    wind.Mode = rr::FoliageWindMode::Active;
    wind.TimeSeconds = timeSeconds;
    wind.GroundHeightMetres = 0.0F;
    wind.CloudHeightMetres = 100.0F;
    wind.MaximumSpeedMetresPerSecond = 30.0F;
    wind.GustStrength = 0.25F;
    wind.GustPhaseTurns = 0.5F;
    rr::FoliageWindLayer layer;
    layer.GroundWindWorld = {windX, 0.0F, windZ};
    layer.CloudWindWorld = {windX, 0.0F, windZ};
    layer.IsUnbounded = true;
    layer.Weight = 1.0F;
    REQUIRE(wind.ClimateLayers.TryAdd(layer) == true);
    return wind;
}

struct RibbonMeshData final
{
    StaticArray<math::Vector3, RIBBON_VERTICES> Positions{};
    StaticArray<math::Vector3, RIBBON_VERTICES> Normals{};
    StaticArray<math::Vector4, RIBBON_VERTICES> Tangents{};
    StaticArray<math::Vector2, RIBBON_VERTICES> Uvs{};
    StaticArray<uint32, RIBBON_INDICES> Indices{};
};

RibbonMeshData MakeRibbonMesh()
{
    RibbonMeshData ribbon;
    for (usize i = 0; i <= RIBBON_SEGMENTS; ++i)
    {
        const float32 y = static_cast<float32>(i) / static_cast<float32>(RIBBON_SEGMENTS);
        ribbon.Positions[i * 2] = {0.0F, y, -RIBBON_HALF_WIDTH};
        ribbon.Positions[i * 2 + 1] = {0.0F, y, RIBBON_HALF_WIDTH};
        ribbon.Normals[i * 2] = {1.0F, 0.0F, 0.0F};
        ribbon.Normals[i * 2 + 1] = {1.0F, 0.0F, 0.0F};
        ribbon.Tangents[i * 2] = {0.0F, 0.0F, 1.0F, 1.0F};
        ribbon.Tangents[i * 2 + 1] = {0.0F, 0.0F, 1.0F, 1.0F};
        ribbon.Uvs[i * 2] = {0.0F, 1.0F - y};
        ribbon.Uvs[i * 2 + 1] = {1.0F, 1.0F - y};
    }
    for (uint32 i = 0; i < RIBBON_SEGMENTS; ++i)
    {
        const uint32 base = i * 2;
        const uint32 offset = i * 6;
        ribbon.Indices[offset] = base;
        ribbon.Indices[offset + 1] = base + 2;
        ribbon.Indices[offset + 2] = base + 1;
        ribbon.Indices[offset + 3] = base + 1;
        ribbon.Indices[offset + 4] = base + 2;
        ribbon.Indices[offset + 5] = base + 3;
    }
    return ribbon;
}

struct GroundQuadData final
{
    StaticArray<math::Vector3, 4> Positions{};
    StaticArray<math::Vector3, 4> Normals{};
    StaticArray<math::Vector4, 4> Tangents{};
    StaticArray<math::Vector2, 4> Uvs{};
    StaticArray<uint32, 6> Indices{};
};

GroundQuadData MakeGroundQuad()
{
    GroundQuadData quad;
    quad.Positions[0] = {-GROUND_HALF_EXTENT, GROUND_Y_OFFSET, -GROUND_HALF_EXTENT};
    quad.Positions[1] = {GROUND_HALF_EXTENT, GROUND_Y_OFFSET, -GROUND_HALF_EXTENT};
    quad.Positions[2] = {-GROUND_HALF_EXTENT, GROUND_Y_OFFSET, GROUND_HALF_EXTENT};
    quad.Positions[3] = {GROUND_HALF_EXTENT, GROUND_Y_OFFSET, GROUND_HALF_EXTENT};
    for (usize i = 0; i < 4; ++i)
    {
        quad.Normals[i] = {0.0F, 1.0F, 0.0F};
        quad.Tangents[i] = {1.0F, 0.0F, 0.0F, 1.0F};
    }
    quad.Uvs[0] = {0.0F, 0.0F};
    quad.Uvs[1] = {1.0F, 0.0F};
    quad.Uvs[2] = {0.0F, 1.0F};
    quad.Uvs[3] = {1.0F, 1.0F};
    quad.Indices = {{0, 2, 1, 1, 2, 3}};
    return quad;
}

float64 ComputeShadowCentroidX(const Image& pixels, uint32 width, uint32 height)
{
    float64 weightedX = 0.0;
    float64 totalDarkness = 0.0;
    constexpr float64 LIT_THRESHOLD = 100.0;
    for (uint32 y = 0; y < height; ++y)
    {
        for (uint32 x = 0; x < width; ++x)
        {
            const usize offset = (static_cast<usize>(y) * width + x) * CHANNELS;
            const float64 lum = 0.2126 * pixels[offset] + 0.7152 * pixels[offset + 1] + 0.0722 * pixels[offset + 2];
            if (lum > 1.0 && lum < LIT_THRESHOLD)
            {
                const float64 weight = LIT_THRESHOLD - lum;
                weightedX += static_cast<float64>(x) * weight;
                totalDarkness += weight;
            }
        }
    }
    return totalDarkness > 0.0 ? weightedX / totalDarkness : -1.0;
}

SharedPtr<const rr::FoliageStand> MakeOriginStand()
{
    namespace pages = ludus::content::foliage_pages;
    constexpr pages::FoliageLayer LAYERS[]{{1, 1, 128}};
    constexpr pages::FoliageSpecies SPECIES[]{{7, 1, 1}};
    constexpr pages::FoliagePage PAGES[]{{0, 0, 0, 1, {0, 0, 0, 0, 0, 0}}};
    constexpr pages::FoliagePlacement ROOTS[]{{ .Layer = 1, .CellX = 0, .Scale = 4096 }};
    pages::FoliagePageSetDescription description;
    description.Header = { .GeneratorVersion = 1, .PageSize = 1024, .DomainId = 21 };
    description.Layers = LAYERS;
    description.Species = SPECIES;
    description.Pages = PAGES;
    description.Placements = ROOTS;
    return rr::testing::MakeFoliageStand(description, { .SpeciesKey = 7, .MaximumBytes = 1024, .MaximumPages = 1 });
}

SharedPtr<const rr::FoliageStand> MakeOffsetStand100Metres()
{
    namespace pages = ludus::content::foliage_pages;
    // Cell size 128 = 0.5 m, so CellX = 200 sits at exact x = 100.0 m (page 25 of width 1024 = 4.0 m).
    constexpr pages::FoliageLayer LAYERS[]{{1, 1, 128}};
    constexpr pages::FoliageSpecies SPECIES[]{{7, 1, 1}};
    constexpr pages::FoliagePage PAGES[]{{25, 0, 0, 1, {25600, 0, 25600, 0, 0, 0}}};
    constexpr pages::FoliagePlacement ROOTS[]{{ .Layer = 1, .CellX = 200, .Scale = 4096 }};
    pages::FoliagePageSetDescription description;
    description.Header = { .GeneratorVersion = 1, .PageSize = 1024, .DomainId = 22 };
    description.Layers = LAYERS;
    description.Species = SPECIES;
    description.Pages = PAGES;
    description.Placements = ROOTS;
    return rr::testing::MakeFoliageStand(description, { .SpeciesKey = 7, .MaximumBytes = 1024, .MaximumPages = 1 });
}

struct Stage final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    rr::Renderer Renderer;
    rr::MaterialProgram WindMaterialProgram;
    rr::MaterialProgram RigidMaterialProgram;
    rr::MaterialProgram WindLitProgram;
    rr::MaterialProgram RigidLitProgram;
    rhi::TextureHandle Color{};
    rhi::TextureHandle White{};
    rhi::TextureHandle FlatNormal{};
    rr::LightClusterDescription Clusters;

    Stage()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = SIZE, .Height = SIZE }, description, Device, Surface);
        if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No raster adapter");
        }
        REQUIRE(started == rhi::DeviceStatus::Ready);
        rhi::DeviceInfo info;
        REQUIRE(rhi::GetDeviceInfo(Device, info) == rhi::DeviceStatus::Ready);
        if (info.Profile.RasterStorage.MaxVertexStorageBuffers < 1)
        {
            SKIP("[capability-unavailable:vertex-storage-buffers] Foliage wind reads one vertex storage buffer");
        }
        rr::Limits limits;
        limits.Snapshots = OBJECT_CAPACITY;
        limits.Views = OBJECT_CAPACITY;
        limits.Meshes = OBJECT_CAPACITY;
        limits.Materials = OBJECT_CAPACITY;
        limits.MaterialPrograms = OBJECT_CAPACITY;
        Wait(Device,
             Renderer.Initialize(Device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment(), limits),
             [&] { return Renderer.Poll(); });
        Wait(Device,
             Renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()),
             [&] { return Renderer.PollViews(); });
        Wait(Device,
             Renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                         shaders::renderer_output::Fragment(),
                                         shaders::renderer_shadow::Fragment()),
             [&] { return Renderer.PollLighting(); });
        Wait(Device,
             Renderer.PrewarmMaterialProgram(shaders::renderer_material_foliage_wind::Vertex(),
                                             shaders::renderer_material_foliage_wind::Fragment(),
                                             WindMaterialProgram),
             [&] { return Renderer.GetStatus(WindMaterialProgram); });
        Wait(Device,
             Renderer.PrewarmMaterialProgram(shaders::renderer_material::Vertex(),
                                             shaders::renderer_material::Fragment(),
                                             RigidMaterialProgram),
             [&] { return Renderer.GetStatus(RigidMaterialProgram); });
        const rhi::RasterShaderDescription windDepth =
            shaders::renderer_clustered_authored_foliage_wind_depth::Fragment();
        Wait(Device,
             Renderer.PrewarmLitProgram(shaders::renderer_clustered_authored_foliage_wind::Vertex(),
                                        shaders::renderer_clustered_authored_foliage_wind::Fragment(),
                                        shaders::renderer_clustered_authored_foliage_wind_shadow::Fragment(),
                                        WindLitProgram,
                                        &windDepth),
             [&] { return Renderer.GetStatus(WindLitProgram); });
        const rhi::RasterShaderDescription rigidDepth = shaders::renderer_clustered_authored_depth::Fragment();
        Wait(Device,
             Renderer.PrewarmLitProgram(shaders::renderer_clustered_authored::Vertex(),
                                        shaders::renderer_clustered_authored::Fragment(),
                                        shaders::renderer_clustered_authored_shadow::Fragment(),
                                        RigidLitProgram,
                                        &rigidDepth),
             [&] { return Renderer.GetStatus(RigidLitProgram); });
        Wait(Device, rhi::CreateTexture(Device, {SIZE, SIZE, rhi::RasterFormat::Rgba8Unorm, true}, {}, Color), [&] {
            return rhi::GetStatus(Device, Color);
        });
        constexpr StaticArray<uint8, CHANNELS> WHITE_BYTES{{FULL_BYTE, FULL_BYTE, FULL_BYTE, FULL_BYTE}};
        Wait(Device,
             rhi::CreateTexture(Device,
                                {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                {{WHITE_BYTES.GetData(), CHANNELS}, CHANNELS},
                                White),
             [&] { return rhi::GetStatus(Device, White); });
        constexpr StaticArray<uint8, CHANNELS> NORMAL_BYTES{
            {NEUTRAL_NORMAL_BYTE, NEUTRAL_NORMAL_BYTE, FULL_BYTE, FULL_BYTE}};
        Wait(Device,
             rhi::CreateTexture(Device,
                                {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                {{NORMAL_BYTES.GetData(), CHANNELS}, CHANNELS},
                                FlatNormal),
             [&] { return rhi::GetStatus(Device, FlatNormal); });
        Clusters.Bounds = {{-10, -10, -10}, {10, 10, 10}};
    }
    ~Stage()
    {
        Renderer.Reset();
        rhi::Shutdown();
    }
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    rr::MaterialVersion CreateUnlitMaterial(rr::MaterialProgram program, math::Vector4 tint)
    {
        rr::MaterialDescription description;
        description.Texture = White;
        description.Tint = tint;
        rr::MaterialVersion material;
        Wait(Device, Renderer.CreateMaterial(program, description, material), [&] {
            return Renderer.GetStatus(material);
        });
        return material;
    }

    rr::MaterialVersion CreateLitMaterial(rr::MaterialProgram program,
                                          math::Vector3 lightDirection,
                                          math::Vector4 tint = {0.25F, 0.85F, 0.35F, 1.0F},
                                          rr::ShadowAtlas shadows = {})
    {
        rr::DirectLight light;
        light.SourceId = 1;
        light.Intensity = DEFAULT_LIGHT_INTENSITY;
        light.Direction = lightDirection;
        light.Color = {1.0F, 1.0F, 1.0F};
        rr::LitMaterialDescription description;
        description.Surface.Texture = White;
        description.Surface.Tint = tint;
        description.SurfaceMap = FlatNormal;
        description.AreAuthoredInputsEnabled = true;
        description.EnvironmentIrradiance = {AMBIENT_IRRADIANCE, AMBIENT_IRRADIANCE, AMBIENT_IRRADIANCE};
        description.Lights = &light;
        description.LightCount = 1;
        description.Clusters = &Clusters;
        description.Shadows = shadows;
        rr::MaterialVersion material;
        rr::LightSelection selection;
        Wait(Device, Renderer.CreateLitMaterial(program, description, material, selection), [&] {
            return Renderer.GetStatus(material);
        });
        return material;
    }

    template <typename Record>
    void SubmitFrame(const Record& record)
    {
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        record();
        rhi::SubmissionToken token;
        REQUIRE(rhi::EndFrame(Device, token) == Status::Ready);
        Wait(Device, rhi::GetStatus(Device, token), [&] { return rhi::GetStatus(Device, token); });
    }

    Image Read(rhi::TextureHandle texture, uint32 width = SIZE, uint32 height = SIZE)
    {
        Image pixels;
        REQUIRE(pixels.TryResize(static_cast<usize>(width) * height * CHANNELS) == true);
        rhi::ReadbackTicket ticket;
        Wait(Device,
             rhi::RequestTextureReadback(Device, texture, {0, 0, 0, width, height}, width * CHANNELS, ticket),
             [&] { return rhi::GetStatus(Device, ticket); });
        REQUIRE(rhi::CopyReadback(Device, ticket, pixels.GetData(), pixels.GetSize()) == Status::Ready);
        REQUIRE(rhi::Release(Device, ticket) == Status::Ready);
        return pixels;
    }

    Image Draw(rr::Snapshot snapshot,
               const rr::ViewDescription& view,
               rr::ViewReport& outReport,
               bool shouldUseDepthPrepass = false)
    {
        rr::PreparedView prepared;
        Wait(Device, Renderer.PrepareView(snapshot, view, prepared, outReport), [&] {
            return Renderer.GetStatus(prepared);
        });
        SubmitFrame([&] {
            rhi::RasterPassDescription pass;
            pass.Color = Color;
            if (shouldUseDepthPrepass == true)
            {
                pass.DepthStore = rhi::RasterStore::Store;
                REQUIRE(Renderer.DrawDepthView(prepared, pass) == Status::Ready);
                pass.DepthLoad = rhi::RasterLoad::Load;
            }
            REQUIRE(Renderer.DrawView(prepared, pass) == Status::Ready);
        });
        Image pixels = Read(Color);
        REQUIRE(Renderer.Release(prepared) == Status::Ready);
        return pixels;
    }
};
} // namespace

TEST_CASE("Foliage wind GPU passes agree across color, depth, shadow, picking, fallback and lit ribbon normals",
          "[renderer][gpu][foliage][wind]")
{
    Stage stage;
    const RibbonMeshData ribbon = MakeRibbonMesh();
    rr::Mesh ribbonMesh;
    rr::MeshDescription meshDescription{ribbon.Positions.GetData(),
                                        ribbon.Positions.GetSize(),
                                        ribbon.Indices.GetData(),
                                        ribbon.Indices.GetSize()};
    meshDescription.Normals = ribbon.Normals.GetData();
    meshDescription.Texcoords = ribbon.Uvs.GetData();
    meshDescription.Tangents = {ribbon.Tangents.GetData(), ribbon.Tangents.GetSize()};
    Wait(stage.Device, stage.Renderer.CreateMesh(meshDescription, ribbonMesh), [&] {
        return stage.Renderer.GetStatus(ribbonMesh);
    });

    const rr::MaterialVersion windMaterial =
        stage.CreateUnlitMaterial(stage.WindMaterialProgram, {0.2F, 0.9F, 0.3F, 1});
    const rr::MaterialVersion rigidMaterial =
        stage.CreateUnlitMaterial(stage.RigidMaterialProgram, {0.2F, 0.9F, 0.3F, 1});
    // Direct light travels toward +Y (from below): at rest the vertical ribbon normal (+1, 0, 0)
    // is grazing (N.(-L) = 0); under +X quadratic bend the normal tilts to (+1, -y, 0), so N.(-L) grows with y.
    const rr::MaterialVersion windLitMaterial = stage.CreateLitMaterial(stage.WindLitProgram, {0.0F, 1.0F, 0.0F});

    const SharedPtr<const rr::FoliageStand> stand = MakeOriginStand();
    rr::SceneItem item;
    item.SourceId = 101;
    item.Geometry = ribbonMesh;
    item.FoliageOrNull = stand;
    item.Surface = windMaterial;
    item.FoliageWind.ReferenceHeightMetres = 1.0F;
    item.FoliageWind.MainBendMetresPerMetrePerSecond = 0.04F;
    item.FoliageWind.MaximumMainBendMetres = 0.5F;

    rr::Snapshot windSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(&item, 1, windSnapshot) == Status::Ready);

    math::Matrix4 projection;
    math::Matrix4 camera;
    REQUIRE(math::TryPerspectiveReverseZ(VERTICAL_FOV_RADIANS, 1.0F, NEAR_METRES, FAR_METRES, projection) ==
            math::MathStatus::Success);
    for (math::Vector4& column : projection.Columns)
    {
        column.Z = column.W - column.Z;
    }
    const math::Vector3 eye{1.8F, 0.65F, 1.8F};
    REQUIRE(math::TryLookAt(eye, {0.2F, 0.5F, 0.0F}, {0.0F, 1.0F, 0.0F}, camera) == math::MathStatus::Success);

    const rr::FoliageWindDescription calm;
    const rr::FoliageWindDescription active = MakeActiveWind(15.0F, 0.0F, 0.4F);
    rr::FoliageWindDescription fallback = active;
    fallback.Mode = rr::FoliageWindMode::CalmFallback;

    const auto makeView =
        [&](const rr::FoliageWindDescription& wind, bool shouldPick, Array<rr::FoliageKey>* keysOrNull) {
            rr::ViewDescription view;
            view.WorldToClip = projection * camera;
            view.CameraPosition = eye;
            view.FoliageWind = wind;
            view.ShouldEncodePicking = shouldPick;
            static_cast<void>(keysOrNull);
            return view;
        };

    rr::ViewReport calmReport;
    rr::ViewReport activeReport;
    rr::ViewReport fallbackReport;
    const Image calmColor = stage.Draw(windSnapshot, makeView(calm, false, nullptr), calmReport);
    const Image activeColor = stage.Draw(windSnapshot, makeView(active, false, nullptr), activeReport);
    const Image fallbackColor = stage.Draw(windSnapshot, makeView(fallback, false, nullptr), fallbackReport);

    WritePpmIfRequested("ribbon_calm_color", calmColor, SIZE, SIZE);
    WritePpmIfRequested("ribbon_active_color", activeColor, SIZE, SIZE);

    CHECK(calmReport.DeformedFoliageInstances == 0);
    CHECK(calmReport.IsFoliageWindCalmFallback == false);
    CHECK(activeReport.DeformedFoliageInstances == 1);
    CHECK(activeReport.IsFoliageWindCalmFallback == false);
    CHECK(fallbackReport.DeformedFoliageInstances == 0);
    CHECK(fallbackReport.IsFoliageWindCalmFallback == true);
    CHECK(CountDifferentPixels(calmColor, fallbackColor) == 0);
    const usize movedPixels = CountDifferentPixels(calmColor, activeColor);
    CHECK(movedPixels > 40);

    // Picking mask agrees pixel-for-pixel with color silhouette under both calm and active wind.
    Array<rr::FoliageKey> keys;
    REQUIRE(keys.TryResize(8) == true);
    rr::ViewReport pickCalmReport;
    rr::ViewReport pickActiveReport;
    pickCalmReport.FoliageKeysOrNull = keys.GetData();
    pickCalmReport.DetailCapacity = static_cast<uint32>(keys.GetSize());
    pickActiveReport.FoliageKeysOrNull = keys.GetData();
    pickActiveReport.DetailCapacity = static_cast<uint32>(keys.GetSize());
    const Image pickCalm = stage.Draw(windSnapshot, makeView(calm, true, &keys), pickCalmReport);
    const Image pickActive = stage.Draw(windSnapshot, makeView(active, true, &keys), pickActiveReport);
    WritePpmIfRequested("ribbon_active_pick", pickActive, SIZE, SIZE);

    usize calmPickMismatch = 0;
    usize activePickMismatch = 0;
    for (usize i = 0; i < calmColor.GetSize(); i += CHANNELS)
    {
        const bool isCalmColor = calmColor[i] != 0 || calmColor[i + 1] != 0 || calmColor[i + 2] != 0;
        const bool isCalmPick = pickCalm[i] != 0 || pickCalm[i + 1] != 0 || pickCalm[i + 2] != 0;
        calmPickMismatch += isCalmColor != isCalmPick ? 1 : 0;

        const bool isActiveColor = activeColor[i] != 0 || activeColor[i + 1] != 0 || activeColor[i + 2] != 0;
        const bool isActivePick = pickActive[i] != 0 || pickActive[i + 1] != 0 || pickActive[i + 2] != 0;
        activePickMismatch += isActiveColor != isActivePick ? 1 : 0;
    }
    CHECK(calmPickMismatch == 0);
    CHECK(activePickMismatch == 0);
    CHECK(CountNonBlackPixels(pickActive) > 40);
    CHECK(keys[0].Domain == 21);

    // Rigid shader under active wind explicitly reports calm fallback and matches rest image.
    rr::SceneItem rigidItem = item;
    rigidItem.Surface = rigidMaterial;
    rr::Snapshot rigidSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(&rigidItem, 1, rigidSnapshot) == Status::Ready);
    rr::ViewReport rigidReport;
    const Image rigidColor = stage.Draw(rigidSnapshot, makeView(active, false, nullptr), rigidReport);
    CHECK(rigidReport.IsFoliageWindCalmFallback == true);
    CHECK(CountDifferentPixels(calmColor, rigidColor) == 0);

    // Anchored trunk remains strictly identical under active wind.
    rr::SceneItem trunkItem = item;
    trunkItem.FoliageWind.IsAnchored = true;
    rr::Snapshot trunkSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(&trunkItem, 1, trunkSnapshot) == Status::Ready);
    rr::ViewReport trunkReport;
    const Image trunkColor = stage.Draw(trunkSnapshot, makeView(active, false, nullptr), trunkReport);
    CHECK(trunkReport.DeformedFoliageInstances == 0);
    CHECK(CountDifferentPixels(calmColor, trunkColor) == 0);

    // Lit ribbon: depth prepass + color match AND shading changes because the normal rotates under bend!
    rr::SceneItem litItem = item;
    litItem.Surface = windLitMaterial;
    rr::Snapshot litSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(&litItem, 1, litSnapshot) == Status::Ready);
    rr::ViewReport litCalmReport;
    rr::ViewReport litActiveReport;
    rr::ViewReport litDepthReport;
    const Image litCalm = stage.Draw(litSnapshot, makeView(calm, false, nullptr), litCalmReport, false);
    const Image litActive = stage.Draw(litSnapshot, makeView(active, false, nullptr), litActiveReport, false);
    const Image litActiveWithDepth = stage.Draw(litSnapshot, makeView(active, false, nullptr), litDepthReport, true);
    WritePpmIfRequested("ribbon_lit_calm", litCalm, SIZE, SIZE);
    WritePpmIfRequested("ribbon_lit_active", litActive, SIZE, SIZE);
    CHECK(CountDifferentPixels(litCalm, litActive) > 40);
    CHECK(CountDifferentPixels(litActive, litActiveWithDepth) == 0);
    std::printf("FoliageWind lit ribbon mean luminance: calm=%.2f, active=%.2f, movedPixels=%zu\n",
                ComputeMeanLuminance(litCalm),
                ComputeMeanLuminance(litActive),
                movedPixels);

    // Shadow atlas pass deforms casters identically to color/depth/picking.
    const GroundQuadData ground = MakeGroundQuad();
    rr::Mesh groundMesh;
    rr::MeshDescription groundDescription{ground.Positions.GetData(),
                                          ground.Positions.GetSize(),
                                          ground.Indices.GetData(),
                                          ground.Indices.GetSize()};
    groundDescription.Normals = ground.Normals.GetData();
    groundDescription.Texcoords = ground.Uvs.GetData();
    groundDescription.Tangents = {ground.Tangents.GetData(), ground.Tangents.GetSize()};
    Wait(stage.Device, stage.Renderer.CreateMesh(groundDescription, groundMesh), [&] {
        return stage.Renderer.GetStatus(groundMesh);
    });

    const math::Vector3 shadowLightDirection{-0.35F, -0.94F, 0.0F};
    math::Matrix4 shadowMatrix;
    REQUIRE(
        rr::BuildDirectionalShadowMatrix({{-2, -1, -2}, {2, 2, 2}}, shadowLightDirection, SHADOW_SIZE, shadowMatrix) ==
        Status::Ready);
    rr::ShadowRegion region;
    region.Light.SourceId = 1;
    region.Light.Kind = rr::LightKind::Directional;
    region.Light.Direction = shadowLightDirection;
    region.Light.Intensity = DEFAULT_LIGHT_INTENSITY;
    region.Light.Color = {1.0F, 1.0F, 1.0F};
    region.WorldToClip = shadowMatrix;
    region.Interior = {1, 1, SHADOW_SIZE - 2, SHADOW_SIZE - 2};
    // Build one scene snapshot containing both the ribbon caster and the ground receiver so SameCasters matches.
    const rr::MaterialVersion unshadowedGroundMaterial =
        stage.CreateLitMaterial(stage.RigidLitProgram, shadowLightDirection, {0.85F, 0.85F, 0.85F, 1.0F});
    rr::SceneItem baseGroundItem;
    baseGroundItem.SourceId = 202;
    baseGroundItem.Geometry = groundMesh;
    baseGroundItem.Surface = unshadowedGroundMaterial;
    const rr::SceneItem casterSceneItems[2]{litItem, baseGroundItem};
    rr::Snapshot casterSceneSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(casterSceneItems, 2, casterSceneSnapshot) == Status::Ready);

    rr::ShadowAtlas calmAtlas;
    rr::ShadowAtlas activeAtlas;
    rr::ShadowAtlasDescription calmAtlasDescription{SHADOW_SIZE, SHADOW_SIZE, &region, 1, &calm};
    rr::ShadowAtlasDescription activeAtlasDescription{SHADOW_SIZE, SHADOW_SIZE, &region, 1, &active};
    Wait(stage.Device, stage.Renderer.PrepareShadowAtlas(casterSceneSnapshot, calmAtlasDescription, calmAtlas), [&] {
        return stage.Renderer.GetStatus(calmAtlas);
    });
    Wait(stage.Device,
         stage.Renderer.PrepareShadowAtlas(casterSceneSnapshot, activeAtlasDescription, activeAtlas),
         [&] { return stage.Renderer.GetStatus(activeAtlas); });
    stage.SubmitFrame([&] { REQUIRE(stage.Renderer.DrawShadowAtlas(calmAtlas) == Status::Ready); });
    stage.SubmitFrame([&] { REQUIRE(stage.Renderer.DrawShadowAtlas(activeAtlas) == Status::Ready); });

    const rr::MaterialVersion calmGroundMaterial =
        stage.CreateLitMaterial(stage.RigidLitProgram, shadowLightDirection, {0.85F, 0.85F, 0.85F, 1.0F}, calmAtlas);
    const rr::MaterialVersion activeGroundMaterial =
        stage.CreateLitMaterial(stage.RigidLitProgram, shadowLightDirection, {0.85F, 0.85F, 0.85F, 1.0F}, activeAtlas);
    rr::SceneItem calmGroundItem = baseGroundItem;
    calmGroundItem.Surface = calmGroundMaterial;
    rr::SceneItem activeGroundItem = baseGroundItem;
    activeGroundItem.Surface = activeGroundMaterial;
    const rr::SceneItem calmSceneItems[2]{litItem, calmGroundItem};
    const rr::SceneItem activeSceneItems[2]{litItem, activeGroundItem};
    rr::Snapshot calmGroundSnapshot;
    rr::Snapshot activeGroundSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(calmSceneItems, 2, calmGroundSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.CreateSnapshot(activeSceneItems, 2, activeGroundSnapshot) == Status::Ready);

    math::Matrix4 overheadCamera;
    REQUIRE(math::TryLookAt({0.0F, 2.2F, 2.4F}, {0.15F, 0.25F, 0.0F}, {0.0F, 1.0F, 0.0F}, overheadCamera) ==
            math::MathStatus::Success);
    const auto makeOverheadView = [&](const rr::FoliageWindDescription& wind) {
        rr::ViewDescription view;
        view.WorldToClip = projection * overheadCamera;
        view.CameraPosition = {0.0F, 2.2F, 2.4F};
        view.FoliageWind = wind;
        return view;
    };
    rr::ViewReport calmShadowReport;
    rr::ViewReport activeShadowReport;
    const Image calmShadowView = stage.Draw(calmGroundSnapshot, makeOverheadView(calm), calmShadowReport);
    const Image activeShadowView = stage.Draw(activeGroundSnapshot, makeOverheadView(active), activeShadowReport);
    WritePpmIfRequested("ribbon_shadow_calm", calmShadowView, SIZE, SIZE);
    WritePpmIfRequested("ribbon_shadow_active", activeShadowView, SIZE, SIZE);
    const usize shadowMovedPixels = CountDifferentPixels(calmShadowView, activeShadowView);
    const float64 calmShadowCentroidX = ComputeShadowCentroidX(calmShadowView, SIZE, SIZE);
    const float64 activeShadowCentroidX = ComputeShadowCentroidX(activeShadowView, SIZE, SIZE);
    CHECK(shadowMovedPixels > 10);
    CHECK(activeShadowCentroidX > calmShadowCentroidX + 1.0);
    std::printf("FoliageWind shadow receiver: movedPixels=%zu, centroidX calm=%.2f active=%.2f\n",
                shadowMovedPixels,
                calmShadowCentroidX,
                activeShadowCentroidX);

    // Also measure calm vs active GPU timing over 10 frames.
    constexpr usize TIMED_FRAMES = 10;
    const uint64 calmStart = time::Now().Nanoseconds;
    for (usize frame = 0; frame < TIMED_FRAMES; ++frame)
    {
        static_cast<void>(stage.Draw(litSnapshot, makeView(calm, false, nullptr), litCalmReport, true));
    }
    const uint64 calmElapsed = time::Now().Nanoseconds - calmStart;
    const uint64 activeStart = time::Now().Nanoseconds;
    for (usize frame = 0; frame < TIMED_FRAMES; ++frame)
    {
        static_cast<void>(stage.Draw(litSnapshot, makeView(active, false, nullptr), litActiveReport, true));
    }
    const uint64 activeElapsed = time::Now().Nanoseconds - activeStart;
    std::printf(
        "FoliageWind Metal GPU (%ux%u, %zu frames w/ depth prepass): calm=%.2f ms/frame, active=%.2f ms/frame\n",
        SIZE,
        SIZE,
        TIMED_FRAMES,
        static_cast<float64>(calmElapsed) / (1.0e6 * TIMED_FRAMES),
        static_cast<float64>(activeElapsed) / (1.0e6 * TIMED_FRAMES));

    REQUIRE(stage.Renderer.Release(calmGroundSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(activeGroundSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(casterSceneSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(calmAtlas) == Status::Ready);
    REQUIRE(stage.Renderer.Release(activeAtlas) == Status::Ready);
    REQUIRE(stage.Renderer.Release(litSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(trunkSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(rigidSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(windSnapshot) == Status::Ready);
}

TEST_CASE("Shadow atlas preserves viewing camera detail fade far from origin", "[renderer][gpu][foliage][wind]")
{
    Stage stage;
    const RibbonMeshData ribbon = MakeRibbonMesh();
    rr::Mesh ribbonMesh;
    rr::MeshDescription meshDescription{ribbon.Positions.GetData(),
                                        ribbon.Positions.GetSize(),
                                        ribbon.Indices.GetData(),
                                        ribbon.Indices.GetSize()};
    meshDescription.Normals = ribbon.Normals.GetData();
    meshDescription.Texcoords = ribbon.Uvs.GetData();
    meshDescription.Tangents = {ribbon.Tangents.GetData(), ribbon.Tangents.GetSize()};
    Wait(stage.Device, stage.Renderer.CreateMesh(meshDescription, ribbonMesh), [&] {
        return stage.Renderer.GetStatus(ribbonMesh);
    });

    const GroundQuadData ground = MakeGroundQuad();
    rr::Mesh groundMesh;
    rr::MeshDescription groundDescription{ground.Positions.GetData(),
                                          ground.Positions.GetSize(),
                                          ground.Indices.GetData(),
                                          ground.Indices.GetSize()};
    groundDescription.Normals = ground.Normals.GetData();
    groundDescription.Texcoords = ground.Uvs.GetData();
    groundDescription.Tangents = {ground.Tangents.GetData(), ground.Tangents.GetSize()};
    Wait(stage.Device, stage.Renderer.CreateMesh(groundDescription, groundMesh), [&] {
        return stage.Renderer.GetStatus(groundMesh);
    });

    const math::Vector3 plantOffset{100.0F, 0.0F, 0.0F};
    const math::Vector3 viewingCamera{100.0F, 2.2F, 2.4F};
    const math::Vector3 shadowLightDirection{-0.35F, -0.94F, 0.0F};
    const rr::MaterialVersion windLitMaterial = stage.CreateLitMaterial(stage.WindLitProgram, shadowLightDirection);
    const rr::MaterialVersion unshadowedGroundMaterial =
        stage.CreateLitMaterial(stage.RigidLitProgram, shadowLightDirection, {0.85F, 0.85F, 0.85F, 1.0F});

    const SharedPtr<const rr::FoliageStand> stand = MakeOffsetStand100Metres();
    rr::SceneItem casterItem;
    casterItem.SourceId = 301;
    casterItem.Geometry = ribbonMesh;
    casterItem.FoliageOrNull = stand;
    casterItem.Surface = windLitMaterial;
    casterItem.FoliageWind.ReferenceHeightMetres = 1.0F;
    casterItem.FoliageWind.MainBendMetresPerMetrePerSecond = 0.0F;
    casterItem.FoliageWind.MaximumMainBendMetres = 0.0F;
    casterItem.FoliageWind.DetailBendAmplitudeMetres = 0.35F;
    casterItem.FoliageWind.DetailBendFrequencyHz = 1.5F;
    casterItem.FoliageWind.MaximumDetailBendMetres = 0.45F;
    casterItem.FoliageWind.DetailFadeStartMetres = 8.0F;
    casterItem.FoliageWind.DetailFadeEndMetres = 24.0F;

    rr::SceneItem baseGroundItem;
    baseGroundItem.SourceId = 302;
    baseGroundItem.Geometry = groundMesh;
    baseGroundItem.Transform.Translation = plantOffset;
    baseGroundItem.Surface = unshadowedGroundMaterial;

    const rr::SceneItem casterItems[2]{casterItem, baseGroundItem};
    rr::Snapshot casterSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(casterItems, 2, casterSnapshot) == Status::Ready);

    math::Matrix4 shadowMatrix;
    REQUIRE(rr::BuildDirectionalShadowMatrix({{98.0F, -1.0F, -2.0F}, {102.0F, 2.0F, 2.0F}},
                                             shadowLightDirection,
                                             SHADOW_SIZE,
                                             shadowMatrix) == Status::Ready);
    rr::ShadowRegion region;
    region.Light.SourceId = 1;
    region.Light.Kind = rr::LightKind::Directional;
    region.Light.Direction = shadowLightDirection;
    region.Light.Intensity = DEFAULT_LIGHT_INTENSITY;
    region.Light.Color = {1.0F, 1.0F, 1.0F};
    region.WorldToClip = shadowMatrix;
    region.Interior = {1, 1, SHADOW_SIZE - 2, SHADOW_SIZE - 2};

    const rr::FoliageWindDescription detailWind = MakeActiveWind(10.0F, 0.0F, 0.25F);
    // Without FoliageWindCameraPositionOrNull the shadow pass uses default camera {0, 0, 1}, fading flutter to zero.
    rr::ShadowAtlas defaultFadeAtlas;
    rr::ShadowAtlasDescription defaultFadeDescription{SHADOW_SIZE, SHADOW_SIZE, &region, 1, &detailWind, nullptr};
    Wait(stage.Device,
         stage.Renderer.PrepareShadowAtlas(casterSnapshot, defaultFadeDescription, defaultFadeAtlas),
         [&] { return stage.Renderer.GetStatus(defaultFadeAtlas); });
    stage.SubmitFrame([&] { REQUIRE(stage.Renderer.DrawShadowAtlas(defaultFadeAtlas) == Status::Ready); });

    // With FoliageWindCameraPositionOrNull matching the viewing camera, flutter stays active in the shadow pass.
    rr::ShadowAtlas matchedFadeAtlas;
    rr::ShadowAtlasDescription matchedFadeDescription{
        SHADOW_SIZE,
        SHADOW_SIZE,
        &region,
        1,
        &detailWind,
        &viewingCamera,
    };
    Wait(stage.Device,
         stage.Renderer.PrepareShadowAtlas(casterSnapshot, matchedFadeDescription, matchedFadeAtlas),
         [&] { return stage.Renderer.GetStatus(matchedFadeAtlas); });
    stage.SubmitFrame([&] { REQUIRE(stage.Renderer.DrawShadowAtlas(matchedFadeAtlas) == Status::Ready); });

    const rr::MaterialVersion defaultGroundMaterial = stage.CreateLitMaterial(stage.RigidLitProgram,
                                                                              shadowLightDirection,
                                                                              {0.85F, 0.85F, 0.85F, 1.0F},
                                                                              defaultFadeAtlas);
    const rr::MaterialVersion matchedGroundMaterial = stage.CreateLitMaterial(stage.RigidLitProgram,
                                                                              shadowLightDirection,
                                                                              {0.85F, 0.85F, 0.85F, 1.0F},
                                                                              matchedFadeAtlas);
    rr::SceneItem defaultGround = baseGroundItem;
    defaultGround.Surface = defaultGroundMaterial;
    rr::SceneItem matchedGround = baseGroundItem;
    matchedGround.Surface = matchedGroundMaterial;
    const rr::SceneItem defaultScene[2]{casterItem, defaultGround};
    const rr::SceneItem matchedScene[2]{casterItem, matchedGround};
    rr::Snapshot defaultSnapshot;
    rr::Snapshot matchedSnapshot;
    REQUIRE(stage.Renderer.CreateSnapshot(defaultScene, 2, defaultSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.CreateSnapshot(matchedScene, 2, matchedSnapshot) == Status::Ready);

    math::Matrix4 projection;
    math::Matrix4 camera;
    REQUIRE(math::TryPerspectiveReverseZ(VERTICAL_FOV_RADIANS, 1.0F, NEAR_METRES, FAR_METRES, projection) ==
            math::MathStatus::Success);
    for (math::Vector4& column : projection.Columns)
    {
        column.Z = column.W - column.Z;
    }
    REQUIRE(math::TryLookAt(viewingCamera, {100.0F, 0.25F, 0.0F}, {0.0F, 1.0F, 0.0F}, camera) ==
            math::MathStatus::Success);
    rr::ViewDescription view;
    view.WorldToClip = projection * camera;
    view.CameraPosition = viewingCamera;
    view.FoliageWind = detailWind;

    rr::ViewReport defaultReport;
    rr::ViewReport matchedReport;
    const Image defaultImage = stage.Draw(defaultSnapshot, view, defaultReport);
    const Image matchedImage = stage.Draw(matchedSnapshot, view, matchedReport);
    const usize detailShadowDifference = CountDifferentPixels(defaultImage, matchedImage);
    CHECK(detailShadowDifference > 10);

    REQUIRE(stage.Renderer.Release(defaultSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(matchedSnapshot) == Status::Ready);
    REQUIRE(stage.Renderer.Release(defaultFadeAtlas) == Status::Ready);
    REQUIRE(stage.Renderer.Release(matchedFadeAtlas) == Status::Ready);
    REQUIRE(stage.Renderer.Release(casterSnapshot) == Status::Ready);
}
