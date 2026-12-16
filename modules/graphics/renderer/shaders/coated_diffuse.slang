#pragma once
#include "coated_diffuse_layout.h"
#include "dielectric.slang"
#include "material.h"
#include "material_scattering.slang"
#include "math.slang"

// Copyright 1998-2020 Matt Pharr, Wenzel Jakob and Greg Humphreys.
// SPDX-License-Identifier: Apache-2.0
// Thanks to the authors of Physically Based Rendering, 4th ed., sections 9.7 and 14.3.
// Adapted from pbrt-v4 b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f; the same
// non-scattering isotropic specialization as reference_coating.cpp. Philox domains
// and normalized path weights are Ludus choices. License: third_party/pbrt/LICENSE.txt.
// Thanks to Michał Drobot, "Practical Multilayered Materials in Call of Duty: Infinite Warfare",
// SIGGRAPH 2017 Physically Based Shading course, slide 51, for skipping diffuse work on black albedo.
// https://research.activision.com/publications/archives/practical-multilayered-materials-in-call-of-dutyinfinite-warfare
// Here the runtime shortcut retains the interface proposal and its null transmission events.
// Thanks to Drobot, slides 39 and 45-48 of the same deck, for metallic paint as one coat over a conductor. The
// conductor substrate is pbrt-v4's CoatedConductorBxDF with zero medium albedo, as in reference_coating.cpp: its index
// is divided by the coat index inside the layer and it reuses this file's GGX terms with the conductor Fresnel.
// Unlike pbrt-v4, the evaluation's exit connection after a substrate proposal is weighted by the exit proposal's
// density of the same internal direction (see "Coated conductor layer" in docs/architecture/renderer-systems.md).
struct CoatingRandomContext
{
    uint2 Key;
    RandomAddress Address;
};
/// A rough dielectric coat over an opaque substrate: Lambertian of albedo BaseColor, or, when IsConductor, an isotropic
/// rough conductor of alpha ConductorAlpha and complex index (ConductorEta, ConductorK) relative to the outside.
struct CoatingMaterial
{
    float3 BaseColor;
    float Alpha;
    float Eta;
    float Thickness;
    bool IsConductor;
    float ConductorAlpha;
    float3 ConductorEta;
    float3 ConductorK;
};
struct CoatingEvaluation
{
    float3 Value;
    float Pdf;
};
struct CoatingSample
{
    float3 DirectionWorld;
    float3 Weight;
    float MisPdf;
    bool Accepted;
};
float3 NormalizeCoatingVector(float3 value)
{
    float squaredLength = dot(value, value);
    return squaredLength > 0 ? value / sqrt(squaredLength) : float3(0);
}
struct CoatingFrame
{
    float3 AxisXWorld;
    float3 AxisYWorld;
    float3 NormalWorld;
};
CoatingFrame MakeCoatingFrame(float3 normalWorld)
{
    float3 axisXWorld = NormalizeCoatingVector(
        cross(abs(normalWorld.z) < COATING_BASIS_SWITCH_COSINE ? float3(0, 0, 1) : float3(0, 1, 0), normalWorld));
    CoatingFrame result;
    result.AxisXWorld = axisXWorld;
    result.AxisYWorld = cross(normalWorld, axisXWorld);
    result.NormalWorld = normalWorld;
    return result;
}
float3 TransformCoatingToTangent(CoatingFrame frame, float3 directionWorld)
{
    return float3(dot(directionWorld, frame.AxisXWorld),
                  dot(directionWorld, frame.AxisYWorld),
                  dot(directionWorld, frame.NormalWorld));
}
float3 TransformCoatingToWorld(CoatingFrame frame, float3 directionTangent)
{
    return NormalizeCoatingVector(frame.AxisXWorld * directionTangent.x + frame.AxisYWorld * directionTangent.y +
                                  frame.NormalWorld * directionTangent.z);
}
struct CoatingRandomStream
{
    uint2 Key;
    RandomAddress Address;
};
CoatingRandomStream MakeCoatingRandomStream(CoatingRandomContext random, uint domain)
{
    CoatingRandomStream result;
    result.Key = uint2(random.Key.x, random.Key.y ^ domain);
    result.Address = random.Address;
    result.Address.Dimension *= COATING_DIMENSIONS_PER_EVENT;
    return result;
}
float NextCoatingFloat(inout CoatingRandomStream stream)
{
    float result = SampleRandomFloat01(stream.Key, stream.Address);
    ++stream.Address.Dimension;
    return result;
}
float3 NextCoatingThree(inout CoatingRandomStream stream)
{
    float first = NextCoatingFloat(stream);
    float second = NextCoatingFloat(stream);
    float third = NextCoatingFloat(stream);
    return float3(first, second, third);
}
float ComputeCoatingFresnel(float cosine, float eta)
{
    cosine = clamp(cosine, -1.0, 1.0);
    if (cosine < 0)
    {
        eta = 1 / eta;
        cosine = -cosine;
    }
    float transmittedSineSquared = (1 - cosine * cosine) / (eta * eta);
    if (transmittedSineSquared >= 1)
    {
        return 1;
    }
    float transmittedCosine = sqrt(1 - transmittedSineSquared);
    float parallel = (eta * cosine - transmittedCosine) / (eta * cosine + transmittedCosine);
    float perpendicular = (cosine - eta * transmittedCosine) / (cosine + eta * transmittedCosine);
    return (parallel * parallel + perpendicular * perpendicular) * 0.5;
}
float ComputeCoatingDistribution(float alpha, float3 halfTangent)
{
    float cosineSquared = halfTangent.z * halfTangent.z;
    if (cosineSquared * cosineSquared < COATING_MIN_NORMAL_COSINE_FOURTH)
        return 0;
    float alphaSquared = alpha * alpha;
    float denominator =
        halfTangent.x * halfTangent.x + halfTangent.y * halfTangent.y + alphaSquared * halfTangent.z * halfTangent.z;
    return alphaSquared / (PI * denominator * denominator);
}
float ComputeCoatingProjectedLength(float alpha, float3 directionTangent)
{
    return sqrt(directionTangent.z * directionTangent.z +
                alpha * alpha * (directionTangent.x * directionTangent.x + directionTangent.y * directionTangent.y));
}
float ComputeCoatingGeometry(float alpha, float3 viewTangent, float3 lightTangent)
{
    float viewCosine = abs(viewTangent.z);
    float lightCosine = abs(lightTangent.z);
    return 2 * viewCosine * lightCosine /
           (ComputeCoatingProjectedLength(alpha, viewTangent) * lightCosine +
            ComputeCoatingProjectedLength(alpha, lightTangent) * viewCosine);
}
float ComputeCoatingNormalPdf(float alpha, float3 viewTangent, float3 halfTangent)
{
    return 2 * ComputeCoatingDistribution(alpha, halfTangent) * abs(dot(viewTangent, halfTangent)) /
           (abs(viewTangent.z) + ComputeCoatingProjectedLength(alpha, viewTangent));
}
float3 SampleCoatingNormal(float alpha, float3 viewTangent, float2 samples)
{
    float3 stretchedTangent =
        NormalizeCoatingVector(float3(alpha * viewTangent.x, alpha * viewTangent.y, viewTangent.z));
    if (stretchedTangent.z < 0)
    {
        stretchedTangent = -stretchedTangent;
    }
    float3 firstTangent = stretchedTangent.z < COATING_BASIS_SWITCH_COSINE
                              ? NormalizeCoatingVector(cross(float3(0, 0, 1), stretchedTangent))
                              : float3(1, 0, 0);
    float3 secondTangent = cross(stretchedTangent, firstTangent);
    float radius = sqrt(samples.x);
    float angle = (2 * PI) * samples.y;
    float diskX = radius * cos(angle);
    float diskY = radius * sin(angle);
    float blend = (1 + stretchedTangent.z) * 0.5;
    float warpedY = (1 - blend) * sqrt(max(0.0, 1 - diskX * diskX)) + blend * diskY;
    float projectedZ = sqrt(max(0.0, 1 - diskX * diskX - warpedY * warpedY));
    float3 projectedTangent = firstTangent * diskX + secondTangent * warpedY + stretchedTangent * projectedZ;
    return NormalizeCoatingVector(
        float3(alpha * projectedTangent.x, alpha * projectedTangent.y, max(COATING_MIN_NORMAL_Z, projectedTangent.z)));
}
float ComputeCoatingInterfaceWithNormal(float alpha,
                                        float eta,
                                        float3 viewTangent,
                                        float3 lightTangent,
                                        float3 halfTangent,
                                        bool isRadiance,
                                        uint choices,
                                        out float outPdf)
{
    outPdf = 0;
    if (viewTangent.z == 0 || lightTangent.z == 0)
    {
        return 0;
    }
    bool isReflection = viewTangent.z * lightTangent.z > 0;
    float relativeEta = isReflection == true ? 1 : (viewTangent.z > 0 ? eta : 1 / eta);
    if (halfTangent.z < 0)
    {
        halfTangent = -halfTangent;
    }
    float viewDotHalf = dot(viewTangent, halfTangent);
    float lightDotHalf = dot(lightTangent, halfTangent);
    if (viewDotHalf * viewTangent.z < 0 || lightDotHalf * lightTangent.z < 0 || halfTangent.z == 0)
    {
        return 0;
    }
    float reflectance = ComputeCoatingFresnel(viewDotHalf, eta);
    float reflectionProbability = (choices & COATING_REFLECTION) != 0 ? reflectance : 0;
    float transmissionProbability = (choices & COATING_TRANSMISSION) != 0 ? 1 - reflectance : 0;
    float totalProbability = reflectionProbability + transmissionProbability;
    if (totalProbability == 0)
    {
        return 0;
    }
    float distribution = ComputeCoatingDistribution(alpha, halfTangent);
    float geometry = ComputeCoatingGeometry(alpha, viewTangent, lightTangent);
    float normalPdf = ComputeCoatingNormalPdf(alpha, viewTangent, halfTangent);
    if (isReflection == true)
    {
        outPdf =
            normalPdf * reflectionProbability / (COATING_REFLECTION_JACOBIAN * abs(viewDotHalf) * totalProbability);
        return distribution * geometry * reflectance /
               abs(COATING_REFLECTION_JACOBIAN * viewTangent.z * lightTangent.z);
    }
    float halfSum = lightDotHalf + viewDotHalf / relativeEta;
    float denominator = halfSum * halfSum;
    if (denominator == 0)
    {
        return 0;
    }
    outPdf = normalPdf * abs(lightDotHalf) / denominator * transmissionProbability / totalProbability;
    float value = (1 - reflectance) * distribution * geometry *
                  abs(viewDotHalf * lightDotHalf / (viewTangent.z * lightTangent.z * denominator));
    return isRadiance == true ? value / (relativeEta * relativeEta) : value;
}
float ComputeCoatingInterface(float alpha,
                              float eta,
                              float3 viewTangent,
                              float3 lightTangent,
                              bool isRadiance,
                              uint choices,
                              out float outPdf)
{
    bool isReflection = viewTangent.z * lightTangent.z > 0;
    float relativeEta = isReflection == true ? 1 : (viewTangent.z > 0 ? eta : 1 / eta);
    float3 halfTangent = NormalizeCoatingVector(viewTangent + lightTangent * relativeEta);
    return ComputeCoatingInterfaceWithNormal(alpha,
                                             eta,
                                             viewTangent,
                                             lightTangent,
                                             halfTangent,
                                             isRadiance,
                                             choices,
                                             outPdf);
}
struct CoatingInterfaceSample
{
    float3 DirectionTangent;
    float Value;
    float Pdf;
    bool IsTransmission;
    bool HasSample;
};
CoatingInterfaceSample
SampleCoatingInterface(float alpha, float eta, float3 viewTangent, float3 samples, bool isRadiance, uint choices)
{
    CoatingInterfaceSample result = (CoatingInterfaceSample)0;
    if (viewTangent.z == 0)
    {
        return result;
    }
    float3 halfTangent = SampleCoatingNormal(alpha, viewTangent, float2(samples.y, samples.z));
    float3 distributionNormalTangent = halfTangent;
    float reflectance = ComputeCoatingFresnel(dot(viewTangent, halfTangent), eta);
    float reflectionProbability = (choices & COATING_REFLECTION) != 0 ? reflectance : 0;
    float transmissionProbability = (choices & COATING_TRANSMISSION) != 0 ? 1 - reflectance : 0;
    if (reflectionProbability + transmissionProbability == 0)
    {
        return result;
    }
    bool isReflection = samples.x < reflectionProbability / (reflectionProbability + transmissionProbability);
    if (isReflection == true)
    {
        result.DirectionTangent = halfTangent * (2 * dot(viewTangent, halfTangent)) - viewTangent;
        if (result.DirectionTangent.z * viewTangent.z <= 0)
        {
            return result;
        }
    }
    else
    {
        float cosine = dot(viewTangent, halfTangent);
        float relativeEta = eta;
        if (cosine < 0)
        {
            relativeEta = 1 / relativeEta;
            halfTangent = -halfTangent;
            cosine = -cosine;
        }
        float sineSquared = max(0.0, 1 - cosine * cosine) / (relativeEta * relativeEta);
        if (sineSquared >= 1)
        {
            return result;
        }
        result.DirectionTangent =
            -viewTangent / relativeEta + halfTangent * (cosine / relativeEta - sqrt(1 - sineSquared));
        if (result.DirectionTangent.z * viewTangent.z >= 0)
        {
            return result;
        }
        result.IsTransmission = true;
    }
    result.Value = ComputeCoatingInterfaceWithNormal(alpha,
                                                     eta,
                                                     viewTangent,
                                                     result.DirectionTangent,
                                                     distributionNormalTangent,
                                                     isRadiance,
                                                     choices,
                                                     result.Pdf);
    result.HasSample = result.Value > 0 && result.Pdf > 0 && result.DirectionTangent.z != 0;
    return result;
}
// Single-boundary counterpart of SampleRoughDielectric in reference_coating.cpp.
// The complete radiance weight includes the Fresnel branch and visible-normal proposal.
DielectricSample SampleGlassInterface(MaterialModel model,
                                      float eta,
                                      bool isViewerInside,
                                      float3 normalWorld,
                                      float3 viewWorld,
                                      float alpha,
                                      float3 samples)
{
    if (model == MaterialModel::ThinDielectric || alpha < LUDUS_SMOOTH_INTERFACE_ALPHA || eta == 1)
        return SampleDielectric(model, eta, isViewerInside, normalWorld, viewWorld, samples.x);
    DielectricSample result = (DielectricSample)0;
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    float relativeEta = isViewerInside == true ? 1 / eta : eta;
    CoatingInterfaceSample sampled =
        SampleCoatingInterface(alpha, relativeEta, viewTangent, samples, true, COATING_ALL);
    if (sampled.HasSample == false)
        return result;
    result.DirectionWorld = TransformCoatingToWorld(frame, sampled.DirectionTangent);
    result.Weight = sampled.Value * abs(sampled.DirectionTangent.z) / sampled.Pdf;
    result.HasSample = true;
    return result;
}
float3 SampleCoatingBase(float3 samples)
{
    float radius = sqrt(samples.y);
    float angle = (2 * PI) * samples.z;
    return float3(radius * cos(angle), radius * sin(angle), sqrt(max(0.0, 1 - samples.y)));
}
float ComputeCoatingTransmittance(float thickness, float3 directionTangent)
{
    return directionTangent.z != 0 ? exp(-abs(thickness / directionTangent.z)) : 0;
}
float ComputeCoatingPowerWeight(float first, float second)
{
    return first * first / (first * first + second * second);
}
float GetCoatingMaximum(float3 value)
{
    return max(value.x, max(value.y, value.z));
}
/// The coat material with its conductor index divided by the coat index, as seen inside the layer.
CoatingMaterial MakeCoatingLayer(CoatingMaterial bsdf)
{
    CoatingMaterial layer = bsdf;
    if (layer.IsConductor == true)
    {
        layer.ConductorEta = bsdf.ConductorEta / bsdf.Eta;
        layer.ConductorK = bsdf.ConductorK / bsdf.Eta;
    }
    return layer;
}
/// A black diffuse substrate absorbs every transmitted path; a conductor always reflects.
bool HasCoatingSubstrate(CoatingMaterial layer)
{
    return layer.IsConductor == true || GetCoatingMaximum(layer.BaseColor) > 0;
}
/// Substrate reflection toward incidentTangent seen from outgoingTangent, both in the upper hemisphere:
/// f |cos(incident)| = Reflectance * Scale, and Pdf is the substrate sampler's density of incidentTangent.
struct CoatingSubstrateConnection
{
    float3 Reflectance;
    float Scale;
    float Pdf;
};
CoatingSubstrateConnection
ConnectCoatingSubstrate(CoatingMaterial layer, float3 outgoingTangent, float3 incidentTangent)
{
    CoatingSubstrateConnection result = (CoatingSubstrateConnection)0;
    if (layer.IsConductor == false)
    {
        float pdf = abs(incidentTangent.z) / PI;
        result.Reflectance = layer.BaseColor;
        result.Scale = pdf;
        result.Pdf = pdf;
        return result;
    }
    if (outgoingTangent.z <= 0 || incidentTangent.z <= 0)
        return result;
    float3 halfTangent = NormalizeCoatingVector(outgoingTangent + incidentTangent);
    float outgoingDotHalf = dot(outgoingTangent, halfTangent);
    if (halfTangent.z <= 0 || outgoingDotHalf <= 0)
        return result;
    float alpha = layer.ConductorAlpha;
    float distribution = ComputeCoatingDistribution(alpha, halfTangent);
    float geometry = ComputeCoatingGeometry(alpha, outgoingTangent, incidentTangent);
    result.Reflectance = ComputeConductorFresnelRgb(outgoingDotHalf, layer.ConductorEta, layer.ConductorK);
    result.Scale = distribution * geometry / (COATING_REFLECTION_JACOBIAN * outgoingTangent.z);
    result.Pdf =
        ComputeCoatingNormalPdf(alpha, outgoingTangent, halfTangent) / (COATING_REFLECTION_JACOBIAN * outgoingDotHalf);
    return result;
}
/// One substrate proposal: Weight is f |cos| / pdf, and Connection the matching evaluation.
struct CoatingSubstrateSample
{
    float3 DirectionTangent;
    float3 Weight;
    float Pdf;
    CoatingSubstrateConnection Connection;
    bool HasSample;
};
CoatingSubstrateSample SampleCoatingSubstrate(CoatingMaterial layer, float3 outgoingTangent, float3 samples)
{
    CoatingSubstrateSample result = (CoatingSubstrateSample)0;
    if (layer.IsConductor == false)
    {
        result.DirectionTangent = SampleCoatingBase(samples);
        result.Weight = layer.BaseColor;
        result.Pdf = result.DirectionTangent.z / PI;
        result.HasSample = true;
        return result;
    }
    if (outgoingTangent.z <= 0)
        return result;
    float3 normalTangent = SampleCoatingNormal(layer.ConductorAlpha, outgoingTangent, float2(samples.y, samples.z));
    float3 directionTangent = normalTangent * (2 * dot(outgoingTangent, normalTangent)) - outgoingTangent;
    // A visible normal reflected below the substrate is a null proposal.
    if (directionTangent.z <= 0)
        return result;
    result.Connection = ConnectCoatingSubstrate(layer, outgoingTangent, directionTangent);
    if (result.Connection.Pdf <= 0)
        return result;
    result.DirectionTangent = directionTangent;
    result.Pdf = result.Connection.Pdf;
    result.Weight = result.Connection.Reflectance * (result.Connection.Scale / result.Pdf);
    result.HasSample = true;
    return result;
}
float EvaluateCoatingPdf(CoatingMaterial layer, float3 viewTangent, float3 lightTangent, CoatingRandomContext random)
{
    float alpha = layer.Alpha;
    float eta = layer.Eta;
    float sum = 0;
    (ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_REFLECTION, sum));
    if (HasCoatingSubstrate(layer) == true)
    {
        CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_PDF_DOMAIN);
        CoatingInterfaceSample entrance =
            SampleCoatingInterface(alpha, eta, viewTangent, NextCoatingThree(stream), true, COATING_TRANSMISSION);
        CoatingInterfaceSample exit =
            SampleCoatingInterface(alpha, eta, lightTangent, NextCoatingThree(stream), false, COATING_TRANSMISSION);
        if (entrance.HasSample == true && exit.HasSample == true)
        {
            // pbrt-v4's MIS estimate of the transmit-reflect-transmit density.
            CoatingSubstrateSample base =
                SampleCoatingSubstrate(layer, -entrance.DirectionTangent, NextCoatingThree(stream));
            if (base.HasSample == true)
            {
                float reversePdf =
                    ConnectCoatingSubstrate(layer, -entrance.DirectionTangent, -exit.DirectionTangent).Pdf;
                sum += ComputeCoatingPowerWeight(exit.Pdf, reversePdf) * reversePdf;
                float exitPdf = 0;
                (ComputeCoatingInterface(alpha,
                                         eta,
                                         -base.DirectionTangent,
                                         lightTangent,
                                         true,
                                         COATING_TRANSMISSION,
                                         exitPdf));
                sum += ComputeCoatingPowerWeight(base.Pdf, exitPdf) * exitPdf;
            }
        }
    }
    return COATING_PDF_ESTIMATE_WEIGHT * sum + (1 - COATING_PDF_ESTIMATE_WEIGHT) / (COATING_REFLECTION_JACOBIAN * PI);
}
float3 EvaluateCoatingValue(CoatingMaterial layer, float3 viewTangent, float3 lightTangent, CoatingRandomContext random)
{
    float alpha = layer.Alpha;
    float eta = layer.Eta;
    float thickness = layer.Thickness;
    float unusedPdf = 0;
    float reflection = ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_ALL, unusedPdf);
    float3 result = float3(reflection, reflection, reflection);
    if (HasCoatingSubstrate(layer) == false)
        return result;
    CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_EVALUATION_DOMAIN);
    CoatingInterfaceSample entrance =
        SampleCoatingInterface(alpha, eta, viewTangent, NextCoatingThree(stream), true, COATING_TRANSMISSION);
    CoatingInterfaceSample exit =
        SampleCoatingInterface(alpha, eta, lightTangent, NextCoatingThree(stream), false, COATING_TRANSMISSION);
    if (entrance.HasSample == false || exit.HasSample == false)
    {
        return result;
    }
    float entranceWeight = entrance.Value * abs(entrance.DirectionTangent.z) / entrance.Pdf;
    float3 weight = float3(entranceWeight, entranceWeight, entranceWeight);
    float3 directionTangent = entrance.DirectionTangent;
    bool isAtTop = true;
    for (uint depth = 0; depth < LUDUS_COATING_MAX_DEPTH; ++depth)
    {
        float maximum = GetCoatingMaximum(weight);
        if (maximum == 0)
        {
            break;
        }
        if (depth > COATING_ROULETTE_START && maximum < COATING_ROULETTE_THRESHOLD)
        {
            if (NextCoatingFloat(stream) >= maximum)
            {
                break;
            }
            weight = weight / maximum;
        }
        weight = weight * ComputeCoatingTransmittance(thickness, directionTangent);
        isAtTop = isAtTop == false;
        if (isAtTop == true)
        {
            CoatingInterfaceSample reflected = SampleCoatingInterface(alpha,
                                                                      eta,
                                                                      -directionTangent,
                                                                      NextCoatingThree(stream),
                                                                      true,
                                                                      COATING_REFLECTION);
            if (reflected.HasSample == false)
            {
                break;
            }
            weight = weight * (reflected.Value * abs(reflected.DirectionTangent.z) / reflected.Pdf);
            directionTangent = reflected.DirectionTangent;
        }
        else
        {
            // Next-event connection through the presampled exit proposal.
            CoatingSubstrateConnection connection =
                ConnectCoatingSubstrate(layer, -directionTangent, -exit.DirectionTangent);
            float connectionWeight = ComputeCoatingPowerWeight(exit.Pdf, connection.Pdf);
            result =
                result + (weight * connection.Reflectance) *
                             (connection.Scale * connectionWeight *
                              ComputeCoatingTransmittance(thickness, exit.DirectionTangent) * exit.Value / exit.Pdf);
            CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, NextCoatingThree(stream));
            if (base.HasSample == false)
            {
                break;
            }
            directionTangent = base.DirectionTangent;
            weight = (weight * base.Weight);
            float unusedExitPdf = 0;
            float exitValue = ComputeCoatingInterface(alpha,
                                                      eta,
                                                      -directionTangent,
                                                      lightTangent,
                                                      true,
                                                      COATING_TRANSMISSION,
                                                      unusedExitPdf);
            if (exitValue > 0)
            {
                // Weigh against the exit proposal's density of the same internal direction, the measure of the
                // connection above, so the two strategies' weights sum to one (reference_coating.cpp).
                float exitProposalPdf = 0;
                (ComputeCoatingInterface(alpha,
                                         eta,
                                         lightTangent,
                                         -directionTangent,
                                         false,
                                         COATING_TRANSMISSION,
                                         exitProposalPdf));
                result = result + weight * (ComputeCoatingTransmittance(thickness, directionTangent) * exitValue *
                                            ComputeCoatingPowerWeight(base.Pdf, exitProposalPdf));
            }
        }
    }
    return result;
}

