// Generated from reference_light_sampling.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Scene-independent pieces of RT1's resampled estimator, ReferenceLightSampling::ResampledProjectedSolidAngle (sampler
// version 2) and ResampledFormFactor (sampler version 3, with Hill and Heitz's approximate target):
// the receiver frame and LTC, the triangle's two light techniques, Peters' clamped optimal MIS weights, the surrogate
// light density and the triangle-plane intersection. Each function ports its C++ counterpart in
// src/reference_light_sampling.cpp step for step; renderer_reference.slang adds the scene-dependent target, Z-hat and
// reservoir. The includer includes FoundationMath's projected_solid_angle.slang and linearly_transformed_cosine.slang
// and the renderer's ltc_table.slang (with its table binding) first. The estimator is
// docs/architecture/many-area-light-sampling-reference-review.md; the ris-projected-solid-angle template's
// projected_solid_angle_light.slang implements the same pieces for its one bounce.
//
// Thanks to Ishaan Shah, Aakash KT and P. J. Narayanan, "Combining Resampled Importance and Projected Solid Angle
// Samplings for Many Area Light Rendering", SIGGRAPH Asia 2023 Technical Communications,
// https://doi.org/10.1145/3610543.3626165, sections 3 and 4, and to Christoph Peters, "BRDF Importance Sampling for
// Polygonal Lights", ACM Transactions on Graphics 40(4), Article 140, 2021, https://doi.org/10.1145/3450626.3459672,
// sections 4.1-4.3. See src/internal/reference_light_sampling.h for the adopted ideas and departures.
// Peters 2021, section 4.2: the clamp keeps the diffuse technique, and so the target, positive above the horizon.
// Schlick's dielectric F0 of the frozen reflection model.
// Above this |n.z| the frame's helper axis switches from +z to +y, as SampleBsdfDirection's frame does.
// Peters' visibility estimate v; a frozen constant of sampler versions 2 and 3.
// REFERENCE_APPROXIMATE_TARGET_DEFENSIVE_FRACTION of reference_light_sampling.h; frozen with sampler version 3.
// The receiver's shading frame (+z the unit shading normal) and its two light techniques: ReferenceReceiverFrame.
// MakeReferenceReceiverFrame: unit normalWorld and viewWorld; the frozen BSDF's base color, metallic and perceptual
// roughness.
// ReferenceTriangleLight: one emissive triangle prepared for both light techniques at one receiver.
// TryPrepareReferenceTriangleLight: false for a nonfinite vertex in the shading frame or after the LTC transform; an
// empty or edge-on clip succeeds with a zero integral, which disables that technique.
// The triangle relative to the receiver, in its shading frame.
// TryApproximateReferenceTriangleIntegrals: sampler version 3's (E_0, E_1) from Hill and Heitz's clipped proxy-sphere
// form factor, with the defensive term on E_0. False for a nonfinite vertex before or after the LTC transform.
// EvaluateReferenceLightTechniqueDensities: (p_0, p_1) for a unit world direction through the triangle.
// ComputeReferenceLightTechniqueWeights: Peters' clamped optimal MIS weights (w_0, w_1), which sum to one wherever a
// density is positive.
// EvaluateReferenceSurrogateProbability: P-tilde(t) = P_E min(p-hat(t) / Z-hat, min(1, M p_src(t))), with the
// inclusion bound when Z-hat is zero.
// TryIntersectReferenceTrianglePlane: outBarycentric weights position1World (x) and position2World (y). False, with
// zero outputs, for a direction parallel to the plane, a plane behind the origin or a point outside the triangle.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "projected_solid_angle.slang"
#line 1 "reference_light_sampling.lusl"
static const uint REFERENCE_LIGHT_SAMPLING_COLUMN_COUNT = 3u;
#line 10 "projected_solid_angle.luslh"
static const uint LudusReferenceLightSamplingINPUTCapacity = 7u;
static const uint LudusReferenceLightSamplingCLIPPEDCapacity = 8u;
#line 60 "reference_light_sampling.lusl"
static const float3 REFERENCE_LUMINANCE_WEIGHTS = float3(0.2126f, 0.7152f, 0.0722f);
#line 62 "reference_light_sampling.lusl"
static const float REFERENCE_MINIMUM_DIFFUSE_TECHNIQUE_ALBEDO = 0.01f;
#line 64 "reference_light_sampling.lusl"
static const float REFERENCE_DIELECTRIC_SPECULAR_REFLECTANCE = 0.04f;
#line 66 "reference_light_sampling.lusl"
static const float REFERENCE_FRAME_HELPER_AXIS_LIMIT = 0.999f;
#line 68 "reference_light_sampling.lusl"
static const float REFERENCE_LIGHT_TECHNIQUE_VISIBILITY = 0.5f;
#line 70 "reference_light_sampling.lusl"
static const float REFERENCE_APPROXIMATE_TARGET_DEFENSIVE_FRACTION = 0.015625f;
static const uint REFERENCE_DIFFUSE_TECHNIQUE = 0u;
static const uint REFERENCE_SPECULAR_TECHNIQUE = 1u;
#line 74 "reference_light_sampling.lusl"
float ComputeReferenceLuminance(float3 value)
{
    return dot(value, REFERENCE_LUMINANCE_WEIGHTS);
}
#line 80 "reference_light_sampling.lusl"
struct ReferenceReceiverFrame
{
    float3 PositionWorld;
    float3 TangentWorld;
    float3 BitangentWorld;
    float3 NormalWorld;
#line 87 "reference_light_sampling.lusl"
    LinearlyTransformedCosine Specular;
    bool HasSpecular;
#line 90 "reference_light_sampling.lusl"
    float DiffuseAlbedoLuminance;
    float SpecularAlbedoLuminance;
};
#line 94 "reference_light_sampling.lusl"
float3 TransformReferenceWorldToTangent(ReferenceReceiverFrame frame, float3 vectorWorld)
{
    return float3(dot(vectorWorld, frame.TangentWorld), dot(vectorWorld, frame.BitangentWorld), dot(vectorWorld, frame.NormalWorld));
}
#line 101 "reference_light_sampling.lusl"
float3 TransformReferenceTangentToWorld(ReferenceReceiverFrame frame, float3 vectorTangent)
{
    return ((frame.TangentWorld * vectorTangent.x) + (frame.BitangentWorld * vectorTangent.y)) + (frame.NormalWorld * vectorTangent.z);
}
#line 109 "reference_light_sampling.lusl"
ReferenceReceiverFrame MakeReferenceReceiverFrame(float3 positionWorld, float3 normalWorld, float3 viewWorld, float3 baseColor, float metallic, float roughness)
{
#line 116 "reference_light_sampling.lusl"
    ReferenceReceiverFrame frame;
    frame.PositionWorld = positionWorld;
    frame.NormalWorld = normalWorld;
    float3 helperWorld = (abs(normalWorld.z) < REFERENCE_FRAME_HELPER_AXIS_LIMIT) ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f);
    frame.TangentWorld = NormalizeOrZero(cross(helperWorld, normalWorld));
    frame.BitangentWorld = cross(normalWorld, frame.TangentWorld);
    float3 specularReflectance = (float3(REFERENCE_DIELECTRIC_SPECULAR_REFLECTANCE) * (1.0f - metallic)) + (baseColor * metallic);
