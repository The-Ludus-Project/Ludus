#include "reservoir.slang"

void ShadeClosest(SceneContext scene,
                  SurfaceHit hit,
                  inout RayQueryContext queries,
                  inout ScenePayload payload,
                  ShadeClosestResources resources)
{
    SpecularChain chain = FollowReceiverGlass(scene, payload.Launch, queries, hit);
    if (chain.IsSurface == false)
        return;
    hit = chain.Hit;
    Reservoir current = LoadReservoir(resources.History.Words, resources.Reservoir.Words, queries.RandomPixel, false);
    Reservoir history = LoadReservoir(resources.History.Words, resources.Reservoir.Words, queries.RandomPixel, true);
    Reservoir result = MakeReceiverReservoir(scene, payload.Launch, hit);
    if (HasMatchingIdentity(current, scene, payload.Launch) == false ||
        HasMatchingTemporalReceiver(current, result) == false)
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_STORED_RECORD);
        return;
    }
    float weightSum = 0;
    MergeReservoir(scene, hit, current, SampleReuseRandom(payload.Launch, 0), result, weightSum, queries);
    if (IS_RESTIR_TEMPORAL_ENABLED == true && HasMatchingIdentity(history, scene, payload.Launch) == true &&
        HasMatchingTemporalReceiver(history, result) == true)
    {
        MergeReservoir(scene, hit, history, SampleReuseRandom(payload.Launch, 1), result, weightSum, queries);
    }
    FinalizeReservoir(scene, hit, weightSum, result, queries);
    if (queries.HasFailed == false)
    {
        // Each invocation updates only its own scratch record. History stays immutable.
        StoreReservoir(resources.History.Words, resources.Reservoir.Words, queries.RandomPixel, false, result);
    }
}
