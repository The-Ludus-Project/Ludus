#include "initial_reservoir.slang"

void ShadeClosest(SceneContext scene,
                  SurfaceHit hit,
                  inout RayQueryContext queries,
                  inout ScenePayload payload,
                  ShadeClosestResources resources)
{
    SpecularChain chain = FollowReceiverGlass(scene, payload.Launch, queries, hit);
    if (chain.IsSurface == true)
        GenerateInitialReservoir(resources.History.Words,
                                 resources.Reservoir.Words,
                                 scene,
                                 chain.Hit,
                                 payload.Launch,
                                 queries);
}
