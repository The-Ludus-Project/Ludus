#include "raster_bindings.slang"
#include "restir_gi_sampling_frame_layout.h"
#include "sampling_frame.slang"

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Probes;

[numthreads(1, 1, 1)] void ComputeMain(uint3 threadId : SV_DispatchThreadID) {
    uint probeStart = threadId.x * LUDUS_RESTIR_GI_FRAME_VECTORS_PER_PROBE;
    float3 tangentWorld;
    float3 bitangentWorld;
    MakeTangentFrame(Probes[probeStart].xyz, tangentWorld, bitangentWorld);
    Probes[probeStart + 1] = float4(tangentWorld, 0);
    Probes[probeStart + 2] = float4(bitangentWorld, 0);
}
