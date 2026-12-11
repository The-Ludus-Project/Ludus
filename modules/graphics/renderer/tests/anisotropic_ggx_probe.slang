#include "material_scattering.slang"
#include "raster_bindings.slang"

static const uint WORDS_PER_PROBE = 3;
static const uint LIGHT_WORD = 1;
static const uint WIDTHS_AND_RESULT_WORD = 2;
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Probes;

[shader("compute")][numthreads(1, 1, 1)] void ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint baseWord = dispatchThreadId.x * WORDS_PER_PROBE;
    float3 viewTangent = Probes[baseWord].xyz;
    float3 lightTangent = Probes[baseWord + LIGHT_WORD].xyz;
    float4 widthsAndResult = Probes[baseWord + WIDTHS_AND_RESULT_WORD];
    float2 azimuth = ComputeUnitAzimuth(widthsAndResult.w);
    Probes[baseWord].w = azimuth.x;
    Probes[baseWord + LIGHT_WORD].w = azimuth.y;
    float3 halfTangent = NormalizeOrZero(viewTangent + lightTangent);
    widthsAndResult.z = ComputeDirectionalGgx(widthsAndResult.xy, viewTangent, lightTangent, halfTangent).z;
    Probes[baseWord + WIDTHS_AND_RESULT_WORD] = widthsAndResult;
}
