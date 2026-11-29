#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::renderer::internal
{
/// Unpolarized complex-IOR Fresnel reflectance of the reference conductor at an incident cosine in [0, 1], for one
/// RGB proxy channel (eta, extinction). Zero for an index-matched, nonabsorbing channel. Shared by the bare conductor
/// lobes (reference_bsdf.cpp) and the coated-conductor substrate (reference_coating.cpp).
[[nodiscard]] foundation::float32 ComputeReferenceConductorFresnel(foundation::float32 cosine,
                                                                   foundation::float32 eta,
                                                                   foundation::float32 extinction) noexcept;
} // namespace ludus::graphics::renderer::internal
