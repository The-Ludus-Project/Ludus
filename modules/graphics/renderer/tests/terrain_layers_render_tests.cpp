// Layered terrain pixels against the double-precision oracle of terrain_layers_oracle.h. The base-colour, normal and
// roughness debug views make each blended term directly readable. The installed-SDK browser consumer draws the same
// scenes (tests/sdk_consumer/terrain_layers.cpp).

#include "internal/readback.h"
#include "renderer_clustered_authored_debug.h"
#include "renderer_clustered_authored_debug_shadow.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"
#include "terrain_layers_oracle.h"

#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/texture_mip_chain.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstdlib>

#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing::terrain_layers;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;
using Status = rhi::RasterStatus;

constexpr uint64 TIMEOUT_NANOSECONDS = 30 * timing::NANOSECONDS_PER_SECOND;

[[nodiscard]] Tile MakeTile(uint32 seed, float64 repeatMetres)
{
    Tile tile;
    REQUIRE(TryMakeTile(seed, repeatMetres, 1, false, true, tile) == true);
    return tile;
}

void BuildControl(Terrain& inoutTerrain, const uint8 (&palettes)[PATCHES_X][LUDUS_TERRAIN_LAYER_CHANNELS])
{
    REQUIRE(TryBuildControl(inoutTerrain, palettes) == true);
}

[[nodiscard]] Terrain MakeTerrain(bool isNeutral = false)
{
    Terrain terrain;
    REQUIRE(TryMakeTerrain(isNeutral, terrain) == true);
    return terrain;
}

[[nodiscard]] bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

