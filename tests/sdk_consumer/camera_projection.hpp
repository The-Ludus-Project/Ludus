#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>

/// Projection through the installed renderer interface: rigid inverse pose, renderer-owned lens factory.
/// Independent of the camera module's own framing projection.
[[nodiscard]] bool TryProjectPoint(const ludus::gameplay::camera::CameraSample& sample,
                                   ludus::foundation::math::Vector3d pointWorld,
                                   ludus::foundation::uint32 width,
                                   ludus::foundation::uint32 height,
                                   ludus::foundation::math::Vector2& outPixel) noexcept;
