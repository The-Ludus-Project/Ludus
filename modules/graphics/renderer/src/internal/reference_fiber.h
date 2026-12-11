#pragma once

#include "../../shaders/reference_fiber_layout.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::internal
{
/// Admitted near-field circular fiber parameters. Absorption is per fiber radius;
/// variance and logistic scale are the longitudinal and azimuthal widths.
struct ReferenceFiberParameters final
{
    foundation::math::Vector3 Absorption;
    foundation::float32 Index = 0;
    foundation::float32 Variance = 0;
    foundation::float32 AzimuthalScale = 0;
    foundation::float32 TiltRadians = 0;
};

/// Integrand per solid angle, including the fiber measure. Entries are R, TT,
/// TRT and the combined higher orders; the density is the marginal proposal.
struct ReferenceFiberEvaluation final
{
    foundation::StaticArray<foundation::math::Vector3, LUDUS_FIBER_LOBE_COUNT> Lobes;
    foundation::math::Vector3 Value;
    foundation::float32 Pdf = 0;
};

struct ReferenceFiberSample final
{
    foundation::math::Vector3 DirectionTangent;
    foundation::math::Vector3 Weight;
    foundation::float32 Pdf = 0;
};

/// Returns true for finite values admitted by the scalar and compute paths.
[[nodiscard]] bool IsReferenceFiberValid(const ReferenceFiberParameters& parameters) noexcept;
/// Unit directions point away from the hit. Fiber X follows the tangent; azimuth
/// is atan2(Z,Y). signedOffset is the projected radial hit divided by the radius.
/// The caller validates the material and offset in [-1,1] at admission.
[[nodiscard]] ReferenceFiberEvaluation EvaluateReferenceFiber(const ReferenceFiberParameters& parameters,
                                                              foundation::float32 signedOffset,
                                                              foundation::math::Vector3 viewTangent,
                                                              foundation::math::Vector3 lightTangent) noexcept;
/// Each draw is in [0,1). X selects the order, Y and Z sample the longitudinal
/// lobe, W samples azimuth. The weight is the total integrand over marginal PDF.
[[nodiscard]] ReferenceFiberSample SampleReferenceFiber(const ReferenceFiberParameters& parameters,
                                                        foundation::float32 signedOffset,
                                                        foundation::math::Vector3 viewTangent,
                                                        foundation::math::Vector4 draws) noexcept;
} // namespace ludus::graphics::renderer::internal
