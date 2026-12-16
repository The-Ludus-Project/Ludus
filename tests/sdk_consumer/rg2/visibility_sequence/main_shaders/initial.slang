float3
GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, GenerateRayResources resources)
{
    // Record the raster first hit this pass reconstructs; later passes must reconstruct the same one.
    SurfaceHit hit;
    SceneQuery status = LoadVisibilitySurface(scene, launch, inoutQueries, hit);
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    resources.History.Words[pixel] = uint4(status, status == SceneQuery::Surface ? hit.TriangleIndex : 0, 0, 0);
    return float3(0);
}
