// Generated from scene_detector.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// The virtual detector: a passive window in the scene whose cells hold the complex field of one coherent source behind
// absorbing half-planes, relative to the field that the unobstructed source would give there. scene_shader.slang
// includes this file. The host resolves the source and the grid (virtual_detector.cpp), whose CPU oracle evaluates the
// same samples in binary64. No camera enters a measurement, so moving the view changes no sample or value.
// docs/development/render-graph-authoring.md, "Measure a field on a virtual detector", owns the model and its limits.
//
// The edge fields are Kouyoumjian and Pathak's, through EvaluateUtdUnboundedEdgeField (wave_utd_edge.slang);
// wave_edge_diffraction.cpp cites the sources.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "virtual_detector_layout.h"
SceneDetector LudusSceneDetectorZero0()
{
    SceneDetector value;
    value.CenterWorld = float3(0.0f);
    value.AxisXWorld = float3(0.0f);
    value.AxisYWorld = float3(0.0f);
    value.SizeWorld = float2(0.0f);
    value.Cells = uint2(0u);
    value.FootprintSamples = 0u;
    value.WavelengthWorld = 0.0f;
    value.SourceId = uint2(0u);
    value.LightId = uint2(0u);
    value.LightWorld = float3(0.0f);
    value.IsPlaneWave = false;
    value.IsBlockOnly = false;
    value.Status = SceneDetectorStatus(0u);
    return value;
}
Ray LudusSceneDetectorZero1()
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
UtdUnboundedEdge LudusSceneDetectorZero2()
{
    UtdUnboundedEdge value;
    value.PointWorld = float3(0.0f);
    value.TangentWorld = float3(0.0f);
    value.FaceDirectionWorld = float3(0.0f);
    return value;
}
SceneDetectorSample LudusSceneDetectorZero3()
{
    SceneDetectorSample value;
    value.Fields = float4(0.0f);
    value.Header = uint4(0u);
    return value;
}
SceneDetectorCell LudusSceneDetectorZero4()
{
    SceneDetectorCell value;
    value.Field = uint4(0u);
    value.PositionWorld = uint4(0u);
    value.Diffracted = uint4(0u);
    return value;
}
#line 121 "scene_detector.lusl"
enum class SceneDetectorStatus : uint
{
    Unwritten = 0u,
    Measured = 1u,
    SourceCount = 2u,
    SourceKind = 3u,
    SourceExtent = 4u,
    EdgeCapacity = 5u,
    VoxelGeometry = 6u,
    UnmodelledGeometry = 7u,
    MultipleDiffraction = 8u,
    EdgePlane = 9u,
    NearEdge = 10u,
    PhasePrecision = 11u,
    QueryFailure = 12u,
};
#line 138 "scene_detector.lusl"
struct SceneDetector
{
    float3 CenterWorld;
    float3 AxisXWorld;
    float3 AxisYWorld;
    float2 SizeWorld;
    uint2 Cells;
    uint FootprintSamples;
    float WavelengthWorld;
    uint2 SourceId;
    uint2 LightId;
    float3 LightWorld;
    bool IsPlaneWave;
    bool IsBlockOnly;
    SceneDetectorStatus Status;
};
#line 155 "scene_detector.lusl"
struct SceneDetectorSample
{
    float4 Fields;
    uint4 Header;
};
#line 161 "scene_detector.lusl"
struct SceneDetectorCell
{
    uint4 Field;
    uint4 PositionWorld;
    uint4 Diffracted;
};
#line 168 "scene_detector.lusl"
bool TryGetSceneDetector(SceneContext scene, out SceneDetector outDetector)
{
    outDetector = LudusSceneDetectorZero0();
    if (scene.Version != SCENE_INTERFACE_VERSION)
    {
#line 172 "scene_detector.lusl"
        return false;
    }
#line 173 "scene_detector.lusl"
    uint directory = GetVoxelDirectory(scene);
    uint offset = asuint(SceneValue(directory).z);
    if (offset == 0u)
    {
#line 176 "scene_detector.lusl"
        return false;
    }
#line 177 "scene_detector.lusl"
    uint base = directory + offset;
    float4 center = SceneValue(base);
    float4 axisX = SceneValue(base + 1u);
    float4 axisY = SceneValue(base + 2u);
    uint4 grid = asuint(SceneValue(base + 3u));
    uint4 identity = asuint(SceneValue(base + 4u));
    outDetector.CenterWorld = center.xyz;
    outDetector.WavelengthWorld = center.w;
    outDetector.AxisXWorld = axisX.xyz;
    outDetector.AxisYWorld = axisY.xyz;
    outDetector.SizeWorld = float2(axisX.w, axisY.w);
    outDetector.Cells = grid.xy;
    outDetector.FootprintSamples = grid.z;
    outDetector.IsBlockOnly = (grid.w & 1u) != 0u;
    outDetector.IsPlaneWave = (grid.w & 2u) != 0u;
    uint status = (grid.w >> 8u) & 255u;
    outDetector.Status = (status == 0u) ? SceneDetectorStatus::Measured : SceneDetectorStatus(status);
    outDetector.SourceId = identity.xy;
    outDetector.LightId = identity.zw;
    outDetector.LightWorld = SceneValue(base + 5u).xyz;
    return true;
}
#line 200 "scene_detector.lusl"
uint GetSceneDetectorCellCount(SceneDetector detector)
{
    return detector.Cells.x * detector.Cells.y;
}
#line 205 "scene_detector.lusl"
uint GetSceneDetectorCellSampleCount(SceneDetector detector)
{
    return (detector.FootprintSamples > 1u) ? (1u + (detector.FootprintSamples * detector.FootprintSamples)) : 1u;
}
#line 210 "scene_detector.lusl"
float3 GetSceneDetectorSamplePosition(SceneDetector detector, uint cellIndex, uint cellSample)
{
    float2 cell = float2(float(cellIndex % detector.Cells.x), float(cellIndex / detector.Cells.x));
    float2 within = float2(0.5f);
    if (cellSample > 0u)
    {
        uint index = cellSample - 1u;
        float2 step = float2(float(index % detector.FootprintSamples), float(index / detector.FootprintSamples));
        within = (step + 0.5f) / float(detector.FootprintSamples);
    }
    float2 offsetWorld = (((cell + within) / float2(float(detector.Cells.x), float(detector.Cells.y))) - 0.5f) * detector.SizeWorld;
#line 222 "scene_detector.lusl"
    return (detector.CenterWorld + (detector.AxisXWorld * offsetWorld.x)) + (detector.AxisYWorld * offsetWorld.y);
}
#line 225 "scene_detector.lusl"
float MeasureCoordinateScale(float3 positionWorld)
{
    float3 magnitude = abs(positionWorld);
    return max(magnitude.x, max(magnitude.y, magnitude.z));
}
#line 231 "scene_detector.lusl"
Ray MakeSceneDetectorSegment(float3 beginWorld, float3 endWorld, float marginWorld)
{
    Ray segment = LudusSceneDetectorZero1();
    float3 deltaWorld = endWorld - beginWorld;
    float distanceWorld = length(deltaWorld);
    segment.OriginWorld = beginWorld;
    segment.DirectionWorld = (distanceWorld > 0.0f) ? (deltaWorld / distanceWorld) : float3(0.0f, 0.0f, 1.0f);
    segment.MinDistanceWorld = marginWorld;
    segment.MaxDistanceWorld = max(distanceWorld - marginWorld, marginWorld);
    return segment;
}
#line 243 "scene_detector.lusl"
Ray MakeSceneDetectorSourceSegment(SceneDetector detector, float3 beginWorld, float marginWorld)
{
    if (detector.IsPlaneWave == false)
    {
#line 246 "scene_detector.lusl"
        return MakeSceneDetectorSegment(beginWorld, detector.LightWorld, marginWorld);
    }
#line 247 "scene_detector.lusl"
    Ray segment = LudusSceneDetectorZero1();
    segment.OriginWorld = beginWorld;
    segment.DirectionWorld = -detector.LightWorld;
    segment.MinDistanceWorld = marginWorld;
    segment.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    return segment;
}
#line 256 "scene_detector.lusl"
SceneQuery TestSceneDetectorGeometry(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment)
{
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if ((surface.Kind != SceneAnalyticKind::HalfPlane) && (IntersectAnalyticSurface(surface, segment, segment.MaxDistanceWorld, distanceWorld, positionLocal) == true))
        {
            return SceneQuery::Surface;
        }
    }
