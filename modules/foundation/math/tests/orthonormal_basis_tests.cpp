#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/orthonormal_basis.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;

namespace
{
// Bounds unit-length, dot-product and determinant residuals of binary32 arithmetic.
constexpr float32 BASIS_TOLERANCE = 2e-6F;
constexpr float32 Z_SIGN_BOUNDARY_OFFSET = 1e-5F;

void RequireOrthonormalBasis(const math::Vector3& normal)
{
    const math::OrthonormalBasis basis = math::MakeOrthonormalBasis(normal);
    const math::Vector3& tangent = basis.Tangent;
    const math::Vector3& bitangent = basis.Bitangent;
    REQUIRE(math::IsFinite(tangent) == true);
    REQUIRE(math::IsFinite(bitangent) == true);
    CHECK(math::Abs(math::Dot(tangent, tangent) - 1) < BASIS_TOLERANCE);
    CHECK(math::Abs(math::Dot(bitangent, bitangent) - 1) < BASIS_TOLERANCE);
    CHECK(math::Abs(math::Dot(normal, tangent)) < BASIS_TOLERANCE);
    CHECK(math::Abs(math::Dot(normal, bitangent)) < BASIS_TOLERANCE);
    CHECK(math::Abs(math::Dot(tangent, bitangent)) < BASIS_TOLERANCE);
    CHECK(math::Abs(math::Dot(math::Cross(tangent, bitangent), normal) - 1) < BASIS_TOLERANCE);
}
} // namespace

TEST_CASE("Orthonormal bases stay orthonormal and right-handed at both poles", "[math][orthonormal-basis]")
{
    // Duff et al., Section 2: Frisvad's formula loses orthogonality on the first and handedness on the second.
    // Keep their rounded binary32 inputs; re-normalizing can hide the loss of precision.
    constexpr usize NORMAL_COUNT = 8;
    const StaticArray<math::Vector3, NORMAL_COUNT> normals{{
        {0.00038527316F, 0.00038460016F, -0.99999988079F},
        {-0.00019813581F, -0.00008946839F, -0.99999988079F},
        {0, 0, -1},
        {0, 0, 1},
        {1, 0, -Z_SIGN_BOUNDARY_OFFSET},
        {1, 0, Z_SIGN_BOUNDARY_OFFSET},
        {1, 0, -0.0F},
        {1, 0, 0.0F},
    }};
    for (const math::Vector3& normal : normals)
    {
        CAPTURE(normal.X, normal.Y, normal.Z);
        RequireOrthonormalBasis(normal);
    }
}

TEST_CASE("Orthonormal bases cover a sweep of unit normals", "[math][orthonormal-basis]")
{
    constexpr uint32 STEPS = 24;
    const float32 pi = static_cast<float32>(math::kPi);
    for (uint32 i = 0; i <= STEPS; ++i)
    {
        const float32 polar = pi * static_cast<float32>(i) / static_cast<float32>(STEPS);
        for (uint32 j = 0; j < STEPS; ++j)
        {
            const float32 azimuth = 2 * pi * static_cast<float32>(j) / static_cast<float32>(STEPS);
            const math::Vector3 normal{
                math::Sin(polar) * math::Cos(azimuth),
                math::Sin(polar) * math::Sin(azimuth),
                math::Cos(polar),
            };
            const float32 length = math::Length(normal);
            CAPTURE(i, j);
            RequireOrthonormalBasis({normal.X / length, normal.Y / length, normal.Z / length});
        }
    }
}
