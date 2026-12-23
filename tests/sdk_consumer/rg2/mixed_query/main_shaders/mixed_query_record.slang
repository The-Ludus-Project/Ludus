#pragma once

// One query case. Diagnostics: status, failure reason or MIXED_QUERY_NO_FAILURE, surface and visibility queries. The ray
// words repeat the query the case ends with, so the CPU oracle answers the same ray.
struct MixedQueryCaseRecord
{
    uint4 Diagnostics;
    float4 OriginAndMinimumWorld;
    float4 DirectionAndMaximumWorld;
    uint4 Header;   ///< SceneHitRecord.Header of the case's interaction.
    uint4 Identity; ///< SceneHitRecord.Identity.
    uint4 Payload;  ///< SceneHitRecord.Payload.
    uint4 Source;   ///< Source low and high words, primitive kind, 1 for a front face.
    float4 PositionAndDistanceWorld;
    float4 NormalAndCosineWorld; ///< Geometric normal and its dot product with the shading normal.
    float4 MaterialColor;        ///< Evaluated base colour and roughness.
    uint4 Material;              ///< Source material index, 1 when valid, 1 when a decoded record equals its source.
};
