#pragma once
#include "dielectric.slang"
#include "math.slang"
#include "reference_fiber_layout.h"

// GPU mirror of reference_fiber.cpp. Thanks to Chiang, Bitterli, Tappan and
// Burley, "A Practical and Controllable Hair and Fur Model for Production Path
// Tracing", CGF 35(2), 2016, §§3.1–3.4 and Appendix A. The integrand is with
// respect to solid angle and already includes the fiber measure.
struct ReferenceFiberParameters
{
    float3 Absorption;
    float Index;
    float Variance;
    float AzimuthalScale;
    float TiltRadians;
};

struct ReferenceFiberEvaluation
{
    float3 Lobes[LUDUS_FIBER_LOBE_COUNT];
    float3 Value;
    float Pdf;
};

struct ReferenceFiberSample
{
    float3 DirectionTangent;
    float3 Weight;
    float Pdf;
};

struct ReferenceFiberOrder
{
    float3 Attenuation;
    float Sine;
    float Cosine;
    float Variance;
    float AzimuthRadians;
};

struct ReferenceFiberDistribution
{
    ReferenceFiberOrder Orders[LUDUS_FIBER_LOBE_COUNT];
    float Scale;
    float AzimuthTail;
    float AttenuationSum;
};

float ComputeFiberCosine(float sine)
{
    return sqrt(max(0, (1 - sine) * (1 + sine)));
}

float ComputeFiberElevation(float sine)
{
    return atan2(sine, ComputeFiberCosine(sine));
}

float ComputeFiberAzimuth(in float3 directionTangent)
{
    return directionTangent.y == 0 && directionTangent.z == 0 ? 0 : atan2(directionTangent.z, directionTangent.y);
}

float SumFiberChannels(float3 value)
{
    return value.x + value.y + value.z;
}

float EvaluateFiberScaledBessel(float value)
{
    float term = 1;
    float sum = term;
    if (value >= LUDUS_FIBER_BESSEL_ASYMPTOTIC_START)
    {
        for (uint i = 1; i <= LUDUS_FIBER_BESSEL_ASYMPTOTIC_TERMS; ++i)
        {
            float index = float(i);
            float odd = 2 * index - 1;
            term *= odd * odd / (LUDUS_FIBER_BESSEL_ASYMPTOTIC_DIVISOR * index * value);
            sum += term;
        }
        return sum / sqrt(2 * PI * value);
    }
    float halfValue = value * 0.5;
    for (uint i = 1; i <= LUDUS_FIBER_BESSEL_SERIES_TERMS; ++i)
    {
        float ratio = halfValue / float(i);
        term *= ratio * ratio;
        sum += term;
    }
    return sum * exp(-value);
}

float EvaluateFiberLongitudinal(in ReferenceFiberOrder order, float sine, float cosine)
{
    float sineSum = sine + order.Sine;
    float cosineDifference = cosine - order.Cosine;
    float exponent = -0.5 * (sineSum * sineSum + cosineDifference * cosineDifference) / order.Variance;
    return exp(exponent) * EvaluateFiberScaledBessel(cosine * order.Cosine / order.Variance) /
           (order.Variance * (1 - exp(-2 / order.Variance)));
}

float EvaluateFiberAzimuthal(float scale, float azimuthTail, float azimuthRadians, float centerRadians)
{
    float difference = azimuthRadians - centerRadians;
    float turns = floor((difference + PI) / (2 * PI));
    float exponential = exp(-abs(difference - turns * (2 * PI)) / scale);
    float denominator = 1 + exponential;
    return exponential / (scale * denominator * denominator * (1 - 2 * azimuthTail));
}

float3 ComputeFiberInternalTail(in float3 thirdOrder, float reflectance, in float3 transmission)
{
    float3 denominator = (1 - reflectance) + reflectance * (1 - transmission);
    return float3(denominator.x > 0 ? thirdOrder.x / denominator.x : 0,
                  denominator.y > 0 ? thirdOrder.y / denominator.y : 0,
                  denominator.z > 0 ? thirdOrder.z / denominator.z : 0) *
           reflectance * transmission;
}

