#include "terrain_static_scenes.h"

#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::terrain::testing
{
using namespace foundation;
namespace content_terrain = content::terrain;

namespace
{
constexpr uint8 SKY_CLASS = LAGAZUOI_MATERIAL_COUNT;
constexpr uint32 LAGAZUOI_PAGE_CELLS = 30;
constexpr uint32 LAGAZUOI_PATCH_CELLS = 15;
/// Patches per axis of the 60-cell crop.
constexpr uint32 LAGAZUOI_PATCHES_PER_AXIS = 4;
constexpr uint32 LAGAZUOI_MATERIAL_PHASE_SAMPLES = 30;
constexpr float32 LAGAZUOI_REPEAT_METRES = 50;
constexpr float64 ANCHOR_HEIGHT_METRES = 2500;
constexpr usize RAY_CELL_BUDGET = 4096;
/// Largest 8-bit difference between the device image and an exactly representable expected color.
constexpr int32 EXACT_COLOR_TOLERANCE = 1;
/// Interpolated 8-bit weights and filtering may round once each in the blend scene.
constexpr int32 BLEND_TOLERANCE = 3;
constexpr uint8 OPAQUE = 255;

/// The Lagazuoi camera, anchor-relative: close and oblique, showing most of the crop and some sky.
const math::Vector3 LAGAZUOI_EYE_ANCHOR{40, 520, 720};
const math::Vector3 LAGAZUOI_TARGET_ANCHOR{0, 0, -40};
constexpr float32 LAGAZUOI_VERTICAL_FOV_RADIANS = 0.9F;
constexpr float32 LAGAZUOI_NEAR_METRES = 10;
constexpr float32 LAGAZUOI_FAR_METRES = 4000;

/// The blend page: 5 cells of 2 m, so weights of 51 per column sum exactly to 255 on every sample.
constexpr uint32 BLEND_CELLS = 5;
constexpr float32 BLEND_SPACING_METRES = 2;
constexpr float32 BLEND_SIDE_METRES = BLEND_CELLS * BLEND_SPACING_METRES;
constexpr uint8 BLEND_WEIGHT_STEP = 51;
constexpr float32 BLEND_REPEAT_METRES = 4;
constexpr float32 BLEND_EYE_HEIGHT_METRES = 100;
constexpr float32 BLEND_FAR_METRES = 200;
constexpr uint32 STITCH_CELLS = 20;
constexpr usize STITCH_EDGE_SAMPLES = STITCH_CELLS + 1;
constexpr usize STITCH_PATCH_SAMPLES = STITCH_EDGE_SAMPLES * STITCH_EDGE_SAMPLES;
constexpr uint32 STITCH_WIDTH = STITCH_PAGES * STITCH_CELLS;
constexpr uint32 STITCH_HOLE = 5;
constexpr float32 STITCH_EYE_DISTANCE = 80;

[[nodiscard]] uint8 GetPatchMaterial(uint32 patchColumn, uint32 patchRow) noexcept
{
    return static_cast<uint8>((patchColumn + 2 * patchRow) % LAGAZUOI_MATERIAL_COUNT);
}

[[nodiscard]] math::Vector3d ToVector3d(const math::Vector3& value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

[[nodiscard]] bool TryNormalize(const math::Vector3d& value, math::Vector3d& outUnit) noexcept
{
    const float64 length = math::Length(value);
    if ((length > 0) == false)
    {
        return false;
    }
    outUnit = value * (1 / length);
    return true;
}

[[nodiscard]] int32 GetChannelDifference(uint8 actual, uint8 expected) noexcept
{
    const int32 difference = static_cast<int32>(actual) - static_cast<int32>(expected);
    return difference < 0 ? -difference : difference;
}

[[nodiscard]] bool IsNeighbourhoodUniform(BorrowedView<const uint8> classes, uint32 x, uint32 y) noexcept
{
    const uint8 centre = classes[usize{y} * SCENE_WIDTH + x];
    for (uint32 row = y - 1; row <= y + 1; ++row)
    {
        for (uint32 column = x - 1; column <= x + 1; ++column)
        {
            if (classes[usize{row} * SCENE_WIDTH + column] != centre)
            {
                return false;
            }
        }
    }
    return true;
}

void RecordMismatch(SceneComparison& inoutComparison, uint32 x, uint32 y, const uint8* pixel) noexcept
{
    if (inoutComparison.Mismatches < SCENE_REPORTED_MISMATCHES)
    {
        inoutComparison.Reported[inoutComparison.Mismatches] = {x, y, pixel[0], pixel[1], pixel[2]};
    }
    ++inoutComparison.Mismatches;
}
} // namespace

const StaticArray<SceneColor, LAGAZUOI_MATERIAL_COUNT> LAGAZUOI_MATERIAL_COLORS{{
    {{230, 40, 40, OPAQUE}},
    {{40, 200, 60, OPAQUE}},
    {{50, 80, 220, OPAQUE}},
    {{240, 220, 60, OPAQUE}},
}};
const StaticArray<SceneColor, BLEND_MATERIAL_COUNT> BLEND_MATERIAL_COLORS{{
    {{OPAQUE, 0, 0, OPAQUE}},
    {{0, 0, OPAQUE, OPAQUE}},
}};
const StaticArray<uint16, BLEND_MATERIAL_COUNT> BLEND_MATERIAL_IDS{7, 9};

bool TryBuildLagazuoiScene(TerrainScene& outScene) noexcept
{
    TerrainScene scene;
    if (TryCookLagazuoi(LAGAZUOI_PAGE_CELLS, {-1, -1}, scene.Fixture) == false)
    {
        return false;
    }
    scene.Mesh = { .CellsPerPatch = LAGAZUOI_PATCH_CELLS, .MaterialPhaseSamples = LAGAZUOI_MATERIAL_PHASE_SAMPLES };
    scene.Anchor = { .Sample = {0, 0}, .HeightMetres = ANCHOR_HEIGHT_METRES };
    scene.RepeatMetres = LAGAZUOI_REPEAT_METRES;
    TerrainPatchGrid grid;
    if (TryGetTerrainPatchGrid(scene.Fixture.Manifest.GetLayout(), scene.Mesh, grid) != TerrainRenderStatus::Success ||
        grid.PatchesX != LAGAZUOI_PATCHES_PER_AXIS || grid.PatchesZ != LAGAZUOI_PATCHES_PER_AXIS)
    {
        return false;
    }
    // One material per patch, so the image's material classes name the patch each pixel sees.
    const usize patches = usize{grid.PatchesX} * grid.PatchesZ;
    content_terrain::TerrainMaterialWeights solid;
    solid.Channels[0] = content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE;
    if (scene.Palettes.TryResize(patches) == false ||
        scene.Weights.TryResize(patches * grid.VerticesPerPatch, solid) == false)
    {
        return false;
    }
    for (uint32 row = 0; row < grid.PatchesZ; ++row)
    {
        for (uint32 column = 0; column < grid.PatchesX; ++column)
        {
            content_terrain::TerrainPatchPalette& palette = scene.Palettes[usize{row} * grid.PatchesX + column];
            palette.MaterialIds = {content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE,
                                   content_terrain::TERRAIN_MATERIAL_NONE};
            palette.MaterialIds[0] = static_cast<uint16>(GetPatchMaterial(column, row) + 1);
            palette.Count = 1;
        }
    }
    math::Matrix4 view;
    math::Matrix4 projection;
    if (math::TryLookAt(LAGAZUOI_EYE_ANCHOR, LAGAZUOI_TARGET_ANCHOR, {0, 1, 0}, view) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(LAGAZUOI_VERTICAL_FOV_RADIANS,
                                     static_cast<float32>(SCENE_WIDTH) / SCENE_HEIGHT,
                                     LAGAZUOI_NEAR_METRES,
                                     LAGAZUOI_FAR_METRES,
                                     projection) != math::MathStatus::Success)
    {
        return false;
    }
    scene.AnchorToClip = projection * view;
    outScene = Move(scene);
    return true;
}

bool TryCastLagazuoiOracle(const TerrainScene& scene, Array<uint8>& outClasses) noexcept
{
    const content_terrain::TerrainRevisionLayout& layout = scene.Fixture.Manifest.GetLayout();
    const usize pageCount = scene.Fixture.Manifest.GetPageRecords().GetSize();
    Array<content_terrain::TerrainPage> pages;
    if (pages.TryResize(pageCount) == false)
    {
        return false;
    }
    for (usize index = 0; index < pageCount; ++index)
    {
        if (TryReadFixturePage(scene.Fixture, index, pages[index]) == false)
        {
            return false;
        }
    }
    const math::Vector3d eye = ToVector3d(LAGAZUOI_EYE_ANCHOR);
    math::Vector3d forward;
    math::Vector3d right;
    if (TryNormalize(ToVector3d(LAGAZUOI_TARGET_ANCHOR) - eye, forward) == false ||
        TryNormalize(math::Cross(forward, math::Vector3d{0, 1, 0}), right) == false)
    {
        return false;
    }
    const math::Vector3d up = math::Cross(right, forward);
    const float64 halfFov = static_cast<float64>(LAGAZUOI_VERTICAL_FOV_RADIANS) * 0.5;
    const float64 tanHalf = math::Sin(halfFov) / math::Cos(halfFov);
    const float64 aspect = static_cast<float64>(SCENE_WIDTH) / SCENE_HEIGHT;
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    const int64 firstColumn = int64{layout.FirstPage.X} * layout.CellsPerPage;
    const int64 firstRow = int64{layout.FirstPage.Z} * layout.CellsPerPage;
    const TerrainRenderAnchor& anchor = scene.Anchor;
    Array<uint8> classes;
    if (classes.TryResize(usize{SCENE_WIDTH} * SCENE_HEIGHT, SKY_CLASS) == false)
    {
        return false;
    }
    for (uint32 y = 0; y < SCENE_HEIGHT; ++y)
    {
        for (uint32 x = 0; x < SCENE_WIDTH; ++x)
        {
            const float64 ndcX = (2 * (x + 0.5)) / SCENE_WIDTH - 1;
            const float64 ndcY = 1 - (2 * (y + 0.5)) / SCENE_HEIGHT;
            const math::Vector3d direction = forward + right * (ndcX * tanHalf * aspect) + up * (ndcY * tanHalf);
            float64 nearest = static_cast<float64>(LAGAZUOI_FAR_METRES);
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
                constexpr int64 LAST_PATCH = LAGAZUOI_PATCHES_PER_AXIS - 1;
                const uint32 patchColumn =
                    static_cast<uint32>(math::Min<int64>(hitColumn / LAGAZUOI_PATCH_CELLS, LAST_PATCH));
                const uint32 patchRow =
                    static_cast<uint32>(math::Min<int64>(hitRow / LAGAZUOI_PATCH_CELLS, LAST_PATCH));
                classes[usize{y} * SCENE_WIDTH + x] = GetPatchMaterial(patchColumn, patchRow);
            }
        }
    }
    outClasses = Move(classes);
    return true;
}

SceneComparison CompareLagazuoiImage(BorrowedView<const uint8> pixels, BorrowedView<const uint8> classes) noexcept
{
    SceneComparison comparison;
    if (pixels.GetSize() != SCENE_IMAGE_BYTES || classes.GetSize() != usize{SCENE_WIDTH} * SCENE_HEIGHT)
    {
        comparison.Mismatches = SCENE_IMAGE_BYTES;
        return comparison;
    }
    for (uint32 y = 1; y + 1 < SCENE_HEIGHT; ++y)
    {
        for (uint32 x = 1; x + 1 < SCENE_WIDTH; ++x)
        {
            if (IsNeighbourhoodUniform(classes, x, y) == false)
            {
                continue;
            }
            const uint8 expectedClass = classes[usize{y} * SCENE_WIDTH + x];
            const SceneColor expected =
                expectedClass == SKY_CLASS ? SceneColor{{0, 0, 0, OPAQUE}} : LAGAZUOI_MATERIAL_COLORS[expectedClass];
            const uint8* pixel = pixels.GetDataOrNull() + (usize{y} * SCENE_WIDTH + x) * SCENE_CHANNELS;
            bool isMatch = true;
            for (usize channel = 0; channel < SCENE_CHANNELS; ++channel)
            {
                isMatch = isMatch && GetChannelDifference(pixel[channel], expected[channel]) <= EXACT_COLOR_TOLERANCE;
            }
            if (isMatch == false)
            {
                RecordMismatch(comparison, x, y, pixel);
            }
            ++comparison.Compared;
            comparison.Terrain += expectedClass == SKY_CLASS ? 0 : 1;
            comparison.Sky += expectedClass == SKY_CLASS ? 1 : 0;
        }
    }
    return comparison;
}

bool TerrainCutReplay::TryPrepare(rhi::DeviceHandle device,
                                  const TerrainStaticRenderer& renderer,
                                  const TerrainScene& scene) noexcept
{
    // Keep the ordinary buffers alive. Repack identical page-local vertices into one
    // slice and relocate the actual selected triangle lists without their alignment padding.
    const TerrainStaticRenderer::Revision& revision = renderer.mState.Published;
    constexpr usize VERTICES = STITCH_PATCH_SAMPLES * STITCH_PAGES;
    static_assert(VERTICES <= 65535);
    if (revision.VertexCount != STITCH_PATCH_SAMPLES || revision.Draws.GetSize() != STITCH_PAGES ||
        revision.Palettes.GetSize() != 1 || scene.Weights.GetSize() != VERTICES)
    {
        return false;
    }
    Array<TerrainVertex> vertices;
    Array<uint16> indices;
    if (vertices.TryResize(VERTICES) == false)
    {
        return false;
    }
    const BorrowedView<const uint16> patterns = revision.Detail.GetIndices();
    for (const TerrainLodDraw& draw : revision.Detail.GetDraws())
    {
        const usize base = draw.Patch * STITCH_PATCH_SAMPLES;
        content_terrain::TerrainPage page;
        if (draw.Patch >= STITCH_PAGES || TryReadFixturePage(scene.Fixture, draw.Patch, page) == false ||
            TryPrepareTerrainPatchVertices(scene.Fixture.Manifest.GetLayout(),
                                           page,
                                           0,
                                           0,
                                           scene.Mesh,
                                           scene.Anchor,
                                           {scene.Weights.GetData() + base, STITCH_PATCH_SAMPLES},
                                           {vertices.GetData() + base, STITCH_PATCH_SAMPLES}) !=
                TerrainRenderStatus::Success)
        {
            return false;
        }
        for (usize i = 0; i < draw.IndexCount; ++i)
        {
            const uint16 index = patterns[draw.FirstIndex + i];
            if (index >= STITCH_PATCH_SAMPLES || indices.TryAdd(static_cast<uint16>(base + index)) == false)
            {
                return false;
            }
        }
    }
    VertexCount = VERTICES;
    IndexCount = static_cast<uint32>(indices.GetSize());
    if (IndexCount == 0 || IndexCount != revision.Statistics.Triangles * 3)
    {
        return false;
    }
    // Index16 buffers must be four-byte aligned, but the padding is never drawn.
    if (IndexCount % 2 != 0 && indices.TryAdd(0) == false)
    {
        return false;
    }
    const auto upload = [&](rhi::BufferRole role, const void* data, usize bytes, rhi::BufferHandle& outBuffer) {
        const rhi::RasterStatus status =
            rhi::CreateBuffer(device, {role, bytes}, {static_cast<const uint8*>(data), bytes}, outBuffer);
        return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
    };
    return upload(rhi::BufferRole::Vertex,
                  vertices.GetData(),
                  vertices.GetSize() * TERRAIN_VERTEX_STRIDE_BYTES,
                  Vertices) &&
           upload(rhi::BufferRole::Index16, indices.GetData(), indices.GetSize() * sizeof(uint16), Indices);
}

TerrainRenderStatus TerrainCutReplay::Record(rhi::DeviceHandle device,
                                             const TerrainStaticRenderer& renderer) const noexcept
{
    const rhi::RasterVertexSlice slice{Vertices, 0, usize{VertexCount} * TERRAIN_VERTEX_STRIDE_BYTES};
    rhi::RasterDraw draw;
    draw.Pipeline = renderer.mState.Pipeline;
    draw.Bindings = renderer.mState.Published.Palettes[0].Bindings;
    draw.Vertices = {&slice, 1};
    draw.Indices = Indices;
    draw.IndexCount = IndexCount;
    draw.VertexCount = VertexCount;
    return rhi::DrawIndexed(device, draw) == rhi::RasterStatus::Ready ? TerrainRenderStatus::Success
                                                                      : TerrainRenderStatus::DeviceFailure;
}

void TerrainCutReplay::Destroy(rhi::DeviceHandle device) noexcept
{
    static_cast<void>(rhi::Destroy(device, Indices));
    static_cast<void>(rhi::Destroy(device, Vertices));
    *this = {};
}

TerrainRenderStatus TerrainCutReplay::RecordPatches(rhi::DeviceHandle device,
                                                    const TerrainStaticRenderer& renderer) noexcept
{
    const TerrainStaticRenderer::Revision& revision = renderer.mState.Published;
    for (usize i = 0; i < TerrainStaticRenderer::getCutSize(revision); ++i)
    {
        const TerrainLodDraw selected = TerrainStaticRenderer::getCutPatch(revision, i);
        const TerrainStaticRenderer::PatchDraw& patch = revision.Draws[selected.Patch];
        const TerrainStaticRenderer::DrawGroup& group = revision.Groups[patch.Group];
        const rhi::RasterVertexSlice slice{revision.PageBuffers[group.Page],
                                           usize{patch.FirstVertex} * TERRAIN_VERTEX_STRIDE_BYTES,
                                           usize{revision.VertexCount} * TERRAIN_VERTEX_STRIDE_BYTES};
        rhi::RasterDraw draw;
        draw.Pipeline = renderer.mState.Pipeline;
        draw.Bindings = revision.Palettes[group.Palette].Bindings;
        draw.Vertices = {&slice, 1};
        draw.Indices = revision.Indices;
        draw.IndexOffset = selected.FirstIndex * sizeof(uint16);
        draw.IndexCount = selected.IndexCount;
        draw.VertexCount = revision.VertexCount;
        if (rhi::DrawIndexed(device, draw) != rhi::RasterStatus::Ready)
        {
            return TerrainRenderStatus::DeviceFailure;
        }
    }
    return TerrainRenderStatus::Success;
}

void TerrainCutReplay::DisableCommands(TerrainStaticRenderer& inoutRenderer) noexcept
{
    inoutRenderer.mState.MaximumCommands = 0;
}

bool TryBuildStitchScene(usize frame, TerrainScene& outScene) noexcept
{
    if (frame >= STITCH_VIEWS)
    {
        return false;
    }
    const bool isSparse = frame == STITCH_FRAMES;
    frame = isSparse == true ? STITCH_FRAMES - 1 : frame;
    const float32 eyeHeightMetres = STITCH_HEIGHTS_METRES[frame % STITCH_ANGLES];
    TerrainScene scene;
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1 + frame / STITCH_ANGLES;
    layout.Codec.QuantumMetres = 0x1p-10F;
    layout.PagesX = STITCH_PAGES;
    layout.PagesZ = 1;
    layout.CellsPerPage = STITCH_CELLS;
    constexpr usize SAMPLES = usize{STITCH_WIDTH + 1} * (STITCH_CELLS + 1);
    Array<float32> field;
    if (field.TryResize(SAMPLES, 0) == false)
    {
        return false;
    }
    // The peak crosses the 1:2 seam. The maximum Z slope stays below the
    // shallowest view slope, so the projected outer rectangle has no folds.
    constexpr uint32 RIDGE_RADIUS = 8;
    constexpr uint32 RIDGE_X = STITCH_WIDTH / 2;
    constexpr uint32 RIDGE_Z = STITCH_CELLS / 2;
    constexpr float32 RISE_METRES = 0x1p-8F;
    constexpr usize ROW = STITCH_WIDTH + 1;
    for (uint32 z = 0; z <= 2 * RIDGE_RADIUS; ++z)
    {
        for (uint32 x = 0; x <= 2 * RIDGE_RADIUS; ++x)
        {
            const uint32 span = math::Min(math::Min(x, 2 * RIDGE_RADIUS - x), math::Min(z, 2 * RIDGE_RADIUS - z));
            field[(RIDGE_Z + z - RIDGE_RADIUS) * ROW + RIDGE_X + x - RIDGE_RADIUS] =
                static_cast<float32>(span) * RISE_METRES;
        }
    }
    if (frame >= STITCH_ANGLES)
    {
        field[RIDGE_Z * ROW + RIDGE_X - 1] += RISE_METRES;
    }
    if (TryCookField(layout, field.AsView(), scene.Fixture) == false ||
        scene.Holes.TryResize(usize{STITCH_WIDTH} * STITCH_CELLS, 0) == false)
    {
        return false;
    }
    // Assign a unique palette channel to each page. Both paths bind the same four textures.
    if (scene.Palettes.TryResize(STITCH_PAGES) == false ||
        scene.Weights.TryResize(STITCH_PAGES * STITCH_PATCH_SAMPLES) == false)
    {
        return false;
    }
    for (usize patch = 0; patch < STITCH_PAGES; ++patch)
    {
        scene.Palettes[patch].Count = STITCH_PAGES;
        scene.Palettes[patch].MaterialIds = STITCH_IDS;
        for (usize sample = 0; sample < STITCH_PATCH_SAMPLES; ++sample)
        {
            scene.Weights[patch * STITCH_PATCH_SAMPLES + sample].Channels[patch] =
                content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE;
        }
    }
    scene.Holes[STITCH_HOLE * STITCH_CELLS + STITCH_HOLE] = 1;
    scene.Mesh = { .CellsPerPatch = STITCH_CELLS, .MaterialPhaseSamples = STITCH_WIDTH };
    scene.RepeatMetres = BLEND_REPEAT_METRES;
    constexpr float32 HALF_WIDTH = STITCH_WIDTH * 0.5F;
    constexpr float32 HALF_DEPTH = STITCH_CELLS * 0.5F;
    const math::Vector3 offset{0, eyeHeightMetres, STITCH_EYE_DISTANCE};
    const math::Vector3 target{isSparse == true ? HALF_WIDTH + STITCH_CELLS : HALF_WIDTH, 0, HALF_DEPTH};
    const float32 extent = isSparse == true ? STITCH_CELLS - 1 : HALF_WIDTH;
    const float32 halfHeight = HALF_DEPTH * eyeHeightMetres / math::Length(offset);
    math::Matrix4 view;
    math::Matrix4 projection;
    if (math::TryLookAt(target + offset, target, {0, 1, 0}, view) != math::MathStatus::Success ||
        math::TryOrthographicReverseZ(-extent, extent, -halfHeight, halfHeight, 1, BLEND_FAR_METRES, projection) !=
            math::MathStatus::Success)
    {
        return false;
    }
    scene.AnchorToClip = projection * view;
    outScene = Move(scene);
    return true;
}

SceneComparison CompareStitchImage(BorrowedView<const uint8> pixels, bool isSparse) noexcept
{
    SceneComparison comparison;
    if (pixels.IsValid() == false || pixels.GetSize() != SCENE_IMAGE_BYTES)
    {
        comparison.Mismatches = SCENE_IMAGE_BYTES;
        return comparison;
    }
    static_assert(SCENE_WIDTH % STITCH_WIDTH == 0 && SCENE_HEIGHT % STITCH_CELLS == 0);
    for (uint32 y = 0; y < SCENE_HEIGHT; ++y)
    {
        for (uint32 x = 0; x < SCENE_WIDTH; ++x)
        {
            const bool isHole = isSparse == false && x * STITCH_WIDTH / SCENE_WIDTH == STITCH_HOLE &&
                                y * STITCH_CELLS / SCENE_HEIGHT == STITCH_HOLE;
            const uint8* pixel = pixels.GetDataOrNull() + (usize{y} * SCENE_WIDTH + x) * SCENE_CHANNELS;
            const usize patch = isSparse == true ? 2 + x * 2 / SCENE_WIDTH : x * STITCH_PAGES / SCENE_WIDTH;
            const SceneColor expected =
                isHole == true ? SceneColor{{0, 0, 0, OPAQUE}} : LAGAZUOI_MATERIAL_COLORS[patch];
            if (GetChannelDifference(pixel[0], expected[0]) > EXACT_COLOR_TOLERANCE ||
                GetChannelDifference(pixel[1], expected[1]) > EXACT_COLOR_TOLERANCE ||
                GetChannelDifference(pixel[2], expected[2]) > EXACT_COLOR_TOLERANCE)
            {
                RecordMismatch(comparison, x, y, pixel);
            }
            ++comparison.Compared;
        }
    }
    return comparison;
}

bool TryBuildBlendScene(TerrainScene& outScene) noexcept
{
    TerrainScene scene;
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.PagesX = 1;
    layout.PagesZ = 1;
    layout.CellsPerPage = BLEND_CELLS;
    layout.SpacingMetres = BLEND_SPACING_METRES;
    constexpr usize SAMPLES = usize{BLEND_CELLS + 1} * (BLEND_CELLS + 1);
    Array<float32> field;
    if (field.TryResize(SAMPLES, 0) == false || TryCookField(layout, field.AsView(), scene.Fixture) == false)
    {
        return false;
    }
    scene.Mesh = { .CellsPerPatch = BLEND_CELLS, .MaterialPhaseSamples = BLEND_CELLS };
    scene.RepeatMetres = BLEND_REPEAT_METRES;
    content_terrain::TerrainPatchPalette palette;
    palette.MaterialIds = {BLEND_MATERIAL_IDS[0],
                           BLEND_MATERIAL_IDS[1],
                           content_terrain::TERRAIN_MATERIAL_NONE,
                           content_terrain::TERRAIN_MATERIAL_NONE};
    palette.Count = BLEND_MATERIAL_COUNT;
    if (scene.Palettes.TryAdd(palette) == false || scene.Weights.TryResize(SAMPLES) == false)
    {
        return false;
    }
    for (usize sample = 0; sample < SAMPLES; ++sample)
    {
        const uint8 blueWeight = static_cast<uint8>(BLEND_WEIGHT_STEP * (sample % (BLEND_CELLS + 1)));
        scene.Weights[sample].Channels[0] =
            static_cast<uint8>(content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE - blueWeight);
        scene.Weights[sample].Channels[1] = blueWeight;
    }
    // Straight down with north (-Z) up: image columns follow +X and image rows follow +Z.
    const float32 half = BLEND_SIDE_METRES * 0.5F;
    math::Matrix4 view;
    math::Matrix4 projection;
    if (math::TryLookAt({half, BLEND_EYE_HEIGHT_METRES, half}, {half, 0, half}, {0, 0, -1}, view) !=
            math::MathStatus::Success ||
        math::TryOrthographicReverseZ(-half, half, -half, half, 1, BLEND_FAR_METRES, projection) !=
            math::MathStatus::Success)
    {
        return false;
    }
    scene.AnchorToClip = projection * view;
    outScene = Move(scene);
    return true;
}

SceneComparison CompareBlendImage(BorrowedView<const uint8> pixels) noexcept
{
    SceneComparison comparison;
    if (pixels.GetSize() != SCENE_IMAGE_BYTES)
    {
        comparison.Mismatches = SCENE_IMAGE_BYTES;
        return comparison;
    }
    for (uint32 y = 0; y < SCENE_HEIGHT; ++y)
    {
        for (uint32 x = 0; x < SCENE_WIDTH; ++x)
        {
            const float64 blueFraction = (x + 0.5) / SCENE_WIDTH;
            const uint8 expectedRed = static_cast<uint8>(math::Floor(OPAQUE * (1 - blueFraction) + 0.5));
            const uint8 expectedBlue = static_cast<uint8>(math::Floor(OPAQUE * blueFraction + 0.5));
            const uint8* pixel = pixels.GetDataOrNull() + (usize{y} * SCENE_WIDTH + x) * SCENE_CHANNELS;
            const bool isMatch = GetChannelDifference(pixel[0], expectedRed) <= BLEND_TOLERANCE && pixel[1] == 0 &&
                                 GetChannelDifference(pixel[2], expectedBlue) <= BLEND_TOLERANCE;
            if (isMatch == false)
            {
                RecordMismatch(comparison, x, y, pixel);
            }
            ++comparison.Compared;
        }
    }
    return comparison;
}
} // namespace ludus::graphics::terrain::testing
