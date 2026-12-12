#pragma once

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/cubic.hpp>

namespace ludus::graphics::renderer
{
/// Give a true strand endpoint a flat cap. Internal span joins omit both flags.
inline constexpr foundation::uint32 REFERENCE_STRAND_START_CAP = 1;
/// Cap at the last control point of the span.
inline constexpr foundation::uint32 REFERENCE_STRAND_END_CAP = 2;

/// A world-space cubic sweep of normal-plane discs, with radius linear in parameter.
struct ReferenceStrandSpan final
{
    /// Finite cubic Bézier centerline in metres. The sweep must be regular and unfolded.
    foundation::math::CubicBezier3 CurveWorld;
    /// Positive finite radius at the first control point, in metres.
    foundation::float32 StartRadiusWorld = 0;
    /// Positive finite radius at the last control point, in metres.
    foundation::float32 EndRadiusWorld = 0;
    /// Stable identity shared by all spans of the same physical strand.
    foundation::uint32 Strand = 0;
    /// Bitwise combination of the endpoint cap flags above.
    foundation::uint32 Caps = 0;
};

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
};
} // namespace ludus::graphics::renderer
