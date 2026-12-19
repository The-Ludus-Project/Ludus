#pragma once

#include "math.slang"
#include "renderer_atmosphere_layout.h"

#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
#    include "raster_bindings.slang"
#    define LUDUS_FILTER_ATMOSPHERE_TABLES 1
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_SAMPLER_SLOT)
SamplerState colorSampler : register(LUDUS_SHADER_REGISTER_TOKEN(s, LUDUS_ATMOSPHERE_DEFERRED_SAMPLER_SLOT));
#endif

// Thanks to Sébastien Hillaire, A Scalable and Production Ready Sky and
// Atmosphere Rendering Technique, CGF 2020, §§4–5, doi:10.1111/cgf.14050.
// The Earth inputs follow SetupEarthAtmosphere in the accompanying sample.
// Rays terminating at the ground and top boundary use separate filter domains.
static const float GROUND_RADIUS = LUDUS_ATMOSPHERE_GROUND_KILOMETRES;
static const float SHELL_HEIGHT = LUDUS_ATMOSPHERE_HEIGHT_KILOMETRES;
static const float TOP_RADIUS = GROUND_RADIUS + SHELL_HEIGHT;
static const float RAYLEIGH_SCALE_HEIGHT = LUDUS_ATMOSPHERE_RAYLEIGH_SCALE_HEIGHT_KILOMETRES;
static const float AEROSOL_SCALE_HEIGHT = LUDUS_ATMOSPHERE_AEROSOL_SCALE_HEIGHT_KILOMETRES;
static const float OZONE_PEAK_HEIGHT = LUDUS_ATMOSPHERE_OZONE_PEAK_HEIGHT_KILOMETRES;
static const float OZONE_HALF_WIDTH = LUDUS_ATMOSPHERE_OZONE_HALF_WIDTH_KILOMETRES;
static const float3 RAYLEIGH_SCATTERING = float3(LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_RED,
                                                 LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_GREEN,
                                                 LUDUS_ATMOSPHERE_RAYLEIGH_SCATTERING_BLUE);
static const float AEROSOL_SCATTERING = LUDUS_ATMOSPHERE_AEROSOL_SCATTERING;
static const float AEROSOL_EXTINCTION = LUDUS_ATMOSPHERE_AEROSOL_EXTINCTION;
static const float3 OZONE_ABSORPTION = float3(LUDUS_ATMOSPHERE_OZONE_ABSORPTION_RED,
                                              LUDUS_ATMOSPHERE_OZONE_ABSORPTION_GREEN,
                                              LUDUS_ATMOSPHERE_OZONE_ABSORPTION_BLUE);
static const float AEROSOL_ASYMMETRY = LUDUS_ATMOSPHERE_AEROSOL_ASYMMETRY;
static const uint TRANSMITTANCE_STEPS = LUDUS_ATMOSPHERE_TRANSMITTANCE_STEPS;
static const uint SKY_STEPS = LUDUS_ATMOSPHERE_SKY_STEPS;
static const uint SKY_HALF_HEIGHT = LUDUS_ATMOSPHERE_SKY_HALF_HEIGHT;
static const float OPTICAL_DEPTH_LINEAR_THRESHOLD = LUDUS_ATMOSPHERE_OPTICAL_DEPTH_LINEAR_THRESHOLD;
static const float DIRECTION_EPSILON = 0.000001;
static const int2 TRANSMITTANCE_SIZE =
    int2(LUDUS_ATMOSPHERE_TRANSMITTANCE_WIDTH, LUDUS_ATMOSPHERE_TRANSMITTANCE_HEIGHT);
static const int2 SKY_REGION_SIZE = int2(LUDUS_ATMOSPHERE_SKY_WIDTH, SKY_HALF_HEIGHT);

static const float ATMOSPHERE_KILOMETRES_PER_METRE = 1.0 / LUDUS_ATMOSPHERE_METRES_PER_KILOMETRE;
static const int ATMOSPHERE_MULTIPLE_SIZE = LUDUS_ATMOSPHERE_MULTIPLE_SIZE;

float ComputeSquaredHeightDifference(float height, float radius)
{
    return height * (radius + GROUND_RADIUS);
}

float ComputeHorizonCosine(float height)
{
    float radius = GROUND_RADIUS + height;
    return -sqrt(ComputeSquaredHeightDifference(height, radius)) / radius;
}

