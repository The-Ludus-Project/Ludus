#pragma once
#include "material.h"
#include "math.slang"

// Thanks to Romain Guy and Mathias Agopian, "Physically Based Rendering in Filament", section 4.4.2,
// https://google.github.io/filament/Filament.html#toc4.4.2. The cross product preserves sine squared near the
// highlight. The renderer uses binary32 for this term and preserves its full peak.
float ComputeGgxNormalDistribution(float3 normalWorld, float3 halfWorld, float alphaSquared)
{
    float halfCosine = saturate(dot(normalWorld, halfWorld));
    float3 crossWorld = cross(normalWorld, halfWorld);
    float halfSineSquared = halfCosine > 0 ? dot(crossWorld, crossWorld) : 1;
    float denominator = halfSineSquared + halfCosine * halfCosine * alphaSquared;
    return alphaSquared / (PI * denominator * denominator);
}

// Tangent-frame Smith GGX (Heitz, JCGT 3(2), 2014, sections 3.4 and 5.4).
// Thanks to Eric Heitz, https://jcgt.org/published/0003/02/03/paper.pdf.
float3 ComputeDirectionalGgx(float2 widths, float3 viewTangent, float3 lightTangent, float3 halfTangent)
{
    float3 scaledHalfTangent = float3(halfTangent.xy / widths, halfTangent.z);
    float denominator = dot(scaledHalfTangent, scaledHalfTangent);
    float distribution = 1 / (PI * widths.x * widths.y * denominator * denominator);
    float projectedView = length(float3(widths * viewTangent.xy, viewTangent.z));
    float projectedLight = length(float3(widths * lightTangent.xy, lightTangent.z));
    return float3(distribution,
                  .5 / (lightTangent.z * projectedView + viewTangent.z * projectedLight),
                  distribution / (2 * (viewTangent.z + projectedView)));
}

// Project the authored tangent into the final shading plane and rotate towards
// the signed bitangent. Handedness is applied before rotation.
float3 ComputeDirectionalGgxTangent(float3 normalWorld, float4 authoredWorld, float rotation)
{
    static const float BASIS_POLE_COSINE_THRESHOLD = .999;
    float3 tangentWorld = NormalizeOrZero(authoredWorld.xyz - normalWorld * dot(normalWorld, authoredWorld.xyz));
    if (all(tangentWorld == float3(0)) == true)
    {
        float3 poleWorld = abs(normalWorld.z) < BASIS_POLE_COSINE_THRESHOLD ? float3(0, 0, 1) : float3(0, 1, 0);
        tangentWorld = NormalizeOrZero(cross(poleWorld, normalWorld));
    }
    float sign = authoredWorld.w < 0 ? -1 : 1;
    return tangentWorld * cos(rotation) + cross(normalWorld, tangentWorld) * (sign * sin(rotation));
}

float3
ProjectDirectionalGgxDirection(float3 directionWorld, float3 normalWorld, float3 tangentWorld, float3 bitangentWorld)
{
    return float3(dot(directionWorld, tangentWorld),
                  dot(directionWorld, bitangentWorld),
                  dot(directionWorld, normalWorld));
}

float3 ComputeDirectionalGgxWorld(float2 widths,
                                  float3 normalWorld,
                                  float4 tangentWorld,
                                  float rotation,
                                  float3 viewWorld,
                                  float3 lightWorld,
                                  float3 halfWorld)
{
    float3 axisWorld = ComputeDirectionalGgxTangent(normalWorld, tangentWorld, rotation);
    float3 bitangentWorld = cross(normalWorld, axisWorld) * (tangentWorld.w < 0 ? -1 : 1);
    return ComputeDirectionalGgx(widths,
                                 ProjectDirectionalGgxDirection(viewWorld, normalWorld, axisWorld, bitangentWorld),
                                 ProjectDirectionalGgxDirection(lightWorld, normalWorld, axisWorld, bitangentWorld),
                                 ProjectDirectionalGgxDirection(halfWorld, normalWorld, axisWorld, bitangentWorld));
}

