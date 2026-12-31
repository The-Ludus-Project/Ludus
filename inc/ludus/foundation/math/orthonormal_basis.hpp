#pragma once
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/vector.hpp>

// Thanks to Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler, Max Liani and Ryusuke
// Villemin, "Building an Orthonormal Basis, Revisited", JCGT 6(1), 2017, sections 2-4 and Listing 3,
// https://jcgt.org/published/0006/01/01/ : their branchless construction, which removes the cancellation of
// Frisvad's original formula near the negative z pole. This version treats negative zero as nonnegative.
// orthonormal_basis.slang is the shader port.

namespace ludus::foundation::math
{
/// Two unit tangents that complete a unit normal to a right-handed orthonormal basis.
struct OrthonormalBasis final
{
    Vector3 Tangent;   ///< First tangent axis.
    Vector3 Bitangent; ///< Second tangent axis; Cross(Tangent, Bitangent) is the normal.
};

/// Complete a finite unit normal to a right-handed orthonormal basis: Cross(Tangent, Bitangent) == normal.
/// The basis is continuous except across the z = 0 plane, where the construction switches hemispheres, so a
/// sample mapping built on it changes there; it is exact at both poles. Duff et al.'s published binary32
/// counterexamples for Frisvad's formula stay orthonormal within 2e-6.
/// @param normal Finite unit normal. Other inputs give unspecified, possibly nonfinite, axes.
/// @return The tangent and bitangent.
/// @note No allocation or thread affinity. The shader port in orthonormal_basis.slang returns the same axes
/// through two out parameters.
[[nodiscard]] OrthonormalBasis MakeOrthonormalBasis(const Vector3& normal) noexcept;
} // namespace ludus::foundation::math
