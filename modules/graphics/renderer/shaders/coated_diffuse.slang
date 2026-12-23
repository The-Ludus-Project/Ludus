// Generated from coated_diffuse.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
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
// Single-boundary counterpart of SampleRoughDielectric in reference_coating.cpp.
// The complete radiance weight includes the Fresnel branch and visible-normal proposal.
#include "coated_diffuse_layout.h"
#include "material.h"
#include "dielectric.slang"
#include "material_scattering.slang"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
CoatingInterfaceSample LudusCoatedDiffuseZero0()
{
    CoatingInterfaceSample value;
    value.DirectionTangent = float3(0.0f);
    value.Value = 0.0f;
    value.Pdf = 0.0f;
    value.IsTransmission = false;
    value.HasSample = false;
    return value;
}
DielectricSample LudusCoatedDiffuseZero1()
{
    DielectricSample value;
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.HasSample = false;
    return value;
}
CoatingSubstrateConnection LudusCoatedDiffuseZero2()
{
    CoatingSubstrateConnection value;
    value.Reflectance = float3(0.0f);
    value.Scale = 0.0f;
    value.Pdf = 0.0f;
    return value;
}
CoatingSubstrateSample LudusCoatedDiffuseZero3()
{
    CoatingSubstrateSample value;
    value.DirectionTangent = float3(0.0f);
    value.Weight = float3(0.0f);
    value.Pdf = 0.0f;
    value.Connection = LudusCoatedDiffuseZero2();
    value.HasSample = false;
    return value;
}
CoatingEvaluation LudusCoatedDiffuseZero4()
{
    CoatingEvaluation value;
    value.Value = float3(0.0f);
    value.Pdf = 0.0f;
    return value;
}
CoatingSample LudusCoatedDiffuseZero5()
{
    CoatingSample value;
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.MisPdf = 0.0f;
    value.Accepted = false;
    return value;
}
#line 42 "coated_diffuse.lusl"
struct CoatingRandomContext
{
    uint2 Key;
    RandomAddress Address;
};
#line 49 "coated_diffuse.lusl"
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
    return (squaredLength > 0.0f) ? (value / sqrt(squaredLength)) : float3(0.0f);
}
struct CoatingFrame
{
    float3 AxisXWorld;
    float3 AxisYWorld;
    float3 NormalWorld;
};
CoatingFrame MakeCoatingFrame(float3 normalWorld)
{
    float3 axisXWorld = NormalizeCoatingVector(cross((abs(normalWorld.z) < COATING_BASIS_SWITCH_COSINE) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f), normalWorld));
