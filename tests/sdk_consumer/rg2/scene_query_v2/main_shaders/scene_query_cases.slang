#include "scene_query_cases.h"
#include "scene_query_record.slang"

// Scene query v2 parity fixture: one buffer work item per case of scene_query_cases.h. Each case runs on its own copy
// of the invocation's query state, so its failure and query counts are its own, and records them with the encoded
// interaction for the CPU oracle comparison.

static const float3 DOWN_WORLD = float3(0, 0, -1);

Ray MakeDownRay(float x, float y, float minimumWorld, float maximumWorld)
{
    Ray ray;
    ray.OriginWorld = float3(x, y, SCENE_QUERY_RAY_TOP_Z);
    ray.DirectionWorld = DOWN_WORLD;
    ray.MinDistanceWorld = minimumWorld;
    ray.MaxDistanceWorld = maximumWorld;
    return ray;
}
// The covered triangle's interaction; charges one surface query.
SceneInteraction TraceCovered(SceneContext scene, inout RayQueryContext queries)
{
    SceneInteraction interaction;
    TraceClosestInteraction(scene,
                            queries,
                            MakeDownRay(SCENE_QUERY_COVERED_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH),
                            interaction);
    return interaction;
}
IncidentLightSample MakePointLight(float3 receiverWorld, float3 lightWorld)
{
    IncidentLightSample light = (IncidentLightSample)0;
    light.TriangleIndex = SCENE_INVALID_INDEX;
    light.PositionWorld = lightWorld;
    light.DirectionWorld = normalize(lightWorld - receiverWorld);
    light.HasFiniteEndpoint = true;
    light.HasSample = true;
    return light;
}
bool AreInteractionsEqual(SceneInteraction first, SceneInteraction second)
{
    return AreScenePrimitivesEqual(first.Primitive, second.Primitive) == true &&
           asuint(first.DistanceWorld) == asuint(second.DistanceWorld) &&
           all(asuint(first.PositionWorld) == asuint(second.PositionWorld)) == true &&
           all(asuint(first.GeometricNormalWorld) == asuint(second.GeometricNormalWorld)) == true &&
           all(first.Payload == second.Payload) == true && all(first.SourceId == second.SourceId) == true &&
           first.FeatureKey == second.FeatureKey && first.IsFrontFace == second.IsFrontFace &&
           first.MaterialIndex == second.MaterialIndex && first.Codec == second.Codec;
}
// Decode record as written for this case after mutating it, the way a later pass would read it.
SceneQuery DecodeCase(SceneContext scene,
                      inout RayQueryContext queries,
                      SceneHitRecord record,
                      uint sampleIndex,
                      uint slot,
                      out SceneInteraction outInteraction)
{
    return DecodeSceneHitRecord(scene,
                                queries,
                                record,
                                sampleIndex,
                                slot,
                                MakeDownRay(SCENE_QUERY_COVERED_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH),
                                outInteraction);
}

