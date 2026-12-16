#include "reservoir.slang"

void ShadeMiss(SceneContext scene,
               Ray ray,
               inout RayQueryContext queries,
               inout ScenePayload payload,
               ShadeMissResources resources)
{
    Reservoir empty = (Reservoir)0;
    StoreReservoir(resources.History.Words,
                   resources.Reservoir.Words,
                   queries.RandomPixel,
                   GetGraphPassIndex() == SPATIAL_PASS_INDEX,
                   empty);
    payload.Radiance = float3(0);
}