#line 268 "scene_detector.lusl"
    SceneContext meshes = scene;
    meshes.Representations = scene.Representations & (4294967295u ^ SCENE_REPRESENTATION_ANALYTIC);
    return TestRayVisibility(meshes, inoutQueries, segment, MakeScenePrimitiveExclusions());
}
#line 273 "scene_detector.lusl"
bool IsSceneDetectorSegmentScreened(SceneContext scene, Ray segment, uint excluded)
{
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        if (index == excluded)
        {
#line 279 "scene_detector.lusl"
            continue;
        }
#line 280 "scene_detector.lusl"
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if ((surface.Kind == SceneAnalyticKind::HalfPlane) && (IntersectAnalyticSurface(surface, segment, segment.MaxDistanceWorld, distanceWorld, positionLocal) == true))
        {
            return true;
        }
    }
#line 287 "scene_detector.lusl"
    return false;
}
#line 290 "scene_detector.lusl"
UtdUnboundedEdge MakeSceneHalfPlaneEdge(SceneAnalyticSurface surface)
{
    UtdUnboundedEdge edge = LudusSceneDetectorZero2();
    edge.PointWorld = surface.OriginWorld;
    edge.TangentWorld = normalize(mul(surface.LocalToWorld, float3(0.0f, 1.0f, 0.0f)));
    float3 faceWorld = mul(surface.LocalToWorld, float3(1.0f, 0.0f, 0.0f));
    edge.FaceDirectionWorld = normalize(faceWorld - (edge.TangentWorld * dot(faceWorld, edge.TangentWorld)));
    return edge;
}
#line 301 "scene_detector.lusl"
float BoundSceneDetectorPhaseError(UtdUnboundedEdgeField edge, float coordinateScaleWorld, float wavelengthWorld)
{
    float distanceParameterWorld = (edge.DistanceWavenumber * wavelengthWorld) / (2.0f * PI);
    float directionError = (2.0f * 0.000000119209290f) * ((coordinateScaleWorld / distanceParameterWorld) + 1.0f);
#line 306 "scene_detector.lusl"
    return ((2.0f * sqrt(edge.DistanceWavenumber * edge.PathPhase)) * directionError) + ((4.0f * 0.000000119209290f) * edge.PathPhase);
}
#line 309 "scene_detector.lusl"
uint PackSceneDetectorHeader(SceneDetectorStatus status, uint flags)
{
    return (1u | (uint(status) << 8u)) | flags;
}
#line 314 "scene_detector.lusl"
SceneDetectorStatus GetSceneDetectorStatus(uint header)
{
    return ((header & 255u) == 1u) ? SceneDetectorStatus((header >> 8u) & 255u) : SceneDetectorStatus::Unwritten;
}
#line 320 "scene_detector.lusl"
SceneDetectorSample MakeUnresolvedSceneDetectorSample(SceneDetectorStatus status)
{
    SceneDetectorSample result = LudusSceneDetectorZero3();
    result.Header.x = PackSceneDetectorHeader(status, 0u);
    return result;
}
#line 330 "scene_detector.lusl"
SceneDetectorSample MeasureSceneDetectorPoint(SceneContext scene, inout RayQueryContext inoutQueries, SceneDetector detector, float3 receiverWorld)
{
#line 335 "scene_detector.lusl"
    if (detector.Status != SceneDetectorStatus::Measured)
    {
#line 336 "scene_detector.lusl"
        return MakeUnresolvedSceneDetectorSample(detector.Status);
    }
#line 337 "scene_detector.lusl"
    float coordinateScaleWorld = max(MeasureCoordinateScale(receiverWorld), (detector.IsPlaneWave == true) ? 0.0f : MeasureCoordinateScale(detector.LightWorld));
#line 339 "scene_detector.lusl"
    float2 diffracted = float2(0.0f);
    bool isDirectVisible = true;
    uint flags = 0u;
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        if (surface.Kind != SceneAnalyticKind::HalfPlane)
        {
#line 347 "scene_detector.lusl"
            continue;
        }
#line 348 "scene_detector.lusl"
        UtdUnboundedEdgeField edge = EvaluateUtdUnboundedEdgeField(MakeSceneHalfPlaneEdge(surface), detector.LightWorld, detector.LightWorld, detector.IsPlaneWave, receiverWorld, detector.WavelengthWorld);
#line 354 "scene_detector.lusl"
        if (edge.IsValid == false)
        {
#line 355 "scene_detector.lusl"
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::EdgePlane);
        }
