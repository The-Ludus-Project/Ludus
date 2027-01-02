// Activation weights of a framed group.
//
// Thanks to Phil Wilkins, "Iterating on a Dynamic Camera System", GDC 2011, Sony Santa Monica, slides 97-141.
// Adopted: move a target's logical sphere between the most important target and its own position, so a target that
// appears at the frame edge does not pull the camera there in one frame. Departure: the weight also scales the
// target's share of the group center, which makes a target of weight zero equal to an absent one.

#include "internal/framing_group.h"

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float64;
using foundation::usize;

namespace
{
using VisitedTargets = foundation::StaticArray<bool, MAX_CAMERA_FRAMING_TARGETS>;

struct FramingAnchor final
{
    math::Vector3d CenterWorld{};
    float64 Radius = 0;
};

/// Index of the highest priority not yet visited, the earliest submission first.
[[nodiscard]] usize FindHighestPriority(foundation::BorrowedView<const CameraFramingTarget> targets,
                                        const VisitedTargets& isVisited) noexcept
{
    usize highest = targets.GetSize();
    for (usize index = 0; index < targets.GetSize(); ++index)
    {
        if (isVisited[index] == false &&
            (highest == targets.GetSize() || targets[index].Priority > targets[highest].Priority))
        {
            highest = index;
        }
    }
    return highest;
}

/// The highest-priority target. While it eases, lower ones show through by its missing weight, so the anchor itself
/// moves without a jump when the most important target comes or goes.
[[nodiscard]] FramingAnchor ResolveAnchor(foundation::BorrowedView<const CameraFramingTarget> targets) noexcept
{
    VisitedTargets isVisited{};
    FramingAnchor anchor;
    float64 total = 0;
    float64 remaining = 1;
    for (usize step = 0; step < targets.GetSize(); ++step)
    {
        const usize index = FindHighestPriority(targets, isVisited);
        isVisited[index] = true;
        const CameraFramingTarget& target = targets[index];
        const float64 share = remaining * static_cast<float64>(target.Weight);
        anchor.CenterWorld = anchor.CenterWorld + target.CenterWorld * share;
        anchor.Radius += static_cast<float64>(target.Radius) * share;
        total += share;
        remaining -= share;
    }
    return { .CenterWorld = anchor.CenterWorld * (1 / total), .Radius = anchor.Radius / total };
}
} // namespace

FramingGroup ResolveFramingGroup(foundation::BorrowedView<const CameraFramingTarget> targets) noexcept
{
    const FramingAnchor anchor = ResolveAnchor(targets);
    float64 totalWeight = 0;
    for (const CameraFramingTarget& target : targets)
    {
        totalWeight += static_cast<float64>(target.Weight);
    }
    FramingGroup group{ .Count = targets.GetSize() };
    for (usize index = 0; index < group.Count; ++index)
    {
        const CameraFramingTarget& target = targets[index];
        const float64 weight = static_cast<float64>(target.Weight);
        const float64 radius = static_cast<float64>(target.Radius);
        // A whole weight keeps the submitted sphere exactly.
        const bool isWhole = target.Weight == 1;
        group.Spheres[index] =
        {
            .CenterWorld = isWhole == true ? target.CenterWorld
                                           : anchor.CenterWorld + (target.CenterWorld - anchor.CenterWorld) * weight,
            .Radius = isWhole == true ? radius : anchor.Radius + (radius - anchor.Radius) * weight,
            .Share = weight / totalWeight,
            .Weight = weight,
            .Priority = target.Priority,
        };
    }
    return group;
}

math::Vector3d GetFramingCenter(const FramingGroup& group) noexcept
{
    math::Vector3d centerWorld{};
    for (usize index = 0; index < group.Count; ++index)
    {
        centerWorld = centerWorld + group.Spheres[index].CenterWorld * group.Spheres[index].Share;
    }
    return centerWorld;
}
} // namespace ludus::gameplay::camera
