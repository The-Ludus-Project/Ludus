// Generated from ggx_albedo_table.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Lookup of RT1's GGX directional-albedo table for ReferenceMaterialProfile::MultipleScatteringGgx, generated offline
// into data/ggx_albedo_table.bin with its layout in ggx_albedo_table_layout.h. The includer defines
// LUDUS_GGX_ALBEDO_TABLE_BINDING and binds the renderer's GPU copy, LUDUS_GGX_ALBEDO_TABLE_ENTRY_COUNT float4 entries,
// at that slot of the raster binding vocabulary (raster_bindings.slang). Its explicit native register keeps Metal
// buffer numbering independent of declaration order. src/ggx_albedo_table.cpp is the CPU lookup with the same
// arithmetic. Thanks to Christopher Kulla and Alejandro Conty, "Revisiting Physically Based Shading at Imageworks",
// SIGGRAPH 2017, slides 9-14,
// https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf#page=12.
// See docs/architecture/renderer-systems.md#multiple-scattering-ggx-profile.
// Fractional row of alpha: rows are linear in sqrt(alpha) over [0, 1].
// Unit-Fresnel directional albedo of RT1's single-scattering GGX lobe for a cosine to the shading normal, bilinearly
// interpolated over sqrt(alpha) and the stretched-view coordinate, clamped to [0, 1].
// Average deficit 2 * integral of (1 - E(mu)) mu dmu, linearly interpolated over sqrt(alpha).
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "ggx_albedo_table_layout.h"
#include "raster_bindings.slang"
#ifndef LUDUS_GGX_ALBEDO_TABLE_BINDING
#    error                                                                                                             \
        "Define LUDUS_GGX_ALBEDO_TABLE_BINDING, the slot of the GGX albedo table, before including ggx_albedo_table.slang"
#endif
LUDUS_SHADER_BINDING(LUDUS_GGX_ALBEDO_TABLE_BINDING)
StructuredBuffer<float4> LudusGgxAlbedoTable LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_GGX_ALBEDO_TABLE_BINDING);
#line 28 "ggx_albedo_table.lusl"
float ReadGgxAlbedoTable(uint index)
{
    return LudusGgxAlbedoTable[index / 4u][index % 4u];
}
#line 34 "ggx_albedo_table.lusl"
float GetGgxAlbedoRowCoordinate(float alpha)
{
    return sqrt(saturate(alpha)) * 63.0f;
}
#line 40 "ggx_albedo_table.lusl"
float LookupGgxDirectionalAlbedo(float alpha, float cosine)
{
    float clampedAlpha = saturate(alpha);
    float clampedCosine = saturate(cosine);
    float sine = sqrt(max(0.0f, 1.0f - (clampedCosine * clampedCosine)));
    float stretchedInclination = atan2(clampedAlpha * sine, clampedCosine);
    float x = 1.0f - sqrt(max(0.0f, 1.0f - (stretchedInclination / (0.5f * PI))));
    float columnCoordinate = saturate(x) * 63.0f;
    float rowCoordinate = GetGgxAlbedoRowCoordinate(clampedAlpha);
    uint row = min(uint(rowCoordinate), 62u);
    uint column = min(uint(columnCoordinate), 62u);
    float rowFraction = rowCoordinate - float(row);
    float columnFraction = columnCoordinate - float(column);
    uint low = (row * 64u) + column;
    uint high = low + 64u;
    float lowRow = lerp(ReadGgxAlbedoTable(low), ReadGgxAlbedoTable(low + 1u), columnFraction);
    float highRow = lerp(ReadGgxAlbedoTable(high), ReadGgxAlbedoTable(high + 1u), columnFraction);
    return saturate(lerp(lowRow, highRow, rowFraction));
}
#line 60 "ggx_albedo_table.lusl"
float LookupGgxAverageDeficit(float alpha)
{
    float rowCoordinate = GetGgxAlbedoRowCoordinate(alpha);
    uint row = min(uint(rowCoordinate), 62u);
    uint low = 4096u + row;
    return saturate(lerp(ReadGgxAlbedoTable(low), ReadGgxAlbedoTable(low + 1u), rowCoordinate - float(row)));
}
// clang-format on
