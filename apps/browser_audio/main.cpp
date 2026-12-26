#include "content.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/audio/audio_system.h>

#include <emscripten/emscripten.h>

#include <new>

namespace
{
using namespace ludus::audio;
using namespace browser_audio;
using ludus::foundation::StaticArray;

constexpr uint32 CLIP_COUNT = 2;
constexpr uint32 GYM_VOICE_COUNT = 2;
constexpr uint32 GYM_GROUP_ADMISSION = 4;
constexpr uint8 HIGH_PRIORITY = 7;
constexpr float32 DUCK_DB = -12.0F;
constexpr float32 SPLIT_LISTENER_DISTANCE = 50.0F;
constexpr float32 GYM_MAX_DISTANCE = 10.0F;
constexpr float32 GYM_VOICE_GAIN = 0.25F;
constexpr float32 MAXIMUM_LOAD_VOICE_GAIN = 0.04F;
constexpr StaticArray<BusConfig, BUS_COUNT> BUSES{{{0, kNoParent}, {1, 0}, {2, 0}}};
constexpr StaticArray<GroupConfig, GROUP_COUNT> GROUPS{{{}, {GYM_GROUP_ADMISSION, 1}}};

ludus::foundation::core::UniquePtr<AudioSystem> gAudio;
StaticArray<PlayParams, CLIP_COUNT> gClips{};
StaticArray<VoiceHandle, GYM_VOICE_COUNT> gGymVoices{};
ModifierHandle gModifier;
StreamHandle gStream;
PlayParams gStreamVoice;
Status gCloseResult = Status::NotReady;
Status gOwnerStatus = Status::NotReady;

uint32 RecordStatus(Status status) noexcept
{
    gOwnerStatus = status;
    return static_cast<uint32>(status);
}
} // namespace

extern "C" {
EMSCRIPTEN_KEEPALIVE uint32 OpenAudio(uint32 outputRate) noexcept
{
    if (gAudio.Get() != nullptr && gAudio->GetShutdownState() == ShutdownState::Complete)
    {
        gAudio.Reset();
    }
    if (gAudio.Get() == nullptr)
    {
        gAudio.Reset(new (std::nothrow) AudioSystem{});
        if (gAudio.Get() == nullptr)
        {
            return RecordStatus(Status::OutOfMemory);
        }
        gClips = {};
        gGymVoices = {};
        gModifier = {};
        gStream = {};
        gStreamVoice = {};
        gCloseResult = Status::NotReady;
        SystemConfig config;
        config.SystemMode = Mode::Device;
        config.SampleRate = outputRate;
        config.Buses = {BUSES.GetData(), BUSES.GetSize()};
        config.Groups = {GROUPS.GetData(), GROUPS.GetSize()};
        const Status status = gAudio->Initialize(config);
        if (status != Status::Pending)
        {
            gAudio.Reset();
            return RecordStatus(status);
        }
    }
    return RecordStatus(gAudio->ResumeFromUserGesture());
}

EMSCRIPTEN_KEEPALIVE uint32 CloseAudio() noexcept
{
    gCloseResult = gAudio.Get() != nullptr ? gAudio->BeginShutdown() : Status::NotReady;
    return RecordStatus(gCloseResult);
}

EMSCRIPTEN_KEEPALIVE void ServiceAudio() noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return;
    }
    gAudio->Service();
    if (gAudio->GetShutdownState() == ShutdownState::Complete)
    {
        gCloseResult = Status::Ok;
    }
    else if (gAudio->GetShutdownState() == ShutdownState::Failed)
    {
        gCloseResult = Status::DeviceError;
    }
}

EMSCRIPTEN_KEEPALIVE uint32 GetAudioState() noexcept
{
    return static_cast<uint32>(gAudio.Get() != nullptr ? gAudio->GetState() : SystemState::Disabled);
}

EMSCRIPTEN_KEEPALIVE uint32 GetAudioStatus() noexcept
{
    return static_cast<uint32>(gAudio.Get() != nullptr ? gAudio->GetDeviceStatus() : gOwnerStatus);
}

EMSCRIPTEN_KEEPALIVE uint32 GetCloseStatus() noexcept
{
    return static_cast<uint32>(gCloseResult);
}

EMSCRIPTEN_KEEPALIVE uint32 GetAudioGeneration() noexcept
{
    return gAudio.Get() != nullptr ? gAudio->GetSession() : 0;
}

EMSCRIPTEN_KEEPALIVE uint32 GetAudioRate() noexcept
{
    return gAudio.Get() != nullptr ? gAudio->GetSampleRate() : 0;
}

EMSCRIPTEN_KEEPALIVE uint32 GetEncodedLimit() noexcept
{
    return BROWSER_ENCODED_CAP_BYTES;
}

EMSCRIPTEN_KEEPALIVE uint32 GetResidentBytes() noexcept
{
    SystemSnapshot snapshot;
    if (gAudio.Get() != nullptr)
    {
        gAudio->GetSystemSnapshot(snapshot);
    }
    return static_cast<uint32>(snapshot.ResidentPcmBytes);
}

