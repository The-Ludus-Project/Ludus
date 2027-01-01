#include "device_camera.h"

#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::device_player
{
using namespace foundation;
namespace rr = graphics::renderer;
namespace
{
/// Dragging across the image's height turns the view by half a turn.
constexpr float32 ORBIT_RADIANS_PER_HEIGHT = static_cast<float32>(math::kPi);
/// Closest approach to straight above or below the target, where the turntable has no defined heading.
constexpr float32 MIN_POLE_ANGLE_RADIANS = 0.05F;
constexpr float32 MIN_TARGET_DISTANCE = 0.001F;
constexpr float32 MAX_TARGET_DISTANCE = 1.0e6F;
// The captured viewport's lens rule (EditorCameraController::TrySetLookAt and RenderScene::View): a centimetre near
// plane, closer for a close target, and a far plane just past the World's farthest corner.
constexpr float32 MAX_NEAR = 0.01F;
constexpr float32 MIN_NEAR = 0.0000001F;
constexpr float32 NEAR_FRACTION = 0.01F;
constexpr float32 FAR_MARGIN = 1.01F;
constexpr float32 MIN_FAR_TO_NEAR = 2.0F;
constexpr usize BOX_CORNERS = 8;
constexpr usize Z_CORNER_BIT = 4;
constexpr math::Vector3 TURNTABLE_AXIS_WORLD{0, 1, 0};

[[nodiscard]] float32 GetAxisAngle(math::Vector3 direction) noexcept
{
    return math::Atan2(math::Length(math::Cross(direction, TURNTABLE_AXIS_WORLD)),
                       math::Dot(direction, TURNTABLE_AXIS_WORLD));
}

[[nodiscard]] bool IsInside(input::TouchPosition position, const FitRectangle& rectangle) noexcept
{
    const float32 left = static_cast<float32>(rectangle.X);
    const float32 top = static_cast<float32>(rectangle.Y);
    return position.X >= left && position.Y >= top && position.X < left + static_cast<float32>(rectangle.Width) &&
           position.Y < top + static_cast<float32>(rectangle.Height);
}
} // namespace

FitRectangle FitCapturedAspect(const PackageCamera& camera, uint32 width, uint32 height) noexcept
{
    if (width == 0 || height == 0)
    {
        return {};
    }
    // Compare width/height ratios as exact products, and round the free side to the nearest pixel.
    const uint64 widthAtHeight = static_cast<uint64>(height) * camera.Width;
    const uint64 heightAtWidth = static_cast<uint64>(width) * camera.Height;
    FitRectangle fit{ .Width = width, .Height = height };
    if (widthAtHeight < heightAtWidth)
    {
        const uint64 rounded = (widthAtHeight + camera.Height / 2) / camera.Height;
        fit.Width = rounded == 0 ? 1 : static_cast<uint32>(rounded);
    }
    else
    {
        const uint64 rounded = (heightAtWidth + camera.Width / 2) / camera.Width;
        fit.Height = rounded == 0 ? 1 : static_cast<uint32>(rounded);
    }
    fit.X = (width - fit.Width) / 2;
    fit.Y = (height - fit.Height) / 2;
    return fit;
}

void DeviceCamera::Start(const PackageCamera& captured, const math::Aabb3& boundsWorld) noexcept
{
    mCaptured = captured;
    mBoundsWorld = boundsWorld;
    Reset();
}

void DeviceCamera::Reset() noexcept
{
    mPose =
    {
        .EyeWorld = mCaptured.EyeWorld,
        .TargetWorld = mCaptured.TargetWorld,
        .UpWorld = mCaptured.UpWorld,
    };
    mHasMoved = false;
}

bool DeviceCamera::IsAtCapturedView() const noexcept
{
    return mHasMoved == false;
}

bool DeviceCamera::orbit(math::Vector2 anglesRadians) noexcept
{
    const math::Vector3 offset = mPose.EyeWorld - mPose.TargetWorld;
    math::Vector3 right;
    math::Quaternion turn;
    math::Quaternion tilt;
    if (math::TryNormalize(math::Cross(mPose.UpWorld, offset), right) != math::MathStatus::Success)
    {
        return false;
    }
    // Stop short of the poles. A view captured beyond a limit may only turn back toward it.
    const float32 angle = GetAxisAngle(offset);
    const float32 maximum = static_cast<float32>(math::kPi) - MIN_POLE_ANGLE_RADIANS;
    float32 pitch = -anglesRadians.Y;
    pitch = pitch < 0 ? math::Max(pitch, math::Min(MIN_POLE_ANGLE_RADIANS - angle, 0.0F))
                      : math::Min(pitch, math::Max(maximum - angle, 0.0F));
    if (math::TryFromAxisAngle(TURNTABLE_AXIS_WORLD, -anglesRadians.X, turn) != math::MathStatus::Success ||
        math::TryFromAxisAngle(right, pitch, tilt) != math::MathStatus::Success)
    {
        return false;
    }
    // Rotate the up direction with the eye, so a captured roll is kept.
    mPose.EyeWorld = mPose.TargetWorld + math::Rotate(turn, math::Rotate(tilt, offset));
    mPose.UpWorld = math::Rotate(turn, math::Rotate(tilt, mPose.UpWorld));
    return true;
}

bool DeviceCamera::move(float32 right, float32 up) noexcept
{
    const math::Vector3 backward = mPose.EyeWorld - mPose.TargetWorld;
    math::Vector3 rightWorld;
    math::Vector3 upWorld;
    if (math::TryNormalize(math::Cross(mPose.UpWorld, backward), rightWorld) != math::MathStatus::Success ||
        math::TryNormalize(math::Cross(backward, rightWorld), upWorld) != math::MathStatus::Success)
    {
        return false;
    }
    const math::Vector3 step = rightWorld * right + upWorld * up;
    mPose.EyeWorld = mPose.EyeWorld + step;
    mPose.TargetWorld = mPose.TargetWorld + step;
    return true;
}

bool DeviceCamera::pinch(float32 ratio) noexcept
{
    const math::Vector3 offset = mPose.EyeWorld - mPose.TargetWorld;
    const float32 distance = math::Length(offset);
    const float32 next = math::Clamp(distance * ratio, MIN_TARGET_DISTANCE, MAX_TARGET_DISTANCE);
    if (distance <= 0 || math::IsFinite(next) == false)
    {
        return false;
    }
    mPose.EyeWorld = mPose.TargetWorld + offset * (next / distance);
    return true;
}

bool DeviceCamera::Navigate(BorrowedView<const input::TouchState> contacts, const FitRectangle& rectangle) noexcept
{
    core::StaticArray<Contact, GESTURE_CONTACTS> next{};
    usize count = 0;
    for (const input::TouchState& contact : contacts)
    {
        if (contact.IsDown == true && count < GESTURE_CONTACTS && IsInside(contact.StartPixel, rectangle) == true)
        {
            next[count] = { .Id = contact.Id, .PositionPixel = contact.PositionPixel };
            ++count;
        }
    }
    bool isSameGesture = count != 0 && count == mGestureCount;
    for (usize i = 0; i < count; ++i)
    {
        isSameGesture = isSameGesture == true && next[i].Id == mGesture[i].Id;
    }
    const core::StaticArray<Contact, GESTURE_CONTACTS> previous = mGesture;
    mGesture = next;
    mGestureCount = count;
    if (isSameGesture == false || rectangle.Height == 0)
    {
        return false;
    }
    const float32 height = static_cast<float32>(rectangle.Height);
    bool hasChanged = false;
    if (count == 1)
    {
        const float32 horizontal = (next[0].PositionPixel.X - previous[0].PositionPixel.X) / height;
        const float32 vertical = (next[0].PositionPixel.Y - previous[0].PositionPixel.Y) / height;
        const math::Vector2 anglesRadians = math::Vector2{horizontal, vertical} * ORBIT_RADIANS_PER_HEIGHT;
        hasChanged = (horizontal != 0 || vertical != 0) && orbit(anglesRadians) == true;
    }
    else
    {
        const auto measure = [](const core::StaticArray<Contact, GESTURE_CONTACTS>& points,
                                math::Vector2& outCenter) noexcept {
            const math::Vector2 first{points[0].PositionPixel.X, points[0].PositionPixel.Y};
            const math::Vector2 second{points[1].PositionPixel.X, points[1].PositionPixel.Y};
            outCenter = (first + second) * 0.5F;
            return math::Length(second - first);
        };
        math::Vector2 centerBefore;
        math::Vector2 centerAfter;
        const float32 spreadBefore = measure(previous, centerBefore);
        const float32 spreadAfter = measure(next, centerAfter);
        // At the target's depth the World follows the fingers.
        const float32 halfFov = mCaptured.VerticalFov * 0.5F;
        const float32 worldPerPixel =
            2 * math::Length(mPose.EyeWorld - mPose.TargetWorld) * math::Sin(halfFov) / (math::Cos(halfFov) * height);
        const math::Vector2 delta = centerAfter - centerBefore;
        if (delta.X != 0 || delta.Y != 0)
        {
            hasChanged = move(-delta.X * worldPerPixel, delta.Y * worldPerPixel);
        }
        if (spreadBefore > 0 && spreadAfter > 0 && spreadBefore != spreadAfter)
        {
            hasChanged = pinch(spreadBefore / spreadAfter) == true || hasChanged == true;
        }
    }
    mHasMoved = mHasMoved == true || hasChanged == true;
    return hasChanged;
}

bool DeviceCamera::BuildView(uint32 width, uint32 height, rr::ViewDescription& outView) const noexcept
{
    rr::ProjectionDescription projection{ .VerticalFovRadians = mCaptured.VerticalFov };
    rr::ViewMapping mapping;
    math::Vector3 forward;
    if (rr::ResolveViewMapping({static_cast<float32>(width), static_cast<float32>(height), rr::ScreenFit::Stretch},
                               {0, 0, width, height},
                               width,
                               height,
                               mapping) != graphics::rhi::RasterStatus::Ready ||
        math::TryLookAt(mPose.EyeWorld, mPose.TargetWorld, mPose.UpWorld, projection.WorldToView) !=
            math::MathStatus::Success ||
        math::TryNormalize(mPose.TargetWorld - mPose.EyeWorld, forward) != math::MathStatus::Success)
    {
        return false;
    }
    const float32 distance = math::Length(mPose.TargetWorld - mPose.EyeWorld);
    projection.Near = math::Clamp(distance * NEAR_FRACTION, MIN_NEAR, MAX_NEAR);
    float32 farthest = 0;
    for (usize corner = 0; corner < BOX_CORNERS; ++corner)
    {
        const math::Vector3 cornerWorld{(corner & 1U) != 0 ? mBoundsWorld.Max.X : mBoundsWorld.Min.X,
                                        (corner & 2U) != 0 ? mBoundsWorld.Max.Y : mBoundsWorld.Min.Y,
                                        (corner & Z_CORNER_BIT) != 0 ? mBoundsWorld.Max.Z : mBoundsWorld.Min.Z};
        farthest = math::Max(farthest, math::Length(cornerWorld - mPose.EyeWorld));
    }
    projection.Far = math::Max(farthest * FAR_MARGIN, projection.Near * MIN_FAR_TO_NEAR);
    rr::ViewDescription view;
    if (rr::BuildViewDescription(projection, mapping, view) != graphics::rhi::RasterStatus::Ready)
    {
        return false;
    }
    view.CameraPosition = mPose.EyeWorld;
    view.CameraForward = forward;
    view.EnableLod = true;
    view.LodWidth = width;
    view.LodHeight = height;
    outView = foundation::Move(view);
    return true;
}
} // namespace ludus::device_player
