// Generated from scene_detector.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// The virtual detector: a passive window in the scene whose cells hold the complex field of one coherent source behind
// absorbing half-planes and planar masks, relative to the field that the unobstructed source would give there.
// scene_shader.slang includes this file. The host resolves the source and the grid (virtual_detector.cpp), whose CPU
// oracle evaluates the same samples in binary64. No camera enters a measurement, so moving the view changes no sample or
// value.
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
    value.HasLinearXV1 = false;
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
SceneDetectorFootprint LudusSceneDetectorZero5()
{
    SceneDetectorFootprint value;
    value.CenterWorld = float3(0.0f);
    value.HalfAxisXWorld = float3(0.0f);
    value.HalfAxisYWorld = float3(0.0f);
    value.AreaWorld = 0.0f;
    return value;
}
#line 143 "scene_detector.lusl"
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
    FieldGeometry = 13u,
};
#line 161 "scene_detector.lusl"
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
    bool HasLinearXV1;
    bool IsBlockOnly;
    SceneDetectorStatus Status;
};
#line 179 "scene_detector.lusl"
struct SceneDetectorSample
{
    float4 Fields;
    uint4 Header;
};
#line 185 "scene_detector.lusl"
struct SceneDetectorCell
{
    uint4 Field;
    uint4 PositionWorld;
    uint4 Diffracted;
};
#line 192 "scene_detector.lusl"
bool TryGetSceneDetector(SceneContext scene, out SceneDetector outDetector)
{
    outDetector = LudusSceneDetectorZero0();
    if (scene.Version != SCENE_INTERFACE_VERSION)
    {
        return false;
    }
    uint directory = GetVoxelDirectory(scene);
    uint offset = asuint(SceneValue(directory)[2u]);
    if (offset == 0u)
    {
        return false;
    }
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
    outDetector.HasLinearXV1 = (grid.w & 4u) != 0u;
    outDetector.IsPlaneWave = (grid.w & 2u) != 0u;
    uint status = (grid.w >> 8u) & 255u;
    outDetector.Status = (status == 0u) ? SceneDetectorStatus::Measured : SceneDetectorStatus(status);
    outDetector.SourceId = identity.xy;
    outDetector.LightId = identity.zw;
    outDetector.LightWorld = SceneValue(base + 5u).xyz;
    return true;
}
#line 229 "scene_detector.lusl"
uint GetSceneDetectorCellCount(SceneDetector detector)
{
    return detector.Cells.x * detector.Cells.y;
}
#line 234 "scene_detector.lusl"
uint GetSceneDetectorCellSampleCount(SceneDetector detector)
{
    return (detector.FootprintSamples > 1u) ? (1u + (detector.FootprintSamples * detector.FootprintSamples)) : 1u;
}
#line 239 "scene_detector.lusl"
float2 GetSceneDetectorMidpoint(SceneDetector detector, uint cellSample)
{
    float2 within = float2(0.5f);
    if (cellSample > 0u)
    {
        uint index = cellSample - 1u;
        float2 step = float2(float(index % detector.FootprintSamples), float(index / detector.FootprintSamples));
        within = (step + 0.5f) / float(detector.FootprintSamples);
    }
    return within;
}
#line 251 "scene_detector.lusl"
float GetSceneDetectorSensitivity(SceneDetector detector, uint cellIndex, uint cellSample)
{
    float column = float(cellIndex % detector.Cells.x);
    float within = GetSceneDetectorMidpoint(detector, cellSample).x;
    return (detector.HasLinearXV1 == true) ? ((2.0f * (column + within)) / float(detector.Cells.x)) : 1.0f;
}
#line 258 "scene_detector.lusl"
float3 GetSceneDetectorSamplePosition(SceneDetector detector, uint cellIndex, uint cellSample)
{
    float2 cell = float2(float(cellIndex % detector.Cells.x), float(cellIndex / detector.Cells.x));
    float2 within = GetSceneDetectorMidpoint(detector, cellSample);
    float2 offsetWorld = (((cell + within) / float2(float(detector.Cells.x), float(detector.Cells.y))) - 0.5f) * detector.SizeWorld;
#line 264 "scene_detector.lusl"
    return (detector.CenterWorld + (detector.AxisXWorld * offsetWorld.x)) + (detector.AxisYWorld * offsetWorld.y);
}
#line 267 "scene_detector.lusl"
float MeasureCoordinateScale(float3 positionWorld)
{
    float3 magnitude = abs(positionWorld);
    return max(magnitude.x, max(magnitude.y, magnitude.z));
}
#line 273 "scene_detector.lusl"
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
#line 285 "scene_detector.lusl"
Ray MakeSceneDetectorSourceSegment(SceneDetector detector, float3 beginWorld, float marginWorld)
{
    if (detector.IsPlaneWave == false)
    {
        return MakeSceneDetectorSegment(beginWorld, detector.LightWorld, marginWorld);
    }
    Ray segment = LudusSceneDetectorZero1();
    segment.OriginWorld = beginWorld;
    segment.DirectionWorld = -detector.LightWorld;
    segment.MinDistanceWorld = marginWorld;
    segment.MaxDistanceWorld = SCENE_ANALYTIC_UNBOUNDED_DISTANCE;
    return segment;
}
#line 300 "scene_detector.lusl"
SceneQuery TestSceneDetectorGeometry(SceneContext scene, inout RayQueryContext inoutQueries, Ray segment)
{
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
        float distanceWorld;
        float3 positionLocal;
        if ((surface.Mask.BoundaryCount == 0u) && (IntersectAnalyticSurface(surface, segment, segment.MaxDistanceWorld, distanceWorld, positionLocal) == true))
        {
#line 311 "scene_detector.lusl"
            return SceneQuery::Surface;
        }
    }
    SceneContext meshes = scene;
    meshes.Representations = scene.Representations & (4294967295u ^ SCENE_REPRESENTATION_ANALYTIC);
    return TestRayVisibility(meshes, inoutQueries, segment, MakeScenePrimitiveExclusions());
}
#line 319 "scene_detector.lusl"
UtdUnboundedEdge MakeSceneUtdEdge(SceneScreenEdge edge)
{
    UtdUnboundedEdge result = LudusSceneDetectorZero2();
    result.PointWorld = edge.PointWorld;
    result.TangentWorld = edge.TangentWorld;
    result.FaceDirectionWorld = edge.OpaqueSideWorld;
    return result;
}
#line 329 "scene_detector.lusl"
float BoundSceneDetectorPhaseError(UtdUnboundedEdgeField edge, float coordinateScaleWorld, float wavelengthWorld)
{
    float distanceParameterWorld = (edge.DistanceWavenumber * wavelengthWorld) / (2.0f * PI);
    float directionError = (2.0f * 0.000000119209290f) * ((coordinateScaleWorld / distanceParameterWorld) + 1.0f);
#line 334 "scene_detector.lusl"
    return ((2.0f * sqrt(edge.DistanceWavenumber * edge.PathPhase)) * directionError) + ((4.0f * 0.000000119209290f) * edge.PathPhase);
}
#line 337 "scene_detector.lusl"
uint PackSceneDetectorHeader(SceneDetectorStatus status, uint flags)
{
    return (1u | (uint(status) << 8u)) | flags;
}
#line 342 "scene_detector.lusl"
SceneDetectorStatus GetSceneDetectorStatus(uint header)
{
    return ((header & 255u) == 1u) ? SceneDetectorStatus((header >> 8u) & 255u) : SceneDetectorStatus::Unwritten;
}
#line 348 "scene_detector.lusl"
SceneDetectorSample MakeUnresolvedSceneDetectorSample(SceneDetectorStatus status)
{
    SceneDetectorSample result = LudusSceneDetectorZero3();
    result.Header.x = PackSceneDetectorHeader(status, 0u);
    return result;
}
#line 358 "scene_detector.lusl"
SceneDetectorSample MeasureSceneDetectorPoint(SceneContext scene, inout RayQueryContext inoutQueries, SceneDetector detector, float3 receiverWorld)
{
#line 363 "scene_detector.lusl"
    if (detector.Status != SceneDetectorStatus::Measured)
    {
        return MakeUnresolvedSceneDetectorSample(detector.Status);
    }
    float coordinateScaleWorld = max(MeasureCoordinateScale(receiverWorld), (detector.IsPlaneWave == true) ? 0.0f : MeasureCoordinateScale(detector.LightWorld));
#line 369 "scene_detector.lusl"
    float2 diffracted = float2(0.0f);
    bool isDirectVisible = true;
    uint flags = 0u;
    uint count = GetAnalyticSurfaceCount(scene);
    for (uint index = 0u; index < count; index++)
    {
        SceneAnalyticSurface surface = GetAnalyticSurface(scene, index);
#line 377 "scene_detector.lusl"
        bool isPastLowerEdge = true;
        for (uint edgeIndex = 0u; edgeIndex < surface.Mask.BoundaryCount; edgeIndex++)
        {
            SceneScreenEdge screenEdge = MakeSceneScreenEdge(surface, index, edgeIndex);
            UtdUnboundedEdgeField edge = EvaluateUtdUnboundedEdgeField(MakeSceneUtdEdge(screenEdge), detector.LightWorld, detector.LightWorld, detector.IsPlaneWave, receiverWorld, detector.WavelengthWorld);
#line 387 "scene_detector.lusl"
            if (edge.IsValid == false)
            {
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::EdgePlane);
            }
            if ((detector.IsPlaneWave == false) && (edge.DistanceWavenumber < 10.0f))
            {
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::NearEdge);
            }
            float edgeScaleWorld = max(coordinateScaleWorld, MeasureCoordinateScale(edge.PointWorld));
            if (BoundSceneDetectorPhaseError(edge, edgeScaleWorld, detector.WavelengthWorld) > 0.005f)
            {
#line 399 "scene_detector.lusl"
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::PhasePrecision);
            }
