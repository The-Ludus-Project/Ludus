#include "internal/gameplay_audio.h"
#include "internal/random_domains.h"

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include <ludus/audio/content/definitions.h>

namespace ludus::world_demo
{
namespace
{
namespace timing = foundation::time;
namespace math = foundation::math;
using ContentStatus = audio::content::ContentStatus;
constexpr uint64 MILLISECONDS_PER_SECOND = 1000;
constexpr timing::Duration LOAD_TIMEOUT = timing::Seconds(10);
constexpr usize BUS_COUNT = 2;
constexpr usize GROUP_COUNT = 2;
constexpr StaticArray<std::string_view, BUS_COUNT> BUSES{"master", "sfx"};
constexpr StaticArray<std::string_view, GROUP_COUNT> GROUPS{"default", "impacts"};
// One active loop per live target. Stop before reusing its slot.
static_assert(MAX_WORLD_ENTITIES <= audio::app::ADAPTER_LOOP_CAPACITY);
} // namespace

GameplayAudio::GameplayAudio(audio::AudioSystem& inoutAudio) noexcept
    : mAudio(inoutAudio), mLoader(inoutAudio), mEvents(inoutAudio)
{
}

bool GameplayAudio::Prepare(std::string_view root, audio::Mode mode) noexcept
{
    StaticArray<audio::BusConfig, BUS_COUNT> buses{};
    buses[1].ParentIndex = 0;
    const StaticArray<audio::GroupConfig, GROUP_COUNT> groups{};
    const audio::SystemConfig config{ .SystemMode = mode, .Buses = MakeSpan(buses), .Groups = MakeSpan(groups) };
    if (mAudio.Initialize(config) != audio::Status::Ok || mAudio.GetState() != audio::SystemState::Ready)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "Gameplay audio unavailable. Check the output device and relaunch. Play continues silently.");
        return false;
    }
    timing::Deadline deadline;
    audio::content::Diagnostic diagnostic;
    audio::content::Lease lease;
    const audio::content::Routing routing{MakeSpan(BUSES), MakeSpan(GROUPS)};
    ContentStatus status = mLoader.Begin(root, "sound/impact");
    if (deadline.Arm(timing::Now(), LOAD_TIMEOUT) == timing::TimeStatus::Ok)
    {
        while (status == ContentStatus::Pending && deadline.IsExpired(timing::Now()) == false)
        {
            status = mLoader.Poll(routing, lease, diagnostic);
            if (status == ContentStatus::Pending)
            {
                foundation::threading::SleepFor(timing::Milliseconds(1));
            }
        }
    }
    audio::content::Sound sound;
    if (status != ContentStatus::Ok || mLoader.GetSound(lease, sound, mImpact) != ContentStatus::Ok ||
        mEvents.ValidateDescriptor(mImpact).Valid == false)
    {
        mLoader.RequestCancel();
        (void)mAudio.BeginShutdown();
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "Cannot prepare sound/impact from '{}'. Check catalog.json, the source clips and sfx routing. "
                       "Play continues silently.",
                       root);
        return false;
    }
    // The loader owns this one revision until its destructor runs, before mixer destruction.
    mCooldownTicks = (sound.CooldownMs * TICKS_PER_SECOND + MILLISECONDS_PER_SECOND - 1) / MILLISECONDS_PER_SECOND;
    mShouldSuppressWhileActive = sound.SuppressWhileActive == true || mImpact.Looping == true;
    mIsReady = true;
    return true;
}

void GameplayAudio::stop(Owner& inoutOwner) noexcept
{
    if (inoutOwner.Tag != 0)
    {
        mEvents.StopOwnedLoops(inoutOwner.Tag);
        inoutOwner = {};
    }
}

void GameplayAudio::Reset() noexcept
{
    for (Owner& owner : mOwners)
    {
        stop(owner);
    }
    mWorld = 0;
    mCompletedTick = 0;
    mLastImpactTick = 0;
    mLastImpactSequence = 0;
}

