// Ray path capture fixture (render-graph-authoring.md#ray-path-inspection-proposed): a scene
// compute kernel whose queries have known results in the capture test scene. A camera closest
// query, then a visibility query toward +Z, through the occluder behind the first surface, and
// one toward -Z, back past the camera. A final preview visibility query checks that its
// capture variant retains the full hit record. Red encodes the accumulated sample.
static const float VISIBILITY_ENDPOINT_DISTANCE_WORLD = 2;
static const float SAMPLE_COLOR_SCALE = 0.125;

LightSample MakeEndpointSample(float3 positionWorld, float3 endpointWorld)
{
    LightSample light = (LightSample)0;
    light.LightIndex = SCENE_INVALID_INDEX;
    light.TriangleIndex = SCENE_INVALID_INDEX;
    light.PositionWorld = endpointWorld;
    light.DirectionWorld = normalize(endpointWorld - positionWorld);
    light.DistanceWorld = length(endpointWorld - positionWorld);
    light.SelectionPmf = 1;
    light.ConditionalPdf = 1;
    light.IsDiscrete = true;
    light.HasFiniteEndpoint = true;
    light.HasSample = true;
    return light;
}

// A finite discrete transport problem. The first connection is obstructed. The
// second vertex has a single unit-mass emitter direction. Its light strategy
// attempts that direction with probability p and otherwise takes a null sample.
// The continuation always attempts it. Balance weights must partition the term.
static const uint ESTIMATOR_TRIANGLE_COUNT = 4;
static const uint EMITTER_TRIANGLE = 3;
static const uint CONNECTION_DIMENSION = 7;
static const float SECONDARY_OFFSET_WORLD = 0.75;
static const float SECONDARY_DEPTH_WORLD = 0.25;

float3
EstimateTwoVertices(SceneContext scene, RayLaunch launch, SurfaceHit receiver, inout RayQueryContext inoutQueries)
{
    float3 emission = EvaluateEmission(scene, receiver, -launch.CameraRay.DirectionWorld);
    RecordPathDecision(0,
                       RayPathTerm::Emission,
                       RayPathDecision::Accepted,
                       float3(1),
                       emission,
                       RayPathLobe::Unavailable,
                       RayPathMeasure::Unavailable,
                       -1,
                       -1,
                       -1,
                       SCENE_INVALID_INDEX,
                       -1);
    SurfaceHit emitter = GetSurfaceHit(scene, EMITTER_TRIANGLE, float2(0.25, 0.5));
    LightSample direct = MakeEndpointSample(receiver.PositionWorld, emitter.PositionWorld);
    direct.TriangleIndex = EMITTER_TRIANGLE;
    SceneQuery first = TestVisibility(scene, inoutQueries, receiver, direct);
    float3 connection =
        first == SceneQuery::Miss ? EvaluateEmission(scene, emitter, -direct.DirectionWorld) : float3(0);
    RecordPathDecision(0,
                       RayPathTerm::NextEvent,
                       first == SceneQuery::Miss ? RayPathDecision::Accepted : RayPathDecision::Occluded,
                       float3(1),
                       connection,
                       RayPathLobe::Diffuse,
                       RayPathMeasure::Discrete,
                       1,
                       0,
                       1,
                       SCENE_INVALID_INDEX,
                       -1);
    float3 directionWorld = normalize(float3(SECONDARY_OFFSET_WORLD, 0, SECONDARY_DEPTH_WORLD));
    float3 throughput = EvaluateMaterial(scene, receiver).BaseColor;
    RecordPathDecision(0,
                       RayPathTerm::Continuation,
                       RayPathDecision::Accepted,
                       float3(1),
                       float3(-1),
                       RayPathLobe::Transmission,
                       RayPathMeasure::Discrete,
                       1,
                       0,
                       1,
                       SCENE_INVALID_INDEX,
                       -1);
    SurfaceHit second;
    if (TraceClosest(scene,
                     inoutQueries,
                     SpawnSurfaceRay(receiver, directionWorld, VISIBILITY_ENDPOINT_DISTANCE_WORLD),
                     second) != SceneQuery::Surface)
        return emission + connection;
    float probability = EvaluateMaterial(scene, second).BaseColor.x;
    float draw = SampleUniformFloat01(launch, CONNECTION_DIMENSION);
    LightSample light = MakeEndpointSample(second.PositionWorld, emitter.PositionWorld);
    light.TriangleIndex = EMITTER_TRIANGLE;
    float weight = probability / (1 + probability);
    float3 estimate = float3(0);
    RayPathDecision decision = probability == 0 ? RayPathDecision::ZeroDensity : RayPathDecision::Rejected;
    if (draw < probability)
    {
        SceneQuery shadow = TestVisibility(scene, inoutQueries, second, light);
        decision = shadow == SceneQuery::Miss ? RayPathDecision::Accepted : RayPathDecision::Occluded;
        if (shadow == SceneQuery::Miss)
            estimate = throughput * EvaluateEmission(scene, emitter, -light.DirectionWorld) * (weight / probability);
    }
    RecordPathDecision(1,
                       RayPathTerm::NextEvent,
                       decision,
                       throughput,
                       estimate,
                       RayPathLobe::Diffuse,
                       RayPathMeasure::Discrete,
                       probability,
                       1,
                       weight,
                       CONNECTION_DIMENSION,
                       draw);
    SurfaceHit endpoint;
    SceneQuery result = TraceClosest(scene,
                                     inoutQueries,
                                     SpawnSurfaceRay(second, light.DirectionWorld, VISIBILITY_ENDPOINT_DISTANCE_WORLD),
                                     endpoint);
    float hitWeight = 1 / (1 + probability);
    float3 hitEstimate = result == SceneQuery::Surface
                             ? throughput * EvaluateEmission(scene, endpoint, -light.DirectionWorld) * hitWeight
                             : float3(0);
    RecordPathDecision(1,
                       RayPathTerm::EmitterHit,
                       result == SceneQuery::Surface ? RayPathDecision::Accepted : RayPathDecision::Miss,
                       throughput,
                       hitEstimate,
                       RayPathLobe::Transmission,
                       RayPathMeasure::Discrete,
                       1,
                       probability,
                       hitWeight,
                       SCENE_INVALID_INDEX,
                       -1);
    RecordPathDecision(1,
                       RayPathTerm::Termination,
                       RayPathDecision::DepthLimit,
                       throughput,
                       float3(-1),
                       RayPathLobe::Unavailable,
                       RayPathMeasure::Unavailable,
                       -1,
                       -1,
                       -1,
                       SCENE_INVALID_INDEX,
                       -1);
    return emission + connection + estimate + hitEstimate;
}