#line 356 "scene_detector.lusl"
        if ((detector.IsPlaneWave == false) && (edge.DistanceWavenumber < 10.0f))
        {
#line 357 "scene_detector.lusl"
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::NearEdge);
        }
#line 358 "scene_detector.lusl"
        float edgeScaleWorld = max(coordinateScaleWorld, MeasureCoordinateScale(edge.PointWorld));
        if (BoundSceneDetectorPhaseError(edge, edgeScaleWorld, detector.WavelengthWorld) > 0.005f)
        {
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::PhasePrecision);
        }
#line 362 "scene_detector.lusl"
        isDirectVisible = (isDirectVisible == true) && (edge.IsDirectVisible == true);
        float marginWorld = 0.00001f * edgeScaleWorld;
        Ray sourceLeg = MakeSceneDetectorSourceSegment(detector, edge.PointWorld, marginWorld);
        Ray receiverLeg = MakeSceneDetectorSegment(edge.PointWorld, receiverWorld, marginWorld);
        if ((IsSceneDetectorSegmentScreened(scene, sourceLeg, index) == true) || (IsSceneDetectorSegmentScreened(scene, receiverLeg, index) == true))
        {
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::MultipleDiffraction);
        }
#line 369 "scene_detector.lusl"
        SceneQuery blocked = TestSceneDetectorGeometry(scene, inoutQueries, sourceLeg);
        if (blocked == SceneQuery::Miss)
        {
#line 371 "scene_detector.lusl"
            blocked = TestSceneDetectorGeometry(scene, inoutQueries, receiverLeg);
        }
