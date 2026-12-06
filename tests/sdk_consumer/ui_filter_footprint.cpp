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
constexpr uint32 TOP_TEXEL = 3;
constexpr uint32 ROW_SPACING = 5;
constexpr usize CHANNEL_COUNT = 4;
constexpr usize ALPHA_CHANNEL = CHANNEL_COUNT - 1;
constexpr uint8 FULL_COVERAGE = 255;
constexpr int32 BYTE_TOLERANCE = 2;
constexpr core::StaticArray<math::Vector2, FILTER_PHASES> PHASES{
    {{0, 0}, {0.25F, 0}, {0.5F, 0}, {0.75F, 0}, {0.25F, 0.25F}}};

/// The one-pixel bitmap rectangle the label submits at this phase; AppendUi draws it extended.
[[nodiscard]] math::Vector4 MakeRectangle(usize phaseIndex) noexcept
{
    const math::Vector2 phase = PHASES[phaseIndex];
    const float32 left = static_cast<float32>(LEFT_TEXEL) + phase.X;
    const float32 top = static_cast<float32>(TOP_TEXEL + phaseIndex * ROW_SPACING) + phase.Y;
    return {left, top, left + 1, top + 1};
}

// A unit impulse under bilinear filtering is the product of two independent
// tents centred on its texel centre. The drawn quad must keep all of both
// tents, so the expected ink is not limited to the bitmap rectangle.
[[nodiscard]] float32 ComputeInk(usize phaseIndex, float32 x, float32 y) noexcept
{
    const math::Vector4 bitmap = MakeRectangle(phaseIndex);
    const float32 horizontal = math::Max(0.0F, 1 - math::Abs(x - (bitmap.X + 0.5F)));
    const float32 vertical = math::Max(0.0F, 1 - math::Abs(y - (bitmap.Y + 0.5F)));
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
    // Submit the tight cell, as PrepareText would; AppendUi extends it into the gutter.
    core::StaticArray<text::TextQuad, FILTER_PHASES> quads;
    for (usize index = 0; index < FILTER_PHASES; ++index)
    {
        quads[index] = {MakeRectangle(index), impulse.Uv, 0};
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
                const float32 phaseInk = ComputeInk(index, sampleX, sampleY);
                ink += phaseInk;
                if (phaseInk > 0)
                {
                    result.InkBytes[index] += pixel[ALPHA_CHANNEL];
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
