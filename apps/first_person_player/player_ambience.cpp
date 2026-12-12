#include "player_ambience.h"

#include <ludus/audio/content/loader.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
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
} // namespace

struct PlayerAmbience::Session final
{
    audio::AudioSystem System;
    audio::content::Loader Loader{System};
    audio::StreamHandle Stream;
    audio::VoiceHandle Voice;

    Session() noexcept = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;
    ~Session() noexcept
    {
        Loader.Cancel();
        if (Voice.IsValid() == true)
        {
            static_cast<void>(System.Stop(Voice));
        }
        if (Stream.IsValid() == true)
        {
            static_cast<void>(System.RetireStream(Stream));
        }
        static_cast<void>(System.BeginShutdown());
    }

    bool Begin(std::string_view root, std::string_view cue, audio::Mode mode) noexcept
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
                "Ambience {} cannot open stereo output ({}). Select an available output device and restart Play.",
                cue,
                audio::ToString(result));
            return false;
        }
        if (Loader.Begin(root, cue) != content::Status::Pending)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE,
                            "Cannot load ambience {}. Restore the packaged audio catalog and restart Play.",
                            cue);
            return false;
        }
        return true;
    }

    bool Start(audio::content::Lease lease, const PlayerAmbienceBinding& binding) noexcept
    {
        audio::content::Music music;
        uint32 bus = 0;
        uint32 channels = 0;
        if (Loader.GetMusic(lease, music) != content::Status::Ok || music.Region.Enabled == false ||
            Loader.PrepareMusicStream(lease, Stream, bus, channels) != audio::Status::Ok || channels != 2)
        {
            return false;
        }
        const float32 target = music.Gain * binding.Gain;
        const float32 initial = binding.FadeMilliseconds == 0 ? target : 0;
        if (System.PlayStreamGroup({&Stream, 1}, {&initial, 1}, bus, music.Priority, Voice) != audio::Status::Ok)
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

    State Poll(const PlayerAmbienceBinding& binding, State state) noexcept
    {
        Loader.Service();
        if (System.GetState() != audio::SystemState::Ready)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE,
                            "Lost output for ambience {}. Reconnect the audio device and restart Play.",
                            binding.Cue);
            return State::Failed;
        }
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
    if (mState == State::Waiting)
    {
        if (binding.Cue.empty() == true)
        {
            mState = State::Silent;
            return;
        }
        if (isVisible == false)
        {
            return;
        }
        mSession.Reset(new (std::nothrow) Session);
        if (mSession.Get() == nullptr || mDirectory.TryAppend("/ambience-") != StringStatus::Ok ||
            mDirectory.TryAppend(binding.Revision) != StringStatus::Ok)
        {
            LUDUS_LOG_ERROR(LOG_AMBIENCE,
                            "Cannot mount ambience {}. Free memory and use a shorter snapshot path.",
                            binding.Cue);
            mState = State::Failed;
        }
        else
        {
            mState =
                mSession->Begin(mDirectory.GetView(), binding.Cue, mode) == true ? State::Preparing : State::Failed;
        }
    }
    else if (mState == State::Preparing || mState == State::Playing)
    {
        mState = mSession->Poll(binding, mState);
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

audio::AudioSystem* PlayerAmbience::GetSystemOrNull() noexcept
{
    return mSession.Get() == nullptr ? nullptr : &mSession->System;
}
} // namespace ludus::first_person
