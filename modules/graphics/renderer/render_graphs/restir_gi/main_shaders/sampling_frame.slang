#pragma once

/// Complete a finite unit normal to a right-handed orthonormal frame for hemisphere sampling.
/// Thanks to Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
/// Villemin, "Building an Orthonormal Basis, Revisited", JCGT 6(1), 2017, Section 3, Listing 3,
/// https://jcgt.org/published/0006/01/01/. This version treats negative zero as nonnegative.
void MakeTangentFrame(in float3 normalWorld, out float3 outTangentWorld, out float3 outBitangentWorld)
{
    float orientation = normalWorld.z >= 0 ? 1.0f : -1.0f;
    float a = -1.0f / (orientation + normalWorld.z);
    float b = normalWorld.x * normalWorld.y * a;
    outTangentWorld =
        float3(1.0f + orientation * normalWorld.x * normalWorld.x * a, orientation * b, -orientation * normalWorld.x);
    outBitangentWorld = float3(b, orientation + normalWorld.y * normalWorld.y * a, -normalWorld.y);
}
