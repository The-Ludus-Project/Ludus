#pragma once

#include <ludus/graphics/renderer/reference.hpp>

namespace ludus::graphics::renderer::internal
{
[[nodiscard]] bool IsReferenceCoatingSupported(const content::scene_format::MaterialScattering& scattering) noexcept;
[[nodiscard]] ReferenceBsdfSample SampleRoughDielectric(foundation::float32 alpha,
                                                        foundation::float32 relativeEta,
                                                        foundation::math::Vector3 normalWorld,
                                                        foundation::math::Vector3 viewWorld,
                                                        foundation::math::Vector3 samples) noexcept;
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
