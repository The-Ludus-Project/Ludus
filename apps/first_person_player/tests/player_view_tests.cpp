#include "../player_view.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace math = ludus::foundation::math;
using ludus::first_person::TryBuildPlayerWorldToView;
using ludus::foundation::float32;

TEST_CASE("First-person view preserves heading at large World offsets", "[first-person][view]")
{
    constexpr float32 YAW_RADIANS = 0.01F;
    constexpr float32 FAR_EYE_X_METRES = 900'000.0F;
    constexpr float32 VIEW_DIRECTION_TOLERANCE = 1e-6F;
    const math::Vector3 nearEyeWorld{2, 1, -2};
    const math::Vector3 farEyeWorld{FAR_EYE_X_METRES, nearEyeWorld.Y, nearEyeWorld.Z};
    math::Quaternion orientation;
    REQUIRE(math::TryFromAxisAngle({0, 1, 0}, YAW_RADIANS, orientation) == math::MathStatus::Success);
    const math::Vector3 forwardWorld = math::Rotate(orientation, {0, 0, -1});
    const math::Vector4 directionWorld{forwardWorld.X, forwardWorld.Y, forwardWorld.Z, 0};

    math::Matrix4 nearWorldToView;
    math::Matrix4 farWorldToView;
    REQUIRE(TryBuildPlayerWorldToView(nearEyeWorld, orientation, nearWorldToView) == math::MathStatus::Success);
    REQUIRE(TryBuildPlayerWorldToView(farEyeWorld, orientation, farWorldToView) == math::MathStatus::Success);

    const math::Vector4 farDirectionView = farWorldToView * directionWorld;
    CHECK(math::Abs(farDirectionView.X) < VIEW_DIRECTION_TOLERANCE);
    CHECK(math::Abs(farDirectionView.Y) < VIEW_DIRECTION_TOLERANCE);
    CHECK(math::Abs(farDirectionView.Z + 1) < VIEW_DIRECTION_TOLERANCE);
    CHECK(farWorldToView.Columns[0] == nearWorldToView.Columns[0]);
    CHECK(farWorldToView.Columns[1] == nearWorldToView.Columns[1]);
    CHECK(farWorldToView.Columns[2] == nearWorldToView.Columns[2]);

    constexpr float32 NEAR_POSITION_TOLERANCE_METRES = 1e-6F;
    const math::Vector4 nearEyeView =
        nearWorldToView * math::Vector4{nearEyeWorld.X, nearEyeWorld.Y, nearEyeWorld.Z, 1};
    CHECK(math::Abs(nearEyeView.X) < NEAR_POSITION_TOLERANCE_METRES);
    CHECK(math::Abs(nearEyeView.Y) < NEAR_POSITION_TOLERANCE_METRES);
    CHECK(math::Abs(nearEyeView.Z) < NEAR_POSITION_TOLERANCE_METRES);
    CHECK(nearEyeView.W == 1);
}
