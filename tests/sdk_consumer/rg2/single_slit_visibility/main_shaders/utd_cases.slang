#include "single_slit_cases.luslh"
#include "utd_record.slang"

// Single-slit UTD diffraction regression (issue 3943).
// Reconstructs the wall with LoadVisibilitySurface, keeps the shipped point light S fixed,
// finds both knife edges of the 5 cm slit in the packed scene, checks EdgeHit construction,
// traces direct S-R and both edges' incident (S-Q) and sensor (Q-R) legs explicitly, and
// fails explicitly on any query failure without substituting shadow.

struct SingleSlitKnifeEdge
{
    uint SeedTriangleIndex;
    uint BeginCorner;
    uint EndCorner;
    uint OppositeCorner;
    bool IsFound;
};

// Find the long vertical knife edge on `sourceId` at x = expectedXWorld in the z = 0 screen plane.
// The aperture expands each side sheet into two triangles; exactly one triangle carries the full
// vertical edge between y = -1.5 and y = +1.5 at x = expectedXWorld.
SingleSlitKnifeEdge FindKnifeEdge(SceneContext scene, uint sourceId, float expectedXWorld)
{
    SingleSlitKnifeEdge result = (SingleSlitKnifeEdge)0;
    uint count = GetSceneInfo(scene).TriangleCount;
    static const float EDGE_X_TOLERANCE_WORLD = 0.0001f;
    static const float EDGE_SPAN_MIN_WORLD = 2.0f;
    for (uint index = 0; index < count; ++index)
    {
        SurfaceHit sample = GetSurfaceHit(scene, index, float2(0));
        if (sample.SourceId.x != sourceId)
        {
            continue;
        }
        TriangleData triangle = GetTriangle(scene, index);
        float3 corners[3];
        corners[0] = triangle.Position0World;
        corners[1] = triangle.Position1World;
        corners[2] = triangle.Position2World;
        uint onLine[3];
        uint onLineCount = 0;
        uint opposite = 0;
        for (uint corner = 0; corner < 3; ++corner)
        {
            if (abs(corners[corner].x - expectedXWorld) < EDGE_X_TOLERANCE_WORLD)
            {
                onLine[onLineCount] = corner;
                ++onLineCount;
            }
            else
            {
                opposite = corner;
            }
        }
        if (onLineCount == 2)
        {
            float span = abs(corners[onLine[1]].y - corners[onLine[0]].y);
            if (span > EDGE_SPAN_MIN_WORLD)
            {
                result.SeedTriangleIndex = index;
                result.BeginCorner = onLine[0];
                result.EndCorner = onLine[1];
                result.OppositeCorner = opposite;
                result.IsFound = true;
                return result;
            }
        }
    }
    return result;
}

float3 GetTriangleCorner(TriangleData triangle, uint corner)
{
    if (corner == 0)
    {
        return triangle.Position0World;
    }
    if (corner == 1)
    {
        return triangle.Position1World;
    }
    return triangle.Position2World;
}

IncidentLightSample MakeSingleSlitPointLight()
{
    IncidentLightSample light = (IncidentLightSample)0;
    light.TriangleIndex = SCENE_INVALID_INDEX;
    light.PositionWorld = float3(SINGLE_SLIT_LIGHT_X, SINGLE_SLIT_LIGHT_Y, SINGLE_SLIT_LIGHT_Z);
    light.HasFiniteEndpoint = true;
    light.HasSample = true;
    return light;
}

void RecordFirstFailure(bool isFailed, uint reason, inout bool inoutAnyFailed, inout uint inoutFirstReason)
{
    if (isFailed == true && inoutAnyFailed == false)
    {
        inoutAnyFailed = true;
        inoutFirstReason = reason;
    }
}

float GetOffsetVariant(uint variant)
{
    if (variant == 1)
    {
        return SINGLE_SLIT_OFFSET_1_WORLD;
    }
    if (variant == 2)
    {
        return SINGLE_SLIT_OFFSET_2_WORLD;
    }
    if (variant == 3)
    {
        return SINGLE_SLIT_OFFSET_3_WORLD;
    }
    return SINGLE_SLIT_OFFSET_0_WORLD;
}