EMSCRIPTEN_KEEPALIVE uint32 GetRingBytes() noexcept
{
    SystemSnapshot snapshot;
    if (gAudio.Get() != nullptr)
    {
        gAudio->GetSystemSnapshot(snapshot);
    }
    return static_cast<uint32>(snapshot.StreamRingBytes);
}

EMSCRIPTEN_KEEPALIVE uint32 GetAudioFrame() noexcept
{
    SystemSnapshot snapshot;
    if (gAudio.Get() != nullptr)
    {
        gAudio->GetSystemSnapshot(snapshot);
    }
    return static_cast<uint32>(snapshot.RenderFrame);
}

EMSCRIPTEN_KEEPALIVE const char* DescribeStatus(uint32 status) noexcept
{
    return ToString(static_cast<Status>(status));
}

EMSCRIPTEN_KEEPALIVE uint32 BeginClip(const uint8* bytesOrNull, uint32 size) noexcept
{
    if (gAudio.Get() == nullptr || bytesOrNull == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    const ClipDescriptor& descriptor = browser_audio::GetCandidate().Source;
    return RecordStatus(gAudio->BeginPrepareBrowserClip({bytesOrNull, size}, descriptor));
}

EMSCRIPTEN_KEEPALIVE uint32 PollClip(uint32 clipIndex) noexcept
{
    if (gAudio.Get() == nullptr || clipIndex >= CLIP_COUNT)
    {
        return RecordStatus(Status::InvalidArgument);
    }
    ClipHandle clip;
    const Status status = gAudio->PollPreparedBrowserClip(clip);
    if (status == Status::Ok)
    {
        if (gClips[clipIndex].Clip.IsValid() == true)
        {
            (void)gAudio->RetireClip(gClips[clipIndex].Clip);
        }
        gClips[clipIndex] = browser_audio::GetCandidate().Voice;
        gClips[clipIndex].Clip = clip;
    }
    return RecordStatus(status);
}

EMSCRIPTEN_KEEPALIVE uint32 BeginStream(const uint8* bytesOrNull, uint32 size) noexcept
{
    if (gAudio.Get() == nullptr || bytesOrNull == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    const browser_audio::Playback& candidate = browser_audio::GetCandidate();
    StreamDescriptor stream;
    stream.Format = candidate.Source.Format;
    stream.SourceLoopBegin = candidate.Source.SourceLoopBegin;
    stream.SourceLoopEnd = candidate.Source.SourceLoopEnd;
    stream.Looping = candidate.Voice.Looping;
    return RecordStatus(gAudio->BeginPrepareBrowserStream({bytesOrNull, size}, stream));
}

EMSCRIPTEN_KEEPALIVE uint32 PollStream() noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    StreamHandle stream;
    const Status status = gAudio->PollPreparedBrowserStream(stream);
    if (status == Status::Ok)
    {
        if (gStream.IsValid() == true)
        {
            (void)gAudio->RetireStream(gStream);
        }
        gStream = stream;
        gStreamVoice = browser_audio::GetCandidate().Voice;
    }
    return RecordStatus(status);
}

EMSCRIPTEN_KEEPALIVE uint32 PlayPreparedStream() noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    VoiceHandle voice;
    return RecordStatus(
        gAudio->PlayStream(gStream, gStreamVoice.BusIndex, gStreamVoice.Priority, gStreamVoice.Gain, voice));
}

EMSCRIPTEN_KEEPALIVE uint32 GetStreamStarvations() noexcept
{
    SystemSnapshot snapshot;
    if (gAudio.Get() != nullptr)
    {
        gAudio->GetSystemSnapshot(snapshot);
    }
    return static_cast<uint32>(snapshot.StreamStarvations);
}

EMSCRIPTEN_KEEPALIVE uint32 PlayClip(Slot slot, float32 pan, LoopMode loopMode, float32 rate) noexcept
{
    const uint32 clipIndex = static_cast<uint32>(slot);
    if (gAudio.Get() == nullptr || clipIndex >= CLIP_COUNT)
    {
        return RecordStatus(Status::NotReady);
    }
    PlayParams parameters = gClips[clipIndex];
    parameters.ExplicitPan = pan;
    parameters.Looping = parameters.Looping == true && loopMode == LoopMode::Authored;
    parameters.Policy = VirtualPolicy::AdvanceWhenVirtual;
    parameters.Rate *= rate;
    VoiceHandle voice;
    return RecordStatus(gAudio->PlayClip(parameters, voice));
}

EMSCRIPTEN_KEEPALIVE void StopPlayback() noexcept
{
    if (gAudio.Get() != nullptr)
    {
        gAudio->StopAll();
    }
}

EMSCRIPTEN_KEEPALIVE uint32 GetAppliedCommands() noexcept
{
    return gAudio.Get() != nullptr ? static_cast<uint32>(gAudio->GetAppliedSequence()) : 0;
}

EMSCRIPTEN_KEEPALIVE uint32 GetCommandCapacity() noexcept
{
    return COMMAND_QUEUE_CAPACITY;
}

EMSCRIPTEN_KEEPALIVE uint32 GetCommandRoom() noexcept
{
    return gAudio.Get() != nullptr ? gAudio->GetCommandRoom() : 0;
}

