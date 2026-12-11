#pragma once

#include <ludus/physics/rigid/rigid_world.h>

namespace ludus::physics::rigid
{
/// Velocity-threshold sleep decisions for the serial solver.
class RigidWorldSleep final
{
public:
    [[nodiscard]] static Status ValidateSettings(const SleepSettings& settings) noexcept;
    static void MarkWake(RigidWorld& inoutWorld, BodyHandle body, SleepWakeReason reason) noexcept;
    static void Prepare(RigidWorld& inoutWorld, bool hasSolvedContacts) noexcept;
    static void Publish(RigidWorld& inoutWorld) noexcept;

private:
    using ContactPair = RigidWorld::ContactPairRecord;
    [[nodiscard]] static bool isDynamic(const RigidWorld::BodySlot* bodyOrNull) noexcept;
    [[nodiscard]] static uint32 findRoot(RigidWorld& inoutWorld, uint32 index) noexcept;
    static void join(RigidWorld& inoutWorld, BodyHandle first, BodyHandle second) noexcept;
    static void addAnchors(RigidWorld& inoutWorld, BodyHandle first, BodyHandle second) noexcept;
    [[nodiscard]] static bool isBefore(const ContactPair& first, const ContactPair& second) noexcept;
    static void markChangedContacts(RigidWorld& inoutWorld) noexcept;
};
} // namespace ludus::physics::rigid
