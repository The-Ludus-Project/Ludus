// Generated from renderer_atmosphere_transport.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Sébastien Hillaire, A Scalable and Production Ready Sky and
// Atmosphere Rendering Technique, CGF 2020, §§4–5, doi:10.1111/cgf.14050.
// The Earth inputs follow SetupEarthAtmosphere in the accompanying sample.
// Rays terminating at the ground and top boundary use separate filter domains.
// The cloud layer's shade on the air (renderer_cloud_layer.slang, PrepareAtmosphereCloudShade), a horizontally
// homogeneous deck at its mean cover: heights in kilometres above the ground, extinction per kilometre, and the
// base's radiance per unit solar illuminance at the top of the atmosphere. Cover zero leaves the air clear.
// A solar cosine below this takes the deck's path toward the Sun as horizontal.
// IntegrateAtmosphere with the air in the cloud layer's shade: each step's single- and multiple-scattered sunlight is
// scaled by the deck's mean transmittance toward the Sun, 1 - cover (1 - exp(-extinction * span / mu)) for the span of
// deck above the step and the step's solar cosine mu, and below the base the air also scatters the base's radiance
// from the upper hemisphere, cover * base / 2. A clear shade gives IntegrateAtmosphere's result exactly.
// The clear air's segment: IntegrateShadedAtmosphere without a cloud shade.
// The sky table's azimuth coordinate of directionWorld: its angle from the Sun about upWorld over pi, zero when
// either is vertical.
// The optional lunar table follows both halves of the solar table in the same texture.
// Each half retains its own closed filter domain, including both limits of the horizon.
// Single scattering per unit lunar illuminance. Transmittance along the view ray is independent
// of the light, so the caller keeps the solar segment's value even when the Sun is dark.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "renderer_atmosphere_layout.h"
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
#define LUDUS_FILTER_ATMOSPHERE_TABLES 1
#include "raster_bindings.slang"
LUDUS_SHADER_BINDING(LUDUS_ATMOSPHERE_DEFERRED_SAMPLER_SLOT)
SamplerState colorSampler : register(LUDUS_SHADER_REGISTER_TOKEN(s, LUDUS_ATMOSPHERE_DEFERRED_SAMPLER_SLOT));
#endif
int2 LudusRendererAtmosphereTransportWrap0(int2 a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
uint2 LudusRendererAtmosphereTransportDimensions1(Texture2D<float4> resource)
#else
int2 LudusRendererAtmosphereTransportWrap1(int2 a, int b)
#endif
{
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
    uint width;
    uint height;
    resource.GetDimensions(width, height);
    return uint2(width, height);
#else
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
#endif
}
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
int LudusRendererAtmosphereTransportWrap2(int a, int b)
#else
void LudusRendererAtmosphereTransportWrap2(inout int target, int value)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + asuint(value));
        return;
    default:
        target = target + value;
        return;
    }
}
int LudusRendererAtmosphereTransportWrap3(int a, int b)
#endif
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
#line 22 "renderer_atmosphere_transport.lusl"
static const float GROUND_RADIUS = 6360.0f;
static const float SHELL_HEIGHT = 100.0f;
static const float TOP_RADIUS = GROUND_RADIUS + SHELL_HEIGHT;
static const float RAYLEIGH_SCALE_HEIGHT = 8.0f;
static const float AEROSOL_SCALE_HEIGHT = 1.2f;
static const float OZONE_PEAK_HEIGHT = 25.0f;
static const float OZONE_HALF_WIDTH = 15.0f;
static const float3 RAYLEIGH_SCATTERING = float3(0.005802f, 0.013558f, 0.033100f);
#line 32 "renderer_atmosphere_transport.lusl"
static const float AEROSOL_SCATTERING = 0.003996f;
static const float AEROSOL_EXTINCTION = 0.004440f;
static const float3 OZONE_ABSORPTION = float3(0.000650f, 0.001881f, 0.000085f);
#line 37 "renderer_atmosphere_transport.lusl"
static const float AEROSOL_ASYMMETRY = 0.8f;
static const uint TRANSMITTANCE_STEPS = 96u;
static const uint SKY_STEPS = 80u;
static const uint SKY_HALF_HEIGHT = 64u;
static const float OPTICAL_DEPTH_LINEAR_THRESHOLD = 0.001f;
static const float DIRECTION_EPSILON = 0.000001f;
static const int2 TRANSMITTANCE_SIZE = int2(256, 64);
#line 45 "renderer_atmosphere_transport.lusl"
static const int2 SKY_REGION_SIZE = int2(192, 64);
#line 47 "renderer_atmosphere_transport.lusl"
static const float ATMOSPHERE_KILOMETRES_PER_METRE = 1.0f / 1000.0f;
static const int ATMOSPHERE_MULTIPLE_SIZE = 32;
#line 50 "renderer_atmosphere_transport.lusl"
float ComputeSquaredHeightDifference(float height, float radius)
{
    return height * (radius + GROUND_RADIUS);
}
#line 55 "renderer_atmosphere_transport.lusl"
float ComputeHorizonCosine(float height)
{
    float radius = GROUND_RADIUS + height;
    return (-sqrt(ComputeSquaredHeightDifference(height, radius))) / radius;
}
#line 61 "renderer_atmosphere_transport.lusl"
float GetDistanceToTop(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float projectedRadius = radius * zenithCosine;
    float squaredDifference = (SHELL_HEIGHT - height) * (TOP_RADIUS + radius);
    float root = sqrt(max(0.0f, (projectedRadius * projectedRadius) + squaredDifference));
    if (projectedRadius > 0.0f)
    {
        return squaredDifference / (projectedRadius + root);
    }
    return root - projectedRadius;
}
#line 74 "renderer_atmosphere_transport.lusl"
float GetDistanceToGround(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float projectedRadius = (-radius) * zenithCosine;
    float squaredDifference = ComputeSquaredHeightDifference(height, radius);
    float root = sqrt(max(0.0f, (projectedRadius * projectedRadius) - squaredDifference));
    return (squaredDifference > 0.0f) ? (squaredDifference / (projectedRadius + root)) : 0.0f;
}
#line 83 "renderer_atmosphere_transport.lusl"
float ComputeAltitude(float height, float zenithCosine, float distance)
{
    float radius = GROUND_RADIUS + height;
    float squaredChange = distance * (((2.0f * radius) * zenithCosine) + distance);
    return clamp(height + (squaredChange / (sqrt((radius * radius) + squaredChange) + radius)), 0.0f, SHELL_HEIGHT);
}
#line 90 "renderer_atmosphere_transport.lusl"
float3 ComputeDensity(float height)
{
    return float3(exp((-height) / RAYLEIGH_SCALE_HEIGHT), exp((-height) / AEROSOL_SCALE_HEIGHT), saturate(1.0f - (abs(height - OZONE_PEAK_HEIGHT) / OZONE_HALF_WIDTH)));
}
#line 97 "renderer_atmosphere_transport.lusl"
float3 ComputeExtinction(float3 density)
{
    return ((density.x * RAYLEIGH_SCATTERING) + (density.y * AEROSOL_EXTINCTION)) + (density.z * OZONE_ABSORPTION);
}
#line 102 "renderer_atmosphere_transport.lusl"
float ComputeStepBoundary(float unitDistance)
{
#line 105 "renderer_atmosphere_transport.lusl"
    float smoothCubicCoefficient = 3.0f;
    return (unitDistance * unitDistance) * (smoothCubicCoefficient - (2.0f * unitDistance));
}
#line 109 "renderer_atmosphere_transport.lusl"
float3 IntegrateTransmittance(float height, float zenithCosine, float distance)
{
    float3 opticalDepth = float3(0.0f);
    float previous = 0.0f;
    for (uint step = 1u; step <= TRANSMITTANCE_STEPS; step++)
    {
        float next = distance * ComputeStepBoundary(float(step) / float(TRANSMITTANCE_STEPS));
        float altitude = ComputeAltitude(height, zenithCosine, (previous + next) * 0.5f);
        opticalDepth += ComputeExtinction(ComputeDensity(altitude)) * (next - previous);
        previous = next;
    }
    return exp(-opticalDepth);
}
#line 123 "renderer_atmosphere_transport.lusl"
float2 ComputeTransmittanceCoordinates(float height, float zenithCosine)
{
    float radius = GROUND_RADIUS + height;
    float horizonDistance = sqrt(ComputeSquaredHeightDifference(height, radius));
    float topHorizonDistance = sqrt(ComputeSquaredHeightDifference(SHELL_HEIGHT, TOP_RADIUS));
    float minimumDistance = SHELL_HEIGHT - height;
    float maximumDistance = horizonDistance + topHorizonDistance;
    return saturate(float2((GetDistanceToTop(height, zenithCosine) - minimumDistance) / (maximumDistance - minimumDistance), horizonDistance / topHorizonDistance));
}
#line 135 "renderer_atmosphere_transport.lusl"
float3 SampleAtmosphereRegion(Texture2D<float4> table, float2 coordinates, int2 sizePixel, int offsetPixel)
{
    float2 positionPixel = saturate(coordinates) * float2(LudusRendererAtmosphereTransportWrap0(sizePixel, 1));
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
#line 141 "renderer_atmosphere_transport.lusl"
    uint2 dimensions = LudusRendererAtmosphereTransportDimensions1(table);
    float2 uv = ((positionPixel + float2(0.0f, float(offsetPixel))) + 0.5f) / float2(dimensions);
    return table.SampleLevel(colorSampler, uv, 0.0f).rgb;
#else
#line 145 "renderer_atmosphere_transport.lusl"
    int2 lowerPixel = int2(positionPixel);
    int2 upperPixel = min(LudusRendererAtmosphereTransportWrap1(lowerPixel, 1), LudusRendererAtmosphereTransportWrap0(sizePixel, 1));
    float2 fraction = frac(positionPixel);
    LudusRendererAtmosphereTransportWrap2(lowerPixel.y, offsetPixel);
    LudusRendererAtmosphereTransportWrap2(upperPixel.y, offsetPixel);
    float3 top = lerp(table.Load(int3(lowerPixel, 0)).rgb, table.Load(int3(upperPixel.x, lowerPixel.y, 0)).rgb, fraction.x);
#line 152 "renderer_atmosphere_transport.lusl"
    float3 bottom = lerp(table.Load(int3(lowerPixel.x, upperPixel.y, 0)).rgb, table.Load(int3(upperPixel, 0)).rgb, fraction.x);
#line 154 "renderer_atmosphere_transport.lusl"
    return lerp(top, bottom, fraction.y);
#endif
}
#line 158 "renderer_atmosphere_transport.lusl"
float3 SampleTransmittance(Texture2D<float4> table, float height, float zenithCosine)
{
    return SampleAtmosphereRegion(table, ComputeTransmittanceCoordinates(height, zenithCosine), TRANSMITTANCE_SIZE, 0);
}
#line 163 "renderer_atmosphere_transport.lusl"
struct AtmosphereSegment
{
    float3 Radiance;
    float3 Transmittance;
    float3 ScatteringFraction;
};
#line 170 "renderer_atmosphere_transport.lusl"
float3 SampleAtmosphereMultiple(Texture2D<float4> table, float altitude, float sunCosine)
{
    return SampleAtmosphereRegion(table, float2((sunCosine * 0.5f) + 0.5f, altitude / SHELL_HEIGHT), int2(ATMOSPHERE_MULTIPLE_SIZE), 0);
}
#line 181 "renderer_atmosphere_transport.lusl"
struct AtmosphereCloudShade
{
    float Cover;
    float Extinction;
    float BaseHeight;
    float TopHeight;
    float3 BaseRadiance;
};
#line 190 "renderer_atmosphere_transport.lusl"
AtmosphereCloudShade GetClearAtmosphereShade()
{
    AtmosphereCloudShade shade;
    shade.Cover = 0.0f;
    shade.Extinction = 0.0f;
    shade.BaseHeight = 0.0f;
    shade.TopHeight = 0.0f;
    shade.BaseRadiance = float3(0.0f);
    return shade;
}
#line 202 "renderer_atmosphere_transport.lusl"
static const float ATMOSPHERE_SHADE_SMALLEST_COSINE = 0.0001f;
#line 208 "renderer_atmosphere_transport.lusl"
AtmosphereSegment IntegrateShadedAtmosphere(Texture2D<float4> transmittanceTable, Texture2D<float4> multipleTable, float height, float zenithCosine, float solarZenithCosine, float scatteringCosine, float distance, uint stepCount, bool hasMultiple, AtmosphereCloudShade shade)
{
#line 219 "renderer_atmosphere_transport.lusl"
    float phaseNumerator = 3.0f;
    float rayleighDenominator = 16.0f;
    float aerosolDenominator = 8.0f;
    float rayleighPhase = (phaseNumerator * (1.0f + (scatteringCosine * scatteringCosine))) / (rayleighDenominator * PI);
    float asymmetrySquared = AEROSOL_ASYMMETRY * AEROSOL_ASYMMETRY;
    float aerosolBase = (1.0f + asymmetrySquared) - ((2.0f * AEROSOL_ASYMMETRY) * scatteringCosine);
    float aerosolPhase = ((phaseNumerator * (1.0f - asymmetrySquared)) * (1.0f + (scatteringCosine * scatteringCosine))) / ((((aerosolDenominator * PI) * (2.0f + asymmetrySquared)) * aerosolBase) * sqrt(aerosolBase));
#line 227 "renderer_atmosphere_transport.lusl"
    float radius = GROUND_RADIUS + height;
    AtmosphereSegment segment;
    segment.Transmittance = float3(1.0f);
    segment.Radiance = float3(0.0f);
    segment.ScatteringFraction = float3(0.0f);
    float previous = 0.0f;
    for (uint step = 1u; step <= stepCount; step++)
    {
        float next = distance * ComputeStepBoundary(float(step) / float(stepCount));
        float midpoint = (previous + next) * 0.5f;
        float altitude = ComputeAltitude(height, zenithCosine, midpoint);
        float sampleSolarCosine = clamp(((radius * solarZenithCosine) + (midpoint * scatteringCosine)) / (GROUND_RADIUS + altitude), (-1.0f), 1.0f);
#line 240 "renderer_atmosphere_transport.lusl"
        float3 density = ComputeDensity(altitude);
        float stepLength = next - previous;
        float3 opticalDepth = ComputeExtinction(density) * stepLength;
        float3 stepTransmittance = exp(-opticalDepth);
        float3 integrated = select(opticalDepth < float3(OPTICAL_DEPTH_LINEAR_THRESHOLD), 1.0f - (opticalDepth * 0.5f), (1.0f - stepTransmittance) / max(opticalDepth, OPTICAL_DEPTH_LINEAR_THRESHOLD));
#line 247 "renderer_atmosphere_transport.lusl"
        float3 rayleigh = density.x * RAYLEIGH_SCATTERING;
        float3 aerosol = float3(density.y * AEROSOL_SCATTERING);
        float3 weightedStep = (segment.Transmittance * integrated) * stepLength;
        float sunShade = 1.0f;
        if (shade.Cover > 0.0f)
        {
#line 254 "renderer_atmosphere_transport.lusl"
            float thickness = shade.TopHeight - shade.BaseHeight;
            float span = clamp(shade.TopHeight - max(altitude, shade.BaseHeight), 0.0f, thickness);
            float crossed = span / max(sampleSolarCosine, ATMOSPHERE_SHADE_SMALLEST_COSINE);
            sunShade = 1.0f - (shade.Cover * (1.0f - exp((-shade.Extinction) * crossed)));
            if (altitude < shade.BaseHeight)
            {
                float UPPER_HEMISPHERE_SHARE = 0.5f;
                segment.Radiance += ((weightedStep * (rayleigh + aerosol)) * shade.BaseRadiance) * (shade.Cover * UPPER_HEMISPHERE_SHARE);
            }
        }
#line 265 "renderer_atmosphere_transport.lusl"
        if (sampleSolarCosine >= ComputeHorizonCosine(altitude))
        {
            segment.Radiance += ((weightedStep * SampleTransmittance(transmittanceTable, altitude, sampleSolarCosine)) * ((rayleigh * rayleighPhase) + (aerosol * aerosolPhase))) * sunShade;
        }
#line 270 "renderer_atmosphere_transport.lusl"
        if (hasMultiple == true)
        {
            segment.Radiance += ((weightedStep * SampleAtmosphereMultiple(multipleTable, altitude, sampleSolarCosine)) * (rayleigh + aerosol)) * sunShade;
        }
#line 275 "renderer_atmosphere_transport.lusl"
        segment.ScatteringFraction += weightedStep * (rayleigh + aerosol);
        segment.Transmittance *= stepTransmittance;
        previous = next;
    }
    return segment;
}
#line 283 "renderer_atmosphere_transport.lusl"
AtmosphereSegment IntegrateAtmosphere(Texture2D<float4> transmittanceTable, Texture2D<float4> multipleTable, float height, float zenithCosine, float solarZenithCosine, float scatteringCosine, float distance, uint stepCount, bool hasMultiple)
{
#line 293 "renderer_atmosphere_transport.lusl"
    return IntegrateShadedAtmosphere(transmittanceTable, multipleTable, height, zenithCosine, solarZenithCosine, scatteringCosine, distance, stepCount, hasMultiple, GetClearAtmosphereShade());
}
#line 307 "renderer_atmosphere_transport.lusl"
float GetAtmosphereSkyAzimuth(float3 directionWorld, float3 upWorld, float3 sunWorld)
{
    float zenithCosine = clamp(dot(directionWorld, upWorld), (-1.0f), 1.0f);
    float solarZenithCosine = clamp(dot(sunWorld, upWorld), (-1.0f), 1.0f);
    float3 horizontalWorld = directionWorld - (zenithCosine * upWorld);
    float3 sunHorizontalWorld = sunWorld - (solarZenithCosine * upWorld);
    float horizontalProduct = length(horizontalWorld) * length(sunHorizontalWorld);
    return (horizontalProduct > DIRECTION_EPSILON) ? (acos(clamp(dot(horizontalWorld, sunHorizontalWorld) / horizontalProduct, (-1.0f), 1.0f)) / PI) : 0.0f;
}
#line 321 "renderer_atmosphere_transport.lusl"
static const int LUNAR_SKY_ROW = 128;
#line 323 "renderer_atmosphere_transport.lusl"
float3 SampleAtmosphereSkyRegion(Texture2D<float4> skyTable, float3 directionWorld, float3 upWorld, float3 lightWorld, float height, int firstRow)
{
#line 330 "renderer_atmosphere_transport.lusl"
    float zenithCosine = clamp(dot(directionWorld, upWorld), (-1.0f), 1.0f);
    float horizon = ComputeHorizonCosine(height);
    bool isGroundHit = zenithCosine < horizon;
    float range = (isGroundHit == true) ? (horizon + 1.0f) : (1.0f - horizon);
    float ordinate = sqrt(saturate(abs(zenithCosine - horizon) / range));
#if defined(LUDUS_ATMOSPHERE_SURFACE) && LUDUS_ATMOSPHERE_SURFACE != 0
    return SampleAtmosphereRegion(skyTable, float2(GetAtmosphereSkyAzimuth(directionWorld, upWorld, lightWorld), ordinate), SKY_REGION_SIZE, LudusRendererAtmosphereTransportWrap2(firstRow, (isGroundHit == true) ? 64 : 0));
#else
    return SampleAtmosphereRegion(skyTable, float2(GetAtmosphereSkyAzimuth(directionWorld, upWorld, lightWorld), ordinate), SKY_REGION_SIZE, LudusRendererAtmosphereTransportWrap3(firstRow, (isGroundHit == true) ? 64 : 0));
#endif
}
#line 341 "renderer_atmosphere_transport.lusl"
float3 SampleAtmosphereSky(Texture2D<float4> skyTable, float3 directionWorld, float3 upWorld, float3 sunWorld, float height)
{
#line 347 "renderer_atmosphere_transport.lusl"
    return SampleAtmosphereSkyRegion(skyTable, directionWorld, upWorld, sunWorld, height, 0);
}
#line 352 "renderer_atmosphere_transport.lusl"
float3 IntegrateLunarAir(Texture2D<float4> transmittanceTable, float3 upWorld, float3 directionWorld, float3 moonWorld, float height, float zenithCosine, float distance, uint stepCount, AtmosphereCloudShade shade)
{
#line 362 "renderer_atmosphere_transport.lusl"
    AtmosphereSegment segment = IntegrateShadedAtmosphere(transmittanceTable, transmittanceTable, height, zenithCosine, clamp(dot(upWorld, moonWorld), (-1.0f), 1.0f), clamp(dot(directionWorld, moonWorld), (-1.0f), 1.0f), distance, stepCount, false, shade);
#line 372 "renderer_atmosphere_transport.lusl"
    return segment.Radiance;
}
// clang-format on
