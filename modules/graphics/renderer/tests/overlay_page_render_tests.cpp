// Colour atlas pages of the overlay list: filtering, gutters, blending, page validation and pairing with a view.
#include "overlay_render_fixture.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_output.h"
#include "renderer_shadow.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/viewport.hpp>
#include <ludus/graphics/rhi/raster.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdlib>

namespace
{
using namespace ludus::renderer_tests;
namespace shaders = ludus::shaders;
constexpr uint32 CELL_TEXELS = 4;
constexpr uint32 GUTTER_TEXELS = 1;
constexpr uint32 PAGE_TEXELS = 16;
constexpr usize VERTICES_PER_QUAD = 6;
constexpr int32 CODE_TOLERANCE = 1;
constexpr math::Vector4 WHITE{1, 1, 1, 1};

struct Texel final
{
    uint8 Red = 0;
    uint8 Green = 0;
    uint8 Blue = 0;
    uint8 Alpha = 0;
};
using Page = StaticArray<Texel, usize{PAGE_TEXELS} * PAGE_TEXELS>;
constexpr Texel RED{255, 0, 0, 255};
constexpr Texel GREEN{0, 255, 0, 255};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the first column and the column after the last.
void Fill(Page& inoutPage, uint32 left, uint32 right, Texel texel)
{
    for (uint32 y = 0; y < PAGE_TEXELS; ++y)
    {
        for (uint32 x = left; x < right; ++x)
        {
            inoutPage[usize{y} * PAGE_TEXELS + x] = texel;
        }
    }
}

rhi::TextureHandle Upload(SurfaceFixture& inoutFixture, rhi::RasterFormat format, const void* bytes, usize pitch)
{
    rhi::TextureHandle texture;
    Status status = rhi::CreateTexture(inoutFixture.Device,
                                       {
                                           .Width = PAGE_TEXELS,
                                           .Height = PAGE_TEXELS,
                                           .Format = format,
                                       },
                                       {
                                           .Bytes = {static_cast<const uint8*>(bytes), pitch * PAGE_TEXELS},
                                           .RowPitch = pitch,
                                       },
                                       texture);
    const uint64 startedAt = time::NowTicks();
    while (status == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS)
    {
        threading::YieldThread();
        REQUIRE(inoutFixture.Overlays.Poll() == Status::Ready);
        status = rhi::GetStatus(inoutFixture.Device, texture);
    }
    REQUIRE(status == Status::Ready);
    return texture;
}

rhi::TextureHandle UploadColor(SurfaceFixture& inoutFixture, const Page& page)
{
    return Upload(inoutFixture, rhi::RasterFormat::Rgba8Unorm, page.GetData(), usize{PAGE_TEXELS} * sizeof(Texel));
}

/// Append a quad over a pixel rectangle that samples the texel rectangle `texels` (left, top, right, bottom).
// NOLINTBEGIN(bugprone-easily-swappable-parameters): destination, source, then tint, as documented.
Status AppendColorQuad(rr::OverlayList& inoutList,
                       math::Vector4 pixels,
                       math::Vector4 texels,
                       math::Vector4 color,
                       const rr::OverlayStyle& style)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    rr::OverlayVertex vertices[VERTICES_PER_QUAD];
    constexpr usize CORNERS[VERTICES_PER_QUAD]{0, 1, 2, 0, 2, 3};
    for (usize i = 0; i < VERTICES_PER_QUAD; ++i)
    {
        const bool isRight = CORNERS[i] == 1 || CORNERS[i] == 2;
        const bool isBottom = CORNERS[i] >= 2;
        const float32 x = isRight == true ? pixels.Z : pixels.X;
        const float32 y = isBottom == true ? pixels.W : pixels.Y;
        vertices[i].Clip = {2 * x / EXTENT_PIXELS - 1, 1 - 2 * y / EXTENT_PIXELS, .5F, 1};
        vertices[i].Coverage = {(isRight == true ? texels.Z : texels.X) / PAGE_TEXELS,
                                (isBottom == true ? texels.W : texels.Y) / PAGE_TEXELS,
                                rr::OVERLAY_COLOR_ATLAS_TAG,
                                style.Blend == rr::OverlayBlend::Additive ? rr::OVERLAY_ADDITIVE_TAG : 0.0F};
        vertices[i].Color = color;
    }
    return inoutList.Append(vertices, VERTICES_PER_QUAD, style);
}

