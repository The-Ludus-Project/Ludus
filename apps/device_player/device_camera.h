#pragma once

#include "device_package.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/input/touch.h>

namespace ludus::device_player
{
/// The drawable rectangle that shows the captured aspect, in drawable pixels. Bars fill the rest.
struct FitRectangle final
{
    foundation::uint32 X = 0;
    foundation::uint32 Y = 0;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
};
/// Fit the captured aspect inside a drawable, centered. Zero when the drawable is empty.
[[nodiscard]] FitRectangle
FitCapturedAspect(const PackageCamera& camera, foundation::uint32 width, foundation::uint32 height) noexcept;

/// The demo's viewpoint. It starts at the captured view; one finger orbits the captured target, and two fingers move
/// the view and pinch toward the target.
class DeviceCamera final
{
public:
    /// Start at a captured view. `boundsWorld` bounds the World's geometry and sets the far plane.
    void Start(const PackageCamera& captured, const foundation::math::Aabb3& boundsWorld) noexcept;
    /// Return to the captured view exactly. Contacts still on the glass continue from there.
    void Reset() noexcept;
    /// Apply one step of held contacts. Contacts that began outside the rectangle are ignored, and a changed set of
    /// contacts restarts the gesture without moving the view.
    /// @return Whether the view changed.
    bool Navigate(foundation::BorrowedView<const input::TouchState> contacts, const FitRectangle& rectangle) noexcept;
    /// Whether the view is exactly the captured one.
    [[nodiscard]] bool IsAtCapturedView() const noexcept;
    /// Build the renderer's view of an image of this size. False, preserving outView, for an empty image.
    [[nodiscard]] bool BuildView(foundation::uint32 width,
                                 foundation::uint32 height,
                                 graphics::renderer::ViewDescription& outView) const noexcept;

private:
    static constexpr foundation::usize GESTURE_CONTACTS = 2;
    struct Pose final
    {
        foundation::math::Vector3 EyeWorld;
        foundation::math::Vector3 TargetWorld;
        foundation::math::Vector3 UpWorld;
    };
    struct Contact final
    {
        input::TouchId Id = 0;
        input::TouchPosition PositionPixel{};
    };
    [[nodiscard]] bool orbit(foundation::float32 horizontal, foundation::float32 vertical) noexcept;
    [[nodiscard]] bool move(foundation::float32 right, foundation::float32 up) noexcept;
    [[nodiscard]] bool pinch(foundation::float32 ratio) noexcept;

    PackageCamera mCaptured;
    Pose mPose;
    foundation::math::Aabb3 mBoundsWorld;
    foundation::core::StaticArray<Contact, GESTURE_CONTACTS> mGesture{};
    foundation::usize mGestureCount = 0;
    bool mHasMoved = false;
};
} // namespace ludus::device_player