ReferenceFiberDistribution
MakeFiberDistribution(in ReferenceFiberParameters parameters, float signedOffset, in float3 viewTangent)
{
    float sine = clamp(viewTangent.x, -1, 1);
    float cosine = ComputeFiberCosine(sine);
    float azimuth = ComputeFiberAzimuth(viewTangent);
    float exitSine = sine / parameters.Index;
    float refractedOffset = signedOffset * cosine / sqrt(parameters.Index * parameters.Index - sine * sine);
    float distanceInRadii = 2 * ComputeFiberCosine(refractedOffset) / ComputeFiberCosine(exitSine);
    float reflectance = ComputeDielectricFresnel(cosine * ComputeFiberCosine(signedOffset), parameters.Index);
    float3 transmission = exp(-parameters.Absorption * distanceInRadii);
    float transmittedInterface = 1 - reflectance;
    float3 secondOrder = transmission * (transmittedInterface * transmittedInterface);
    float3 thirdOrder = secondOrder * transmission * reflectance;
    ReferenceFiberDistribution distribution;
    distribution.Orders[LUDUS_FIBER_REFLECTION].Attenuation = reflectance;
    distribution.Orders[LUDUS_FIBER_TRANSMISSION].Attenuation = secondOrder;
    distribution.Orders[LUDUS_FIBER_INTERNAL_REFLECTION].Attenuation = thirdOrder;
    distribution.Orders[LUDUS_FIBER_INTERNAL_TAIL].Attenuation =
        ComputeFiberInternalTail(thirdOrder, reflectance, transmission);
    float firstAngle = azimuth - 2 * ComputeFiberElevation(signedOffset);
    float nextAngle = PI + 2 * ComputeFiberElevation(refractedOffset);
    float broadVariance = parameters.Variance * LUDUS_FIBER_INTERNAL_VARIANCE_SCALE;
    float4 shifts = float4(-2 * parameters.TiltRadians,
                           parameters.TiltRadians,
                           LUDUS_FIBER_INTERNAL_TILT_SCALE * parameters.TiltRadians,
                           0);
    float4 variances = float4(parameters.Variance,
                              parameters.Variance * LUDUS_FIBER_TRANSMISSION_VARIANCE_SCALE,
                              broadVariance,
                              broadVariance);
    distribution.AttenuationSum = 0;
    for (uint i = 0; i < LUDUS_FIBER_LOBE_COUNT; ++i)
    {
        // Rotate the known sine and cosine directly, preserving the near-pole
        // width of narrow lobes.
        float shiftSine = sin(shifts[i]);
        float shiftCosine = cos(shifts[i]);
        distribution.Orders[i].Sine = sine * shiftCosine + cosine * shiftSine;
        distribution.Orders[i].Cosine = abs(cosine * shiftCosine - sine * shiftSine);
        distribution.Orders[i].Variance = variances[i];
        distribution.Orders[i].AzimuthRadians = firstAngle + float(i) * nextAngle;
        distribution.AttenuationSum += SumFiberChannels(distribution.Orders[i].Attenuation);
    }
    distribution.Scale = parameters.AzimuthalScale;
    float tail = exp(-PI / distribution.Scale);
    distribution.AzimuthTail = tail / (1 + tail);
    return distribution;
}

ReferenceFiberEvaluation EvaluateFiberDistribution(in ReferenceFiberDistribution distribution, in float3 lightTangent)
{
    float sine = clamp(lightTangent.x, -1, 1);
    float cosine = ComputeFiberCosine(sine);
    float azimuth = ComputeFiberAzimuth(lightTangent);
    ReferenceFiberEvaluation evaluation;
    evaluation.Value = 0;
    for (uint i = 0; i < LUDUS_FIBER_LOBE_COUNT; ++i)
    {
        ReferenceFiberOrder order = distribution.Orders[i];
        float azimuthal =
            i == LUDUS_FIBER_INTERNAL_TAIL
                ? 1 / (2 * PI)
                : EvaluateFiberAzimuthal(distribution.Scale, distribution.AzimuthTail, azimuth, order.AzimuthRadians);
        evaluation.Lobes[i] = order.Attenuation * (EvaluateFiberLongitudinal(order, sine, cosine) * azimuthal);
        evaluation.Value += evaluation.Lobes[i];
    }
    evaluation.Pdf = SumFiberChannels(evaluation.Value) / distribution.AttenuationSum;
    return evaluation;
}

ReferenceFiberEvaluation EvaluateReferenceFiber(in ReferenceFiberParameters parameters,
                                                float signedOffset,
                                                in float3 viewTangent,
                                                in float3 lightTangent)
{
    return EvaluateFiberDistribution(MakeFiberDistribution(parameters, signedOffset, viewTangent), lightTangent);
}

ReferenceFiberSample
SampleReferenceFiber(in ReferenceFiberParameters parameters, float signedOffset, in float3 viewTangent, in float4 draws)
{
    ReferenceFiberDistribution distribution = MakeFiberDistribution(parameters, signedOffset, viewTangent);
    float remaining = draws.x * distribution.AttenuationSum;
    uint selected = 0;
    for (uint i = 0; i < LUDUS_FIBER_LOBE_COUNT; ++i)
    {
        float mass = SumFiberChannels(distribution.Orders[i].Attenuation);
        if (mass > 0)
        {
            selected = i;
            if (remaining < mass)
                break;
            remaining -= mass;
        }
    }
    ReferenceFiberOrder order = distribution.Orders[selected];
    float truncatedTail = exp(-2 / order.Variance);
    float cosine = draws.y == 0 ? -1 : clamp(1 + order.Variance * log(draws.y + (1 - draws.y) * truncatedTail), -1, 1);
    float sine = ComputeFiberCosine(cosine);
    float elevationSine = clamp(-cosine * order.Sine + sine * cos(2 * PI * draws.z) * order.Cosine, -1, 1);
    float elevationCosine = ComputeFiberCosine(elevationSine);
    float quantile = distribution.AzimuthTail + draws.w * (1 - 2 * distribution.AzimuthTail);
    float azimuth = selected == LUDUS_FIBER_INTERNAL_TAIL
                        ? 2 * PI * draws.w
                        : order.AzimuthRadians + distribution.Scale * (log(quantile) - log(1 - quantile));
    ReferenceFiberSample result;
    result.DirectionTangent = float3(elevationSine, elevationCosine * cos(azimuth), elevationCosine * sin(azimuth));
    ReferenceFiberEvaluation evaluation = EvaluateFiberDistribution(distribution, result.DirectionTangent);
    result.Pdf = evaluation.Pdf;
    result.Weight = result.Pdf > 0 ? evaluation.Value / result.Pdf : float3(0);
    return result;
}
