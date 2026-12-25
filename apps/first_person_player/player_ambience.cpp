#include "player_ambience.h"

#include "ambience_zone_playback.h"

#include <ludus/audio/content/loader.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <new>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_AMBIENCE, "WorldAmbience");
constexpr usize BUS_COUNT = 3;
constexpr StaticArray<std::string_view, BUS_COUNT> BUS_NAMES{{"master", "sfx", "music"}};
constexpr uint64 MILLISECONDS_PER_SECOND = 1000;

[[nodiscard]] bool HasZones(const PlayerAmbienceFrame& frame) noexcept
{
    return frame.ZonesOrNull != nullptr && frame.ZonesOrNull->Zones.Zones.IsEmpty() == false;
}

/// Content directory of a staged revision beside the snapshot.
[[nodiscard]] bool TryMakeRoot(const StaticString<content::MAX_ROOT_BYTES>& directory,
                               std::string_view revision,
                               StaticString<content::MAX_ROOT_BYTES>& outRoot) noexcept
{
    if (outRoot.TryAssign(directory.GetView()) == StringStatus::Ok &&
        outRoot.TryAppend("/ambience-") == StringStatus::Ok && outRoot.TryAppend(revision) == StringStatus::Ok)
    {
        return true;
    }
    LUDUS_LOG_ERROR(LOG_AMBIENCE, "The ambience path is too long. Move the World to a shorter path and restart Play.");
    return false;
}
} // namespace

struct PlayerAmbience::Session final
{
    audio::AudioSystem System;
    audio::content::Loader Loader{System};
    audio::content::PreparedMusicStream Stream;
    audio::VoiceHandle Voice;
    core::UniquePtr<AmbienceZonePlayback> Zones;
    State Loop = State::Silent;
    uint64 Tick = 0;

    Session() noexcept = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session() noexcept
    {
        Zones.Reset();
        Loader.Cancel();
        if (Voice.IsValid() == true)
        {
            static_cast<void>(System.Stop(Voice));
        }
        if (Stream.Handle.IsValid() == true)
        {
            static_cast<void>(System.RetireStream(Stream.Handle));
        }
        static_cast<void>(System.BeginShutdown());
    }

    bool Open(audio::Mode mode) noexcept
    {
        StaticArray<audio::BusConfig, BUS_COUNT> buses{};
        buses[0].ParentIndex = audio::kNoParent;
        buses[1].ParentIndex = 0;
        buses[2].ParentIndex = 0;
        audio::SystemConfig config;
        config.SystemMode = mode;
        config.Buses = {buses.GetData(), buses.GetSize()};
        const audio::Status result = System.Initialize(config);
        if (result != audio::Status::Ok)
        {
            LUDUS_LOG_ERROR(
                LOG_AMBIENCE,
                "Ambience cannot open stereo output ({}). Select an available output device and restart Play.",
                audio::ToString(result));
            return false;
        }
        return true;
    }

    bool BeginLoop(std::string_view root, std::string_view cue) noexcept
    {
        if (Loader.Begin(root, cue) != content::Status::Pending)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE,
                            "Cannot load ambience {}. Restore the packaged audio catalog and restart Play.",
                            cue);
            return false;
        }
        return true;
    }

    bool BeginZones(std::string_view root, const PlayerAmbienceZones& zones) noexcept
    {
        Zones.Reset(new (std::nothrow) AmbienceZonePlayback(System));
        if (Zones.Get() == nullptr ||
            Zones->TryConfigure(zones.Zones, root, gameplay::ambience::MAX_AMBIENCE_ZONE_VOICES) == false)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE, "Cannot start the ambience zones. Free memory and prepare the World again.");
            Zones.Reset();
            return false;
        }
        return true;
    }

    bool Start(audio::content::Lease lease, const PlayerAmbienceBinding& binding) noexcept
    {
        audio::content::Music music;
        if (Loader.GetMusic(lease, music) != content::Status::Ok || music.Region.Enabled == false ||
            Loader.PrepareMusicStream(lease, Stream) != audio::Status::Ok || Stream.Channels != 2)
        {
            return false;
        }
        const float32 target = music.Gain * binding.Gain;
        const float32 initial = binding.FadeMilliseconds == 0 ? target : 0;
        if (System.PlayStreamGroup({&Stream.Handle, 1}, {&initial, 1}, Stream.Bus, music.Priority, Voice) !=
            audio::Status::Ok)
        {
            return false;
        }
        if (binding.FadeMilliseconds == 0)
        {
            return true;
        }
        audio::SystemSnapshot snapshot;
        System.GetSystemSnapshot(snapshot);
        const uint64 frames =
            static_cast<uint64>(binding.FadeMilliseconds) * System.GetSampleRate() / MILLISECONDS_PER_SECOND;
        return System.SetStreamGroupGains(Voice, {&target, 1}, {snapshot.RenderFrame, static_cast<uint32>(frames)}) ==
               audio::Status::Ok;
    }

    /// False after the audio device was lost.
    bool Service(const PlayerAmbienceFrame& frame) noexcept
    {
        Loader.Service();
        if (System.GetState() != audio::SystemState::Ready)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE, "Lost the ambience output. Reconnect the audio device and restart Play.");
            return false;
        }
        if (Loop == State::Preparing || Loop == State::Playing)
        {
            Loop = PollLoop(frame.Binding, Loop);
        }
        if (Zones.Get() == nullptr)
        {
            return true;
        }
        if (frame.Tick < Tick)
        {
            Zones->Restart();
            Tick = frame.Tick;
        }
        // The adapter limits how many ticks one frame may mix.
        constexpr uint64 MAX_TICKS = 0xffffffffU;
        Zones->Service(
        {
            .Listener = frame.Listener,
            .Ticks = static_cast<uint32>(math::Min(frame.Tick - Tick, MAX_TICKS)),
            .IsPaused = frame.IsPaused,
            .ShouldWaitForCues = frame.ShouldWaitForCues,
        });
        Tick = frame.Tick;
        return true;
    }

    State PollLoop(const PlayerAmbienceBinding& binding, State state) noexcept
    {
        if (state == State::Playing)
        {
            audio::VoiceInfo info;
            if (System.GetVoiceInfo(Voice, info) == audio::Status::Ok && info.State != audio::VoiceState::Terminal)
            {
                return State::Playing;
            }
            LUDUS_LOG_ERROR(LOG_AMBIENCE,
                            "Ambience {} stopped. Restore its stereo source and restart Play.",
                            binding.Cue);
            return State::Failed;
        }
        audio::content::Lease lease;
        content::Diagnostic diagnostic;
        const content::Status status = Loader.Poll({{BUS_NAMES.GetData(), BUS_NAMES.GetSize()}, {}}, lease, diagnostic);
        if (status == content::Status::Pending)
        {
            return State::Preparing;
        }
        if (status == content::Status::Ok)
        {
            const bool hasStarted = Start(lease, binding);
            static_cast<void>(Loader.Release(lease));
            if (hasStarted == true)
            {
                LUDUS_LOG_INFO(LOG_AMBIENCE, "Started stereo ambience {}.", binding.Cue);
                static_cast<void>(logging::LogSystem::Flush());
                return State::Playing;
            }
        }
        LUDUS_LOG_ERROR(LOG_AMBIENCE,
                        "Cannot stream ambience {}. Restore the catalog, looping music definition and stereo source, "
                        "then prepare the World again.",
                        binding.Cue);
        return State::Failed;
    }
};