float GetDistanceToTop(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float projectedRadius = radius * zenithCosine;
    float squaredDifference = (SHELL_HEIGHT - height) * (TOP_RADIUS + radius);
    float root = sqrt(max(0, projectedRadius * projectedRadius + squaredDifference));
    if (projectedRadius > 0)
    {
        return squaredDifference / (projectedRadius + root);
    }
    return root - projectedRadius;
}

float GetDistanceToGround(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float projectedRadius = -radius * zenithCosine;
    float squaredDifference = ComputeSquaredHeightDifference(height, radius);
    float root = sqrt(max(0, projectedRadius * projectedRadius - squaredDifference));
    return squaredDifference > 0 ? squaredDifference / (projectedRadius + root) : 0;
}

float ComputeAltitude(float height, float zenithCosine, float distance)
{
    float radius = GROUND_RADIUS + height;
    float squaredChange = distance * (2 * radius * zenithCosine + distance);
    return clamp(height + squaredChange / (sqrt(radius * radius + squaredChange) + radius), 0, SHELL_HEIGHT);
}

float3 ComputeDensity(float height)
{
    return float3(exp(-height / RAYLEIGH_SCALE_HEIGHT),
                  exp(-height / AEROSOL_SCALE_HEIGHT),
                  saturate(1 - abs(height - OZONE_PEAK_HEIGHT) / OZONE_HALF_WIDTH));
}

float3 ComputeExtinction(in float3 density)
{
    return density.x * RAYLEIGH_SCATTERING + density.y * AEROSOL_EXTINCTION + density.z * OZONE_ABSORPTION;
}

float ComputeStepBoundary(float unitDistance)
{
    // Concentrate quadrature near both ends, including the ground on a downward ray.
    const float smoothCubicCoefficient = 3;
    return unitDistance * unitDistance * (smoothCubicCoefficient - 2 * unitDistance);
}

float3 IntegrateTransmittance(float height, float zenithCosine, float distance)
{
    float3 opticalDepth = 0;
    float previous = 0;
    for (uint step = 1; step <= TRANSMITTANCE_STEPS; ++step)
    {
        float next = distance * ComputeStepBoundary(float(step) / TRANSMITTANCE_STEPS);
        float altitude = ComputeAltitude(height, zenithCosine, (previous + next) * 0.5);
        opticalDepth += ComputeExtinction(ComputeDensity(altitude)) * (next - previous);
        previous = next;
    }
    return exp(-opticalDepth);
}

float2 ComputeTransmittanceCoordinates(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float horizonDistance = sqrt(ComputeSquaredHeightDifference(height, radius));
    float topHorizonDistance = sqrt(ComputeSquaredHeightDifference(SHELL_HEIGHT, TOP_RADIUS));
    float minimumDistance = SHELL_HEIGHT - height;
    float maximumDistance = horizonDistance + topHorizonDistance;
    return saturate(
        float2((GetDistanceToTop(height, zenithCosine) - minimumDistance) / (maximumDistance - minimumDistance),
               horizonDistance / topHorizonDistance));
}

float3 SampleAtmosphereRegion(Texture2D<float4> table, in float2 coordinates, in int2 sizePixel, int offsetPixel)
{
    float2 positionPixel = saturate(coordinates) * float2(sizePixel - 1);
#ifdef LUDUS_FILTER_ATMOSPHERE_TABLES
    // Map the closed region to texel centres before normalizing by the full allocation. This keeps the
    // two sides of the horizon separate and excludes the cloud atlas below the transmittance table.
    uint width;
    uint height;
    table.GetDimensions(width, height);
    float2 uv = (positionPixel + float2(0, offsetPixel) + 0.5) / float2(width, height);
    return table.SampleLevel(colorSampler, uv, 0).rgb;
#else
    int2 lowerPixel = int2(positionPixel);
    int2 upperPixel = min(lowerPixel + 1, sizePixel - 1);
    float2 fraction = frac(positionPixel);
    lowerPixel.y += offsetPixel;
    upperPixel.y += offsetPixel;
    float3 top =
        lerp(table.Load(int3(lowerPixel, 0)).rgb, table.Load(int3(upperPixel.x, lowerPixel.y, 0)).rgb, fraction.x);
    float3 bottom =
        lerp(table.Load(int3(lowerPixel.x, upperPixel.y, 0)).rgb, table.Load(int3(upperPixel, 0)).rgb, fraction.x);
    return lerp(top, bottom, fraction.y);
#endif
}

