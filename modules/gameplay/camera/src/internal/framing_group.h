#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/composition.hpp>

namespace ludus::gameplay::camera
{
/// Sphere that stands for one submitted target in the fit, after its activation weight.
struct FramingSphere final
{
    /// Center between the anchor (weight zero) and the submitted center (weight one).
    foundation::math::Vector3d CenterWorld{};
    /// Radius between the anchor's and the submitted one.
    foundation::float64 Radius = 0;
    /// Fraction of the group center this sphere contributes. All shares sum to one.
    foundation::float64 Share = 0;
    /// Submitted activation. A sphere of weight zero takes no part in the fit.
    foundation::float64 Weight = 0;
    /// Submitted priority.
    foundation::uint32 Priority = 0;
};

/// Spheres of one group in submission order.
struct FramingGroup final
{
    foundation::StaticArray<FramingSphere, MAX_CAMERA_FRAMING_TARGETS> Spheres{};
    foundation::usize Count = 0;
};

/// Resolve validated targets, of which at least one has a positive weight. The result is continuous in every weight and
/// position: a sphere whose weight approaches zero approaches the anchor, which the other spheres already enclose.
[[nodiscard]] FramingGroup ResolveFramingGroup(foundation::BorrowedView<const CameraFramingTarget> targets) noexcept;

/// Weighted mean center of the group. With equal weights, the mean of the submitted centers.
[[nodiscard]] foundation::math::Vector3d GetFramingCenter(const FramingGroup& group) noexcept;
} // namespace ludus::gameplay::camera
