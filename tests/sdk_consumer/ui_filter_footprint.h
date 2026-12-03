#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/text/coverage_atlas.hpp>
#include <ludus/graphics/ui_text/ui_text.hpp>
#include <ludus/ui/context.h>

namespace ludus::sdk_fixture
{
inline constexpr foundation::usize FILTER_PHASES = 5;

struct FilterFootprintResult final
{
    foundation::usize Mismatches = 0;
    foundation::core::StaticArray<foundation::uint32, FILTER_PHASES> TightInkBytes;
    foundation::core::StaticArray<foundation::uint32, FILTER_PHASES> ExtendedInkBytes;
};

[[nodiscard]] graphics::rhi::RasterStatus PrepareFilterFootprint(graphics::text::CoverageAtlas& inoutAtlas,
                                                                 graphics::renderer::OverlayList& inoutList,
                                                                 ui::Context& inoutContext,
                                                                 foundation::uint32 width,
                                                                 foundation::uint32 height,
                                                                 graphics::ui_text::UiTextReport& outReport) noexcept;

[[nodiscard]] FilterFootprintResult CheckFilterFootprint(foundation::BorrowedView<const foundation::uint8> pixels,
                                                         foundation::uint32 width,
                                                         foundation::uint32 height) noexcept;
} // namespace ludus::sdk_fixture