float3 RunSingleSlitUtd(SceneContext scene,
                        RayLaunch launch,
                        inout RayQueryContext queries,
                        RunSingleSlitUtdResources resources)
{
    if (launch.PositionPixel.y != SINGLE_SLIT_SENSOR_ROW || launch.PositionPixel.x >= SINGLE_SLIT_WIDTH)
    {
        return float3(0);
    }
    uint column = launch.PositionPixel.x;
    SingleSlitUtdRecord record = (SingleSlitUtdRecord)0;
    SurfaceHit receiver;
    SceneQuery loadStatus = LoadVisibilitySurface(scene, launch, queries, receiver);
    if (loadStatus != SceneQuery::Surface)
    {
        record.Status =
            uint4(uint(SceneQuery::Failure), uint(loadStatus), uint(WaveQuery::Invalid), uint(WaveQuery::Invalid));
        record.Failure = uint4(1, queries.FailureReason, 0, 0);
        record.Flags = uint4(0, 0, column + 1, 0);
        resources.UtdRecords.Store(column, record);
        return float3(0);
    }

    IncidentLightSample light = MakeSingleSlitPointLight();
    bool anyFailed = false;
    uint firstReason = 0;

    // Direct S-R leg (surface receiver, no edge exclusions).
    RayQueryContext directQueries = queries;
    uint directBefore = directQueries.VisibilityQueries;
    SceneQuery directQuery = TestVisibility(scene, directQueries, receiver, light);
    uint directCharge = directQueries.VisibilityQueries - directBefore;
    RecordFirstFailure(directQuery == SceneQuery::Failure || directQueries.HasFailed == true,
                       directQueries.FailureReason,
                       anyFailed,
                       firstReason);

    SingleSlitKnifeEdge leftKnife =
        FindKnifeEdge(scene, SINGLE_SLIT_SOURCE_LEFT_SCREEN, -SINGLE_SLIT_HALF_OPENING_WORLD);
    SingleSlitKnifeEdge rightKnife =
        FindKnifeEdge(scene, SINGLE_SLIT_SOURCE_RIGHT_SCREEN, SINGLE_SLIT_HALF_OPENING_WORLD);

    WaveQuery leftMakeStatus = WaveQuery::Invalid;
    WaveQuery rightMakeStatus = WaveQuery::Invalid;
    SceneQuery leftIncidentQuery = SceneQuery::Failure;
    SceneQuery leftSensorQuery = SceneQuery::Failure;
    SceneQuery rightIncidentQuery = SceneQuery::Failure;
    SceneQuery rightSensorQuery = SceneQuery::Failure;
    bool leftIsDiffracting = false;
    bool rightIsDiffracting = false;
    float2 leftFieldValue = float2(0);
    float2 rightFieldValue = float2(0);
    float3 leftPointWorld = float3(0);
    float3 rightPointWorld = float3(0);
    uint edgeCharge = 0;

    uint edgeBefore = queries.VisibilityQueries;

    if (leftKnife.IsFound == true)
    {
        TriangleData triangle = GetTriangle(scene, leftKnife.SeedTriangleIndex);
        UtdEdge edge;
        if (TryMakeUtdEdge(GetTriangleCorner(triangle, leftKnife.BeginCorner),
                           GetTriangleCorner(triangle, leftKnife.EndCorner),
                           GetTriangleCorner(triangle, leftKnife.OppositeCorner),
                           float3(0),
                           1,
                           edge) == true)
        {
            UtdEdgeField field =
                EvaluateUtdEdgeField(edge, light.PositionWorld, receiver.PositionWorld, SINGLE_SLIT_WAVELENGTH_WORLD);
            leftIsDiffracting = field.IsDiffracting;
            leftFieldValue = field.Field;
            leftPointWorld = field.PointWorld;
            if (field.IsDiffracting == true)
            {
                EdgeHit edgeHit;
                leftMakeStatus = MakeEdgeHit(scene,
                                             leftKnife.SeedTriangleIndex,
                                             leftKnife.BeginCorner,
                                             leftKnife.EndCorner,
                                             field.PointWorld,
                                             edgeHit);
                if (leftMakeStatus == WaveQuery::Ready)
                {
                    RayQueryContext incidentContext = queries;
                    leftIncidentQuery = TestVisibility(scene, incidentContext, edgeHit, light);
                    edgeCharge += incidentContext.VisibilityQueries - edgeBefore;
                    RecordFirstFailure(leftIncidentQuery == SceneQuery::Failure || incidentContext.HasFailed == true,
                                       incidentContext.FailureReason,
                                       anyFailed,
                                       firstReason);

                    RayQueryContext sensorContext = queries;
                    leftSensorQuery = TestVisibilityToEdge(scene, sensorContext, receiver, edgeHit);
                    edgeCharge += sensorContext.VisibilityQueries - edgeBefore;
                    RecordFirstFailure(leftSensorQuery == SceneQuery::Failure || sensorContext.HasFailed == true,
                                       sensorContext.FailureReason,
                                       anyFailed,
                                       firstReason);
                }
            }
        }
    }

    if (rightKnife.IsFound == true)
    {
        TriangleData triangle = GetTriangle(scene, rightKnife.SeedTriangleIndex);
        UtdEdge edge;
        if (TryMakeUtdEdge(GetTriangleCorner(triangle, rightKnife.BeginCorner),
                           GetTriangleCorner(triangle, rightKnife.EndCorner),
                           GetTriangleCorner(triangle, rightKnife.OppositeCorner),
                           float3(0),
                           1,
                           edge) == true)
        {
            UtdEdgeField field =
                EvaluateUtdEdgeField(edge, light.PositionWorld, receiver.PositionWorld, SINGLE_SLIT_WAVELENGTH_WORLD);
            rightIsDiffracting = field.IsDiffracting;
            rightFieldValue = field.Field;
            rightPointWorld = field.PointWorld;
            if (field.IsDiffracting == true)
            {
                EdgeHit edgeHit;
                rightMakeStatus = MakeEdgeHit(scene,
                                              rightKnife.SeedTriangleIndex,
                                              rightKnife.BeginCorner,
                                              rightKnife.EndCorner,
                                              field.PointWorld,
                                              edgeHit);
                if (rightMakeStatus == WaveQuery::Ready)
                {
                    RayQueryContext incidentContext = queries;
                    rightIncidentQuery = TestVisibility(scene, incidentContext, edgeHit, light);
                    edgeCharge += incidentContext.VisibilityQueries - edgeBefore;
                    RecordFirstFailure(rightIncidentQuery == SceneQuery::Failure || incidentContext.HasFailed == true,
                                       incidentContext.FailureReason,
                                       anyFailed,
                                       firstReason);

                    RayQueryContext sensorContext = queries;
                    rightSensorQuery = TestVisibilityToEdge(scene, sensorContext, receiver, edgeHit);
                    edgeCharge += sensorContext.VisibilityQueries - edgeBefore;
                    RecordFirstFailure(rightSensorQuery == SceneQuery::Failure || sensorContext.HasFailed == true,
                                       sensorContext.FailureReason,
                                       anyFailed,
                                       firstReason);
                }
            }
        }
    }

    // Never treat query failure as shadow or substitute for visibility.
    float2 totalField = float2(0);
    float totalPower = 0;
    if (anyFailed == false)
    {
        WaveConnectionField connection = BeginWaveConnectionField(light.PositionWorld,
                                                                  receiver.PositionWorld,
                                                                  SINGLE_SLIT_WAVELENGTH_WORLD,
                                                                  directQuery == SceneQuery::Miss);
        if (leftIsDiffracting == true && leftMakeStatus == WaveQuery::Ready && leftIncidentQuery == SceneQuery::Miss &&
            leftSensorQuery == SceneQuery::Miss)
        {
            connection.Field += leftFieldValue;
            ++connection.DiffractingEdgeCount;
        }
        if (rightIsDiffracting == true && rightMakeStatus == WaveQuery::Ready &&
            rightIncidentQuery == SceneQuery::Miss && rightSensorQuery == SceneQuery::Miss)
        {
            connection.Field += rightFieldValue;
            ++connection.DiffractingEdgeCount;
        }
        totalField = connection.Field;
        totalPower = GetWaveConnectionPower(connection);
    }

    record.Legs = uint4(uint(directQuery), uint(leftIncidentQuery), uint(leftSensorQuery), uint(rightIncidentQuery));
    record.Status = uint4(uint(rightSensorQuery), uint(loadStatus), uint(leftMakeStatus), uint(rightMakeStatus));
    record.Failure = uint4(anyFailed == true ? 1 : 0, firstReason, directCharge, edgeCharge);
    record.Flags = uint4(leftIsDiffracting == true ? 1 : 0, rightIsDiffracting == true ? 1 : 0, column + 1, 0);
    record.LeftField = float4(leftFieldValue, 0, 0);
    record.RightField = float4(rightFieldValue, totalField);
    record.PowerAndReceiver = float4(totalPower, receiver.PositionWorld);
    record.LeftPoint = float4(leftPointWorld, leftMakeStatus == WaveQuery::Ready ? 1.0f : 0.0f);
    record.RightPoint = float4(rightPointWorld, rightMakeStatus == WaveQuery::Ready ? 1.0f : 0.0f);
    resources.UtdRecords.Store(column, record);
    return float3(0);
}

