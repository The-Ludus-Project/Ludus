#include "instance_colors.slang"

// Colour each pixel by the World renderable the producers left visible there, so the saved-World baseline predicts
// the image from geometry and coverage alone (tests/sdk_consumer/raster_baseline/labels.py). A miss stays black,
// like the forward control's cleared target, and any other query result is magenta.
float3 ResolveInstanceColor(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    SurfaceHit hit;
    const SceneQuery status = LoadVisibilitySurface(scene, launch, inoutQueries, hit);
    if (status == SceneQuery::Miss)
        return float3(0, 0, 0);
    if (status != SceneQuery::Surface)
        return float3(1, 0, 1);
    return GetInstanceColor(hit.InstanceIndex);
}