float3 SampleTransmittance(Texture2D<float4> table, float height, float zenithCosine)
{
    return SampleAtmosphereRegion(table, ComputeTransmittanceCoordinates(height, zenithCosine), TRANSMITTANCE_SIZE, 0);
}

struct AtmosphereSegment
{
    float3 Radiance;
    float3 Transmittance;
    float3 ScatteringFraction;
};

float3 SampleAtmosphereMultiple(Texture2D<float4> table, float altitude, float sunCosine)
{
    return SampleAtmosphereRegion(table,
                                  float2(sunCosine * 0.5 + 0.5, altitude / SHELL_HEIGHT),
                                  int2(ATMOSPHERE_MULTIPLE_SIZE),
                                  0);
}

// The cloud layer's shade on the air (renderer_cloud_layer.slang, PrepareAtmosphereCloudShade), a horizontally
// homogeneous deck at its mean cover: heights in kilometres above the ground, extinction per kilometre, and the
// base's radiance per unit solar illuminance at the top of the atmosphere. Cover zero leaves the air clear.
struct AtmosphereCloudShade
{
    float Cover;
    float Extinction;
    float BaseHeight;
    float TopHeight;
    float3 BaseRadiance;
};

AtmosphereCloudShade GetClearAtmosphereShade()
{
    AtmosphereCloudShade shade;
    shade.Cover = 0;
    shade.Extinction = 0;
    shade.BaseHeight = 0;
    shade.TopHeight = 0;
    shade.BaseRadiance = 0;
    return shade;
}

// A solar cosine below this takes the deck's path toward the Sun as horizontal.
static const float ATMOSPHERE_SHADE_SMALLEST_COSINE = 0.0001;

// IntegrateAtmosphere with the air in the cloud layer's shade: each step's single- and multiple-scattered sunlight is
// scaled by the deck's mean transmittance toward the Sun, 1 - cover (1 - exp(-extinction * span / mu)) for the span of
// deck above the step and the step's solar cosine mu, and below the base the air also scatters the base's radiance
// from the upper hemisphere, cover * base / 2. A clear shade gives IntegrateAtmosphere's result exactly.
AtmosphereSegment IntegrateShadedAtmosphere(Texture2D<float4> transmittanceTable,
                                            Texture2D<float4> multipleTable,
                                            float height,
                                            float zenithCosine,
                                            float solarZenithCosine,
                                            float scatteringCosine,
                                            float distance,
                                            uint stepCount,
                                            bool hasMultiple,
                                            in AtmosphereCloudShade shade)
{
    const float phaseNumerator = 3;
    const float rayleighDenominator = 16;
    const float aerosolDenominator = 8;
    float rayleighPhase = phaseNumerator * (1 + scatteringCosine * scatteringCosine) / (rayleighDenominator * PI);
    float asymmetrySquared = AEROSOL_ASYMMETRY * AEROSOL_ASYMMETRY;
    float aerosolBase = 1 + asymmetrySquared - 2 * AEROSOL_ASYMMETRY * scatteringCosine;
    float aerosolPhase = phaseNumerator * (1 - asymmetrySquared) * (1 + scatteringCosine * scatteringCosine) /
                         (aerosolDenominator * PI * (2 + asymmetrySquared) * aerosolBase * sqrt(aerosolBase));
    float radius = GROUND_RADIUS + height;
    AtmosphereSegment segment;
    segment.Transmittance = 1;
    segment.Radiance = 0;
    segment.ScatteringFraction = 0;
    float previous = 0;
    for (uint step = 1; step <= stepCount; ++step)
    {
        float next = distance * ComputeStepBoundary(float(step) / stepCount);
        float midpoint = (previous + next) * 0.5;
        float altitude = ComputeAltitude(height, zenithCosine, midpoint);
        float sampleSolarCosine =
            clamp((radius * solarZenithCosine + midpoint * scatteringCosine) / (GROUND_RADIUS + altitude), -1, 1);
        float3 density = ComputeDensity(altitude);
        float stepLength = next - previous;
        float3 opticalDepth = ComputeExtinction(density) * stepLength;
        float3 stepTransmittance = exp(-opticalDepth);
        float3 integrated = select(opticalDepth < OPTICAL_DEPTH_LINEAR_THRESHOLD,
                                   1 - opticalDepth * 0.5,
                                   (1 - stepTransmittance) / max(opticalDepth, OPTICAL_DEPTH_LINEAR_THRESHOLD));
        float3 rayleigh = density.x * RAYLEIGH_SCATTERING;
        float3 aerosol = density.y * AEROSOL_SCATTERING;
        float3 weightedStep = segment.Transmittance * integrated * stepLength;
        float sunShade = 1;
        if (shade.Cover > 0)
        {
            // The deck's mean transmittance toward the Sun from this altitude, and below its base the deck's light.
            float thickness = shade.TopHeight - shade.BaseHeight;
            float span = clamp(shade.TopHeight - max(altitude, shade.BaseHeight), 0, thickness);
            float crossed = span / max(sampleSolarCosine, ATMOSPHERE_SHADE_SMALLEST_COSINE);
            sunShade = 1 - shade.Cover * (1 - exp(-shade.Extinction * crossed));
            if (altitude < shade.BaseHeight)
            {
                const float UPPER_HEMISPHERE_SHARE = 0.5;
                segment.Radiance +=
                    weightedStep * (rayleigh + aerosol) * shade.BaseRadiance * (shade.Cover * UPPER_HEMISPHERE_SHARE);
            }
        }
        if (sampleSolarCosine >= ComputeHorizonCosine(altitude))
        {
            segment.Radiance += weightedStep * SampleTransmittance(transmittanceTable, altitude, sampleSolarCosine) *
                                (rayleigh * rayleighPhase + aerosol * aerosolPhase) * sunShade;
        }
        if (hasMultiple)
        {
            segment.Radiance += weightedStep * SampleAtmosphereMultiple(multipleTable, altitude, sampleSolarCosine) *
                                (rayleigh + aerosol) * sunShade;
        }
        segment.ScatteringFraction += weightedStep * (rayleigh + aerosol);
        segment.Transmittance *= stepTransmittance;
        previous = next;
    }
    return segment;
}

