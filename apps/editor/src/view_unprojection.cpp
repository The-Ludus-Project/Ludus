#include "internal/view_unprojection.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Offset from the camera of a clip-space point with w = 1; false for a point at infinity.
bool TryGetCameraOffset(const ViewUnprojection& unprojection, math::Vector3 clip, math::Vector3& outOffset) noexcept
{
    return math::TryPerspectiveDivide(unprojection.ClipToCameraOffset * math::Vector4{clip.X, clip.Y, clip.Z, 1},
                                      0,
                                      outOffset) == math::MathStatus::Success;
}
} // namespace

bool TryMakeViewUnprojection(const math::Matrix4& worldToClip,
                             math::Vector3 cameraWorld,
                             ViewUnprojection& outUnprojection) noexcept
{
    if (math::TryInverseAboutPoint(worldToClip, cameraWorld, outUnprojection.ClipToCameraOffset) !=
        math::MathStatus::Success)
    {
        return false;
    }
    outUnprojection.CameraWorld = cameraWorld;
    return true;
}

bool TryUnproject(const ViewUnprojection& unprojection, math::Vector3 clip, math::Vector3& outWorld) noexcept
{
    math::Vector3 offset;
    if (TryGetCameraOffset(unprojection, clip, offset) == false)
    {
        return false;
    }
    outWorld = unprojection.CameraWorld + offset;
    return true;
}

bool TryMakePixelRay(const ViewUnprojection& unprojection,
                     const QRectF& framePixel,
                     QPointF positionPixel,
                     math::Ray3& outRayWorld) noexcept
{
    const float32 x = static_cast<float32>((positionPixel.x() - framePixel.left()) / framePixel.width() * 2 - 1);
    const float32 y = static_cast<float32>(1 - (positionPixel.y() - framePixel.top()) / framePixel.height() * 2);
    // Subtract the two offsets before adding the camera position, which would round away their small difference.
    math::Vector3 nearOffset;
    math::Vector3 middleOffset;
    if (TryGetCameraOffset(unprojection, {x, y, 1}, nearOffset) == false ||
        TryGetCameraOffset(unprojection, {x, y, 0.5F}, middleOffset) == false)
    {
        return false;
    }
    outRayWorld = {unprojection.CameraWorld + nearOffset, middleOffset - nearOffset};
    return true;
}
} // namespace ludus::editor
