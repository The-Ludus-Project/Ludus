// T2 static adapter on a real device: the Lagazuoi crop drawn through the portable raster profile against a
// per-pixel CPU ray cast of the decoded pages, and a two-material palette blend against its analytic ramp.

#include "renderer_terrain_static.h"
#include "terrain_test_fixtures.h"

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;
namespace content_terrain = ludus::content::terrain;
namespace math = ludus::foundation::math;
namespace rhi = ludus::graphics::rhi;
namespace timing = ludus::foundation::time;

namespace
{
constexpr uint32 WIDTH = 160;
constexpr uint32 HEIGHT = 120;
constexpr usize CHANNELS = 4;
constexpr usize ROW_BYTES = usize{WIDTH} * CHANNELS;
constexpr usize IMAGE_BYTES = ROW_BYTES * HEIGHT;
constexpr usize MATERIAL_COUNT = 4;
constexpr uint8 SKY_CLASS = MATERIAL_COUNT;
constexpr uint32 LAGAZUOI_PAGE_CELLS = 30;
constexpr uint32 LAGAZUOI_PATCH_CELLS = 15;
constexpr float64 ANCHOR_HEIGHT_METRES = 2500;
constexpr usize RAY_CELL_BUDGET = 4096;
/// Largest 8-bit difference between the device image and an exactly representable expected color.
constexpr int32 EXACT_COLOR_TOLERANCE = 1;
/// Interpolated 8-bit weights and filtering may round once each in the blend test.
constexpr int32 BLEND_TOLERANCE = 3;

const StaticArray<StaticArray<uint8, CHANNELS>, MATERIAL_COUNT> MATERIAL_COLORS{{
    {{230, 40, 40, 255}},
    {{40, 200, 60, 255}},
    {{50, 80, 220, 255}},
    {{240, 220, 60, 255}},
}};

struct DeviceOwner final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    bool IsReady = false;

    DeviceOwner()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, Device, Surface, &failure);
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            return;
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
        IsReady = true;
    }
    ~DeviceOwner()
    {
        rhi::Shutdown();
    }
    DeviceOwner(const DeviceOwner&) = delete;
    DeviceOwner& operator=(const DeviceOwner&) = delete;
};

/// Skip with the ledger capability tag when the host exposes no adapter with the portable raster profile.
#define REQUIRE_PORTABLE_RASTER(owner)                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if ((owner).IsReady == false)                                                                                  \
        {                                                                                                              \
            SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");              \
        }                                                                                                              \
    } while (false)

template <typename Handle>
void WaitReady(rhi::DeviceHandle device, Handle handle, rhi::RasterStatus status)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(10)) == timing::TimeStatus::Ok);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = rhi::GetStatus(device, handle);
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
}

/// One solid-color 1x1 material texture; Repeat sampling of it returns the color at every coordinate.
struct SolidTexture final
{
    rhi::TextureHandle Texture;
    rhi::TextureViewHandle View;
};

SolidTexture CreateSolidTexture(rhi::DeviceHandle device, const StaticArray<uint8, CHANNELS>& color)
{
    SolidTexture solid;
    const rhi::RasterStatus status = rhi::CreateTexture(device,
                                                        {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                                        {{color.GetData(), color.GetSize()}, CHANNELS},
                                                        solid.Texture);
    WaitReady(device, solid.Texture, status);
    REQUIRE(rhi::CreateTextureView(device, solid.Texture, solid.View) == rhi::RasterStatus::Ready);
    return solid;
}

void DestroySolidTexture(rhi::DeviceHandle device, SolidTexture& inoutSolid)
{
    REQUIRE(rhi::Destroy(device, inoutSolid.View) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, inoutSolid.Texture) == rhi::RasterStatus::Ready);
}

/// Releases the renderer before the device shuts down, also when an assertion ends the test early.
struct RendererOwner final
{
    rhi::DeviceHandle Device;
    TerrainStaticRenderer Renderer;