float3 RunSceneQueryCases(SceneContext scene,
                          RayLaunch launch,
                          inout RayQueryContext invocationQueries,
                          RunSceneQueryCasesResources resources)
{
    uint index = launch.WorkItemIndex;
    if (index >= SCENE_QUERY_CASE_COUNT || index >= resources.Records.GetCount())
        return float3(0);
    RayQueryContext queries = invocationQueries;
    SceneInteraction interaction = (SceneInteraction)0;
    SceneQuery status = SceneQuery::Miss;
    uint4 extra = uint4(0);
    SceneHitRecord stored = (SceneHitRecord)0;
    bool hasStoredRecord = false;
    uint sampleIndex = launch.SampleIndex;
    float coveredX = SCENE_QUERY_COVERED_X;
    float holeX = SCENE_QUERY_HOLE_X;
    float wallDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_WALL_Z;
    float maskedDistance = SCENE_QUERY_RAY_TOP_Z - SCENE_QUERY_MASKED_Z;
    switch (index)
    {
        case SCENE_QUERY_CASE_MASK_COVERED:
            status = TraceClosestInteraction(scene, queries, MakeDownRay(coveredX, 0, 0, wallDistance), interaction);
            break;
        case SCENE_QUERY_CASE_MASK_HOLE:
            status = TraceClosestInteraction(scene, queries, MakeDownRay(holeX, 0, 0, wallDistance), interaction);
            break;
        case SCENE_QUERY_CASE_TIE:
            status = TraceClosestInteraction(scene,
                                             queries,
                                             MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance),
                                             interaction);
            break;
        case SCENE_QUERY_CASE_TIE_EXCLUDED: {
            Ray ray = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
            SceneInteraction winner;
            TraceClosestInteraction(scene, queries, ray, winner);
            status = TraceClosestInteraction(scene,
                                             queries,
                                             ray,
                                             MakeScenePrimitiveExclusions(winner.Primitive),
                                             interaction);
            break;
        }
        case SCENE_QUERY_CASE_MISS:
            status = TraceClosestInteraction(scene,
                                             queries,
                                             MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH),
                                             interaction);
            break;
        case SCENE_QUERY_CASE_INTERVAL_INCLUSIVE:
            status = TraceClosestInteraction(scene, queries, MakeDownRay(coveredX, 0, 0, maskedDistance), interaction);
            break;
        case SCENE_QUERY_CASE_INTERVAL_BELOW:
            status = TraceClosestInteraction(scene,
                                             queries,
                                             MakeDownRay(coveredX, 0, 0, asfloat(asuint(maskedDistance) - 1)),
                                             interaction);
            break;
        case SCENE_QUERY_CASE_INTERVAL_MINIMUM:
            status = TraceClosestInteraction(scene,
                                             queries,
                                             MakeDownRay(coveredX, 0, SCENE_QUERY_PAST_MASK_DISTANCE, wallDistance),
                                             interaction);
            break;
        case SCENE_QUERY_CASE_SELF:
        case SCENE_QUERY_CASE_SELF_EXCLUDED: {
            Ray ray = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
            ray.OriginWorld.z = SCENE_QUERY_MASKED_Z;
            ScenePrimitiveExclusions exclusions = MakeScenePrimitiveExclusions();
            if (index == SCENE_QUERY_CASE_SELF_EXCLUDED)
                exclusions = MakeScenePrimitiveExclusions(TraceCovered(scene, queries).Primitive);
            status = TraceClosestInteraction(scene, queries, ray, exclusions, interaction);
            break;
        }
        case SCENE_QUERY_CASE_SPAWN: {
            SceneInteraction covered = TraceCovered(scene, queries);
            Ray ray = SpawnInteractionRay(scene, queries, covered, DOWN_WORLD, SCENE_QUERY_SPAWN_LENGTH);
            status = TraceClosestInteraction(scene, queries, ray, interaction);
            break;
        }
        case SCENE_QUERY_CASE_VISIBILITY_CLEAR:
            status = TestRayVisibility(scene,
                                       queries,
                                       MakeDownRay(coveredX, 0, 0, SCENE_QUERY_CLEAR_LENGTH),
                                       MakeScenePrimitiveExclusions());
            break;
        case SCENE_QUERY_CASE_VISIBILITY_BLOCKED:
            status = TestRayVisibility(scene,
                                       queries,
                                       MakeDownRay(coveredX, 0, 0, maskedDistance),
                                       MakeScenePrimitiveExclusions());
            break;
        case SCENE_QUERY_CASE_VISIBILITY_HOLE:
            status = TestRayVisibility(scene,
                                       queries,
                                       MakeDownRay(holeX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE),
                                       MakeScenePrimitiveExclusions());
            break;
        case SCENE_QUERY_CASE_VISIBILITY_EXCLUDED: {
            ScenePrimitiveExclusions exclusions = MakeScenePrimitiveExclusions(TraceCovered(scene, queries).Primitive);
            status = TestRayVisibility(scene,
                                       queries,
                                       MakeDownRay(coveredX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE),
                                       exclusions);
            break;
        }
        case SCENE_QUERY_CASE_INTERACTION_VISIBLE: {
            SceneInteraction wall;
            TraceClosestInteraction(scene, queries, MakeDownRay(holeX, 0, 0, wallDistance), wall);
            IncidentLightSample light = MakePointLight(wall.PositionWorld, float3(holeX, 0, SCENE_QUERY_LIGHT_ABOVE_Z));
            status = TestInteractionVisibility(scene, queries, wall, light, MakeScenePrimitiveExclusions());
            break;
        }
        case SCENE_QUERY_CASE_INTERACTION_BLOCKED: {
            SceneInteraction covered = TraceCovered(scene, queries);
            IncidentLightSample light =
                MakePointLight(covered.PositionWorld, float3(coveredX, 0, SCENE_QUERY_LIGHT_BELOW_Z));
            status = TestInteractionVisibility(scene, queries, covered, light, MakeScenePrimitiveExclusions());
            break;
        }
        case SCENE_QUERY_CASE_SURFACE_BUDGET:
            for (uint query = 0; query <= queries.MaximumSurfaceQueries; ++query)
                status =
                    TraceClosestInteraction(scene, queries, MakeDownRay(coveredX, 0, 0, wallDistance), interaction);
            break;
        case SCENE_QUERY_CASE_VISIBILITY_BUDGET:
            for (uint query = 0; query <= queries.MaximumVisibilityQueries; ++query)
                status = TestRayVisibility(scene,
                                           queries,
                                           MakeDownRay(coveredX, 0, 0, wallDistance),
                                           MakeScenePrimitiveExclusions());
            break;
        case SCENE_QUERY_CASE_RECORD_MISS: {
            SceneInteraction missed;
            SceneQuery traced = TraceClosestInteraction(scene,
                                                        queries,
                                                        MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH),
                                                        missed);
            stored = EncodeSceneHitRecord(scene, sampleIndex, index, traced, missed);
            hasStoredRecord = true;
            status = DecodeCase(scene, queries, stored, sampleIndex, index, interaction);
            break;
        }
        case SCENE_QUERY_CASE_RECORD_ROUND_TRIP:
        case SCENE_QUERY_CASE_RECORD_GENERATION:
        case SCENE_QUERY_CASE_RECORD_SAMPLE:
        case SCENE_QUERY_CASE_RECORD_SLOT:
        case SCENE_QUERY_CASE_RECORD_ZERO:
        case SCENE_QUERY_CASE_RECORD_CODEC:
        case SCENE_QUERY_CASE_RECORD_PAYLOAD_COUNT:
        case SCENE_QUERY_CASE_RECORD_PAYLOAD_WORD:
        case SCENE_QUERY_CASE_RECORD_BARYCENTRIC:
        case SCENE_QUERY_CASE_RECORD_RESERVED:
        case SCENE_QUERY_CASE_RECORD_PRIMITIVE:
        case SCENE_QUERY_CASE_RECORD_INSTANCE:
        case SCENE_QUERY_CASE_RECORD_FAILURE: {
            SceneInteraction covered = TraceCovered(scene, queries);
            SceneQuery encoded = index == SCENE_QUERY_CASE_RECORD_FAILURE ? SceneQuery::Failure : SceneQuery::Surface;
            stored = EncodeSceneHitRecord(scene, sampleIndex, index, encoded, covered);
            hasStoredRecord = true;
            // Round trip through the graph buffer, as a later pass reads it.
            SceneQueryCaseRecord row = (SceneQueryCaseRecord)0;
            row.Header = stored.Header;
            row.Identity = stored.Identity;
            row.Payload = stored.Payload;
            resources.Records.Store(index, row);
            SceneQueryCaseRecord loaded = resources.Records.Load(index);
            SceneHitRecord record;
            record.Header = loaded.Header;
            record.Identity = loaded.Identity;
            record.Payload = loaded.Payload;
            uint decodeSample = sampleIndex;
            uint decodeSlot = index;
            if (index == SCENE_QUERY_CASE_RECORD_GENERATION)
                record.Header.y ^= 1;
            else if (index == SCENE_QUERY_CASE_RECORD_SAMPLE)
                decodeSample += 1;
            else if (index == SCENE_QUERY_CASE_RECORD_SLOT)
                decodeSlot += 1;
            else if (index == SCENE_QUERY_CASE_RECORD_ZERO)
                record = (SceneHitRecord)0;
            else if (index == SCENE_QUERY_CASE_RECORD_CODEC)
                record.Header.x =
                    (record.Header.x & ~(LUDUS_SCENE_HIT_HEADER_CODEC_MASK << LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT)) |
                    (SCENE_QUERY_UNKNOWN_CODEC << LUDUS_SCENE_HIT_HEADER_CODEC_SHIFT);
            else if (index == SCENE_QUERY_CASE_RECORD_PAYLOAD_COUNT)
                record.Header.x += 1 << LUDUS_SCENE_HIT_HEADER_PAYLOAD_SHIFT;
            else if (index == SCENE_QUERY_CASE_RECORD_PAYLOAD_WORD)
                record.Payload.z = 1;
            else if (index == SCENE_QUERY_CASE_RECORD_BARYCENTRIC)
                record.Payload.x = asuint(2.0);
            else if (index == SCENE_QUERY_CASE_RECORD_RESERVED)
                record.Header.x |= LUDUS_SCENE_HIT_HEADER_RESERVED_BITS & ~(LUDUS_SCENE_HIT_HEADER_RESERVED_BITS - 1);
            else if (index == SCENE_QUERY_CASE_RECORD_PRIMITIVE)
                record.Identity.z = SCENE_INVALID_INDEX - 1;
            else if (index == SCENE_QUERY_CASE_RECORD_INSTANCE)
                record.Identity.y += 1;
            status = DecodeCase(scene, queries, record, decodeSample, decodeSlot, interaction);
            if (index == SCENE_QUERY_CASE_RECORD_ROUND_TRIP && status == SceneQuery::Surface)
            {
                // The reader's ray is the producer's, so the whole interaction must survive the record.
                interaction.IncomingRay = covered.IncomingRay;
                extra.x |= AreInteractionsEqual(interaction, covered) == true ? SCENE_QUERY_FLAG_ROUND_TRIP_EQUAL : 0;
            }
            break;
        }
        case SCENE_QUERY_CASE_STALE_EXCLUSION:
        case SCENE_QUERY_CASE_UNKNOWN_EXCLUSION: {
            SceneInteraction covered = TraceCovered(scene, queries);
            ScenePrimitive excluded = covered.Primitive;
            if (index == SCENE_QUERY_CASE_STALE_EXCLUSION)
                excluded.Generation.x ^= 1;
            else
                excluded.Kind = ScenePrimitiveKind(SCENE_QUERY_UNKNOWN_KIND);
            status = TraceClosestInteraction(scene,
                                             queries,
                                             MakeDownRay(coveredX, 0, 0, wallDistance),
                                             MakeScenePrimitiveExclusions(excluded),
                                             interaction);
            break;
        }
        case SCENE_QUERY_CASE_STALE_INTERACTION: {
            SceneInteraction covered = TraceCovered(scene, queries);
            covered.Primitive.Generation.x ^= 1;
            SpawnInteractionRay(scene, queries, covered, DOWN_WORLD, SCENE_QUERY_SPAWN_LENGTH);
            status = queries.HasFailed == true ? SceneQuery::Failure : SceneQuery::Surface;
            break;
        }
        case SCENE_QUERY_CASE_ADAPTER: {
            status = TraceClosestInteraction(scene, queries, MakeDownRay(coveredX, 0, 0, wallDistance), interaction);
            SurfaceHit hit;
            if (TryGetSurfaceHit(scene, queries, interaction, hit) == true)
            {
                float3 awayWorld = -DOWN_WORLD;
                MaterialSample adapted = EvaluateInteractionMaterial(scene, queries, interaction);
                MaterialSample direct = EvaluateMaterial(scene, hit);
                float3 adaptedEmission = EvaluateInteractionEmission(scene, queries, interaction, awayWorld);
                float3 directEmission = EvaluateEmission(scene, hit, awayWorld);
                uint triangleIndex;
                float2 barycentric;
                bool hasTriangle = TryGetInteractionTriangle(scene, interaction, triangleIndex, barycentric);
                extra.x |= hit.TriangleIndex == interaction.Primitive.PrimitiveIndex &&
                                   hit.InstanceIndex == interaction.Primitive.InstanceIndex &&
                                   hit.DistanceWorld == interaction.DistanceWorld
                               ? SCENE_QUERY_FLAG_ADAPTER_TRIANGLE
                               : 0;
                extra.x |= adapted.IsValid == true && direct.IsValid == true &&
                                   all(adapted.BaseColor == direct.BaseColor) == true &&
                                   all(adapted.ShadingNormalWorld == direct.ShadingNormalWorld) == true
                               ? SCENE_QUERY_FLAG_ADAPTER_MATERIAL
                               : 0;
                extra.x |= all(adaptedEmission == directEmission) == true ? SCENE_QUERY_FLAG_ADAPTER_EMISSION : 0;
                extra.x |= hasTriangle == true && triangleIndex == hit.TriangleIndex &&
                                   all(asuint(barycentric) == asuint(hit.Barycentric)) == true
                               ? SCENE_QUERY_FLAG_TRIANGLE_ACCESS
                               : 0;
            }
            break;
        }
        case SCENE_QUERY_CASE_ADAPTER_UNKNOWN: {
            status = TraceClosestInteraction(scene, queries, MakeDownRay(coveredX, 0, 0, wallDistance), interaction);
            SceneInteraction unknown = interaction;
            unknown.Primitive.Kind = ScenePrimitiveKind(SCENE_QUERY_UNKNOWN_KIND);
            SurfaceHit hit;
            if (TryGetSurfaceHit(scene, queries, unknown, hit) == false)
                status = SceneQuery::Failure;
            break;
        }
        case SCENE_QUERY_CASE_V1_MIXED_CLOSEST:
        case SCENE_QUERY_CASE_V1_MIXED_VISIBILITY:
        case SCENE_QUERY_CASE_V2_UNKNOWN_VIEW: {
            SceneContext mixed = scene;
            mixed.Representations |= SCENE_QUERY_UNKNOWN_VIEW_BIT;
            Ray ray = MakeDownRay(coveredX, 0, 0, wallDistance);
            if (index == SCENE_QUERY_CASE_V1_MIXED_CLOSEST)
            {
                SurfaceHit hit;
                status = TraceClosest(mixed, queries, ray, hit);
            }
            else if (index == SCENE_QUERY_CASE_V1_MIXED_VISIBILITY)
            {
                float3 lightWorld = float3(coveredX, 0, SCENE_QUERY_LIGHT_BELOW_Z);
                status = TestVisibility(mixed, queries, ray.OriginWorld, MakePointLight(ray.OriginWorld, lightWorld));
            }
            else
            {
                status = TraceClosestInteraction(mixed, queries, ray, interaction);
            }
            break;
        }
        case SCENE_QUERY_CASE_EMPTY_VIEW: {
            SceneContext empty = scene;
            empty.Representations = 0;
            status = TraceClosestInteraction(empty, queries, MakeDownRay(coveredX, 0, 0, wallDistance), interaction);
            break;
        }
        case SCENE_QUERY_CASE_V1_TIE: {
            SurfaceHit hit;
            status = TraceClosest(scene, queries, MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance), hit);
            extra.y = hit.TriangleIndex;
            extra.z = hit.SourceId.x;
            break;
        }
        default:
            break;
    }
    if (hasStoredRecord == false)
        stored = EncodeSceneHitRecord(scene, sampleIndex, index, status, interaction);
    SceneQueryCaseRecord result;
    result.Diagnostics = uint4(uint(status),
                               queries.HasFailed == true ? queries.FailureReason : SCENE_QUERY_NO_FAILURE,
                               queries.SurfaceQueries,
                               queries.VisibilityQueries);
    result.Header = stored.Header;
    result.Identity = stored.Identity;
    result.Payload = stored.Payload;
    result.Extra = extra;
    resources.Records.Store(index, result);
    return float3(0);
}

// The C++ test reads the records; the export only shows that every case ran.
float3 ResolveSceneQueryCases(SceneContext scene,
                              RayLaunch launch,
                              inout RayQueryContext queries,
                              ResolveSceneQueryCasesResources resources)
{
    bool hasEveryCase = resources.Records.GetCount() >= SCENE_QUERY_CASE_COUNT;
    for (uint index = 0; index < SCENE_QUERY_CASE_COUNT && hasEveryCase == true; ++index)
        hasEveryCase = resources.Records.Load(index).Header.w == launch.SampleIndex;
    return hasEveryCase == true ? float3(0, 1, 0) : float3(1, 0, 0);
}
