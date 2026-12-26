#include "shared_path_tracer.slang"

// Ray-only control: traces the camera ray directly with TraceClosestInteraction and runs the shared estimator.
float3
TraceRayOnly(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, TraceRayOnlyResources resources)
{
    const uint pixel = GetRayLaunchPixelIndex(launch);
    if (pixel >= resources.Paths.GetCount())
        return float3(0);
    const Ray primaryRay = launch.CameraRay;
    SceneInteraction primaryHit;
    const SceneQuery primaryStatus = TraceClosestInteraction(scene, inoutQueries, primaryRay, primaryHit);
    SharedPrimaryPathRecord record;
    const float3 radiance =
        RunSharedPathEstimator(scene, launch, inoutQueries, primaryRay, primaryStatus, primaryHit, record);
    resources.Paths.Store(pixel, record);
    return saturate(radiance);
}
