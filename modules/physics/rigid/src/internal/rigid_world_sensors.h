#pragma once

#include <ludus/physics/rigid/rigid_world.h>

namespace ludus::physics::rigid
{
class RigidWorldSensors final
{
public:
    /// Build and publish tick-end occupancy. On failure the last accepted snapshot stays available.
    [[nodiscard]] static Status Publish(RigidWorld& inoutWorld, usize& outRequiredCount) noexcept;
};
} // namespace ludus::physics::rigid
