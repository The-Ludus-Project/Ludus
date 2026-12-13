// Probe-grid validation and atlas layout, kept apart from the probe baker so a cooked-lighting decoder
// links only these checks and not the reference tracer.
#include "internal/probe_volume.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace math = foundation::math;

bool IsGiProbeGridValid(const GiProbeGrid& grid) noexcept
{
    if (grid.Counts[0] == 0 && grid.Counts[1] == 0 && grid.Counts[2] == 0)
    {
        return true;
    }
    if (math::IsFinite(grid.OriginWorld) == false || math::IsFinite(grid.Spacing) == false ||
        grid.Spacing < static_cast<float32>(MIN_GI_PROBE_SPACING_METRES) ||
        grid.Spacing > static_cast<float32>(MAX_GI_PROBE_SPACING_METRES))
    {
        return false;
    }
    for (const uint32 count : grid.Counts)
    {
        if (count < 2 || count > MAX_GI_PROBE_AXIS_COUNT)
        {
            return false;
        }
    }
    const math::Vector3 extentWorld = {static_cast<float32>(grid.Counts[0] - 1) * grid.Spacing,
                                       static_cast<float32>(grid.Counts[1] - 1) * grid.Spacing,
                                       static_cast<float32>(grid.Counts[2] - 1) * grid.Spacing};
    const math::Vector3 endWorld = grid.OriginWorld + extentWorld;
    return grid.OriginWorld.X >= -internal::MAX_WORLD_COORDINATE &&
           grid.OriginWorld.Y >= -internal::MAX_WORLD_COORDINATE &&
           grid.OriginWorld.Z >= -internal::MAX_WORLD_COORDINATE && endWorld.X <= internal::MAX_WORLD_COORDINATE &&
           endWorld.Y <= internal::MAX_WORLD_COORDINATE && endWorld.Z <= internal::MAX_WORLD_COORDINATE;
}

bool HasGiProbeAtlasExtent(const GiProbeGrid& grid, uint32 width, uint32 height) noexcept
{
    return width == LUDUS_GI_PROBE_ATLAS_WIDTH && grid.Counts[0] != 0 && IsGiProbeGridValid(grid) == true &&
           height == internal::ComputeGiProbeAtlasHeight(grid);
}

bool StaticGiProbeAtlas::TryGetProbeCounts(StaticGiProbeCounts& outCounts) const noexcept
{
    constexpr usize TEXEL_BYTES = content::scene_format::TEXEL_BYTES;
    if (HasGiProbeAtlasExtent(Grid, Width, Height) == false || Pixels.IsValid() == false ||
        Pixels.GetSize() != usize{Width} * Height * TEXEL_BYTES)
    {
        return false;
    }

    // ProbeVolumeBake::Encode repeats the same validity flag on all six ambient-cube faces.
    constexpr usize ALPHA_CHANNEL = TEXEL_BYTES - 1;
    constexpr usize PROBE_BYTES = LUDUS_GI_PROBE_TEXELS * TEXEL_BYTES;
    const uint32 total = internal::CountGiProbes(Grid);
    uint32 rejected = 0;
    for (uint32 probe = 0; probe < total; ++probe)
    {
        if (Pixels[probe * PROBE_BYTES + ALPHA_CHANNEL] == 0)
        {
            ++rejected;
        }
    }
    outCounts = { .Rejected = rejected, .Total = total };
    return true;
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer::internal
{
uint32 CountGiProbes(const GiProbeGrid& grid) noexcept
{
    return grid.Counts[0] * grid.Counts[1] * grid.Counts[2];
}

uint32 ComputeGiProbeAtlasHeight(const GiProbeGrid& grid) noexcept
{
    const uint32 texels = CountGiProbes(grid) * LUDUS_GI_PROBE_TEXELS;
    return (texels + LUDUS_GI_PROBE_ATLAS_WIDTH - 1) / LUDUS_GI_PROBE_ATLAS_WIDTH;
}
} // namespace ludus::graphics::renderer::internal
