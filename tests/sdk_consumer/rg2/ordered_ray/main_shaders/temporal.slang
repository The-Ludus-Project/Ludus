float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, GenerateRayResources resources)
{
    ScenePayload payload = (ScenePayload)0;
    TraceAndShade(scene, queries, launch.CameraRay, payload);
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    uint frame = resources.History.Words[pixel].x;
    resources.Reservoir.Words[pixel] = uint4(frame, resources.Reservoir.Words[pixel].y + frame, 0, 0);
    return float3(0);
}
