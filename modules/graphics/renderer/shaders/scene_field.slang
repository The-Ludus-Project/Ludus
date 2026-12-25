// Generated from scene_field.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Bounded signed-distance fields of the scene and the "Field" provider of scene query interface v2 (scene_query.slang
// includes this file). A field is a rounded box under an affine transform; bounded_field.hpp owns its description and
// bounded_field.cpp runs the same march in binary64. Every query clips the ray to each field's bounds and marches what
// is left within the field's authored step budget.
//
// Rules. The ray parameter is the world distance, so a step is conservative under any affine map. A march converges
// where the field falls below its tolerance: LUDUS_FIELD_TOLERANCE_WORLD metres, or the rounding of the coordinates
// that enter it if that is larger. A ray that starts inside hits the far side. A march that runs out of steps answers
// nothing: it reports the distance up to which the ray is certified clear and never becomes a miss.
//
// Thanks to John C. Hart, "Sphere Tracing: A Geometric Method for the Antialiased Ray Tracing of Implicit Surfaces",
// The Visual Computer 12 (1996), pp. 527-545, https://doi.org/10.1007/s003710050084, for bounding each step by the
// field's Lipschitz constant, and to Inigo Quilez, "Distance functions",
// https://iquilezles.org/articles/distfunctions/, for the exact rounded-box distance. Ludus steps farther than Hart: a
// rounded box is convex, so the field along a ray is convex and its tangent reaches zero no later than the field does.
// That tangent step is never shorter than the Lipschitz step, converges on a tangent ray, and a rising field proves a
// miss. An evaluator that is not convex must use the Lipschitz step alone.
// The directory's offset, field count and first instance; zero count for a scene without fields.
// March every field over [ray.MinDistanceWorld, maximumDistanceWorld]: the closest hit with stable ties, or the first
// one for visibility.
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
SceneField LudusSceneFieldZero0()
{
    SceneField value;
    value.InstanceIndex = 0u;
    value.SourceId = uint2(0u);
    value.OriginWorld = float3(0.0f);
    value.WorldToLocal = float3x3(0.0f);
    value.LocalToWorld = float3x3(0.0f);
    value.HalfExtentLocal = float3(0.0f);
    value.RadiusLocal = 0.0f;
    value.ToleranceLocal = 0.0f;
    value.UnitLengthWorld = 0.0f;
    value.MaximumSteps = 0u;
    value.MaterialIndex = 0u;
    value.SourceMaterialIndex = 0u;
    value.MaterialKind = SceneMaterialKind(0u);
    value.IsValid = false;
    return value;
}
SceneFieldHit LudusSceneFieldZero1()
{
    SceneFieldHit value;
    value.Index = 0u;
    value.DistanceWorld = 0.0f;
    value.PointLocal = float3(0.0f);
    value.IsUndecided = false;
    value.UndecidedWorld = 0.0f;
    return value;
}
#line 53 "scene_field.lusl"
struct SceneField
{
    uint InstanceIndex;
    uint2 SourceId;
    float3 OriginWorld;
    float3x3 WorldToLocal;
    float3x3 LocalToWorld;
    float3 HalfExtentLocal;
    float RadiusLocal;
    float ToleranceLocal;
    float UnitLengthWorld;
    uint MaximumSteps;
    uint MaterialIndex;
    uint SourceMaterialIndex;
    SceneMaterialKind MaterialKind;
    bool IsValid;
};
#line 71 "scene_field.lusl"
struct SceneFieldSample
{
    float DistanceLocal;
    float3 GradientLocal;
};
#line 77 "scene_field.lusl"
struct SceneFieldHit
{
    uint Index;
    float DistanceWorld;
    float3 PointLocal;
    bool IsUndecided;
    float UndecidedWorld;
};
#line 87 "scene_field.lusl"
uint3 LoadSceneFieldDirectory(SceneContext scene)
{
    uint4 analytic = LoadSceneAnalyticHeader(scene);
    if (analytic.w == 0u)
    {
#line 91 "scene_field.lusl"
        return uint3(0u);
    }
#line 92 "scene_field.lusl"
    uint voxels = analytic.w + (analytic.z * 8u);
    uint offset = asuint(SceneValue(voxels)[2u]);
    if (offset == 0u)
    {
#line 95 "scene_field.lusl"
        return uint3(0u);
    }
#line 96 "scene_field.lusl"
    return uint3(voxels + offset, asuint(SceneValue(voxels + offset).xy));
}
SceneField LoadSceneField(uint3 directory, uint index)
{
    SceneField result;
    uint base = (directory.x + 1u) + (index * 9u);
    float4 inverseX = SceneValue(base);
    float4 inverseY = SceneValue(base + 1u);
    float4 inverseZ = SceneValue(base + 2u);
    float4 rowX = SceneValue(base + 3u);
    float4 rowY = SceneValue((base + 3u) + 1u);
    float4 rowZ = SceneValue((base + 3u) + 2u);
    float4 march = SceneValue(base + 6u);
    uint4 source = asuint(SceneValue(base + 7u));
    result.InstanceIndex = directory.z + index;
    result.SourceId = source.xy;
    result.OriginWorld = float3(rowX.w, rowY.w, rowZ.w);
    result.WorldToLocal = float3x3(inverseX.xyz, inverseY.xyz, inverseZ.xyz);
    result.LocalToWorld = float3x3(rowX.xyz, rowY.xyz, rowZ.xyz);
    result.HalfExtentLocal = float3(inverseX.w, inverseY.w, inverseZ.w);
    result.RadiusLocal = march.x;
    result.ToleranceLocal = march.y;
    result.UnitLengthWorld = march.z;
    result.MaximumSteps = asuint(march.w);
    result.MaterialIndex = source.z;
    result.SourceMaterialIndex = source.w;
    result.MaterialKind = SceneMaterialKind(asuint(SceneValue(base + 8u).x));
    result.IsValid = true;
    return result;
}
#line 128 "scene_field.lusl"
uint GetSceneFieldCount(SceneContext scene)
{
    return LoadSceneFieldDirectory(scene).y;
}
#line 133 "scene_field.lusl"
SceneField GetSceneField(SceneContext scene, uint index)
{
    uint3 directory = LoadSceneFieldDirectory(scene);
    if (index >= directory.y)
    {
        SceneField missing = LudusSceneFieldZero0();
        return missing;
    }
    return LoadSceneField(directory, index);
}
#line 144 "scene_field.lusl"
SceneFieldSample EvaluateSceneField(SceneField field, float3 positionLocal)
{
    float3 offset = abs(positionLocal) - field.HalfExtentLocal;
    float3 outside = max(offset, float3(0.0f));
    float outsideLength = length(outside);
    float nearest = max(offset.x, max(offset.y, offset.z));
    float3 magnitude = (offset.x == nearest) ? float3(1.0f, 0.0f, 0.0f) : ((offset.y == nearest) ? float3(0.0f, 1.0f, 0.0f) : float3(0.0f, 0.0f, 1.0f));
#line 153 "scene_field.lusl"
    if (outsideLength > 0.0f)
    {
#line 154 "scene_field.lusl"
        magnitude = outside / outsideLength;
    }
#line 155 "scene_field.lusl"
    SceneFieldSample result;
    result.DistanceLocal = (outsideLength + min(nearest, 0.0f)) - field.RadiusLocal;
    result.GradientLocal = float3((positionLocal.x < 0.0f) ? (-magnitude.x) : magnitude.x, (positionLocal.y < 0.0f) ? (-magnitude.y) : magnitude.y, (positionLocal.z < 0.0f) ? (-magnitude.z) : magnitude.z);
#line 160 "scene_field.lusl"
    return result;
}
#line 165 "scene_field.lusl"
bool TryGetSceneFieldNormal(SceneField field, float3 positionLocal, out float3 outNormalLocal)
{
    outNormalLocal = float3(0.0f);
    float3 gradient = EvaluateSceneField(field, positionLocal).GradientLocal;
    float probe = field.ToleranceLocal * 4.0f;
    float change = EvaluateSceneField(field, positionLocal + (gradient * probe)).DistanceLocal - EvaluateSceneField(field, positionLocal - (gradient * probe)).DistanceLocal;
#line 172 "scene_field.lusl"
    if ((change >= probe) == false)
    {
#line 173 "scene_field.lusl"
        return false;
    }
#line 174 "scene_field.lusl"
    outNormalLocal = gradient;
    return true;
}
#line 178 "scene_field.lusl"
uint4 GetSceneFieldTieKey(SceneField field)
{
    return uint4(field.SourceId.y, field.SourceId.x, field.InstanceIndex, 0u);
}
#line 183 "scene_field.lusl"
enum class SceneFieldMarch : uint
{
    Miss = 0u,
    Hit = 1u,
    Undecided = 2u,
};
#line 192 "scene_field.lusl"
SceneFieldMarch MarchSceneField(SceneField field, Ray ray, float maximumDistanceWorld, out float outDistanceWorld, out float3 outPositionLocal)
{
#line 198 "scene_field.lusl"
    outDistanceWorld = 0.0f;
    outPositionLocal = float3(0.0f);
    float3 origin = mul(field.WorldToLocal, ray.OriginWorld - field.OriginWorld);
    float3 direction = mul(field.WorldToLocal, ray.DirectionWorld);
    float speed = length(direction);
    float3 extent = field.HalfExtentLocal + float3(field.RadiusLocal);
#line 205 "scene_field.lusl"
    float reach = (2.0f * length(origin)) + length(extent);
    float tolerance = max(field.ToleranceLocal, 0.000001f * reach);
    extent += float3(tolerance);
    if ((speed > 0.0f) == false)
    {
#line 209 "scene_field.lusl"
        return SceneFieldMarch::Miss;
    }
#line 210 "scene_field.lusl"
    float nearWorld = ray.MinDistanceWorld;
    float farWorld = FLOAT32_MAX;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        if (direction[axis] == 0.0f)
        {
            if (abs(origin[axis]) > extent[axis])
            {
#line 217 "scene_field.lusl"
                return SceneFieldMarch::Miss;
            }
#line 218 "scene_field.lusl"
            continue;
        }
        float lower = ((-extent[axis]) - origin[axis]) / direction[axis];
        float upper = (extent[axis] - origin[axis]) / direction[axis];
        nearWorld = max(nearWorld, min(lower, upper));
        farWorld = min(farWorld, max(lower, upper));
    }
    if (((nearWorld <= farWorld) && (nearWorld <= maximumDistanceWorld)) == false)
    {
#line 226 "scene_field.lusl"
        return SceneFieldMarch::Miss;
    }
