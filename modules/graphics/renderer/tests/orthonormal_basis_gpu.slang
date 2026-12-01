#include "orthonormal_basis.slang"
#include "orthonormal_basis_gpu_layout.h"
#include "raster_bindings.slang"

// Test-only kernel for orthonormal_basis_gpu_tests.cpp: completes each probe's normal with FoundationMath's
// shader MakeOrthonormalBasis, which ReSTIR GI uses for its hemisphere sampling frame.
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Probes;

[numthreads(1, 1, 1)] void ComputeMain(uint3 threadId : SV_DispatchThreadID) {
    uint probeStart = threadId.x * LUDUS_ORTHONORMAL_BASIS_VECTORS_PER_PROBE;
    float3 tangentWorld;
    float3 bitangentWorld;
    MakeOrthonormalBasis(Probes[probeStart].xyz, tangentWorld, bitangentWorld);
    Probes[probeStart + 1] = float4(tangentWorld, 0);
    Probes[probeStart + 2] = float4(bitangentWorld, 0);
}