    explicit RendererOwner(rhi::DeviceHandle device) noexcept : Device(device) {}
    ~RendererOwner()
    {
        Renderer.Destroy(Device);
    }
};

void CreateRenderer(rhi::DeviceHandle device, TerrainStaticRenderer& outRenderer)
{
    const TerrainStaticRendererDescription description
    {
        .VertexShader = ludus::shaders::renderer_terrain_static::Vertex(),
        .FragmentShader = ludus::shaders::renderer_terrain_static::Fragment(),
        .Target = rhi::RasterTarget::Rgba8Unorm,
        .DepthCompare = rhi::RasterDepthCompare::Greater,
    };
    REQUIRE(outRenderer.TryCreate(device, description) == TerrainRenderStatus::Success);
}

/// Draw the loaded revision into a cleared offscreen attachment and read it back top-row first.
Array<uint8> RenderAndRead(const DeviceOwner& owner, const TerrainStaticRenderer& renderer)
{
    rhi::TextureHandle attachment;
    REQUIRE(rhi::CreateTexture(owner.Device, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba8Unorm, true}, {}, attachment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(owner.Device, owner.Surface, {WIDTH, HEIGHT, 0, 0, 0, 1}) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(owner.Device, owner.Surface) == rhi::DeviceStatus::Ready);
    rhi::RasterPassDescription pass;
    pass.Color = attachment;
    pass.ColorLoad = rhi::RasterLoad::Clear;
    pass.ClearDepth = 0;
    REQUIRE(rhi::BeginRasterPass(owner.Device, pass) == rhi::RasterStatus::Ready);
    REQUIRE(renderer.Record(owner.Device) == TerrainRenderStatus::Success);
    REQUIRE(rhi::EndFrame(owner.Device) == rhi::DeviceStatus::Ready);

    rhi::ReadbackTicket readback;
    REQUIRE(rhi::RequestTextureReadback(owner.Device, attachment, {0, 0, 0, WIDTH, HEIGHT}, ROW_BYTES, readback) ==
            rhi::RasterStatus::Pending);
    WaitReady(owner.Device, readback, rhi::RasterStatus::Pending);
    Array<uint8> pixels;
    REQUIRE(pixels.TryResize(IMAGE_BYTES, 0) == true);
    REQUIRE(rhi::CopyReadback(owner.Device, readback, pixels.GetData(), pixels.GetSize()) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Release(owner.Device, readback) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(owner.Device, attachment) == rhi::RasterStatus::Ready);
    return pixels;
}

uint8 GetPatchMaterial(uint32 patchColumn, uint32 patchRow)
{
    return static_cast<uint8>((patchColumn + 2 * patchRow) % MATERIAL_COUNT);
}

struct PerspectiveCamera final
{
    math::Vector3 EyeAnchor{};
    math::Vector3 TargetAnchor{};
    float32 VerticalFovRadians = 0;
    float32 NearMetres = 0;
    float32 FarMetres = 0;
};

