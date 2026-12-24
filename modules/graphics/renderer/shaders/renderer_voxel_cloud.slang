// Generated from renderer_voxel_cloud.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// One bounded voxel cloud (VoxelCloudDescription), ray-marched along a view ray and composed with the clear air like
// the cloud layer (ComposeCloudLayer). The field is an atlas in the transmittance table's texture
// (LUDUS_VOXEL_CLOUD_ATLAS_ROW), which the atmosphere's table passes copy before the sky draw and the resolve. See
// docs/architecture/world-environment.md#voxel-cloud-prototype.
//
// Thanks to Andrew Schneider, Nubis³: Methods (and Madness) to Model and Render Immersive Real-Time Voxel-Based
// Clouds, SIGGRAPH 2023 Advances in Real-Time Rendering in Games, slides pp. 155-169: the march skips space the
// precomputed distance field shows to be outside the cloud, after John C. Hart, Sphere Tracing, The Visual Computer
// 12(10), 1996. Ludus keeps the full march's sample positions and skips only samples the field proves empty, so the
// accelerated march equals the full one; Nubis's adaptive inner steps and jitter are not adopted.
// https://www.guerrilla-games.com/read/nubis-cubed
// Thanks to Magnus Wrenninge, Chris Kulla and Viktor Lundqvist, Oz: The Great and Volumetric, SIGGRAPH 2013 Talks,
// for approximating multiple scattering by octaves of single scattering with reduced optical depth and asymmetry.
// https://doi.org/10.1145/2504459.2504518
// Trilinear density is nonzero only within one voxel of an occupied centre along every axis, so within sqrt(3) voxels.
// Margin in voxels for float32 rounding of the positions that select skipped samples.
// Packed by TryPackVoxelCloud (render_graph_atmosphere.cpp) as VOXEL_CLOUD_UNIFORM_ROWS float4 rows. A zero
// AxisXWorld.w omits the cloud.
// Density (x) and distance to the nearest occupied voxel in voxels (y) stored for a voxel. Voxels outside the grid
// are empty.
// Trilinear density at a position in voxels from the box's minimum corner; voxel i's centre is at i + 0.5. The
// weights are computed in float32 rather than by the sampler, whose filter weights can have a few bits of precision.
// Radius in voxels around positionVoxels within which the density is provably zero, or a negative value. With s the
// stored distance at the nearest voxel centre c, every occupied centre o satisfies |q - o| >= s - |p - c| - |q - p|,
// and the density at q is zero once |q - o| >= sqrt(3) for every o. The stored distance is rounded down, so the radius
// is conservative.
// Optical depth toward the Sun from positionLocal (metres from the box's corner): midpoint samples of steps that start
// at VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS and double, about 31 voxels in all. Density outside the grid is zero.
// Sun light scattered toward the viewer per unit incident illuminance and unit scattering coefficient, in inverse
// steradians: octaves of the phase function, each with VOXEL_CLOUD_OCTAVE_FACTOR of the previous weight, optical depth
// and asymmetry.
// The voxel cloud's part of a view ray from the camera along directionWorld, clipped to maximumMetres: scene-linear
// radiance scattered toward the camera at the entry, grey transmittance and the clipped interval. Steps are equal
// lengths of the clipped interval, at least the authored step unless the path needs more than
// VOXEL_CLOUD_MAXIMUM_STEPS. Each sample sits at one hashed position within its step, the same for both marches.
// upWorld and heightKilometres are the camera's radial up and altitude.
#include "renderer_atmosphere_layout.h"
#include "renderer_atmosphere_transport.slang"
#include "renderer_cloud_layer.slang"
int LudusRendererVoxelCloudWrap0(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
int LudusRendererVoxelCloudWrap1(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) * asuint(b));
    default:
        return a * b;
    }
}
int3 LudusRendererVoxelCloudWrap2(int3 a, int3 b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
int3 LudusRendererVoxelCloudWrap3(int3 a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
void LudusRendererVoxelCloudWrap4(inout int target)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + 1u);
        return;
    default:
        target = target + 1;
        return;
    }
}
#line 46 "renderer_voxel_cloud.lusl"
static const uint VOXEL_CLOUD_UNIFORM_ROWS = 5u;
static const int3 VOXEL_CLOUD_COUNTS = int3(64, 32, 64);
#line 49 "renderer_voxel_cloud.lusl"
static const int VOXEL_CLOUD_ATLAS_SLICES_PER_ROW = 8;
static const int VOXEL_CLOUD_ATLAS_ROW = 576;
static const float VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS = 64.0f;
static const uint VOXEL_CLOUD_MAXIMUM_STEPS = 256u;
static const uint VOXEL_CLOUD_SUN_STEPS = 6u;
static const float VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS = 0.5f;
static const uint VOXEL_CLOUD_SCATTERING_OCTAVES = 3u;
static const float VOXEL_CLOUD_OCTAVE_FACTOR = 0.5f;
#line 58 "renderer_voxel_cloud.lusl"
static const float VOXEL_CLOUD_SUPPORT_RADIUS_VOXELS = 1.7320508f;
#line 60 "renderer_voxel_cloud.lusl"
static const float VOXEL_CLOUD_SKIP_MARGIN_VOXELS = 0.001f;
static const float VOXEL_CLOUD_PARALLEL_EPSILON = 0.000001f;
#line 65 "renderer_voxel_cloud.lusl"
struct VoxelCloudParameters
{
    float4 AxisXWorld;
    float4 UpWorld;
    float4 AxisZWorld;
    float4 CameraLocal;
    float4 Medium;
};
#line 75 "renderer_voxel_cloud.lusl"
VoxelCloudParameters UnpackVoxelCloud(float4 rows[5])
{
    VoxelCloudParameters cloud;
    cloud.AxisXWorld = rows[0u];
    cloud.UpWorld = rows[1u];
    cloud.AxisZWorld = rows[2u];
    cloud.CameraLocal = rows[3u];
    uint MEDIUM_ROW = 4u;
    cloud.Medium = rows[MEDIUM_ROW];
    return cloud;
}
#line 89 "renderer_voxel_cloud.lusl"
float2 LoadVoxelCloudTexel(Texture2D<float4> table, int3 voxel)
{
    if ((any(voxel < int3(0)) == true) || (any(voxel >= VOXEL_CLOUD_COUNTS) == true))
    {
        return float2(0.0f, VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS);
    }
    int2 texel = int2(LudusRendererVoxelCloudWrap0(LudusRendererVoxelCloudWrap1(voxel.y % VOXEL_CLOUD_ATLAS_SLICES_PER_ROW, VOXEL_CLOUD_COUNTS.x), voxel.x), LudusRendererVoxelCloudWrap0(LudusRendererVoxelCloudWrap0(VOXEL_CLOUD_ATLAS_ROW, LudusRendererVoxelCloudWrap1(voxel.y / VOXEL_CLOUD_ATLAS_SLICES_PER_ROW, VOXEL_CLOUD_COUNTS.z)), voxel.z));
#line 98 "renderer_voxel_cloud.lusl"
    return table.Load(int3(texel, 0)).rg;
}
#line 103 "renderer_voxel_cloud.lusl"
float SampleVoxelCloudDensity(Texture2D<float4> table, float3 positionVoxels)
{
    float HALF = 0.5f;
    float3 grid = positionVoxels - HALF;
    float3 lowerCorner = floor(grid);
    int3 lower = int3(lowerCorner);
    float3 fraction = grid - lowerCorner;
    float lowerPlane = lerp(lerp(LoadVoxelCloudTexel(table, lower).x, LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(1, 0, 0))).x, fraction.x), lerp(LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(0, 0, 1))).x, LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(1, 0, 1))).x, fraction.x), fraction.z);