#line 372 "scene_detector.lusl"
        if (blocked == SceneQuery::Failure)
        {
#line 373 "scene_detector.lusl"
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::QueryFailure);
        }
#line 374 "scene_detector.lusl"
        if (blocked == SceneQuery::Miss)
        {
            diffracted += edge.Field;
        }
        else
        {
            if (detector.IsBlockOnly == false)
            {
#line 381 "scene_detector.lusl"
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::UnmodelledGeometry);
            }
#line 382 "scene_detector.lusl"
            flags |= 131072u;
        }
    }
    if (isDirectVisible == true)
    {
        Ray direct = MakeSceneDetectorSourceSegment(detector, receiverWorld, 0.00001f * coordinateScaleWorld);
        SceneQuery blocked = TestSceneDetectorGeometry(scene, inoutQueries, direct);
        if (blocked == SceneQuery::Failure)
        {
#line 390 "scene_detector.lusl"
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::QueryFailure);
        }
#line 391 "scene_detector.lusl"
        if (blocked == SceneQuery::Surface)
        {
            if (detector.IsBlockOnly == false)
            {
#line 394 "scene_detector.lusl"
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::UnmodelledGeometry);
            }
#line 395 "scene_detector.lusl"
            isDirectVisible = false;
            flags |= 131072u;
        }
    }
    SceneDetectorSample result = LudusSceneDetectorZero3();
    if (isDirectVisible == true)
    {
#line 401 "scene_detector.lusl"
        flags |= 65536u;
    }