math::Vector3d ToVector3d(const math::Vector3& value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

math::Vector3d NormalizeOrFail(const math::Vector3d& value)
{
    const float64 length = math::Length(value);
    REQUIRE(length > 0);
    return value * (1 / length);
}

/// Nearest-hit material class (or SKY_CLASS) of every pixel centre, ray cast through each decoded page.
Array<uint8>
CastOracle(const CookedFixture& fixture, const TerrainRenderAnchor& anchor, const PerspectiveCamera& camera)
{
    const content_terrain::TerrainRevisionLayout& layout = fixture.Manifest.GetLayout();
    const usize pageCount = fixture.Manifest.GetPageRecords().GetSize();
    Array<content_terrain::TerrainPage> pages;
    REQUIRE(pages.TryResize(pageCount) == true);
    for (usize index = 0; index < pageCount; ++index)
    {
        REQUIRE(TryReadFixturePage(fixture, index, pages[index]) == true);
    }
    const math::Vector3d eye = ToVector3d(camera.EyeAnchor);
    const math::Vector3d forward = NormalizeOrFail(ToVector3d(camera.TargetAnchor) - eye);
    const math::Vector3d right = NormalizeOrFail(math::Cross(forward, math::Vector3d{0, 1, 0}));
    const math::Vector3d up = math::Cross(right, forward);
    const float64 halfFov = static_cast<float64>(camera.VerticalFovRadians) * 0.5;
    const float64 tanHalf = math::Sin(halfFov) / math::Cos(halfFov);
    const float64 aspect = static_cast<float64>(WIDTH) / HEIGHT;
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    const int64 firstColumn = int64{layout.FirstPage.X} * layout.CellsPerPage;
    const int64 firstRow = int64{layout.FirstPage.Z} * layout.CellsPerPage;
    Array<uint8> classes;
    REQUIRE(classes.TryResize(usize{WIDTH} * HEIGHT, SKY_CLASS) == true);
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const float64 ndcX = (2 * (x + 0.5)) / WIDTH - 1;
            const float64 ndcY = 1 - (2 * (y + 0.5)) / HEIGHT;
            const math::Vector3d direction = forward + right * (ndcX * tanHalf * aspect) + up * (ndcY * tanHalf);
            float64 nearest = static_cast<float64>(camera.FarMetres);
            bool hasHit = false;
            int64 hitColumn = 0;
            int64 hitRow = 0;
            for (usize index = 0; index < pageCount; ++index)
            {
                const int64 pageColumn = firstColumn + static_cast<int64>(index % layout.PagesX) * layout.CellsPerPage;
                const int64 pageRow = firstRow + static_cast<int64>(index / layout.PagesX) * layout.CellsPerPage;
                const content_terrain::TerrainTileRay ray
                {
                    .OriginTile = {eye.X - static_cast<float64>(pageColumn - anchor.Sample.X) * spacing,
                                   eye.Y + anchor.HeightMetres,
                                   eye.Z - static_cast<float64>(pageRow - anchor.Sample.Z) * spacing},
                    .DirectionTerrain = direction,
                    .MaximumDistanceMetres = nearest,
                };
                content_terrain::TerrainTileHit hit;
                const content_terrain::TerrainTileStatus status =
                    content_terrain::TryRaycastTerrainTile(pages[index].GetTile(), ray, RAY_CELL_BUDGET, hit);
                if (status == content_terrain::TerrainTileStatus::Success && hit.DistanceMetres < nearest)
                {
                    nearest = hit.DistanceMetres;
                    hasHit = true;
                    hitColumn =
                        pageColumn - firstColumn + static_cast<int64>(math::Floor(hit.PositionTile.X / spacing));
                    hitRow = pageRow - firstRow + static_cast<int64>(math::Floor(hit.PositionTile.Z / spacing));
                }
            }
            if (hasHit == true)
            {
                const uint32 patchColumn = static_cast<uint32>(math::Min<int64>(hitColumn / LAGAZUOI_PATCH_CELLS, 3));
                const uint32 patchRow = static_cast<uint32>(math::Min<int64>(hitRow / LAGAZUOI_PATCH_CELLS, 3));
                classes[usize{y} * WIDTH + x] = GetPatchMaterial(patchColumn, patchRow);
            }
        }
    }
    return classes;
}

bool IsNeighbourhoodUniform(const Array<uint8>& classes, uint32 x, uint32 y)
{
    const uint8 centre = classes[usize{y} * WIDTH + x];
    for (uint32 row = y - 1; row <= y + 1; ++row)
    {
        for (uint32 column = x - 1; column <= x + 1; ++column)
        {
            if (classes[usize{row} * WIDTH + column] != centre)
            {
                return false;
            }
        }
    }
    return true;
}

int32 GetChannelDifference(uint8 actual, uint8 expected)
{
    const int32 difference = static_cast<int32>(actual) - static_cast<int32>(expected);
    return difference < 0 ? -difference : difference;
}
} // namespace