// Combined offset-invariance and explicit failure checks (keeps graph <= 16 ray programs across Bvh/Loop/Native).
float3 RunSingleSlitChecks(SceneContext scene,
                           RayLaunch launch,
                           inout RayQueryContext queries,
                           RunSingleSlitChecksResources resources)
{
    if (launch.PositionPixel.y != SINGLE_SLIT_SENSOR_ROW || launch.PositionPixel.x >= SINGLE_SLIT_WIDTH)
    {
        return float3(0, 1, 0);
    }
    uint column = launch.PositionPixel.x;
    SurfaceHit baseReceiver;
    SceneQuery loadStatus = LoadVisibilitySurface(scene, launch, queries, baseReceiver);
    IncidentLightSample light = MakeSingleSlitPointLight();
    SingleSlitKnifeEdge leftKnife =
        FindKnifeEdge(scene, SINGLE_SLIT_SOURCE_LEFT_SCREEN, -SINGLE_SLIT_HALF_OPENING_WORLD);
    SingleSlitKnifeEdge rightKnife =
        FindKnifeEdge(scene, SINGLE_SLIT_SOURCE_RIGHT_SCREEN, SINGLE_SLIT_HALF_OPENING_WORLD);

    UtdEdge leftEdge = (UtdEdge)0;
    UtdEdge rightEdge = (UtdEdge)0;
    UtdEdgeField leftField = (UtdEdgeField)0;
    UtdEdgeField rightField = (UtdEdgeField)0;
    EdgeHit leftHit = (EdgeHit)0;
    EdgeHit rightHit = (EdgeHit)0;
    WaveQuery leftMakeStatus = WaveQuery::Invalid;
    bool hasLeft = false;
    bool hasRight = false;

    if (loadStatus == SceneQuery::Surface && leftKnife.IsFound == true)
    {
        TriangleData triangle = GetTriangle(scene, leftKnife.SeedTriangleIndex);
        if (TryMakeUtdEdge(GetTriangleCorner(triangle, leftKnife.BeginCorner),
                           GetTriangleCorner(triangle, leftKnife.EndCorner),
                           GetTriangleCorner(triangle, leftKnife.OppositeCorner),
                           float3(0),
                           1,
                           leftEdge) == true)
        {
            leftField = EvaluateUtdEdgeField(leftEdge,
                                             light.PositionWorld,
                                             baseReceiver.PositionWorld,
                                             SINGLE_SLIT_WAVELENGTH_WORLD);
            if (leftField.IsDiffracting == true)
            {
                leftMakeStatus = MakeEdgeHit(scene,
                                             leftKnife.SeedTriangleIndex,
                                             leftKnife.BeginCorner,
                                             leftKnife.EndCorner,
                                             leftField.PointWorld,
                                             leftHit);
                hasLeft = leftMakeStatus == WaveQuery::Ready;
            }
        }
    }
    if (loadStatus == SceneQuery::Surface && rightKnife.IsFound == true)
    {
        TriangleData triangle = GetTriangle(scene, rightKnife.SeedTriangleIndex);
        if (TryMakeUtdEdge(GetTriangleCorner(triangle, rightKnife.BeginCorner),
                           GetTriangleCorner(triangle, rightKnife.EndCorner),
                           GetTriangleCorner(triangle, rightKnife.OppositeCorner),
                           float3(0),
                           1,
                           rightEdge) == true)
        {
            rightField = EvaluateUtdEdgeField(rightEdge,
                                              light.PositionWorld,
                                              baseReceiver.PositionWorld,
                                              SINGLE_SLIT_WAVELENGTH_WORLD);
            hasRight = rightField.IsDiffracting == true && MakeEdgeHit(scene,
                                                                       rightKnife.SeedTriangleIndex,
                                                                       rightKnife.BeginCorner,
                                                                       rightKnife.EndCorner,
                                                                       rightField.PointWorld,
                                                                       rightHit) == WaveQuery::Ready;
        }
    }

    for (uint variant = 0; variant < SINGLE_SLIT_OFFSET_VARIANT_COUNT; ++variant)
    {
        SingleSlitOffsetRecord record = (SingleSlitOffsetRecord)0;
        if (loadStatus != SceneQuery::Surface || hasLeft == false || hasRight == false)
        {
            record.Result = uint4(uint(SceneQuery::Failure), uint(SceneQuery::Failure), uint(SceneQuery::Failure), 1);
            resources.OffsetRecords.Store(variant * SINGLE_SLIT_WIDTH + column, record);
            continue;
        }
        float offsetWorld = GetOffsetVariant(variant);
        float3 directDirection = NormalizeOrZero(light.PositionWorld - baseReceiver.PositionWorld);
        float3 directOriginWorld =
            SpawnSurfaceRay(baseReceiver, directDirection, 0).OriginWorld + directDirection * offsetWorld;
        float3 leftDirection = NormalizeOrZero(leftHit.PositionWorld - baseReceiver.PositionWorld);
        float3 leftOriginWorld =
            SpawnSurfaceRay(baseReceiver, leftDirection, 0).OriginWorld + leftDirection * offsetWorld;
        float3 rightDirection = NormalizeOrZero(rightHit.PositionWorld - baseReceiver.PositionWorld);
        float3 rightOriginWorld =
            SpawnSurfaceRay(baseReceiver, rightDirection, 0).OriginWorld + rightDirection * offsetWorld;

        IncidentLightSample leftEndpoint = (IncidentLightSample)0;
        leftEndpoint.TriangleIndex = SCENE_INVALID_INDEX;
        leftEndpoint.PositionWorld = leftHit.PositionWorld;
        leftEndpoint.HasFiniteEndpoint = true;
        leftEndpoint.HasSample = true;

        IncidentLightSample rightEndpoint = (IncidentLightSample)0;
        rightEndpoint.TriangleIndex = SCENE_INVALID_INDEX;
        rightEndpoint.PositionWorld = rightHit.PositionWorld;
        rightEndpoint.HasFiniteEndpoint = true;
        rightEndpoint.HasSample = true;

        RayQueryContext directContext = queries;
        SceneQuery directQuery = TestVisibility(scene, directContext, directOriginWorld, light);
        RayQueryContext leftContext = queries;
        SceneQuery leftSensorQuery = variant == 0 ? TestVisibilityToEdge(scene, leftContext, baseReceiver, leftHit)
                                                  : TestVisibilityExcludingTriangles(scene,
                                                                                     leftContext,
                                                                                     leftOriginWorld,
                                                                                     leftEndpoint,
                                                                                     leftHit.TriangleIndices);
        RayQueryContext rightContext = queries;
        SceneQuery rightSensorQuery = variant == 0 ? TestVisibilityToEdge(scene, rightContext, baseReceiver, rightHit)
                                                   : TestVisibilityExcludingTriangles(scene,
                                                                                      rightContext,
                                                                                      rightOriginWorld,
                                                                                      rightEndpoint,
                                                                                      rightHit.TriangleIndices);
        RayQueryContext leftLightContext = queries;
        SceneQuery leftLightQuery = TestVisibility(scene, leftLightContext, leftHit, light);
        RayQueryContext rightLightContext = queries;
        SceneQuery rightLightQuery = TestVisibility(scene, rightLightContext, rightHit, light);

        bool anyFailed = directQuery == SceneQuery::Failure || leftSensorQuery == SceneQuery::Failure ||
                         rightSensorQuery == SceneQuery::Failure || leftLightQuery == SceneQuery::Failure ||
                         rightLightQuery == SceneQuery::Failure;

        float2 totalField = float2(0);
        float totalPower = 0;
        float relativePhase = 0;
        if (anyFailed == false)
        {
            // Geometric endpoints S, Q, and R never change across offset variants.
            WaveConnectionField connection = BeginWaveConnectionField(light.PositionWorld,
                                                                      baseReceiver.PositionWorld,
                                                                      SINGLE_SLIT_WAVELENGTH_WORLD,
                                                                      directQuery == SceneQuery::Miss);
            if (leftLightQuery == SceneQuery::Miss && leftSensorQuery == SceneQuery::Miss)
            {
                connection.Field += leftField.Field;
            }
            if (rightLightQuery == SceneQuery::Miss && rightSensorQuery == SceneQuery::Miss)
            {
                connection.Field += rightField.Field;
            }
            totalField = connection.Field;
            totalPower = GetWaveConnectionPower(connection);
            relativePhase = (abs(totalField.x) > 0 || abs(totalField.y) > 0) ? atan2(totalField.y, totalField.x) : 0;
        }
        float originOffset = length(directOriginWorld - baseReceiver.PositionWorld);
        record.Result =
            uint4(uint(directQuery), uint(leftSensorQuery), uint(rightSensorQuery), anyFailed == true ? 1 : 0);
        record.FieldAndPower = float4(totalField, totalPower, offsetWorld);
        record.PhaseAndPoint = float4(relativePhase, leftField.PointWorld.x, rightField.PointWorld.x, originOffset);
        resources.OffsetRecords.Store(variant * SINGLE_SLIT_WIDTH + column, record);
    }

    uint centerColumn = SINGLE_SLIT_WIDTH / 2;
    if (column == centerColumn)
    {
        static const uint FAILURE_CASE_COUNT = 8;
        for (uint index = 0; index < FAILURE_CASE_COUNT; ++index)
        {
            RayQueryContext caseQueries = queries;
            uint before = caseQueries.VisibilityQueries;
            EdgeHit testHit = leftHit;
            SceneQuery status = SceneQuery::Failure;
            if (index == 0)
            {
                caseQueries.VisibilityQueries = caseQueries.MaximumVisibilityQueries;
                before = caseQueries.VisibilityQueries;
                status = TestVisibility(scene, caseQueries, baseReceiver, light);
            }
            else if (index == 1)
            {
                caseQueries.VisibilityQueries = caseQueries.MaximumVisibilityQueries;
                before = caseQueries.VisibilityQueries;
                status = TestVisibility(scene, caseQueries, testHit, light);
            }
            else if (index == 2)
            {
                caseQueries.VisibilityQueries = caseQueries.MaximumVisibilityQueries;
                before = caseQueries.VisibilityQueries;
                status = TestVisibilityToEdge(scene, caseQueries, baseReceiver, testHit);
            }
            else if (index == 3)
            {
                testHit.Generation.x ^= 1;
                status = TestVisibility(scene, caseQueries, testHit, light);
            }
            else if (index == 4)
            {
                testHit.Generation.x ^= 1;
                status = TestVisibilityToEdge(scene, caseQueries, baseReceiver, testHit);
            }
            else if (index == 5)
            {
                testHit = (EdgeHit)0;
                status = TestVisibility(scene, caseQueries, testHit, light);
            }
            else if (index == 6)
            {
                testHit = (EdgeHit)0;
                status = TestVisibilityToEdge(scene, caseQueries, baseReceiver, testHit);
            }
            else
            {
                static const uint AUTHORED_FIRST_REASON = 32;
                FailSceneQuery(caseQueries, AUTHORED_FIRST_REASON);
                status = TestVisibility(scene, caseQueries, testHit, light);
            }
            SingleSlitFailureRecord record;
            record.Result = uint4(uint(status),
                                  caseQueries.FailureReason,
                                  caseQueries.HasFailed == true ? 1 : 0,
                                  caseQueries.VisibilityQueries - before);
            record.Meta = uint4(index + 1, uint(loadStatus), uint(leftMakeStatus), 0);
            resources.FailureRecords.Store(index, record);
        }
    }
    return float3(0, 1, 0);
}
