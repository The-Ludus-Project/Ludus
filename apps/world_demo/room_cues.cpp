#include "internal/room_cues.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::world_demo
{
namespace
{
constexpr usize MAX_ENCODED_LABEL_BYTES = usize{96} * 1024;
constexpr uint32 MILLISECONDS_PER_SECOND = 1000;
constexpr uint32 SPEECH_DELAY_MS = 600;
constexpr uint32 ROOM_SOUND_MS = 150;
constexpr uint32 SHORT_GAP_MS = 50;
constexpr uint32 LONG_GAP_MS = 350;

bool ReadClip(const filesystem::Provider& pack, std::string_view path, Array<uint8>& outBytes) noexcept
{
    filesystem::ProviderFile* fileOrNull = nullptr;
    if (pack.OpenRead(path, fileOrNull).Succeeded() == false)
    {
        return false;
    }
    core::UniquePtr<filesystem::ProviderFile> file(fileOrNull);
    const uint64 size = file->Size();
    if (size == 0 || size > MAX_ENCODED_LABEL_BYTES || outBytes.TryResize(static_cast<usize>(size)) == false)
    {
        return false;
    }
    const filesystem::ReadResult read = file->ReadAt(0, {outBytes.GetData(), outBytes.GetSize()});
    return read.Outcome.Succeeded() == true && read.BytesRead == size;
}
} // namespace

RoomCues::RoomCues(audio::AudioSystem& inoutAudio, CueOptions options) noexcept : mAudio(inoutAudio), mOptions(options)
{
}

bool RoomCues::Prepare(const filesystem::Provider& pack) noexcept
{
    if (mOptions.Companion == CueCompanion::VisualOnly)
    {
        mIsAvailable = true;
        return true;
    }
    constexpr StaticArray<std::string_view, CLIPS> PATHS{"exit-north.wav",
                                                         "exit-east.wav",
                                                         "exit-south.wav",
                                                         "exit-west.wav",
                                                         "post-north.wav",
                                                         "post-east.wav",
                                                         "post-south.wav",
                                                         "post-west.wav",
                                                         "empty.wav",
                                                         "room.wav"};
    Array<uint8> bytes;
    for (usize i = 0; i < CLIPS; ++i)
    {
        if (ReadClip(pack, PATHS[i], bytes) == false ||
            mAudio.PrepareClip({bytes.GetData(), bytes.GetSize()}, {}, mClips[i]) != audio::Status::Ok)
        {
            LUDUS_LOG_ERROR(
                logging::LOG_CORE,
                "Room audio unavailable. Rebuild the room pack with valid '{}'. Movement remains available.",
                PATHS[i]);
            return false;
        }
    }
    mIsAvailable = true;
    return true;
}

// Thanks to Shahid Latif, Hagen Tarner and Fabian Beck, "Talking Realities: Audio Guides in Virtual Reality
// Visualizations", IEEE CG&A 42(1), pp. 73–83, Fig. 2
// (https://hci.informatik.uni-due.de/fileadmin/migratedchairt3assets/file/CG_A_Talking_Realities_01.pdf).
// The marker follows the observed mixer state of the very same label, never an elapsed-time guess.
void RoomCues::mark(usize active) noexcept
{
    if (mAnswer.Active == active)
    {
        return;
    }
    const bool isStarting = active < mAnswer.Count;
    [[maybe_unused]] const RoomLabel& label = mAnswer.Labels[isStarting == true ? active : mAnswer.Active];
    mAnswer.Active = active;
    audio::SystemSnapshot snapshot;
    mAudio.GetSystemSnapshot(snapshot);
    LUDUS_LOG_INFO(logging::LOG_CORE,
                   "Room cue world={} tick={} id={} bearing={} mixed={} marker={} frame={}",
                   mAnswer.World,
                   mAnswer.Tick,
                   label.Id.View(),
                   GetBearingName(label.Direction),
                   isStarting,
                   isStarting == true && mOptions.Companion == CueCompanion::Active,
                   snapshot.RenderFrame);
}

void RoomCues::stop() noexcept
{
    if (mAnswer.World != 0 && mIsAvailable == true && mOptions.Companion != CueCompanion::VisualOnly)
    {
        mAudio.StopAll();
    }
    mark(MAX_ROOM_LABELS);
    mAnswer = {};
    mVoice = {};
    mIndex = 0;
}

void RoomCues::Reset() noexcept
{
    if (mWorld != 0)
    {
        stop();
    }
    mLast = CueRequest::None;
    mWorld = 0;
}

void RoomCues::fail() noexcept
{
    Reset();
    mIsAvailable = false;
    LUDUS_LOG_ERROR(
        logging::LOG_CORE,
        "Room audio unavailable. Check the output device and relaunch to retry. Movement remains available.");
}

void RoomCues::playLabel() noexcept
{
    const RoomLabel& label = mAnswer.Labels[mIndex];
    const usize clip = static_cast<usize>(label.Object) * BEARINGS + static_cast<usize>(label.Direction) -
                       static_cast<usize>(CueRequest::North);
    audio::PlayParams speech{ .Clip = mClips[clip] };
    if (mIndex == 0)
    {
        audio::SystemSnapshot snapshot;
        mAudio.GetSystemSnapshot(snapshot);
        // Fixed onset for all four conditions. The packaged chime lasts exactly 150 ms.
        const auto frameAt = [&](uint32 milliseconds) noexcept {
            return snapshot.RenderFrame + snapshot.SampleRate * milliseconds / MILLISECONDS_PER_SECOND;
        };
        speech.StartFrame = frameAt(SPEECH_DELAY_MS);
        if (mOptions.Sound != RoomSound::Quiet)
        {
            const uint32 gap = mOptions.Sound == RoomSound::LongGap ? LONG_GAP_MS : SHORT_GAP_MS;
            const uint32 delay =
                mOptions.Sound == RoomSound::Overlap ? SPEECH_DELAY_MS : SPEECH_DELAY_MS - ROOM_SOUND_MS - gap;
            audio::VoiceHandle chime;
            if (mAudio.PlayClip(
                    {
                        .Clip = mClips[ROOM_SOUND],
                        .StartFrame = frameAt(delay),
                    },
                    chime) != audio::Status::Ok)
            {
                fail();
                return;
            }
        }
    }
    if (mAudio.PlayClip(speech, mVoice) != audio::Status::Ok)
    {
        fail();
    }
}

void RoomCues::service() noexcept
{
    mAudio.Service();
    if (mAudio.GetMode() == audio::Mode::Device && mAudio.GetDeviceStatus() != audio::Status::Ok)
    {
        fail();
        return;
    }
    if (mVoice.IsValid() == false)
    {
        return;
    }
    audio::VoiceInfo info;
    if (mAudio.GetVoiceInfo(mVoice, info) == audio::Status::Ok && info.State != audio::VoiceState::Terminal)
    {
        if (info.State == audio::VoiceState::Mixed)
        {
            mark(mIndex);
        }
        return;
    }
    // Service may already have reclaimed the generation. Only the current handle can advance the list.
    mVoice = {};
    mark(MAX_ROOM_LABELS);
    if (++mIndex < mAnswer.Count)
    {
        playLabel();
    }
}

void RoomCues::Update(const GameWorld& world, CueRequest request) noexcept
{
    if (mIsAvailable == false)
    {
        return;
    }
    if (mWorld != world.Registry().GetWorld())
    {
        Reset();
        mWorld = world.Registry().GetWorld();
    }
    if (request == CueRequest::Stop)
    {
        stop();
        return;
    }
    if (mOptions.Companion != CueCompanion::VisualOnly)
    {
        service();
    }
    if (request == CueRequest::Repeat)
    {
        request = mLast;
    }
    if (mIsAvailable == false || request == CueRequest::None || mOptions.Mode == CueMode::Off ||
        (mOptions.Mode != CueMode::Both && (request == CueRequest::List) != (mOptions.Mode == CueMode::List)))
    {
        return;
    }
    mLast = request;
    const RoomAnswer answer = QueryRoom(world, request);
    LUDUS_LOG_INFO(logging::LOG_CORE,
                   "Room request world={} tick={} position=({},{}) mode={} eligible={}",
                   answer.World,
                   answer.Tick,
                   answer.OriginWorld.X,
                   answer.OriginWorld.Y,
                   request == CueRequest::List ? std::string_view("list") : GetBearingName(request),
                   answer.Count);
    if (answer.Count == 0 && mVoice.IsValid() == true)
    {
        // An empty scan never cuts off speech, with or without the no-result tone.
        return;
    }
    stop();
    mAnswer = answer;
    for (usize i = 0; i < answer.Count; ++i)
    {
        [[maybe_unused]] const RoomLabel& label = answer.Labels[i];
        LUDUS_LOG_INFO(logging::LOG_CORE,
                       "Room cue world={} tick={} row={} id={} bearing={}",
                       answer.World,
                       answer.Tick,
                       i + 1,
                       label.Id.View(),
                       GetBearingName(label.Direction));
    }
    if (mOptions.Companion == CueCompanion::VisualOnly)
    {
        return;
    }
    if (answer.Count != 0)
    {
        playLabel();
    }
    else if (mOptions.HasEmptyTone == true)
    {
        audio::VoiceHandle tone;
        if (mAudio.PlayClip({ .Clip = mClips[EMPTY_TONE] }, tone) != audio::Status::Ok)
        {
            fail();
        }
    }
}
} // namespace ludus::world_demo
