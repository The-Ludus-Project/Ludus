#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>

// The reference BSDF's terms for polarimetric wave tracing (ReferenceOpticalPolarization::Polarimetric; see
// wave_polarization.cpp and polarimetric-wave-tracing.md, "Polarimetric wave tracing").
namespace ludus::graphics::renderer::internal
{
/// The single-scattering GGX reflection lobe's part of EvaluateReferenceBsdf's value for the same unit directions:
/// its Fresnel, distribution and visibility terms, times DiffuseConductorMix's conductor weight, without the
/// multiple-scattering compensation. Zero for Diffuse, Program, ProjectBrdf, coated and dielectric models and below
/// the shading hemisphere.
[[nodiscard]] foundation::math::Vector3 EvaluateReferenceSpecularLobe(const ReferenceBsdf& bsdf,
                                                                      foundation::math::Vector3 normal,
                                                                      foundation::math::Vector3 view,
                                                                      foundation::math::Vector3 light) noexcept;
/// The complex index (n, kappa) of the GGX lobe's Fresnel term: a conductor lobe's (Conductor and DiffuseConductorMix)
/// measured IndexSpectrum at a spectral path's wavelength (bsdf.WavelengthNanometers > 0;
/// content::scene_format::ComputeConductorSpectrumIndex), otherwise the RGB fallback: the channel means of a conductor
/// lobe's Eta and K, or Gulbrandsen's index of the channel mean of the normal reflectance (the base color for
/// AnisotropicMetal, 0.04 (1 - Metallic) + BaseColor Metallic otherwise).
[[nodiscard]] foundation::math::Vector2 GetReferenceWaveIndex(const ReferenceBsdf& bsdf) noexcept;
} // namespace ludus::graphics::renderer::internal