TEST_CASE("Static terrain draws the cooked Lagazuoi crop like a CPU ray cast", "[terrain][t2][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);
    CookedFixture fixture;
    REQUIRE(TryCookLagazuoi(LAGAZUOI_PAGE_CELLS, {-1, -1}, fixture) == true);
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .MaterialPhaseSamples = 30 };
    TerrainPatchGrid grid;
    REQUIRE(TryGetTerrainPatchGrid(fixture.Manifest.GetLayout(), mesh, grid) == TerrainRenderStatus::Success);
    const usize patches = usize{grid.PatchesX} * grid.PatchesZ;

    StaticArray<SolidTexture, MATERIAL_COUNT> textures{};
    StaticArray<TerrainMaterialTexture, MATERIAL_COUNT> materials{};
    for (usize index = 0; index < MATERIAL_COUNT; ++index)
    {
        textures[index] = CreateSolidTexture(owner.Device, MATERIAL_COLORS[index]);
        materials[index] =
        {
            .MaterialId = static_cast<uint16>(index + 1),
            .Albedo = textures[index].View,
            .RepeatMetres = 50,
        };
    }
    // One material per patch, so the image's material classes name the patch each pixel sees.
    Array<content_terrain::TerrainPatchPalette> palettes;
    Array<content_terrain::TerrainMaterialWeights> weights;
    REQUIRE(palettes.TryResize(patches) == true);
    content_terrain::TerrainMaterialWeights solid;
    solid.Channels[0] = content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE;
    REQUIRE(weights.TryResize(patches * grid.VerticesPerPatch, solid) == true);
    for (uint32 row = 0; row < grid.PatchesZ; ++row)
    {
        for (uint32 column = 0; column < grid.PatchesX; ++column)
        {
            content_terrain::TerrainPatchPalette& palette = palettes[usize{row} * grid.PatchesX + column];
            palette.MaterialIds = {content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE};
            palette.MaterialIds[0] = static_cast<uint16>(GetPatchMaterial(column, row) + 1);
            palette.Count = 1;
        }
    }

    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);
    const TerrainRenderAnchor anchor{ .Sample = {0, 0}, .HeightMetres = ANCHOR_HEIGHT_METRES };
    const TerrainRevisionInput input
    {
        .ManifestBytes = fixture.Revision.GetManifestBytes(),
        .PagePackBytes = fixture.Revision.GetPagePackBytes(),
        .Anchor = anchor,
        .Mesh = mesh,
        .Materials = {materials.GetData(), materials.GetSize()},
        .Palettes = palettes.AsView(),
        .SampleWeights = weights.AsView(),
    };
    REQUIRE(renderer.TryLoadRevision(owner.Device, input) == TerrainRenderStatus::Success);
    const TerrainRenderStatistics statistics = renderer.GetStatistics();
    CHECK(statistics.Pages == 4);
    CHECK(statistics.Patches == 16);
    CHECK(statistics.Palettes == MATERIAL_COUNT);
    CHECK(statistics.Triangles == usize{16} * LAGAZUOI_PATCH_CELLS * LAGAZUOI_PATCH_CELLS * 2);
    CHECK(statistics.IndexBytes == usize{grid.IndicesPerPatch} * sizeof(uint16));
    CHECK(statistics.VertexBytes == 16 * usize{grid.VerticesPerPatch} * TERRAIN_VERTEX_STRIDE_BYTES);

    // Record without a view is not ready; a rejected revision keeps the loaded one.
    CHECK(renderer.Record(owner.Device) == TerrainRenderStatus::NotReady);
    TerrainRevisionInput broken = input;
    broken.SampleWeights = {weights.GetData(), weights.GetSize() - 1};
    CHECK(renderer.TryLoadRevision(owner.Device, broken) == TerrainRenderStatus::PaletteMismatch);
    CHECK(renderer.GetStatistics().Patches == statistics.Patches);

    const PerspectiveCamera camera
    {
        .EyeAnchor = {40, 520, 720},
        .TargetAnchor = {0, 0, -40},
        .VerticalFovRadians = 0.9F,
        .NearMetres = 10,
        .FarMetres = 4000,
    };
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt(camera.EyeAnchor, camera.TargetAnchor, {0, 1, 0}, view) == math::MathStatus::Success);
    REQUIRE(math::TryPerspectiveReverseZ(camera.VerticalFovRadians,
                                         static_cast<float32>(WIDTH) / HEIGHT,
                                         camera.NearMetres,
                                         camera.FarMetres,
                                         projection) == math::MathStatus::Success);
    REQUIRE(renderer.TrySetView(owner.Device,
                                {
                                    .AnchorToClip = projection * view,
                                    .SunDirectionWorld = {0, 1, 0},
                                    .SunColor = {0, 0, 0},
                                    .AmbientColor = {1, 1, 1},
                                }) == TerrainRenderStatus::Success);
    const Array<uint8> pixels = RenderAndRead(owner, renderer);
    const Array<uint8> classes = CastOracle(fixture, anchor, camera);

    usize compared = 0;
    usize terrain = 0;
    usize sky = 0;
    usize mismatches = 0;
    for (uint32 y = 1; y + 1 < HEIGHT; ++y)
    {
        for (uint32 x = 1; x + 1 < WIDTH; ++x)
        {
            if (IsNeighbourhoodUniform(classes, x, y) == false)
            {
                continue;
            }
            const uint8 expectedClass = classes[usize{y} * WIDTH + x];
            const StaticArray<uint8, CHANNELS> expected = expectedClass == SKY_CLASS
                                                              ? StaticArray<uint8, CHANNELS>{{0, 0, 0, 255}}
                                                              : MATERIAL_COLORS[expectedClass];
            const usize pixel = (usize{y} * WIDTH + x) * CHANNELS;
            bool isMatch = true;
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                isMatch = isMatch &&
                          GetChannelDifference(pixels[pixel + channel], expected[channel]) <= EXACT_COLOR_TOLERANCE;
            }
            if (isMatch == false && mismatches < 8)
            {
                UNSCOPED_INFO("pixel " << x << "," << y << " class " << int32{expectedClass} << " got "
                                       << int32{pixels[pixel]} << "," << int32{pixels[pixel + 1]} << ","
                                       << int32{pixels[pixel + 2]});
            }
            mismatches += isMatch == true ? 0 : 1;
            ++compared;
            terrain += expectedClass == SKY_CLASS ? 0 : 1;
            sky += expectedClass == SKY_CLASS ? 1 : 0;
        }
    }
    CAPTURE(compared, terrain, sky);
    CHECK(mismatches == 0);
    // The view must show most of the crop and some sky for the comparison to cover depth and silhouettes.
    CHECK(terrain > usize{WIDTH} * HEIGHT / 3);
    CHECK(sky > usize{WIDTH} * HEIGHT / 20);
    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}

