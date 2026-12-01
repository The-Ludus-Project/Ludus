#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::first_person
{
// Thanks to Demofox, "Demystifying Floating Point Precision" (2017), for the
// magnitude-dependent spacing example: https://blog.demofox.org/2017/11/21/floating-point-precision/
// Invert the pose directly to keep the rotation independent of the rounded eye position.
[[nodiscard]] LUDUS_INLINE foundation::math::MathStatus
TryBuildPlayerWorldToView(foundation::math::Vector3 eyeWorld,
                          foundation::math::Quaternion orientation,
                          foundation::math::Matrix4& outWorldToView) noexcept
{
    namespace math = foundation::math;
    const math::TransformTRS viewToWorld{ .Translation = eyeWorld, .Rotation = orientation };
    math::Affine3 worldToView;
    const math::MathStatus status = math::TryInverse(math::ToAffine3(viewToWorld), worldToView);
    if (status == math::MathStatus::Success)
    {
        outWorldToView = math::ToMatrix4(worldToView);
    }
    return status;
}
} // namespace ludus::first_person