#line 402 "scene_detector.lusl"
    result.Fields = float4(diffracted + float2((isDirectVisible == true) ? 1.0f : 0.0f, 0.0f), diffracted);
    result.Header.x = PackSceneDetectorHeader(SceneDetectorStatus::Measured, flags);
    return result;
}
#line 409 "scene_detector.lusl"
SceneDetectorSample MeasureSceneDetectorSample(SceneContext scene, inout RayQueryContext inoutQueries, uint sampleIndex)
{
    SceneDetector detector;
    SceneDetectorSample result = LudusSceneDetectorZero3();
    if (TryGetSceneDetector(scene, detector) == false)
    {
#line 414 "scene_detector.lusl"
        return result;
    }
#line 415 "scene_detector.lusl"
    uint cellSamples = GetSceneDetectorCellSampleCount(detector);
    uint cellIndex = sampleIndex / cellSamples;
    if (cellIndex >= GetSceneDetectorCellCount(detector))
    {
#line 418 "scene_detector.lusl"
        return result;
    }
#line 419 "scene_detector.lusl"
    float3 receiverWorld = GetSceneDetectorSamplePosition(detector, cellIndex, sampleIndex % cellSamples);
    return MeasureSceneDetectorPoint(scene, inoutQueries, detector, receiverWorld);
}
#line 423 "scene_detector.lusl"
struct SceneDetectorCellSum
{
    float4 CenterFields;
    float Power;
    uint PowerSamples;
    uint Samples;
    uint Flags;
    SceneDetectorStatus Status;
};
void AddSceneDetectorSample(inout SceneDetectorCellSum inoutSum, SceneDetectorSample sample)
{
    SceneDetectorStatus status = GetSceneDetectorStatus(sample.Header.x);
    if ((inoutSum.Samples == 0u) || (inoutSum.Status == SceneDetectorStatus::Measured))
    {
#line 436 "scene_detector.lusl"
        inoutSum.Status = status;
    }
#line 437 "scene_detector.lusl"
    if (inoutSum.Samples == 0u)
    {
        inoutSum.CenterFields = sample.Fields;
        inoutSum.Flags = sample.Header.x & 65536u;
    }
    else
    {
        inoutSum.Power += dot(sample.Fields.xy, sample.Fields.xy);
        inoutSum.PowerSamples++;
    }
    inoutSum.Flags |= sample.Header.x & 131072u;
    inoutSum.Samples++;
}
#line 452 "scene_detector.lusl"
SceneDetectorCell FinishSceneDetectorCell(SceneContext scene, SceneDetector detector, uint cellIndex, SceneDetectorCellSum sum)
{
    SceneDetectorCell cell = LudusSceneDetectorZero4();
    float3 positionWorld = GetSceneDetectorSamplePosition(detector, cellIndex, 0u);
    cell.PositionWorld = uint4(asuint(positionWorld), detector.Cells.x | (detector.Cells.y << 16u));
    cell.Diffracted.zw = scene.Generation;
    if (sum.Status != SceneDetectorStatus::Measured)
    {
        cell.Field.w = PackSceneDetectorHeader(sum.Status, 0u);
        return cell;
    }
    float power = (sum.PowerSamples > 0u) ? (sum.Power / float(sum.PowerSamples)) : dot(sum.CenterFields.xy, sum.CenterFields.xy);
    cell.Field = uint4(asuint(sum.CenterFields.xy), asuint(power), PackSceneDetectorHeader(sum.Status, sum.Flags));
    cell.Diffracted.xy = asuint(sum.CenterFields.zw);
    return cell;
}
#line 470 "scene_detector.lusl"
bool TryIntersectSceneDetector(SceneDetector detector, Ray ray, out float outDistanceWorld, out uint outCellIndex)
{
    outDistanceWorld = 0.0f;
    outCellIndex = 0u;
    float3 normalWorld = cross(detector.AxisXWorld, detector.AxisYWorld);
    float facing = dot(ray.DirectionWorld, normalWorld);
    if (facing == 0.0f)
    {
#line 477 "scene_detector.lusl"
        return false;
    }
#line 478 "scene_detector.lusl"
    float alongWorld = dot(detector.CenterWorld - ray.OriginWorld, normalWorld) / facing;
    if (((alongWorld >= ray.MinDistanceWorld) && (alongWorld <= ray.MaxDistanceWorld)) == false)
    {
#line 480 "scene_detector.lusl"
        return false;
    }
#line 481 "scene_detector.lusl"
    float3 offsetWorld = (ray.OriginWorld + (ray.DirectionWorld * alongWorld)) - detector.CenterWorld;
    float2 window = (float2(dot(offsetWorld, detector.AxisXWorld), dot(offsetWorld, detector.AxisYWorld)) / detector.SizeWorld) + 0.5f;
#line 484 "scene_detector.lusl"
    if (((((window.x >= 0.0f) && (window.x < 1.0f)) && (window.y >= 0.0f)) && (window.y < 1.0f)) == false)
    {
#line 485 "scene_detector.lusl"
        return false;
    }
#line 486 "scene_detector.lusl"
    uint2 cell = min(uint2(window * float2(float(detector.Cells.x), float(detector.Cells.y))), detector.Cells - uint2(1u));
    outDistanceWorld = alongWorld;
    outCellIndex = (cell.y * detector.Cells.x) + cell.x;
    return true;
}
// clang-format on
