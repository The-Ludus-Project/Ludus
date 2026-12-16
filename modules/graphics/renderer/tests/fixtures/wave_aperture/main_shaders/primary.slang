#include "hit_record.slang"

// Pass 1 of 4 (scene compute): trace one jittered camera ray per pixel and record what it hit.
// The color written here is an intermediate; the shade passes replace it. One surface query.
float3
TracePrimaryHit(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, TracePrimaryHitResources resources)
{
    if (HasHitRecordCapacity(resources.Hits.Words, launch) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
        return float3(0);
    }
    HitRecord record = (HitRecord)0;
    record.JitterPixel = float2(SampleUniformFloat01(launch, PRIMARY_RANDOM_DIMENSION_FIRST),
                                SampleUniformFloat01(launch, PRIMARY_RANDOM_DIMENSION_FIRST + 1));
    record.SampleIndex = launch.SampleIndex;
    SurfaceHit hit;
    SceneQuery status = TraceClosest(scene, queries, MakeCameraRay(launch, record.JitterPixel), hit);
    // A failed query is recorded too, so every shade pass shows the error color for this sample.
    record.HasFailed = status == SceneQuery::Failure;
    record.IsHit = status == SceneQuery::Surface;
    if (record.IsHit == true)
    {
        record.TriangleIndex = hit.TriangleIndex;
        record.DistanceWorld = hit.DistanceWorld;
        record.Barycentric = hit.Barycentric;
        record.IsFrontFace = hit.IsFrontFace;
    }
    StoreHitRecord(resources.Hits.Words, launch, record);
    return float3(0);
}
