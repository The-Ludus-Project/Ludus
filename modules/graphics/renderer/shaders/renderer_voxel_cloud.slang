#pragma once

#include "renderer_atmosphere_layout.h"
#include "renderer_atmosphere_transport.slang"
#include "renderer_cloud_layer.slang"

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

static const uint VOXEL_CLOUD_UNIFORM_ROWS = LUDUS_VOXEL_CLOUD_UNIFORM_ROWS;
static const int3 VOXEL_CLOUD_COUNTS =
    int3(LUDUS_VOXEL_CLOUD_COUNT_X, LUDUS_VOXEL_CLOUD_COUNT_Y, LUDUS_VOXEL_CLOUD_COUNT_Z);
static const int VOXEL_CLOUD_ATLAS_SLICES_PER_ROW = LUDUS_VOXEL_CLOUD_ATLAS_SLICES_PER_ROW;
static const int VOXEL_CLOUD_ATLAS_ROW = LUDUS_VOXEL_CLOUD_ATLAS_ROW;
static const float VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS = LUDUS_VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS;
static const uint VOXEL_CLOUD_MAXIMUM_STEPS = LUDUS_VOXEL_CLOUD_MAXIMUM_STEPS;
static const uint VOXEL_CLOUD_SUN_STEPS = LUDUS_VOXEL_CLOUD_SUN_STEPS;
static const float VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS = LUDUS_VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS;
static const uint VOXEL_CLOUD_SCATTERING_OCTAVES = LUDUS_VOXEL_CLOUD_SCATTERING_OCTAVES;
static const float VOXEL_CLOUD_OCTAVE_FACTOR = LUDUS_VOXEL_CLOUD_OCTAVE_FACTOR;
// Trilinear density is nonzero only within one voxel of an occupied centre along every axis, so within sqrt(3) voxels.
static const float VOXEL_CLOUD_SUPPORT_RADIUS_VOXELS = 1.7320508;
// Margin in voxels for float32 rounding of the positions that select skipped samples.
static const float VOXEL_CLOUD_SKIP_MARGIN_VOXELS = 0.001;
static const float VOXEL_CLOUD_PARALLEL_EPSILON = 0.000001;

// Packed by TryPackVoxelCloud (render_graph_atmosphere.cpp) as VOXEL_CLOUD_UNIFORM_ROWS float4 rows. A zero
// AxisXWorld.w omits the cloud.
struct VoxelCloudParameters
{
    float4 AxisXWorld;  // xyz: unit frame +X, w: one when the cloud is drawn.
    float4 UpWorld;     // xyz: unit frame +Y, the Atmosphere anchor's up; w: voxel edge in metres.
    float4 AxisZWorld;  // xyz: unit frame +Z; w: view-march step in metres.
    float4 CameraLocal; // xyz: eye in metres from the box's minimum corner; w: one for the distance-field march.
    float4 Medium;      // x: extinction per metre at unit density, y: albedo, z: Henyey-Greenstein asymmetry,
                        // w: height in metres of the box's centre above the eye along the frame's up.
};

VoxelCloudParameters UnpackVoxelCloud(in float4 rows[VOXEL_CLOUD_UNIFORM_ROWS])
{
    VoxelCloudParameters cloud;
    cloud.AxisXWorld = rows[0];
    cloud.UpWorld = rows[1];
    cloud.AxisZWorld = rows[2];
    cloud.CameraLocal = rows[3];
    const uint MEDIUM_ROW = 4;
    cloud.Medium = rows[MEDIUM_ROW];
    return cloud;
}

// Density (x) and distance to the nearest occupied voxel in voxels (y) stored for a voxel. Voxels outside the grid
// are empty.
float2 LoadVoxelCloudTexel(Texture2D<float4> table, int3 voxel)
{
    if (any(voxel < 0) || any(voxel >= VOXEL_CLOUD_COUNTS))
    {
        return float2(0, VOXEL_CLOUD_MAXIMUM_DISTANCE_VOXELS);
    }
    int2 texel =
        int2((voxel.y % VOXEL_CLOUD_ATLAS_SLICES_PER_ROW) * VOXEL_CLOUD_COUNTS.x + voxel.x,
             VOXEL_CLOUD_ATLAS_ROW + (voxel.y / VOXEL_CLOUD_ATLAS_SLICES_PER_ROW) * VOXEL_CLOUD_COUNTS.z + voxel.z);
    return table.Load(int3(texel, 0)).rg;
}

