// Quaternion construction, action agreement, q/-q equivalence, rotation-between
// (equal/opposite/near-opposite), matrix conversion, shortest-path interpolation.

#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/quaternion.hpp>

#include "math_oracle.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::foundation::math;
namespace mt = ludus::math_test;

namespace
{
[[nodiscard]] bool CloseVec(Vector3 a, Vector3 b, float t = 1e-5f)
{
    return std::fabs(a.X - b.X) <= t && std::fabs(a.Y - b.Y) <= t && std::fabs(a.Z - b.Z) <= t;
}
} // namespace

TEST_CASE("Axis-angle +90 about Z maps X to Y, matches oracle", "[math][quaternion]")
{
    Quaternion q{};
    REQUIRE(TryFromAxisAngle(Vector3{0, 0, 1}, kHalfPiF, q) == MathStatus::Success);
    const Vector3 r = Rotate(q, Vector3{1, 0, 0});
    REQUIRE(CloseVec(r, Vector3{0, 1, 0}));
    REQUIRE(CloseVec(r, mt::RotateReference(q, Vector3{1, 0, 0})));
    REQUIRE(std::fabs(mt::QuatLen(q) - 1.0) < 2e-6);
}

TEST_CASE("Rotate agrees with Matrix3(q)*v on an asymmetric vector", "[math][quaternion]")
{
    Quaternion q{};
    REQUIRE(TryFromAxisAngle(Vector3{0.3f, 0.6f, 0.2f}, 1.1f, q) == MathStatus::Success);
    const Vector3 v{1.0f, -2.0f, 3.0f};
    const Vector3 byQuat = Rotate(q, v);
    const Vector3 byMatrix = ToMatrix3(q) * v;
    REQUIRE(CloseVec(byQuat, byMatrix, 1e-5f));
}

TEST_CASE("q and -q are the same rotation", "[math][quaternion]")
{
    Quaternion q{};
    REQUIRE(TryFromAxisAngle(Vector3{0, 1, 0}, 1.0f, q) == MathStatus::Success);
    const Quaternion nq{-q.X, -q.Y, -q.Z, -q.W};
    REQUIRE(SameRotation(q, nq, 1e-5f));
    REQUIRE_FALSE(q == nq); // componentwise equality differs
}

TEST_CASE("TryFromAxisAngle rejects zero axis / non-finite", "[math][quaternion]")
{
    Quaternion q = QuaternionIdentity();
    const Quaternion keep = q;
    REQUIRE(TryFromAxisAngle(Vector3{0, 0, 0}, 1.0f, q) == MathStatus::Degenerate);
    REQUIRE(q == keep);
    REQUIRE(TryFromAxisAngle(Vector3{1, 0, 0}, std::numeric_limits<float>::infinity(), q) ==
            MathStatus::NonFiniteInput);
    REQUIRE(q == keep);
}

TEST_CASE("TryRotationBetween: equal, opposite, near-opposite", "[math][quaternion]")
{
    Quaternion q{};
    // Equal directions -> identity.
    REQUIRE(TryRotationBetween(Vector3{0, 1, 0}, Vector3{0, 1, 0}, q) == MathStatus::Success);
    REQUIRE(SameRotation(q, QuaternionIdentity(), 1e-5f));

    // Opposite directions: 180-degree rotation that maps from to to.
    REQUIRE(TryRotationBetween(Vector3{1, 0, 0}, Vector3{-1, 0, 0}, q) == MathStatus::Success);
    REQUIRE(CloseVec(Rotate(q, Vector3{1, 0, 0}), Vector3{-1, 0, 0}, 1e-4f));

    // Near-opposite: must still map `from` to `to` (not snap to a generic axis).
    const Vector3 from{1, 0, 0};
    const Vector3 to{-1, 1e-3f, 0};
    REQUIRE(TryRotationBetween(from, to, q) == MathStatus::Success);
    Vector3 toUnit{};
    REQUIRE(TryNormalize(to, toUnit) == MathStatus::Success);
    REQUIRE(mt::AngleBetween(Rotate(q, from), toUnit) < 1e-3);

    // Zero direction fails.
    const Quaternion keep = q;
    REQUIRE(TryRotationBetween(Vector3{0, 0, 0}, Vector3{1, 0, 0}, q) == MathStatus::Degenerate);
    REQUIRE(q == keep);
}

