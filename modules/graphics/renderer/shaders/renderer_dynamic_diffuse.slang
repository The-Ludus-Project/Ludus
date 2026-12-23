// Generated from renderer_dynamic_diffuse.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Majercik et al., Dynamic Diffuse Global Illumination with Ray-Traced
// Irradiance Fields, JCGT 2019, sections 3-5, https://jcgt.org/published/0008/02/01/.
// One workgroup per cell. Each accepted World revision replaces the entire field.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "probe_volume_layout.h"
#include "raster_bindings.slang"
LUDUS_SHADER_BINDING(LUDUS_DDGI_QUERY_SLOT) RaytracingAccelerationStructure rayScene;
LUDUS_SHADER_BINDING(LUDUS_DDGI_INPUT_SLOT) StructuredBuffer<float4> probeInputs;
LUDUS_SHADER_BINDING(LUDUS_DDGI_OUTPUT_SLOT) RWStructuredBuffer<float4> probeField;

bool TraceProbeHit(float3 originWorld,
                   float3 directionWorld,
                   float rangeWorld,
                   out float outDistanceWorld,
                   out uint outPrimitive,
                   out float2 outBarycentric)
{
    outPrimitive = 0;
    outBarycentric = float2(0);
    RayDesc ray;
    ray.Origin = originWorld;
    ray.Direction = directionWorld;
    ray.TMin = RAY_BIAS_METRES;
    ray.TMax = rangeWorld;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(rayScene, RAY_FLAG_FORCE_OPAQUE, INSTANCE_MASK, ray);
    while (query.Proceed() == true)
    {
    }
    outDistanceWorld = rangeWorld;
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
        return false;
    outDistanceWorld = query.CommittedRayT();
    outPrimitive = query.CommittedPrimitiveIndex();
    outBarycentric = query.CommittedTriangleBarycentrics();
    return true;
}
bool IsProbeLightVisible(float3 originWorld, float3 directionWorld, float rangeWorld)
{
    RayDesc ray;
    ray.Origin = originWorld;
    ray.Direction = directionWorld;
    ray.TMin = RAY_BIAS_METRES;
    ray.TMax = rangeWorld;
    RayQuery<RAY_FLAG_NONE> shadow;
    shadow.TraceRayInline(rayScene,
                          RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH,
                          INSTANCE_MASK,
                          ray);
    while (shadow.Proceed() == true)
    {
    }
    return shadow.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}