void GameplayAudio::playImpact(const GameWorld& world, const PresentationEvent& event) noexcept
{
    const EntityId target = event.Target;
    if (mIsReady == false || target.World != mWorld || target.Slot >= MAX_WORLD_ENTITIES || target.Generation == 0 ||
        (mImpact.Looping == true && world.Registry().IsActive(target) == false))
    {
        ++mStatistics.Dropped;
        return;
    }
    Owner& owner = mOwners[target.Slot];
    if (owner.Entity != target)
    {
        stop(owner);
        if (mNextTag == 0)
        {
            ++mStatistics.Dropped;
            return;
        }
        owner = {target, mNextTag++};
    }
    math::RandomKey key;
    math::RandomAddress address;
    uint32 variation = 0;
    if (math::TryMakeRandomKey(world.GetWorldSeed().Value, RANDOM_DOMAIN_DAMAGE_SOUND, key) !=
            math::MathStatus::Success ||
        math::TryMakeRandomAddress({ .Scope = event.Tick, .Event = event.Sequence }, address) !=
            math::MathStatus::Success ||
        math::TrySampleBounded(key, address, mImpact.VariationCount, variation) != math::MathStatus::Success)
    {
        ++mStatistics.Dropped;
        return;
    }
    // The fixed listener looks down -Z. Map room north to forward and keep the copied impact anchor.
    const audio::app::TriggerRequest request
    {
        .EventId = mImpact.EventId,
        .OwnerTag = owner.Tag,
        .CooldownTicks = mCooldownTicks,
        .SuppressWhileActive = mShouldSuppressWhileActive,
        .Play =
        {
            .Clip = mImpact.Variations[variation],
            .BusIndex = mImpact.BusIndex,
            .GroupIndex = mImpact.GroupIndex,
            .Priority = mImpact.Priority,
            .Gain = mImpact.DefaultGain,
            .Rate = mImpact.Rate,
            .Looping = mImpact.Looping,
            .Policy = mImpact.Policy,
            .Positional = mImpact.Positional,
            .EmitterPosition = {event.Anchor.X, 0, -event.Anchor.Y},
            .MinDistance = mImpact.MinDistance,
            .MaxDistance = mImpact.MaxDistance,
            .PolicyTag = mImpact.EventId,
        },
        .IsOwnedLoop = mImpact.Looping,
    };
    const audio::app::TriggerResult result = mEvents.Trigger(request, event.Tick);
    if (result.Admitted == true)
    {
        ++mStatistics.Admitted;
    }
    else if (result.Suppressed == audio::app::SuppressReason::Cooldown ||
             result.Suppressed == audio::app::SuppressReason::AlreadyActive)
    {
        ++mStatistics.Suppressed;
    }
    else
    {
        ++mStatistics.Dropped;
    }
}

void GameplayAudio::Deliver(const GameWorld& world,
                            BorrowedView<const PresentationEvent> events,
                            bool isPaused) noexcept
{
    if (mWorld != world.Registry().GetWorld())
    {
        Reset();
        mWorld = world.Registry().GetWorld();
    }
    for (Owner& owner : mOwners)
    {
        if (owner.Tag != 0 && (isPaused == true || world.Registry().IsActive(owner.Entity) == false))
        {
            stop(owner);
        }
    }
    mCompletedTick = world.GetTick();
    if (events.IsValid() == false)
    {
        ++mStatistics.Dropped;
        return;
    }
    // Sequence restarts at zero each tick. Advance past even muted or rejected requests.
    for (const PresentationEvent& event : events)
    {
        if (event.Kind != EventKind::Damage || event.World != mWorld || event.Tick > mCompletedTick ||
            event.Tick < mLastImpactTick || (event.Tick == mLastImpactTick && event.Sequence <= mLastImpactSequence))
        {
            continue;
        }
        mLastImpactTick = event.Tick;
        mLastImpactSequence = event.Sequence;
        if (isPaused == true)
        {
            ++mStatistics.Suppressed;
            continue;
        }
        playImpact(world, event);
    }
}

void GameplayAudio::Service() noexcept
{
    // Loader::Service already services the mixer, including durable terminal acknowledgements.
    mLoader.Service();
    mEvents.Update(mCompletedTick);
    ++mStatistics.Services;
    if (mIsReady == true && mAudio.GetMode() == audio::Mode::Device && mAudio.GetDeviceStatus() != audio::Status::Ok)
    {
        Reset();
        mIsReady = false;
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "Gameplay audio lost. Check the output device and relaunch. Play continues silently.");
    }
}
} // namespace ludus::world_demo