#line 125 "reference_light_sampling.lusl"
    SpecularLtc specular = LookupSpecularLtc(roughness, TransformReferenceWorldToTangent(frame, viewWorld), specularReflectance);
#line 127 "reference_light_sampling.lusl"
    frame.HasSpecular = TryMakeLinearlyTransformedCosine(specular.InverseTransform, frame.Specular);
    frame.SpecularAlbedoLuminance = (frame.HasSpecular == true) ? max(ComputeReferenceLuminance(ComputeSpecularLtcAlbedo(specular, specularReflectance)), 0.0f) : 0.0f;
#line 132 "reference_light_sampling.lusl"
    float3 diffuseAlbedo = max((baseColor * (1.0f - metallic)) * (float3(1.0f) - specularReflectance), float3(REFERENCE_MINIMUM_DIFFUSE_TECHNIQUE_ALBEDO));
#line 134 "reference_light_sampling.lusl"
    frame.DiffuseAlbedoLuminance = ComputeReferenceLuminance(diffuseAlbedo);
    return frame;
}
#line 139 "reference_light_sampling.lusl"
struct ReferenceTriangleLight
{
    ProjectedSolidAnglePolygon Diffuse;
    LinearlyTransformedCosinePolygon Specular;
    float DiffuseIntegral;
    float SpecularIntegral;
};
#line 147 "reference_light_sampling.lusl"
ReferenceTriangleLight MakeEmptyReferenceTriangleLight(ReferenceReceiverFrame frame)
{
    ReferenceTriangleLight result;
    result.Diffuse = MakeEmptyProjectedSolidAnglePolygon(false);
    result.Specular.TransformedPolygon = MakeEmptyProjectedSolidAnglePolygon(false);
    result.Specular.Distribution = frame.Specular;
    result.DiffuseIntegral = 0.0f;
    result.SpecularIntegral = 0.0f;
    return result;
}
#line 161 "reference_light_sampling.lusl"
ProjectedPolygonInput MakeReferenceTrianglePolygon(ReferenceReceiverFrame frame, float3 position0World, float3 position1World, float3 position2World)
{
#line 166 "reference_light_sampling.lusl"
    ProjectedPolygonInput polygon;
    polygon.VertexCount = 3u;
    [unroll]
    for (uint i = 0u; i < LudusReferenceLightSamplingINPUTCapacity; i++)
    {
#line 170 "reference_light_sampling.lusl"
        polygon.PositionsTangent[i] = float3(0.0f);
    }
    polygon.PositionsTangent[0u] = TransformReferenceWorldToTangent(frame, position0World - frame.PositionWorld);
    polygon.PositionsTangent[1u] = TransformReferenceWorldToTangent(frame, position1World - frame.PositionWorld);
    polygon.PositionsTangent[2u] = TransformReferenceWorldToTangent(frame, position2World - frame.PositionWorld);
    return polygon;
}
#line 178 "reference_light_sampling.lusl"
bool TryPrepareReferenceTriangleLight(ReferenceReceiverFrame frame, float3 position0World, float3 position1World, float3 position2World, out ReferenceTriangleLight outLight)
{
#line 184 "reference_light_sampling.lusl"
    outLight = MakeEmptyReferenceTriangleLight(frame);
    ProjectedPolygonInput polygon = MakeReferenceTrianglePolygon(frame, position0World, position1World, position2World);
    if (TryPrepareProjectedSolidAnglePolygon(polygon, outLight.Diffuse) == false)
    {
#line 187 "reference_light_sampling.lusl"
        return false;
    }
#line 188 "reference_light_sampling.lusl"
    outLight.DiffuseIntegral = outLight.Diffuse.ProjectedSolidAngle / PI;
    if (frame.HasSpecular == false)
    {
#line 190 "reference_light_sampling.lusl"
        return true;
    }
#line 191 "reference_light_sampling.lusl"
    if (TryPrepareLinearlyTransformedCosinePolygon(polygon, frame.Specular, outLight.Specular) == false)
    {
#line 192 "reference_light_sampling.lusl"
        return false;
    }
#line 193 "reference_light_sampling.lusl"
    outLight.SpecularIntegral = GetLinearlyTransformedCosinePolygonIntegral(outLight.Specular);
    return true;
}
#line 199 "reference_light_sampling.lusl"
bool TryApproximateReferenceTriangleIntegrals(ReferenceReceiverFrame frame, float3 position0World, float3 position1World, float3 position2World, out float2 outIntegrals)
{
#line 205 "reference_light_sampling.lusl"
    outIntegrals = float2(0.0f);
    ProjectedPolygonInput polygon = MakeReferenceTrianglePolygon(frame, position0World, position1World, position2World);
    ApproximatePolygonIntegral diffuse;
    if (TryApproximateClampedCosinePolygonIntegral(polygon, diffuse) == false)
    {
#line 209 "reference_light_sampling.lusl"
        return false;
    }
#line 210 "reference_light_sampling.lusl"
    bool hasVertexAboveHorizon = ((polygon.PositionsTangent[0u].z > 0.0f) || (polygon.PositionsTangent[1u].z > 0.0f)) || (polygon.PositionsTangent[2u].z > 0.0f);
#line 212 "reference_light_sampling.lusl"
    float2 lobeIntegrals = float2(0.0f);
    if (hasVertexAboveHorizon == true)
    {
#line 214 "reference_light_sampling.lusl"
        lobeIntegrals.x = max(diffuse.Integral, REFERENCE_APPROXIMATE_TARGET_DEFENSIVE_FRACTION * diffuse.UnitTripleProduct);
    }
    if (frame.HasSpecular == true)
    {
        ApproximatePolygonIntegral specular;
        if (TryApproximateLinearlyTransformedCosinePolygonIntegral(polygon, frame.Specular, specular) == false)
        {
#line 220 "reference_light_sampling.lusl"
            return false;
        }
#line 221 "reference_light_sampling.lusl"
        lobeIntegrals.y = specular.Integral;
    }
    outIntegrals = lobeIntegrals;
    return true;
}
#line 228 "reference_light_sampling.lusl"
float2 EvaluateReferenceLightTechniqueDensities(ReferenceReceiverFrame frame, ReferenceTriangleLight light, float3 directionWorld)
{
#line 232 "reference_light_sampling.lusl"
    float3 directionTangent = TransformReferenceWorldToTangent(frame, directionWorld);
    return float2(EvaluateProjectedSolidAnglePolygonDensity(light.Diffuse, directionTangent), EvaluateLinearlyTransformedCosinePolygonDensity(light.Specular, directionTangent));
}
#line 239 "reference_light_sampling.lusl"
float2 ComputeReferenceLightTechniqueWeights(float2 coefficients, float2 densities, float visibility)
{
    float densitySum = densities.x + densities.y;
    if ((densitySum > 0.0f) == false)
    {
#line 243 "reference_light_sampling.lusl"
        return float2(0.0f);
    }
#line 244 "reference_light_sampling.lusl"
    float2 balance = float2(densities.x / densitySum, densities.y / densitySum);
    float2 weightedDensities = coefficients * densities;
    float weightedSum = weightedDensities.x + weightedDensities.y;
    float2 weighted = (weightedSum > 0.0f) ? float2(weightedDensities.x / weightedSum, weightedDensities.y / weightedSum) : balance;
#line 249 "reference_light_sampling.lusl"
    return (weighted * visibility) + (balance * (1.0f - visibility));
}
#line 254 "reference_light_sampling.lusl"
float EvaluateReferenceSurrogateProbability(float emissiveCategoryProbability, float target, float sourcePmf, float targetTotal, uint candidateCount)
{
#line 260 "reference_light_sampling.lusl"
    if ((((emissiveCategoryProbability > 0.0f) == false) || ((target > 0.0f) == false)) || ((sourcePmf > 0.0f) == false))
    {
#line 261 "reference_light_sampling.lusl"
        return 0.0f;
    }
#line 262 "reference_light_sampling.lusl"
    float inclusionBound = min(1.0f, float(candidateCount) * sourcePmf);
#line 264 "reference_light_sampling.lusl"
    float resampledProbability = ((targetTotal > 0.0f) && (target < (inclusionBound * targetTotal))) ? (target / targetTotal) : inclusionBound;
#line 266 "reference_light_sampling.lusl"
    return emissiveCategoryProbability * resampledProbability;
}
#line 271 "reference_light_sampling.lusl"
bool TryIntersectReferenceTrianglePlane(float3 originWorld, float3 directionWorld, float3 position0World, float3 position1World, float3 position2World, out float outDistanceWorld, out float2 outBarycentric)
{
#line 279 "reference_light_sampling.lusl"
    outDistanceWorld = 0.0f;
    outBarycentric = float2(0.0f);
    float3 edge1World = position1World - position0World;
    float3 edge2World = position2World - position0World;
    float3 normalWorld = cross(edge1World, edge2World);
    float normalLengthSquared = dot(normalWorld, normalWorld);
    float denominator = dot(normalWorld, directionWorld);
    if (((normalLengthSquared > 0.0f) == false) || (((denominator > 0.0f) || (denominator < 0.0f)) == false))
    {
#line 287 "reference_light_sampling.lusl"
        return false;
    }
#line 288 "reference_light_sampling.lusl"
    float planeDistanceWorld = dot(normalWorld, position0World - originWorld) / denominator;
    if ((IsFiniteBits(planeDistanceWorld) == false) || ((planeDistanceWorld > 0.0f) == false))
    {
#line 290 "reference_light_sampling.lusl"
        return false;
    }
#line 291 "reference_light_sampling.lusl"
    float3 offsetWorld = (originWorld + (directionWorld * planeDistanceWorld)) - position0World;
    float2 hitBarycentric = float2(dot(normalWorld, cross(offsetWorld, edge2World)) / normalLengthSquared, dot(normalWorld, cross(edge1World, offsetWorld)) / normalLengthSquared);
#line 294 "reference_light_sampling.lusl"
    if (((((IsFiniteBits(hitBarycentric.x) == false) || (IsFiniteBits(hitBarycentric.y) == false)) || (hitBarycentric.x < 0.0f)) || (hitBarycentric.y < 0.0f)) || ((hitBarycentric.x + hitBarycentric.y) > 1.0f))
    {
        return false;
    }
#line 297 "reference_light_sampling.lusl"
    outDistanceWorld = planeDistanceWorld;
    outBarycentric = hitBarycentric;
    return true;
}
// clang-format on