// The clear air's segment: IntegrateShadedAtmosphere without a cloud shade.
AtmosphereSegment IntegrateAtmosphere(Texture2D<float4> transmittanceTable,
                                      Texture2D<float4> multipleTable,
                                      float height,
                                      float zenithCosine,
                                      float solarZenithCosine,
                                      float scatteringCosine,
                                      float distance,
                                      uint stepCount,
                                      bool hasMultiple)
{
    return IntegrateShadedAtmosphere(transmittanceTable,
                                     multipleTable,
                                     height,
                                     zenithCosine,
                                     solarZenithCosine,
                                     scatteringCosine,
                                     distance,
                                     stepCount,
                                     hasMultiple,
                                     GetClearAtmosphereShade());
}

// The sky table's azimuth coordinate of directionWorld: its angle from the Sun about upWorld over pi, zero when
// either is vertical.
float GetAtmosphereSkyAzimuth(in float3 directionWorld, in float3 upWorld, in float3 sunWorld)
{
    float zenithCosine = clamp(dot(directionWorld, upWorld), -1, 1);
    float solarZenithCosine = clamp(dot(sunWorld, upWorld), -1, 1);
    float3 horizontalWorld = directionWorld - zenithCosine * upWorld;
    float3 sunHorizontalWorld = sunWorld - solarZenithCosine * upWorld;
    float horizontalProduct = length(horizontalWorld) * length(sunHorizontalWorld);
    return horizontalProduct > DIRECTION_EPSILON
               ? acos(clamp(dot(horizontalWorld, sunHorizontalWorld) / horizontalProduct, -1, 1)) / PI
               : 0;
}

float3 SampleAtmosphereSky(Texture2D<float4> skyTable,
                           in float3 directionWorld,
                           in float3 upWorld,
                           in float3 sunWorld,
                           float height)
{
    float zenithCosine = clamp(dot(directionWorld, upWorld), -1, 1);
    float horizon = ComputeHorizonCosine(height);
    bool hitsGround = zenithCosine < horizon;
    float range = hitsGround ? horizon + 1 : 1 - horizon;
    float ordinate = sqrt(saturate(abs(zenithCosine - horizon) / range));
    return SampleAtmosphereRegion(skyTable,
                                  float2(GetAtmosphereSkyAzimuth(directionWorld, upWorld, sunWorld), ordinate),
                                  SKY_REGION_SIZE,
                                  hitsGround ? SKY_HALF_HEIGHT : 0);
}
