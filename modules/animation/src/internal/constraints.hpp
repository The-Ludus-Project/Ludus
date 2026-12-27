#pragma once

#include <ludus/animation/modifiers.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::animation::detail
{
using foundation::BorrowedView;
using foundation::float32;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;
using math::Quaternion;
using math::Vector3;

struct ConstraintHistory final
{
    Vector3 BendComponent{};
    Vector3 AnchorPlatform{};
    Vector3 NormalPlatform{};
    Vector3 AnchorWorld{};
    Vector3 NormalWorld{};
    uint64 PlatformId = 0;
    uint64 Generation = 0;
    ContactPhase Phase = ContactPhase::Free;
    float32 Support = 0;
};

[[nodiscard]] bool IsRigidFrame(const RootTransform& value) noexcept;
[[nodiscard]] bool AreValidSettings(const SolverSettings& settings) noexcept;
[[nodiscard]] AnimationStatus SolveConstraint(const Skeleton& skeleton,
                                              const PoseModifier& operation,
                                              const ModifierTick& tick,
                                              const ModifierInput& input,
                                              const ComponentPose& component,
                                              LocalPose& inoutPose,
                                              ConstraintHistory& inoutHistory,
                                              ModifierReport& outReport) noexcept;
} // namespace ludus::animation::detail
