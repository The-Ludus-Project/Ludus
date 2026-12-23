// Generated from renderer_eye.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Jorge Jimenez, "Rendering Eyes", in Javier von der Pahlen et al.,
// Digital Ira and Beyond: Creating Photoreal Real-Time Digital Characters, SIGGRAPH 2014 Courses, §8,
// https://vgl.ict.usc.edu/Publications/2014/Digital%20Ira%20and%20Beyond%20Creating%20Photoreal%20Real-Time%20Digital%20Characters.pdf.
// The iris is sampled through a spherical air-to-cornea interface in frontal UVs. We use a plane for the iris
// and subtract the straight ray's intercept so that an index of one exactly preserves the authored projection.
// Source images use this fixed limbus. Remapping each layer lets the authored radii move independently of the map.
#line 9 "renderer_eye.lusl"
struct RasterEyeProjection
{
    float2 IrisUv;
    float2 ScleraUv;
    float ScleraWeight;
};
#line 17 "renderer_eye.lusl"
static const float EYE_TEXTURE_LIMBUS_RADIUS = 0.52f;
static const float EYE_MINIMUM_INTERSECTION_COSINE = 0.05f;
static const float EYE_CORNEA_ROUGHNESS = 0.07f;
static const float EYE_WET_SCLERA_ROUGHNESS = 0.15f;
#line 22 "renderer_eye.lusl"
RasterEyeProjection ProjectRasterEye(float2 eyeballUv, float3 toCameraMesh, float4 optics)
{
#line 25 "renderer_eye.lusl"
    float2 pointDisk = (eyeballUv - 0.5f) * float2(2.0f, (-2.0f));
    float radius = length(pointDisk);
    float height = sqrt(max(0.0f, 1.0f - dot(pointDisk, pointDisk)));
    float2 irisDisk = pointDisk;
    if ((optics.x > 1.0f) && (dot(toCameraMesh, toCameraMesh) > 0.0f))
    {
        float3 incidentMesh = -normalize(toCameraMesh);
        float3 normalMesh = float3(pointDisk, height);
        if (dot(incidentMesh, normalMesh) < 0.0f)
        {
            float3 transmittedMesh = refract(incidentMesh, normalMesh, 1.0f / optics.x);
            float recess = max(0.0f, height - (1.0f - optics.w));
            float incidenceCosine = min(-incidentMesh.z, -transmittedMesh.z);
            if (incidenceCosine > EYE_MINIMUM_INTERSECTION_COSINE)
            {
                float weight = smoothstep(EYE_MINIMUM_INTERSECTION_COSINE, 2.0f * EYE_MINIMUM_INTERSECTION_COSINE, incidenceCosine);
#line 42 "renderer_eye.lusl"
                irisDisk += (weight * recess) * ((incidentMesh.xy / incidentMesh.z) - (transmittedMesh.xy / transmittedMesh.z));
            }
        }
    }
#line 47 "renderer_eye.lusl"
    float irisRadius = length(irisDisk);
    float2 irisTextureDisk = irisDisk * (EYE_TEXTURE_LIMBUS_RADIUS / max(optics.z, irisRadius));
    float2 scleraAxisDisk = (radius > 0.0f) ? (pointDisk / radius) : float2(1.0f, 0.0f);
    float scleraTextureRadius = lerp(EYE_TEXTURE_LIMBUS_RADIUS, 1.0f, saturate((radius - optics.z) / (1.0f - optics.z)));
    RasterEyeProjection projection;
    projection.IrisUv = 0.5f + (irisTextureDisk * float2(0.5f, -0.5f));
    projection.ScleraUv = 0.5f + ((scleraAxisDisk * scleraTextureRadius) * float2(0.5f, -0.5f));
    projection.ScleraWeight = smoothstep(optics.y, optics.z, irisRadius);
    return projection;
}
#line 58 "renderer_eye.lusl"
float ComputeRasterEyeRoughness(float roughness, float scleraWeight, float wetness, float lidLine)
{
    float scleraRoughness = lerp(roughness, min(roughness, EYE_WET_SCLERA_ROUGHNESS), wetness);
    float lidRoughness = lerp(scleraRoughness, min(scleraRoughness, EYE_CORNEA_ROUGHNESS), wetness * lidLine);
    return lerp(EYE_CORNEA_ROUGHNESS, lidRoughness, scleraWeight);
}
// clang-format on
