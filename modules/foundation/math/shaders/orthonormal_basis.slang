#pragma once

// Orthonormal basis of a unit normal: a port of FoundationMath's ludus/foundation/math/orthonormal_basis.hpp
// with the same arithmetic. modules/graphics/renderer/tests/orthonormal_basis_gpu_tests.cpp checks it on
// every GPU backend against the CPU reference.
// Thanks to Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
// Villemin, "Building an Orthonormal Basis, Revisited", JCGT 6(1), 2017, sections 2-4 and Listing 3,
// https://jcgt.org/published/0006/01/01/ : their branchless construction, which removes the cancellation of
// Frisvad's original formula near the negative z pole. This version treats negative zero as nonnegative.

/// Complete a finite unit normal to a right-handed orthonormal basis: cross(outTangent, outBitangent) == normal.
/// The basis switches hemispheres across z = 0 and is exact at both poles; other inputs give unspecified axes.
void MakeOrthonormalBasis(in float3 normal, out float3 outTangent, out float3 outBitangent)
{
    float orientation = normal.z >= 0 ? 1.0f : -1.0f;
    float a = -1.0f / (orientation + normal.z);
    float b = normal.x * normal.y * a;
    outTangent = float3(1.0f + orientation * normal.x * normal.x * a, orientation * b, -orientation * normal.x);
    outBitangent = float3(b, orientation + normal.y * normal.y * a, -normal.y);
}
