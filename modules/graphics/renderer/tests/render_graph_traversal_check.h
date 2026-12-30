#pragma once

#include "../src/internal/render_graph_ray_scene.h"
#include "scene_query_oracle.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "rg2/restir_di_proposal/rooms.h"

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing::traversal
{
using namespace foundation;
using rooms::CornellBox;
/// The room plus smaller copies of it inside, which add occluders and deepen the BVH.
constexpr usize TRAVERSAL_ITEM_COUNT = 3;
/// Uniform scale and World translations of the nested copies.
constexpr float32 TRAVERSAL_BLOCK_SCALE = .3F;
constexpr StaticArray<math::Vector3, TRAVERSAL_ITEM_COUNT - 1> TRAVERSAL_BLOCK_OFFSETS_WORLD{{
    {-.45F, -.65F, -.2F},
    {.4F, -.55F, .25F},
}};

/// The room's item followed by its nested copies.
inline StaticArray<RenderGraphItem, TRAVERSAL_ITEM_COUNT> MakeTraversalItems(const CornellBox& room)
{
    StaticArray<RenderGraphItem, TRAVERSAL_ITEM_COUNT> items{};
    items[0] = room.Items[0];
    for (usize block = 1; block < TRAVERSAL_ITEM_COUNT; ++block)
    {
        items[block] = room.Items[0];
        items[block].SourceId = block + 1;
        items[block].MeshToWorld.Columns[0] = {TRAVERSAL_BLOCK_SCALE, 0, 0};
        items[block].MeshToWorld.Columns[1] = {0, TRAVERSAL_BLOCK_SCALE, 0};
        items[block].MeshToWorld.Columns[2] = {0, 0, TRAVERSAL_BLOCK_SCALE};
        items[block].MeshToWorld.Translation = TRAVERSAL_BLOCK_OFFSETS_WORLD[block - 1];
    }
    return items;
}

/// The Cornell room with two nested copies, the scene of the GPU traversal comparison.
struct TraversalScene final
{
    CornellBox Room;
    StaticArray<RenderGraphItem, TRAVERSAL_ITEM_COUNT> Items = MakeTraversalItems(Room);
    [[nodiscard]] RenderGraphSceneDescription Describe(usize itemCount) const noexcept
    {
        RenderGraphSceneDescription scene;
        scene.Meshes = {Room.Meshes.GetData(), Room.Meshes.GetSize()};
        scene.Items = {Items.GetData(), itemCount};
        scene.Inputs = Room.Inputs;
        scene.HasMaterialInterface = true;
        scene.SourceGeneration = 1;
        return scene;
    }
};

/// The fixture's color for one pixel, from the oracle: identities of the camera ray's and the secondary ray's triangle,
/// then the visibility of a fixed direction.
[[nodiscard]] inline math::Vector3 ComputeTraversalColor(const internal::ReferenceSceneData& scene, uint32 pixel)
{
    constexpr uint32 WIDTH = rooms::ROOM_WIDTH;
    constexpr uint32 HEIGHT = rooms::ROOM_HEIGHT;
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
        return triangle == SCENE_QUERY_ORACLE_NO_TRIANGLE
                   ? 0.0F
                   : static_cast<float32>((triangle + 1) & IDENTITY_MASK) / CHANNEL_MAXIMUM;
    };
    const float64 aspect = static_cast<float64>(WIDTH) / HEIGHT;
    const float64 clipX = (x + SUBPIXEL_X) / WIDTH * 2 - 1;
    const float64 clipY = 1 - (y + SUBPIXEL_Y) / HEIGHT * 2;
    const math::Vector3d towardPixel{clipX * aspect / FOCAL_LENGTH, clipY / FOCAL_LENGTH, -1};
    const math::Vector3d direction = towardPixel * (1 / math::Length(towardPixel));
    const math::Vector3d eye{0, 0, static_cast<float64>(rooms::CORNELL_EYE_Z_WORLD)};
    const StaticArray<uint32, SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> none{
        {SCENE_QUERY_ORACLE_NO_TRIANGLE, SCENE_QUERY_ORACLE_NO_TRIANGLE}};
    const SceneQueryOracleHit primary =
        TraceSceneQueryOracle(scene, {eye, direction, 0, FAR_DISTANCE_WORLD}, none, false);
    if (primary.Triangle == SCENE_QUERY_ORACLE_NO_TRIANGLE)
    {
        return {};
    }
    const StaticArray<uint32, SCENE_QUERY_ORACLE_EXCLUSION_CAPACITY> self{
        {primary.Triangle, SCENE_QUERY_ORACLE_NO_TRIANGLE}};
    const math::Vector3d position = eye + direction * primary.DistanceWorld;
    const SceneQueryOracleHit secondary =
        TraceSceneQueryOracle(scene,
                              {position, secondaryDirection, SPAWN_DISTANCE_WORLD, FAR_DISTANCE_WORLD},
                              self,
                              false);
    const SceneQueryOracleHit blocker =
        TraceSceneQueryOracle(scene,
                              {position, visibilityDirection, SPAWN_DISTANCE_WORLD, FAR_DISTANCE_WORLD},
                              self,
                              true);
    return {encode(primary.Triangle),
            encode(secondary.Triangle),
            blocker.Triangle == SCENE_QUERY_ORACLE_NO_TRIANGLE ? 1.0F : OCCLUDED_VALUE};
}
/// Allow one pixel per thousand for grazing edges and exact-distance ties across intersection algorithms.
constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;

