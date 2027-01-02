LUDUS_SHADER_BINDING(LUDUS_GRAPH_VISIBILITY_BINDING)
Texture2D<float4> GraphVisibility LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GRAPH_VISIBILITY_BINDING);
LUDUS_SHADER_BINDING(LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING)
Texture2D<float> GraphVisibilityDepth LUDUS_SHADER_DXIL_TEXTURE_REGISTER(LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING);
/// Load the raster first hit; capture variants record it as a RasterFirstHit event so paths
/// that start from the visibility buffer still begin at the camera.
SceneQuery
LoadVisibilitySurface(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, out SurfaceHit outHit)
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    SceneQuery status = LoadVisibilitySurfaceWithoutCapture(scene, launch, inoutQueries, outHit);
    uint outcome = status == SceneQuery::Surface ? LUDUS_RAY_PATH_OUTCOME_HIT
                   : status == SceneQuery::Miss  ? LUDUS_RAY_PATH_OUTCOME_MISS
                                                 : LUDUS_RAY_PATH_OUTCOME_FAILURE;
    rayPathRejected = 0;
    AppendRayPathEvent(LUDUS_RAY_PATH_KIND_RASTER_FIRST_HIT,
                       launch.CameraRay.OriginWorld,
                       launch.CameraRay.DirectionWorld,
                       launch.CameraRay.MinDistanceWorld,
                       launch.CameraRay.MaxDistanceWorld,
                       outcome,
                       status == SceneQuery::Surface ? outHit.DistanceWorld : launch.CameraRay.MaxDistanceWorld,
                       status == SceneQuery::Surface ? outHit.TriangleIndex : LUDUS_GPU_PREVIEW_INVALID_TRIANGLE);
    return status;
#else
    return LoadVisibilitySurfaceWithoutCapture(scene, launch, inoutQueries, outHit);
#endif
}
