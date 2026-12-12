#pragma once
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/text/coverage_atlas.hpp>
namespace ludus::qa
{
/// Public-only coverage fixture, equivalent to a copied CPU raster result.
inline graphics::rhi::RasterStatus
BuildL2List(graphics::renderer::OverlayList& inoutList,
            graphics::text::CoverageAtlas& inoutAtlas,
            graphics::renderer::OverlayStrokeFilter filter = graphics::renderer::OverlayStrokeFilter::Hard,
            foundation::float32 phasePixels = 0) noexcept
{
    using namespace foundation;
    using Status = graphics::rhi::RasterStatus;
    Status status = inoutList.Initialize();
    if (status != Status::Ready)
    {
        return status;
    }
    status = inoutAtlas.Initialize();
    if (status != Status::Ready)
    {
        return status;
    }
    uint8 mask[64];
    for (usize i = 0; i < 64; ++i)
    {
        mask[i] = i < 32 ? 255 : 0;
    }
    graphics::text::AtlasGlyph glyph;
    status = inoutAtlas.Insert({1, 1, 16}, mask, 64, 8, 8, 0, 8, glyph);
    if (status != Status::Ready)
    {
        return status;
    }
    inoutList.Clear();
    status = inoutList.Quad({0, 32, 32, 64}, {}, {1, 0, 0, 1}, 96, 64);
    if (status != Status::Ready)
    {
        return status;
    }
    graphics::renderer::OverlayStyle clipped;
    clipped.Clip = true;
    clipped.Scissor = {16, 32, 16, 32};
    status = inoutList.Quad({0, 32, 48, 64}, {}, {0, 1, 0, .5F}, 96, 64, false, clipped);
    if (status != Status::Ready)
    {
        return status;
    }
    const graphics::text::TextQuad quad{{0, 0, 32, 32}, glyph.Uv, 7};
    status = graphics::text::AppendText(inoutList, &quad, 1, {64, 0}, {1, 1, 1, 1}, 96, 64);
    if (status != Status::Ready)
    {
        return status;
    }
    constexpr uint32 WIDTH = 96;
    constexpr uint32 HEIGHT = 64;
    constexpr float32 STROKE_WIDTH_PIXELS = 4;
    const float32 yClip = .5F - (2 * phasePixels) / HEIGHT;
    return inoutList.Line({-.5F, yClip, -.5F, 1},
                          {.5F, yClip, .5F, 1},
                          {0, 0, 1, 1},
                          STROKE_WIDTH_PIXELS,
                          WIDTH,
                          HEIGHT,
                          {},
                          filter);
}
} // namespace ludus::qa