TEST_CASE("Static terrain blends a two-material palette along its weight ramp", "[terrain][t2][gpu]")
{
    DeviceOwner owner;
    REQUIRE_PORTABLE_RASTER(owner);
    // One flat 5-cell page of 2 m cells: material weights 51 * column sum exactly to 255 on every sample.
    constexpr uint32 CELLS = 5;
    constexpr float32 SIDE_METRES = 10;
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.PagesX = 1;
    layout.PagesZ = 1;
    layout.CellsPerPage = CELLS;
    layout.SpacingMetres = 2;
    Array<float32> field;
    REQUIRE(field.TryResize(usize{CELLS + 1} * (CELLS + 1), 0) == true);
    CookedFixture fixture;
    REQUIRE(TryCookField(layout, field.AsView(), fixture) == true);

    const StaticArray<uint8, CHANNELS> red{{255, 0, 0, 255}};
    const StaticArray<uint8, CHANNELS> blue{{0, 0, 255, 255}};
    StaticArray<SolidTexture, 2> textures{
        {CreateSolidTexture(owner.Device, red), CreateSolidTexture(owner.Device, blue)}};
    const StaticArray<TerrainMaterialTexture, 2> materials{{
        { .MaterialId = 7, .Albedo = textures[0].View, .RepeatMetres = 4 },
        { .MaterialId = 9, .Albedo = textures[1].View, .RepeatMetres = 4 },
    }};
    content_terrain::TerrainPatchPalette palette;
    palette.MaterialIds = {7, 9, content_terrain::TERRAIN_MATERIAL_NONE, content_terrain::TERRAIN_MATERIAL_NONE};
    palette.Count = 2;
    StaticArray<content_terrain::TerrainMaterialWeights, usize{CELLS + 1} * (CELLS + 1)> weights{};
    for (usize sample = 0; sample < weights.GetSize(); ++sample)
    {
        const uint8 blueWeight = static_cast<uint8>(51 * (sample % (CELLS + 1)));
        weights[sample].Channels[0] = static_cast<uint8>(content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE - blueWeight);
        weights[sample].Channels[1] = blueWeight;
    }

    RendererOwner rendererOwner(owner.Device);
    TerrainStaticRenderer& renderer = rendererOwner.Renderer;
    CreateRenderer(owner.Device, renderer);
    REQUIRE(renderer.TryLoadRevision(owner.Device,
                                     {
                                         .ManifestBytes = fixture.Revision.GetManifestBytes(),
                                         .PagePackBytes = fixture.Revision.GetPagePackBytes(),
                                         .Mesh = { .CellsPerPatch = CELLS, .MaterialPhaseSamples = CELLS },
                                         .Materials = {materials.GetData(), materials.GetSize()},
                                         .Palettes = {&palette, 1},
                                         .SampleWeights = {weights.GetData(), weights.GetSize()},
                                     }) == TerrainRenderStatus::Success);
    // Straight down with north (-Z) up: image columns follow +X and image rows follow +Z.
    const float32 half = SIDE_METRES * 0.5F;
    math::Matrix4 view;
    math::Matrix4 projection;
    REQUIRE(math::TryLookAt({half, 100, half}, {half, 0, half}, {0, 0, -1}, view) == math::MathStatus::Success);
    REQUIRE(math::TryOrthographicReverseZ(-half, half, -half, half, 1, 200, projection) == math::MathStatus::Success);
    REQUIRE(renderer.TrySetView(owner.Device, { .AnchorToClip = projection * view }) == TerrainRenderStatus::Success);
    const Array<uint8> pixels = RenderAndRead(owner, renderer);

    usize mismatches = 0;
    for (uint32 y = 0; y < HEIGHT; ++y)
    {
        for (uint32 x = 0; x < WIDTH; ++x)
        {
            const float64 blueFraction = (x + 0.5) / WIDTH;
            const uint8 expectedRed = static_cast<uint8>(math::Floor(255 * (1 - blueFraction) + 0.5));
            const uint8 expectedBlue = static_cast<uint8>(math::Floor(255 * blueFraction + 0.5));
            const usize pixel = (usize{y} * WIDTH + x) * CHANNELS;
            const bool isMatch = GetChannelDifference(pixels[pixel], expectedRed) <= BLEND_TOLERANCE &&
                                 pixels[pixel + 1] == 0 &&
                                 GetChannelDifference(pixels[pixel + 2], expectedBlue) <= BLEND_TOLERANCE;
            if (isMatch == false && mismatches < 8)
            {
                UNSCOPED_INFO("pixel " << x << "," << y << " got " << int32{pixels[pixel]} << ","
                                       << int32{pixels[pixel + 1]} << "," << int32{pixels[pixel + 2]});
            }
            mismatches += isMatch == true ? 0 : 1;
        }
    }
    CHECK(mismatches == 0);
    renderer.Destroy(owner.Device);
    for (SolidTexture& texture : textures)
    {
        DestroySolidTexture(owner.Device, texture);
    }
}
