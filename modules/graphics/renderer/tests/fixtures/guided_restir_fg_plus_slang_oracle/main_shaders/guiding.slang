#include "storage.slang"

bool HasPreviousFgPool(RWStructuredBuffer<uint4> inputWords, SceneContext scene, RayLaunch launch)
{
    return launch.SampleIndex > 0 && all(inputWords[0] == uint4(scene.Generation, launch.ExtentPixel)) == true &&
           all(inputWords[1] == uint4(launch.Seed, launch.SampleIndex, FG_VERSION)) == true;
}
float3 UpdateGuideDirections(SceneContext scene,
                             RayLaunch launch,
                             inout RayQueryContext queries,
                             UpdateGuideDirectionsResources resources)
{
    if (HasFgPoolCapacity(resources.Pool.Words, scene, launch, queries) == false)
        return float3(0);
    bool hasHistory = HasPreviousFgPool(resources.Pool.Words, scene, launch);
    uint lightCount = GetLightCount(scene);
    for (uint light = GetFgPixel(launch); light < lightCount; light += GetFgPixelCount(launch))
    {
        uint address = GetFgLightAddress(light);
        uint total = 0;
        if (hasHistory == true)
            for (uint cell = 0; cell < FG_DIRECTION_CELLS; ++cell)
                total += resources.Pool.Words[address + 1 + cell].y;
        for (uint cell = 0; cell < FG_DIRECTION_CELLS; ++cell)
        {
            uint4 entry = resources.Pool.Words[address + 1 + cell];
            float probability = hasHistory == true ? asfloat(entry.x) : 1 / float(FG_DIRECTION_CELLS);
            if (total > 0)
                probability = lerp(probability, float(entry.y) / float(total), FG_GUIDING_ALPHA);
#if defined(LUDUS_FG_USE_FROZEN_TEST_GUIDE)
            probability = GetFgFrozenTestProbability(cell);
#endif
            resources.Pool.Words[address + 1 + cell] = uint4(asuint(probability), 0, 0, 0);
        }
        uint4 header = resources.Pool.Words[address];
        resources.Pool.Words[address] = uint4(hasHistory == true ? header.x : 0, 0, total, hasHistory == true ? 1 : 0);
    }
    return float3(0);
}
// One serial reduction/prefix over at most FG_MAXIMUM_LIGHTS light entries. The directions
// update is parallel; the prefix is deliberately simple and bounded, not a performance claim.
float3 UpdateGuideLights(SceneContext scene,
                         RayLaunch launch,
                         inout RayQueryContext queries,
                         UpdateGuideLightsResources resources)
{
    if (HasFgPoolCapacity(resources.Pool.Words, scene, launch, queries) == false || GetFgPixel(launch) != 0)
        return float3(0);
    uint lightCount = GetLightCount(scene);
    uint finiteCount = 0;
    uint totalContribution = 0;
    for (uint light = 0; light < lightCount; ++light)
    {
        uint kind = GetLightInfo(scene, light).Kind;
        if (kind == SceneLightKind::Mesh || kind == SceneLightKind::Point || kind == SceneLightKind::Spot)
        {
            ++finiteCount;
            totalContribution += resources.Pool.Words[GetFgLightAddress(light)].z;
        }
    }
    uint requestedPaths = max(finiteCount, min(FG_PHOTON_PATHS, GetFgPixelCount(launch)));
    if (requestedPaths > GetFgPixelCount(launch))
    {
        FailSceneQuery(queries, LUDUS_SCENE_FAILURE_PHOTON_CAPACITY);
        return float3(0);
    }
    uint cumulative = 0;
    for (uint light = 0; light < lightCount; ++light)
    {
        uint address = GetFgLightAddress(light);
        uint4 header = resources.Pool.Words[address];
        uint kind = GetLightInfo(scene, light).Kind;
        bool isFinite = kind == SceneLightKind::Mesh || kind == SceneLightKind::Point || kind == SceneLightKind::Spot;
        float probability = isFinite == true ? 1 / float(finiteCount) : 0;
        if (header.w != 0 && IS_FG_GUIDING_ENABLED == true && isFinite == true)
        {
            probability = asfloat(header.x);
            if (totalContribution > 0)
                probability = lerp(probability, float(header.z) / float(totalContribution), FG_GUIDING_ALPHA);
        }
        uint count = isFinite == true ? uint(floor(1 + probability * float(requestedPaths - finiteCount))) : 0;
        cumulative += count;
        resources.Pool.Words[address] = uint4(asuint(probability), cumulative, count, 0);
    }
    resources.Pool.Words[0] = uint4(scene.Generation, launch.ExtentPixel);
    resources.Pool.Words[1] = uint4(launch.Seed, launch.SampleIndex + 1, FG_VERSION);
    resources.Pool.Words[2] = uint4(lightCount, cumulative, 0, 0);
    resources.Pool.Words[3] = uint4(0);
    return float3(0);
}