#line 87 "coated_diffuse.lusl"
    CoatingFrame result;
    result.AxisXWorld = axisXWorld;
    result.AxisYWorld = cross(normalWorld, axisXWorld);
    result.NormalWorld = normalWorld;
    return result;
}
float3 TransformCoatingToTangent(CoatingFrame frame, float3 directionWorld)
{
    return float3(dot(directionWorld, frame.AxisXWorld), dot(directionWorld, frame.AxisYWorld), dot(directionWorld, frame.NormalWorld));
}
#line 99 "coated_diffuse.lusl"
float3 TransformCoatingToWorld(CoatingFrame frame, float3 directionTangent)
{
    return NormalizeCoatingVector(((frame.AxisXWorld * directionTangent.x) + (frame.AxisYWorld * directionTangent.y)) + (frame.NormalWorld * directionTangent.z));
}
#line 104 "coated_diffuse.lusl"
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
float NextCoatingFloat(inout CoatingRandomStream inoutStream)
{
    float result = SampleRandomFloat01(inoutStream.Key, inoutStream.Address);
    inoutStream.Address.Dimension++;
    return result;
}
float3 NextCoatingThree(inout CoatingRandomStream inoutStream)
{
    float first = NextCoatingFloat(inoutStream);
    float second = NextCoatingFloat(inoutStream);
    float third = NextCoatingFloat(inoutStream);
    return float3(first, second, third);
}
float ComputeCoatingFresnel(float cosine, float eta)
{
    cosine = clamp(cosine, -1.0f, 1.0f);
    if (cosine < 0.0f)
    {
        eta = 1.0f / eta;
        cosine = -cosine;
    }
    float transmittedSineSquared = (1.0f - (cosine * cosine)) / (eta * eta);
    if (transmittedSineSquared >= 1.0f)
    {
        return 1.0f;
    }
    float transmittedCosine = sqrt(1.0f - transmittedSineSquared);
    float parallel = ((eta * cosine) - transmittedCosine) / ((eta * cosine) + transmittedCosine);
    float perpendicular = (cosine - (eta * transmittedCosine)) / (cosine + (eta * transmittedCosine));
    return ((parallel * parallel) + (perpendicular * perpendicular)) * 0.5f;
}
float ComputeCoatingDistribution(float alpha, float3 halfTangent)
{
    float cosineSquared = halfTangent.z * halfTangent.z;
    if ((cosineSquared * cosineSquared) < COATING_MIN_NORMAL_COSINE_FOURTH)
    {
#line 152 "coated_diffuse.lusl"
        return 0.0f;
    }
#line 153 "coated_diffuse.lusl"
    float alphaSquared = alpha * alpha;
    float denominator = ((halfTangent.x * halfTangent.x) + (halfTangent.y * halfTangent.y)) + ((alphaSquared * halfTangent.z) * halfTangent.z);
#line 156 "coated_diffuse.lusl"
    return alphaSquared / ((PI * denominator) * denominator);
}
float ComputeCoatingProjectedLength(float alpha, float3 directionTangent)
{
    return sqrt((directionTangent.z * directionTangent.z) + ((alpha * alpha) * ((directionTangent.x * directionTangent.x) + (directionTangent.y * directionTangent.y))));
}
#line 163 "coated_diffuse.lusl"
float ComputeCoatingGeometry(float alpha, float3 viewTangent, float3 lightTangent)
{
    float viewCosine = abs(viewTangent.z);
    float lightCosine = abs(lightTangent.z);
    return ((2.0f * viewCosine) * lightCosine) / ((ComputeCoatingProjectedLength(alpha, viewTangent) * lightCosine) + (ComputeCoatingProjectedLength(alpha, lightTangent) * viewCosine));
}
#line 171 "coated_diffuse.lusl"
float ComputeCoatingNormalPdf(float alpha, float3 viewTangent, float3 halfTangent)
{
    return ((2.0f * ComputeCoatingDistribution(alpha, halfTangent)) * abs(dot(viewTangent, halfTangent))) / (abs(viewTangent.z) + ComputeCoatingProjectedLength(alpha, viewTangent));
}
#line 176 "coated_diffuse.lusl"
float3 SampleCoatingNormal(float alpha, float3 viewTangent, float2 samples)
{
    float3 stretchedTangent = NormalizeCoatingVector(float3(alpha * viewTangent.x, alpha * viewTangent.y, viewTangent.z));
#line 180 "coated_diffuse.lusl"
    if (stretchedTangent.z < 0.0f)
    {
        stretchedTangent = -stretchedTangent;
    }
    float3 firstTangent = (stretchedTangent.z < COATING_BASIS_SWITCH_COSINE) ? NormalizeCoatingVector(cross(float3(0.0f, 0.0f, 1.0f), stretchedTangent)) : float3(1.0f, 0.0f, 0.0f);
#line 187 "coated_diffuse.lusl"
    float3 secondTangent = cross(stretchedTangent, firstTangent);
    float radius = sqrt(samples.x);
    float angle = (2.0f * PI) * samples.y;
    float diskX = radius * cos(angle);
    float diskY = radius * sin(angle);
    float blend = (1.0f + stretchedTangent.z) * 0.5f;
    float warpedY = ((1.0f - blend) * sqrt(max(0.0f, 1.0f - (diskX * diskX)))) + (blend * diskY);
    float projectedZ = sqrt(max(0.0f, (1.0f - (diskX * diskX)) - (warpedY * warpedY)));
    float3 projectedTangent = ((firstTangent * diskX) + (secondTangent * warpedY)) + (stretchedTangent * projectedZ);
    return NormalizeCoatingVector(float3(alpha * projectedTangent.x, alpha * projectedTangent.y, max(COATING_MIN_NORMAL_Z, projectedTangent.z)));
}
#line 199 "coated_diffuse.lusl"
float ComputeCoatingInterfaceWithNormal(float alpha, float eta, float3 viewTangent, float3 lightTangent, float3 halfTangent, bool isRadiance, uint choices, out float outPdf)
{
#line 208 "coated_diffuse.lusl"
    outPdf = 0.0f;
    if ((viewTangent.z == 0.0f) || (lightTangent.z == 0.0f))
    {
        return 0.0f;
    }
    bool isReflection = (viewTangent.z * lightTangent.z) > 0.0f;
    float relativeEta = (isReflection == true) ? 1.0f : ((viewTangent.z > 0.0f) ? eta : (1.0f / eta));
    if (halfTangent.z < 0.0f)
    {
        halfTangent = -halfTangent;
    }
    float viewDotHalf = dot(viewTangent, halfTangent);
    float lightDotHalf = dot(lightTangent, halfTangent);
    if ((((viewDotHalf * viewTangent.z) < 0.0f) || ((lightDotHalf * lightTangent.z) < 0.0f)) || (halfTangent.z == 0.0f))
    {
        return 0.0f;
    }
    float reflectance = ComputeCoatingFresnel(viewDotHalf, eta);
    float reflectionProbability = ((choices & COATING_REFLECTION) != 0u) ? reflectance : 0.0f;
    float transmissionProbability = ((choices & COATING_TRANSMISSION) != 0u) ? (1.0f - reflectance) : 0.0f;
    float totalProbability = reflectionProbability + transmissionProbability;
    if (totalProbability == 0.0f)
    {
        return 0.0f;
    }
    float distribution = ComputeCoatingDistribution(alpha, halfTangent);
    float geometry = ComputeCoatingGeometry(alpha, viewTangent, lightTangent);
    float normalPdf = ComputeCoatingNormalPdf(alpha, viewTangent, halfTangent);
    if (isReflection == true)
    {
        outPdf = (normalPdf * reflectionProbability) / ((COATING_REFLECTION_JACOBIAN * abs(viewDotHalf)) * totalProbability);
#line 240 "coated_diffuse.lusl"
        return ((distribution * geometry) * reflectance) / abs((COATING_REFLECTION_JACOBIAN * viewTangent.z) * lightTangent.z);
    }
#line 243 "coated_diffuse.lusl"
    float halfSum = lightDotHalf + (viewDotHalf / relativeEta);
    float denominator = halfSum * halfSum;
    if (denominator == 0.0f)
    {
        return 0.0f;
    }
    outPdf = (((normalPdf * abs(lightDotHalf)) / denominator) * transmissionProbability) / totalProbability;
    float value = (((1.0f - reflectance) * distribution) * geometry) * abs((viewDotHalf * lightDotHalf) / ((viewTangent.z * lightTangent.z) * denominator));
#line 252 "coated_diffuse.lusl"
    return (isRadiance == true) ? (value / (relativeEta * relativeEta)) : value;
}
float ComputeCoatingInterface(float alpha, float eta, float3 viewTangent, float3 lightTangent, bool isRadiance, uint choices, out float outPdf)
{
#line 262 "coated_diffuse.lusl"
    bool isReflection = (viewTangent.z * lightTangent.z) > 0.0f;
    float relativeEta = (isReflection == true) ? 1.0f : ((viewTangent.z > 0.0f) ? eta : (1.0f / eta));
    float3 halfTangent = NormalizeCoatingVector(viewTangent + (lightTangent * relativeEta));
    return ComputeCoatingInterfaceWithNormal(alpha, eta, viewTangent, lightTangent, halfTangent, isRadiance, choices, outPdf);
}
#line 274 "coated_diffuse.lusl"
struct CoatingInterfaceSample
{
    float3 DirectionTangent;
    float Value;
    float Pdf;
    bool IsTransmission;
    bool HasSample;
};
CoatingInterfaceSample SampleCoatingInterface(float alpha, float eta, float3 viewTangent, float3 samples, bool isRadiance, uint choices)
{
#line 285 "coated_diffuse.lusl"
    CoatingInterfaceSample result = LudusCoatedDiffuseZero0();
    if (viewTangent.z == 0.0f)
    {
        return result;
    }
    float3 halfTangent = SampleCoatingNormal(alpha, viewTangent, float2(samples.y, samples.z));
    float3 distributionNormalTangent = halfTangent;
    float reflectance = ComputeCoatingFresnel(dot(viewTangent, halfTangent), eta);
    float reflectionProbability = ((choices & COATING_REFLECTION) != 0u) ? reflectance : 0.0f;
    float transmissionProbability = ((choices & COATING_TRANSMISSION) != 0u) ? (1.0f - reflectance) : 0.0f;
    if ((reflectionProbability + transmissionProbability) == 0.0f)
    {
        return result;
    }
    bool isReflection = samples.x < (reflectionProbability / (reflectionProbability + transmissionProbability));
    if (isReflection == true)
    {
        result.DirectionTangent = (halfTangent * (2.0f * dot(viewTangent, halfTangent))) - viewTangent;
        if ((result.DirectionTangent.z * viewTangent.z) <= 0.0f)
        {
            return result;
        }
    }
    else
    {
        float cosine = dot(viewTangent, halfTangent);
        float relativeEta = eta;
        if (cosine < 0.0f)
        {
            relativeEta = 1.0f / relativeEta;
            halfTangent = -halfTangent;
            cosine = -cosine;
        }
        float sineSquared = max(0.0f, 1.0f - (cosine * cosine)) / (relativeEta * relativeEta);
        if (sineSquared >= 1.0f)
        {
            return result;
        }
        result.DirectionTangent = ((-viewTangent) / relativeEta) + (halfTangent * ((cosine / relativeEta) - sqrt(1.0f - sineSquared)));
#line 325 "coated_diffuse.lusl"
        if ((result.DirectionTangent.z * viewTangent.z) >= 0.0f)
        {
            return result;
        }
        result.IsTransmission = true;
    }
    result.Value = ComputeCoatingInterfaceWithNormal(alpha, eta, viewTangent, result.DirectionTangent, distributionNormalTangent, isRadiance, choices, result.Pdf);
#line 339 "coated_diffuse.lusl"
    result.HasSample = ((result.Value > 0.0f) && (result.Pdf > 0.0f)) && (result.DirectionTangent.z != 0.0f);
    return result;
}
#line 344 "coated_diffuse.lusl"
DielectricSample SampleGlassInterface(MaterialModel model, float eta, bool isViewerInside, float3 normalWorld, float3 viewWorld, float alpha, float3 samples)
{
#line 352 "coated_diffuse.lusl"
    if (((model == MaterialModel::ThinDielectric) || (alpha < LUDUS_SMOOTH_INTERFACE_ALPHA)) || (eta == 1.0f))
    {
#line 353 "coated_diffuse.lusl"
        return SampleDielectric(model, eta, isViewerInside, normalWorld, viewWorld, samples.x);
    }
#line 354 "coated_diffuse.lusl"
    DielectricSample result = LudusCoatedDiffuseZero1();
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    float relativeEta = (isViewerInside == true) ? (1.0f / eta) : eta;
    CoatingInterfaceSample sampled = SampleCoatingInterface(alpha, relativeEta, viewTangent, samples, true, COATING_ALL);
#line 360 "coated_diffuse.lusl"
    if (sampled.HasSample == false)
    {
#line 361 "coated_diffuse.lusl"
        return result;
    }
#line 362 "coated_diffuse.lusl"
    result.DirectionWorld = TransformCoatingToWorld(frame, sampled.DirectionTangent);
    result.Weight = float3((sampled.Value * abs(sampled.DirectionTangent.z)) / sampled.Pdf);
    result.HasSample = true;
    return result;
}
float3 SampleCoatingBase(float3 samples)
{
    float radius = sqrt(samples.y);
    float angle = (2.0f * PI) * samples.z;
    return float3(radius * cos(angle), radius * sin(angle), sqrt(max(0.0f, 1.0f - samples.y)));
}
float ComputeCoatingTransmittance(float thickness, float3 directionTangent)
{
    return (directionTangent.z != 0.0f) ? exp(-abs(thickness / directionTangent.z)) : 0.0f;
}
float ComputeCoatingPowerWeight(float first, float second)
{
    return (first * first) / ((first * first) + (second * second));
}
float GetCoatingMaximum(float3 value)
{
    return max(value.x, max(value.y, value.z));
}
#line 386 "coated_diffuse.lusl"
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
#line 397 "coated_diffuse.lusl"
bool HasCoatingSubstrate(CoatingMaterial layer)
{
    return (layer.IsConductor == true) || (GetCoatingMaximum(layer.BaseColor) > 0.0f);
}
#line 403 "coated_diffuse.lusl"
struct CoatingSubstrateConnection
{
    float3 Reflectance;
    float Scale;
    float Pdf;
};
CoatingSubstrateConnection ConnectCoatingSubstrate(CoatingMaterial layer, float3 outgoingTangent, float3 incidentTangent)
{
#line 412 "coated_diffuse.lusl"
    CoatingSubstrateConnection result = LudusCoatedDiffuseZero2();
    if (layer.IsConductor == false)
    {
        float pdf = abs(incidentTangent.z) / PI;
        result.Reflectance = layer.BaseColor;
        result.Scale = pdf;
        result.Pdf = pdf;
        return result;
    }
    if ((outgoingTangent.z <= 0.0f) || (incidentTangent.z <= 0.0f))
    {
#line 422 "coated_diffuse.lusl"
        return result;
    }
#line 423 "coated_diffuse.lusl"
    float3 halfTangent = NormalizeCoatingVector(outgoingTangent + incidentTangent);
    float outgoingDotHalf = dot(outgoingTangent, halfTangent);
    if ((halfTangent.z <= 0.0f) || (outgoingDotHalf <= 0.0f))
    {
#line 426 "coated_diffuse.lusl"
        return result;
    }
#line 427 "coated_diffuse.lusl"
    float alpha = layer.ConductorAlpha;
    float distribution = ComputeCoatingDistribution(alpha, halfTangent);
    float geometry = ComputeCoatingGeometry(alpha, outgoingTangent, incidentTangent);
    result.Reflectance = ComputeConductorFresnelRgb(outgoingDotHalf, layer.ConductorEta, layer.ConductorK);
    result.Scale = (distribution * geometry) / (COATING_REFLECTION_JACOBIAN * outgoingTangent.z);
    result.Pdf = ComputeCoatingNormalPdf(alpha, outgoingTangent, halfTangent) / (COATING_REFLECTION_JACOBIAN * outgoingDotHalf);
#line 434 "coated_diffuse.lusl"
    return result;
}
#line 437 "coated_diffuse.lusl"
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
    CoatingSubstrateSample result = LudusCoatedDiffuseZero3();
    if (layer.IsConductor == false)
    {
        result.DirectionTangent = SampleCoatingBase(samples);
        result.Weight = layer.BaseColor;
        result.Pdf = result.DirectionTangent.z / PI;
        result.HasSample = true;
        return result;
    }
    if (outgoingTangent.z <= 0.0f)
    {
#line 457 "coated_diffuse.lusl"
        return result;
    }
