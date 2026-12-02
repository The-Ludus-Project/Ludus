// Keep the first range between the two triangles and the second behind both.
static const float FRONT_INTERVAL_WORLD = 0.5;
static const float FULL_INTERVAL_WORLD = 1;
static const uint FIRST_SENTINEL = 17;
static const uint SECOND_SENTINEL = 29;

SceneQuery TestInterval(SceneContext scene, inout RayQueryContext queries, Ray ray, float distanceWorld)
{
    IncidentLightSample light = (IncidentLightSample)0;
    light.HasSample = true;
    light.HasFiniteEndpoint = true;
    light.TriangleIndex = SCENE_INVALID_INDEX;
    light.DirectionWorld = ray.DirectionWorld;
    light.PositionWorld = ray.OriginWorld + distanceWorld * ray.DirectionWorld;
    return TestVisibility(scene, queries, ray.OriginWorld, light);
}

float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    ScenePayload payload = (ScenePayload)0;
    // The saved one-cube World uses its authored camera in the viewport journey.
    if (GetSceneInfo(scene).TriangleCount != 2)
    {
        TraceAndShade(scene, queries, MakeCameraRay(launch, float2(0.5)), payload);
        return payload.Radiance;
    }
    uint sentinel = launch.PositionPixel.x == 0 ? FIRST_SENTINEL : SECOND_SENTINEL;
    payload.Sentinel = sentinel;
    Ray ray;
    ray.OriginWorld = float3(0, 0, 0);
    ray.DirectionWorld = float3(0, 0, 1);
    ray.MinDistanceWorld = 0;
    ray.MaxDistanceWorld = FULL_INTERVAL_WORLD;
    SceneQuery closest = TraceAndShade(scene, queries, ray, payload);
    SceneQuery front = TestInterval(scene, queries, ray, FRONT_INTERVAL_WORLD);
    SceneQuery full = TestInterval(scene, queries, ray, FULL_INTERVAL_WORLD);
    if (closest != SceneQuery::Surface || payload.ClosestCalls != 1 || payload.Sentinel != sentinel + 1 ||
        full != SceneQuery::Surface || (front != SceneQuery::Surface && front != SceneQuery::Miss))
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
    return float3(payload.Radiance.x, front == SceneQuery::Surface ? 1 : 0, float(payload.Sentinel));
}
