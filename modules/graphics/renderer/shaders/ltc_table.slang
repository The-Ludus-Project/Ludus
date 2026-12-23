// Generated from ltc_table.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Lookup of the renderer's linearly transformed cosine (LTC) table, fitted by tools/ltc-fit into data/ltc_table.bin
// with its layout in ltc_table_layout.h. The table is too large for shader constants: the includer defines
// LUDUS_LTC_TABLE_BINDING, and binds the renderer's GPU copy, LUDUS_LTC_TABLE_ENTRY_COUNT float4 entries, at that slot
// of the raster binding vocabulary (raster_bindings.slang). Its explicit native register keeps Metal buffer numbering
// independent of declaration order. The CPU lookup with the same arithmetic
// is src/ltc_table.cpp. Thanks to Eric Heitz, Jonathan Dupuy, Stephen Hill and David Neubelt, "Real-Time
// Polygonal-Light Shading with Linearly Transformed Cosines", ACM Transactions on Graphics 35(4), Article 41, 2016
// (SIGGRAPH 2016), section 4, https://doi.org/10.1145/2897824.2925895, and to Christoph Peters, "BRDF Importance
// Sampling for Polygonal Lights", ACM Transactions on Graphics 40(4), Article 140, 2021, section 4.1,
// https://doi.org/10.1145/3450626.3459672, for the F0 axis. Pair it with FoundationMath's
// linearly_transformed_cosine.slang. See docs/development/ltc-table.md.
// Rec.709 luminance weights, with which Peters' renderer reduces an RGB F0 to the scalar that selects a slice.
// The specular LTC of one receiver; matrices are three float3 columns.
// Bilinear interpolation of the four entries around (row, column) of the roughness x view grid starting at offset.
// The F0 slice nearest the clamped Rec.709 luminance of f0, as in Peters' renderer.
// Look up the specular LTC for a perceptual roughness, a unit view direction in the tangent frame and Schlick's F0 per
// channel. Roughness is clamped to [LUDUS_LTC_TABLE_MINIMUM_ROUGHNESS, 1] and the view cosine to [0, 1]; a view along
// the normal uses +x. The transform comes from the F0 slice of GetLtcTableFresnelSlice; roughness and view are
// interpolated bilinearly within it.
// Specular albedo with Schlick's Fresnel per channel: F0 * (Norm - FresnelNorm) + FresnelNorm.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "ltc_table_layout.h"
#include "raster_bindings.slang"
#ifndef LUDUS_LTC_TABLE_BINDING
#    error                                                                                                             \
        "Define LUDUS_LTC_TABLE_BINDING, the slot of the renderer's LTC table buffer, before including ltc_table.slang"
#endif
LUDUS_SHADER_BINDING(LUDUS_LTC_TABLE_BINDING)
StructuredBuffer<float4> LudusLtcTable LUDUS_SHADER_TEXTURE_REGISTER(LUDUS_LTC_TABLE_BINDING);
#line 2 "ltc_table.lusl"
static const uint LTC_TABLE_COLUMN_COUNT = 3u;
#line 32 "ltc_table.lusl"
static const float3 LTC_FRESNEL_LUMINANCE_WEIGHTS = float3(0.2126f, 0.7152f, 0.0722f);
#line 35 "ltc_table.lusl"
struct SpecularLtc
{
#line 38 "ltc_table.lusl"
    float3 InverseTransform[3];
#line 40 "ltc_table.lusl"
    float Norm;
#line 42 "ltc_table.lusl"
    float FresnelNorm;
};
#line 46 "ltc_table.lusl"
float4 InterpolateLtcTable(uint offset, uint row, float rowFraction, uint column, float columnFraction)
{
    uint low = (offset + (row * 64u)) + column;
    uint high = low + 64u;
    float4 lowRow = lerp(LudusLtcTable[low], LudusLtcTable[low + 1u], columnFraction);
    float4 highRow = lerp(LudusLtcTable[high], LudusLtcTable[high + 1u], columnFraction);
    return lerp(lowRow, highRow, rowFraction);
}
#line 55 "ltc_table.lusl"
uint GetLtcTableFresnelSlice(float3 f0)
{
    float luminance = saturate(dot(f0, LTC_FRESNEL_LUMINANCE_WEIGHTS));
    return min(uint((luminance * 50.0f) + 0.5f), 50u);
}
#line 65 "ltc_table.lusl"
SpecularLtc LookupSpecularLtc(float roughness, float3 viewTangent, float3 f0)
{
    float rowCoordinate = saturate((roughness - 4.50000018e-2f) / (1.0f - 4.50000018e-2f)) * 63.0f;
#line 70 "ltc_table.lusl"
    float sine = sqrt((viewTangent.x * viewTangent.x) + (viewTangent.y * viewTangent.y));
    float theta = atan2(sine, max(viewTangent.z, 0.0f));
    float columnCoordinate = saturate(theta / (0.5f * PI)) * 63.0f;
    uint row = min(uint(rowCoordinate), 62u);
    uint column = min(uint(columnCoordinate), 62u);
    float rowFraction = rowCoordinate - float(row);
    float columnFraction = columnCoordinate - float(column);
    uint transformOffset = GetLtcTableFresnelSlice(f0) * 4096u;
    float4 transform = InterpolateLtcTable(transformOffset, row, rowFraction, column, columnFraction);
    float4 moments = InterpolateLtcTable(208896u, row, rowFraction, column, columnFraction);
#line 82 "ltc_table.lusl"
    float3 inverseCanonical[3];
    inverseCanonical[0u] = float3(1.0f, 0.0f, transform.z);
    inverseCanonical[1u] = float3(0.0f, transform.y, 0.0f);
    inverseCanonical[2u] = float3(transform.x, 0.0f, transform.w);
    bool hasAzimuth = sine > 0.0f;
    float cosineAzimuth = (hasAzimuth == true) ? (viewTangent.x / sine) : 1.0f;
    float sineAzimuth = (hasAzimuth == true) ? (viewTangent.y / sine) : 0.0f;
    SpecularLtc result;
    result.InverseTransform[0u] = (inverseCanonical[0u] * cosineAzimuth) - (inverseCanonical[1u] * sineAzimuth);
    result.InverseTransform[1u] = (inverseCanonical[0u] * sineAzimuth) + (inverseCanonical[1u] * cosineAzimuth);
    result.InverseTransform[2u] = inverseCanonical[2u];
    result.Norm = moments.x;
    result.FresnelNorm = moments.y;
    return result;
}
#line 98 "ltc_table.lusl"
float3 ComputeSpecularLtcAlbedo(SpecularLtc ltc, float3 f0)
{
    return (f0 * (ltc.Norm - ltc.FresnelNorm)) + ltc.FresnelNorm;
}
// clang-format on