EMSCRIPTEN_KEEPALIVE uint32 SetProbeGains(uint32 count, Slot slot, float32 lastGain) noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    StaticArray<Command, MAX_BATCH_RECORDS> commands;
    uint32 remaining = count;
    while (remaining != 0)
    {
        const uint32 batchCount = remaining > MAX_BATCH_RECORDS ? MAX_BATCH_RECORDS : remaining;
        for (uint32 index = 0; index < batchCount; ++index)
        {
            Command& command = commands[index];
            command.Kind = CommandKind::SetBusUserGain;
            command.BusIndex = slot == Slot::Music ? MUSIC_BUS : EFFECTS_BUS;
            command.BusGain = index + 1 == batchCount ? lastGain : 1.0F;
        }
        const Status status = gAudio->TrySubmitBatch({commands.GetData(), batchCount}).Result;
        if (status != Status::Ok)
        {
            return RecordStatus(status);
        }
        remaining -= batchCount;
    }
    return RecordStatus(Status::Ok);
}

EMSCRIPTEN_KEEPALIVE uint32 OpenStackLoad() noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    PlayParams voice;
    voice.Clip = gClips[0].Clip;
    voice.Policy = VirtualPolicy::AdvanceWhenVirtual;
    voice.Looping = true;
    voice.Gain = MAXIMUM_LOAD_VOICE_GAIN;
    for (uint32 index = 0; index < GROUP_MAX_ADMITTED_LIMIT; ++index)
    {
        VoiceHandle handle;
        const Status status = gAudio->PlayClip(voice, handle);
        if (status != Status::Ok)
        {
            return RecordStatus(status);
        }
    }
    return RecordStatus(Status::Ok);
}

EMSCRIPTEN_KEEPALIVE uint32 GetMixedVoiceCount() noexcept
{
    SystemSnapshot snapshot;
    if (gAudio.Get() != nullptr)
    {
        gAudio->GetSystemSnapshot(snapshot);
    }
    return snapshot.MixedVoices;
}

EMSCRIPTEN_KEEPALIVE uint32 MuteMusic(uint32 shouldMute) noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    Command command;
    command.Kind = CommandKind::SetBusUserGain;
    command.BusIndex = MUSIC_BUS;
    command.BusGain = shouldMute != 0 ? 0.0F : 1.0F;
    return RecordStatus(gAudio->TrySubmitBatch({&command, 1}).Result);
}

EMSCRIPTEN_KEEPALIVE uint32 DuckMusic(uint32 shouldDuck) noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    if (shouldDuck != 0)
    {
        const ModifierValue value{MUSIC_BUS, DUCK_DB};
        return RecordStatus(gAudio->AcquireModifier({&value, 1}, 1.0F, gModifier));
    }
    const Status status = gAudio->ReleaseModifier(gModifier);
    if (status == Status::Ok)
    {
        gModifier = {};
    }
    return RecordStatus(status);
}

EMSCRIPTEN_KEEPALIVE uint32 StartGym(uint32 shouldSeparateListener) noexcept
{
    if (gAudio.Get() == nullptr)
    {
        return RecordStatus(Status::NotReady);
    }
    Command listener;
    listener.Kind = CommandKind::SetListener;
    listener.Listener.PanningPosition.X = -1.0F;
    listener.Listener.AttenuationPosition.X = shouldSeparateListener != 0 ? SPLIT_LISTENER_DISTANCE : 0.0F;
    const BatchResult pose = gAudio->TrySubmitBatch({&listener, 1});
    if (pose.Result != Status::Ok)
    {
        return RecordStatus(pose.Result);
    }
    PlayParams voice;
    voice.Clip = gClips[0].Clip;
    voice.GroupIndex = GYM_GROUP;
    voice.Positional = true;
    voice.MaxDistance = GYM_MAX_DISTANCE;
    voice.Policy = VirtualPolicy::AdvanceWhenVirtual;
    voice.Looping = true;
    voice.Gain = GYM_VOICE_GAIN;
    const Status first = gAudio->PlayClip(voice, gGymVoices[0]);
    if (first != Status::Ok)
    {
        return RecordStatus(first);
    }
    voice.Priority = HIGH_PRIORITY;
    voice.Origin = AttenuationOrigin::PanningPosition;
    return RecordStatus(gAudio->PlayClip(voice, gGymVoices[1]));
}

EMSCRIPTEN_KEEPALIVE void AllowGymReentry() noexcept
{
    if (gAudio.Get() != nullptr)
    {
        (void)gAudio->Stop(gGymVoices[1]);
    }
}

EMSCRIPTEN_KEEPALIVE uint32 GetVoiceSilence(uint32 voiceIndex) noexcept
{
    if (gAudio.Get() == nullptr || voiceIndex >= GYM_VOICE_COUNT)
    {
        return 0;
    }
    VoiceInfo info;
    (void)gAudio->GetVoiceInfo(gGymVoices[voiceIndex], info);
    return static_cast<uint32>(info.Silence);
}
}

int main()
{
    return 0;
}