/// One device and renderer. Each capture draws one face of one terrain through a debug view.
class TerrainScene final
{
public:
    TerrainScene()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.RequiredProfile.Raster.MinBindings = rr::CLUSTERED_AUTHORED_BINDING_COUNT;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, mDevice, mSurface, &failure);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        REQUIRE(mRenderer.Initialize(mDevice, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
                Status::Ready);
        REQUIRE(mRenderer.InitializeViews(shaders::renderer_composite::Vertex(),
                                          shaders::renderer_composite::Fragment()) == Status::Ready);
        REQUIRE(mRenderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                             shaders::renderer_output::Fragment(),
                                             shaders::renderer_shadow::Fragment()) == Status::Ready);
        REQUIRE(IsAccepted(mRenderer.PrewarmLitProgram(shaders::renderer_clustered_authored_debug::Vertex(),
                                                       shaders::renderer_clustered_authored_debug::Fragment(),
                                                       shaders::renderer_clustered_authored_debug_shadow::Fragment(),
                                                       mProgram)));
        wait(mProgram);
        REQUIRE(rhi::CreateTexture(mDevice, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba16Float, true}, {}, mTarget) ==
                Status::Ready);
        rr::ViewMapping mapping;
        REQUIRE(rr::ResolveViewMapping({static_cast<float32>(WIDTH), static_cast<float32>(HEIGHT)},
                                       {0, 0, WIDTH, HEIGHT},
                                       WIDTH,
                                       HEIGHT,
                                       mapping) == Status::Ready);
        // Debug views undo this curve, so the captured bytes are the authored display values.
        rr::LightingOutput output;
        output.Curve = rr::ToneCurve::PbrNeutral;
        REQUIRE(IsAccepted(mRenderer.PrepareLightingPresentation(mTarget, mapping, output, mOutput)));
        wait(mOutput);
    }
    ~TerrainScene()
    {
        mRenderer.Reset();
        rhi::Shutdown();
    }
    TerrainScene(const TerrainScene&) = delete;
    TerrainScene& operator=(const TerrainScene&) = delete;

    void Upload(const Terrain& terrain)
    {
        const uint32 atlasHeight = format::GetTerrainAtlasHeight(LAYERS);
        Array<uint8> atlas;
        for (usize map = 0; map < ATLASES; ++map)
        {
            REQUIRE(TryBuildAtlas(terrain, map, atlas) == true);
            createTexture(atlas,
                          LUDUS_TERRAIN_LAYER_ATLAS_WIDTH,
                          atlasHeight,
                          map == 0 ? rhi::RasterFormat::Rgba8Srgb : rhi::RasterFormat::Rgba8Unorm,
                          rr::CountRgba8MipLevels(LUDUS_TERRAIN_LAYER_ATLAS_WIDTH, atlasHeight),
                          mMaps[map]);
        }
        createTexture(terrain.Control,
                      format::GetTerrainControlWidth(DIMENSIONS),
                      format::GetTerrainControlHeight(DIMENSIONS),
                      rhi::RasterFormat::Rgba8Unorm,
                      1,
                      mMaps[ATLASES]);
    }

    [[nodiscard]] rr::LitMaterialDescription Describe(const Terrain& terrain, rr::MaterialDebugView view) const
    {
        return MakeMaterial(terrain, mMaps, mCluster, view);
    }

    [[nodiscard]] Status CreateMaterial(const rr::LitMaterialDescription& description)
    {
        rr::MaterialVersion material;
        rr::LightSelection selected;
        return mRenderer.CreateLitMaterial(mProgram, description, material, selected);
    }

    void Capture(const Terrain& terrain, const Face& face, rr::MaterialDebugView view, Array<uint8>& outImage)
    {
        const FaceMesh vertices = MakeFaceMesh(face);
        rr::MeshDescription geometry{vertices.Positions.GetData(),
                                     vertices.Positions.GetSize(),
                                     vertices.Indices.GetData(),
                                     vertices.Indices.GetSize()};
        geometry.Normals = vertices.Normals.GetData();
        geometry.Texcoords = vertices.Uvs.GetData();
        rr::Mesh mesh;
        REQUIRE(mRenderer.CreateMesh(geometry, mesh) == Status::Ready);
        rr::MaterialVersion material;
        rr::LightSelection selected;
        REQUIRE(IsAccepted(mRenderer.CreateLitMaterial(mProgram, Describe(terrain, view), material, selected)));
        wait(material);
        rr::SceneItem item;
        item.Geometry = mesh;
        item.Surface = material;
        item.SourceId = 1;
        rr::Snapshot snapshot;
        REQUIRE(mRenderer.CreateSnapshot(&item, 1, snapshot) == Status::Ready);
        rr::PreparedView prepared;
        rr::ViewReport report;
        REQUIRE(IsAccepted(mRenderer.PrepareView(snapshot, MakeFaceView(face), prepared, report)));
        wait(prepared);
        REQUIRE(rhi::BeginFrame(mDevice, mSurface) == rhi::DeviceStatus::Ready);
        rhi::RasterPassDescription pass;
        pass.Color = mTarget;
        REQUIRE(mRenderer.DrawView(prepared, pass) == Status::Ready);
        REQUIRE(mRenderer.DrawLightingPresentation(mOutput) == Status::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(mDevice, completion) == Status::Ready);
        REQUIRE(outImage.TryResize(IMAGE_BYTES) == true);
        REQUIRE(rhi::backend::ReadHeadlessPixels({outImage.GetData(), IMAGE_BYTES}) == true);
        REQUIRE(mRenderer.Release(prepared) == Status::Ready);
        REQUIRE(mRenderer.Release(snapshot) == Status::Ready);
        REQUIRE(mRenderer.Release(material) == Status::Ready);
        REQUIRE(mRenderer.Release(mesh) == Status::Ready);
    }

    /// Captures base colour, normal and roughness and compares every pixel with the oracle.
    void Check(const Terrain& terrain, const Face& face)
    {
        for (const rr::MaterialDebugView view :
             {rr::MaterialDebugView::BaseColor, rr::MaterialDebugView::NormalWorld, rr::MaterialDebugView::Roughness})
        {
            Array<uint8> image;
            Capture(terrain, face, view, image);
            const FaceComparison comparison = CompareFace(terrain, face, view, image);
            CAPTURE(static_cast<uint32>(view), terrain.Lod, face.HalfWidth);
            CHECK(comparison.Largest <= GetTolerance(view));
            CHECK(comparison.HasVariation == true);
        }
    }