void CheckPixel(const Image& image, uint32 x, uint32 y, int32 red, int32 green, int32 blue)
{
    const usize offset = (usize{y} * EXTENT_PIXELS + x) * CHANNEL_COUNT;
    CAPTURE(x, y, red, green, blue, +image[offset], +image[offset + 1], +image[offset + 2]);
    CHECK(std::abs(image[offset] - red) <= CODE_TOLERANCE);
    CHECK(std::abs(image[offset + 1] - green) <= CODE_TOLERANCE);
    CHECK(std::abs(image[offset + 2] - blue) <= CODE_TOLERANCE);
}

/// Largest green in the image. The drawn cell is red and its neighbour green, so any green is bleed.
int32 FindLargestGreen(const Image& image)
{
    int32 largest = 0;
    for (usize i = 1; i < usize{EXTENT_PIXELS} * EXTENT_PIXELS * CHANNEL_COUNT; i += CHANNEL_COUNT)
    {
        largest = image[i] > largest ? image[i] : largest;
    }
    return largest;
}
} // namespace

TEST_CASE("An extruded gutter keeps the neighbouring atlas cell out of a magnified frame", "[renderer][l2][gpu]")
{
    const rhi::RasterFilter filter = GENERATE(rhi::RasterFilter::Nearest, rhi::RasterFilter::Linear);
    const float32 magnification = GENERATE(3.0F, 5.5F);
    const float32 origin = GENERATE(8.0F, 8.375F);
    CAPTURE(filter == rhi::RasterFilter::Linear, magnification, origin);
    SurfaceFixture fixture;
    fixture.Start(EXTENT_PIXELS);
    // The red cell starts at texel 6. Beyond its gutter, or directly beside it, everything is green.
    constexpr uint32 LEFT = 6;
    Page extruded;
    Page packed;
    Fill(extruded, 0, PAGE_TEXELS, GREEN);
    Fill(packed, 0, PAGE_TEXELS, GREEN);
    Fill(extruded, LEFT - GUTTER_TEXELS, LEFT + CELL_TEXELS + GUTTER_TEXELS, RED);
    Fill(packed, LEFT, LEFT + CELL_TEXELS, RED);
    const rr::OverlayPage pages[]{{UploadColor(fixture, extruded), filter}, {UploadColor(fixture, packed), filter}};
    const float32 extent = CELL_TEXELS * magnification;
    const auto draw = [&](uint8 page, Image& outImage) {
        rr::OverlayList list;
        REQUIRE(list.Initialize() == Status::Ready);
        REQUIRE(AppendColorQuad(list,
                                {origin, origin, origin + extent, origin + extent},
                                {LEFT, LEFT, LEFT + CELL_TEXELS, LEFT + CELL_TEXELS},
                                WHITE,
                                { .Page = page }) == Status::Ready);
        fixture.Read(list, EXTENT_PIXELS, outImage, pages);
    };
    Image image{};
    draw(0, image);
    CHECK(FindLargestGreen(image) == 0);
    CheckPixel(image, 14, 14, 255, 0, 0);
    // The gutter is what prevents the bleed: a linear filter mixes the packed cell with its neighbour.
    draw(1, image);
    CHECK((FindLargestGreen(image) > 0) == (filter == rhi::RasterFilter::Linear));
}

