// Single-pass reference for the compute-ray-tracing template's direct-lighting policy
// (render_graph_ray_tests.cpp). One RayTracingPipeline pass draws everything from the automatic
// stream in the order the template's explicit ranges use: jitter x, y (dimensions 0, 1), then
// light selection and the three light-shape coordinates (2 to 5) in the closest-hit callback.
float3 GenerateCameraRay(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    float2 jitterPixel;
    jitterPixel.x = SampleUniformFloat01(queries);
    jitterPixel.y = SampleUniformFloat01(queries);
    ScenePayload payload = (ScenePayload)0;
    TraceAndShade(scene, queries, MakeCameraRay(launch, jitterPixel), payload);
    return payload.Radiance;
}