/// Number of RGBA8 pixels showing the renderer's magenta shader-failure color.
template <typename Image>
usize CountFailurePixels(const Image& pixels)
{
    usize count = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        count += pixels[address] == 255 && pixels[address + 1] == 0 && pixels[address + 2] == 255 ? 1 : 0;
    }
    return count;
}

/// Pixels of two equally sized RGBA8 images with an RGB byte difference above channelTolerance.
template <typename Image>
usize CountDifferentPixels(const Image& left, const Image& right, uint8 channelTolerance)
{
    usize count = 0;
    for (usize address = 0; address + 3 < left.GetSize(); address += 4)
    {
        bool isDifferent = false;
        for (usize channel = 0; channel < 3; ++channel)
        {
            const uint8 high = math::Max(left[address + channel], right[address + channel]);
            const uint8 low = math::Min(left[address + channel], right[address + channel]);
            isDifferent = isDifferent == true || high - low > channelTolerance;
        }
        count += isDifferent == true ? 1 : 0;
    }
    return count;
}

/// Compare the same encoded hits and visibility on every native backend.
template <typename Image>
void CheckTraversalPixels(const TraversalScene& source,
                          const Image& pixels,
                          const Image& baselinePixels,
                          usize itemCount)
{
    REQUIRE(pixels.GetSize() == baselinePixels.GetSize());
    // Failed queries, exhausted budgets and traversal stack overflow show magenta.
    REQUIRE(CountFailurePixels(pixels) == 0);
    REQUIRE(CountFailurePixels(baselinePixels) == 0);
    constexpr uint8 VISIBLE_LEVEL = 255;
    constexpr uint8 OCCLUDED_LEVEL = 128;
    // Check both traversals against the same independent full scan used by the CPU tests.
    constexpr usize SCENE_BYTES = usize{16} * 1024 * 1024;
    ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<internal::ReferenceJob> oracle;
    REQUIRE(internal::BuildMaterialGraphRayScene(source.Describe(itemCount), camera, SCENE_BYTES, oracle) ==
            rhi::RasterStatus::Ready);
    REQUIRE(pixels.GetSize() == usize{rooms::ROOM_WIDTH} * rooms::ROOM_HEIGHT * 4);
    usize oracleDifferences = 0;
    usize baselineOracleDifferences = 0;
    usize primaryHits = 0;
    usize secondaryHits = 0;
    usize visible = 0;
    usize occluded = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        const math::Vector3 expected = ComputeTraversalColor(oracle->Scene, static_cast<uint32>(address / 4));
        const auto differs = [&](const Image& image) {
            constexpr float32 CHANNEL_MAXIMUM = 255;
            return image[address] != static_cast<uint8>(expected.X * CHANNEL_MAXIMUM + 0.5F) ||
                   image[address + 1] != static_cast<uint8>(expected.Y * CHANNEL_MAXIMUM + 0.5F) ||
                   image[address + 2] != static_cast<uint8>(expected.Z * CHANNEL_MAXIMUM + 0.5F);
        };
        oracleDifferences += differs(pixels) == true ? 1 : 0;
        baselineOracleDifferences += differs(baselinePixels) == true ? 1 : 0;
        primaryHits += pixels[address] != 0 ? 1 : 0;
        secondaryHits += pixels[address + 1] != 0 ? 1 : 0;
        visible += pixels[address] != 0 && pixels[address + 2] == VISIBLE_LEVEL ? 1 : 0;
        occluded += pixels[address] != 0 && pixels[address + 2] == OCCLUDED_LEVEL ? 1 : 0;
    }
    // Query outcomes are encoded exactly, so any byte difference is a different hit or visibility.
    const usize differences = CountDifferentPixels(pixels, baselinePixels, 0);
    INFO("primary hits=" << primaryHits << ", secondary hits=" << secondaryHits << ", visible=" << visible
                         << ", occluded=" << occluded << ", different pixels=" << differences);
    const usize pixelCount = pixels.GetSize() / 4;
    const usize maximumDifferences = itemCount == 0 ? 0 : pixelCount / DIFFERING_PIXEL_DIVISOR;
    CHECK(oracleDifferences <= maximumDifferences);
    CHECK(baselineOracleDifferences <= maximumDifferences);
    CHECK(differences <= maximumDifferences);
    if (itemCount == 0)
    {
        CHECK(primaryHits == 0);
        return;
    }
    // The fixture exercises surface hits, occluded and unoccluded shadow rays.
    CHECK(primaryHits > pixelCount / 2);
    CHECK(secondaryHits > 0);
    CHECK(visible > 0);
    CHECK(occluded > 0);
}
} // namespace ludus::graphics::renderer::testing::traversal
