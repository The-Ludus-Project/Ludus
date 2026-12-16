#pragma once

#include <ludus/graphics/renderer/reference.hpp>

namespace ludus::graphics::renderer::internal
{
[[nodiscard]] bool IsReferenceCoatingSupported(const content::scene_format::MaterialScattering& scattering) noexcept;
struct RoughDielectricSampleInput final
{
    foundation::float32 Alpha;
    foundation::float32 RelativeEta;
    foundation::math::Vector3 NormalWorld;
    foundation::math::Vector3 ViewWorld;
    foundation::math::Vector3 Samples;
};
[[nodiscard]] ReferenceBsdfSample SampleRoughDielectric(const RoughDielectricSampleInput& input) noexcept;
// Layered evaluation and sampling of a coated model (content::scene_format::IsCoatedModel): a rough dielectric coat
// over a Lambertian (CoatedDiffuse) or rough conductor (CoatedConductor) substrate.
[[nodiscard]] ReferenceBsdfEvaluation EvaluateCoating(const ReferenceBsdf& bsdf,
                                                      foundation::math::Vector3 normalWorld,
                                                      foundation::math::Vector3 viewWorld,
                                                      foundation::math::Vector3 lightWorld,
                                                      ReferenceBsdfRandomContext random) noexcept;
[[nodiscard]] ReferenceBsdfSample SampleCoating(const ReferenceBsdf& bsdf,
                                                foundation::math::Vector3 normalWorld,
                                                foundation::math::Vector3 viewWorld,
                                                foundation::math::Vector3 samples,
                                                ReferenceBsdfRandomContext random) noexcept;
[[nodiscard]] bool IsCoatingRandomContextValid(ReferenceBsdfRandomContext random) noexcept;
} // namespace ludus::graphics::renderer::internal