private:
    template <typename Handle>
    void wait(const Handle& handle)
    {
        const uint64 start = timing::NowTicks();
        Status status = mRenderer.GetStatus(handle);
        while (status == Status::Pending && timing::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = mRenderer.GetStatus(handle);
        }
        REQUIRE(status == Status::Ready);
    }

    void createTexture(const Array<uint8>& bytes,
                       uint32 width,
                       uint32 height,
                       rhi::RasterFormat textureFormat,
                       uint32 levels,
                       rhi::TextureHandle& inoutTexture)
    {
        if (rhi::IsNull(inoutTexture) == false)
        {
            REQUIRE(rhi::Destroy(mDevice, inoutTexture) == Status::Ready);
        }
        rr::Rgba8MipChain chain;
        REQUIRE(rr::BuildRgba8MipChain(
                    {bytes.GetData(), bytes.GetSize(), usize{width} * CHANNELS, width, height, textureFormat},
                    levels,
                    chain) == Status::Ready);
        rhi::TextureDescription description{width, height, textureFormat};
        description.MipLevels = chain.LevelCount;
        Status status = rhi::CreateTexture(
            mDevice,
            description,
            {{chain.Bytes.GetData(), chain.Bytes.GetSize()}, 0, {chain.Mips.GetData(), chain.Mips.GetSize()}},
            inoutTexture);
        const uint64 start = timing::NowTicks();
        while (status == Status::Pending && timing::NowTicks() - start < TIMEOUT_NANOSECONDS)
        {
            threading::YieldThread();
            status = rhi::GetStatus(mDevice, inoutTexture);
        }
        REQUIRE(status == Status::Ready);
    }

    rhi::DeviceHandle mDevice{};
    rhi::SurfaceHandle mSurface{};
    rr::Renderer mRenderer;
    rr::MaterialProgram mProgram;
    rr::LightClusterDescription mCluster;
    rhi::TextureHandle mMaps[ATLASES + 1]{};
    rhi::TextureHandle mTarget{};
    rr::Presentation mOutput;
};

[[nodiscard]] int32 GetLargestDifference(const Array<uint8>& first, const Array<uint8>& second)
{
    REQUIRE(first.GetSize() == second.GetSize());
    int32 largest = 0;
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        largest = math::Max(largest, std::abs(int32{first[index]} - int32{second[index]}));
    }
    return largest;
}
} // namespace

TEST_CASE("Layered terrain blends known mixes, macro tint and bed colour", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    scene.Check(terrain, {});

    // The weights follow the mesh's own UVs; the tiles stay anchored to world metres.
    Face mirrored;
    mirrored.IsUvMirrored = true;
    scene.Check(terrain, mirrored);
}

TEST_CASE("Layered terrain keeps the surface normal under neutral tiles", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain(true);
    scene.Upload(terrain);
    Face face;
    face.Normal = Normalized({0.35, 0.8, -0.2});
    Array<uint8> image;
    scene.Capture(terrain, face, rr::MaterialDebugView::NormalWorld, image);
    const float64 normal[RGB]{face.Normal.X, face.Normal.Y, face.Normal.Z};
    int32 largest = 0;
    for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
    {
        for (usize channel = 0; channel < RGB; ++channel)
        {
            largest = math::Max(
                largest,
                std::abs(int32{image[pixel * CHANNELS + channel]} - int32{Quantize(normal[channel] * 0.5 + 0.5)}));
        }
    }
    // An 8-bit normal map stores zero as 128, a tilt of 0.2 degrees per axis.
    CHECK(largest <= 1);
}

