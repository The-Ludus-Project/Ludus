// Generated from dielectric.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th edition (2023),
// section 9.3 (Specular Reflection and Transmission) and section 9.5 (Dielectric BSDF),
// https://pbr-book.org/4ed/Reflection_Models/Dielectric_BSDF. Adapted from pbrt-v4 revision
// b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f, src/pbrt/bxdfs.{h,cpp} (DielectricBxDF, ThinDielectricBxDF) and
// util/scattering.h (FrDielectric, Refract), Copyright 1998-2020 the authors, licensed under Apache-2.0 (see
// third_party/pbrt/LICENSE.txt). GPU twin of reference_dielectric.cpp: smooth interfaces only, one real index for
// all RGB channels and radiance transport. A spectral path refracts at its wavelength's index (ComputeDielectricIndex).
#include "material.h"
DielectricSample LudusDielectricZero0()
{
    DielectricSample value;
    value.DirectionWorld = float3(0.0f);
    value.Weight = float3(0.0f);
    value.HasSample = false;
    return value;
}
#line 13 "dielectric.lusl"
struct DielectricSample
{
    float3 DirectionWorld;
    float3 Weight;
    bool HasSample;
};
bool IsDielectricModel(MaterialModel model)
{
    return (model == MaterialModel::Dielectric) || (model == MaterialModel::ThinDielectric);
}
#line 27 "dielectric.lusl"
float ComputeDielectricIndex(float indexD, float abbeNumber, float wavelengthNanometers)
{
    if ((abbeNumber == 0.0f) || (wavelengthNanometers <= 0.0f))
    {
        return indexD;
    }
    float relativeF = LUDUS_DIELECTRIC_D_LINE_NANOMETERS / LUDUS_DIELECTRIC_F_LINE_NANOMETERS;
    float relativeC = LUDUS_DIELECTRIC_D_LINE_NANOMETERS / LUDUS_DIELECTRIC_C_LINE_NANOMETERS;
    float relative = LUDUS_DIELECTRIC_D_LINE_NANOMETERS / wavelengthNanometers;
    float spread = (relativeF * relativeF) - (relativeC * relativeC);
    return indexD + (((indexD - 1.0f) / abbeNumber) * (((relative * relative) - 1.0f) / spread));
}
#line 40 "dielectric.lusl"
float ComputeDielectricFresnel(float cosine, float eta)
{
    cosine = clamp(cosine, (-1.0f), 1.0f);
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
#line 60 "dielectric.lusl"
float ComputeThinDielectricReflectance(float cosine, float eta)
{
    float reflectance = ComputeDielectricFresnel(cosine, eta);
    if (reflectance >= 1.0f)
    {
        return reflectance;
    }
#line 68 "dielectric.lusl"
    float transmittance = 1.0f - reflectance;
    return reflectance + (((transmittance * transmittance) * reflectance) / (1.0f - (reflectance * reflectance)));
}
#line 73 "dielectric.lusl"
DielectricSample SampleDielectric(MaterialModel model, float eta, bool isViewerInside, float3 normalWorld, float3 viewWorld, float lobeSample)
{
#line 80 "dielectric.lusl"
    DielectricSample result = LudusDielectricZero0();
    float cosine = dot(normalWorld, viewWorld);
    if (cosine <= 0.0f)
    {
        return result;
    }
    bool isThin = model == MaterialModel::ThinDielectric;
    float relativeEta = ((isThin == false) && (isViewerInside == true)) ? (1.0f / eta) : eta;
    float reflectance = (isThin == true) ? ComputeThinDielectricReflectance(cosine, relativeEta) : ComputeDielectricFresnel(cosine, relativeEta);
#line 90 "dielectric.lusl"
    result.HasSample = true;
    result.Weight = float3(1.0f);
    if (lobeSample < reflectance)
    {
        result.DirectionWorld = normalize((normalWorld * (2.0f * cosine)) - viewWorld);
        return result;
    }
    if (isThin == true)
    {
        result.DirectionWorld = -viewWorld;
        return result;
    }
#line 103 "dielectric.lusl"
    float transmittedSineSquared = (1.0f - (cosine * cosine)) / (relativeEta * relativeEta);
    float transmittedCosine = sqrt(max(0.0f, 1.0f - transmittedSineSquared));
    result.DirectionWorld = normalize(((-viewWorld) / relativeEta) + (normalWorld * ((cosine / relativeEta) - transmittedCosine)));
#line 108 "dielectric.lusl"
    result.Weight = float3(1.0f) / (relativeEta * relativeEta);
    return result;
}
// clang-format on
