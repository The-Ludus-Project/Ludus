#pragma once

// Thanks to Jorge Jimenez, "Rendering Eyes", in Javier von der Pahlen et al.,
// Digital Ira and Beyond: Creating Photoreal Real-Time Digital Characters, SIGGRAPH 2014 Courses, §8,
// https://vgl.ict.usc.edu/Publications/2014/Digital%20Ira%20and%20Beyond%20Creating%20Photoreal%20Real-Time%20Digital%20Characters.pdf.
// The iris is sampled through a spherical air-to-cornea interface in frontal UVs. We use a plane for the iris
// and subtract the straight ray's intercept so that an index of one exactly preserves the authored projection.

struct RasterEyeProjection
{
    float2 IrisUv;
    float2 ScleraUv;
    float ScleraWeight;
};

// Source images use this fixed limbus. Remapping each layer lets the authored radii move independently of the map.
static const float EYE_TEXTURE_LIMBUS_RADIUS = .52;
static const float EYE_MINIMUM_INTERSECTION_COSINE = .05;
static const float EYE_CORNEA_ROUGHNESS = .07;
static const float EYE_WET_SCLERA_ROUGHNESS = .15;

RasterEyeProjection ProjectRasterEye(in float2 eyeballUv, in float3 toCameraMesh, in float4 optics)
{
    // The texture's V increases down. Model X increases right and model Y increases up.
    float2 pointDisk = (eyeballUv - .5) * float2(2, -2);
    float radius = length(pointDisk);
    float height = sqrt(max(0, 1 - dot(pointDisk, pointDisk)));
    float2 irisDisk = pointDisk;
    if (optics.x > 1 && dot(toCameraMesh, toCameraMesh) > 0)
    {
        float3 incidentMesh = -normalize(toCameraMesh);
        float3 normalMesh = float3(pointDisk, height);
        if (dot(incidentMesh, normalMesh) < 0)
        {
            float3 transmittedMesh = refract(incidentMesh, normalMesh, 1 / optics.x);
            float recess = max(0, height - (1 - optics.w));
            float incidenceCosine = min(-incidentMesh.z, -transmittedMesh.z);
            if (incidenceCosine > EYE_MINIMUM_INTERSECTION_COSINE)
            {
                float weight =
                    smoothstep(EYE_MINIMUM_INTERSECTION_COSINE, 2 * EYE_MINIMUM_INTERSECTION_COSINE, incidenceCosine);
                irisDisk +=
                    weight * recess * (incidentMesh.xy / incidentMesh.z - transmittedMesh.xy / transmittedMesh.z);
            }
        }
    }
    float irisRadius = length(irisDisk);
    float2 irisTextureDisk = irisDisk * (EYE_TEXTURE_LIMBUS_RADIUS / max(optics.z, irisRadius));
    float2 scleraAxisDisk = radius > 0 ? pointDisk / radius : float2(1, 0);
    float scleraTextureRadius = lerp(EYE_TEXTURE_LIMBUS_RADIUS, 1, saturate((radius - optics.z) / (1 - optics.z)));
    RasterEyeProjection projection;
    projection.IrisUv = .5 + irisTextureDisk * float2(.5, -.5);
    projection.ScleraUv = .5 + scleraAxisDisk * scleraTextureRadius * float2(.5, -.5);
    projection.ScleraWeight = smoothstep(optics.y, optics.z, irisRadius);
    return projection;
}

float ComputeRasterEyeRoughness(float roughness, float scleraWeight, float wetness, float lidLine)
{
    float scleraRoughness = lerp(roughness, min(roughness, EYE_WET_SCLERA_ROUGHNESS), wetness);
    float lidRoughness = lerp(scleraRoughness, min(scleraRoughness, EYE_CORNEA_ROUGHNESS), wetness * lidLine);
    return lerp(EYE_CORNEA_ROUGHNESS, lidRoughness, scleraWeight);
}