TEST_CASE("Matrix<->quaternion round trip and non-rotation rejection", "[math][quaternion]")
{
    Quaternion q{};
    REQUIRE(TryFromAxisAngle(Vector3{0.2f, 0.5f, 0.84f}, 2.9f, q) == MathStatus::Success); // near 180
    const Matrix3 m = ToMatrix3(q);
    Quaternion back{};
    REQUIRE(TryToRotation(m, back) == MathStatus::Success);
    REQUIRE(SameRotation(q, back, 1e-4f));

    // Scaled basis rejected.
    Matrix3 scaled = m;
    scaled.Columns[0] = scaled.Columns[0] * 2.0f;
    REQUIRE(TryToRotation(scaled, back) == MathStatus::Degenerate);
    // Reflection rejected.
    Matrix3 refl = Matrix3::Identity();
    refl.Columns[0].X = -1.0f;
    REQUIRE(TryToRotation(refl, back) == MathStatus::Degenerate);
}

TEST_CASE("Nlerp/Slerp endpoints and hemisphere correction", "[math][quaternion]")
{
    constexpr float32 TURN_RADIANS = 1.5f;
    constexpr float32 ANGLE_TOLERANCE_RADIANS = 1e-4f;
    constexpr ludus::foundation::float64 UNIT_LENGTH_TOLERANCE = 2e-6;
    const Quaternion a = QuaternionIdentity();
    Quaternion b{};
    REQUIRE(TryFromAxisAngle(Vector3{0, 0, 1}, TURN_RADIANS, b) == MathStatus::Success);
    REQUIRE(SameRotation(SlerpShortest(a, b, 0.0f), a, 1e-5f));
    REQUIRE(SameRotation(SlerpShortest(a, b, 1.0f), b, 1e-5f));
    REQUIRE(SameRotation(NlerpShortest(a, b, 0.0f), a, 1e-5f));
    REQUIRE(SameRotation(NlerpShortest(a, b, 1.0f), b, 1e-5f));

    const Quaternion negatedEnd{-b.X, -b.Y, -b.Z, -b.W};
    REQUIRE(SameRotation(SlerpShortest(a, negatedEnd, 1.0f), b, ANGLE_TOLERANCE_RADIANS) == true);

    // Thanks to Allen Chou, "Game Math: Deriving the Slerp Formula", The Derivation,
    // https://allenchou.net/2018/05/game-math-deriving-the-slerp-formula/
    // Equal sine weights at halfway give the normalized sum on the chosen arc.
    // Only the short arc passes through the expected half-angle rotation.
    Quaternion half{};
    REQUIRE(TryFromAxisAngle(Vector3{0, 0, 1}, TURN_RADIANS * 0.5f, half) == MathStatus::Success);
    REQUIRE(SameRotation(SlerpShortest(a, b, 0.5f), half, ANGLE_TOLERANCE_RADIANS) == true);

    const Quaternion sphericalMidpoint = SlerpShortest(a, negatedEnd, 0.5f);
    const Quaternion normalizedMidpoint = NlerpShortest(a, negatedEnd, 0.5f);
    CHECK(SameRotation(sphericalMidpoint, half, ANGLE_TOLERANCE_RADIANS) == true);
    CHECK(SameRotation(normalizedMidpoint, half, ANGLE_TOLERANCE_RADIANS) == true);
    CHECK(std::fabs(mt::QuatLen(sphericalMidpoint) - 1.0) < UNIT_LENGTH_TOLERANCE);
    CHECK(std::fabs(mt::QuatLen(normalizedMidpoint) - 1.0) < UNIT_LENGTH_TOLERANCE);
}

TEST_CASE("Rotation vectors round trip every angle up to a half turn", "[math][quaternion]")
{
    constexpr float32 RELATIVE_TOLERANCE = 1e-5f;
    const Vector3 axis{0.48f, -0.6f, 0.64f};
    CHECK(ToRotationVector(QuaternionIdentity()) == Vector3{});
    CHECK(FromRotationVector({}) == QuaternionIdentity());
    for (const float32 angle : {1e-20f, 1e-7f, 1e-3f, 0.5f, 3.0f, 3.1415f})
    {
        const Quaternion rotation = FromRotationVector(axis * angle);
        CHECK(std::fabs(mt::QuatLen(rotation) - 1.0) < 2e-6);
        CHECK(CloseVec(ToRotationVector(rotation), axis * angle, RELATIVE_TOLERANCE * angle) == true);
        // The other sign of the same rotation takes the same short way round.
        const Quaternion negated{-rotation.X, -rotation.Y, -rotation.Z, -rotation.W};
        CHECK(CloseVec(ToRotationVector(negated), axis * angle, RELATIVE_TOLERANCE * angle) == true);
    }
    // Past a half turn the shortest rotation goes the other way.
    CHECK(CloseVec(ToRotationVector(FromRotationVector({0, 0, 1.5f * kPiF})), {0, 0, -0.5f * kPiF}) == true);
}
