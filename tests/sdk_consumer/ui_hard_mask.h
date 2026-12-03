#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/overlays.hpp>

namespace ludus::sdk_fixture
{
inline constexpr foundation::usize HARD_MASK_QUADS = 3;
inline constexpr foundation::usize HARD_MASK_RUNS = 2;
inline constexpr foundation::usize HARD_MASK_CHANNELS = 4;
inline constexpr foundation::core::StaticArray<foundation::float32, HARD_MASK_CHANNELS> HARD_MASK_BACKGROUND{
    {0.125F, 0.125F, 0.125F, 0.25F}};

struct HardMaskResult final
{
    foundation::usize MismatchedPixels = 0;
    foundation::usize PartialMaskDifferences = 0;
};

[[nodiscard]] graphics::rhi::RasterStatus AppendHardMask(graphics::renderer::OverlayList& inoutList,
                                                         foundation::uint32 width,
                                                         foundation::uint32 height) noexcept;

[[nodiscard]] HardMaskResult CheckHardMask(foundation::BorrowedView<const foundation::uint8> pixels,
                                           foundation::uint32 width,
                                           foundation::uint32 height) noexcept;
} // namespace ludus::sdk_fixture
