#include "ui_filter_footprint.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::sdk_fixture
{
namespace
{
using namespace foundation;
namespace text = graphics::text;
namespace ui_text = graphics::ui_text;
using Status = graphics::rhi::RasterStatus;

constexpr ui::WidgetId LABEL_ELEMENT = 1;
constexpr uint64 FONT_VERSION = 1;
constexpr uint32 LEFT_TEXEL = 6;
constexpr uint32 EXTENDED_TEXEL = 18;
constexpr uint32 TOP_TEXEL = 3;
constexpr uint32 ROW_SPACING = 5;
constexpr usize CHANNEL_COUNT = 4;
constexpr usize ALPHA_CHANNEL = CHANNEL_COUNT - 1;
constexpr uint8 FULL_COVERAGE = 255;
constexpr float32 GUTTER_UV = 1.0F / static_cast<float32>(text::CoverageAtlas::EXTENT);
constexpr int32 BYTE_TOLERANCE = 2;
constexpr core::StaticArray<math::Vector2, FILTER_PHASES> PHASES{
    {{0, 0}, {0.25F, 0}, {0.5F, 0}, {0.75F, 0}, {0.25F, 0.25F}}};
constexpr usize QUAD_COUNT = FILTER_PHASES * 2;

[[nodiscard]] math::Vector4 MakeRectangle(usize phaseIndex, bool isExtended) noexcept
{
    const math::Vector2 phase = PHASES[phaseIndex];
    const float32 left = static_cast<float32>(isExtended == true ? EXTENDED_TEXEL : LEFT_TEXEL) + phase.X;
    const float32 top = static_cast<float32>(TOP_TEXEL + phaseIndex * ROW_SPACING) + phase.Y;
    const float32 gutter = isExtended == true ? 1.0F : 0.0F;
    return {left - gutter, top - gutter, left + 1 + gutter, top + 1 + gutter};
}

// A unit impulse under bilinear filtering is the product of two independent
// tents centred on its texel centre. The tight geometry cuts off the parts
// of those tents outside the original bitmap rectangle.
[[nodiscard]] float32 ComputeInk(usize phaseIndex, bool isExtended, float32 x, float32 y) noexcept
{
    const math::Vector4 tight = MakeRectangle(phaseIndex, false);
    const float32 horizontalOffset = static_cast<float32>(EXTENDED_TEXEL - LEFT_TEXEL);
    const float32 sampleX = isExtended == true ? x - horizontalOffset : x;
    if (isExtended == false && (sampleX < tight.X || sampleX >= tight.Z || y < tight.Y || y >= tight.W))
    {
        return 0;
    }
    const float32 horizontal = math::Max(0.0F, 1 - math::Abs(sampleX - (tight.X + 0.5F)));
    const float32 vertical = math::Max(0.0F, 1 - math::Abs(y - (tight.Y + 0.5F)));
    return horizontal * vertical;
}
} // namespace

graphics::rhi::RasterStatus PrepareFilterFootprint(graphics::text::CoverageAtlas& inoutAtlas,
                                                   graphics::renderer::OverlayList& inoutList,
                                                   ui::Context& inoutContext,
                                                   foundation::uint32 width,
                                                   foundation::uint32 height,
                                                   graphics::ui_text::UiTextReport& outReport) noexcept
{
    const Status initialized = inoutAtlas.Initialize();
    if (initialized != Status::Ready)
    {
        return initialized;
    }
    text::AtlasGlyph impulse;
    const Status inserted = inoutAtlas.Insert({FONT_VERSION, 1, 1}, &FULL_COVERAGE, 1, 1, 1, 0, 0, impulse);
    if (inserted != Status::Ready)
    {
        return inserted;
    }
    // Occupy the next cell so leaking across the transparent gutter is observable.
    text::AtlasGlyph neighbor;
    const Status insertedNeighbor = inoutAtlas.Insert({FONT_VERSION, 2, 1}, &FULL_COVERAGE, 1, 1, 1, 0, 0, neighbor);
    if (insertedNeighbor != Status::Ready)
    {
        return insertedNeighbor;
    }
    const float32 logicalWidth = static_cast<float32>(width);
    const float32 logicalHeight = static_cast<float32>(height);
    ui::Element element;
    element.Id = LABEL_ELEMENT;
    element.Placement.Width = {logicalWidth, ui::Unit::Pixels};
    element.Placement.Height = {logicalHeight, ui::Unit::Pixels};
    if (inoutContext.TrySetDocument({&element, 1}, {{0, 0, logicalWidth, logicalHeight}}) != ui::Status::Ok)
    {
        return Status::Failed;
    }
    const math::Vector4 extendedUv{impulse.Uv.X - GUTTER_UV,
                                   impulse.Uv.Y - GUTTER_UV,
                                   impulse.Uv.Z + GUTTER_UV,
                                   impulse.Uv.W + GUTTER_UV};
    core::StaticArray<text::TextQuad, QUAD_COUNT> quads;
    for (usize index = 0; index < FILTER_PHASES; ++index)
    {
        quads[index * 2] = {MakeRectangle(index, false), impulse.Uv, 0};
        quads[index * 2 + 1] = {MakeRectangle(index, true), extendedUv, 0};
    }
    ui_text::Label label;
    label.Element = LABEL_ELEMENT;
    label.Glyphs = {quads.GetData(), quads.GetSize()};
    return ui_text::AppendUi(inoutList,
                             inoutContext.GetLayout(),
                             inoutContext.GetPaintCommands(),
                             {&label, 1},
                             {1, 0, 0, width, height},
                             outReport);
}

FilterFootprintResult CheckFilterFootprint(foundation::BorrowedView<const foundation::uint8> pixels,
                                           foundation::uint32 width,
                                           foundation::uint32 height) noexcept
{
    FilterFootprintResult result{};
    for (uint32 y = 0; y < height; ++y)
    {
        for (uint32 x = 0; x < width; ++x)
        {
            const uint8* pixel = &pixels[(usize{y} * width + x) * CHANNEL_COUNT];
            const float32 sampleX = static_cast<float32>(x) + 0.5F;
            const float32 sampleY = static_cast<float32>(y) + 0.5F;
            float32 ink = 0;
            for (usize index = 0; index < FILTER_PHASES; ++index)
            {
                const float32 tight = ComputeInk(index, false, sampleX, sampleY);
                const float32 extended = ComputeInk(index, true, sampleX, sampleY);
                ink += tight + extended;
                if (tight > 0)
                {
                    result.TightInkBytes[index] += pixel[ALPHA_CHANNEL];
                }
                if (extended > 0)
                {
                    result.ExtendedInkBytes[index] += pixel[ALPHA_CHANNEL];
                }
            }
            const int32 expected = static_cast<int32>(ink * FULL_COVERAGE + 0.5F);
            for (usize channel = 0; channel < CHANNEL_COUNT; ++channel)
            {
                const int32 difference = static_cast<int32>(pixel[channel]) - expected;
                // Exact zeros catch even one byte of neighboring-cell bleed.
                const int32 tolerance = expected == 0 ? 0 : BYTE_TOLERANCE;
                if (difference < -tolerance || difference > tolerance)
                {
                    ++result.Mismatches;
                    break;
                }
            }
        }
    }
    return result;
}
} // namespace ludus::sdk_fixture
