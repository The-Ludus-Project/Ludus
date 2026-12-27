#pragma once

#include "world.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/audio_app_adapter.h>
#include <ludus/audio/audio_system.h>
#include <ludus/audio/content/loader.h>

#include <string_view>

namespace ludus::world_demo
{
struct GameplayAudioStatistics final
{
    uint64 Admitted = 0;
    uint64 Suppressed = 0;
    uint64 Dropped = 0;
    uint64 Services = 0;
};

/// Native presentation owner for the optional damage cue. The dedicated mixer outlives this adapter.
class GameplayAudio final
{
public:
    explicit GameplayAudio(audio::AudioSystem& inoutAudio) noexcept;
    /// Cold startup only. Resolve sound/impact and hold its lease through the run.
    [[nodiscard]] bool Prepare(std::string_view root, audio::Mode mode) noexcept;
    /// Borrow the ordered outbox before the application drains it. Never retry optional sounds.
    void Deliver(const GameWorld& world, BorrowedView<const PresentationEvent> events, bool isPaused) noexcept;
    /// Once per frame callback, including loading and skipped frames.
    void Service() noexcept;
    void Reset() noexcept;
    [[nodiscard]] LUDUS_INLINE GameplayAudioStatistics GetStatistics() const noexcept
    {
        return mStatistics;
    }

private:
    struct Owner final
    {
        EntityId Entity;
        uint32 Tag = 0;
    };
    void playImpact(const GameWorld& world, const PresentationEvent& event) noexcept;
    void stop(Owner& inoutOwner) noexcept;

    audio::AudioSystem& mAudio;
    audio::content::Loader mLoader;
    audio::app::EventAdapter mEvents;
    audio::app::EventDescriptor mImpact;
    foundation::StaticArray<Owner, MAX_WORLD_ENTITIES> mOwners{};
    uint32 mNextTag = 1;
    uint64 mWorld = 0;
    uint64 mCompletedTick = 0;
    uint64 mLastImpactTick = 0;
    uint64 mLastImpactSequence = 0;
    uint64 mCooldownTicks = 0;
    bool mShouldSuppressWhileActive = false;
    bool mIsReady = false;
    GameplayAudioStatistics mStatistics;
};
} // namespace ludus::world_demo
