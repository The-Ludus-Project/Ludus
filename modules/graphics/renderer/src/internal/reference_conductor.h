#pragma once

#include <ludus/graphics/renderer/reference.hpp>

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::internal
{
/// Unpolarized complex-IOR Fresnel reflectance of the reference conductor at an incident cosine in [0, 1], for one
/// RGB proxy channel (eta, extinction). Zero for an index-matched, nonabsorbing channel. Shared by the bare conductor
/// lobes (reference_bsdf.cpp) and the coated-conductor substrate (reference_coating.cpp).
[[nodiscard]] foundation::float32 ComputeReferenceConductorFresnel(foundation::float32 cosine,
                                                                   foundation::float32 eta,
                                                                   foundation::float32 extinction) noexcept;
/// True for a smooth conductor: a Conductor whose GGX widths both lie below LUDUS_SMOOTH_INTERFACE_ALPHA, the
/// threshold of pbrt-v4's TrowbridgeReitzDistribution::EffectivelySmooth. Optical captures
/// (ReferenceCaptureDescription::OpticalWavelengthWorld > 0) reflect it as a mirror with
/// SampleReferenceSmoothConductor; every other evaluation keeps its GGX lobe at the authored alpha. The GPU twin is
/// IsSmoothConductorModel in shaders/material_scattering.slang.
[[nodiscard]] bool IsReferenceSmoothConductor(const content::scene_format::MaterialScattering& scattering) noexcept;
/// The mirror reflection of a smooth conductor about the unit normalWorld, which must face the unit viewWorld. The
/// sample IsSpecular and Accepted, and its Weight is each RGB channel's unpolarized Fresnel reflectance
/// (ComputeReferenceConductorFresnel) at the incident cosine; Evaluation and MisPdf stay zero. A view on or below the
/// normal's side returns a sample that is not Accepted. The GPU twin is SampleSmoothConductor in
/// shaders/material_scattering.slang, with the same operation order.
[[nodiscard]] ReferenceBsdfSample SampleReferenceSmoothConductor(const ReferenceBsdf& bsdf,
                                                                 foundation::math::Vector3 normalWorld,
                                                                 foundation::math::Vector3 viewWorld) noexcept;
} // namespace ludus::graphics::renderer::internal
