// Colour each pixel by the World renderable the producers left visible there, so the saved-World baseline predicts
// the image from geometry and coverage alone (tests/sdk_consumer/raster_baseline/masked.py): the first renderable
// red, the second green, the third yellow, none blue, and any other result magenta.
float3 ResolveInstanceColor(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries)
{
    SurfaceHit hit;
    const SceneQuery status = LoadVisibilitySurface(scene, launch, inoutQueries, hit);
    if (status == SceneQuery::Miss)
        return float3(0, 0, 1);
    if (status != SceneQuery::Surface)
        return float3(1, 0, 1);
    if (hit.InstanceIndex == 0)
        return float3(1, 0, 0);
    if (hit.InstanceIndex == 1)
        return float3(0, 1, 0);
    if (hit.InstanceIndex == 2)
        return float3(1, 1, 0);
    return float3(1, 0, 1);
}