#line 458 "coated_diffuse.lusl"
    float3 normalTangent = SampleCoatingNormal(layer.ConductorAlpha, outgoingTangent, float2(samples.y, samples.z));
    float3 directionTangent = (normalTangent * (2.0f * dot(outgoingTangent, normalTangent))) - outgoingTangent;
#line 461 "coated_diffuse.lusl"
    if (directionTangent.z <= 0.0f)
    {
#line 462 "coated_diffuse.lusl"
        return result;
    }
#line 463 "coated_diffuse.lusl"
    result.Connection = ConnectCoatingSubstrate(layer, outgoingTangent, directionTangent);
    if (result.Connection.Pdf <= 0.0f)
    {
#line 465 "coated_diffuse.lusl"
        return result;
    }
#line 466 "coated_diffuse.lusl"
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
    float sum = 0.0f;
    ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_REFLECTION, sum);
    if (HasCoatingSubstrate(layer) == true)
    {
        CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_PDF_DOMAIN);
        CoatingInterfaceSample entrance = SampleCoatingInterface(alpha, eta, viewTangent, NextCoatingThree(stream), true, COATING_TRANSMISSION);
#line 483 "coated_diffuse.lusl"
        CoatingInterfaceSample exit = SampleCoatingInterface(alpha, eta, lightTangent, NextCoatingThree(stream), false, COATING_TRANSMISSION);