TEST_CASE("Colour, coverage and solid pages blend in painter order", "[renderer][l2][gpu]")
{
    SurfaceFixture fixture;
    fixture.Start(EXTENT_PIXELS);
    Page translucent;
    Fill(translucent, 0, PAGE_TEXELS, {128, 0, 0, 128}); // Premultiplied half-covered red.
    StaticArray<uint8, usize{PAGE_TEXELS} * PAGE_TEXELS> coverage;
    for (usize i = 0; i < coverage.GetSize(); ++i)
    {
        coverage[i] = 128;
    }
    const rr::OverlayPage pages[]{
        {UploadColor(fixture, translucent), rhi::RasterFilter::Nearest},
        {Upload(fixture, rhi::RasterFormat::R8Unorm, coverage.GetData(), PAGE_TEXELS), rhi::RasterFilter::Linear},
    };
    rr::OverlayList list;
    REQUIRE(list.Initialize() == Status::Ready);
    const math::Vector4 uv{0, 0, 1, 1};
    const math::Vector4 texels{0, 0, PAGE_TEXELS, PAGE_TEXELS};
    const math::Vector4 blue{0, 0, 1, 1};
    REQUIRE(list.Quad({0, 0, 64, 32}, uv, blue, EXTENT_PIXELS, EXTENT_PIXELS) == Status::Ready);
    // Source-over halves the blue; additive keeps it; the tint scales colour and coverage together.
    REQUIRE(AppendColorQuad(list, {0, 0, 16, 64}, texels, WHITE, {}) == Status::Ready);
    REQUIRE(AppendColorQuad(list, {16, 0, 32, 64}, texels, WHITE, { .Blend = rr::OverlayBlend::Additive }) ==
            Status::Ready);
    REQUIRE(AppendColorQuad(list, {32, 0, 48, 64}, texels, {1, 1, 1, .5F}, {}) == Status::Ready);
    REQUIRE(list.Quad({48, 0, 64, 64}, uv, {0, 1, 0, 1}, EXTENT_PIXELS, EXTENT_PIXELS, true, { .Page = 1 }) ==
            Status::Ready);
    // One run each for the solid with the first page's alpha quad, the additive, the alpha and the coverage quad.
    CHECK(list.CommandCount() == 4);
    Image image{};
    fixture.Read(list, EXTENT_PIXELS, image, pages);
    CheckPixel(image, 8, 8, 128, 0, 127);
    CheckPixel(image, 8, 48, 128, 0, 0);
    CheckPixel(image, 24, 8, 128, 0, 255);
    CheckPixel(image, 24, 48, 128, 0, 0);
    CheckPixel(image, 40, 8, 64, 0, 191);
    CheckPixel(image, 56, 8, 0, 128, 127);
    CheckPixel(image, 56, 48, 0, 128, 0);

    // Geometry must sample a page that exists and holds its kind of texel. A rejection leaves the handle null, so the
    // same handle is accepted again afterwards.
    rr::PreparedOverlay overlay;
    const BorrowedView<const rr::OverlayPage> all(pages);
    CHECK(fixture.Overlays.PreparePages(list, {}, overlay) == Status::InvalidDescription);
    CHECK(fixture.Overlays.PreparePages(list, {pages, 1}, overlay) == Status::InvalidDescription);
    const rr::OverlayPage swapped[]{pages[1], pages[0]};
    CHECK(fixture.Overlays.PreparePages(list, swapped, overlay) == Status::InvalidDescription);
    const Status accepted = fixture.Overlays.PreparePages(list, all, overlay);
    CHECK((accepted == Status::Ready || accepted == Status::Pending));
    CHECK(fixture.Overlays.Release(overlay) == Status::Ready);
}

