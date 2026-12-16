#include "initial_reservoir.slang"

float3 InitializePairwiseReservoir(SceneContext scene,
                                   RayLaunch launch,
                                   inout RayQueryContext queries,
                                   InitializePairwiseReservoirResources resources)
{
    if (HasReservoirCapacity(resources.History.Words, resources.Reservoir.Words, launch) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORAGE_CAPACITY);
        return float3(0);
    }
    SurfaceHit hit;
    SceneQuery status = TraceClosest(scene, queries, launch.CameraRay, hit);
    if (status == SceneQuery::Surface)
    {
        SpecularChain chain = FollowReceiverGlass(scene, launch, queries, hit);
        hit = chain.Hit;
        status = chain.IsSurface == true     ? SceneQuery::Surface
                 : queries.HasFailed == true ? SceneQuery::Failure
                                             : SceneQuery::Miss;
    }
    if (status == SceneQuery::Surface)
        GenerateInitialReservoir(resources.History.Words, resources.Reservoir.Words, scene, hit, launch, queries);
    else if (status == SceneQuery::Miss)
    {
        Reservoir empty = (Reservoir)0;
        StoreReservoir(resources.History.Words, resources.Reservoir.Words, queries.RandomPixel, false, empty);
    }
    return float3(0);
}
