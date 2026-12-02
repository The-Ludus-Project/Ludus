#include "raster_bindings.slang"
#include "renderer_eye.slang"

LUDUS_SHADER_BINDING(0) StructuredBuffer<float4> Cases;
LUDUS_SHADER_BINDING(1) RWStructuredBuffer<float4> Results;

[shader("compute")][numthreads(1, 1, 1)] void ComputeMain(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint index = dispatchThreadId.x * 2;
    float4 sample = Cases[index];
    float4 optics = Cases[index + 1];
    RasterEyeProjection projection = ProjectRasterEye(float2(.5), sample.xyz, optics);
    Results[dispatchThreadId.x] = float4(projection.IrisUv,
                                         projection.ScleraWeight,
                                         ComputeRasterEyeRoughness(sample.w, projection.ScleraWeight, 1, 0));
}