float3 TraceRayPathFixture(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    float sampleColor = float(launch.SampleIndex + 1) * SAMPLE_COLOR_SCALE;
    SurfaceHit hit;
    if (TraceClosest(scene, queries, launch.CameraRay, hit) != SceneQuery::Surface)
        return float3(0, 0, sampleColor);
    if (GetSceneInfo(scene).TriangleCount == ESTIMATOR_TRIANGLE_COUNT)
        return EstimateTwoVertices(scene, launch, hit, queries);
    float3 forwardWorld = hit.PositionWorld + float3(0, 0, VISIBILITY_ENDPOINT_DISTANCE_WORLD);
    float3 backwardWorld = hit.PositionWorld - float3(0, 0, VISIBILITY_ENDPOINT_DISTANCE_WORLD);
    SceneQuery occluded = TestVisibility(scene, queries, hit, MakeEndpointSample(hit.PositionWorld, forwardWorld));
    SceneQuery unoccluded = TestVisibility(scene, queries, hit, MakeEndpointSample(hit.PositionWorld, backwardWorld));
    // Test-only access to the preview helper: capture must record this shadow too.
    float3 previewDirectionWorld = float3(0, 0, 1);
    float3 previewOriginWorld = OffsetPositionWorld(hit.PositionWorld, hit.TriangleIndex, previewDirectionWorld);
    VisibilityResult previewVisibility =
        TraceVisibility(previewOriginWorld, previewDirectionWorld, 0, VISIBILITY_ENDPOINT_DISTANCE_WORLD);
    bool isOccluded =
        occluded == SceneQuery::Surface && previewVisibility.HasFailed == false && previewVisibility.IsOccluded == true;
    return float3(sampleColor, isOccluded == true ? 1 : 0, unoccluded == SceneQuery::Miss ? 1 : 0);
}
