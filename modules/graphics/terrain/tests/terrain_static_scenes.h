#pragma once

// T2 acceptance scenes shared by the native GPU suite (terrain_static_renderer_tests.cpp) and the installed-SDK
// browser consumer (tests/sdk_consumer/terrain_static.cpp): the cooked Lagazuoi crop with its per-pixel CPU ray-cast
// oracle, and a two-material palette ramp with its analytic oracle. The scene builders are device independent. Each
// runner drives the device its own way (blocking natively, one stage per frame in the browser) and both compare
// the same image against the same oracle.

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

#include "terrain_test_fixtures.h"
#include <ludus/graphics/terrain/terrain_static_renderer.h>

namespace ludus::graphics::terrain::testing
{
/// Image width of both scenes.
inline constexpr foundation::uint32 SCENE_WIDTH = 160;
/// Image height of both scenes.
inline constexpr foundation::uint32 SCENE_HEIGHT = 120;
/// Rgba8Unorm bytes per pixel.
inline constexpr foundation::usize SCENE_CHANNELS = 4;
/// Bytes of one tightly packed image row.
inline constexpr foundation::usize SCENE_ROW_BYTES = foundation::usize{SCENE_WIDTH} * SCENE_CHANNELS;
/// Bytes of one image.
inline constexpr foundation::usize SCENE_IMAGE_BYTES = SCENE_ROW_BYTES * SCENE_HEIGHT;
/// Materials of the Lagazuoi scene; also the oracle's sky class.
inline constexpr foundation::usize LAGAZUOI_MATERIAL_COUNT = 4;
/// Materials of the blend scene.
inline constexpr foundation::usize BLEND_MATERIAL_COUNT = 2;
/// Mismatching pixels each comparison records for diagnostics.
inline constexpr foundation::usize SCENE_REPORTED_MISMATCHES = 8;
/// Fields of one recorded mismatch: x, y, then the device's red, green and blue.
inline constexpr foundation::usize SCENE_MISMATCH_FIELDS = 5;

/// One 8-bit RGBA color.
using SceneColor = foundation::StaticArray<foundation::uint8, SCENE_CHANNELS>;

/// The solid albedo of each Lagazuoi material, MaterialId = index + 1.
extern const foundation::StaticArray<SceneColor, LAGAZUOI_MATERIAL_COUNT> LAGAZUOI_MATERIAL_COLORS;
/// The solid albedos of the blend scene's two materials.
extern const foundation::StaticArray<SceneColor, BLEND_MATERIAL_COUNT> BLEND_MATERIAL_COLORS;
/// Material IDs of the blend scene's two materials.
extern const foundation::StaticArray<foundation::uint16, BLEND_MATERIAL_COUNT> BLEND_MATERIAL_IDS;

/// The cooked inputs, palettes, weights and camera of one scene. Material textures are the runner's: one 1x1 solid
/// texture per entry of the scene's color table, with the scene's material IDs and repeat lengths.
struct TerrainScene final
{
    /// Cooked revision and decoded manifest.
    CookedFixture Fixture;
    /// Patch layout passed to TryLoadRevision.
    TerrainPatchMeshLayout Mesh{};
    /// Render anchor passed to TryLoadRevision.
    TerrainRenderAnchor Anchor{};
    /// One palette per patch, in revision patch order.
    foundation::Array<content::terrain::TerrainPatchPalette> Palettes;
    /// Per-patch sample weights, in revision patch order.
    foundation::Array<content::terrain::TerrainMaterialWeights> Weights;
    /// Patch-major finest cells of the stitched test scene.
    foundation::Array<foundation::uint8> Holes;
    /// Metres covered by one texture repeat, for every material of the scene.
    foundation::float32 RepeatMetres = 1;
    /// Anchor-relative view-projection for TrySetView (reverse Z; clear depth to 0 and compare Greater).
    foundation::math::Matrix4 AnchorToClip{};
};

/// Outcome of comparing a device image with a scene oracle.
struct SceneComparison final
{
    /// Pixels compared.
    foundation::usize Compared = 0;
    /// Compared pixels the oracle classifies as terrain (Lagazuoi only).
    foundation::usize Terrain = 0;
    /// Compared pixels the oracle classifies as sky (Lagazuoi only).
    foundation::usize Sky = 0;
    /// Compared pixels outside the scene's tolerance.
    foundation::usize Mismatches = 0;
    /// The first mismatching pixels, as x, y, then the device's red, green and blue.
    foundation::StaticArray<foundation::StaticArray<foundation::uint32, SCENE_MISMATCH_FIELDS>,
                            SCENE_REPORTED_MISMATCHES>
        Reported{};
};

/// Cook the Lagazuoi crop into 2x2 pages of 30 cells, one material per 15-cell patch, with a close oblique camera.
[[nodiscard]] bool TryBuildLagazuoiScene(TerrainScene& outScene) noexcept;

/// 20-cell pages, selected strides 1,1,2,4. A hole removes two triangles, stitching removes ten and five.
inline constexpr foundation::usize STITCH_TRIANGLES = 798 + 790 + 195 + 50;
/// Sweep a quantized seam at three grazing angles before and after editing one patch interior.
inline constexpr foundation::usize STITCH_ANGLES = 3;
inline constexpr foundation::usize STITCH_FRAMES = 2 * STITCH_ANGLES;
inline constexpr foundation::StaticArray<foundation::float32, STITCH_ANGLES> STITCH_HEIGHTS_METRES{4, 8, 16};
/// The camera frames the entire cut. The outer edges and opening stay at height zero.
[[nodiscard]] bool TryBuildStitchScene(foundation::usize frame, TerrainScene& outScene) noexcept;
/// A seventh view crops to the last two patches, keeping the resident revision.
inline constexpr foundation::usize STITCH_VIEWS = STITCH_FRAMES + 1;
inline constexpr foundation::usize STITCH_PAGES = 4;
inline constexpr foundation::StaticArray<foundation::uint16, STITCH_PAGES> STITCH_IDS{1, 2, 3, 4};

/// Bounded test candidate. Only valid between publication and the next view change.
struct TerrainCutReplay final
{
    rhi::BufferHandle Vertices{};
    rhi::BufferHandle Indices{};
    foundation::uint32 IndexCount = 0;
    foundation::uint32 VertexCount = 0;