TEST_CASE("Layered terrain projects cliffs on every signed axis", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    struct Axis final
    {
        const char* Name = "";
        math::Vector3d Right{};
        math::Vector3d Up{};
        math::Vector3d Normal{};
    };
    for (const Axis& axis : {Axis{"+X", {0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
                             Axis{"-X", {0, 0, 1}, {0, 1, 0}, {-1, 0, 0}},
                             Axis{"+Y", {1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
                             Axis{"-Y", {1, 0, 0}, {0, 0, 1}, {0, -1, 0}},
                             Axis{"+Z", {1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
                             Axis{"-Z", {-1, 0, 0}, {0, 1, 0}, {0, 0, -1}}})
    {
        INFO(axis.Name);
        Face face;
        face.Right = axis.Right;
        face.Up = axis.Up;
        face.Center = {0.3, -0.2, 0.7};
        face.Normal = axis.Normal;
        scene.Check(terrain, face);
        // A leaning normal blends all three planes.
        face.Normal = Normalized(axis.Normal + axis.Right * 0.7 + axis.Up * 0.55);
        scene.Check(terrain, face);
    }
}

TEST_CASE("Layered terrain matches its tiles through every mip and the far mean", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    for (uint32 level = 0; level < LEVELS; ++level)
    {
        terrain.Lod = static_cast<float32>(level);
        scene.Check(terrain, {});
    }
    // The footprint selects the level: from one texel per pixel, between levels and past the last filtered one.
    terrain.Lod = -1;
    constexpr float64 NEAREST_HALF_WIDTH = 0.25;
    constexpr usize DISTANCES = 10;
    constexpr float64 STEP = 2.7;
    float64 halfWidth = NEAREST_HALF_WIDTH;
    for (usize distance = 0; distance < DISTANCES; ++distance)
    {
        CAPTURE(halfWidth);
        Face face;
        face.HalfWidth = halfWidth;
        scene.Check(terrain, face);
        halfWidth *= STEP;
    }
}

TEST_CASE("Layered terrain is continuous where neighbours store a layer in other channels",
          "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    Face face;
    face.Normal = Normalized({0.4, 0.8, 0.3});
    for (const rr::MaterialDebugView view :
         {rr::MaterialDebugView::BaseColor, rr::MaterialDebugView::NormalWorld, rr::MaterialDebugView::Roughness})
    {
        CAPTURE(static_cast<uint32>(view));
        BuildControl(terrain, PALETTES);
        scene.Upload(terrain);
        Array<uint8> reordered;
        scene.Capture(terrain, face, view, reordered);
        BuildControl(terrain, {{1, 2, 3, 4}, {1, 2, 3, 4}});
        scene.Upload(terrain);
        Array<uint8> aligned;
        scene.Capture(terrain, face, view, aligned);
        CHECK(GetLargestDifference(reordered, aligned) <= 1);
    }
}

TEST_CASE("Layered terrain keeps its texture through an origin rebase", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    Face face;
    face.Normal = Normalized({0.5, 0.7, 0.4});
    Array<uint8> before;
    scene.Capture(terrain, face, rr::MaterialDebugView::BaseColor, before);

    // The same ground after the World origin moves by the offset the material now carries.
    const math::Vector3d offset{17.25, -3.5, 40.75};
    terrain.OriginWorld = offset;
    Face moved = face;
    moved.Center = face.Center - offset;
    Array<uint8> after;
    scene.Capture(terrain, moved, rr::MaterialDebugView::BaseColor, after);
    CHECK(GetLargestDifference(before, after) <= 1);

    // Without the offset the ground swims.
    terrain.OriginWorld = {};
    scene.Capture(terrain, moved, rr::MaterialDebugView::BaseColor, after);
    CHECK(GetLargestDifference(before, after) > CODE_TOLERANCE);
}

TEST_CASE("Layered terrain keeps a broad colour feature from close to distant and grazing views",
          "[renderer][gpu][terrain-layers]")
{
    // The baseline of the near-to-far check: a macro tint over high-contrast tiles. Two materials share the ground, a
    // darker reddish band crosses the patch edge, and the tiles average to grey. Each view shows the whole terrain, so
    // only the tiles' size on screen changes. The band and its surroundings must keep one scene-linear colour.
    TerrainScene scene;
    Terrain terrain;
    terrain.Tiles[0] = MakeTile(1, 1);
    terrain.Tiles[1] = MakeTile(2, 1.5);
    terrain.Tiles[2] = MakeTile(3, 1);
    terrain.Tiles[3] = MakeTile(4, 1);
    constexpr usize CHECK_TEXELS = 16;
    for (Tile& tile : terrain.Tiles)
    {
        for (usize texel = 0; texel < TILE_BYTES / CHANNELS; ++texel)
        {
            const bool isLight = ((texel % TILE / CHECK_TEXELS + texel / TILE / CHECK_TEXELS) & 1) == 0;
            for (usize channel = 0; channel < RGB; ++channel)
            {
                tile.Color[texel * CHANNELS + channel] = isLight == true ? 230 : 25;
            }
        }
        const float64 mean = (DecodeSrgb(230 / BYTE) + DecodeSrgb(25 / BYTE)) / 2;
        tile.Mean.Values[0] = mean;
        tile.Mean.Values[1] = mean;
        tile.Mean.Values[2] = mean;
    }
    BuildControl(terrain, PALETTES);
    // Macro texels 3 and 4 meet at the patch edge.
    constexpr uint8 GROUND_TINT[CHANNELS]{110, 128, 90, 255};
    constexpr uint8 BAND_TINT[CHANNELS]{120, 64, 48, 255};
    for (uint32 row = 0; row < DIMENSIONS.MacroHeight; ++row)
    {
        for (uint32 column = 0; column < DIMENSIONS.MacroWidth; ++column)
        {
            const bool isBand = column >= 2 && column <= 5;
            for (usize channel = 0; channel < CHANNELS; ++channel)
            {
                terrain.Control[GetControlOffset(column, format::GetTerrainMacroRow(DIMENSIONS) + row) + channel] =
                    isBand == true ? BAND_TINT[channel] : GROUND_TINT[channel];
            }
        }
    }
    scene.Upload(terrain);

    // Mean scene-linear colour of the pixels between two horizontal terrain coordinates.
    const auto measure = [&](const Array<uint8>& image, float64 begin, float64 end) {
        math::Vector3d sum{};
        float64 count = 0;
        for (usize pixel = 0; pixel < usize{WIDTH} * HEIGHT; ++pixel)
        {
            const float64 u = (static_cast<float64>(pixel % WIDTH) + 0.5) / WIDTH;
            if (u < begin || u >= end)
            {
                continue;
            }
            sum = sum + math::Vector3d{DecodeSrgb(image[pixel * CHANNELS] / BYTE),
                                       DecodeSrgb(image[pixel * CHANNELS + 1] / BYTE),
                                       DecodeSrgb(image[pixel * CHANNELS + 2] / BYTE)};
            count += 1;
        }
        return sum * (1 / count);
    };
    const float64 tileMean = (DecodeSrgb(230 / BYTE) + DecodeSrgb(25 / BYTE)) / 2;
    const auto expect = [&](const uint8(&tint)[CHANNELS]) {
        return math::Vector3d{static_cast<float64>(tint[0]),
                              static_cast<float64>(tint[1]),
                              static_cast<float64>(tint[2])} *
               (tileMean / LUDUS_TERRAIN_MACRO_NEUTRAL);
    };
    // Two percent of full scale: 8-bit output, checks cut by the view's edge and the four-texel tiles of level six.
    constexpr float64 COLOR_TOLERANCE = 0.02;
    constexpr float64 GRAZING_STRETCH = 12;
    for (const float64 stretch : {1.0, GRAZING_STRETCH})
    {
        for (const float64 halfWidth : {4.0, 16.0, 64.0, 256.0, 1024.0, 4096.0})
        {
            CAPTURE(stretch, halfWidth);
            Face face;
            face.HalfWidth = halfWidth;
            face.Stretch = stretch;
            Array<uint8> image;
            scene.Capture(terrain, face, rr::MaterialDebugView::BaseColor, image);
            // The band is flat between the centres of texels 2 and 5, across the patch edge at one half.
            for (const bool isBand : {true, false})
            {
                CAPTURE(isBand);
                const math::Vector3d actual = isBand == true ? measure(image, 0.32, 0.68) : measure(image, 0, 0.18);
                const math::Vector3d expected = isBand == true ? expect(BAND_TINT) : expect(GROUND_TINT);
                CHECK(math::Abs(actual.X - expected.X) <= COLOR_TOLERANCE);
                CHECK(math::Abs(actual.Y - expected.Y) <= COLOR_TOLERANCE);
                CHECK(math::Abs(actual.Z - expected.Z) <= COLOR_TOLERANCE);
            }
        }
    }
}

TEST_CASE("Layered terrain rejects incomplete or incompatible materials", "[renderer][gpu][terrain-layers]")
{
    TerrainScene scene;
    const Terrain terrain = MakeTerrain();
    scene.Upload(terrain);
    const rr::LitMaterialDescription valid = scene.Describe(terrain, rr::MaterialDebugView::None);
    REQUIRE(IsAccepted(scene.CreateMaterial(valid)));

    rr::LitMaterialDescription material = valid;
    material.Surface.Texture = {};
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.SurfaceMap = material.TerrainControlMap;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.TerrainDimensions.CellsZ *= 2;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.TerrainDimensions = {};
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.Surface.Sampler.Filter = rhi::RasterFilter::Nearest;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.CliffRepeatMetres = 1;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.EmissionMap = material.SurfaceMap;
    CHECK(scene.CreateMaterial(material) == Status::InvalidDescription);
    material = valid;
    material.Surface.Alpha = rr::MaterialAlpha::Masked;
    CHECK(scene.CreateMaterial(material) == Status::Unsupported);
    material = valid;
    material.Scattering.Model = format::MaterialModel::Diffuse;
    CHECK(scene.CreateMaterial(material) == Status::Unsupported);
}
