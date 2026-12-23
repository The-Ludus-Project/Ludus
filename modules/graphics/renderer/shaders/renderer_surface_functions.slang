// Generated from renderer_surface_functions.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Google/Filament, Physically Based Rendering in Filament, section 5.7,
// https://google.github.io/filament/main/filament.html: tangent-space surface detail.
// Ludus reconstructs positive Z from RG and uses a UV-derived frame rather than
// baked mesh tangents. This is a declared RGB preview profile, not MikkTSpace.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#line 7 "renderer_surface_functions.lusl"
struct SurfaceParameters
{
    float3 NormalTangent;
    float Metallic;
    float Roughness;
};
SurfaceParameters DecodeSurfaceParameters(float4 texel, float metallic, float roughness, float normalScale)
{
    float2 xy = (texel.xy * 2.0f) - 1.0f;
    float square = dot(xy, xy);
    if (square > 1.0f)
    {
#line 18 "renderer_surface_functions.lusl"
        xy /= sqrt(square);
    }
#line 19 "renderer_surface_functions.lusl"
    SurfaceParameters result;
    result.NormalTangent = (normalScale == 0.0f) ? float3(0.0f, 0.0f, 1.0f) : NormalizeOrZero(float3(xy * normalScale, sqrt(max(0.0f, 1.0f - square))));
#line 22 "renderer_surface_functions.lusl"
    result.Metallic = metallic * texel.w;
    result.Roughness = max(0.045f, roughness * texel.z);
    return result;
}
// clang-format on
