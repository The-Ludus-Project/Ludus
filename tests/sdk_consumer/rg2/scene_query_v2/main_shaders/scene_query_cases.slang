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
bool IsRecordCase(uint index)
{
    return (index >= SCENE_QUERY_CASE_RECORD_ROUND_TRIP && index <= SCENE_QUERY_CASE_RECORD_FAILURE) ||
           (index >= SCENE_QUERY_CASE_ENCODE_KIND && index <= SCENE_QUERY_CASE_RECORD_EMPTY_VIEW);
}

// The query a case ends with. Every case reaches each query function through one call site: inlined into the linked
// ray kernel, a call site per case put the SPIR-V kernel over the 2 MiB artifact limit.
enum SceneQueryCaseOperation : uint
{
    None,
    Closest,
    Visibility,
    InteractionVisibility,
    DecodeRecord,
    V1Closest,
    V1Visibility,
};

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

    // Setup: an optional first closest query (by default the covered triangle), then the case's operation.
    SceneContext target = scene;
    Ray firstRay = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
    bool hasFirstQuery = false;
    Ray ray = MakeDownRay(coveredX, 0, 0, wallDistance);
    float3 lightWorld = float3(coveredX, 0, SCENE_QUERY_LIGHT_BELOW_Z);
    SceneQueryCaseOperation operation = SceneQueryCaseOperation::Closest;
    uint queryCount = 1;
    switch (index)
    {
        case SCENE_QUERY_CASE_MASK_COVERED:
        case SCENE_QUERY_CASE_ADAPTER:
        case SCENE_QUERY_CASE_ADAPTER_UNKNOWN:
            break;
        case SCENE_QUERY_CASE_MASK_HOLE:
            ray = MakeDownRay(holeX, 0, 0, wallDistance);
            break;
        case SCENE_QUERY_CASE_TIE:
            ray = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
            break;
        case SCENE_QUERY_CASE_TIE_EXCLUDED:
            ray = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
            firstRay = ray;
            hasFirstQuery = true;
            break;
        case SCENE_QUERY_CASE_MISS:
            ray = MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
            break;
        case SCENE_QUERY_CASE_INTERVAL_INCLUSIVE:
            ray = MakeDownRay(coveredX, 0, 0, maskedDistance);
            break;
        case SCENE_QUERY_CASE_INTERVAL_BELOW:
            ray = MakeDownRay(coveredX, 0, 0, asfloat(asuint(maskedDistance) - 1));
            break;
        case SCENE_QUERY_CASE_INTERVAL_MINIMUM:
            ray = MakeDownRay(coveredX, 0, SCENE_QUERY_PAST_MASK_DISTANCE, wallDistance);
            break;
        case SCENE_QUERY_CASE_SELF:
        case SCENE_QUERY_CASE_SELF_EXCLUDED:
            ray = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
            ray.OriginWorld.z = SCENE_QUERY_MASKED_Z;
            hasFirstQuery = index == SCENE_QUERY_CASE_SELF_EXCLUDED;
            break;
        case SCENE_QUERY_CASE_SPAWN:
        case SCENE_QUERY_CASE_STALE_EXCLUSION:
        case SCENE_QUERY_CASE_UNKNOWN_EXCLUSION:
            hasFirstQuery = true;
            break;
        case SCENE_QUERY_CASE_STALE_INTERACTION:
            hasFirstQuery = true;
            operation = SceneQueryCaseOperation::None;
            break;
        case SCENE_QUERY_CASE_VISIBILITY_CLEAR:
            ray = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_CLEAR_LENGTH);
            operation = SceneQueryCaseOperation::Visibility;
            break;
        case SCENE_QUERY_CASE_VISIBILITY_BLOCKED:
            ray = MakeDownRay(coveredX, 0, 0, maskedDistance);
            operation = SceneQueryCaseOperation::Visibility;
            break;
        case SCENE_QUERY_CASE_VISIBILITY_HOLE:
            ray = MakeDownRay(holeX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE);
            operation = SceneQueryCaseOperation::Visibility;
            break;
        case SCENE_QUERY_CASE_VISIBILITY_EXCLUDED:
            ray = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_PAST_MASK_DISTANCE);
            hasFirstQuery = true;
            operation = SceneQueryCaseOperation::Visibility;
            break;
        case SCENE_QUERY_CASE_INTERACTION_VISIBLE:
            firstRay = MakeDownRay(holeX, 0, 0, wallDistance);
            lightWorld = float3(holeX, 0, SCENE_QUERY_LIGHT_ABOVE_Z);
            hasFirstQuery = true;
            operation = SceneQueryCaseOperation::InteractionVisibility;
            break;
        case SCENE_QUERY_CASE_INTERACTION_BLOCKED:
            hasFirstQuery = true;
            operation = SceneQueryCaseOperation::InteractionVisibility;
            break;
        case SCENE_QUERY_CASE_SURFACE_BUDGET:
            queryCount = queries.MaximumSurfaceQueries + 1;
            break;
        case SCENE_QUERY_CASE_VISIBILITY_BUDGET:
            queryCount = queries.MaximumVisibilityQueries + 1;
            operation = SceneQueryCaseOperation::Visibility;
            break;
        case SCENE_QUERY_CASE_RECORD_MISS:
            firstRay = MakeDownRay(SCENE_QUERY_MISS_X, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
            hasFirstQuery = true;
            operation = SceneQueryCaseOperation::DecodeRecord;
            break;
        case SCENE_QUERY_CASE_V1_MIXED_CLOSEST:
            target.Representations |= SCENE_QUERY_UNKNOWN_VIEW_BIT;
            operation = SceneQueryCaseOperation::V1Closest;
            break;
        case SCENE_QUERY_CASE_V1_MIXED_VISIBILITY:
            target.Representations |= SCENE_QUERY_UNKNOWN_VIEW_BIT;
            operation = SceneQueryCaseOperation::V1Visibility;
            break;
        case SCENE_QUERY_CASE_V2_UNKNOWN_VIEW:
            target.Representations |= SCENE_QUERY_UNKNOWN_VIEW_BIT;
            break;
        case SCENE_QUERY_CASE_EMPTY_VIEW:
            target.Representations = 0;
            break;
        case SCENE_QUERY_CASE_V1_TIE:
            ray = MakeDownRay(0, SCENE_QUERY_TIE_Y, 0, wallDistance);
            operation = SceneQueryCaseOperation::V1Closest;
            break;
        default:
            if (IsRecordCase(index) == true)
            {
                hasFirstQuery = true;
                operation = SceneQueryCaseOperation::DecodeRecord;
            }
            else
            {
                operation = SceneQueryCaseOperation::None;
            }
            break;
    }

    SceneInteraction first = (SceneInteraction)0;
    SceneQuery firstStatus = SceneQuery::Miss;
    if (hasFirstQuery == true)
        firstStatus = TraceClosestInteraction(scene, queries, firstRay, first);

    // Inputs derived from the first interaction.
    ScenePrimitiveExclusions exclusions = MakeScenePrimitiveExclusions();
    if (index == SCENE_QUERY_CASE_TIE_EXCLUDED || index == SCENE_QUERY_CASE_SELF_EXCLUDED ||
        index == SCENE_QUERY_CASE_VISIBILITY_EXCLUDED)
    {
        exclusions = MakeScenePrimitiveExclusions(first.Primitive);
    }
    else if (index == SCENE_QUERY_CASE_STALE_EXCLUSION || index == SCENE_QUERY_CASE_UNKNOWN_EXCLUSION)
    {
        ScenePrimitive excluded = first.Primitive;
        if (index == SCENE_QUERY_CASE_STALE_EXCLUSION)
            excluded.Generation.x ^= 1;
        else
            excluded.Kind = ScenePrimitiveKind(SCENE_QUERY_UNKNOWN_KIND);
        exclusions = MakeScenePrimitiveExclusions(excluded);
    }
    if (index == SCENE_QUERY_CASE_SPAWN || index == SCENE_QUERY_CASE_STALE_INTERACTION)
    {
        SceneInteraction origin = first;
        if (index == SCENE_QUERY_CASE_STALE_INTERACTION)
            origin.Primitive.Generation.x ^= 1;
        Ray spawned = SpawnInteractionRay(scene, queries, origin, DOWN_WORLD, SCENE_QUERY_SPAWN_LENGTH);
        if (index == SCENE_QUERY_CASE_SPAWN)
            ray = spawned;
        else
            status = queries.HasFailed == true ? SceneQuery::Failure : SceneQuery::Surface;
    }
    float3 receiverWorld =
        operation == SceneQueryCaseOperation::InteractionVisibility ? first.PositionWorld : ray.OriginWorld;
    IncidentLightSample light = MakePointLight(receiverWorld, lightWorld);

    SurfaceHit v1Hit = (SurfaceHit)0;
    for (uint query = 0; query < queryCount; ++query)
    {
        if (operation == SceneQueryCaseOperation::Closest)
        {
            status = TraceClosestInteraction(target, queries, ray, exclusions, interaction);
        }
        else if (operation == SceneQueryCaseOperation::Visibility)
        {
            status = TestRayVisibility(target, queries, ray, exclusions);
        }
        else if (operation == SceneQueryCaseOperation::InteractionVisibility)
        {
            status = TestInteractionVisibility(scene, queries, first, light, exclusions);
        }
        else if (operation == SceneQueryCaseOperation::V1Closest)
        {
            status = TraceClosest(target, queries, ray, v1Hit);
        }
        else if (operation == SceneQueryCaseOperation::V1Visibility)
        {
            status = TestVisibility(target, queries, ray.OriginWorld, light);
        }
        else if (operation == SceneQueryCaseOperation::DecodeRecord)
        {
            SceneQuery encoded = index == SCENE_QUERY_CASE_RECORD_FAILURE ? SceneQuery::Failure : firstStatus;
            // Exercise the writer before it packs the codec and view and discards unused payload words.
            SceneContext writer = scene;
            if (index == SCENE_QUERY_CASE_ENCODE_KIND)
                first.Primitive.Kind = ScenePrimitiveKind(SCENE_QUERY_UNKNOWN_KIND);
            else if (index == SCENE_QUERY_CASE_ENCODE_CODEC)
                first.Codec = SceneHitCodec(uint(first.Codec) | (LUDUS_SCENE_HIT_HEADER_CODEC_MASK + 1));
            else if (index == SCENE_QUERY_CASE_ENCODE_PAYLOAD)
                first.Payload.w = 1;
            else if (index == SCENE_QUERY_CASE_ENCODE_GENERATION)
                first.Primitive.Generation.x ^= 1;
            else if (index == SCENE_QUERY_CASE_ENCODE_DISTANCE)
                first.DistanceWorld = -1;
            else if (index == SCENE_QUERY_CASE_ENCODE_VIEW)
                writer.Representations |= LUDUS_SCENE_HIT_HEADER_VIEW_MASK + 1;
            stored = EncodeSceneHitRecord(writer, sampleIndex, index, encoded, first);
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
            else if (index == SCENE_QUERY_CASE_RECORD_EMPTY_VIEW)
            {
                record.Header.x &= ~(LUDUS_SCENE_HIT_HEADER_VIEW_MASK << LUDUS_SCENE_HIT_HEADER_VIEW_SHIFT);
                target.Representations = 0;
            }
            // Decode the record as written for this case after mutating it, the way a later pass would read it.
            Ray readerRay = MakeDownRay(coveredX, 0, 0, SCENE_QUERY_SPAWN_LENGTH);
            status = DecodeSceneHitRecord(target, queries, record, decodeSample, decodeSlot, readerRay, interaction);
            if (index == SCENE_QUERY_CASE_RECORD_ROUND_TRIP && status == SceneQuery::Surface)
            {
                // The reader's ray is the producer's, so the whole interaction must survive the record.
                interaction.IncomingRay = first.IncomingRay;
                extra.x |= AreInteractionsEqual(interaction, first) == true ? SCENE_QUERY_FLAG_ROUND_TRIP_EQUAL : 0;
            }
        }
    }

    if (index == SCENE_QUERY_CASE_ADAPTER || index == SCENE_QUERY_CASE_ADAPTER_UNKNOWN)
    {
        SceneInteraction adapted = interaction;
        if (index == SCENE_QUERY_CASE_ADAPTER_UNKNOWN)
            adapted.Primitive.Kind = ScenePrimitiveKind(SCENE_QUERY_UNKNOWN_KIND);
        SurfaceHit hit;
        bool hasHit = TryGetSurfaceHit(scene, queries, adapted, hit);
        if (index == SCENE_QUERY_CASE_ADAPTER_UNKNOWN && hasHit == false)
        {
            status = SceneQuery::Failure;
        }
        else if (index == SCENE_QUERY_CASE_ADAPTER && hasHit == true)
        {
            float3 awayWorld = -DOWN_WORLD;
            MaterialSample adaptedMaterial = EvaluateInteractionMaterial(scene, queries, interaction);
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
            extra.x |= adaptedMaterial.IsValid == true && direct.IsValid == true &&
                               all(adaptedMaterial.BaseColor == direct.BaseColor) == true &&
                               all(adaptedMaterial.ShadingNormalWorld == direct.ShadingNormalWorld) == true
                           ? SCENE_QUERY_FLAG_ADAPTER_MATERIAL
                           : 0;
            extra.x |= all(adaptedEmission == directEmission) == true ? SCENE_QUERY_FLAG_ADAPTER_EMISSION : 0;
            extra.x |= hasTriangle == true && triangleIndex == hit.TriangleIndex &&
                               all(asuint(barycentric) == asuint(hit.Barycentric)) == true
                           ? SCENE_QUERY_FLAG_TRIANGLE_ACCESS
                           : 0;
        }
    }
    if (index == SCENE_QUERY_CASE_V1_TIE)
    {
        extra.y = v1Hit.TriangleIndex;
        extra.z = v1Hit.SourceId.x;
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
