#pragma once

// Per-pixel output of the shared path estimator (identical layout for RayOnly and Hybrid routes).
struct SharedPrimaryPathRecord
{
    float4 RadianceAndCount; // xyz = raw linear radiance, w = vertex count
    float4 DirectLight;      // xyz = raw linear NEE contribution, w = accepted light sample count
    uint4 FirstHit;          // x = (kind << 28) | primitive, y = sourceId.x, z = asuint(distanceWorld), w = status
    uint4 Continuation;      // x = (kind << 28) | primitive, y = asuint(distanceWorld), z = seed.x, w = failure
};

// Output of one structured probe case.
struct SharedPrimaryCaseRecord
{
    uint4 Identity;             // x = status, y = kind, z = primitiveIndex, w = failure
    float4 Geometry;            // xyz = positionWorld, w = distanceWorld
    float4 NormalWorldAndFlags; // xyz = geometricNormalWorld, w = isFrontFace (1 or 0)
    uint4 Extra;                // x = selectedRoute, y = surfaceQueries, z = visibilityQueries, w = sourceId.x
};