TEST_CASE("A viewport replaces its view and overlay together", "[renderer][l2][gpu][viewport]")
{
    SurfaceFixture fixture;
    fixture.Start(EXTENT_PIXELS);
    rr::Renderer renderer;
    REQUIRE(renderer.Initialize(fixture.Device, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment()) ==
            Status::Ready);
    REQUIRE(renderer.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment()) ==
            Status::Ready);
    REQUIRE(renderer.InitializeLighting(shaders::renderer_output::Vertex(),
                                        shaders::renderer_output::Fragment(),
                                        shaders::renderer_shadow::Fragment()) == Status::Ready);
    rr::Snapshot world;
    REQUIRE(renderer.CreateSnapshot(nullptr, 0, world) == Status::Ready);
    rr::RasterViewport viewport;
    REQUIRE(viewport.Initialize(renderer,
                                fixture.Device,
                                EXTENT_PIXELS,
                                EXTENT_PIXELS,
                                1,
                                rr::ViewportColorMode::Linear8,
                                true) == Status::Ready);
    rr::OverlayList list;
    REQUIRE(list.Initialize() == Status::Ready);
    const auto prepare = [&](math::Vector4 color) {
        list.Clear();
        REQUIRE(list.Quad({0, 0, EXTENT_PIXELS, EXTENT_PIXELS}, {0, 0, 1, 1}, color, EXTENT_PIXELS, EXTENT_PIXELS) ==
                Status::Ready);
        rr::PreparedOverlay overlay;
        // A replaced overlay's upload keeps its bounded RHI record until the GPU finishes, so a full device asks the
        // caller to retry. An overlay that was never released would keep its version and run into the deadline.
        Status status = Status::CapacityExceeded;
        const uint64 startedAt = time::NowTicks();
        while (status == Status::CapacityExceeded && time::NowTicks() - startedAt < TIMEOUT_TICKS)
        {
            threading::YieldThread();
            REQUIRE(fixture.Overlays.Poll() == Status::Ready);
            status = fixture.Overlays.PreparePages(list, {}, overlay);
        }
        CAPTURE(static_cast<uint32>(status));
        REQUIRE((status == Status::Ready || status == Status::Pending));
        return overlay;
    };
    const auto settle = [&]() {
        const uint64 startedAt = time::NowTicks();
        while (viewport.HasPendingView() == true && time::NowTicks() - startedAt < TIMEOUT_TICKS)
        {
            threading::YieldThread();
            REQUIRE(fixture.Overlays.Poll() == Status::Ready);
            REQUIRE(viewport.Poll() == Status::Ready);
        }
        REQUIRE(viewport.HasPendingView() == false);
    };
    Image image{};
    const auto render = [&]() {
        rhi::SubmissionToken completion;
        REQUIRE(viewport.Render(fixture.Surface, completion) == Status::Ready);
        REQUIRE(
            rhi::backend::ReadHeadlessPixels({image.GetData(), usize{EXTENT_PIXELS} * EXTENT_PIXELS * CHANNEL_COUNT}));
        rr::ViewportFrame frame;
        rr::ViewportImage presented;
        Status status = Status::Pending;
        const uint64 startedAt = time::NowTicks();
        while (status == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS)
        {
            status = viewport.Acquire(frame, presented);
        }
        REQUIRE(status == Status::Ready);
        REQUIRE(viewport.Release(frame) == Status::Ready);
    };
    const auto getChannel = [&](usize channel) { return +image[channel]; };
    rr::ViewDescription view;
    rr::ViewReport report;
    rr::PreparedOverlay red = prepare({1, 0, 0, 1});
    const Status first = viewport.UpdateWithOverlay(world, view, &fixture.Overlays, red, report);
    REQUIRE((first == Status::Ready || first == Status::Pending));
    // The viewport took the handle, so releasing it here is an error.
    CHECK(fixture.Overlays.Release(red) == Status::InvalidHandle);
    settle();
    render();
    CHECK(getChannel(0) > 0);
    CHECK(getChannel(1) == 0);

    // A rejected view leaves the caller's overlay alone and the last pair on screen.
    rr::PreparedOverlay green = prepare({0, 1, 0, 1});
    CHECK(viewport.UpdateWithOverlay({}, view, &fixture.Overlays, green, report) == Status::InvalidHandle);
    CHECK(viewport.HasPendingView() == false);
    render();
    CHECK(getChannel(0) > 0);
    CHECK(getChannel(1) == 0);

    // While the replacement prepares, the previous overlay stays with the previous view.
    const Status second = viewport.UpdateWithOverlay(world, view, &fixture.Overlays, green, report);
    REQUIRE((second == Status::Ready || second == Status::Pending));
    render();
    CHECK((getChannel(0) > 0) == (viewport.HasPendingView() == true));
    settle();
    render();
    CHECK(getChannel(0) == 0);
    CHECK(getChannel(1) > 0);

    // More updates than the renderer retains versions: every replaced overlay is released.
    constexpr usize UPDATE_COUNT = 12;
    for (usize i = 0; i < UPDATE_COUNT; ++i)
    {
        rr::PreparedOverlay next = prepare({0, 0, 1, 1});
        const Status status = viewport.UpdateWithOverlay(world, view, &fixture.Overlays, next, report);
        REQUIRE((status == Status::Ready || status == Status::Pending));
    }
    settle();
    render();
    CHECK(getChannel(2) > 0);
    rr::PreparedOverlay none;
    const Status cleared = viewport.UpdateWithOverlay(world, view, nullptr, none, report);
    REQUIRE((cleared == Status::Ready || cleared == Status::Pending));
    settle();
    render();
    CHECK(getChannel(2) == 0);
    REQUIRE(renderer.Release(world) == Status::Ready);
    viewport.Reset();
    renderer.Reset();
}
