// Independent primary probes catch swapped coefficients. Signed and HDR inputs guard against
// applying a sampling floor or a display transform inside the shared operation.
bool ValidateSceneLinearLuminance()
{
    const float RED = 0.2126;
    const float GREEN = 0.7152;
    const float BLUE = 0.0722;
    const float DOT_TOLERANCE = 0.000001;
    return abs(ComputeSceneLinearLuminance(float3(1, 0, 0)) - RED) <= DOT_TOLERANCE &&
           abs(ComputeSceneLinearLuminance(float3(0, 1, 0)) - GREEN) <= DOT_TOLERANCE &&
           abs(ComputeSceneLinearLuminance(float3(0, 0, 1)) - BLUE) <= DOT_TOLERANCE &&
           abs(ComputeSceneLinearLuminance(float3(0.5)) - 0.5) <= DOT_TOLERANCE &&
           abs(ComputeSceneLinearLuminance(float3(2)) - 2) <= DOT_TOLERANCE &&
           abs(ComputeSceneLinearLuminance(float3(-1, 0, 0)) + RED) <= DOT_TOLERANCE;
}

// Test-only copies exercise failure boundaries without changing the live invocation.
bool ValidateSceneRandomLimits(SceneContext scene, RayLaunch launch, RayQueryContext queries)
{
    const uint DRAW_COUNT = 8;
    RayQueryContext uniformQueries = queries;
    for (uint dimension = 0; dimension < DRAW_COUNT; ++dimension)
    {
        const float addressed = SampleUniformFloat01(launch, dimension);
        if (uniformQueries.NextRandomDimension != dimension)
            return false;
        const float streamed = SampleUniformFloat01(uniformQueries);
        if (asuint(streamed) != asuint(addressed) || streamed < 0 || streamed >= 1 ||
            uniformQueries.HasFailed == true || uniformQueries.NextRandomDimension != dimension + 1)
            return false;
    }

    uniformQueries.NextRandomDimension = RANDOM_MAX_DIMENSION;
    float last = SampleUniformFloat01(uniformQueries);
    if (last != SampleUniformFloat01(launch, RANDOM_MAX_DIMENSION) || uniformQueries.HasFailed == true)
        return false;
    float exhausted = SampleUniformFloat01(uniformQueries);
    if (exhausted != 0 || uniformQueries.HasFailed == false ||
        uniformQueries.FailureReason != LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED ||
        uniformQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
        return false;
    if (SampleUniformUInt(uniformQueries, 1, 1) != 0 || SampleUniformFloat01(uniformQueries) != 0 ||
        SelectLight(scene, uniformQueries).HasSample == true ||
        uniformQueries.FailureReason != LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED ||
        uniformQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
        return false;
    if (GetLightCount(scene) > 0)
    {
        RayQueryContext selectionQueries = queries;
        selectionQueries.NextRandomDimension = RANDOM_MAX_DIMENSION;
        SelectedLight selected = SelectLight(scene, selectionQueries);
        SelectedLight expected = SelectLight(scene, launch, RANDOM_MAX_DIMENSION);
        if (selected.HasSample == false || selected.LightIndex != expected.LightIndex ||
            selectionQueries.HasFailed == true)
            return false;
        if (SelectLight(scene, selectionQueries).HasSample == true || selectionQueries.HasFailed == false ||
            selectionQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
            return false;
    }
    return true;
}
// Test-only copies compare range endpoints and stream advancement with FoundationMath.
bool ValidateSceneIntegerSampling(RayLaunch launch, RayQueryContext queries)
{
    const uint RANGE_COUNT = 8;
    const uint DRAW_COUNT = 8;
    const uint2 ranges[RANGE_COUNT] = {
        uint2(0, 1),
        uint2(5, 6),
        uint2(0, 7),
        uint2(17, 1031),
        uint2(0, 0x80000001),
        uint2(0xfffffffe, 0xffffffff),
        uint2(0xffffff00, 0xffffffff),
        uint2(0, 0xffffffff),
    };
    uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    for (uint rangeIndex = 0; rangeIndex < RANGE_COUNT; ++rangeIndex)
    {
        RayQueryContext rangeQueries = queries;
        uint minimumInclusive = ranges[rangeIndex].x;
        uint maximumExclusive = ranges[rangeIndex].y;
        for (uint dimension = 0; dimension < DRAW_COUNT; ++dimension)
        {
            uint expectedOffset;
            if (TrySampleRandomBounded(launch.Seed,
                                       PixelRandomAddress(pixel, launch.SampleIndex, dimension),
                                       maximumExclusive - minimumInclusive,
                                       expectedOffset) == false)
                return false;
            uint value = SampleUniformUInt(rangeQueries, minimumInclusive, maximumExclusive);
            if (value != minimumInclusive + expectedOffset || value < minimumInclusive || value >= maximumExclusive ||
                rangeQueries.HasFailed == true || rangeQueries.NextRandomDimension != dimension + 1)
                return false;
        }
    }
    const uint INVALID_RANGE_COUNT = 2;
    const uint2 invalidRanges[INVALID_RANGE_COUNT] = {uint2(5, 5), uint2(6, 5)};
    for (uint rangeIndex = 0; rangeIndex < INVALID_RANGE_COUNT; ++rangeIndex)
    {
        RayQueryContext invalidQueries = queries;
        if (SampleUniformUInt(invalidQueries, invalidRanges[rangeIndex].x, invalidRanges[rangeIndex].y) != 0 ||
            invalidQueries.HasFailed == false || invalidQueries.FailureReason != LUDUS_SCENE_FAILURE_INVALID_ARGUMENT ||
            invalidQueries.NextRandomDimension != 0)
            return false;
        if (SampleUniformUInt(invalidQueries, 1, 2) != 0 || SampleUniformFloat01(invalidQueries) != 0 ||
            invalidQueries.FailureReason != LUDUS_SCENE_FAILURE_INVALID_ARGUMENT ||
            invalidQueries.NextRandomDimension != 0)
            return false;
    }
    RayQueryContext lastQueries = queries;
    lastQueries.NextRandomDimension = RANDOM_MAX_DIMENSION;
    if (SampleUniformUInt(lastQueries, 5, 6) != 5 || lastQueries.HasFailed == true ||
        lastQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
        return false;
    if (SampleUniformUInt(lastQueries, 5, 6) != 0 || lastQueries.HasFailed == false ||
        lastQueries.FailureReason != LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED ||
        lastQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
        return false;
    return true;
}
bool ValidateSceneWeightedSampling(RayLaunch launch, RayQueryContext queries)
{
    const uint DRAW_COUNT = 8;
    const uint WEIGHT_COUNT = 6;
    const float weights[WEIGHT_COUNT] = {0, 2, 0, 6, 0, 0};
    const float4 normalizedWeights = float4(0, 0.25f, 0, 0.75f);
    RayQueryContext arrayQueries = queries;
    RayQueryContext vectorQueries = queries;
    for (uint dimension = 0; dimension < DRAW_COUNT; ++dimension)
    {
        const uint expectedIndex = SampleUniformFloat01(launch, dimension) < 0.25f ? 1 : 3;
        if (SampleSceneWeightedIndex(arrayQueries, weights) != expectedIndex ||
            SampleSceneWeightedIndex(vectorQueries, normalizedWeights) != expectedIndex ||
            arrayQueries.HasFailed == true || vectorQueries.HasFailed == true ||
            arrayQueries.NextRandomDimension != dimension + 1 || vectorQueries.NextRandomDimension != dimension + 1)
            return false;
    }

    // Max+max overflows an unscaled sum. Smallest+smallest can flush on some shader backends.
    const float largest = asfloat(0x7f7fffffu);
    const float smallest = asfloat(1u);
    const uint expectedIndex = SampleUniformFloat01(launch, 0) < 0.5f ? 0 : 1;
    RayQueryContext largeQueries = queries;
    RayQueryContext smallQueries = queries;
    if (SampleSceneWeightedIndex(largeQueries, float2(largest, largest)) != expectedIndex ||
        SampleSceneWeightedIndex(smallQueries, float2(smallest, smallest)) != expectedIndex)
        return false;

    const uint INVALID_COUNT = 4;
    // WGSL constant expressions cannot hold infinity or NaN and Dawn rejects such a module; mask a runtime word into
    // the bits so they stay exact without being constant.
    const uint runtimeZero = queries.SurfaceQueries & 0u;
    const float3 invalidWeights[INVALID_COUNT] = {
        float3(0),
        float3(1, -1, 0),
        float3(1, asfloat(0x7f800000u | runtimeZero), 0),
        float3(1, asfloat(0x7fc00000u | runtimeZero), 0),
    };
    for (uint index = 0; index < INVALID_COUNT; ++index)
    {
        RayQueryContext invalidQueries = queries;
        if (SampleSceneWeightedIndex(invalidQueries, invalidWeights[index]) != SCENE_INVALID_INDEX ||
            invalidQueries.HasFailed == false || invalidQueries.FailureReason != LUDUS_SCENE_FAILURE_INVALID_ARGUMENT ||
            invalidQueries.NextRandomDimension != 1)
            return false;
    }
    RayQueryContext lastQueries = queries;
    lastQueries.NextRandomDimension = RANDOM_MAX_DIMENSION;
    return SampleSceneWeightedIndex(lastQueries, float3(0, 1, 0)) == 1 &&
           SampleSceneWeightedIndex(lastQueries, float3(0, 1, 0)) == SCENE_INVALID_INDEX &&
           lastQueries.HasFailed == true && lastQueries.FailureReason == LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED;
}
// The mixed-light fixture binds directional, point, spot, mesh and environment sources.
bool ValidateAddressedIncidentSampling(SceneContext scene, RayLaunch launch, RayQueryContext queries)
{
    SurfaceHit receiver = (SurfaceHit)0;
    // The fixture's geometry and punctual sources are below this virtual receiver.
    receiver.PositionWorld = float3(0, 0, 2);
    const uint lastValidStart = RANDOM_MAX_DIMENSION - (SCENE_INCIDENT_LIGHT_DIMENSION_COUNT - 1);
    const uint exhaustedStart = RANDOM_MAX_DIMENSION + 1;
    const float PDF_RELATIVE_TOLERANCE = 0.0001;
    const uint lightCount = GetLightCount(scene);
    for (uint lightIndex = 0; lightIndex < lightCount; ++lightIndex)
    {
        LightInfo source = GetLightInfo(scene, lightIndex);
        const bool isContinuous = source.Kind == SceneLightKind::Mesh || source.Kind == SceneLightKind::Environment;
        RayQueryContext sampleQueries = queries;
        IncidentLightSample incident = SampleIncidentLight(scene,
                                                           lightIndex,
                                                           receiver,
                                                           launch,
                                                           isContinuous == true ? lastValidStart : exhaustedStart,
                                                           sampleQueries);
        if (incident.HasSample == false || sampleQueries.HasFailed == true ||
            sampleQueries.NextRandomDimension != queries.NextRandomDimension)
            return false;
        if (isContinuous == false)
        {
            if (incident.Measure != IncidentLightMeasure::Discrete || incident.ConditionalProbability != 1)
                return false;
            continue;
        }

        float evaluatedPdf;
        uint evaluatedIndex;
        if (source.Kind == SceneLightKind::Mesh)
        {
            SurfaceHit endpoint = GetSurfaceHit(scene, incident.TriangleIndex, incident.Barycentric);
            evaluatedPdf = EvaluateIncidentLightPdfSolidAngle(scene, receiver.PositionWorld, endpoint);
            evaluatedIndex = GetSurfaceLightIndex(scene, endpoint);
        }
        else
        {
            evaluatedPdf = EvaluateIncidentEnvironmentPdfSolidAngle(scene, incident.DirectionWorld);
            evaluatedIndex = GetEnvironmentLightIndex(scene);
        }
        if (incident.Measure != IncidentLightMeasure::SolidAngle || evaluatedIndex != lightIndex || evaluatedPdf <= 0 ||
            abs(evaluatedPdf - incident.ConditionalProbability) > PDF_RELATIVE_TOLERANCE * evaluatedPdf)
            return false;

        IncidentLightSample exhausted =
            SampleIncidentLight(scene, lightIndex, receiver, launch, lastValidStart + 1, sampleQueries);
        if (exhausted.HasSample == true || sampleQueries.HasFailed == false ||
            sampleQueries.FailureReason != LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED ||
            sampleQueries.NextRandomDimension != queries.NextRandomDimension)
            return false;
    }
    IncidentLightSample absent = SampleIncidentLight(scene, lightCount, receiver, launch, exhaustedStart, queries);
    return absent.HasSample == false && queries.HasFailed == false;
}
// Sample above the fixture, where no triangle hit is needed to define the connection.
bool ValidateWorldPositionLightSampling(SceneContext scene, RayLaunch launch, RayQueryContext queries)
{
    const float3 positionWorld = float3(0, 0, 2);
    SurfaceHit shadingHit = (SurfaceHit)0;
    shadingHit.PositionWorld = positionWorld;
    RayQueryContext positionQueries = queries;
    RayQueryContext surfaceQueries = queries;
    SceneLightSample positionSample =
        SampleLight(scene, positionWorld, launch, 0, 1, LightSelectionPolicy::Uniform, positionQueries);
    SceneLightSample surfaceSample =
        SampleLight(scene, shadingHit, launch, 0, 1, LightSelectionPolicy::Uniform, surfaceQueries);
    if (positionQueries.HasFailed == true || surfaceQueries.HasFailed == true ||
        positionQueries.NextRandomDimension != queries.NextRandomDimension ||
        positionQueries.SurfaceQueries != queries.SurfaceQueries ||
        positionQueries.VisibilityQueries != queries.VisibilityQueries)
        return false;
    if (GetLightCount(scene) == 0)
        return positionSample.Selection.HasSample == false && positionSample.Incident.HasSample == false;
    if (positionSample.Selection.HasSample == false || surfaceSample.Selection.HasSample == false ||
        positionSample.Selection.LightIndex != surfaceSample.Selection.LightIndex ||
        positionSample.Selection.SelectionPmf != surfaceSample.Selection.SelectionPmf)
        return false;
    IncidentLightSample incident = positionSample.Incident;
    IncidentLightSample surfaceIncident = surfaceSample.Incident;
    if (incident.HasSample == false || surfaceIncident.HasSample == false ||
        incident.Measure != surfaceIncident.Measure ||
        incident.HasFiniteEndpoint != surfaceIncident.HasFiniteEndpoint ||
        incident.ConditionalProbability != surfaceIncident.ConditionalProbability ||
        any(incident.DirectionWorld != surfaceIncident.DirectionWorld) ||
        any(incident.IncidentCoefficient != surfaceIncident.IncidentCoefficient))
        return false;
    if (incident.HasFiniteEndpoint == false)
        return true;
    const float CONNECTION_RELATIVE_TOLERANCE = 0.0001;
    float3 offsetWorld = incident.PositionWorld - positionWorld;
    return incident.DistanceWorld > 0 && length(offsetWorld - incident.DirectionWorld * incident.DistanceWorld) <=
                                             CONNECTION_RELATIVE_TOLERANCE * incident.DistanceWorld;
}
bool ValidateStreamLightSampling(SceneContext scene,
                                 RayLaunch launch,
                                 RayQueryContext queries,
                                 LightSelectionPolicy policy)
{
    const float3 positionWorld = float3(0, 0, 2);
    const uint reservationSize = 1 + SCENE_INCIDENT_LIGHT_DIMENSION_COUNT;
    const uint lastSelectionDimension = RANDOM_MAX_DIMENSION - SCENE_INCIDENT_LIGHT_DIMENSION_COUNT;
    RayQueryContext streamQueries = queries;
    SceneLightSample selected = SampleLight(scene, positionWorld, policy, streamQueries);
    const uint lightCount = GetLightCount(scene);
    if (lightCount == 0 || (policy == LightSelectionPolicy::NonMesh && lightCount == GetEmitterCount(scene)))
        return selected.Selection.HasSample == false && streamQueries.HasFailed == false &&
               streamQueries.NextRandomDimension == queries.NextRandomDimension;

    // Start at a nonzero slot to check that light sampling follows the caller's stream position.
    const uint secondSelectionDimension = streamQueries.NextRandomDimension;
    SceneLightSample expected = SampleLight(scene,
                                            positionWorld,
                                            launch,
                                            secondSelectionDimension,
                                            secondSelectionDimension + 1,
                                            policy,
                                            queries);
    SurfaceHit shadingHit = (SurfaceHit)0;
    shadingHit.PositionWorld = positionWorld;
    SceneLightSample actual = SampleLight(scene, shadingHit, policy, streamQueries);
    if (streamQueries.HasFailed == true || selected.Selection.HasSample == false ||
        secondSelectionDimension != queries.NextRandomDimension + reservationSize ||
        streamQueries.NextRandomDimension != secondSelectionDimension + reservationSize ||
        streamQueries.SurfaceQueries != queries.SurfaceQueries ||
        streamQueries.VisibilityQueries != queries.VisibilityQueries || actual.Selection.HasSample == false ||
        actual.Selection.LightIndex != expected.Selection.LightIndex ||
        actual.Selection.SelectionPmf != expected.Selection.SelectionPmf ||
        actual.Incident.HasSample != expected.Incident.HasSample ||
        actual.Incident.ConditionalProbability != expected.Incident.ConditionalProbability ||
        any(actual.Incident.DirectionWorld != expected.Incident.DirectionWorld))
        return false;

    streamQueries.NextRandomDimension = lastSelectionDimension;
    SceneLightSample last = SampleLight(scene, positionWorld, policy, streamQueries);
    if (last.Selection.HasSample == false || streamQueries.HasFailed == true ||
        streamQueries.NextRandomDimension != RANDOM_MAX_DIMENSION + 1)
        return false;
    streamQueries.NextRandomDimension = lastSelectionDimension + 1;
    SceneLightSample exhausted = SampleLight(scene, positionWorld, policy, streamQueries);
    return exhausted.Selection.HasSample == false && exhausted.Incident.HasSample == false &&
           streamQueries.HasFailed == true && streamQueries.FailureReason == LUDUS_SCENE_FAILURE_RANDOM_EXHAUSTED &&
           streamQueries.NextRandomDimension == lastSelectionDimension + 1;
}
bool ValidateWorldOriginVisibility(SceneContext scene, RayQueryContext queries)
{
    const float CONNECTION_DISTANCE_WORLD = 2;
    Ray ray;
    ray.OriginWorld = float3(0, 0, CONNECTION_DISTANCE_WORLD);
    ray.DirectionWorld = float3(0, 0, -1);
    ray.MinDistanceWorld = 0;
    ray.MaxDistanceWorld = asfloat(asuint(CONNECTION_DISTANCE_WORLD) - 1);
    RayQueryContext closestQueries = queries;
    SurfaceHit hit;
    SceneQuery expected = TraceClosest(scene, closestQueries, ray, hit);
    if (expected == SceneQuery::Failure)
        return false;

    IncidentLightSample incident = (IncidentLightSample)0;
    incident.TriangleIndex = SCENE_INVALID_INDEX;
    incident.PositionWorld = float3(0);
    incident.HasSample = true;
    incident.HasFiniteEndpoint = true;
    // The finite connection must be rebuilt from the origin, even when the sample points elsewhere.
    incident.DirectionWorld = -ray.DirectionWorld;
    RayQueryContext visibilityQueries = queries;
    visibilityQueries.MaximumVisibilityQueries = visibilityQueries.VisibilityQueries + 1;
    SceneQuery visibility = TestVisibility(scene, visibilityQueries, ray.OriginWorld, incident);
    if (visibility != expected || visibilityQueries.HasFailed == true ||
        visibilityQueries.VisibilityQueries != queries.VisibilityQueries + 1 ||
        visibilityQueries.SurfaceQueries != queries.SurfaceQueries)
        return false;
    SceneQuery exhausted = TestVisibility(scene, visibilityQueries, ray.OriginWorld, incident);
    return exhausted == SceneQuery::Failure && visibilityQueries.HasFailed == true &&
           visibilityQueries.FailureReason == LUDUS_SCENE_FAILURE_VISIBILITY_BUDGET &&
           visibilityQueries.VisibilityQueries == queries.VisibilityQueries + 1;
}
float3 GenerateRay(SceneContext scene, RayLaunch launch, inout RayQueryContext queries)
{
    ScenePayload payload = (ScenePayload)0;
    if (ValidateSceneLinearLuminance() == false || ValidateSceneRandomLimits(scene, launch, queries) == false ||
        ValidateSceneIntegerSampling(launch, queries) == false ||
        ValidateSceneWeightedSampling(launch, queries) == false ||
        ValidateAddressedIncidentSampling(scene, launch, queries) == false ||
        ValidateWorldPositionLightSampling(scene, launch, queries) == false)
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
    if (all(launch.PositionPixel == launch.ExtentPixel / 2))
    {
        if (ValidateWorldOriginVisibility(scene, queries) == false ||
            ValidateStreamLightSampling(scene, launch, queries, LightSelectionPolicy::Uniform) == false ||
            ValidateStreamLightSampling(scene, launch, queries, LightSelectionPolicy::MeshPower) == false ||
            ValidateStreamLightSampling(scene, launch, queries, LightSelectionPolicy::NonMesh) == false)
            FailSceneQuery(queries, LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
    }
    // Check automatic initialization against the independently addressed public API.
    float first = SampleUniformFloat01(queries);
    if (first != SampleUniformFloat01(launch, 0))
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
    payload.ExpectedMissRandom = SampleUniformFloat01(launch, 1);
    payload.ExpectedLightIndex = SelectLight(scene, launch, 1).LightIndex;
    uint shapeDimension = GetLightCount(scene) > 0 ? 2 : 1;
    payload.ExpectedRandom = float3(SampleUniformFloat01(launch, shapeDimension),
                                    SampleUniformFloat01(launch, shapeDimension + 1),
                                    SampleUniformFloat01(launch, shapeDimension + 2));
    uint expectedIntegerOffset;
    const uint INTEGER_RANGE_MINIMUM = 5;
    const uint INTEGER_RANGE_WIDTH = 7;
    bool hasIntegerSample = TrySampleRandomBounded(
        launch.Seed,
        PixelRandomAddress(launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x,
                           launch.SampleIndex,
                           shapeDimension + 3),
        INTEGER_RANGE_WIDTH,
        expectedIntegerOffset);
    if (hasIntegerSample == false)
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_AUTHORED_FIRST);
    payload.ExpectedInteger = INTEGER_RANGE_MINIMUM + expectedIntegerOffset;
    TraceAndShade(scene, queries, launch.CameraRay, payload);
    return payload.Radiance;
}