/// Layered value and MIS density estimate of a coat over its substrate (reference_coating.cpp's EvaluateCoating).
CoatingEvaluation EvaluateCoating(CoatingMaterial bsdf,
                                  float3 normalWorld,
                                  float3 viewWorld,
                                  float3 lightWorld,
                                  CoatingRandomContext random)
{
    CoatingEvaluation result = (CoatingEvaluation)0;
    if (random.Address.Dimension > COATING_MAX_EVENT)
        return result;
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    float3 lightTangent = TransformCoatingToTangent(frame, lightWorld);
    if (viewTangent.z <= 0 || lightTangent.z <= 0)
        return result;
    CoatingMaterial layer = MakeCoatingLayer(bsdf);
    if (layer.Eta == 1)
    {
        // An index-matched coat neither reflects nor refracts: only the medium's absorption remains.
        float transmittance = ComputeCoatingTransmittance(layer.Thickness, viewTangent) *
                              ComputeCoatingTransmittance(layer.Thickness, lightTangent);
        if (layer.IsConductor == true)
        {
            CoatingSubstrateConnection connection = ConnectCoatingSubstrate(layer, viewTangent, lightTangent);
            result.Value = connection.Reflectance * (connection.Scale * transmittance / lightTangent.z);
            result.Pdf = connection.Pdf;
            return result;
        }
        result.Value = bsdf.BaseColor * (transmittance / PI);
        result.Pdf = lightTangent.z / PI;
        return result;
    }
    result.Value = EvaluateCoatingValue(layer, viewTangent, lightTangent, random);
    result.Pdf = EvaluateCoatingPdf(layer, viewTangent, lightTangent, random);
    return result;
}
/// Sample an internal layered path of a coat over its substrate (reference_coating.cpp's SampleCoating).
CoatingSample
SampleCoating(CoatingMaterial bsdf, float3 normalWorld, float3 viewWorld, float3 samples, CoatingRandomContext random)
{
    CoatingSample result = (CoatingSample)0;
    if (random.Address.Dimension > COATING_MAX_EVENT)
        return result;
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    if (viewTangent.z <= 0)
        return result;
    CoatingMaterial layer = MakeCoatingLayer(bsdf);
    float alpha = layer.Alpha;
    float eta = layer.Eta;
    float thickness = layer.Thickness;
    if (eta == 1 && layer.IsConductor == true)
    {
        CoatingSubstrateSample base = SampleCoatingSubstrate(layer, viewTangent, samples);
        if (base.HasSample == false)
            return result;
        float transmittance = ComputeCoatingTransmittance(thickness, viewTangent) *
                              ComputeCoatingTransmittance(thickness, base.DirectionTangent);
        result.DirectionWorld = TransformCoatingToWorld(frame, base.DirectionTangent);
        result.Weight = base.Weight * transmittance;
        result.MisPdf = base.Pdf;
        result.Accepted = true;
        return result;
    }
    if (eta == 1)
    {
        float3 directionTangent = SampleCoatingBase(samples);
        result.DirectionWorld = TransformCoatingToWorld(frame, directionTangent);
        result.Weight = bsdf.BaseColor * (ComputeCoatingTransmittance(thickness, viewTangent) *
                                          ComputeCoatingTransmittance(thickness, directionTangent));
        result.MisPdf = directionTangent.z / PI;
        result.Accepted = result.MisPdf > 0;
        return result;
    }
    CoatingInterfaceSample sampled = SampleCoatingInterface(alpha, eta, viewTangent, samples, true, COATING_ALL);
    if (sampled.HasSample == false || (sampled.IsTransmission == true && HasCoatingSubstrate(layer) == false))
        return result;
    CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_SAMPLE_DOMAIN);
    float entranceWeight = sampled.Value * abs(sampled.DirectionTangent.z) / sampled.Pdf;
    float3 weight = float3(entranceWeight);
    float3 directionTangent = sampled.DirectionTangent;
    bool hasExited = sampled.IsTransmission == false;
    bool isAtTop = true;
    for (uint depth = 0; hasExited == false && depth < LUDUS_COATING_MAX_DEPTH; ++depth)
    {
        float maximum = GetCoatingMaximum(weight);
        if (maximum == 0 || directionTangent.z == 0)
            return result;
        if (depth > COATING_ROULETTE_START && maximum < COATING_ROULETTE_THRESHOLD)
        {
            if (NextCoatingFloat(stream) >= maximum)
                return result;
            weight = weight / maximum;
        }
        weight *= ComputeCoatingTransmittance(thickness, directionTangent);
        isAtTop = isAtTop == false;
        if (isAtTop == false)
        {
            CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, NextCoatingThree(stream));
            if (base.HasSample == false)
                return result;
            directionTangent = base.DirectionTangent;
            weight *= base.Weight;
        }
        else
        {
            sampled =
                SampleCoatingInterface(alpha, eta, -directionTangent, NextCoatingThree(stream), true, COATING_ALL);
            if (sampled.HasSample == false)
                return result;
            weight *= sampled.Value * abs(sampled.DirectionTangent.z) / sampled.Pdf;
            directionTangent = sampled.DirectionTangent;
            hasExited = sampled.IsTransmission;
        }
    }
    if (hasExited == true && directionTangent.z > 0)
    {
        result.DirectionWorld = TransformCoatingToWorld(frame, directionTangent);
        result.Weight = weight;
        result.MisPdf = EvaluateCoatingPdf(layer, viewTangent, directionTangent, random);
        result.Accepted = true;
    }
    return result;
}