PlayerAmbience::PlayerAmbience() noexcept = default;
PlayerAmbience::~PlayerAmbience() noexcept = default;

void PlayerAmbience::SetSnapshotPath(std::string_view path) noexcept
{
    const usize slash = path.rfind('/');
    const std::string_view root = slash == path.npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
    if (mDirectory.TryAssign(root) != StringStatus::Ok)
    {
        mState = State::Failed;
        LUDUS_LOG_ERROR(LOG_AMBIENCE,
                        "The ambience path is too long. Move the World to a shorter path and restart Play.");
    }
}

void PlayerAmbience::Service(const PlayerAmbienceBinding& binding, bool isVisible, audio::Mode mode) noexcept
{
    Service({ .Binding = binding, .IsVisible = isVisible, .Mode = mode });
}

void PlayerAmbience::openSession(const PlayerAmbienceFrame& frame) noexcept
{
    mSession.Reset(new (std::nothrow) Session);
    if (mSession.Get() == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_AMBIENCE, "Cannot mount the World ambience. Free memory and restart Play.");
        mState = State::Failed;
        return;
    }
    mSession->Tick = frame.Tick;
    if (mSession->Open(frame.Mode) == false)
    {
        mState = State::Failed;
        return;
    }
    StaticString<content::MAX_ROOT_BYTES> root;
    const bool hasLoop = frame.Binding.Cue.empty() == false;
    if (hasLoop == true)
    {
        const bool hasBegun = TryMakeRoot(mDirectory, frame.Binding.Revision, root) == true &&
                              mSession->BeginLoop(root.GetView(), frame.Binding.Cue) == true;
        mSession->Loop = hasBegun == true ? State::Preparing : State::Failed;
    }
    if (HasZones(frame) == true && TryMakeRoot(mDirectory, frame.ZonesOrNull->Revision, root) == true)
    {
        static_cast<void>(mSession->BeginZones(root.GetView(), *frame.ZonesOrNull));
    }
    mState = mSession->Zones.Get() != nullptr ? State::Playing : hasLoop == true ? mSession->Loop : State::Failed;
}

void PlayerAmbience::Service(const PlayerAmbienceFrame& frame) noexcept
{
    if (mState == State::Waiting)
    {
        if (frame.Binding.Cue.empty() == true && HasZones(frame) == false)
        {
            mState = State::Silent;
            return;
        }
        if (frame.IsVisible == false)
        {
            return;
        }
        openSession(frame);
    }
    else if (mState == State::Preparing || mState == State::Playing)
    {
        const bool hasOutput = mSession->Service(frame);
        // Zones outlive a World loop that failed, and the loop outlives zones that failed.
        mState = hasOutput == false                 ? State::Failed
                 : mSession->Zones.Get() != nullptr ? State::Playing
                                                    : mSession->Loop;
    }
    else
    {
        return;
    }
    if (mState == State::Failed)
    {
        mSession.Reset();
    }
}

PlayerAmbience::State PlayerAmbience::GetState() const noexcept
{
    return mState;
}

AmbienceZonePlayback* PlayerAmbience::GetZonesOrNull() noexcept
{
    return mSession.Get() == nullptr ? nullptr : mSession->Zones.Get();
}

audio::AudioSystem* PlayerAmbience::GetSystemOrNull() noexcept
{
    return mSession.Get() == nullptr ? nullptr : &mSession->System;
}
} // namespace ludus::first_person