#line 116 "renderer_voxel_cloud.lusl"
    float upperPlane = lerp(lerp(LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(0, 1, 0))).x, LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(1, 1, 0))).x, fraction.x), lerp(LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(0, 1, 1))).x, LoadVoxelCloudTexel(table, LudusRendererVoxelCloudWrap2(lower, int3(1, 1, 1))).x, fraction.x), fraction.z);
#line 123 "renderer_voxel_cloud.lusl"
    return lerp(lowerPlane, upperPlane, fraction.y);
}
#line 130 "renderer_voxel_cloud.lusl"
float GetVoxelCloudEmptyRadius(Texture2D<float4> table, float3 positionVoxels)
{
    float HALF = 0.5f;
    float3 grid = positionVoxels - HALF;
    int3 nearest = clamp(int3(floor(grid + HALF)), int3(0), LudusRendererVoxelCloudWrap3(VOXEL_CLOUD_COUNTS, 1));
    float distance = LoadVoxelCloudTexel(table, nearest).y;
    return ((distance - length(grid - float3(nearest))) - VOXEL_CLOUD_SUPPORT_RADIUS_VOXELS) - VOXEL_CLOUD_SKIP_MARGIN_VOXELS;
}
#line 142 "renderer_voxel_cloud.lusl"
float MarchVoxelCloudSun(Texture2D<float4> table, VoxelCloudParameters cloud, float3 positionLocal, float3 sunLocal)
{
#line 147 "renderer_voxel_cloud.lusl"
    float HALF = 0.5f;
    float DOUBLING = 2.0f;
    float voxelMetres = cloud.UpWorld.w;
    float stepMetres = VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS * voxelMetres;
    float travelled = 0.0f;
    float density = 0.0f;
    for (uint i = 0u; i < VOXEL_CLOUD_SUN_STEPS; i++)
    {
        float3 sampleLocal = positionLocal + (sunLocal * (travelled + (HALF * stepMetres)));
        density += SampleVoxelCloudDensity(table, sampleLocal / voxelMetres) * stepMetres;
        travelled += stepMetres;
        stepMetres *= DOUBLING;
    }
    return density * cloud.Medium.x;
}
#line 166 "renderer_voxel_cloud.lusl"
float EvaluateVoxelCloudSunScattering(float asymmetry, float cosine, float sunDepth)
{
    float scattering = 0.0f;
    float weight = 1.0f;
    float depthScale = 1.0f;
    float octaveAsymmetry = asymmetry;
    for (uint octave = 0u; octave < VOXEL_CLOUD_SCATTERING_OCTAVES; octave++)
    {
        scattering += (weight * EvaluateCloudLayerPhase(octaveAsymmetry, cosine)) * exp((-depthScale) * sunDepth);
        weight *= VOXEL_CLOUD_OCTAVE_FACTOR;
        depthScale *= VOXEL_CLOUD_OCTAVE_FACTOR;
        octaveAsymmetry *= VOXEL_CLOUD_OCTAVE_FACTOR;
    }
    return scattering;
}
#line 187 "renderer_voxel_cloud.lusl"
CloudLayerSegment IntegrateVoxelCloud(Texture2D<float4> table, Texture2D<float4> skyTable, VoxelCloudParameters cloud, float3 directionWorld, float3 upWorld, float3 sunWorld, float3 solarIlluminance, float heightKilometres, float maximumMetres)
{
#line 197 "renderer_voxel_cloud.lusl"
    CloudLayerSegment segment;
    segment.Radiance = float3(0.0f);
    segment.Transmittance = 1.0f;
    segment.EntryMetres = 0.0f;
    segment.ExitMetres = 0.0f;
    if (cloud.AxisXWorld.w <= 0.0f)
    {
        return segment;
    }
    float voxelMetres = cloud.UpWorld.w;
    float3 sizeLocal = float3(VOXEL_CLOUD_COUNTS) * voxelMetres;
    float3 directionLocal = float3(dot(directionWorld, cloud.AxisXWorld.xyz), dot(directionWorld, cloud.UpWorld.xyz), dot(directionWorld, cloud.AxisZWorld.xyz));
#line 211 "renderer_voxel_cloud.lusl"
    float3 originLocal = cloud.CameraLocal.xyz;
    float entryMetres = 0.0f;
    float exitMetres = maximumMetres;
    for (int axis = 0; axis < 3; LudusRendererVoxelCloudWrap4(axis))
    {
        float origin = originLocal[axis];
        float direction = directionLocal[axis];
        if (abs(direction) < VOXEL_CLOUD_PARALLEL_EPSILON)
        {
            if ((origin < 0.0f) || (origin > sizeLocal[axis]))
            {
                return segment;
            }
            continue;
        }
        float first = (-origin) / direction;
        float second = (sizeLocal[axis] - origin) / direction;
        entryMetres = max(entryMetres, min(first, second));
        exitMetres = min(exitMetres, max(first, second));
    }
    if (entryMetres >= exitMetres)
    {
        return segment;
    }
    segment.EntryMetres = entryMetres;
    segment.ExitMetres = exitMetres;
    uint stepCount = clamp(uint(ceil((exitMetres - entryMetres) / cloud.AxisZWorld.w)), 1u, VOXEL_CLOUD_MAXIMUM_STEPS);
    float stepMetres = (exitMetres - entryMetres) / float(stepCount);
    float offset = HashCloudWeatherStepOffset(directionLocal);
#line 243 "renderer_voxel_cloud.lusl"
    float3 sunLocal = float3(dot(sunWorld, cloud.AxisXWorld.xyz), dot(sunWorld, cloud.UpWorld.xyz), dot(sunWorld, cloud.AxisZWorld.xyz));
#line 246 "renderer_voxel_cloud.lusl"
    float cloudHeight = max(heightKilometres + (cloud.Medium.w * ATMOSPHERE_KILOMETRES_PER_METRE), 0.0f);
    float sunZenithCosine = clamp(dot(sunWorld, upWorld), -1.0f, 1.0f);
    float3 sunIlluminance = (sunZenithCosine < ComputeHorizonCosine(cloudHeight)) ? float3(0.0f) : (solarIlluminance * SampleTransmittance(table, cloudHeight, sunZenithCosine));
#line 251 "renderer_voxel_cloud.lusl"
    float3 skyRadiance = solarIlluminance * SampleAtmosphereSky(skyTable, upWorld, upWorld, sunWorld, heightKilometres);
    float cosine = clamp(dot(directionWorld, sunWorld), -1.0f, 1.0f);
    float extinction = cloud.Medium.x;
    float albedo = cloud.Medium.y;
    bool shouldSkip = cloud.CameraLocal.w > 0.0f;
#line 257 "renderer_voxel_cloud.lusl"
    float transmittance = 1.0f;
    float3 radiance = float3(0.0f);
    for (uint stepIndex = 0u; stepIndex < stepCount; stepIndex++)
    {
        float distance = entryMetres + ((float(stepIndex) + offset) * stepMetres);
        float3 positionLocal = originLocal + (distance * directionLocal);
        if (shouldSkip == true)
        {
            float emptyVoxels = GetVoxelCloudEmptyRadius(table, positionLocal / voxelMetres);
            if (emptyVoxels >= 0.0f)
            {
#line 269 "renderer_voxel_cloud.lusl"
                float resume = floor((((distance + (emptyVoxels * voxelMetres)) - entryMetres) / stepMetres) - offset) + 1.0f;
                stepIndex = uint(max(resume, float(stepIndex + 1u))) - 1u;
                continue;
            }
        }
        float density = SampleVoxelCloudDensity(table, positionLocal / voxelMetres);
        if (density <= 0.0f)
        {
            continue;
        }
        float stepTransmittance = exp(((-extinction) * density) * stepMetres);
        float sunDepth = MarchVoxelCloudSun(table, cloud, positionLocal, sunLocal);
        float3 source = albedo * ((sunIlluminance * EvaluateVoxelCloudSunScattering(cloud.Medium.z, cosine, sunDepth)) + skyRadiance);
#line 283 "renderer_voxel_cloud.lusl"
        radiance += (transmittance * (1.0f - stepTransmittance)) * source;
        transmittance *= stepTransmittance;
    }
    segment.Radiance = radiance;
    segment.Transmittance = transmittance;
    return segment;
}
// clang-format on
