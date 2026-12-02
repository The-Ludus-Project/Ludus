#pragma once

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/static_lighting.hpp>

#include "reference_data.h"

namespace ludus::graphics::renderer::internal
{
inline constexpr uint32 BAKE_CORNERS_PER_TRIANGLE = 3;
inline constexpr usize CORNER_CHART_TEXEL_BYTES = GetStaticLightingChartTexelBytes(rhi::RasterFormat::Rgba16Float);

// Three one-sided receiver probes per triangle. Compatible corners on a placement
// use the same random stream and can share their final estimate.
class StaticLightingCorners final
{
public:
    [[nodiscard]] static uint64 GetSupportBytes(uint64 siteCount) noexcept;
    [[nodiscard]] bool Prepare(BorrowedView<const ReferenceTriangle> triangles) noexcept;
    [[nodiscard]] ReferenceProbeAddress
    GetAddress(uint32 site, uint32 sample, bool shouldIncludeAnalyticDirect) const noexcept;
    void Share(BorrowedView<ReferenceSum> inoutIrradiance, float32 samples) const noexcept;

private:
    struct Corner final
    {
        math::Vector3 PositionWorld;
        math::Vector3 NormalWorld;
        uint32 Placement = 0;
        uint32 Site = 0;
    };

    [[nodiscard]] static bool isBefore(const Corner& left, const Corner& right) noexcept;
    [[nodiscard]] static bool areCompatible(const Corner& left, const Corner& right) noexcept;

    Array<Corner> mCorners;
    Array<uint32> mStreams;
};

// Encode exactly representable signed level-zero texels. The chart scale is the
// maximum sampled corner mean in each channel, with the bake's usual scale floor.
void EncodeStaticLightingCornerTile(const content::scene_format::BakeChartLayout& layout,
                                    usize tile,
                                    BorrowedView<const ReferenceSum> corners,
                                    float32 samples,
                                    math::Vector3 scale,
                                    BorrowedView<uint8> inoutPixels) noexcept;
} // namespace ludus::graphics::renderer::internal
