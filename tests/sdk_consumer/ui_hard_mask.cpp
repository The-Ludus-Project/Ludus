#include "ui_hard_mask.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::sdk_fixture
{
namespace
{
using namespace foundation;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;

constexpr rhi::RasterRectangle CLIP{8, 6, 20, 16};
constexpr rhi::RasterRectangle FIRST_QUAD{6, 8, 18, 10};
constexpr rhi::RasterRectangle SECOND_QUAD{14, 12, 18, 12};
constexpr rhi::RasterRectangle SIBLING_QUAD{29, 17, 10, 10};
constexpr math::Vector4 RED{1, 0, 0, 0.5F};
constexpr math::Vector4 GREEN{0, 1, 0, 0.5F};
constexpr math::Vector4 BLUE{0, 0, 1, 0.5F};
constexpr math::Vector4 SOLID_UV{0, 0, 1, 1};
constexpr usize ALPHA_CHANNEL = HARD_MASK_CHANNELS - 1;
constexpr float64 UNORM_MAX = 255;
constexpr int32 BYTE_TOLERANCE = 2;
using PremultipliedPixel = core::StaticArray<float64, HARD_MASK_CHANNELS>;

[[nodiscard]] bool IsInside(const rhi::RasterRectangle& rectangle, uint32 x, uint32 y) noexcept
{
    return x >= rectangle.X && x < rectangle.X + rectangle.Width && y >= rectangle.Y &&
           y < rectangle.Y + rectangle.Height;
}

[[nodiscard]] PremultipliedPixel MakePremultiplied(const math::Vector4& straight) noexcept
{
    return {{straight.X * straight.W, straight.Y * straight.W, straight.Z * straight.W, straight.W}};
}

[[nodiscard]] PremultipliedPixel CompositeOver(const PremultipliedPixel& source,
                                               const PremultipliedPixel& destination) noexcept
{
    PremultipliedPixel result;
    for (usize channel = 0; channel < HARD_MASK_CHANNELS; ++channel)
    {
        result[channel] = source[channel] + destination[channel] * (1 - source[ALPHA_CHANNEL]);
    }
    return result;
}

// Thanks to Bhargav Kulkarni, Henry Whiting and Pavel Panchekha, Semantics for 2D
// Rasterization, OOPSLA 2026, section 4.2 (https://doi.org/10.1145/3839471).
// Their mask-to-clip conditions motivate this binary rectangular mask and its
// partial-opacity control. This reference models group source-over in linear
// premultiplied RGBA, independently of the overlay renderer and scissor state.
[[nodiscard]] PremultipliedPixel ComputeMaskedPixel(uint32 x, uint32 y, float64 opacity) noexcept
{
    PremultipliedPixel group{};
    if (IsInside(FIRST_QUAD, x, y) == true)
    {
        group = CompositeOver(MakePremultiplied(RED), group);
    }
    if (IsInside(SECOND_QUAD, x, y) == true)
    {
        group = CompositeOver(MakePremultiplied(GREEN), group);
    }
    const float64 mask = IsInside(CLIP, x, y) == true ? opacity : 0;
    for (float64& channel : group)
    {
        channel *= mask;
    }
    const PremultipliedPixel background{{HARD_MASK_BACKGROUND[0],
                                         HARD_MASK_BACKGROUND[1],
                                         HARD_MASK_BACKGROUND[2],
                                         HARD_MASK_BACKGROUND[ALPHA_CHANNEL]}};
    const PremultipliedPixel masked = CompositeOver(group, background);
    return IsInside(SIBLING_QUAD, x, y) == true ? CompositeOver(MakePremultiplied(BLUE), masked) : masked;
}

[[nodiscard]] bool IsNear(const uint8* pixel, const PremultipliedPixel& expected) noexcept
{
    for (usize channel = 0; channel < HARD_MASK_CHANNELS; ++channel)
    {
        const int32 expectedByte = static_cast<int32>(expected[channel] * UNORM_MAX + 0.5);
        const int32 difference = static_cast<int32>(pixel[channel]) - expectedByte;
        if (difference < -BYTE_TOLERANCE || difference > BYTE_TOLERANCE)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] rhi::RasterStatus AppendQuad(renderer::OverlayList& inoutList,
                                           const rhi::RasterRectangle& rectangle,
                                           const math::Vector4& color,
                                           uint32 width,
                                           uint32 height,
                                           const renderer::OverlayStyle& style) noexcept
{
    return inoutList.Quad({static_cast<float32>(rectangle.X),
                           static_cast<float32>(rectangle.Y),
                           static_cast<float32>(rectangle.X + rectangle.Width),
                           static_cast<float32>(rectangle.Y + rectangle.Height)},
                          SOLID_UV,
                          color,
                          width,
                          height,
                          false,
                          style);
}
} // namespace

graphics::rhi::RasterStatus
AppendHardMask(graphics::renderer::OverlayList& inoutList, foundation::uint32 width, foundation::uint32 height) noexcept
{
    // UiRender normally cuts fill geometry to the effective clip. Keep these
    // quads intact so a missing GPU scissor changes the result.
    const renderer::OverlayStyle clipped
    {
        .Depth = renderer::OverlayDepth::Always,
        .Scissor = CLIP,
        .Clip = true,
    };
    const rhi::RasterStatus first = AppendQuad(inoutList, FIRST_QUAD, RED, width, height, clipped);
    if (first != rhi::RasterStatus::Ready)
    {
        return first;
    }
    const rhi::RasterStatus second = AppendQuad(inoutList, SECOND_QUAD, GREEN, width, height, clipped);
    if (second != rhi::RasterStatus::Ready)
    {
        return second;
    }
    return AppendQuad(inoutList, SIBLING_QUAD, BLUE, width, height, {});
}

HardMaskResult CheckHardMask(foundation::BorrowedView<const foundation::uint8> pixels,
                             foundation::uint32 width,
                             foundation::uint32 height) noexcept
{
    HardMaskResult result;
    for (uint32 y = 0; y < height; ++y)
    {
        for (uint32 x = 0; x < width; ++x)
        {
            const uint8* pixel = &pixels[(usize{y} * width + x) * HARD_MASK_CHANNELS];
            if (IsNear(pixel, ComputeMaskedPixel(x, y, 1)) == false)
            {
                ++result.MismatchedPixels;
            }
            if (IsInside(FIRST_QUAD, x, y) == true && IsInside(SECOND_QUAD, x, y) == true &&
                IsInside(CLIP, x, y) == true && IsNear(pixel, ComputeMaskedPixel(x, y, 0.5)) == false)
            {
                ++result.PartialMaskDifferences;
            }
        }
    }
    return result;
}
} // namespace ludus::sdk_fixture
