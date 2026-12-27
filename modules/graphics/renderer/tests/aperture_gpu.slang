#include "aperture.slang"
#include "aperture_gpu_layout.h"
#include "raster_bindings.slang"

// Test-only kernel for aperture_gpu_tests.cpp: maps each probe's samples with FoundationMath's shader
// SampleUnitAperture, which the reference path tracer's thin lens draws its aperture points with.
LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Probes;

[numthreads(1, 1, 1)] void ComputeMain(uint3 threadId : SV_DispatchThreadID) {
    uint probeStart = threadId.x * LUDUS_APERTURE_VECTORS_PER_PROBE;
    float4 input = Probes[probeStart];
    Probes[probeStart + 1] = float4(SampleUnitAperture(uint(input.z), input.xy), 0, 0);
}