#line 21 "renderer_dynamic_diffuse.lusl"
static const uint PROBE_RAYS = 128u;
groupshared float4 directionsAndDistances[128];
groupshared float3 incomingRadiance[128];
static const float RAY_BIAS_METRES = 0.0005f;
static const float MIN_DISTANCE_SQUARED = 0.0001f;
static const float DIFFUSE_FRACTION = 0.96f;
static const uint INSTANCE_MASK = 255u;
static const float GOLDEN_TURN = 0.61803398875f;
static const float MOMENT_EXPONENT = 32.0f;
static const float MIN_WEIGHT = 1e-10f;
#line 32 "renderer_dynamic_diffuse.lusl"
float3 ComputeBinDirection(uint index)
{
    float2 xy = ((float2(uint2(index % 8u, index / 8u)) + 0.5f) * (2.0f / 8.0f)) - 1.0f;
    float3 directionWorld = float3(xy, (1.0f - abs(xy.x)) - abs(xy.y));
    if (directionWorld.z < 0.0f)
    {
#line 37 "renderer_dynamic_diffuse.lusl"
        directionWorld.xy = (1.0f - abs(xy.yx)) * float2(sign(xy));
    }
#line 38 "renderer_dynamic_diffuse.lusl"
    return normalize(directionWorld);
}
#line 41 "renderer_dynamic_diffuse.lusl"
[noinline]
float3 TraceProbe(float3 originWorld, float3 directionWorld, float rangeWorld, uint lights, out float outDistanceWorld)
{
    uint primitive;
    float2 barycentric;
    if (TraceProbeHit(originWorld, directionWorld, rangeWorld, outDistanceWorld, primitive, barycentric) == false)
    {
#line 47 "renderer_dynamic_diffuse.lusl"
        return float3(0.0f);
    }
#line 48 "renderer_dynamic_diffuse.lusl"
    float3 hitWorld = originWorld + (directionWorld * outDistanceWorld);
    uint triangle = (3u + (lights * 3u)) + (primitive * 4u);
#line 51 "renderer_dynamic_diffuse.lusl"
    float4 normalAndOffset = probeInputs[triangle];
    float3 normalWorld = normalAndOffset.xyz;
    if (dot(normalWorld, directionWorld) > 0.0f)
    {
#line 54 "renderer_dynamic_diffuse.lusl"
        normalWorld = -normalWorld;
    }
#line 55 "renderer_dynamic_diffuse.lusl"
    float4 colorAndWidth = probeInputs[triangle + 1u];
    float4 firstPair = probeInputs[triangle + 2u];
    float4 lastPair = probeInputs[(triangle + 4u) - 1u];
    float2 uv = (firstPair.xy + (barycentric.x * (firstPair.zw - firstPair.xy))) + (barycentric.y * (lastPair.xy - firstPair.xy));
#line 60 "renderer_dynamic_diffuse.lusl"
    uint width = uint(colorAndWidth.w);
    uint2 texel = min(uint2(frac(uv) * float(width)), uint2(width - 1u));
    float3 albedo = colorAndWidth.rgb * probeInputs[(uint(normalAndOffset.w) + (texel.y * width)) + texel.x].rgb;
    float3 sum = float3(0.0f);
    for (uint i = 0u; i < lights; i++)
    {
        uint base = 3u + (i * 3u);
        float4 positionRange = probeInputs[base];
        float4 directionOuter = probeInputs[base + 1u];
        float4 intensityInner = probeInputs[base + 2u];
        bool isDistant = positionRange.w == 0.0f;
        float3 deltaWorld = positionRange.xyz - hitWorld;
        float lightDistanceWorld = (isDistant == true) ? rangeWorld : length(deltaWorld);
        if ((lightDistanceWorld <= (2.0f * RAY_BIAS_METRES)) || ((isDistant == false) && (lightDistanceWorld >= positionRange.w)))
        {
#line 74 "renderer_dynamic_diffuse.lusl"
            continue;
        }
#line 75 "renderer_dynamic_diffuse.lusl"
        float3 lightWorld = (isDistant == true) ? (-directionOuter.xyz) : (deltaWorld / lightDistanceWorld);
        float cosine = dot(lightWorld, normalWorld);
        if (cosine <= 0.0f)
        {
#line 78 "renderer_dynamic_diffuse.lusl"
            continue;
        }
#line 79 "renderer_dynamic_diffuse.lusl"
        float ratio = (isDistant == true) ? 0.0f : (lightDistanceWorld / positionRange.w);
        float window = saturate(1.0f - (((ratio * ratio) * ratio) * ratio));
        if (directionOuter.w > (-1.0f))
        {
#line 82 "renderer_dynamic_diffuse.lusl"
            window *= saturate((dot(-lightWorld, directionOuter.xyz) - directionOuter.w) / (intensityInner.w - directionOuter.w));
        }
        if (window <= 0.0f)
        {
#line 85 "renderer_dynamic_diffuse.lusl"
            continue;
        }
#line 86 "renderer_dynamic_diffuse.lusl"
        if (IsProbeLightVisible(hitWorld + (normalWorld * RAY_BIAS_METRES), lightWorld, lightDistanceWorld - RAY_BIAS_METRES) == true)
        {
#line 87 "renderer_dynamic_diffuse.lusl"
            sum += intensityInner.rgb * (((cosine * window) * window) / ((isDistant == true) ? 1.0f : max(lightDistanceWorld * lightDistanceWorld, MIN_DISTANCE_SQUARED)));
        }
    }
    return (sum * albedo) * (DIFFUSE_FRACTION / PI);
}
#line 93 "renderer_dynamic_diffuse.lusl"
[shader("compute")]
[numthreads(128, 1, 1)]
void ComputeMain(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
#line 96 "renderer_dynamic_diffuse.lusl"
    uint probe = group.x;
    float4 lower = probeInputs[0u];
    float4 spacing = probeInputs[1u];
    uint3 counts = uint3(probeInputs[2u].xyz);
    if ((probe == 0u) && (lane < 3u))
    {
#line 101 "renderer_dynamic_diffuse.lusl"
        probeField[lane] = probeInputs[lane];
    }
#line 102 "renderer_dynamic_diffuse.lusl"
    uint3 cell = uint3(probe % counts.x, (probe / counts.x) % counts.y, probe / (counts.x * counts.y));
    float3 originWorld = lower.xyz + ((float3(cell) + 0.5f) * spacing.xyz);
    float z = 1.0f - ((2.0f * (float(lane) + 0.5f)) / 128.0f);
    float azimuth = (2.0f * PI) * frac((float(lane) + (float(probe) * 0.5f)) * GOLDEN_TURN);
    float radius = sqrt(max(1.0f - (z * z), 0.0f));
    float3 directionWorld = float3(radius * cos(azimuth), z, radius * sin(azimuth));
    float distanceWorld;
    incomingRadiance[lane] = TraceProbe(originWorld, directionWorld, spacing.w, uint(lower.w), distanceWorld);
    directionsAndDistances[lane] = float4(directionWorld, min(distanceWorld, 2.0f * length(spacing.xyz)));
    GroupMemoryBarrierWithGroupSync();
    if (lane >= 64u)
    {
#line 113 "renderer_dynamic_diffuse.lusl"
        return;
    }
#line 114 "renderer_dynamic_diffuse.lusl"
    float3 axisWorld = ComputeBinDirection(lane);
    float3 sum = float3(0.0f);
    float2 moments = float2(0.0f);
    float weight = 0.0f;
    float depthWeight = 0.0f;
    for (uint i = 0u; i < 128u; i++)
    {
        float4 sampleValue = directionsAndDistances[i];
        float cosine = saturate(dot(axisWorld, sampleValue.xyz));
        sum += incomingRadiance[i] * cosine;
        weight += cosine;
        float visibility = pow(cosine, MOMENT_EXPONENT);
        moments += visibility * float2(sampleValue.w, sampleValue.w * sampleValue.w);
        depthWeight += visibility;
    }
    uint address = 3u + (((probe * 64u) + lane) * 2u);
    probeField[address] = float4(sum / max(weight, MIN_WEIGHT), 1.0f);
    probeField[address + 1u] = float4(moments / max(depthWeight, MIN_WEIGHT), 0.0f, 0.0f);
}
// clang-format on