    [[nodiscard]] bool
    TryPrepare(rhi::DeviceHandle device, const TerrainStaticRenderer& renderer, const TerrainScene& scene) noexcept;
    [[nodiscard]] TerrainRenderStatus Record(rhi::DeviceHandle device,
                                             const TerrainStaticRenderer& renderer) const noexcept;
    void Destroy(rhi::DeviceHandle device) noexcept;

    /// Reference for grouped draws: record the published cut as one direct draw per patch, in selection order.
    [[nodiscard]] static TerrainRenderStatus RecordPatches(rhi::DeviceHandle device,
                                                           const TerrainStaticRenderer& renderer) noexcept;
    /// Prepare later cuts as a device without indirect draw offsets does.
    static void DisableCommands(TerrainStaticRenderer& inoutRenderer) noexcept;
};

/// Each patch uses a distinct material channel to identify ownership, except the analytical hole.
[[nodiscard]] SceneComparison CompareStitchImage(foundation::BorrowedView<const foundation::uint8> pixels,
                                                 bool isSparse = false) noexcept;

/// Nearest-hit material class (or LAGAZUOI_MATERIAL_COUNT for sky) of every pixel centre, ray cast on the CPU
/// through each decoded page of the scene; row-major from the top-left pixel.
[[nodiscard]] bool TryCastLagazuoiOracle(const TerrainScene& scene,
                                         foundation::Array<foundation::uint8>& outClasses) noexcept;

/// Compare a device image (top row first, Rgba8Unorm) with the Lagazuoi oracle. Pixels whose 3x3 neighbourhood
/// mixes oracle classes are skipped, so silhouettes and patch seams need not land on the same pixel.
[[nodiscard]] SceneComparison CompareLagazuoiImage(foundation::BorrowedView<const foundation::uint8> pixels,
                                                   foundation::BorrowedView<const foundation::uint8> classes) noexcept;

/// Cook one flat 5-cell page whose two-material weights ramp linearly from west to east, viewed straight down.
[[nodiscard]] bool TryBuildBlendScene(TerrainScene& outScene) noexcept;

/// Compare a device image with the blend scene's analytic west-to-east ramp from red to blue.
[[nodiscard]] SceneComparison CompareBlendImage(foundation::BorrowedView<const foundation::uint8> pixels) noexcept;
} // namespace ludus::graphics::terrain::testing