// Trilinear density at a position in voxels from the box's minimum corner; voxel i's centre is at i + 0.5. The
// weights are computed in float32 rather than by the sampler, whose filter weights can have a few bits of precision.
float SampleVoxelCloudDensity(Texture2D<float4> table, in float3 positionVoxels)
{
    const float HALF = 0.5;
    float3 grid = positionVoxels - HALF;
    float3 lowerCorner = floor(grid);
    int3 lower = int3(lowerCorner);
    float3 fraction = grid - lowerCorner;
    float lowerPlane =
        lerp(lerp(LoadVoxelCloudTexel(table, lower).x, LoadVoxelCloudTexel(table, lower + int3(1, 0, 0)).x, fraction.x),
             lerp(LoadVoxelCloudTexel(table, lower + int3(0, 0, 1)).x,
                  LoadVoxelCloudTexel(table, lower + int3(1, 0, 1)).x,
                  fraction.x),
             fraction.z);
    float upperPlane = lerp(lerp(LoadVoxelCloudTexel(table, lower + int3(0, 1, 0)).x,
                                 LoadVoxelCloudTexel(table, lower + int3(1, 1, 0)).x,
                                 fraction.x),
                            lerp(LoadVoxelCloudTexel(table, lower + int3(0, 1, 1)).x,
                                 LoadVoxelCloudTexel(table, lower + int3(1, 1, 1)).x,
                                 fraction.x),
                            fraction.z);
    return lerp(lowerPlane, upperPlane, fraction.y);
}

// Radius in voxels around positionVoxels within which the density is provably zero, or a negative value. With s the
// stored distance at the nearest voxel centre c, every occupied centre o satisfies |q - o| >= s - |p - c| - |q - p|,
// and the density at q is zero once |q - o| >= sqrt(3) for every o. The stored distance is rounded down, so the radius
// is conservative.
float GetVoxelCloudEmptyRadius(Texture2D<float4> table, in float3 positionVoxels)
{
    const float HALF = 0.5;
    float3 grid = positionVoxels - HALF;
    int3 nearest = clamp(int3(floor(grid + HALF)), int3(0), VOXEL_CLOUD_COUNTS - 1);
    float distance = LoadVoxelCloudTexel(table, nearest).y;
    return distance - length(grid - float3(nearest)) - VOXEL_CLOUD_SUPPORT_RADIUS_VOXELS -
           VOXEL_CLOUD_SKIP_MARGIN_VOXELS;
}

// Optical depth toward the Sun from positionLocal (metres from the box's corner): midpoint samples of steps that start
// at VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS and double, about 31 voxels in all. Density outside the grid is zero.
float MarchVoxelCloudSun(Texture2D<float4> table,
                         in VoxelCloudParameters cloud,
                         in float3 positionLocal,
                         in float3 sunLocal)
{
    const float HALF = 0.5;
    const float DOUBLING = 2;
    float voxelMetres = cloud.UpWorld.w;
    float stepMetres = VOXEL_CLOUD_SUN_FIRST_STEP_VOXELS * voxelMetres;
    float travelled = 0;
    float density = 0;
    for (uint i = 0; i < VOXEL_CLOUD_SUN_STEPS; ++i)
    {
        float3 sampleLocal = positionLocal + sunLocal * (travelled + HALF * stepMetres);
        density += SampleVoxelCloudDensity(table, sampleLocal / voxelMetres) * stepMetres;
        travelled += stepMetres;
        stepMetres *= DOUBLING;
    }
    return density * cloud.Medium.x;
}

// Sun light scattered toward the viewer per unit incident illuminance and unit scattering coefficient, in inverse
// steradians: octaves of the phase function, each with VOXEL_CLOUD_OCTAVE_FACTOR of the previous weight, optical depth
// and asymmetry.
float EvaluateVoxelCloudSunScattering(float asymmetry, float cosine, float sunDepth)
{
    float scattering = 0;
    float weight = 1;
    float depthScale = 1;
    float octaveAsymmetry = asymmetry;
    for (uint octave = 0; octave < VOXEL_CLOUD_SCATTERING_OCTAVES; ++octave)
    {
        scattering += weight * EvaluateCloudLayerPhase(octaveAsymmetry, cosine) * exp(-depthScale * sunDepth);
        weight *= VOXEL_CLOUD_OCTAVE_FACTOR;
        depthScale *= VOXEL_CLOUD_OCTAVE_FACTOR;
        octaveAsymmetry *= VOXEL_CLOUD_OCTAVE_FACTOR;
    }
    return scattering;
}

