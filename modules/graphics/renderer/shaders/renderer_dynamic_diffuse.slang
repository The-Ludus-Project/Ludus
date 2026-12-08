// Thanks to Majercik et al., Dynamic Diffuse Global Illumination with Ray-Traced
// Irradiance Fields, JCGT 2019, sections 3-5, https://jcgt.org/published/0008/02/01/.
// One workgroup per cell. Each accepted World revision replaces the entire field.
#include "math.slang"
#include "probe_volume_layout.h"
#include "raster_bindings.slang"

LUDUS_SHADER_BINDING(LUDUS_DDGI_QUERY_SLOT) RaytracingAccelerationStructure rayScene;
LUDUS_SHADER_BINDING(LUDUS_DDGI_INPUT_SLOT) StructuredBuffer<float4> probeInputs;
LUDUS_SHADER_BINDING(LUDUS_DDGI_OUTPUT_SLOT) RWStructuredBuffer<float4> probeField;
groupshared float4 directionsAndDistances[LUDUS_DDGI_RAYS];
groupshared float3 incomingRadiance[LUDUS_DDGI_RAYS];
static const float RAY_BIAS_METRES = 0.0005;
static const float MIN_DISTANCE_SQUARED = 0.0001;
static const float DIFFUSE_FRACTION = 0.96;
static const uint INSTANCE_MASK = 255;
static const float GOLDEN_TURN = 0.61803398875;
static const float MOMENT_EXPONENT = 32;
static const float MIN_WEIGHT = 1e-10;

float3 ComputeBinDirection(uint index)
{
    float2 xy = (float2(index % LUDUS_DDGI_EDGE, index / LUDUS_DDGI_EDGE) + 0.5) * (2.0 / LUDUS_DDGI_EDGE) - 1;
    float3 directionWorld = float3(xy, 1 - abs(xy.x) - abs(xy.y));
    if (directionWorld.z < 0)
        directionWorld.xy = (1 - abs(xy.yx)) * sign(xy);
    return normalize(directionWorld);
}