// Thanks to Eric Heitz, "Sampling the GGX Distribution of Visible Normals", JCGT 7(4), 2018,
// sections 3–4 and Appendix B, https://jcgt.org/published/0007/04/01/paper.pdf. Stretch and
// unstretch along the two GGX widths on either side of the visible disk warp.
float3 SampleDirectionalGgxReflection(float2 widths,
                                      float3 normalWorld,
                                      float4 tangentWorld,
                                      float rotation,
                                      float3 viewWorld,
                                      float2 disk)
{
    float3 axisWorld = ComputeDirectionalGgxTangent(normalWorld, tangentWorld, rotation);
    float3 bitangentWorld = cross(normalWorld, axisWorld) * (tangentWorld.w < 0 ? -1 : 1);
    float3 viewTangent = ProjectDirectionalGgxDirection(viewWorld, normalWorld, axisWorld, bitangentWorld);
    float3 stretchedTangent = NormalizeOrZero(float3(widths * viewTangent.xy, viewTangent.z));
    float tangentLengthSquared = dot(stretchedTangent.xy, stretchedTangent.xy);
    float3 firstTangent = tangentLengthSquared > 0
                              ? float3(-stretchedTangent.y, stretchedTangent.x, 0) / sqrt(tangentLengthSquared)
                              : float3(1, 0, 0);
    float3 secondTangent = cross(stretchedTangent, firstTangent);
    float blend = .5 * (1 + stretchedTangent.z);
    float warpedY = (1 - blend) * sqrt(max(0, 1 - disk.x * disk.x)) + blend * disk.y;
    float3 hemisphereTangent = firstTangent * disk.x + secondTangent * warpedY +
                               stretchedTangent * sqrt(max(0, 1 - disk.x * disk.x - warpedY * warpedY));
    float3 halfTangent = NormalizeOrZero(float3(widths * hemisphereTangent.xy, max(0, hemisphereTangent.z)));
    float3 halfWorld = axisWorld * halfTangent.x + bitangentWorld * halfTangent.y + normalWorld * halfTangent.z;
    float3 reflectionWorld = NormalizeOrZero(halfWorld * (2 * dot(viewWorld, halfWorld)) - viewWorld);
    return dot(normalWorld, reflectionWorld) > 0 ? reflectionWorld : float3(0);
}

// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., section 9.3,
// https://pbr-book.org/4ed/Reflection_Models/Specular_Reflection_and_Transmission:
// complex-IOR unpolarized Fresnel, matching reference_bsdf.cpp's RGB proxy.
float ComputeConductorFresnel(float cosine, float eta, float extinction)
{
    if (eta == 1 && extinction == 0)
        return 0;
    float cosineSquared = cosine * cosine;
    float sineSquared = 1 - cosineSquared;
    float etaSquared = eta * eta;
    float extinctionSquared = extinction * extinction;
    float difference = etaSquared - extinctionSquared - sineSquared;
    float magnitude = sqrt(difference * difference + 4 * etaSquared * extinctionSquared);
    float realPart = sqrt(max(0, (magnitude + difference) * 0.5));
    float first = magnitude + cosineSquared;
    float second = 2 * cosine * realPart;
    float perpendicular = (first - second) / (first + second);
    float third = cosineSquared * magnitude + sineSquared * sineSquared;
    float fourth = second * sineSquared;
    float parallel = perpendicular * (third - fourth) / (third + fourth);
    return (perpendicular + parallel) * 0.5;
}
float3 ComputeConductorFresnelRgb(float cosine, float3 eta, float3 extinction)
{
    return float3(ComputeConductorFresnel(cosine, eta.x, extinction.x),
                  ComputeConductorFresnel(cosine, eta.y, extinction.y),
                  ComputeConductorFresnel(cosine, eta.z, extinction.z));
}
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., sections 9.4 and 9.6,
// https://pbr-book.org/4ed/Reflection_Models/Conductor_BRDF: pbrt-v4's ConductorBxDF reflects specularly when
// TrowbridgeReitzDistribution::EffectivelySmooth holds. GPU twins of IsReferenceSmoothConductor and
// SampleReferenceSmoothConductor (reference_bsdf.cpp), with the same operation order.
/// True for a smooth conductor: a Conductor whose GGX widths both lie below LUDUS_SMOOTH_INTERFACE_ALPHA. Transport
/// that opts into delta conductors (optical captures and the wave-tracing template) reflects it as a mirror; every
/// other evaluation keeps its GGX lobe at the authored alpha.
bool IsSmoothConductorModel(MaterialModel model, float alphaU, float alphaV)
{
    return model == MaterialModel::Conductor && max(alphaU, alphaV) < LUDUS_SMOOTH_INTERFACE_ALPHA;
}
/// One mirror reflection of a smooth conductor: Weight is the complete throughput multiplier.
struct SmoothConductorSample
{
    float3 DirectionWorld;
    float3 Weight;
    bool HasSample;
};
/// Reflect viewWorld about the unit normalWorld, which must face it; Weight is each channel's unpolarized Fresnel
/// reflectance at the incident cosine. A view on or below the normal's side has no sample.
SmoothConductorSample SampleSmoothConductor(float3 eta, float3 extinction, float3 normalWorld, float3 viewWorld)
{
    SmoothConductorSample result = (SmoothConductorSample)0;
    float cosine = dot(normalWorld, viewWorld);
    if (cosine <= 0)
        return result;
    result.DirectionWorld = normalize(normalWorld * (2 * cosine) - viewWorld);
    result.Weight = ComputeConductorFresnelRgb(cosine, eta, extinction);
    result.HasSample = true;
    return result;
}
float ComputeMaterialSpecularProbability(MaterialModel model, float metallic)
{
    if (model == MaterialModel::Diffuse)
        return 0;
    if (model == MaterialModel::DiffuseConductorMix)
        return metallic;
    return model == MaterialModel::Conductor || model == MaterialModel::AnisotropicMetal || metallic == 1 ? 1 : 0.5;
}
bool HasRoughConductorLobe(MaterialModel model)
{
    return model == MaterialModel::Conductor || model == MaterialModel::DiffuseConductorMix;
}
/// An ordered dielectric coat over an opaque substrate, evaluated by the layered walk (scene_format::IsCoatedModel).
bool IsCoatedModel(MaterialModel model)
{
    return model == MaterialModel::CoatedDiffuse || model == MaterialModel::CoatedConductor;
}

