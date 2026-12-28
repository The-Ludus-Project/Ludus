#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/cubic.hpp>

namespace ludus::foundation::geometry
{
/// Give a true strand endpoint a flat cap. Internal span joins omit both flags.
inline constexpr foundation::uint32 STRAND_START_CAP = 1;
/// Cap at the last control point of the span.
inline constexpr foundation::uint32 STRAND_END_CAP = 2;

/// A world-space cubic sweep of normal-plane discs, with radius linear in parameter.
struct StrandSpan final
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
} // namespace ludus::foundation::geometry
