// Generated from reference_fiber.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU mirror of reference_fiber.cpp. Thanks to Chiang, Bitterli, Tappan and
// Burley, "A Practical and Controllable Hair and Fur Model for Production Path
// Tracing", CGF 35(2), 2016, §§3.1–3.4 and Appendix A. The integrand is with
// respect to solid angle and already includes the fiber measure.
#include "material.h"
#include "dielectric.slang"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "reference_fiber_layout.h"
#line 14 "reference_fiber.lusl"
static const uint FIBER_LOBE_COUNT = 4u;
#line 16 "reference_fiber.lusl"
struct ReferenceFiberParameters
{
    float3 Absorption;
    float Index;
    float Variance;
    float AzimuthalScale;
    float TiltRadians;
};
#line 25 "reference_fiber.lusl"
struct ReferenceFiberEvaluation
{
    float3 Lobes[4];
    float3 Value;
    float Pdf;
};
#line 32 "reference_fiber.lusl"
struct ReferenceFiberSample
{
    float3 DirectionTangent;
    float3 Weight;
    float Pdf;
};
#line 39 "reference_fiber.lusl"
struct ReferenceFiberOrder
{
    float3 Attenuation;
    float Sine;
    float Cosine;
    float Variance;
    float AzimuthRadians;
};
#line 48 "reference_fiber.lusl"
struct ReferenceFiberDistribution
{
    ReferenceFiberOrder Orders[4];
    float Scale;
    float AzimuthTail;
    float AttenuationSum;
};
#line 56 "reference_fiber.lusl"
float ComputeFiberCosine(float sine)
{
    return sqrt(max(0.0f, (1.0f - sine) * (1.0f + sine)));
}
#line 61 "reference_fiber.lusl"
float ComputeFiberElevation(float sine)
{
    return atan2(sine, ComputeFiberCosine(sine));
}
#line 66 "reference_fiber.lusl"
float ComputeFiberAzimuth(float3 directionTangent)
{
    return ((directionTangent.y == 0.0f) && (directionTangent.z == 0.0f)) ? 0.0f : atan2(directionTangent.z, directionTangent.y);
}
#line 71 "reference_fiber.lusl"
float SumFiberChannels(float3 value)
{
    return (value.x + value.y) + value.z;
}
#line 76 "reference_fiber.lusl"
float EvaluateFiberScaledBessel(float value)
{
    float term = 1.0f;
    float sum = term;
    if (value >= 8.0f)
    {
        for (uint i = 1u; i <= 6u; i++)
        {
            float index = float(i);
            float odd = (2.0f * index) - 1.0f;
            term *= (odd * odd) / ((8.0f * index) * value);
            sum += term;
        }
        return sum / sqrt((2.0f * PI) * value);
    }
    float halfValue = value * 0.5f;
    for (uint i = 1u; i <= 16u; i++)
    {
        float ratio = halfValue / float(i);
        term *= ratio * ratio;
        sum += term;
    }
    return sum * exp(-value);
}
#line 101 "reference_fiber.lusl"
float EvaluateFiberLongitudinal(ReferenceFiberOrder order, float sine, float cosine)
{
    float sineSum = sine + order.Sine;
    float cosineDifference = cosine - order.Cosine;
    float exponent = ((-0.5f) * ((sineSum * sineSum) + (cosineDifference * cosineDifference))) / order.Variance;
    return (exp(exponent) * EvaluateFiberScaledBessel((cosine * order.Cosine) / order.Variance)) / (order.Variance * (1.0f - exp((-2.0f) / order.Variance)));
}
#line 110 "reference_fiber.lusl"
float EvaluateFiberAzimuthal(float scale, float azimuthTail, float azimuthRadians, float centerRadians)
{
    float difference = azimuthRadians - centerRadians;
    float turns = floor((difference + PI) / (2.0f * PI));
    float exponential = exp((-abs(difference - (turns * (2.0f * PI)))) / scale);
    float denominator = 1.0f + exponential;
    return exponential / (((scale * denominator) * denominator) * (1.0f - (2.0f * azimuthTail)));
}
#line 119 "reference_fiber.lusl"
float3 ComputeFiberInternalTail(float3 thirdOrder, float reflectance, float3 transmission)
{
    float3 denominator = (1.0f - reflectance) + (reflectance * (1.0f - transmission));
    return (float3((denominator.x > 0.0f) ? (thirdOrder.x / denominator.x) : 0.0f, (denominator.y > 0.0f) ? (thirdOrder.y / denominator.y) : 0.0f, (denominator.z > 0.0f) ? (thirdOrder.z / denominator.z) : 0.0f) * reflectance) * transmission;
}
#line 128 "reference_fiber.lusl"
ReferenceFiberDistribution MakeFiberDistribution(ReferenceFiberParameters parameters, float signedOffset, float3 viewTangent)
{
#line 131 "reference_fiber.lusl"
    float sine = clamp(viewTangent.x, (-1.0f), 1.0f);
    float cosine = ComputeFiberCosine(sine);
    float azimuth = ComputeFiberAzimuth(viewTangent);
    float exitSine = sine / parameters.Index;
    float refractedOffset = (signedOffset * cosine) / sqrt((parameters.Index * parameters.Index) - (sine * sine));
    float distanceInRadii = (2.0f * ComputeFiberCosine(refractedOffset)) / ComputeFiberCosine(exitSine);
    float reflectance = ComputeDielectricFresnel(cosine * ComputeFiberCosine(signedOffset), parameters.Index);
    float3 transmission = exp((-parameters.Absorption) * distanceInRadii);
    float transmittedInterface = 1.0f - reflectance;
    float3 secondOrder = transmission * (transmittedInterface * transmittedInterface);
    float3 thirdOrder = (secondOrder * transmission) * reflectance;
    ReferenceFiberDistribution distribution;
    distribution.Orders[0u].Attenuation = float3(reflectance);
    distribution.Orders[1u].Attenuation = secondOrder;
    distribution.Orders[2u].Attenuation = thirdOrder;
    distribution.Orders[3u].Attenuation = ComputeFiberInternalTail(thirdOrder, reflectance, transmission);
#line 148 "reference_fiber.lusl"
    float firstAngle = azimuth - (2.0f * ComputeFiberElevation(signedOffset));
    float nextAngle = PI + (2.0f * ComputeFiberElevation(refractedOffset));
    float broadVariance = parameters.Variance * 4.0f;
    float4 shifts = float4((-2.0f) * parameters.TiltRadians, parameters.TiltRadians, 4.0f * parameters.TiltRadians, 0.0f);
#line 155 "reference_fiber.lusl"
    float4 variances = float4(parameters.Variance, parameters.Variance * 0.25f, broadVariance, broadVariance);
#line 159 "reference_fiber.lusl"
    distribution.AttenuationSum = 0.0f;
    for (uint i = 0u; i < 4u; i++)
    {
#line 164 "reference_fiber.lusl"
        float shiftSine = sin(shifts[i]);
        float shiftCosine = cos(shifts[i]);
        distribution.Orders[i].Sine = (sine * shiftCosine) + (cosine * shiftSine);
        distribution.Orders[i].Cosine = abs((cosine * shiftCosine) - (sine * shiftSine));
        distribution.Orders[i].Variance = variances[i];
        distribution.Orders[i].AzimuthRadians = firstAngle + (float(i) * nextAngle);
        distribution.AttenuationSum += SumFiberChannels(distribution.Orders[i].Attenuation);
    }
    distribution.Scale = parameters.AzimuthalScale;
    float tail = exp((-PI) / distribution.Scale);
    distribution.AzimuthTail = tail / (1.0f + tail);
    return distribution;
}
#line 178 "reference_fiber.lusl"
ReferenceFiberEvaluation EvaluateFiberDistribution(ReferenceFiberDistribution distribution, float3 lightTangent)
{
    float sine = clamp(lightTangent.x, (-1.0f), 1.0f);
    float cosine = ComputeFiberCosine(sine);
    float azimuth = ComputeFiberAzimuth(lightTangent);
    ReferenceFiberEvaluation evaluation;
    evaluation.Value = float3(0.0f);
    for (uint i = 0u; i < 4u; i++)
    {
        ReferenceFiberOrder order = distribution.Orders[i];
        float azimuthal = (i == 3u) ? (1.0f / (2.0f * PI)) : EvaluateFiberAzimuthal(distribution.Scale, distribution.AzimuthTail, azimuth, order.AzimuthRadians);
#line 192 "reference_fiber.lusl"
        evaluation.Lobes[i] = order.Attenuation * (EvaluateFiberLongitudinal(order, sine, cosine) * azimuthal);
        evaluation.Value += evaluation.Lobes[i];
    }
    evaluation.Pdf = SumFiberChannels(evaluation.Value) / distribution.AttenuationSum;
    return evaluation;
}
#line 199 "reference_fiber.lusl"
ReferenceFiberEvaluation EvaluateReferenceFiber(ReferenceFiberParameters parameters, float signedOffset, float3 viewTangent, float3 lightTangent)
{
#line 204 "reference_fiber.lusl"
    return EvaluateFiberDistribution(MakeFiberDistribution(parameters, signedOffset, viewTangent), lightTangent);
}
#line 207 "reference_fiber.lusl"
ReferenceFiberSample SampleReferenceFiber(ReferenceFiberParameters parameters, float signedOffset, float3 viewTangent, float4 draws)
{
#line 210 "reference_fiber.lusl"
    ReferenceFiberDistribution distribution = MakeFiberDistribution(parameters, signedOffset, viewTangent);
    float remaining = draws.x * distribution.AttenuationSum;
    uint selected = 0u;
    for (uint i = 0u; i < 4u; i++)
    {
        float mass = SumFiberChannels(distribution.Orders[i].Attenuation);
        if (mass > 0.0f)
        {
            selected = i;
            if (remaining < mass)
            {
#line 220 "reference_fiber.lusl"
                break;
            }
#line 221 "reference_fiber.lusl"
            remaining -= mass;
        }
    }
    ReferenceFiberOrder order = distribution.Orders[selected];
    float truncatedTail = exp((-2.0f) / order.Variance);
    float cosine = (draws.y == 0.0f) ? (-1.0f) : clamp(1.0f + (order.Variance * log(draws.y + ((1.0f - draws.y) * truncatedTail))), (-1.0f), 1.0f);
    float sine = ComputeFiberCosine(cosine);
    float elevationSine = clamp(((-cosine) * order.Sine) + ((sine * cos((2.0f * PI) * draws.z)) * order.Cosine), (-1.0f), 1.0f);
    float elevationCosine = ComputeFiberCosine(elevationSine);
    float quantile = distribution.AzimuthTail + (draws.w * (1.0f - (2.0f * distribution.AzimuthTail)));
    float azimuth = (selected == 3u) ? ((2.0f * PI) * draws.w) : (order.AzimuthRadians + (distribution.Scale * (log(quantile) - log(1.0f - quantile))));
#line 234 "reference_fiber.lusl"
    ReferenceFiberSample result;
    result.DirectionTangent = float3(elevationSine, elevationCosine * cos(azimuth), elevationCosine * sin(azimuth));
    ReferenceFiberEvaluation evaluation = EvaluateFiberDistribution(distribution, result.DirectionTangent);
    result.Pdf = evaluation.Pdf;
    result.Weight = (result.Pdf > 0.0f) ? (evaluation.Value / result.Pdf) : float3(0.0f);
    return result;
}
// clang-format on
