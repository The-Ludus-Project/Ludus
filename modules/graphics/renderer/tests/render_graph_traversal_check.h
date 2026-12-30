#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include "../../../../tests/sdk_consumer/rg2/restir_di_proposal/rooms.h"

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
void CheckTraversalPixels(const Image& pixels, const Image& baselinePixels, usize itemCount)
{
    REQUIRE(pixels.GetSize() == baselinePixels.GetSize());
    // Failed queries, exhausted budgets and traversal stack overflow show magenta.
    REQUIRE(CountFailurePixels(pixels) == 0);
    REQUIRE(CountFailurePixels(baselinePixels) == 0);
    constexpr uint8 VISIBLE_LEVEL = 255;
    constexpr uint8 OCCLUDED_LEVEL = 128;
    usize primaryHits = 0;
    usize secondaryHits = 0;
    usize visible = 0;
    usize occluded = 0;
    for (usize address = 0; address + 3 < pixels.GetSize(); address += 4)
    {
        primaryHits += pixels[address] != 0 ? 1 : 0;
        secondaryHits += pixels[address + 1] != 0 ? 1 : 0;
        visible += pixels[address] != 0 && pixels[address + 2] == VISIBLE_LEVEL ? 1 : 0;
        occluded += pixels[address] != 0 && pixels[address + 2] == OCCLUDED_LEVEL ? 1 : 0;
    }
    // Query outcomes are encoded exactly, so any byte difference is a different hit or visibility.
    const usize differences = CountDifferentPixels(pixels, baselinePixels, 0);
    INFO("primary hits=" << primaryHits << ", secondary hits=" << secondaryHits << ", visible=" << visible
                         << ", occluded=" << occluded << ", different pixels=" << differences);
    if (itemCount == 0)
    {
        CHECK(primaryHits == 0);
        CHECK(differences == 0);
        return;
    }
    // The fixture exercises surface hits, occluded and unoccluded shadow rays.
    const usize pixelCount = pixels.GetSize() / 4;
    CHECK(primaryHits > pixelCount / 2);
    CHECK(secondaryHits > 0);
    CHECK(visible > 0);
    CHECK(occluded > 0);
    // Watertight, Moller-Trumbore and hardware intersection can differ only where a query grazes an
    // edge or ties two triangles; allow one pixel in a thousand for those.
    constexpr usize DIFFERING_PIXEL_DIVISOR = 1000;
    CHECK(differences <= pixelCount / DIFFERING_PIXEL_DIVISOR);
}
} // namespace ludus::graphics::renderer::testing::traversal
