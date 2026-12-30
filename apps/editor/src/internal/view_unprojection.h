#pragma once

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QPointF>
#include <QRectF>

namespace ludus::editor
{
/// Maps the clip space of one view back to the World. It is kept about the camera, because the inverse of a
/// world-to-clip matrix is ill-conditioned once the camera is far from the World origin.
struct ViewUnprojection final
{
    /// Clip space to homogeneous offsets from CameraWorld.
    foundation::math::Matrix4 ClipToCameraOffset = foundation::math::Matrix4::Identity();
    /// Camera position in World metres.
    foundation::math::Vector3 CameraWorld{};
};

/// Prepare the unprojection of a perspective or orthographic view.
/// @param worldToClip World-to-clip matrix of the view.
/// @param cameraWorld Camera position of the same view, in World metres.
/// @param outUnprojection Unchanged on failure.
/// @return False when either input is not finite, or the projection is singular or ill-conditioned at its camera.
[[nodiscard]] bool TryMakeViewUnprojection(const foundation::math::Matrix4& worldToClip,
                                           foundation::math::Vector3 cameraWorld,
                                           ViewUnprojection& outUnprojection) noexcept;

/// World position of a clip-space point with w = 1.
/// @return False for a point at infinity; outWorld is then unchanged.
[[nodiscard]] bool TryUnproject(const ViewUnprojection& unprojection,
                                foundation::math::Vector3 clip,
                                foundation::math::Vector3& outWorld) noexcept;

/// The World ray through a pixel of a reverse-depth view, from the near plane towards the far side.
/// @param unprojection Unprojection of the view.
/// @param framePixel Rectangle the view fills, in the coordinates of positionPixel.
/// @param positionPixel Position the ray passes through.
/// @param outRayWorld Direction has no particular length. Unchanged on failure.
/// @return False for a degenerate view.
[[nodiscard]] bool TryMakePixelRay(const ViewUnprojection& unprojection,
                                   const QRectF& framePixel,
                                   QPointF positionPixel,
                                   foundation::math::Ray3& outRayWorld) noexcept;
} // namespace ludus::editor
