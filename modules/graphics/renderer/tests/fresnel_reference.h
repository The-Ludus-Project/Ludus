#pragma once

// Independent binary64 Fresnel references shared by the polarimetric helper tests (wave_polarization_tests.cpp), the
// polarization-frame sweep (wave_polarization_sweep.h) and the reference-capture copper ellipsometry fixture
// (reference_compute_tests.cpp).

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::renderer_tests
{
/// Real part of the copper-like complex index n + i kappa of the copper ellipsometry controls (issue #2282 and
/// #2953). Ludus conductors carry no dispersion, so the controls declare this one index at every wavelength.
inline constexpr ludus::foundation::float32 COPPER_INDEX_REAL = 0.27F;
/// Imaginary part (extinction coefficient kappa) of the copper controls' complex index.
inline constexpr ludus::foundation::float32 COPPER_INDEX_IMAGINARY = 3.41F;

/// A binary64 complex number for the independent Fresnel references.
struct Complex64 final
{
    ludus::foundation::float64 Real = 0;      ///< Real part.
    ludus::foundation::float64 Imaginary = 0; ///< Imaginary part.
};
/// The complex product.
inline Complex64 Multiply(Complex64 first, Complex64 second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
/// The complex quotient; the denominator must be nonzero.
inline Complex64 Divide(Complex64 numerator, Complex64 denominator) noexcept
{
    const ludus::foundation::float64 squared =
        denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    const Complex64 product = Multiply(numerator, {denominator.Real, -denominator.Imaginary});
    return {product.Real / squared, product.Imaginary / squared};
}
/// |value|^2.
inline ludus::foundation::float64 GetSquaredMagnitude(Complex64 value) noexcept
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}
/// The square root whose real part is nonnegative, from the polar form.
inline Complex64 ComputeSquareRoot(Complex64 value) noexcept
{
    namespace math = ludus::foundation::math;
    const ludus::foundation::float64 magnitude = math::Sqrt(math::Sqrt(GetSquaredMagnitude(value)));
    const ludus::foundation::float64 angle = math::Atan2(value.Imaginary, value.Real) / 2;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}
/// The textbook amplitude reflection coefficients r_s and r_p for light from vacuum onto index n + i kappa at the
/// incident cosine `cosine`. r_p is Born and Wolf's: with p = s x k for the incident and the reflected wave, it is -r_s
/// at normal incidence, where the reflected field is r_s times the incident field in world coordinates. Taking the
/// cosine directly keeps grazing incidence exact (the polarization-frame sweep, issue #2954).
inline void
ComputeReferenceFresnelAtCosine(ludus::foundation::float64 cosine,
                                Complex64 eta,
                                // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p, as in Fresnel.
                                Complex64& outPerpendicular,
                                Complex64& outParallel) noexcept
{
    const ludus::foundation::float64 sineSquared = 1 - cosine * cosine;
    const Complex64 etaSquared = Multiply(eta, eta);
    // eta cos_t = sqrt(eta^2 - sin^2).
    const Complex64 etaTransmittedCosine = ComputeSquareRoot({etaSquared.Real - sineSquared, etaSquared.Imaginary});
    outPerpendicular = Divide({cosine - etaTransmittedCosine.Real, -etaTransmittedCosine.Imaginary},
                              {cosine + etaTransmittedCosine.Real, etaTransmittedCosine.Imaginary});
    // r_p = (eta^2 cos_i - eta cos_t) / (eta^2 cos_i + eta cos_t).
    const Complex64 etaSquaredCosine{etaSquared.Real * cosine, etaSquared.Imaginary * cosine};
    outParallel = Divide({etaSquaredCosine.Real - etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary - etaTransmittedCosine.Imaginary},
                         {etaSquaredCosine.Real + etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary + etaTransmittedCosine.Imaginary});
}
/// ComputeReferenceFresnelAtCosine at the incidence angle `incidentRadians`.
inline void
ComputeReferenceFresnel(ludus::foundation::float64 incidentRadians,
                        Complex64 eta,
                        // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p, as in Fresnel.
                        Complex64& outPerpendicular,
                        Complex64& outParallel) noexcept
{
    ComputeReferenceFresnelAtCosine(ludus::foundation::math::Cos(incidentRadians), eta, outPerpendicular, outParallel);
}
/// An angle in radians wrapped into [-pi, pi].
inline ludus::foundation::float64 WrapPhase(ludus::foundation::float64 radians) noexcept
{
    namespace math = ludus::foundation::math;
    return math::Atan2(math::Sin(radians), math::Cos(radians));
}
} // namespace ludus::renderer_tests
