#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/physics/rigid/rigid_world.h>
#include <ludus/physics/rigid/status.h>

namespace ludus::physics::rigid
{
/// Selective continuous collision of RigidWorld, kept out of the public header.
class RigidWorldContinuous final
{
public:
    using BodySlot = RigidWorld::BodySlot;

    /// Number the tick's continuous bodies in slot order. Creation keeps their count within MaxContinuousBodies.
    static void BeginTick(RigidWorld& inoutWorld) noexcept;

    /// Record a continuous body's motion for one substep, just before its pose is integrated.
    static void RecordSegment(RigidWorld& inoutWorld, const BodySlot& slot, uint32 substep) noexcept;

    /// @brief Sweep every continuous body along its recorded motion and stop it where the sweep proves it must.
    ///
    /// Writes the tick's sweep records and diagnostics. Returns true after entering Faulted, with `inoutResult`
    /// describing the fault, when a collision query fails.
    [[nodiscard]] static bool Sweep(RigidWorld& inoutWorld, uint64 tick, StepResult& inoutResult) noexcept;

private:
    /// One body's sweep: its state and the conservative-advancement steps.
    class BodySweep;
};
} // namespace ludus::physics::rigid
