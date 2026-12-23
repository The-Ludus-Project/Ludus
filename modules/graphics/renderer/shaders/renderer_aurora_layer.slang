// Generated from renderer_aurora_layer.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Orion Sky Lawlor and Jon Genetti, Interactive Volume Rendering Aurora on the GPU,
// WSCG 2011, §§2–3. https://lawlor.cs.uaf.edu/~olawlor/papers/2010/aurora/lawlor_aurora_2010.pdf
// Use their separation of curtain footprint and vertical deposition, with analytic ribbons
// and a bound on their slope in place of a simulated flux texture and distance field.
// Positive sphere intersection for an eye at or below the emitting layer. Near the zenith
// the rationalized root preserves precision when the eye and the shell have similar radii.
// Thanks to NOAA Space Weather Prediction Center, Aurora Tutorial, "Shapes and
// Morphology of the Aurora" and "Colors of the Aurora."
// https://www.spaceweather.gov/content/aurora-tutorial
// Use smooth surges along a folded arc with clustered vertical rays and
// predominantly green emission. Give the weaker red emission a broader altitude profile.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "renderer_atmosphere_transport.slang"
#line 21 "renderer_aurora_layer.lusl"
struct AuroraLayerParameters
{
    float4 AxisXWorld;
    float4 AxisZWorld;
};
#line 27 "renderer_aurora_layer.lusl"
static const uint AURORA_LAYER_UNIFORM_ROWS = 2u;
#line 29 "renderer_aurora_layer.lusl"
AuroraLayerParameters UnpackAuroraLayer(float4 rows[2])
{
    AuroraLayerParameters aurora;
    aurora.AxisXWorld = rows[0u];
    aurora.AxisZWorld = rows[1u];
    return aurora;
}
#line 37 "renderer_aurora_layer.lusl"
static const float AURORA_BASE_KILOMETRES = SHELL_HEIGHT;
static const float AURORA_TOP_KILOMETRES = 300.0f;
static const float AURORA_HALF_LENGTH_KILOMETRES = 950.0f;
static const float AURORA_END_FADE_KILOMETRES = 220.0f;
static const float AURORA_ARC_BEND_KILOMETRES = 145.0f;
static const float AURORA_WIDE_FOLD_KILOMETRES = 96.0f;
static const float AURORA_NARROW_FOLD_KILOMETRES = 34.0f;
static const float AURORA_WIDE_FOLD_SCALE_KILOMETRES = 147.0f;
static const float AURORA_NARROW_FOLD_SCALE_KILOMETRES = 57.0f;
static const float AURORA_FOLD_PHASE_SCALE_KILOMETRES = 210.0f;
static const float AURORA_WIDE_FOLD_BASE = 0.66f;
static const float AURORA_WIDE_FOLD_PULSE = 1.0f - AURORA_WIDE_FOLD_BASE;
static const float AURORA_RIPPLE_KILOMETRES = 12.0f;
static const float AURORA_RIPPLE_SCALE_KILOMETRES = 21.0f;
static const float AURORA_RIPPLE_PHASE_RATE = 3.0f;
static const uint AURORA_RIBBON_COUNT = 2u;
static const float AURORA_FIRST_RIBBON_KILOMETRES = 320.0f;
static const float AURORA_RIBBON_SEPARATION_KILOMETRES = 225.0f;
static const float AURORA_FIRST_HALF_WIDTH_KILOMETRES = 9.0f;
static const float AURORA_WIDTH_INCREASE_KILOMETRES = 4.0f;
static const float AURORA_RIBBON_PHASE_OFFSET = 1.71f;
#line 61 "renderer_aurora_layer.lusl"
float GetAuroraShellExit(float height, float zenithCosine, float shellHeight)
{
    float radius = GROUND_RADIUS + height;
    float projection = radius * zenithCosine;
    float squaredDifference = (shellHeight - height) * ((radius + GROUND_RADIUS) + shellHeight);
    float root = sqrt(max(0.0f, (projection * projection) + squaredDifference));
    return (projection > 0.0f) ? (squaredDifference / (root + projection)) : (root - projection);
}
#line 70 "renderer_aurora_layer.lusl"
bool ClipAuroraAxis(float eye, float direction, float minimum, float maximum, inout float2 inoutRange)
{
    if (abs(direction) < DIRECTION_EPSILON)
    {
        return (eye >= minimum) && (eye <= maximum);
    }
    float first = (minimum - eye) / direction;
    float second = (maximum - eye) / direction;
    inoutRange.x = max(inoutRange.x, min(first, second));
    inoutRange.y = min(inoutRange.y, max(first, second));
    return inoutRange.x < inoutRange.y;
}
#line 83 "renderer_aurora_layer.lusl"
float GetAuroraRibbonOffset(float alongRibbonKilometres, float phase)
{
    float arc = alongRibbonKilometres / AURORA_HALF_LENGTH_KILOMETRES;
#line 87 "renderer_aurora_layer.lusl"
    float foldPhase = alongRibbonKilometres / AURORA_FOLD_PHASE_SCALE_KILOMETRES;
    float broadFold = sin(alongRibbonKilometres / AURORA_WIDE_FOLD_SCALE_KILOMETRES) * (AURORA_WIDE_FOLD_BASE + (AURORA_WIDE_FOLD_PULSE * cos(phase + foldPhase)));
#line 90 "renderer_aurora_layer.lusl"
    float narrowFold = sin(alongRibbonKilometres / AURORA_NARROW_FOLD_SCALE_KILOMETRES) * cos((2.0f * phase) - foldPhase);
    float ripple = (0.5f + (0.5f * broadFold)) * sin((alongRibbonKilometres / AURORA_RIPPLE_SCALE_KILOMETRES) + (AURORA_RIPPLE_PHASE_RATE * phase));
#line 93 "renderer_aurora_layer.lusl"
    return ((((AURORA_ARC_BEND_KILOMETRES * arc) * arc) + (AURORA_WIDE_FOLD_KILOMETRES * broadFold)) + (AURORA_NARROW_FOLD_KILOMETRES * narrowFold)) + (AURORA_RIPPLE_KILOMETRES * ripple);
}
#line 97 "renderer_aurora_layer.lusl"
float EvaluateAuroraRayBrightness(uint randomWord, float phase)
{
    float MINIMUM_RAY_PULSE = 0.06f;
    float RAY_PULSE_RATE_COUNT = 3.0f;
    float RAY_PHASE_OFFSET_RATE = 7.0f;
    float amplitude = RandomFloat01(randomWord);
    float pulseRate = 2.0f + floor(amplitude * RAY_PULSE_RATE_COUNT);
    float phaseOffset = (2.0f * PI) * frac(amplitude * RAY_PHASE_OFFSET_RATE);
    float pulse = 0.5f + (0.5f * sin((pulseRate * phase) + phaseOffset));
    return amplitude * lerp(MINIMUM_RAY_PULSE, 1.0f, pulse * pulse);
}
#line 109 "renderer_aurora_layer.lusl"
float SampleAuroraRayBrightness(float coordinate, float phase, uint ribbon)
{
    uint CELLS_PER_BLOCK = 4u;
    uint cell = asuint(int(floor(coordinate)));
    uint lane = cell % CELLS_PER_BLOCK;
    uint nextLane = (lane + 1u) % CELLS_PER_BLOCK;
    uint2 key = uint2(ribbon, 0u);
    uint4 samples = Philox4x32(uint4(cell / CELLS_PER_BLOCK, 0u, 0u, 0u), key);
    float lower = EvaluateAuroraRayBrightness(samples[lane], phase);
    if (nextLane == 0u)
    {
        samples = Philox4x32(uint4((cell + 1u) / CELLS_PER_BLOCK, 0u, 0u, 0u), key);
    }
    float upper = EvaluateAuroraRayBrightness(samples[nextLane], phase);
    return lerp(lower, upper, smoothstep(0.0f, 1.0f, frac(coordinate)));
}
#line 131 "renderer_aurora_layer.lusl"
float3 EvaluateAuroraEmission(float2 pointAurora, float altitude, float offset, float halfWidth, float phase, uint ribbon)
{
#line 134 "renderer_aurora_layer.lusl"
    float ACTIVITY_SCALE_KILOMETRES = 89.0f;
    float SURGE_SCALE_KILOMETRES = 37.0f;
    float ACTIVITY_WEIGHT = 0.52f;
    float RAY_SCALE_KILOMETRES = 4.8f;
    float RAY_TILT_KILOMETRES_PER_KILOMETRE = 0.065f;
    float RAY_BACKGROUND = 0.10f;
    float SECONDARY_RIBBON_BRIGHTNESS = 0.32f;
    float GREEN_LOWER_EDGE_KILOMETRES = 7.0f;
    float GREEN_PEAK_KILOMETRES = 108.0f;
    float GREEN_CORE_TOP_KILOMETRES = 136.0f;
    float GREEN_TAIL_LOW_TOP_KILOMETRES = 166.0f;
    float GREEN_TAIL_HIGH_TOP_KILOMETRES = 214.0f;
    float GREEN_TAIL_SHARE = 0.22f;
    float DEPOSITION_LIFT_KILOMETRES = 5.0f;
    float RED_START_KILOMETRES = 171.0f;
    float RED_PEAK_KILOMETRES = 233.0f;
    float RED_RELATIVE_EMISSION = 0.055f;
    float3 GREEN_EMISSION_RGB = float3(0.26f, 1.0f, 0.43f);
    float3 RED_EMISSION_RGB = float3(1.0f, 0.07f, 0.19f);
#line 154 "renderer_aurora_layer.lusl"
    float feather = smoothstep(0.0f, 1.0f, saturate(1.0f - (abs(offset) / halfWidth)));
    float alongRibbon = 1.0f - smoothstep(AURORA_HALF_LENGTH_KILOMETRES - AURORA_END_FADE_KILOMETRES, AURORA_HALF_LENGTH_KILOMETRES, abs(pointAurora.x));
#line 158 "renderer_aurora_layer.lusl"
    float broad = 0.5f + (0.5f * sin((pointAurora.x / ACTIVITY_SCALE_KILOMETRES) + phase));
    float surge = 0.5f + (0.5f * sin((pointAurora.x / SURGE_SCALE_KILOMETRES) - (2.0f * phase)));
    float activity = lerp(broad, surge, ACTIVITY_WEIGHT);
    float activePatch = smoothstep(0.0f, 1.0f, activity);
    float ray = pointAurora.x + (RAY_TILT_KILOMETRES_PER_KILOMETRE * (altitude - AURORA_BASE_KILOMETRES));
    float shafts = SampleAuroraRayBrightness(ray / RAY_SCALE_KILOMETRES, phase, ribbon);
    float brightness = lerp(RAY_BACKGROUND, 1.0f, activePatch * shafts);
    float depositionAltitude = altitude - (DEPOSITION_LIFT_KILOMETRES * (1.0f - activePatch));
    float lowerEdge = smoothstep(AURORA_BASE_KILOMETRES, AURORA_BASE_KILOMETRES + GREEN_LOWER_EDGE_KILOMETRES, depositionAltitude);
#line 168 "renderer_aurora_layer.lusl"
    float core = 1.0f - smoothstep(GREEN_PEAK_KILOMETRES, GREEN_CORE_TOP_KILOMETRES, depositionAltitude);
    float tail = 1.0f - smoothstep(GREEN_PEAK_KILOMETRES, lerp(GREEN_TAIL_LOW_TOP_KILOMETRES, GREEN_TAIL_HIGH_TOP_KILOMETRES, activePatch), depositionAltitude);
#line 172 "renderer_aurora_layer.lusl"
    float green = lowerEdge * lerp(core, tail, GREEN_TAIL_SHARE);
    float red = ((smoothstep(RED_START_KILOMETRES, RED_PEAK_KILOMETRES, altitude) * (1.0f - smoothstep(RED_PEAK_KILOMETRES, AURORA_TOP_KILOMETRES, altitude))) * activePatch) * activePatch;
#line 175 "renderer_aurora_layer.lusl"
    float ribbonBrightness = (ribbon == 0u) ? 1.0f : (SECONDARY_RIBBON_BRIGHTNESS * activePatch);
    return ((GREEN_EMISSION_RGB * green) + (RED_EMISSION_RGB * (RED_RELATIVE_EMISSION * red))) * (((feather * alongRibbon) * brightness) * ribbonBrightness);
}
#line 180 "renderer_aurora_layer.lusl"
float3 IntegrateAuroraLayer(AuroraLayerParameters aurora, float3 upWorld, float3 directionWorld, float height, float maximumKilometres)
{
#line 186 "renderer_aurora_layer.lusl"
    float zenithCosine = clamp(dot(upWorld, directionWorld), (-1.0f), 1.0f);
    if ((aurora.AxisXWorld.w <= 0.0f) || (zenithCosine < ComputeHorizonCosine(height)))
    {
        return float3(0.0f);
    }
    float2 range = float2(GetAuroraShellExit(height, zenithCosine, AURORA_BASE_KILOMETRES), min(GetAuroraShellExit(height, zenithCosine, AURORA_TOP_KILOMETRES), maximumKilometres));
#line 193 "renderer_aurora_layer.lusl"
    if (range.y <= range.x)
    {
        return float3(0.0f);
    }
#line 198 "renderer_aurora_layer.lusl"
    float radius = GROUND_RADIUS + height;
    float2 eyeAurora = radius * float2(dot(upWorld, aurora.AxisXWorld.xyz), dot(upWorld, aurora.AxisZWorld.xyz));
    float2 directionAurora = float2(dot(directionWorld, aurora.AxisXWorld.xyz), dot(directionWorld, aurora.AxisZWorld.xyz));
#line 202 "renderer_aurora_layer.lusl"
    if (ClipAuroraAxis(eyeAurora.x, directionAurora.x, -AURORA_HALF_LENGTH_KILOMETRES, AURORA_HALF_LENGTH_KILOMETRES, range) == false)
    {
#line 208 "renderer_aurora_layer.lusl"
        return float3(0.0f);
    }
#line 211 "renderer_aurora_layer.lusl"
    float MAXIMUM_WIDE_FOLD_SLOPE = (1.0f / AURORA_WIDE_FOLD_SCALE_KILOMETRES) + (AURORA_WIDE_FOLD_PULSE / AURORA_FOLD_PHASE_SCALE_KILOMETRES);
#line 213 "renderer_aurora_layer.lusl"
    float MAXIMUM_NARROW_FOLD_SLOPE = (1.0f / AURORA_NARROW_FOLD_SCALE_KILOMETRES) + (1.0f / AURORA_FOLD_PHASE_SCALE_KILOMETRES);
#line 215 "renderer_aurora_layer.lusl"
    float MAXIMUM_RIBBON_SLOPE = ((((2.0f * AURORA_ARC_BEND_KILOMETRES) / AURORA_HALF_LENGTH_KILOMETRES) + (AURORA_WIDE_FOLD_KILOMETRES * MAXIMUM_WIDE_FOLD_SLOPE)) + (AURORA_NARROW_FOLD_KILOMETRES * MAXIMUM_NARROW_FOLD_SLOPE)) + (AURORA_RIPPLE_KILOMETRES * ((1.0f / AURORA_RIPPLE_SCALE_KILOMETRES) + (0.5f * MAXIMUM_WIDE_FOLD_SLOPE)));
#line 220 "renderer_aurora_layer.lusl"
    float MAXIMUM_STEP_KILOMETRES = 4.0f;
    float MINIMUM_STEP_KILOMETRES = 1.0f;
    float RAY_STRUCTURE_STEP_KILOMETRES = 2.0f;
    float CROSS_RIBBON_SAMPLES = 8.0f;
    float QUADRATURE_STEP_SCALE = 3.0f;
    float maximumOffsetSpeed = abs(directionAurora.y) + (MAXIMUM_RIBBON_SLOPE * abs(directionAurora.x));
    float3 emission = float3(0.0f);
    for (uint ribbon = 0u; ribbon < AURORA_RIBBON_COUNT; ribbon++)
    {
        float center = AURORA_FIRST_RIBBON_KILOMETRES + (float(ribbon) * AURORA_RIBBON_SEPARATION_KILOMETRES);
        float halfWidth = AURORA_FIRST_HALF_WIDTH_KILOMETRES + (float(ribbon) * AURORA_WIDTH_INCREASE_KILOMETRES);
        float extent = ((AURORA_WIDE_FOLD_KILOMETRES + AURORA_NARROW_FOLD_KILOMETRES) + AURORA_RIPPLE_KILOMETRES) + halfWidth;
#line 233 "renderer_aurora_layer.lusl"
        float2 ribbonRange = range;
        if (ClipAuroraAxis(eyeAurora.y, directionAurora.y, center - extent, (center + extent) + AURORA_ARC_BEND_KILOMETRES, ribbonRange) == false)
        {
#line 240 "renderer_aurora_layer.lusl"
            continue;
        }
        float phase = aurora.AxisZWorld.w + (float(ribbon) * AURORA_RIBBON_PHASE_OFFSET);
        float stepKilometres = QUADRATURE_STEP_SCALE * clamp(min(halfWidth / max(maximumOffsetSpeed * CROSS_RIBBON_SAMPLES, DIRECTION_EPSILON), RAY_STRUCTURE_STEP_KILOMETRES / max(abs(directionAurora.x), DIRECTION_EPSILON)), MINIMUM_STEP_KILOMETRES, MAXIMUM_STEP_KILOMETRES);
#line 249 "renderer_aurora_layer.lusl"
        float distance = ribbonRange.x;
        while (distance < ribbonRange.y)
        {
            float2 pointAurora = eyeAurora + (directionAurora * distance);
            float offset = (pointAurora.y - center) - GetAuroraRibbonOffset(pointAurora.x, phase);
#line 256 "renderer_aurora_layer.lusl"
            float emptyKilometres = (abs(offset) - halfWidth) / max(maximumOffsetSpeed, DIRECTION_EPSILON);
            if (emptyKilometres > stepKilometres)
            {
                distance += emptyKilometres;
                continue;
            }
            float next = min(distance + stepKilometres, ribbonRange.y);
            float midpoint = (distance + next) * 0.5f;
            pointAurora = eyeAurora + (directionAurora * midpoint);
            offset = (pointAurora.y - center) - GetAuroraRibbonOffset(pointAurora.x, phase);
            float altitude = length((radius * upWorld) + (directionWorld * midpoint)) - GROUND_RADIUS;
            if (abs(offset) < halfWidth)
            {
                emission += EvaluateAuroraEmission(pointAurora, altitude, offset, halfWidth, phase, ribbon) * (next - distance);
            }
#line 272 "renderer_aurora_layer.lusl"
            distance = next;
        }
    }
    return emission * (1000.0f * aurora.AxisXWorld.w);
}
// clang-format on
