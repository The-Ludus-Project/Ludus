#include "mixed_query_cases.h"
#include "mixed_query_record.slang"

// Mixed query fixture: one buffer work item per case of mixed_query_cases.h. The program names no representation to
// find its hits, so it is the same source for every provider list the package can declare.

static const float3 ALONG_WORLD = float3(0, 1, 0);
static const float CASE_FAR_DISTANCE = 1000;

Ray MakeCaseRay(float3 originWorld, float3 directionWorld, float minimumWorld, float maximumWorld)
{
    Ray ray;
    ray.OriginWorld = originWorld;
    ray.DirectionWorld = directionWorld;
    ray.MinDistanceWorld = minimumWorld;
    ray.MaxDistanceWorld = maximumWorld;
    return ray;
}
// A sample of a directional light in the unit direction directionWorld.
IncidentLightSample MakeInfiniteLight(float3 directionWorld)
{
    IncidentLightSample light = (IncidentLightSample)0;
    light.TriangleIndex = SCENE_INVALID_INDEX;
    light.DirectionWorld = directionWorld;
    light.HasSample = true;
    return light;
}
enum MixedQueryOperation : uint
{
    Closest,
    Visibility,
    InteractionVisibility,
    DecodeRecord,
    V1Closest,
};

float3 RunMixedQueryCases(SceneContext scene,
                          RayLaunch launch,
                          inout RayQueryContext invocationQueries,
                          RunMixedQueryCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index >= MIXED_QUERY_CASE_COUNT || index >= resources.Records.GetCount())
        return float3(0);
    RayQueryContext queries = invocationQueries;
    Ray ray = MakeCaseRay(float3(0, -4, 1), ALONG_WORLD, 0, CASE_FAR_DISTANCE);
    Ray firstRay = ray;
    float3 lightDirectionWorld = normalize(float3(0, -20, 6));
    bool hasFirstQuery = false;
    MixedQueryOperation operation = MixedQueryOperation::Closest;
    switch (index)
    {
        case MIXED_QUERY_CASE_SPHERE_INSIDE:
            ray.OriginWorld = float3(0, 2, 1);
            break;
        case MIXED_QUERY_CASE_SPHERE_FAR_SIDE:
            ray.MinDistanceWorld = 5.5;
            break;
        case MIXED_QUERY_CASE_SPHERE_INCLUSIVE:
            ray.MaxDistanceWorld = 5;
            break;
        case MIXED_QUERY_CASE_SPHERE_BELOW:
            ray.MaxDistanceWorld = asfloat(asuint(5.0) - 1);
            break;
        case MIXED_QUERY_CASE_PLANE:
            ray.OriginWorld.z = 2.5;
            break;
        case MIXED_QUERY_CASE_PLANE_PARALLEL:
            ray = MakeCaseRay(float3(0, -10, 3), float3(-1, 0, 0), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_PLANE_COPLANAR:
            ray = MakeCaseRay(float3(0, -10, 0), float3(1, 0, 0), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_PLANE_BEHIND:
            ray = MakeCaseRay(float3(0, -10, -1), float3(0, 0, 1), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_MIRRORED:
            ray.OriginWorld = float3(3, -4, 0.5);
            break;
        case MIXED_QUERY_CASE_MASK_COVERED:
            ray.OriginWorld = float3(-2, -4, 0.5);
            break;
        case MIXED_QUERY_CASE_MASK_HOLE:
            ray.OriginWorld = float3(1.5, -4, 0.5);
            break;
        case MIXED_QUERY_CASE_TIE_PLANE:
            ray.OriginWorld = float3(-6, -4, 2);
            break;
        case MIXED_QUERY_CASE_TIE_MESH:
            ray.OriginWorld = float3(6, -4, 2);
            break;
        case MIXED_QUERY_CASE_TIE_ANALYTIC:
            ray = MakeCaseRay(float3(0, -10, 1), float3(0, 0, -1), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_TIE_EXCLUDED:
            ray.OriginWorld = float3(-6, -4, 2);
            firstRay = ray;
            hasFirstQuery = true;
            break;
        case MIXED_QUERY_CASE_SPAWN_INSIDE:
        case MIXED_QUERY_CASE_SPAWN_OUTSIDE:
            hasFirstQuery = true;
            break;
        case MIXED_QUERY_CASE_CLEAR:
            ray.MaxDistanceWorld = 4.5;
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_BLOCKED_ANALYTIC:
            ray.MaxDistanceWorld = 10;
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_BLOCKED_MESH:
            ray = MakeCaseRay(float3(-2, -4, 0.5), ALONG_WORLD, 0, 10);
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_OPEN_HOLE:
            ray = MakeCaseRay(float3(1.5, -4, 0.5), ALONG_WORLD, 0, 10);
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_SHADOW_OFFSCREEN:
        case MIXED_QUERY_CASE_LIT_BESIDE:
        case MIXED_QUERY_CASE_SHADOW_FAR:
            firstRay = MakeCaseRay(float3(0, 0, 0.5), float3(0, 0, -1), 0, CASE_FAR_DISTANCE);
            if (index == MIXED_QUERY_CASE_LIT_BESIDE)
                firstRay.OriginWorld.x = 6;
            if (index == MIXED_QUERY_CASE_SHADOW_FAR)
                lightDirectionWorld = normalize(float3(6, 0.0625, 8));
            hasFirstQuery = true;
            operation = MixedQueryOperation::InteractionVisibility;
            break;
        case MIXED_QUERY_CASE_RECORD_PLANE:
            firstRay.OriginWorld.z = 2.5;
            hasFirstQuery = true;
            operation = MixedQueryOperation::DecodeRecord;
            break;
        case MIXED_QUERY_CASE_RECORD_SPHERE:
        case MIXED_QUERY_CASE_RECORD_PAYLOAD:
        case MIXED_QUERY_CASE_RECORD_KIND:
            hasFirstQuery = true;
            operation = MixedQueryOperation::DecodeRecord;
            break;
        case MIXED_QUERY_CASE_HALF:
            ray = MakeCaseRay(float3(15, 2, 3), float3(1, 0, 0), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_HALF_BEHIND:
            ray = MakeCaseRay(float3(25, 2, 3), float3(-1, 0, 0), 0, 10);
            break;
        case MIXED_QUERY_CASE_HALF_PAST_EDGE:
            ray = MakeCaseRay(float3(15, 2, 1), float3(1, 0, 0), 0, CASE_FAR_DISTANCE);
            break;
        case MIXED_QUERY_CASE_HALF_BLOCKED:
            ray = MakeCaseRay(float3(15, 2, 2.0625), float3(1, 0, 0), 0, 10);
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_HALF_OPEN:
            ray = MakeCaseRay(float3(15, 2, 1.9375), float3(1, 0, 0), 0, 10);
            operation = MixedQueryOperation::Visibility;
            break;
        case MIXED_QUERY_CASE_RECORD_HALF:
            firstRay = MakeCaseRay(float3(15, 2, 3), float3(1, 0, 0), 0, CASE_FAR_DISTANCE);
            hasFirstQuery = true;
            operation = MixedQueryOperation::DecodeRecord;
            break;
        case MIXED_QUERY_CASE_V1_CLOSEST:
            operation = MixedQueryOperation::V1Closest;
            break;
        default:
            break;
    }

    const bool isVoxelCase = (scene.Representations & SCENE_REPRESENTATION_VOXEL) != 0 && index <= MIXED_VOXEL_CORRUPT;
    if (isVoxelCase == true)
    {
        ray = MakeCaseRay(float3(-2.25, -1.75, 1), ALONG_WORLD, 0, 1);
        if (index == MIXED_VOXEL_GRAZING)
            ray.OriginWorld.x = -2;
        if (index == MIXED_VOXEL_EDGE)
            ray = MakeCaseRay(float3(-1.875, -1.125, 1), normalize(float3(-1, 1, 0)), 0, 1);
        if (index == MIXED_VOXEL_CORNER)
            ray = MakeCaseRay(float3(-1.875, -1.125, 0.625), normalize(float3(-1, 1, 1)), 0, 1);
        if (index == MIXED_VOXEL_REVERSE)
            ray = MakeCaseRay(float3(-2.25, 1, 1), -ALONG_WORLD, 0, 1);
        if (index == MIXED_VOXEL_LEAF)
            ray.OriginWorld.x = -1.375;
        if (index == MIXED_VOXEL_INSIDE)
            ray.OriginWorld.y = -0.5;
        if (index == MIXED_VOXEL_CLEAR)
            ray.MaxDistanceWorld = 0.74;
        firstRay = ray;
        operation = MixedQueryOperation::DecodeRecord;
        if (index == MIXED_VOXEL_CLEAR || index == MIXED_VOXEL_BLOCKED)
            operation = MixedQueryOperation::Visibility;
        if (index == MIXED_VOXEL_EXCLUDE)
            operation = MixedQueryOperation::Closest;
        hasFirstQuery = operation != MixedQueryOperation::Visibility;
    }

    const bool isFieldCase = (scene.Representations & SCENE_REPRESENTATION_FIELD) != 0 && index < MIXED_FIELD_COUNT;
    if (isFieldCase == true)
    {
        ray = MakeCaseRay(float3(-2, -4, 0.5), ALONG_WORLD, 0, CASE_FAR_DISTANCE);
        operation = MixedQueryOperation::Closest;
        hasFirstQuery = index == MIXED_FIELD_EXCLUDED || index == MIXED_FIELD_SPAWN_OUTSIDE;
        if (index == MIXED_FIELD_BESIDE)
            ray.OriginWorld.x = -2.601;
        if (index == MIXED_FIELD_GRAZING)
            ray.OriginWorld.x = -2.599;
        if (index == MIXED_FIELD_CORNER)
            ray.OriginWorld = float3(-2.5, -4, 1.35);
        if (index == MIXED_FIELD_INSIDE)
            ray = MakeCaseRay(float3(-2, -2.125, 0.5), -ALONG_WORLD, 0, CASE_FAR_DISTANCE);
        if (index == MIXED_FIELD_FLOOR)
            ray = MakeCaseRay(float3(-2.75, -2.25, 1), float3(0, 0, -1), 0, CASE_FAR_DISTANCE);
        if (index >= MIXED_FIELD_EXHAUSTED && index <= MIXED_FIELD_EXHAUSTED_BLOCKED)
            ray.OriginWorld = float3(0.875, -10, -4.125);
        if (index == MIXED_FIELD_SHEET || index == MIXED_FIELD_SHEET_VISIBILITY)
            ray.OriginWorld = float3(4, -10, -5);
        if (index == MIXED_FIELD_EXHAUSTED_VISIBILITY || index == MIXED_FIELD_SHEET_VISIBILITY)
            ray.MaxDistanceWorld = 8;
        if ((index >= MIXED_FIELD_EXHAUSTED_VISIBILITY && index <= MIXED_FIELD_EXHAUSTED_BLOCKED) ||
            index == MIXED_FIELD_SHEET_VISIBILITY)
            operation = MixedQueryOperation::Visibility;
        if (index == MIXED_FIELD_OUTSIDE || index == MIXED_FIELD_CORRUPT)
        {
            hasFirstQuery = true;
            operation = MixedQueryOperation::DecodeRecord;
        }
        firstRay = ray;
        if (index == MIXED_FIELD_SHADOW_OFFSCREEN || index == MIXED_FIELD_LIT)
        {
            firstRay =
                MakeCaseRay(float3(index == MIXED_FIELD_LIT ? -6 : 6, 0, 0.5), float3(0, 0, -1), 0, CASE_FAR_DISTANCE);
            hasFirstQuery = true;
            operation = MixedQueryOperation::InteractionVisibility;
        }
    }

    SceneInteraction first = (SceneInteraction)0;
    SceneQuery firstStatus = SceneQuery::Miss;
    if (hasFirstQuery == true)
        firstStatus = TraceClosestInteraction(scene, queries, firstRay, first);
    ScenePrimitiveExclusions exclusions = MakeScenePrimitiveExclusions();
    if ((isFieldCase == false && index == MIXED_QUERY_CASE_TIE_EXCLUDED) ||
        (isVoxelCase == true && index == MIXED_VOXEL_EXCLUDE) || (isFieldCase == true && index == MIXED_FIELD_EXCLUDED))
        exclusions = MakeScenePrimitiveExclusions(first.Primitive);
    if (isFieldCase == true && index == MIXED_FIELD_SPAWN_OUTSIDE)
        ray = SpawnInteractionRay(scene, queries, first, -ALONG_WORLD, CASE_FAR_DISTANCE);
    if (index == MIXED_QUERY_CASE_SPAWN_INSIDE || index == MIXED_QUERY_CASE_SPAWN_OUTSIDE)
    {
        const float3 leavingWorld = index == MIXED_QUERY_CASE_SPAWN_INSIDE ? ALONG_WORLD : -ALONG_WORLD;
        ray = SpawnInteractionRay(scene, queries, first, leavingWorld, CASE_FAR_DISTANCE);
    }

    SceneInteraction interaction = (SceneInteraction)0;
    SceneQuery status = SceneQuery::Miss;
    bool isRoundTripEqual = false;
    if (operation == MixedQueryOperation::Closest)
    {
        status = TraceClosestInteraction(scene, queries, ray, exclusions, interaction);
    }
    else if (operation == MixedQueryOperation::Visibility)
    {
        status = TestRayVisibility(scene, queries, ray, exclusions);
    }
    else if (operation == MixedQueryOperation::InteractionVisibility)
    {
        ray = MakeCaseRay(first.PositionWorld, lightDirectionWorld, 0, CASE_FAR_DISTANCE);
        status = TestInteractionVisibility(scene, queries, first, MakeInfiniteLight(lightDirectionWorld), exclusions);
    }
    else if (operation == MixedQueryOperation::V1Closest)
    {
        SurfaceHit hit;
        status = TraceClosest(scene, queries, ray, hit);
    }
    else
    {
        ray = firstRay;
        SceneHitRecord record = EncodeSceneHitRecord(scene, launch.SampleIndex, index, firstStatus, first);
        if (isVoxelCase == true && index == MIXED_VOXEL_CORRUPT)
            record.Payload.w = SCENE_INVALID_INDEX;
        if (isFieldCase == true && index == MIXED_FIELD_CORRUPT)
            record.Payload.x = asuint(asfloat(record.Payload.y) * 2);
        if (index == MIXED_QUERY_CASE_RECORD_PAYLOAD)
            record.Payload.x = asuint(0.5);
        else if (index == MIXED_QUERY_CASE_RECORD_KIND)
            record.Identity.z = 0;
        status = DecodeSceneHitRecord(scene, queries, record, launch.SampleIndex, index, firstRay, interaction);
        isRoundTripEqual =
            status == SceneQuery::Surface && AreScenePrimitivesEqual(interaction.Primitive, first.Primitive) == true &&
            all(asuint(interaction.PositionWorld) == asuint(first.PositionWorld)) == true &&
            all(asuint(interaction.GeometricNormalWorld) == asuint(first.GeometricNormalWorld)) == true &&
            all(asuint(interaction.TexcoordUv) == asuint(first.TexcoordUv)) == true &&
            all(interaction.SourceId == first.SourceId) == true && interaction.MaterialIndex == first.MaterialIndex &&
            interaction.IsFrontFace == first.IsFrontFace &&
            asuint(interaction.DistanceWorld) == asuint(first.DistanceWorld);
    }
    if (index == MIXED_QUERY_CASE_ADAPTER)
    {
        SurfaceHit hit;
        if (TryGetSurfaceHit(scene, queries, interaction, hit) == false)
            status = SceneQuery::Failure;
    }

    MixedQueryCaseRecord result = (MixedQueryCaseRecord)0;
    result.Diagnostics = uint4(uint(status),
                               queries.HasFailed == true ? queries.FailureReason : MIXED_QUERY_NO_FAILURE,
                               queries.SurfaceQueries,
                               queries.VisibilityQueries);
    result.OriginAndMinimumWorld = float4(ray.OriginWorld, ray.MinDistanceWorld);
    result.DirectionAndMaximumWorld = float4(ray.DirectionWorld, ray.MaxDistanceWorld);
    if (interaction.IsValid == true && queries.HasFailed == false)
    {
        SceneHitRecord stored = EncodeSceneHitRecord(scene, launch.SampleIndex, index, status, interaction);
        MaterialSample material = EvaluateInteractionMaterial(scene, queries, interaction);
        result.Header = stored.Header;
        result.Identity = stored.Identity;
        result.Payload = stored.Payload;
        result.Source = uint4(interaction.SourceId, uint(interaction.Primitive.Kind), interaction.IsFrontFace ? 1 : 0);
        result.PositionAndDistanceWorld = float4(interaction.PositionWorld, interaction.DistanceWorld);
        result.NormalAndCosineWorld = float4(interaction.GeometricNormalWorld,
                                             dot(interaction.GeometricNormalWorld, interaction.ShadingNormalWorld));
        result.MaterialColor = float4(material.BaseColor, material.Roughness);
        result.Material =
            uint4(interaction.SourceMaterialIndex, material.IsValid ? 1 : 0, isRoundTripEqual == true ? 1 : 0, 0);
    }
    resources.Records.Store(index, result);
    return float3(0);
}

// The C++ test reads the records; the export only shows that both producers ran.
float3 ResolveMixedQuery(SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         ResolveMixedQueryResources resources)
{
    const uint pixel = launch.PositionPixel.y * launch.ExtentPixel.x + launch.PositionPixel.x;
    const uint count = resources.Paths.GetCount();
    if (count == 0 || resources.Records.GetCount() < MIXED_QUERY_CASE_COUNT)
        return float3(1, 0, 0);
    return resources.Paths.Load(pixel % count).RadianceAndCount.xyz;
}