#line 485 "coated_diffuse.lusl"
        if ((entrance.HasSample == true) && (exit.HasSample == true))
        {
#line 488 "coated_diffuse.lusl"
            CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -entrance.DirectionTangent, NextCoatingThree(stream));
#line 490 "coated_diffuse.lusl"
            if (base.HasSample == true)
            {
                float reversePdf = ConnectCoatingSubstrate(layer, -entrance.DirectionTangent, -exit.DirectionTangent).Pdf;
#line 494 "coated_diffuse.lusl"
                sum += ComputeCoatingPowerWeight(exit.Pdf, reversePdf) * reversePdf;
                float exitPdf = 0.0f;
                ComputeCoatingInterface(alpha, eta, -base.DirectionTangent, lightTangent, true, COATING_TRANSMISSION, exitPdf);
#line 503 "coated_diffuse.lusl"
                sum += ComputeCoatingPowerWeight(base.Pdf, exitPdf) * exitPdf;
            }
        }
    }
    return (COATING_PDF_ESTIMATE_WEIGHT * sum) + ((1.0f - COATING_PDF_ESTIMATE_WEIGHT) / (COATING_REFLECTION_JACOBIAN * PI));
}
float3 EvaluateCoatingValue(CoatingMaterial layer, float3 viewTangent, float3 lightTangent, CoatingRandomContext random)
{
    float alpha = layer.Alpha;
    float eta = layer.Eta;
    float thickness = layer.Thickness;
    float unusedPdf = 0.0f;
    float reflection = ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_ALL, unusedPdf);
    float3 result = float3(reflection, reflection, reflection);
    if (HasCoatingSubstrate(layer) == false)
    {
#line 518 "coated_diffuse.lusl"
        return result;
    }