float ComputeMaterialAlpha(MaterialModel model, float roughness, float conductorAlpha)
{
    return HasRoughConductorLobe(model) == true ? conductorAlpha : roughness * roughness;
}

// Paired with reference_bsdf.cpp. The PDF sums every lobe, including after sampling.
float4
EvaluateProjectBrdf(float3 color, float roughness, float3 weights, float3 powers, float viewCosine, float lightCosine)
{
    float viewLightCosine = min(1, viewCosine * lightCosine);
    float clampedLightCosine = min(1, lightCosine);
    float3 exponents = (1 - roughness) * powers;
    float3 scales = weights * (exponents + 2) / (2 * PI);
    float3 viewLightPowers = pow(viewLightCosine, exponents);
    viewLightPowers = select(exponents == 0, float3(1), viewLightPowers);
    float total = weights.x + weights.y + weights.z;
    return float4(color * (dot(scales, viewLightPowers) / total),
                  dot(scales, pow(clampedLightCosine, exponents + 1)) / total);
}

float3 SampleProjectBrdfDirection(float roughness,
                                  float3 weights,
                                  float3 powers,
                                  float3 normalWorld,
                                  float3 viewWorld,
                                  float3 samples)
{
    if (dot(normalWorld, viewWorld) <= 0)
        return 0;
    float firstTwoWeights = weights.x + weights.y;
    float selector = samples.x * (firstTwoWeights + weights.z);
    bool shouldSelectFirst = selector < weights.x || (weights.y == 0 && weights.z == 0);
    uint lobe = shouldSelectFirst == true ? 0 : (selector < firstTwoWeights || weights.z == 0 ? 1 : 2);
    float exponent = (1 - roughness) * powers[lobe];
    float cosine = pow(1 - samples.y, 1 / (exponent + 2));
    float radius = sqrt(max(0, 1 - cosine * cosine));
    float angle = 2 * PI * samples.z;
    // Match the CPU oracle's basis selection near the poles.
    static const float PROJECT_BRDF_BASIS_POLE_COSINE = .999;
    float3 poleWorld = abs(normalWorld.z) < PROJECT_BRDF_BASIS_POLE_COSINE ? float3(0, 0, 1) : float3(0, 1, 0);
    float3 axisXWorld = NormalizeOrZero(cross(poleWorld, normalWorld));
    float3 axisYWorld = cross(normalWorld, axisXWorld);
    return NormalizeOrZero(radius * (cos(angle) * axisXWorld + sin(angle) * axisYWorld) + cosine * normalWorld);
}