// The voxel cloud's part of a view ray from the camera along directionWorld, clipped to maximumMetres: scene-linear
// radiance scattered toward the camera at the entry, grey transmittance and the clipped interval. Steps are equal
// lengths of the clipped interval, at least the authored step unless the path needs more than
// VOXEL_CLOUD_MAXIMUM_STEPS. Each sample sits at one hashed position within its step, the same for both marches.
// upWorld and heightKilometres are the camera's radial up and altitude.
CloudLayerSegment IntegrateVoxelCloud(Texture2D<float4> table,
                                      Texture2D<float4> skyTable,
                                      in VoxelCloudParameters cloud,
                                      in float3 directionWorld,
                                      in float3 upWorld,
                                      in float3 sunWorld,
                                      in float3 solarIlluminance,
                                      float heightKilometres,
                                      float maximumMetres)
{
    CloudLayerSegment segment;
    segment.Radiance = float3(0);
    segment.Transmittance = 1;
    segment.EntryMetres = 0;
    segment.ExitMetres = 0;
    if (cloud.AxisXWorld.w <= 0)
    {
        return segment;
    }
    float voxelMetres = cloud.UpWorld.w;
    float3 sizeLocal = float3(VOXEL_CLOUD_COUNTS) * voxelMetres;
    float3 directionLocal = float3(dot(directionWorld, cloud.AxisXWorld.xyz),
                                   dot(directionWorld, cloud.UpWorld.xyz),
                                   dot(directionWorld, cloud.AxisZWorld.xyz));
    float3 originLocal = cloud.CameraLocal.xyz;
    float entryMetres = 0;
    float exitMetres = maximumMetres;
    for (int axis = 0; axis < 3; ++axis)
    {
        float origin = originLocal[axis];
        float direction = directionLocal[axis];
        if (abs(direction) < VOXEL_CLOUD_PARALLEL_EPSILON)
        {
            if (origin < 0 || origin > sizeLocal[axis])
            {
                return segment;
            }
            continue;
        }
        float first = -origin / direction;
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

    // Sunlight at the box's centre height through the clear air, zero in the planet's shadow, and the clear sky's
    // zenith radiance as isotropic skylight.
    float3 sunLocal = float3(dot(sunWorld, cloud.AxisXWorld.xyz),
                             dot(sunWorld, cloud.UpWorld.xyz),
                             dot(sunWorld, cloud.AxisZWorld.xyz));
    float cloudHeight = max(heightKilometres + cloud.Medium.w * ATMOSPHERE_KILOMETRES_PER_METRE, 0.0);
    float sunZenithCosine = clamp(dot(sunWorld, upWorld), -1.0, 1.0);
    float3 sunIlluminance = sunZenithCosine < ComputeHorizonCosine(cloudHeight)
                                ? float3(0)
                                : solarIlluminance * SampleTransmittance(table, cloudHeight, sunZenithCosine);
    float3 skyRadiance = solarIlluminance * SampleAtmosphereSky(skyTable, upWorld, upWorld, sunWorld, heightKilometres);
    float cosine = clamp(dot(directionWorld, sunWorld), -1.0, 1.0);
    float extinction = cloud.Medium.x;
    float albedo = cloud.Medium.y;
    bool shouldSkip = cloud.CameraLocal.w > 0;

    float transmittance = 1;
    float3 radiance = float3(0);
    for (uint stepIndex = 0; stepIndex < stepCount; ++stepIndex)
    {
        float distance = entryMetres + (float(stepIndex) + offset) * stepMetres;
        float3 positionLocal = originLocal + distance * directionLocal;
        if (shouldSkip == true)
        {
            float emptyVoxels = GetVoxelCloudEmptyRadius(table, positionLocal / voxelMetres);
            if (emptyVoxels >= 0)
            {
                // Every sample up to distance + emptyVoxels is empty. Resume at the first sample beyond it.
                float resume = floor((distance + emptyVoxels * voxelMetres - entryMetres) / stepMetres - offset) + 1;
                stepIndex = uint(max(resume, float(stepIndex + 1))) - 1;
                continue;
            }
        }
        float density = SampleVoxelCloudDensity(table, positionLocal / voxelMetres);
        if (density <= 0)
        {
            continue;
        }
        float stepTransmittance = exp(-extinction * density * stepMetres);
        float sunDepth = MarchVoxelCloudSun(table, cloud, positionLocal, sunLocal);
        float3 source =
            albedo * (sunIlluminance * EvaluateVoxelCloudSunScattering(cloud.Medium.z, cosine, sunDepth) + skyRadiance);
        radiance += transmittance * (1 - stepTransmittance) * source;
        transmittance *= stepTransmittance;
    }
    segment.Radiance = radiance;
    segment.Transmittance = transmittance;
    return segment;
}