#line 519 "coated_diffuse.lusl"
    CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_EVALUATION_DOMAIN);
    CoatingInterfaceSample entrance = SampleCoatingInterface(alpha, eta, viewTangent, NextCoatingThree(stream), true, COATING_TRANSMISSION);
#line 522 "coated_diffuse.lusl"
    CoatingInterfaceSample exit = SampleCoatingInterface(alpha, eta, lightTangent, NextCoatingThree(stream), false, COATING_TRANSMISSION);
#line 524 "coated_diffuse.lusl"
    if ((entrance.HasSample == false) || (exit.HasSample == false))
    {
        return result;
    }
    float entranceWeight = (entrance.Value * abs(entrance.DirectionTangent.z)) / entrance.Pdf;
    float3 weight = float3(entranceWeight, entranceWeight, entranceWeight);
    float3 directionTangent = entrance.DirectionTangent;
    bool isAtTop = true;
    for (uint depth = 0u; depth < LUDUS_COATING_MAX_DEPTH; depth++)
    {
        float maximum = GetCoatingMaximum(weight);
        if (maximum == 0.0f)
        {
            break;
        }
        if ((depth > COATING_ROULETTE_START) && (maximum < COATING_ROULETTE_THRESHOLD))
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
            CoatingInterfaceSample reflected = SampleCoatingInterface(alpha, eta, -directionTangent, NextCoatingThree(stream), true, COATING_REFLECTION);
#line 557 "coated_diffuse.lusl"
            if (reflected.HasSample == false)
            {
                break;
            }
            weight = weight * ((reflected.Value * abs(reflected.DirectionTangent.z)) / reflected.Pdf);
            directionTangent = reflected.DirectionTangent;
        }
        else
        {
#line 567 "coated_diffuse.lusl"
            CoatingSubstrateConnection connection = ConnectCoatingSubstrate(layer, -directionTangent, -exit.DirectionTangent);
#line 569 "coated_diffuse.lusl"
            float connectionWeight = ComputeCoatingPowerWeight(exit.Pdf, connection.Pdf);
            result = result + ((weight * connection.Reflectance) * ((((connection.Scale * connectionWeight) * ComputeCoatingTransmittance(thickness, exit.DirectionTangent)) * exit.Value) / exit.Pdf));
#line 574 "coated_diffuse.lusl"
            CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, NextCoatingThree(stream));
            if (base.HasSample == false)
            {
                break;
            }
            directionTangent = base.DirectionTangent;
            weight = weight * base.Weight;
            float unusedExitPdf = 0.0f;
            float exitValue = ComputeCoatingInterface(alpha, eta, -directionTangent, lightTangent, true, COATING_TRANSMISSION, unusedExitPdf);