#line 227 "scene_field.lusl"
    float current = nearWorld;
#line 229 "scene_field.lusl"
    float clearWorld = nearWorld;
    float side = 1.0f;
    SceneFieldSample sampled = EvaluateSceneField(field, origin + (direction * current));
    uint steps = 1u;
    bool isEvaluated = true;
    if (sampled.DistanceLocal < (-tolerance))
    {
#line 237 "scene_field.lusl"
        clearWorld = nearWorld - (sampled.DistanceLocal / speed);
        current = farWorld;
        side = (-1.0f);
        isEvaluated = false;
    }
    bool hasConverged = false;
#line 244 "scene_field.lusl"
    for (uint turn = 0u; (turn <= field.MaximumSteps) && (hasConverged == false); turn++)
    {
        if (isEvaluated == false)
        {
            if (steps >= field.MaximumSteps)
            {
#line 249 "scene_field.lusl"
                break;
            }
#line 250 "scene_field.lusl"
            sampled = EvaluateSceneField(field, origin + (direction * current));
            steps += 1u;
        }
        isEvaluated = false;
        float slope = dot(sampled.GradientLocal, direction) * side;
        if ((sampled.DistanceLocal > 0.0f) && (slope >= 0.0f))
        {
#line 259 "scene_field.lusl"
            if (side > 0.0f)
            {
#line 260 "scene_field.lusl"
                return SceneFieldMarch::Miss;
            }
#line 261 "scene_field.lusl"
            break;
        }
        if (sampled.DistanceLocal <= tolerance)
        {
            hasConverged = true;
            continue;
        }
        current -= (side * sampled.DistanceLocal) / slope;
        if (side > 0.0f)
        {
            clearWorld = current;
            if (((current <= farWorld) && (current <= maximumDistanceWorld)) == false)
            {
#line 273 "scene_field.lusl"
                return SceneFieldMarch::Miss;
            }
        }
    }
