#include "raster_bindings.slang"
#include "reference_fiber_parity_layout.h"
#include "reference_strand_parity_layout.h"
#include "reference_strand_scene.slang"

LUDUS_SHADER_BINDING(0) RWStructuredBuffer<float4> Records;

uint4 ReadReferenceStrandWord(uint index)
{
    return asuint(Records[index]);
}

[shader("compute")][numthreads(LUDUS_STRAND_PARITY_THREADS, 1, 1)] void
ComputeMain(uint3 invocation : SV_DispatchThreadID) {
    uint count = uint(Records[LUDUS_STRAND_PARITY_COUNT_WORD].x);
    if (invocation.x >= count)
        return;
    const uint CUBIC_CONTROLS = 4;
    uint offset = invocation.x * LUDUS_FIBER_PARITY_WORDS;
    ReferenceStrandSpan span;
    for (uint i = 0; i < CUBIC_CONTROLS; ++i)
        span.ControlWorld[i] = Records[offset + i].xyz;
    span.StartRadiusWorld = Records[offset].w;
    span.EndRadiusWorld = Records[offset + 1].w;
    span.Strand = uint(Records[offset + 2].w);
    span.Caps = uint(Records[offset + 3].w);
    float4 origin = Records[offset + LUDUS_STRAND_PARITY_IN_ORIGIN_WORD];
    float4 direction = Records[offset + LUDUS_STRAND_PARITY_IN_DIRECTION_WORD];
    ReferenceStrandRay ray = {origin.xyz, direction.xyz, origin.w, direction.w};
    ReferenceStrandHit hit;
    bool usesTree = Records[LUDUS_STRAND_PARITY_COUNT_WORD].w != 0;
    ReferenceStrandIntersection status = usesTree == true
                                             ? TraceReferenceStrandScene(LUDUS_STRAND_PARITY_TREE_BASE_WORD, ray, hit)
                                             : IntersectReferenceStrand(span, ray, hit);
    Records[offset + LUDUS_STRAND_PARITY_OUT_NORMAL_WORD] = float4(hit.NormalWorld, hit.DistanceWorld);
    Records[offset + LUDUS_STRAND_PARITY_OUT_TANGENT_WORD] = float4(hit.TangentWorld, float(uint(status)));
    Records[offset + LUDUS_STRAND_PARITY_OUT_ATTRIBUTE_WORD] =
        float4(hit.Parameter, hit.SignedOffset, float(hit.Strand), hit.IsCap == true ? 1 : 0);
    Records[offset + LUDUS_STRAND_PARITY_OUT_PRIMITIVE_WORD] = float4(float(hit.Primitive), 0, 0, 0);
}