[noinline] float3
TraceProbe(float3 originWorld, float3 directionWorld, float rangeWorld, uint lights, out float outDistanceWorld)
{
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
        return float3(0);
    outDistanceWorld = query.CommittedRayT();
    float3 hitWorld = originWorld + directionWorld * outDistanceWorld;
    uint triangle = LUDUS_DDGI_GRID_WORDS + lights * LUDUS_DDGI_LIGHT_WORDS +
                    query.CommittedPrimitiveIndex() * LUDUS_DDGI_TRIANGLE_WORDS;
    float4 normalAndOffset = probeInputs[triangle];
    float3 normalWorld = normalAndOffset.xyz;
    if (dot(normalWorld, directionWorld) > 0)
        normalWorld = -normalWorld;
    float4 colorAndWidth = probeInputs[triangle + 1];
    float4 firstPair = probeInputs[triangle + 2];
    float4 lastPair = probeInputs[triangle + LUDUS_DDGI_TRIANGLE_WORDS - 1];
    float2 barycentric = query.CommittedTriangleBarycentrics();
    float2 uv =
        firstPair.xy + barycentric.x * (firstPair.zw - firstPair.xy) + barycentric.y * (lastPair.xy - firstPair.xy);
    uint width = uint(colorAndWidth.w);
    uint2 texel = min(uint2(frac(uv) * width), uint2(width - 1));
    float3 albedo = colorAndWidth.rgb * probeInputs[uint(normalAndOffset.w) + texel.y * width + texel.x].rgb;
    float3 sum = float3(0);
    for (uint i = 0; i < lights; ++i)
    {
        uint base = LUDUS_DDGI_GRID_WORDS + i * LUDUS_DDGI_LIGHT_WORDS;
        float4 positionRange = probeInputs[base];
        float4 directionOuter = probeInputs[base + 1];
        float4 intensityInner = probeInputs[base + 2];
        bool isDistant = positionRange.w == 0;
        float3 deltaWorld = positionRange.xyz - hitWorld;
        float distanceWorld = isDistant ? rangeWorld : length(deltaWorld);
        if (distanceWorld <= 2 * RAY_BIAS_METRES || (isDistant == false && distanceWorld >= positionRange.w))
            continue;
        float3 lightWorld = isDistant ? -directionOuter.xyz : deltaWorld / distanceWorld;
        float cosine = dot(lightWorld, normalWorld);
        if (cosine <= 0)
            continue;
        float ratio = isDistant ? 0 : distanceWorld / positionRange.w;
        float window = saturate(1 - ratio * ratio * ratio * ratio);
        if (directionOuter.w > -1)
            window *= saturate((dot(-lightWorld, directionOuter.xyz) - directionOuter.w) /
                               (intensityInner.w - directionOuter.w));
        if (window <= 0)
            continue;
        RayQuery<RAY_FLAG_NONE> shadow;
        ray.Origin = hitWorld + normalWorld * RAY_BIAS_METRES;
        ray.Direction = lightWorld;
        ray.TMax = distanceWorld - RAY_BIAS_METRES;
        shadow.TraceRayInline(rayScene,
                              RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH,
                              INSTANCE_MASK,
                              ray);
        while (shadow.Proceed() == true)
        {
        }
        if (shadow.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            sum += intensityInner.rgb * (cosine * window * window /
                                         (isDistant ? 1 : max(distanceWorld * distanceWorld, MIN_DISTANCE_SQUARED)));
    }
    return sum * albedo * (DIFFUSE_FRACTION / PI);
}

[numthreads(LUDUS_DDGI_RAYS, 1, 1)] void ComputeMain(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint probe = group.x;
    float4 lower = probeInputs[0];
    float4 spacing = probeInputs[1];
    uint3 counts = uint3(probeInputs[2].xyz);
    if (probe == 0 && lane < LUDUS_DDGI_GRID_WORDS)
        probeField[lane] = probeInputs[lane];
    uint3 cell = uint3(probe % counts.x, probe / counts.x % counts.y, probe / (counts.x * counts.y));
    float3 originWorld = lower.xyz + (float3(cell) + 0.5) * spacing.xyz;
    float z = 1 - 2 * (float(lane) + 0.5) / LUDUS_DDGI_RAYS;
    float azimuth = 2 * PI * frac((float(lane) + float(probe) * 0.5) * GOLDEN_TURN);
    float radius = sqrt(max(1 - z * z, 0));
    float3 directionWorld = float3(radius * cos(azimuth), z, radius * sin(azimuth));
    float distanceWorld;
    incomingRadiance[lane] = TraceProbe(originWorld, directionWorld, spacing.w, uint(lower.w), distanceWorld);
    directionsAndDistances[lane] = float4(directionWorld, min(distanceWorld, 2 * length(spacing.xyz)));
    GroupMemoryBarrierWithGroupSync();
    if (lane >= LUDUS_DDGI_BINS)
        return;
    float3 axisWorld = ComputeBinDirection(lane);
    float3 sum = float3(0);
    float2 moments = float2(0);
    float weight = 0;
    float depthWeight = 0;
    for (uint i = 0; i < LUDUS_DDGI_RAYS; ++i)
    {
        float4 sampleValue = directionsAndDistances[i];
        float cosine = saturate(dot(axisWorld, sampleValue.xyz));
        sum += incomingRadiance[i] * cosine;
        weight += cosine;
        float visibility = pow(cosine, MOMENT_EXPONENT);
        moments += visibility * float2(sampleValue.w, sampleValue.w * sampleValue.w);
        depthWeight += visibility;
    }
    uint address = LUDUS_DDGI_GRID_WORDS + (probe * LUDUS_DDGI_BINS + lane) * LUDUS_DDGI_BIN_WORDS;
    probeField[address] = float4(sum / max(weight, MIN_WEIGHT), 1);
    probeField[address + 1] = float4(moments / max(depthWeight, MIN_WEIGHT), 0, 0);
}
