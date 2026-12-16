#include "hit_record.slang"

// A complete compute-shaped kernel: one TraceClosest from ray generation, no TraceAndShade.
float3
TracePrimary(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, TracePrimaryResources resources)
{
    float2 jitterPixel = float2(SampleUniformFloat01(launch, 0), SampleUniformFloat01(launch, 1));
    // Recorded only so the shade pass can measure cross-pass stream correlation.
    float automaticDraw = SampleUniformFloat01(queries);
    SurfaceHit hit;
    SceneQuery status = TraceClosest(scene, queries, MakeCameraRay(launch, jitterPixel), hit);
    uint base = GetHitRecordBase(launch);
    resources.Hits.Words[base] = uint4(status == SceneQuery::Surface ? hit.TriangleIndex + 1 : 0,
                                       asuint(hit.DistanceWorld),
                                       asuint(hit.Barycentric.x),
                                       asuint(hit.Barycentric.y));
    resources.Hits.Words[base + 1] =
        uint4(asuint(jitterPixel.x), asuint(jitterPixel.y), launch.SampleIndex, asuint(automaticDraw));
    return float3(0);
}
