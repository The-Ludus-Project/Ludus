#include "shared_path_tracer.slang"

SharedPrimaryCaseRecord
MakeCaseRecord(SceneQuery status, SceneInteraction hit, RayQueryContext queries, uint selectedRoute)
{
    SharedPrimaryCaseRecord record = (SharedPrimaryCaseRecord)0;
    record.Identity = uint4(uint(status),
                            status == SceneQuery::Surface ? uint(hit.Primitive.Kind) : 0,
                            status == SceneQuery::Surface ? hit.Primitive.PrimitiveIndex : 0,
                            queries.HasFailed == true ? queries.FailureReason : SHARED_PRIMARY_NO_FAILURE);
    if (status == SceneQuery::Surface)
    {
        record.Geometry = float4(hit.PositionWorld, hit.DistanceWorld);
        record.NormalWorldAndFlags = float4(hit.GeometricNormalWorld, hit.IsFrontFace == true ? 1.0f : 0.0f);
        record.Extra.w = hit.SourceId.x;
    }
    record.Extra.x = selectedRoute;
    record.Extra.y = queries.SurfaceQueries;
    record.Extra.z = queries.VisibilityQueries;
    return record;
}

// Run one contract/edge-case probe against the hybrid primary route using the pixel's center ray.
[noinline]
SharedPrimaryCaseRecord RunContractProbe(SceneContext scene, RayLaunch launch, uint caseIndex)
{
    RayQueryContext probe = (RayQueryContext)0;
    probe.MaximumSurfaceQueries = 8;
    probe.MaximumVisibilityQueries = 4;
    probe.RandomSeed = launch.Seed;
    probe.RandomPixel = GetRayLaunchPixelIndex(launch);
    probe.RandomSampleIndex = launch.SampleIndex;

    PrimarySensorContract contract = MakeCenterPinholeSensorContract();
    PrimaryVisibilityRoute route = PrimaryVisibilityRoute::Hybrid;
    PrimaryVisibilityRoute selected = route;
    Ray ray = launch.CameraRay;

    if (caseIndex == SHARED_PRIMARY_CASE_JITTER_ROUTE)
    {
        contract.JitterPixel = float2(0.25f, 0.75f);
        selected = SelectPrimaryVisibilityRoute(PrimaryVisibilityRoute::Hybrid, contract);
    }
    else if (caseIndex == SHARED_PRIMARY_CASE_THIN_LENS_ROUTE)
    {
        contract.HasThinLens = true;
        selected = SelectPrimaryVisibilityRoute(PrimaryVisibilityRoute::Hybrid, contract);
    }
    else if (caseIndex == SHARED_PRIMARY_CASE_SHUTTER_ROUTE)
    {
        contract.ShutterOffset = 0.25f;
        selected = SelectPrimaryVisibilityRoute(PrimaryVisibilityRoute::Hybrid, contract);
    }
    else if (caseIndex == SHARED_PRIMARY_CASE_NEAR_CLIP)
    {
        // Push MinDistanceWorld past any close foreground hit so LoadVisibilityInteraction catches the mismatch.
        ray.MinDistanceWorld = 50.0f;
    }
    else if (caseIndex == SHARED_PRIMARY_CASE_SHADOW_OFFSCREEN)
    {
        // Trace visibility from the origin toward the off-camera blocker at (-6, -4, 1.5).
        SceneInteraction hit = (SceneInteraction)0;
        const float3 targetWorld = float3(-10.0f, -8.0f, 1.5f);
        const float3 originWorld = float3(0.0f, 2.0f, 1.5f);
        const float3 deltaWorld = targetWorld - originWorld;
        Ray segment;
        segment.OriginWorld = originWorld;
        segment.DirectionWorld = normalize(deltaWorld);
        segment.MinDistanceWorld = 0.0f;
        segment.MaxDistanceWorld = length(deltaWorld);
        const SceneQuery status = TestRayVisibility(scene, probe, segment, MakeScenePrimitiveExclusions());
        return MakeCaseRecord(status, hit, probe, uint(route));
    }

    SceneInteraction first;
    const SceneQuery firstStatus = ResolveHybridPrimaryInteraction(scene, launch, probe, route, contract, ray, first);
    if (caseIndex == SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP)
    {
        const SceneHitRecord encoded = EncodeSceneHitRecord(scene, launch.SampleIndex, caseIndex, firstStatus, first);
        SceneInteraction decoded;
        const SceneQuery decodedStatus =
            DecodeSceneHitRecord(scene, probe, encoded, launch.SampleIndex, caseIndex, ray, decoded);
        return MakeCaseRecord(decodedStatus, decoded, probe, uint(selected));
    }
    if (caseIndex == SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN && firstStatus == SceneQuery::Surface)
    {
        // Trace a continuation ray from the raster primary hit directly at the off-camera sphere.
        const float3 targetWorld = float3(-6.0f, -4.0f, 1.5f);
        const float3 directionWorld = normalize(targetWorld - first.PositionWorld);
        const Ray reflectionRay =
            SpawnInteractionRay(scene, probe, first, directionWorld, SHARED_PRIMARY_MAXIMUM_DISTANCE);
        SceneInteraction hit;
        const SceneQuery status = TraceClosestInteraction(scene, probe, reflectionRay, hit);
        return MakeCaseRecord(status, hit, probe, uint(selected));
    }
    return MakeCaseRecord(firstStatus, first, probe, uint(selected));
}

// Hybrid route: resolves mesh raster + procedural primary hits for the center-sampled pinhole contract,
// then runs the exact same shared path estimator as ray_only.slang.
float3
TraceHybrid(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, TraceHybridResources resources)
{
    const uint pixel = GetRayLaunchPixelIndex(launch);
    if (pixel >= resources.Paths.GetCount())
        return float3(0);
    const PrimarySensorContract contract = MakeCenterPinholeSensorContract();
    const Ray primaryRay = launch.CameraRay;
    SceneInteraction primaryHit;
    const SceneQuery primaryStatus = ResolveHybridPrimaryInteraction(scene,
                                                                     launch,
                                                                     inoutQueries,
                                                                     PrimaryVisibilityRoute::Hybrid,
                                                                     contract,
                                                                     primaryRay,
                                                                     primaryHit);
    SharedPrimaryPathRecord record;
    const float3 radiance =
        RunSharedPathEstimator(scene, launch, inoutQueries, primaryRay, primaryStatus, primaryHit, record);
    resources.Paths.Store(pixel, record);

    if (pixel < SHARED_PRIMARY_CASE_COUNT && pixel < resources.Cases.GetCount())
    {
        if (pixel != SHARED_PRIMARY_CASE_NEAR_CLIP && pixel != SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN &&
            pixel != SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP)
        {
            resources.Cases.Store(pixel, RunContractProbe(scene, launch, pixel));
        }
    }
    if (launch.PositionPixel.x == (launch.ExtentPixel.x / 2) && launch.PositionPixel.y == (launch.ExtentPixel.y / 2) &&
        resources.Cases.GetCount() >= SHARED_PRIMARY_CASE_COUNT)
    {
        resources.Cases.Store(SHARED_PRIMARY_CASE_NEAR_CLIP,
                              RunContractProbe(scene, launch, SHARED_PRIMARY_CASE_NEAR_CLIP));
        resources.Cases.Store(SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN,
                              RunContractProbe(scene, launch, SHARED_PRIMARY_CASE_MIRROR_OFFSCREEN));
        resources.Cases.Store(SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP,
                              RunContractProbe(scene, launch, SHARED_PRIMARY_CASE_RECORD_ROUNDTRIP));
    }
    return saturate(radiance);
}