#line 589 "coated_diffuse.lusl"
            if (exitValue > 0.0f)
            {
#line 593 "coated_diffuse.lusl"
                float exitProposalPdf = 0.0f;
                ComputeCoatingInterface(alpha, eta, lightTangent, -directionTangent, false, COATING_TRANSMISSION, exitProposalPdf);
#line 601 "coated_diffuse.lusl"
                result = result + (weight * ((ComputeCoatingTransmittance(thickness, directionTangent) * exitValue) * ComputeCoatingPowerWeight(base.Pdf, exitProposalPdf)));
            }
        }
    }
#line 606 "coated_diffuse.lusl"
    return result;
}
#line 610 "coated_diffuse.lusl"
CoatingEvaluation EvaluateCoating(CoatingMaterial bsdf, float3 normalWorld, float3 viewWorld, float3 lightWorld, CoatingRandomContext random)
{
#line 616 "coated_diffuse.lusl"
    CoatingEvaluation result = LudusCoatedDiffuseZero4();
    if (random.Address.Dimension > COATING_MAX_EVENT)
    {
#line 618 "coated_diffuse.lusl"
        return result;
    }
#line 619 "coated_diffuse.lusl"
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    float3 lightTangent = TransformCoatingToTangent(frame, lightWorld);
    if ((viewTangent.z <= 0.0f) || (lightTangent.z <= 0.0f))
    {
#line 623 "coated_diffuse.lusl"
        return result;
    }
#line 624 "coated_diffuse.lusl"
    CoatingMaterial layer = MakeCoatingLayer(bsdf);
    if (layer.Eta == 1.0f)
    {
#line 628 "coated_diffuse.lusl"
        float transmittance = ComputeCoatingTransmittance(layer.Thickness, viewTangent) * ComputeCoatingTransmittance(layer.Thickness, lightTangent);
#line 630 "coated_diffuse.lusl"
        if (layer.IsConductor == true)
        {
            CoatingSubstrateConnection connection = ConnectCoatingSubstrate(layer, viewTangent, lightTangent);
            result.Value = connection.Reflectance * ((connection.Scale * transmittance) / lightTangent.z);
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
#line 646 "coated_diffuse.lusl"
CoatingSample SampleCoating(CoatingMaterial bsdf, float3 normalWorld, float3 viewWorld, float3 samples, CoatingRandomContext random)
{
#line 649 "coated_diffuse.lusl"
    CoatingSample result = LudusCoatedDiffuseZero5();
    if (random.Address.Dimension > COATING_MAX_EVENT)
    {
#line 651 "coated_diffuse.lusl"
        return result;
    }
#line 652 "coated_diffuse.lusl"
    CoatingFrame frame = MakeCoatingFrame(normalWorld);
    float3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    if (viewTangent.z <= 0.0f)
    {
#line 655 "coated_diffuse.lusl"
        return result;
    }
#line 656 "coated_diffuse.lusl"
    CoatingMaterial layer = MakeCoatingLayer(bsdf);
    float alpha = layer.Alpha;
    float eta = layer.Eta;
    float thickness = layer.Thickness;
    if ((eta == 1.0f) && (layer.IsConductor == true))
    {
        CoatingSubstrateSample base = SampleCoatingSubstrate(layer, viewTangent, samples);
        if (base.HasSample == false)
        {
#line 664 "coated_diffuse.lusl"
            return result;
        }
#line 665 "coated_diffuse.lusl"
        float transmittance = ComputeCoatingTransmittance(thickness, viewTangent) * ComputeCoatingTransmittance(thickness, base.DirectionTangent);
#line 667 "coated_diffuse.lusl"
        result.DirectionWorld = TransformCoatingToWorld(frame, base.DirectionTangent);
        result.Weight = base.Weight * transmittance;
        result.MisPdf = base.Pdf;
        result.Accepted = true;
        return result;
    }
    if (eta == 1.0f)
    {
        float3 directionTangent = SampleCoatingBase(samples);
        result.DirectionWorld = TransformCoatingToWorld(frame, directionTangent);
        result.Weight = bsdf.BaseColor * (ComputeCoatingTransmittance(thickness, viewTangent) * ComputeCoatingTransmittance(thickness, directionTangent));
#line 679 "coated_diffuse.lusl"
        result.MisPdf = directionTangent.z / PI;
        result.Accepted = result.MisPdf > 0.0f;
        return result;
    }
    CoatingInterfaceSample sampled = SampleCoatingInterface(alpha, eta, viewTangent, samples, true, COATING_ALL);
    if ((sampled.HasSample == false) || ((sampled.IsTransmission == true) && (HasCoatingSubstrate(layer) == false)))
    {
#line 685 "coated_diffuse.lusl"
        return result;
    }
#line 686 "coated_diffuse.lusl"
    CoatingRandomStream stream = MakeCoatingRandomStream(random, COATING_SAMPLE_DOMAIN);
    float entranceWeight = (sampled.Value * abs(sampled.DirectionTangent.z)) / sampled.Pdf;
    float3 weight = float3(entranceWeight);
    float3 directionTangent = sampled.DirectionTangent;
    bool hasExited = sampled.IsTransmission == false;
    bool isAtTop = true;
    for (uint depth = 0u; (hasExited == false) && (depth < LUDUS_COATING_MAX_DEPTH); depth++)
    {
        float maximum = GetCoatingMaximum(weight);
        if ((maximum == 0.0f) || (directionTangent.z == 0.0f))
        {
#line 696 "coated_diffuse.lusl"
            return result;
        }
#line 697 "coated_diffuse.lusl"
        if ((depth > COATING_ROULETTE_START) && (maximum < COATING_ROULETTE_THRESHOLD))
        {
            if (NextCoatingFloat(stream) >= maximum)
            {
#line 700 "coated_diffuse.lusl"
                return result;
            }
#line 701 "coated_diffuse.lusl"
            weight = weight / maximum;
        }
        weight *= ComputeCoatingTransmittance(thickness, directionTangent);
        isAtTop = isAtTop == false;
        if (isAtTop == false)
        {
            CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, NextCoatingThree(stream));
            if (base.HasSample == false)
            {
#line 709 "coated_diffuse.lusl"
                return result;
            }
#line 710 "coated_diffuse.lusl"
            directionTangent = base.DirectionTangent;
            weight *= base.Weight;
        }
        else
        {
            sampled = SampleCoatingInterface(alpha, eta, -directionTangent, NextCoatingThree(stream), true, COATING_ALL);
#line 717 "coated_diffuse.lusl"
            if (sampled.HasSample == false)
            {
#line 718 "coated_diffuse.lusl"
                return result;
            }
#line 719 "coated_diffuse.lusl"
            weight *= (sampled.Value * abs(sampled.DirectionTangent.z)) / sampled.Pdf;
            directionTangent = sampled.DirectionTangent;
            hasExited = sampled.IsTransmission;
        }
    }
    if ((hasExited == true) && (directionTangent.z > 0.0f))
    {
        result.DirectionWorld = TransformCoatingToWorld(frame, directionTangent);
        result.Weight = weight;
        result.MisPdf = EvaluateCoatingPdf(layer, viewTangent, directionTangent, random);
        result.Accepted = true;
    }
    return result;
}
// clang-format on
