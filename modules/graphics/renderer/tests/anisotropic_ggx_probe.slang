#include "material_scattering.slang"
#include "raster_bindings.slang"

struct DirectionalGgxProbe
{
    float4 ViewTangent;
    float4 LightTangent;
    float4 WidthsAndResult;
};

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<DirectionalGgxProbe> Probes;

[shader("compute")][numthreads(1, 1, 1)] void ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    DirectionalGgxProbe probe = Probes[dispatchThreadId.x];
    float3 halfTangent = NormalizeOrZero(probe.ViewTangent.xyz + probe.LightTangent.xyz);
    probe.WidthsAndResult.z =
        ComputeDirectionalGgx(probe.WidthsAndResult.xy, probe.ViewTangent.xyz, probe.LightTangent.xyz, halfTangent).z;
    Probes[dispatchThreadId.x] = probe;
}
