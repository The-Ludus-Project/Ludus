// Generated from shading_normal.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Shading normals clipped to the hemisphere of the outgoing direction; the GPU port of FoundationMath's
// shading_normal.hpp with the same operations. Thanks to Christoph Peters, "BRDF Importance Sampling for Polygonal
// Lights", ACM Transactions on Graphics 40(4), Article 140, 2021, section 6.1, https://doi.org/10.1145/3450626.3459672:
// "Shading normals get clipped to the hemisphere of the outgoing light direction to avoid black pixels due to normal
// mapping." Implemented from the paper's text; the construction and the margin are Ludus's (FoundationMath module page,
// "Shading normal clipping").
// SHADING_NORMAL_MINIMUM_OUTGOING_COSINE of the C++ header: section 6.1 names no margin, and the standard BSDF is zero
// for an outgoing direction on the shading horizon.
#line 12 "shading_normal.lusl"
static const float SHADING_NORMAL_MINIMUM_OUTGOING_COSINE = 0.01f;
#line 20 "shading_normal.lusl"
float3 ClipShadingNormalToOutgoingHemisphere(float3 normalWorld, float3 outgoingDirectionWorld)
{
    float cosine = dot(normalWorld, outgoingDirectionWorld);
    if (cosine >= SHADING_NORMAL_MINIMUM_OUTGOING_COSINE)
    {
        return normalWorld;
    }
#line 28 "shading_normal.lusl"
    return normalize(normalWorld + ((SHADING_NORMAL_MINIMUM_OUTGOING_COSINE - cosine) * outgoingDirectionWorld));
}
// clang-format on
