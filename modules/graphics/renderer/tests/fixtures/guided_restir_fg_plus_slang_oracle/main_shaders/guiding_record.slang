#include "path_evaluation.slang"

float3 RecordPathGuiding(SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         RecordPathGuidingResources resources)
{
    if (HasCurrentFgPool(resources.Pool.Words, scene, launch, queries) == false)
        return float3(0);
    FgPathReservoir reservoir =
        LoadFgPath(resources.Pool.Words, resources.SpatialPaths.Words, true, GetFgPixel(launch));
    if (IsCurrentFgPath(reservoir, scene, launch, queries) == true && reservoir.Weight > 0)
    {
        FgPoint receiver = LoadFgReceiver(scene, reservoir, queries);
        RecordFgGuiding(resources.Pool.Words,
                        reservoir.Photon,
                        EvaluateFgPath(scene, reservoir, receiver, false, queries) * reservoir.Weight);
    }
    RecordFgPoolFailure(resources.Pool.Words, queries);
    return float3(0);
}
