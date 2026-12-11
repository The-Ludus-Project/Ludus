#include "internal/reference_fiber.h"

#include "internal/reference_dielectric.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer::internal
{
namespace
{
using namespace foundation;

// Thanks to Matt Jen-Yuan Chiang, Benedikt Bitterli, Chuck Tappan and Brent
// Burley, "A Practical and Controllable Hair and Fur Model for Production Path
// Tracing", CGF 35(2), 2016, §§3.1–3.4 and Appendix A,
// https://diglib.eg.org/items/72db500f-14bd-45f4-bade-af3010e0fc69.
// The near-field orders, trimmed logistic azimuth and geometric tail use their
// model. Widths are direct variance/scale controls and we return the integrand
// in the fiber measure, before any conversion to a surface cosine convention.
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based
// Rendering, 4th ed., §9.9, for the longitudinal sampling and scale tilt:
// https://pbr-book.org/4ed/Reflection_Models/Scattering_from_Hair.
constexpr float32 MIN_INDEX = 1.01F;
constexpr float32 MAX_INDEX = 3;
constexpr float32 MIN_VARIANCE = 0.002F;
constexpr float32 MAX_VARIANCE = 2;
constexpr float32 MIN_AZIMUTHAL_SCALE = 0.05F;
constexpr float32 MAX_AZIMUTHAL_SCALE = math::kPiF;
constexpr float32 MAX_TILT_RADIANS = 0.25F;

struct FiberInclination final
{
    float32 Sine;
    float32 Cosine;
};

struct FiberOrder final
{
    math::Vector3 Attenuation;
    float32 Sine = 0;
    float32 Cosine = 0;
    float32 Variance = 0;
    float32 AzimuthRadians = 0;
};

struct FiberDistribution final
{
    StaticArray<FiberOrder, LUDUS_FIBER_LOBE_COUNT> Orders;
    float32 Scale = 0;
    float32 AzimuthTail = 0;
    float32 AttenuationSum = 0;
};

[[nodiscard]] float32 EvaluateExponential(float32 value) noexcept
{
    return static_cast<float32>(math::Exp(float64(value)));
}

[[nodiscard]] float32 EvaluateLogarithm(float32 value) noexcept
{
    return static_cast<float32>(math::Log(float64(value)));
}

[[nodiscard]] float32 ComputeCosine(float32 sine) noexcept
{
    return math::Sqrt(math::Max(0.0F, (1 - sine) * (1 + sine)));
}

[[nodiscard]] float32 ComputeElevation(float32 sine) noexcept
{
    return math::Atan2(sine, ComputeCosine(sine));
}

[[nodiscard]] float32 ComputeFiberAzimuth(math::Vector3 directionTangent) noexcept
{
    return directionTangent.Y == 0 && directionTangent.Z == 0 ? 0 : math::Atan2(directionTangent.Z, directionTangent.Y);
}

[[nodiscard]] float32 SumChannels(math::Vector3 value) noexcept
{
    return value.X + value.Y + value.Z;
}

[[nodiscard]] float32 EvaluateScaledBessel(float32 value) noexcept
{
    // Series for exp(-x) I0(x). For large x use the scaled asymptotic series
    // directly so the peak stays finite without ever materializing exp(x).
    float32 term = 1;
    float32 sum = term;
    if (value >= LUDUS_FIBER_BESSEL_ASYMPTOTIC_START)
    {
        for (uint32 i = 1; i <= LUDUS_FIBER_BESSEL_ASYMPTOTIC_TERMS; ++i)
        {
            const float32 index = static_cast<float32>(i);
            const float32 odd = 2 * index - 1;
            term *= odd * odd / (LUDUS_FIBER_BESSEL_ASYMPTOTIC_DIVISOR * index * value);
            sum += term;
        }
        return sum / math::Sqrt(math::kTauF * value);
    }
    const float32 half = value * 0.5F;
    for (uint32 i = 1; i <= LUDUS_FIBER_BESSEL_SERIES_TERMS; ++i)
    {
        const float32 ratio = half / static_cast<float32>(i);
        term *= ratio * ratio;
        sum += term;
    }
    return sum * EvaluateExponential(-value);
}

[[nodiscard]] float32 EvaluateLongitudinal(const FiberOrder& order, FiberInclination incident) noexcept
{
    const float32 sineSum = incident.Sine + order.Sine;
    const float32 cosineDifference = incident.Cosine - order.Cosine;
    const float32 exponent = -0.5F * (sineSum * sineSum + cosineDifference * cosineDifference) / order.Variance;
    return EvaluateExponential(exponent) * EvaluateScaledBessel(incident.Cosine * order.Cosine / order.Variance) /
           (order.Variance * (1 - EvaluateExponential(-2 / order.Variance)));
}

[[nodiscard]] float32
EvaluateAzimuthal(const FiberDistribution& distribution, float32 azimuthRadians, float32 centerRadians) noexcept
{
    const float32 difference = azimuthRadians - centerRadians;
    const float32 turns = static_cast<float32>(math::Floor(float64((difference + math::kPiF) / math::kTauF)));
    const float32 exponential = EvaluateExponential(-math::Abs(difference - turns * math::kTauF) / distribution.Scale);
    const float32 denominator = 1 + exponential;
    return exponential / (distribution.Scale * denominator * denominator * (1 - 2 * distribution.AzimuthTail));
}

[[nodiscard]] float32 ComputeInternalTail(float32 thirdOrder, float32 reflectance, float32 transmission) noexcept
{
    const float32 denominator = (1 - reflectance) + reflectance * (1 - transmission);
    return denominator > 0 ? thirdOrder * reflectance * transmission / denominator : 0;
}

[[nodiscard]] FiberDistribution
MakeDistribution(const ReferenceFiberParameters& parameters, float32 signedOffset, math::Vector3 viewTangent) noexcept
{
    const float32 sine = math::Clamp(viewTangent.X, -1.0F, 1.0F);
    const float32 cosine = ComputeCosine(sine);
    const float32 azimuth = ComputeFiberAzimuth(viewTangent);
    const float32 exitSine = sine / parameters.Index;
    const float32 refractedOffset =
        signedOffset * cosine / math::Sqrt(parameters.Index * parameters.Index - sine * sine);
    const float32 distanceInRadii = 2 * ComputeCosine(refractedOffset) / ComputeCosine(exitSine);
    const float32 reflectance = ComputeDielectricFresnel(cosine * ComputeCosine(signedOffset), parameters.Index);
    const math::Vector3 transmission{EvaluateExponential(-parameters.Absorption.X * distanceInRadii),
                                     EvaluateExponential(-parameters.Absorption.Y * distanceInRadii),
                                     EvaluateExponential(-parameters.Absorption.Z * distanceInRadii)};
    const float32 transmittedInterface = 1 - reflectance;
    const math::Vector3 secondOrder = transmission * (transmittedInterface * transmittedInterface);
    const math::Vector3 thirdOrder = math::Hadamard(secondOrder, transmission) * reflectance;
    FiberDistribution distribution;
    distribution.Orders[LUDUS_FIBER_REFLECTION].Attenuation = {reflectance, reflectance, reflectance};
    distribution.Orders[LUDUS_FIBER_TRANSMISSION].Attenuation = secondOrder;
    distribution.Orders[LUDUS_FIBER_INTERNAL_REFLECTION].Attenuation = thirdOrder;
    distribution.Orders[LUDUS_FIBER_INTERNAL_TAIL].Attenuation = {
        ComputeInternalTail(thirdOrder.X, reflectance, transmission.X),
        ComputeInternalTail(thirdOrder.Y, reflectance, transmission.Y),
        ComputeInternalTail(thirdOrder.Z, reflectance, transmission.Z),
    };
    const float32 firstAngle = azimuth - 2 * ComputeElevation(signedOffset);
    const float32 nextAngle = math::kPiF + 2 * ComputeElevation(refractedOffset);
    const float32 broadVariance = parameters.Variance * LUDUS_FIBER_INTERNAL_VARIANCE_SCALE;
    const StaticArray<float32, LUDUS_FIBER_LOBE_COUNT> shifts{{-2 * parameters.TiltRadians,
                                                               parameters.TiltRadians,
                                                               LUDUS_FIBER_INTERNAL_TILT_SCALE * parameters.TiltRadians,
                                                               0}};
    const StaticArray<float32, LUDUS_FIBER_LOBE_COUNT> variances{
        {parameters.Variance,
         parameters.Variance * LUDUS_FIBER_TRANSMISSION_VARIANCE_SCALE,
         broadVariance,
         broadVariance}};
    for (usize i = 0; i < distribution.Orders.GetSize(); ++i)
    {
        FiberOrder& order = distribution.Orders[i];
        // Rotate the known sine and cosine directly. Inverting and then taking
        // the sine again loses precision around a narrow lobe at grazing.
        const float32 shiftSine = math::Sin(shifts[i]);
        const float32 shiftCosine = math::Cos(shifts[i]);
        order.Sine = sine * shiftCosine + cosine * shiftSine;
        order.Cosine = math::Abs(cosine * shiftCosine - sine * shiftSine);
        order.Variance = variances[i];
        order.AzimuthRadians = firstAngle + static_cast<float32>(i) * nextAngle;
        distribution.AttenuationSum += SumChannels(order.Attenuation);
    }
    distribution.Scale = parameters.AzimuthalScale;
    const float32 tail = EvaluateExponential(-math::kPiF / distribution.Scale);
    distribution.AzimuthTail = tail / (1 + tail);
    return distribution;
}

[[nodiscard]] ReferenceFiberEvaluation EvaluateDistribution(const FiberDistribution& distribution,
                                                            math::Vector3 lightTangent) noexcept
{
    const float32 sine = math::Clamp(lightTangent.X, -1.0F, 1.0F);
    const FiberInclination incident{ .Sine = sine, .Cosine = ComputeCosine(sine) };
    const float32 azimuth = ComputeFiberAzimuth(lightTangent);
    ReferenceFiberEvaluation evaluation;
    for (usize i = 0; i < distribution.Orders.GetSize(); ++i)
    {
        const FiberOrder& order = distribution.Orders[i];
        const float32 azimuthal = i == LUDUS_FIBER_INTERNAL_TAIL
                                      ? 1 / math::kTauF
                                      : EvaluateAzimuthal(distribution, azimuth, order.AzimuthRadians);
        evaluation.Lobes[i] = order.Attenuation * (EvaluateLongitudinal(order, incident) * azimuthal);
        evaluation.Value = evaluation.Value + evaluation.Lobes[i];
    }
    evaluation.Pdf = SumChannels(evaluation.Value) / distribution.AttenuationSum;
    return evaluation;
}
} // namespace

bool IsReferenceFiberValid(const ReferenceFiberParameters& parameters) noexcept
{
    return math::IsFinite(parameters.Absorption) == true && parameters.Absorption.X >= 0 &&
           parameters.Absorption.Y >= 0 && parameters.Absorption.Z >= 0 && parameters.Index >= MIN_INDEX &&
           parameters.Index <= MAX_INDEX && parameters.Variance >= MIN_VARIANCE &&
           parameters.Variance <= MAX_VARIANCE && parameters.AzimuthalScale >= MIN_AZIMUTHAL_SCALE &&
           parameters.AzimuthalScale <= MAX_AZIMUTHAL_SCALE && parameters.TiltRadians >= -MAX_TILT_RADIANS &&
           parameters.TiltRadians <= MAX_TILT_RADIANS;
}

ReferenceFiberEvaluation EvaluateReferenceFiber(const ReferenceFiberParameters& parameters,
                                                float32 signedOffset,
                                                math::Vector3 viewTangent,
                                                math::Vector3 lightTangent) noexcept
{
    return EvaluateDistribution(MakeDistribution(parameters, signedOffset, viewTangent), lightTangent);
}

ReferenceFiberSample SampleReferenceFiber(const ReferenceFiberParameters& parameters,
                                          float32 signedOffset,
                                          math::Vector3 viewTangent,
                                          math::Vector4 draws) noexcept
{
    const FiberDistribution distribution = MakeDistribution(parameters, signedOffset, viewTangent);
    float32 remaining = draws.X * distribution.AttenuationSum;
    usize selected = 0;
    for (usize i = 0; i < distribution.Orders.GetSize(); ++i)
    {
        const float32 mass = SumChannels(distribution.Orders[i].Attenuation);
        if (mass > 0)
        {
            selected = i; // Own any roundoff at the upper end of the CDF.
            if (remaining < mass)
            {
                break;
            }
            remaining -= mass;
        }
    }
    const FiberOrder& order = distribution.Orders[selected];
    const float32 truncatedTail = EvaluateExponential(-2 / order.Variance);
    const float32 cosine =
        draws.Y == 0
            ? -1
            : math::Clamp(1 + order.Variance * EvaluateLogarithm(draws.Y + (1 - draws.Y) * truncatedTail), -1.0F, 1.0F);
    const float32 sine = ComputeCosine(cosine);
    const float32 elevationSine =
        math::Clamp(-cosine * order.Sine + sine * math::Cos(math::kTauF * draws.Z) * order.Cosine, -1.0F, 1.0F);
    const float32 elevationCosine = ComputeCosine(elevationSine);
    const float32 quantile = distribution.AzimuthTail + draws.W * (1 - 2 * distribution.AzimuthTail);
    const float32 azimuth = selected == LUDUS_FIBER_INTERNAL_TAIL
                                ? math::kTauF * draws.W
                                : order.AzimuthRadians + distribution.Scale * (EvaluateLogarithm(quantile) -
                                                                               EvaluateLogarithm(1 - quantile));
    const math::Vector3 directionTangent{elevationSine,
                                         elevationCosine * math::Cos(azimuth),
                                         elevationCosine * math::Sin(azimuth)};
    const ReferenceFiberEvaluation evaluation = EvaluateDistribution(distribution, directionTangent);
    return {directionTangent, evaluation.Pdf > 0 ? evaluation.Value / evaluation.Pdf : math::Vector3{}, evaluation.Pdf};
}
} // namespace ludus::graphics::renderer::internal
