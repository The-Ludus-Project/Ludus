#pragma once

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/geometry/strand.hpp>

namespace ludus::graphics::renderer
{
/// Flat disc at the start of a physical strand.
inline constexpr foundation::uint32 REFERENCE_STRAND_START_CAP = foundation::geometry::STRAND_START_CAP;
/// Flat disc at the end of a physical strand.
inline constexpr foundation::uint32 REFERENCE_STRAND_END_CAP = foundation::geometry::STRAND_END_CAP;
/// World-space sweep shared with the static groom cooker.
using ReferenceStrandSpan = foundation::geometry::StrandSpan;

/// Static, environment-lit reference capture prototype for compact cubic strands.
struct ReferenceStrandCaptureDescription final
{
private:
    static constexpr foundation::float32 DEFAULT_INDEX = 1.55F;
    static constexpr foundation::float32 DEFAULT_VARIANCE = 0.085F;
    static constexpr foundation::float32 DEFAULT_AZIMUTHAL_SCALE = 0.15F;
    static constexpr foundation::float32 DEFAULT_TILT_RADIANS = 0.035F;
    static constexpr foundation::uint32 GIBIBYTE_SHIFT = 30;

public:
    /// Nonempty immutable input, copied during Begin/Update. An explicit cap absorbs.
    foundation::BorrowedView<const ReferenceStrandSpan> Spans;
    /// Linear RGB absorption per radius. Finite nonnegative components.
    foundation::math::Vector3 Absorption;
    /// Refractive index of the fiber in [1.01, 3].
    foundation::float32 Index = DEFAULT_INDEX;
    /// Longitudinal variance of the first scattering order in [0.002, 2].
    foundation::float32 Variance = DEFAULT_VARIANCE;
    /// Trimmed logistic azimuth scale in radians, in [0.05, pi].
    foundation::float32 AzimuthalScale = DEFAULT_AZIMUTHAL_SCALE;
    /// Effective cuticle tilt in radians, in [-0.25, 0.25].
    foundation::float32 TiltRadians = DEFAULT_TILT_RADIANS;
    /// Combined incremental byte ceiling for the hierarchy build, packed geometry,
    /// and retained device input. Renderer-wide budgets also apply.
    foundation::usize GeometryByteBudget = foundation::usize{1} << GIBIBYTE_SHIFT;
    /// Unit direction toward the peak of a cosine-squared environment multiplier, or zero to disable.
    foundation::math::Vector3 BacklightDirectionWorld{};
    /// Split Direct/Indirect by one versus multiple distinct strand IDs instead of scattering depth.
    bool ShouldGroupByStrand = false;
};
} // namespace ludus::graphics::renderer
