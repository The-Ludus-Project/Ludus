#include <ludus/foundation/math/orthonormal_basis.hpp>

// Duff et al., "Building an Orthonormal Basis, Revisited", JCGT 6(1), 2017, Listing 3:
// https://jcgt.org/published/0006/01/01/ . orthonormal_basis.slang is the shader port.

namespace ludus::foundation::math
{
OrthonormalBasis MakeOrthonormalBasis(const Vector3& normal) noexcept
{
    const float32 orientation = normal.Z >= 0 ? 1.0F : -1.0F;
    const float32 a = -1.0F / (orientation + normal.Z);
    const float32 b = normal.X * normal.Y * a;
    OrthonormalBasis basis;
    basis.Tangent =
    {
        .X = 1.0F + orientation * normal.X * normal.X * a,
        .Y = orientation * b,
        .Z = -orientation * normal.X,
    };
    basis.Bitangent =
    {
        .X = b,
        .Y = orientation + normal.Y * normal.Y * a,
        .Z = -normal.Y,
    };
    return basis;
}
} // namespace ludus::foundation::math
