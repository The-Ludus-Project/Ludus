#include "internal/rigid_world_sleep.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::physics::rigid
{
namespace math = foundation::math;
namespace
{
constexpr float64 MAX_SLEEP_DWELL_SECONDS = 60;
}

Status RigidWorldSleep::ValidateSettings(const SleepSettings& settings) noexcept
{
    if (math::IsFinite(settings.DwellSeconds) == false ||
        math::IsFinite(settings.LinearSpeedMetersPerSecond) == false ||
        math::IsFinite(settings.AngularSpeedRadiansPerSecond) == false)
    {
        return Status::NonFiniteInput;
    }
    if (settings.DwellSeconds <= 0 || settings.DwellSeconds > MAX_SLEEP_DWELL_SECONDS ||
        settings.LinearSpeedMetersPerSecond < 0 ||
        settings.LinearSpeedMetersPerSecond > MAX_LINEAR_SPEED_METERS_PER_SECOND ||
        settings.AngularSpeedRadiansPerSecond < 0 ||
        settings.AngularSpeedRadiansPerSecond > MAX_ANGULAR_SPEED_RADIANS_PER_SECOND)
    {
        return Status::OutOfRange;
    }
    return Status::Success;
}

bool RigidWorldSleep::isDynamic(const RigidWorld::BodySlot* bodyOrNull) noexcept
{
    return bodyOrNull != nullptr && bodyOrNull->Motion == MotionType::Dynamic;
}

uint32 RigidWorldSleep::findRoot(RigidWorld& inoutWorld, uint32 index) noexcept
{
    uint32 current = index;
    while (inoutWorld.mSleepComponents[current].Parent != current)
    {
        RigidWorld::SleepComponent& component = inoutWorld.mSleepComponents[current];
        component.Parent = inoutWorld.mSleepComponents[component.Parent].Parent;
        current = component.Parent;
    }
    return current;
}

void RigidWorldSleep::join(RigidWorld& inoutWorld, BodyHandle first, BodyHandle second) noexcept
{
    if (isDynamic(inoutWorld.findLive(first)) == true && isDynamic(inoutWorld.findLive(second)) == true)
    {
        const uint32 firstRoot = findRoot(inoutWorld, first.Slot);
        const uint32 secondRoot = findRoot(inoutWorld, second.Slot);
        inoutWorld.mSleepComponents[math::Max(firstRoot, secondRoot)].Parent = math::Min(firstRoot, secondRoot);
    }
}

void RigidWorldSleep::MarkWake(RigidWorld& inoutWorld, BodyHandle body, SleepWakeReason reason) noexcept
{
    if (inoutWorld.mSettings.Sleep.IsEnabled == false)
    {
        return;
    }
    RigidWorld::BodySlot* slotOrNull = inoutWorld.findLive(body);
    if (slotOrNull != nullptr && slotOrNull->Motion == MotionType::Dynamic &&
        slotOrNull->PendingWakeReason == SleepWakeReason::None)
    {
        slotOrNull->PendingWakeReason = reason;
    }
}

void RigidWorldSleep::addAnchors(RigidWorld& inoutWorld, BodyHandle first, BodyHandle second) noexcept
{
    const RigidWorld::BodySlot* firstOrNull = inoutWorld.findLive(first);
    const RigidWorld::BodySlot* secondOrNull = inoutWorld.findLive(second);
    if (isDynamic(firstOrNull) == isDynamic(secondOrNull))
    {
        return;
    }
    const bool isFirstDynamic = isDynamic(firstOrNull);
    const BodyHandle dynamic = isFirstDynamic == true ? first : second;
    const RigidWorld::BodySlot* fixedOrNull = isFirstDynamic == true ? secondOrNull : firstOrNull;
    inoutWorld.mSleepComponents[findRoot(inoutWorld, dynamic.Slot)].HasSupport = true;
    if (fixedOrNull != nullptr &&
        (fixedOrNull->LinearVelocityWorld != math::Vector3d{} || fixedOrNull->AngularVelocityWorld != math::Vector3d{}))
    {
        MarkWake(inoutWorld, dynamic, SleepWakeReason::MovingKinematic);
    }
}

bool RigidWorldSleep::isBefore(const ContactPair& first, const ContactPair& second) noexcept
{
    if (first.First.Collider.Slot != second.First.Collider.Slot)
    {
        return first.First.Collider.Slot < second.First.Collider.Slot;
    }
    return first.Second.Collider.Slot < second.Second.Collider.Slot;
}

void RigidWorldSleep::markChangedContacts(RigidWorld& inoutWorld) noexcept
{
    const RigidWorld::ContactTables& current = inoutWorld.mContactTables[1 - inoutWorld.mPublishedContacts];
    const RigidWorld::ContactTables& previous = inoutWorld.mContactTables[inoutWorld.mPublishedContacts];
    usize oldIndex = 0;
    usize newIndex = 0;
    const auto wake = [&](const ContactPair& pair) noexcept {
        MarkWake(inoutWorld, pair.First.Body, SleepWakeReason::ContactChanged);
        MarkWake(inoutWorld, pair.Second.Body, SleepWakeReason::ContactChanged);
    };
    while (oldIndex < previous.PairCount || newIndex < current.PairCount)
    {
        if (oldIndex < previous.PairCount &&
            (newIndex == current.PairCount || isBefore(previous.Pairs[oldIndex], current.Pairs[newIndex]) == true))
        {
            wake(previous.Pairs[oldIndex++]);
        }
        else if (newIndex < current.PairCount && (oldIndex == previous.PairCount ||
                                                  isBefore(current.Pairs[newIndex], previous.Pairs[oldIndex]) == true))
        {
            wake(current.Pairs[newIndex++]);
        }
        else
        {
            const ContactPair& oldPair = previous.Pairs[oldIndex++];
            const ContactPair& newPair = current.Pairs[newIndex++];
            if (oldPair.First.Collider != newPair.First.Collider ||
                oldPair.Second.Collider != newPair.Second.Collider ||
                oldPair.First.TeleportRevision != newPair.First.TeleportRevision ||
                oldPair.Second.TeleportRevision != newPair.Second.TeleportRevision ||
                oldPair.First.Shape != newPair.First.Shape || oldPair.Second.Shape != newPair.Second.Shape ||
                oldPair.First.Material != newPair.First.Material || oldPair.Second.Material != newPair.Second.Material)
            {
                wake(newPair);
            }
        }
    }
}

void RigidWorldSleep::Prepare(RigidWorld& inoutWorld, bool hasSolvedContacts) noexcept
{
    if (inoutWorld.mSettings.Sleep.IsEnabled == false)
    {
        return;
    }
    for (uint32 index = 0; index < inoutWorld.mSleepComponents.GetSize(); ++index)
    {
        inoutWorld.mSleepComponents[index] = { .Parent = index };
    }
    const RigidWorld::ContactTables& contacts = inoutWorld.mContactTables[1 - inoutWorld.mPublishedContacts];
    if (hasSolvedContacts == true)
    {
        markChangedContacts(inoutWorld);
        for (usize index = 0; index < contacts.PairCount; ++index)
        {
            join(inoutWorld, contacts.Pairs[index].First.Body, contacts.Pairs[index].Second.Body);
        }
    }
    for (const RigidWorld::JointSlot& joint : inoutWorld.mJoints)
    {
        if (joint.Phase == RigidWorld::JointPhase::Active)
        {
            join(inoutWorld, joint.Description.FirstBody, joint.Description.SecondBody);
        }
    }
    if (hasSolvedContacts == true)
    {
        for (usize index = 0; index < contacts.PairCount; ++index)
        {
            addAnchors(inoutWorld, contacts.Pairs[index].First.Body, contacts.Pairs[index].Second.Body);
        }
    }
    for (const RigidWorld::JointSlot& joint : inoutWorld.mJoints)
    {
        if (joint.Phase != RigidWorld::JointPhase::Active)
        {
            continue;
        }
        const JointDescription& description = joint.Description;
        addAnchors(inoutWorld, description.FirstBody, description.SecondBody);
        if (description.Motor.MaximumEffort > 0)
        {
            MarkWake(inoutWorld, description.FirstBody, SleepWakeReason::Motor);
            MarkWake(inoutWorld, description.SecondBody, SleepWakeReason::Motor);
        }
        const RigidWorld::BodySlot* firstOrNull = inoutWorld.findLive(description.FirstBody);
        const RigidWorld::BodySlot* secondOrNull = inoutWorld.findLive(description.SecondBody);
        if ((firstOrNull != nullptr && firstOrNull->TeleportRevision != joint.FirstTeleportRevision) ||
            (secondOrNull != nullptr && secondOrNull->TeleportRevision != joint.SecondTeleportRevision))
        {
            MarkWake(inoutWorld, description.FirstBody, SleepWakeReason::Teleport);
            MarkWake(inoutWorld, description.SecondBody, SleepWakeReason::Teleport);
        }
    }
    const bool hasGravity = inoutWorld.mSettings.GravityWorld != math::Vector3d{};
    for (uint32 index = 0; index < inoutWorld.mBodies.GetSize(); ++index)
    {
        const RigidWorld::BodySlot& slot = inoutWorld.mBodies[index];
        if (slot.IsLive == false || slot.Motion != MotionType::Dynamic)
        {
            continue;
        }
        RigidWorld::SleepComponent& component = inoutWorld.mSleepComponents[findRoot(inoutWorld, index)];
        component.HasAwake = component.HasAwake == true || slot.IsSleeping == false;
        component.HasSleeping = component.HasSleeping == true || slot.IsSleeping == true;
        component.IsIneligible = component.IsIneligible == true || slot.Continuous != ContinuousMode::Discrete;
        if (slot.PendingWakeReason != SleepWakeReason::None && component.WakeReason == SleepWakeReason::None)
        {
            component.WakeReason = slot.PendingWakeReason;
        }
        if (hasGravity == true && slot.GravityScale != 0 && component.HasSupport == false)
        {
            component.IsIneligible = true;
            if (component.WakeReason == SleepWakeReason::None)
            {
                component.WakeReason = SleepWakeReason::UnsupportedGravity;
            }
        }
    }
    for (uint32 index = 0; index < inoutWorld.mBodies.GetSize(); ++index)
    {
        RigidWorld::BodySlot& slot = inoutWorld.mBodies[index];
        if (slot.IsLive == false || slot.Motion != MotionType::Dynamic)
        {
            continue;
        }
        const RigidWorld::SleepComponent& component = inoutWorld.mSleepComponents[findRoot(inoutWorld, index)];
        const SleepWakeReason reason =
            component.WakeReason != SleepWakeReason::None
                ? component.WakeReason
                : (component.HasAwake == true && component.HasSleeping == true ? SleepWakeReason::ConnectedBodyAwake
                                                                               : SleepWakeReason::None);
        slot.TickWakeReason = SleepWakeReason::None;
        if (reason != SleepWakeReason::None)
        {
            slot.QuietSeconds = 0;
            if (slot.IsSleeping == true)
            {
                slot.TickWakeReason = reason;
                slot.IsSleeping = false;
            }
        }
        slot.PendingWakeReason = SleepWakeReason::None;
    }
}

void RigidWorldSleep::Publish(RigidWorld& inoutWorld) noexcept
{
    const SleepSettings& settings = inoutWorld.mSettings.Sleep;
    if (settings.IsEnabled == false)
    {
        return;
    }
    const float64 tickSeconds = inoutWorld.mSettings.TickSeconds;
    for (uint32 index = 0; index < inoutWorld.mBodies.GetSize(); ++index)
    {
        RigidWorld::BodySlot& slot = inoutWorld.mBodies[index];
        if (slot.IsLive == false || slot.Motion != MotionType::Dynamic)
        {
            continue;
        }
        RigidWorld::SleepComponent& component = inoutWorld.mSleepComponents[findRoot(inoutWorld, index)];
        const bool isQuiet = component.IsIneligible == false && component.WakeReason == SleepWakeReason::None &&
                             math::Length(slot.LinearVelocityWorld) <= settings.LinearSpeedMetersPerSecond &&
                             math::Length(slot.AngularVelocityWorld) <= settings.AngularSpeedRadiansPerSecond;
        slot.QuietSeconds = isQuiet == true ? math::Min(settings.DwellSeconds, slot.QuietSeconds + tickSeconds) : 0;
        component.DoesNeedMoreTime = component.DoesNeedMoreTime == true || slot.QuietSeconds < settings.DwellSeconds;
    }
    usize count = 0;
    for (uint32 index = 0; index < inoutWorld.mBodies.GetSize(); ++index)
    {
        RigidWorld::BodySlot& slot = inoutWorld.mBodies[index];
        if (slot.IsLive == false || slot.Motion != MotionType::Dynamic)
        {
            continue;
        }
        const uint32 root = findRoot(inoutWorld, index);
        const bool wasSleeping = slot.IsSleeping;
        const bool isSleeping = inoutWorld.mSleepComponents[root].DoesNeedMoreTime == false;
        slot.IsSleeping = isSleeping;
        if (isSleeping == true)
        {
            slot.LinearVelocityWorld = {};
            slot.AngularVelocityWorld = {};
        }
        inoutWorld.mSleepStates[count++] =
        {
            .Body = { .Owner = inoutWorld.mOwner, .Slot = index, .Generation = slot.Generation },
            .Component =
            {
                .Owner = inoutWorld.mOwner,
                .Slot = root,
                .Generation = inoutWorld.mBodies[root].Generation,
            },
            .QuietSeconds = slot.QuietSeconds,
            .IsSleeping = isSleeping,
            .HasFallenAsleep = isSleeping == true && wasSleeping == false,
            .WakeReason = slot.TickWakeReason,
        };
    }
    inoutWorld.mSleepStateCount = count;
}

Status RigidWorld::TryExportSleep(foundation::BorrowedView<SleepState> sleepBuffer,
                                  SleepExportResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (sleepBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    const usize written = math::Min(sleepBuffer.GetSize(), mSleepStateCount);
    for (usize index = 0; index < written; ++index)
    {
        sleepBuffer[index] = mSleepStates[index];
    }
    outResult =
    {
        .Tick = mNextTick > 0 ? mNextTick - 1 : 0,
        .BodyCount = mSleepStateCount,
        .WrittenCount = written,
        .IsComplete = written == mSleepStateCount,
    };
    return Status::Success;
}
} // namespace ludus::physics::rigid
