// Generated from renderer_atmosphere_celestial.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Procedural stars in the supplied celestial frame. A cell owns its star and leaves a margin around
// it so changing cube faces cannot split a star across two different seeds.
// Thanks to NASA Night Sky Network, "August’s Night Sky Notes: The Great Rift".
// https://science.nasa.gov/solar-system/skywatching/night-sky-network/augusts-night-sky-notes-the-great-rift/
// Approximate the visible band, central bulge and foreground dust with smooth envelopes and periodic noise.
// Thanks to Sébastien Hillaire, "Physically Based Sky, Atmosphere and Cloud
// Rendering in Frostbite", SIGGRAPH 2016 course notes, §4.1.3 and Appendix B.
// https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016-pbs-frostbite-sky-clouds-new.pdf
// The RGB exponents approximate three wavelengths from Daniel Hestroffer and
// Christian Magnan, "Wavelength dependency of the Solar limb darkening",
// A&A 333 (1998), §2 and Table 2, https://ui.adsabs.harvard.edu/abs/1998A%26A...333..338H
// Thanks to NASA Science, "Moon Phases", for the Sun-lit sphere geometry.
// https://science.nasa.gov/moon/moon-phases/
// The visible surface normal comes from a unit-distance ray/sphere intersection.
// A Lambertian cosine gives a simple reflected-light model for the disk.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "renderer_celestial_constants.h"
#line 9 "renderer_atmosphere_celestial.lusl"
float3 EvaluateCelestialStars(float3 directionCelestial, float angularFootprint, float peakRadiance)
{
    uint FACE_CELLS = 96u;
    float OCCUPANCY = 0.26f;
    float STAR_CELL_RADIUS = 0.042f;
    float STAR_CELL_MARGIN = 0.24f;
    float MAXIMUM_FILTER_RADIUS = 0.19f;
    float3 magnitude = abs(directionCelestial);
    float2 facePosition;
    uint face;
    if ((magnitude.x >= magnitude.y) && (magnitude.x >= magnitude.z))
    {
        facePosition = directionCelestial.yz / magnitude.x;
        face = (directionCelestial.x >= 0.0f) ? 0u : 1u;
    }
    else
    {
#line 24 "renderer_atmosphere_celestial.lusl"
        if (magnitude.y >= magnitude.z)
        {
            facePosition = directionCelestial.xz / magnitude.y;
            face = (directionCelestial.y >= 0.0f) ? 2u : 3u;
        }
        else
        {
            facePosition = directionCelestial.xy / magnitude.z;
            face = (directionCelestial.z >= 0.0f) ? 4u : 5u;
        }
    }
#line 34 "renderer_atmosphere_celestial.lusl"
    float2 coordinate = saturate((facePosition * 0.5f) + 0.5f) * float(FACE_CELLS);
    uint2 cell = min(uint2(coordinate), uint2(95u));
    uint4 samples = Philox4x32(uint4(cell, face, 0u), uint2(0u, 0u));
    float brightness = RandomFloat01(samples.w);
    if (brightness >= OCCUPANCY)
    {
        return float3(0.0f);
    }
    float2 starPosition = STAR_CELL_MARGIN + ((1.0f - (2.0f * STAR_CELL_MARGIN)) * float2(RandomFloat01(samples.x), RandomFloat01(samples.y)));
#line 44 "renderer_atmosphere_celestial.lusl"
    float filterRadius = clamp(angularFootprint * (0.5f * float(FACE_CELLS)), STAR_CELL_RADIUS, MAXIMUM_FILTER_RADIUS);
    float distanceToStar = length((coordinate - float2(cell)) - starPosition);
    float coverage = 1.0f - smoothstep(0.0f, filterRadius, distanceToStar);
    float areaRatio = STAR_CELL_RADIUS / filterRadius;
    return float3(1.0f) * ((((peakRadiance * (1.0f - (brightness / OCCUPANCY))) * coverage) * areaRatio) * areaRatio);
}
#line 51 "renderer_atmosphere_celestial.lusl"
float SampleGalacticNoise(float longitudeTurns, float latitudeSine, uint longitudeCells, float latitudeCells)
{
    float2 coordinate = float2(frac(longitudeTurns) * float(longitudeCells), (latitudeSine + 1.0f) * latitudeCells);
    uint2 cell = uint2(floor(coordinate));
    uint west = cell.x % longitudeCells;
    uint east = (west + 1u) % longitudeCells;
    uint2 key = uint2(longitudeCells, 0u);
    float lowerWest = RandomFloat01(Philox4x32(uint4(west, cell.y, 0u, 0u), key).x);
    float lowerEast = RandomFloat01(Philox4x32(uint4(east, cell.y, 0u, 0u), key).x);
    float upperWest = RandomFloat01(Philox4x32(uint4(west, cell.y + 1u, 0u, 0u), key).x);
    float upperEast = RandomFloat01(Philox4x32(uint4(east, cell.y + 1u, 0u, 0u), key).x);
    float2 blend = smoothstep(float2(0.0f), float2(1.0f), frac(coordinate));
    return lerp(lerp(lowerWest, lowerEast, blend.x), lerp(upperWest, upperEast, blend.x), blend.y);
}
#line 69 "renderer_atmosphere_celestial.lusl"
float3 EvaluateMilkyWay(float3 directionGalactic, float radiance)
{
    float OUTER_BAND_LATITUDE_SINE = 0.38f;
    float latitudeSine = directionGalactic.z;
    if (abs(latitudeSine) >= OUTER_BAND_LATITUDE_SINE)
    {
        return float3(0.0f);
    }
    float BULGE_LONGITUDE_POWER = 10.0f;
    float DISK_LATITUDE_SINE = 0.16f;
    float DUST_LATITUDE_SINE = 0.065f;
    float DUST_DRIFT_SINE = 0.12f;
    uint CLOUD_LONGITUDE_CELLS = 37u;
    float CLOUD_LATITUDE_CELLS = 13.0f;
    uint DUST_LONGITUDE_CELLS = 127u;
    float DUST_LATITUDE_CELLS = 47.0f;
    float3 DISK_TINT = float3(0.67f, 0.74f, 0.86f);
    float3 BULGE_TINT = float3(1.0f, 0.88f, 0.73f);
    float longitudeTurns = atan2(directionGalactic.y, directionGalactic.x) / (2.0f * PI);
    float clouds = SampleGalacticNoise(longitudeTurns, latitudeSine, CLOUD_LONGITUDE_CELLS, CLOUD_LATITUDE_CELLS);
    float dust = SampleGalacticNoise(longitudeTurns, latitudeSine, DUST_LONGITUDE_CELLS, DUST_LATITUDE_CELLS);
    float bulge = pow(saturate(0.5f + (0.5f * directionGalactic.x)), BULGE_LONGITUDE_POWER);
    float width = lerp(DISK_LATITUDE_SINE, OUTER_BAND_LATITUDE_SINE, bulge);
    float band = 1.0f - smoothstep(0.0f, width, abs(latitudeSine));
    float dustLatitude = abs(latitudeSine - ((clouds - 0.5f) * DUST_DRIFT_SINE));
    float rift = (1.0f - smoothstep(0.0f, DUST_LATITUDE_SINE, dustLatitude)) * (0.5f + (0.5f * dust));
    return lerp(DISK_TINT, BULGE_TINT, bulge) * ((((radiance * band) * (0.5f + bulge)) * (0.5f + clouds)) * (1.0f - rift));
}
#line 98 "renderer_atmosphere_celestial.lusl"
float ComputePlanetPointWeight(float3 directionWorld, float3 planetWorld, float angularFootprint)
{
    float MINIMUM_CHORD_RADIUS = 0.00085f;
    float FILTER_WIDTH_IN_PIXELS = 1.25f;
    float radius = max(MINIMUM_CHORD_RADIUS, FILTER_WIDTH_IN_PIXELS * angularFootprint);
    float3 offsetWorld = directionWorld - planetWorld;
    float coverage = saturate(1.0f - (dot(offsetWorld, offsetWorld) / (radius * radius)));
#line 106 "renderer_atmosphere_celestial.lusl"
    float KERNEL_NORMALIZATION = 3.0f / PI;
    return ((KERNEL_NORMALIZATION * coverage) * coverage) / (radius * radius);
}
#line 110 "renderer_atmosphere_celestial.lusl"
float ComputeCelestialDiskCoverage(float chord, float chordRadius, float chordWidth)
{
    return saturate(0.5f + ((chordRadius - chord) / chordWidth));
}
#line 121 "renderer_atmosphere_celestial.lusl"
float3 EvaluateSolarLimb(float chord, float chordRadius)
{
    float3 LIMB_EXPONENT = float3(0.397f, 0.503f, 0.652f);
#line 125 "renderer_atmosphere_celestial.lusl"
    float halfChord = 0.5f * chord;
    float halfRadius = 0.5f * chordRadius;
    float radiusRatio = chord / chordRadius;
#line 130 "renderer_atmosphere_celestial.lusl"
    float muSquared = saturate(1.0f - (((radiusRatio * radiusRatio) * (1.0f - (halfChord * halfChord))) / (1.0f - (halfRadius * halfRadius))));
#line 133 "renderer_atmosphere_celestial.lusl"
    float3 exponent = 0.5f * LIMB_EXPONENT;
    return (1.0f + exponent) * pow(muSquared, exponent);
}
#line 137 "renderer_atmosphere_celestial.lusl"
float3 EvaluateSolarDisk(float chord, float chordRadius, float chordWidth, float angularFootprint, out float outCoverage)
{
#line 140 "renderer_atmosphere_celestial.lusl"
    float diskCoverage = ComputeCelestialDiskCoverage(chord, chordRadius, chordWidth);
    outCoverage = diskCoverage;
#line 143 "renderer_atmosphere_celestial.lusl"
    float profileWeight = saturate(2.0f - ((2.0f * angularFootprint) / chordRadius));
    if ((diskCoverage == 0.0f) || (profileWeight == 0.0f))
    {
        return float3(diskCoverage);
    }
#line 150 "renderer_atmosphere_celestial.lusl"
    float sampleChord = max(0.0f, min(chord, chordRadius - ((0.5f * diskCoverage) * chordWidth)));
    return diskCoverage * lerp(float3(1.0f), EvaluateSolarLimb(sampleChord, chordRadius), profileWeight);
}
#line 158 "renderer_atmosphere_celestial.lusl"
float EvaluateLunarPhase(float3 directionWorld, float3 moonWorld, float3 sunWorld, float sineRadius)
{
    float projected = dot(directionWorld, moonWorld);
    float3 transverseWorld = (directionWorld * projected) - moonWorld;
    float root = sqrt(max(0.0f, (sineRadius * sineRadius) - dot(transverseWorld, transverseWorld)));
    float3 normalWorld = (transverseWorld - (root * directionWorld)) / sineRadius;
    return max(dot(normalWorld, sunWorld), 0.0f);
}
// clang-format on