#line 403 "scene_detector.lusl"
            bool isStripBegin = (screenEdge.BoundaryId & 1u) != 0u;
            bool isStripComplete = (isStripBegin == false) || ((edgeIndex + 1u) == surface.Mask.BoundaryCount);
            if (((isStripComplete == true) && (edge.IsDirectVisible == false)) && ((isStripBegin == true) || (isPastLowerEdge == true)))
            {
#line 408 "scene_detector.lusl"
                isDirectVisible = false;
            }
            isPastLowerEdge = (isStripBegin == true) && (edge.IsDirectVisible == false);
            float marginWorld = 0.00001f * edgeScaleWorld;
            Ray sourceLeg = MakeSceneDetectorSourceSegment(detector, edge.PointWorld, marginWorld);
            Ray receiverLeg = MakeSceneDetectorSegment(edge.PointWorld, receiverWorld, marginWorld);
            if ((IsSceneScreenSegmentBlocked(scene, sourceLeg, screenEdge) == true) || (IsSceneScreenSegmentBlocked(scene, receiverLeg, screenEdge) == true))
            {
#line 417 "scene_detector.lusl"
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::MultipleDiffraction);
            }
            SceneQuery blocked = TestSceneDetectorGeometry(scene, inoutQueries, sourceLeg);
            if (blocked == SceneQuery::Miss)
            {
                blocked = TestSceneDetectorGeometry(scene, inoutQueries, receiverLeg);
            }
            if (blocked == SceneQuery::Failure)
            {
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::QueryFailure);
            }
            if (blocked == SceneQuery::Miss)
            {
                diffracted += edge.Field;
            }
            else
            {
                if (detector.IsBlockOnly == false)
                {
                    return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::UnmodelledGeometry);
                }
                flags |= 131072u;
            }
        }
    }
    if (isDirectVisible == true)
    {
        Ray direct = MakeSceneDetectorSourceSegment(detector, receiverWorld, 0.00001f * coordinateScaleWorld);
        SceneQuery blocked = TestSceneDetectorGeometry(scene, inoutQueries, direct);
        if (blocked == SceneQuery::Failure)
        {
            return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::QueryFailure);
        }
        if (blocked == SceneQuery::Surface)
        {
            if (detector.IsBlockOnly == false)
            {
                return MakeUnresolvedSceneDetectorSample(SceneDetectorStatus::UnmodelledGeometry);
            }
            isDirectVisible = false;
            flags |= 131072u;
        }
    }
    SceneDetectorSample result = LudusSceneDetectorZero3();
    if (isDirectVisible == true)
    {
        flags |= 65536u;
    }
    result.Fields = float4(diffracted + float2((isDirectVisible == true) ? 1.0f : 0.0f, 0.0f), diffracted);
    result.Header.x = PackSceneDetectorHeader(SceneDetectorStatus::Measured, flags);
    return result;
}
#line 472 "scene_detector.lusl"
SceneDetectorSample MeasureSceneDetectorSample(SceneContext scene, inout RayQueryContext inoutQueries, uint sampleIndex)
{
    SceneDetector detector;
    SceneDetectorSample result = LudusSceneDetectorZero3();
    if (TryGetSceneDetector(scene, detector) == false)
    {
        return result;
    }
    uint cellSamples = GetSceneDetectorCellSampleCount(detector);
    uint cellIndex = sampleIndex / cellSamples;
    if (cellIndex >= GetSceneDetectorCellCount(detector))
    {
        return result;
    }
    uint cellSample = sampleIndex % cellSamples;
    float3 receiverWorld = GetSceneDetectorSamplePosition(detector, cellIndex, cellSample);
    result = MeasureSceneDetectorPoint(scene, inoutQueries, detector, receiverWorld);
    if (detector.HasLinearXV1 == true)
    {
        result.Header.x |= 262144u;
        result.Header.y = asuint(GetSceneDetectorSensitivity(detector, cellIndex, cellSample));
    }
    return result;
}
#line 497 "scene_detector.lusl"
struct SceneDetectorCellSum
{
    float4 CenterFields;
    float Power;
    uint PowerSamples;
    float Sensitivity;
    uint Samples;
    uint Flags;
    SceneDetectorStatus Status;
};
void AddSceneDetectorSample(inout SceneDetectorCellSum inoutSum, SceneDetectorSample sample)
{
    SceneDetectorStatus status = GetSceneDetectorStatus(sample.Header.x);
    if ((inoutSum.Samples == 0u) || (inoutSum.Status == SceneDetectorStatus::Measured))
    {
        inoutSum.Status = status;
    }
    if (inoutSum.Samples == 0u)
    {
        inoutSum.CenterFields = sample.Fields;
        inoutSum.Flags = sample.Header.x & 327680u;
    }
    else
    {
        float weight = ((sample.Header.x & 262144u) != 0u) ? asfloat(sample.Header.y) : 1.0f;
        inoutSum.Power += weight * dot(sample.Fields.xy, sample.Fields.xy);
        inoutSum.Sensitivity += weight;
        inoutSum.PowerSamples++;
    }
    inoutSum.Flags |= sample.Header.x & 131072u;
    inoutSum.Samples++;
}
#line 531 "scene_detector.lusl"
SceneDetectorCell FinishSceneDetectorCell(SceneContext scene, SceneDetector detector, uint cellIndex, SceneDetectorCellSum sum)
{
    SceneDetectorCell cell = LudusSceneDetectorZero4();
    float3 positionWorld = GetSceneDetectorSamplePosition(detector, cellIndex, 0u);
    cell.PositionWorld = uint4(asuint(positionWorld), detector.Cells.x | (detector.Cells.y << 16u));
    cell.Diffracted.zw = scene.Generation;
    if (sum.Status != SceneDetectorStatus::Measured)
    {
        cell.Field.w = PackSceneDetectorHeader(sum.Status, sum.Flags & 262144u);
        return cell;
    }
#line 543 "scene_detector.lusl"
    float weight = ((sum.Flags & 262144u) != 0u) ? sum.Sensitivity : float(sum.PowerSamples);
    float power = (sum.PowerSamples > 0u) ? (sum.Power / weight) : dot(sum.CenterFields.xy, sum.CenterFields.xy);
    cell.Field = uint4(asuint(sum.CenterFields.xy), asuint(power), PackSceneDetectorHeader(sum.Status, sum.Flags));
    cell.Diffracted.xy = asuint(sum.CenterFields.zw);
    return cell;
}
#line 550 "scene_detector.lusl"
struct SceneDetectorFootprint
{
    float3 CenterWorld;
    float3 HalfAxisXWorld;
    float3 HalfAxisYWorld;
    float AreaWorld;
};
#line 558 "scene_detector.lusl"
SceneDetectorFootprint GetSceneDetectorCellFootprint(SceneDetector detector, uint cellIndex)
{
    SceneDetectorFootprint result = LudusSceneDetectorZero5();
    float2 sizeWorld = detector.SizeWorld / float2(float(detector.Cells.x), float(detector.Cells.y));
    result.CenterWorld = GetSceneDetectorSamplePosition(detector, cellIndex, 0u);
    result.HalfAxisXWorld = detector.AxisXWorld * (0.5f * sizeWorld.x);
    result.HalfAxisYWorld = detector.AxisYWorld * (0.5f * sizeWorld.y);
    result.AreaWorld = sizeWorld.x * sizeWorld.y;
    return result;
}
#line 570 "scene_detector.lusl"
float2 GetSceneDetectorWindowPosition(SceneDetector detector, float3 positionWorld)
{
    float3 offsetWorld = positionWorld - detector.CenterWorld;
    return (float2(dot(offsetWorld, detector.AxisXWorld), dot(offsetWorld, detector.AxisYWorld)) / detector.SizeWorld) + 0.5f;
}
#line 577 "scene_detector.lusl"
bool TryFindSceneDetectorCell(SceneDetector detector, float2 window, out uint outCellIndex)
{
    outCellIndex = 0u;
    if (((((window.x >= 0.0f) && (window.x < 1.0f)) && (window.y >= 0.0f)) && (window.y < 1.0f)) == false)
    {
        return false;
    }
    uint2 cell = min(uint2(window * float2(float(detector.Cells.x), float(detector.Cells.y))), detector.Cells - uint2(1u));
    outCellIndex = (cell.y * detector.Cells.x) + cell.x;
    return true;
}
#line 590 "scene_detector.lusl"
bool TryIntersectSceneDetectorPlane(SceneDetector detector, Ray ray, out float outDistanceWorld, out float2 outWindow)
{
    outDistanceWorld = 0.0f;
    outWindow = float2(0.0f);
    float3 normalWorld = cross(detector.AxisXWorld, detector.AxisYWorld);
    float facing = dot(ray.DirectionWorld, normalWorld);
    if (facing == 0.0f)
    {
        return false;
    }
    float alongWorld = dot(detector.CenterWorld - ray.OriginWorld, normalWorld) / facing;
    if (((alongWorld >= ray.MinDistanceWorld) && (alongWorld <= ray.MaxDistanceWorld)) == false)
    {
        return false;
    }
    outDistanceWorld = alongWorld;
    outWindow = GetSceneDetectorWindowPosition(detector, ray.OriginWorld + (ray.DirectionWorld * alongWorld));
    return true;
}
#line 611 "scene_detector.lusl"
bool TryIntersectSceneDetector(SceneDetector detector, Ray ray, out float outDistanceWorld, out uint outCellIndex)
{
    outDistanceWorld = 0.0f;
    outCellIndex = 0u;
    float alongWorld;
    float2 window;
    if ((TryIntersectSceneDetectorPlane(detector, ray, alongWorld, window) == false) || (TryFindSceneDetectorCell(detector, window, outCellIndex) == false))
    {
#line 620 "scene_detector.lusl"
        return false;
    }
    outDistanceWorld = alongWorld;
    return true;
}
// clang-format on
