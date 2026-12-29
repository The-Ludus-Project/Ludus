// Generated from material_scattering.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Romain Guy and Mathias Agopian, "Physically Based Rendering in Filament", section 4.4.2,
// https://google.github.io/filament/Filament.html#toc4.4.2. The cross product preserves sine squared near the
// highlight. The renderer uses binary32 for this term and preserves its full peak.
// Tangent-frame Smith GGX (Heitz, JCGT 3(2), 2014, sections 3.4 and 5.4).
// Thanks to Eric Heitz, https://jcgt.org/published/0003/02/03/paper.pdf.
// Project the authored tangent into the final shading plane and rotate towards
// the signed bitangent. Handedness is applied before rotation.
// Thanks to Eric Heitz, "Sampling the GGX Distribution of Visible Normals", JCGT 7(4), 2018,
// sections 3–4 and Appendix B, https://jcgt.org/published/0007/04/01/paper.pdf. Stretch and
// unstretch along the two GGX widths on either side of the visible disk warp.
// Thanks to Jonathan Dupuy and Anis Benyoub, "Sampling Visible GGX Normals with Spherical Caps",
// High-Performance Graphics 2023, https://arxiv.org/abs/2306.05044 (Listing 1): sample the same
// anisotropic visible-normal density without constructing a tangent basis around the stretched view.
// `samples.x` is the cap height uniform and `samples.y` is the azimuth turn.
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., section 9.3,
// https://pbr-book.org/4ed/Reflection_Models/Specular_Reflection_and_Transmission:
// complex-IOR unpolarized Fresnel, matching reference_bsdf.cpp's RGB proxy.
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., sections 9.4 and 9.6,
// https://pbr-book.org/4ed/Reflection_Models/Conductor_BRDF: pbrt-v4's ConductorBxDF reflects specularly when
// TrowbridgeReitzDistribution::EffectivelySmooth holds. GPU twins of IsReferenceSmoothConductor and
// SampleReferenceSmoothConductor (reference_bsdf.cpp), with the same operation order.
// Paired with reference_bsdf.cpp. The PDF sums every lobe, including after sampling.
#include "material.h"
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
SmoothConductorSample LudusMaterialScatteringZero0()
{
    SmoothConductorSample value;
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.HasSample = false;
    return value;
}
#line 8 "material_scattering.lusl"
float ComputeGgxNormalDistribution(float3 normalWorld, float3 halfWorld, float alphaSquared)
{
    float halfCosine = saturate(dot(normalWorld, halfWorld));
    float3 crossWorld = cross(normalWorld, halfWorld);
    float halfSineSquared = (halfCosine > 0.0f) ? dot(crossWorld, crossWorld) : 1.0f;
    float denominator = halfSineSquared + ((halfCosine * halfCosine) * alphaSquared);
    return alphaSquared / ((PI * denominator) * denominator);
}
#line 19 "material_scattering.lusl"
float3 ComputeDirectionalGgx(float2 widths, float3 viewTangent, float3 lightTangent, float3 halfTangent)
{
    float3 scaledHalfTangent = float3(halfTangent.xy / widths, halfTangent.z);
    float denominator = dot(scaledHalfTangent, scaledHalfTangent);
    float distribution = 1.0f / ((((PI * widths.x) * widths.y) * denominator) * denominator);
    float projectedView = length(float3(widths * viewTangent.xy, viewTangent.z));
    float projectedLight = length(float3(widths * lightTangent.xy, lightTangent.z));
    return float3(distribution, 0.5f / ((lightTangent.z * projectedView) + (viewTangent.z * projectedLight)), distribution / (2.0f * (viewTangent.z + projectedView)));
}
#line 33 "material_scattering.lusl"
float3 ComputeDirectionalGgxTangent(float3 normalWorld, float4 authoredWorld, float rotation)
{
    float BASIS_POLE_COSINE_THRESHOLD = 0.999f;
    float3 tangentWorld = NormalizeOrZero(authoredWorld.xyz - (normalWorld * dot(normalWorld, authoredWorld.xyz)));
    if (all(tangentWorld == float3(0.0f)) == true)
    {
        float3 poleWorld = (abs(normalWorld.z) < BASIS_POLE_COSINE_THRESHOLD) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
        tangentWorld = NormalizeOrZero(cross(poleWorld, normalWorld));
    }
    float sign = (authoredWorld.w < 0.0f) ? (-1.0f) : 1.0f;
    return (tangentWorld * cos(rotation)) + (cross(normalWorld, tangentWorld) * (sign * sin(rotation)));
}
#line 46 "material_scattering.lusl"
float3 ProjectDirectionalGgxDirection(float3 directionWorld, float3 normalWorld, float3 tangentWorld, float3 bitangentWorld)
{
#line 49 "material_scattering.lusl"
    return float3(dot(directionWorld, tangentWorld), dot(directionWorld, bitangentWorld), dot(directionWorld, normalWorld));
}
#line 54 "material_scattering.lusl"
float3 ComputeDirectionalGgxWorld(float2 widths, float3 normalWorld, float4 tangentWorld, float rotation, float3 viewWorld, float3 lightWorld, float3 halfWorld)
{
#line 62 "material_scattering.lusl"
    float3 axisWorld = ComputeDirectionalGgxTangent(normalWorld, tangentWorld, rotation);
    float3 bitangentWorld = cross(normalWorld, axisWorld) * ((tangentWorld.w < 0.0f) ? (-1.0f) : 1.0f);
    return ComputeDirectionalGgx(widths, ProjectDirectionalGgxDirection(viewWorld, normalWorld, axisWorld, bitangentWorld), ProjectDirectionalGgxDirection(lightWorld, normalWorld, axisWorld, bitangentWorld), ProjectDirectionalGgxDirection(halfWorld, normalWorld, axisWorld, bitangentWorld));
}
#line 73 "material_scattering.lusl"
float3 SampleDirectionalGgxReflection(float2 widths, float3 normalWorld, float4 tangentWorld, float rotation, float3 viewWorld, float2 disk)
{
#line 80 "material_scattering.lusl"
    float3 axisWorld = ComputeDirectionalGgxTangent(normalWorld, tangentWorld, rotation);
    float3 bitangentWorld = cross(normalWorld, axisWorld) * ((tangentWorld.w < 0.0f) ? (-1.0f) : 1.0f);
    float3 viewTangent = ProjectDirectionalGgxDirection(viewWorld, normalWorld, axisWorld, bitangentWorld);
    float3 stretchedTangent = NormalizeOrZero(float3(widths * viewTangent.xy, viewTangent.z));
    float tangentLengthSquared = dot(stretchedTangent.xy, stretchedTangent.xy);
    float3 firstTangent = (tangentLengthSquared > 0.0f) ? (float3(-stretchedTangent.y, stretchedTangent.x, 0.0f) / sqrt(tangentLengthSquared)) : float3(1.0f, 0.0f, 0.0f);
#line 88 "material_scattering.lusl"
    float3 secondTangent = cross(stretchedTangent, firstTangent);
    float blend = 0.5f * (1.0f + stretchedTangent.z);
    float warpedY = ((1.0f - blend) * sqrt(max(0.0f, 1.0f - (disk.x * disk.x)))) + (blend * disk.y);
    float3 hemisphereTangent = ((firstTangent * disk.x) + (secondTangent * warpedY)) + (stretchedTangent * sqrt(max(0.0f, (1.0f - (disk.x * disk.x)) - (warpedY * warpedY))));
#line 93 "material_scattering.lusl"
    float3 halfTangent = NormalizeOrZero(float3(widths * hemisphereTangent.xy, max(0.0f, hemisphereTangent.z)));
    float3 halfWorld = ((axisWorld * halfTangent.x) + (bitangentWorld * halfTangent.y)) + (normalWorld * halfTangent.z);
    float3 reflectionWorld = NormalizeOrZero((halfWorld * (2.0f * dot(viewWorld, halfWorld))) - viewWorld);
    return (dot(normalWorld, reflectionWorld) > 0.0f) ? reflectionWorld : float3(0.0f);
}
#line 103 "material_scattering.lusl"
float3 SampleDirectionalGgxSphericalCapReflection(float2 widths, float3 normalWorld, float4 tangentWorld, float rotation, float3 viewWorld, float2 samples)
{
#line 110 "material_scattering.lusl"
    float3 axisWorld = ComputeDirectionalGgxTangent(normalWorld, tangentWorld, rotation);
    float3 bitangentWorld = cross(normalWorld, axisWorld) * ((tangentWorld.w < 0.0f) ? (-1.0f) : 1.0f);
    float3 viewTangent = ProjectDirectionalGgxDirection(viewWorld, normalWorld, axisWorld, bitangentWorld);
    float3 stretchedTangent = NormalizeOrZero(float3(widths * viewTangent.xy, viewTangent.z));
    float2 azimuth = ComputeUnitAzimuth(samples.y);
    float capZ = ((1.0f - samples.x) * (1.0f + stretchedTangent.z)) - stretchedTangent.z;
    float sine = sqrt(max(0.0f, 1.0f - (capZ * capZ)));
    float3 hemisphereTangent = float3(sine * azimuth.x, sine * azimuth.y, capZ) + stretchedTangent;
    float3 halfTangent = NormalizeOrZero(float3(widths * hemisphereTangent.xy, max(0.0f, hemisphereTangent.z)));
    float3 halfWorld = ((axisWorld * halfTangent.x) + (bitangentWorld * halfTangent.y)) + (normalWorld * halfTangent.z);
    float3 reflectionWorld = NormalizeOrZero((halfWorld * (2.0f * dot(viewWorld, halfWorld))) - viewWorld);
    return (dot(normalWorld, reflectionWorld) > 0.0f) ? reflectionWorld : float3(0.0f);
}
#line 127 "material_scattering.lusl"
float ComputeConductorFresnel(float cosine, float eta, float extinction)
{
    if ((eta == 1.0f) && (extinction == 0.0f))
    {
        return 0.0f;
    }
    float cosineSquared = cosine * cosine;
    float sineSquared = 1.0f - cosineSquared;
    float etaSquared = eta * eta;
    float extinctionSquared = extinction * extinction;
    float difference = (etaSquared - extinctionSquared) - sineSquared;
    float magnitude = sqrt((difference * difference) + ((4.0f * etaSquared) * extinctionSquared));
    float realPart = sqrt(max(0.0f, (magnitude + difference) * 0.5f));
    float first = magnitude + cosineSquared;
    float second = (2.0f * cosine) * realPart;
    float perpendicular = (first - second) / (first + second);
    float third = (cosineSquared * magnitude) + (sineSquared * sineSquared);
    float fourth = second * sineSquared;
    float parallel = (perpendicular * (third - fourth)) / (third + fourth);
    return (perpendicular + parallel) * 0.5f;
}
float3 ComputeConductorFresnelRgb(float cosine, float3 eta, float3 extinction)
{
    return float3(ComputeConductorFresnel(cosine, eta.x, extinction.x), ComputeConductorFresnel(cosine, eta.y, extinction.y), ComputeConductorFresnel(cosine, eta.z, extinction.z));
}
#line 161 "material_scattering.lusl"
bool IsSmoothConductorModel(MaterialModel model, float alphaU, float alphaV)
{
    return (model == MaterialModel::Conductor) && (max(alphaU, alphaV) < LUDUS_SMOOTH_INTERFACE_ALPHA);
}
#line 166 "material_scattering.lusl"
struct SmoothConductorSample
{
    float3 DirectionWorld;
    float3 Weight;
    bool HasSample;
};
#line 174 "material_scattering.lusl"
SmoothConductorSample SampleSmoothConductor(float3 eta, float3 extinction, float3 normalWorld, float3 viewWorld)
{
    SmoothConductorSample result = LudusMaterialScatteringZero0();
    float cosine = dot(normalWorld, viewWorld);
    if (cosine <= 0.0f)
    {
        return result;
    }
    result.DirectionWorld = normalize((normalWorld * (2.0f * cosine)) - viewWorld);
    result.Weight = ComputeConductorFresnelRgb(cosine, eta, extinction);
    result.HasSample = true;
    return result;
}
float ComputeMaterialSpecularProbability(MaterialModel model, float metallic)
{
    if (model == MaterialModel::Diffuse)
    {
        return 0.0f;
    }
    if (model == MaterialModel::DiffuseConductorMix)
    {
        return metallic;
    }
    return (((model == MaterialModel::Conductor) || (model == MaterialModel::AnisotropicMetal)) || (metallic == 1.0f)) ? 1.0f : 0.5f;
}
bool HasRoughConductorLobe(MaterialModel model)
{
    return (model == MaterialModel::Conductor) || (model == MaterialModel::DiffuseConductorMix);
}
#line 204 "material_scattering.lusl"
bool IsCoatedModel(MaterialModel model)
{
    return (model == MaterialModel::CoatedDiffuse) || (model == MaterialModel::CoatedConductor);
}
#line 209 "material_scattering.lusl"
float ComputeMaterialAlpha(MaterialModel model, float roughness, float conductorAlpha)
{
    return (HasRoughConductorLobe(model) == true) ? conductorAlpha : (roughness * roughness);
}
#line 215 "material_scattering.lusl"
float4 EvaluateProjectBrdf(float3 color, float roughness, float3 weights, float3 powers, float viewCosine, float lightCosine)
{
#line 218 "material_scattering.lusl"
    float viewLightCosine = min(1.0f, viewCosine * lightCosine);
    float clampedLightCosine = min(1.0f, lightCosine);
    float3 exponents = (1.0f - roughness) * powers;
    float3 scales = (weights * (exponents + 2.0f)) / (2.0f * PI);
    float3 viewLightPowers = pow(viewLightCosine, exponents);
    viewLightPowers = select(exponents == float3(0.0f), float3(1.0f), viewLightPowers);
    float total = (weights.x + weights.y) + weights.z;
    return float4(color * (dot(scales, viewLightPowers) / total), dot(scales, pow(clampedLightCosine, exponents + 1.0f)) / total);
}
#line 229 "material_scattering.lusl"
float3 SampleProjectBrdfDirection(float roughness, float3 weights, float3 powers, float3 normalWorld, float3 viewWorld, float3 samples)
{
#line 236 "material_scattering.lusl"
    if (dot(normalWorld, viewWorld) <= 0.0f)
    {
        return float3(0.0f);
    }
    float firstTwoWeights = weights.x + weights.y;
    float selector = samples.x * (firstTwoWeights + weights.z);
    bool shouldSelectFirst = (selector < weights.x) || ((weights.y == 0.0f) && (weights.z == 0.0f));
    uint lobe = (shouldSelectFirst == true) ? 0u : (((selector < firstTwoWeights) || (weights.z == 0.0f)) ? 1u : 2u);
    float exponent = (1.0f - roughness) * powers[lobe];
    float cosine = pow(1.0f - samples.y, 1.0f / (exponent + 2.0f));
    float radius = sqrt(max(0.0f, 1.0f - (cosine * cosine)));
    float angle = (2.0f * PI) * samples.z;
#line 249 "material_scattering.lusl"
    float PROJECT_BRDF_BASIS_POLE_COSINE = 0.999f;
    float3 poleWorld = (abs(normalWorld.z) < PROJECT_BRDF_BASIS_POLE_COSINE) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
    float3 axisXWorld = NormalizeOrZero(cross(poleWorld, normalWorld));
    float3 axisYWorld = cross(normalWorld, axisXWorld);
    return NormalizeOrZero((radius * ((cos(angle) * axisXWorld) + (sin(angle) * axisYWorld))) + (cosine * normalWorld));
}
// clang-format on
