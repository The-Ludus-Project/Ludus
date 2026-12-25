// Generated from visibility_buffer.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Thanks to Christopher A. Burns and Warren A. Hunt, "The Visibility Buffer: A Cache-Friendly
// Approach to Deferred Shading", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/04/ .
// This variant stores a mesh-local triangle and extraction instance in normalized RGBA bytes.
// Raster-only snapshots stage just the encoder and its layout. Reconstruction
// uses the ray wrapper's FoundationMath modules for finite checks.
#include "scene_shader_layout.h"
#if defined(LUDUS_RENDER_GRAPH_VISIBILITY_INPUTS)
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
LUDUS_SHADER_BINDING(LUDUS_GRAPH_VISIBILITY_BINDING) Texture2D<float4> GraphVisibility;
LUDUS_SHADER_BINDING(LUDUS_GRAPH_VISIBILITY_DEPTH_BINDING) Texture2D<float> GraphVisibilityDepth;
/// Load the raster first hit; capture variants record it as a RasterFirstHit event so paths
/// that start from the visibility buffer still begin at the camera.
SceneQuery
LoadVisibilitySurface(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, out SurfaceHit outHit)
{
#ifdef LUDUS_RAY_PATH_CAPTURE
    SceneQuery status = LoadVisibilitySurfaceWithoutCapture(scene, launch, inoutQueries, outHit);
    uint outcome = status == SceneQuery::Surface ? LUDUS_RAY_PATH_OUTCOME_HIT
                   : status == SceneQuery::Miss  ? LUDUS_RAY_PATH_OUTCOME_MISS
                                                 : LUDUS_RAY_PATH_OUTCOME_FAILURE;
    rayPathRejected = 0;
    AppendRayPathEvent(LUDUS_RAY_PATH_KIND_RASTER_FIRST_HIT,
                       launch.CameraRay.OriginWorld,
                       launch.CameraRay.DirectionWorld,
                       launch.CameraRay.MinDistanceWorld,
                       launch.CameraRay.MaxDistanceWorld,
                       outcome,
                       status == SceneQuery::Surface ? outHit.DistanceWorld : launch.CameraRay.MaxDistanceWorld,
                       status == SceneQuery::Surface ? outHit.TriangleIndex : LUDUS_GPU_PREVIEW_INVALID_TRIANGLE);
    return status;
#else
    return LoadVisibilitySurfaceWithoutCapture(scene, launch, inoutQueries, outHit);
#endif
}
Ray LudusVisibilityBufferZero0()
{
    Ray value;
    value.OriginWorld = float3(0.0f);
    value.MinDistanceWorld = 0.0f;
    value.DirectionWorld = float3(0.0f);
    value.MaxDistanceWorld = 0.0f;
    return value;
}
SurfaceHit LudusVisibilityBufferZero1()
{
    SurfaceHit value;
    value.IncomingRay = LudusVisibilityBufferZero0();
    value.PositionWorld = float3(0.0f);
    value.DistanceWorld = 0.0f;
    value.PositionErrorWorld = float3(0.0f);
    value.GeometricNormalWorld = float3(0.0f);
    value.ShadingNormalWorld = float3(0.0f);
    value.TangentWorld = float4(0.0f);
    value.TriangleIndex = 0u;
    value.Primitive = 0u;
    value.InstanceIndex = 0u;
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialSlot = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.EmitterIndex = 0u;
    value.SourceId = uint2(0u);
    value.Barycentric = float2(0.0f);
    value.TexcoordUv = float2(0.0f);
    value.IsFrontFace = false;
    value.IsValid = false;
    return value;
}
ScenePrimitive LudusVisibilityBufferZero2()
{
    ScenePrimitive value;
    value.Kind = ScenePrimitiveKind(0u);
    value.InstanceIndex = 0u;
    value.PrimitiveIndex = 0u;
    value.Generation = uint2(0u);
    return value;
}
SceneInteraction LudusVisibilityBufferZero3()
{
    SceneInteraction value;
    value.IncomingRay = LudusVisibilityBufferZero0();
    value.Primitive = LudusVisibilityBufferZero2();
    value.SourceId = uint2(0u);
    value.FeatureKey = 0u;
    value.DistanceWorld = 0.0f;
    value.PositionWorld = float3(0.0f);
    value.PositionErrorWorld = float3(0.0f);
    value.GeometricNormalWorld = float3(0.0f);
    value.ShadingNormalWorld = float3(0.0f);
    value.TangentWorld = float4(0.0f);
    value.TexcoordUv = float2(0.0f);
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialSlot = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.EmitterIndex = 0u;
    value.Codec = SceneHitCodec(0u);
    value.Payload = uint4(0u);
    value.IsFrontFace = false;
    value.IsValid = false;
    return value;
}
#endif
#line 123 "visibility_buffer.lusl"
static const uint VISIBILITY_BYTE_MASK = 255u;
static const uint VISIBILITY_BYTE_BITS = 8u;
static const uint VISIBILITY_HALF_BITS = 16u;
static const uint VISIBILITY_MAX_PRIMITIVE = 16777215u;
static const uint VISIBILITY_MAX_INSTANCE_COUNT = 254u;
static const float VISIBILITY_BYTE_SCALE = 255.0f;
#line 131 "visibility_buffer.lusl"
uint GetRasterPrimitiveIndex(float2 primitive)
{
    uint2 halves = uint2(round(primitive));
    return halves.x | (halves.y << VISIBILITY_HALF_BITS);
}
#line 139 "visibility_buffer.lusl"
float4 EncodeVisibility(uint instanceIndex, uint primitiveIndex)
{
    if ((instanceIndex >= VISIBILITY_MAX_INSTANCE_COUNT) || (primitiveIndex > VISIBILITY_MAX_PRIMITIVE))
    {
#line 142 "visibility_buffer.lusl"
        return float4(1.0f, 0.0f, 1.0f, 1.0f);
    }
#line 143 "visibility_buffer.lusl"
    uint4 bytes = uint4(primitiveIndex & VISIBILITY_BYTE_MASK, (primitiveIndex >> VISIBILITY_BYTE_BITS) & VISIBILITY_BYTE_MASK, (primitiveIndex >> VISIBILITY_HALF_BITS) & VISIBILITY_BYTE_MASK, instanceIndex + 1u);
#line 147 "visibility_buffer.lusl"
    return float4(bytes) / VISIBILITY_BYTE_SCALE;
}
#if defined(LUDUS_RENDER_GRAPH_VISIBILITY_INPUTS)
#line 247 "visibility_buffer.lusl"
uint FindVisibilityTriangle(SceneContext scene, uint instanceIndex, uint primitiveIndex)
{
    uint first = 0u;
    uint count = Counts.x;
    uint table = Counts.x * 16u;
    while (count != 0u)
    {
        uint step = count / 2u;
        uint middle = first + step;
        uint2 key = asuint(SceneValue(table + middle).xy);
        if ((key.x < instanceIndex) || ((key.x == instanceIndex) && (key.y < primitiveIndex)))
        {
            first = middle + 1u;
            count -= step + 1u;
        }
        else
        {
#line 263 "visibility_buffer.lusl"
            count = step;
        }
    }
#line 265 "visibility_buffer.lusl"
    if ((scene.Version != SCENE_INTERFACE_VERSION) || (first >= Counts.x))
    {
#line 266 "visibility_buffer.lusl"
        return SCENE_INVALID_INDEX;
    }
#line 267 "visibility_buffer.lusl"
    uint3 record = asuint(SceneValue(table + first).xyz);
    return ((record.x == instanceIndex) && (record.y == primitiveIndex)) ? record.z : SCENE_INVALID_INDEX;
}
#line 275 "visibility_buffer.lusl"
static const float VISIBILITY_COVERAGE_TOLERANCE_PIXELS = 1.0f / 16.0f;
#line 281 "visibility_buffer.lusl"
void MeasureVisibilityEdgeMiss(RayLaunch launch, float3 startWorld, float3 endWorld, out float outSegment, out float outMissSquared, out float outFootprintSquared)
{
#line 288 "visibility_buffer.lusl"
    Ray ray = launch.CameraRay;
    float3 edgeWorld = endWorld - startWorld;
    float3 startOffsetWorld = startWorld - ray.OriginWorld;
    float edgeAlongRay = dot(edgeWorld, ray.DirectionWorld);
#line 294 "visibility_buffer.lusl"
    float denominator = dot(edgeWorld, edgeWorld) - (edgeAlongRay * edgeAlongRay);
    outSegment = 0.0f;
    if (denominator > 0.0f)
    {
#line 297 "visibility_buffer.lusl"
        outSegment = saturate(((edgeAlongRay * dot(startOffsetWorld, ray.DirectionWorld)) - dot(edgeWorld, startOffsetWorld)) / denominator);
    }
#line 300 "visibility_buffer.lusl"
    float3 pointWorld = startWorld + (edgeWorld * outSegment);
    float distanceWorld = dot(pointWorld - ray.OriginWorld, ray.DirectionWorld);
    float3 rayPointWorld = ray.OriginWorld + (ray.DirectionWorld * distanceWorld);
    float3 missWorld = pointWorld - rayPointWorld;
    outMissSquared = dot(missWorld, missWorld);
    Ray right = MakeCameraRay(launch, float2(1.5f, 0.5f));
    Ray below = MakeCameraRay(launch, float2(0.5f, 1.5f));
    float3 rightOffsetWorld = (right.OriginWorld + (right.DirectionWorld * distanceWorld)) - rayPointWorld;
    float3 belowOffsetWorld = (below.OriginWorld + (below.DirectionWorld * distanceWorld)) - rayPointWorld;
    outFootprintSquared = min(dot(rightOffsetWorld, rightOffsetWorld), dot(belowOffsetWorld, belowOffsetWorld));
}
#line 313 "visibility_buffer.lusl"
bool IsCloserVisibilityEdge(float missSquared, float footprintSquared, bool hasBest, float bestMissSquared, float bestFootprintSquared)
{
#line 319 "visibility_buffer.lusl"
    if ((((IsFiniteBits(missSquared) == false) || (IsFiniteBits(footprintSquared) == false)) || (footprintSquared <= 0.0f)) || (missSquared > ((VISIBILITY_COVERAGE_TOLERANCE_PIXELS * VISIBILITY_COVERAGE_TOLERANCE_PIXELS) * footprintSquared)))
    {
        return false;
    }
#line 322 "visibility_buffer.lusl"
    return (hasBest == false) || ((missSquared * bestFootprintSquared) < (bestMissSquared * footprintSquared));
}
#line 329 "visibility_buffer.lusl"
[noinline]
bool TryFindVisibilityEdgePoint(RayLaunch launch, float3 position0World, float3 position1World, float3 position2World, out float2 outBarycentric)
{
#line 336 "visibility_buffer.lusl"
    outBarycentric = float2(0.0f);
    bool hasBest = false;
    float bestMissSquared = 0.0f;
    float bestFootprintSquared = 0.0f;
    float segment;
    float missSquared;
    float footprintSquared;
#line 344 "visibility_buffer.lusl"
    MeasureVisibilityEdgeMiss(launch, position0World, position1World, segment, missSquared, footprintSquared);
    if (IsCloserVisibilityEdge(missSquared, footprintSquared, hasBest, bestMissSquared, bestFootprintSquared) == true)
    {
        outBarycentric = float2(segment, 0.0f);
        hasBest = true;
        bestMissSquared = missSquared;
        bestFootprintSquared = footprintSquared;
    }
#line 353 "visibility_buffer.lusl"
    MeasureVisibilityEdgeMiss(launch, position1World, position2World, segment, missSquared, footprintSquared);
    if (IsCloserVisibilityEdge(missSquared, footprintSquared, hasBest, bestMissSquared, bestFootprintSquared) == true)
    {
        outBarycentric = float2(1.0f - segment, segment);
        hasBest = true;
        bestMissSquared = missSquared;
        bestFootprintSquared = footprintSquared;
    }
#line 362 "visibility_buffer.lusl"
    MeasureVisibilityEdgeMiss(launch, position2World, position0World, segment, missSquared, footprintSquared);
    if (IsCloserVisibilityEdge(missSquared, footprintSquared, hasBest, bestMissSquared, bestFootprintSquared) == true)
    {
        outBarycentric = float2(0.0f, 1.0f - segment);
        hasBest = true;
    }
    return hasBest;
}
#line 372 "visibility_buffer.lusl"
SceneQuery DecodeVisibilityTriangleHit(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, Ray ray, out uint outTriangleIndex, out float2 outBarycentric, out float outDistanceWorld)
{
#line 380 "visibility_buffer.lusl"
    outTriangleIndex = SCENE_INVALID_INDEX;
    outBarycentric = float2(0.0f);
    outDistanceWorld = 0.0f;
    if (((inoutQueries.HasFailed == true) || (any(launch.ExtentPixel == uint2(0u)) == true)) || (any(launch.PositionPixel >= launch.ExtentPixel) == true))
    {
#line 386 "visibility_buffer.lusl"
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    uint4 bytes = uint4(round(saturate(GraphVisibility.Load(int3(int2(launch.PositionPixel), 0))) * VISIBILITY_BYTE_SCALE));
    if (bytes.w == 0u)
    {
#line 391 "visibility_buffer.lusl"
        return SceneQuery::Miss;
    }
#line 392 "visibility_buffer.lusl"
    uint primitiveIndex = (bytes.x | (bytes.y << VISIBILITY_BYTE_BITS)) | (bytes.z << VISIBILITY_HALF_BITS);
    uint resolvedTriangle = FindVisibilityTriangle(scene, bytes.w - 1u, primitiveIndex);
    float depth = GraphVisibilityDepth.Load(int3(int2(launch.PositionPixel), 0));
    if ((((resolvedTriangle == SCENE_INVALID_INDEX) || (IsFiniteBits(depth) == false)) || (depth < 0.0f)) || (depth > 1.0f))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    TriangleData triangle = GetTriangle(scene, resolvedTriangle);
    float3 edge1World = triangle.Position1World - triangle.Position0World;
    float3 edge2World = triangle.Position2World - triangle.Position0World;
    float3 normalWorld = cross(edge1World, edge2World);
    float denominator = dot(normalWorld, normalWorld);
    if ((denominator <= 0.0f) || (IsFiniteBits(denominator) == false))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
#line 414 "visibility_buffer.lusl"
    float3 directionWorld = ray.DirectionWorld;
    float cosine = dot(directionWorld, normalWorld);
    float2 localBarycentric = float2(0.0f);
    float rayDistance = 0.0f;
    bool isInside = false;
    if (cosine != 0.0f)
    {
        rayDistance = dot(triangle.Position0World - ray.OriginWorld, normalWorld) / cosine;
        float3 offsetWorld = (ray.OriginWorld + (directionWorld * rayDistance)) - triangle.Position0World;
        localBarycentric = float2(dot(cross(offsetWorld, edge2World), normalWorld), dot(cross(edge1World, offsetWorld), normalWorld)) / denominator;
#line 426 "visibility_buffer.lusl"
        isInside = ((((IsFiniteBits(rayDistance) == true) && (rayDistance >= 0.0f)) && (IsFiniteBits(localBarycentric) == true)) && (all(localBarycentric >= float2(0.0f)) == true)) && ((localBarycentric.x + localBarycentric.y) <= 1.0f);
    }
#line 431 "visibility_buffer.lusl"
    if ((isInside == false) && (TryFindVisibilityEdgePoint(launch, triangle.Position0World, triangle.Position1World, triangle.Position2World, localBarycentric) == false))
    {
#line 437 "visibility_buffer.lusl"
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    outTriangleIndex = resolvedTriangle;
    outBarycentric = localBarycentric;
    outDistanceWorld = (isInside == true) ? rayDistance : dot(((triangle.Position0World + (edge1World * localBarycentric.x)) + (edge2World * localBarycentric.y)) - ray.OriginWorld, directionWorld);
#line 446 "visibility_buffer.lusl"
    if ((IsFiniteBits(outDistanceWorld) == false) || (outDistanceWorld < 0.0f))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
#line 458 "visibility_buffer.lusl"
SceneQuery LoadVisibilitySurfaceWithoutCapture(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, out SurfaceHit outHit)
{
#line 463 "visibility_buffer.lusl"
    outHit = LudusVisibilityBufferZero1();
    uint triangleIndex;
    float2 barycentric;
    float distanceWorld;
    SceneQuery status = DecodeVisibilityTriangleHit(scene, launch, inoutQueries, launch.CameraRay, triangleIndex, barycentric, distanceWorld);
#line 474 "visibility_buffer.lusl"
    if (status != SceneQuery::Surface)
    {
#line 475 "visibility_buffer.lusl"
        return status;
    }
#line 476 "visibility_buffer.lusl"
    outHit = GetSurfaceHit(scene, triangleIndex, barycentric);
    outHit.IncomingRay = launch.CameraRay;
    outHit.DistanceWorld = dot(outHit.PositionWorld - launch.CameraRay.OriginWorld, launch.CameraRay.DirectionWorld);
    outHit.IsFrontFace = dot(outHit.GeometricNormalWorld, -launch.CameraRay.DirectionWorld) > 0.0f;
    if (((outHit.IsValid == false) || (IsFiniteBits(outHit.DistanceWorld) == false)) || (outHit.DistanceWorld < 0.0f))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    return SceneQuery::Surface;
}
#line 491 "visibility_buffer.lusl"
SceneQuery LoadVisibilityInteraction(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, Ray ray, out SceneInteraction outInteraction)
{
#line 497 "visibility_buffer.lusl"
    outInteraction = LudusVisibilityBufferZero3();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 499 "visibility_buffer.lusl"
        return SceneQuery::Failure;
    }
#line 500 "visibility_buffer.lusl"
    if (IsSceneRayValid(ray) == false)
    {
        FailSceneQuery(inoutQueries, 6u);
        return SceneQuery::Failure;
    }
    uint triangleIndex;
    float2 barycentric;
    float distanceWorld;
    SceneQuery status = DecodeVisibilityTriangleHit(scene, launch, inoutQueries, ray, triangleIndex, barycentric, distanceWorld);
#line 515 "visibility_buffer.lusl"
    if (status != SceneQuery::Surface)
    {
#line 516 "visibility_buffer.lusl"
        return status;
    }
#line 517 "visibility_buffer.lusl"
    if ((distanceWorld < ray.MinDistanceWorld) || (distanceWorld > ray.MaxDistanceWorld))
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    outInteraction = MakeSceneTriangleInteraction(scene, triangleIndex, barycentric, ray, distanceWorld, false);
    if (outInteraction.IsValid == false)
    {
        FailSceneQuery(inoutQueries, 12u);
        return SceneQuery::Failure;
    }
    outInteraction.IsFrontFace = dot(outInteraction.GeometricNormalWorld, -ray.DirectionWorld) > 0.0f;
    return SceneQuery::Surface;
}
#line 537 "visibility_buffer.lusl"
SceneQuery ResolveHybridPrimaryInteraction(SceneContext scene, RayLaunch launch, inout RayQueryContext inoutQueries, PrimaryVisibilityRoute route, PrimarySensorContract contract, Ray ray, out SceneInteraction outInteraction)
{
#line 545 "visibility_buffer.lusl"
    outInteraction = LudusVisibilityBufferZero3();
    if ((inoutQueries.HasFailed == true) || (IsSceneQueryViewServed(scene, inoutQueries) == false))
    {
#line 547 "visibility_buffer.lusl"
        return SceneQuery::Failure;
    }
#line 548 "visibility_buffer.lusl"
    if (route == PrimaryVisibilityRoute::RayOnly)
    {
#line 549 "visibility_buffer.lusl"
        return TraceClosestInteraction(scene, inoutQueries, ray, outInteraction);
    }
#line 550 "visibility_buffer.lusl"
    if ((route != PrimaryVisibilityRoute::Hybrid) || (CanUseVisibilityPrimary(contract) == false))
    {
        FailSceneQuery(inoutQueries, 9u);
        return SceneQuery::Failure;
    }
    SceneInteraction rasterInteraction;
    SceneQuery rasterStatus = LoadVisibilityInteraction(scene, launch, inoutQueries, ray, rasterInteraction);
#line 561 "visibility_buffer.lusl"
    if (rasterStatus == SceneQuery::Failure)
    {
#line 562 "visibility_buffer.lusl"
        return SceneQuery::Failure;
    }
#line 563 "visibility_buffer.lusl"
    Ray proceduralRay = ray;
    if ((rasterStatus == SceneQuery::Surface) && (rasterInteraction.DistanceWorld < proceduralRay.MaxDistanceWorld))
    {
#line 565 "visibility_buffer.lusl"
        proceduralRay.MaxDistanceWorld = rasterInteraction.DistanceWorld;
    }
#line 566 "visibility_buffer.lusl"
    SceneInteraction proceduralInteraction;
    SceneQuery proceduralStatus = TraceClosestProceduralInteraction(scene, inoutQueries, proceduralRay, MakeScenePrimitiveExclusions(), proceduralInteraction);
#line 572 "visibility_buffer.lusl"
    if (proceduralStatus == SceneQuery::Failure)
    {
#line 573 "visibility_buffer.lusl"
        return SceneQuery::Failure;
    }
#line 574 "visibility_buffer.lusl"
    if ((rasterStatus == SceneQuery::Surface) && (proceduralStatus == SceneQuery::Surface))
    {
        outInteraction = (IsSceneInteractionCloser(proceduralInteraction, rasterInteraction) == true) ? proceduralInteraction : rasterInteraction;
#line 579 "visibility_buffer.lusl"
        return SceneQuery::Surface;
    }
    if (proceduralStatus == SceneQuery::Surface)
    {
        outInteraction = proceduralInteraction;
        return SceneQuery::Surface;
    }
    if (rasterStatus == SceneQuery::Surface)
    {
        outInteraction = rasterInteraction;
        return SceneQuery::Surface;
    }
    return SceneQuery::Miss;
}
#endif
// clang-format on