#line 276 "scene_field.lusl"
    if (hasConverged == false)
    {
        outDistanceWorld = clearWorld;
        return SceneFieldMarch::Undecided;
    }
#line 282 "scene_field.lusl"
    float slope = dot(sampled.GradientLocal, direction) * side;
    if (slope < 0.0f)
    {
        float polished = current - ((side * sampled.DistanceLocal) / slope);
        SceneFieldSample refined = EvaluateSceneField(field, origin + (direction * polished));
        if ((polished >= ray.MinDistanceWorld) && (abs(refined.DistanceLocal) < abs(sampled.DistanceLocal)))
        {
            current = polished;
            sampled = refined;
        }
    }
    if (current > maximumDistanceWorld)
    {
#line 294 "scene_field.lusl"
        return SceneFieldMarch::Miss;
    }
#line 295 "scene_field.lusl"
    outDistanceWorld = current;
    outPositionLocal = (origin + (direction * current)) - (sampled.GradientLocal * sampled.DistanceLocal);
    return SceneFieldMarch::Hit;
}
#line 301 "scene_field.lusl"
SceneFieldHit TraceSceneFields(SceneContext scene, Ray ray, float maximumDistanceWorld, bool isVisibility, uint2 excluded)
{
#line 304 "scene_field.lusl"
    SceneFieldHit result = LudusSceneFieldZero1();
    result.Index = SCENE_INVALID_INDEX;
    float closestWorld = maximumDistanceWorld;
    uint4 chosenKey = uint4(0u);
    uint3 directory = LoadSceneFieldDirectory(scene);
    for (uint index = 0u; index < directory.y; index++)
    {
        if (any(uint2(index) == excluded) == true)
        {
#line 312 "scene_field.lusl"
            continue;
        }
#line 313 "scene_field.lusl"
        SceneField field = LoadSceneField(directory, index);
        float distanceWorld;
        float3 positionLocal;
        SceneFieldMarch march = MarchSceneField(field, ray, closestWorld, distanceWorld, positionLocal);
        if (march == SceneFieldMarch::Undecided)
        {
            result.UndecidedWorld = (result.IsUndecided == true) ? min(result.UndecidedWorld, distanceWorld) : distanceWorld;
            result.IsUndecided = true;
        }
        if (march != SceneFieldMarch::Hit)
        {
#line 323 "scene_field.lusl"
            continue;
        }
#line 324 "scene_field.lusl"
        uint4 key = GetSceneFieldTieKey(field);
        if (((result.Index != SCENE_INVALID_INDEX) && (distanceWorld == closestWorld)) && (IsSceneTieKeyBefore(key, chosenKey) == false))
        {
            continue;
        }
#line 328 "scene_field.lusl"
        closestWorld = distanceWorld;
        chosenKey = key;
        result.Index = index;
        result.DistanceWorld = distanceWorld;
        result.PointLocal = positionLocal;
        if (isVisibility == true)
        {
#line 334 "scene_field.lusl"
            return result;
        }
    }
#line 336 "scene_field.lusl"
    return result;
}
// clang-format on
