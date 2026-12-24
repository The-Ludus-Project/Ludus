// Generated from display_tone_mapping.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Scene-linear -> display conversion shared by the viewport presentation (renderer_output.slang) and the graph
// ToneMap operation fused into the clustered deferred resolve (renderer_deferred_lighting.slang). The curve codes
// are ToneCurve in tone_mapping.hpp: 0 none, 1 Reinhard, 2 Khronos PBR Neutral.
// Thanks to the Khronos 3D Formats Working Group (Emmett Lalish et al.), "Khronos PBR Neutral Tone Mapper"
// (https://github.com/KhronosGroup/ToneMapping), reference implementation; mirrors ApplyPbrNeutral in
// tone_mapping.hpp.
// Per-channel x / (1 + x). A channel that overflowed to infinity tends to one rather than infinity / infinity.
// Exposure, then the selected curve, of nonnegative scene-linear colour; display-linear and unclamped.
// IEC 61966-2-1 sRGB encoding of display-linear colour in [0, 1].
// Exposure, curve and sRGB encoding into the [0, 1] display values that an RGBA8 target stores.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#line 6 "display_tone_mapping.lusl"
static const uint DISPLAY_CURVE_NONE = 0u;
static const uint DISPLAY_CURVE_REINHARD = 1u;
static const uint DISPLAY_CURVE_PBR_NEUTRAL = 2u;
#line 13 "display_tone_mapping.lusl"
static const float PBR_NEUTRAL_FRESNEL = 0.04f;
static const float PBR_NEUTRAL_START = 0.8f - PBR_NEUTRAL_FRESNEL;
static const float PBR_NEUTRAL_DESATURATION = 0.15f;
float3 ApplyPbrNeutral(float3 color)
{
#line 19 "display_tone_mapping.lusl"
    if (IsFiniteBits(color) == false)
    {
        return float3(1.0f);
    }
    float smallest = min(color.x, min(color.y, color.z));
    float offset = (smallest <= (2.0f * PBR_NEUTRAL_FRESNEL)) ? (smallest - ((smallest * smallest) / (4.0f * PBR_NEUTRAL_FRESNEL))) : PBR_NEUTRAL_FRESNEL;
#line 26 "display_tone_mapping.lusl"
    color -= offset;
    float peak = max(color.x, max(color.y, color.z));
    if (peak <= PBR_NEUTRAL_START)
    {
        return color;
    }
    float headroom = 1.0f - PBR_NEUTRAL_START;
    float newPeak = 1.0f - ((headroom * headroom) / ((peak + 1.0f) - (2.0f * PBR_NEUTRAL_START)));
    float mixAmount = 1.0f / ((PBR_NEUTRAL_DESATURATION * (peak - newPeak)) + 1.0f);
    return ((color * (newPeak / peak)) * mixAmount) + (newPeak * (1.0f - mixAmount));
}
#line 38 "display_tone_mapping.lusl"
float3 ApplyReinhard(float3 color)
{
    return float3((IsFiniteBits(color.x) == true) ? (color.x / (1.0f + color.x)) : 1.0f, (IsFiniteBits(color.y) == true) ? (color.y / (1.0f + color.y)) : 1.0f, (IsFiniteBits(color.z) == true) ? (color.z / (1.0f + color.z)) : 1.0f);
}
#line 45 "display_tone_mapping.lusl"
float3 ApplyDisplayCurve(float3 sceneColor, float exposure, uint curve)
{
    float3 color = max(sceneColor, float3(0.0f)) * exposure;
    if (curve == DISPLAY_CURVE_PBR_NEUTRAL)
    {
        return ApplyPbrNeutral(color);
    }
    return (curve == DISPLAY_CURVE_REINHARD) ? ApplyReinhard(color) : color;
}
#line 55 "display_tone_mapping.lusl"
float3 EncodeSrgb(float3 color)
{
    return float3((color.x <= 0.0031308f) ? (12.92f * color.x) : ((1.055f * pow(color.x, 1.0f / 2.4f)) - 0.055f), (color.y <= 0.0031308f) ? (12.92f * color.y) : ((1.055f * pow(color.y, 1.0f / 2.4f)) - 0.055f), (color.z <= 0.0031308f) ? (12.92f * color.z) : ((1.055f * pow(color.z, 1.0f / 2.4f)) - 0.055f));
}
#line 62 "display_tone_mapping.lusl"
float3 MapSceneToDisplay(float3 sceneColor, float exposure, uint curve)
{
    return EncodeSrgb(saturate(ApplyDisplayCurve(sceneColor, exposure, curve)));
}
// clang-format on
